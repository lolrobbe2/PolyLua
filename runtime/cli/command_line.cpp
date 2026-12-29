#include "command_line.hpp"

#include <charconv>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string_view>
#include <system_error>

namespace polylua::runtime::cli
{
namespace
{
[[nodiscard]] std::string_view argument_at(int argc, char** argv, int index)
{
    if (index >= argc || argv[index] == nullptr)
        return {};
    return argv[index];
}

[[nodiscard]] std::uint32_t parse_u32(std::string_view text, std::string_view option)
{
    std::uint32_t value = 0;
    const char* const begin = text.data();
    const char* const end = begin + text.size();
    const std::from_chars_result result = std::from_chars(begin, end, value);
    if (result.ec != std::errc{} || result.ptr != end)
        throw std::invalid_argument("Invalid value for " + std::string(option));
    return value;
}

[[nodiscard]] std::uint16_t parse_port(std::string_view text)
{
    const std::uint32_t value = parse_u32(text, "--port");
    if (value > std::numeric_limits<std::uint16_t>::max())
        throw std::invalid_argument("--port must be between 0 and 65535");
    return static_cast<std::uint16_t>(value);
}

[[nodiscard]] std::string require_value(
    int argc, char** argv, int& index, std::string_view option)
{
    ++index;
    const std::string_view value = argument_at(argc, argv, index);
    if (value.empty() || value.starts_with("--"))
        throw std::invalid_argument("Missing value for " + std::string(option));
    return std::string(value);
}

[[nodiscard]] bool is_help(std::string_view value)
{
    return value == "--help" || value == "-h";
}
} // namespace

CommandLineOptions parse_command_line(int argc, char** argv)
{
    CommandLineOptions options;
    if (argc < 2)
        return options;

    const std::string_view command = argument_at(argc, argv, 1);
    if (is_help(command) || command == "help")
    {
        options.command = Command::Help;
        return options;
    }
    if (command == "--version" || command == "-v" || command == "version")
    {
        options.command = Command::Version;
        return options;
    }
    if (command == "run")
    {
        options.command = Command::Run;
    }
    else if (command == "dap")
    {
        options.command = Command::Dap;
    }
    else if (command == "targets")
    {
        options.command = Command::Targets;
    }
    else if (command == "rocks")
    {
        const std::string_view subcommand = argument_at(argc, argv, 2);
        if (subcommand == "path")
        {
            options.command = Command::RocksPath;
        }
        else if (subcommand == "install")
        {
            options.command = Command::RocksInstall;
            const std::string_view rock_file = argument_at(argc, argv, 3);
            if (is_help(rock_file))
            {
                options.command = Command::Help;
                return options;
            }
            if (rock_file.empty() || rock_file.starts_with("--"))
                throw std::invalid_argument(
                    "Usage: polylua rocks install <file.all.rock> [--target ID] "
                    "[--project DIR] [--rocks-tree DIR]");
            options.rock_file = std::filesystem::path(rock_file);
        }
        else
        {
            throw std::invalid_argument(
                "Usage: polylua rocks path [--target ID] [--rocks-tree DIR]\n"
                "   or: polylua rocks install <file.all.rock> [--target ID] "
                "[--project DIR] [--rocks-tree DIR]");
        }
    }
    else
    {
        throw std::invalid_argument("Unknown command: " + std::string(command));
    }

    const int first_option = options.command == Command::RocksPath
        ? 3
        : options.command == Command::RocksInstall ? 4 : 2;

    for (int index = first_option; index < argc; ++index)
    {
        const std::string_view argument = argument_at(argc, argv, index);
        if (is_help(argument))
        {
            options.command = Command::Help;
            return options;
        }

        if (argument == "--target" &&
            (options.command == Command::Run || options.command == Command::RocksPath ||
             options.command == Command::RocksInstall))
        {
            options.target_id = require_value(argc, argv, index, argument);
            options.target_explicit = true;
        }
        else if (argument == "--project" &&
                 (options.command == Command::Run || options.command == Command::RocksInstall))
        {
            options.project_directory = require_value(argc, argv, index, argument);
        }
        else if (argument == "--rocks-tree" &&
                 (options.command == Command::Run || options.command == Command::RocksPath ||
                  options.command == Command::RocksInstall))
        {
            options.rocks_trees.emplace_back(require_value(argc, argv, index, argument));
        }
        else if (argument == "--interpreter" && options.command == Command::Run)
        {
            options.jit_threshold = std::numeric_limits<std::uint32_t>::max();
        }
        else if (argument == "--jit" && options.command == Command::Run)
        {
            options.jit_threshold = 1;
        }
        else if (argument == "--jit-threshold" && options.command == Command::Run)
        {
            const std::string value = require_value(argc, argv, index, argument);
            options.jit_threshold = parse_u32(value, "--jit-threshold");
            if (options.jit_threshold == 0)
                throw std::invalid_argument("--jit-threshold must be greater than zero");
        }
        else if (argument == "--host" && options.command == Command::Dap)
        {
            options.dap_bind_address = require_value(argc, argv, index, argument);
        }
        else if (argument == "--port" && options.command == Command::Dap)
        {
            options.dap_port = parse_port(require_value(argc, argv, index, argument));
        }
        else if (options.command == Command::Run && options.script_path.empty() &&
                 !argument.starts_with("--"))
        {
            options.script_path = std::filesystem::path(argument);
        }
        else
        {
            throw std::invalid_argument("Unexpected argument: " + std::string(argument));
        }
    }

    return options;
}

void print_help()
{
    std::cout
        << "PolyLua Runtime\n"
        << "Usage:\n"
        << "  polylua run [script.lua] [--project DIR] [--target ID]\n"
        << "                   [--jit | --interpreter | --jit-threshold N] [--rocks-tree DIR]\n"
        << "  polylua targets\n"
        << "  polylua dap [--host ADDRESS] [--port PORT]\n"
        << "  polylua rocks path [--target ID] [--rocks-tree DIR]\n"
        << "  polylua rocks install <file.all.rock> [--target ID] [--project DIR] [--rocks-tree DIR]\n"
        << "  polylua --version\n"
        << "  polylua --help\n\n"
        << "Commands:\n"
        << "  run       Run a script or discover a PolyLua project in the current directory.\n"
        << "  targets   List available adapter/translator combinations.\n"
        << "  dap       Start the Debug Adapter Protocol TCP endpoint.\n"
        << "  rocks     Inspect LuaRocks paths or install a local pure-Lua .all.rock.\n\n"
        << "Options:\n"
        << "  --project DIR       Select a project directory explicitly.\n"
        << "  --target ID         Override the project's runtime target.\n"
        << "  --interpreter       Disable JIT compilation.\n"
        << "  --jit               Enable JIT compilation at the first execution.\n"
        << "  --jit-threshold N   Set the JIT compilation threshold.\n"
        << "  --rocks-tree DIR    Add a LuaRocks tree (may be repeated).\n"
        << "  --host ADDRESS      DAP bind address (default: 127.0.0.1).\n"
        << "  --port PORT         DAP TCP port (default: 4711; 0 selects a free port).\n";
}

void print_version()
{
    std::cout << "PolyLua Runtime 0.1.0\n";
}
} // namespace polylua::runtime::cli
