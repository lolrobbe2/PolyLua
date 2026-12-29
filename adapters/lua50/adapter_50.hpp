#pragma once
#include <core/polylua.hpp>
#include <core/lua50.hpp>
#include <asmjit/core.h>
#include <unordered_map>
#include <functional>
#include <mutex>

namespace polylua {
class Lua50Host final : public ILuaHost
{
public:
    static Lua50Host* from_state(lua50::lua_State* state) noexcept;
    void*             native_state() noexcept;
    Lua50Host(uint32_t threshold = 100,TargetArch arch = TargetArch::Host);
    ~Lua50Host() override;

    LuaVersion version() const noexcept override;
    BytecodeChunk get_bytecode(std::string_view code) override;
    BytecodeChunk get_bytecode(std::string_view code, std::string* out_error = nullptr);
    BytecodeChunk get_bytecode(const lua50::Proto* proto, std::string* out_error = nullptr);
    void          on_proto_destroy(const lua50::Proto* proto);
    const RuntimeShim& runtime_shim() const noexcept
    {
        return m_shim;
    }

    CompiledLuaFn on_function_entry(lua50::lua_State* L, lua50::Proto* proto);
    CompiledLuaFn find_compiled_function(const lua50::Proto* proto) noexcept;
    CompiledLuaFn find_cached_compiled_function(const lua50::Proto* proto) noexcept;

    void cache_compiled_function(const lua50::Proto* proto, CompiledLuaFn function) noexcept;

    void invalidate_compiled_function(const lua50::Proto* proto) noexcept;

    const std::string& last_jit_error() const noexcept;
    std::size_t   jit_compilation_count() const noexcept;

    using DebugInstructionCallback = std::function<void(lua50::lua_State*, int)>;

    void set_debug_instruction_callback(DebugInstructionCallback callback);

    bool debug_instruction_callback_enabled() const noexcept;

    void dispatch_debug_instruction(lua50::lua_State* state, int pc);

    private:
    lua50::lua_State*                                      L_ = nullptr;
    asmjit::JitRuntime                                     m_runtime;
    std::unique_ptr<IBytecodeTranslator>                   p_translator;
    std::unordered_map<const lua50::Proto*, JitEntry>      m_registry;
    RuntimeShim                                            m_shim{};
    uint32_t                                               m_jit_threshold;
    std::size_t                                            m_jit_compilation_count = 0;
    std::string                                            m_last_jit_error;

    static constexpr std::size_t CompiledFunctionCacheCapacity = 16;

    struct CompiledFunctionCacheEntry
    {
        const lua50::Proto* proto       = nullptr;
        CompiledLuaFn       function    = nullptr;
        std::uint64_t       usage_count = 0;
    };

    std::array<CompiledFunctionCacheEntry, CompiledFunctionCacheCapacity>
        m_compiled_function_cache{};

    mutable std::mutex       m_debug_callback_mutex;
    DebugInstructionCallback m_debug_instruction_callback;
};
}