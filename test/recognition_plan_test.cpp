#include "peglib/parse.h"

#include "doctest.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

using namespace peg::detail::rec;
using peg::entry_nil_value;
using peg::detail::typelist;

struct PlanTok
{
    int id = 0;
};

struct ClassifiedPred
{
    static constexpr bool classified = true;
    static constexpr bool contains(char c) noexcept { return c >= '0' && c <= '9'; }
    static constexpr char name[] = "digit-like";
    constexpr bool operator()(char c) const noexcept { return c >= '0' && c <= '9'; }
};

struct UnclassifiedPred
{
    constexpr bool operator()(char c) const noexcept { return c == 'z'; }
};

struct ClassifiedMatcher
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = false;
    static constexpr bool contains(char c) noexcept { return c == '@'; }
};

struct ZeroWidthMatcher
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = true;
    static constexpr bool contains(char c) noexcept { return c == '@'; }
};

struct LBracketMatcher
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = false;
    static constexpr bool contains(char c) noexcept { return c == '['; }
    std::optional<peg::Span> operator()(peg::Context<char, void, peg::diag_none>& ctx,
                                        peg::Span sp) const
    {
        if (sp.start < ctx.input_size() && ctx.at(sp.start) == '[') {
            return peg::Span{sp.start, sp.start + 1};
        }
        return std::nullopt;
    }
};

struct StaticGrammar : peg::grammar<StaticGrammar>
{
    RULE(d) { return tok(digit); };
    RULE(v) { return peg::tok_is<PlanTok, int>{1} | peg::tok_is<PlanTok, int>{2}; };
    RULE(two) { return ch('a') >> ch('b'); };
    RULE(maybe) { return -ch('a'); };
    RULE(lrec) { return (lrec >> ch('a')) | ch('a'); };
    RULE(m1) { return m2; };
    RULE(m2) { return m1 >> ch('b'); };
    RULE(right_rec) { return ch('a') >> -right_rec; };
    RULE(cutrule) { return commit(ch('x') >> cut >> ch('y')); };
    RULE(nested_cut) { return ch('a') >> cutrule; };
    RULE(cycle1) { return cycle2 | ch('a'); };
    RULE(cycle2) { return cycle1; };
    RULE(pfx) { return pfx_base; };
    RULE(pfx_base) { return ch('p') >> ch('b'); };
    RULE(lr_pfx) { return (lr_pfx >> ch('x')) | ch('p'); };
    PEG_START(d);
};

template<class Tag>
using SBody = rec_rule_body_t<StaticGrammar, Tag>;

using Ctx = peg::Context<char, void, peg::diag_none>;
using TokCtx = peg::Context<PlanTok, void, peg::diag_none>;

struct PlanNotBool
{};

struct PredClassifiedNoContains
{
    static constexpr bool classified = true;
    constexpr bool operator()(char c) const noexcept { return c == 'a'; }
};

struct PredClassifiedWrongArgContains
{
    static constexpr bool classified = true;
    static constexpr bool contains(PlanTok) noexcept { return true; }
    constexpr bool operator()(char c) const noexcept { return c == 'a'; }
};

struct MatchClassifiedNoContains
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = false;
    std::optional<peg::Span> operator()(Ctx& ctx, peg::Span sp) const
    {
        if (sp.start < ctx.input_size() && ctx.at(sp.start) == 'a') {
            return peg::Span{sp.start, sp.start + 1u};
        }
        return std::nullopt;
    }
};

struct MatchClassifiedBadReturnContains
{
    static constexpr bool classified = true;
    static constexpr bool zero_width = false;
    static constexpr PlanNotBool contains(char) noexcept { return {}; }
    std::optional<peg::Span> operator()(Ctx& ctx, peg::Span sp) const
    {
        if (sp.start < ctx.input_size() && ctx.at(sp.start) == 'a') {
            return peg::Span{sp.start, sp.start + 1u};
        }
        return std::nullopt;
    }
};

static_assert(!RecClassContains<PredClassifiedNoContains, char>);
static_assert(!RecClassContains<PredClassifiedWrongArgContains, char>);
static_assert(!RecClassContains<MatchClassifiedBadReturnContains, char>);
static_assert(!rec_pred_class_known_for<PredClassifiedNoContains, char>());
static_assert(!rec_pred_class_known_for<PredClassifiedWrongArgContains, char>());
static_assert(rec_pred_class_known_for<ClassifiedPred, char>());
static_assert(!rec_matcher_class_known_for<MatchClassifiedNoContains, char>());
static_assert(!rec_matcher_class_known_for<MatchClassifiedBadReturnContains, char>());
static_assert(rec_matcher_class_known_for<LBracketMatcher, char>());

TEST_CASE("recognition plan: body item shapes and expression concepts")
{
    using SR = peg::rule_ref<StaticGrammar::d_tag>;
    static_assert(RuleRefExpr<SR>);
    static_assert(SeqExpr<peg::seq<SR, peg::ch<char>>>);
    static_assert(AltExpr<peg::alt<SR>>);
    static_assert(StarExpr<peg::star<SR>>);
    static_assert(PlusExpr<peg::plus<SR>>);
    static_assert(TimesExpr<peg::times<SR>>);
    static_assert(OptExpr<peg::opt<SR>>);
    static_assert(NotExpr<peg::not_<SR>>);
    static_assert(AndExpr<peg::and_<SR>>);
    static_assert(CommitExpr<peg::commit<SR>>);
    static_assert(AttemptExpr<peg::attempt<SR>>);
    static_assert(ValueLeafExpr<peg::tok_t<peg::ch<char>>>);
    static_assert(ValueLeafExpr<peg::tok_lit_t<3>>);
    static_assert(ValueLeafExpr<peg::matcher_t<UnclassifiedPred>>);
    static_assert(!ValueLeafExpr<peg::lit_t<3>>);
    static_assert(RecognizableExpr<SR> && RecognizableExpr<peg::cut_t>);

    static_assert(body_item_shape_v<SR> == BodyItemShapeKind::one);
    static_assert(body_item_shape_v<peg::tok_t<peg::ch<char>>> == BodyItemShapeKind::one);
    static_assert(body_item_shape_v<peg::tok_lit_t<3>> == BodyItemShapeKind::one);
    static_assert(body_item_shape_v<peg::matcher_t<UnclassifiedPred>> == BodyItemShapeKind::one);
    static_assert(body_item_shape_v<peg::ch<char>> == BodyItemShapeKind::zero);
    static_assert(body_item_shape_v<peg::lit_t<2>> == BodyItemShapeKind::zero);
    static_assert(body_item_shape_v<peg::cut_t> == BodyItemShapeKind::zero);
    static_assert(body_item_shape_v<peg::not_<SR>> == BodyItemShapeKind::zero);
    static_assert(body_item_shape_v<peg::and_<SR>> == BodyItemShapeKind::zero);
    static_assert(body_item_shape_v<peg::eof_t> == BodyItemShapeKind::zero);
    static_assert(body_item_shape_v<peg::commit<peg::ch<char>>> == BodyItemShapeKind::zero);
    static_assert(body_item_shape_v<peg::attempt<SR>> == BodyItemShapeKind::one);
    static_assert(body_item_shape_v<peg::seq<peg::ch<char>>> == BodyItemShapeKind::variable);
    static_assert(body_item_shape_v<peg::alt<SR>> == BodyItemShapeKind::variable);
    static_assert(body_item_shape_v<peg::star<peg::ch<char>>> == BodyItemShapeKind::variable);
    static_assert(body_item_shape_v<peg::opt<SR>> == BodyItemShapeKind::variable);
    CHECK(true);
}

TEST_CASE("recognition plan: nullability and FIRST static info")
{
    static_assert(!rec_nullable<StaticGrammar, peg::ch<char>>());
    static_assert(!rec_nullable<StaticGrammar, SBody<StaticGrammar::d_tag>>());
    static_assert(rec_nullable<StaticGrammar, peg::eps_t>());
    static_assert(rec_nullable<StaticGrammar, peg::eof_t>());
    static_assert(rec_nullable<StaticGrammar, peg::eol_t>());
    static_assert(rec_nullable<StaticGrammar, peg::lit_t<1>>());
    static_assert(!rec_nullable<StaticGrammar, peg::lit_t<2>>());
    static_assert(rec_nullable<StaticGrammar, peg::star<peg::ch<char>>>());
    static_assert(!rec_nullable<StaticGrammar, peg::plus<peg::ch<char>>>());
    static_assert(rec_nullable<StaticGrammar, peg::plus<peg::eps_t>>());
    static_assert(rec_nullable<StaticGrammar, peg::opt<peg::ch<char>>>());
    static_assert(rec_nullable<StaticGrammar, peg::not_<peg::ch<char>>>());
    static_assert(rec_nullable<StaticGrammar, SBody<StaticGrammar::maybe_tag>>());
    static_assert(!rec_nullable<StaticGrammar, SBody<StaticGrammar::lrec_tag>>());

    using ChA = peg::ch<char>;
    using LitIf = decltype(peg::lit("if"));
    using LitEmpty = decltype(peg::lit(""));
    static_assert(RecStaticInfo<StaticGrammar, ChA>::dispatchable);
    static_assert(RecStaticInfo<StaticGrammar, ChA>::key_kind == RecKeyKind::character);
    static_assert(RecStaticInfo<StaticGrammar, LitIf>::dispatchable);
    static_assert(!RecStaticInfo<StaticGrammar, LitEmpty>::dispatchable);
    static_assert(RecStaticInfo<StaticGrammar, LitEmpty>::may_be_nullable);
    static_assert(RecStaticInfo<StaticGrammar, peg::any_t>::key_kind == RecKeyKind::unknown);
    static_assert(RecStaticInfo<StaticGrammar, peg::tok_is<PlanTok, int>>::key_kind ==
                  RecKeyKind::token_id);
    static_assert(RecStaticInfo<StaticGrammar, peg::pred_t<ClassifiedPred>>::dispatchable);
    static_assert(!RecStaticInfo<StaticGrammar, peg::pred_t<UnclassifiedPred>>::dispatchable);
    static_assert(RecStaticInfo<StaticGrammar, peg::pred_t<UnclassifiedPred>>::effects ==
                  RecEffect::none);
    static_assert(!RecStaticInfo<StaticGrammar, peg::pred_t<UnclassifiedPred>>::first_known);
    static_assert(RecStaticInfo<StaticGrammar, peg::matcher_t<ClassifiedMatcher>>::dispatchable);
    static_assert(!RecStaticInfo<StaticGrammar, peg::matcher_t<ZeroWidthMatcher>>::dispatchable);
    static_assert(!RecStaticInfo<StaticGrammar, peg::matcher_t<UnclassifiedPred>>::dispatchable);
    static_assert(RecStaticInfo<StaticGrammar, peg::matcher_t<UnclassifiedPred>>::effects ==
                  RecEffect::matcher);
    static_assert(!RecStaticInfo<StaticGrammar, peg::commit<ChA>>::dispatchable);
    static_assert(!RecStaticInfo<StaticGrammar, peg::attempt<ChA>>::dispatchable);
    static_assert(!RecStaticInfo<StaticGrammar, peg::cut_t>::dispatchable);
    static_assert(RecStaticInfo<StaticGrammar, peg::commit<ChA>>::effects == RecEffect::cut);
    static_assert(RecStaticInfo<StaticGrammar, peg::rule_ref<StaticGrammar::two_tag>>::first_known);
    static_assert(
        !RecStaticInfo<StaticGrammar, peg::rule_ref<StaticGrammar::cutrule_tag>>::dispatchable);
    static_assert(RecStaticInfo<StaticGrammar, peg::rule_ref<StaticGrammar::lrec_tag>>::effects ==
                  RecEffect::left_recursion);
    CHECK(true);
}

TEST_CASE("recognition plan: may_left_recurse, cut reachability and may_abort")
{
    static_assert(!rec_may_left_recurse<StaticGrammar, StaticGrammar::d_tag>());
    static_assert(!rec_may_left_recurse<StaticGrammar, StaticGrammar::right_rec_tag>());
    static_assert(rec_may_left_recurse<StaticGrammar, StaticGrammar::lrec_tag>());
    static_assert(rec_may_left_recurse<StaticGrammar, StaticGrammar::m1_tag>());
    static_assert(rec_may_left_recurse<StaticGrammar, StaticGrammar::m2_tag>());

    static_assert(rec_cut_free<StaticGrammar, peg::ch<char>>());
    static_assert(!rec_cut_free<StaticGrammar, peg::cut_t>());
    static_assert(
        !rec_cut_free<StaticGrammar, rec_rule_body_t<StaticGrammar, StaticGrammar::cutrule_tag>>());
    static_assert(!rec_cut_free<StaticGrammar,
                                rec_rule_body_t<StaticGrammar, StaticGrammar::nested_cut_tag>>());
    static_assert(
        rec_cut_free<StaticGrammar, rec_rule_body_t<StaticGrammar, StaticGrammar::d_tag>>());
    static_assert(
        rec_cut_free<StaticGrammar, rec_rule_body_t<StaticGrammar, StaticGrammar::cycle1_tag>>());

    CHECK(true);
}

template<class E>
void check_first_skip_soundness(const E& e, const std::vector<std::string>& inputs)
{
    using Expr = rec_clean_t<E>;
    for (const auto& s : inputs) {
        for (std::size_t start = 0; start <= s.size(); ++start) {
            Ctx ctx{s};
            ctx.reset(start);
            const bool first_match = rec_first_matches<StaticGrammar>(ctx, e);
            if constexpr (RecStaticInfo<StaticGrammar, Expr>::dispatchable) {
                if (!first_match) {
                    peg::RecognitionTable t;
                    t.set_position(start);
                    peg::RecognizerContext<Ctx> rctx{&ctx, &t};
                    auto lk = t.lookup_or_open(peg::RuleId{0x3fffffff}, start);
                    const peg::MatchStatus st =
                        peg::detail::rec::recognize_expr<StaticGrammar, true>(rctx, e);
                    if (st == peg::MatchStatus::match) {
                        t.succeed(lk.entry, rctx.position());
                    } else {
                        t.fail(lk.entry,
                               st == peg::MatchStatus::abort ? peg::MatchStatus::abort
                                                             : peg::MatchStatus::fail);
                    }
                    CHECK(st != peg::MatchStatus::match);
                    CHECK(ctx.mark() == start);
                }
            } else {
                CHECK(!RecStaticInfo<StaticGrammar, Expr>::dispatchable);
            }
        }
    }
}

TEST_CASE("recognition plan: dispatchable FIRST skip never excludes a matching branch")
{
    const std::vector<std::string> inputs = {"",    "a",   "ab", "ac", "if",   "i",    "in",   "0",
                                             "9",   "a9",  "1a", "c",  "ab12", "zab",  "abcx", "b",
                                             "bc3", "xyy", "\n", "@",  "zz",   "aaab", "xxy"};

    check_first_skip_soundness(peg::ch('a'), inputs);
    check_first_skip_soundness(peg::lit("if"), inputs);
    check_first_skip_soundness(peg::lit("a"), inputs);
    check_first_skip_soundness(peg::rng('0', '9'), inputs);
    check_first_skip_soundness(peg::set("abc"), inputs);
    check_first_skip_soundness(peg::digit, inputs);
    check_first_skip_soundness(peg::pred(ClassifiedPred{}), inputs);
    check_first_skip_soundness(peg::tok(peg::digit), inputs);
    check_first_skip_soundness(peg::tok_lit("if"), inputs);
    check_first_skip_soundness(peg::ch('a') >> peg::ch('b'), inputs);
    check_first_skip_soundness((peg::ch('a') | peg::lit("bc")) >> peg::digit, inputs);
    check_first_skip_soundness(+peg::ch('a') >> peg::ch('b'), inputs);
    check_first_skip_soundness((peg::ch('a') >> peg::ch('b')) | (peg::ch('c') >> peg::ch('d')),
                               inputs);
    check_first_skip_soundness((peg::eps >> peg::ch('b')) | peg::ch('c'), inputs);
    check_first_skip_soundness(peg::matcher(LBracketMatcher{}), inputs);

    {
        std::vector<PlanTok> toks{{1}, {2}, {3}};
        TokCtx tctx{toks};
        const auto tok_e = peg::tok_is<PlanTok, int>{2};
        using TokE = decltype(tok_e);
        static_assert(RecStaticInfo<StaticGrammar, TokE>::dispatchable);
        static_assert(RecStaticInfo<StaticGrammar, TokE>::key_kind == RecKeyKind::token_id);
        CHECK_FALSE(rec_first_matches<StaticGrammar>(tctx, tok_e));
        tctx.reset(1);
        CHECK(rec_first_matches<StaticGrammar>(tctx, tok_e));
    }
    {
        std::string s = "[x";
        Ctx mctx{s};
        const auto me = peg::matcher(LBracketMatcher{});
        using ME = decltype(me);
        static_assert(RecStaticInfo<StaticGrammar, ME>::dispatchable);
        CHECK(rec_first_matches<StaticGrammar>(mctx, me));
        mctx.next();
        CHECK_FALSE(rec_first_matches<StaticGrammar>(mctx, me));
    }

    // classified=true without a usable contains must never produce false negatives.
    check_first_skip_soundness(peg::pred(PredClassifiedNoContains{}), inputs);
    check_first_skip_soundness(peg::pred(PredClassifiedWrongArgContains{}), inputs);
    check_first_skip_soundness(peg::matcher(MatchClassifiedNoContains{}), inputs);
    check_first_skip_soundness(peg::matcher(MatchClassifiedBadReturnContains{}), inputs);

    {
        std::string s = "ab";
        Ctx c{s};
        const auto p1 = peg::pred(PredClassifiedNoContains{});
        const auto p2 = peg::pred(PredClassifiedWrongArgContains{});
        CHECK(rec_first_matches<StaticGrammar>(c, p1));
        CHECK(rec_first_matches<StaticGrammar>(c, p2));
        c.next();
        CHECK_FALSE(rec_first_matches<StaticGrammar>(c, p1)); // exact p.f fallback on 'b'
        CHECK_FALSE(rec_first_matches<StaticGrammar>(c, p2));

        const auto m1 = peg::matcher(MatchClassifiedNoContains{});
        const auto m2 = peg::matcher(MatchClassifiedBadReturnContains{});
        CHECK(rec_first_matches<StaticGrammar>(c, m1)); // unknown class: conservative true
        CHECK(rec_first_matches<StaticGrammar>(c, m2));
        c.reset(s.size());
        CHECK_FALSE(rec_first_matches<StaticGrammar>(c, m1)); // EOF excluded for zero_width=false
        CHECK_FALSE(rec_first_matches<StaticGrammar>(c, m2));
    }

    // A matcher without usable contains must not cause RecChoicePlan to exclude
    // the ordered choice: it never yields no_match while that branch is present.
    {
        const auto e = peg::matcher(MatchClassifiedNoContains{}) | peg::ch('z');
        using Plan = RecChoicePlan<StaticGrammar, decltype(e), Ctx>;
        static_assert(Plan::supported && Plan::table_mode);
        const Plan plan{e};
        for (const std::string s :
             {std::string{"a"}, std::string{"q"}, std::string{"z"}, std::string{""}}) {
            Ctx c{s};
            const RecChoiceEntry ce = plan.choose(c);
            if (!s.empty()) {
                CHECK(ce.result != RecChoiceResult::no_match);
                CHECK(ce.first == 0u);
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Choice plan, prefix plan, separated list and chain static plans
// ---------------------------------------------------------------------------

struct PfxGram : peg::grammar<PfxGram>
{
    RULE(p) { return lit("pre"); };
    RULE(a) { return ch('a'); };
    RULE(b) { return ch('b'); };
    RULE(other) { return ch('z'); };
    RULE(lr_head) { return (lr_head >> ch('x')) | p; };
    PEG_START(p);
};

TEST_CASE("recognition plan: RecChoicePlan table, generic tail and token keys")
{
    const auto char_alt = peg::ch('a') | peg::ch('b') | peg::ch('a') | peg::ch('c');
    using CharAlt = decltype(char_alt);
    using CharPlan = RecChoicePlan<StaticGrammar, CharAlt, Ctx>;
    static_assert(CharPlan::element_kind == RecKeyKind::character);
    static_assert(CharPlan::supported && CharPlan::table_mode);

    CharPlan cp{char_alt};
    CHECK(cp.entry('a').result == RecChoiceResult::group);
    CHECK(cp.entry('a').first == 0u);
    CHECK(cp.entry('b').result == RecChoiceResult::direct);
    CHECK(cp.entry('b').first == 1u);
    CHECK(cp.entry('c').result == RecChoiceResult::direct);
    CHECK(cp.entry('c').first == 3u);
    CHECK(cp.entry('z').result == RecChoiceResult::no_match);
    CHECK(cp.entry('z').first == entry_nil_value);
    CHECK(cp.entry(static_cast<char>(-1)).result == RecChoiceResult::no_match);

    {
        std::string s = "b";
        Ctx ctx{s};
        CHECK(cp.choose(ctx).result == RecChoiceResult::direct);
        CHECK(cp.choose(ctx).first == 1u);
        ctx.next();
        CHECK(ctx.ended());
        CHECK(cp.choose(ctx).result == RecChoiceResult::no_match);
    }

    // Non-dispatchable third branch: earlier matches become group; outside keys
    // and outside values before that branch become generic at its index.
    const auto tail_alt = peg::ch('a') | peg::ch('b') | peg::commit(peg::ch('c'));
    using TailAlt = decltype(tail_alt);
    RecChoicePlan<StaticGrammar, TailAlt, Ctx> tp{tail_alt};
    CHECK(tp.entry('a').result == RecChoiceResult::group);
    CHECK(tp.entry('a').first == 0u);
    CHECK(tp.entry('b').result == RecChoiceResult::group);
    CHECK(tp.entry('b').first == 1u);
    CHECK(tp.entry('z').result == RecChoiceResult::generic);
    CHECK(tp.entry('z').first == 2u);
    {
        std::string s = "z";
        Ctx ctx{s};
        CHECK(tp.choose(ctx).result == RecChoiceResult::generic);
    }

    // Mixed character and token_id dispatchable branches -> mixed kind -> generic.
    const auto mixed_alt =
        peg::ch('a') | peg::ch('b') | peg::ch('c') | peg::ch('d') | peg::tok_is<PlanTok, int>{1};
    (void)mixed_alt;

    const auto tok_alt = peg::tok_is<PlanTok, int>{10} | peg::tok_is<PlanTok, int>{500};
    using TokPlan = RecChoicePlan<StaticGrammar, decltype(tok_alt), TokCtx>;
    static_assert(!TokPlan::table_mode);
    TokPlan tplan{tok_alt};
    std::vector<PlanTok> toks{PlanTok{10}};
    TokCtx tctx{toks};
    CHECK(tplan.choose(tctx).result == RecChoiceResult::generic);

    // Unknown key kind (any_t has key_kind unknown -> non-dispatchable in plan).
    const auto any_alt = peg::any | peg::ch('b') | peg::ch('c') | peg::ch('d');
    using AnyAlt = decltype(any_alt);
    RecChoicePlan<StaticGrammar, AnyAlt, Ctx> aplan{any_alt};
    CHECK(aplan.entry('b').result == RecChoiceResult::generic);
    CHECK(aplan.entry('b').first == 0u);
}

TEST_CASE("recognition plan: RecPrefixPlan and separated list static info")
{
    using Alt3 = decltype(peg::rule_ref<PfxGram::p_tag>{} >> peg::ch('a'));
    (void)sizeof(Alt3*);

    const auto e3 = (peg::rule_ref<PfxGram::p_tag>{} >> peg::rule_ref<PfxGram::a_tag>{}) |
                    (peg::rule_ref<PfxGram::p_tag>{} >> peg::rule_ref<PfxGram::b_tag>{}) |
                    (peg::rule_ref<PfxGram::p_tag>{} >> peg::rule_ref<PfxGram::other_tag>{}) |
                    peg::rule_ref<PfxGram::other_tag>{};
    using E3 = decltype(e3);
    static_assert(RecPrefixPlan<PfxGram, E3>::enabled);
    static_assert(RecPrefixPlan<PfxGram, E3>::count == 3);
    static_assert(std::is_same_v<typename RecPrefixPlan<PfxGram, E3>::PrefixTag, PfxGram::p_tag>);

    // Bare rule_ref branch mixed with seq branches sharing the same prefix tag.
    const auto bare_mix = peg::rule_ref<PfxGram::p_tag>{} |
                          (peg::rule_ref<PfxGram::p_tag>{} >> peg::rule_ref<PfxGram::a_tag>{}) |
                          (peg::rule_ref<PfxGram::p_tag>{} >> peg::rule_ref<PfxGram::b_tag>{});
    using BareMix = decltype(bare_mix);
    static_assert(RecPrefixPlan<PfxGram, BareMix>::enabled);
    static_assert(RecPrefixPlan<PfxGram, BareMix>::count == 3);

    // Only one shared branch -> count 1 -> disabled.
    const auto one_shared = (peg::rule_ref<PfxGram::p_tag>{} >> peg::rule_ref<PfxGram::a_tag>{}) |
                            (peg::rule_ref<PfxGram::p_tag>{} >> peg::rule_ref<PfxGram::b_tag>{});
    (void)one_shared;
    const auto not_enough = (peg::rule_ref<PfxGram::p_tag>{} >> peg::rule_ref<PfxGram::a_tag>{}) |
                            peg::rule_ref<PfxGram::other_tag>{};
    using NotEnough = decltype(not_enough);
    static_assert(!RecPrefixPlan<PfxGram, NotEnough>::enabled);
    static_assert(RecPrefixPlan<PfxGram, NotEnough>::count == 0);

    // Left-recursive shared prefix tag -> rejected.
    const auto lr_shared = (peg::rule_ref<PfxGram::lr_head_tag>{} >> peg::ch('a')) |
                           (peg::rule_ref<PfxGram::lr_head_tag>{} >> peg::ch('b'));
    using LrShared = decltype(lr_shared);
    static_assert(!RecPrefixPlan<PfxGram, LrShared>::enabled);

    // Separated list static shape.
    using Item = peg::rule_ref<PfxGram::p_tag>;
    using Sep = peg::lit_t<2>;
    const auto s_star = peg::tok(peg::ch('x')) >> *(peg::lit(",") >> peg::tok(peg::ch('x')));
    using SStar = decltype(s_star);
    static_assert(rec_separated_list<SStar>());

    const auto s_plus = peg::tok(peg::ch('x')) >> +(peg::lit(",") >> peg::tok(peg::ch('x')));
    using SPlus = decltype(s_plus);
    static_assert(rec_separated_list<SPlus>());

    using BareItem = Item;
    static_assert(!rec_separated_list<BareItem>());
    const auto diff_item = peg::tok(peg::ch('x')) >> *(peg::lit(",") >> peg::lit("other"));
    static_assert(!rec_separated_list<decltype(diff_item)>());
    const auto valued_sep = peg::lit("item") >> *(peg::tok(peg::ch(',')) >> peg::lit("item"));
    static_assert(!rec_separated_list<decltype(valued_sep)>());
    const auto extra_tail =
        (peg::lit("item") >> *(peg::lit(",") >> peg::lit("item"))) >> peg::ch('!');
    static_assert(!rec_separated_list<decltype(extra_tail)>());
    CHECK(true);
}

// ---------------------------------------------------------------------------
// Operator chain static level table
// ---------------------------------------------------------------------------

struct ChainPlanG : peg::grammar<ChainPlanG>
{
    RULE(tnum) { return peg::tok(peg::tok_is<PlanTok, int>{1}); };
    RULE(base)
    {
        return tnum | (peg::tok(peg::tok_is<PlanTok, int>{'('}) >> tadd >>
                       peg::tok(peg::tok_is<PlanTok, int>{')'}));
    };
    RULE(pow) { return base >> -(peg::tok(peg::tok_is<PlanTok, int>{94}) >> pow); };
    RULE(mul) { return pow >> *(peg::tok(peg::tok_is<PlanTok, int>{42}) >> pow); };
    RULE(tadd)
    {
        return mul >> *((peg::tok(peg::tok_is<PlanTok, int>{40}) |
                         peg::tok(peg::tok_is<PlanTok, int>{45})) >>
                        mul);
    };
    RULE(void_lvl) { return base >> *(peg::tok_is<PlanTok, int>{42} >> base); };
    PEG_START(tadd);
};

struct DupChainG : peg::grammar<DupChainG>
{
    RULE(tnum) { return peg::tok(peg::tok_is<PlanTok, int>{1}); };
    RULE(base) { return tnum; };
    RULE(mul) { return base >> *(peg::tok(peg::tok_is<PlanTok, int>{40}) >> base); };
    RULE(add) { return mul >> *(peg::tok(peg::tok_is<PlanTok, int>{40}) >> mul); };
    PEG_START(add);
};

struct CutBaseChainG : peg::grammar<CutBaseChainG>
{
    RULE(cbase)
    {
        return peg::commit(peg::tok_is<PlanTok, int>{1} >> peg::cut >>
                           peg::tok_is<PlanTok, int>{2});
    };
    RULE(mul) { return cbase >> *(peg::tok(peg::tok_is<PlanTok, int>{42}) >> cbase); };
    PEG_START(mul);
};

template<std::size_t... I>
constexpr auto make_65_ops(std::index_sequence<I...>)
{
    return (... | peg::tok(peg::tok_is<PlanTok, int>{static_cast<int>(1000 + I)}));
}

struct ManyOpsChainG : peg::grammar<ManyOpsChainG>
{
    RULE(tnum) { return peg::tok(peg::tok_is<PlanTok, int>{1}); };
    RULE(base) { return tnum; };
    RULE(many) { return base >> *(make_65_ops(std::make_index_sequence<65>{}) >> base); };
    PEG_START(many);
};

TEST_CASE("recognition plan: operator chain levels, operator table and negatives")
{
    using Add = ChainPlanG::tadd_tag;
    using Mul = ChainPlanG::mul_tag;
    using Pow = ChainPlanG::pow_tag;
    using Base = ChainPlanG::base_tag;

    using C = RecChain<ChainPlanG, Add>;
    static_assert(std::is_same_v<C::Levels, typelist<Add, Mul, Pow>>);
    static_assert(std::is_same_v<C::Base, Base>);
    static_assert(C::count == 3);
    static_assert(rec_chain_v<ChainPlanG, Add>);
    static_assert(rec_chain_v<ChainPlanG, Mul>);
    static_assert(rec_chain_v<ChainPlanG, Pow>);
    static_assert(!rec_chain_v<ChainPlanG, Base>); // Base is not a level
    static_assert(RecChain<ChainPlanG, Base>::count == 0);

    static_assert(!rec_chain_v<DupChainG, DupChainG::add_tag>); // duplicate op id across levels
    static_assert(
        !rec_chain_v<ChainPlanG, ChainPlanG::void_lvl_tag>); // void tok_is ops not value ops
    static_assert(!rec_chain_v<CutBaseChainG, CutBaseChainG::mul_tag>); // Base reaches cut
    static_assert(RecChain<ManyOpsChainG, ManyOpsChainG::many_tag>::count == 1);
    static_assert(!rec_chain_v<ManyOpsChainG, ManyOpsChainG::many_tag>); // >64 operators
}

} // namespace
