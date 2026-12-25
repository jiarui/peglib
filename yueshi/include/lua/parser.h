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
#include "lua/lex.h" // Token, StreamToken, TokenStream, TokenID, ParserUser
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

template<class Diag = peg::diag_full>
class BasicParser
{
public:
    // Compatibility: materialize an owned token vector into a
    // TokenStream (text copied into its decoded arena).
    explicit BasicParser(std::vector<Token> tokens)
        : m_stream(make_compat_stream(std::move(tokens))),
          m_context(m_stream.tokens(), ParserUser{&m_stream.store(), nullptr})
    {}

    // Preferred: take ownership of a TokenStream returned by
    // Tokenizer::tokenize_stream(). Its source and arena stay alive
    // for the parser and error rendering.
    explicit BasicParser(TokenStream stream)
        : m_stream(std::move(stream)),
          m_context(m_stream.tokens(), ParserUser{&m_stream.store(), nullptr})
    {
        m_source = m_stream.store().source;
    }

    // Parse and return the owning AstDocument (arena + shared text),
    // or std::nullopt if the chunk rule did not match all input.
    std::optional<AstDocument> parse();

    // Drain the furthest-failure error, formatted as:
    //   "<chunkname>:<line>: <expected...> near '<token>'"
    std::vector<std::string> take_errors();

    void set_chunkname(std::string name) { m_chunkname = std::move(name); }
    void set_source(std::string_view src) { m_source = src; }
    [[nodiscard]] const TokenStream& token_stream() const noexcept { return m_stream; }

private:
    static TokenStream make_compat_stream(std::vector<Token> tokens);

    TokenStream m_stream;
    peg::Context<StreamToken, ParserUser, Diag> m_context;
    // How far the last parse() consumed (a token index).
    std::size_t m_consumed{0};
    // Chunk name for error messages (default "input").
    std::string m_chunkname{"input"};
    // Original source text for take_errors rendering.
    std::string_view m_source;
};

using Parser = BasicParser<>;

extern template class BasicParser<peg::diag_full>;
extern template class BasicParser<peg::diag_single>;

} // namespace lua
} // namespace ys
