// Expression types, parse side: sequence, alternation, the
// repetition family (* + n* ?), predicates (! &), commit/attempt, cut, lexeme - plus the rule
// reference, the grammar binding, and the rule entity factory.
//
// Expression types contain no Context (DESIGN.md I2): `parse` is a template
// on the Context. They are literal types that carry their data by value.
//
// Node contract (I3): an expression produces a node iff its result type is
// non-void; a container's children are exactly the nodes of the child
// expressions that produce one. Parse and fold read the same constant, so the
// two sides cannot drift.
//
// Binding: a body is written over `rule_ref<Tag>` handles, which do not know
// their grammar. bind_expr<G, Skip>(body) substitutes every rule reference
// with bound_rule<G, Tag, Skip>, which resolves the rule's entity for that
// skip mode statically, and opens lexeme(e) into e bound to skip nothing. No
// runtime name table, no lookup, no runtime skip state.
#pragma once
#include "peglib/leaves.h"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{

template<class Tag>
struct rule_ref;
// The skip mode: whether the skipper runs at an expression's joints (a
// sequence between its children, a repetition between its iterations). It is
// a template parameter of the containers that have joints, and it comes
// first: a parameter pack has to be the last parameter of a class template
// (seq<A..., Skip> is ill-formed). The binding sets it: true, and false below
// lexeme(e).
template<bool Skip, class... A>
struct seq;
template<class... A>
struct alt;
template<bool Skip, class A>
struct star;
template<bool Skip, class A>
struct plus;
template<bool Skip, class A>
struct opt;
template<bool Skip, class A>
struct times;
template<class A>
struct not_;
template<class A>
struct and_;
template<class A>
struct lexeme;
template<class A>
struct commit;
template<class A>
struct attempt;
struct cut_t;

namespace detail
{

// ---------------------------------------------------------------------------
// Result-type algebra (over typelists)
// ---------------------------------------------------------------------------

template<class... Ts>
struct typelist
{
    static constexpr std::size_t size = sizeof...(Ts);
};

// Append T unless it is void.
template<class List, class T>
struct append;
template<class... Ts, class T>
struct append<typelist<Ts...>, T>
{
    using type = std::conditional_t<std::is_void_v<T>, typelist<Ts...>, typelist<Ts..., T>>;
};
template<class List, class T>
using append_t = typename append<List, T>::type;

template<class List, class... Ts>
struct filter_void
{
    using type = List;
};
template<class List, class T, class... Ts>
struct filter_void<List, T, Ts...> : filter_void<append_t<List, T>, Ts...>
{};

// Collapse a void-filtered list into the "sequence result" shape:
// 0 -> void, 1 -> T, >=2 -> std::tuple<T...>.
template<class List>
struct collapse;
template<>
struct collapse<typelist<>>
{
    using type = void;
};
template<class T>
struct collapse<typelist<T>>
{
    using type = T;
};
template<class T0, class T1, class... Rest>
struct collapse<typelist<T0, T1, Rest...>>
{
    using type = std::tuple<T0, T1, Rest...>;
};
template<class List>
using collapse_t = typename collapse<List>::type;

template<class T0, class... Ts>
inline constexpr bool all_same_v = (std::is_same_v<T0, Ts> && ...);

template<class T0, class...>
struct head
{
    using type = T0;
};

// The result of expression E for Context Ctx. Routed through a class: MSVC
// checks the pattern of a member alias template as soon as the class is
// instantiated, and an unbound rule_ref has no result_type.
template<class Ctx, class E>
struct expr_result
{
    using type = typename E::template result_type<Ctx>;
};
template<class Ctx, class E>
using expr_result_t = typename expr_result<Ctx, E>::type;

// Sequence of the raw child result types: void dropped, the rest collapsed.
template<class... Rs>
struct seq_result
{
    using type = collapse_t<typename filter_void<typelist<>, Rs...>::type>;
};
template<class... Rs>
using seq_result_t = typename seq_result<Rs...>::type;
template<class Ctx, class... Es>
struct seq_result_of
{
    using type = seq_result_t<expr_result_t<Ctx, Es>...>;
};

// Alternation of the raw branch result types: all branches must agree.
template<class... Rs>
struct alt_result
{
    static_assert(all_same_v<Rs...>,
                  "peglib: alternation branches must share a result type (give each branch a "
                  "rule with the same declared result type)");
    using type = typename head<Rs...>::type;
};
template<class... Rs>
using alt_result_t = typename alt_result<Rs...>::type;
template<class Ctx, class... Es>
struct alt_result_of
{
    using type = alt_result_t<expr_result_t<Ctx, Es>...>;
};

// flat_args<R>: the inverse of the sequence collapse, i.e. the arguments an
// action (ACT) receives positionally after the Span:
//   void         -> ()
//   T            -> (T)
//   tuple<Ts...> -> (Ts...)
template<class R>
struct flat_args
{
    using type = typelist<R>;
};
template<class... Ts>
struct flat_args<std::tuple<Ts...>>
{
    using type = typelist<Ts...>;
};
template<>
struct flat_args<void>
{
    using type = typelist<>;
};
template<class R>
using flat_args_t = typename flat_args<R>::type;

// An action is called as Result(Context&, Span, <body results>...) and must
// return something convertible to Result. The Context and the Span parameter
// may be omitted: the three forms are tried in that order. A lambda at class
// scope has nothing to capture, so an action carries no state.
template<class F, class Ctx, class R, class Args>
struct action_matches : std::false_type
{};
template<class F, class Ctx, class R, class... A>
struct action_matches<F, Ctx, R, typelist<A...>>
    : std::bool_constant<std::is_invocable_r_v<R, const F&, Ctx&, Span, A...> ||
                         std::is_invocable_r_v<R, const F&, Span, A...> ||
                         std::is_invocable_r_v<R, const F&, A...>>
{};
template<class F, class Ctx, class R, class Args>
inline constexpr bool action_matches_v = action_matches<F, Ctx, R, Args>::value;

// The common shape of x >> *(sep >> x) and x >> +(sep >> x). Recognition
// and both fold implementations use this same shape. Its ordinary result is
// (first, rest); a rule action can instead accept one vector of all elements.
template<class E>
struct SeparatedListShape
{
    static constexpr bool value = false;
};

template<bool Skip, class Item, bool TailSkip, class Tail>
struct SeparatedListTailShape
{
    static constexpr bool value = false;
};

template<bool Skip, class Item, bool TailSkip, class Sep, class TailItem>
struct SeparatedListTailShape<Skip, Item, TailSkip, star<TailSkip, seq<Skip, Sep, TailItem>>>
{
    static constexpr bool value = TailSkip == Skip && std::is_same_v<Item, TailItem>;
    static constexpr bool skip = Skip;
    using ItemType = Item;
    using Separator = Sep;
    using Suffix = seq<Skip, Sep, TailItem>;
    static constexpr std::size_t minimum = 0;
};

template<bool Skip, class Item, bool TailSkip, class Sep, class TailItem>
struct SeparatedListTailShape<Skip, Item, TailSkip, plus<TailSkip, seq<Skip, Sep, TailItem>>>
{
    static constexpr bool value = TailSkip == Skip && std::is_same_v<Item, TailItem>;
    static constexpr bool skip = Skip;
    using ItemType = Item;
    using Separator = Sep;
    using Suffix = seq<Skip, Sep, TailItem>;
    static constexpr std::size_t minimum = 1;
};

template<bool Skip, class Item, class Tail>
struct SeparatedListShape<seq<Skip, Item, Tail>>
    : SeparatedListTailShape<Skip, Item, Skip, Tail>
{};

template<class E, class Ctx, bool Shape = SeparatedListShape<E>::value>
struct SeparatedListFold : std::false_type
{};

template<class E, class Ctx>
struct SeparatedListFold<E, Ctx, true>
    : std::bool_constant<
          std::is_void_v<expr_result_t<Ctx, typename SeparatedListShape<E>::Separator>> &&
          !std::is_void_v<expr_result_t<Ctx, typename SeparatedListShape<E>::ItemType>>>
{};

// Repetition of T: std::vector<T> for * + and n*, std::optional<T> for ?; a
// void child leaves the whole result void (vector<void> is ill-formed).
template<class T>
struct rep_of
{
    using type = std::vector<T>;
};
template<>
struct rep_of<void>
{
    using type = void;
};
template<class T>
struct opt_of
{
    using type = std::optional<T>;
};
template<>
struct opt_of<void>
{
    using type = void;
};
template<class T>
using rep_of_t = typename rep_of<T>::type;
template<class T>
using opt_of_t = typename opt_of<T>::type;

// The rule's result type: its declared type, or the grammar's node type when
// RULE(name) declared none. (Node is passed rather than the grammar: an entry
// names this type in its signature while the grammar class is still being
// built.)
template<class Node, class Tag>
using rule_result =
    std::conditional_t<std::is_void_v<typename Tag::declared>, Node, typename Tag::declared>;

// ---------------------------------------------------------------------------
// Grammar binding
// ---------------------------------------------------------------------------

// The grammar-bound form of a rule reference. Declared here so the binding
// can name it; defined after the expression types. `Skip` is the mode the
// rule is applied in: it selects the rule's entity for that mode.
template<class G, class Tag, bool Skip = true>
struct bound_rule;

// bind_type<G, E, Skip>: the type of E once every rule reference in it is
// bound to G and every joint in it has the skip mode `Skip`. A container's
// own mode is not asked: only an unbound expression is bound, and the mode
// comes from the lexeme() above it, if any.
template<class G, class E, bool Skip = true>
struct bind_type;
template<class G, class E, bool Skip = true>
using bind_t = typename bind_type<G, E, Skip>::type;

template<class G, class E, bool Skip>
struct bind_type
{
    using type = E; // a leaf
};
template<class G, bool S, class... A, bool Skip>
struct bind_type<G, seq<S, A...>, Skip>
{
    using type = seq<Skip, typename bind_type<G, A, Skip>::type...>;
};
template<class G, class... A, bool Skip>
struct bind_type<G, alt<A...>, Skip>
{
    using type = alt<typename bind_type<G, A, Skip>::type...>;
};
template<class G, bool S, class A, bool Skip>
struct bind_type<G, star<S, A>, Skip>
{
    using type = star<Skip, bind_t<G, A, Skip>>;
};
template<class G, bool S, class A, bool Skip>
struct bind_type<G, plus<S, A>, Skip>
{
    using type = plus<Skip, bind_t<G, A, Skip>>;
};
template<class G, bool S, class A, bool Skip>
struct bind_type<G, opt<S, A>, Skip>
{
    using type = opt<Skip, bind_t<G, A, Skip>>;
};
template<class G, bool S, class A, bool Skip>
struct bind_type<G, times<S, A>, Skip>
{
    using type = times<Skip, bind_t<G, A, Skip>>;
};
template<class G, class A, bool Skip>
struct bind_type<G, not_<A>, Skip>
{
    using type = not_<bind_t<G, A, Skip>>;
};
template<class G, class A, bool Skip>
struct bind_type<G, and_<A>, Skip>
{
    using type = and_<bind_t<G, A, Skip>>;
};
// lexeme(e) is e with everything below it skipping nothing: a bound
// expression holds no lexeme.
template<class G, class A, bool Skip>
struct bind_type<G, lexeme<A>, Skip>
{
    using type = bind_t<G, A, false>;
};
template<class G, class A, bool Skip>
struct bind_type<G, commit<A>, Skip>
{
    using type = commit<bind_t<G, A, Skip>>;
};
template<class G, class A, bool Skip>
struct bind_type<G, attempt<A>, Skip>
{
    using type = attempt<bind_t<G, A, Skip>>;
};
template<class G, class Tag, bool Skip>
struct bind_type<G, rule_ref<Tag>, Skip>
{
    using type = bound_rule<G, Tag, Skip>;
};

// A container (seq, alt and the unary ones) hands out its children as a pack:
// map_children(f) calls f(child...). rebuild() takes the same pack back.
template<class E>
inline constexpr bool is_container_v =
    requires(const E& e) { e.map_children([](const auto & ...) {}); };

// lexeme(e): the notation, before binding. The binding opens it up.
template<class T>
inline constexpr bool is_lexeme_v = false;
template<class A>
inline constexpr bool is_lexeme_v<lexeme<A>> = true;

// A cut's lexical path to its commit may cross only transparent expression
// nodes. Repetition, optional, predicates, attempt, and rule references are
// control boundaries; each needs its own nested commit.
template<class E, bool InCommit = false>
struct cut_check
{
    static constexpr bool value = true;
};
template<bool InCommit>
struct cut_check<cut_t, InCommit>
{
    static_assert(InCommit,
                  "peglib: cut must be inside commit(...) without crossing repetition, optional, "
                  "predicate, attempt, or a rule reference");
    static constexpr bool value = InCommit;
};
template<bool S, class... A, bool InCommit>
struct cut_check<seq<S, A...>, InCommit>
{
    static constexpr bool value = (cut_check<A, InCommit>::value && ...);
};
template<class... A, bool InCommit>
struct cut_check<alt<A...>, InCommit>
{
    static constexpr bool value = (cut_check<A, InCommit>::value && ...);
};
template<class A, bool InCommit>
struct cut_check<lexeme<A>, InCommit>
{
    static constexpr bool value = cut_check<A, InCommit>::value;
};
template<class A, bool InCommit>
struct cut_check<commit<A>, InCommit>
{
    static constexpr bool value = cut_check<A, true>::value;
};
template<class A, bool InCommit>
struct cut_check<attempt<A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<bool S, class A, bool InCommit>
struct cut_check<star<S, A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<bool S, class A, bool InCommit>
struct cut_check<plus<S, A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<bool S, class A, bool InCommit>
struct cut_check<opt<S, A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<bool S, class A, bool InCommit>
struct cut_check<times<S, A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<class A, bool InCommit>
struct cut_check<not_<A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<class A, bool InCommit>
struct cut_check<and_<A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};

// The containers that have joints: their rebuild() takes the skip mode of
// the result (the others' has nothing to decide).
template<class E>
inline constexpr bool has_joints_v = false;
template<bool S, class... A>
inline constexpr bool has_joints_v<seq<S, A...>> = true;
template<bool S, class A>
inline constexpr bool has_joints_v<star<S, A>> = true;
template<bool S, class A>
inline constexpr bool has_joints_v<plus<S, A>> = true;
template<bool S, class A>
inline constexpr bool has_joints_v<opt<S, A>> = true;
template<bool S, class A>
inline constexpr bool has_joints_v<times<S, A>> = true;

// bind_expr<G, Skip>(e): the same expression with every rule reference bound
// to G and every joint in the skip mode `Skip`. Containers rebuild themselves
// over their bound children (`rebuild`), the ones with joints in that mode.
// lexeme(e) opens up here: what it holds is bound to skip nothing.
template<class G, bool Skip = true, class E>
constexpr bind_t<G, E, Skip> bind_expr(const E& e)
{
    if constexpr (requires { typename E::tag; }) {
        return bound_rule<G, typename E::tag, Skip>{};
    } else if constexpr (is_lexeme_v<E>) {
        return bind_expr<G, false>(e.kid);
    } else if constexpr (is_container_v<E>) {
        return e.map_children([&](const auto&... k) {
            if constexpr (has_joints_v<E>) {
                return e.template rebuild<Skip>(bind_expr<G, Skip>(k)...);
            } else {
                return e.rebuild(bind_expr<G, Skip>(k)...);
            }
        });
    } else {
        return e;
    }
}

// ---------------------------------------------------------------------------
// Shared parse loops
// ---------------------------------------------------------------------------

// The loop behind * + n* ?. `node_out` says whether the repetition produces
// a node (its result type is non-void): then every child that produces one
// is appended as it matches. `Skip` says whether the skipper runs between
// the iterations (the repetition's skip mode).
//
// Failure protocol: an ordinary Fail ends an unbounded repetition when its
// minimum is met, and admits fewer matches for a bounded one. Abort always
// propagates. An outer armed commit turns a real repetition failure into
// Abort, but does not turn normal successful termination into one.
//
// The scope the loop opens says where it can still rewind to (Context::Scope,
// the memo's floor): never behind the end of an iteration that matched when
// it is unbounded, back to where the failed iteration started when it is
// bounded.
template<bool Skip, class Ctx, class ChildFn>
ParseResult repeat_parse(
    Ctx& ctx, ChildFn parse_child, std::size_t min_rep, std::int64_t max_rep, bool node_out)
{
    using Scope = typename Ctx::Scope;
    const bool unbounded = max_rep < 0;
    ctx.init_cut(unbounded ? Scope::rep : Scope::bounded);
    const ScopeGuard close_scope{[&ctx] { ctx.remove_cut(); }};
    const std::size_t init_pos = ctx.mark();
    TreeNode* node = nullptr;
    if (node_out) {
        node = ctx.make_node();
        node->start = init_pos;
    }

    std::size_t loop = 0;
    bool exited_via_failure = false;
    std::size_t last_success_pos = init_pos;

    while (true) {
        // A bounded repetition stops here, before running the child again.
        // (v1 tested `max_rep > 0` after the iteration, so 0*e ran the child
        // like *e did.)
        if (max_rep >= 0 && loop >= static_cast<std::size_t>(max_rep)) {
            break;
        }
        if constexpr (Skip) {
            if (loop > 0) {
                ctx.run_skipper();
            }
        }
        const std::size_t start_state = ctx.mark();
        auto result = parse_child(ctx);
        if (!result.success) {
            if (result.aborted) {
                ctx.reset(init_pos);
                return {false, nullptr, true};
            }
            exited_via_failure = true;
            break;
        }
        ++loop;
        last_success_pos = ctx.mark();
        if (unbounded) {
            // Past the last place the loop can rewind to. Not at the start of
            // the next iteration: the skipper ran there, and a next iteration
            // that fails gives that back.
            ctx.iteration_matched(last_success_pos);
        }
        if (result.node != nullptr && (node_out || result.node->has_recovery())) {
            if (node == nullptr) {
                node = ctx.make_node();
                node->start = init_pos;
            }
            node->children.push_back(result.node);
            if (result.node->has_recovery()) {
                node->flags |= node_has_recovery;
            }
        }
        if (ctx.mark() == start_state) {
            break; // no progress
        }
    }

    if (loop < min_rep) {
        ctx.reset(init_pos);
        return {false, nullptr};
    }
    if (exited_via_failure) {
        ctx.reset(last_success_pos);
    }
    if (node != nullptr) {
        node->end = ctx.mark();
        if (!node_out) {
            node->flags |= node_diagnostic_only;
        }
    }
    return {true, node};
}

// The body of ! and &: the operand runs speculatively, its input is rewound,
// its tree discarded. The predicate hides an outer commit from its operand;
// an Abort produced by the operand's own commit still propagates. Wrap that
// operand in attempt when the predicate must absorb the abort.
//
// No expected items escape !e or the skipper: quiet is a merge barrier, not
// a second evaluation environment. A rule evaluated there still publishes its
// own complete summary. &e keeps its operand's failures: they are what the
// positive predicate expected. Recovered nodes from speculative paths are
// discarded and never reach the final-tree diagnostics.
template<class Ctx, class ChildFn>
ParseResult predicate_parse(Ctx& ctx, ChildFn parse_child, bool negate)
{
    ctx.init_cut(Ctx::Scope::pred);
    const ScopeGuard close_scope{[&ctx] { ctx.remove_cut(); }};
    const std::size_t init_pos = ctx.mark();
    if (negate) {
        ctx.quiet_failures();
        const ScopeGuard loud_again{[&ctx] { ctx.unquiet_failures(); }};
        const auto result = parse_child(ctx);
        ctx.reset(init_pos);
        if (result.aborted) {
            return result;
        }
        return {!result.success, nullptr};
    }
    const auto result = parse_child(ctx);
    ctx.reset(init_pos);
    if (result.aborted) {
        return result;
    }
    return {result.success, nullptr};
}

} // namespace detail

// ---------------------------------------------------------------------------
// Protocol
// ---------------------------------------------------------------------------
// A reference to a rule. `Tag` is the nested class RULE(name) emits; the
// reference itself is an empty constexpr object. It has no parse(): only its
// grammar-bound form (detail::bound_rule<G, Tag>) can be evaluated.
template<class Tag>
struct rule_ref
{
    using is_peg = void;
    using tag = Tag;
};

namespace detail
{

// ---------------------------------------------------------------------------
// Child storage
// ---------------------------------------------------------------------------
// The children of a sequence or an alternation, by value: one class per child
// list, and every child is a base of it, wrapped with its index:
//
//   child_list<a, b, c>  :  slot<a, 0>, slot<b, 1>, slot<c, 2>
//
// Nothing here recurses. A list of N children is built in one step, read in
// one step (slot<T, I> is the only base whose index is I, so overload
// resolution finds it), and appending a child copies the old list's bases as
// they are. That is what `a | b | c ...` does once per operand: N steps cost
// N instantiations. (std::tuple_cat rebuilds the tuple through a constructor
// that recurses over every element at every step, and MSVC gives up on that
// with C1202 once a translation unit holds enough grammars.)

template<class T, std::size_t I>
struct slot
{
    T value{};
};

// The I-th child of a child_list. slot<T, I> is the only base of the list
// whose index is I, so overload resolution finds it: nothing walks the list.
template<std::size_t I, class T>
constexpr const T& slot_value(const slot<T, I>& s) noexcept
{
    return s.value;
}

template<std::size_t I, class List>
using child_type_t = std::remove_cvref_t<decltype(slot_value<I>(std::declval<const List&>()))>;

// The bases of child_list<A...>, zipped with their indices.
template<class Indices, class... A>
struct slots;
template<std::size_t... I, class... A>
struct slots<std::index_sequence<I...>, A...> : slot<A, I>...
{};

template<class... A>
struct child_list : slots<std::make_index_sequence<sizeof...(A)>, A...>
{
private:
    using bases = slots<std::make_index_sequence<sizeof...(A)>, A...>;

public:
    child_list() = default;

    template<class... K>
        requires(sizeof...(K) == sizeof...(A))
    constexpr explicit child_list(K&&... k)
        : child_list(std::index_sequence_for<A...>{}, std::forward<K>(k)...)
    {}

    // f(child...), every child in order.
    template<class F>
    constexpr decltype(auto) visit(F&& f) const
    {
        return [&]<std::size_t... I>(std::index_sequence<I...>) -> decltype(auto) {
            return std::forward<F>(f)(slot_value<I>(*this)...);
        }(std::index_sequence_for<A...>{});
    }

private:
    template<std::size_t... I, class... K>
    constexpr child_list(std::index_sequence<I...>, K&&... k)
        : bases(slot<A, I>{std::forward<K>(k)}...)
    {}
};

// The I-th child of a list.
template<std::size_t I, class... A>
[[nodiscard]] constexpr const child_type_t<I, child_list<A...>>&
get(const child_list<A...>& list) noexcept
{
    return slot_value<I>(list);
}

// child_list<A..., B>: one more child at the end. This is the step that
// `a >> b >> c` and `a | b | c` take for every operand.
template<class... A, class B>
[[nodiscard]] constexpr auto append_child(const child_list<A...>& list, B&& last)
{
    return list.visit([&](const auto&... elems) {
        return child_list<A..., std::decay_t<B>>{elems..., std::forward<B>(last)};
    });
}

// child_list<E, B...> from one child and child_list<B...>.
template<class E, class... B>
[[nodiscard]] constexpr auto prepend_child(const E& first, const child_list<B...>& list)
{
    return list.visit([&](const auto&... elems) { return child_list<E, B...>{first, elems...}; });
}

// child_list<A..., B...>.
template<class... A, class... B>
[[nodiscard]] constexpr auto concat_children(const child_list<A...>& a, const child_list<B...>& b)
{
    return a.visit([&](const auto&... xs) {
        return b.visit([&](const auto&... ys) { return child_list<A..., B...>{xs..., ys...}; });
    });
}

} // namespace detail

// Matches the children in order; all must succeed. Auto-skip fires between
// adjacent children (index > 0) when `Skip` is set. Result: the children's
// non-void results, 0 -> void, 1 -> T, more -> std::tuple.
template<bool Skip, class... A>
struct seq
{
    using is_peg = void;
    detail::child_list<A...> kids{};

    static constexpr std::size_t arity = sizeof...(A);

    template<class Ctx>
    using result_type = typename detail::seq_result_of<Ctx, A...>::type;
    template<class Ctx>
    static constexpr bool produces_node = !std::is_void_v<result_type<Ctx>>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return kids.visit(std::forward<F>(f));
    }
    // Itself over new children, its joints in the mode `Mode`: the binding
    // names it, anyone else keeps this one's.
    template<bool Mode = Skip, class... K>
    [[nodiscard]] constexpr auto rebuild(K&&... k) const
    {
        return seq<Mode, std::remove_cvref_t<K>...>{
            detail::child_list<std::remove_cvref_t<K>...>{std::forward<K>(k)...}};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        static_assert(sizeof...(A) >= 1, "peglib: a sequence needs at least one child");
        const std::size_t start = ctx.mark();
        detail::ParseResult r{true, nullptr};
        if constexpr (produces_node<Ctx>) {
            r.node = ctx.make_node();
            r.node->start = start;
        }
        bool aborted = false;
        if (parse_rest<0>(ctx, start, r.node, aborted)) {
            if (r.node != nullptr) {
                r.node->end = ctx.mark();
                if constexpr (!produces_node<Ctx>) {
                    r.node->flags |= node_diagnostic_only;
                }
            }
            return r;
        }
        ctx.reset(start);
        return {false, nullptr, aborted};
    }

private:
    template<std::size_t I, class Ctx>
    bool parse_rest(Ctx& ctx, std::size_t start, peg::TreeNode*& node, bool& aborted) const
    {
        if constexpr (I < sizeof...(A)) {
            if constexpr (I > 0) {
                if constexpr (Skip) {
                    ctx.run_skipper();
                }
            }
            using E = std::remove_cvref_t<decltype(detail::get<I>(kids))>;
            auto r = detail::get<I>(kids).parse(ctx);
            if (!r.success) {
                aborted = r.aborted;
                return false;
            }
            if (r.node != nullptr && (E::template produces_node<Ctx> || r.node->has_recovery())) {
                if (node == nullptr) {
                    node = ctx.make_node();
                    node->start = start;
                }
                node->children.push_back(r.node);
                if (r.node->has_recovery()) {
                    node->flags |= node_has_recovery;
                }
            }
            return parse_rest<I + 1>(ctx, start, node, aborted);
        } else {
            // In the else branch rather than after the if: MSVC reports C4702
            // (unreachable code, an error under /W4 /WX) for a statement after
            // an if-constexpr block whose taken branch always returns.
            return true;
        }
    }
};

// Tries the branches in order; the first success wins. Fail tries the next
// branch; Abort propagates. Result: the branches' (common) type.
template<class... A>
struct alt
{
    using is_peg = void;
    detail::child_list<A...> kids{};

    static constexpr std::size_t arity = sizeof...(A);

    template<class Ctx>
    using result_type = typename detail::alt_result_of<Ctx, A...>::type;
    template<class Ctx>
    static constexpr bool produces_node = !std::is_void_v<result_type<Ctx>>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return kids.visit(std::forward<F>(f));
    }
    template<class... K>
    [[nodiscard]] constexpr auto rebuild(K&&... k) const
    {
        return alt<std::remove_cvref_t<K>...>{
            detail::child_list<std::remove_cvref_t<K>...>{std::forward<K>(k)...}};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        static_assert(sizeof...(A) >= 1, "peglib: an alternation needs at least one branch");
        // The scope rewinds to its start for an ordinary failed branch. An
        // armed enclosing commit turns that failure into Abort instead.
        ctx.init_cut(Ctx::Scope::alt);
        const detail::ScopeGuard close_scope{[&ctx] { ctx.remove_cut(); }};
        return parse_branch<0>(ctx, ctx.mark());
    }

private:
    template<std::size_t I, class Ctx>
    detail::ParseResult parse_branch(Ctx& ctx, std::size_t start) const
    {
        if constexpr (I < sizeof...(A)) {
            auto r = detail::get<I>(kids).parse(ctx);
            if (r.success) {
                if constexpr (produces_node<Ctx>) {
                    // The alternation owns its node; the winner is its child
                    // (I4: a memoized winner is never rewritten).
                    auto* node = ctx.make_node();
                    node->start = start;
                    node->end = ctx.mark();
                    node->alt_winner = I;
                    if (r.node != nullptr) {
                        node->children.push_back(r.node);
                        if (r.node->has_recovery()) {
                            node->flags |= node_has_recovery;
                        }
                    }
                    r.node = node;
                }
                return r;
            }
            if (r.aborted) {
                return r;
            }
            if (ctx.cut_here()) {
                return {false, nullptr, true};
            }
            ctx.reset(start);
            return parse_branch<I + 1>(ctx, start);
        } else {
            return {false, nullptr}; // else, not after the if: see seq::parse_rest
        }
    }
};

// The unary containers. Those with joints take their skip mode first, as
// seq does (the forward declarations say why it comes first). lexeme forwards
// its result type and node production to its child; the others derive theirs.
template<bool Skip, class A>
struct star
{
    using is_peg = void;
    A kid{};

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = detail::rep_of_t<detail::expr_result_t<Ctx, A>>;
    template<class Ctx>
    static constexpr bool produces_node = !std::is_void_v<result_type<Ctx>>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
    template<bool Mode = Skip, class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return star<Mode, std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::repeat_parse<Skip>(
            ctx, [&](Ctx& c) { return kid.parse(c); }, 0, -1, produces_node<Ctx>);
    }
};

template<bool Skip, class A>
struct plus
{
    using is_peg = void;
    A kid{};

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = detail::rep_of_t<detail::expr_result_t<Ctx, A>>;
    template<class Ctx>
    static constexpr bool produces_node = !std::is_void_v<result_type<Ctx>>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
    template<bool Mode = Skip, class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return plus<Mode, std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::repeat_parse<Skip>(
            ctx, [&](Ctx& c) { return kid.parse(c); }, 1, -1, produces_node<Ctx>);
    }
};

// n * e: exactly n times. The count is a runtime value (it is an ordinary
// function argument), so the result is std::vector<T>, not std::array.
template<bool Skip, class A>
struct times
{
    using is_peg = void;
    A kid{};
    std::size_t n = 0;

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = detail::rep_of_t<detail::expr_result_t<Ctx, A>>;
    template<class Ctx>
    static constexpr bool produces_node = !std::is_void_v<result_type<Ctx>>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
    template<bool Mode = Skip, class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return times<Mode, std::remove_cvref_t<K>>{std::forward<K>(k), n};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::repeat_parse<Skip>(
            ctx,
            [&](Ctx& c) { return kid.parse(c); },
            n,
            static_cast<std::int64_t>(n),
            produces_node<Ctx>);
    }
};

// -e: e or nothing. Result std::optional<T>.
template<bool Skip, class A>
struct opt
{
    using is_peg = void;
    A kid{};

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = detail::opt_of_t<detail::expr_result_t<Ctx, A>>;
    template<class Ctx>
    static constexpr bool produces_node = !std::is_void_v<result_type<Ctx>>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
    template<bool Mode = Skip, class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return opt<Mode, std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::repeat_parse<Skip>(
            ctx, [&](Ctx& c) { return kid.parse(c); }, 0, 1, produces_node<Ctx>);
    }
};

// !e: succeeds iff e fails here; consumes nothing.
template<class A>
struct not_
{
    using is_peg = void;
    A kid{};

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return not_<std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::predicate_parse(ctx, [&](Ctx& c) { return kid.parse(c); }, true);
    }
};

// &e: succeeds iff e matches here; consumes nothing.
template<class A>
struct and_
{
    using is_peg = void;
    A kid{};

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return and_<std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::predicate_parse(ctx, [&](Ctx& c) { return kid.parse(c); }, false);
    }
};

// lexeme(e): auto-skip is off inside e. Same result and node as e.
//
// It is notation for the binding: bind_expr opens it up and binds what it
// holds to the no-skip mode, so a bound expression holds no lexeme, and
// nothing decides at run time whether a joint skips. An unbound lexeme can
// still be parsed on its own (to_dot walks it as it is): it then binds
// itself, which is enough for what an expression outside a grammar can hold,
// that is no rule.
template<class A>
struct lexeme
{
    using is_peg = void;
    A kid{};

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = detail::expr_result_t<Ctx, A>;
    template<class Ctx>
    static constexpr bool produces_node = A::template produces_node<Ctx>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::bind_expr<void, false>(kid).parse(ctx);
    }
};

// commit(e): an explicit lexical region for cut. A failure after cut is an
// Abort; a successful region leaves no commitment behind for its caller.
template<class A>
struct commit
{
    using is_peg = void;
    A kid{};

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = detail::expr_result_t<Ctx, A>;
    template<class Ctx>
    static constexpr bool produces_node = A::template produces_node<Ctx>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return commit<std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        ctx.init_cut(Ctx::Scope::commit);
        const detail::ScopeGuard close_scope{[&ctx] { ctx.remove_cut(); }};
        auto result = kid.parse(ctx);
        if (!result.success && !result.aborted && ctx.cut()) {
            result.aborted = true;
        }
        return result;
    }
};

// attempt(e): the only explicit downgrade from Abort to an ordinary failure.
// It is also a control boundary: an outer armed commit is hidden inside e.
template<class A>
struct attempt
{
    using is_peg = void;
    A kid{};

    static constexpr std::size_t arity = 1;

    template<class Ctx>
    using result_type = detail::expr_result_t<Ctx, A>;
    template<class Ctx>
    static constexpr bool produces_node = A::template produces_node<Ctx>;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return attempt<std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        const std::size_t start = ctx.mark();
        ctx.init_cut(Ctx::Scope::attempt);
        const detail::ScopeGuard close_scope{[&ctx] { ctx.remove_cut(); }};
        auto result = kid.parse(ctx);
        if (!result.success) {
            ctx.reset(start);
            result.aborted = false;
        }
        return result;
    }
};

// cut: arm the nearest visible commit region. The grammar binding rejects a
// cut whose lexical path crosses anything other than sequence/choice/lexeme.
struct cut_t
{
    using is_peg = void;

    static constexpr std::size_t arity = 0;

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        ctx.cut(true);
        return {true, nullptr};
    }
};
inline constexpr cut_t cut{};

// ---------------------------------------------------------------------------
// Operators (found by ADL; only peg types and character operands match)
// ---------------------------------------------------------------------------

namespace detail
{

template<class T>
struct is_seq : std::false_type
{};
template<bool S, class... A>
struct is_seq<seq<S, A...>> : std::true_type
{};
template<class T>
inline constexpr bool is_seq_v = is_seq<T>::value;

template<class T>
struct is_alt : std::false_type
{};
template<class... A>
struct is_alt<alt<A...>> : std::true_type
{};
template<class T>
inline constexpr bool is_alt_v = is_alt<T>::value;

// make_seq / make_alt: a >> b flattens, so (a >> b) >> c is one sequence of
// a, b and c, whatever either side's shape. The list the chain grows by is
// the left one (a >> b >> c is append), which is the cheap step; a
// parenthesised right operand costs a full rebuild. What these build is an
// expression as written: it skips.
template<bool S, class... A, bool T, class... B>
[[nodiscard]] constexpr auto make_seq(const seq<S, A...>& l, const seq<T, B...>& r)
{
    return seq<true, A..., B...>{concat_children(l.kids, r.kids)};
}
template<bool S, class... A, class E>
    requires(!is_seq_v<E>)
[[nodiscard]] constexpr auto make_seq(const seq<S, A...>& l, const E& r)
{
    return seq<true, A..., E>{append_child(l.kids, r)};
}
template<class E, bool T, class... B>
    requires(!is_seq_v<E>)
[[nodiscard]] constexpr auto make_seq(const E& l, const seq<T, B...>& r)
{
    return seq<true, E, B...>{prepend_child(l, r.kids)};
}
template<class E, class F>
    requires(!is_seq_v<E> && !is_seq_v<F>)
[[nodiscard]] constexpr auto make_seq(const E& l, const F& r)
{
    return seq<true, E, F>{child_list<E, F>{l, r}};
}

template<class... A, class... B>
[[nodiscard]] constexpr auto make_alt(const alt<A...>& l, const alt<B...>& r)
{
    return alt<A..., B...>{concat_children(l.kids, r.kids)};
}
template<class... A, class E>
    requires(!is_alt_v<E>)
[[nodiscard]] constexpr auto make_alt(const alt<A...>& l, const E& r)
{
    return alt<A..., E>{append_child(l.kids, r)};
}
template<class E, class... B>
    requires(!is_alt_v<E>)
[[nodiscard]] constexpr auto make_alt(const E& l, const alt<B...>& r)
{
    return alt<E, B...>{prepend_child(l, r.kids)};
}
template<class E, class F>
    requires(!is_alt_v<E> && !is_alt_v<F>)
[[nodiscard]] constexpr auto make_alt(const E& l, const F& r)
{
    return alt<E, F>{child_list<E, F>{l, r}};
}

// *e, +e, -e are idempotent: **e is *e.
template<class T>
inline constexpr bool is_star_v = false;
template<bool S, class A>
inline constexpr bool is_star_v<star<S, A>> = true;
template<class T>
inline constexpr bool is_plus_v = false;
template<bool S, class A>
inline constexpr bool is_plus_v<plus<S, A>> = true;
template<class T>
inline constexpr bool is_opt_v = false;
template<bool S, class A>
inline constexpr bool is_opt_v<opt<S, A>> = true;
template<class T>
inline constexpr bool is_times_v = false;
template<bool S, class A>
inline constexpr bool is_times_v<times<S, A>> = true;

// The unary containers carry the child type at depth 1.
template<class E>
struct child;
template<bool S, class A>
struct child<star<S, A>>
{
    using type = A;
};
template<bool S, class A>
struct child<plus<S, A>>
{
    using type = A;
};
template<bool S, class A>
struct child<times<S, A>>
{
    using type = A;
};
template<bool S, class A>
struct child<opt<S, A>>
{
    using type = A;
};
template<class A>
struct child<lexeme<A>>
{
    using type = A;
};
template<class E>
using child_t = typename child<E>::type;

template<class T>
inline constexpr bool is_tuple_v = false;
template<class... Ts>
inline constexpr bool is_tuple_v<std::tuple<Ts...>> = true;

} // namespace detail

template<class L, class R>
    requires(PegExpr<L> || PegExpr<R>)
[[nodiscard]] constexpr auto operator>>(L l, R r)
{
    return detail::make_seq(detail::as_expr(l), detail::as_expr(r));
}

template<class L, class R>
    requires(PegExpr<L> || PegExpr<R>)
[[nodiscard]] constexpr auto operator|(L l, R r)
{
    return detail::make_alt(detail::as_expr(l), detail::as_expr(r));
}

// Prefix repetition. (No `!!e` / `& &e` collapsing: those v1 overloads did
// not compile and are gone.)
template<PegExpr E>
    requires(!detail::is_star_v<E>)
[[nodiscard]] constexpr auto operator*(E e)
{
    return star<true, E>{e};
}
template<PegExpr E>
    requires detail::is_star_v<E>
[[nodiscard]] constexpr auto operator*(E e)
{
    return e;
}
template<PegExpr E>
    requires(!detail::is_plus_v<E>)
[[nodiscard]] constexpr auto operator+(E e)
{
    return plus<true, E>{e};
}
template<PegExpr E>
    requires detail::is_plus_v<E>
[[nodiscard]] constexpr auto operator+(E e)
{
    return e;
}
template<PegExpr E>
    requires(!detail::is_opt_v<E>)
[[nodiscard]] constexpr auto operator-(E e)
{
    return opt<true, E>{e};
}
template<PegExpr E>
    requires detail::is_opt_v<E>
[[nodiscard]] constexpr auto operator-(E e)
{
    return e;
}

template<PegExpr E>
[[nodiscard]] constexpr auto operator!(E e)
{
    return not_<E>{e};
}

// NB: peglib overloads unary operator& as the and-predicate. It is
// constrained to peg expression types; use std::addressof elsewhere.
template<PegExpr E>
[[nodiscard]] constexpr auto operator&(E e)
{
    return and_<E>{e};
}

template<PegExpr E>
[[nodiscard]] constexpr auto operator*(std::size_t n, E e)
{
    return times<true, E>{e, n};
}

namespace detail
{

// One rule entity per (grammar, rule, Context type, skip mode); defined below.
template<class G, class Tag, class Ctx, bool Skip = true>
const RuleEntity<Ctx>& rule_entity();

// The grammar-bound rule reference: resolves the rule's entity for this
// Context type and skip mode, and applies it (memo, left recursion,
// recovery). The same rule reached below lexeme(e) and reached elsewhere is
// two references to two entities: one body, parsed with its joints skipping
// and parsed with them not skipping. The memo keys by entity, so the two
// never read each other's entries.
template<class G, class Tag, bool Skip>
struct bound_rule
{
    using is_peg = void;
    using grammar = G;
    using tag = Tag;

    template<class Ctx>
    using result_type = rule_result<typename G::node_type, Tag>;
    template<class Ctx>
    static constexpr bool produces_node = !std::is_void_v<result_type<Ctx>>;

    template<class Ctx>
    ParseResult parse(Ctx& ctx) const
    {
        return rule_entity<G, Tag, Ctx, Skip>().match(ctx);
    }
};

template<class T>
inline constexpr bool is_bound_rule_v = false;
template<class G, class Tag, bool Skip>
inline constexpr bool is_bound_rule_v<bound_rule<G, Tag, Skip>> = true;

template<class G, class Tag>
[[nodiscard]] constexpr std::string_view label_of() noexcept
{
    if constexpr (Tag::template has_label<G>()) {
        return std::string_view{Tag::template label<G>()};
    } else {
        return {};
    }
}

// The type a rule's recovery spec is kept in: the one its builder returned
// (PEG_RECOVER keeps it), or RecoverSpec for a rule without one.
template<class G, class Tag, bool Has = Tag::template has_recover<G>()>
struct recover_spec_type
{
    using type = RecoverSpec;
};
template<class G, class Tag>
struct recover_spec_type<G, Tag, true>
{
    using type = std::remove_cvref_t<decltype(Tag::template recover<G>())>;
};

template<class G, class Tag>
using recover_spec_t = typename recover_spec_type<G, Tag>::type;

// The rule's spec, in the type it was built as; null when the rule has none.
template<class G, class Tag>
[[nodiscard]] constexpr const recover_spec_t<G, Tag>* recover_of() noexcept
{
    if constexpr (Tag::template has_recover<G>()) {
        return std::addressof(Tag::template recover<G>());
    } else {
        return nullptr;
    }
}

// A separated-list action may replace (first, rest) with one vector. The
// legacy signature wins if both forms are callable, preserving generic and
// overloaded actions written for the ordinary body result.
template<class G, class Tag, class Ctx>
constexpr bool direct_separated_list_action()
{
    if constexpr (!Tag::template has_action<G>()) {
        return false;
    } else {
        using Body = bind_t<G, decltype(Tag::template body<G>())>;
        if constexpr (!SeparatedListFold<Body, Ctx>::value) {
            return false;
        } else {
            using Action = std::remove_cv_t<decltype(Tag::template action<G>())>;
            using Result = rule_result<typename G::node_type, Tag>;
            using BodyResult = expr_result_t<Ctx, Body>;
            if constexpr (action_matches_v<Action, Ctx, Result, flat_args_t<BodyResult>>) {
                return false;
            } else {
                using Item = typename SeparatedListShape<Body>::ItemType;
                using List = std::vector<expr_result_t<Ctx, Item>>;
                return action_matches_v<Action, Ctx, Result, typelist<List>>;
            }
        }
    }
}

// Does the rule's ACT accept the body's results, and return the rule's
// result type? (action_matches lists the forms.) rule_entity asserts it; the
// fold asks the same question, so a mismatch is reported exactly once.
template<class G, class Tag, class Ctx>
constexpr bool action_fits()
{
    if constexpr (!Tag::template has_action<G>()) {
        return true;
    } else if constexpr (direct_separated_list_action<G, Tag, Ctx>()) {
        return true;
    } else {
        using Body = bind_t<G, decltype(Tag::template body<G>())>;
        using Action = std::remove_cv_t<decltype(Tag::template action<G>())>;
        return action_matches_v<Action,
                                Ctx,
                                rule_result<typename G::node_type, Tag>,
                                flat_args_t<expr_result_t<Ctx, Body>>>;
    }
}

// Whether binding this rule body is a constant expression. The capture
// executor and the ordinary rule entity use the same probe so literal bodies
// can have namespace-scope storage while dynamic bodies keep lazy initialization.
template<class G, class Tag, bool Skip, class = void>
inline constexpr bool constexpr_rule_body_v = false;
template<class G, class Tag, bool Skip>
inline constexpr bool constexpr_rule_body_v<
    G,
    Tag,
    Skip,
    std::void_t<std::integral_constant<int, (bind_expr<G, Skip>(Tag::template body<G>()), 0)>>> =
    true;

// Namespace-scope storage avoids a thread-safety initialization guard on every
// rule application. A dynamic body or recovery specification retains the lazy
// path below: constructing a recovery entity can report a type mismatch as a
// parse-time exception, which must not move to program initialization.
template<class G, class Tag, class Ctx, bool Skip>
    requires(constexpr_rule_body_v<G, Tag, Skip> && !Tag::template has_recover<G>())
inline const RuleEntity<Ctx> rule_entity_storage{
    Tag::name,
    label_of<G, Tag>(),
    recover_of<G, Tag>(),
    bind_t<G, decltype(Tag::template body<G>()), Skip>::template produces_node<Ctx>,
    !std::is_void_v<rule_result<typename G::node_type, Tag>>,
    rule_number<Tag>(),
    bind_expr<G, Skip>(Tag::template body<G>())};

// One rule entity per (grammar, rule, Context type, skip mode). Literal bodies
// without recovery use rule_entity_storage; the other entities are function-
// local statics, built on first use from the rule's body, bound in that mode.
// Building one instantiates the body's parse code, which instantiates the
// entities of the rules it references in the same mode - so every check below
// runs for each rule reachable from the entry, and mutual recursion is just
// mutually recursive function templates. A rule used in both modes has two
// entities and one rule number (detail::rule_number), so a node is known for
// its rule whichever of the two parsed it.
//
// `Tag` must be a rule of `G`. A handle of another grammar (G::parse(H::r, ctx),
// PEG_START(H::r)) fails here, naming H's body function, which is not a member
// of G. That is a hard error rather than a static_assert: body() has a
// deduced return type, so probing it instantiates it.
template<class G, class Tag, class Ctx, bool Skip>
const RuleEntity<Ctx>& rule_entity()
{
    using Expr = decltype(Tag::template body<G>());
    static_assert(PegExpr<Expr>,
                  "peglib: RULE(name): the body must be a peg expression. A lone character "
                  "is not one: write lit(\"x\") or rng('x', 'x')");
    static_assert(detail::cut_check<Expr>::value,
                  "peglib: invalid cut/commit nesting in RULE(name)");
    using Body = bind_t<G, Expr, Skip>;
    using Result = rule_result<typename G::node_type, Tag>;
    using BodyResult = typename Body::template result_type<Ctx>;
    if constexpr (!Tag::template has_action<G>()) {
        // A rule without an action is transparent: it passes its body's
        // result through, or yields a default-constructed value for a void body.
        static_assert(std::is_void_v<BodyResult> || std::is_same_v<BodyResult, Result>,
                      "peglib: rule without ACT: the body's result type must be the rule's "
                      "result type (or void); add ACT(name) to convert");
    }
    if constexpr (Tag::template has_recover<G>()) {
        // A spec is written where the grammar is, which does not know the
        // Context's element type; the two meet here. (recover() hands the spec
        // back by reference: strip that before looking inside.)
        using Spec = typename detail::recover_spec_type<G, Tag>::type;
        using Element = typename Ctx::value_type;
        if constexpr (requires { typename Spec::predicate_type; }) {
            static_assert(std::predicate<typename Spec::predicate_type, const Element&>,
                          "peglib: PEG_RECOVER(name, recover_predicate(...)): the predicate is not "
                          "callable as bool(const Element&), with the Context's element type");
        }
        if constexpr (std::derived_from<Spec, SyncSetSpec>) {
            static_assert(detail::sync_key<Element> || detail::has_sync_id<Element>,
                          "peglib: PEG_RECOVER(name, sync_set(...)): the Context's element type is "
                          "not an integer or an enum and has no .id to compare with the set; use "
                          "recover_predicate");
        }
        if constexpr (std::derived_from<Spec, EolSpec>) {
            static_assert(std::is_integral_v<Element>,
                          "peglib: PEG_RECOVER(name, recover_eol()): the Context's element type is "
                          "not a character; use recover_predicate");
        }
    }
    // The action's signature is checked against the body's results here,
    // where the Context type is known. The fold instantiates this entity
    // too, so a grammar is checked the same way whichever entry is used.
    static_assert(action_fits<G, Tag, Ctx>(),
                  "peglib: ACT(name): the action must be callable as Result(Context&, Span, "
                  "<the rule body's results>...) and return the rule's result type; a "
                  "separated list may instead take one vector of all its elements; the "
                  "Context and Span parameters may be omitted");
    if constexpr (constexpr_rule_body_v<G, Tag, Skip> && !Tag::template has_recover<G>()) {
        return rule_entity_storage<G, Tag, Ctx, Skip>;
    } else {
        static const RuleEntity<Ctx> entity{Tag::name,
                                            label_of<G, Tag>(),
                                            recover_of<G, Tag>(),
                                            Body::template produces_node<Ctx>,
                                            !std::is_void_v<Result>,
                                            rule_number<Tag>(),
                                            bind_expr<G, Skip>(Tag::template body<G>())};
        return entity;
    }
}

} // namespace detail
} // namespace peg
