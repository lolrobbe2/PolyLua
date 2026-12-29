#include <runtime/packages/rock_installer.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
struct TestZipEntry final
{
    std::string name;
    std::string contents;
};

void append_u16(std::vector<std::uint8_t>& output, std::uint16_t value)
{
    output.push_back(static_cast<std::uint8_t>(value & 0xffU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xffU));
}

void append_u32(std::vector<std::uint8_t>& output, std::uint32_t value)
{
    append_u16(output, static_cast<std::uint16_t>(value & 0xffffU));
    append_u16(output, static_cast<std::uint16_t>((value >> 16U) & 0xffffU));
}

[[nodiscard]] std::uint32_t crc32(std::string_view contents)
{
    std::uint32_t crc = 0xffffffffU;
    for (const unsigned char value : contents)
    {
        crc ^= value;
        for (unsigned int bit = 0; bit < 8U; ++bit)
        {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return ~crc;
}

[[nodiscard]] std::vector<std::uint8_t> make_stored_zip(
    const std::vector<TestZipEntry>& entries)
{
    std::vector<std::uint8_t> output;
    std::vector<std::uint8_t> central_directory;

    for (const TestZipEntry& entry : entries)
    {
        const std::uint32_t crc = crc32(entry.contents);
        const std::uint32_t size = static_cast<std::uint32_t>(entry.contents.size());
        const std::uint32_t local_offset = static_cast<std::uint32_t>(output.size());

        append_u32(output, 0x04034b50U);
        append_u16(output, 20U);
        append_u16(output, 0U);
        append_u16(output, 0U);
        append_u16(output, 0U);
        append_u16(output, 0U);
        append_u32(output, crc);
        append_u32(output, size);
        append_u32(output, size);
        append_u16(output, static_cast<std::uint16_t>(entry.name.size()));
        append_u16(output, 0U);
        output.insert(output.end(), entry.name.begin(), entry.name.end());
        output.insert(output.end(), entry.contents.begin(), entry.contents.end());

        append_u32(central_directory, 0x02014b50U);
        append_u16(central_directory, 20U);
        append_u16(central_directory, 20U);
        append_u16(central_directory, 0U);
        append_u16(central_directory, 0U);
        append_u16(central_directory, 0U);
        append_u16(central_directory, 0U);
        append_u32(central_directory, crc);
        append_u32(central_directory, size);
        append_u32(central_directory, size);
        append_u16(central_directory, static_cast<std::uint16_t>(entry.name.size()));
        append_u16(central_directory, 0U);
        append_u16(central_directory, 0U);
        append_u16(central_directory, 0U);
        append_u16(central_directory, 0U);
        append_u32(central_directory, 0U);
        append_u32(central_directory, local_offset);
        central_directory.insert(
            central_directory.end(), entry.name.begin(), entry.name.end());
    }

    const std::uint32_t central_offset = static_cast<std::uint32_t>(output.size());
    output.insert(output.end(), central_directory.begin(), central_directory.end());

    append_u32(output, 0x06054b50U);
    append_u16(output, 0U);
    append_u16(output, 0U);
    append_u16(output, static_cast<std::uint16_t>(entries.size()));
    append_u16(output, static_cast<std::uint16_t>(entries.size()));
    append_u32(output, static_cast<std::uint32_t>(central_directory.size()));
    append_u32(output, central_offset);
    append_u16(output, 0U);

    return output;
}

class TemporaryDirectory final
{
public:
    TemporaryDirectory()
    {
        static unsigned int sequence = 0;
        path_ = std::filesystem::temp_directory_path() /
            ("polylua-rock-installer-test-" + std::to_string(++sequence));
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
    }

    ~TemporaryDirectory()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    [[nodiscard]] const std::filesystem::path& path() const noexcept
    {
        return path_;
    }

private:
    std::filesystem::path path_;
};

[[nodiscard]] std::filesystem::path write_archive(
    const std::filesystem::path& directory,
    std::string_view dependencies = "dependencies = {}\n",
    std::string_view module_path = "lua/tiny.lua")
{
    const std::string rockspec =
        "package = \"tiny\"\n"
        "version = \"1.0-1\"\n" + std::string(dependencies);

    const std::vector<TestZipEntry> entries{
        {"tiny-1.0-1.rockspec", rockspec},
        {"rock_manifest", "return { repository = {}, modules = {} }\n"},
        {std::string(module_path), "return { value = 42 }\n"}};

    const std::vector<std::uint8_t> archive = make_stored_zip(entries);
    const std::filesystem::path path = directory / "tiny-1.0-1.all.rock";
    std::ofstream output(path, std::ios::binary);
    output.write(
        reinterpret_cast<const char*>(archive.data()),
        static_cast<std::streamsize>(archive.size()));
    output.close();
    REQUIRE(output.good());
    return path;
}
} // namespace

TEST_CASE("Pure-Lua all.rock archives install into a conventional LuaRocks tree")
{
    TemporaryDirectory temporary;
    const std::filesystem::path archive = write_archive(temporary.path());
    const std::filesystem::path tree = temporary.path() / ".luarocks";

    const polylua::runtime::packages::RockInstallResult result =
        polylua::runtime::packages::RockInstaller::install_all_rock(
            archive, tree, "5.0");

    CHECK(result.package == "tiny");
    CHECK(result.version == "1.0-1");
    CHECK(result.files_installed == 3);
    CHECK(std::filesystem::exists(tree / "share/lua/5.0/tiny.lua"));
    CHECK(std::filesystem::exists(
        tree / "lib/luarocks/rocks-5.0/tiny/1.0-1/tiny-1.0-1.rockspec"));
    CHECK(std::filesystem::exists(
        tree / "lib/luarocks/rocks-5.0/tiny/1.0-1/rock_manifest"));
}

TEST_CASE("Rock installer rejects dependencies it cannot resolve")
{
    TemporaryDirectory temporary;
    const std::filesystem::path archive = write_archive(
        temporary.path(), "dependencies = { \"lua >= 5.0\" }\n");
    const std::filesystem::path tree = temporary.path() / ".luarocks";

    CHECK_THROWS_AS(
        polylua::runtime::packages::RockInstaller::install_all_rock(
            archive, tree, "5.0"),
        std::runtime_error);
    CHECK_FALSE(std::filesystem::exists(tree / "share/lua/5.0/tiny.lua"));
}

TEST_CASE("Rock installer rejects archive path traversal")
{
    TemporaryDirectory temporary;
    const std::filesystem::path archive = write_archive(
        temporary.path(), "dependencies = {}\n", "lua/../escape.lua");
    const std::filesystem::path tree = temporary.path() / ".luarocks";

    CHECK_THROWS_AS(
        polylua::runtime::packages::RockInstaller::install_all_rock(
            archive, tree, "5.0"),
        std::runtime_error);
    CHECK_FALSE(std::filesystem::exists(temporary.path() / "escape.lua"));
}

TEST_CASE("Rock installer does not overwrite an installed package version")
{
    TemporaryDirectory temporary;
    const std::filesystem::path archive = write_archive(temporary.path());
    const std::filesystem::path tree = temporary.path() / ".luarocks";

    (void)polylua::runtime::packages::RockInstaller::install_all_rock(
        archive, tree, "5.0");

    CHECK_THROWS_AS(
        polylua::runtime::packages::RockInstaller::install_all_rock(
            archive, tree, "5.0"),
        std::runtime_error);
}

TEST_CASE("Rock installer rejects native modules in an all.rock")
{
    TemporaryDirectory temporary;
    const std::string rockspec =
        "package = \"tiny\"\n"
        "version = \"1.0-1\"\n"
        "dependencies = {}\n";
    const std::vector<TestZipEntry> entries{
        {"tiny-1.0-1.rockspec", rockspec},
        {"rock_manifest", "return { repository = {}, modules = {} }\n"},
        {"lua/tiny.lua", "return {}\n"},
        {"lib/tiny.so", "not really a shared library"}};
    const std::vector<std::uint8_t> archive_bytes = make_stored_zip(entries);
    const std::filesystem::path archive = temporary.path() / "tiny-1.0-1.all.rock";
    std::ofstream output(archive, std::ios::binary);
    output.write(
        reinterpret_cast<const char*>(archive_bytes.data()),
        static_cast<std::streamsize>(archive_bytes.size()));
    output.close();
    REQUIRE(output.good());

    CHECK_THROWS_AS(
        polylua::runtime::packages::RockInstaller::install_all_rock(
            archive, temporary.path() / ".luarocks", "5.0"),
        std::runtime_error);
}

TEST_CASE("Rock installer rejects source-rock archives")
{
    TemporaryDirectory temporary;
    const std::filesystem::path archive = write_archive(temporary.path());
    const std::filesystem::path source_archive =
        temporary.path() / "tiny-1.0-1.src.rock";
    std::filesystem::rename(archive, source_archive);

    CHECK_THROWS_AS(
        polylua::runtime::packages::RockInstaller::install_all_rock(
            source_archive, temporary.path() / ".luarocks", "5.0"),
        std::invalid_argument);
}
