#include "runtime_application.hpp"

#include "../cli/command_line.hpp"
#include "../packaging/embedded_resources.hpp"
#include "../packages/luarocks_environment.hpp"
#include "../services/dap_runtime_service.hpp"
#include "../services/service_manager.hpp"
#include "../targets/runtime_target_registry.hpp"

#include <chrono>
#include <csignal>
#include <exception>
#include <iostream>
#include <memory>
#include <thread>
#include <utility>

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

[[nodiscard]] int run_script(
    const cli::CommandLineOptions& options,
    const targets::RuntimeTargetRegistry& registry)
{
    const targets::IRuntimeTarget& target = require_target(registry, options.target_id);

    std::error_code path_error;
    std::filesystem::path script_path =
        std::filesystem::absolute(options.script_path, path_error);
    if (path_error)
        script_path = options.script_path;

    std::filesystem::path project_directory = script_path.parent_path();
    if (project_directory.empty())
        project_directory = std::filesystem::current_path();

    const packages::LuaRocksEnvironment rocks_environment =
        create_rocks_environment(target, project_directory, options.rocks_trees);
    rocks_environment.apply_to_process();

    return target.run_file(
        script_path,
        options.jit_threshold,
        std::cout,
        std::cerr);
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
