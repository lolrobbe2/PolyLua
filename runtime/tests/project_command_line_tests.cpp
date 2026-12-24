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

TEST_CASE("run supports project discovery without an explicit Lua file")
{
    const auto options = parse({"polylua", "run"});
    CHECK(options.command == polylua::runtime::cli::Command::Run);
    CHECK(options.script_path.empty());
    CHECK_FALSE(options.target_explicit);
}

TEST_CASE("run accepts an explicit project directory and target override")
{
    const auto options = parse({
        "polylua", "run", "--project", "games/demo", "--target", "lua54-jit",
        "--rocks-tree", "vendor/rocks"
    });
    CHECK(options.command == polylua::runtime::cli::Command::Run);
    CHECK(options.project_directory == "games/demo");
    CHECK(options.target_id == "lua54-jit");
    CHECK(options.target_explicit);
    REQUIRE(options.rocks_trees.size() == 1);
    CHECK(options.rocks_trees[0] == "vendor/rocks");
}
