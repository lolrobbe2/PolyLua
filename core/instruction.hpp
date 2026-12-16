#include <cstdint>
namespace polylua {


enum class IROp : std::uint16_t
{
    Move,      // R(a) = R(b)
    LoadKNum,  // R(a) = num_val
    GetGlobal, // R(a) = _G[b]
    SetGlobal, // _G[b] = R(a)
    Add,       // R(a) = R(b) + R(c)
    Sub,       // R(a) = R(b) - R(c)
    Call,      // R(a)... = R(a)(R(a+1)...R(a+b))
    Return     // return R(a)...R(a+b-1)
};

struct IRInst
{
    IROp   op{};
    int    a       = 0;
    int    b       = 0;
    int    c       = 0;
    double num_val = 0.0;
};
}