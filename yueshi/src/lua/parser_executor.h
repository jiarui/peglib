#pragma once
#include "lua/parser.h"

namespace ys::lua
{

template<class Diag>
std::optional<AstNode> BasicParser<Diag>::parse_tree()
{
    return parserconv::LuaParser::parse_ast(parserconv::LuaParser::chunk, m_context);
}

template<class Diag>
std::optional<AstNode> BasicParser<Diag>::parse_capture()
{
    return parserconv::LuaParser::parse_ast_capture(parserconv::LuaParser::chunk, m_context);
}

} // namespace ys::lua
