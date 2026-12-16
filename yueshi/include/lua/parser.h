#pragma once

// yueshi Lua 5.4 parser: token stream → arena AST document.
//
// Architecture: peglib token-level parsing. The grammar (parser_grammar.h, a
// peglib grammar type) drives a Context<StreamToken, ParserUser> over the token
// vector in a TokenStream. Grammar actions allocate nodes directly in the
// Parser's AstDocument arena; all names/strings are AstText views into the
// TextStore shared with the TokenStream.
//
// Member-order constraint (HARD): m_stream before m_context. Context holds a
// non-owning SpanSource into m_stream's token vector and a TextStore pointer;
// parse() supplies its current AstDocument through ParserUser.

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "peglib.h"
#include "lua/ast.h"
#include "lua/compile.h"
#include "lua/lex.h"  // Token, StreamToken, TokenStream, TokenID, ParserUser

namespace ys
{
    namespace lua
    {
        class Parser {
        public:
            // Compatibility: materialize a legacy owned token vector into a
            // TokenStream (text copied into its decoded arena).
            explicit Parser(std::vector<Token> tokens);

            // Preferred: take ownership of a TokenStream returned by
            // Tokenizer::tokenize_stream(). Its source and arena stay alive
            // for the parser and error rendering.
            explicit Parser(TokenStream stream);

            // Parse and return the owning AstDocument (arena + shared text),
            // or std::nullopt if the chunk rule did not match all input.
            std::optional<AstDocument> parse(ParserMode mode = ParserMode::tree);

            // Drain accumulated diagnostics, formatted as:
            //   "<chunkname>:<line>: <expected...> near '<token>'"
            std::vector<std::string> take_errors();

            // Set the chunk name (for error messages) and the original source
            // text (used only by take_errors; the AST document keeps its own
            // shared TextStore from the token stream).
            void set_chunkname(std::string name) { m_chunkname = std::move(name); }
            void set_source(std::string_view src) { m_source = src; }
            [[nodiscard]] const TokenStream& token_stream() const noexcept { return m_stream; }

        private:
            static TokenStream make_compat_stream(std::vector<Token> tokens);

            TokenStream m_stream;
            peg::Context<StreamToken, ParserUser> m_context;
            // How far the last parse() consumed (a token index).
            std::size_t m_consumed{0};
            // Chunk name for error messages (default "input").
            std::string m_chunkname{"input"};
            // Original source text for take_errors fallback rendering.
            std::string_view m_source;
        };

    } // namespace lua
} // namespace ys
