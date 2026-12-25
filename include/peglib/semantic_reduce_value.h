// Fixed value_type Actions rule reduction, chain hooks and public custom-rule
// cursor helpers over a RecognitionTable, built on ReductionArena<V> and the
// expression/body item packing in semantic_value_items.h. Static capability
// dispatch only (no virtual calls, no per-rule temporary vectors); unbound AST
// types drive BodyItem consumption so bound_rule is never instantiated.
#pragma once

#include "peglib/semantic_value_items.h"

#include <concepts>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <type_traits>
#include <utility>

namespace peg::detail::rec
{

// Chain level body traits from the unbound rule body (left star vs right opt).
template<class LevelTag, class Body>
struct FixedChainBody
{
    static constexpr bool matched = false;
    static constexpr bool left = false;
    using ops_type = void;
};

template<class LevelTag, bool S0, class Next, bool S1, bool S2, class Ops>
struct FixedChainBody<LevelTag, seq<S0, rule_ref<Next>, star<S1, seq<S2, Ops, rule_ref<Next>>>>>
{
    static constexpr bool matched = true;
    static constexpr bool left = true;
    using ops_type = Ops;
};

template<class LevelTag, bool S0, class Next, bool S1, bool S2, class Ops>
struct FixedChainBody<LevelTag, seq<S0, rule_ref<Next>, opt<S1, seq<S2, Ops, rule_ref<LevelTag>>>>>
{
    static constexpr bool matched = true;
    static constexpr bool left = false;
    using ops_type = Ops;
};

// Fixed value_type Actions reducer sharing one arena and ActionContext across
// one top-level reduction. Rule hook precedence: enter -> reduce_custom (for
// Tags providing it) -> chain hooks (for chain rules with chain hooks) ->
// default body argument packing + reduce<Tag>.
template<class G, class Ctx, class Act>
class FixedValueReducer
{
public:
    static_assert(FixedValueActions<Act>,
                  "peglib: FixedValueReducer requires fixed value_type Actions");
    using value_type = typename Act::value_type;
    using actions_type = Act;
    using grammar_type = G;
    using input_context_type = Ctx;

    static_assert(std::default_initializable<value_type> &&
                      std::is_move_constructible_v<value_type> &&
                      std::is_move_assignable_v<value_type>,
                  "peglib: Actions::value_type must be default-constructible and movable");

    FixedValueReducer(Ctx& input, Act& actions) noexcept
        : m_actx{input}, m_actions{std::addressof(actions)}
    {}
    FixedValueReducer(const FixedValueReducer&) = delete;
    FixedValueReducer& operator=(const FixedValueReducer&) = delete;

    [[nodiscard]] ActionContext& actx() noexcept { return m_actx; }
    [[nodiscard]] Act& actions() noexcept { return *m_actions; }
    [[nodiscard]] ReductionArena<value_type>& arena() noexcept { return m_arena; }

    template<class E>
    value_type reduce_value(SemBodyCursor& cur)
    {
        using Clean = std::remove_cvref_t<E>;
        static_assert(RecognizableExpr<Clean>,
                      "peglib: unsupported expression in fixed value_type reduction");
        return FixedExprOps<Clean>::run(*this, cur);
    }

    template<class Tag>
    value_type reduce_rule(EntryView view);

    template<class Tag>
    value_type call_rule_reduce(EntryView view, std::size_t mark)
    {
        using V = value_type;
        const std::size_t count = m_arena.size() - mark;
        V* base = m_arena.data();
        V* ptr = base != nullptr ? base + mark : nullptr;
        ArgRange<V> range{ptr, count};
        if constexpr (value_reduce_fits_v<Act, Tag>) {
            return m_actions->template reduce<Tag>(m_actx, view, range);
        } else {
            if (count == 1) {
                return std::move(range[0]);
            }
            return V{};
        }
    }

private:
    template<class RootChainTag, std::size_t SubI>
    value_type chain_sub_value(EntryView child_view);

    template<class RootChainTag, std::size_t I>
    void chain_step_round(SemBodyCursor& cur, std::size_t round_end, value_type& acc);

    template<class RootChainTag, std::size_t I>
    value_type chain_level_run(EntryView level_view);

    ActionContext m_actx;
    ReductionArena<value_type> m_arena;
    Act* m_actions;
};

template<class G, class Ctx, class Act>
template<class RootChainTag, std::size_t SubI>
FixedValueReducer<G, Ctx, Act>::value_type
FixedValueReducer<G, Ctx, Act>::chain_sub_value(EntryView child_view)
{
    using Chain = RecChain<G, RootChainTag, true>;
    if constexpr (SubI == Chain::count) {
        using BaseTag = typename Chain::Base;
        if (child_view.rule() != grammar_rule_id<G, BaseTag>()) {
            throw std::logic_error{"peglib: chain base child rule mismatch"};
        }
        return reduce_rule<BaseTag>(child_view);
    } else {
        using LevelTag = rec_list_at_t<SubI, typename Chain::Levels>;
        if (child_view.rule() != grammar_rule_id<G, LevelTag>()) {
            throw std::logic_error{"peglib: chain level child rule mismatch"};
        }
        return chain_level_run<RootChainTag, SubI>(child_view);
    }
}

template<class G, class Ctx, class Act>
template<class RootChainTag, std::size_t I>
void FixedValueReducer<G, Ctx, Act>::chain_step_round(SemBodyCursor& cur,
                                                      std::size_t round_end,
                                                      value_type& acc)
{
    using V = value_type;
    using Chain = RecChain<G, RootChainTag, true>;
    using LevelTag = rec_list_at_t<I, typename Chain::Levels>;
    using CBody = FixedChainBody<LevelTag, rec_rule_body_t<G, LevelTag>>;
    using Ops = typename CBody::ops_type;

    V op = reduce_value<Ops>(cur);
    if constexpr (has_chain_pre_rhs_v<Act, LevelTag>) {
        acc = m_actions->template chain_pre_rhs<LevelTag>(m_actx, std::move(acc), op);
    }
    EntryView rhs_view = cur.take_child();
    const std::size_t rhs_tok = rhs_view.source_begin();
    V rhs = chain_sub_value<RootChainTag, (CBody::left ? I + 1 : I)>(rhs_view);
    if constexpr (has_chain_step_rhs_tok_v<Act, LevelTag>) {
        acc = m_actions->template chain_step<LevelTag>(
            m_actx, rhs_tok, std::move(acc), std::move(op), std::move(rhs));
    } else if constexpr (has_chain_step_v<Act, LevelTag>) {
        acc = m_actions->template chain_step<LevelTag>(
            m_actx, std::move(acc), std::move(op), std::move(rhs));
    }
    cur.expect_pos(round_end, "peglib: chain round body end mismatch");
}

template<class G, class Ctx, class Act>
template<class RootChainTag, std::size_t I>
FixedValueReducer<G, Ctx, Act>::value_type
FixedValueReducer<G, Ctx, Act>::chain_level_run(EntryView level_view)
{
    using V = value_type;
    using Chain = RecChain<G, RootChainTag, true>;
    static_assert(I < Chain::count, "peglib: chain level index out of range");
    using LevelTag = rec_list_at_t<I, typename Chain::Levels>;
    using CBody = FixedChainBody<LevelTag, rec_rule_body_t<G, LevelTag>>;
    static_assert(CBody::matched, "peglib: chain level body does not match chain plan");

    SemBodyCursor cur{level_view};
    if constexpr (has_chain_begin_v<Act, LevelTag>) {
        m_actions->template chain_begin<LevelTag>(m_actx);
    }
    EntryView first_child = cur.take_child();
    V acc = chain_sub_value<RootChainTag, I + 1>(first_child);

    if constexpr (CBody::left) {
        const BodyItem rep = cur.take_header(BodyItemKind::repetition,
                                             "peglib: left chain level expected repetition header");
        const std::uint32_t count = rep.count();
        const std::size_t range_end = rep.range_end();
        for (std::uint32_t i = 0; i < count; ++i) {
            const BodyItem group_item =
                cur.take_header(BodyItemKind::group, "peglib: chain round missing group header");
            cur.expect_pos(group_item.range_begin(), "peglib: group range_begin mismatch");
            chain_step_round<RootChainTag, I>(cur, group_item.range_end(), acc);
        }
        cur.expect_pos(range_end, "peglib: chain repetition range_end mismatch");
    } else {
        const BodyItem opt_item = cur.take_header(
            BodyItemKind::optional, "peglib: right chain level expected optional header");
        if (opt_item.count() > 1) {
            throw std::logic_error{"peglib: chain optional count exceeds 1"};
        }
        const std::size_t range_end = opt_item.range_end();
        if (opt_item.count() != 0) {
            chain_step_round<RootChainTag, I>(cur, range_end, acc);
        }
        cur.expect_pos(range_end, "peglib: chain optional range_end mismatch");
    }
    cur.expect_body_end();

    if constexpr (has_chain_finish_v<Act, LevelTag>) {
        return m_actions->template chain_finish<LevelTag>(m_actx, std::move(acc));
    } else {
        return acc;
    }
}

template<class G, class Ctx, class Act>
template<class Tag>
FixedValueReducer<G, Ctx, Act>::value_type
FixedValueReducer<G, Ctx, Act>::reduce_rule(EntryView view)
{
    if (!view || view.status() != MatchStatus::match) {
        throw std::logic_error{"peglib: reduction on non-matched rule entry"};
    }
    if constexpr (has_value_enter_v<Act, Tag>) {
        m_actions->template enter<Tag>(m_actx, view);
    }
    if constexpr (has_value_reduce_custom_v<Act, Tag>) {
        EntryCursor cursor{view};
        cursor.set_reducer_context(this);
        value_type out = m_actions->template reduce_custom<Tag>(m_actx, cursor, view);
        if (cursor.depth() != 1 || !cursor.at_end()) {
            throw std::logic_error{"peglib: reduce_custom cursor did not consume rule body"};
        }
        return out;
    } else if constexpr (rec_chain_v<G, Tag, true> &&
                         (has_chain_begin_v<Act, Tag> || has_chain_step_v<Act, Tag> ||
                          has_chain_step_rhs_tok_v<Act, Tag>)) {
        value_type chain_val = chain_level_run<Tag, 0>(view);
        if constexpr (value_reduce_fits_v<Act, Tag>) {
            return m_actions->template reduce<Tag>(
                m_actx, view, ArgRange<value_type>{&chain_val, 1});
        } else {
            return chain_val;
        }
    } else {
        using Body = rec_rule_body_t<G, Tag>;
        return FixedRuleBodyArgs<Body>::template run<Tag>(*this, view);
    }
}

template<class G, class Tag, class Ctx, class Actions>
typename std::remove_cvref_t<Actions>::value_type
reduce_fixed_entry(EntryView root_view, Ctx& input, Actions& actions)
{
    using Act = std::remove_cvref_t<Actions>;
    FixedValueReducer<G, Ctx, Act> red{input, actions};
    return red.template reduce_rule<Tag>(root_view);
}

} // namespace peg::detail::rec

namespace peg
{

// Helpers for fixed value_type reduce_custom hooks. reduce_cursor_child reduces
// the child rule at the cursor's current child BodyItem and advances the cursor
// past that item (like legacy fold_semantic_rule). reduce_entry_value reduces an
// explicit child EntryView without moving the cursor. Both share the active
// reducer's arena and ActionContext and restore arena height before returning.
template<class G, class Tag, class Ctx, class Actions>
typename std::remove_cvref_t<Actions>::value_type reduce_cursor_child(EntryCursor& cursor)
{
    using V = typename std::remove_cvref_t<Actions>::value_type;
    if (cursor.at_end() || cursor.item().kind() != BodyItemKind::child) {
        throw std::logic_error{"peglib: reduce_cursor_child expected child body item"};
    }
    EntryView child_view = cursor.child();
    if (child_view.rule() != grammar_rule_id<G, Tag>()) {
        throw std::logic_error{"peglib: reduce_cursor_child rule tag mismatch"};
    }
    using Red = detail::rec::FixedValueReducer<G, Ctx, std::remove_cvref_t<Actions>>;
    auto* red = static_cast<Red*>(cursor.reducer_context());
    if (red == nullptr) {
        throw std::logic_error{"peglib: EntryCursor is not attached to a reducer"};
    }
    V out = red->template reduce_rule<Tag>(child_view);
    cursor.next();
    return out;
}

template<class G, class Tag, class Ctx, class Actions>
typename std::remove_cvref_t<Actions>::value_type reduce_entry_value(EntryCursor& cursor,
                                                                     EntryView child_view)
{
    using V = typename std::remove_cvref_t<Actions>::value_type;
    if (!child_view || child_view.rule() != grammar_rule_id<G, Tag>()) {
        throw std::logic_error{"peglib: reduce_entry_value rule tag mismatch"};
    }
    using Red = detail::rec::FixedValueReducer<G, Ctx, std::remove_cvref_t<Actions>>;
    auto* red = static_cast<Red*>(cursor.reducer_context());
    if (red == nullptr) {
        throw std::logic_error{"peglib: EntryCursor is not attached to a reducer"};
    }
    return red->template reduce_rule<Tag>(child_view);
}

} // namespace peg
