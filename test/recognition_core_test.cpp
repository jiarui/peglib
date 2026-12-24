#include "peglib/grammar.h"
#include "peglib/parse.h"

#include "doctest.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <random>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

using namespace peg::detail::rec;
using peg::BodyItemKind;
using peg::entry_nil_value;
using peg::grammar_rule_id;
using peg::MatchStatus;
using peg::RecognitionTable;
using peg::RuleId;
using peg::SkipMode;
using peg::Span;

using Ctx = peg::Context<char, void, peg::diag_none>;

// ---------------------------------------------------------------------------
// Test helpers: table invariants, entry lookup, and the static-type BodyItem
// contract consumer simulating how R2 reduction will walk EntryRange.
// ---------------------------------------------------------------------------

void check_clean_table(const RecognitionTable& t)
{
    CHECK(t.invariants_hold());
    CHECK(t.memo_buckets().invariants_hold(t.entries()));
    CHECK(t.open_rule_count() == 0u);
    CHECK(t.scratch_size() == 0u);
    CHECK(t.scope_depth() == 0u);
}

peg::EntryRef find_entry_ref(const RecognitionTable& t, RuleId rule, std::size_t pos)
{
    for (std::size_t i = 0; i < t.entries().size(); ++i) {
        const auto& e = t.entries()[i];
        if (e.rule == rule && e.source_begin == pos) {
            return peg::EntryRef{i};
        }
    }
    return peg::EntryRef::nil();
}

struct BodyStats
{
    std::size_t child_items = 0;
    std::size_t leaf_items = 0;
    std::size_t group_items = 0;
    std::size_t choice_items = 0;
    std::size_t rep_items = 0;
    std::size_t opt_items = 0;
};

template<class G, class E>
void consume_body_items(
    peg::EntryView owner, std::size_t& pos, const E& expr, BodyStats& stats, std::size_t depth);

template<class G, class Tag>
void consume_rule_entry(peg::EntryView entry, BodyStats& stats, std::size_t depth)
{
    REQUIRE(entry.valid());
    REQUIRE(entry.status() == MatchStatus::match);
    REQUIRE(depth < 512u);
    std::size_t pos = 0;
    consume_body_items<G>(entry, pos, rec_rule_body<G, Tag>(), stats, depth);
    CHECK(pos == entry.body().size());
}

template<class G, class E>
void consume_body_items(
    peg::EntryView owner, std::size_t& pos, const E& expr, BodyStats& stats, std::size_t depth)
{
    REQUIRE(depth < 512u);
    using Clean = rec_clean_t<E>;
    const peg::EntryRange body = owner.body();
    if constexpr (RuleRefExpr<Clean>) {
        REQUIRE(pos < body.size());
        const peg::BodyItem& it = body[pos];
        REQUIRE(it.kind() == BodyItemKind::child);
        const peg::EntryView child = owner.entry(it.child_ref());
        REQUIRE(child.valid());
        REQUIRE(child.status() == MatchStatus::match);
        REQUIRE(child.source_begin() >= owner.source_begin());
        REQUIRE(child.source_end() <= owner.source_end());
        ++pos;
        ++stats.child_items;
        consume_rule_entry<G, typename Clean::tag>(child, stats, depth + 1);
    } else if constexpr (ValueLeafExpr<Clean>) {
        REQUIRE(pos < body.size());
        const peg::BodyItem& it = body[pos];
        REQUIRE(it.kind() == BodyItemKind::leaf);
        const peg::Span sp = it.source_span();
        REQUIRE(sp.end >= sp.start);
        REQUIRE(sp.start >= owner.source_begin());
        REQUIRE(sp.end <= owner.source_end());
        if constexpr (rec_is_tok_v<Clean>) {
            REQUIRE(sp.end == sp.start + 1u);
        }
        ++pos;
        ++stats.leaf_items;
    } else if constexpr (VoidLeafExpr<Clean> || CutExpr<Clean> || PredicateExpr<Clean>) {
        // Zero BodyItems.
    } else if constexpr (LexemeExpr<Clean> || CommitExpr<Clean> || AttemptExpr<Clean>) {
        consume_body_items<G>(owner, pos, expr.kid, stats, depth + 1);
    } else if constexpr (SeqExpr<Clean>) {
        expr.map_children([&](const auto&... kids) {
            auto step = [&](const auto& kid) {
                consume_body_items<G>(owner, pos, kid, stats, depth + 1);
            };
            (step(kids), ...);
        });
    } else if constexpr (AltExpr<Clean>) {
        REQUIRE(pos < body.size());
        const peg::BodyItem& hdr = body[pos];
        REQUIRE(hdr.kind() == BodyItemKind::choice);
        const std::size_t winner = hdr.winner();
        const std::size_t branch_end = hdr.branch_end();
        REQUIRE(winner < Clean::arity);
        REQUIRE(branch_end >= pos + 1u);
        REQUIRE(branch_end <= body.size());
        std::size_t sub_pos = pos + 1u;
        std::size_t index = 0;
        bool found = false;
        expr.map_children([&](const auto&... branches) {
            auto one = [&](const auto& b) {
                if (index++ == winner) {
                    found = true;
                    consume_body_items<G>(owner, sub_pos, b, stats, depth + 1);
                }
            };
            (one(branches), ...);
        });
        REQUIRE(found);
        REQUIRE(sub_pos == branch_end);
        pos = branch_end;
        ++stats.choice_items;
    } else if constexpr (OptExpr<Clean>) {
        REQUIRE(pos < body.size());
        const peg::BodyItem& hdr = body[pos];
        REQUIRE(hdr.kind() == BodyItemKind::optional);
        REQUIRE(hdr.count() <= 1u);
        REQUIRE(hdr.range_begin() == pos + 1u);
        REQUIRE(hdr.range_end() <= body.size());
        std::size_t sub_pos = hdr.range_begin();
        if (hdr.count() == 1u) {
            consume_body_items<G>(owner, sub_pos, expr.kid, stats, depth + 1);
        }
        REQUIRE(sub_pos == hdr.range_end());
        pos = hdr.range_end();
        ++stats.opt_items;
    } else if constexpr (StarExpr<Clean> || PlusExpr<Clean> || TimesExpr<Clean>) {
        REQUIRE(pos < body.size());
        const peg::BodyItem& hdr = body[pos];
        REQUIRE(hdr.kind() == BodyItemKind::repetition);
        const std::size_t count = hdr.count();
        const std::size_t range_begin = hdr.range_begin();
        const std::size_t range_end = hdr.range_end();
        REQUIRE(range_begin == pos + 1u);
        REQUIRE(range_end <= body.size());
        std::size_t sub_pos = range_begin;
        using Kid = std::remove_cvref_t<decltype(expr.kid)>;
        constexpr BodyItemShapeKind kshape = body_item_shape_v<Kid>;
        if constexpr (kshape == BodyItemShapeKind::one) {
            for (std::size_t i = 0; i < count; ++i) {
                consume_body_items<G>(owner, sub_pos, expr.kid, stats, depth + 1);
            }
            REQUIRE(sub_pos == range_end);
        } else if constexpr (kshape == BodyItemShapeKind::zero) {
            REQUIRE(range_begin == range_end);
            REQUIRE(sub_pos == range_end);
        } else {
            for (std::size_t i = 0; i < count; ++i) {
                REQUIRE(sub_pos < range_end);
                const peg::BodyItem& g = body[sub_pos];
                REQUIRE(g.kind() == BodyItemKind::group);
                const std::size_t gb = g.range_begin();
                const std::size_t ge = g.range_end();
                REQUIRE(gb == sub_pos + 1u);
                REQUIRE(ge >= gb);
                REQUIRE(ge <= range_end);
                std::size_t inner_pos = gb;
                consume_body_items<G>(owner, inner_pos, expr.kid, stats, depth + 1);
                REQUIRE(inner_pos == ge);
                sub_pos = ge;
                ++stats.group_items;
            }
            REQUIRE(sub_pos == range_end);
        }
        pos = range_end;
        ++stats.rep_items;
    } else {
        FAIL("unknown expression kind in BodyItem consumer");
    }
}

template<class G, class Tag>
void verify_root_body(const RecognitionTable& t)
{
    REQUIRE(t.root_ref().is_nil() == false);
    peg::EntryView root = t.root();
    BodyStats stats;
    consume_rule_entry<G, Tag>(root, stats, 0);
}

struct RunResult
{
    bool ok = false;
    std::size_t pos = 0;
    std::size_t table_pos = 0;
    MatchStatus root_status = MatchStatus::fail;      // outermost entry's published status
    peg::EntryRef root_entry = peg::EntryRef::nil();  // table.root_ref() (nil on root failure)
    peg::EntryRef outer_entry = peg::EntryRef::nil(); // outermost rule's own entry even on fail
};

template<class G, class Tag, bool Build, class CtxT>
RunResult run_rec(CtxT& input, RecognitionTable& table)
{
    const std::size_t start = input.mark();
    RunResult r;
    r.ok = recognize_into_table<G, Tag, CtxT, Build>(input, table);
    r.pos = input.mark();
    r.table_pos = table.position();
    r.root_entry = table.root_ref();
    const RuleId id = grammar_rule_id<G, Tag>();
    peg::EntryRef outer = find_entry_ref(table, id, start);
    if (!outer.is_nil()) {
        r.root_status = peg::status_of(table.entry(outer).flags);
        r.outer_entry = outer;
    }
    return r;
}

// ===========================================================================
// Leaf rules, positions, non-zero starts, Build vs Drop
// ===========================================================================

struct LeafGrammar : peg::recognition_grammar<LeafGrammar>
{
    RULE(p_pred)
    {
        return pred([](char c) { return c == 'q'; });
    };
    RULE(p_ch) { return ch('x'); };
    RULE(p_rng) { return rng('a', 'f'); };
    RULE(p_set) { return set("+-*"); };
    RULE(p_any) { return any; };
    RULE(p_eof) { return eof; };
    RULE(p_eol) { return eol; };
    RULE(p_eps) { return eps; };
    RULE(p_cut) { return commit(ch('x') >> cut >> ch('y')); };
    RULE(p_lit) { return lit("abcd"); };
    RULE(p_tok) { return tok(digit); };
    RULE(p_toklit) { return tok_lit("if"); };
    RULE(p_matcher)
    {
        return matcher([](Ctx& c, peg::Span sp) -> std::optional<peg::Span> {
            std::size_t e = sp.start;
            while (e < c.input_size() && c.at(e) == '_') {
                ++e;
            }
            if (e == sp.start) {
                return std::nullopt;
            }
            return peg::Span{sp.start, e};
        });
    };
    RULE(bad_match_end)
    {
        return matcher([](Ctx&, peg::Span sp) -> std::optional<peg::Span> {
            return peg::Span{sp.start, sp.start + 100};
        });
    };
    RULE(bad_match_back)
    {
        return ch('a') >> ch('b') >> ch('c') >> ch('d') >> ch('e') >>
               matcher([](Ctx&, peg::Span) -> std::optional<peg::Span> { return peg::Span{2, 1}; });
    };
    RULE(void_sub) { return ch('z'); };
    RULE(parent_void_child) { return void_sub >> tok(digit) >> ch('!'); };
    RULE(parent_two) { return p_tok >> parent_void_child; };
    RULE(eol_all) { return +eol; };
    RULE(optional_rule) { return -ch('a') >> -tok(digit); };
    RULE(times_rule) { return (std::size_t{3} * ch('a')) >> (std::size_t{0} * ch('b')) >> eof; };
    RULE(zero_star) { return *(eps) >> eof; };
    PEG_START(parent_two);
};

template<class Tag>
void check_leaf_case(const std::string& s,
                     std::size_t start,
                     bool expected_ok,
                     std::size_t expected_end,
                     std::size_t expected_body_items)
{
    for (std::size_t build_mode = 0; build_mode < 2; ++build_mode) {
        CAPTURE(s);
        CAPTURE(start);
        CAPTURE(build_mode);
        Ctx ctx{s};
        ctx.reset(start);
        RecognitionTable table;
        RunResult r;
        if (build_mode == 0) {
            r = run_rec<LeafGrammar, Tag, true>(ctx, table);
        } else {
            r = run_rec<LeafGrammar, Tag, false>(ctx, table);
        }
        CHECK(r.pos == r.table_pos);
        CHECK(r.ok == expected_ok);
        CHECK(r.pos == expected_end);
        CHECK(r.table_pos == expected_end);
        check_clean_table(table);
        if (expected_ok) {
            REQUIRE_FALSE(r.root_entry.is_nil());
            CHECK(table.root_ref() == r.root_entry);
            CHECK(table.view(r.root_entry).source_begin() == start);
            CHECK(table.view(r.root_entry).span().start == start);
            CHECK(table.view(r.root_entry).span().end == expected_end);
            if (build_mode == 0) {
                CHECK(table.root().body_count() == expected_body_items);
                verify_root_body<LeafGrammar, Tag>(table);
            } else {
                CHECK(table.body_storage_size() == 0u);
                CHECK(table.root().body_count() == 0u);
            }
        } else {
            CHECK(table.root_ref().is_nil());
            CHECK(r.pos == start);
        }
    }
}

TEST_CASE("recognition core: leaves match/fail at start, mid and EOF and non-zero starts")
{
    check_leaf_case<LeafGrammar::p_ch_tag>("x", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_ch_tag>("ax", 1, true, 2, 0);
    check_leaf_case<LeafGrammar::p_ch_tag>("a", 0, false, 0, 0);
    check_leaf_case<LeafGrammar::p_ch_tag>("", 0, false, 0, 0);
    check_leaf_case<LeafGrammar::p_pred_tag>("q", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_pred_tag>("p", 0, false, 0, 0);
    check_leaf_case<LeafGrammar::p_rng_tag>("a", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_rng_tag>("f", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_rng_tag>("g", 0, false, 0, 0);
    check_leaf_case<LeafGrammar::p_set_tag>("+", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_set_tag>("*", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_set_tag>("/", 0, false, 0, 0);
    check_leaf_case<LeafGrammar::p_any_tag>("z", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_any_tag>("", 0, false, 0, 0);

    check_leaf_case<LeafGrammar::p_eof_tag>("", 0, true, 0, 0);
    check_leaf_case<LeafGrammar::p_eof_tag>("abc", 3, true, 3, 0);
    check_leaf_case<LeafGrammar::p_eof_tag>("abc", 2, false, 2, 0);
    check_leaf_case<LeafGrammar::p_eps_tag>("anything", 4, true, 4, 0);

    check_leaf_case<LeafGrammar::p_eol_tag>("\r\n", 0, true, 2, 0);
    check_leaf_case<LeafGrammar::p_eol_tag>("\n", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_eol_tag>("\r", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_eol_tag>("\r\r", 0, true, 1, 0);
    check_leaf_case<LeafGrammar::p_eol_tag>("x", 0, false, 0, 0);

    check_leaf_case<LeafGrammar::p_lit_tag>("abcd", 0, true, 4, 0);
    check_leaf_case<LeafGrammar::p_lit_tag>("xxabcdy", 2, true, 6, 0);
    check_leaf_case<LeafGrammar::p_lit_tag>("abcx", 0, false, 0, 0); // partial lit rewinds fully
    check_leaf_case<LeafGrammar::p_lit_tag>("ab", 0, false, 0, 0);   // EOF partial lit rewinds

    check_leaf_case<LeafGrammar::p_tok_tag>("7x", 0, true, 1, 1);
    check_leaf_case<LeafGrammar::p_tok_tag>("x7", 1, true, 2, 1);
    check_leaf_case<LeafGrammar::p_tok_tag>("x", 0, false, 0, 0);
    check_leaf_case<LeafGrammar::p_toklit_tag>("if!", 0, true, 2, 1);
    check_leaf_case<LeafGrammar::p_toklit_tag>("ix", 0, false, 0, 0);
    check_leaf_case<LeafGrammar::p_matcher_tag>("___", 0, true, 3, 1);
    check_leaf_case<LeafGrammar::p_matcher_tag>("__ab", 0, true, 2, 1);
    check_leaf_case<LeafGrammar::p_matcher_tag>("abc", 0, false, 0, 0);
    check_leaf_case<LeafGrammar::p_cut_tag>("xy", 0, true, 2, 0);
    check_leaf_case<LeafGrammar::p_cut_tag>("x!", 0, false, 0, 0);

    // Sub-rule child item for a void-body rule, value leaf and zero leaves.
    check_leaf_case<LeafGrammar::parent_void_child_tag>("z5!", 0, true, 3, 2);
    check_leaf_case<LeafGrammar::parent_two_tag>("1z5!", 0, true, 4, 2);
}

// ===========================================================================
// Repetition, optional, times and zero-width loops
// ===========================================================================

struct RepGrammar : peg::recognition_grammar<RepGrammar>
{
    RULE(star_zero) { return *eps; };
    RULE(star_var) { return *(tok(digit) >> ch(',')); };
    RULE(star_one) { return *tok(digit); };
    RULE(opt_one) { return -ch('a') >> -tok(digit); };
    RULE(times_n) { return (std::size_t{3} * ch('a')) >> (std::size_t{0} * ch('b')) >> eof; };
    RULE(plus_one) { return +ch('a'); };
    RULE(group_var) { return +((ch('a') >> -ch('b')) | ch('c')); };
    PEG_START(star_one);
};

struct PLegacy : peg::grammar<PLegacy, void>
{
    RULE(star_zero) { return *eps; };
    ACT(star_zero) = [](auto&&...) {
    };
    RULE(star_var) { return *(tok(digit) >> ch(',')); };
    ACT(star_var) = [](auto&&...) {
    };
    RULE(star_one) { return *tok(digit); };
    ACT(star_one) = [](auto&&...) {
    };
    RULE(opt_one) { return -ch('a') >> -tok(digit); };
    ACT(opt_one) = [](auto&&...) {
    };
    RULE(times_n) { return (std::size_t{3} * ch('a')) >> (std::size_t{0} * ch('b')) >> eof; };
    ACT(times_n) = [](auto&&...) {
    };
    RULE(plus_one) { return +ch('a'); };
    ACT(plus_one) = [](auto&&...) {
    };
    RULE(group_var) { return +((ch('a') >> -ch('b')) | ch('c')); };
    ACT(group_var) = [](auto&&...) {
    };
    PEG_START(star_one);
};

#define REP_CHECK_RULE(NAME)                                                                       \
    do {                                                                                           \
        Ctx lctx{s};                                                                               \
        const bool lok = PLegacy::parse(PLegacy::NAME, lctx);                                      \
        const std::size_t lpos = lctx.mark();                                                      \
        Ctx bctx{s};                                                                               \
        RecognitionTable bt;                                                                       \
        const RunResult br = run_rec<RepGrammar, RepGrammar::NAME##_tag, true>(bctx, bt);          \
        Ctx dctx{s};                                                                               \
        RecognitionTable dt;                                                                       \
        const RunResult dr = run_rec<RepGrammar, RepGrammar::NAME##_tag, false>(dctx, dt);         \
        CAPTURE(s);                                                                                \
        CHECK(br.ok == lok);                                                                       \
        CHECK(br.pos == lpos);                                                                     \
        CHECK(dr.ok == br.ok);                                                                     \
        CHECK(dr.pos == br.pos);                                                                   \
        CHECK(br.pos == br.table_pos);                                                             \
        check_clean_table(bt);                                                                     \
        check_clean_table(dt);                                                                     \
        if (br.ok) {                                                                               \
            verify_root_body<RepGrammar, RepGrammar::NAME##_tag>(bt);                              \
            CHECK(bt.root().body_count() > 0u);                                                    \
        }                                                                                          \
        CHECK(dt.body_storage_size() == 0u);                                                       \
    } while (false)

TEST_CASE("recognition core: repetition, optional, times and zero-width progress rules")
{
    const std::vector<std::string> inputs = {
        "", "a", ",", "1", "12", "1,2,", "1,2", "1,2,3", ",,,", "aaa", "aab", "aaaa", "aaab"};
    for (const auto& s : inputs) {
        REP_CHECK_RULE(star_zero);
        REP_CHECK_RULE(star_var);
        REP_CHECK_RULE(star_one);
        REP_CHECK_RULE(opt_one);
        REP_CHECK_RULE(times_n);
        REP_CHECK_RULE(plus_one);
        REP_CHECK_RULE(group_var);
    }
#undef REP_CHECK_RULE

    {
        std::string s = "1,2,3";
        Ctx c{s};
        RecognitionTable t;
        REQUIRE(run_rec<RepGrammar, RepGrammar::star_var_tag, true>(c, t).ok);
        CHECK(c.mark() == 4u); // partial: last '3' without ',' is not a matched iteration
        const peg::BodyItem& rep = t.root().body()[0];
        CHECK(rep.kind() == BodyItemKind::repetition);
        CHECK(rep.count() == 2u);
        CHECK(rep.range_begin() == 1u);
        CHECK(rep.range_end() == t.root().body().size());
        // variable inner: each group has [group header][leaf]
        CHECK(rep.range_end() - rep.range_begin() == 4u);
        const peg::BodyItem& g0 = t.root().body()[rep.range_begin()];
        REQUIRE(g0.kind() == BodyItemKind::group);
        CHECK(g0.range_begin() == rep.range_begin() + 1u);
        CHECK(g0.range_end() == g0.range_begin() + 1u);
        CHECK(t.root().body()[g0.range_begin()].kind() == BodyItemKind::leaf);
        const std::size_t g1_idx = g0.range_end();
        CHECK(g1_idx + 2u == rep.range_end());
    }
    {
        std::string s = "";
        Ctx c{s};
        RecognitionTable t;
        const RunResult rr = run_rec<RepGrammar, RepGrammar::plus_one_tag, true>(c, t);
        CHECK_FALSE(rr.ok);
        CHECK(rr.root_status == MatchStatus::fail);
        CHECK(rr.pos == 0u);
    }
    {
        std::string s = "aa";
        Ctx c{s};
        RecognitionTable t;
        const RunResult rr = run_rec<RepGrammar, RepGrammar::times_n_tag, true>(c, t);
        CHECK_FALSE(rr.ok);
        CHECK(rr.root_status == MatchStatus::fail);
        CHECK(rr.pos == 0u);
        CHECK(rr.root_entry.is_nil());
    }
    {
        std::string s = "aaa";
        Ctx c{s};
        RecognitionTable t;
        REQUIRE(run_rec<RepGrammar, RepGrammar::times_n_tag, true>(c, t).ok);
        CHECK(t.root().body().size() == 2u);
        CHECK(t.root().body()[0].count() == 3u);
        CHECK(t.root().body()[1].count() == 0u);
    }
}

// ===========================================================================
// CommitCore 12 rules ported verbatim: differential vs legacy diag_none oracle
// ===========================================================================

#define COMMIT_CORE_BODIES(M)                                                                      \
    M(a, commit(ch('x') >> cut >> ch('y')))                                                        \
    M(fallback, a | (ch('x') >> ch('!')))                                                          \
    M(speculative, (-attempt(a) >> ch('q')) | (a >> ch('z')) | (ch('x') >> ch('!')))               \
    M(attempted, attempt(a) | (ch('x') >> ch('!')))                                                \
    M(success, ((commit(ch('x') >> cut >> ch('y')) >> ch('!')) | (ch('x') >> ch('y'))) >> eof)     \
    M(per_iteration, *(commit(ch('x') >> cut >> ch('y'))) >> eof)                                  \
    M(nested, commit(ch('x') >> cut >> *(ch('y') | ch('z'))) >> eof)                               \
    M(branch, commit((ch('x') >> cut >> ch('y')) | ch('z')) | ch('q'))                             \
    M(short_choice, commit(cut >> (2 * ch('a') | ch('a') >> ch('b'))) >> eof)                      \
    M(short_optional, commit(cut >> ((-(2 * ch('a')) >> ch('b')) | (ch('a') >> ch('b')))) >> eof)  \
    M(short_star, commit(cut >> ((*(2 * ch('a')) >> ch('b')) | (ch('a') >> ch('b')))) >> eof)      \
    M(exact_choice, commit(cut >> (ch('a') >> ch('a') | ch('a') >> ch('b'))) >> eof)

#define COMMIT_RULE_DECL(name, ...)                                                                \
    RULE(name)                                                                                     \
    {                                                                                              \
        return (__VA_ARGS__);                                                                      \
    };

struct CommitLegacy : peg::grammar<CommitLegacy, void>
{
    COMMIT_CORE_BODIES(COMMIT_RULE_DECL)
    PEG_START(fallback);
};

struct CommitRec : peg::recognition_grammar<CommitRec>
{
    COMMIT_CORE_BODIES(COMMIT_RULE_DECL)
    PEG_START(fallback);
};

#undef COMMIT_RULE_DECL

template<class Tag>
void check_commit_rule(peg::rule_ref<Tag> legacy_handle, const std::string& s, std::size_t start)
{
    Ctx lctx{s};
    lctx.reset(start);
    const bool lok = CommitLegacy::parse(legacy_handle, lctx);
    const std::size_t lpos = lctx.mark();

    Ctx bctx{s};
    bctx.reset(start);
    RecognitionTable bt;
    const RunResult br = run_rec<CommitRec, Tag, true>(bctx, bt);

    Ctx dctx{s};
    dctx.reset(start);
    RecognitionTable dt;
    const RunResult dr = run_rec<CommitRec, Tag, false>(dctx, dt);

    CAPTURE(s);
    CAPTURE(start);
    CHECK(br.ok == lok);
    CHECK(br.pos == lpos);
    CHECK(dr.ok == br.ok);
    CHECK(dr.pos == br.pos);
    CHECK(br.pos == br.table_pos);
    CHECK(dr.pos == dr.table_pos);
    CHECK(br.ok == (bt.root_ref().is_nil() == false));
    CHECK(br.root_status == dr.root_status);
    CHECK(br.ok ? (br.root_status == MatchStatus::match) : (br.root_status != MatchStatus::match));
    check_clean_table(bt);
    check_clean_table(dt);
    if (br.ok) {
        verify_root_body<CommitRec, Tag>(bt);
        std::size_t sum_body = 0;
        for (const auto& e : bt.entries()) {
            if (peg::status_of(e.flags) == MatchStatus::match) {
                sum_body += e.body_count;
            }
        }
        CHECK(bt.body_storage_size() == sum_body);
    } else {
        CHECK(bt.root_ref().is_nil());
    }
    CHECK(dt.body_storage_size() == 0u);
}

TEST_CASE("recognition core: CommitCore 12 rules match legacy fail/abort/cut/attempt positions")
{
    const std::vector<std::string> curated = {
        "",  "xy", "x!",  "xy!", "xz", "xqy", "aaab", "aab",  "aa",   "abab", "xyxy",  "xyxx",
        "z", "q",  "xyq", "xay", "y",  "b",   "ab",   "aabb", "aaab", "xxyy", "xyxyxy"};

#define CHECK_ALL_COMMIT(S, ST)                                                                    \
    do {                                                                                           \
        check_commit_rule(CommitLegacy::a, (S), (ST));                                             \
        check_commit_rule(CommitLegacy::fallback, (S), (ST));                                      \
        check_commit_rule(CommitLegacy::speculative, (S), (ST));                                   \
        check_commit_rule(CommitLegacy::attempted, (S), (ST));                                     \
        check_commit_rule(CommitLegacy::success, (S), (ST));                                       \
        check_commit_rule(CommitLegacy::per_iteration, (S), (ST));                                 \
        check_commit_rule(CommitLegacy::nested, (S), (ST));                                        \
        check_commit_rule(CommitLegacy::branch, (S), (ST));                                        \
        check_commit_rule(CommitLegacy::short_choice, (S), (ST));                                  \
        check_commit_rule(CommitLegacy::short_optional, (S), (ST));                                \
        check_commit_rule(CommitLegacy::short_star, (S), (ST));                                    \
        check_commit_rule(CommitLegacy::exact_choice, (S), (ST));                                  \
    } while (false)

    for (const auto& s : curated) {
        for (std::size_t start = 0; start <= s.size(); ++start) {
            CHECK_ALL_COMMIT(s, start);
        }
    }

    std::mt19937 rng_gen{1234567};
    const std::string alphabet = "xyzqab!c";
    for (int i = 0; i < 2500; ++i) {
        const std::size_t len = rng_gen() % 15u;
        std::string s;
        s.reserve(len);
        for (std::size_t k = 0; k < len; ++k) {
            s.push_back(alphabet[rng_gen() % alphabet.size()]);
        }
        CHECK_ALL_COMMIT(s, 0u);
    }
#undef CHECK_ALL_COMMIT

    // Explicit spot checks from commit_test.cpp semantics.
    {
        std::string in = "x!";
        Ctx c{in};
        CHECK(CommitRec::recognize(CommitRec::attempted, c));
        CHECK(c.mark() == 2u);
        std::string in2 = "x!";
        Ctx c2{in2};
        CHECK_FALSE(CommitRec::recognize(CommitRec::fallback, c2));
        CHECK(c2.mark() == 0u);
    }
    {
        std::string in = "xy?";
        Ctx c{in};
        CHECK_FALSE(CommitRec::recognize(CommitRec::success, c));
        CHECK(c.mark() == 0u);
    }
}

// ===========================================================================
// Memo hits (match/fail/abort), reentry, packrat bounds and SkipMode key
// ===========================================================================

struct CountPred
{
    static inline int calls = 0;
    constexpr bool operator()(char c) const noexcept
    {
        ++calls;
        return c >= 'a' && c <= 'z';
    }
};

struct MemoG : peg::recognition_grammar<MemoG>
{
    RULE(lc) { return pred(CountPred{}); };
    RULE(look_then_run) { return &lc >> lc; };
    RULE(fail_hit_alt) { return (!lc >> ch('z')) | (lc >> ch('y')) | ch('Z'); };
    RULE(rr) { return commit(pred(CountPred{}) >> cut >> ch('y')); };
    RULE(att_first) { return attempt(rr) | rr; };
    RULE(att_both) { return attempt(rr) | attempt(rr); };
    RULE(att_outer) { return ((attempt(rr) | attempt(rr)) >> ch('z')) | ch('x'); };
    RULE(self_a) { return (self_a >> ch('x')) | ch('a'); };
    RULE(pure_c) { return pure_c >> ch('x'); };
    RULE(cycle_caller) { return (pure_c >> ch('a')) | pure_c; };
    RULE(m1) { return m2 | ch('q'); };
    RULE(m2) { return m1 >> ch('x'); };
    PEG_START(look_then_run);
};

struct SkipModeG : peg::recognition_grammar<SkipModeG>
{
    RULE(num) { return tok(digit); };
    RULE(pair) { return &num >> lexeme(num); };
    PEG_START(pair);
};

template<class G, class Tag>
std::size_t count_rule_entries(const RecognitionTable& t)
{
    const RuleId id = grammar_rule_id<G, Tag>();
    std::size_t n = 0;
    for (const auto& e : t.entries()) {
        if (e.rule == id) {
            ++n;
        }
    }
    return n;
}

TEST_CASE("recognition core: match memo hit pushes one child without copying body")
{
    CountPred::calls = 0;
    {
        std::string s = "q";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::look_then_run_tag, true>(c, t);
        REQUIRE(r.ok);
        CHECK(r.pos == 1u);
        CHECK(CountPred::calls == 1);
        CHECK(count_rule_entries<MemoG, MemoG::lc_tag>(t) == 1u);
        const peg::EntryRef lc_ref = find_entry_ref(t, grammar_rule_id<MemoG, MemoG::lc_tag>(), 0);
        REQUIRE_FALSE(lc_ref.is_nil());
        // Root body: &lc produced 0 items, second lc produced 1 child item.
        REQUIRE(t.root().body_count() == 1u);
        CHECK(t.root().body()[0].kind() == BodyItemKind::child);
        CHECK(t.root().body()[0].child_ref() == lc_ref);
        // BodyStorage holds only root's 1 BodyItem; child body (0 items) not copied.
        CHECK(t.body_storage_size() == 1u);
        verify_root_body<MemoG, MemoG::look_then_run_tag>(t);
        check_clean_table(t);
    }
    CountPred::calls = 0;
    {
        std::string s = "q";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::look_then_run_tag, false>(c, t);
        REQUIRE(r.ok);
        CHECK(CountPred::calls == 1);
        CHECK(t.body_storage_size() == 0u);
        check_clean_table(t);
    }
}

// Legacy oracle agreement for these exact rules.
struct MemoLegacyG : peg::grammar<MemoLegacyG, void>
{
    RULE(rr) { return commit(ch('x') >> cut >> ch('y')); };
    RULE(att_first) { return attempt(rr) | rr; };
    RULE(att_both) { return attempt(rr) | attempt(rr); };
    RULE(att_outer) { return ((attempt(rr) | attempt(rr)) >> ch('z')) | ch('x'); };
    PEG_START(att_first);
};

TEST_CASE("recognition core: fail and abort memo hits and attempt downgrades")
{
    CountPred::calls = 0;
    {
        std::string s = "Z";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::fail_hit_alt_tag, true>(c, t);
        REQUIRE(r.ok);
        CHECK(r.pos == 1u);
        CHECK(CountPred::calls == 1); // lc evaluated once, second lookup was fail memo hit
        CHECK(count_rule_entries<MemoG, MemoG::lc_tag>(t) == 1u);
        const peg::EntryRef lc_ref = find_entry_ref(t, grammar_rule_id<MemoG, MemoG::lc_tag>(), 0);
        CHECK(peg::status_of(t.entry(lc_ref).flags) == MatchStatus::fail);
        // Winner branch is branch 2 (ch('Z')); failed branch 0/1 left no child items.
        REQUIRE(t.root().body_count() == 1u);
        CHECK(t.root().body()[0].kind() == BodyItemKind::choice);
        CHECK(t.root().body()[0].winner() == 2u);
        CHECK(t.root().body()[0].branch_end() == 1u);
        verify_root_body<MemoG, MemoG::fail_hit_alt_tag>(t);
        check_clean_table(t);
    }
    CountPred::calls = 0;
    {
        std::string s = "x!";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::att_first_tag, true>(c, t);
        CHECK_FALSE(r.ok);
        CHECK(r.root_status ==
              MatchStatus::abort); // attempt(R) fails, plain R hits abort memo -> abort
        CHECK(r.pos == 0u);
        CHECK(CountPred::calls == 1); // R ran once only
        CHECK(count_rule_entries<MemoG, MemoG::rr_tag>(t) == 1u);
        check_clean_table(t);
    }
    CountPred::calls = 0;
    {
        std::string s = "x!";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::att_both_tag, true>(c, t);
        CHECK_FALSE(r.ok);
        CHECK(r.root_status == MatchStatus::fail); // both branches downgraded via attempt
        CHECK(r.pos == 0u);
        CHECK(CountPred::calls == 1);
        CHECK(count_rule_entries<MemoG, MemoG::rr_tag>(t) == 1u);
        check_clean_table(t);
    }
    CountPred::calls = 0;
    {
        std::string s = "x!";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::att_outer_tag, true>(c, t);
        REQUIRE(r.ok);
        CHECK(r.pos == 1u); // inner group failed ordinarily after attempt, outer alt matched 'x'
        CHECK(CountPred::calls == 1);
        verify_root_body<MemoG, MemoG::att_outer_tag>(t);
        check_clean_table(t);
    }
    // Legacy oracle agreement for these exact rules.
    {
        std::string s = "x!";
        Ctx l1{s};
        CHECK_FALSE(MemoLegacyG::parse(MemoLegacyG::att_first, l1));
        CHECK(l1.mark() == 0u);
        Ctx l2{s};
        CHECK_FALSE(MemoLegacyG::parse(MemoLegacyG::att_both, l2));
        CHECK(l2.mark() == 0u);
        Ctx l3{s};
        CHECK(MemoLegacyG::parse(MemoLegacyG::att_outer, l3));
        CHECK(l3.mark() == 1u);
    }
}

TEST_CASE("recognition core: non-LR evaluating reentry seed failure and pure cycles")
{
    {
        std::string s = "aaa";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::self_a_tag, true>(c, t);
        REQUIRE(r.ok);
        CHECK(r.pos == 1u); // non-LR seed fail: base 'a' matches once, no Warth growth
        CHECK(count_rule_entries<MemoG, MemoG::self_a_tag>(t) == 1u);
        CHECK(r.root_status == MatchStatus::match);
        verify_root_body<MemoG, MemoG::self_a_tag>(t);
        check_clean_table(t);
    }
    {
        std::string s = "b";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::self_a_tag, false>(c, t);
        CHECK_FALSE(r.ok);
        CHECK(r.pos == 0u);
        CHECK(r.root_status == MatchStatus::fail);
        check_clean_table(t);
    }
    {
        std::string s = "x";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::pure_c_tag, true>(c, t);
        CHECK_FALSE(r.ok);
        CHECK(r.pos == 0u);
        CHECK(r.root_status == MatchStatus::fail);
        CHECK(count_rule_entries<MemoG, MemoG::pure_c_tag>(t) == 1u);
        check_clean_table(t);
    }
    {
        std::string s = "x";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::cycle_caller_tag, true>(c, t);
        CHECK_FALSE(r.ok); // (pure_c 'a') fails, second pure_c memo fail hit -> clean fail
        CHECK(r.pos == 0u);
        CHECK(count_rule_entries<MemoG, MemoG::pure_c_tag>(t) == 1u);
        check_clean_table(t);
    }
    {
        std::string s = "qx";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<MemoG, MemoG::m1_tag, true>(c, t);
        REQUIRE(r.ok);
        CHECK(r.pos == 1u);
        CHECK(count_rule_entries<MemoG, MemoG::m1_tag>(t) == 1u);
        verify_root_body<MemoG, MemoG::m1_tag>(t);
        check_clean_table(t);
    }
}

TEST_CASE("recognition core: SkipMode participates in memo key and entry flags")
{
    std::string s = "7";
    Ctx c{s};
    RecognitionTable t;
    const RunResult r = run_rec<SkipModeG, SkipModeG::pair_tag, true>(c, t);
    REQUIRE(r.ok);
    CHECK(r.pos == 1u);
    const RuleId num_id = grammar_rule_id<SkipModeG, SkipModeG::num_tag>();
    const peg::EntryRef sk_ref = t.find_memo(num_id, peg::SkipMode::skip, 0);
    const peg::EntryRef nosk_ref = t.find_memo(num_id, peg::SkipMode::no_skip, 0);
    REQUIRE_FALSE(sk_ref.is_nil());
    REQUIRE_FALSE(nosk_ref.is_nil());
    CHECK(sk_ref != nosk_ref);
    CHECK(t.view(sk_ref).skipped());
    CHECK_FALSE(t.view(nosk_ref).skipped());
    CHECK(t.view(sk_ref).status() == MatchStatus::match);
    CHECK(t.view(nosk_ref).status() == MatchStatus::match);
    CHECK(count_rule_entries<SkipModeG, SkipModeG::num_tag>(t) == 2u);
    REQUIRE(t.root().body_count() == 1u); // &num 0 items + lexeme(num) 1 child
    CHECK(t.root().body()[0].child_ref() == nosk_ref);
    verify_root_body<SkipModeG, SkipModeG::pair_tag>(t);
    check_clean_table(t);
}

// Packrat pyramid grammar: u_k = (u_{k-1} >> u_{k-2}) | u_{k-1} style exponential revisits.
struct PackratG : peg::recognition_grammar<PackratG>
{
    RULE(u0) { return pred(CountPred{}); };
    RULE(u1) { return (u0 >> u0) | u0; };
    RULE(u2) { return (u1 >> u1) | u1; };
    RULE(u3) { return (u2 >> u2) | u2; };
    RULE(u4) { return (u3 >> u3) | u3; };
    RULE(u5) { return (u4 >> u4) | u4; };
    RULE(u6) { return (u5 >> u5) | u5; };
    PEG_START(u6);
};

TEST_CASE("recognition core: default packrat bounds leaf calls and entry growth on revisits")
{
    CountPred::calls = 0;
    const std::string s(40, 'a');
    Ctx c{s};
    RecognitionTable t;
    const RunResult r = run_rec<PackratG, PackratG::u6_tag, true>(c, t);
    REQUIRE(r.ok);
    // Base u0 calls CountPred at most once per distinct input position.
    CHECK(CountPred::calls <= static_cast<int>(s.size() + 1u));
    CHECK(t.entry_count() <= 7u * (s.size() + 1u));
    CHECK(r.pos == r.table_pos);
    check_clean_table(t);
    verify_root_body<PackratG, PackratG::u6_tag>(t);
}

// ===========================================================================
// Scratch rewind, predicate leakage, mid-parse invariants and cut/floor sweeps
// ===========================================================================

struct ScratchG : peg::recognition_grammar<ScratchG>
{
    RULE(a) { return tok(digit); };
    RULE(b) { return tok(digit); };
    RULE(parent) { return (a >> b >> ch('!')) | (a >> b >> ch('?')); };
    RULE(pred_leak) { return &(a >> b) >> a; };
    RULE(neg_leak) { return !(ch('q') >> b) >> a; };
    PEG_START(parent);
};

inline const peg::RecognitionTable* g_inspect_table = nullptr;
inline int g_invariant_checks = 0;

struct ScratchInspectG : peg::recognition_grammar<ScratchInspectG>
{
    RULE(m)
    {
        return matcher([](Ctx& c, peg::Span sp) -> std::optional<peg::Span> {
            if (g_inspect_table != nullptr) {
                ++g_invariant_checks;
                CHECK(g_inspect_table->invariants_hold());
                CHECK(g_inspect_table->memo_buckets().invariants_hold(g_inspect_table->entries()));
            }
            if (sp.start < c.input_size() && c.at(sp.start) == 'a') {
                return peg::Span{sp.start, sp.start + 1};
            }
            return std::nullopt;
        });
    };
    RULE(sub) { return m >> -ch(','); };
    RULE(top_i) { return (commit(sub >> cut >> sub) | attempt(sub >> sub)) >> *(sub >> ch(';')); };
    PEG_START(top_i);
};

TEST_CASE("recognition core: failed branches and predicates leak no scratch BodyItems")
{
    {
        std::string s = "12?";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<ScratchG, ScratchG::parent_tag, true>(c, t);
        REQUIRE(r.ok);
        CHECK(r.pos == 3u);
        // Branch 0 pushed child(a)+child(b) then failed; branch 1 (winner=1) has child(a)+child(b).
        REQUIRE(t.root().body_count() == 3u);
        CHECK(t.root().body()[0].kind() == BodyItemKind::choice);
        CHECK(t.root().body()[0].winner() == 1u);
        CHECK(t.root().body()[0].branch_end() == 3u);
        CHECK(t.root().body()[1].kind() == BodyItemKind::child);
        CHECK(t.root().body()[2].kind() == BodyItemKind::child);
        const RuleId a_id = grammar_rule_id<ScratchG, ScratchG::a_tag>();
        const RuleId b_id = grammar_rule_id<ScratchG, ScratchG::b_tag>();
        CHECK(t.entry(t.root().body()[1].child_ref()).rule == a_id);
        CHECK(t.entry(t.root().body()[2].child_ref()).rule == b_id);
        verify_root_body<ScratchG, ScratchG::parent_tag>(t);
        check_clean_table(t);
    }
    {
        std::string s = "12";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<ScratchG, ScratchG::pred_leak_tag, true>(c, t);
        REQUIRE(r.ok);
        CHECK(r.pos == 1u); // &(...) consumed nothing, outer a consumed '1'
        REQUIRE(t.root().body_count() == 1u);
        CHECK(t.root().body()[0].kind() == BodyItemKind::child);
        verify_root_body<ScratchG, ScratchG::pred_leak_tag>(t);
        check_clean_table(t);
    }
    {
        std::string s = "12";
        Ctx c{s};
        RecognitionTable t;
        const RunResult r = run_rec<ScratchG, ScratchG::neg_leak_tag, true>(c, t);
        REQUIRE(r.ok);
        REQUIRE(t.root().body_count() == 1u);
        verify_root_body<ScratchG, ScratchG::neg_leak_tag>(t);
        check_clean_table(t);
    }
    g_invariant_checks = 0;
    const std::vector<std::string> mid_inputs = {
        "aa,a;aa,a;", "aaa,a;aa,a;a;", "aa,a;aa,a;aa,a;aa"};
    int total_ok = 0;
    for (const auto& s : mid_inputs) {
        Ctx c{s};
        RecognitionTable t;
        g_inspect_table = &t;
        const RunResult r = run_rec<ScratchInspectG, ScratchInspectG::top_i_tag, true>(c, t);
        g_inspect_table = nullptr;
        CHECK(r.ok);
        ++total_ok;
        verify_root_body<ScratchInspectG, ScratchInspectG::top_i_tag>(t);
        check_clean_table(t);
    }
    CHECK(total_ok == 3);
    CHECK(g_invariant_checks >= 10);
}

TEST_CASE("recognition core: MemoBuckets::unlink_below unlinks chains safely with protections")
{
    // Find four distinct RuleIds mapping to the same bucket in a 64-bucket array.
    constexpr std::size_t buckets = 64;
    std::vector<RuleId> colliding;
    const peg::SkipMode sm = peg::SkipMode::no_skip;
    const std::uint32_t pos = 5;
    for (std::size_t candidate = 1; candidate < 100000 && colliding.size() < 4; ++candidate) {
        const RuleId rid{candidate};
        if (peg::MemoBuckets::bucket_index_for(rid, pos, sm, buckets) == 0) {
            colliding.push_back(rid);
        }
    }
    REQUIRE(colliding.size() == 4u);

    peg::MemoBuckets mb{buckets};
    peg::EntryStorage entries;
    for (std::size_t i = 0; i < 4; ++i) {
        peg::RecognitionEntry e;
        e.rule = colliding[i];
        e.source_begin = pos;
        e.source_end = pos + 1;
        e.flags = peg::with_status(peg::EntryFlags::none, MatchStatus::match);
        entries.push_back(e);
        mb.link(peg::EntryRef{i}, entries);
    }
    REQUIRE(mb.bucket_count() == buckets); // no rehash during these four links
    CHECK(mb.size() == 4u);

    // Add 2 more below-floor entries at pos 2 (one evaluating, one lr_seed) in other buckets.
    peg::RecognitionEntry eval_e;
    eval_e.rule = RuleId{900001};
    eval_e.source_begin = 2;
    eval_e.flags = peg::with_status(peg::EntryFlags::none, MatchStatus::evaluating);
    peg::RecognitionEntry lr_e;
    lr_e.rule = RuleId{900002};
    lr_e.source_begin = 2;
    lr_e.flags =
        peg::with_status(peg::EntryFlags::none, MatchStatus::match) | peg::EntryFlags::lr_seed;

    entries.push_back(eval_e);
    entries.push_back(lr_e);
    mb.link(peg::EntryRef{4}, entries);
    mb.link(peg::EntryRef{5}, entries);
    CHECK(mb.size() == 6u);
    CHECK(mb.invariants_hold(entries));

    // Chain of 0..3 (head is 3, middle 1/2, tail 0): keep 1 via protected_sorted,
    // keep 4 via evaluating status and 5 via lr_seed flag; drop 0, 2, 3 at once.
    std::vector<peg::EntryRef> prot{peg::EntryRef{1}, peg::EntryRef{4}};
    std::sort(prot.begin(), prot.end());
    const std::size_t removed = mb.unlink_below(6, entries, prot);
    CHECK(removed == 3u);
    CHECK(mb.size() == 3u);
    CHECK(mb.invariants_hold(entries));
    CHECK(entries[1].memo_next.is_nil()); // sole remaining node in its collision chain

    for (std::size_t i = 0; i < entries.size(); ++i) {
        const bool linked = peg::has_flag(entries[i].flags, peg::EntryFlags::memo_linked);
        CHECK(linked == (!entries[i].memo_next.is_nil() || i == 1 || i == 4 || i == 5));
        if (i == 1 || i == 4 || i == 5) {
            CHECK(linked);
            CHECK(peg::has_flag(entries[i].flags, peg::EntryFlags::memo_pinned));
        } else {
            CHECK_FALSE(linked);
            CHECK(entries[i].memo_next.is_nil());
            CHECK_FALSE(peg::has_flag(entries[i].flags, peg::EntryFlags::memo_pinned));
        }
    }
    CHECK(mb.find(colliding[1], 5, sm, entries) == peg::EntryRef{1});
    CHECK(mb.find(colliding[0], 5, sm, entries).is_nil());
    CHECK(mb.find(colliding[2], 5, sm, entries).is_nil());
    CHECK(mb.find(colliding[3], 5, sm, entries).is_nil());
}

struct SweepG : peg::recognition_grammar<SweepG>
{
    RULE(sub) { return tok(digit); };
    RULE(outer) { return sub >> sub >> sub; };
    PEG_START(outer);
};

inline peg::RecognitionTable* g_sweep_table = nullptr;
inline std::size_t g_mid_removed = 0;

struct MidSweepG : peg::recognition_grammar<MidSweepG>
{
    RULE(sub) { return tok(digit); };
    RULE(ms_leaf)
    {
        return matcher([](Ctx&, peg::Span sp) -> std::optional<peg::Span> {
            if (g_sweep_table != nullptr) {
                g_mid_removed = g_sweep_table->sweep_memo_below_floor();
            }
            return peg::Span{sp.start, sp.start}; // zero-width match
        });
    };
    RULE(top_ms) { return sub >> sub >> ms_leaf >> sub; };
    PEG_START(top_ms);
};

struct AmortG : peg::recognition_grammar<AmortG>
{
    RULE(bad) { return ch('z'); };
    RULE(it) { return ch('a'); };
    RULE(top_amort) { return *(!bad >> it); };
    PEG_START(top_amort);
};

TEST_CASE("recognition core: explicit sweep_memo_below_floor keeps root/scratch and all bodies")
{
    {
        std::string s = "123";
        Ctx c{s};
        RecognitionTable t;
        REQUIRE(run_rec<SweepG, SweepG::outer_tag, true>(c, t).ok);
        CHECK(t.memo_buckets().size() == 4u); // outer + 3 sub entries
        const std::size_t entries_before = t.entry_count();
        const std::size_t body_before = t.body_storage_size();
        CHECK(body_before == 6u); // outer: 3 child items; each sub: 1 leaf = 6

        const std::size_t removed = t.sweep_memo_below_floor();
        CHECK(removed == 3u); // three sub links dropped, root link pinned by m_root
        CHECK(t.memo_buckets().size() == 1u);
        CHECK(t.entry_count() == entries_before);
        CHECK(t.body_storage_size() == body_before);
        CHECK(t.find_memo(grammar_rule_id<SweepG, SweepG::sub_tag>(), peg::SkipMode::skip, 0)
                  .is_nil());
        CHECK(t.find_memo(grammar_rule_id<SweepG, SweepG::sub_tag>(), peg::SkipMode::skip, 1)
                  .is_nil());
        CHECK(t.find_memo(grammar_rule_id<SweepG, SweepG::sub_tag>(), peg::SkipMode::skip, 2)
                  .is_nil());
        CHECK_FALSE(
            t.find_memo(grammar_rule_id<SweepG, SweepG::outer_tag>(), peg::SkipMode::skip, 0)
                .is_nil());

        // Sub entries and bodies remain reachable and intact via root body child refs.
        for (std::size_t i = 0; i < 3; ++i) {
            const peg::BodyItem& it = t.root().body()[i];
            REQUIRE(it.kind() == BodyItemKind::child);
            const peg::EntryView sv = t.view(it.child_ref());
            REQUIRE(sv.status() == MatchStatus::match);
            CHECK(sv.span().start == i);
            CHECK(sv.span().end == i + 1u);
            CHECK(sv.body_count() == 1u);
            CHECK(sv.body()[0].source_span().start == i);
        }
        verify_root_body<SweepG, SweepG::outer_tag>(t);
        check_clean_table(t);
    }
    {
        // Mid-parse sweep triggered from matcher: earlier child items are in active
        // scratch so nothing below floor is unlinked from under the parent body.
        std::string s = "1234";
        Ctx c{s};
        RecognitionTable t;
        g_sweep_table = &t;
        g_mid_removed = 0;
        const RunResult r = run_rec<MidSweepG, MidSweepG::top_ms_tag, true>(c, t);
        g_sweep_table = nullptr;
        REQUIRE(r.ok);
        CHECK(g_mid_removed == 0u); // active scratch child refs protected earlier subs
        verify_root_body<MidSweepG, MidSweepG::top_ms_tag>(t);
        check_clean_table(t);
        // After root match no scopes remain: floor == end, sweep can drop subs now.
        const std::size_t post_removed = t.sweep_memo_below_floor();
        CHECK(post_removed >= 3u);
        CHECK(t.invariants_hold());
        verify_root_body<MidSweepG, MidSweepG::top_ms_tag>(t);
        check_clean_table(t);
    }
}

TEST_CASE("recognition core: amortized floor sweeps evict dead links while bodies survive")
{
    std::string s(300, 'a');
    Ctx c{s};
    RecognitionTable t;
    const RunResult r = run_rec<AmortG, AmortG::top_amort_tag, true>(c, t);
    REQUIRE(r.ok);
    CHECK(r.pos == 300u);
    check_clean_table(t);

    // 'bad' failed lookups at positions behind rep floor were unlinked amortized
    // without any manual sweep call.
    const RuleId bad_id = grammar_rule_id<AmortG, AmortG::bad_tag>();
    std::size_t bad_linked = 0;
    std::size_t bad_total = 0;
    for (const auto& e : t.entries()) {
        if (e.rule == bad_id) {
            ++bad_total;
            if (peg::has_flag(e.flags, peg::EntryFlags::memo_linked)) {
                ++bad_linked;
            }
        }
    }
    CHECK(bad_total == 301u);      // positions 0..299 in loop plus one exit probe at EOF pos 300
    CHECK(bad_linked < bad_total); // some links evicted by amortized sweep
    CHECK(t.memo_buckets().size() < t.entry_count());
    verify_root_body<AmortG, AmortG::top_amort_tag>(t); // every matched child body intact

    // Re-looking up a swept 'bad' position computes a fresh answer correctly (no memo hit).
    const std::size_t entries_before = t.entry_count();
    RecognitionTable t2;
    Ctx c2{s};
    CHECK_FALSE(run_rec<AmortG, AmortG::bad_tag, false>(c2, t2).ok);
    CHECK(c2.mark() == 0u);
    CHECK(t.entry_count() == entries_before);
}

struct MoveG : peg::recognition_grammar<MoveG>
{
    RULE(sub) { return tok(digit); };
    RULE(outer) { return sub >> sub; };
    PEG_START(outer);
};

TEST_CASE("recognition core: move-only Context user data and moved RecognitionTable reuse")
{
    {
        std::string s = "7";
        peg::Context<char, std::unique_ptr<int>, peg::diag_none> uc{s, std::make_unique<int>(42)};
        CHECK(LeafGrammar::recognize(LeafGrammar::p_tok, uc));
        CHECK(uc.mark() == 1u);
        CHECK(uc.user() != nullptr);
        CHECK(*uc.user() == 42);
    }

    std::string s = "12";
    Ctx c1{s};
    RecognitionTable t1;
    REQUIRE(run_rec<MoveG, MoveG::sub_tag, true>(c1, t1).ok);
    const peg::EntryRef original_root = t1.root_ref();
    const peg::EntryRef original_sub = t1.root_ref();
    CHECK(t1.memo_buckets().invariants_hold(t1.entries()));

    RecognitionTable t2{std::move(t1)};
    CHECK(t2.root_ref() == original_root);
    CHECK(t2.invariants_hold());
    CHECK(t2.memo_buckets().invariants_hold(t2.entries()));
    CHECK(t2.root().status() == MatchStatus::match);
    CHECK(t2.root().body_count() == 1u);

    RecognitionTable t3;
    t3 = std::move(t2);
    CHECK(t3.invariants_hold());

    // Continue recognition of outer on t3: sub at pos 0 hits moved table's memo.
    Ctx c2{s};
    const RunResult r = run_rec<MoveG, MoveG::outer_tag, true>(c2, t3);
    REQUIRE(r.ok);
    CHECK(r.pos == 2u);
    CHECK(count_rule_entries<MoveG, MoveG::sub_tag>(t3) == 2u); // pos 0 reused, pos 1 new
    CHECK(find_entry_ref(t3, grammar_rule_id<MoveG, MoveG::sub_tag>(), 0) == original_sub);
    verify_root_body<MoveG, MoveG::outer_tag>(t3);
    check_clean_table(t3);
}

// ===========================================================================
// Separated lists and multi-level operator chains (recognition + chain tables)
// ===========================================================================

struct ListG : peg::recognition_grammar<ListG>
{
    RULE(val) { return tok(digit); };
    RULE(ls) { return val >> *(ch(',') >> val); };
    RULE(ls_full) { return (val >> *(ch(',') >> val)) >> eof; };
    RULE(lp) { return val >> +(ch(',') >> val); };
    RULE(rep_one_direct) { return *val; };
    RULE(rep_zero_direct) { return *ch('a'); };
    RULE(ws_list) { return val >> *(lexeme(ch(',')) >> val) >> *space >> eof; };
    RULE(lex_list) { return lexeme(val) >> *(lexeme(ch(',')) >> lexeme(val)); };
    PEG_START(ls);
};

#define LIST_ORACLE_RULE(name, expr)                                                               \
    RULE(name)                                                                                     \
    {                                                                                              \
        return (expr);                                                                             \
    };                                                                                             \
    ACT(name) = [](auto&&...) {                                                                    \
    };

struct ListLegacy : peg::grammar<ListLegacy, void>
{
    RULE(val) { return tok(digit); };
    ACT(val) = [](auto&&...) {
    };
    RULE(ls) { return val >> *(ch(',') >> val); };
    ACT(ls) = [](auto&&...) {
    };
    RULE(ls_full) { return (val >> *(ch(',') >> val)) >> eof; };
    ACT(ls_full) = [](auto&&...) {
    };
    RULE(lp) { return val >> +(ch(',') >> val); };
    ACT(lp) = [](auto&&...) {
    };
    RULE(rep_one_direct) { return *val; };
    ACT(rep_one_direct) = [](auto&&...) {
    };
    RULE(rep_zero_direct) { return *ch('a'); };
    ACT(rep_zero_direct) = [](auto&&...) {
    };
    RULE(ws_list) { return val >> *(lexeme(ch(',')) >> val) >> *space >> eof; };
    ACT(ws_list) = [](auto&&...) {
    };
    RULE(lex_list) { return lexeme(val) >> *(lexeme(ch(',')) >> lexeme(val)); };
    ACT(lex_list) = [](auto&&...) {
    };
    PEG_START(ls);
};

template<class Tag>
void diff_list_rule(peg::rule_ref<Tag> legacy_rule, const std::string& s, std::size_t start)
{
    Ctx lc{s};
    lc.reset(start);
    const bool lok = ListLegacy::parse(legacy_rule, lc);
    const std::size_t lpos = lc.mark();

    Ctx bc{s};
    bc.reset(start);
    RecognitionTable bt;
    const RunResult br = run_rec<ListG, Tag, true>(bc, bt);

    Ctx dc{s};
    dc.reset(start);
    RecognitionTable dt;
    const RunResult dr = run_rec<ListG, Tag, false>(dc, dt);

    CAPTURE(s);
    CHECK(br.ok == lok);
    CHECK(br.pos == lpos);
    CHECK(dr.ok == br.ok);
    CHECK(dr.pos == br.pos);
    CHECK(br.pos == br.table_pos);
    check_clean_table(bt);
    check_clean_table(dt);
    if (br.ok) {
        verify_root_body<ListG, Tag>(bt);
    }
}

TEST_CASE(
    "recognition core: separated lists, one/zero/variable repetition bodies and trailing comma")
{
    const std::vector<std::string> inputs = {"",
                                             "1",
                                             "1,",
                                             "1,2",
                                             "1,2,",
                                             "1,2,3",
                                             ",1",
                                             "1,,2",
                                             "1,2x",
                                             "12",
                                             " 1, 2 ",
                                             " 1 , 2  ",
                                             "7,8,",
                                             "x",
                                             "   ",
                                             "1,2,3,4,"};
    for (const auto& s : inputs) {
        for (std::size_t start = 0; start <= (s.empty() ? 0u : std::min<std::size_t>(s.size(), 2u));
             ++start) {
            diff_list_rule(ListLegacy::ls, s, start);
            diff_list_rule(ListLegacy::ls_full, s, start);
            diff_list_rule(ListLegacy::lp, s, start);
            diff_list_rule(ListLegacy::rep_one_direct, s, start);
            diff_list_rule(ListLegacy::rep_zero_direct, s, start);
            diff_list_rule(ListLegacy::ws_list, s, start);
            diff_list_rule(ListLegacy::lex_list, s, start);
        }
    }

    // Exact repetition BodyItem contract per BodyItemShape of child.
    {
        std::string s = "123"; // val matches single digit -> 3 direct child items in range
        Ctx c{s};
        RecognitionTable t;
        REQUIRE(run_rec<ListG, ListG::rep_one_direct_tag, true>(c, t).ok);
        const peg::BodyItem& rep = t.root().body()[0];
        CHECK(rep.count() == 3u);
        CHECK(rep.range_end() - rep.range_begin() == 3u);
        for (std::uint32_t i = rep.range_begin(); i < rep.range_end(); ++i) {
            CHECK(t.root().body()[i].kind() == BodyItemKind::child);
        }
        verify_root_body<ListG, ListG::rep_one_direct_tag>(t);
    }
    {
        std::string s = "aaa";
        Ctx c{s};
        RecognitionTable t;
        REQUIRE(run_rec<ListG, ListG::rep_zero_direct_tag, true>(c, t).ok);
        const peg::BodyItem& rep = t.root().body()[0];
        CHECK(rep.count() == 3u);
        CHECK(rep.range_begin() == rep.range_end());
    }
    {
        std::string s = "1,2,";
        Ctx c{s};
        RecognitionTable t;
        REQUIRE(run_rec<ListG, ListG::ls_tag, true>(c, t).ok);
        CHECK(c.mark() == 3u); // dangling trailing comma rewound by star
        // Root ls body: child(val), rep hdr (count 1), group hdr, child(val) = 4 items.
        REQUIRE(t.root().body_count() == 4u);
        CHECK(t.root().body()[0].kind() == BodyItemKind::child);
        CHECK(t.root().body()[1].kind() == BodyItemKind::repetition);
        CHECK(t.root().body()[1].count() == 1u);
        CHECK(t.root().body()[2].kind() == BodyItemKind::group);
        CHECK(t.root().body()[2].range_begin() == 3u);
        CHECK(t.root().body()[2].range_end() == 4u);
        CHECK(t.root().body()[3].kind() == BodyItemKind::child);
        verify_root_body<ListG, ListG::ls_tag>(t);
    }
}

// Multi-level precedence ladder over tokens. OP(id) expands either to void tok_is
// or value tok(tok_is), giving two different group inner BodyItem layouts.
struct CTok
{
    int id = 0;
};

enum : int
{
    ct_num = 1,
    ct_plus = 3,
    ct_minus = 15,
    ct_mul = 5,
    ct_cat = 7,
    ct_le = 8,
    ct_and = 9,
    ct_or = 10,
    ct_lparen = 11,
    ct_rparen = 12,
    ct_semi = 13
};

#define VOP(id) peg::tok(peg::tok_is<CTok, int>{(id)})
#define WOP(id)                                                                                    \
    peg::tok_is<CTok, int>                                                                         \
    {                                                                                              \
        (id)                                                                                       \
    }

#define LADDER_BODIES(M, OP)                                                                       \
    M(num, peg::tok(peg::tok_is<CTok, int>{ct_num}))                                               \
    M(exp, or_e)                                                                                   \
    M(or_e, and_e >> *((OP(10)) >> and_e))                                                         \
    M(and_e, rel_e >> *((OP(9)) >> rel_e))                                                         \
    M(rel_e, cat_e >> *((OP(8)) >> cat_e))                                                         \
    M(cat_e, add_e >> -((OP(7)) >> cat_e))                                                         \
    M(add_e, mul_e >> *(((OP(3)) | (OP(15))) >> mul_e))                                            \
    M(mul_e, base >> *((OP(5)) >> base))                                                           \
    M(base,                                                                                        \
      num | (peg::tok(peg::tok_is<CTok, int>{ct_lparen}) >> exp >>                                 \
             peg::tok(peg::tok_is<CTok, int>{ct_rparen})))

#define CHAIN_REC_RULE(name, ...)                                                                  \
    RULE(name)                                                                                     \
    {                                                                                              \
        return (__VA_ARGS__);                                                                      \
    };
#define CHAIN_LEGC_RULE(name, ...)                                                                 \
    RULE(name)                                                                                     \
    {                                                                                              \
        return (__VA_ARGS__);                                                                      \
    };                                                                                             \
    ACT(name) = [](auto&&...) {                                                                    \
    };

struct ChainVoidOps : peg::recognition_grammar<ChainVoidOps>
{
    LADDER_BODIES(CHAIN_REC_RULE, WOP)
    PEG_START(exp);
};

struct ChainValOps : peg::recognition_grammar<ChainValOps>
{
    LADDER_BODIES(CHAIN_REC_RULE, VOP)
    PEG_START(exp);
};

struct ChainLegacyOracle : peg::grammar<ChainLegacyOracle, void>
{
    RULE(num) { return peg::tok_is<CTok, int>{ct_num}; };
    RULE(exp) { return or_e; };
    RULE(or_e) { return and_e >> *(peg::tok_is<CTok, int>{ct_or} >> and_e); };
    RULE(and_e) { return rel_e >> *(peg::tok_is<CTok, int>{ct_and} >> rel_e); };
    RULE(rel_e) { return cat_e >> *(peg::tok_is<CTok, int>{ct_le} >> cat_e); };
    RULE(cat_e) { return add_e >> -(peg::tok_is<CTok, int>{ct_cat} >> cat_e); };
    RULE(add_e)
    {
        return mul_e >>
               *((peg::tok_is<CTok, int>{ct_plus} | peg::tok_is<CTok, int>{ct_minus}) >> mul_e);
    };
    RULE(mul_e) { return base >> *(peg::tok_is<CTok, int>{ct_mul} >> base); };
    RULE(base)
    {
        return num |
               (peg::tok_is<CTok, int>{ct_lparen} >> exp >> peg::tok_is<CTok, int>{ct_rparen});
    };
    PEG_START(exp);
};

using TokenListCtx = peg::Context<CTok, void, peg::diag_none>;

template<class G, class Tag>
bool run_chain_into(const std::vector<CTok>& toks,
                    std::size_t start,
                    RecognitionTable& t,
                    bool build,
                    std::size_t& pos_out,
                    bool& ok_out)
{
    TokenListCtx ctx{toks};
    ctx.reset(start);
    const bool ok = build ? recognize_into_table<G, Tag, TokenListCtx, true>(ctx, t)
                          : recognize_into_table<G, Tag, TokenListCtx, false>(ctx, t);
    ok_out = ok;
    pos_out = ctx.mark();
    return pos_out == t.position();
}

template<bool UseValueOps>
void check_chain_seq(const std::vector<CTok>& toks, std::size_t start)
{
    using RG = std::conditional_t<UseValueOps, ChainValOps, ChainVoidOps>;
    for (int build = 0; build < 2; ++build) {
        TokenListCtx lctx{toks};
        lctx.reset(start);
        const bool lok = ChainLegacyOracle::parse(ChainLegacyOracle::exp, lctx);
        const std::size_t lpos = lctx.mark();

        RecognitionTable t;
        std::size_t pos = 0;
        bool ok = false;
        CHECK(run_chain_into<RG, typename RG::exp_tag>(toks, start, t, build == 0, pos, ok));
        CAPTURE(start);
        CHECK(ok == lok);
        CHECK(pos == lpos);
        check_clean_table(t);
        if (ok && build == 0) {
            BodyStats st;
            consume_rule_entry<RG, typename RG::exp_tag>(t.root(), st, 0);
        }
        if (!ok) {
            CHECK(t.root_ref().is_nil());
        }
    }
}

TEST_CASE(
    "recognition core: six-level chain ladder recognition matches legacy and BodyItem contract")
{
    // Curated token sequences.
    const std::vector<std::vector<CTok>> curated = {
        {{ct_num}},
        {{ct_num}, {ct_plus}, {ct_num}},
        {{ct_num}, {ct_plus}, {ct_num}, {ct_mul}, {ct_num}},
        {{ct_num}, {ct_plus}},
        {{ct_num}, {ct_plus}, {ct_num}, {ct_plus}},
        {{ct_num}, {ct_cat}, {ct_num}, {ct_cat}, {ct_num}},
        {{ct_lparen}, {ct_num}, {ct_plus}, {ct_num}, {ct_rparen}},
        {{ct_lparen}, {ct_num}, {ct_rparen}, {ct_mul}, {ct_lparen}, {ct_num}, {ct_rparen}},
        {{ct_num}, {ct_or}, {ct_num}, {ct_and}, {ct_num}, {ct_le}, {ct_num}},
        {{ct_num}, {ct_mul}},
        {{ct_lparen}, {ct_num}},
        {{ct_num}, {ct_semi}, {ct_num}},
        {}};

    for (const auto& toks : curated) {
        for (std::size_t start = 0; start <= toks.size(); ++start) {
            check_chain_seq<false>(toks, start);
            check_chain_seq<true>(toks, start);
        }
    }

    std::mt19937 rng_gen{987654};
    const int alphabet[] = {ct_num,
                            ct_plus,
                            ct_minus,
                            ct_mul,
                            ct_cat,
                            ct_le,
                            ct_and,
                            ct_or,
                            ct_lparen,
                            ct_rparen,
                            ct_semi};
    for (int n = 0; n < 1800; ++n) {
        const std::size_t len = rng_gen() % 22u;
        std::vector<CTok> toks;
        toks.reserve(len);
        for (std::size_t i = 0; i < len; ++i) {
            toks.push_back(CTok{alphabet[rng_gen() % (sizeof(alphabet) / sizeof(alphabet[0]))]});
        }
        check_chain_seq<false>(toks, 0);
        check_chain_seq<true>(toks, 0);
    }

    // Exact group layouts for op void (1 item per group) vs op value tok (2 items).
    const std::vector<CTok> chain3 = {{ct_num}, {ct_mul}, {ct_num}, {ct_mul}, {ct_num}};
    {
        std::size_t pos = 0;
        bool ok = false;
        RecognitionTable t;
        CHECK(run_chain_into<ChainVoidOps, ChainVoidOps::mul_e_tag>(chain3, 0, t, true, pos, ok));
        REQUIRE(ok);
        CHECK(pos == 5u);
        BodyStats st;
        consume_rule_entry<ChainVoidOps, ChainVoidOps::mul_e_tag>(t.root(), st, 0);
        // mul_e body: child(base), repetition hdr, group0 hdr, child, group1 hdr, child = 6 items.
        REQUIRE(t.root().body_count() == 6u);
        const peg::BodyItem& rep = t.root().body()[1];
        CHECK(rep.count() == 2u);
        const peg::BodyItem& g0 = t.root().body()[2];
        CHECK(g0.kind() == BodyItemKind::group);
        CHECK(g0.range_end() - g0.range_begin() == 1u);
        CHECK(t.root().body()[g0.range_begin()].kind() == BodyItemKind::child);
    }
    {
        std::size_t pos = 0;
        bool ok = false;
        RecognitionTable t;
        CHECK(run_chain_into<ChainValOps, ChainValOps::mul_e_tag>(chain3, 0, t, true, pos, ok));
        REQUIRE(ok);
        CHECK(pos == 5u);
        BodyStats st;
        consume_rule_entry<ChainValOps, ChainValOps::mul_e_tag>(t.root(), st, 0);
        // mul_e body: child(base), rep hdr, g0 hdr, leaf(op), child(base), g1 hdr, leaf, child = 8
        // items.
        REQUIRE(t.root().body_count() == 8u);
        const peg::BodyItem& g0 = t.root().body()[2];
        CHECK(g0.kind() == BodyItemKind::group);
        CHECK(g0.range_begin() == 3u);
        CHECK(g0.range_end() == 5u);
        CHECK(t.root().body()[3].kind() == BodyItemKind::leaf);
        CHECK(t.root().body()[4].kind() == BodyItemKind::child);
        const std::size_t g1_idx = g0.range_end();
        CHECK(g1_idx == 5u);
        CHECK(t.root().body()[g1_idx].kind() == BodyItemKind::group);
    }

    // Static chain tables on this ladder (value-op chain matches chain static plan).
    static_assert(rec_chain_v<ChainValOps, ChainValOps::add_e_tag>);
    static_assert(RecChain<ChainValOps, ChainValOps::add_e_tag>::count == 2u);
    static_assert(
        std::is_same_v<RecChain<ChainValOps, ChainValOps::add_e_tag>::Base, ChainValOps::base_tag>);
    static_assert(!rec_chain_v<ChainVoidOps, ChainVoidOps::add_e_tag>);
}

TEST_CASE("recognition core: 300-term long chain recognition and BodyItem groups")
{
    std::vector<CTok> toks;
    for (int i = 0; i < 300; ++i) {
        if (i != 0) {
            toks.push_back(CTok{ct_plus});
        }
        toks.push_back(CTok{ct_num});
    }
    REQUIRE(toks.size() == 599u);

    for (int value_ops = 0; value_ops < 2; ++value_ops) {
        RecognitionTable t;
        std::size_t pos = 0;
        bool ok = false;
        if (value_ops == 0) {
            CHECK(run_chain_into<ChainVoidOps, ChainVoidOps::add_e_tag>(toks, 0, t, true, pos, ok));
            REQUIRE(ok);
            CHECK(pos == 599u);
            CHECK(t.root().body_count() == 899u); // 2 hdrs + 299 * (group + choice + child)
            CHECK(t.root().body()[1].kind() == BodyItemKind::repetition);
            CHECK(t.root().body()[1].count() == 299u);
            CHECK(t.root().body()[2].kind() == BodyItemKind::group);
            CHECK(t.root().body()[2].range_begin() == 3u);
            CHECK(t.root().body()[2].range_end() == 5u);
            CHECK(t.root().body()[3].kind() == BodyItemKind::choice);
            CHECK(t.root().body()[4].kind() == BodyItemKind::child);
            BodyStats st;
            consume_rule_entry<ChainVoidOps, ChainVoidOps::add_e_tag>(t.root(), st, 0);
            CHECK(st.group_items == 299u);
        } else {
            CHECK(run_chain_into<ChainValOps, ChainValOps::add_e_tag>(toks, 0, t, true, pos, ok));
            REQUIRE(ok);
            CHECK(pos == 599u);
            CHECK(t.root().body_count() == 1198u); // 2 hdrs + 299 * (group + choice + leaf + child)
            CHECK(t.root().body()[1].count() == 299u);
            CHECK(t.root().body()[2].kind() == BodyItemKind::group);
            CHECK(t.root().body()[2].range_begin() == 3u);
            CHECK(t.root().body()[2].range_end() == 6u);
            CHECK(t.root().body()[3].kind() == BodyItemKind::choice);
            CHECK(t.root().body()[4].kind() == BodyItemKind::leaf);
            CHECK(t.root().body()[5].kind() == BodyItemKind::child);
            BodyStats st;
            consume_rule_entry<ChainValOps, ChainValOps::add_e_tag>(t.root(), st, 0);
            CHECK(st.group_items == 299u);
            CHECK(st.leaf_items >= 299u);
        }
        CHECK(t.invariants_hold());
        check_clean_table(t);
    }
}

struct AltEquivG : peg::recognition_grammar<AltEquivG>
{
    RULE(rp) { return ch('p') >> -ch('q'); };
    RULE(r1) { return ch('1'); };
    RULE(r2) { return ch('2'); };
    RULE(fa) { return (rp >> ch('1')) | (rp >> ch('2')) | (rp >> ch('3')) | (ch('z') >> rp); };
    RULE(ch4) { return (ch('a') >> r1) | (ch('b') >> r2) | (ch('a') >> r2) | (lit("xy") >> rp); };
    RULE(lr_pfx_not) { return ch('q') | ch('w'); };
    RULE(cut_alt) { return commit(ch('x') >> cut >> ch('y')) | (rp >> ch('3')) | ch('x'); };
    PEG_START(fa);
};

// Runs Tag's alt body in its own rule frame with forced generic or planned dispatch.
template<class Tag, bool Build>
MatchStatus run_alt_body_direct(Ctx& input, RecognitionTable& table, bool force_generic)
{
    const std::size_t pos = input.mark();
    peg::RuleLookup lk =
        table.lookup_or_open(grammar_rule_id<AltEquivG, Tag>(), peg::SkipMode::skip, pos);
    REQUIRE(lk.owns_evaluation());
    peg::RecognizerContext<Ctx> rctx{&input, &table};
    const auto& body = rec_rule_body<AltEquivG, Tag>();
    static_assert(AltExpr<rec_rule_body_t<AltEquivG, Tag>>);
    const MatchStatus st = recognize_alt_expr<AltEquivG, true, Build>(rctx, body, force_generic);
    if (st == MatchStatus::match) {
        table.succeed(lk.entry, input.mark());
    } else {
        table.rewind(table.mark(pos));
        table.fail(lk.entry, st);
    }
    return st;
}

template<class Tag>
void check_alt_equiv_one(const std::string& s)
{
    CAPTURE(s);
    for (int build = 0; build < 2; ++build) {
        Ctx c1{s};
        Ctx c2{s};
        RecognitionTable t1;
        RecognitionTable t2;
        MatchStatus st1 = MatchStatus::fail;
        MatchStatus st2 = MatchStatus::fail;
        if (build == 0) {
            st1 = run_alt_body_direct<Tag, true>(c1, t1, false);
            st2 = run_alt_body_direct<Tag, true>(c2, t2, true);
        } else {
            st1 = run_alt_body_direct<Tag, false>(c1, t1, false);
            st2 = run_alt_body_direct<Tag, false>(c2, t2, true);
        }
        CHECK(st1 == st2);
        CHECK(c1.mark() == c2.mark());
        CHECK(t1.position() == t2.position());
        CHECK(t1.root_ref().is_nil() == t2.root_ref().is_nil());
        check_clean_table(t1);
        check_clean_table(t2);
        if (st1 == MatchStatus::match) {
            CHECK(t1.root().rule() == t2.root().rule());
            CHECK(t1.root().span().start == t2.root().span().start);
            CHECK(t1.root().span().end == t2.root().span().end);
            const peg::EntryRange b1 = t1.root().body();
            const peg::EntryRange b2 = t2.root().body();
            REQUIRE(b1.size() == b2.size());
            bool items_equal = true;
            for (std::size_t i = 0; i < b1.size(); ++i) {
                const peg::BodyItem& x = b1[i];
                const peg::BodyItem& y = b2[i];
                if (x.kind() != y.kind()) {
                    items_equal = false;
                } else if (x.kind() == BodyItemKind::child) {
                    const peg::EntryView vx = t1.view(x.child_ref());
                    const peg::EntryView vy = t2.view(y.child_ref());
                    if (!vx.valid() || !vy.valid() || vx.rule() != vy.rule() ||
                        vx.span().start != vy.span().start || vx.span().end != vy.span().end ||
                        vx.status() != vy.status()) {
                        items_equal = false;
                    }
                } else if (x.kind() == BodyItemKind::leaf) {
                    if (x.source_span().start != y.source_span().start ||
                        x.source_span().end != y.source_span().end) {
                        items_equal = false;
                    }
                } else if (x.first() != y.first() || x.second() != y.second() ||
                           x.third() != y.third()) {
                    items_equal = false;
                }
            }
            CHECK(items_equal);
            if (build == 0) {
                BodyStats stats;
                consume_rule_entry<AltEquivG, Tag>(t1.root(), stats, 0);
                consume_rule_entry<AltEquivG, Tag>(t2.root(), stats, 0);
            } else {
                CHECK(b1.empty());
            }
        }
    }
}

TEST_CASE(
    "recognition core: choice plan, FIRST skip and shared-prefix factoring equal generic order")
{
    static_assert(RecPrefixPlan<AltEquivG, rec_rule_body_t<AltEquivG, AltEquivG::fa_tag>>::enabled);
    static_assert(RecPrefixPlan<AltEquivG, rec_rule_body_t<AltEquivG, AltEquivG::fa_tag>>::count ==
                  3u);

    const std::vector<std::string> seeds = {
        "",   "p",  "pq", "pq1", "p12", "p1", "p2",  "p3", "p4", "z",  "zpq1", "z",  "a1",
        "a2", "b2", "xy", "xy1", "xy2", "x",  "xyq", "x3", "x4", "py", "pqy",  "xp1"};
    for (const auto& s : seeds) {
        check_alt_equiv_one<AltEquivG::fa_tag>(s);
        check_alt_equiv_one<AltEquivG::ch4_tag>(s);
        check_alt_equiv_one<AltEquivG::cut_alt_tag>(s);
    }
    std::mt19937 rng_gen{424242};
    const std::string alphabet = "pq123zabxy";
    for (int i = 0; i < 1500; ++i) {
        const std::size_t len = rng_gen() % 12u;
        std::string s;
        for (std::size_t k = 0; k < len; ++k) {
            s.push_back(alphabet[rng_gen() % alphabet.size()]);
        }
        check_alt_equiv_one<AltEquivG::fa_tag>(s);
        check_alt_equiv_one<AltEquivG::ch4_tag>(s);
        check_alt_equiv_one<AltEquivG::cut_alt_tag>(s);
    }
}

// ===========================================================================
// Exception safety, public G::recognize and capability boundaries
// ===========================================================================

inline bool g_throw_flag = true;

struct ThrowG : peg::recognition_grammar<ThrowG>
{
    RULE(boom)
    {
        return matcher([](Ctx& c, peg::Span sp) -> std::optional<peg::Span> {
            if (sp.start < c.input_size()) {
                if (g_throw_flag && c.at(sp.start) == '!') {
                    throw std::runtime_error{"boom-expected"};
                }
                return peg::Span{sp.start, sp.start + 1};
            }
            return std::nullopt;
        });
    };
    RULE(r4) { return boom >> ch('z'); };
    RULE(r3) { return ch('a') >> (r4 | ch('b')); };
    RULE(r2) { return ch('a') >> r3 >> -ch('q'); };
    RULE(r1) { return ch('a') >> r2; };
    RULE(r0) { return ch('a') >> r1; };
    PEG_START(r0);
};

TEST_CASE(
    "recognition core: exception unwinds frames, memo links and positions cleanly; table reusable")
{
    std::string s = "xxaaaa!z";
    Ctx ctx{s};
    ctx.reset(2u);
    RecognitionTable table;

    bool threw = false;
    try {
        (void)recognize_into_table<ThrowG, ThrowG::r0_tag, Ctx, true>(ctx, table);
    } catch (const std::runtime_error& e) {
        threw = true;
        CHECK(std::string{e.what()} == "boom-expected");
    }
    CHECK(threw);
    check_clean_table(table);
    CHECK(ctx.mark() == 2u);
    CHECK(table.position() == 2u);
    CHECK(table.root_ref().is_nil());
    for (const auto& e : table.entries()) {
        CHECK(peg::status_of(e.flags) != MatchStatus::evaluating);
    }

    // Reuse the exact same table and Context: throw flag disabled, recognition succeeds.
    g_throw_flag = false;
    const RunResult r = run_rec<ThrowG, ThrowG::r0_tag, true>(ctx, table);
    REQUIRE(r.ok);
    CHECK(r.pos == s.size());
    CHECK(table.root_ref().is_nil() == false);
    verify_root_body<ThrowG, ThrowG::r0_tag>(table);
    check_clean_table(table);
    g_throw_flag = true;

    // Invalid matcher span inside nested rules also unwinds cleanly.
    for (int which = 0; which < 2; ++which) {
        std::string in = "abcde";
        Ctx c{in};
        RecognitionTable t;
        if (which == 0) {
            CHECK_THROWS_AS(
                (recognize_into_table<LeafGrammar, LeafGrammar::bad_match_end_tag, Ctx, true>)(c,
                                                                                               t),
                std::logic_error);
        } else {
            CHECK_THROWS_AS(
                (recognize_into_table<LeafGrammar, LeafGrammar::bad_match_back_tag, Ctx, true>)(c,
                                                                                                t),
                std::logic_error);
        }
        check_clean_table(t);
        CHECK(c.mark() == 0u);
        CHECK(t.position() == 0u);
        CHECK(t.root_ref().is_nil());
        // Same table can still run normal recognition on fresh input context.
        std::string good = "z5!";
        Ctx gc{good};
        CHECK(run_rec<LeafGrammar, LeafGrammar::parent_void_child_tag, true>(gc, t).ok);
        check_clean_table(t);
    }
}

struct SkipOwner : peg::grammar<SkipOwner, void>
{
    RULE(ws) { return *blank; };
    RULE(s) { return ch('a'); };
    PEG_START(s);
};

TEST_CASE("recognition core: public G::recognize works and R1 capability boundaries reject cleanly")
{
    static_assert(std::is_same_v<decltype(LeafGrammar::recognize(std::declval<Ctx&>())), bool>);
    static_assert(
        std::is_same_v<decltype(LeafGrammar::recognize(LeafGrammar::p_tok, std::declval<Ctx&>())),
                       bool>);
    // R2 entry declarations still have the R0 result types.
    using StartRes = decltype(LeafGrammar::parse(std::declval<Ctx&>()));
    using RuleRes = decltype(LeafGrammar::parse(LeafGrammar::p_tok, std::declval<Ctx&>()));
    static_assert(
        std::is_same_v<StartRes, peg::ParseResult<LeafGrammar, LeafGrammar::parent_two_tag, Ctx>>);
    static_assert(
        std::is_same_v<RuleRes, peg::ParseResult<LeafGrammar, LeafGrammar::p_tok_tag, Ctx>>);
    static_assert(!DiagNoneContext<peg::Context<char>>);
    static_assert(DiagNoneContext<Ctx>);

    // G::recognize(ctx) on _peg_start and explicit rule handle, partial match and fail reset.
    {
        std::string s = "7x";
        Ctx c{s};
        CHECK(LeafGrammar::recognize(LeafGrammar::p_tok, c));
        CHECK(c.mark() == 1u);
        std::string s2 = "xyz";
        Ctx c2{s2};
        CHECK_FALSE(LeafGrammar::recognize(LeafGrammar::p_tok, c2));
        CHECK(c2.mark() == 0u);
    }
    {
        std::string s = "1z5!tail";
        Ctx c{s};
        CHECK(LeafGrammar::recognize(c)); // _peg_start is parent_two
        CHECK(c.mark() == 4u);
    }

    // Installed runtime skipper -> logic_error (both internal entry and public recognize).
    {
        std::string s = "xbc";
        Ctx c{s};
        const auto& ent = peg::detail::rule_entity<SkipOwner, SkipOwner::ws_tag, Ctx, false>();
        c.set_skipper(&ent);
        REQUIRE(c.has_skipper());
        RecognitionTable t;
        CHECK_THROWS_AS((recognize_into_table<LeafGrammar, LeafGrammar::p_ch_tag, Ctx, true>)(c, t),
                        std::logic_error);
        CHECK_THROWS_AS(LeafGrammar::recognize(LeafGrammar::p_ch, c), std::logic_error);
        check_clean_table(t);
        c.set_skipper(nullptr);
        CHECK_FALSE(c.has_skipper());
        CHECK(LeafGrammar::recognize(LeafGrammar::p_ch, c));
        CHECK(c.mark() == 1u);
    }

    // Active consuming fold -> logic_error, and recovers after guard scope exits.
    {
        std::string s = "xbc";
        Ctx c{s};
        {
            peg::detail::ConsumingFold<Ctx> fold{c};
            CHECK(c.consuming_fold_active());
            RecognitionTable t;
            CHECK_THROWS_AS(
                (recognize_into_table<LeafGrammar, LeafGrammar::p_ch_tag, Ctx, true>)(c, t),
                std::logic_error);
            CHECK_THROWS_AS(LeafGrammar::recognize(LeafGrammar::p_ch, c), std::logic_error);
        }
        CHECK_FALSE(c.consuming_fold_active());
        CHECK(LeafGrammar::recognize(LeafGrammar::p_ch, c));
        CHECK(c.mark() == 1u);
    }
}

template<class G, class C>
concept CanRecognizeStart = requires(C& c) { G::recognize(c); };

template<class G, class Tag, class C>
concept CanRecognizeRule = requires(peg::rule_ref<Tag> r, C& c) { G::recognize(r, c); };

static_assert(CanRecognizeStart<LeafGrammar, Ctx>);
static_assert(CanRecognizeRule<LeafGrammar, LeafGrammar::p_tok_tag, Ctx>);
static_assert(!CanRecognizeStart<LeafGrammar, peg::Context<char>>);
static_assert(!CanRecognizeRule<LeafGrammar, LeafGrammar::p_tok_tag, peg::Context<char>>);
static_assert(!CanRecognizeStart<LeafGrammar, peg::Context<char, void, peg::diag_single>>);
static_assert(!CanRecognizeRule<LeafGrammar,
                                LeafGrammar::p_tok_tag,
                                peg::Context<char, void, peg::diag_single>>);

struct ClassifiedPredNoContains
{
    static constexpr bool classified = true;
    bool operator()(char c) const noexcept { return c == 'a'; }
};

struct ClassifiedPredWrongContains
{
    static constexpr bool classified = true;
    static constexpr bool contains(int*) noexcept { return true; }
    bool operator()(char c) const noexcept { return c == 'a'; }
};

struct ClassifiedMatchNoContains
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = false;
    std::optional<Span> operator()(Ctx& c, Span sp) const
    {
        if (sp.start < c.input_size() && c.at(sp.start) == 'a') {
            return Span{sp.start, sp.start + 1u};
        }
        return std::nullopt;
    }
};

struct ClassifiedNotBool
{};

struct ClassifiedMatchNonBoolContains
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = false;
    static constexpr ClassifiedNotBool contains(char) noexcept { return {}; }
    std::optional<Span> operator()(Ctx& c, Span sp) const
    {
        if (sp.start < c.input_size() && (c.at(sp.start) == 'a' || c.at(sp.start) == 'b')) {
            return Span{sp.start, sp.start + 1u};
        }
        return std::nullopt;
    }
};

#define CG_BODIES(M)                                                                               \
    M(m_nc, peg::matcher(ClassifiedMatchNoContains{}))                                             \
    M(m_nb, peg::matcher(ClassifiedMatchNonBoolContains{}))                                        \
    M(pc1, (peg::pred(ClassifiedPredNoContains{}) >> ch('x')) | (ch('a') >> ch('z')))              \
    M(pc2, peg::pred(ClassifiedPredNoContains{}) | ch('b'))                                        \
    M(pc3, (peg::pred(ClassifiedPredWrongContains{}) >> ch('x')) | (ch('a') >> ch('z')))           \
    M(pc4, peg::pred(ClassifiedPredWrongContains{}) | ch('b'))                                     \
    M(mc1, (m_nc >> ch('x')) | (ch('a') >> ch('z')))                                               \
    M(mc2, (m_nb >> ch('x')) | (ch('a') >> ch('z')))                                               \
    M(mix, ((m_nc | peg::pred(ClassifiedPredNoContains{})) >> -ch('q')) | (m_nb | ch('b')))

#define CG_REC_RULE(name, ...)                                                                     \
    RULE(name)                                                                                     \
    {                                                                                              \
        return (__VA_ARGS__);                                                                      \
    };
#define CG_LEG_RULE(name, ...)                                                                     \
    RULE(name)                                                                                     \
    {                                                                                              \
        return (__VA_ARGS__);                                                                      \
    };                                                                                             \
    ACT(name) = [](auto&&...) {                                                                    \
    };

struct ClassGapRec : peg::recognition_grammar<ClassGapRec>
{
    CG_BODIES(CG_REC_RULE)
    PEG_START(mix);
};
struct ClassGapLeg : peg::grammar<ClassGapLeg, void>
{
    CG_BODIES(CG_LEG_RULE)
    PEG_START(mix);
};

#undef CG_LEG_RULE
#undef CG_REC_RULE

template<class Tag>
void check_classified_gap_one(peg::rule_ref<Tag> leg_handle,
                              const std::string& s,
                              std::size_t start)
{
    Ctx lc{s};
    lc.reset(start);
    const bool lok = ClassGapLeg::parse(leg_handle, lc);
    const std::size_t lpos = lc.mark();

    Ctx bc{s};
    bc.reset(start);
    RecognitionTable bt;
    const RunResult br = run_rec<ClassGapRec, Tag, true>(bc, bt);

    Ctx dc{s};
    dc.reset(start);
    RecognitionTable dt;
    const RunResult dr = run_rec<ClassGapRec, Tag, false>(dc, dt);

    Ctx pc{s};
    pc.reset(start);
    const bool pok = ClassGapRec::recognize(peg::rule_ref<Tag>{}, pc);

    CAPTURE(s);
    CAPTURE(start);
    CHECK(br.ok == lok);
    CHECK(br.pos == lpos);
    CHECK(dr.ok == lok);
    CHECK(dr.pos == lpos);
    CHECK(pok == lok);
    CHECK(pc.mark() == lpos);
    CHECK(br.root_status == dr.root_status);
    check_clean_table(bt);
    check_clean_table(dt);
    if (br.ok) {
        verify_root_body<ClassGapRec, Tag>(bt);
    }
}

TEST_CASE("recognition core: classified without usable contains matches legacy via safe fallback")
{
    check_classified_gap_one(ClassGapLeg::pc1, "ax", 0);
    check_classified_gap_one(ClassGapLeg::pc2, "a", 0);
    check_classified_gap_one(ClassGapLeg::mc1, "ax", 0);
    check_classified_gap_one(ClassGapLeg::mc2, "bx", 0);
    check_classified_gap_one(ClassGapLeg::mix, "a", 0);

    const std::vector<std::string> curated = {
        "", "a", "b", "ax", "az", "bx", "bz", "bq", "ba", "ab", "aq", "bb", "x"};
    for (const auto& s : curated) {
        for (std::size_t start = 0; start <= s.size(); ++start) {
            check_classified_gap_one(ClassGapLeg::pc1, s, start);
            check_classified_gap_one(ClassGapLeg::pc2, s, start);
            check_classified_gap_one(ClassGapLeg::pc3, s, start);
            check_classified_gap_one(ClassGapLeg::pc4, s, start);
            check_classified_gap_one(ClassGapLeg::mc1, s, start);
            check_classified_gap_one(ClassGapLeg::mc2, s, start);
            check_classified_gap_one(ClassGapLeg::mix, s, start);
        }
    }

    std::mt19937 rng_gen{777123};
    const std::string alphabet = "abxzq";
    for (int i = 0; i < 1500; ++i) {
        const std::size_t len = rng_gen() % 12u;
        std::string s;
        for (std::size_t k = 0; k < len; ++k) {
            s.push_back(alphabet[rng_gen() % alphabet.size()]);
        }
        const std::size_t start = (!s.empty() && i % 4 == 0) ? (rng_gen() % (s.size() + 1u)) : 0u;
        check_classified_gap_one(ClassGapLeg::pc1, s, start);
        check_classified_gap_one(ClassGapLeg::pc3, s, start);
        check_classified_gap_one(ClassGapLeg::mc1, s, start);
        check_classified_gap_one(ClassGapLeg::mc2, s, start);
        check_classified_gap_one(ClassGapLeg::mix, s, start);
    }
}

TEST_CASE(
    "recognition core: ScopeDepthGuard unwinds repetition and optional scopes without rule frame")
{
    const auto item = peg::matcher(+[](Ctx& c, Span sp) -> std::optional<Span> {
        if (sp.start < c.input_size() && c.at(sp.start) == '!') {
            throw std::runtime_error{"loop-guard-boom"};
        }
        if (sp.start >= c.input_size()) {
            return std::nullopt;
        }
        return Span{sp.start, sp.start + 1u};
    });

    // Build=false and a leaf kid open no inner rule frames: only the loop's own
    // ScopeDepthGuard can pop the rep/bounded scope on exception.
    for (int kind = 0; kind < 3; ++kind) {
        std::string s = "!abc"; // throws inside first iteration for star, plus and opt
        Ctx c{s};
        RecognitionTable t;
        peg::RecognizerContext<Ctx> rctx{&c, &t};
        bool caught = false;
        try {
            if (kind == 0) {
                (void)recognize_star_expr<LeafGrammar, true, false>(rctx, *item);
            } else if (kind == 1) {
                (void)recognize_plus_expr<LeafGrammar, true, false>(rctx, +item);
            } else {
                (void)recognize_opt_expr<LeafGrammar, true, false>(rctx, -item);
            }
        } catch (const std::runtime_error& e) {
            caught = std::string{e.what()} == "loop-guard-boom";
        }
        CHECK(caught);
        CHECK(t.scope_depth() == 0u);
        CHECK(t.open_rule_count() == 0u);
        CHECK(t.scratch_size() == 0u);
        CHECK(t.invariants_hold());
    }
}

struct TokIdCtx
{
    int id = 0;
};

struct TokenAltRec : peg::recognition_grammar<TokenAltRec>
{
    RULE(a) { return peg::tok(peg::tok_is<TokIdCtx, int>{10}); };
    RULE(b) { return peg::tok(peg::tok_is<TokIdCtx, int>{11}); };
    RULE(ops) { return peg::tok_is<TokIdCtx, int>{40} | peg::tok_is<TokIdCtx, int>{41}; };
    RULE(dispatch)
    {
        return (a | b | peg::tok_is<TokIdCtx, int>{12}) | (ops >> a) |
               (attempt(ops) >> peg::tok_is<TokIdCtx, int>{43});
    };
    PEG_START(dispatch);
};
struct TokenAltLeg : peg::grammar<TokenAltLeg, void>
{
    RULE(a) { return peg::tok(peg::tok_is<TokIdCtx, int>{10}); };
    ACT(a) = [](auto&&...) {
    };
    RULE(b) { return peg::tok(peg::tok_is<TokIdCtx, int>{11}); };
    ACT(b) = [](auto&&...) {
    };
    RULE(ops) { return peg::tok_is<TokIdCtx, int>{40} | peg::tok_is<TokIdCtx, int>{41}; };
    ACT(ops) = [](auto&&...) {
    };
    RULE(dispatch)
    {
        return (a | b | peg::tok_is<TokIdCtx, int>{12}) | (ops >> a) |
               (attempt(ops) >> peg::tok_is<TokIdCtx, int>{43});
    };
    ACT(dispatch) = [](auto&&...) {
    };
    PEG_START(dispatch);
};

using TokenIdTestCtx = peg::Context<TokIdCtx, void, peg::diag_none>;

template<class Tag>
void check_token_alt_one(peg::rule_ref<Tag> leg_handle,
                         const std::vector<TokIdCtx>& toks,
                         std::size_t start)
{
    TokenIdTestCtx lc{toks};
    lc.reset(start);
    const bool lok = TokenAltLeg::parse(leg_handle, lc);
    const std::size_t lpos = lc.mark();

    TokenIdTestCtx bc{toks};
    bc.reset(start);
    RecognitionTable bt;
    const RunResult br = run_rec<TokenAltRec, Tag, true>(bc, bt);

    TokenIdTestCtx dc{toks};
    dc.reset(start);
    RecognitionTable dt;
    const RunResult dr = run_rec<TokenAltRec, Tag, false>(dc, dt);

    CAPTURE(start);
    CHECK(br.ok == lok);
    CHECK(br.pos == lpos);
    CHECK(dr.ok == lok);
    CHECK(dr.pos == lpos);
    CHECK(br.root_status == dr.root_status);
    check_clean_table(bt);
    check_clean_table(dt);
    if (br.ok) {
        verify_root_body<TokenAltRec, Tag>(bt);
    }
}

TEST_CASE("recognition core: token_id non-table alt path matches legacy")
{
    static_assert(!RecChoicePlan<TokenAltRec,
                                 rec_rule_body_t<TokenAltRec, TokenAltRec::ops_tag>,
                                 TokenIdTestCtx>::table_mode);

    std::mt19937 rng_gen{314159};
    const int ids[] = {10, 11, 12, 40, 41, 43, 99};
    for (int i = 0; i < 3000; ++i) {
        std::vector<TokIdCtx> toks;
        const std::size_t len = rng_gen() % 10u;
        for (std::size_t k = 0; k < len; ++k) {
            toks.push_back(TokIdCtx{ids[rng_gen() % 7u]});
        }
        const std::size_t start =
            (!toks.empty() && i % 5 == 0) ? (rng_gen() % (toks.size() + 1u)) : 0u;
        check_token_alt_one(TokenAltLeg::ops, toks, start);
        check_token_alt_one(TokenAltLeg::a, toks, start);
        check_token_alt_one(TokenAltLeg::b, toks, start);
        check_token_alt_one(TokenAltLeg::dispatch, toks, start);
    }
}

// ===========================================================================
// 19 non-LR rule entries x (curated + 5000 random strings) differential vs legacy
// ===========================================================================

#define DIFF_BODIES(M)                                                                             \
    M(rp, ch('p') >> -ch('q'))                                                                     \
    M(r00, (lit("if") | lit("in") | lit("i") | ch('q')))                                           \
    M(r01, tok(digit))                                                                             \
    M(r02, r01 >> *(ch(',') >> r01))                                                               \
    M(r03, commit(ch('x') >> cut >> ch('y')))                                                      \
    M(r04, attempt(r03) | (ch('x') >> ch('!')))                                                    \
    M(r05, (!r00 >> ch('x')) | (&r01 >> r01))                                                      \
    M(r06, lexeme(r02) >> r01)                                                                     \
    M(r07, (tok_lit("if") | tok_lit("in")) >> -ch('!'))                                            \
    M(r08, (std::size_t{2} * r01) >> -r01)                                                         \
    M(r09, (r00 >> r00 >> ch('!')) | (r00 >> ch('z')) | r00)                                       \
    M(r10, (ch('(') >> r09 >> ch(')')) | r01)                                                      \
    M(r11, (ch('(') >> r10 >> ch(')')) | (ch('[') >> r10 >> ch(']')) | r01)                        \
    M(r12, (eol | eps) >> -ch('x'))                                                                \
    M(r13, commit(cut >> ((std::size_t{2} * ch('a')) | (ch('a') >> ch('b')))) | ch('z'))           \
    M(r14, matcher([](Ctx& c, peg::Span sp) -> std::optional<peg::Span> {                          \
          if (sp.start >= c.input_size() || c.at(sp.start) != '!') {                               \
              return std::nullopt;                                                                 \
          }                                                                                        \
          if (sp.start + 1u < c.input_size() && c.at(sp.start + 1u) == '=') {                      \
              return (peg::Span{sp.start, sp.start + 2u});                                         \
          }                                                                                        \
          return (peg::Span{sp.start, sp.start + 1u});                                             \
      }))                                                                                          \
    M(r15, (&r14 >> r14) | r01)                                                                    \
    M(r16, +(r01 >> -ch(';')))                                                                     \
    M(r17, (rp >> ch('1')) | (rp >> ch('2')) | (rp >> ch('3')) | (ch('z') >> rp))

#define DIFF_REC_RULE(name, ...)                                                                   \
    RULE(name)                                                                                     \
    {                                                                                              \
        return (__VA_ARGS__);                                                                      \
    };
#define DIFF_LEG_RULE(name, ...)                                                                   \
    RULE(name)                                                                                     \
    {                                                                                              \
        return (__VA_ARGS__);                                                                      \
    };                                                                                             \
    ACT(name) = [](auto&&...) {                                                                    \
    };

struct DiffRec : peg::recognition_grammar<DiffRec>
{
    DIFF_BODIES(DIFF_REC_RULE)
    PEG_START(r17);
};

struct DiffLegacy : peg::grammar<DiffLegacy, void>
{
    DIFF_BODIES(DIFF_LEG_RULE)
    PEG_START(r17);
};

#define DIFF_ASSERT_NOLR(name, ...)                                                                \
    static_assert(!rec_may_left_recurse<DiffRec, DiffLegacy::name##_tag>());
DIFF_BODIES(DIFF_ASSERT_NOLR)
#undef DIFF_ASSERT_NOLR

template<class Tag>
void check_diff_handle(
    peg::rule_ref<Tag>, const std::string& s, std::size_t start, bool deep, std::size_t& counter)
{
    ++counter;
    Ctx lctx{s};
    lctx.reset(start);
    const bool lok = DiffLegacy::parse(peg::rule_ref<Tag>{}, lctx);
    const std::size_t lpos = lctx.mark();

    Ctx bctx{s};
    bctx.reset(start);
    RecognitionTable bt;
    const RunResult br = run_rec<DiffRec, Tag, true>(bctx, bt);

    Ctx dctx{s};
    dctx.reset(start);
    RecognitionTable dt;
    const RunResult dr = run_rec<DiffRec, Tag, false>(dctx, dt);

    if (br.ok != lok || br.pos != lpos || dr.ok != br.ok || dr.pos != br.pos ||
        br.pos != br.table_pos || dr.pos != dr.table_pos ||
        br.ok != (bt.root_ref().is_nil() == false) || br.root_status != dr.root_status) {
        CAPTURE(s);
        CAPTURE(start);
        FAIL_CHECK("differential mismatch on recognition rule");
        return;
    }

    // Build and Drop must produce identical recognition entry sequences and statuses.
    bool entries_same = bt.entry_count() == dt.entry_count();
    const std::size_t n = std::min(bt.entry_count(), dt.entry_count());
    for (std::size_t i = 0; i < n; ++i) {
        const auto& eb = bt.entries()[i];
        const auto& ed = dt.entries()[i];
        if (eb.rule != ed.rule || eb.source_begin != ed.source_begin ||
            eb.source_end != ed.source_end ||
            peg::status_of(eb.flags) != peg::status_of(ed.flags) ||
            peg::has_flag(eb.flags, peg::EntryFlags::skip) !=
                peg::has_flag(ed.flags, peg::EntryFlags::skip)) {
            entries_same = false;
        }
    }
    CHECK(entries_same);
    CHECK(bt.open_rule_count() == 0u);
    CHECK(dt.open_rule_count() == 0u);
    CHECK(bt.scratch_size() == 0u);
    CHECK(dt.scratch_size() == 0u);
    CHECK(bt.scope_depth() == 0u);
    CHECK(dt.scope_depth() == 0u);

    if (deep) {
        check_clean_table(bt);
        check_clean_table(dt);
        if (br.ok) {
            verify_root_body<DiffRec, Tag>(bt);
        }
    }
}

void run_all_diff_handles(const std::string& s, std::size_t start, bool deep, std::size_t& counter)
{
    check_diff_handle(peg::rule_ref<DiffLegacy::rp_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r00_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r01_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r02_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r03_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r04_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r05_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r06_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r07_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r08_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r09_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r10_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r11_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r12_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r13_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r14_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r15_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r16_tag>{}, s, start, deep, counter);
    check_diff_handle(peg::rule_ref<DiffLegacy::r17_tag>{}, s, start, deep, counter);
}

TEST_CASE("recognition core: 19 rule entries over 5000+ random and curated strings match legacy")
{
    std::size_t counter = 0;
    const std::vector<std::string> curated = {
        "",      "a",   "ab",  "if",    "in",   "i",    "x!",   "xy",      "xyxy",
        "x=",    "!x",  "!==", "1,2,",  "1,2",  "123",  "(1)",  "((1),2)", "[[1]",
        "((x!)", "xy!", "pq1", "pq2",   "p1",   "pq3",  "zp",   "zpq",     "px",
        "\r\nx", "\n",  "   ", "xy!ab", "1;2;", "aaaa", "aaab", "xyxy!",   "p q 1"};
    for (const auto& s : curated) {
        for (std::size_t start = 0; start <= s.size(); ++start) {
            run_all_diff_handles(s, start, true, counter);
        }
    }

    std::mt19937 rng_gen{20261224u};
    const std::string alphabet = "aixyzpqu012!(),=;\n\r ";
    constexpr int random_strings = 5000;
    for (int i = 0; i < random_strings; ++i) {
        const std::size_t len = rng_gen() % 23u;
        std::string s;
        s.reserve(len);
        for (std::size_t k = 0; k < len; ++k) {
            s.push_back(alphabet[rng_gen() % alphabet.size()]);
        }
        const bool deep = (i % 4 == 0);
        const std::size_t start = (i % 7 == 0 && !s.empty()) ? (rng_gen() % (s.size() + 1u)) : 0u;
        run_all_diff_handles(s, start, deep, counter);
    }

    CHECK(counter >= 19u * 5000u);
}

} // namespace
