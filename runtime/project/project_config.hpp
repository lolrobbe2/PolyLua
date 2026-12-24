#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace polylua::runtime::project
{
enum class EntryPointMode
{
    Chunk,
    CallMain
};

struct ProjectEntryPoint final
{
    std::filesystem::path file = "main.lua";
    EntryPointMode mode = EntryPointMode::CallMain;
    std::string function = "main";
};

struct ProjectDebugSettings final
{
    bool enabled = true;
    std::string host = "127.0.0.1";
    std::uint16_t port = 4711;
};

struct ProjectPackageSettings final
{
    bool luarocks = true;
    std::vector<std::filesystem::path> rocks_trees;
};

struct ProjectConfig final
{
    std::string name;
    std::string version = "1.0.0";
    std::string runtime_target = "lua50-x64";
    ProjectEntryPoint entry;
    ProjectDebugSettings debug;
    ProjectPackageSettings packages;
    std::vector<std::filesystem::path> source_paths{"src"};

    [[nodiscard]] static ProjectConfig load(const std::filesystem::path& file);
    [[nodiscard]] static ProjectConfig implicit(const std::filesystem::path& root);
};
} // namespace polylua::runtime::project
