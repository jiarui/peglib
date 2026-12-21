#pragma once

// yueshi's Lua 5.4 lexer, as a peglib grammar (docs/DESIGN.md 3.8).
//
// The lexer is a grammar whose result type is StreamToken, and it parses the
// whole input at once: `lexer` is `+token`, and Tokenizer::tokenize_stream()
// (lex.cpp) checks that the input was consumed. What the v1 lexer did with
// on_match hooks writing into a member buffer is an ACT here; the keyword
// table and the numeral conversions are data dependent, so they live in
// lex.cpp.
//
// StreamToken carries source offsets / TextRefs into the owning TokenStream's
// TextStore; the lexer does not allocate a std::string per name or literal.
// Whitespace, line breaks and comments are values with a void body: they
// yield a default StreamToken (id == -1), and the lexer's action drops those.
//
// Parts of a token that are no token of their own (the pieces of a numeral,
// the escape codes) are member functions of the grammar, not rules: a rule
// has the grammar's result type (DESIGN.md 3.5).
//
// The old anonymous branch cuts are unnecessary here: these rules return
// directly to a token branch that then succeeds, with no later failure point.

#include <algorithm>
#include <cstddef>
#include <optional>
#include <string_view>

#include "peglib/core.h"
#include "peglib/capture.h"
#include "lua/lex.h"

namespace ys
{
    namespace lua
    {
        // Token building, in lex.cpp; the lexer grammar's actions call these.
        // Each takes the token's text and its byte range in the source.
        namespace lexconv
        {
            // A name: the id of the keyword it is, or TK_NAME referencing its
            // source slice through TextRef.
            StreamToken name_token(std::string_view text, peg::Span sp);
            // A numeral, an integer or a float by its lexical shape: every
            // hexadecimal one is an integer unless it has a fraction or a
            // binary exponent; a decimal one is a float when it has a
            // fraction, an exponent, or overflows the integer range.
            StreamToken numeral_token(std::string_view text, peg::Span sp);
            // An operator: a single character is its own id, a longer one
            // comes from the table.
            StreamToken operator_token(std::string_view text, peg::Span sp);
            // A short string: `body` is the token without its quotes. Without
            // escapes it references the source slice; escaped strings decode
            // into the TextStore arena. Throws EscapeError (lex.cpp) when an
            // escape is out of range: \ddd above 255, or \u{XXX} above
            // 0x7FFFFFFF.
            StreamToken short_string_token(TextStore& store, std::string_view body,
                                           peg::Span sp);

            // A long-bracket string: what is between [=*[ and ]=*], raw.
            template<class Ctx>
            StreamToken long_string_token(const Ctx& c, peg::Span sp)
            {
                // The level is the number of '=' in the opening bracket.
                std::size_t level = 0;
                std::size_t i = sp.start + 1; // past the first '['
                while (i < sp.end && c.at(i) == '=') {
                    ++level;
                    ++i;
                }
                // i is at the second '['. The body starts after it, plus a
                // line break if one follows the opening bracket (Lua skips it).
                std::size_t body_start = i + 1;
                if (body_start < sp.end) {
                    if (c.at(body_start) == '\r') {
                        ++body_start;
                        if (body_start < sp.end && c.at(body_start) == '\n')
                            ++body_start;
                    } else if (c.at(body_start) == '\n') {
                        ++body_start;
                    }
                }
                // The closing bracket is ']' + level x '=' + ']'.
                const std::size_t body_end = sp.end - level - 2;
                StreamToken t;
                t.id = static_cast<Token::TokenIDType>(TokenID::TK_STRING);
                t.info.text = TextRef::source(body_start, body_end - body_start);
                t.start = static_cast<std::uint32_t>(sp.start);
                t.end = static_cast<std::uint32_t>(sp.end);
                return t;
            }

            // A predicate with a class: peglib skips a branch that starts
            // with it on any character outside the class without calling it.
            struct not_linebreak_fn
            {
                static constexpr bool classified = true;
                static constexpr bool contains(char c)
                {
                    return c != '\n' && c != '\r';
                }
                constexpr bool operator()(char c) const { return contains(c); }
            };
            struct name_start_fn
            {
                static constexpr bool classified = true;
                static constexpr bool contains(char c)
                {
                    const auto u = static_cast<unsigned char>(c);
                    return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') || u == '_';
                }
                constexpr bool operator()(char c) const { return contains(c); }
            };
            struct name_cont_fn
            {
                static constexpr bool classified = true;
                static constexpr bool contains(char c)
                {
                    const auto u = static_cast<unsigned char>(c);
                    return (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
                           (u >= '0' && u <= '9') || u == '_';
                }
                constexpr bool operator()(char c) const { return contains(c); }
            };

            struct PEG_GRAMMAR(LuaLexer, StreamToken)
            {
                static constexpr auto not_linebreak() { return pred(not_linebreak_fn{}); }
                // Lua names are ASCII only. Explicit ranges, not std::isalpha:
                // that is undefined for a negative char and locale dependent.
                static constexpr auto name_start() { return pred(name_start_fn{}); }
                static constexpr auto name_cont() { return pred(name_cont_fn{}); }
                // One line break: \r\n, \n, or a lone \r. \r\n comes first
                // (ordered choice), so a lone \r cannot eat the CR of a CRLF.
                // An object, not a function: the quoted<Q>() template below
                // reaches this through common_escape(), and MSVC rejects a
                // member function template that calls an auto-returning helper
                // which calls another one (C3779).
                static constexpr auto newline = lit("\r\n") | ch('\n') | ch('\r');

                // Numerals never carry a leading sign: '-' and '+' before one
                // are operators, so `3-2` is three tokens and `-3` is two. Only
                // the exponent may have a sign.
                static constexpr auto decimal() { return +digit; }
                static constexpr auto fractional()
                {
                    return (*digit >> ch('.') >> +digit) | (+digit >> ch('.') >> *digit);
                }
                static constexpr auto signed_decimal() { return -(ch('+') | ch('-')) >> decimal(); }
                // A hexadecimal numeral (Lua 5.4 §3.1) needs an integer part
                // or a fraction part, but either may be empty: 0x.0p-3 is as
                // valid as 0x1p0 or 0xFF. A hex float needs a p-exponent.
                static constexpr auto hex_int_or_frac()
                {
                    return (+xdigit >> -(ch('.') >> *xdigit)) | (ch('.') >> +xdigit);
                }
                static constexpr auto hexadecimal()
                {
                    return ch('0') >> (ch('x') | ch('X')) >> hex_int_or_frac() >>
                           -((ch('p') | ch('P')) >> +signed_decimal());
                }
                RULE(numeral)
                {
                    return hexadecimal() |
                           ((fractional() | decimal()) >> -((ch('e') | 'E') >> -signed_decimal()));
                };
                ACT(numeral) = [](auto& c, peg::Span sp) -> StreamToken {
                    return numeral_token(c.slice(sp), sp);
                };

                RULE(name) { return name_start() >> *name_cont(); };
                ACT(name) = [](auto& c, peg::Span sp) -> StreamToken {
                    return name_token(c.slice(sp), sp);
                };

                // The escape codes both kinds of short string share (§3.1).
                static constexpr auto common_escape()
                {
                    return ch('a') | ch('b') | ch('f') | ch('n') | ch('r') | ch('t') | ch('v') |
                           // An escaped backslash, and a real line break after
                           // the backslash (a continuation).
                           ch('\\') | newline |
                           // \z skips the whitespace that follows it, line
                           // breaks included (the lexer's own whitespace stops
                           // at a line break).
                           (ch('z') >> +set(" \f\t\v\n\r")) |
                           // \ddd: one to three digits. Greedy 1-then-optional-2
                           // takes up to three.
                           (digit >> -digit >> -digit) | (2 * xdigit) |
                           (ch('u') >> ch('{') >> *xdigit >> ch('}'));
                }
                // Any character but the quote, and not a line break: a short
                // string must not run over a raw newline (§3.1), so a missing
                // close quote is an error at that string, not in a later line.
                template<char Q>
                struct body_char
                {
                    static constexpr bool classified = true;
                    static constexpr bool contains(char c)
                    {
                        return c != Q && c != '\n' && c != '\r';
                    }
                    constexpr bool operator()(char c) const { return contains(c); }
                };
                // A short string quoted with Q: Q (escape | body char)* Q.
                template<char Q>
                static constexpr auto quoted()
                {
                    return ch(Q) >> *((ch('\\') >> (common_escape() | ch(Q))) | pred(body_char<Q>{})) >>
                           ch(Q);
                }
                RULE(string_short) { return quoted<'\''>() | quoted<'"'>(); };
                ACT(string_short) = [](auto& c, peg::Span sp) -> StreamToken {
                    return short_string_token(*c.user(),
                                              c.slice(sp.start + 1, sp.end - sp.start - 2), sp);
                };

                // The long-bracket matcher (a match-time primitive): the level
                // of the opening bracket, the number of '=' between the two
                // brackets, decides where the string ends, which no PEG can
                // express. It reads the input and reports the span consumed.
                // Its class is '[' and it never matches empty, so a branch
                // that starts with it is skipped on any other character
                // without calling it.
                struct long_bracket_fn
                {
                    static constexpr bool classified = true;
                    static constexpr bool zero_width = false;
                    static constexpr bool contains(char c) noexcept { return c == '['; }

                    template<class Ctx>
                    std::optional<peg::Span> operator()(Ctx& c, peg::Span) const
                    {
                        const std::size_t pos = c.mark();
                        if (pos + 2 > c.input_size() || c.at(pos) != '[')
                            return std::nullopt;
                        std::size_t level = 0;
                        std::size_t i = pos + 1;
                        while (i < c.input_size() && c.at(i) == '=') {
                            ++level;
                            ++i;
                        }
                        if (i >= c.input_size() || c.at(i) != '[')
                            return std::nullopt;
                        ++i;
                        // A line break right after the opening bracket is skipped.
                        if (i < c.input_size()) {
                            if (c.at(i) == '\r') {
                                ++i;
                                if (i < c.input_size() && c.at(i) == '\n')
                                    ++i;
                            } else if (c.at(i) == '\n') {
                                ++i;
                            }
                        }
                        std::size_t scan = i;
                        while (scan + level + 2 <= c.input_size()) {
                            if (c.at(scan) == ']' && c.at(scan + level + 1) == ']') {
                                bool ok = true;
                                for (std::size_t j = 0; j < level; ++j) {
                                    if (c.at(scan + 1 + j) != '=') {
                                        ok = false;
                                        break;
                                    }
                                }
                                if (ok)
                                    return peg::Span{pos, scan + level + 2};
                            }
                            ++scan;
                        }
                        return std::nullopt;
                    }
                };
                static constexpr long_bracket_fn long_bracket{};
                // The matcher's span is the rule's: the whole bracket.
                RULE(string_long) { return matcher(long_bracket); };
                ACT(string_long) = [](auto& c, peg::Span, peg::Span whole) -> StreamToken {
                    return long_string_token(c, whole);
                };
                // Both forms yield a Token: the rule is transparent.
                RULE(string_literal) { return string_short | string_long; };

                // A comment is -- and then either a long bracket, which the
                // matcher consumes whole, or the rest of the line. The line
                // break that ends the second kind is optional, so a comment
                // at the end of the input without a newline is still one.
                // Neither yields a token: the first says so (its body yields a
                // span), the second has a void body.
                RULE(comment_long) { return matcher(long_bracket); };
                ACT(comment_long) = [](auto&, peg::Span, peg::Span) -> StreamToken {
                    return StreamToken{};
                };
                RULE(comment_line) { return *not_linebreak() >> -newline; };
                RULE(comment) { return ch('-') >> ch('-') >> (comment_long | comment_line); };

                // Whitespace between tokens never spans a line break.
                RULE(ws) { return +set(" \f\t\v"); };
                // A line break between tokens. No token: a void body.
                RULE(linebreak) { return newline; };

                // The operator table: the longer ones first.
                RULE(ops)
                {
                    return lit("...") | lit("..") | lit("<<") | lit(">>") | lit("//") | lit("==") |
                           lit("~=") | lit("<=") | lit(">=") | lit("::") | ch('+') | ch('-') |
                           ch('*') | ch('/') | ch('%') | ch('^') | ch('#') | ch('&') | ch('~') |
                           ch('|') | ch('<') | ch('>') | ch('=') | ch('(') | ch(')') | ch('{') |
                           ch('}') | ch('[') | ch(']') | ch(';') | ch(':') | ch(',') | ch('.');
                };
                ACT(ops) = [](auto& c, peg::Span sp) -> StreamToken {
                    return operator_token(c.slice(sp), sp);
                };

                RULE(token)
                {
                    return comment | ws | numeral | name | string_literal | ops | linebreak;
                };
                // As many tokens as the input holds. The rules that yield no
                // token give a default StreamToken (id == -1); it is dropped here.
                RULE(lexer, std::vector<StreamToken>) { return +token; };
                ACT(lexer) = [](auto&, peg::Span, std::vector<StreamToken> v) -> std::vector<StreamToken> {
                    v.erase(std::remove_if(v.begin(),
                                           v.end(),
                                           [](const StreamToken& t) { return t.id == -1; }),
                            v.end());
                    return v;
                };
                PEG_START(lexer);
            };
        } // namespace lexconv
    } // namespace lua
} // namespace ys
