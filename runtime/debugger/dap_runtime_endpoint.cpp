#include "../lua/lua_script_runner.hpp"
#include "dap_runtime_endpoint.hpp"

#include <core/lua50.hpp>
#include <debugger/json.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace polylua::runtime::debugger {
namespace {
using polylua::debugger::Json;
using polylua::debugger::dap::DapRequest;
using polylua::debugger::dap::DapServer;
using polylua::lua50::lua_Debug;
using polylua::lua50::lua_State;

[[nodiscard]] const Json* field(const Json& object, std::string_view name)
{
    return object.find(name);
}

[[nodiscard]] std::string string_field(const Json& object, std::string_view name,
                                       std::string fallback = {})
{
    const Json* const value = field(object, name);
    if (value == nullptr || !value->is_string())
        return fallback;

    return value->as_string();
}

[[nodiscard]] std::int64_t integer_field(const Json& object, std::string_view name,
                                         std::int64_t fallback = 0)
{
    const Json* const value = field(object, name);
    if (value == nullptr || !value->is_integer())
        return fallback;

    try {
        return value->as_int64();
    } catch (...) {
        return fallback;
    }
}

[[nodiscard]] bool boolean_field(const Json& object, std::string_view name, bool fallback = false)
{
    const Json* const value = field(object, name);
    if (value == nullptr || !value->is_bool())
        return fallback;

    return value->as_bool();
}

[[nodiscard]] std::string normalized_path(std::string path)
{
    if (path.empty())
        return {};

    std::error_code       error;
    std::filesystem::path file_path(path);
    if (!file_path.is_absolute()) {
        file_path = std::filesystem::absolute(file_path, error);
        if (error)
            return std::filesystem::path(path).lexically_normal().generic_string();
    }

    return file_path.lexically_normal().generic_string();
}

[[nodiscard]] std::string normalized_lua_source(const char* source)
{
    if (source == nullptr)
        return {};

    std::string value(source);

    // Lua prefixes file-backed chunk names with '@'.
    if (!value.empty() && value.front() == '@')
        value.erase(value.begin());

    // Sources such as "=[C]" and "=stdin" are Lua pseudo-sources.
    if (!value.empty() && value.front() == '=')
        return value;

    return normalized_path(std::move(value));
}

[[nodiscard]] std::string source_name(const std::string& source_path)
{
    if (source_path.empty())
        return "Lua";

    if (source_path.front() == '=')
        return source_path;

    return std::filesystem::path(source_path).filename().string();
}

struct VariableSnapshot final
{
    std::string name;
    std::string value;
    std::string type;
};

struct StackFrameSnapshot final
{
    int                           id    = 0;
    int                           depth = 0;
    int                           line  = 1;
    int                           pc    = 0;
    std::string                   name;
    std::string                   source_path;
    std::string                   source_display_name;
    std::vector<VariableSnapshot> locals;
};

struct InstructionLocation final
{
    std::string source_path;
    int         line  = 0;
    int         depth = 0;
    int         pc    = 0;
};

[[nodiscard]] VariableSnapshot read_local_value(lua_State* state, std::string name)
{
    VariableSnapshot result;
    result.name = std::move(name);

    const int         value_type = polylua::lua50::lua_type(state, -1);
    const char* const type_name  = polylua::lua50::lua_typename(state, value_type);

    result.type = type_name == nullptr ? "unknown" : type_name;

    switch (value_type) {
    case LUA_TNIL:
        result.value = "nil";
        break;

    case LUA_TBOOLEAN:
        result.value = polylua::lua50::lua_toboolean(state, -1) != 0 ? "true" : "false";
        break;

    case LUA_TNUMBER: {
        std::ostringstream stream;
        stream << std::setprecision(14) << polylua::lua50::lua_tonumber(state, -1);
        result.value = stream.str();
        break;
    }

    case LUA_TSTRING: {
        const char* const     text                   = polylua::lua50::lua_tostring(state, -1);
        const std::size_t     length                 = polylua::lua50::lua_strlen(state, -1);
        constexpr std::size_t maximum_display_length = 512;

        if (text == nullptr) {
            result.value.clear();
        } else {
            const std::size_t displayed_length = std::min(length, maximum_display_length);

            result.value.assign(text, displayed_length);
            if (length > maximum_display_length)
                result.value += "...";
        }
        break;
    }

    case LUA_TTABLE:
        result.value = "{table}";
        break;

    case LUA_TFUNCTION:
        result.value = "{function}";
        break;

    case LUA_TUSERDATA:
        result.value = "{userdata}";
        break;

    case LUA_TLIGHTUSERDATA:
        result.value = "{lightuserdata}";
        break;

    case LUA_TTHREAD:
        result.value = "{thread}";
        break;

    default:
        result.value = "{unknown}";
        break;
    }

    return result;
}

[[nodiscard]] bool read_instruction_location(lua_State* state, int pc,
                                             InstructionLocation& location)
{
    if (state == nullptr)
        return false;

    lua_Debug frame{};
    if (polylua::lua50::lua_getstack(state, 0, &frame) == 0)
        return false;

    if (polylua::lua50::lua_getinfo(state, "nSl", &frame) == 0)
        return false;

    if (frame.what != nullptr && std::string_view(frame.what) == "C")
        return false;

    if (frame.currentline <= 0 || frame.source == nullptr)
        return false;

    location.source_path = normalized_lua_source(frame.source);
    location.line        = frame.currentline;
    location.depth       = frame.i_ci;
    location.pc          = pc;

    return !location.source_path.empty();
}

[[nodiscard]] std::vector<StackFrameSnapshot> capture_stack(lua_State* state, int current_pc)
{
    std::vector<StackFrameSnapshot> frames;
    constexpr int                   maximum_frames           = 128;
    constexpr int                   maximum_locals_per_frame = 256;

    if (state == nullptr)
        return frames;

    for (int level = 0; level < maximum_frames; ++level) {
        lua_Debug debug_frame{};
        if (polylua::lua50::lua_getstack(state, level, &debug_frame) == 0)
            break;

        if (polylua::lua50::lua_getinfo(state, "nSl", &debug_frame) == 0)
            continue;

        StackFrameSnapshot frame;
        frame.id                  = level + 1;
        frame.depth               = debug_frame.i_ci;
        frame.line                = std::max(1, debug_frame.currentline);
        frame.pc                  = level == 0 ? current_pc : 0;
        frame.source_path         = normalized_lua_source(debug_frame.source);
        frame.source_display_name = source_name(frame.source_path);

        if (debug_frame.name != nullptr && debug_frame.name[0] != '\0') {
            frame.name = debug_frame.name;
        } else if (debug_frame.what != nullptr && std::string_view(debug_frame.what) == "main") {
            frame.name = "main chunk";
        } else if (debug_frame.what != nullptr && std::string_view(debug_frame.what) == "C") {
            frame.name = "C function";
        } else {
            frame.name = "<anonymous>";
        }

        // lua_getlocal pushes each local value onto the Lua stack.
        // Restore the previous top after every value so the paused program's
        // stack is unchanged by debugger inspection.
        for (int local_index = 1; local_index <= maximum_locals_per_frame; ++local_index) {
            const int         previous_top = polylua::lua50::lua_gettop(state);
            const char* const local_name =
                polylua::lua50::lua_getlocal(state, &debug_frame, local_index);

            if (local_name == nullptr)
                break;

            std::string copied_name(local_name);

            // Lua uses parenthesized names for internal temporary slots.
            if (copied_name.empty() || copied_name.front() != '(') {
                frame.locals.push_back(read_local_value(state, std::move(copied_name)));
            }

            polylua::lua50::lua_settop(state, previous_top);
        }

        frames.push_back(std::move(frame));
    }

    return frames;
}

} // namespace

class DapDebugSession final : public std::enable_shared_from_this<DapDebugSession>
{
public:
    enum class StepMode
    {
        None,
        In,
        Over,
        Out
    };
    explicit DapDebugSession(DapServer::Connection connection) : connection_(std::move(connection))
    {
    }

    [[nodiscard]] bool matches(const DapServer::Connection& connection) const noexcept
    {
        return connection_.get() == connection.get();
    }

    [[nodiscard]] bool finished() const noexcept
    {
        std::lock_guard lock(mutex_);
        return finished_;
    }

    [[nodiscard]] Json set_breakpoints(const std::string& requested_source_path,
                                       const Json*        requested_breakpoints)
    {
        const std::string       source_path = normalized_path(requested_source_path);
        std::vector<Breakpoint> next_breakpoints;
        Json                    response_breakpoints = Json::array();

        if (requested_breakpoints != nullptr && requested_breakpoints->is_array()) {
            for (const Json& requested : requested_breakpoints->as_array()) {
                if (!requested.is_object())
                    continue;

                const std::int64_t requested_line = integer_field(requested, "line", 0);

                Breakpoint breakpoint;
                breakpoint.line =
                    requested_line > 0 && requested_line <= static_cast<std::int64_t>(
                                                                std::numeric_limits<int>::max())
                        ? static_cast<int>(requested_line)
                        : 0;

                {
                    std::lock_guard lock(mutex_);
                    breakpoint.id = next_breakpoint_id_++;
                }

                breakpoint.verified = !source_path.empty() && breakpoint.line > 0;

                Json returned = Json::object({{"id", breakpoint.id},
                                              {"verified", breakpoint.verified},
                                              {"line", breakpoint.line}});

                if (!breakpoint.verified)
                    returned["message"] = "A source path and positive line number are required.";

                response_breakpoints.as_array().push_back(std::move(returned));
                next_breakpoints.push_back(breakpoint);
            }
        }

        {
            std::lock_guard lock(mutex_);
            breakpoints_[source_path] = std::move(next_breakpoints);
        }

        return Json::object({{"breakpoints", std::move(response_breakpoints)}});
    }

    [[nodiscard]] bool configure_launch(std::string program, std::string working_directory,
                                        bool stop_on_entry, std::uint32_t jit_threshold,
                                        std::string& error)
    {
        if (program.empty()) {
            error = "The launch request requires a 'program' path.";
            return false;
        }

        std::error_code filesystem_error;

        std::filesystem::path program_path = std::filesystem::absolute(program, filesystem_error);

        if (filesystem_error) {
            error = "Unable to resolve the Lua program path.";
            return false;
        }

        program_path = program_path.lexically_normal();

        if (!std::filesystem::is_regular_file(program_path, filesystem_error) || filesystem_error) {
            error =
                "The Lua program does not exist or is not a regular file: " + program_path.string();
            return false;
        }

        std::filesystem::path directory_path;
        if (!working_directory.empty()) {
            directory_path = std::filesystem::absolute(working_directory, filesystem_error);

            if (filesystem_error ||
                !std::filesystem::is_directory(directory_path, filesystem_error) ||
                filesystem_error) {
                error = "The launch working directory does not exist: " + working_directory;
                return false;
            }

            directory_path = directory_path.lexically_normal();
        }

        bool start_now = false;
        {
            std::lock_guard lock(mutex_);

            if (launch_received_) {
                error = "A launch request has already been received for this session.";
                return false;
            }

            program_           = std::move(program_path);
            working_directory_ = std::move(directory_path);
            stop_on_entry_     = stop_on_entry;
            jit_threshold_     = jit_threshold;
            launch_received_   = true;

            if (configuration_done_ && !started_) {
                started_  = true;
                start_now = true;
            }
        }

        if (start_now)
            start_worker();

        return true;
    }

    void configuration_done()
    {
        bool start_now = false;
        {
            std::lock_guard lock(mutex_);
            configuration_done_ = true;

            if (launch_received_ && !started_) {
                started_  = true;
                start_now = true;
            }
        }

        if (start_now)
            start_worker();
    }

    [[nodiscard]] Json threads() const
    {
        Json result = Json::array();
        result.as_array().push_back(Json::object({{"id", 1}, {"name", "PolyLua Lua VM"}}));

        return Json::object({{"threads", std::move(result)}});
    }

    [[nodiscard]] Json stack_trace(std::int64_t start_frame, std::int64_t levels) const
    {
        Json returned_frames = Json::array();

        std::lock_guard lock(mutex_);

        const std::size_t frame_count = snapshot_.size();
        const std::size_t first       = static_cast<std::size_t>(
            std::clamp<std::int64_t>(start_frame, 0, static_cast<std::int64_t>(frame_count)));

        std::size_t last = frame_count;
        if (levels > 0) {
            const std::uint64_t requested_last =
                static_cast<std::uint64_t>(first) + static_cast<std::uint64_t>(levels);

            last = static_cast<std::size_t>(std::min<std::uint64_t>(requested_last, frame_count));
        }

        for (std::size_t index = first; index < last; ++index) {
            const StackFrameSnapshot& frame = snapshot_[index];

            Json source = Json::object({{"name", frame.source_display_name}});

            if (!frame.source_path.empty() && frame.source_path.front() != '=') {
                source["path"] = frame.source_path;
            }

            returned_frames.as_array().push_back(Json::object({{"id", frame.id},
                                                               {"name", frame.name},
                                                               {"source", std::move(source)},
                                                               {"line", frame.line},
                                                               {"column", 1},
                                                               {"moduleId", Json()},
                                                               {"presentationHint", "normal"}}));
        }

        return Json::object(
            {{"stackFrames", std::move(returned_frames)}, {"totalFrames", frame_count}});
    }

    [[nodiscard]] Json scopes(std::int64_t frame_id) const
    {
        Json returned_scopes = Json::array();

        std::lock_guard lock(mutex_);

        const auto frame = std::find_if(
            snapshot_.begin(), snapshot_.end(),
            [frame_id](const StackFrameSnapshot& candidate) { return candidate.id == frame_id; });

        if (frame != snapshot_.end()) {
            returned_scopes.as_array().push_back(Json::object({{"name", "Locals"},
                                                               {"presentationHint", "locals"},
                                                               {"variablesReference", frame->id},
                                                               {"expensive", false}}));
        }

        return Json::object({{"scopes", std::move(returned_scopes)}});
    }

    [[nodiscard]] Json variables(std::int64_t variables_reference, std::int64_t start,
                                 std::int64_t count) const
    {
        Json returned_variables = Json::array();

        std::lock_guard lock(mutex_);

        const auto frame = std::find_if(snapshot_.begin(), snapshot_.end(),
                                        [variables_reference](const StackFrameSnapshot& candidate) {
                                            return candidate.id == variables_reference;
                                        });

        if (frame == snapshot_.end()) {
            return Json::object({{"variables", std::move(returned_variables)}});
        }

        const std::size_t variable_count = frame->locals.size();
        const std::size_t first          = static_cast<std::size_t>(
            std::clamp<std::int64_t>(start, 0, static_cast<std::int64_t>(variable_count)));

        std::size_t last = variable_count;
        if (count > 0) {
            const std::uint64_t requested_last =
                static_cast<std::uint64_t>(first) + static_cast<std::uint64_t>(count);

            last =
                static_cast<std::size_t>(std::min<std::uint64_t>(requested_last, variable_count));
        }

        for (std::size_t index = first; index < last; ++index) {
            const VariableSnapshot& variable = frame->locals[index];

            returned_variables.as_array().push_back(Json::object({{"name", variable.name},
                                                                  {"value", variable.value},
                                                                  {"type", variable.type},
                                                                  {"variablesReference", 0}}));
        }

        return Json::object({{"variables", std::move(returned_variables)}});
    }

    void resume()
    {
        std::lock_guard lock(mutex_);
        step_mode_       = StepMode::None;
        pause_requested_ = false;
        paused_          = false;
        condition_.notify_all();
    }

    void step(StepMode mode)
    {
        std::lock_guard lock(mutex_);

        if (!snapshot_.empty()) {
            const StackFrameSnapshot& current = snapshot_.front();
            step_plan_.depth                  = current.depth;
        }

        step_mode_       = mode;
        pause_requested_ = false;
        paused_          = false;
        condition_.notify_all();
    }

    void pause()
    {
        std::lock_guard lock(mutex_);
        if (started_ && !finished_ && !paused_)
            pause_requested_ = true;
    }

    // Disconnect detaches the debugger and releases a paused VM. It does not
    // forcibly terminate arbitrary Lua code.
    void disconnect() noexcept
    {
        std::lock_guard lock(mutex_);
        disconnected_ = true;
        paused_       = false;
        condition_.notify_all();
    }

private:
    struct Breakpoint final
    {
        int  id       = 0;
        int  line     = 0;
        bool verified = false;
    };



    struct StepPlan final
    {
        std::string source_path;
        int         line  = 0;
        int         depth = 0;
        int         pc    = 0;
    };

    void start_worker()
    {
        const std::shared_ptr<DapDebugSession> self = shared_from_this();

        try {
            std::thread([self] { self->run(); }).detach();
        } catch (const std::exception& exception) {
            emit("output", Json::object({{"category", "stderr"},
                                         {"output", std::string("Unable to start Lua worker: ") +
                                                        exception.what() + "\n"}}));

            std::lock_guard lock(mutex_);
            finished_ = true;
        }
    }

    void run() noexcept
    {
        int                exit_code = 1;
        std::ostringstream output;
        std::ostringstream error;

        emit("process", Json::object({{"name", program_.filename().string()},
                                      {"isLocalProcess", true},
                                      {"startMethod", "launch"}}));

        emit("thread", Json::object({{"reason", "started"}, {"threadId", 1}}));

        std::filesystem::path original_directory;
        std::error_code       directory_error;
        original_directory = std::filesystem::current_path(directory_error);

        try {
            if (!working_directory_.empty())
                std::filesystem::current_path(working_directory_);

            polylua::runtime::lua::LuaScriptRunner  runner;
            polylua::runtime::lua::ScriptRunOptions options;
            options.jit_threshold = jit_threshold_;

            const std::shared_ptr<DapDebugSession> self = shared_from_this();
            options.debug_instruction_callback          = [self](void* native_state, int pc) {
                self->on_instruction(native_state, pc);
            };

            exit_code = runner.run_file(program_, options, output, error);
        } catch (const std::exception& exception) {
            error << "Unhandled runtime error: " << exception.what() << '\n';
            exit_code = 1;
        } catch (...) {
            error << "Unhandled non-standard runtime error.\n";
            exit_code = 1;
        }

        if (!directory_error && !original_directory.empty()) {
            std::error_code restore_error;
            std::filesystem::current_path(original_directory, restore_error);
        }

        const std::string output_text = output.str();
        const std::string error_text  = error.str();

        if (!output_text.empty()) {
            emit("output", Json::object({{"category", "stdout"}, {"output", output_text}}));
        }

        if (!error_text.empty()) {
            emit("output", Json::object({{"category", "stderr"}, {"output", error_text}}));
        }

        {
            std::lock_guard lock(mutex_);
            finished_ = true;
            paused_   = false;
            condition_.notify_all();
        }

        emit("thread", Json::object({{"reason", "exited"}, {"threadId", 1}}));

        emit("exited", Json::object({{"exitCode", exit_code}}));

        emit("terminated", Json::object());
    }

    void on_instruction(void* native_state, int pc) noexcept
    {
        try {
            lua_State* const state = static_cast<lua_State*>(native_state);

            InstructionLocation location;
            if (!read_instruction_location(state, pc, location))
                return;

            std::string      stop_reason;
            std::vector<int> hit_breakpoint_ids;

            {
                std::lock_guard lock(mutex_);

                if (disconnected_ || finished_)
                    return;

                if (!connection_->is_connected()) {
                    disconnected_ = true;
                    paused_       = false;
                    condition_.notify_all();
                    return;
                }

                const bool new_execution_point =
                    !has_previous_location_ ||
                    location.source_path != previous_location_.source_path ||
                    location.line != previous_location_.line ||
                    location.depth != previous_location_.depth ||
                    (location.depth == previous_location_.depth &&
                     location.pc <= previous_location_.pc);

                previous_location_     = location;
                has_previous_location_ = true;

                if (!first_instruction_seen_) {
                    first_instruction_seen_ = true;
                    if (stop_on_entry_)
                        stop_reason = "entry";
                }

                if (stop_reason.empty() && pause_requested_)
                    stop_reason = "pause";

                if (stop_reason.empty() && new_execution_point) {
                    const auto source_breakpoints = breakpoints_.find(location.source_path);

                    if (source_breakpoints != breakpoints_.end()) {
                        for (const Breakpoint& breakpoint : source_breakpoints->second) {
                            if (breakpoint.verified && breakpoint.line == location.line) {
                                hit_breakpoint_ids.push_back(breakpoint.id);
                            }
                        }
                    }

                    if (!hit_breakpoint_ids.empty())
                        stop_reason = "breakpoint";
                }

                if (stop_reason.empty() && new_execution_point) {
                    switch (step_mode_) {
                    case StepMode::In:
                        stop_reason = "step";
                        break;

                    case StepMode::Over:
                        if (location.depth <= step_plan_.depth)
                            stop_reason = "step";
                        break;

                    case StepMode::Out:
                        if (location.depth < step_plan_.depth)
                            stop_reason = "step";
                        break;

                    case StepMode::None:
                        break;
                    }
                }

                if (stop_reason.empty())
                    return;

                pause_requested_ = false;
                step_mode_       = StepMode::None;
            }

            // This function is running on the Lua VM thread. It is the only
            // place where lua_getstack/getinfo/getlocal are called.
            std::vector<StackFrameSnapshot> captured = capture_stack(state, pc);

            {
                std::lock_guard lock(mutex_);

                if (disconnected_ || !connection_->is_connected()) {
                    disconnected_ = true;
                    paused_       = false;
                    condition_.notify_all();
                    return;
                }

                snapshot_ = std::move(captured);
                paused_   = true;
            }

            Json stopped = Json::object(
                {{"reason", stop_reason}, {"threadId", 1}, {"allThreadsStopped", true}});

            if (!hit_breakpoint_ids.empty()) {
                Json ids = Json::array();
                for (const int id : hit_breakpoint_ids)
                    ids.as_array().push_back(id);

                stopped["hitBreakpointIds"] = std::move(ids);
            }

            if (!emit("stopped", std::move(stopped))) {
                disconnect();
                return;
            }

            std::unique_lock lock(mutex_);
            while (paused_ && !disconnected_) {
                condition_.wait_for(lock, std::chrono::milliseconds(100));

                // Also wake the VM if the client drops the TCP connection
                // without sending a DAP disconnect request.
                if (!connection_->is_connected()) {
                    disconnected_ = true;
                    paused_       = false;
                }
            }
        } catch (...) {
            // Debugger failures must not throw through the Lua VM.
            disconnect();
        }
    }

    [[nodiscard]] bool emit(std::string_view event, Json body) noexcept
    {
        if (!connection_ || !connection_->is_connected())
            return false;

        try {
            return connection_->send_event(event, std::move(body));
        } catch (...) {
            return false;
        }
    }

    DapServer::Connection connection_;

    mutable std::mutex      mutex_;
    std::condition_variable condition_;

    std::filesystem::path program_;
    std::filesystem::path working_directory_;
    std::uint32_t         jit_threshold_ = 1;

    bool launch_received_        = false;
    bool configuration_done_     = false;
    bool started_                = false;
    bool finished_               = false;
    bool stop_on_entry_          = false;
    bool first_instruction_seen_ = false;
    bool pause_requested_        = false;
    bool paused_                 = false;
    bool disconnected_           = false;

    int                                                         next_breakpoint_id_ = 1;
    std::map<std::string, std::vector<Breakpoint>, std::less<>> breakpoints_;

    bool                has_previous_location_ = false;
    InstructionLocation previous_location_;

    StepMode step_mode_ = StepMode::None;
    StepPlan step_plan_;

    std::vector<StackFrameSnapshot> snapshot_;
};

DapRuntimeEndpoint::~DapRuntimeEndpoint()
{
    stop();
}

void DapRuntimeEndpoint::start(std::string bind_address, std::uint16_t port_value)
{
    if (running_.load())
        throw std::logic_error("DAP runtime endpoint is already running");

    polylua::debugger::dap::DapServerOptions options;
    options.bind_address = std::move(bind_address);
    options.port         = port_value;

    server_.start(
        std::move(options),
        [this](const DapServer::Connection& connection, const DapRequest& request) {
            handle_request(connection, request);
        },
        [this](std::string_view message) { report_error(message); });

    running_.store(true);
}

void DapRuntimeEndpoint::stop() noexcept
{
    std::shared_ptr<DapDebugSession> session;
    {
        std::lock_guard lock(session_mutex_);
        session = session_;
    }

    if (session)
        session->disconnect();

    if (running_.exchange(false))
        server_.stop();

    {
        std::lock_guard lock(session_mutex_);
        session_.reset();
    }
}

bool DapRuntimeEndpoint::is_running() const noexcept
{
    return running_.load() && server_.is_running();
}

std::uint16_t DapRuntimeEndpoint::port() const noexcept
{
    return server_.port();
}

void DapRuntimeEndpoint::handle_request(const DapServer::Connection& connection,
                                        const DapRequest&            request)
{
    const auto find_session = [this, &connection]() -> std::shared_ptr<DapDebugSession> {
        std::lock_guard lock(session_mutex_);
        if (session_ && session_->matches(connection))
            return session_;

        return {};
    };

    if (request.command == "initialize") {
        std::shared_ptr<DapDebugSession> session;
        bool                             reject_connection = false;

        {
            std::lock_guard lock(session_mutex_);

            if (session_ && session_->matches(connection)) {
                session = session_;
            } else if (session_ && !session_->finished()) {
                reject_connection = true;
            } else {
                session_ = std::make_shared<DapDebugSession>(connection);
                session  = session_;
            }
        }

        if (reject_connection) {
            (void)connection->send_response(request.sequence, request.command, false,
                                            Json::object(),
                                            "This runtime already has an active debug session.");

            return;
        }

        Json capabilities = Json::object({{"supportsConfigurationDoneRequest", true},
                                          {"supportsFunctionBreakpoints", false},
                                          {"supportsConditionalBreakpoints", false},
                                          {"supportsHitConditionalBreakpoints", false},
                                          {"supportsEvaluateForHovers", false},
                                          {"supportsStepBack", false},
                                          {"supportsSetVariable", false},
                                          {"supportsRestartFrame", false},
                                          {"supportsTerminateRequest", false},
                                          {"supportsLoadedSourcesRequest", false},
                                          {"supportsLogPoints", false}});

        (void)connection->send_response(request.sequence, request.command, true,
                                        std::move(capabilities));

        (void)connection->send_event("initialized");
        return;
    }

    const std::shared_ptr<DapDebugSession> session = find_session();
    if (!session) {
        (void)connection->send_response(
            request.sequence, request.command, false, Json::object(),
            "No initialized PolyLua debug session exists for this connection.");

        return;
    }

    if (request.command == "launch") {
        const Json* const program_value = field(request.arguments, "program");
        if (program_value == nullptr || !program_value->is_string()) {
            (void)connection->send_response(
                request.sequence, request.command, false, Json::object(),
                "The launch request requires a string 'program' field.");

            return;
        }

        const Json* const threshold_value = field(request.arguments, "jitThreshold");

        std::uint32_t jit_threshold = 1;
        if (threshold_value != nullptr) {
            if (!threshold_value->is_integer()) {
                (void)connection->send_response(request.sequence, request.command, false,
                                                Json::object(),
                                                "'jitThreshold' must be a positive integer.");

                return;
            }

            const std::int64_t requested_threshold =
                integer_field(request.arguments, "jitThreshold", 0);

            if (requested_threshold <= 0 ||
                requested_threshold > std::numeric_limits<std::uint32_t>::max()) {
                (void)connection->send_response(request.sequence, request.command, false,
                                                Json::object(),
                                                "'jitThreshold' must be between 1 and 4294967295.");

                return;
            }

            jit_threshold = static_cast<std::uint32_t>(requested_threshold);
        }

        std::string error;
        const bool  configured = session->configure_launch(
            program_value->as_string(), string_field(request.arguments, "cwd"),
            boolean_field(request.arguments, "stopOnEntry", false), jit_threshold, error);

        (void)connection->send_response(request.sequence, request.command, configured,
                                        Json::object(),
                                        configured ? std::string_view{} : std::string_view(error));

        return;
    }

    if (request.command == "attach") {
        (void)connection->send_response(
            request.sequence, request.command, false, Json::object(),
            "Attach is not supported. Use a launch configuration to start a PolyLua script.");

        return;
    }

    if (request.command == "setBreakpoints") {
        const Json* const source = field(request.arguments, "source");
        const std::string source_path =
            source == nullptr ? std::string{} : string_field(*source, "path");

        if (source_path.empty()) {
            (void)connection->send_response(request.sequence, request.command, false,
                                            Json::object(), "setBreakpoints requires source.path.");

            return;
        }

        const Json* const requested_breakpoints = field(request.arguments, "breakpoints");

        (void)connection->send_response(
            request.sequence, request.command, true,
            session->set_breakpoints(source_path, requested_breakpoints));

        return;
    }

    if (request.command == "configurationDone") {
        (void)connection->send_response(request.sequence, request.command, true, Json::object());

        session->configuration_done();
        return;
    }

    if (request.command == "setExceptionBreakpoints") {
        (void)connection->send_response(request.sequence, request.command, true, Json::object());

        return;
    }

    if (request.command == "threads") {
        (void)connection->send_response(request.sequence, request.command, true,
                                        session->threads());

        return;
    }

    if (request.command == "stackTrace") {
        (void)connection->send_response(
            request.sequence, request.command, true,
            session->stack_trace(integer_field(request.arguments, "startFrame", 0),
                                 integer_field(request.arguments, "levels", 0)));

        return;
    }

    if (request.command == "scopes") {
        (void)connection->send_response(
            request.sequence, request.command, true,
            session->scopes(integer_field(request.arguments, "frameId", 0)));

        return;
    }

    if (request.command == "variables") {
        (void)connection->send_response(
            request.sequence, request.command, true,
            session->variables(integer_field(request.arguments, "variablesReference", 0),
                               integer_field(request.arguments, "start", 0),
                               integer_field(request.arguments, "count", 0)));

        return;
    }

    if (request.command == "continue") {
        session->resume();

        (void)connection->send_response(request.sequence, request.command, true,
                                        Json::object({{"allThreadsContinued", true}}));

        return;
    }

    if (request.command == "next") {
        session->step(DapDebugSession::StepMode::Over);

        (void)connection->send_response(request.sequence, request.command, true, Json::object());

        return;
    }

    if (request.command == "stepIn") {
        session->step(DapDebugSession::StepMode::In);

        (void)connection->send_response(request.sequence, request.command, true, Json::object());

        return;
    }

    if (request.command == "stepOut") {
        session->step(DapDebugSession::StepMode::Out);

        (void)connection->send_response(request.sequence, request.command, true, Json::object());

        return;
    }

    if (request.command == "pause") {
        session->pause();

        (void)connection->send_response(request.sequence, request.command, true, Json::object());

        return;
    }

    if (request.command == "cancel") {
        (void)connection->send_response(request.sequence, request.command, true, Json::object());

        return;
    }

    if (request.command == "disconnect") {
        (void)connection->send_response(request.sequence, request.command, true, Json::object());

        session->disconnect();
        return;
    }

    (void)connection->send_response(request.sequence, request.command, false, Json::object(),
                                    "Unsupported DAP request: " + request.command);
}

void DapRuntimeEndpoint::report_error(std::string_view message) noexcept
{
    try {
        std::cerr << "[DAP] " << message << '\n';
    } catch (...) {
    }
}

} // namespace polylua::runtime::debugger