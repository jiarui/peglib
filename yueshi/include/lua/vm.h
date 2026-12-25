#pragma once

// Iterative register VM state and dual-mode UpValCell helpers for yueshi.
// Spec: yueshi/docs/BYTECODE_ISA.md section 6. Each Thread (main and coroutines) owns
// a lazily-created VMState; Lua->Lua calls push VMFrames inside the same loop
// without consuming native C stack frames.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "lua/bytecode.h"
#include "lua/prototype.h"
#include "lua/value.h"

namespace ys
{
    namespace lua
    {
        class Evaluator;

        inline constexpr std::uint32_t kVMMultret = 0;

        inline constexpr std::uint32_t kVMFrameEntry = 1u;
        inline constexpr std::uint32_t kVMFrameTailCall = 2u;

        struct VMFrame {
            Closure* closure{nullptr};
            Prototype* proto{nullptr};
            std::uint32_t pc{0};
            std::uint32_t base{0};
            std::uint32_t func_slot{0};
            std::uint32_t return_base{0};
            std::uint32_t expected_results{kVMMultret};
            std::uint32_t vararg_base{0};
            std::uint32_t vararg_count{0};
            std::uint32_t call_site_pc{0};
            std::uint32_t top{0};
            std::uint64_t id{0};
            std::uint32_t frame_flags{0};
            std::vector<std::uint32_t> tbc_slots; // register indices, ascending
        };

        struct VMState {
            std::vector<LuaValue> stack;
            std::vector<VMFrame> frames;
            std::vector<UpValCell*> open_upvalues; // descending open_index
            std::vector<LuaValue> vararg_pool;
            std::size_t top{0};
            std::uint64_t next_frame_id{1};
        };

        // Unified dual-mode UpValCell access (VM open, tree open, closed).
        LuaValue upvalue_get(const UpValCell* uv) noexcept;
        void upvalue_set(UpValCell* uv, LuaValue v);
        void upvalue_close(UpValCell* uv) noexcept;

        UpValCell* find_or_create_open_upvalue(Evaluator& ev, Thread* th,
                                              std::uint32_t abs_index);
        // Closes (snapshots to cell->value) all cells on th with
        // open_index >= abs_level. Does not modify stack slots.
        void close_vm_upvalues(Thread* th, std::uint32_t abs_level) noexcept;

        // Creates a bytecode Closure whose upvalue cells are all pre-created
        // as closed cells: slot 0 gets `env` (default: globals table), other
        // slots get nil. Child closures materialize upvalues per UpvalueDesc.
        Closure* make_root_closure(Evaluator& ev, Prototype* proto,
                                   std::optional<LuaValue> env = std::nullopt);

    } // namespace lua
} // namespace ys
