// peglib: write PEG grammars in C++ as compile-time types.
//
//     #include <peglib.h>
//
//     struct PEG_GRAMMAR(Calc)
//     {
//         RULE(number) { return +digit; };
//         RULE(expr)   { return number >> *(ch('+') >> number); };
//         PEG_START(expr);
//     };
//
//     struct CalcActions
//     {
//         struct NumberReducer
//         {
//             using result_type = int;
//             int operator()(peg::Span sp) const { ... }
//         };
//         auto reducer(Calc::number_tag) const { return NumberReducer{}; }
//         auto reducer(Calc::expr_tag) const
//         {
//             return [](peg::Span, int first, std::vector<int> rest) {
//                 for (int n : rest) first += n;
//                 return first;
//             };
//         }
//     };
//
//     std::string input = "1+2+3";
//     peg::Context ctx{input};
//     auto sum = Calc::parse(ctx, actions);   // std::optional<int>
//     auto tree = Calc::parse(ctx);           // peg::ParseResult (sealed table)
//     bool ok = Calc::recognize(ctx);         // recognition only
//
// Rule bodies are ordinary C++ over `>>`, `|`, `*`, `+`, `-`, `!`, `&`, `cut`
// and the leaves (`digit`, `lit("if")`, `tok('x')`, `rng('a', 'z')`, ...).
// Semantic values come from external typed or fixed value_type Actions via
// actions.reducer(Tag{}) or FixedValueActions hooks; see README.md.
#pragma once

#include "peglib/context.h"
#include "peglib/file.h"
#include "peglib/grammar.h"
#include "peglib/parse.h"
