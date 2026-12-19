#include "lua/compile.h"

// The default diagnostic policy of compile_source, instantiated once for its
// users. Another policy is instantiated by the translation unit that names it.
template ys::lua::ParseResult
ys::lua::compile_source(std::string, std::string, ys::lua::ParserMode);
