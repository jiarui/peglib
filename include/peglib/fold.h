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
// The sparse executor's semantic-event fold is in capture_fold.h.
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

template<class E, class Ctx>
auto fold_separated_list(Ctx& ctx, const auto& node);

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
        } else if constexpr (direct_separated_list_action<G, Tag, Ctx>()) {
            constexpr auto act = Tag::template action<G>();
            auto values = [&] {
                if (own_node) {
                    return fold_separated_list<Body>(ctx, node_deref(node.children[0]));
                }
                return fold_separated_list<Body>(ctx, node);
            }();
            return invoke_action<Result>(act, ctx, Span{node.start, node.end},
                                         std::move(values));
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

// A direct separated-list action receives the final container. Fold the
// first element before reading the repetition node, then allocate once for
// the complete list and append each suffix in place.
template<class E, class Ctx>
auto fold_separated_list(Ctx& ctx, const auto& node)
{
    using Shape = SeparatedListShape<E>;
    using Item = typename Shape::ItemType;
    using Suffix = typename Shape::Suffix;
    using R = expr_result_t<Ctx, Item>;
    auto current = node.children.begin();
    const auto end = node.children.end();
    auto first = fold_expr<Item>(ctx, next_value_node(current, end));
    decltype(auto) tail = next_value_node(current, end);
    finish_value_nodes(current, end);
    std::vector<R> out;
    out.reserve(tail.children.size() + 1);
    out.push_back(std::move(first));
    for (const auto& child : tail.children) {
        out.push_back(fold_expr<Suffix>(ctx, node_deref(child)));
    }
    return out;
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

} // namespace detail
} // namespace peg
