// The value side: the static fold behind parse_ast and parse_ast_capture.
//
// TreeNodes and capture views expose the same span, flags, branch winner and
// child access; node_deref adapts their pointer/value child representations.
// Existing custom value leaves keep their TreeNode* fold signature.
//
// The parse builds pure structure: value nodes for expressions with non-void
// results, plus diagnostic-only nodes that preserve recoveries through void
// rules. No values are stored on nodes. The fold walks the final tree once,
// skips diagnostic-only nodes in sequences, and rebuilds typed values using
// the same static result types as the parse. A value is moved up into its
// parent's action; move-only results compose. The fold only sees the final
// tree, so actions of backtracked matches never run.
//
//   fold_expr<E>(ctx, node)          the value E recorded in its node
//   fold_rule<G, Tag>(ctx, node)     a rule: its ACT over its body's value
//
// The event fold, at the end of this file, reads what the sparse executor
// records instead of a graph (capture.h): a forward-only log of semantic
// events, consumed by a cursor under the same static types.
//
//   fold_event<E>(ctx, cursor)       the value E's events record
//   fold_rule_events<G, Tag>(ctx, cursor)
//                                    a rule: its ACT over its body's value
//   fold_events<G, Tag>(ctx, log, end)
//                                    a parse: the rule's events, all of them
//
// Everything is dispatched on types. There is no std::function and no
// producer pointer: a rule's action is the static constexpr member its tag
// names.
#pragma once
#include "peglib/expr.h"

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

template<class G, class Tag, class Ctx>
auto fold_rule(Ctx& ctx, const auto& node);

// Declared before the helpers that call it: its arguments (a Context, a node)
// live in namespace peg, so argument-dependent lookup does not reach into
// this namespace for it.
template<class E, class Ctx>
expr_result_t<Ctx, E> fold_expr(Ctx& ctx, const auto& node);

// Calls the action in the first of its three forms that fits (the forms are
// listed at action_matches, in expr.h).
template<class R, class Act, class Ctx, class... A>
R invoke_action(const Act& act, Ctx& ctx, Span sp, A&&... a)
{
    if constexpr (std::is_invocable_r_v<R, const Act&, Ctx&, Span, A...>) {
        return act(ctx, sp, std::forward<A>(a)...);
    } else if constexpr (std::is_invocable_r_v<R, const Act&, Span, A...>) {
        return act(sp, std::forward<A>(a)...);
    } else {
        return act(std::forward<A>(a)...);
    }
}

// Declared, never defined: a fold reaching it would be one that passed
// rule_entity's check with an action that does not fit, which cannot happen.
template<class R>
R action_mismatch();

// A rule's value from its node.
//
// The node a rule reference sees is the rule's own node (it carries the
// rule's number), with the body's node as its single child. A left-recursive
// rule is the one exception: while it grows, references to it receive the
// previous iteration's seed, which is that iteration's body node as is. The
// tag tells the two shapes apart, and both fold to the right value.
//
// A recovered match is a marker node: the result type's default value, and no
// action (PEG_RECOVER therefore needs a default-constructible result type).
// A rule without an action is transparent: its value is its body's, or the
// default value for a void body.
template<class G, class Tag, class Ctx>
auto fold_rule(Ctx& ctx, const auto& node)
{
    // The body as bound with skipping on. The entity that parsed the node may
    // be the rule's for the other skip mode (expr.h): a node's shape does not
    // depend on the mode, and the rule's number is the same for both.
    using Body = bind_t<G, decltype(Tag::template body<G>())>;
    using BodyResult = expr_result_t<Ctx, Body>;
    using Result = rule_result<typename G::node_type, Tag>;

    const bool own_node = node.tag == rule_entity<G, Tag, Ctx>().tag();
    if (own_node && node.recovered()) {
        static_assert(std::is_default_constructible_v<Result>,
                      "peglib: a rule with PEG_RECOVER needs a default-constructible result "
                      "type (a recovered match yields it)");
        return Result{};
    }
    const auto fold_body = [&]() -> BodyResult {
        if (own_node) {
            return fold_expr<Body>(ctx, node_deref(node.children[0]));
        }
        return fold_expr<Body>(ctx, node);
    };

    if constexpr (Tag::template has_action<G>()) {
        if constexpr (!action_fits<G, Tag, Ctx>()) {
            // The entity instantiated just above has reported the mismatch;
            // the action is left uncalled rather than called wrongly too.
            return action_mismatch<Result>();
        } else if constexpr (std::is_void_v<BodyResult>) {
            constexpr auto act = Tag::template action<G>();
            return invoke_action<Result>(act, ctx, Span{node.start, node.end});
        } else {
            constexpr auto act = Tag::template action<G>();
            const Span span{node.start, node.end};
            // A tuple result is one argument per element, anything else one.
            auto value = fold_body();
            if constexpr (is_tuple_v<BodyResult>) {
                return std::apply(
                    [&](auto&&... v) {
                        return invoke_action<Result>(
                            act, ctx, span, std::forward<decltype(v)>(v)...);
                    },
                    std::move(value));
            } else {
                return invoke_action<Result>(act, ctx, span, std::move(value));
            }
        }
    } else if constexpr (std::is_void_v<BodyResult>) {
        static_assert(std::is_default_constructible_v<Result>,
                      "peglib: a rule without ACT whose body is void yields a default-"
                      "constructed result type");
        return Result{};
    } else {
        return fold_body();
    }
}

// The children of a sequence that produce a node, as a typelist (the ones
// whose nodes the parse appended).
template<class Ctx, class List, class... Es>
struct node_children
{
    using type = List;
};
template<class Ctx, class... Ts, class E, class... Rest>
struct node_children<Ctx, typelist<Ts...>, E, Rest...>
    : std::conditional_t<E::template produces_node<Ctx>,
                         node_children<Ctx, typelist<Ts..., E>, Rest...>,
                         node_children<Ctx, typelist<Ts...>, Rest...>>
{};

// A sequence's values: every child that produced a node, in order. One forward
// cursor handles both TreeNode pointers and capture's linked child views, so
// the walk is linear. A different count is a parse/fold disagreement. Values
// collapse the way the result type says: one value, or a tuple. (A void
// sequence is never folded: fold_expr returns first.)
template<class Ctx, class Producers>
struct fold_seq
{
    static_assert(std::is_void_v<Producers>,
                  "peglib: internal: a sequence with a void result is never folded");
};

inline decltype(auto) next_value_node(auto& current, const auto& end)
{
    while (current != end && node_deref(*current).diagnostic_only()) {
        ++current;
    }
    assert(current != end && "parse and fold disagree on the node count");
    return node_deref(*current++);
}

inline void finish_value_nodes(auto& current, const auto& end)
{
    while (current != end && node_deref(*current).diagnostic_only()) {
        ++current;
    }
    assert(current == end && "parse and fold disagree on the node count");
}

template<class Ctx, class E>
struct fold_seq<Ctx, typelist<E>>
{
    using Result = expr_result_t<Ctx, E>;

    static Result run(Ctx& ctx, const auto& node)
    {
        auto current = node.children.begin();
        const auto end = node.children.end();
        decltype(auto) child = next_value_node(current, end);
        finish_value_nodes(current, end);
        return fold_expr<E>(ctx, child);
    }
};

// Two or more: one tuple element per child, folded left to right (braced).
template<class... Es, class Ctx, std::size_t... R>
std::tuple<expr_result_t<Ctx, Es>...>
fold_seq_values(Ctx& ctx, const auto& node, std::index_sequence<R...>)
{
    auto current = node.children.begin();
    const auto end = node.children.end();
    auto values =
        std::tuple<expr_result_t<Ctx, Es>...>{fold_expr<Es>(ctx, next_value_node(current, end))...};
    finish_value_nodes(current, end);
    return values;
}

template<class Ctx, class E, class F, class... Rest>
struct fold_seq<Ctx, typelist<E, F, Rest...>>
{
    using Result =
        std::tuple<expr_result_t<Ctx, E>, expr_result_t<Ctx, F>, expr_result_t<Ctx, Rest>...>;

    static Result run(Ctx& ctx, const auto& node)
    {
        assert(node.children.size() >= 2 + sizeof...(Rest) &&
               "parse and fold disagree on the node count");
        return fold_seq_values<E, F, Rest...>(ctx, node, std::index_sequence_for<E, F, Rest...>{});
    }
};

// Alternation: the winning branch, by the index the parse recorded. The
// alternation owns its node; the winner's node is its only child. The index
// is narrowed by halves, so the walk is log(deep) whatever the branch count.
template<std::size_t I, class... A, class Ctx>
auto fold_alt_branch(Ctx& ctx, const auto& node)
{
    return fold_expr<child_type_t<I, child_list<A...>>>(ctx, node_deref(node.children[0]));
}

template<std::size_t Lo, std::size_t Hi, class... A, class Ctx>
auto fold_alt_range(Ctx& ctx, const auto& node)
{
    if constexpr (Hi - Lo == 1) {
        return fold_alt_branch<Lo, A...>(ctx, node);
    } else {
        constexpr std::size_t mid = (Lo + Hi) / 2;
        if (node.alt_winner < mid) {
            return fold_alt_range<Lo, mid, A...>(ctx, node);
        } else {
            return fold_alt_range<mid, Hi, A...>(ctx, node);
        }
    }
}

template<class... A, class Ctx>
auto fold_alt(Ctx& ctx, const auto& node)
{
    assert(node.alt_winner < sizeof...(A) && "an alternation node names its winner");
    return fold_alt_range<0, sizeof...(A), A...>(ctx, node);
}

// * + n*: one child per iteration, in order.
template<class A, class Ctx>
auto fold_rep(Ctx& ctx, const auto& node)
{
    using R = expr_result_t<Ctx, A>;
    std::vector<R> out;
    out.reserve(node.children.size());
    for (const auto& child : node.children) {
        out.push_back(fold_expr<A>(ctx, node_deref(child)));
    }
    return out;
}

// How each container folds. The primary template is the error message for an
// expression type outside the protocol. A container's skip mode (expr.h) is
// in the pattern and plays no part: a node's shape does not depend on it.
template<class E, class Ctx>
struct folder
{
    static_assert(std::is_void_v<expr_result_t<Ctx, E>>,
                  "peglib: an expression type with a non-void result must be one of the "
                  "library's containers, a value leaf with a static fold(), or a rule");
};

template<bool Skip, class... A, class Ctx>
struct folder<seq<Skip, A...>, Ctx>
{
    static expr_result_t<Ctx, seq<Skip, A...>> run(Ctx& ctx, const auto& node)
    {
        using Producers = typename node_children<Ctx, typelist<>, A...>::type;
        return fold_seq<Ctx, Producers>::run(ctx, node);
    }
};

template<class... A, class Ctx>
struct folder<alt<A...>, Ctx>
{
    static expr_result_t<Ctx, alt<A...>> run(Ctx& ctx, const auto& node)
    {
        assert(node.alt_winner < sizeof...(A) && node.children.size() == 1 &&
               "an alternation node holds its winner's node");
        return fold_alt<A...>(ctx, node);
    }
};

template<bool Skip, class A, class Ctx>
struct folder<star<Skip, A>, Ctx>
{
    static expr_result_t<Ctx, star<Skip, A>> run(Ctx& ctx, const auto& node)
    {
        return fold_rep<A>(ctx, node);
    }
};

template<bool Skip, class A, class Ctx>
struct folder<plus<Skip, A>, Ctx>
{
    static expr_result_t<Ctx, plus<Skip, A>> run(Ctx& ctx, const auto& node)
    {
        return fold_rep<A>(ctx, node);
    }
};

template<bool Skip, class A, class Ctx>
struct folder<times<Skip, A>, Ctx>
{
    static expr_result_t<Ctx, times<Skip, A>> run(Ctx& ctx, const auto& node)
    {
        return fold_rep<A>(ctx, node);
    }
};

template<bool Skip, class A, class Ctx>
struct folder<opt<Skip, A>, Ctx>
{
    // -e: no child (absent) or exactly one.
    static expr_result_t<Ctx, opt<Skip, A>> run(Ctx& ctx, const auto& node)
    {
        if (node.children.empty()) {
            return std::nullopt;
        }
        assert(node.children.size() == 1);
        return fold_expr<A>(ctx, node_deref(node.children[0]));
    }
};

template<class A, class Ctx>
struct folder<commit<A>, Ctx>
{
    static expr_result_t<Ctx, A> run(Ctx& ctx, const auto& node)
    {
        return fold_expr<A>(ctx, node);
    }
};

template<class A, class Ctx>
struct folder<attempt<A>, Ctx>
{
    static expr_result_t<Ctx, A> run(Ctx& ctx, const auto& node)
    {
        return fold_expr<A>(ctx, node);
    }
};

template<class G, class Tag, bool Skip, class Ctx>
struct folder<bound_rule<G, Tag, Skip>, Ctx>
{
    static expr_result_t<Ctx, bound_rule<G, Tag, Skip>> run(Ctx& ctx, const auto& node)
    {
        return fold_rule<G, Tag, Ctx>(ctx, node);
    }
};

// The value of the match recorded in `node` for expression E. E is the
// expression type; the expression object itself plays no part.
template<class E, class Ctx>
expr_result_t<Ctx, E> fold_expr(Ctx& ctx, const auto& node)
{
    if constexpr (std::is_void_v<expr_result_t<Ctx, E>>) {
        // Predicates, cut, the void leaves, and containers over only such
        // children: no node, no value.
        return;
    } else if constexpr (std::is_same_v<std::remove_cvref_t<decltype(node)>, TreeNode>) {
        if constexpr (requires { E::template fold<Ctx>(ctx, &node); }) {
            return E::template fold<Ctx>(ctx, &node); // existing custom leaves
        } else {
            return folder<E, Ctx>::run(ctx, node);
        }
    } else if constexpr (requires { E::template fold<Ctx>(ctx, node); }) {
        return E::template fold<Ctx>(ctx, node); // built-in leaves and capture views
    } else {
        return folder<E, Ctx>::run(ctx, node);
    }
}

// ---------------------------------------------------------------------------
// The event fold
// ---------------------------------------------------------------------------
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
auto fold_event_rep(Ctx& ctx, auto& cursor)
{
    using R = expr_result_t<Ctx, A>;
    const auto& event = *cursor;
    const auto count = event.auxiliary;
    [[maybe_unused]] const auto end = event.subtree_end;
    PEGLIB_DETAIL_EVENT_CHECK(event.kind == static_cast<std::uint32_t>(EventKind::repetition));
    ++cursor;
    std::vector<R> out;
    out.reserve(count);
    for (std::uint32_t iteration = 0; iteration < count; ++iteration) {
        out.push_back(fold_event<A>(ctx, cursor));
    }
    PEGLIB_DETAIL_EVENT_CHECK(cursor.index() == end);
    return out;
}

template<bool Skip, class... A, class Ctx>
struct event_folder<seq<Skip, A...>, Ctx>
{
    static expr_result_t<Ctx, seq<Skip, A...>> run(Ctx& ctx, auto& cursor)
    {
        using Producers = typename node_children<Ctx, typelist<>, A...>::type;
        return fold_event_seq<Ctx, Producers>::run(ctx, cursor);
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
        if constexpr (rule_event_plan<G, Tag, Ctx>::value) {
            // Once an action that only throws is inlined into the fold, MSVC
            // reports whatever follows the call as unreachable code (C4702,
            // an error under /WX): the call is the last statement.
            return rule_event_plan<G, Tag, Ctx>::fold(ctx, cursor, span, end);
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
