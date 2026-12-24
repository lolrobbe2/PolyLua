#pragma once

#include <cstddef>
#include <cstdint>

namespace polylua {

// Snapshot of the most recent compile_jit() call on the current thread.
// emission_nanoseconds excludes finalize and JitRuntime installation.
// total_nanoseconds includes all three stages and compile_jit() setup.
// text_section_bytes/address_table_bytes/total_code_bytes describe finalized
// AsmJit code before it is installed in JitRuntime.
// This is diagnostic data only; it does not change RuntimeShim or Lua state.
struct Lua50CompileMetrics
{
    uint64_t emission_nanoseconds = 0;
    uint64_t finalize_nanoseconds = 0;
    uint64_t install_nanoseconds = 0;
    uint64_t total_nanoseconds = 0;

    size_t bytecode_instruction_count = 0;
    size_t text_section_bytes = 0;
    size_t address_table_bytes = 0;
    size_t total_code_bytes = 0;
};

// Returns metrics from the most recent compile_jit() call made by this thread.
Lua50CompileMetrics last_lua50_compile_metrics() noexcept;

} // namespace polylua
