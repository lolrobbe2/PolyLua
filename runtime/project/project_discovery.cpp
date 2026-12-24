#include "project_discovery.hpp"

#include <system_error>
#include <utility>

namespace polylua::runtime::project
{
namespace
{
[[nodiscard]] bool is_regular_file_path(const std::filesystem::path& path) noexcept
{
    std::error_code error;
    return std::filesystem::is_regular_file(path, error) && !error;
}

[[nodiscard]] std::filesystem::path starting_directory(const std::filesystem::path& path)
{
    if (path.empty())
        return std::filesystem::current_path();

    std::error_code error;
    if (std::filesystem::is_directory(path, error) && !error)
        return std::filesystem::absolute(path).lexically_normal();

    if (path.filename() == project_file_name || path.filename() == "main.lua" || path.has_extension())
        return std::filesystem::absolute(path.parent_path().empty() ? "." : path.parent_path()).lexically_normal();

    return std::filesystem::absolute(path).lexically_normal();
}

template <typename Callback>
[[nodiscard]] bool walk_ancestors(std::filesystem::path directory, Callback&& callback)
{
    while (!directory.empty())
    {
        if (callback(directory))
            return true;
        const std::filesystem::path parent = directory.parent_path();
        if (parent == directory)
            break;
        directory = parent;
    }
    return false;
}
} // namespace

std::optional<ProjectLocation> ProjectLoader::discover(
    const std::filesystem::path& starting_path)
{
    const std::filesystem::path start = starting_directory(starting_path);
    std::optional<ProjectLocation> result;

    // Explicit project files anywhere above the starting point take precedence
    // over implicit main.lua discovery.
    (void)walk_ancestors(start, [&](const std::filesystem::path& directory)
    {
        const std::filesystem::path config = directory / project_file_name;
        if (!is_regular_file_path(config))
            return false;
        result = ProjectLocation{directory, config, false};
        return true;
    });
    if (result.has_value())
        return result;

    (void)walk_ancestors(start, [&](const std::filesystem::path& directory)
    {
        if (!is_regular_file_path(directory / "main.lua"))
            return false;
        result = ProjectLocation{directory, {}, true};
        return true;
    });
    return result;
}

std::optional<LoadedProject> ProjectLoader::load(
    const std::filesystem::path& starting_path)
{
    const std::optional<ProjectLocation> location = discover(starting_path);
    if (!location.has_value())
        return std::nullopt;

    ProjectConfig config = location->implicit_main
        ? ProjectConfig::implicit(location->root_directory)
        : ProjectConfig::load(location->config_file);
    return LoadedProject{*location, std::move(config)};
}
} // namespace polylua::runtime::project
