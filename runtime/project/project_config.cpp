#include "project_config.hpp"

#include <debugger/json.hpp>

#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace polylua::runtime::project
{
namespace
{
using polylua::debugger::Json;

[[nodiscard]] const Json* optional_object(const Json& parent, std::string_view key)
{
    const Json* value = parent.find(key);
    if (value == nullptr)
        return nullptr;
    if (!value->is_object())
        throw std::invalid_argument("Project field '" + std::string(key) + "' must be an object");
    return value;
}

[[nodiscard]] std::string read_string(
    const Json& object,
    std::string_view key,
    std::string default_value)
{
    const Json* value = object.find(key);
    if (value == nullptr)
        return default_value;
    if (!value->is_string())
        throw std::invalid_argument("Project field '" + std::string(key) + "' must be a string");
    return value->as_string();
}

[[nodiscard]] bool read_bool(const Json& object, std::string_view key, bool default_value)
{
    const Json* value = object.find(key);
    if (value == nullptr)
        return default_value;
    if (!value->is_bool())
        throw std::invalid_argument("Project field '" + std::string(key) + "' must be a boolean");
    return value->as_bool();
}

[[nodiscard]] std::uint16_t read_port(const Json& object, std::string_view key, std::uint16_t default_value)
{
    const Json* value = object.find(key);
    if (value == nullptr)
        return default_value;
    if (!value->is_integer())
        throw std::invalid_argument("Project field '" + std::string(key) + "' must be an integer");

    std::uint64_t port = 0;
    if (std::holds_alternative<std::int64_t>(value->storage()))
    {
        const std::int64_t signed_port = value->as_int64();
        if (signed_port < 0)
            throw std::invalid_argument("Project debug port must be between 0 and 65535");
        port = static_cast<std::uint64_t>(signed_port);
    }
    else
    {
        port = value->as_uint64();
    }
    if (port > std::numeric_limits<std::uint16_t>::max())
        throw std::invalid_argument("Project debug port must be between 0 and 65535");
    return static_cast<std::uint16_t>(port);
}

[[nodiscard]] std::filesystem::path checked_relative_path(
    std::string_view value,
    std::string_view field)
{
    if (value.empty())
        throw std::invalid_argument("Project path '" + std::string(field) + "' cannot be empty");

    const std::filesystem::path path{std::string(value)};
    if (path.is_absolute() || path.has_root_name() || path.has_root_directory())
        throw std::invalid_argument("Project path '" + std::string(field) + "' must be relative");
    for (const std::filesystem::path& component : path)
    {
        if (component == "..")
            throw std::invalid_argument("Project path '" + std::string(field) + "' cannot contain '..'");
    }
    return path.lexically_normal();
}

[[nodiscard]] std::vector<std::filesystem::path> read_path_array(
    const Json& object,
    std::string_view key,
    std::vector<std::filesystem::path> defaults,
    bool allow_absolute)
{
    const Json* value = object.find(key);
    if (value == nullptr)
        return defaults;
    if (!value->is_array())
        throw std::invalid_argument("Project field '" + std::string(key) + "' must be an array");

    std::vector<std::filesystem::path> result;
    result.reserve(value->as_array().size());
    for (const Json& item : value->as_array())
    {
        if (!item.is_string())
            throw std::invalid_argument("Every item in project field '" + std::string(key) + "' must be a string");
        const std::string& path_value = item.as_string();
        if (allow_absolute && std::filesystem::path(path_value).is_absolute())
            result.emplace_back(path_value);
        else
            result.push_back(checked_relative_path(path_value, key));
    }
    return result;
}

[[nodiscard]] std::string default_project_name(const std::filesystem::path& root)
{
    const std::string name = root.filename().string();
    return name.empty() ? std::string("PolyLuaProject") : name;
}
} // namespace

ProjectConfig ProjectConfig::load(const std::filesystem::path& file)
{
    std::ifstream input(file, std::ios::binary);
    if (!input)
        throw std::runtime_error("Unable to open PolyLua project file: " + file.string());

    const std::string source{
        std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()};
    if (input.bad())
        throw std::runtime_error("Failed to read PolyLua project file: " + file.string());

    Json root = Json::parse(source);
    if (!root.is_object())
        throw std::invalid_argument("PolyLua project configuration must be a JSON object");

    ProjectConfig config;
    config.name = read_string(root, "name", default_project_name(file.parent_path()));
    config.version = read_string(root, "version", "1.0.0");

    if (const Json* runtime = optional_object(root, "runtime"))
        config.runtime_target = read_string(*runtime, "target", config.runtime_target);
    if (config.runtime_target.empty())
        throw std::invalid_argument("Project runtime target cannot be empty");

    if (const Json* entry = optional_object(root, "entry"))
    {
        const std::string entry_file = read_string(*entry, "file", "main.lua");
        config.entry.file = checked_relative_path(entry_file, "entry.file");

        const std::string mode = read_string(*entry, "mode", "call-main");
        if (mode == "chunk")
            config.entry.mode = EntryPointMode::Chunk;
        else if (mode == "call-main")
            config.entry.mode = EntryPointMode::CallMain;
        else
            throw std::invalid_argument("Project entry mode must be 'chunk' or 'call-main'");

        config.entry.function = read_string(*entry, "function", "main");
        if (config.entry.mode == EntryPointMode::CallMain && config.entry.function.empty())
            throw std::invalid_argument("Project entry function cannot be empty in call-main mode");
    }

    if (const Json* debug = optional_object(root, "debug"))
    {
        config.debug.enabled = read_bool(*debug, "enabled", config.debug.enabled);
        config.debug.host = read_string(*debug, "host", config.debug.host);
        config.debug.port = read_port(*debug, "port", config.debug.port);
        if (config.debug.host.empty())
            throw std::invalid_argument("Project debug host cannot be empty");
    }

    if (const Json* packages = optional_object(root, "packages"))
    {
        config.packages.luarocks = read_bool(*packages, "luarocks", config.packages.luarocks);
        config.packages.rocks_trees = read_path_array(
            *packages, "rocksTrees", {}, true);
    }

    if (const Json* paths = optional_object(root, "paths"))
        config.source_paths = read_path_array(*paths, "source", {"src"}, false);

    return config;
}

ProjectConfig ProjectConfig::implicit(const std::filesystem::path& root)
{
    ProjectConfig config;
    config.name = default_project_name(root);
    config.entry.file = "main.lua";
    config.entry.mode = EntryPointMode::CallMain;
    config.entry.function = "main";
    return config;
}
} // namespace polylua::runtime::project
