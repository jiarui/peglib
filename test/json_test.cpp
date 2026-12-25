// JSON DOM built by typed SemanticActions on RecognitionTable.
// Whitespace is an explicit `ws` rule threaded between tokens (no skipper
// switch and no lexeme wrapper).
#include "doctest.h"

#include <map>
#include <optional>
#include <string>
#include <string_view>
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
    return Json{std::move(s)};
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

struct PEG_GRAMMAR(JsonG)
{
    using Member = std::pair<std::string, Json>;

    RULE(ws) { return *pred(is_json_space); };

    RULE(literal, Json) { return lit("true") | lit("false") | lit("null"); };

    static constexpr auto integer() { return -ch('-') >> (ch('0') | (rng('1', '9') >> *digit)); }
    static constexpr auto exp_part()
    {
        return (ch('e') | ch('E')) >> -(ch('+') | ch('-')) >> +digit;
    }
    static constexpr auto escape()
    {
        return ch('\\') >> (set("\"\\/bfnrt") | (lit("u") >> (std::size_t{4} * xdigit)));
    }
    RULE(number, double) { return integer() >> -(ch('.') >> +digit) >> -exp_part(); };
    RULE(string, std::string) { return ch('"') >> *(escape() | pred(is_string_char)) >> ch('"'); };

    RULE(elements, std::vector<Json>) { return value >> *(ws >> ch(',') >> ws >> value); };
    RULE(array, Json) { return ch('[') >> ws >> -elements >> ws >> ch(']'); };

    RULE(member, Member) { return string >> ws >> ch(':') >> ws >> value; };
    RULE(members, std::vector<Member>) { return member >> *(ws >> ch(',') >> ws >> member); };
    RULE(object, Json) { return ch('{') >> ws >> -members >> ws >> ch('}'); };

    RULE(value, Json) { return literal | number | object | array | string; };
    RULE(document) { return ws >> value >> ws >> eof; };
    PEG_START(document);
};

struct JsonActions
{
    const peg::Context<char>* input;

    struct LiteralR
    {
        using result_type = Json;
        const peg::Context<char>* input;
        Json operator()(peg::Span sp) const
        {
            const std::string t = input->slice(sp);
            return t == "true" ? jbool(true) : t == "false" ? jbool(false) : jnull();
        }
    };

    struct NumberR
    {
        using result_type = double;
        const peg::Context<char>* input;
        double operator()(peg::Span sp) const { return std::stod(input->slice(sp)); }
    };

    struct StringR
    {
        using result_type = std::string;
        const peg::Context<char>* input;
        std::string operator()(peg::Span sp) const
        {
            const std::string body = input->slice(sp);
            return unescape(std::string_view{body}.substr(1, body.size() - 2));
        }
    };

    struct ElementsR
    {
        using result_type = std::vector<Json>;
        std::vector<Json> operator()(peg::Span, Json first, std::vector<Json> rest) const
        {
            std::vector<Json> out;
            out.reserve(rest.size() + 1);
            out.push_back(std::move(first));
            for (Json& j : rest) {
                out.push_back(std::move(j));
            }
            return out;
        }
    };

    struct ArrayR
    {
        using result_type = Json;
        Json operator()(peg::Span, std::optional<std::vector<Json>> items) const
        {
            if (items) {
                return jarray(std::move(*items));
            }
            return jarray({});
        }
    };

    struct MemberR
    {
        using result_type = JsonG::Member;
        JsonG::Member operator()(peg::Span, std::string key, Json val) const
        {
            return {std::move(key), std::move(val)};
        }
    };

    struct MembersR
    {
        using result_type = std::vector<JsonG::Member>;
        std::vector<JsonG::Member>
        operator()(peg::Span, JsonG::Member first, std::vector<JsonG::Member> rest) const
        {
            std::vector<JsonG::Member> out;
            out.reserve(rest.size() + 1);
            out.push_back(std::move(first));
            for (auto& kv : rest) {
                out.push_back(std::move(kv));
            }
            return out;
        }
    };

    struct ObjectR
    {
        using result_type = Json;
        Json operator()(peg::Span, std::optional<std::vector<JsonG::Member>> m) const
        {
            Object out;
            if (m) {
                for (auto& kv : *m) {
                    out.insert(std::move(kv));
                }
            }
            return jobject(std::move(out));
        }
    };

    struct ValueR
    {
        using result_type = Json;
        Json operator()(peg::Span, Json v) const { return v; }
        Json operator()(peg::Span, double d) const { return jnum(d); }
        Json operator()(peg::Span, std::string s) const { return jstr(std::move(s)); }
    };

    LiteralR reducer(JsonG::literal_tag) { return {input}; }
    NumberR reducer(JsonG::number_tag) { return {input}; }
    StringR reducer(JsonG::string_tag) { return {input}; }
    ElementsR reducer(JsonG::elements_tag) { return {}; }
    ArrayR reducer(JsonG::array_tag) { return {}; }
    MemberR reducer(JsonG::member_tag) { return {}; }
    MembersR reducer(JsonG::members_tag) { return {}; }
    ObjectR reducer(JsonG::object_tag) { return {}; }
    ValueR reducer(JsonG::value_tag) { return {}; }
};

namespace
{

std::optional<Json> parse_doc(std::string_view in)
{
    const std::string input{in};
    peg::Context ctx{input};
    JsonActions actions{&ctx};
    return JsonG::parse(ctx, actions);
}

template<class Tag>
bool whole(peg::rule_ref<Tag> rule, std::string_view in)
{
    const std::string input{in};
    peg::Context ctx{input};
    return JsonG::recognize(rule, ctx) && ctx.ended();
}

} // namespace

TEST_CASE("[json] keyword rule")
{
    for (std::string_view in : {"true", "false", "null"}) {
        const std::string input{in};
        peg::Context ctx{input};
        CHECK(JsonG::recognize(JsonG::literal, ctx));
        CHECK(ctx.ended());
    }
    CHECK(parse_doc("true") == jbool(true));
    CHECK(parse_doc("false") == jbool(false));
    CHECK(parse_doc("null") == jnull());
    CHECK_FALSE(parse_doc("tru").has_value());
    CHECK_FALSE(parse_doc("nul").has_value());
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
    CHECK(parse_doc("42") == jnum(42.0));
    CHECK(parse_doc("-2.5") == jnum(-2.5));
    CHECK(parse_doc("1e3") == jnum(1000.0));
    CHECK(parse_doc("1.5e-2") == jnum(0.015));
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
        CHECK(JsonG::recognize(JsonG::string, ctx));
        CHECK(ctx.ended());
    }
    for (std::string_view in : {"\"abc", "\"a\nb\"", "\"\\x\"", "\"\\u12\"", "abc", "\"ab\"x"}) {
        CHECK_FALSE(whole(JsonG::string, in));
    }
    CHECK(parse_doc("\"hello\"") == jstr("hello"));
    CHECK(parse_doc("\"\"") == jstr(""));
    CHECK(parse_doc("\"a\\nb\\t\\\"\\\\\"") == jstr("a\nb\t\"\\"));
    CHECK(parse_doc("\"\\u0041\\u00e9\"") == jstr("A\xc3\xa9"));
}

TEST_CASE("[json] explicit ws handles whitespace between tokens")
{
    const std::string in{"  { \"a\" : 1 , \"b\" : [ 2 , 3 ] }  "};
    peg::Context ctx{in};
    JsonActions actions{&ctx};
    auto doc = JsonG::parse(ctx, actions);
    REQUIRE(doc.has_value());
    CHECK(ctx.ended());
    CHECK(*doc == jobject({{"a", jnum(1)}, {"b", jarray({jnum(2), jnum(3)})}}));
    CHECK(JsonG::to_dot().find("\"ws\"") != std::string::npos);
}

TEST_CASE("[json] array rule")
{
    CHECK(parse_doc("[]") == jarray({}));
    CHECK(parse_doc("[ ]") == jarray({}));
    CHECK(parse_doc("[1,2,3]") == jarray({jnum(1), jnum(2), jnum(3)}));
    CHECK(parse_doc("[ 1 , 2 ]") == jarray({jnum(1), jnum(2)}));
    CHECK(parse_doc(R"(["a", 1, true, null, [2], {"k": "v"}])") ==
          jarray({jstr("a"),
                  jnum(1),
                  jbool(true),
                  jnull(),
                  jarray({jnum(2)}),
                  jobject({{"k", jstr("v")}})}));
    CHECK_FALSE(parse_doc("[1,2,]").has_value());
    CHECK_FALSE(parse_doc("[1 2]").has_value());
    CHECK_FALSE(parse_doc("[,1]").has_value());
    CHECK_FALSE(parse_doc("[1,2").has_value());
}

TEST_CASE("[json] object rule")
{
    CHECK(parse_doc("{}") == jobject({}));
    CHECK(parse_doc("{ }") == jobject({}));
    CHECK(parse_doc(R"({"a": 1})") == jobject({{"a", jnum(1)}}));
    const Json nested =
        jobject({{"a", jobject({{"b", jarray({jnum(1), jobject({{"c", jnum(2)}})})}})}});
    CHECK(parse_doc(R"({"a": {"b": [1, {"c": 2}]}})") == nested);
    CHECK_FALSE(parse_doc(R"({"a" 1})").has_value());
    CHECK_FALSE(parse_doc(R"({"a": })").has_value());
    CHECK_FALSE(parse_doc(R"({a: 1})").has_value());
    CHECK_FALSE(parse_doc(R"({"a": 1,)").has_value());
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
    CHECK(parse_doc(in) == doc);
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
    CHECK(parse_doc(in) == want);
    CHECK(parse_doc(in) != jnull());
}

TEST_CASE("[json] an error reports where the input went wrong")
{
    const std::string in{R"({"a": 1, "b": })"};
    const std::string input{in};
    peg::Context ctx{input};
    JsonActions actions{&ctx};
    CHECK_FALSE(JsonG::parse(ctx, actions).has_value());
    auto diag = ctx.take_error();
    REQUIRE(diag.has_value());
    CHECK(diag->position() == in.find('}'));
    CHECK_FALSE(ctx.has_error());
}

TEST_CASE("[json] a value matches as much of the input as it can")
{
    CHECK_FALSE(parse_doc("1 2").has_value());
    const std::string in{"1 2"};
    peg::Context ctx{in};
    JsonActions actions{&ctx};
    auto v = JsonG::parse(JsonG::value, ctx, actions);
    REQUIRE(v.has_value());
    CHECK(*v == jnum(1));
    CHECK(ctx.mark() == 1);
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
