#pragma once

#include "project_config.hpp"

#include <filesystem>
#include <optional>

namespace polylua::runtime::project
{
inline constexpr const char* project_file_name = "polylua.project.json";

struct ProjectLocation final
{
    std::filesystem::path root_directory;
    std::filesystem::path config_file;
    bool implicit_main = false;
};

struct LoadedProject final
{
    ProjectLocation location;
    ProjectConfig config;
};

class ProjectLoader final
{
public:
    // Searches upward for an explicit project file first. If none exists,
    // searches upward for a main.lua and creates an implicit call-main project.
    [[nodiscard]] static std::optional<ProjectLocation> discover(
        const std::filesystem::path& starting_path);

    [[nodiscard]] static std::optional<LoadedProject> load(
        const std::filesystem::path& starting_path);
};
} // namespace polylua::runtime::project
