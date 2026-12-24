#include "app/runtime_application.hpp"

int main(int argc, char** argv)
{
    polylua::runtime::app::RuntimeApplication application;
    return application.run(argc, argv);
}
