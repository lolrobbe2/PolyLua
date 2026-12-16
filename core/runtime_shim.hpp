namespace polylua {
struct RuntimeShim
{
    int (*is_num)(void* L, void* ci, int reg)               = nullptr;
    double (*get_num)(void* L, void* ci, int reg)           = nullptr;
    void (*set_num)(void* L, void* ci, int reg, double val) = nullptr;

    void (*move)(void* L, void* ci, int dst, int src)                              = nullptr;
    void (*get_global)(void* L, void* ci, int dst, int k_idx)                      = nullptr;
    void (*set_global)(void* L, void* ci, int src, int k_idx)                      = nullptr;
    void (*arith_slow)(void* L, void* ci, int op, int dst, int lhs, int rhs)       = nullptr;
    void (*call)(void* L, void* ci, int func_reg, int nargs, int nresults, int pc) = nullptr;
    void (*ret)(void* L, void* ci, int first_reg, int nresults)                    = nullptr;
};
using CompiledLuaFn = void (*)(void* L, const RuntimeShim* shim, void* ci);
}