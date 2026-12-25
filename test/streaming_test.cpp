// Streaming parse on RecognitionTable over paged FileSource: consumption
// position, sealed entry spans, and typed Reducer values agree with contiguous
// span reference parses even after cut/release_before evicts earlier pages.
#include "doctest.h"

#include <string>
#include <utility>
#include <vector>

#include "support.hpp"
#include <peglib/file.h>

struct PEG_GRAMMAR(Stream)
{
    RULE(line)
    {
        return commit(tok('a') >> +rng('p', 'p') >> cut >> +rng('x', 'x')) |
               commit(tok('b') >> +rng('q', 'q') >> cut >> +rng('y', 'y'));
    };
    RULE(line_nocut)
    {
        return (tok('a') >> +rng('p', 'p') >> +rng('x', 'x')) |
               (tok('b') >> +rng('q', 'q') >> +rng('y', 'y'));
    };
    RULE(word) { return +rng('a', 'a'); };
    RULE(g) { return commit(word >> cut >> ch(';')) | (word >> ch(',')); };
    RULE(g_nocut) { return (word >> ch(';')) | (word >> ch(',')); };
    PEG_START(line);
};

namespace
{
struct ParseSummary
{
    bool ok{false};
    std::size_t pos{0};
    std::vector<std::pair<std::size_t, std::size_t>> child_spans;
};

template<class Ctx>
ParseSummary summarize(peg::rule_ref<Stream::line_tag> rule, Ctx& ctx)
{
    (void)rule;
    auto parsed = Stream::parse(Stream::line, ctx);
    ParseSummary s;
    s.ok = static_cast<bool>(parsed);
    s.pos = ctx.mark();
    if (s.ok) {
        for (const auto& bi : parsed.root().body()) {
            if (bi.kind() == peg::BodyItemKind::child) {
                const auto cv = parsed.table().view(bi.child_ref());
                s.child_spans.emplace_back(cv.source_begin(), cv.source_end());
            }
        }
    }
    return s;
}

template<class Ctx>
ParseSummary summarize_rule(peg::rule_ref<Stream::line_nocut_tag> rule, Ctx& ctx)
{
    auto parsed = Stream::parse(rule, ctx);
    ParseSummary s;
    s.ok = static_cast<bool>(parsed);
    s.pos = ctx.mark();
    return s;
}

template<class Ctx>
ParseSummary summarize_g(peg::rule_ref<Stream::g_tag> rule, Ctx& ctx)
{
    auto parsed = Stream::parse(rule, ctx);
    ParseSummary s;
    s.ok = static_cast<bool>(parsed);
    s.pos = ctx.mark();
    return s;
}

template<class Ctx>
ParseSummary summarize_gn(peg::rule_ref<Stream::g_nocut_tag> rule, Ctx& ctx)
{
    auto parsed = Stream::parse(rule, ctx);
    ParseSummary s;
    s.ok = static_cast<bool>(parsed);
    s.pos = ctx.mark();
    return s;
}
} // namespace

TEST_CASE("streaming: inner commits over FileSource match the span reference")
{
    for (const std::string& input : {std::string("appppxxxxx"), std::string("bqqqqyyyyy")}) {
        std::string span_in = input;
        peg::Context ref_ctx{span_in};
        const ParseSummary ref = summarize(Stream::line, ref_ctx);
        CHECK(ref.ok);
        CHECK(ref.pos == input.size());

        peglib_test::TmpFile tmp{"streaming_case1.tmp", input};
        auto ctx = peg::from_file<char, 4>(tmp.path);
        const ParseSummary got = summarize(Stream::line, ctx);
        CHECK(got.ok == ref.ok);
        CHECK(got.pos == ref.pos);
        CHECK(got.child_spans == ref.child_spans);
    }
}

TEST_CASE("streaming: small-page stress across inner commits stays equivalent")
{
    const std::string padding(39, 'p');
    const std::string tail(40, 'x');
    const std::string input = "a" + padding + tail;

    std::string span_in = input;
    peg::Context ref_ctx{span_in};
    const ParseSummary ref = summarize(Stream::line, ref_ctx);
    CHECK(ref.ok);

    peglib_test::TmpFile tmp{"streaming_case2.tmp", input};
    auto ctx = peg::from_file<char, 8>(tmp.path);
    const ParseSummary got = summarize(Stream::line, ctx);
    CHECK(got.ok == ref.ok);
    CHECK(got.pos == ref.pos);
    CHECK(ctx.at(0) == 'a');
    CHECK(ctx.slice(0, 1) == "a");
}

TEST_CASE("streaming: tok capture remains readable after an inner commit")
{
    const std::string input = "appppxxxxx";
    peglib_test::TmpFile tmp{"streaming_case3.tmp", input};
    auto ctx = peg::from_file<char, 4>(tmp.path);
    CHECK(Stream::recognize(Stream::line, ctx));
    CHECK(ctx.mark() == input.size());
    CHECK(ctx.at(0) == 'a');
    CHECK(ctx.slice(0, 1) == "a");
}

TEST_CASE("streaming: no-cut control is equivalent to the span reference")
{
    for (const std::string& input : {std::string("appppxxxxx"), std::string("bqqqqyyyyy")}) {
        std::string span_in = input;
        peg::Context ref_ctx{span_in};
        const ParseSummary ref = summarize_rule(Stream::line_nocut, ref_ctx);
        CHECK(ref.ok);

        peglib_test::TmpFile tmp{"streaming_case4.tmp", input};
        auto ctx = peg::from_file<char, 4>(tmp.path);
        const ParseSummary got = summarize_rule(Stream::line_nocut, ctx);
        CHECK(got.ok == ref.ok);
        CHECK(got.pos == ref.pos);
    }
}

TEST_CASE("streaming: inner commit and re-parse are equivalent on FileSource")
{
    const std::string input = "aaaaaaaa;";

    std::string span_in = input;
    peg::Context ref_ctx{span_in};
    const ParseSummary ref = summarize_g(Stream::g, ref_ctx);
    CHECK(ref.ok);

    peglib_test::TmpFile tmp{"streaming_case5.tmp", input};
    auto ctx = peg::from_file<char, 4>(tmp.path);
    const ParseSummary got = summarize_g(Stream::g, ctx);
    CHECK(got.ok == ref.ok);
    CHECK(got.pos == ref.pos);

    ctx.reset(0);
    CHECK(Stream::recognize(Stream::word, ctx));
    CHECK(ctx.mark() == 8);
    ctx.reset(0);
    CHECK(Stream::recognize(Stream::g, ctx));
    CHECK(ctx.mark() == input.size());
}

TEST_CASE("streaming: backtracking over a FileSource re-reads consistently")
{
    const std::string input = "aaaaaaa,";
    std::string span_in = input;
    peg::Context ref_ctx{span_in};
    const ParseSummary ref = summarize_gn(Stream::g_nocut, ref_ctx);
    CHECK(ref.ok);

    peglib_test::TmpFile tmp{"streaming_case6.tmp", input};
    auto ctx = peg::from_file<char, 4>(tmp.path);
    const ParseSummary got = summarize_gn(Stream::g_nocut, ctx);
    CHECK(got.ok == ref.ok);
    CHECK(got.pos == ref.pos);
}

struct PEG_GRAMMAR(StreamVals)
{
    RULE(line) { return commit(tok('a') >> +tok(rng('p', 'p')) >> cut >> +tok(rng('x', 'x'))); };
    PEG_START(line);
};

struct StreamValsActions
{
    struct R
    {
        using result_type = std::vector<char>;
        std::vector<char>
        operator()(peg::Span, char first, std::vector<char> padding, std::vector<char> tail) const
        {
            std::vector<char> out{first};
            out.insert(out.end(), padding.begin(), padding.end());
            out.insert(out.end(), tail.begin(), tail.end());
            return out;
        }
    };
    R reducer(StreamVals::line_tag) { return {}; }
};

TEST_CASE("streaming: values are read back from evicted pages by typed Reducers")
{
    const std::string input = "a" + std::string(39, 'p') + std::string(40, 'x');
    StreamValsActions actions;

    std::string owned = input;
    peg::Context span_ctx{owned};
    auto want = StreamVals::parse(span_ctx, actions);

    peglib_test::TmpFile tmp{"streaming_case7.tmp", input};
    auto ctx = peg::from_file<char, 8>(tmp.path);
    auto got = StreamVals::parse(ctx, actions);
    REQUIRE(got.has_value());
    REQUIRE(want.has_value());
    CHECK(*got == *want);
    CHECK(std::string(got->begin(), got->end()) == input);
    CHECK(ctx.mark() == input.size());
}
