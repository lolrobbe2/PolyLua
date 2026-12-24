#include "embedded_resources.hpp"

#include <array>

namespace polylua::runtime::packaging
{
namespace
{
constexpr std::array<EmbeddedResource, 0> resources{};
}

std::span<const EmbeddedResource> embedded_resources() noexcept
{
    return resources;
}

std::string_view embedded_resource_bundle_id() noexcept
{
    return "empty";
}

const EmbeddedResource* find_embedded_resource(std::string_view path) noexcept
{
    for (const EmbeddedResource& resource : embedded_resources())
    {
        if (resource.path == path)
            return &resource;
    }
    return nullptr;
}
} // namespace polylua::runtime::packaging
