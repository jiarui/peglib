#pragma once

// yueshi Lua 5.4 parser: token stream -> arena AST document.
//
// Architecture: peglib token-level parsing on the RecognitionTable engine.
// The grammar (parser_grammar.h, a pure peglib grammar type) drives a
// Context<StreamToken, ParserUser, Diag> over the token vector in a TokenStream;
// BasicLuaAstActions (parser_actions.h) builds nodes in the Parser's
// AstDocument arena, with names/strings as AstText views into the shared
// TextStore.
//
// Member-order constraint (HARD): m_stream before m_context. Context holds a
// non-owning SpanSource into m_stream's token vector; parse() supplies its
// current AstDocument through ParserUser.

#include "peglib/parse.h"

#include <cstddef>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lua/ast.h"
#include "lua/lex.h" // StreamToken, TokenStream, TokenID, ParserUser
#include "lua/parser_grammar.h"

namespace ys
{
namespace lua
{
// Shared human-readable "expected ..." suffix from a Diagnostic,
// and "<chunkname>:<line>: <text> near '<token>'" renderer used by
// BasicParser::take_errors and compile_bytecode failure reporting.
std::string parser_diagnostic_text(const peg::Diagnostic& d);
std::string format_chunk_error(const TokenStream& stream,
                               std::string_view source,
                               std::string_view chunkname,
                               std::size_t tok_idx,
                               const std::string& text);

// Drain the furthest-failure Diagnostic from ctx and format one syntax error
// ("<chunkname>:<line>: <expected...> near '<token>'"). Callers invoke it only
// when the full-chunk parse failed (rule failure or unconsumed trailing input)
// and lexing itself succeeded; consumed is the fallback token index when ctx
// holds no recorded failure.
template<class Diag>
std::vector<std::string> collect_parser_syntax_errors(peg::Context<StreamToken, ParserUser, Diag>& ctx,
                                                      const TokenStream& stream,
                                                      std::string_view chunkname,
                                                      std::size_t consumed);

template<class Diag = peg::diag_full>
class BasicParser
{
public:
    // Take ownership of the TokenStream returned by tokenize_stream(). Its
    // source and text arena stay alive for the parser and error rendering.
    explicit BasicParser(TokenStream stream)
        : m_stream(std::move(stream)),
          m_context(m_stream.tokens(), ParserUser{&m_stream.store(), nullptr})
    {}

    // Parse and return the owning AstDocument (arena + shared text),
    // or std::nullopt if the chunk rule did not match all input.
    std::optional<AstDocument> parse();

    // Pop the formatted diagnostic of the most recent failed parse (call once
    // after each failed parse()):
    //   "<chunkname>:<line>: <expected...> near '<token>'"
    // Returns empty when the last parse() succeeded over the whole chunk.
    std::vector<std::string> take_errors();

    void set_chunkname(std::string name) { m_chunkname = std::move(name); }
    [[nodiscard]] const TokenStream& token_stream() const noexcept { return m_stream; }

private:
    TokenStream m_stream;
    peg::Context<StreamToken, ParserUser, Diag> m_context;
    // How far the last parse() matched (a token index).
    std::size_t m_consumed{0};
    bool m_last_failed{false};
    // Chunk name for error messages (default "input").
    std::string m_chunkname{"input"};
};

using Parser = BasicParser<>;

extern template class BasicParser<peg::diag_full>;
extern template class BasicParser<peg::diag_single>;
extern template std::vector<std::string> collect_parser_syntax_errors<peg::diag_full>(
    peg::Context<StreamToken, ParserUser, peg::diag_full>&, const TokenStream&, std::string_view,
    std::size_t);
extern template std::vector<std::string> collect_parser_syntax_errors<peg::diag_single>(
    peg::Context<StreamToken, ParserUser, peg::diag_single>&, const TokenStream&, std::string_view,
    std::size_t);

} // namespace lua
} // namespace ys
