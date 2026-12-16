// translator/lua50_x64_translator.hpp
#pragma once
#include <translator/translator_base.hpp>

namespace polylua {

class Lua50X64Translator final : public AsmJitTranslatorBase
{
public:
    LuaVersion source_version() const noexcept override
    {
        return LuaVersion::Lua50;
    }
    TargetArch target_arch() const noexcept override
    {
        return TargetArch::X64;
    }

    CompiledLuaFn compile_jit(const BytecodeChunk& chunk,
                              std::string*         out_error = nullptr) override;
};

} // namespace polylua
