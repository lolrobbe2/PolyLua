#include "runtime_application.hpp"

#include "../cli/command_line.hpp"
#include "../packaging/embedded_resources.hpp"
#include "../packages/luarocks_environment.hpp"
#include "../packages/rock_installer.hpp"
#include "../project/project_discovery.hpp"
#include "../services/dap_runtime_service.hpp"
#include "../services/service_manager.hpp"
#include "../targets/runtime_target_registry.hpp"

#include <chrono>
#include <csignal>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#if !defined(_WIN32)
    #include <cerrno>
#endif

namespace polylua::runtime::app
{
namespace
{
volatile std::sig_atomic_t shutdown_requested = 0;

extern "C" void handle_shutdown_signal(int)
{
    shutdown_requested = 1;
}

void install_signal_handlers()
{
    shutdown_requested = 0;
    std::signal(SIGINT, handle_shutdown_signal);
    std::signal(SIGTERM, handle_shutdown_signal);
}

[[nodiscard]] const targets::IRuntimeTarget& require_target(
    const targets::RuntimeTargetRegistry& registry,
    const std::string& target_id)
{
    const targets::IRuntimeTarget* const target = registry.find(target_id);
    if (target == nullptr)
        throw std::invalid_argument(
            "Unknown runtime target '" + target_id + "'. Run 'polylua targets' to list available targets.");
    return *target;
}

[[nodiscard]] std::filesystem::path absolute_normalized(const std::filesystem::path& path)
{
    std::error_code error;
    std::filesystem::path absolute = std::filesystem::absolute(path, error);
    if (error)
        absolute = path;
    return absolute.lexically_normal();
}

[[nodiscard]] std::filesystem::path embedded_resource_root()
{
    const std::filesystem::path cache = packaging::default_resource_cache_directory();
    const std::filesystem::path root =
        cache / "embedded" / std::string(packaging::embedded_resource_bundle_id());
    return packaging::materialize_embedded_resources(root);
}

[[nodiscard]] std::filesystem::path embedded_rocks_tree(
    const targets::IRuntimeTarget& target,
    const std::filesystem::path& resource_root)
{
    if (resource_root.empty())
        return {};
    return resource_root / "rocks" / std::string(target.metadata().id);
}

[[nodiscard]] packages::LuaRocksEnvironment create_rocks_environment(
    const targets::IRuntimeTarget& target,
    const std::filesystem::path& project_directory,
    const std::vector<std::filesystem::path>& explicit_trees)
{
    const std::filesystem::path resource_root = embedded_resource_root();
    const targets::RuntimeTargetMetadata& metadata = target.metadata();
    return packages::LuaRocksEnvironment::discover(
        project_directory,
        metadata.lua_rocks_version,
        explicit_trees,
        embedded_rocks_tree(target, resource_root),
        metadata.lua_path_variable,
        metadata.c_path_variable,
        metadata.lua_module_directory,
        metadata.native_module_directory,
        metadata.native_module_version);
}

[[nodiscard]] std::string environment_value(const std::string& name)
{
    const char* const value = std::getenv(name.c_str());
    return value == nullptr ? std::string{} : std::string(value);
}

void set_environment_value(const std::string& name, const std::string& value)
{
#if defined(_WIN32)
    if (_putenv_s(name.c_str(), value.c_str()) != 0)
        throw std::runtime_error("Failed to set environment variable " + name);
#else
    if (::setenv(name.c_str(), value.c_str(), 1) != 0)
        throw std::runtime_error("Failed to set environment variable " + name);
#endif
}

void apply_project_source_paths(
    const project::LoadedProject& loaded_project,
    const targets::RuntimeTargetMetadata& target_metadata)
{
    std::vector<std::string> patterns;
    for (const std::filesystem::path& source_directory : loaded_project.config.source_paths)
    {
        const std::filesystem::path source_root =
            loaded_project.location.root_directory / source_directory;
        patterns.push_back((source_root / "?.lua").generic_string());
        patterns.push_back((source_root / "?" / "init.lua").generic_string());
    }
    if (patterns.empty())
        return;

    std::ostringstream prefix;
    for (std::size_t index = 0; index < patterns.size(); ++index)
    {
        if (index != 0)
            prefix << ';';
        prefix << patterns[index];
    }

    const std::string existing = environment_value(std::string(target_metadata.lua_path_variable));
    const std::string combined = existing.empty()
        ? prefix.str() + ";;"
        : prefix.str() + ';' + existing;
    set_environment_value(std::string(target_metadata.lua_path_variable), combined);
}

[[nodiscard]] std::vector<std::filesystem::path> project_rocks_trees(
    const project::LoadedProject& loaded_project,
    const std::vector<std::filesystem::path>& command_line_trees)
{
    std::vector<std::filesystem::path> result = command_line_trees;
    for (const std::filesystem::path& tree : loaded_project.config.packages.rocks_trees)
    {
        result.push_back(tree.is_absolute()
            ? tree
            : loaded_project.location.root_directory / tree);
    }
    return result;
}

[[nodiscard]] int run_script(
    const cli::CommandLineOptions& options,
    const targets::RuntimeTargetRegistry& registry)
{
    const std::filesystem::path discovery_start = !options.project_directory.empty()
        ? options.project_directory
        : (!options.script_path.empty() ? options.script_path : std::filesystem::current_path());
    const std::optional<project::LoadedProject> loaded_project =
        project::ProjectLoader::load(discovery_start);

    if (options.script_path.empty() && !loaded_project.has_value())
        throw std::invalid_argument(
            "No script was provided and no PolyLua project or main.lua was found. "
            "Use 'polylua run <script.lua>' or create polylua.project.json.");

    const bool use_project_entry = loaded_project.has_value() && options.script_path.empty();
    std::filesystem::path script_path;
    targets::RuntimeEntryPoint entry_point;
    std::string target_id = options.target_id;
    std::filesystem::path project_directory;

    if (loaded_project.has_value())
    {
        project_directory = loaded_project->location.root_directory;
        if (!options.target_explicit)
            target_id = loaded_project->config.runtime_target;

        if (use_project_entry)
        {
            script_path = project_directory / loaded_project->config.entry.file;
            entry_point.mode = loaded_project->config.entry.mode == project::EntryPointMode::CallMain
                ? targets::EntryPointMode::CallGlobalFunction
                : targets::EntryPointMode::Chunk;
            entry_point.function_name = loaded_project->config.entry.function;
        }
        else
        {
            script_path = options.script_path;
            const std::filesystem::path configured_entry =
                absolute_normalized(project_directory / loaded_project->config.entry.file);
            if (absolute_normalized(script_path) == configured_entry)
            {
                entry_point.mode = loaded_project->config.entry.mode == project::EntryPointMode::CallMain
                    ? targets::EntryPointMode::CallGlobalFunction
                    : targets::EntryPointMode::Chunk;
                entry_point.function_name = loaded_project->config.entry.function;
            }
        }
    }
    else
    {
        script_path = options.script_path;
        project_directory = absolute_normalized(script_path).parent_path();
    }

    script_path = absolute_normalized(script_path);
    const targets::IRuntimeTarget& target = require_target(registry, target_id);

    const bool use_luarocks = !loaded_project.has_value() ||
        loaded_project->config.packages.luarocks || !options.rocks_trees.empty();
    if (use_luarocks)
    {
        const std::vector<std::filesystem::path> rocks_trees = loaded_project.has_value()
            ? project_rocks_trees(*loaded_project, options.rocks_trees)
            : options.rocks_trees;
        const packages::LuaRocksEnvironment rocks_environment =
            create_rocks_environment(target, project_directory, rocks_trees);
        rocks_environment.apply_to_process();
    }

    if (loaded_project.has_value())
        apply_project_source_paths(*loaded_project, target.metadata());

    return target.run_entrypoint(
        script_path,
        options.jit_threshold,
        entry_point,
        std::cout,
        std::cerr);
}

[[nodiscard]] int install_rock(
    const cli::CommandLineOptions& options,
    const targets::RuntimeTargetRegistry& registry)
{
    const std::filesystem::path discovery_start = options.project_directory.empty()
        ? std::filesystem::current_path()
        : absolute_normalized(options.project_directory);

    const std::optional<project::LoadedProject> loaded_project =
        project::ProjectLoader::load(discovery_start);

    std::string target_id = options.target_id;
    std::filesystem::path project_directory = discovery_start;

    if (loaded_project.has_value())
    {
        project_directory = loaded_project->location.root_directory;
        if (!options.target_explicit)
            target_id = loaded_project->config.runtime_target;
    }

    const targets::IRuntimeTarget& target = require_target(registry, target_id);

    // Search trees configured by the project remain search paths. Installation
    // goes to the project-local tree unless the user explicitly selects a tree.
    const std::filesystem::path installation_tree = options.rocks_trees.empty()
        ? project_directory / ".luarocks"
        : options.rocks_trees.front();

    const packages::RockInstallResult result = packages::RockInstaller::install_all_rock(
        absolute_normalized(options.rock_file),
        absolute_normalized(installation_tree),
        target.metadata().lua_rocks_version,
        target.metadata().lua_module_directory);

    std::cout << "Installed " << result.package << ' ' << result.version
              << " into " << result.tree.string() << '\n';
    return 0;
}

[[nodiscard]] int run_dap_server(const cli::CommandLineOptions& options)
{
    services::ServiceManager service_manager;
    auto dap_service = std::make_unique<services::DapRuntimeService>(
        options.dap_bind_address,
        options.dap_port);
    services::DapRuntimeService* const dap_service_view = dap_service.get();
    service_manager.add(std::move(dap_service));
    service_manager.start_all();

    std::cout << "PolyLua DAP endpoint listening on "
              << options.dap_bind_address << ':' << dap_service_view->port() << '\n'
              << "Press Ctrl+C to stop.\n";
    std::cout.flush();

    install_signal_handlers();
    while (!shutdown_requested && service_manager.any_running())
        std::this_thread::sleep_for(std::chrono::milliseconds(50));

    service_manager.stop_all();
    return 0;
}

[[nodiscard]] int print_rocks_paths(
    const cli::CommandLineOptions& options,
    const targets::RuntimeTargetRegistry& registry)
{
    const targets::IRuntimeTarget& target = require_target(registry, options.target_id);
    const packages::LuaRocksEnvironment rocks_environment =
        create_rocks_environment(target, std::filesystem::current_path(), options.rocks_trees);
    const packages::LuaPackagePaths& paths = rocks_environment.paths();

    std::cout << "target=" << target.metadata().id << '\n'
              << "adapter=" << target.metadata().adapter_id << '\n'
              << "translator=" << target.metadata().translator_id << '\n'
              << "lua_rocks_version=" << paths.lua_rocks_version << '\n'
              << "lua_module_directory=" << paths.lua_module_directory << '\n'
              << "native_module_directory=" << paths.native_module_directory << '\n'
              << "native_module_version=" << paths.native_module_version << '\n'
              << paths.lua_path_variable << '=' << paths.lua_path << '\n'
              << paths.c_path_variable << '=' << paths.c_path << '\n';
    for (const std::filesystem::path& tree : paths.trees)
        std::cout << "rocks_tree=" << tree.string() << '\n';
    return 0;
}

int print_targets(const targets::RuntimeTargetRegistry& registry)
{
    std::cout << "Available PolyLua runtime targets:\n";
    for (const std::unique_ptr<targets::IRuntimeTarget>& target : registry.all())
    {
        const targets::RuntimeTargetMetadata& metadata = target->metadata();
        std::cout << "  " << metadata.id
                  << "  adapter=" << metadata.adapter_id
                  << "  translator=" << metadata.translator_id
                  << "  LuaRocks=" << metadata.lua_rocks_version
                  << '\n';
    }
    return 0;
}
} // namespace

int RuntimeApplication::run(int argc, char** argv)
{
    try
    {
        targets::RuntimeTargetRegistry registry;
        targets::register_builtin_targets(registry);

        const cli::CommandLineOptions options = cli::parse_command_line(argc, argv);
        switch (options.command)
        {
        case cli::Command::Help:
            cli::print_help();
            return 0;
        case cli::Command::Version:
            cli::print_version();
            return 0;
        case cli::Command::Run:
            return run_script(options, registry);
        case cli::Command::Dap:
            return run_dap_server(options);
        case cli::Command::RocksPath:
            return print_rocks_paths(options, registry);
        case cli::Command::RocksInstall:
            return install_rock(options, registry);
        case cli::Command::Targets:
            return print_targets(registry);
        }
    }
    catch (const std::exception& exception)
    {
        std::cerr << "PolyLua: " << exception.what() << '\n';
        return 1;
    }

    return 1;
}
} // namespace polylua::runtime::app
