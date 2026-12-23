#pragma once

// M5 bytecode compiler entry point: source -> yueshi Prototype without building
// an AstDocument or executing grammar ACTs. The tree-walker compile_source()
// remains the default production path during M5.

#include <string>
#include <vector>

#include "lua/prototype.h"
#include "lua/value.h"
#include "peglib/core.h"

namespace ys
{
    namespace lua
    {
        class Heap;
        class Evaluator;

        struct BytecodeCompileResult {
            Prototype* proto{nullptr};
            // Root bytecode closure with closed upvalue 0 = globals table.
            // Populated by the Evaluator overload; null for the Heap overload
            // (caller binds _ENV via make_root_closure(ev, result.proto)).
            Closure* closure{nullptr};
            std::vector<std::string> errors;

            explicit operator bool() const noexcept
            {
                return proto != nullptr && errors.empty();
            }
        };

        // capture parameter is accepted for symmetry with frontend entry points;
        // semantic lowering always runs the sparse capture executor.
        template<class Diag = peg::diag_full>
        BytecodeCompileResult compile_bytecode(Heap& heap, std::string source,
                                              std::string chunkname = "input",
                                              bool capture = true);

        extern template BytecodeCompileResult compile_bytecode<peg::diag_full>(
            Heap&, std::string, std::string, bool);
        extern template BytecodeCompileResult compile_bytecode<peg::diag_single>(
            Heap&, std::string, std::string, bool);

        // Overload bound to an Evaluator: also materializes root closure with
        // upvalue 0 (_ENV) set to ev.globals(). Ready to pass to ev.call_value.
        template<class Diag = peg::diag_full>
        BytecodeCompileResult compile_bytecode(Evaluator& ev, std::string source,
                                              std::string chunkname = "input",
                                              bool capture = true);

        extern template BytecodeCompileResult compile_bytecode<peg::diag_full>(
            Evaluator&, std::string, std::string, bool);
        extern template BytecodeCompileResult compile_bytecode<peg::diag_single>(
            Evaluator&, std::string, std::string, bool);

    } // namespace lua
} // namespace ys
