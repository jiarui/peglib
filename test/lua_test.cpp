// Lua 5.4, as v2 grammars: the lexer of v1's lua_lex.cpp rewritten the way
// docs/DESIGN.md 3.8 describes it, and the grammar subset of v1's lua.cpp.
//
// The lexer is a grammar whose result type is Token and which parses the
// whole input at once. Whitespace, line breaks and comments are rules with a
// void body and no ACT: they yield a default Token (id == -1, the "no token"
// sentinel), and the lexer's action drops those. What v1 did with on_match
// hooks writing into a member buffer is an ACT here; the keyword table and
// the numeral conversions live in actions. A bad escape throws from its
// action, where v1 noted it down for later.
//
// Two things in the lexer are patterns to copy: the parts of a token that
// are no token of their own are member functions of the grammar, not rules
// (a rule has the grammar's result type, DESIGN.md 3.5); and the operator
// table is one alternation of 32 branches - the chain a lexer writes, and
// the one that hit MSVC's C1202 while children still lived in std::tuple
// (DESIGN.md 4.5).
//
// The grammar subset is v1's with one line added: PEG_SKIPPER(space), so
// its statements can be written with spaces in them.
#include "doctest.h"

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <variant>
#include <vector>

#include "support.hpp"

enum class TokenID : std::intmax_t
{
    TK_NONE = -1, // whitespace, a comment: no token
    TK_AND = UCHAR_MAX + 1,
    TK_BREAK,
    TK_DO,
    TK_ELSE,
    TK_ELSEIF,
    TK_END,
    TK_FALSE,
    TK_FOR,
    TK_FUNCTION,
    TK_GOTO,
    TK_IF,
    TK_IN,
    TK_LOCAL,
    TK_NIL,
    TK_NOT,
    TK_OR,
    TK_REPEAT,
    TK_RETURN,
    TK_THEN,
    TK_TRUE,
    TK_UNTIL,
    TK_WHILE,
    /* other terminal symbols */
    TK_IDIV,
    TK_CONCAT,
    TK_EQ,
    TK_GE,
    TK_LE,
    TK_NE,
    TK_SHL,
    TK_SHR,
    TK_DBCOLON,
    TK_EOS,
    TK_FLT,
    TK_INT,
    TK_NAME,
    TK_STRING
};

struct Token
{
    using TokenInfo = std::variant<std::monostate, long long, double, std::string>;

    Token() = default;
    Token(TokenID i) : id{i} {}
    Token(TokenID i, TokenInfo info_) : id{i}, info{std::move(info_)} {}
    explicit Token(std::string s) : id{TokenID::TK_NAME}, info{std::move(s)} {}

    TokenID id = TokenID::TK_NONE;
    TokenInfo info;
};

namespace
{

constexpr unsigned char uc(char c)
{
    return static_cast<unsigned char>(c);
}

constexpr auto is_name_start = [](char c) {
    return std::isalpha(uc(c)) || c == '_';
};
constexpr auto is_name_char = [](char c) {
    return std::isalnum(uc(c)) || c == '_';
};
constexpr auto is_string_char = [](char c) {
    return c != '\'' && c != '\\' && c != '\r' && c != '\n';
};

struct Keyword
{
    std::string_view name;
    TokenID id;
};

// Lua's reserved words, and its operators of more than one character.
constexpr Keyword keywords[]{{"and", TokenID::TK_AND},
                             {"break", TokenID::TK_BREAK},
                             {"do", TokenID::TK_DO},
                             {"else", TokenID::TK_ELSE},
                             {"elseif", TokenID::TK_ELSEIF},
                             {"end", TokenID::TK_END},
                             {"false", TokenID::TK_FALSE},
                             {"for", TokenID::TK_FOR},
                             {"function", TokenID::TK_FUNCTION},
                             {"goto", TokenID::TK_GOTO},
                             {"if", TokenID::TK_IF},
                             {"in", TokenID::TK_IN},
                             {"local", TokenID::TK_LOCAL},
                             {"nil", TokenID::TK_NIL},
                             {"not", TokenID::TK_NOT},
                             {"or", TokenID::TK_OR},
                             {"repeat", TokenID::TK_REPEAT},
                             {"return", TokenID::TK_RETURN},
                             {"then", TokenID::TK_THEN},
                             {"true", TokenID::TK_TRUE},
                             {"until", TokenID::TK_UNTIL},
                             {"while", TokenID::TK_WHILE}};

constexpr Keyword operators[]{{"//", TokenID::TK_IDIV},
                              {"...", TokenID::TK_CONCAT},
                              {"==", TokenID::TK_EQ},
                              {">=", TokenID::TK_GE},
                              {"<=", TokenID::TK_LE},
                              {"~=", TokenID::TK_NE},
                              {"<<", TokenID::TK_SHL},
                              {">>", TokenID::TK_SHR},
                              {"::", TokenID::TK_DBCOLON}};

template<std::size_t N>
TokenID lookup(const Keyword (&table)[N], std::string_view text, TokenID fallback)
{
    for (const Keyword& k : table) {
        if (k.name == text) {
            return k.id;
        }
    }
    return fallback;
}

// The keyword table is data, so it lives in an action, not in the grammar.
Token keyword_or_name(std::string_view s)
{
    const TokenID id = lookup(keywords, s, TokenID::TK_NONE);
    return id == TokenID::TK_NONE ? Token{std::string{s}} : Token{id};
}

// A numeral with a fraction or an exponent is a float; so is a hexadecimal
// one with a binary exponent. The rest are integers.
Token numeral_token(std::string_view s)
{
    const bool hex = s.size() > 1 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X');
    const bool real =
        s.find('.') != std::string_view::npos ||
        (hex ? (s.find('p') != std::string_view::npos || s.find('P') != std::string_view::npos)
             : (s.find('e') != std::string_view::npos || s.find('E') != std::string_view::npos));
    const std::string text{s};
    if (real) {
        return Token{TokenID::TK_FLT, std::strtod(text.c_str(), nullptr)};
    }
    return Token{TokenID::TK_INT, std::strtoll(text.c_str(), nullptr, hex ? 16 : 10)};
}

int hex_value(char c)
{
    return c <= '9' ? c - '0' : c <= 'F' ? c - 'A' + 10 : c - 'a' + 10;
}

// Decodes the escapes of a short string's body. The grammar has already
// checked the shape of each escape; what is left is the range.
std::string lua_unescape(std::string_view s)
{
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\') {
            out.push_back(s[i]);
            continue;
        }
        const char e = s[++i];
        switch (e) {
        case 'a':
            out.push_back('\a');
            break;
        case 'b':
            out.push_back('\b');
            break;
        case 'f':
            out.push_back('\f');
            break;
        case 'n':
            out.push_back('\n');
            break;
        case 'r':
            out.push_back('\r');
            break;
        case 't':
            out.push_back('\t');
            break;
        case 'v':
            out.push_back('\v');
            break;
        case '\\':
            out.push_back('\\');
            break;
        case '\'':
            out.push_back('\'');
            break;
        case '\n':
            out.push_back('\n');
            break;
        case 'z': // skips the whitespace that follows
            while (i + 1 < s.size() && std::isspace(uc(s[i + 1]))) {
                ++i;
            }
            break;
        case 'x': {
            const int v = hex_value(s[i + 1]) * 16 + hex_value(s[i + 2]);
            i += 2;
            out.push_back(static_cast<char>(v));
            break;
        }
        case 'u': {
            unsigned cp = 0;
            i += 2; // past 'u' and '{'
            while (s[i] != '}') {
                cp = cp * 16 + static_cast<unsigned>(hex_value(s[i]));
                if (cp > 0x7FFFFFFFu) {
                    throw std::runtime_error("UTF-8 value too large");
                }
                ++i;
            }
            if (cp < 0x80) {
                out.push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else if (cp < 0x10000) {
                out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            break;
        }
        default: { // \ddd: one to three decimal digits
            int v = e - '0';
            while (i + 1 < s.size() && s[i + 1] >= '0' && s[i + 1] <= '9') {
                v = v * 10 + (s[++i] - '0');
            }
            if (v > 255) {
                throw std::runtime_error("decimal escape too large");
            }
            out.push_back(static_cast<char>(v));
            break;
        }
        }
    }
    return out;
}

std::string text_of(const Token& t)
{
    return std::get<std::string>(t.info);
}

} // namespace

// The lexer. An unterminated short string has an explicit commit after its
// opening quote; the other token branches need no trailing cut.
struct PEG_GRAMMAR(LuaLex, Token)
{
    RULE(ws) { return +set(" \t\n\v\f\r"); };
    RULE(linebreak) { return eol; };
    RULE(comment) { return lit("--") >> *(!eol >> any) >> (eol | eof); };
    RULE(names) { return lexeme(pred(is_name_start) >> *pred(is_name_char)); };
    ACT(names) = [](auto& c, peg::Span sp) -> Token {
        return keyword_or_name(c.slice(sp));
    };
    // Parts of a token that are no token of their own are expressions, not
    // rules: a rule has the grammar's result type. As member functions they
    // see every rule handle.
    static constexpr auto decimal() { return -(ch('+') | '-') >> +digit; }
    static constexpr auto fractional()
    {
        return -(ch('+') | '-') >> ((digit >> '.' >> +digit) | (+digit >> '.' >> *digit));
    }
    static constexpr auto hexadecimal()
    {
        return ch('0') >> (ch('x') | 'X') >> +xdigit >> -(ch('.') >> +xdigit) >>
               -((ch('p') | 'P') >> decimal());
    }
    RULE(numeral)
    {
        return lexeme(hexadecimal() |
                      ((fractional() | decimal()) >> -((ch('e') | 'E') >> decimal())));
    };
    ACT(numeral) = [](auto& c, peg::Span sp) -> Token {
        return numeral_token(c.slice(sp));
    };
    static constexpr auto dec_escape()
    {
        return (digit >> digit >> digit) | (digit >> digit) | digit;
    }
    // \z skips the whitespace that follows it, if any.
    static constexpr auto escape()
    {
        return ch('\\') >>
               (set("abfnrtv\\'\"") | (lit("z") >> *set(" \t\n\v\f\r")) | dec_escape() |
                (lit("x") >> xdigit >> xdigit) | (lit("u") >> ch('{') >> +xdigit >> '}'));
    }
    static constexpr auto string_content() { return pred(is_string_char); }
    RULE(string_literal)
    {
        return lexeme(commit(ch('\'') >> cut >> *(string_content() | escape()) >> ch('\'')));
    };
    ACT(string_literal) = [](auto& c, peg::Span sp) -> Token {
        const std::string body = c.slice(sp);
        return Token{TokenID::TK_STRING,
                     lua_unescape(std::string_view{body}.substr(1, body.size() - 2))};
    };
    RULE(ops)
    {
        return lit("//") | lit("...") | lit("==") | lit(">=") | lit("<=") | lit("~=") | lit("<<") |
               lit(">>") | lit("::") | ch('+') | ch('-') | ch('*') | ch('/') | ch('%') | ch('^') |
               ch('#') | ch('&') | ch('~') | ch('|') | ch('<') | ch('>') | ch('=') | ch(':') |
               ch(',') | ch(';') | ch('.') | ch('[') | ch(']') | ch('{') | ch('}') | ch('(') |
               ch(')');
    };
    ACT(ops) = [](auto& c, peg::Span sp) -> Token {
        const std::string s = c.slice(sp);
        if (s.size() == 1) {
            return Token{static_cast<TokenID>(s[0])}; // a single character is its own id
        }
        return Token{lookup(operators, s, TokenID::TK_NONE)};
    };
    RULE(token) { return names | numeral | string_literal | comment | ops | ws | linebreak; };
    RULE(lexer, std::vector<Token>) { return +token >> eof; };
    ACT(lexer) = [](auto&, peg::Span, std::vector<Token> v) -> std::vector<Token> {
        v.erase(std::remove_if(
                    v.begin(), v.end(), [](const Token& t) { return t.id == TokenID::TK_NONE; }),
                v.end());
        return v;
    };
    PEG_START(lexer);
};

namespace
{

// Lexes `in` whole: the tokens, whitespace and comments left out.
std::vector<Token> lex_all(std::string_view in)
{
    const std::string input{in};
    peg::Context ctx{input};
    auto tokens = LuaLex::parse_ast(ctx);
    return tokens.has_value() ? std::move(*tokens) : std::vector<Token>{};
}

} // namespace

// ---------------------------------------------------------------------------
// The lexer
// ---------------------------------------------------------------------------

TEST_CASE("lua-lex-token")
{
    {
        const auto t = lex_all("if test");
        REQUIRE(t.size() == 2);
        CHECK(t[0].id == TokenID::TK_IF);
        CHECK(t[1].id == TokenID::TK_NAME);
        CHECK(text_of(t[1]) == "test");
    }
    {
        const auto t = lex_all("if true here");
        REQUIRE(t.size() == 3);
        CHECK(t[0].id == TokenID::TK_IF);
        CHECK(t[1].id == TokenID::TK_TRUE);
        CHECK(t[2].id == TokenID::TK_NAME);
    }
}

TEST_CASE("lua-lex-names")
{
    {
        const auto t = lex_all("   print");
        REQUIRE(t.size() == 1);
        CHECK(t[0].id == TokenID::TK_NAME);
        CHECK(text_of(t[0]) == "print");
    }
    {
        const auto t = lex_all("a_1 _b\n_c9");
        REQUIRE(t.size() == 3);
        CHECK(text_of(t[0]) == "a_1");
        CHECK(text_of(t[1]) == "_b");
        CHECK(text_of(t[2]) == "_c9");
    }
    for (const Keyword& k : keywords) {
        const auto t = lex_all(k.name);
        REQUIRE(t.size() == 1);
        CHECK(t[0].id == k.id);
    }
    // A keyword is one only as a whole name.
    const auto t = lex_all("ifx endif");
    REQUIRE(t.size() == 2);
    CHECK(t[0].id == TokenID::TK_NAME);
    CHECK(t[1].id == TokenID::TK_NAME);
}

TEST_CASE("lua-lex-number")
{
    struct Want
    {
        std::string_view text;
        TokenID id;
        long long i;
        double d;
    };
    const Want cases[]{
        {"123", TokenID::TK_INT, 123, 0.0},
        {"3", TokenID::TK_INT, 3, 0.0},
        {"345", TokenID::TK_INT, 345, 0.0},
        {"0xff", TokenID::TK_INT, 255, 0.0},
        {"0xBEBADA", TokenID::TK_INT, 0xBEBADA, 0.0},
        {"-7", TokenID::TK_INT, -7, 0.0},
        {"3.0", TokenID::TK_FLT, 0, 3.0},
        {"3.1416", TokenID::TK_FLT, 0, 3.1416},
        {"314.16e-2", TokenID::TK_FLT, 0, 3.1416},
        {"0.31416E1", TokenID::TK_FLT, 0, 3.1416},
        {"34e1", TokenID::TK_FLT, 0, 340.0},
        {"0x0.1E", TokenID::TK_FLT, 0, 30.0 / 256}, // E is a hex digit here
        {"0xA23p-4", TokenID::TK_FLT, 0, 2595.0 / 16},
        {"0X1.921FB54442D18P+1", TokenID::TK_FLT, 0, 3.141592653589793},
    };
    for (const Want& w : cases) {
        const auto t = lex_all(w.text);
        REQUIRE(t.size() == 1);
        CHECK(t[0].id == w.id);
        if (w.id == TokenID::TK_INT) {
            CHECK(std::get<long long>(t[0].info) == w.i);
        } else {
            CHECK(std::fabs(std::get<double>(t[0].info) - w.d) < 1e-12);
        }
    }
}

TEST_CASE("lua-lex-comment")
{
    CHECK(lex_all("--adfasdb\n").empty());
    {
        const auto t = lex_all("-- c\nx --c2\ny -- no newline at the end");
        REQUIRE(t.size() == 2);
        CHECK(text_of(t[0]) == "x");
        CHECK(text_of(t[1]) == "y");
    }
    CHECK(lex_all("--").empty());
}

TEST_CASE("lua-lex-string")
{
    {
        const auto t = lex_all("'abc'");
        REQUIRE(t.size() == 1);
        CHECK(t[0].id == TokenID::TK_STRING);
        CHECK(text_of(t[0]) == "abc");
    }
    // A short string does not run over a newline: the token is cut after the
    // quote, so the lexer fails there instead of matching anything.
    CHECK(lex_all("'abc\n123'").empty());
    {
        // Decimal, hex and \u escapes, and \z with the whitespace it skips.
        const auto t = lex_all("'\\65\\065\\x41\\u{48}\\z\n   x'");
        REQUIRE(t.size() == 1);
        CHECK(text_of(t[0]) == "AAAHx");
    }
    {
        // \z with nothing to skip.
        const auto t = lex_all("'a\\zb'");
        REQUIRE(t.size() == 1);
        CHECK(text_of(t[0]) == "ab");
    }
    {
        // Empty, both kinds of quote in one string, and a code point.
        const auto t = lex_all("'' '\\'\"' '\\u{4e2d}'");
        REQUIRE(t.size() == 3);
        CHECK(text_of(t[0]) == "");
        CHECK(text_of(t[1]) == "'\"");
        CHECK(text_of(t[2]) == "\xe4\xb8\xad");
    }
    // An unterminated string is a committed failure: the cut after the quote.
    {
        const std::string in{"'abc"};
        peg::Context ctx{in};
        CHECK_FALSE(LuaLex::parse_ast(ctx).has_value());
        CHECK(ctx.take_error().has_value());
    }
    // An escape out of range throws from the action.
    {
        const std::string in{"x '\\256' y"};
        peg::Context ctx{in};
        CHECK(v2test::throws<std::runtime_error>([&] { (void)LuaLex::parse_ast(ctx); }));
    }
}

TEST_CASE("lua-lex-tokens")
{
    {
        const auto t = lex_all("print('hello world')");
        REQUIRE(t.size() == 4);
        CHECK(t[0].id == TokenID::TK_NAME);
        CHECK(text_of(t[0]) == "print");
        CHECK(t[1].id == static_cast<TokenID>('('));
        CHECK(t[2].id == TokenID::TK_STRING);
        CHECK(text_of(t[2]) == "hello world");
        CHECK(t[3].id == static_cast<TokenID>(')'));
    }
    {
        // A line of Lua: a keyword, a name, operators, an integer, a float.
        const auto t = lex_all("local x = 3 + 4.5 // 2 -- comment");
        REQUIRE(t.size() == 8);
        const TokenID want[]{TokenID::TK_LOCAL,
                             TokenID::TK_NAME,
                             static_cast<TokenID>('='),
                             TokenID::TK_INT,
                             static_cast<TokenID>('+'),
                             TokenID::TK_FLT,
                             TokenID::TK_IDIV,
                             TokenID::TK_INT};
        for (std::size_t i = 0; i < 8; ++i) {
            CHECK(t[i].id == want[i]);
        }
        CHECK(text_of(t[1]) == "x");
        CHECK(std::get<long long>(t[3].info) == 3);
        CHECK(std::get<double>(t[5].info) == 4.5);
    }
    {
        // The longest operator wins.
        const auto t = lex_all("a<<b==c...d::e");
        REQUIRE(t.size() == 9);
        CHECK(t[1].id == TokenID::TK_SHL);
        CHECK(t[3].id == TokenID::TK_EQ);
        CHECK(t[5].id == TokenID::TK_CONCAT);
        CHECK(t[7].id == TokenID::TK_DBCOLON);
    }
    CHECK(lex_all("").empty());
    CHECK(lex_all("  \t\n-- only a comment").empty());
}

// ---------------------------------------------------------------------------
// A subset of the Lua grammar over characters, as v1's lua.cpp had it: names
// are 'a', strings are "hello", numerals are 10. Structure only. The skipper
// is the one thing v2 adds in a line (v1 threaded no spaces at all).
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(LuaToy, void)
{
    RULE(space) { return +set(" \t\n\r"); };
    RULE(Name) { return ch('a'); };
    RULE(LiteralString) { return lit("\"hello\""); };
    RULE(Numeral) { return lit("10"); };
    RULE(unop) { return ch('-') | lit("not") | ch('#') | ch('~'); };
    RULE(binop) { return lit("//") | ch('+'); };
    RULE(fieldsep) { return ch(',') | ch(';'); };
    RULE(field)
    {
        return (ch('[') >> expr >> ch(']') >> ch('=') >> expr) | (Name >> ch('=') >> expr) | expr;
    };
    RULE(fieldlist) { return field >> *(fieldsep >> field) >> -fieldsep; };
    RULE(tableconstructor) { return ch('{') >> -fieldlist >> ch('}'); };
    RULE(namelist) { return Name >> *(ch(',') >> Name); };
    RULE(parlist) { return namelist >> (-(ch(',') >> lit("...")) | lit("...")); };
    RULE(retstat) { return lit("return") >> -explist >> ch(';'); };
    RULE(block) { return *stat_rule >> -retstat; };
    RULE(funcbody) { return ch('(') >> -parlist >> ch(')') >> block >> lit("end"); };
    RULE(functiondef) { return lit("function") >> funcbody; };
    RULE(explist) { return expr >> *(ch(',') >> expr); };
    RULE(args) { return (ch('(') >> -explist >> ch(')')) | tableconstructor | LiteralString; };
    RULE(functioncall) { return (prefixexp >> args) | (prefixexp >> ch(':') >> Name >> args); };
    RULE(var)
    {
        return Name | (prefixexp >> ch('[') >> expr >> ch(']')) | (prefixexp >> ch('.') >> Name);
    };
    RULE(prefixexp) { return var | functioncall | (ch('(') >> expr >> ch(')')); };
    RULE(varlist) { return var >> *(ch(',') >> var); };
    RULE(funcname) { return Name >> *(ch('.') >> Name) >> -(ch(':') >> Name); };
    RULE(label) { return lit("::") >> Name >> lit("::"); };
    RULE(attrib) { return -(ch('<') >> Name >> ch('.')); };
    RULE(attnamlist) { return Name >> attrib >> *(ch(',') >> Name >> attrib); };
    // `stat` is a function of the Windows CRT; the rule is stat_rule, as in v1.
    RULE(stat_rule)
    {
        return ch(';') | (varlist >> ch('=') >> explist) | functioncall | label | lit("break") |
               (lit("goto") >> Name) | (lit("do") >> block >> lit("end")) |
               (lit("while") >> expr >> lit("do") >> block >> lit("end")) |
               (lit("repeat") >> block >> lit("until") >> expr) |
               (lit("if") >> expr >> lit("then") >> block >>
                *(lit("elseif") >> expr >> lit("then") >> block) >> -(lit("else") >> block) >>
                lit("end")) |
               (lit("for") >> Name >> ch('=') >> expr >> ch(',') >> expr >> -(ch(',') >> expr) >>
                lit("do") >> block >> lit("end")) |
               (lit("for") >> namelist >> lit("in") >> explist >> lit("do") >> block >>
                lit("end")) |
               (lit("function") >> funcname >> funcbody) |
               (lit("local") >> lit("function") >> Name >> funcbody) |
               (lit("local") >> attnamlist >> -(ch('-') >> explist));
    };
    RULE(chunk) { return block; };
    RULE(expr)
    {
        return lit("nil") | lit("false") | lit("true") | lit("...") | functiondef | prefixexp |
               tableconstructor | (expr >> binop >> expr) | (unop >> expr) | Numeral |
               LiteralString;
    };
    RULE(expr1) { return (expr1 >> binop >> expr1) | Numeral; };
    RULE(aaaa) { return lit("abc"); };
    RULE(bbbb) { return lit("abb") | aaaa; };
    PEG_SKIPPER(space);
    PEG_START(chunk);
};

namespace
{

// Parses `rule` at the start of `in`: true when it consumed all of it.
template<class Tag>
bool whole(peg::rule_ref<Tag> rule, std::string_view in)
{
    const std::string input{in};
    peg::Context ctx{input};
    return LuaToy::parse(rule, ctx) && ctx.ended();
}

} // namespace

TEST_CASE("lua-toy: unary operators")
{
    for (std::string_view in : {"-", "not", "#", "~"}) {
        CHECK(whole(LuaToy::unop, in));
    }
    CHECK_FALSE(LuaToy::parse_string(LuaToy::unop, "+"));
}

TEST_CASE("lua-toy: expressions")
{
    // The left-recursive branch grows only when nothing before it matches
    // whole: `a` is a prefixexp, so expr stops there, while `10+10` has to go
    // through `expr binop expr`.
    CHECK(whole(LuaToy::expr, "10+10"));
    CHECK(whole(LuaToy::expr, "10 + 10 // 10"));
    CHECK(whole(LuaToy::expr, "-10"));
    CHECK(whole(LuaToy::expr, "(10+10)"));
    // A partial match is a match: parse() does not ask for the end of input.
    CHECK(LuaToy::parse_string(LuaToy::expr, "10+"));
}

TEST_CASE("lua-toy: statements, the skipper between their tokens")
{
    for (std::string_view in : {"a=10+10+10",
                                "a=10;",
                                "return a;",
                                "do a=10 end while a do end",
                                "if 10 then elseif a then else end",
                                "while a do end"}) {
        CHECK(whole(LuaToy::chunk, in));
    }
}

TEST_CASE("lua-toy: a keyword or a name, and the left-recursive loop")
{
    CHECK(whole(LuaToy::bbbb, "abc")); // "abb" fails on c, "abc" is the other branch
    CHECK(whole(LuaToy::bbbb, "abb"));
    CHECK(whole(LuaToy::expr1, "10 + 10 + 10 // 10"));
    const std::string dot = LuaToy::to_dot();
    CHECK(dot.find("\"expr\" -> \"expr\";\n") != std::string::npos); // the left-recursive branch
    CHECK(dot.find("\"chunk\" [peripheries=2];\n") != std::string::npos);
    CHECK(dot.find("\"stat_rule\" -> \"expr\";\n") != std::string::npos);
    CHECK(dot.find("\"chunk\" -> \"space\" [style=dashed];\n") != std::string::npos); // the skipper
}
