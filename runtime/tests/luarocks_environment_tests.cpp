#include <runtime/packages/luarocks_environment.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <stdexcept>
#include <stdexcept>
#include <string>
#include <vector>

TEST_CASE("LuaRocks paths are generated from the selected target version")
{
    const std::filesystem::path project =
        std::filesystem::temp_directory_path() / "polylua-runtime-rocks-test";
    const std::filesystem::path explicit_tree = project / "explicit-tree";
    const std::filesystem::path embedded_tree = project / "embedded-tree";

    const auto environment = polylua::runtime::packages::LuaRocksEnvironment::discover(
        project,
        "5.4",
        {explicit_tree},
        embedded_tree,
        "TEST_POLYLUA_LUA_PATH_54",
        "TEST_POLYLUA_LUA_CPATH_54");

    const auto& paths = environment.paths();
    REQUIRE(paths.lua_rocks_version == "5.4");
    REQUIRE(paths.lua_path_variable == "TEST_POLYLUA_LUA_PATH_54");
    REQUIRE(paths.c_path_variable == "TEST_POLYLUA_LUA_CPATH_54");
    REQUIRE(paths.trees.size() >= 3);
    CHECK(paths.trees[0] == std::filesystem::absolute(explicit_tree).lexically_normal());
    CHECK(paths.trees[1] == std::filesystem::absolute(embedded_tree).lexically_normal());
    CHECK(paths.lua_path.find("share/lua/5.4/?.lua") != std::string::npos);
    CHECK(paths.lua_path.find("share/lua/5.4/?/init.lua") != std::string::npos);
#if defined(_WIN32)
    CHECK(paths.c_path.find("lib/lua/5.4/?.dll") != std::string::npos);
#elif defined(__APPLE__)
    CHECK(paths.c_path.find("lib/lua/5.4/?.dylib") != std::string::npos);
#else
    CHECK(paths.c_path.find("lib/lua/5.4/?.so") != std::string::npos);
#endif
}

TEST_CASE("LuaRocks target versions cannot escape the versioned tree")
{
    CHECK_THROWS_AS(
        polylua::runtime::packages::LuaRocksEnvironment::discover(
            std::filesystem::current_path(), "../5.4"),
        std::invalid_argument);
}

TEST_CASE("LuaRocks native-module ABI directories can be isolated")
{
    const std::filesystem::path tree =
        std::filesystem::temp_directory_path() / "polylua-runtime-abi-tree";
    const auto environment = polylua::runtime::packages::LuaRocksEnvironment::discover(
        {},
        "5.4",
        {tree},
        {},
        "TEST_POLYLUA_ABI_LUA_PATH",
        "TEST_POLYLUA_ABI_C_PATH",
        "share/lua",
        "lib/lua",
        "5.4-polylua-x64");

    CHECK(environment.paths().lua_path.find("share/lua/5.4/?.lua") != std::string::npos);
    CHECK(environment.paths().c_path.find("lib/lua/5.4-polylua-x64") != std::string::npos);

    CHECK_THROWS_AS(
        polylua::runtime::packages::LuaRocksEnvironment::discover(
            {}, "5.4", {}, {}, "TEST_LUA_PATH", "TEST_LUA_CPATH",
            "share/lua", "lib/lua", "../outside"),
        std::invalid_argument);
}
