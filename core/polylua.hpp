#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace polylua {

enum class LuaVersion : uint8_t
{
    Lua50 = 50,
    Lua51 = 51,
    Lua54 = 54
};

enum class TargetArch : uint8_t
{
    Host  = 0,
    X64   = 1,
    ARM64 = 2
};

// Raw bytecode + constants extracted by any ILuaHost
using LuaConstant = std::variant<std::monostate, bool, double, std::string>;

struct BytecodeChunk
{
    LuaVersion               version    = LuaVersion::Lua50;
    int                      max_stack  = 0;
    int                      num_params = 0;
    std::vector<uint32_t>    code;
    std::vector<LuaConstant> constants;
};

// Host VM callbacks invoked by generated machine code
struct RuntimeShim
{
    double (*get_num)(void* L, void* ci, int reg)               = nullptr;
    void (*set_num)(void* L, void* ci, int reg, double val)     = nullptr;
    void (*move)(void* L, void* ci, int dst, int src)           = nullptr;
    void (*ret)(void* L, void* ci, int first_reg, int nresults) = nullptr;
};

using CompiledLuaFn = void (*)(void* L, const RuntimeShim* shim, void* ci);

// 1. Common Translator Interface (implemented per Version + Architecture)
class IBytecodeTranslator
{
public:
    virtual ~IBytecodeTranslator() = default;

    virtual LuaVersion source_version() const noexcept = 0;
    virtual TargetArch target_arch() const noexcept    = 0;

    virtual CompiledLuaFn compile_jit(const BytecodeChunk& chunk,
                                      std::string*         out_error = nullptr) = 0;
    virtual void          release_jit(CompiledLuaFn fn)                         = 0;
};

// 2. Host VM Interface
class ILuaHost
{
public:
    virtual ~ILuaHost()                                       = default;
    virtual LuaVersion    version() const noexcept            = 0;
    virtual BytecodeChunk get_bytecode(std::string_view code) = 0;
};

// Factories
std::unique_ptr<ILuaHost>            create_host(LuaVersion version);
std::unique_ptr<IBytecodeTranslator> create_translator(LuaVersion version,
                                                       TargetArch arch = TargetArch::Host);

} // namespace polylua
