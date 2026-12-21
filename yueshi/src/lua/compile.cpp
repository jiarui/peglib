#include "lua/compile.h"

// The default diagnostic policy of compile_source, instantiated once for its
// users. The single-expectation policy is in compile_single.cpp.
template ys::lua::ParseResult
ys::lua::compile_source(std::string, std::string, ys::lua::ParserMode);
