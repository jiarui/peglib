#pragma once
#include <algorithm>
#include <cassert>
#include <climits> // UCHAR_MAX (used for the TokenID base offset below)
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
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

        // The diagnostic policy is a type parameter: BasicTokenizer<peg::diag_single>
        // keeps one expectation at the furthest failure. Tokenizer is the default
        // policy. Both policies run the RecognitionTable lexer once and are
        // instantiated in lex.cpp.
        template<class Diag = peg::diag_full>
        class BasicTokenizer {
        public:
            // The lexer's grammar is over the source characters (lex_grammar.h).
            // The user pointer gives lexer Reducers the shared TextStore so
            // decoded escapes and source slices can be recorded as TextRefs.
            using Context = peg::Context<char, TextStore*, Diag>;

            explicit BasicTokenizer(std::string input);

            // Eagerly tokenize the entire input on the RecognitionTable lexer
            // into an owning TokenStream with no per-token string allocations.
            // Returns the token stream with a trailing TK_EOS sentinel. On a
            // lexing error the element before EOS is a sentinel token with
            // id == -1 and the caller can retrieve a diagnostic via take_error().
            // Tokens lexed before an unlexable character are still returned;
            // after an out-of-range escape (which aborts the scan) they are not.
            // The contiguous StreamToken sequence is parsed directly by BasicParser.
            [[nodiscard]] TokenStream tokenize_stream();

            // Pop the furthest lexing failure (if any) formatted as
            // "file:line:col: error: expected ...". Returns std::nullopt when
            // the last tokenize_stream() run had no error. The Tokenizer keeps
            // the input alive so a peg::SourceMap can be built on demand.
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
            // An out-of-range escape (\ddd > 255 or \u{...} > 0x7FFFFFFF) in a
            // short string. The string rule's Reducer throws it (lex.cpp,
            // EscapeError); lex_stream() catches that and keeps what it says:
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
