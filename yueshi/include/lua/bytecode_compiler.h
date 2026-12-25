#pragma once

// Bytecode compiler entry point: source -> yueshi Prototype via RecognitionTable
// recognition and direct fixed-value lowering (no AstDocument built).

#include <string>
#include <vector>

#include "lua/prototype.h"
#include "lua/value.h"
#include <peglib/parse.h>

namespace ys
{
namespace lua
{
class Heap;
class Evaluator;

struct BytecodeCompileResult
{
    Prototype* proto{nullptr};
    // Root bytecode closure with closed upvalue 0 = globals table.
    // Populated by the Evaluator overload; null for the Heap overload
    // (caller binds _ENV via make_root_closure(ev, result.proto)).
    Closure* closure{nullptr};
    std::vector<std::string> errors;

    explicit operator bool() const noexcept { return proto != nullptr && errors.empty(); }
};

template<class Diag = peg::diag_full>
BytecodeCompileResult
compile_bytecode(Heap& heap, std::string source, std::string chunkname = "input");

extern template BytecodeCompileResult
compile_bytecode<peg::diag_full>(Heap&, std::string, std::string);
extern template BytecodeCompileResult
compile_bytecode<peg::diag_single>(Heap&, std::string, std::string);

// Overload bound to an Evaluator: also materializes root closure with
// upvalue 0 (_ENV) set to ev.globals(). Ready to pass to ev.call_value.
template<class Diag = peg::diag_full>
BytecodeCompileResult
compile_bytecode(Evaluator& ev, std::string source, std::string chunkname = "input");

extern template BytecodeCompileResult
compile_bytecode<peg::diag_full>(Evaluator&, std::string, std::string);
extern template BytecodeCompileResult
compile_bytecode<peg::diag_single>(Evaluator&, std::string, std::string);

} // namespace lua
} // namespace ys
