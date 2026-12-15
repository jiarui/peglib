#pragma once
#include <algorithm>
#include <cassert>
#include <climits> // UCHAR_MAX (used for the TokenID base offset below)
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "peglib.h"

namespace ys
{
    namespace lua
    {
        enum class TokenID : std::int32_t {
            TK_AND = UCHAR_MAX + 1, TK_BREAK,
            TK_DO, TK_ELSE, TK_ELSEIF, TK_END, TK_FALSE, TK_FOR, TK_FUNCTION,
            TK_GOTO, TK_IF, TK_IN, TK_LOCAL, TK_NIL, TK_NOT, TK_OR, TK_REPEAT,
            TK_RETURN, TK_THEN, TK_TRUE, TK_UNTIL, TK_WHILE,
            /* other terminal symbols */
            TK_IDIV, TK_CONCAT, TK_DOTS, TK_EQ, TK_GE, TK_LE, TK_NE,
            TK_SHL, TK_SHR,
            TK_DBCOLON, TK_EOS,
            TK_FLT, TK_INT, TK_NAME, TK_STRING
        };

        struct SmallText {
            char data[15]{};
            unsigned char size{0};
        };

        union TokenInfo {
            long long integer;
            double floating;
            SmallText small;
            std::string* owned;
            constexpr TokenInfo() : integer{0} {}
        };

        // Numeric payloads share storage with text. Text up to 15 bytes is
        // inline; longer text owns a std::string. Token's id discriminates the
        // payload, so the vector does not carry a std::variant discriminator.
        struct Token {
            using TokenIDType = std::underlying_type_t<TokenID>;

            Token() = default;
            Token(const Token& rhs)
                : id{rhs.id}, m_owned{rhs.m_owned}, info{rhs.info}, start{rhs.start}, end{rhs.end}
            {
                if (m_owned) info.owned = new std::string{*rhs.info.owned};
            }
            Token(Token&& rhs) noexcept
                : id{rhs.id}, m_owned{rhs.m_owned}, info{rhs.info}, start{rhs.start}, end{rhs.end}
            {
                if (rhs.m_owned) {
                    rhs.m_owned = false;
                    rhs.info.small = {};
                }
            }
            Token& operator=(const Token& rhs)
            {
                if (this != &rhs) {
                    Token copy{rhs};
                    swap(copy);
                }
                return *this;
            }
            Token& operator=(Token&& rhs) noexcept
            {
                if (this != &rhs) {
                    Token moved{std::move(rhs)};
                    swap(moved);
                }
                return *this;
            }
            ~Token()
            {
                if (m_owned) delete info.owned;
            }

            void swap(Token& rhs) noexcept
            {
                std::swap(id, rhs.id);
                std::swap(m_owned, rhs.m_owned);
                std::swap(info, rhs.info);
                std::swap(start, rhs.start);
                std::swap(end, rhs.end);
            }

            [[nodiscard]] long long integer() const
            {
                assert(id == static_cast<TokenIDType>(TokenID::TK_INT));
                return info.integer;
            }
            [[nodiscard]] double floating() const
            {
                assert(id == static_cast<TokenIDType>(TokenID::TK_FLT));
                return info.floating;
            }
            [[nodiscard]] std::string_view text() const
            {
                assert(id == static_cast<TokenIDType>(TokenID::TK_NAME) ||
                       id == static_cast<TokenIDType>(TokenID::TK_STRING));
                return m_owned ? std::string_view{*info.owned}
                               : std::string_view{info.small.data, info.small.size};
            }
            [[nodiscard]] std::string take_text()
            {
                return m_owned ? std::move(*info.owned) : std::string{text()};
            }
            void set_text(std::string_view value)
            {
                release();
                if (value.size() <= sizeof(info.small.data)) {
                    std::copy(value.begin(), value.end(), info.small.data);
                    info.small.size = static_cast<unsigned char>(value.size());
                } else {
                    info.owned = new std::string{value};
                    m_owned = true;
                }
            }
            void set_owned_text(std::string value)
            {
                release();
                if (value.size() <= sizeof(info.small.data)) {
                    std::copy(value.begin(), value.end(), info.small.data);
                    info.small.size = static_cast<unsigned char>(value.size());
                } else {
                    info.owned = new std::string{std::move(value)};
                    m_owned = true;
                }
            }

            TokenIDType id{-1};
            bool m_owned{false};
            TokenInfo info;
            // Source range as byte offsets into the original input. start is
            // inclusive, end is exclusive (length == end - start). Used for
            // diagnostics and (later) parser source spans.
            std::size_t start{0};
            std::size_t end{0};
            friend std::ostream& operator<<(std::ostream&, const Token&);
            // const so Token satisfies std::equality_comparable.
            bool operator==(const Token& rhs) const;

        private:
            void release() noexcept
            {
                if (m_owned) delete info.owned;
                m_owned = false;
                info.small = {};
            }
        };

        // Declared in the namespace (not just as a friend inside Token) so the
        // qualified definition in lex.cpp resolves cleanly.
        std::ostream& operator<<(std::ostream& s, const Token& t);

        extern const std::map<std::string_view, TokenID> str2tkid;

        enum class LexerMode {
            tree,
            capture
        };

        class Tokenizer {
        public:
            // The lexer's grammar is over the source characters (lex_grammar.h).
            using Context = peg::Context<char>;

            explicit Tokenizer(std::string input, LexerMode mode = LexerMode::tree);

            // Eagerly tokenize the entire input. Returns the full token stream
            // with a trailing TK_EOS sentinel. On a lexing error the element
            // before EOS is a sentinel Token with id == -1 and the caller can
            // retrieve a diagnostic via take_error(). The tokens lexed before
            // an unlexable character are still returned; after an escape that
            // is out of range (which aborts the scan) they are not.
            //
            // This is the primary interface for the parser: peglib's token-
            // level Context<Token> needs a contiguous token sequence, which a
            // pull-style next() cannot provide. The pull-style API was removed
            // in favour of this single eager entry point.
            std::vector<Token> tokenize();

            // Pop the furthest lexing failure (if any) formatted as
            // "file:line:col: error: expected ...". Returns std::nullopt when
            // the last tokenize() run had no error. The Tokenizer keeps the
            // input alive so a peg::SourceMap can be built on demand.
            std::optional<std::string> take_error();

            // Set the chunk name used in error messages (default "input").
            // Mirrors reference Lua's source name (the 2nd arg to load()).
            void set_chunkname(std::string name) { m_chunkname = std::move(name); }
            const std::string& chunkname() const noexcept { return m_chunkname; }
        protected:
            // m_input MUST be declared before m_context: members are initialized
            // in declaration order, and Context holds a non-owning SpanSource
            // pointing into this string. If m_context were initialized first it
            // would capture the constructor's by-value parameter, which is
            // destroyed at the end of the constructor — a dangling pointer.
            std::string m_input;
            Context m_context;
            LexerMode m_mode;
            // An out-of-range escape (\ddd > 255 or \u{...} > 0x7FFFFFFF) in a
            // short string. The string rule's action throws for it (lex.cpp,
            // EscapeError); tokenize() catches that and keeps what it says:
            // the message, the offset of the string's opening quote and the
            // end of the token, for the "near '<text>'" suffix.
            std::string m_escape_error;
            std::size_t m_escape_off{0};
            std::size_t m_escape_end{0};
            // Chunk name for error messages (load()'s 2nd arg, or "input").
            std::string m_chunkname{"input"};
        };

    } // namespace lua
}
