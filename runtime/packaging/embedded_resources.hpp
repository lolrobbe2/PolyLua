#pragma once

#include <cstddef>
#include <filesystem>
#include <span>
#include <string_view>

namespace polylua::runtime::packaging
{
struct EmbeddedResource final
{
    // Resource paths are relative to the embedded resource root and use '/'.
    std::string_view path;
    const unsigned char* data = nullptr;
    std::size_t size = 0;
};

[[nodiscard]] std::span<const EmbeddedResource> embedded_resources() noexcept;
[[nodiscard]] std::string_view embedded_resource_bundle_id() noexcept;
[[nodiscard]] const EmbeddedResource* find_embedded_resource(
    std::string_view path) noexcept;

// Returns an empty path when the executable contains no resources. Resource
// paths are validated and written below destination_root without allowing '..'
// or absolute paths to escape the extraction directory.
[[nodiscard]] std::filesystem::path materialize_embedded_resources(
    const std::filesystem::path& destination_root);

// Platform cache location, overridable through POLYLUA_RESOURCE_CACHE.
[[nodiscard]] std::filesystem::path default_resource_cache_directory();
} // namespace polylua::runtime::packaging
