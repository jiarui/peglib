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
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "peglib.h"
#include "lua/ast.h"
#include "lua/lex.h"  // Token, StreamToken, TokenStream, TokenID, ParserUser
#include "lua/parser_grammar.h"

namespace ys
{
    namespace lua
    {
        // Which executor parses: the tree one, or capture.
        enum class ParserMode {
            tree,
            capture
        };

        // The diagnostic policy is a type parameter: BasicParser<peg::diag_single>
        // keeps one expectation at the furthest failure. Parser is the default
        // policy; it is instantiated in parser.cpp and nowhere else, while
        // another policy is instantiated by the translation unit that uses it.
        template<class Diag = peg::diag_full>
        class BasicParser {
        public:
            // Compatibility: materialize a legacy owned token vector into a
            // TokenStream (text copied into its decoded arena).
            explicit BasicParser(std::vector<Token> tokens)
                : m_stream(make_compat_stream(std::move(tokens)))
                , m_context(m_stream.tokens(), ParserUser{&m_stream.store(), nullptr})
            {
            }

            // Preferred: take ownership of a TokenStream returned by
            // Tokenizer::tokenize_stream(). Its source and arena stay alive
            // for the parser and error rendering.
            explicit BasicParser(TokenStream stream)
                : m_stream(std::move(stream))
                , m_context(m_stream.tokens(), ParserUser{&m_stream.store(), nullptr})
            {
                m_source = m_stream.store().source;
            }

            // Parse and return the owning AstDocument (arena + shared text),
            // or std::nullopt if the chunk rule did not match all input.
            std::optional<AstDocument> parse(ParserMode mode = ParserMode::tree)
            {
                AstDocument document{m_stream.shared_store()};
                m_context.user().doc = &document;
                using LuaParser = parserconv::LuaParser;
                auto ast = mode == ParserMode::capture
                               ? LuaParser::parse_ast_capture(LuaParser::chunk, m_context)
                               : LuaParser::parse_ast(LuaParser::chunk, m_context);
                m_consumed = m_context.mark();
#ifdef YS_PARSER_DEBUG
                std::cerr << "[parser] parse_ast: ast=" << (ast ? "has_value" : "nullopt")
                          << " consumed=" << m_consumed << " ntokens=" << m_stream.size() << "\n";
#endif
                if (!ast || m_consumed + 1 < m_stream.size()) {
                    // Did not reach the EOS sentinel: the block did not cover the input.
                    return std::nullopt;
                }
                document.set_root(*ast);
                return std::move(document);
            }

            // Drain accumulated diagnostics, formatted as:
            //   "<chunkname>:<line>: <expected...> near '<token>'"
            std::vector<std::string> take_errors()
            {
                std::vector<std::string> out;
                // Convert a byte offset to a 1-based line number via m_source.
                auto line_of = [this](std::size_t byte) -> std::size_t {
                    std::size_t line = 1;
                    for (std::size_t i = 0; i < byte && i < m_source.size(); ++i)
                        if (m_source[i] == '\n') ++line;
                    return line;
                };
                // Render the token text at an index for the "near '<token>'" suffix.
                auto token_text = [this](std::size_t tok_idx) -> std::string {
                    if (tok_idx < m_stream.size()) {
                        const StreamToken& t = m_stream[tok_idx];
                        if (!m_source.empty() && t.start < m_source.size()) {
                            std::size_t end = t.end;
                            if (end > m_source.size()) end = m_source.size();
                            return std::string(m_source.substr(t.start, end - t.start));
                        }
                    }
                    return "<eof>";
                };
                auto emit = [&](std::size_t tok_idx, const std::string& text) {
                    std::size_t byte = (tok_idx < m_stream.size()) ? m_stream[tok_idx].start : 0;
                    return m_chunkname + ":" + std::to_string(line_of(byte)) + ": " +
                           text + " near '" + token_text(tok_idx) + "'";
                };
                // Furthest-failure channel (single). Suppress failures that did not reach
                // beyond what the successful parse consumed — those are normal PEG
                // backtracking at a block/statement boundary (the closing keyword or EOS).
                if (auto d = m_context.take_error()) {
                    if (d->position() > m_consumed) {
                        out.push_back(emit(d->position(), diagnostic_text(*d)));
                    }
                }
                // Recovery-point channel (multi).
                for (auto& d : m_context.take_diagnostics()) {
                    out.push_back(emit(d.position(), diagnostic_text(d)));
                }
                return out;
            }

            // Set the chunk name (for error messages) and the original source
            // text (used only by take_errors; the AST document keeps its own
            // shared TextStore from the token stream).
            void set_chunkname(std::string name) { m_chunkname = std::move(name); }
            void set_source(std::string_view src) { m_source = src; }
            [[nodiscard]] const TokenStream& token_stream() const noexcept { return m_stream; }

        private:
            static TokenStream make_compat_stream(std::vector<Token> tokens);

            // Build a human-readable "expected ..." suffix from a Diagnostic's
            // expected set, without requiring a SourceMap (the Parser only has
            // tokens).
            static std::string diagnostic_text(const peg::Diagnostic& d)
            {
                std::ostringstream os;
                const auto& exp = d.expected();
                if (exp.empty()) {
                    os << "unexpected input";
                } else {
                    os << "expected ";
                    bool first = true;
                    for (const auto& item : exp) {
                        if (!first) os << " or ";
                        first = false;
                        os << item.text;
                    }
                }
                return os.str();
            }

            TokenStream m_stream;
            peg::Context<StreamToken, ParserUser, Diag> m_context;
            // How far the last parse() consumed (a token index).
            std::size_t m_consumed{0};
            // Chunk name for error messages (default "input").
            std::string m_chunkname{"input"};
            // Original source text for take_errors fallback rendering.
            std::string_view m_source;
        };

        using Parser = BasicParser<>;
        extern template class BasicParser<>;

    } // namespace lua
}
