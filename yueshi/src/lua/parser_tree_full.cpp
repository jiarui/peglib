#include "parser_executor.h"

namespace ys::lua
{
template std::optional<AstNode> BasicParser<peg::diag_full>::parse_tree();
} // namespace ys::lua
