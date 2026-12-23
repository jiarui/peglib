// The sparse capture executor's semantic-event fold. A forward-only event
// cursor rebuilds the same typed values as the TreeNode fold in fold.h.
#pragma once
#include "peglib/fold.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{
namespace detail
{

// What a sequence, a transparent rule or a void expression records: nothing.
// The fold goes by the static types, so it needs no marker for them. What
// has a value records one event:
//
//   EventKind::leaf        a value leaf: its source range
//   EventKind::rule        a rule with an action: its range, then its body's
//   EventKind::choice      an alternation with a value: the winner, then the
//                          winning branch's
//   EventKind::repetition  *, +, n* or ? over a value: the count, then the
//                          iterations', in order
//
// An event that heads others is written before them, so its subtree_end is
// patched once they are. After folding what an event heads, the cursor is
// where the event says it ends: that is asserted, which is what catches a
// recognition plan and a fold plan that disagree. The assertions are a debug
// build's; the values they read are [[maybe_unused]] in a release one.
enum class EventKind : std::uint32_t
{
    leaf,
    rule,
    choice,
    repetition
};

struct SemanticEvent
{
    std::size_t source_start;
    std::size_t source_end;
    std::uint32_t kind;
    std::uint32_t flags; // 0: recovery is not supported on this path
    std::uint32_t subtree_end;
    std::uint32_t auxiliary; // the choice's winner, or the repetition's count
};

// Whether the cursor's assertions are in this build, and the assertion
// itself.
inline constexpr bool event_fold_checks =
#if defined(NDEBUG)
    false;
#else
    true;
#endif

#if defined(NDEBUG)
#define PEGLIB_DETAIL_EVENT_CHECK(condition) static_cast<void>(0)
#else
#define PEGLIB_DETAIL_EVENT_CHECK(condition) assert(condition)
#endif

// A reader's place in a sparse log. Forward only, one event at a time. The
// log keeps its events in blocks (Log::block_size of them); the cursor holds
// the one it is in.
template<class Log>
class EventCursor
{
public:
    explicit EventCursor(const Log& log) noexcept
        : m_log{&log}, m_block{log.size() != 0 ? log.block_at(0) : nullptr}
    {}

    [[nodiscard]] const SemanticEvent& operator*() const noexcept
    {
        return m_block[m_index & block_mask];
    }
    EventCursor& operator++() noexcept
    {
        ++m_index;
        if ((m_index & block_mask) == 0 && m_index < m_log->size()) {
            m_block = m_log->block_at(m_index);
        }
        return *this;
    }
    [[nodiscard]] std::uint32_t index() const noexcept { return m_index; }

private:
    static constexpr std::uint32_t block_mask = static_cast<std::uint32_t>(Log::block_size - 1);

    const Log* m_log;
    const SemanticEvent* m_block;
    std::uint32_t m_index = 0;
};

// What the fold of a value leaf reads of its event. Built-in leaves take it
// through node_deref, like a capture view; one with a TreeNode* fold has no
// adapter here, as it has none in capture.
struct EventLeaf
{
    std::size_t start;
    std::size_t end;
};

template<class G, class Tag, class Ctx>
auto fold_rule_events(Ctx& ctx, auto& cursor);

// A rule whose events a plan of the executor (capture.h) wrote in place of
// its body's. There is none here: capture.h names the rules it has a plan
// for, and folds their events itself.
template<class G, class Tag, class Ctx, class = void>
struct rule_event_plan
{
    static constexpr bool value = false;
};

template<class E, class Ctx>
struct event_folder
{
    static_assert(std::is_void_v<expr_result_t<Ctx, E>>,
                  "peglib: an expression type with a non-void result must be one of the "
                  "library's containers, a value leaf with a static fold(), or a rule");
};

// The value E's events record, for expression E.
template<class E, class Ctx>
expr_result_t<Ctx, E> fold_event(Ctx& ctx, auto& cursor)
{
    if constexpr (std::is_void_v<expr_result_t<Ctx, E>>) {
        return;
    } else if constexpr (requires {
                          E::template fold<Ctx>(ctx, std::declval<const EventLeaf&>());
                          }) {
        const auto& event = *cursor;
        PEGLIB_DETAIL_EVENT_CHECK(event.kind == static_cast<std::uint32_t>(EventKind::leaf));
        ++cursor;
        return E::template fold<Ctx>(ctx, EventLeaf{event.source_start, event.source_end});
    } else {
        return event_folder<E, Ctx>::run(ctx, cursor);
    }
}

// A sequence: its producing children, left to right, from the one cursor. A
// braced initializer list evaluates its elements in that order.
template<class Ctx, class Producers>
struct fold_event_seq
{
    static_assert(std::is_void_v<Producers>,
                  "peglib: internal: a sequence with a void result is never folded");
};

template<class Ctx, class E>
struct fold_event_seq<Ctx, typelist<E>>
{
    using Result = expr_result_t<Ctx, E>;

    static Result run(Ctx& ctx, auto& cursor) { return fold_event<E>(ctx, cursor); }
};

template<class Ctx, class E, class F, class... Rest>
struct fold_event_seq<Ctx, typelist<E, F, Rest...>>
{
    using Result =
        std::tuple<expr_result_t<Ctx, E>, expr_result_t<Ctx, F>, expr_result_t<Ctx, Rest>...>;

    static Result run(Ctx& ctx, auto& cursor)
    {
        return Result{fold_event<E>(ctx, cursor), fold_event<F>(ctx, cursor),
                      fold_event<Rest>(ctx, cursor)...};
    }
};

// The winning branch, by the index the event carries. As fold_alt_range: the
// index is narrowed by halves.
template<std::size_t I, class... A, class Ctx>
auto fold_event_branch(Ctx& ctx, auto& cursor)
{
    return fold_event<child_type_t<I, child_list<A...>>>(ctx, cursor);
}

template<std::size_t Lo, std::size_t Hi, class... A, class Ctx>
auto fold_event_range(Ctx& ctx, auto& cursor, std::size_t winner)
{
    if constexpr (Hi - Lo == 1) {
        return fold_event_branch<Lo, A...>(ctx, cursor);
    } else {
        constexpr std::size_t mid = (Lo + Hi) / 2;
        if (winner < mid) {
            return fold_event_range<Lo, mid, A...>(ctx, cursor, winner);
        } else {
            return fold_event_range<mid, Hi, A...>(ctx, cursor, winner);
        }
    }
}

// *, + and n*: as many children as the event counts, in order.
template<class A, class Ctx>
auto fold_event_rep(Ctx& ctx, auto& cursor, std::size_t extra_capacity = 0)
{
    using R = expr_result_t<Ctx, A>;
    const auto& event = *cursor;
    const auto count = event.auxiliary;
    [[maybe_unused]] const auto end = event.subtree_end;
    PEGLIB_DETAIL_EVENT_CHECK(event.kind == static_cast<std::uint32_t>(EventKind::repetition));
    ++cursor;
    std::vector<R> out;
    out.reserve(static_cast<std::size_t>(count) + extra_capacity);
    for (std::uint32_t iteration = 0; iteration < count; ++iteration) {
        out.push_back(fold_event<A>(ctx, cursor));
    }
    PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
    return out;
}

template<class E, class Ctx>
auto fold_event_separated_list_args(Ctx& ctx, auto& cursor)
{
    using Shape = SeparatedListShape<E>;
    using Item = typename Shape::ItemType;
    using Suffix = typename Shape::Suffix;
    using R = expr_result_t<Ctx, Item>;
    return std::tuple<R, std::vector<R>>{fold_event<Item>(ctx, cursor),
                                        fold_event_rep<Suffix>(ctx, cursor, 1)};
}

// The one-argument action form consumes the final list directly. The first
// value stays local until the repetition count is known, so the vector is
// allocated once at its final capacity and no head insertion is needed.
template<class E, class Ctx>
auto fold_event_separated_list(Ctx& ctx, auto& cursor)
{
    using Shape = SeparatedListShape<E>;
    using Item = typename Shape::ItemType;
    using Suffix = typename Shape::Suffix;
    using R = expr_result_t<Ctx, Item>;
    auto first = fold_event<Item>(ctx, cursor);
    const auto& event = *cursor;
    const auto count = event.auxiliary;
    [[maybe_unused]] const auto end = event.subtree_end;
    PEGLIB_DETAIL_EVENT_CHECK(event.kind == static_cast<std::uint32_t>(EventKind::repetition));
    ++cursor;
    std::vector<R> out;
    out.reserve(static_cast<std::size_t>(count) + 1);
    out.push_back(std::move(first));
    for (std::uint32_t iteration = 0; iteration < count; ++iteration) {
        out.push_back(fold_event<Suffix>(ctx, cursor));
    }
    PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
    return out;
}

template<class Ctx, class Producers>
struct fold_event_values;

template<class Ctx, class E>
struct fold_event_values<Ctx, typelist<E>>
{
    template<class K>
    static decltype(auto) run(Ctx& ctx, auto& cursor, K&& k)
    {
        auto value = fold_event<E>(ctx, cursor);
        return k(std::move(value));
    }
};

template<class Ctx, class E, class F, class... Rest>
struct fold_event_values<Ctx, typelist<E, F, Rest...>>
{
    template<class K>
    static decltype(auto) run(Ctx& ctx, auto& cursor, K&& k)
    {
        auto value = fold_event<E>(ctx, cursor);
        return fold_event_values<Ctx, typelist<F, Rest...>>::run(
            ctx, cursor, [&](auto&&... values) -> decltype(auto) {
                return k(std::move(value), std::forward<decltype(values)>(values)...);
            });
    }
};

template<class E, class Ctx>
struct DirectEventSequenceFold : std::false_type
{};

template<bool Skip, class... A, class Ctx>
struct DirectEventSequenceFold<seq<Skip, A...>, Ctx>
{
    using Sequence = seq<Skip, A...>;
    using Producers = typename node_children<Ctx, typelist<>, A...>::type;

    static constexpr bool value =
        SeparatedListFold<Sequence, Ctx>::value || Producers::size >= 2;

    template<class K>
    static decltype(auto) run(Ctx& ctx, auto& cursor, K&& k)
    {
        if constexpr (SeparatedListFold<Sequence, Ctx>::value) {
            using Shape = SeparatedListShape<Sequence>;
            auto first = fold_event<typename Shape::ItemType>(ctx, cursor);
            auto rest = fold_event_rep<typename Shape::Suffix>(ctx, cursor, 1);
            return k(std::move(first), std::move(rest));
        } else {
            return fold_event_values<Ctx, Producers>::run(ctx, cursor, std::forward<K>(k));
        }
    }
};

template<bool Skip, class... A, class Ctx>
struct event_folder<seq<Skip, A...>, Ctx>
{
    static expr_result_t<Ctx, seq<Skip, A...>> run(Ctx& ctx, auto& cursor)
    {
        using Producers = typename node_children<Ctx, typelist<>, A...>::type;
        using Sequence = seq<Skip, A...>;
        if constexpr (SeparatedListFold<Sequence, Ctx>::value) {
            return fold_event_separated_list_args<Sequence>(ctx, cursor);
        } else {
            return fold_event_seq<Ctx, Producers>::run(ctx, cursor);
        }
    }
};

template<class... A, class Ctx>
struct event_folder<alt<A...>, Ctx>
{
    static expr_result_t<Ctx, alt<A...>> run(Ctx& ctx, auto& cursor)
    {
        const auto& event = *cursor;
        const auto winner = static_cast<std::size_t>(event.auxiliary);
        [[maybe_unused]] const auto end = event.subtree_end;
        PEGLIB_DETAIL_EVENT_CHECK(event.kind == static_cast<std::uint32_t>(EventKind::choice) &&
                                  winner < sizeof...(A));
        ++cursor;
        auto result = fold_event_range<0, sizeof...(A), A...>(ctx, cursor, winner);
        PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
        return result;
    }
};

template<bool Skip, class A, class Ctx>
struct event_folder<star<Skip, A>, Ctx>
{
    static expr_result_t<Ctx, star<Skip, A>> run(Ctx& ctx, auto& cursor)
    {
        return fold_event_rep<A>(ctx, cursor);
    }
};

template<bool Skip, class A, class Ctx>
struct event_folder<plus<Skip, A>, Ctx>
{
    static expr_result_t<Ctx, plus<Skip, A>> run(Ctx& ctx, auto& cursor)
    {
        return fold_event_rep<A>(ctx, cursor);
    }
};

template<bool Skip, class A, class Ctx>
struct event_folder<times<Skip, A>, Ctx>
{
    static expr_result_t<Ctx, times<Skip, A>> run(Ctx& ctx, auto& cursor)
    {
        return fold_event_rep<A>(ctx, cursor);
    }
};

// -e: no iteration, or exactly the one.
template<bool Skip, class A, class Ctx>
struct event_folder<opt<Skip, A>, Ctx>
{
    static expr_result_t<Ctx, opt<Skip, A>> run(Ctx& ctx, auto& cursor)
    {
        const auto& event = *cursor;
        [[maybe_unused]] const auto end = event.subtree_end;
        PEGLIB_DETAIL_EVENT_CHECK(event.kind ==
                                      static_cast<std::uint32_t>(EventKind::repetition) &&
                                  event.auxiliary <= 1);
        const bool present = event.auxiliary != 0;
        ++cursor;
        if (!present) {
            PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
            return std::nullopt;
        }
        auto value = fold_event<A>(ctx, cursor);
        PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
        return std::move(value);
    }
};

template<class A, class Ctx>
struct event_folder<commit<A>, Ctx>
{
    static expr_result_t<Ctx, A> run(Ctx& ctx, auto& cursor)
    {
        return fold_event<A>(ctx, cursor);
    }
};

template<class A, class Ctx>
struct event_folder<attempt<A>, Ctx>
{
    static expr_result_t<Ctx, A> run(Ctx& ctx, auto& cursor)
    {
        return fold_event<A>(ctx, cursor);
    }
};

template<class G, class Tag, bool Skip, class Ctx>
struct event_folder<bound_rule<G, Tag, Skip>, Ctx>
{
    static expr_result_t<Ctx, bound_rule<G, Tag, Skip>> run(Ctx& ctx, auto& cursor)
    {
        return fold_rule_events<G, Tag, Ctx>(ctx, cursor);
    }
};

// A rule's value from its events. A rule with an action has one of its own,
// ahead of its body's: the action runs once the body is folded, with the
// range the event carries. A rule without an action is transparent (no
// event, its body's value), and yields a default-constructed value for a
// void body, which records nothing either.
template<class G, class Tag, class Ctx>
auto fold_rule_events(Ctx& ctx, auto& cursor)
{
    // The body as bound with skipping on, as in fold_rule: a rule's events
    // do not depend on the skip mode.
    using Body = bind_t<G, decltype(Tag::template body<G>())>;
    using BodyResult = expr_result_t<Ctx, Body>;
    using Result = rule_result<typename G::node_type, Tag>;

    if constexpr (!Tag::template has_action<G>()) {
        if constexpr (std::is_void_v<BodyResult>) {
            static_assert(std::is_default_constructible_v<Result>,
                          "peglib: a rule without ACT whose body is void yields a default-"
                          "constructed result type");
            return Result{};
        } else {
            return fold_event<Body>(ctx, cursor);
        }
    } else if constexpr (!action_fits<G, Tag, Ctx>()) {
        // rule_entity has reported the mismatch; the action is left uncalled
        // rather than called wrongly too.
        return action_mismatch<Result>();
    } else {
        const auto& event = *cursor;
        [[maybe_unused]] const auto end = event.subtree_end;
        PEGLIB_DETAIL_EVENT_CHECK(event.kind == static_cast<std::uint32_t>(EventKind::rule));
        const Span span{event.source_start, event.source_end};
        ++cursor;
        constexpr auto act = Tag::template action<G>();
        if constexpr (direct_separated_list_action<G, Tag, Ctx>()) {
            auto values = fold_event_separated_list<Body>(ctx, cursor);
            PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
            return invoke_action<Result>(act, ctx, span, std::move(values));
        } else if constexpr (rule_event_plan<G, Tag, Ctx>::value) {
            // Once an action that only throws is inlined into the fold, MSVC
            // reports whatever follows the call as unreachable code (C4702,
            // an error under /WX): the call is the last statement.
            return rule_event_plan<G, Tag, Ctx>::fold(ctx, cursor, span, end);
        } else if constexpr (DirectEventSequenceFold<Body, Ctx>::value && is_tuple_v<BodyResult>) {
            return DirectEventSequenceFold<Body, Ctx>::run(
                ctx, cursor, [&](auto&&... values) -> Result {
                    PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
                    return invoke_action<Result>(act, ctx, span,
                                                 std::forward<decltype(values)>(values)...);
                });
        } else if constexpr (std::is_void_v<BodyResult>) {
            PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
            return invoke_action<Result>(act, ctx, span);
        } else {
            auto value = fold_event<Body>(ctx, cursor);
            PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
            // A tuple result is one argument per element, anything else one.
            if constexpr (is_tuple_v<BodyResult>) {
                return std::apply(
                    [&](auto&&... v) {
                        return invoke_action<Result>(act, ctx, span,
                                                     std::forward<decltype(v)>(v)...);
                    },
                    std::move(value));
            } else {
                return invoke_action<Result>(act, ctx, span, std::move(value));
            }
        }
    }
}

// A parse's value: the events of the rule from the first to `end`, which is
// what the recognition left after them.
//
// A release build returns the fold's call as its one statement. Once an
// action that only throws is inlined into it, MSVC reports whatever follows
// the call as unreachable code (C4702, an error under /WX); a debug build
// does not inline, and asserts that the cursor came to `end`.
template<class G, class Tag, class Ctx, class Log>
auto fold_events(Ctx& ctx, const Log& log, [[maybe_unused]] std::uint32_t end)
{
    EventCursor cursor{log};
    if constexpr (event_fold_checks) {
        auto value = fold_rule_events<G, Tag, Ctx>(ctx, cursor);
        assert(cursor.index() == end);
        return value;
    } else {
        return fold_rule_events<G, Tag, Ctx>(ctx, cursor);
    }
}

} // namespace detail
} // namespace peg
