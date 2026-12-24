#include "embedded_resources.hpp"

#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <string>
#include <system_error>

namespace polylua::runtime::packaging
{
namespace
{
[[nodiscard]] std::string environment_value(const char* name)
{
    const char* const value = std::getenv(name);
    return value == nullptr ? std::string{} : std::string(value);
}

[[nodiscard]] bool path_is_within(
    const std::filesystem::path& root,
    const std::filesystem::path& candidate)
{
    auto root_iterator = root.begin();
    auto candidate_iterator = candidate.begin();
    for (; root_iterator != root.end(); ++root_iterator, ++candidate_iterator)
    {
        if (candidate_iterator == candidate.end() || *root_iterator != *candidate_iterator)
            return false;
    }
    return true;
}

[[nodiscard]] std::filesystem::path checked_relative_path(std::string_view resource_path)
{
    if (resource_path.empty())
        throw std::runtime_error("Embedded resource has an empty path");

    const std::filesystem::path relative{std::string(resource_path)};
    if (relative.is_absolute() || relative.has_root_name() || relative.has_root_directory())
        throw std::runtime_error("Embedded resource path must be relative: " + std::string(resource_path));

    for (const std::filesystem::path& component : relative)
    {
        if (component == ".." || component == ".")
            throw std::runtime_error("Embedded resource path contains an invalid component: " +
                                     std::string(resource_path));
    }

    return relative;
}

void write_resource(
    const std::filesystem::path& root,
    const EmbeddedResource& resource)
{
    const std::filesystem::path relative = checked_relative_path(resource.path);
    const std::filesystem::path output_path = (root / relative).lexically_normal();

    if (resource.size != 0 && resource.data == nullptr)
        throw std::runtime_error("Embedded resource has a null data pointer: " +
                                 std::string(resource.path));

    std::error_code error;
    if (!output_path.parent_path().empty())
    {
        std::filesystem::create_directories(output_path.parent_path(), error);
        if (error)
            throw std::runtime_error("Unable to create embedded resource directory: " +
                                     error.message());
    }

    const std::filesystem::path canonical_root =
        std::filesystem::weakly_canonical(root, error);
    if (error)
        throw std::runtime_error("Unable to resolve embedded resource root: " + error.message());

    const std::filesystem::path canonical_parent =
        std::filesystem::weakly_canonical(output_path.parent_path(), error);
    if (error || !path_is_within(canonical_root, canonical_parent))
        throw std::runtime_error("Embedded resource path escaped its destination root: " +
                                 std::string(resource.path));

    const std::filesystem::file_status existing_status =
        std::filesystem::symlink_status(output_path, error);
    if (!error && std::filesystem::is_symlink(existing_status))
        throw std::runtime_error("Refusing to overwrite an embedded-resource symlink: " +
                                 output_path.string());
    error.clear();

    std::ofstream output(output_path, std::ios::binary | std::ios::trunc);
    if (!output)
        throw std::runtime_error("Unable to materialize embedded resource: " +
                                 output_path.string());

    if (resource.size != 0)
    {
        output.write(
            reinterpret_cast<const char*>(resource.data),
            static_cast<std::streamsize>(resource.size));
    }
    output.close();
    if (!output)
        throw std::runtime_error("Failed while writing embedded resource: " +
                                 output_path.string());
}
} // namespace

std::filesystem::path default_resource_cache_directory()
{
    const std::string configured = environment_value("POLYLUA_RESOURCE_CACHE");
    if (!configured.empty())
        return std::filesystem::path(configured) / "polylua";

#if defined(_WIN32)
    std::string base = environment_value("LOCALAPPDATA");
    if (base.empty())
        base = environment_value("TEMP");
    if (base.empty())
        return std::filesystem::temp_directory_path() / "polylua";
    return std::filesystem::path(base) / "PolyLua" / "cache";
#elif defined(__APPLE__)
    const std::string home = environment_value("HOME");
    if (!home.empty())
        return std::filesystem::path(home) / "Library" / "Caches" / "PolyLua";
    return std::filesystem::temp_directory_path() / "polylua";
#else
    const std::string xdg_cache = environment_value("XDG_CACHE_HOME");
    if (!xdg_cache.empty())
        return std::filesystem::path(xdg_cache) / "polylua";
    const std::string home = environment_value("HOME");
    if (!home.empty())
        return std::filesystem::path(home) / ".cache" / "polylua";
    return std::filesystem::temp_directory_path() / "polylua";
#endif
}

std::filesystem::path materialize_embedded_resources(
    const std::filesystem::path& destination_root)
{
    const std::span<const EmbeddedResource> resources = embedded_resources();
    if (resources.empty())
        return {};
    if (destination_root.empty())
        throw std::invalid_argument("Embedded resource destination cannot be empty");

    std::error_code error;
    std::filesystem::create_directories(destination_root, error);
    if (error)
        throw std::runtime_error("Unable to create embedded resource root: " + error.message());

    for (const EmbeddedResource& resource : resources)
        write_resource(destination_root, resource);

    return destination_root;
}
} // namespace polylua::runtime::packaging
