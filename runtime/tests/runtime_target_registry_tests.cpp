#include <runtime/targets/runtime_target_registry.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <memory>
#include <sstream>
#include <stdexcept>

namespace
{
class TestTarget final : public polylua::runtime::targets::IRuntimeTarget
{
public:
    explicit TestTarget(std::string_view id)
        : metadata_{id, "test-adapter", "test-translator", "5.4"}
    {
    }

    const polylua::runtime::targets::RuntimeTargetMetadata& metadata() const noexcept override
    {
        return metadata_;
    }

    int run_file(
        const std::filesystem::path&,
        std::uint32_t,
        std::ostream&,
        std::ostream&) const override
    {
        return 17;
    }

private:
    polylua::runtime::targets::RuntimeTargetMetadata metadata_;
};
}

TEST_CASE("runtime target registry resolves adapter and translator targets")
{
    polylua::runtime::targets::RuntimeTargetRegistry registry;
    registry.register_target(std::make_unique<TestTarget>("test-5.4"));

    const auto* target = registry.find("test-5.4");
    REQUIRE(target != nullptr);
    CHECK(target->metadata().adapter_id == "test-adapter");
    CHECK(target->metadata().translator_id == "test-translator");
    CHECK(target->metadata().lua_rocks_version == "5.4");
    CHECK(registry.find("missing") == nullptr);
    CHECK(registry.all().size() == 1);
}

TEST_CASE("runtime target registry rejects duplicate target IDs")
{
    polylua::runtime::targets::RuntimeTargetRegistry registry;
    registry.register_target(std::make_unique<TestTarget>("duplicate"));

    CHECK_THROWS_AS(
        registry.register_target(std::make_unique<TestTarget>("duplicate")),
        std::invalid_argument);
}
