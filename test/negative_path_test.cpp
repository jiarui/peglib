// Edge cases on the RecognitionTable engine that the per-area tests do not
// reach. Temporary files go through the RAII TmpFile (no .tmp files left behind).
#include "doctest.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>

#include "support.hpp"
#include <peglib/file.h>

bool has_expected(const peg::Context<char>& ctx, peg::ExpectedKind kind, const std::string& text)
{
    for (const auto& item : ctx.expected()) {
        if (item.kind == kind && item.text == text) {
            return true;
        }
    }
    return false;
}

struct PEG_GRAMMAR(Evict)
{
    RULE(g) { return commit(ch('a') >> cut >> -lit("b")) | ch('a'); };
    PEG_START(g);
};

struct PEG_GRAMMAR(LeafOnly)
{
    RULE(any_rule) { return any; };
    RULE(eof_rule) { return eof; };
    RULE(eps_rule) { return eps; };
    RULE(digits_rule) { return +digit; };
    PEG_START(digits_rule);
};

TEST_CASE("[negative] cut-evicts-memo-during-real-parse")
{
    // On input "a" the first alternative matches 'a', cuts, then succeeds
    // overall; re-parsing on the same Context must not find a stale hit.
    std::string input = "a";
    peg::Context ctx{input};
    CHECK(Evict::recognize(ctx));
    CHECK(ctx.ended());
    ctx.reset(0);
    CHECK(Evict::recognize(ctx));
    CHECK(ctx.ended());
    ctx.reset(0);
    CHECK(static_cast<bool>(Evict::parse(ctx)));
}

TEST_CASE("[negative] filesource-non-char-value-type")
{
    // FileSource is general over value_type; only char is exercised by the
    // other tests.
    const peglib_test::TmpFile tmp{"u16blob.tmp"};
    const std::uint16_t data[] = {1000, 2000, 3000, 4000};
    tmp.write(std::string_view{reinterpret_cast<const char*>(data), sizeof(data)});
    CHECK(std::filesystem::exists(tmp.path));

    auto ctx = peg::from_file<std::uint16_t, 64>(tmp.path);
    CHECK_FALSE(ctx.ended());
    CHECK(ctx.current() == 1000);
    ctx.next();
    CHECK(ctx.current() == 2000);
    ctx.next();
    ctx.next();
    CHECK(ctx.current() == 4000);
    ctx.next();
    CHECK(ctx.ended());
}

TEST_CASE("[negative] tmpfile-removes-its-file")
{
    std::string path;
    {
        const peglib_test::TmpFile tmp{"lifecycle.tmp", "payload"};
        path = tmp.path;
        CHECK(std::filesystem::exists(path));
    }
    CHECK_FALSE(std::filesystem::exists(path));
}

TEST_CASE("[negative] sourcemap-locate-past-eof")
{
    // locate does NOT clamp: it positions on the last line and computes a
    // column from the raw offset, so the column may exceed the line's length.
    peg::SourceMap map{std::string_view{"ab\ncd"}};
    auto eof = map.locate(4);
    CHECK(eof.line == 2);
    CHECK(eof.column == 2);

    auto past = map.locate(100);
    CHECK(past.line == 2);
    CHECK(past.offset == 100);
}

TEST_CASE("[negative] sourcemap-from-empty-file")
{
    const peglib_test::TmpFile tmp{"empty.tmp"};
    tmp.write("");
    peg::FileSource<char, 64> fs{tmp.path};
    peg::SourceMap map{fs};
    auto loc = map.locate(0);
    CHECK(loc.line == 1);
    CHECK(loc.column == 1);
}

TEST_CASE("[negative] recognize-over-empty-input")
{
    std::string input;
    peg::Context ctx{input};
    CHECK(ctx.ended());
    CHECK_FALSE(LeafOnly::recognize(LeafOnly::any_rule, ctx));
    CHECK(LeafOnly::recognize(LeafOnly::eof_rule, ctx));
    CHECK(LeafOnly::recognize(LeafOnly::eps_rule, ctx));
    // After two successful zero-width matches, re-run `any` failure cleanly.
    ctx.reset(0);
    CHECK_FALSE(LeafOnly::recognize(LeafOnly::any_rule, ctx));
    REQUIRE(ctx.has_error());
    CHECK(has_expected(ctx, peg::ExpectedKind::Literal, "<any element>"));
}

TEST_CASE("[negative] take-error-on-unused-context")
{
    std::string input = "12345";
    peg::Context ctx{input};
    CHECK_FALSE(ctx.has_error());
    CHECK_FALSE(ctx.take_error().has_value());
    CHECK_FALSE(ctx.take_error().has_value());
}

TEST_CASE("[negative] a-successful-recognize-may-still-record-failures")
{
    // +digit on "7a" succeeds; the probe for a second digit fails at 'a'
    // and that failure is what take_error() reports.
    std::string input = "7a";
    peg::Context ctx{input};
    CHECK(LeafOnly::recognize(LeafOnly::digits_rule, ctx));
    CHECK(ctx.mark() == 1);
    CHECK(ctx.has_error());
    CHECK(ctx.furthest_failure_pos() == 1);
    CHECK(ctx.expected().begin()->text == "<digit>");
}
