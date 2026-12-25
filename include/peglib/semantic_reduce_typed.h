// Heterogeneous typed SemanticActions reduction over a RecognitionTable.
// Type-level deduction lives in semantic_node_types.h (expression/branch type
// algebra) and semantic_type_deduce.h (fixed-point map, InferenceData,
// rule_semantic_value_t, TypedRuleFor); including this header exposes all of
// them as in R0/R1.
//
// Reduction walks unbound AST types (rule_ref children, lexeme transparent) and
// the owning rule entry's BodyItems. Child rule result types come from pure
// lookup in ONE shared InferenceData::map per top-level (G, RootTag, Ctx,
// Actions), never instantiating InferenceData per child rule. Arguments are
// evaluated strictly left to right and forwarded to the Tag's Reducer as
// xvalues via actions->reducer(Tag{})(span, ...) (matching RuleReducerInvocable
// / reducer_call_result_t std::declval<Args>() probing). bound_rule class
// bodies are never instantiated.
#pragma once

#include "peglib/rule_plan.h"
#include "peglib/semantic_type_deduce.h"

#include <cstddef>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg::detail::rec
{

template<class E, class G, class Ctx, class Act, class Map>
using typed_node_value_t =
    typename decltype(node_value<std::remove_cvref_t<E>>::template run<G, Ctx, Act, Map>())::type;

template<class Act, class Tag, class R>
struct TypedReduceCall
{
    Act* actions;
    Span span;

    template<class... Vals>
    R operator()(Vals&&... vals) const
    {
        // Invokes actions.reducer(Tag{})(span, vals...) in one full-expression:
        // a temporary Reducer returned by value lives through the call and the
        // static_cast<R> materialization. Selector runs once per call.
        if constexpr (std::is_void_v<R>) {
            actions->reducer(Tag{})(span, std::forward<Vals>(vals)...);
            return;
        } else {
            return static_cast<R>(actions->reducer(Tag{})(span, std::forward<Vals>(vals)...));
        }
    }
};

template<class R>
struct TypedTransparentOneCall
{
    template<class V>
    R operator()(V&& v) const
    {
        if constexpr (std::is_void_v<R>) {
            (void)v;
            return;
        } else {
            return static_cast<R>(std::forward<V>(v));
        }
    }
};

template<class R>
struct TypedTransparentZeroCall
{
    R operator()() const
    {
        if constexpr (std::is_void_v<R>) {
            return;
        } else {
            return R{};
        }
    }
};

// Left-to-right fold over non-void child node values. Each level stores its
// child value in a local before recursing, so Actions side effects run strictly
// left to right regardless of argument evaluation order. Accumulated values
// live in active stack frames and are passed by reference, then moved into the
// terminal callback (no tuple/vector allocation for fixed arguments).
template<class List>
struct TypedSeqFold;

template<>
struct TypedSeqFold<typelist<>>
{
    template<class Red, class K, class... Acc>
    static auto run(Red&, SemBodyCursor&, K k, Acc&&... acc)
    {
        return k(std::forward<Acc>(acc)...);
    }
};

template<class Head, class... Tail>
struct TypedSeqFold<typelist<Head, Tail...>>
{
    template<class Red, class K, class... Acc>
    static auto run(Red& red, SemBodyCursor& cur, K k, Acc&&... acc)
    {
        using V = typename Red::template node_t<Head>;
        if constexpr (std::is_void_v<V>) {
            red.template reduce_node<Head>(cur);
            return TypedSeqFold<typelist<Tail...>>::run(red, cur, k, std::forward<Acc>(acc)...);
        } else {
            V value = red.template reduce_node<Head>(cur);
            return TypedSeqFold<typelist<Tail...>>::run(
                red, cur, k, std::forward<Acc>(acc)..., std::move(value));
        }
    }
};

// Collapse of non-void child values for a sequence node's own value:
// 0 -> void, 1 -> V, >=2 -> std::tuple<Vs...>.
template<class R>
struct TypedSeqValueCall
{
    template<class... Vals>
    R operator()(Vals&&... vals) const
    {
        if constexpr (sizeof...(Vals) == 0) {
            if constexpr (std::is_void_v<R>) {
                return;
            } else {
                return R{};
            }
        } else if constexpr (sizeof...(Vals) == 1) {
            return (std::forward<Vals>(vals), ...);
        } else {
            return R(std::forward<Vals>(vals)...);
        }
    }
};

// Binary-halving alternation dispatch. F is a functor with
// template<class B> R operator()(Red&, SemBodyCursor&) const.
template<std::size_t Lo, std::size_t Hi, class List, bool Many = (Hi - Lo > 1)>
struct TypedAltRange;

template<std::size_t I, std::size_t Hi, class... A>
struct TypedAltRange<I, Hi, typelist<A...>, false>
{
    using Branch = list_at_t<I, typelist<A...>>;

    template<class R, class Red, class F>
    static R run(Red& red, SemBodyCursor& cur, std::size_t, F f)
    {
        return f.template operator()<Branch>(red, cur);
    }
};

template<std::size_t Lo, std::size_t Hi, class... A>
struct TypedAltRange<Lo, Hi, typelist<A...>, true>
{
    template<class R, class Red, class F>
    static R run(Red& red, SemBodyCursor& cur, std::size_t winner, F f)
    {
        constexpr std::size_t mid = (Lo + Hi) / 2;
        if (winner < mid) {
            return TypedAltRange<Lo, mid, typelist<A...>>::template run<R>(red, cur, winner, f);
        } else {
            return TypedAltRange<mid, Hi, typelist<A...>>::template run<R>(red, cur, winner, f);
        }
    }
};

template<class R>
struct TypedAltNodeCall
{
    template<class B, class Red>
    R operator()(Red& red, SemBodyCursor& cur) const
    {
        return red.template reduce_node<B>(cur);
    }
};

template<class Tag, class R>
struct TypedRuleBranchCall
{
    template<class B, class Red>
    R operator()(Red& red, SemBodyCursor& cur) const
    {
        return red.template reduce_branch<Tag, B, R>(cur);
    }
};

// Branch runner mirroring branch_args_of: seq flattens its non-void direct
// child values, commit/attempt/lexeme forward to their child, other nodes
// contribute their node value (or nothing when void). Mode is fixed once by
// branch_call_mode on the unwrapped branch and never recomputed here.
template<class B, BranchCallMode Mode>
struct TypedBranchRunner
{
    template<class Tag, class R, class Red>
    static R run(Red& red, SemBodyCursor& cur)
    {
        if constexpr (Mode == BranchCallMode::transparent_zero) {
            (void)red.template reduce_node<B>(cur);
            return TypedTransparentZeroCall<R>{}();
        } else if constexpr (Mode == BranchCallMode::transparent_one) {
            return TypedTransparentOneCall<R>{}(red.template reduce_node<B>(cur));
        } else {
            using V = typename Red::template node_t<B>;
            if constexpr (std::is_void_v<V>) {
                red.template reduce_node<B>(cur);
                return TypedReduceCall<typename Red::actions_type, Tag, R>{red.actions_ptr(),
                                                                           cur.view.span()}();
            } else {
                V value = red.template reduce_node<B>(cur);
                return TypedReduceCall<typename Red::actions_type, Tag, R>{
                    red.actions_ptr(), cur.view.span()}(std::move(value));
            }
        }
    }
};

template<bool Skip, class... A, BranchCallMode Mode>
struct TypedBranchRunner<seq<Skip, A...>, Mode>
{
    template<class Tag, class R, class Red>
    static R run(Red& red, SemBodyCursor& cur)
    {
        if constexpr (Mode == BranchCallMode::reduce) {
            return TypedSeqFold<typelist<A...>>::run(
                red,
                cur,
                TypedReduceCall<typename Red::actions_type, Tag, R>{red.actions_ptr(),
                                                                    cur.view.span()});
        } else if constexpr (Mode == BranchCallMode::transparent_one) {
            return TypedSeqFold<typelist<A...>>::run(red, cur, TypedTransparentOneCall<R>{});
        } else {
            return TypedSeqFold<typelist<A...>>::run(red, cur, TypedTransparentZeroCall<R>{});
        }
    }
};

template<class A, BranchCallMode Mode>
struct TypedBranchRunner<commit<A>, Mode>
{
    template<class Tag, class R, class Red>
    static R run(Red& red, SemBodyCursor& cur)
    {
        return TypedBranchRunner<A, Mode>::template run<Tag, R>(red, cur);
    }
};

template<class A, BranchCallMode Mode>
struct TypedBranchRunner<attempt<A>, Mode>
{
    template<class Tag, class R, class Red>
    static R run(Red& red, SemBodyCursor& cur)
    {
        return TypedBranchRunner<A, Mode>::template run<Tag, R>(red, cur);
    }
};

template<class A, BranchCallMode Mode>
struct TypedBranchRunner<lexeme<A>, Mode>
{
    template<class Tag, class R, class Red>
    static R run(Red& red, SemBodyCursor& cur)
    {
        return TypedBranchRunner<A, Mode>::template run<Tag, R>(red, cur);
    }
};

// Expression value reducer over unbound AST types.
template<class E>
struct TypedExprOps;

template<class E>
struct TypedExprOps
{
    static_assert(ValueLeafExpr<E> || VoidLeafExpr<E> || PredicateExpr<E> || CutExpr<E>,
                  "peglib: unsupported leaf type in TypedExprOps");

    template<class Red>
    static typename Red::template node_t<E> run(Red& red, SemBodyCursor& cur)
    {
        if constexpr (ValueLeafExpr<E>) {
            const Span sp = cur.take_leaf();
            if constexpr (rec_is_tok_v<E>) {
                return red.token_at(sp);
            } else {
                return typename Red::template node_t<E>{sp};
            }
        } else {
            return;
        }
    }
};

template<class Tag>
struct TypedExprOps<rule_ref<Tag>>
{
    template<class Red>
    static typename Red::template node_t<rule_ref<Tag>> run(Red& red, SemBodyCursor& cur)
    {
        EntryView child_view = cur.take_child();
        if (child_view.rule() != grammar_rule_id<typename Red::grammar_type, Tag>()) {
            throw std::logic_error{"peglib: child entry rule does not match rule_ref"};
        }
        return red.template reduce_rule<Tag>(child_view);
    }
};

template<bool Skip, class... A>
struct TypedExprOps<seq<Skip, A...>>
{
    template<class Red>
    static typename Red::template node_t<seq<Skip, A...>> run(Red& red, SemBodyCursor& cur)
    {
        return TypedSeqFold<typelist<A...>>::run(
            red, cur, TypedSeqValueCall<typename Red::template node_t<seq<Skip, A...>>>{});
    }
};

template<class... A>
struct TypedExprOps<alt<A...>>
{
    template<class Red>
    static typename Red::template node_t<alt<A...>> run(Red& red, SemBodyCursor& cur)
    {
        using R = typename Red::template node_t<alt<A...>>;
        const BodyItem head_item =
            cur.take_header(BodyItemKind::choice, "peglib: nested alt expected choice header");
        const std::size_t winner = head_item.winner();
        const std::size_t branch_end = head_item.branch_end();
        if (winner >= sizeof...(A)) {
            throw std::logic_error{"peglib: alt choice winner out of range"};
        }
        if constexpr (std::is_void_v<R>) {
            TypedAltRange<0, sizeof...(A), typelist<A...>>::template run<R>(
                red, cur, winner, TypedAltNodeCall<R>{});
            cur.expect_pos(branch_end, "peglib: alt branch range end mismatch");
            return;
        } else {
            R result = TypedAltRange<0, sizeof...(A), typelist<A...>>::template run<R>(
                red, cur, winner, TypedAltNodeCall<R>{});
            cur.expect_pos(branch_end, "peglib: alt branch range end mismatch");
            return result;
        }
    }
};

template<class Kid>
struct TypedRepNode
{
    template<class Red>
    static rep_of_t<typename Red::template node_t<Kid>> run(Red& red, SemBodyCursor& cur)
    {
        using KidVal = typename Red::template node_t<Kid>;
        const BodyItem head_item = cur.take_header(BodyItemKind::repetition,
                                                   "peglib: repetition expected repetition header");
        const std::uint32_t count = head_item.count();
        const std::size_t range_end = head_item.range_end();
        if constexpr (std::is_void_v<KidVal>) {
            if constexpr (body_item_shape_v<Kid> == BodyItemShapeKind::zero) {
                (void)count;
            } else {
                for (std::uint32_t i = 0; i < count; ++i) {
                    if constexpr (body_item_shape_v<Kid> == BodyItemShapeKind::variable) {
                        const BodyItem group_item = cur.take_header(
                            BodyItemKind::group, "peglib: variable round missing group header");
                        cur.expect_pos(group_item.range_begin(),
                                       "peglib: group range_begin mismatch");
                        red.template reduce_node<Kid>(cur);
                        cur.expect_pos(group_item.range_end(), "peglib: group range_end mismatch");
                    } else {
                        red.template reduce_node<Kid>(cur);
                    }
                }
            }
            cur.expect_pos(range_end, "peglib: repetition range_end mismatch");
            return;
        } else {
            std::vector<KidVal> out;
            out.reserve(static_cast<std::size_t>(count));
            if constexpr (body_item_shape_v<Kid> == BodyItemShapeKind::variable) {
                for (std::uint32_t i = 0; i < count; ++i) {
                    const BodyItem group_item = cur.take_header(
                        BodyItemKind::group, "peglib: variable round missing group header");
                    cur.expect_pos(group_item.range_begin(), "peglib: group range_begin mismatch");
                    KidVal value = red.template reduce_node<Kid>(cur);
                    cur.expect_pos(group_item.range_end(), "peglib: group range_end mismatch");
                    out.push_back(std::move(value));
                }
            } else {
                for (std::uint32_t i = 0; i < count; ++i) {
                    out.push_back(red.template reduce_node<Kid>(cur));
                }
            }
            cur.expect_pos(range_end, "peglib: repetition range_end mismatch");
            return out;
        }
    }
};

template<bool Skip, class A>
struct TypedExprOps<star<Skip, A>>
{
    template<class Red>
    static typename Red::template node_t<star<Skip, A>> run(Red& red, SemBodyCursor& cur)
    {
        return TypedRepNode<A>::run(red, cur);
    }
};

template<bool Skip, class A>
struct TypedExprOps<plus<Skip, A>>
{
    template<class Red>
    static typename Red::template node_t<plus<Skip, A>> run(Red& red, SemBodyCursor& cur)
    {
        return TypedRepNode<A>::run(red, cur);
    }
};

template<bool Skip, class A>
struct TypedExprOps<times<Skip, A>>
{
    template<class Red>
    static typename Red::template node_t<times<Skip, A>> run(Red& red, SemBodyCursor& cur)
    {
        return TypedRepNode<A>::run(red, cur);
    }
};

template<bool Skip, class A>
struct TypedExprOps<opt<Skip, A>>
{
    template<class Red>
    static typename Red::template node_t<opt<Skip, A>> run(Red& red, SemBodyCursor& cur)
    {
        using KidVal = typename Red::template node_t<A>;
        using OptVal = typename Red::template node_t<opt<Skip, A>>;
        const BodyItem head_item =
            cur.take_header(BodyItemKind::optional, "peglib: optional expected optional header");
        if (head_item.count() > 1) {
            throw std::logic_error{"peglib: optional count exceeds 1"};
        }
        const bool present = head_item.count() != 0;
        const std::size_t range_end = head_item.range_end();
        if constexpr (std::is_void_v<KidVal>) {
            if (present) {
                red.template reduce_node<A>(cur);
            }
            cur.expect_pos(range_end, "peglib: optional range_end mismatch");
            return;
        } else {
            if (!present) {
                cur.expect_pos(range_end, "peglib: optional range_end mismatch");
                return OptVal{std::nullopt};
            } else {
                KidVal inner = red.template reduce_node<A>(cur);
                cur.expect_pos(range_end, "peglib: optional range_end mismatch");
                return OptVal{std::move(inner)};
            }
        }
    }
};

template<class A>
struct TypedExprOps<lexeme<A>>
{
    template<class Red>
    static typename Red::template node_t<lexeme<A>> run(Red& red, SemBodyCursor& cur)
    {
        return red.template reduce_node<A>(cur);
    }
};

template<class A>
struct TypedExprOps<commit<A>>
{
    template<class Red>
    static typename Red::template node_t<commit<A>> run(Red& red, SemBodyCursor& cur)
    {
        return red.template reduce_node<A>(cur);
    }
};

template<class A>
struct TypedExprOps<attempt<A>>
{
    template<class Red>
    static typename Red::template node_t<attempt<A>> run(Red& red, SemBodyCursor& cur)
    {
        return red.template reduce_node<A>(cur);
    }
};

// Typed reducer for one top-level reduction. Map is the shared type map of the
// top-level query; sub-rule types use lookup_rule in that Map only.
template<class G, class Ctx, class Act, class Map>
class TypedValueReducer
{
public:
    using grammar_type = G;
    using actions_type = Act;

    template<class E>
    using node_t = typed_node_value_t<E, G, Ctx, Act, Map>;
    template<class Tag>
    using rule_t = typename decltype(lookup_rule<Tag, Act, Map>())::type;

    TypedValueReducer(Ctx& input, Act& actions) noexcept
        : m_input{std::addressof(input)}, m_actions{std::addressof(actions)}
    {}

    [[nodiscard]] Act* actions_ptr() const noexcept { return m_actions; }

    typename Ctx::value_type token_at(Span sp)
    {
        if constexpr (requires(Ctx& c) { c.fold_at(sp.start); }) {
            return m_input->fold_at(sp.start);
        } else {
            return typename Ctx::value_type(m_input->at(sp.start));
        }
    }

    template<class E>
    node_t<E> reduce_node(SemBodyCursor& cur)
    {
        using Clean = std::remove_cvref_t<E>;
        static_assert(RecognizableExpr<Clean>, "peglib: unsupported expression in typed reduction");
        return TypedExprOps<Clean>::run(*this, cur);
    }

    template<class Tag>
    rule_t<Tag> reduce_rule(EntryView view)
    {
        using R = rule_t<Tag>;
        if (!view || view.status() != MatchStatus::match) {
            throw std::logic_error{"peglib: typed reduction on non-matched rule entry"};
        }
        SemBodyCursor cur{view};
        using Body = rec_rule_body_t<G, Tag>;
        using BodyCore = unwrap_outer_lexeme_t<Body>;
        if constexpr (AltExpr<BodyCore>) {
            using Branches = typename BodyBranches<BodyCore>::type;
            const BodyItem head_item = cur.take_header(
                BodyItemKind::choice, "peglib: rule alternation missing choice header");
            const std::size_t winner = head_item.winner();
            const std::size_t branch_end = head_item.branch_end();
            if (winner >= Branches::size) {
                throw std::logic_error{"peglib: rule alternation winner out of range"};
            }
            if constexpr (std::is_void_v<R>) {
                TypedAltRange<0, Branches::size, Branches>::template run<R>(
                    *this, cur, winner, TypedRuleBranchCall<Tag, R>{});
                cur.expect_pos(branch_end, "peglib: rule branch range end mismatch");
                cur.expect_body_end();
                return;
            } else {
                R result = TypedAltRange<0, Branches::size, Branches>::template run<R>(
                    *this, cur, winner, TypedRuleBranchCall<Tag, R>{});
                cur.expect_pos(branch_end, "peglib: rule branch range end mismatch");
                cur.expect_body_end();
                return result;
            }
        } else {
            if constexpr (std::is_void_v<R>) {
                reduce_branch<Tag, Body, R>(cur);
                cur.expect_body_end();
                return;
            } else {
                R result = reduce_branch<Tag, Body, R>(cur);
                cur.expect_body_end();
                return result;
            }
        }
    }

    template<class Tag, class B, class R>
    R reduce_branch(SemBodyCursor& cur)
    {
        constexpr BranchCallMode mode = branch_call_mode<G, Tag, B, Ctx, Act, Map>();
        static_assert(mode != BranchCallMode::invalid,
                      "peglib: typed rule branch has no matching Reducer call or transparent form");
        if constexpr (mode == BranchCallMode::separated_list) {
            using BSeq = unwrap_outer_lexeme_t<B>;
            using Shape = SeparatedListShape<BSeq>;
            using Item = typename Shape::ItemType;
            using Suffix = typename Shape::Suffix;
            using ItemVal = node_t<Item>;
            static_assert(!std::is_void_v<ItemVal> && std::is_same_v<ItemVal, node_t<Suffix>>,
                          "peglib: separated-list item and suffix values must match");
            ItemVal first = reduce_node<Item>(cur);
            const BodyItem rep = cur.take_header(
                BodyItemKind::repetition, "peglib: separated list missing repetition header");
            const std::uint32_t count = rep.count();
            const std::size_t range_end = rep.range_end();
            std::vector<ItemVal> values;
            values.reserve(static_cast<std::size_t>(count) + 1);
            values.push_back(std::move(first));
            for (std::uint32_t i = 0; i < count; ++i) {
                const BodyItem group_item = cur.take_header(
                    BodyItemKind::group, "peglib: separated list round missing group header");
                cur.expect_pos(group_item.range_begin(), "peglib: group range_begin mismatch");
                ItemVal value = reduce_node<Suffix>(cur);
                cur.expect_pos(group_item.range_end(), "peglib: group range_end mismatch");
                values.push_back(std::move(value));
            }
            cur.expect_pos(range_end, "peglib: separated list range_end mismatch");
            return call_reduce<Tag, R>(cur.view.span(), std::move(values));
        } else {
            return TypedBranchRunner<B, mode>::template run<Tag, R>(*this, cur);
        }
    }

    template<class Tag, class R, class... Vals>
    R call_reduce(Span span, Vals&&... vals)
    {
        return TypedReduceCall<Act, Tag, R>{m_actions, span}(std::forward<Vals>(vals)...);
    }

private:
    Ctx* m_input;
    Act* m_actions;
};

template<class G, class Tag, class Ctx, class Actions>
rule_semantic_value_t<G, Tag, Actions, Ctx>
reduce_typed_entry(EntryView root_view, Ctx& input, Actions& actions)
{
    using Act = std::remove_cvref_t<Actions>;
    static_assert(TypedRuleFor<G, Tag, Act, Ctx>,
                  "peglib: rule is not typed-reducible for this Actions and input Context");
    using Map = typename InferenceData<G, Tag, Ctx, Act>::map;
    TypedValueReducer<G, Ctx, Act, Map> red{input, actions};
    return red.template reduce_rule<Tag>(root_view);
}

} // namespace peg::detail::rec
