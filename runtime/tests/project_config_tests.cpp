#include <runtime/project/project_config.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace
{
class TemporaryProjectDirectory final
{
public:
    TemporaryProjectDirectory()
        : path_(std::filesystem::temp_directory_path() / "polylua-project-config-tests")
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
        std::filesystem::create_directories(path_);
    }

    ~TemporaryProjectDirectory()
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept { return path_; }

private:
    std::filesystem::path path_;
};

void write_file(const std::filesystem::path& path, const std::string& content)
{
    std::ofstream output(path, std::ios::binary);
    output << content;
    output.close();
    if (!output)
        throw std::runtime_error("Failed to write temporary test file");
}
}

TEST_CASE("Project configuration loads target, entry point, debugger and package settings")
{
    TemporaryProjectDirectory temporary;
    const std::filesystem::path config_file = temporary.path() / "polylua.project.json";
    write_file(config_file, R"json({
        "name": "MyGame",
        "version": "1.2.0",
        "runtime": { "target": "lua54-jit" },
        "entry": { "file": "src/main.lua", "mode": "call-main", "function": "start" },
        "debug": { "enabled": true, "host": "127.0.0.1", "port": 4812 },
        "packages": { "luarocks": true, "rocksTrees": ["vendor/rocks"] },
        "paths": { "source": ["src", "lib"] }
    })json");

    const polylua::runtime::project::ProjectConfig config =
        polylua::runtime::project::ProjectConfig::load(config_file);

    CHECK(config.name == "MyGame");
    CHECK(config.version == "1.2.0");
    CHECK(config.runtime_target == "lua54-jit");
    CHECK(config.entry.file == std::filesystem::path("src/main.lua"));
    CHECK(config.entry.mode == polylua::runtime::project::EntryPointMode::CallMain);
    CHECK(config.entry.function == "start");
    CHECK(config.debug.enabled);
    CHECK(config.debug.host == "127.0.0.1");
    CHECK(config.debug.port == 4812);
    CHECK(config.packages.luarocks);
    REQUIRE(config.packages.rocks_trees.size() == 1);
    CHECK(config.packages.rocks_trees[0] == std::filesystem::path("vendor/rocks"));
    REQUIRE(config.source_paths.size() == 2);
    CHECK(config.source_paths[0] == std::filesystem::path("src"));
    CHECK(config.source_paths[1] == std::filesystem::path("lib"));
}

TEST_CASE("Project configuration rejects entry and source paths that escape the project")
{
    TemporaryProjectDirectory temporary;
    const std::filesystem::path config_file = temporary.path() / "polylua.project.json";

    write_file(config_file, R"json({ "entry": { "file": "../outside.lua" } })json");
    CHECK_THROWS_AS(
        polylua::runtime::project::ProjectConfig::load(config_file),
        std::invalid_argument);

    write_file(config_file, R"json({ "paths": { "source": ["src/../../outside"] } })json");
    CHECK_THROWS_AS(
        polylua::runtime::project::ProjectConfig::load(config_file),
        std::invalid_argument);
}

TEST_CASE("Project configuration validates entry modes and debug ports")
{
    TemporaryProjectDirectory temporary;
    const std::filesystem::path config_file = temporary.path() / "polylua.project.json";

    write_file(config_file, R"json({ "entry": { "mode": "execute-something" } })json");
    CHECK_THROWS_AS(
        polylua::runtime::project::ProjectConfig::load(config_file),
        std::invalid_argument);

    write_file(config_file, R"json({ "debug": { "port": 70000 } })json");
    CHECK_THROWS_AS(
        polylua::runtime::project::ProjectConfig::load(config_file),
        std::invalid_argument);
}
