#include <translator/lua50/lua50_x86_translator.hpp>
#include <core/lua50.hpp>
namespace polylua {

CompiledLuaFn Lua50X64Translator::compile_jit(const BytecodeChunk& chunk, std::string* out_error)
{
    using namespace asmjit;

    if (chunk.version != LuaVersion::Lua50) {
        if (out_error)
            *out_error = "Lua50X64Translator received non-Lua50 bytecode";
        return nullptr;
    }

    CodeHolder code;
    if (Error err = code.init(rt_.environment()); err != kErrorOk) {
        if (out_error)
            *out_error = stringify_error(err);
        return nullptr;
    }

    x86::Compiler cc(&code);
    cc.add_func(FuncSignature::build<void, void*, const RuntimeShim*, void*>());
    using lua50::OpCode;
    for (size_t pc = 0; pc < chunk.code.size(); ++pc) {
        lua50::Instruction inst = chunk.code[pc];
        lua50::OpCode      op   = lua50::get_opcode(inst);

        switch (op) {
        case lua50::OP_MOVE:
        case lua50::OP_LOADK:
        case lua50::OP_LOADBOOL:
        case lua50::OP_LOADNIL:
        case lua50::OP_GETUPVAL:
        case lua50::OP_GETGLOBAL:
        case lua50::OP_GETTABLE:
        case lua50::OP_SETGLOBAL:
        case lua50::OP_SETUPVAL:
        case lua50::OP_SETTABLE:
        case lua50::OP_NEWTABLE:
        case lua50::OP_SELF:
        case lua50::OP_ADD:
        case lua50::OP_SUB:
        case lua50::OP_MUL:
        case lua50::OP_DIV:
        case lua50::OP_POW:
        case lua50::OP_UNM:
        case lua50::OP_NOT:
        case lua50::OP_CONCAT:
        case lua50::OP_JMP:
        case lua50::OP_EQ:
        case lua50::OP_LT:
        case lua50::OP_LE:
        case lua50::OP_TEST:
        case lua50::OP_CALL:
        case lua50::OP_TAILCALL:
        case lua50::OP_RETURN:
        case lua50::OP_FORLOOP:
        case lua50::OP_TFORLOOP:
        case lua50::OP_TFORPREP:
        case lua50::OP_SETLIST:
        case lua50::OP_SETLISTO:
        case lua50::OP_CLOSE:
        case lua50::OP_CLOSURE:
            if (out_error) {
                *out_error =
                    "Unimplemented Lua 5.0 opcode: " + std::to_string(static_cast<int>(op));
            }
            return nullptr;

        default:
            if (out_error) {
                *out_error = "Invalid Lua 5.0 opcode";
            }
            return nullptr;
        }
    }

    cc.ret();
    cc.end_func();

    if (Error err = cc.finalize(); err != kErrorOk) {
        if (out_error)
            *out_error = stringify_error(err);
        return nullptr;
    }

    CompiledLuaFn fn = nullptr;
    if (Error err = rt_.add(&fn, &code); err != kErrorOk) {
        if (out_error)
            *out_error = stringify_error(err);
        return nullptr;
    }

    return fn;
}

} // namespace polylua
