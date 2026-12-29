#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <cstddef>
#include <string_view>
#include <variant>
#include <vector>
#include <asmjit/core.h>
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
using LuaConstant = std::variant<std::monostate, bool, int64_t, double, std::string>;
struct BytecodeChunk
{
    LuaVersion               version    = LuaVersion::Lua50;
    int                      max_stack  = 0;
    int                      num_params = 0;
    std::vector<uint32_t>    code;
    std::vector<LuaConstant> constants;
    std::vector<uint8_t>     prototype_upvalue_counts;
};

// Host VM callbacks invoked by generated machine code
// Host VM values and operand representation

enum class RuntimeOperandKind : uint32_t
{
    Invalid,
    Register,
    Constant
};

enum class RuntimeNumberKind : uint32_t
{
    NotNumber,
    Integer,
    Float
};

enum class RuntimeCompareOp : uint32_t
{
    Equal,
    Less,
    LessEqual
};

struct RuntimeOperand
{
    RuntimeOperandKind kind  = RuntimeOperandKind::Invalid;
    uint32_t           index = 0;
};

struct RuntimeShim
{
    // Register operations
    void (*move)(void* L, void* frame, int dst, int src) = nullptr;

    void (*load_constant)(void* L, void* frame, int dst, int constant_index) = nullptr;

    void (*set_boolean)(void* L, void* frame, int reg, int value) = nullptr;

    void (*set_nil_range)(void* L, void* frame, int first, int last) = nullptr;

    double (*get_num)(void* L, void* frame, int reg)                 = nullptr;

    void (*set_num)(void* L, void* frame, int reg, double value) = nullptr;
    // Numeric register access
    RuntimeNumberKind (*get_number_kind)(void* L, void* frame, int reg) = nullptr;

    int64_t (*get_integer)(void* L, void* frame, int reg) = nullptr;

    double (*get_float)(void* L, void* frame, int reg) = nullptr;

    void (*set_integer)(void* L, void* frame, int reg, int64_t value) = nullptr;

    void (*set_float)(void* L, void* frame, int reg, double value) = nullptr;

    // Comparisons
    int (*compare)(void* L, void* frame, RuntimeCompareOp op, RuntimeOperandKind lhs_kind,
                   uint32_t lhs, RuntimeOperandKind rhs_kind, uint32_t rhs) = nullptr;

    int (*is_truthy)(void* L, void* frame, int reg) = nullptr;

    // Upvalues
    void (*get_upvalue)(void* L, void* frame, int dst, int index) = nullptr;

    void (*set_upvalue)(void* L, void* frame, int src, int index) = nullptr;

    void (*close_upvalues)(void* L, void* frame, int first_reg) = nullptr;
    // Globals
    void (*get_global)(void*, void*, int dst, int constant_index) = nullptr;
    void (*set_global)(void*, void*, int src, int constant_index) = nullptr;

    // Tables
    void (*get_table)(void*, void*, int dst, int table_reg, RuntimeOperandKind key_kind,
                      uint32_t key_index) = nullptr;

    void (*set_table)(void*, void*, int table_reg, RuntimeOperandKind key_kind, uint32_t key_index,
                      RuntimeOperandKind value_kind, uint32_t value_index) = nullptr;

    void (*new_table)(void*, void*, int dst, int array_size_hint, int hash_size_hint) = nullptr;

    void (*self)(void*, void*, int dst, int object_reg, RuntimeOperandKind key_kind,
                 uint32_t key_index) = nullptr;

    void (*concat)(void*, void*, int dst, int first_reg, int last_reg) = nullptr;

    // Function calls
    int (*call)(void* L, void* frame, int base, int b, int c, int next_pc) = nullptr;

    void* (*tail_call)(void*, void*, int base, int b, int c, int next_pc) = nullptr;

    void* (*ret)(void*, void*, int first_reg, int nresults, int next_pc) = nullptr;
    void (*save_pc)(void* L, void* frame, int next_pc)                   = nullptr;

    // Loop operations. Return 1 when the branch condition is true.
    int (*for_loop)(void*, void*, int base)         = nullptr;
    int (*tfor_loop)(void*, void*, int base, int c) = nullptr;
    int (*tfor_prep)(void*, void*, int base)        = nullptr;

    // Table construction
    void (*set_list)(void*, void*, int table_reg, int bx, int open) = nullptr;

    // Closure creation
    void (*create_closure)(void*, void*, int dst, int prototype_index, int pc) = nullptr;

    // Debugging checkpoints. The callback runs on the Lua VM thread.
    // Return non-zero only when execution must unwind because a Lua hook yielded.
    int (*debug_check)(void* L, void* frame, int current_pc) = nullptr;

    // Set before the VM starts and cleared after the VM has stopped.
    // Do not modify this field concurrently with generated code.
    std::uint8_t debug_enabled = 0;
};

/* this represents a AsmJit compiled lua function */

using CompiledLuaFn = void* (*)(void* L, const void* shim, void* ci);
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
struct JitEntry
{
    uint32_t      call_count            = 0;
    CompiledLuaFn function              = nullptr;
    bool          compilation_attempted = false;
};
// 2. Host VM Interface
class ILuaHost
{
public:
    virtual ~ILuaHost()                                       = default;
    virtual LuaVersion    version() const noexcept            = 0;
    virtual BytecodeChunk get_bytecode(std::string_view code) = 0;
    virtual void*         native_state() noexcept             = 0;
};

// Factories
std::unique_ptr<ILuaHost>            create_host(LuaVersion version, uint32_t threshold = 100);
std::unique_ptr<IBytecodeTranslator>
create_translator(LuaVersion version,asmjit::JitRuntime& runtime,
                                                       TargetArch arch = TargetArch::Host);

} // namespace polylua
