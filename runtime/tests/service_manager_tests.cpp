#include <runtime/services/service_manager.hpp>

#include <catch2/catch_test_macros.hpp>

#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

namespace
{
class TestService final : public polylua::runtime::services::IManagedService
{
public:
    TestService(std::string_view service_name, std::vector<int>& events, int marker, bool fail = false)
        : name_(service_name), events_(events), marker_(marker), fail_(fail)
    {
    }

    std::string_view name() const noexcept override { return name_; }

    void start() override
    {
        running_ = true;
        events_.push_back(marker_);
        if (fail_)
            throw std::runtime_error("expected test failure");
    }

    void stop() noexcept override
    {
        if (running_)
        {
            running_ = false;
            events_.push_back(-marker_);
        }
    }

    bool is_running() const noexcept override { return running_; }

private:
    std::string_view name_;
    std::vector<int>& events_;
    int marker_;
    bool fail_;
    bool running_ = false;
};
}

TEST_CASE("service manager starts in order and stops in reverse order")
{
    std::vector<int> events;
    polylua::runtime::services::ServiceManager manager;
    manager.add(std::make_unique<TestService>("first", events, 1));
    manager.add(std::make_unique<TestService>("second", events, 2));

    manager.start_all();
    CHECK(manager.any_running());
    manager.stop_all();
    CHECK_FALSE(manager.any_running());
    CHECK(events == (std::vector<int>{1, 2, -2, -1}));
}

TEST_CASE("service manager rolls back earlier services when startup fails")
{
    std::vector<int> events;
    polylua::runtime::services::ServiceManager manager;
    manager.add(std::make_unique<TestService>("first", events, 1));
    manager.add(std::make_unique<TestService>("failing", events, 2, true));

    CHECK_THROWS(manager.start_all());
    CHECK_FALSE(manager.any_running());
    CHECK(events == (std::vector<int>{1, 2, -2, -1}));
}
