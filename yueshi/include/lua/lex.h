#pragma once
#include <algorithm>
#include <cassert>
#include <climits> // UCHAR_MAX (used for the TokenID base offset below)
#include <cstddef>
#include <cstdint>
#include <iostream>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "peglib/context.h"
#include "lua/text.h"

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

        // A keyword, or an operator longer than one character, with its id.
        struct Lexeme
        {
            std::string_view text;
            TokenID id;
        };

        // The 22 keywords of Lua 5.4 (§3.1).
        inline constexpr Lexeme keywords[]{
            {"and", TokenID::TK_AND},     {"break", TokenID::TK_BREAK},
            {"do", TokenID::TK_DO},       {"else", TokenID::TK_ELSE},
            {"elseif", TokenID::TK_ELSEIF}, {"end", TokenID::TK_END},
            {"false", TokenID::TK_FALSE}, {"for", TokenID::TK_FOR},
            {"function", TokenID::TK_FUNCTION}, {"goto", TokenID::TK_GOTO},
            {"if", TokenID::TK_IF},       {"in", TokenID::TK_IN},
            {"local", TokenID::TK_LOCAL}, {"nil", TokenID::TK_NIL},
            {"not", TokenID::TK_NOT},     {"or", TokenID::TK_OR},
            {"repeat", TokenID::TK_REPEAT}, {"return", TokenID::TK_RETURN},
            {"then", TokenID::TK_THEN},   {"true", TokenID::TK_TRUE},
            {"until", TokenID::TK_UNTIL}, {"while", TokenID::TK_WHILE}};

        // The operators longer than one character: one character is its own
        // id.
        inline constexpr Lexeme long_operators[]{
            {"//", TokenID::TK_IDIV},     {"..", TokenID::TK_CONCAT},
            {"...", TokenID::TK_DOTS},    {"==", TokenID::TK_EQ},
            {">=", TokenID::TK_GE},       {"<=", TokenID::TK_LE},
            {"~=", TokenID::TK_NE},       {"<<", TokenID::TK_SHL},
            {">>", TokenID::TK_SHR},      {"::", TokenID::TK_DBCOLON}};

        // A keyword's id by its spelling, TK_NAME when the text is none. The
        // lengths are compared first: a keyword of another length costs one
        // comparison of integers and reads no character.
        [[nodiscard]] constexpr TokenID keyword_id(std::string_view text) noexcept
        {
            for (const Lexeme& keyword : keywords) {
                if (keyword.text.size() == text.size() && keyword.text == text) {
                    return keyword.id;
                }
            }
            return TokenID::TK_NAME;
        }

        // An operator's id by its text, -1 when the text is none: a single
        // character is its own id, a longer one comes from the list.
        [[nodiscard]] constexpr std::underlying_type_t<TokenID> operator_id(std::string_view text) noexcept
        {
            if (text.size() == 1) {
                return static_cast<std::underlying_type_t<TokenID>>(text[0]);
            }
            for (const Lexeme& op : long_operators) {
                if (op.text == text) {
                    return static_cast<std::underlying_type_t<TokenID>>(op.id);
                }
            }
            return static_cast<std::underlying_type_t<TokenID>>(-1);
        }

        // The keywords and the long operators as a map, filled from the two
        // lists above (lex.cpp): for a lookup outside the lexer's actions.
        // The actions themselves go through keyword_id and operator_id.
        extern const std::map<std::string_view, TokenID> str2tkid;

        // -------------------------------------------------------------------
        // Compact stream tokens.
        // Compact, trivially copyable token used by TokenStream and the
        // parser. It carries no owning strings or destructor: text payloads
        // are TextRef offsets resolved through the owning TokenStream.
        struct StreamToken {
            using TokenIDType = std::underlying_type_t<TokenID>;

            union Payload {
                long long integer;
                double floating;
                TextRef text;
                constexpr Payload() noexcept : integer{0} {}
            };

            StreamToken() noexcept = default;

            TokenIDType id{-1};
            std::uint32_t start{0};
            std::uint32_t end{0};
            Payload info{};

            [[nodiscard]] long long integer() const noexcept
            {
                assert(id == static_cast<TokenIDType>(TokenID::TK_INT));
                return info.integer;
            }
            [[nodiscard]] double floating() const noexcept
            {
                assert(id == static_cast<TokenIDType>(TokenID::TK_FLT));
                return info.floating;
            }
            [[nodiscard]] std::string_view text(const TextStore& store) const noexcept
            {
                assert(id == static_cast<TokenIDType>(TokenID::TK_NAME) ||
                       id == static_cast<TokenIDType>(TokenID::TK_STRING));
                return store.resolve(info.text);
            }
        };

        static_assert(std::is_trivially_copyable_v<StreamToken>,
                      "StreamToken must stay trivially copyable for fast vector moves");

        class TokenStream {
        public:
            using value_type = StreamToken;

            TokenStream() = default;
            TokenStream(std::shared_ptr<TextStore> store,
                        std::vector<StreamToken> tokens)
                : m_text{std::move(store)}, m_tokens{std::move(tokens)}
            {}

            [[nodiscard]] const TextStore& store() const noexcept { return *m_text; }
            [[nodiscard]] TextStore& store() noexcept { return *m_text; }
            [[nodiscard]] std::shared_ptr<TextStore> shared_store() const noexcept
            {
                return m_text;
            }
            [[nodiscard]] std::vector<StreamToken>& tokens() noexcept { return m_tokens; }
            [[nodiscard]] const std::vector<StreamToken>& tokens() const noexcept
            {
                return m_tokens;
            }
            [[nodiscard]] std::size_t size() const noexcept { return m_tokens.size(); }
            [[nodiscard]] bool empty() const noexcept { return m_tokens.empty(); }
            [[nodiscard]] StreamToken& operator[](std::size_t i) noexcept
            {
                return m_tokens[i];
            }
            [[nodiscard]] const StreamToken& operator[](std::size_t i) const noexcept
            {
                return m_tokens[i];
            }
            [[nodiscard]] StreamToken& back() noexcept { return m_tokens.back(); }
            [[nodiscard]] const StreamToken& back() const noexcept { return m_tokens.back(); }
            [[nodiscard]] auto begin() noexcept { return m_tokens.begin(); }
            [[nodiscard]] auto end() noexcept { return m_tokens.end(); }
            [[nodiscard]] auto begin() const noexcept { return m_tokens.begin(); }
            [[nodiscard]] auto end() const noexcept { return m_tokens.end(); }

            [[nodiscard]] std::string_view text(const StreamToken& token) const noexcept
            {
                return m_text->resolve(token.info.text);
            }
            [[nodiscard]] std::string_view text_at(std::size_t i) const noexcept
            {
                return text(m_tokens[i]);
            }

        private:
            std::shared_ptr<TextStore> m_text;
            std::vector<StreamToken> m_tokens;
        };

        class AstDocument;

        // Context UserData for token-level parsing: resolves StreamToken text
        // through the shared TextStore and gives grammar actions the owning
        // AstDocument whose arena receives every AST node.
        struct ParserUser {
            const TextStore* store{nullptr};
            AstDocument* doc{nullptr};

            [[nodiscard]] std::string_view resolve(const StreamToken& token) const noexcept
            {
                return store->resolve(token.info.text);
            }
        };

        // Backward-compatible name for callers that only need token text.
        using TokenText = ParserUser;

        enum class LexerMode {
            tree,
            capture
        };

        // The diagnostic policy is a type parameter: BasicTokenizer<peg::diag_single>
        // keeps one expectation at the furthest failure. Tokenizer is the default
        // policy. Capture recognizes with diag_none first and, only on a lexical
        // failure, recomputes the requested policy without folding actions again.
        // Both requested policies are instantiated in lex.cpp.
        template<class Diag = peg::diag_full>
        class BasicTokenizer {
        public:
            // The lexer's grammar is over the source characters (lex_grammar.h).
            // The user pointer gives lexer actions the shared TextStore so
            // decoded escapes and source slices can be recorded as TextRefs.
            using Context = peg::Context<char, TextStore*, Diag>;

            explicit BasicTokenizer(std::string input, LexerMode mode = LexerMode::tree);

            // New owning token stream: tokens refer to source/decoded text in
            // the returned TokenStream, with no per-token string allocations.
            [[nodiscard]] TokenStream tokenize_stream();

            // Eagerly tokenize the entire input. Returns the full token stream
            // with a trailing TK_EOS sentinel. On a lexing error the element
            // before EOS is a sentinel Token with id == -1 and the caller can
            // retrieve a diagnostic via take_error(). The tokens lexed before
            // an unlexable character are still returned; after an escape that
            // is out of range (which aborts the scan) they are not.
            //
            // Compatibility adapter for existing users of owned Tokens. The
            // parser's preferred input is tokenize_stream(); its contiguous
            // StreamToken sequence supports peglib's backtracking and fold.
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
            // m_text MUST be declared before m_context: members are initialized
            // in declaration order, and Context holds a non-owning SpanSource
            // pointing into m_text->source. The shared TextStore owns the source
            // for the Tokenizer lifetime and for every TokenStream it returns.
            std::shared_ptr<TextStore> m_text;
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

            [[nodiscard]] TokenStream lex_stream();
        };

        using Tokenizer = BasicTokenizer<>;
        extern template class BasicTokenizer<>;
        extern template class BasicTokenizer<peg::diag_single>;

    } // namespace lua
}
