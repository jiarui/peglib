// peglib v2: write PEG grammars in C++ as compile-time types.
//
//     #include "peglib/v2/peglib.h"
//
//     PEG_GRAMMAR(Calc, void)
//     {
//         RULE(number) { return +digit; };
//         RULE(expr)   { return term >> +('+' >> term); };
//         RULE(term)   { return factor >> *('*' >> factor); };
//         RULE(factor) { return '(' >> expr >> ')' | number; };
//         PEG_START(expr);
//     };
//
//     peg::Context ctx{input};
//     bool ok = Calc::parse(ctx);
//
// While the v1 headers (include/peglib/*.h) still exist, the v2 headers live
// in this directory. Both use namespace peg and define some of the same
// names (Context, Diagnostic, ...), so a translation unit includes either v1
// or v2, never both.
#pragma once

#include "peglib/v2/context.h"
#include "peglib/v2/diagnostic.h"
#include "peglib/v2/expr.h"
#include "peglib/v2/grammar.h"
#include "peglib/v2/input.h"
#include "peglib/v2/leaves.h"
#include "peglib/v2/sourcemap.h"
