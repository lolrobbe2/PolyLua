#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace polylua::runtime::cli
{
enum class Command
{
    Help,
    Version,
    Run,
    Dap,
    RocksPath,
    Targets
};

struct CommandLineOptions final
{
    Command command = Command::Help;
    std::filesystem::path script_path;
    std::vector<std::filesystem::path> rocks_trees;

    // A concrete adapter + translator combination registered by the runtime.
    std::string target_id = "lua50-x64";

    // A threshold of 1 compiles a Lua function on its first execution.
    std::uint32_t jit_threshold = 1;

    std::string dap_bind_address = "127.0.0.1";
    std::uint16_t dap_port = 4711;
};

[[nodiscard]] CommandLineOptions parse_command_line(int argc, char** argv);
void print_help();
void print_version();
} // namespace polylua::runtime::cli
