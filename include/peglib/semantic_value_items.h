// Expression-level BodyItem consumption and argument packing for fixed
// value_type Actions reduction. Consumes BodyItems according to unbound AST
// types and produces V values or arena-backed argument ranges. Only
// forward-declares FixedValueReducer: all helper bodies use dependent Red
// template parameters and instantiate after FixedValueReducer is complete.
#pragma once

#include "peglib/rule_plan.h"
#include "peglib/semantic_actions.h"

#include <cstddef>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg::detail::rec
{

template<std::size_t I, class... Ts>
struct RecListAtImpl;
template<class T, class... Ts>
struct RecListAtImpl<0, T, Ts...>
{
    using type = T;
};
template<std::size_t I, class T, class... Ts>
struct RecListAtImpl<I, T, Ts...>
{
    using type = typename RecListAtImpl<I - 1, Ts...>::type;
};
template<std::size_t I, class List>
struct RecListAt;
template<std::size_t I, class... Ts>
struct RecListAt<I, typelist<Ts...>>
{
    using type = typename RecListAtImpl<I, Ts...>::type;
};
template<std::size_t I, class List>
using rec_list_at_t = typename RecListAt<I, List>::type;

// Whether an unbound expression contributes a value argument in an enclosing
// fixed value_type sequence: rule references and value leaves contribute one
// value; void leaves, predicates and cut contribute none; containers combine
// their children's property. Control headers of void containers still occupy
// BodyItems and are consumed by reduce_value even when false here.
template<class E>
struct FixedProduces
{
    static constexpr bool value = false;
};

template<class Tag>
struct FixedProduces<rule_ref<Tag>>
{
    static constexpr bool value = true;
};
template<class E>
struct FixedProduces<tok_t<E>>
{
    static constexpr bool value = true;
};
template<std::size_t N>
struct FixedProduces<tok_lit_t<N>>
{
    static constexpr bool value = true;
};
template<class F>
struct FixedProduces<matcher_t<F>>
{
    static constexpr bool value = true;
};

template<bool Skip, class... A>
struct FixedProduces<seq<Skip, A...>>
{
    static constexpr bool value = (FixedProduces<A>::value || ...);
};
template<class... A>
struct FixedProduces<alt<A...>>
{
    static constexpr bool value = (FixedProduces<A>::value && ...);
};

template<bool Skip, class A>
struct FixedProduces<star<Skip, A>> : FixedProduces<A>
{};
template<bool Skip, class A>
struct FixedProduces<plus<Skip, A>> : FixedProduces<A>
{};
template<bool Skip, class A>
struct FixedProduces<times<Skip, A>> : FixedProduces<A>
{};
template<bool Skip, class A>
struct FixedProduces<opt<Skip, A>> : FixedProduces<A>
{};
template<class A>
struct FixedProduces<lexeme<A>> : FixedProduces<A>
{};
template<class A>
struct FixedProduces<commit<A>> : FixedProduces<A>
{};
template<class A>
struct FixedProduces<attempt<A>> : FixedProduces<A>
{};

template<class E>
inline constexpr bool fixed_produces_value_v = FixedProduces<std::remove_cvref_t<E>>::value;

template<class E>
consteval bool fixed_sep_list()
{
    using Clean = std::remove_cvref_t<E>;
    if constexpr (rec_separated_list_v<Clean>) {
        return fixed_produces_value_v<typename SeparatedListShape<Clean>::ItemType>;
    } else {
        return false;
    }
}

template<class G, class Ctx, class Act>
class FixedValueReducer;
template<class E>
struct FixedExprOps;
template<class B>
struct FixedRuleBodyArgs;

template<class V>
class ArenaFrameGuard
{
public:
    explicit ArenaFrameGuard(ReductionArena<V>& arena) noexcept
        : m_arena{arena}, m_mark{arena.size()}
    {}
    ArenaFrameGuard(const ArenaFrameGuard&) = delete;
    ArenaFrameGuard& operator=(const ArenaFrameGuard&) = delete;

    [[nodiscard]] std::size_t mark() const noexcept { return m_mark; }

    void release() noexcept
    {
        m_active = false;
        m_arena.pop_to(m_mark);
    }

    ~ArenaFrameGuard() noexcept
    {
        if (m_active) {
            m_arena.pop_to(m_mark);
        }
    }

private:
    ReductionArena<V>& m_arena;
    std::size_t m_mark;
    bool m_active = true;
};

template<class Red>
typename Red::value_type make_fixed_list(Red& red, std::size_t mark, std::size_t count)
{
    using V = typename Red::value_type;
    V* base = red.arena().data();
    V* ptr = base != nullptr ? base + mark : nullptr;
    ArgRange<V> range{ptr, count};
    if constexpr (has_value_make_list_v<typename Red::actions_type>) {
        return red.actions().make_list(red.actx(), range);
    } else {
        return V{};
    }
}

template<class E, class Red>
void push_fixed_child_if_value(Red& red, SemBodyCursor& cur)
{
    if constexpr (fixed_produces_value_v<E>) {
        red.arena().push(red.template reduce_value<E>(cur));
    } else {
        (void)red.template reduce_value<E>(cur);
    }
}

// Appends the flat item values of a separated list (Item then each round's
// item from Suffix) onto the arena without a wrapping make_list call.
template<class Shape, class Red>
void push_separated_list_items(Red& red, SemBodyCursor& cur)
{
    using Item = typename Shape::ItemType;
    using Suffix = typename Shape::Suffix;
    red.arena().push(red.template reduce_value<Item>(cur));
    const BodyItem rep = cur.take_header(BodyItemKind::repetition,
                                         "peglib: separated list missing repetition header");
    const std::uint32_t count = rep.count();
    const std::size_t range_end = rep.range_end();
    for (std::uint32_t i = 0; i < count; ++i) {
        const BodyItem group_item = cur.take_header(
            BodyItemKind::group, "peglib: separated list round missing group header");
        cur.expect_pos(group_item.range_begin(), "peglib: group range_begin mismatch");
        red.arena().push(red.template reduce_value<Suffix>(cur));
        cur.expect_pos(group_item.range_end(), "peglib: group range_end mismatch");
    }
    cur.expect_pos(range_end, "peglib: separated list range_end mismatch");
}

template<std::size_t Lo, std::size_t Hi, class List, bool Many = (Hi - Lo > 1)>
struct FixedAltRange;

template<std::size_t I, std::size_t Hi, class... A>
struct FixedAltRange<I, Hi, typelist<A...>, false>
{
    using Branch = rec_list_at_t<I, typelist<A...>>;

    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur, std::size_t)
    {
        return red.template reduce_value<Branch>(cur);
    }
};

template<std::size_t Lo, std::size_t Hi, class... A>
struct FixedAltRange<Lo, Hi, typelist<A...>, true>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur, std::size_t winner)
    {
        constexpr std::size_t mid = (Lo + Hi) / 2;
        if (winner < mid) {
            return FixedAltRange<Lo, mid, typelist<A...>>::run(red, cur, winner);
        } else {
            return FixedAltRange<mid, Hi, typelist<A...>>::run(red, cur, winner);
        }
    }
};

template<class Kid>
struct FixedRepNode
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        using V = typename Red::value_type;
        const BodyItem head_item = cur.take_header(BodyItemKind::repetition,
                                                   "peglib: repetition expected repetition header");
        const std::uint32_t count = head_item.count();
        const std::size_t range_end = head_item.range_end();
        if constexpr (!fixed_produces_value_v<Kid>) {
            if constexpr (body_item_shape_v<Kid> != BodyItemShapeKind::zero) {
                for (std::uint32_t i = 0; i < count; ++i) {
                    if constexpr (body_item_shape_v<Kid> == BodyItemShapeKind::variable) {
                        const BodyItem group_item = cur.take_header(
                            BodyItemKind::group, "peglib: variable round missing group header");
                        cur.expect_pos(group_item.range_begin(),
                                       "peglib: group range_begin mismatch");
                        (void)red.template reduce_value<Kid>(cur);
                        cur.expect_pos(group_item.range_end(), "peglib: group range_end mismatch");
                    } else {
                        (void)red.template reduce_value<Kid>(cur);
                    }
                }
            }
            cur.expect_pos(range_end, "peglib: repetition range_end mismatch");
            return V{};
        } else {
            ArenaFrameGuard<V> guard{red.arena()};
            for (std::uint32_t i = 0; i < count; ++i) {
                if constexpr (body_item_shape_v<Kid> == BodyItemShapeKind::variable) {
                    const BodyItem group_item = cur.take_header(
                        BodyItemKind::group, "peglib: variable round missing group header");
                    cur.expect_pos(group_item.range_begin(), "peglib: group range_begin mismatch");
                    red.arena().push(red.template reduce_value<Kid>(cur));
                    cur.expect_pos(group_item.range_end(), "peglib: group range_end mismatch");
                } else {
                    red.arena().push(red.template reduce_value<Kid>(cur));
                }
            }
            cur.expect_pos(range_end, "peglib: repetition range_end mismatch");
            V result = make_fixed_list(red, guard.mark(), count);
            guard.release();
            return result;
        }
    }
};

template<class E>
struct FixedExprOps
{
    static_assert(ValueLeafExpr<E> || VoidLeafExpr<E> || PredicateExpr<E> || CutExpr<E>,
                  "peglib: unsupported leaf type in FixedExprOps");

    template<class Red>
    static typename Red::value_type run(Red& red, [[maybe_unused]] SemBodyCursor& cur)
    {
        using V = typename Red::value_type;
        if constexpr (ValueLeafExpr<E>) {
            const Span sp = cur.take_leaf();
            if constexpr (has_value_leaf_v<typename Red::actions_type, E>) {
                return red.actions().template leaf<E>(red.actx(), sp);
            } else {
                return V{};
            }
        } else {
            return V{};
        }
    }
};

template<class Tag>
struct FixedExprOps<rule_ref<Tag>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        EntryView child_view = cur.take_child();
        if (child_view.rule() != grammar_rule_id<typename Red::grammar_type, Tag>()) {
            throw std::logic_error{"peglib: child entry rule does not match rule_ref"};
        }
        return red.template reduce_rule<Tag>(child_view);
    }
};

template<bool Skip, class... A>
struct FixedExprOps<seq<Skip, A...>>
{
    using E = seq<Skip, A...>;

    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        using V = typename Red::value_type;
        if constexpr (!fixed_produces_value_v<E>) {
            (consume_child<A>(red, cur), ...);
            return V{};
        } else {
            if constexpr (fixed_sep_list<E>()) {
                using Shape = SeparatedListShape<E>;
                ArenaFrameGuard<V> guard{red.arena()};
                push_separated_list_items<Shape>(red, cur);
                V result = make_fixed_list(red, guard.mark(), red.arena().size() - guard.mark());
                guard.release();
                return result;
            } else {
                ArenaFrameGuard<V> guard{red.arena()};
                (push_fixed_child_if_value<A>(red, cur), ...);
                const std::size_t n = red.arena().size() - guard.mark();
                if (n == 1) {
                    V result = std::move(red.arena()[guard.mark()]);
                    guard.release();
                    return result;
                } else {
                    V result = make_fixed_list(red, guard.mark(), n);
                    guard.release();
                    return result;
                }
            }
        }
    }

private:
    template<class A, class Red>
    static void consume_child(Red& red, SemBodyCursor& cur)
    {
        (void)red.template reduce_value<A>(cur);
    }
};

template<class... A>
struct FixedExprOps<alt<A...>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        using V = typename Red::value_type;
        const BodyItem head_item =
            cur.take_header(BodyItemKind::choice, "peglib: alt expected choice header");
        const std::size_t winner = head_item.winner();
        const std::size_t branch_end = head_item.branch_end();
        if (winner >= sizeof...(A)) {
            throw std::logic_error{"peglib: alt choice winner out of range"};
        }
        V result = FixedAltRange<0, sizeof...(A), typelist<A...>>::run(red, cur, winner);
        cur.expect_pos(branch_end, "peglib: alt branch range end mismatch");
        return result;
    }
};

template<bool Skip, class A>
struct FixedExprOps<star<Skip, A>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        return FixedRepNode<A>::run(red, cur);
    }
};

template<bool Skip, class A>
struct FixedExprOps<plus<Skip, A>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        return FixedRepNode<A>::run(red, cur);
    }
};

template<bool Skip, class A>
struct FixedExprOps<times<Skip, A>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        return FixedRepNode<A>::run(red, cur);
    }
};

template<bool Skip, class A>
struct FixedExprOps<opt<Skip, A>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        using V = typename Red::value_type;
        using Act = typename Red::actions_type;
        const BodyItem head_item =
            cur.take_header(BodyItemKind::optional, "peglib: optional expected optional header");
        if (head_item.count() > 1) {
            throw std::logic_error{"peglib: optional count exceeds 1"};
        }
        const bool present = head_item.count() != 0;
        const std::size_t range_end = head_item.range_end();
        if (!present) {
            cur.expect_pos(range_end, "peglib: optional range_end mismatch");
            if constexpr (fixed_produces_value_v<A> && has_value_make_optional_v<Act>) {
                return red.actions().make_optional(red.actx(), V{}, false);
            } else {
                return V{};
            }
        } else {
            V inner = red.template reduce_value<A>(cur);
            cur.expect_pos(range_end, "peglib: optional range_end mismatch");
            if constexpr (fixed_produces_value_v<A> && has_value_make_optional_v<Act>) {
                return red.actions().make_optional(red.actx(), std::move(inner), true);
            } else if constexpr (fixed_produces_value_v<A>) {
                return inner;
            } else {
                return V{};
            }
        }
    }
};

template<class A>
struct FixedExprOps<lexeme<A>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        return red.template reduce_value<A>(cur);
    }
};

template<class A>
struct FixedExprOps<commit<A>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        return red.template reduce_value<A>(cur);
    }
};

template<class A>
struct FixedExprOps<attempt<A>>
{
    template<class Red>
    static typename Red::value_type run(Red& red, SemBodyCursor& cur)
    {
        return red.template reduce_value<A>(cur);
    }
};

// Rule default-body argument packing matching sem_rule_body_values: separated
// list -> flat item values; seq -> one value per producing direct child; other
// bodies -> one value (if producing) or zero values. Consumption of the rule
// body is checked before invoking the rule's reduce hook.
template<class B>
struct FixedRuleBodyArgs
{
    template<class Tag, class Red>
    static typename Red::value_type run(Red& red, EntryView view)
    {
        using V = typename Red::value_type;
        SemBodyCursor cur{view};
        ArenaFrameGuard<V> guard{red.arena()};
        if constexpr (fixed_produces_value_v<B>) {
            red.arena().push(red.template reduce_value<B>(cur));
        } else {
            (void)red.template reduce_value<B>(cur);
        }
        cur.expect_body_end();
        V result = red.template call_rule_reduce<Tag>(view, guard.mark());
        guard.release();
        return result;
    }
};

template<class A>
struct FixedRuleBodyArgs<lexeme<A>>
{
    template<class Tag, class Red>
    static typename Red::value_type run(Red& red, EntryView view)
    {
        return FixedRuleBodyArgs<A>::template run<Tag>(red, view);
    }
};

template<bool Skip, class... A>
struct FixedRuleBodyArgs<seq<Skip, A...>>
{
    using E = seq<Skip, A...>;

    template<class Tag, class Red>
    static typename Red::value_type run(Red& red, EntryView view)
    {
        using V = typename Red::value_type;
        SemBodyCursor cur{view};
        ArenaFrameGuard<V> guard{red.arena()};
        if constexpr (fixed_sep_list<E>()) {
            using Shape = SeparatedListShape<E>;
            push_separated_list_items<Shape>(red, cur);
        } else {
            (push_fixed_child_if_value<A>(red, cur), ...);
        }
        cur.expect_body_end();
        V result = red.template call_rule_reduce<Tag>(view, guard.mark());
        guard.release();
        return result;
    }
};

} // namespace peg::detail::rec
