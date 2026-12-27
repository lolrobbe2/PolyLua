#pragma once

#include <asmjit/x86.h>

#include <cstdint>
#include <stdexcept>
#include <utility>

namespace polylua {

/**
 * @brief Fluent, version-independent x86 code emitter for Lua translators.
 *
 * LuaX86Emitter wraps an AsmJit x86::Compiler and provides a chainable
 * interface for common instructions and structured conditional branches.
 *
 * The class is deliberately independent of Lua's internal data structures.
 * Lua-version-specific operations, such as TValue access and register
 * addressing, should remain in their corresponding translator/helper layer.
 *
 * @note
 * Branch callbacks execute immediately during JIT code generation. They
 * append instructions to the Compiler; they are not callbacks executed by
 * the generated machine code.
 *
 * @note
 * Instruction methods return LuaX86Emitter& to support chaining. AsmJit
 * error return values are not exposed by this fluent interface, so the
 * Compiler should use an ErrorHandler that propagates emission failures.
 *
 * @example
 * LuaX86Emitter emit(cc);
 *
 * emit.add(result, lhs)
 *     .imul(result, rhs)
 *     .sub(result, 4);
 *
 * @example
 * emit.if_not_zero(value,
 *     [&](LuaX86Emitter& branch)
 *     {
 *         branch.add(value, 1);
 *     },
 *     [&](LuaX86Emitter& branch)
 *     {
 *         branch.mov(value, 0);
 *     });
 */
class LuaX86Emitter final
{
public:
    using Compiler = asmjit::x86::Compiler;
    using Gp       = asmjit::x86::Gp;
    using Vec      = asmjit::x86::Vec;
    using Label    = asmjit::Label;

    /**
     * @brief Creates an emitter that writes into an existing AsmJit compiler.
     *
     * @param cc Compiler that receives the generated instructions.
     *
     * The compiler remains owned by the caller and must outlive this emitter.
     */
    explicit LuaX86Emitter(Compiler& cc) noexcept : m_cc(cc) {}

    // ---------------------------------------------------------------------
    // Structured control flow
    // ---------------------------------------------------------------------

    /**
     * @brief Emits an if/else branch.
     *
     * @tparam Condition Callable that emits a conditional jump to the
     *                   alternative label when the condition is false.
     * @tparam Then      Callable that emits the true branch.
     * @tparam Else      Callable that emits the false branch.
     *
     * @param condition Condition emitter.
     * @param then_body Instructions emitted for the true branch.
     * @param else_body Instructions emitted for the false branch.
     *
     * The generated layout is:
     *
     *     condition
     *     jmp otherwise  ; when false
     *
     *     then_body
     *     jmp done
     *
     * otherwise:
     *     else_body
     *
     * done:
     *
     * Branches can be nested because each invocation creates its own labels.
     */
    template <typename Condition, typename Then, typename Else>
    LuaX86Emitter& if_else(Condition&& condition, Then&& then_body, Else&& else_body)
    {
        const Label otherwise = m_cc.new_label();
        const Label done      = m_cc.new_label();

        // The condition must jump to 'otherwise' when it evaluates to false.
        std::forward<Condition>(condition)(*this, otherwise);

        std::forward<Then>(then_body)(*this);

        m_cc.jmp(done);
        m_cc.bind(otherwise);

        std::forward<Else>(else_body)(*this);

        m_cc.bind(done);

        return *this;
    }

    /**
     * @brief Emits an if branch without an else branch.
     *
     * @tparam Condition Callable that jumps to the end label when false.
     * @tparam Body      Callable that emits the body.
     *
     * @param condition Condition emitter.
     * @param body Instructions emitted when the condition is true.
     */
    template <typename Condition, typename Body>
    LuaX86Emitter& if_then(Condition&& condition, Body&& body)
    {
        const Label done = m_cc.new_label();

        std::forward<Condition>(condition)(*this, done);
        std::forward<Body>(body)(*this);

        m_cc.bind(done);

        return *this;
    }

    /**
     * @brief Emits the body when a general-purpose register is non-zero.
     *
     * @param value Register to test.
     * @param then_body Body emitted when value != 0.
     * @param else_body Body emitted when value == 0.
     */
    template <typename Then, typename Else>
    LuaX86Emitter& if_not_zero(const Gp& value, Then&& then_body, Else&& else_body)
    {
        return if_else(
            [&value](LuaX86Emitter& emitter, const Label& otherwise) {
                emitter.branch_if_zero(value, otherwise);
            },
            std::forward<Then>(then_body), std::forward<Else>(else_body));
    }

    /**
     * @brief Emits the body when a general-purpose register is non-zero.
     *
     * No else branch is generated.
     *
     * @param value Register to test.
     * @param then_body Body emitted when value != 0.
     */
    template <typename Then>
    LuaX86Emitter& if_not_zero(const Gp& value, Then&& then_body)
    {
        return if_then([&value](LuaX86Emitter& emitter,
                                const Label&   done) { emitter.branch_if_zero(value, done); },
                       std::forward<Then>(then_body));
    }

    /**
     * @brief Emits the true branch when two registers are equal.
     *
     * @param lhs First register.
     * @param rhs Second register.
     * @param then_body Body emitted when lhs == rhs.
     * @param else_body Body emitted when lhs != rhs.
     */
    template <typename Then, typename Else>
    LuaX86Emitter& if_equal(const Gp& lhs, const Gp& rhs, Then&& then_body, Else&& else_body)
    {
        return if_else(
            [&lhs, &rhs](LuaX86Emitter& emitter, const Label& otherwise) {
                emitter.branch_if_not_equal(lhs, rhs, otherwise);
            },
            std::forward<Then>(then_body), std::forward<Else>(else_body));
    }

    /**
     * @brief Emits the true branch when a register equals an immediate value.
     *
     * @param value Register to compare.
     * @param expected Immediate comparison value.
     * @param then_body Body emitted when equal.
     * @param else_body Body emitted when not equal.
     */
    template <typename Then, typename Else>
    LuaX86Emitter& if_equal(const Gp& value, std::int32_t expected, Then&& then_body,
                            Else&& else_body)
    {
        return if_else(
            [&value, expected](LuaX86Emitter& emitter, const Label& otherwise) {
                emitter.branch_if_not_equal(value, expected, otherwise);
            },
            std::forward<Then>(then_body), std::forward<Else>(else_body));
    }
    // ---------------------------------------------------------------------
    // Loop construction
    // ---------------------------------------------------------------------

    /**
     * @brief Emits a while loop.
     *
     * The condition is evaluated before each iteration.
     *
     * @tparam Condition Callable with signature:
     *                   void(LuaX86Emitter&, const Label& exit_label)
     * @tparam Body      Callable with signature:
     *                   void(LuaX86Emitter&)
     *
     * @param condition Emits the condition check. It must jump to exit_label
     *                  when the condition evaluates to false.
     * @param body      Instructions emitted for each iteration.
     *
     * @example
     * emit.while_loop(
     *     [&](LuaX86Emitter& e, const Label& done)
     *     {
     *         e.branch_if_zero(counter, done);
     *     },
     *     [&](LuaX86Emitter& e)
     *     {
     *         e.dec(counter);
     *     });
     */
    template <typename Condition, typename Body>
    LuaX86Emitter& while_loop(Condition&& condition, Body&& body)
    {
        const Label condition_label = m_cc.new_label();
        const Label done            = m_cc.new_label();

        m_cc.bind(condition_label);

        std::forward<Condition>(condition)(*this, done);

        {
            LoopScope scope(*this, done, condition_label);
            std::forward<Body>(body)(*this);
        }

        m_cc.jmp(condition_label);
        m_cc.bind(done);

        return *this;
    }

    /**
     * @brief Emits a do-while loop.
     *
     * The body is executed at least once. The condition is evaluated after
     * each iteration.
     *
     * @param body      Instructions emitted for each iteration.
     * @param condition Emits the condition check. It must jump to exit_label
     *                  when the condition evaluates to false.
     *
     * continue_loop() jumps to the condition check.
     */
    template <typename Body, typename Condition>
    LuaX86Emitter& do_while_loop(Body&& body, Condition&& condition)
    {
        const Label body_label      = m_cc.new_label();
        const Label condition_label = m_cc.new_label();
        const Label done            = m_cc.new_label();

        m_cc.bind(body_label);

        {
            LoopScope scope(*this, done, condition_label);
            std::forward<Body>(body)(*this);
        }

        m_cc.bind(condition_label);

        std::forward<Condition>(condition)(*this, done);

        m_cc.jmp(body_label);
        m_cc.bind(done);

        return *this;
    }

    /**
     * @brief Emits a for loop.
     *
     * The generated structure is:
     *
     *     initialization
     *
     *     condition:
     *         if condition is false -> done
     *
     *         body
     *
     *     increment:
     *         increment
     *         jump condition
     *
     *     done:
     *
     * continue_loop() jumps to the increment expression.
     *
     * @param initialize Initialization callback.
     * @param condition  Condition callback. Must jump to exit_label when false.
     * @param increment  Increment callback.
     * @param body       Loop body callback.
     */
    template <typename Initialize, typename Condition, typename Increment, typename Body>
    LuaX86Emitter& for_loop(Initialize&& initialize, Condition&& condition, Increment&& increment,
                            Body&& body)
    {
        std::forward<Initialize>(initialize)(*this);

        const Label condition_label = m_cc.new_label();
        const Label increment_label = m_cc.new_label();
        const Label done            = m_cc.new_label();

        m_cc.bind(condition_label);

        std::forward<Condition>(condition)(*this, done);

        {
            LoopScope scope(*this, done, increment_label);
            std::forward<Body>(body)(*this);
        }

        m_cc.bind(increment_label);

        std::forward<Increment>(increment)(*this);

        m_cc.jmp(condition_label);
        m_cc.bind(done);

        return *this;
    }

    /**
     * @brief Emits an unconditional infinite loop.
     *
     * The loop can be exited using break_loop().
     * continue_loop() jumps to the beginning of the loop.
     *
     * @param body Instructions emitted for each iteration.
     */
    template <typename Body>
    LuaX86Emitter& loop(Body&& body)
    {
        const Label loop_label = m_cc.new_label();
        const Label done       = m_cc.new_label();

        m_cc.bind(loop_label);

        {
            LoopScope scope(*this, done, loop_label);
            std::forward<Body>(body)(*this);
        }

        m_cc.jmp(loop_label);
        m_cc.bind(done);

        return *this;
    }

    /**
     * @brief Exits the currently active loop.
     *
     * Emits an unconditional jump to the end of the innermost loop.
     *
     * @throws std::logic_error When called outside a loop.
     */
    LuaX86Emitter& break_loop()
    {
        if (m_loop_context == nullptr)
            throw std::logic_error("break_loop() called outside a loop");

        m_cc.jmp(m_loop_context->break_target);
        return *this;
    }

    /**
     * @brief Starts the next iteration of the currently active loop.
     *
     * For while loops, jumps to the condition.
     * For do-while loops, jumps to the condition.
     * For for loops, jumps to the increment expression.
     *
     * @throws std::logic_error When called outside a loop.
     */
    LuaX86Emitter& continue_loop()
    {
        if (m_loop_context == nullptr)
            throw std::logic_error("continue_loop() called outside a loop");

        m_cc.jmp(m_loop_context->continue_target);
        return *this;
    }
    // ---------------------------------------------------------------------
    // Data movement
    // ---------------------------------------------------------------------

    /**
     * @brief Copies the contents of one general-purpose register to another.
     *
     * @param dst Destination register.
     * @param src Source register.
     */
    LuaX86Emitter& mov(const Gp& dst, const Gp& src)
    {
        m_cc.mov(dst, src);
        return *this;
    }

    /**
     * @brief Loads a general-purpose register from memory.
     *
     * @param dst Destination register.
     * @param src Memory operand.
     */
    LuaX86Emitter& mov(const Gp& dst, const asmjit::x86::Mem& src)
    {
        m_cc.mov(dst, src);
        return *this;
    }

    /**
     * @brief Stores a general-purpose register to memory.
     *
     * @param dst Destination memory operand.
     * @param src Source register.
     */
    LuaX86Emitter& mov(const asmjit::x86::Mem& dst, const Gp& src)
    {
        m_cc.mov(dst, src);
        return *this;
    }

    /**
     * @brief Stores an immediate value to memory.
     *
     * @param dst Destination memory operand.
     * @param immediate Immediate value.
     */
    LuaX86Emitter& mov(const asmjit::x86::Mem& dst, const asmjit::Imm& immediate)
    {
        m_cc.mov(dst, immediate);
        return *this;
    }

    /**
     * @brief Loads a zero-extended memory value into a general-purpose register.
     *
     * @param dst Destination register.
     * @param src Source memory operand.
     */
    LuaX86Emitter& movzx(const Gp& dst, const asmjit::x86::Mem& src)
    {
        m_cc.movzx(dst, src);
        return *this;
    }

    /**
     * @brief Loads an effective address into a general-purpose register.
     *
     * @param dst Destination register.
     * @param src Address expression.
     */
    LuaX86Emitter& lea(const Gp& dst, const asmjit::x86::Mem& src)
    {
        m_cc.lea(dst, src);
        return *this;
    }

    /**
     * @brief Loads an immediate value into a general-purpose register.
     *
     * @param dst Destination register.
     * @param immediate Value to load.
     */
    LuaX86Emitter& mov(const Gp& dst, std::int64_t immediate)
    {
        m_cc.mov(dst, asmjit::Imm(immediate));
        return *this;
    }

    // ---------------------------------------------------------------------
    // Integer arithmetic
    // ---------------------------------------------------------------------

    /**
     * @brief Adds a register to the destination register.
     *
     * Emits: dst = dst + src
     */
    LuaX86Emitter& add(const Gp& dst, const Gp& src)
    {
        m_cc.add(dst, src);
        return *this;
    }

    /**
     * @brief Adds an immediate value to the destination register.
     *
     * Emits: dst = dst + immediate
     */
    LuaX86Emitter& add(const Gp& dst, std::int32_t immediate)
    {
        m_cc.add(dst, asmjit::Imm(immediate));
        return *this;
    }

    /**
     * @brief Subtracts a register from the destination register.
     *
     * Emits: dst = dst - src
     */
    LuaX86Emitter& sub(const Gp& dst, const Gp& src)
    {
        m_cc.sub(dst, src);
        return *this;
    }

    /**
     * @brief Subtracts an immediate value from the destination register.
     *
     * Emits: dst = dst - immediate
     */
    LuaX86Emitter& sub(const Gp& dst, std::int32_t immediate)
    {
        m_cc.sub(dst, asmjit::Imm(immediate));
        return *this;
    }

    /**
     * @brief Multiplies the destination register by another register.
     *
     * Emits the two-operand IMUL instruction:
     *
     *     dst = dst * src
     *
     * The low part of the multiplication result is stored in dst.
     */
    LuaX86Emitter& imul(const Gp& dst, const Gp& src)
    {
        m_cc.imul(dst, src);
        return *this;
    }

    /**
     * @brief Increments a general-purpose register.
     *
     * Emits: value = value + 1
     */
    LuaX86Emitter& inc(const Gp& value)
    {
        m_cc.inc(value);
        return *this;
    }

    /**
     * @brief Decrements a general-purpose register.
     *
     * Emits: value = value - 1
     */
    LuaX86Emitter& dec(const Gp& value)
    {
        m_cc.dec(value);
        return *this;
    }

    /**
     * @brief Negates a general-purpose register.
     *
     * Emits: value = -value
     */
    LuaX86Emitter& neg(const Gp& value)
    {
        m_cc.neg(value);
        return *this;
    }

    // ---------------------------------------------------------------------
    // Bitwise operations
    // ---------------------------------------------------------------------

    /**
     * @brief Performs a bitwise AND between two registers.
     *
     * Emits: dst = dst & src
     */
    LuaX86Emitter& and_(const Gp& dst, const Gp& src)
    {
        m_cc.and_(dst, src);
        return *this;
    }

    /**
     * @brief Performs a bitwise AND with an immediate value.
     */
    LuaX86Emitter& and_(const Gp& dst, std::int32_t immediate)
    {
        m_cc.and_(dst, asmjit::Imm(immediate));
        return *this;
    }

    /**
     * @brief Performs a bitwise OR between two registers.
     *
     * Emits: dst = dst | src
     */
    LuaX86Emitter& or_(const Gp& dst, const Gp& src)
    {
        m_cc.or_(dst, src);
        return *this;
    }

    /**
     * @brief Performs a bitwise OR with an immediate value.
     */
    LuaX86Emitter& or_(const Gp& dst, std::int32_t immediate)
    {
        m_cc.or_(dst, asmjit::Imm(immediate));
        return *this;
    }

    /**
     * @brief Performs a bitwise XOR between two registers.
     *
     * Emits: dst = dst ^ src
     *
     * The trailing underscore is required because 'xor' is a C++ alternative
     * token and cannot be used as a function name.
     */
    LuaX86Emitter& xor_(const Gp& dst, const Gp& src)
    {
        m_cc.xor_(dst, src);
        return *this;
    }

    /**
     * @brief Performs a bitwise XOR with an immediate value.
     */
    LuaX86Emitter& xor_(const Gp& dst, std::int32_t immediate)
    {
        m_cc.xor_(dst, asmjit::Imm(immediate));
        return *this;
    }

    /**
     * @brief Performs a bitwise NOT on a register.
     *
     * Emits: value = ~value
     */
    LuaX86Emitter& not_(const Gp& value)
    {
        m_cc.not_(value);
        return *this;
    }

    // ---------------------------------------------------------------------
    // Scalar floating-point arithmetic
    // ---------------------------------------------------------------------

    /**
     * @brief Adds two scalar double-precision floating-point values.
     *
     * Emits ADDSD: dst = dst + src
     *
     * Uses the low 64-bit double value of each XMM register.
     */
    LuaX86Emitter& addsd(const Vec& dst, const Vec& src)
    {
        m_cc.addsd(dst, src);
        return *this;
    }

    /**
     * @brief Subtracts two scalar double-precision floating-point values.
     *
     * Emits SUBSD: dst = dst - src
     */
    LuaX86Emitter& subsd(const Vec& dst, const Vec& src)
    {
        m_cc.subsd(dst, src);
        return *this;
    }

    /**
     * @brief Multiplies two scalar double-precision floating-point values.
     *
     * Emits MULSD: dst = dst * src
     */
    LuaX86Emitter& mulsd(const Vec& dst, const Vec& src)
    {
        m_cc.mulsd(dst, src);
        return *this;
    }

    /**
     * @brief Divides two scalar double-precision floating-point values.
     *
     * Emits DIVSD: dst = dst / src
     */
    LuaX86Emitter& divsd(const Vec& dst, const Vec& src)
    {
        m_cc.divsd(dst, src);
        return *this;
    }

    // ---------------------------------------------------------------------
    // Comparisons and conditional branches
    // ---------------------------------------------------------------------

    /**
     * @brief Compares a register against zero and jumps when it is zero.
     *
     * TEST sets the zero flag when all bits in value are zero.
     *
     * @param value Register to test.
     * @param target Label to jump to when value == 0.
     */
    LuaX86Emitter& branch_if_zero(const Gp& value, const Label& target)
    {
        m_cc.test(value, value);
        m_cc.jz(target);
        return *this;
    }

    /**
     * @brief Compares a register against zero and jumps when it is non-zero.
     *
     * @param value Register to test.
     * @param target Label to jump to when value != 0.
     */
    LuaX86Emitter& branch_if_not_zero(const Gp& value, const Label& target)
    {
        m_cc.test(value, value);
        m_cc.jnz(target);
        return *this;
    }

    /**
     * @brief Jumps when two registers are equal.
     *
     * @param lhs First register.
     * @param rhs Second register.
     * @param target Destination label.
     */
    LuaX86Emitter& branch_if_equal(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.je(target);
        return *this;
    }

    /**
     * @brief Jumps when two registers are not equal.
     *
     * @param lhs First register.
     * @param rhs Second register.
     * @param target Destination label.
     */
    LuaX86Emitter& branch_if_not_equal(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.jne(target);
        return *this;
    }

    /**
     * @brief Jumps when a register differs from an immediate value.
     *
     * @param value Register to compare.
     * @param expected Immediate comparison value.
     * @param target Destination label.
     */
    LuaX86Emitter& branch_if_not_equal(const Gp& value, std::int32_t expected, const Label& target)
    {
        m_cc.cmp(value, asmjit::Imm(expected));
        m_cc.jne(target);
        return *this;
    }

    /**
     * @brief Compares a register to an immediate and jumps when equal.
     * @param value Register to compare.
     * @param expected Immediate comparison value.
     * @param target Destination label.
     */
    LuaX86Emitter& branch_if_equal(const Gp& value, std::int32_t expected, const Label& target)
    {
        m_cc.cmp(value, asmjit::Imm(expected));
        m_cc.je(target);
        return *this;
    }

    /**
     * @brief Compares a memory operand with an immediate and branches when equal.
     */
    LuaX86Emitter& branch_if_equal(const asmjit::x86::Mem& lhs, std::int32_t rhs,
                                   const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.je(target);
        return *this;
    }

    /**
     * @brief Compares a memory operand with an immediate and branches when not equal.
     */
    LuaX86Emitter& branch_if_not_equal(const asmjit::x86::Mem& lhs, std::int32_t rhs,
                                       const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.jne(target);
        return *this;
    }

    /**
     * @brief Tests whether all bits selected by mask are clear.
     */
    LuaX86Emitter& branch_if_bits_clear(const Gp& value, std::uint32_t mask, const Label& target)
    {
        m_cc.test(value, asmjit::Imm(mask));
        m_cc.jz(target);
        return *this;
    }

    /**
     * @brief Tests whether any bit selected by mask is set.
     */
    LuaX86Emitter& branch_if_bits_set(const Gp& value, std::uint32_t mask, const Label& target)
    {
        m_cc.test(value, asmjit::Imm(mask));
        m_cc.jnz(target);
        return *this;
    }

    /** @brief Compares unsigned values and branches when lhs is below rhs. */
    LuaX86Emitter& branch_if_below(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.jb(target);
        return *this;
    }

    /** @brief Compares an unsigned register with an immediate and branches when below. */
    LuaX86Emitter& branch_if_below(const Gp& lhs, std::int32_t rhs, const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.jb(target);
        return *this;
    }

    /** @brief Compares unsigned values and branches when lhs is below or equal to rhs. */
    LuaX86Emitter& branch_if_below_or_equal(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.jbe(target);
        return *this;
    }

    /** @brief Compares an unsigned register with an immediate and branches when below or equal. */
    LuaX86Emitter& branch_if_below_or_equal(const Gp& lhs, std::int32_t rhs, const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.jbe(target);
        return *this;
    }

    /** @brief Compares unsigned values and branches when lhs is above rhs. */
    LuaX86Emitter& branch_if_above(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.ja(target);
        return *this;
    }

    /** @brief Compares an unsigned register with an immediate and branches when above. */
    LuaX86Emitter& branch_if_above(const Gp& lhs, std::int32_t rhs, const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.ja(target);
        return *this;
    }

    /** @brief Compares unsigned values and branches when lhs is above or equal to rhs. */
    LuaX86Emitter& branch_if_above_or_equal(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.jae(target);
        return *this;
    }

    /** @brief Compares an unsigned register with an immediate and branches when above or equal. */
    LuaX86Emitter& branch_if_above_or_equal(const Gp& lhs, std::int32_t rhs, const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.jae(target);
        return *this;
    }

    /** @brief Compares signed values and branches when lhs is less than rhs. */
    LuaX86Emitter& branch_if_less(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.jl(target);
        return *this;
    }

    /** @brief Compares a signed register with an immediate and branches when less. */
    LuaX86Emitter& branch_if_less(const Gp& lhs, std::int32_t rhs, const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.jl(target);
        return *this;
    }

    /** @brief Compares signed values and branches when lhs is less than or equal to rhs. */
    LuaX86Emitter& branch_if_less_or_equal(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.jle(target);
        return *this;
    }

    /** @brief Compares a signed register with an immediate and branches when less or equal. */
    LuaX86Emitter& branch_if_less_or_equal(const Gp& lhs, std::int32_t rhs, const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.jle(target);
        return *this;
    }

    /** @brief Compares signed values and branches when lhs is greater than rhs. */
    LuaX86Emitter& branch_if_greater(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.jg(target);
        return *this;
    }

    /** @brief Compares a signed register with an immediate and branches when greater. */
    LuaX86Emitter& branch_if_greater(const Gp& lhs, std::int32_t rhs, const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.jg(target);
        return *this;
    }

    /** @brief Compares signed values and branches when lhs is greater than or equal to rhs. */
    LuaX86Emitter& branch_if_greater_or_equal(const Gp& lhs, const Gp& rhs, const Label& target)
    {
        m_cc.cmp(lhs, rhs);
        m_cc.jge(target);
        return *this;
    }

    /** @brief Compares a signed register with an immediate and branches when greater or equal. */
    LuaX86Emitter& branch_if_greater_or_equal(const Gp& lhs, std::int32_t rhs, const Label& target)
    {
        m_cc.cmp(lhs, asmjit::Imm(rhs));
        m_cc.jge(target);
        return *this;
    }

    /**
     * @brief Tests a register and branches when its sign bit is set.
     */
    LuaX86Emitter& branch_if_negative(const Gp& value, const Label& target)
    {
        m_cc.test(value, value);
        m_cc.js(target);
        return *this;
    }

    // Flag-consuming overloads. These do not emit CMP, TEST, or UCOMISD.
    // Use them when several decisions must consume the same comparison result.

    /** @brief Branches when the zero flag is set by the preceding instruction. */
    LuaX86Emitter& branch_if_equal(const Label& target)
    {
        m_cc.je(target);
        return *this;
    }

    /** @brief Branches when the zero flag is clear. */
    LuaX86Emitter& branch_if_not_equal(const Label& target)
    {
        m_cc.jne(target);
        return *this;
    }

    /** @brief Branches when the preceding unsigned comparison is below. */
    LuaX86Emitter& branch_if_below(const Label& target)
    {
        m_cc.jb(target);
        return *this;
    }

    /** @brief Branches when the preceding unsigned comparison is below or equal. */
    LuaX86Emitter& branch_if_below_or_equal(const Label& target)
    {
        m_cc.jbe(target);
        return *this;
    }

    /** @brief Branches when the preceding unsigned comparison is above. */
    LuaX86Emitter& branch_if_above(const Label& target)
    {
        m_cc.ja(target);
        return *this;
    }

    /** @brief Branches when the preceding unsigned comparison is above or equal. */
    LuaX86Emitter& branch_if_above_or_equal(const Label& target)
    {
        m_cc.jae(target);
        return *this;
    }

    /** @brief Branches when the preceding signed comparison is less. */
    LuaX86Emitter& branch_if_less(const Label& target)
    {
        m_cc.jl(target);
        return *this;
    }

    /** @brief Branches when the preceding signed comparison is less or equal. */
    LuaX86Emitter& branch_if_less_or_equal(const Label& target)
    {
        m_cc.jle(target);
        return *this;
    }

    /** @brief Branches when the preceding signed comparison is greater. */
    LuaX86Emitter& branch_if_greater(const Label& target)
    {
        m_cc.jg(target);
        return *this;
    }

    /** @brief Branches when the preceding signed comparison is greater or equal. */
    LuaX86Emitter& branch_if_greater_or_equal(const Label& target)
    {
        m_cc.jge(target);
        return *this;
    }

    /** @brief Branches when the preceding floating-point comparison was unordered. */
    LuaX86Emitter& branch_if_unordered(const Label& target)
    {
        m_cc.jp(target);
        return *this;
    }

    /** @brief Branches when the sign flag is set by the preceding instruction. */
    LuaX86Emitter& branch_if_negative(const Label& target)
    {
        m_cc.js(target);
        return *this;
    }

    /** @brief Emits UCOMISD, setting flags for subsequent branch_if_* calls. */
    LuaX86Emitter& compare_double(const Vec& lhs, const Vec& rhs)
    {
        m_cc.ucomisd(lhs, rhs);
        return *this;
    }

    // ---------------------------------------------------------------------
    // Low-level x86 conditional branches
    // ---------------------------------------------------------------------
    // These mnemonic wrappers are available for uncommon conditions. Prefer
    // the semantic branch_if_* methods above in translator implementations.

    /**
     * @brief Jumps when the zero flag is set (equal).
     * @param target Destination label.
     * @note Consumes flags set by the preceding instruction; does not compare.
     */
    LuaX86Emitter& je(const Label& target)
    {
        m_cc.je(target);
        return *this;
    }

    /** @brief Jumps when the zero flag is clear (not equal). */
    LuaX86Emitter& jne(const Label& target)
    {
        m_cc.jne(target);
        return *this;
    }

    /** @brief Jumps when the zero flag is set; alias for je(). */
    LuaX86Emitter& jz(const Label& target)
    {
        m_cc.jz(target);
        return *this;
    }

    /** @brief Jumps when the zero flag is clear; alias for jne(). */
    LuaX86Emitter& jnz(const Label& target)
    {
        m_cc.jnz(target);
        return *this;
    }

    /** @brief Jumps when an unsigned comparison is below (carry set). */
    LuaX86Emitter& jb(const Label& target)
    {
        m_cc.jb(target);
        return *this;
    }

    /** @brief Jumps when an unsigned comparison is below or equal. */
    LuaX86Emitter& jbe(const Label& target)
    {
        m_cc.jbe(target);
        return *this;
    }

    /** @brief Jumps when an unsigned comparison is above. */
    LuaX86Emitter& ja(const Label& target)
    {
        m_cc.ja(target);
        return *this;
    }

    /** @brief Jumps when an unsigned comparison is above or equal. */
    LuaX86Emitter& jae(const Label& target)
    {
        m_cc.jae(target);
        return *this;
    }

    /** @brief Jumps when a signed comparison is less than. */
    LuaX86Emitter& jl(const Label& target)
    {
        m_cc.jl(target);
        return *this;
    }

    /** @brief Jumps when a signed comparison is less than or equal. */
    LuaX86Emitter& jle(const Label& target)
    {
        m_cc.jle(target);
        return *this;
    }

    /** @brief Jumps when a signed comparison is greater than. */
    LuaX86Emitter& jg(const Label& target)
    {
        m_cc.jg(target);
        return *this;
    }

    /** @brief Jumps when a signed comparison is greater than or equal. */
    LuaX86Emitter& jge(const Label& target)
    {
        m_cc.jge(target);
        return *this;
    }

    /** @brief Jumps when the parity flag is set (unordered after UCOMISD). */
    LuaX86Emitter& jp(const Label& target)
    {
        m_cc.jp(target);
        return *this;
    }

    /** @brief Jumps when the sign flag is set. */
    LuaX86Emitter& js(const Label& target)
    {
        m_cc.js(target);
        return *this;
    }

    /** @brief Jumps when the parity flag is clear. */
    LuaX86Emitter& jnp(const Label& target)
    {
        m_cc.jnp(target);
        return *this;
    }

    /** @brief Jumps when the sign flag is clear. */
    LuaX86Emitter& jns(const Label& target)
    {
        m_cc.jns(target);
        return *this;
    }

    /** @brief Jumps when the overflow flag is set. */
    LuaX86Emitter& jo(const Label& target)
    {
        m_cc.jo(target);
        return *this;
    }

    /** @brief Jumps when the overflow flag is clear. */
    LuaX86Emitter& jno(const Label& target)
    {
        m_cc.jno(target);
        return *this;
    }

    // ---------------------------------------------------------------------
    // Manual control flow
    // ---------------------------------------------------------------------

    /**
     * @brief Binds a label to the current position in the generated code.
     *
     * Useful for manually constructed loops and more complex control flow.
     */
    LuaX86Emitter& bind(const Label& label)
    {
        m_cc.bind(label);
        return *this;
    }

    /**
     * @brief Emits an unconditional jump to a label.
     */
    LuaX86Emitter& jump(const Label& label)
    {
        m_cc.jmp(label);
        return *this;
    }

    /** @brief Emits an unconditional x86 JMP to a label. */
    LuaX86Emitter& jmp(const Label& label)
    {
        m_cc.jmp(label);
        return *this;
    }

    /** @brief Emits a RET instruction. */
    LuaX86Emitter& ret()
    {
        m_cc.ret();
        return *this;
    }

    // ---------------------------------------------------------------------
    // Access to the underlying AsmJit compiler
    // ---------------------------------------------------------------------

    /**
     * @brief Returns the underlying AsmJit compiler.
     *
     * Use this for instructions or AsmJit features that do not yet have
     * a convenience wrapper in LuaX86Emitter.
     */
    Compiler& compiler() noexcept
    {
        return m_cc;
    }

    /**
     * @brief Returns the underlying AsmJit compiler as a const reference.
     */
    const Compiler& compiler() const noexcept
    {
        return m_cc;
    }

private:
    /**
     * @brief Stores the control-flow labels for an active loop.
     *
     * previous links to the enclosing loop, allowing nested loops.
     */
    struct LoopContext
    {
        Label        break_target;
        Label        continue_target;
        LoopContext* previous;
    };

    /**
     * @brief Temporarily activates a loop context.
     *
     * The previous context is restored automatically when the scope ends.
     * This also handles nested loops and exceptions thrown by callbacks.
     */
    class LoopScope final
    {
    public:
        LoopScope(LuaX86Emitter& emitter, const Label& break_target, const Label& continue_target)
            : m_emitter(emitter), m_context{break_target, continue_target, emitter.m_loop_context}
        {
            m_emitter.m_loop_context = &m_context;
        }

        ~LoopScope()
        {
            m_emitter.m_loop_context = m_context.previous;
        }

        LoopScope(const LoopScope&)            = delete;
        LoopScope& operator=(const LoopScope&) = delete;

    private:
        LuaX86Emitter& m_emitter;
        LoopContext    m_context;
    };

    Compiler&    m_cc;
    LoopContext* m_loop_context = nullptr;
};

} // namespace polylua