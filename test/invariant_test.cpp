// Public-API and RecognitionTable invariants on the new engine: entry body
// structure & containment, Build/Drop layout, memo/cut/LR scope cleanup after
// aborts and exceptions, repetition/predicate cut isolation, LR+cut growth,
// memo floor amortized sweeps, Abort memo caching and attempt isolation, and
// deterministic LR diagnostics across reused Contexts and tables.
#include "doctest.h"

#include <algorithm>
#include <cstddef>
#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <vector>

#include "support.hpp"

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

void check_body_headers(peg::EntryView entry, std::size_t depth)
{
    REQUIRE(entry.valid());
    REQUIRE(entry.status() == peg::MatchStatus::match);
    if (depth > 256u) {
        return;
    }
    const peg::EntryRange body = entry.body();
    CHECK(body.size() == entry.body().size());
    for (std::size_t i = 0; i < body.size(); ++i) {
        const peg::BodyItem& it = body[i];
        switch (it.kind()) {
        case peg::BodyItemKind::child: {
            const peg::EntryRef cr = it.child_ref();
            REQUIRE_FALSE(cr.is_nil());
            const peg::EntryView cv = entry.entry(cr);
            CHECK(cv.status() == peg::MatchStatus::match);
            CHECK(cv.source_begin() >= entry.source_begin());
            CHECK(cv.source_end() <= entry.source_end());
            break;
        }
        case peg::BodyItemKind::leaf: {
            const peg::Span sp = it.source_span();
            CHECK(sp.end >= sp.start);
            CHECK(sp.start >= entry.source_begin());
            CHECK(sp.end <= entry.source_end());
            break;
        }
        case peg::BodyItemKind::choice: {
            CHECK(it.branch_end() <= body.size());
            CHECK(it.branch_end() > i);
            break;
        }
        case peg::BodyItemKind::repetition:
        case peg::BodyItemKind::optional:
        case peg::BodyItemKind::group: {
            CHECK(it.range_begin() <= it.range_end());
            CHECK(it.range_end() <= body.size());
            break;
        }
        default:
            FAIL_CHECK("unexpected BodyItem kind");
        }
    }
}

} // namespace

struct PEG_GRAMMAR(StructG)
{
    RULE(n) { return tok(digit); };
    RULE(pair, int) { return n >> ch(':') >> n; };
    RULE(items) { return *pair; };
    RULE(root) { return commit(ch('(') >> -items >> ch(')') | items) >> eof; };
    PEG_START(root);
};

TEST_CASE("table/body: every entry's body slice is well formed and child spans nest")
{
    for (const std::string s : {std::string{"(1:2 3:4)"}, std::string{"1:2 3:4"}, std::string{"()"},
                                std::string{"(1:2"}))
        {
            peg::Context ctx{s};
            peg::RecognitionTable t;
            const bool ok = peg::detail::rec::
                recognize_into_table<StructG, StructG::root_tag, peg::Context<char>, true>(ctx, t);
            CHECK(t.invariants_hold());
            CHECK(t.memo_buckets().invariants_hold(t.entries()));
            CHECK(t.open_rule_count() == 0u);
            CHECK(t.scratch_size() == 0u);
            CHECK(t.scope_depth() == 0u);
            CHECK(t.lr_head_count() == 0u);
            if (ok) {
                CHECK(ctx.mark() == s.size());
                CHECK_FALSE(t.root_ref().is_nil());
                check_body_headers(t.root(), 0);
                // Every linked memo entry is either match/fail/abort and points to a closed frame
                // entry.
                for (const auto& e : t.entries()) {
                    if (peg::has_flag(e.flags, peg::EntryFlags::memo_linked)) {
                        CHECK(peg::status_of(e.flags) != peg::MatchStatus::evaluating);
                    }
                }
            }

            peg::Context dctx{s};
            peg::RecognitionTable dt;
            const bool dok = peg::detail::rec::
                recognize_into_table<StructG, StructG::root_tag, peg::Context<char>, false>(dctx,
                                                                                            dt);
            CHECK(dok == ok);
            CHECK(dctx.mark() == ctx.mark());
            CHECK(dt.body_storage_size() == 0u);
            for (const auto& e : dt.entries()) {
                CHECK(e.body_count == 0u);
            }
            CHECK(dt.invariants_hold());
        }
}

struct PEG_GRAMMAR(Rep)
{
        RULE(zero)
        {
            return std::size_t{0} * digit;
        };
        RULE(plus_cut)
        {
            return +(commit(cut >> ch('x'))) | ch('y');
        };
        RULE(seq_star)
        {
            return (commit(cut >> ch('x')) >> *(commit(cut >> ch('x')))) | ch('y');
        };
        RULE(plus_after)
        {
            return +(commit(ch('x') >> cut)) | ch('y');
        };
        RULE(star_cut)
        {
            return *(commit(cut >> ch('x'))) | ch('y');
        };
        RULE(pred_and)
        {
            return &(attempt(commit(cut >> ch('b')))) | ch('c');
        };
        RULE(pred_not)
        {
            return (!(attempt(commit(cut >> ch('b')))) >> ch('q')) | ch('c');
        };
        RULE(pred_throw)
        {
            return &(commit(cut >> ch('b') | ch('q'))) | ch('c');
        };
        PEG_START(zero);
};

TEST_CASE("I6: 0*e matches the empty input without consuming")
{
        const std::string in{"123"};
        peg::Context ctx{in};
        CHECK(Rep::recognize(Rep::zero, ctx));
        CHECK(ctx.mark() == 0);

        const std::string in2{"123"};
        peg::Context ctx2{in2};
        auto parsed = Rep::parse(Rep::zero, ctx2);
        REQUIRE(static_cast<bool>(parsed));
        CHECK(ctx2.mark() == 0);
        CHECK(parsed.table().invariants_hold());
}

TEST_CASE("I6: +e and e e* escalate a cut-committed first iteration alike")
{
        for (const std::string in : {"y", "x", "xx", "xxy"}) {
            peg::Context plus_ctx{in};
            peg::Context seq_ctx{in};
            const bool plus_ok = Rep::recognize(Rep::plus_cut, plus_ctx);
            const bool seq_ok = Rep::recognize(Rep::seq_star, seq_ctx);
            CHECK(plus_ok == seq_ok);
            CHECK(plus_ctx.mark() == seq_ctx.mark());
        }
        {
            const std::string in{"y"};
            peg::Context ctx{in};
            CHECK_FALSE(Rep::recognize(Rep::plus_cut, ctx));
            auto err = ctx.take_error();
            REQUIRE(err.has_value());
            CHECK(err->position() == 0);
        }
        {
            const std::string in{"y"};
            peg::Context ctx{in};
            CHECK(Rep::recognize(Rep::plus_after, ctx));
            CHECK(ctx.mark() == 1);
        }
        {
            const std::string in{"xxy"};
            peg::Context ctx{in};
            CHECK(Rep::recognize(Rep::plus_after, ctx));
            CHECK(ctx.mark() == 2);
        }
        {
            const std::string in{"y"};
            peg::Context ctx{in};
            CHECK_FALSE(Rep::recognize(Rep::star_cut, ctx));
            CHECK(ctx.take_error().has_value());
        }
}

TEST_CASE("I6: a cut inside a predicate stays inside it and leaves table clean")
{
        const std::string in{"c"};
        {
            peg::Context ctx{in};
            CHECK(Rep::recognize(Rep::pred_and, ctx));
            CHECK(ctx.mark() == 1);
        }
        {
            peg::Context ctx{in};
            CHECK(Rep::recognize(Rep::pred_not, ctx));
            CHECK(ctx.mark() == 1);
        }
        {
            peg::Context ctx{in};
            peg::RecognitionTable t;
            CHECK_FALSE(
                (peg::detail::rec::
                     recognize_into_table<Rep, Rep::pred_throw_tag, peg::Context<char>, true>(ctx,
                                                                                              t)));
            CHECK(t.cut_active() == false);
            CHECK(t.open_rule_count() == 0u);
            CHECK(t.scope_depth() == 0u);
            CHECK(t.invariants_hold());
        }
}

struct PEG_GRAMMAR(LrCutInv)
{
        RULE(n)
        {
            return +digit;
        };
        RULE(e)
        {
            return (e >> ch('+') >> commit(cut >> n)) | n;
        };
        RULE(tail)
        {
            return commit(ch('+') >> cut >> n);
        };
        RULE(e3)
        {
            return (e3 >> tail) | n;
        };
        RULE(p)
        {
            return (p >> ch('+') >> n) | n;
        };
        PEG_START(e);
};

TEST_CASE("LR + cut: a cut in a left-recursive body does not truncate growth")
{
        auto consumed = [](auto rule, std::string_view in) {
            const std::string input{in};
            peg::Context ctx{input};
            const bool ok = LrCutInv::recognize(rule, ctx);
            return std::tuple{ok, ctx.mark()};
        };
        CHECK(consumed(LrCutInv::e, "1+2+3+4") == std::make_tuple(true, std::size_t{7}));
        CHECK(consumed(LrCutInv::e3, "1+2+3+4") == std::make_tuple(true, std::size_t{7}));
        CHECK(consumed(LrCutInv::p, "1+2+3+4") == std::make_tuple(true, std::size_t{7}));

        const std::string in{"1+2+"};
        peg::Context ctx{in};
        peg::RecognitionTable t;
        CHECK_FALSE((
            peg::detail::rec::
                recognize_into_table<LrCutInv, LrCutInv::e_tag, peg::Context<char>, true>(ctx, t)));
        auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 4);
        CHECK(t.invariants_hold());
        CHECK(t.lr_head_count() == 0u);
        CHECK(t.open_rule_count() == 0u);
        CHECK(t.scope_depth() == 0u);
        CHECK(ctx.ended() == false);
}

namespace
{
        struct PEG_GRAMMAR(AbortG)
        {
            RULE(a) { return commit(ch('x') >> cut >> ch('y')); };
            RULE(s) { return a | (ch('x') >> ch('z')); };
            PEG_START(s);
        };

        struct ReportBitsG : peg::grammar<ReportBitsG>
        {
            RULE(s) { return ch('x') >> ch('y'); };
            PEG_START(s);
        };
} // namespace

TEST_CASE("I5: rec_reset_summaries also clears furthest-failure report fields")
{
        std::string in{"xq"};
        peg::Context<char, void, peg::diag_full> ctx{in};
        peg::RecognitionTable t;
        CHECK_FALSE(
            (peg::detail::rec::
                 recognize_into_table<ReportBitsG, ReportBitsG::s_tag, peg::Context<char>, true>(
                     ctx, t)));
        REQUIRE(ctx.has_error());
        CHECK(ctx.furthest_failure_pos() == 1u);
        ctx.rec_reset_summaries();
        CHECK_FALSE(ctx.has_error());
        CHECK(ctx.furthest_failure_pos() == 0u);
        CHECK(ctx.expected().empty());
        CHECK_FALSE(ctx.take_error().has_value());
}

TEST_CASE("I5: an aborted failure leaves a reusable Context and table")
{
        std::string in{"x!"};
        peg::Context ctx{in};
        peg::RecognitionTable t;
        CHECK_FALSE((
            peg::detail::rec::recognize_into_table<AbortG, AbortG::s_tag, peg::Context<char>, true>(
                ctx, t)));
        CHECK(t.invariants_hold());
        CHECK(t.open_rule_count() == 0u);
        CHECK(t.scope_depth() == 0u);
        // Re-running on the unchanged input hits the memoized Abort consistently.
        ctx.reset(0);
        CHECK_FALSE((
            peg::detail::rec::recognize_into_table<AbortG, AbortG::s_tag, peg::Context<char>, true>(
                ctx, t)));
        CHECK(t.invariants_hold());
        // After clear(), the same Context/table parse modified input cleanly.
        t.clear();
        CHECK(t.entry_count() == 0u);
        in[1] = 'y';
        ctx.reset(0);
        CHECK(AbortG::recognize(AbortG::s, ctx));
        CHECK(ctx.ended());
}

namespace
{
        int plain_ticks = 0;
        int lr_ticks = 0;

        struct TicksUser
        {
            int plain = 0;
            int lr = 0;
        };

        struct PEG_GRAMMAR(RunOnce)
        {
            RULE(plain)
            {
                return matcher([](auto& c, peg::Span sp) -> std::optional<peg::Span> {
                           ++c.user().plain;
                           return peg::Span{sp.start, sp.start};
                       }) >>
                       +digit;
            };
            RULE(twice) { return plain >> ch('+') >> plain; };
            RULE(lr_alt) { return (lr >> ch('+') >> +digit) | +digit; };
            RULE(lr)
            {
                return matcher([](auto& c, peg::Span sp) -> std::optional<peg::Span> {
                           ++c.user().lr;
                           return peg::Span{sp.start, sp.start};
                       }) >>
                       lr_alt;
            };
            PEG_START(twice);
        };

        int aa_runs = 0;

        struct PEG_GRAMMAR(PastCut)
        {
            RULE(aa)
            {
                return !pred([](char) {
                    ++aa_runs;
                    return false;
                }) >> commit((ch('a') >> cut >> ch('a')) | ch('b'));
            };
            RULE(x) { return (aa >> ch('!')) | (aa >> ch('?')); };
            PEG_START(x);
        };

        struct PEG_GRAMMAR(Window)
        {
            RULE(stat) { return +alpha >> ch('=') >> +digit >> ch(';'); };
            RULE(file) { return *stat; };
            PEG_START(file);
        };

        struct PEG_GRAMMAR(PassedCut)
        {
            RULE(a) { return commit(ch('x') >> cut >> ch('y')); };
            RULE(r) { return (-attempt(a) >> ch('q')) | (a >> ch('z')); };
            RULE(s) { return r | (ch('x') >> ch('!')); };
            RULE(t) { return (&attempt(a)) | (a >> ch('z')) | (ch('x') >> ch('!')); };
            RULE(u) { return (a >> ch('z')) | (ch('x') >> ch('!')); };
            PEG_START(s);
        };

        struct PEG_GRAMMAR(OwnCut)
        {
            RULE(b) { return -(attempt(commit(ch('x') >> cut >> ch('y')))) >> ch('k'); };
            RULE(t) { return (&b) | (b >> ch('z')) | (ch('x') >> ch('!')); };
            PEG_START(t);
        };

        struct PEG_GRAMMAR(ReusedLeftRecursion)
        {
            RULE(r0) { return +(commit(*r1 >> (r2 | rng('a', 'b')) >> cut >> !r1)); };
            RULE(r1) { return (r0 >> ch('b') >> rng('a', 'b')) | r0; };
            RULE(r2) { return ch('a'); };
            PEG_START(r0);
        };

        struct PEG_GRAMMAR(CycleDiagnostics)
        {
            RULE(r0) { return (r1 >> (ch('a') | ch('b') | r0)) | lit("a;"); };
            RULE(r1) { return (r2 >> !attempt(r2)) | (r2 >> ch('a') >> ch(';')); };
            RULE(r2) { return r1; };
            PEG_START(r0);
        };

} // namespace

TEST_CASE("an ordinary rule runs its body once per accepted invocation; head runs per round")
{
        {
            const std::string in{"12+34"};
            peg::Context<char, TicksUser> ctx{in, TicksUser{}};
            REQUIRE(RunOnce::recognize(RunOnce::twice, ctx));
            CHECK(ctx.ended());
            CHECK(ctx.user().plain == 2);
        }
        {
            const std::string in{"1+2+3"};
            peg::Context<char, TicksUser> ctx{in, TicksUser{}};
            REQUIRE(RunOnce::recognize(RunOnce::lr, ctx));
            CHECK(ctx.ended());
            // Informational count of matcher invocations across rounds (memo hits on
            // inner recursion do not re-run matcher inside one round).
            CHECK(ctx.user().lr == 4);
        }
}

TEST_CASE("a choice may backtrack past a committed cut")
{
        for (const char* in : {"aa?", "aa!", "b?", "b!"}) {
            const std::string input{in};
            peg::Context ctx{input};
            aa_runs = 0;
            if (!PastCut::recognize(ctx)) {
                FAIL("failed to parse ", in);
            }
            CHECK(ctx.ended());
            CHECK(aa_runs >= 1);
            CHECK(aa_runs <= 4);
        }
        {
            const std::string in{"ab?"};
            peg::Context ctx{in};
            peg::RecognitionTable t;
            CHECK_FALSE(
                (peg::detail::rec::
                     recognize_into_table<PastCut, PastCut::x_tag, peg::Context<char>, true>(ctx,
                                                                                             t)));
            CHECK(t.cut_active() == false);
            CHECK(t.invariants_hold());
        }
}

TEST_CASE("repetition memo floor sweeps amortize live memo links on long input")
{
        std::string in;
        for (int i = 0; i < 20000; ++i) {
            in += "ab=12;";
        }
        peg::Context ctx{in};
        peg::RecognitionTable t;
        CHECK((
            peg::detail::rec::
                recognize_into_table<Window, Window::file_tag, peg::Context<char>, false>(ctx, t)));
        CHECK(ctx.ended());
        CHECK(t.invariants_hold());
        CHECK(t.memo_buckets().invariants_hold(t.entries()));
        CHECK(t.body_storage_size() == 0u);
        // Amortized sweeps keep live memo links well below one per statement.
        CHECK(t.memo_buckets().size() <= 64u);
}

TEST_CASE("I13: a memoized Abort is independent of attempt")
{
        {
            const std::string in{"x!"};
            peg::Context ctx{in};
            CHECK_FALSE(PassedCut::recognize(PassedCut::t, ctx));
            const auto err = ctx.take_error();
            REQUIRE(err.has_value());
            CHECK(err->position() == 1);
            CHECK(has_item(err->expected(), peg::ExpectedKind::Literal, "'y'"));
        }
        {
            const std::string in{"x!"};
            peg::Context ctx{in};
            peg::RecognitionTable t;
            // Evaluate rule a directly into shared table (caches Abort in memo).
            CHECK_FALSE(
                (peg::detail::rec::
                     recognize_into_table<PassedCut, PassedCut::a_tag, peg::Context<char>, true>(
                         ctx, t)));
            ctx.reset(0);
            CHECK_FALSE(
                (peg::detail::rec::
                     recognize_into_table<PassedCut, PassedCut::u_tag, peg::Context<char>, true>(
                         ctx, t)));
            CHECK(t.invariants_hold());
            CHECK(t.open_rule_count() == 0u);
            const auto err = ctx.take_error();
            REQUIRE(err.has_value());
            CHECK(err->position() == 1u);
        }
}

TEST_CASE("I13: attempt isolates speculation without changing the cached Abort")
{
        const std::string in{"x!"};
        peg::Context ctx{in};
        CHECK(OwnCut::recognize(ctx));
        CHECK(ctx.ended());
}

TEST_CASE("LR cache: public entries never reuse the previous entry's seed history")
{
        const std::string in{"aa"};
        peg::Context reused{in};
        for (int round = 0; round < 3; ++round) {
            reused.reset(1);
            CHECK(ReusedLeftRecursion::recognize(ReusedLeftRecursion::r0, reused));
            reused.reset(0);
            const bool whole = ReusedLeftRecursion::recognize(ReusedLeftRecursion::r0, reused);
            INFO("whole parse at pos 0 ok=", whole);
            reused.reset(1);
            CHECK(ReusedLeftRecursion::recognize(ReusedLeftRecursion::r0, reused));
        }
        peg::Context fresh{in};
        fresh.reset(1);
        CHECK(ReusedLeftRecursion::recognize(ReusedLeftRecursion::r0, fresh));
}

template<class Diag>
void check_lr_diag_deterministic()
{
        const std::string in{"a"};
        peg::Context<char, void, Diag> fresh{in};
        CHECK_FALSE(CycleDiagnostics::recognize(fresh));
        auto reference = fresh.take_error();
        REQUIRE(reference.has_value() == (std::is_same_v<Diag, peg::diag_none> ? false : true));
        if constexpr (std::is_same_v<Diag, peg::diag_none>) {
            return;
        } else {
            peg::Context<char, void, Diag> reused{in};
            (void)CycleDiagnostics::recognize(CycleDiagnostics::r2, reused);
            (void)reused.take_error();
            for (int i = 0; i < 3; ++i) {
                reused.reset(0);
                CHECK_FALSE(CycleDiagnostics::recognize(reused));
                auto actual = reused.take_error();
                REQUIRE(actual.has_value());
                CHECK(actual->position() == reference->position());
                CHECK(std::ranges::equal(actual->expected(), reference->expected()));
            }
            // Reused RecognitionTable across separate Context runs after begin_parse.
            peg::RecognitionTable t;
            peg::Context<char, void, Diag> tctx{in};
            for (int i = 0; i < 2; ++i) {
                CHECK_FALSE((peg::detail::rec::recognize_into_table<CycleDiagnostics,
                                                                    CycleDiagnostics::r0_tag,
                                                                    peg::Context<char, void, Diag>,
                                                                    true>(tctx, t)));
                auto e = tctx.take_error();
                REQUIRE(e.has_value());
                CHECK(e->position() == reference->position());
                tctx.reset(0);
            }
        }
}

TEST_CASE("LR diagnostics: published rounds are deterministic across public entries")
{
        check_lr_diag_deterministic<peg::diag_full>();
        check_lr_diag_deterministic<peg::diag_single>();
        check_lr_diag_deterministic<peg::diag_none>();
}
