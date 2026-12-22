#include <adapters/lua50/adapter_50.hpp>
#include <translator/lua50/lua50_x86_translator.hpp>

namespace polylua {
namespace {

TargetArch resolve_host_arch()
{
#if defined(_M_X64) || defined(__x86_64__)
    return TargetArch::X64;
#elif defined(_M_ARM64) || defined(__aarch64__)
    return TargetArch::ARM64;
#else
    return TargetArch::Host;
#endif
}
} // namespace
std::unique_ptr<ILuaHost> create_host(LuaVersion version, uint32_t threshold)
{
    if (version == LuaVersion::Lua50) {
        return std::make_unique<Lua50Host>(threshold);
    }
    return nullptr;
}
std::unique_ptr<IBytecodeTranslator>
create_translator(LuaVersion version, asmjit::JitRuntime& runtime, TargetArch arch)
{
    if (arch == TargetArch::Host) {
        arch = resolve_host_arch();
    }

    switch (version) {
    case LuaVersion::Lua50:
        if (arch == TargetArch::X64) {
            return std::make_unique<Lua50X64Translator>(runtime);
        }
        // Future: if (arch == TargetArch::ARM64) return std::make_unique<Lua50ARM64Translator>();
        break;
    default:
        break;
    }

    return nullptr;
}
} // namespace polylua