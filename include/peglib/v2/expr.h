// Expression types (v2 engine kernel, parse side): sequence, alternation, the
// repetition family (* + n* ?), predicates (! &), cut, lexeme - plus the rule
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
// their grammar. bind_expr<G>(body) substitutes every rule reference with
// bound_rule<G, Tag>, which resolves the rule's entity statically. No runtime
// name table, no lookup.
#pragma once
#include "peglib/v2/leaves.h"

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
template<class... A>
struct seq;
template<class... A>
struct alt;
template<class A>
struct star;
template<class A>
struct plus;
template<class A>
struct opt;
template<class A>
struct times;
template<class A>
struct not_;
template<class A>
struct and_;
template<class A>
struct lexeme;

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
// can name it; defined after the expression types.
template<class G, class Tag>
struct bound_rule;

template<class G, class E>
struct bind_type;
template<class G, class E>
using bind_t = typename bind_type<G, E>::type;

template<class G, class E>
struct bind_type
{
    using type = E; // a leaf
};
template<class G, class... A>
struct bind_type<G, seq<A...>>
{
    using type = seq<typename bind_type<G, A>::type...>;
};
template<class G, class... A>
struct bind_type<G, alt<A...>>
{
    using type = alt<typename bind_type<G, A>::type...>;
};
template<class G, class A>
struct bind_type<G, star<A>>
{
    using type = star<bind_t<G, A>>;
};
template<class G, class A>
struct bind_type<G, plus<A>>
{
    using type = plus<bind_t<G, A>>;
};
template<class G, class A>
struct bind_type<G, opt<A>>
{
    using type = opt<bind_t<G, A>>;
};
template<class G, class A>
struct bind_type<G, times<A>>
{
    using type = times<bind_t<G, A>>;
};
template<class G, class A>
struct bind_type<G, not_<A>>
{
    using type = not_<bind_t<G, A>>;
};
template<class G, class A>
struct bind_type<G, and_<A>>
{
    using type = and_<bind_t<G, A>>;
};
template<class G, class A>
struct bind_type<G, lexeme<A>>
{
    using type = lexeme<bind_t<G, A>>;
};
template<class G, class Tag>
struct bind_type<G, rule_ref<Tag>>
{
    using type = bound_rule<G, Tag>;
};

// A container (seq, alt and the unary ones) hands out its children as a pack:
// map_children(f) calls f(child...). rebuild() takes the same pack back.
template<class E>
inline constexpr bool is_container_v =
    requires(const E& e) { e.map_children([](const auto & ...) {}); };

// bind_expr<G>(e): the same expression with every rule reference bound to G.
// Containers rebuild themselves over their bound children (`rebuild`).
template<class G, class E>
constexpr bind_t<G, E> bind_expr(const E& e)
{
    if constexpr (is_container_v<E>) {
        return e.map_children([&](const auto&... k) { return e.rebuild(bind_expr<G>(k)...); });
    } else if constexpr (requires { typename E::tag; }) {
        return bound_rule<G, typename E::tag>{};
    } else {
        return e;
    }
}

// ---------------------------------------------------------------------------
// Shared parse loops
// ---------------------------------------------------------------------------

// The loop behind * + n* ?. `node_out` says whether the repetition produces
// a node (its result type is non-void); then every child that produces one
// is appended as it matches.
//
// Cut escalation is asymmetric: unbounded (* +, max_rep < 0) rethrows a
// cut-committed child failure as peg::ParseError; bounded (? n*e) stops on
// failure and returns the iterations matched so far, since a bounded
// repetition legitimately admits fewer matches.
template<class Ctx, class ChildFn>
ParseResult repeat_parse(
    Ctx& ctx, ChildFn parse_child, std::size_t min_rep, std::int64_t max_rep, bool node_out)
{
    ctx.init_cut();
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
        if (loop > 0) {
            ctx.run_skipper();
        }
        const std::size_t start_state = ctx.mark();
        ctx.cut(false); // the flag belongs to the current iteration
        auto result = parse_child(ctx);
        if (!result.success) {
            exited_via_failure = true;
            break;
        }
        ++loop;
        last_success_pos = ctx.mark();
        if (node != nullptr && result.node != nullptr) {
            node->children.push_back(result.node);
        }
        if (ctx.mark() == start_state) {
            break; // no progress
        }
    }

    // An unbounded repetition escalates a cut-committed failure. Checked
    // before the min_rep return: v1 returned the plain failure first, so +e
    // swallowed a cut that e e* escalated (I6).
    if (max_rep < 0 && exited_via_failure && ctx.cut()) {
        throw ParseError{ctx.furthest_failure_pos(), ctx.expected()};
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
    }
    return {true, node};
}

// The body of ! and &: the operand runs speculatively, its input is rewound,
// its tree discarded. The predicate pushes its own cut scope, so a cut inside
// it commits to nothing outside it (I6).
template<class Ctx, class ChildFn>
bool predicate_parse(Ctx& ctx, ChildFn parse_child, bool negate)
{
    ctx.init_cut();
    const ScopeGuard close_scope{[&ctx] { ctx.remove_cut(); }};
    const std::size_t init_pos = ctx.mark();
    const bool ok = parse_child(ctx);
    ctx.reset(init_pos);
    return negate ? !ok : ok;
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
// adjacent children (index > 0). Result: the children's non-void results, 0
// -> void, 1 -> T, more -> std::tuple.
template<class... A>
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
    template<class... K>
    [[nodiscard]] constexpr auto rebuild(K&&... k) const
    {
        return seq<std::remove_cvref_t<K>...>{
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
        if (parse_rest<0>(ctx, r.node)) {
            if (r.node != nullptr) {
                r.node->end = ctx.mark();
            }
            return r;
        }
        ctx.reset(start);
        return {false, nullptr};
    }

private:
    template<std::size_t I, class Ctx>
    bool parse_rest(Ctx& ctx, peg::TreeNode* node) const
    {
        if constexpr (I < sizeof...(A)) {
            if constexpr (I > 0) {
                ctx.run_skipper();
            }
            using E = std::remove_cvref_t<decltype(detail::get<I>(kids))>;
            auto r = detail::get<I>(kids).parse(ctx);
            if (!r.success) {
                return false;
            }
            if constexpr (E::template produces_node<Ctx>) {
                node->children.push_back(r.node);
            }
            return parse_rest<I + 1>(ctx, node);
        } else {
            // In the else branch rather than after the if: MSVC reports C4702
            // (unreachable code, an error under /W4 /WX) for a statement after
            // an if-constexpr block whose taken branch always returns.
            return true;
        }
    }
};

// Tries the branches in order; the first success wins. A failure after a cut
// in this scope throws peg::ParseError. Result: the branches' (common) type.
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
        ctx.init_cut();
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
                    }
                    r.node = node;
                }
                return r;
            }
            if (ctx.cut()) {
                throw ParseError{ctx.furthest_failure_pos(), ctx.expected()};
            }
            ctx.reset(start);
            return parse_branch<I + 1>(ctx, start);
        } else {
            return {false, nullptr}; // else, not after the if: see seq::parse_rest
        }
    }
};

// The unary containers. lexeme forwards its result type and node production
// to its child; the others derive theirs.
template<class A>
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
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return star<std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::repeat_parse(
            ctx, [&](Ctx& c) { return kid.parse(c); }, 0, -1, produces_node<Ctx>);
    }
};

template<class A>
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
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return plus<std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::repeat_parse(
            ctx, [&](Ctx& c) { return kid.parse(c); }, 1, -1, produces_node<Ctx>);
    }
};

// n * e: exactly n times. The count is a runtime value (it is an ordinary
// function argument), so the result is std::vector<T>, not std::array.
template<class A>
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
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return times<std::remove_cvref_t<K>>{std::forward<K>(k), n};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::repeat_parse(
            ctx,
            [&](Ctx& c) { return kid.parse(c); },
            n,
            static_cast<std::int64_t>(n),
            produces_node<Ctx>);
    }
};

// -e: e or nothing. Result std::optional<T>.
template<class A>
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
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return opt<std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        return detail::repeat_parse(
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
        const bool ok =
            detail::predicate_parse(ctx, [&](Ctx& c) { return kid.parse(c).success; }, true);
        return {ok, nullptr};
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
        const bool ok =
            detail::predicate_parse(ctx, [&](Ctx& c) { return kid.parse(c).success; }, false);
        return {ok, nullptr};
    }
};

// lexeme(e): auto-skip is off inside e. Same result and node as e.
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
    template<class K>
    [[nodiscard]] constexpr auto rebuild(K&& k) const
    {
        return lexeme<std::remove_cvref_t<K>>{std::forward<K>(k)};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        const bool prev = ctx.skip_enabled();
        ctx.skip_enabled(false);
        const detail::ScopeGuard restore{[&ctx, prev] { ctx.skip_enabled(prev); }};
        return kid.parse(ctx);
    }
};

// cut: commits the current alternation / repetition scope. A later failure in
// that scope throws peg::ParseError.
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
template<class... A>
struct is_seq<seq<A...>> : std::true_type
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

// make_seq / make_alt: a >> b flattens, so (a >> b) >> c is seq<a, b, c>.
// The list the chain grows by is the left one (a >> b >> c is append), which
// is the cheap step; a parenthesised right operand costs a full rebuild.
template<class... A, class... B>
[[nodiscard]] constexpr auto make_seq(const seq<A...>& l, const seq<B...>& r)
{
    return seq<A..., B...>{concat_children(l.kids, r.kids)};
}
template<class... A, class E>
    requires(!is_seq_v<E>)
[[nodiscard]] constexpr auto make_seq(const seq<A...>& l, const E& r)
{
    return seq<A..., E>{append_child(l.kids, r)};
}
template<class E, class... B>
    requires(!is_seq_v<E>)
[[nodiscard]] constexpr auto make_seq(const E& l, const seq<B...>& r)
{
    return seq<E, B...>{prepend_child(l, r.kids)};
}
template<class E, class F>
    requires(!is_seq_v<E> && !is_seq_v<F>)
[[nodiscard]] constexpr auto make_seq(const E& l, const F& r)
{
    return seq<E, F>{child_list<E, F>{l, r}};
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
template<class A>
inline constexpr bool is_star_v<star<A>> = true;
template<class T>
inline constexpr bool is_plus_v = false;
template<class A>
inline constexpr bool is_plus_v<plus<A>> = true;
template<class T>
inline constexpr bool is_opt_v = false;
template<class A>
inline constexpr bool is_opt_v<opt<A>> = true;
template<class T>
inline constexpr bool is_times_v = false;
template<class A>
inline constexpr bool is_times_v<times<A>> = true;

// The unary containers carry the child type at depth 1.
template<class E>
struct child;
template<class A>
struct child<star<A>>
{
    using type = A;
};
template<class A>
struct child<plus<A>>
{
    using type = A;
};
template<class A>
struct child<times<A>>
{
    using type = A;
};
template<class A>
struct child<opt<A>>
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
inline constexpr bool is_lexeme_v = false;
template<class A>
inline constexpr bool is_lexeme_v<lexeme<A>> = true;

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
    return star<E>{e};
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
    return plus<E>{e};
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
    return opt<E>{e};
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
    return times<E>{e, n};
}

namespace detail
{

// One rule entity per (grammar, rule, Context type); defined below.
template<class G, class Tag, class Ctx>
const RuleEntity<Ctx>& rule_entity();

// The grammar-bound rule reference: resolves the rule's entity for this
// Context type and applies it (memo, left recursion, recovery).
template<class G, class Tag>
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
        return rule_entity<G, Tag, Ctx>().match(ctx);
    }
};

template<class T>
inline constexpr bool is_bound_rule_v = false;
template<class G, class Tag>
inline constexpr bool is_bound_rule_v<bound_rule<G, Tag>> = true;

template<class G, class Tag>
[[nodiscard]] constexpr std::string_view label_of() noexcept
{
    if constexpr (Tag::template has_label<G>()) {
        return std::string_view{Tag::template label<G>()};
    } else {
        return {};
    }
}

template<class G, class Tag>
[[nodiscard]] constexpr const RecoverSpec* recover_of() noexcept
{
    if constexpr (Tag::template has_recover<G>()) {
        return std::addressof(Tag::template recover<G>());
    } else {
        return nullptr;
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
    } else {
        using Body = bind_t<G, decltype(Tag::template body<G>())>;
        using Action = std::remove_cv_t<decltype(Tag::template action<G>())>;
        return action_matches_v<Action,
                                Ctx,
                                rule_result<typename G::node_type, Tag>,
                                flat_args_t<expr_result_t<Ctx, Body>>>;
    }
}

// One rule entity per (grammar, rule, Context type): a function-local
// static, built on first use from the rule's body. Building it instantiates
// the body's parse code, which instantiates the entities of the rules it
// references - so every check below runs for each rule reachable from the
// entry, and mutual recursion is just mutually recursive function templates.
//
// `Tag` must be a rule of `G`. A handle of another grammar (G::parse(H::r, ctx),
// PEG_START(H::r)) fails here, naming H's body function, which is not a member
// of G. That is a hard error rather than a static_assert: body() has a
// deduced return type, so probing it instantiates it.
template<class G, class Tag, class Ctx>
const RuleEntity<Ctx>& rule_entity()
{
    using Expr = decltype(Tag::template body<G>());
    static_assert(PegExpr<Expr>,
                  "peglib: RULE(name): the body must be a peg expression. A lone character "
                  "is not one: write lit(\"x\") or rng('x', 'x')");
    using Body = bind_t<G, Expr>;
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
        // A predicate recovery spec is written for one element type; a grammar
        // does not know the Context's, so the two meet here. (recover() hands
        // the spec back by reference: strip that before looking inside.)
        using Spec = std::remove_cvref_t<decltype(Tag::template recover<G>())>;
        if constexpr (requires { typename Spec::element_type; }) {
            static_assert(std::is_same_v<typename Spec::element_type, typename Ctx::value_type>,
                          "peglib: PEG_RECOVER(name, recover_predicate(...)): the predicate's "
                          "element type is not the Context's element type");
        }
    }
    // The action's signature is checked against the body's results here,
    // where the Context type is known. The fold instantiates this entity
    // too, so a grammar is checked the same way whichever entry is used.
    static_assert(action_fits<G, Tag, Ctx>(),
                  "peglib: ACT(name): the action must be callable as Result(Context&, Span, "
                  "<the rule body's results>...) and return the rule's result type; the "
                  "Context and Span parameters may be omitted");
    static const RuleEntity<Ctx> entity{Tag::name,
                                        label_of<G, Tag>(),
                                        recover_of<G, Tag>(),
                                        Body::template produces_node<Ctx>,
                                        bind_expr<G>(Tag::template body<G>())};
    return entity;
}

} // namespace detail
} // namespace peg
