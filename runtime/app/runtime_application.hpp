#pragma once

namespace polylua::runtime::app
{
class RuntimeApplication final
{
public:
    [[nodiscard]] int run(int argc, char** argv);
};
} // namespace polylua::runtime::app
