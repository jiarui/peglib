// JSON, as a v2 grammar: a real-world example of the whole surface at work.
//
//   value   = literal | number | object | array | string   (each branch cuts)
//   object  = '{' (member (',' member)*)? '}'
//   member  = string ':' value
//   array   = '[' (value (',' value)*)? ']'
//
// The rules build a DOM through ACT: parse_ast returns a Json. One
// PEG_SKIPPER line replaces the `>> ws >>` that a grammar without a skipper
// threads between every pair of terminals. Ported from v1's json_test.cpp
// and json_skipper_test.cpp, which could only check that an input matched.
#include "doctest.h"

#include <map>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include "support.hpp"

namespace
{

using Array = std::vector<struct Json>;
using Object = std::map<std::string, struct Json>;

struct Json
{
    std::variant<std::nullptr_t, bool, double, std::string, Array, Object> v;

    bool operator==(const Json&) const = default;
};

// Text of a parsed JSON document, for the failure messages.
std::string text(const peg::Context<char>& ctx, peg::Span sp)
{
    return ctx.slice(sp);
}

// Decodes the escapes of a JSON string body (without the quotes).
std::string unescape(std::string_view s)
{
    std::string out;
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '\\' || i + 1 >= s.size()) {
            out.push_back(s[i]);
            continue;
        }
        const char e = s[++i];
        switch (e) {
        case '"':
            out.push_back('"');
            break;
        case '\\':
            out.push_back('\\');
            break;
        case '/':
            out.push_back('/');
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
        case 'u': {
            unsigned cp = 0;
            for (int k = 0; k < 4 && i + 1 < s.size(); ++k) {
                const char h = s[++i];
                cp = cp * 16 + static_cast<unsigned>(h <= '9'   ? h - '0'
                                                     : h <= 'F' ? h - 'A' + 10
                                                                : h - 'a' + 10);
            }
            // UTF-8 (BMP only).
            if (cp < 0x80) {
                out.push_back(static_cast<char>(cp));
            } else if (cp < 0x800) {
                out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            } else {
                out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
                out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
                out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
            }
            break;
        }
        default:
            out.push_back(e);
            break;
        }
    }
    return out;
}

constexpr auto is_json_space = [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
};

constexpr auto is_string_char = [](char c) {
    return c != '"' && c != '\\' && static_cast<unsigned char>(c) >= 0x20;
};

// Builders for expected values.
Json jbool(bool b)
{
    return Json{b};
}
Json jnum(double d)
{
    return Json{d};
}
Json jstr(std::string s)
{
    return Json{s};
}
Json jnull()
{
    return Json{};
}
Json jarray(Array a)
{
    return Json{std::move(a)};
}
Json jobject(Object o)
{
    return Json{std::move(o)};
}

} // namespace

struct PEG_GRAMMAR(JsonG, Json)
{
    RULE(ws) { return *pred(is_json_space); };
    RULE(literal) { return lit("true") | lit("false") | lit("null"); };
    ACT(literal) = [](auto& c, peg::Span sp) -> Json {
        const std::string t = text(c, sp);
        return t == "true" ? jbool(true) : t == "false" ? jbool(false) : jnull();
    };
    // Parts that carry no value of their own are expressions, not rules (a
    // rule has the grammar's result type). As member functions they see every
    // rule handle, whatever the order of the lines.
    static constexpr auto integer() { return -ch('-') >> (ch('0') | (rng('1', '9') >> *digit)); }
    static constexpr auto exp_part() { return (ch('e') | 'E') >> -(ch('+') | '-') >> +digit; }
    static constexpr auto escape()
    {
        return ch('\\') >> (set("\"\\/bfnrt") | (lit("u") >> 4 * xdigit));
    }
    RULE(number) { return lexeme(integer() >> -(ch('.') >> +digit) >> -exp_part()); };
    ACT(number) = [](auto& c, peg::Span sp) -> Json {
        return jnum(std::stod(text(c, sp)));
    };
    RULE(string) { return lexeme(ch('"') >> *(escape() | pred(is_string_char)) >> ch('"')); };
    ACT(string) = [](auto& c, peg::Span sp) -> Json {
        return jstr(unescape(std::string_view{text(c, sp)}.substr(1, sp.end - sp.start - 2)));
    };
    // A helper rule keeps its body's shape only by declaring it.
    RULE(elements, std::tuple<Json, std::vector<Json>>) { return value >> *(ch(',') >> value); };
    RULE(array) { return ch('[') >> -elements >> ch(']'); };
    ACT(array) =
        [](auto&, peg::Span, std::optional<std::tuple<Json, std::vector<Json>>> items) -> Json {
        Array out;
        if (items.has_value()) {
            out.push_back(std::move(std::get<0>(*items)));
            for (Json& j : std::get<1>(*items)) {
                out.push_back(std::move(j));
            }
        }
        return jarray(std::move(out));
    };
    using Member = std::pair<std::string, Json>;
    RULE(member, Member) { return string >> ':' >> value; };
    ACT(member) = [](auto&, peg::Span, Json key, Json val) -> Member {
        return {std::get<std::string>(key.v), std::move(val)};
    };
    RULE(members, std::tuple<Member, std::vector<Member>>)
    {
        return member >> *(ch(',') >> member);
    };
    RULE(object) { return ch('{') >> -members >> ch('}'); };
    ACT(object) =
        [](auto&, peg::Span, std::optional<std::tuple<Member, std::vector<Member>>> m) -> Json {
        Object out;
        if (m.has_value()) {
            out.insert(std::move(std::get<0>(*m)));
            for (auto& kv : std::get<1>(*m)) {
                out.insert(std::move(kv));
            }
        }
        return jobject(std::move(out));
    };
    // Each alternative commits once its kind is known: after '{' nothing
    // else can match here, so nothing is backtracked into.
    RULE(value)
    {
        return (literal >> cut) | (number >> cut) | (object >> cut) | (array >> cut) |
               (string >> cut);
    };
    RULE(document) { return value >> eof; };
    PEG_SKIPPER(ws);
    PEG_START(document);
};

namespace
{

std::optional<Json> parse(std::string_view in)
{
    const std::string input{in};
    peg::Context ctx{input};
    return JsonG::parse_ast(ctx);
}

// Parses `rule` over `in`: true when it matches the whole of it.
template<class Tag>
bool whole(peg::rule_ref<Tag> rule, std::string_view in)
{
    const std::string input{in};
    peg::Context ctx{input};
    return JsonG::parse(rule, ctx) && ctx.ended();
}

} // namespace

TEST_CASE("[json] keyword rule")
{
    for (std::string_view in : {"true", "false", "null"}) {
        const std::string input{in};
        peg::Context ctx{input};
        CHECK(JsonG::parse(JsonG::literal, ctx));
        CHECK(ctx.ended());
    }
    CHECK(parse("true") == jbool(true));
    CHECK(parse("false") == jbool(false));
    CHECK(parse("null") == jnull());
    CHECK_FALSE(parse("tru").has_value());
    CHECK_FALSE(parse("nul").has_value());
}

TEST_CASE("[json] number rule")
{
    for (std::string_view in : {"0",
                                "-0",
                                "1",
                                "123",
                                "1.5",
                                "-1.5",
                                "1e3",
                                "1E3",
                                "1e+3",
                                "1e-3",
                                "1.25e-3",
                                "0.5",
                                "1234567890"}) {
        CHECK(whole(JsonG::number, in));
    }
    for (std::string_view in :
         {"-", "-01", "+1", "01", ".5", "1.", "1e", "1e+", "0x1", "--1", "1,5"}) {
        CHECK_FALSE(whole(JsonG::number, in));
    }
    CHECK(parse("42") == jnum(42.0));
    CHECK(parse("-2.5") == jnum(-2.5));
    CHECK(parse("1e3") == jnum(1000.0));
    CHECK(parse("1.5e-2") == jnum(0.015));
}

TEST_CASE("[json] string rule")
{
    for (std::string_view in : {"\"\"",
                                "\"hello\"",
                                "\"a\\\"b\"",
                                "\"a\\\\b\"",
                                "\"\\n\\t\\r\"",
                                "\"\\u0041\"",
                                "\"\\uD83D\\uDE00\"",
                                "\" \""}) {
        const std::string input{in};
        peg::Context ctx{input};
        CHECK(JsonG::parse(JsonG::string, ctx));
        CHECK(ctx.ended());
    }
    // Unterminated, a raw control character, a bad escape, a short \u.
    for (std::string_view in : {"\"abc", "\"a\nb\"", "\"\\x\"", "\"\\u12\"", "abc", "\"ab\"x"}) {
        CHECK_FALSE(whole(JsonG::string, in));
    }
    CHECK(parse("\"hello\"") == jstr("hello"));
    CHECK(parse("\"\"") == jstr(""));
    CHECK(parse("\"a\\nb\\t\\\"\\\\\"") == jstr("a\nb\t\"\\"));
    CHECK(parse("\"\\u0041\\u00e9\"") == jstr("A\xc3\xa9"));
}

TEST_CASE("[json] whitespace is the skipper's business")
{
    const std::string in{"  { \"a\" : 1 , \"b\" : [ 2 , 3 ] }  "};
    peg::Context ctx{in};
    auto doc = JsonG::parse_ast(ctx);
    REQUIRE(doc.has_value());
    CHECK(ctx.ended());
    CHECK(*doc == jobject({{"a", jnum(1)}, {"b", jarray({jnum(2), jnum(3)})}}));
    CHECK(JsonG::to_dot().find("\"ws\"") != std::string::npos);
}

TEST_CASE("[json] array rule")
{
    CHECK(parse("[]") == jarray({}));
    CHECK(parse("[ ]") == jarray({}));
    CHECK(parse("[1,2,3]") == jarray({jnum(1), jnum(2), jnum(3)}));
    CHECK(parse("[ 1 , 2 ]") == jarray({jnum(1), jnum(2)}));
    CHECK(parse(R"(["a", 1, true, null, [2], {"k": "v"}])") ==
          jarray({jstr("a"),
                  jnum(1),
                  jbool(true),
                  jnull(),
                  jarray({jnum(2)}),
                  jobject({{"k", jstr("v")}})}));
    CHECK_FALSE(parse("[1,2,]").has_value()); // trailing comma
    CHECK_FALSE(parse("[1 2]").has_value());  // missing comma
    CHECK_FALSE(parse("[,1]").has_value());   // missing element
    CHECK_FALSE(parse("[1,2").has_value());   // unterminated: the cut made it final
}

TEST_CASE("[json] object rule")
{
    CHECK(parse("{}") == jobject({}));
    CHECK(parse("{ }") == jobject({}));
    CHECK(parse(R"({"a": 1})") == jobject({{"a", jnum(1)}}));
    const Json nested =
        jobject({{"a", jobject({{"b", jarray({jnum(1), jobject({{"c", jnum(2)}})})}})}});
    CHECK(parse(R"({"a": {"b": [1, {"c": 2}]}})") == nested);
    CHECK_FALSE(parse(R"({"a" 1})").has_value());  // missing colon
    CHECK_FALSE(parse(R"({"a": })").has_value());  // missing value
    CHECK_FALSE(parse(R"({a: 1})").has_value());   // key must be a string
    CHECK_FALSE(parse(R"({"a": 1,)").has_value()); // trailing comma
}

TEST_CASE("[json] deeply nested structures")
{
    Json doc = jnum(7);
    for (int i = 0; i < 40; ++i) {
        doc = i % 2 == 0 ? jarray({doc}) : jobject({{"k", doc}});
    }
    std::string in = "7";
    for (int i = 0; i < 40; ++i) {
        in = i % 2 == 0 ? "[" + in + "]" : "{\"k\": " + in + "}";
    }
    CHECK(parse(in) == doc);
}

TEST_CASE("[json] a realistic document")
{
    const std::string in = R"({
        "name": "peglib",
        "version": 2,
        "tags": ["peg", "parser", "c++"],
        "counts": {"rules": 67, "tokens": 40},
        "nested": {"deep": [{"a": [1, 2, {"b": null}]}, false]},
        "free": true, "empty": [], "nothing": null,
        "pi": 3.14159, "neg": -1.5e2
    })";
    const Json want = jobject({
        {"name", jstr("peglib")},
        {"version", jnum(2)},
        {"tags", jarray({jstr("peg"), jstr("parser"), jstr("c++")})},
        {"counts", jobject({{"rules", jnum(67)}, {"tokens", jnum(40)}})},
        {"nested",
         jobject({{"deep",
                   jarray({jobject({{"a", jarray({jnum(1), jnum(2), jobject({{"b", jnull()}})})}}),
                           jbool(false)})}})},
        {"free", jbool(true)},
        {"empty", jarray({})},
        {"nothing", jnull()},
        {"pi", jnum(3.14159)},
        {"neg", jnum(-150.0)},
    });
    CHECK(parse(in) == want);
    CHECK(parse(in) != jnull());
}

TEST_CASE("[json] an error reports where the input went wrong")
{
    const std::string in{R"({"a": 1, "b": })"};
    const std::string input{in};
    peg::Context ctx{input};
    CHECK_FALSE(JsonG::parse_ast(ctx).has_value());
    auto diag = ctx.take_error();
    REQUIRE(diag.has_value());
    // After "b": the value that is missing, at the closing brace (13).
    CHECK(diag->position() == in.find('}'));
    CHECK(ctx.diagnostics().empty()); // no PEG_RECOVER here: the furthest failure says it
    CHECK_FALSE(ctx.has_error());     // take_error moved it out
}

TEST_CASE("[json] a value matches as much of the input as it can")
{
    // The start rule requires the whole input; the value rule alone is a
    // partial match (v1's "value leaves residual input").
    CHECK_FALSE(parse("1 2").has_value());
    const std::string in{"1 2"};
    peg::Context ctx{in};
    auto v = JsonG::parse_ast(JsonG::value, ctx);
    REQUIRE(v.has_value());
    CHECK(*v == jnum(1));
    // The value ends at "1". The skipper also runs before the cut that ends
    // the branch (a cut is a sequence child like any other), hence mark 2.
    CHECK(ctx.mark() == 2);
}

TEST_CASE("[json] the grammar draws, and every rule is in the picture")
{
    const std::string dot = JsonG::to_dot();
    for (std::string_view name : {"document",
                                  "value",
                                  "literal",
                                  "number",
                                  "object",
                                  "array",
                                  "string",
                                  "elements",
                                  "member",
                                  "members",
                                  "ws"}) {
        CHECK(dot.find(std::string{"\""} + std::string{name} + "\"") != std::string::npos);
    }
    CHECK(dot.find("\"document\" [peripheries=2];\n") != std::string::npos);
}
