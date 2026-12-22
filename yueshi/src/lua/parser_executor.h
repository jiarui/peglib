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
    peg::Context<StreamToken, ParserUser, peg::diag_none> fast{m_stream.tokens(), m_context.user()};
    const std::size_t start = m_context.mark();
    fast.reset(start);
    auto ast = parserconv::LuaParser::parse_ast_capture(parserconv::LuaParser::chunk, fast);
    if (!ast || fast.mark() + 1 < m_stream.size()) {
        m_context.reset(start);
        (void)parserconv::LuaParser::recognize_capture(parserconv::LuaParser::chunk, m_context);
    } else {
        m_context.reset(fast.mark());
    }
    return ast;
}

} // namespace ys::lua
