// Diagnostics on the RecognitionTable engine: Context diagnostic primitives,
// take_error/expected/furthest_failure_pos/has_error, PEG_LABEL, predicate quiet
// and positive-predicate recording, memo summary replay, diag_full vs
// diag_single vs diag_none cross-consistency, Diagnostic::format, ParseError,
// lazy producer gating, and exception recovery across all three policies.
#include "doctest.h"

#include <cstddef>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "support.hpp"
#include <peglib/file.h>

namespace
{

bool has_item(const peg::ExpectedSet& set, peg::ExpectedKind kind, std::string_view text)
{
    for (const auto& item : set) {
        if (item.kind == kind && item.text == text) {
            return true;
        }
    }
    return false;
}

} // namespace

TEST_CASE("error-escape-char-printable")
{
    CHECK(peg::escape_char_for_expected('a') == "'a'");
    CHECK(peg::escape_char_for_expected('0') == "'0'");
}

TEST_CASE("error-escape-char-control")
{
    CHECK(peg::escape_char_for_expected('\n') == "'\\n'");
    CHECK(peg::escape_char_for_expected('\t') == "'\\t'");
    CHECK(peg::escape_char_for_expected('\x01') == "'\\x01'");
    CHECK(peg::escape_char_for_expected(U'中') == "'\\U00004E2D'");
}

TEST_CASE("error-escape-string")
{
    CHECK(peg::escape_string_for_expected("abc") == "\"abc\"");
    CHECK(peg::escape_string_for_expected("a\nb") == "\"a\\nb\"");
    CHECK(peg::escape_string_for_expected("a\"b") == "\"a\\\"b\"");
}

TEST_CASE("error-context-record-failure-basic-and-furthest")
{
    const std::string_view sv_for_ctx{"abcdef"};
    peg::Context<char> ctx{sv_for_ctx};
    ctx.record_failure(1, peg::ExpectedItem{peg::ExpectedKind::Literal, "'a'"});
    CHECK(ctx.has_error());
    CHECK(ctx.furthest_failure_pos() == 1);

    ctx.record_failure(2, peg::ExpectedItem{peg::ExpectedKind::Literal, "'b'"});
    CHECK(ctx.furthest_failure_pos() == 2);
    ctx.record_failure(1, peg::ExpectedItem{peg::ExpectedKind::Literal, "'z'"});
    CHECK(ctx.furthest_failure_pos() == 2);
    CHECK(ctx.expected().size() == 1);

    ctx.record_failure(2, peg::ExpectedItem{peg::ExpectedKind::Literal, "'c'"});
    CHECK(ctx.expected().size() == 2);

    ctx.record_failure(5, peg::ExpectedItem{peg::ExpectedKind::Literal, "'f'"});
    CHECK(ctx.furthest_failure_pos() == 5);
    CHECK(ctx.expected().size() == 1);

    auto e = ctx.take_error();
    REQUIRE(e.has_value());
    CHECK(e->position() == 5);
    CHECK(e->expected().size() == 1);
    CHECK_FALSE(ctx.has_error());
    CHECK(!ctx.take_error().has_value());
}

TEST_CASE("error-context-diag-single-keeps-one-at-furthest")
{
    const std::string_view sv_for_ctx{"abcdef"};
    peg::Context<char, void, peg::diag_single> ctx{sv_for_ctx};
    ctx.record_failure(3, peg::ExpectedItem{peg::ExpectedKind::Literal, "'a'"});
    ctx.record_failure(3, peg::ExpectedItem{peg::ExpectedKind::Literal, "'b'"});
    CHECK(ctx.expected().size() == 1);
    ctx.record_failure(1, peg::ExpectedItem{peg::ExpectedKind::Literal, "'c'"});
    CHECK(ctx.furthest_failure_pos() == 3);
    ctx.record_failure(4, peg::ExpectedItem{peg::ExpectedKind::Literal, "'d'"});
    CHECK(ctx.furthest_failure_pos() == 4);
    CHECK(ctx.expected().size() == 1);
}

namespace
{

struct PEG_GRAMMAR(LabelG)
{
    RULE(sub_a) { return ch('a'); };
    RULE(sub_b) { return ch('b'); };
    RULE(choice) { return sub_a | sub_b; };
    PEG_LABEL(choice, "letter a or b");
    RULE(start) { return choice >> eof; };
    PEG_START(start);
};

struct PEG_GRAMMAR(PredG)
{
    RULE(not_r) { return !(ch('a') | ch('b')) >> ch('c'); };
    RULE(and_r) { return &ch('a') >> ch('b'); };
    PEG_START(not_r);
};

struct PEG_GRAMMAR(CutAttG)
{
    RULE(a) { return commit(ch('x') >> cut >> ch('y')); };
    RULE(s) { return attempt(a) | (ch('x') >> ch('z')); };
    RULE(hard) { return a | (ch('x') >> ch('!')); };
    PEG_START(s);
};

struct PEG_GRAMMAR(PackMemoG)
{
    RULE(num) { return +digit; };
    RULE(pair) { return num >> ch('!') | num >> ch('?'); };
    RULE(start) { return pair >> eof; };
    PEG_START(start);
};

struct PEG_GRAMMAR(LrDiagG)
{
    RULE(n) { return +digit; };
    RULE(e) { return (e >> ch('+') >> n) | n; };
    RULE(start) { return e >> eof; };
    PEG_START(start);
};

struct PEG_GRAMMAR(BoomDiagG)
{
    RULE(boom)
    {
        return matcher([](auto& ctx, peg::Span sp) -> std::optional<peg::Span> {
            ++ctx.user();
            if (ctx.user() == 1) {
                throw std::runtime_error{"diag-boom"};
            }
            if (sp.start < ctx.input_size() && ctx.at(sp.start) == 'a') {
                return peg::Span{sp.start, sp.start + 1};
            }
            return std::nullopt;
        });
    };
    PEG_START(boom);
};

} // namespace

TEST_CASE("error: PEG_LABEL labels rule failure at rule start position")
{
    std::string s = "c";
    peg::Context ctx{s};
    CHECK_FALSE(LabelG::recognize(LabelG::choice, ctx));
    CHECK(ctx.furthest_failure_pos() == 0u);
    CHECK(has_item(ctx.expected(), peg::ExpectedKind::RuleLabel, "letter a or b"));
    CHECK_FALSE(has_item(ctx.expected(), peg::ExpectedKind::RuleName, "choice"));

    ctx.reset(0);
    CHECK(LabelG::recognize(LabelG::start, ctx) == false);
    auto d = ctx.take_error();
    REQUIRE(d.has_value());
    CHECK(has_item(d->expected(), peg::ExpectedKind::RuleLabel, "letter a or b"));
}

TEST_CASE("error: not predicate is quiet, and predicate is not quiet")
{
    {
        std::string s = "x";
        peg::Context ctx{s};
        CHECK_FALSE(PredG::recognize(PredG::not_r, ctx));
        CHECK(has_item(ctx.expected(), peg::ExpectedKind::Literal, "'c'"));
        CHECK_FALSE(has_item(ctx.expected(), peg::ExpectedKind::Literal, "'a'"));
        CHECK_FALSE(has_item(ctx.expected(), peg::ExpectedKind::Literal, "'b'"));
    }
    {
        std::string s = "x";
        peg::Context ctx{s};
        CHECK_FALSE(PredG::recognize(PredG::and_r, ctx));
        CHECK(ctx.furthest_failure_pos() == 0u);
        CHECK(has_item(ctx.expected(), peg::ExpectedKind::Literal, "'a'"));
    }
}

TEST_CASE("error: attempt downgrades cut Abort while plain branch keeps Abort")
{
    {
        std::string s = "xz";
        peg::Context ctx{s};
        CHECK(CutAttG::recognize(CutAttG::s, ctx));
        CHECK(ctx.ended());
    }
    {
        std::string s = "x!";
        peg::Context ctx{s};
        CHECK_FALSE(CutAttG::recognize(CutAttG::s, ctx));
        auto d = ctx.take_error();
        REQUIRE(d.has_value());
        CHECK(d->position() == 1u);
        CHECK(has_item(d->expected(), peg::ExpectedKind::Literal, "'z'"));
    }
    {
        std::string s = "x!";
        peg::Context ctx{s};
        CHECK_FALSE(CutAttG::recognize(CutAttG::hard, ctx));
        auto d = ctx.take_error();
        REQUIRE(d.has_value());
        CHECK(d->position() == 1u);
        CHECK(has_item(d->expected(), peg::ExpectedKind::Literal, "'y'"));
        CHECK_FALSE(has_item(d->expected(), peg::ExpectedKind::Literal, "'!'"));
    }
}

TEST_CASE("error: memo summary replay gives identical report across repeated parses")
{
    const std::string in = "12x";
    peg::Context first{in};
    CHECK_FALSE(PackMemoG::recognize(first));
    auto d1 = first.take_error();
    REQUIRE(d1.has_value());
    CHECK(d1->position() == 2u);

    first.reset(0);
    CHECK_FALSE(PackMemoG::recognize(first));
    auto d2 = first.take_error();
    REQUIRE(d2.has_value());
    CHECK(d2->position() == d1->position());
    CHECK(std::ranges::equal(d1->expected(), d2->expected()));

    // Partial parse on same Context then reset to 0 also produces identical report.
    first.reset(1);
    (void)PackMemoG::recognize(PackMemoG::num, first);
    first.reset(0);
    CHECK_FALSE(PackMemoG::recognize(first));
    auto d3 = first.take_error();
    REQUIRE(d3.has_value());
    CHECK(d3->position() == d1->position());
    CHECK(std::ranges::equal(d1->expected(), d3->expected()));
}

TEST_CASE("diag: full, single and none policies cross-check on non-LR and LR inputs")
{
    const std::vector<std::string> inputs = {
        "", "c", "ab", "a", "12+", "1+2+", "1+2+x", "x", "x!", "xz", "123!", "12+3+4"};
    for (const std::string& in0 : inputs) {
        std::string a1 = in0, a2 = in0, a3 = in0, b1 = in0, b2 = in0;
        peg::Context<char, void, peg::diag_full> fc{a1};
        peg::Context<char, void, peg::diag_single> sc{a2};
        peg::Context<char, void, peg::diag_none> nc{a3};
        const bool f1 = LrDiagG::recognize(fc);
        const bool f2 = LrDiagG::recognize(sc);
        const bool f3 = LrDiagG::recognize(nc);
        CHECK(f1 == f2);
        CHECK(f1 == f3);
        CHECK(fc.mark() == sc.mark());
        CHECK(fc.mark() == nc.mark());
        if (!f1) {
            CHECK(fc.has_error());
            CHECK(sc.has_error());
            CHECK_FALSE(nc.has_error());
            auto fe = fc.take_error();
            auto se = sc.take_error();
            REQUIRE(fe.has_value());
            REQUIRE(se.has_value());
            CHECK(fe->position() == se->position());
            CHECK(se->expected().size() <= 1u);
            CHECK(fe->expected().size() >= se->expected().size());
        }
        peg::Context<char, void, peg::diag_full> lf{b1};
        peg::Context<char, void, peg::diag_single> ls{b2};
        const bool l1 = PackMemoG::recognize(lf);
        const bool l2 = PackMemoG::recognize(ls);
        CHECK(l1 == l2);
        if (!l1) {
            CHECK(lf.take_error()->position() == ls.take_error()->position());
        }
    }

    // Random non-LR inputs cross-policy.
    std::uint32_t seed = 1234567u;
    auto next = [&]() {
        seed = seed * 1664525u + 1013904223u;
        return seed;
    };
    const char alphabet[] = "abc+12!?x";
    for (int i = 0; i < 400; ++i) {
        std::string s;
        const std::size_t n = next() % 10u;
        for (std::size_t k = 0; k < n; ++k) {
            s.push_back(alphabet[next() % (sizeof(alphabet) - 1)]);
        }
        std::string sf = s, ss = s;
        peg::Context<char, void, peg::diag_full> fctx{sf};
        peg::Context<char, void, peg::diag_single> sctx{ss};
        const bool okf = PackMemoG::recognize(fctx);
        const bool oks = PackMemoG::recognize(sctx);
        CHECK(okf == oks);
        CHECK(fctx.mark() == sctx.mark());
        if (!okf) {
            CHECK(fctx.take_error()->position() == sctx.take_error()->position());
        }
    }
}

TEST_CASE("error: Diagnostic::format and ParseError value semantics")
{
    peg::SourceMap map{std::string_view{"ab\ncd\nef"}};
    const std::string_view sv_for_ctx{"ab\ncd\nef"};
    peg::Context<char> ctx{sv_for_ctx};
    ctx.record_failure(3, peg::ExpectedItem{peg::ExpectedKind::Literal, "'x'"});
    auto d = ctx.take_error();
    REQUIRE(d.has_value());
    CHECK(d->format(map, "file.txt") == "file.txt:2:1: error: expected 'x'");

    peg::Diagnostic empty_diag{7, peg::ExpectedSet{}};
    CHECK(empty_diag.format(map, "f") == "f:3:2: error: unexpected input");
    (void)empty_diag;

    peg::ExpectedSet set{peg::ExpectedItem{peg::ExpectedKind::Literal, "'x'"},
                         peg::ExpectedItem{peg::ExpectedKind::Literal, "'y'"}};
    peg::ParseError pe{7, set};
    CHECK(pe.position() == 7u);
    CHECK(pe.expected().size() == 2u);
    CHECK(std::string_view{pe.what()}.find("parse error at offset 7") != std::string_view::npos);
    CHECK(std::string_view{pe.what()}.find("expected") != std::string_view::npos);
    CHECK(pe.to_diagnostic().position() == 7u);

    bool caught_rt = false;
    try {
        throw pe;
    } catch (const std::runtime_error&) {
        caught_rt = true;
    }
    CHECK(caught_rt);
}

TEST_CASE("error: lazy custom producer gating and owned text lifetime")
{
    // diag_none never calls producer.
    const std::string_view sv_for_nctx{"abc"};
    peg::Context<char, void, peg::diag_none> nctx{sv_for_nctx};
    int calls = 0;
    nctx.record_failure_lazy(std::size_t{0}, [&]() -> peg::ExpectedItem {
        ++calls;
        return peg::ExpectedItem{peg::ExpectedKind::Literal, "lazy"};
    });
    CHECK(calls == 0);

    // Quiet blocks lazy production; unquiet restores it.
    const std::string_view sv_for_fctx{"abc"};
    peg::Context<char> fctx{sv_for_fctx};
    fctx.quiet_failures();
    fctx.record_failure_lazy(std::size_t{0}, [&]() -> peg::ExpectedItem {
        ++calls;
        return peg::ExpectedItem{peg::ExpectedKind::Literal, "lazy"};
    });
    CHECK(calls == 0);
    fctx.unquiet_failures();

    // diag_single position gate: earlier pos than current furthest skips producer.
    const std::string_view sv_for_sctx{"abcdefghij"};
    peg::Context<char, void, peg::diag_single> sctx{sv_for_sctx};
    sctx.record_failure(5, peg::ExpectedItem{peg::ExpectedKind::Literal, "base"});
    sctx.record_failure_lazy(std::size_t{2}, [&]() -> peg::ExpectedItem {
        ++calls;
        return peg::ExpectedItem{peg::ExpectedKind::Literal, "earlier"};
    });
    CHECK(calls == 0);
    sctx.record_failure_lazy(std::size_t{8}, [&]() -> peg::ExpectedItem {
        ++calls;
        return peg::ExpectedItem{peg::ExpectedKind::Literal, "later-custom"};
    });
    CHECK(calls == 1);
    auto se = sctx.take_error();
    REQUIRE(se.has_value());
    CHECK(se->position() == 8u);
    CHECK(has_item(se->expected(), peg::ExpectedKind::Literal, "later-custom"));

    // Many owned strings remain intact until take_error moves the set out.
    const std::string_view sv_for_owned_ctx{"abc"};
    peg::Context<char> owned_ctx{sv_for_owned_ctx};
    for (int i = 0; i < 200; ++i) {
        owned_ctx.record_failure(
            0, peg::ExpectedItem{peg::ExpectedKind::Literal, "custom-" + std::to_string(i)});
    }
    auto oe = owned_ctx.take_error();
    REQUIRE(oe.has_value());
    for (int i = 0; i < 200; ++i) {
        CHECK(has_item(oe->expected(), peg::ExpectedKind::Literal, "custom-" + std::to_string(i)));
    }
}

template<class Diag>
void check_exception_reuse_diag()
{
    std::string in = "a";
    peg::Context<char, int, Diag> ctx{in, 0};
    CHECK_THROWS_AS(BoomDiagG::recognize(ctx), std::runtime_error);
    CHECK_FALSE(ctx.has_error()); // begin_parse/exception cleanup leaves no partial error
    ctx.user() = 2;
    ctx.reset(0);
    CHECK(BoomDiagG::recognize(ctx));
    CHECK(ctx.ended());
}

TEST_CASE("error: exception during recognition leaves all three policy Contexts reusable")
{
    check_exception_reuse_diag<peg::diag_full>();
    check_exception_reuse_diag<peg::diag_single>();
    check_exception_reuse_diag<peg::diag_none>();
}
