// peglib: write PEG grammars in C++ as compile-time types.
//
//     #include "peglib.h"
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
// README.md and docs/DESIGN.md section 3.
//
// This umbrella provides the tree and capture executors plus file input.
// Use peglib/core.h for the tree executor alone.
#pragma once

#include "peglib/core.h"
#include "peglib/capture.h"
#include "peglib/direct.h"
#include "peglib/file.h"
