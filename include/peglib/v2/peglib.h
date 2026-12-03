// peglib v2: write PEG grammars in C++ as compile-time types.
//
//     #include "peglib/v2/peglib.h"
//
//     struct PEG_GRAMMAR(Calc, int)
//     {
//         RULE(number) { return +digit; };
//         ACT(number) = [](auto& c, peg::Span sp) { return std::stoi(c.slice(sp)); };
//         RULE(expr)   { return number >> +('+' >> number); };
//         ACT(expr) = [](auto&, peg::Span, int first, std::vector<int> rest) {
//             for (int n : rest) first += n;
//             return first;
//         };
//         PEG_START(expr);
//     };
//
//     peg::Context ctx{input};
//     auto sum = Calc::parse_ast(ctx);   // std::optional<int>
//     bool ok = Calc::parse(ctx);        // structure only
//
// A rule without ACT is transparent: its value is its body's. Rule bodies
// are ordinary C++ over `>>`, `|`, `*`, `+`, `-`, `!`, `&`, `cut` and the
// leaves (`digit`, `lit("if")`, `tok('x')`, `rng('a', 'z')`, ...); see
// docs/DESIGN.md section 3.
//
// While the v1 headers (include/peglib/*.h) still exist, the v2 headers live
// in this directory. Both use namespace peg and define some of the same
// names (Context, Diagnostic, ...), so a translation unit includes either v1
// or v2, never both.
#pragma once

#include "peglib/v2/context.h"
#include "peglib/v2/diagnostic.h"
#include "peglib/v2/expr.h"
#include "peglib/v2/fold.h"
#include "peglib/v2/grammar.h"
#include "peglib/v2/input.h"
#include "peglib/v2/leaves.h"
#include "peglib/v2/sourcemap.h"
