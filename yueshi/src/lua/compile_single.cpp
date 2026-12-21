#include "lua/compile.h"

// Keep the single-expectation policy in one object as well; consumers use the
// extern declaration in compile.h instead of repeating this instantiation.
template ys::lua::ParseResult ys::lua::compile_source<peg::diag_single>(
    std::string, std::string, ys::lua::ParserMode);
