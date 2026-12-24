#include <runtime/cli/command_line.hpp>

#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

namespace
{
polylua::runtime::cli::CommandLineOptions parse(std::vector<std::string> arguments)
{
    std::vector<char*> argv;
    argv.reserve(arguments.size());
    for (std::string& argument : arguments)
        argv.push_back(argument.data());
    return polylua::runtime::cli::parse_command_line(
        static_cast<int>(argv.size()), argv.data());
}
}

TEST_CASE("run command selects a registered target and preserves repeated rocks trees")
{
    const auto options = parse({
        "polylua", "run", "main.lua", "--target", "lua51-custom",
        "--rocks-tree", "first", "--rocks-tree", "second", "--jit-threshold", "12"
    });

    CHECK(options.command == polylua::runtime::cli::Command::Run);
    CHECK(options.script_path == "main.lua");
    CHECK(options.target_id == "lua51-custom");
    CHECK(options.rocks_trees.size() == 2);
    CHECK(options.jit_threshold == 12);
}

TEST_CASE("rocks path command selects the matching target profile")
{
    const auto options = parse({
        "polylua", "rocks", "path", "--target", "lua54-jit"
    });

    CHECK(options.command == polylua::runtime::cli::Command::RocksPath);
    CHECK(options.target_id == "lua54-jit");
}
