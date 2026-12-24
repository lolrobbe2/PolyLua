#include <runtime/project/project_discovery.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <string>

namespace
{
class TemporaryProjectDirectory final
{
public:
    TemporaryProjectDirectory()
        : path_(std::filesystem::temp_directory_path() / "polylua-project-discovery-tests")
    {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
        std::filesystem::create_directories(path_ / "src" / "nested");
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
}
}

TEST_CASE("Project discovery finds an explicit project file from a nested source directory")
{
    TemporaryProjectDirectory temporary;
    write_file(temporary.path() / "polylua.project.json", R"json({"name":"Explicit"})json");
    write_file(temporary.path() / "main.lua", "function main() end\n");

    const auto loaded = polylua::runtime::project::ProjectLoader::load(
        temporary.path() / "src" / "nested");

    REQUIRE(loaded.has_value());
    CHECK_FALSE(loaded->location.implicit_main);
    CHECK(loaded->location.root_directory == temporary.path());
    CHECK(loaded->config.name == "Explicit");
}

TEST_CASE("Project discovery creates an implicit call-main project around main.lua")
{
    TemporaryProjectDirectory temporary;
    write_file(temporary.path() / "main.lua", "function main() end\n");

    const auto loaded = polylua::runtime::project::ProjectLoader::load(
        temporary.path() / "src" / "nested");

    REQUIRE(loaded.has_value());
    CHECK(loaded->location.implicit_main);
    CHECK(loaded->config.entry.file == std::filesystem::path("main.lua"));
    CHECK(loaded->config.entry.mode == polylua::runtime::project::EntryPointMode::CallMain);
    CHECK(loaded->config.entry.function == "main");
}

TEST_CASE("Project discovery does not invent a project when no marker or main.lua exists")
{
    TemporaryProjectDirectory temporary;
    CHECK_FALSE(polylua::runtime::project::ProjectLoader::discover(
        temporary.path() / "src" / "nested").has_value());
}
