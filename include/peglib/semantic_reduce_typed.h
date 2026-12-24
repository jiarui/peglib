// Static plan side of heterogeneous typed reduction. R0 provides C++20 rule
// result deduction for typed SemanticActions: optional RULE(name, T) anchors
// plus fixed-point seed propagation from non-recursive branches, followed by
// full branch outcome verification. Recursive argument/EntryCursor traversal
// itself lands in R2. Depends only on SemanticActions, not on executors.
#pragma once

#include "peglib/semantic_actions.h"

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>

namespace peg
{
namespace detail
{

// ---- Type-level rule result deduction ------------------------------------
//
// MSVC class-body instantiation constraint (verified on MSVC 19.51):
// for G deriving from recognition_grammar<G> there is no G::node_type, while
// bound_rule<G, Tag, Skip> declares
//   template<class Ctx> using result_type = rule_result<G::node_type, Tag>;
// which MSVC checks eagerly when the bound_rule class body is instantiated.
// Instantiating seq/alt class bodies (their slot<T, I> holds a T value) or
// querying is_container_v / map_children / expr_result on a bound expression
// therefore fails to compile. Conversely:
//   - class template partial specialization matching on node_value<seq<...>>
//     or AllBranchesMatch<..., typelist<B...>, ...> does NOT instantiate the
//     matched AST node types themselves;
//   - zero-argument consteval functions taking all AST types as explicit
//     template arguments (or static run() member templates) are safe;
//   - by-value function/lambda arguments are safe ONLY for values that never
//     contain bound_rule: box<V>/no_value results and typelist<RuleBinding...>
//     or typelist<Tag...> (rule tags, not bound_rule). Never pass a typelist of
//     bound expression nodes or std::type_identity<bound_rule> by value.

template<class H, class List>
struct PrependList;
template<class H, class... Ts>
struct PrependList<H, typelist<Ts...>>
{
    using type = typelist<H, Ts...>;
};
template<class H, class List>
using prepend_list_t = typename PrependList<H, List>::type;

template<class A, class B>
struct ConcatTwo;
template<class... A, class... B>
struct ConcatTwo<typelist<A...>, typelist<B...>>
{
    using type = typelist<A..., B...>;
};
template<class A, class B>
using concat_two_t = typename ConcatTwo<A, B>::type;

template<class... Lists>
struct ConcatLists;
template<>
struct ConcatLists<>
{
    using type = typelist<>;
};
template<class Head, class... Tail>
struct ConcatLists<Head, Tail...>
{
    using type = concat_two_t<Head, typename ConcatLists<Tail...>::type>;
};

template<class T, class List>
struct ListContains;
template<class T, class... Ts>
struct ListContains<T, typelist<Ts...>> : std::bool_constant<(std::is_same_v<T, Ts> || ...)>
{};

template<class T, class List, bool = ListContains<T, List>::value>
struct AddUniqueList;
template<class T, class List>
struct AddUniqueList<T, List, true>
{
    using type = List;
};
template<class T, class List>
struct AddUniqueList<T, List, false>
{
    using type = prepend_list_t<T, List>;
};
template<class T, class List>
using add_unique_list_t = typename AddUniqueList<T, List>::type;

template<class T>
using box = std::type_identity<T>;

struct no_value
{};

template<class B>
concept boxed = requires { typename B::type; };

template<class Tag, class R>
struct RuleBinding
{
    using tag = Tag;
    using type = R;
};

// Linear lookup over RuleBinding entries (no base-class chain per step).
// Returns box<R> when found and no_value otherwise.
template<class Tag>
consteval auto find_binding(typelist<>)
{
    return no_value{};
}

template<class Tag, class Head, class... Rest>
consteval auto find_binding(typelist<Head, Rest...>)
{
    if constexpr (std::is_same_v<Tag, typename Head::tag>) {
        return box<typename Head::type>{};
    } else {
        return find_binding<Tag>(typelist<Rest...>{});
    }
}

template<class Tag, class List>
concept HasListBinding = boxed<decltype(find_binding<Tag>(List{}))>;

// Fallback input context only used when callers query rule_semantic_value_t /
// TypedRuleFor / ParseResult without an explicit Ctx. Real parse(ctx, ...)
// entry points always pass the actual input Ctx (whose value_type is the true
// element type of tok), so grammars need not declare element_type for parse.
template<class G, class = void>
struct grammar_element
{
    using type = char;
};
template<class G>
    requires requires { typename G::element_type; }
struct grammar_element<G, void>
{
    using type = typename G::element_type;
};
template<class G>
using grammar_element_t = typename grammar_element<G>::type;

template<class Element>
struct SemanticInputContext
{
    using value_type = Element;
};

template<class G>
using default_rule_context_t = SemanticInputContext<grammar_element_t<G>>;

// Pure table lookup used inside relaxation: never expands other rule bodies.
// Priority: fixed Actions::value_type, then RULE(name, T) declared anchor, then
// current map binding. Checking declared before Map guarantees an anchor is
// never shadowed by an inferred candidate.
template<class Tag, class Actions, class Map>
consteval auto lookup_rule()
{
    if constexpr (FixedValueActions<Actions>) {
        return box<typename std::remove_cvref_t<Actions>::value_type>{};
    } else if constexpr (!std::is_void_v<tag_declared_t<Tag>>) {
        return box<tag_declared_t<Tag>>{};
    } else {
        return find_binding<Tag>(Map{});
    }
}

// Positional arguments one node contributes to an enclosing sequence or a
// rule branch: void contributes nothing, any non-void V contributes ONE V
// (so a child whose value is std::tuple<...> stays a single tuple argument).
template<class V>
consteval auto value_args(box<V>)
{
    if constexpr (std::is_void_v<V>) {
        return typelist<>{};
    } else {
        return typelist<V>{};
    }
}

consteval auto value_args(no_value)
{
    return no_value{};
}

template<class... Bs>
consteval auto non_void_boxes_to_args(Bs...)
{
    if constexpr (!(boxed<Bs> && ...)) {
        return no_value{};
    } else {
        using Args = typename ConcatLists<std::conditional_t<std::is_void_v<typename Bs::type>,
                                                             typelist<>,
                                                             typelist<typename Bs::type>>...>::type;
        return Args{};
    }
}

// Single expression node value box (box<V> or no_value) for nesting inside
// repetition/optional/alternation. node_value<E> depends only on the AST node
// type E; the changing relaxation environment is a function template
// parameter pack on run(), so one node_value<E> class serves all passes.
template<class E>
struct node_value
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        if constexpr (requires { typename expr_result<Ctx, E>::type; }) {
            return box<expr_result_t<Ctx, E>>{};
        } else {
            return no_value{};
        }
    }
};

struct VoidNodeValue
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return box<void>{};
    }
};

template<class A>
struct RepValueOf
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        using Child = decltype(node_value<A>::template run<G, Ctx, Actions, Map>());
        if constexpr (boxed<Child>) {
            return box<rep_of_t<typename Child::type>>{};
        } else {
            return no_value{};
        }
    }
};

template<class A>
struct OptValueOf
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        using Child = decltype(node_value<A>::template run<G, Ctx, Actions, Map>());
        if constexpr (boxed<Child>) {
            return box<opt_of_t<typename Child::type>>{};
        } else {
            return no_value{};
        }
    }
};

template<class... Bs>
consteval auto seq_value_from(Bs...)
{
    if constexpr (!(boxed<Bs> && ...)) {
        return no_value{};
    } else {
        using Values =
            typename ConcatLists<std::conditional_t<std::is_void_v<typename Bs::type>,
                                                    typelist<>,
                                                    typelist<typename Bs::type>>...>::type;
        return box<collapse_t<Values>>{};
    }
}

template<class... Vs>
consteval auto common_value_box(typelist<Vs...>)
{
    if constexpr (sizeof...(Vs) == 0) {
        return no_value{};
    } else {
        using T0 = typename head<Vs...>::type;
        if constexpr ((std::is_same_v<T0, Vs> && ...)) {
            return box<T0>{};
        } else {
            return no_value{};
        }
    }
}

template<class... Bs>
consteval auto alt_value_from(Bs...)
{
    if constexpr (!(boxed<Bs> && ...)) {
        return no_value{};
    } else {
        return common_value_box(typelist<typename Bs::type...>{});
    }
}

// node_value receives bound AST nodes (bind_t output). bind_t already opens
// lexeme(e) into e with Skip=false, so there is intentionally no lexeme
// specialization here (a lexeme specialization would be unreachable on bound
// trees). bound_rule below resolves through lookup_rule and never touches
// bound_rule's class body or result_type.
template<>
struct node_value<cut_t> : VoidNodeValue
{};
template<class A>
struct node_value<not_<A>> : VoidNodeValue
{};
template<class A>
struct node_value<and_<A>> : VoidNodeValue
{};

template<class G2, class Tag, bool Skip>
struct node_value<bound_rule<G2, Tag, Skip>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return lookup_rule<Tag, Actions, Map>();
    }
};

template<bool Skip, class... A>
struct node_value<seq<Skip, A...>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return seq_value_from(node_value<A>::template run<G, Ctx, Actions, Map>()...);
    }
};

template<class... A>
struct node_value<alt<A...>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return alt_value_from(node_value<A>::template run<G, Ctx, Actions, Map>()...);
    }
};

template<bool Skip, class A>
struct node_value<star<Skip, A>> : RepValueOf<A>
{};
template<bool Skip, class A>
struct node_value<plus<Skip, A>> : RepValueOf<A>
{};
template<bool Skip, class A>
struct node_value<times<Skip, A>> : RepValueOf<A>
{};
template<bool Skip, class A>
struct node_value<opt<Skip, A>> : OptValueOf<A>
{};

template<class A>
struct node_value<commit<A>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return node_value<A>::template run<G, Ctx, Actions, Map>();
    }
};

template<class A>
struct node_value<attempt<A>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return node_value<A>::template run<G, Ctx, Actions, Map>();
    }
};

// Branch positional argument list: seq contributes each non-void child value
// directly (no collapse-to-tuple then flat_args round trip), and commit /
// attempt forward their child's argument list transparently.
template<class E>
struct branch_args_of
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return value_args(node_value<E>::template run<G, Ctx, Actions, Map>());
    }
};

template<bool Skip, class... A>
struct branch_args_of<seq<Skip, A...>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return non_void_boxes_to_args(node_value<A>::template run<G, Ctx, Actions, Map>()...);
    }
};

template<class A>
struct branch_args_of<commit<A>> : branch_args_of<A>
{};

template<class A>
struct branch_args_of<attempt<A>> : branch_args_of<A>
{};

// Typed reduce outcome for one branch's positional Args. An invocable reduce
// overload wins; otherwise a single-argument branch is transparent (identity)
// and a zero-argument branch is void.
//
// Contract for R1/R2 (kept in sync with docs/plan/RECOGNITION_TABLE.md 12.5):
//   - Parameters are probed with std::declval<Args>() (xvalues/rvalues) and
//     std::declval<Span>(). This is required so move-only by-value parameters
//     (e.g. AstNode lhs) match without attempting a copy construction; const
//     T& and T&& overloads resolve just as they do for an rvalue argument.
//     Non-const lvalue-reference-only parameters (e.g. vector<char>&) are not
//     matched. R2 must pass reduced argument values with matching value
//     category (e.g. std::move of local values / prvalues into reduce).
//   - The result type is std::remove_cvref_t of reduce's return type: a
//     reduce returning T& or const T& still deduces value type T.
template<class Actions, class Tag, class... Args>
concept RuleReduceInvocable = requires(std::remove_cvref_t<Actions>& a) {
    a.reduce(std::declval<Tag>(), std::declval<Span>(), std::declval<Args>()...);
};

template<class Actions, class Tag>
consteval auto outcome_from_branch_args(no_value)
{
    return no_value{};
}

template<class Actions, class Tag, class... Args>
consteval auto outcome_from_branch_args(typelist<Args...>)
{
    if constexpr (RuleReduceInvocable<Actions, Tag, Args...>) {
        using R = std::remove_cvref_t<decltype(std::declval<std::remove_cvref_t<Actions>&>().reduce(
            std::declval<Tag>(), std::declval<Span>(), std::declval<Args>()...))>;
        return box<R>{};
    } else if constexpr (sizeof...(Args) == 1) {
        return box<std::remove_cvref_t<typename head<Args...>::type>>{};
    } else if constexpr (sizeof...(Args) == 0) {
        return box<void>{};
    } else {
        return no_value{};
    }
}

template<class G, class Tag, class B, class Ctx, class Actions, class Map>
consteval auto branch_outcome()
{
    return outcome_from_branch_args<Actions, Tag>(
        branch_args_of<B>::template run<G, Ctx, Actions, Map>());
}

// Collect rule tags referenced in an expression AST (stops at rule_ref, so
// recursive rule bodies never recurse in type space). Runs on the unbound
// body AST (rule_ref children, no bound_rule), where is_container_v is safe.
template<class E, class Enable = void>
struct ExprRefs
{
    using type = typelist<>;
};

template<class Tag>
struct ExprRefs<rule_ref<Tag>, void>
{
    using type = typelist<Tag>;
};

template<class G, class Tag, bool Skip>
struct ExprRefs<bound_rule<G, Tag, Skip>, void>
{
    using type = typelist<Tag>;
};

template<class E>
struct ChildTypes
{
    using type = decltype(std::declval<const E&>().map_children(
        [](const auto&... kids) { return typelist<std::remove_cvref_t<decltype(kids)>...>{}; }));
};

template<class List>
struct RefsInChildren;
template<class... C>
struct RefsInChildren<typelist<C...>>
{
    using type = typename ConcatLists<typename ExprRefs<C>::type...>::type;
};

template<class E>
    requires is_container_v<E>
struct ExprRefs<E, void>
{
    using type = typename RefsInChildren<typename ChildTypes<E>::type>::type;
};

template<class G, class Tag>
struct BodyTagRefs
{
    using type = typename ExprRefs<decltype(Tag::template body<G>())>::type;
};

template<class G, class Frontier, class Seen>
struct ReachableTags;
template<class G, class Seen>
struct ReachableTags<G, typelist<>, Seen>
{
    using type = Seen;
};

template<class G, class T, class Rest, class Seen, bool SeenBefore>
struct ReachableStep;

template<class G, class T, class Rest, class Seen>
struct ReachableStep<G, T, Rest, Seen, false>
{
    using next_frontier = concat_two_t<Rest, typename BodyTagRefs<G, T>::type>;
    using next_seen = add_unique_list_t<T, Seen>;
    using type = typename ReachableTags<G, next_frontier, next_seen>::type;
};

template<class G, class T, class Rest, class Seen>
struct ReachableStep<G, T, Rest, Seen, true>
{
    using type = typename ReachableTags<G, Rest, Seen>::type;
};

template<class G, class T, class... Rest, class Seen>
struct ReachableTags<G, typelist<T, Rest...>, Seen>
    : ReachableStep<G, T, typelist<Rest...>, Seen, ListContains<T, Seen>::value>
{};

template<class G, class RootTag>
using reachable_tags_t = typename ReachableTags<G, typelist<RootTag>, typelist<>>::type;

template<class Body>
struct BodyBranches
{
    using type = typelist<Body>;
};
template<class... A>
struct BodyBranches<alt<A...>>
{
    using type = typelist<A...>;
};

// Branch lists are matched ONLY via class template partial specialization
// (see the MSVC constraint note at the top of this detail block): B... are
// never passed as by-value function arguments.
template<class G, class Tag, class List, class Ctx, class Actions, class Map>
struct FirstCandidate;

template<class G, class Tag, class Ctx, class Actions, class Map>
struct FirstCandidate<G, Tag, typelist<>, Ctx, Actions, Map>
{
    static consteval auto run() { return no_value{}; }
};

template<class G, class Tag, class B, class... Rest, class Ctx, class Actions, class Map>
struct FirstCandidate<G, Tag, typelist<B, Rest...>, Ctx, Actions, Map>
{
    static consteval auto run()
    {
        using Box = decltype(branch_outcome<G, Tag, B, Ctx, Actions, Map>());
        if constexpr (boxed<Box>) {
            return Box{};
        } else {
            return FirstCandidate<G, Tag, typelist<Rest...>, Ctx, Actions, Map>::run();
        }
    }
};

template<class Tag, class Map>
consteval auto relax_candidate(Map, no_value)
{
    return Map{};
}

template<class Tag, class Map, class R>
consteval auto relax_candidate(Map, box<R>)
{
    return prepend_list_t<RuleBinding<Tag, R>, Map>{};
}

// Relax one rule tag into Map. Skips tags already bound in Map and tags with a
// non-void RULE(name, T) declared anchor: anchors never enter Map, so Map only
// grows with fresh bindings and a tag's lookup_rule result moves from unknown
// (no binding) to at most one fixed binding and never changes afterwards.
template<class G, class T, class Ctx, class Actions, class Map>
consteval auto relax_tag()
{
    if constexpr (HasListBinding<T, Map> || !std::is_void_v<tag_declared_t<T>> ||
                  FixedValueActions<Actions>) {
        return Map{};
    } else {
        using BoundBody = bind_t<G, decltype(T::template body<G>()), true>;
        using Branches = typename BodyBranches<BoundBody>::type;
        return relax_candidate<T>(Map{}, FirstCandidate<G, T, Branches, Ctx, Actions, Map>::run());
    }
}

template<class G, class Ctx, class Actions, class Map>
consteval auto relax_pass(typelist<>)
{
    return Map{};
}

template<class G, class Ctx, class Actions, class Map, class T, class... Rest>
consteval auto relax_pass(typelist<T, Rest...>)
{
    using NextMap = decltype(relax_tag<G, T, Ctx, Actions, Map>());
    return relax_pass<G, Ctx, Actions, NextMap>(typelist<Rest...>{});
}

// Constexpr/consteval function recursion stops at the first fixed point
// (std::is_same_v<NextMap, Map>) instead of recursing to Passes == 0. Written
// with if constexpr rather than std::conditional_t so the untaken recursive
// branch is never instantiated.
template<class G, class Tags, class Map, std::size_t Passes, class Ctx, class Actions>
consteval auto fixed_point_map()
{
    if constexpr (Passes == 0) {
        return Map{};
    } else {
        using NextMap = decltype(relax_pass<G, Ctx, Actions, Map>(Tags{}));
        if constexpr (std::is_same_v<NextMap, Map>) {
            return Map{};
        } else {
            return fixed_point_map<G, Tags, NextMap, Passes - 1, Ctx, Actions>();
        }
    }
}

template<class G, class Tag, class List, class Ctx, class Actions, class Map, class R>
struct AllBranchesMatch;

template<class G, class Tag, class... B, class Ctx, class Actions, class Map, class R>
struct AllBranchesMatch<G, Tag, typelist<B...>, Ctx, Actions, Map, R>
    : std::bool_constant<(
          std::is_same_v<decltype(branch_outcome<G, Tag, B, Ctx, Actions, Map>()), box<R>> && ...)>
{};

template<class G, class Tag, class Ctx, class Actions, class Map>
consteval bool rule_verified()
{
    if constexpr (FixedValueActions<Actions> || !std::is_void_v<tag_declared_t<Tag>>) {
        return true;
    } else {
        using Found = decltype(find_binding<Tag>(Map{}));
        if constexpr (!boxed<Found>) {
            return false;
        } else {
            using BoundBody = bind_t<G, decltype(Tag::template body<G>()), true>;
            using Branches = typename BodyBranches<BoundBody>::type;
            return AllBranchesMatch<G, Tag, Branches, Ctx, Actions, Map, typename Found::type>::
                value;
        }
    }
}

template<class G, class List, class Ctx, class Actions, class Map>
struct AllRulesVerified;

template<class G, class... T, class Ctx, class Actions, class Map>
struct AllRulesVerified<G, typelist<T...>, Ctx, Actions, Map>
    : std::bool_constant<(rule_verified<G, T, Ctx, Actions, Map>() && ...)>
{};

template<class G, class Tag, class Ctx, class Actions>
struct InferenceData
{
    using tags = reachable_tags_t<G, Tag>;
    using map = decltype(fixed_point_map<G, tags, typelist<>, tags::size, Ctx, Actions>());
    static constexpr bool ok =
        HasListBinding<Tag, map> && AllRulesVerified<G, tags, Ctx, Actions, map>::value;
};

template<class G, class Tag, class Ctx, class Actions>
consteval auto inferred_rule_box()
{
    using Data = InferenceData<G, Tag, Ctx, Actions>;
    if constexpr (Data::ok) {
        return find_binding<Tag>(typename Data::map{});
    } else {
        return no_value{};
    }
}

// Top-level rule resolution order (mutually exclusive via if constexpr):
//   1. fixed Actions::value_type for every rule,
//   2. RULE(name, T) declared anchor (never shadowed by Map),
//   3. fixed-point inference over reachable rules (pure lookup in Map during
//      relaxation is lookup_rule above and never recurses into bodies).
template<class G, class Tag, class Ctx, class Actions>
consteval auto rule_box()
{
    if constexpr (FixedValueActions<Actions>) {
        return box<typename std::remove_cvref_t<Actions>::value_type>{};
    } else if constexpr (!std::is_void_v<tag_declared_t<Tag>>) {
        return box<tag_declared_t<Tag>>{};
    } else {
        return inferred_rule_box<G, Tag, Ctx, Actions>();
    }
}

template<class G, class Tag, class Actions, class Ctx>
concept HasRuleValue =
    requires { typename decltype(rule_box<G, Tag, Ctx, std::remove_cvref_t<Actions>>())::type; };

} // namespace detail

template<class G, class Tag, class Actions, class Ctx = detail::default_rule_context_t<G>>
using rule_semantic_value_t =
    typename decltype(detail::rule_box<G, Tag, Ctx, std::remove_cvref_t<Actions>>())::type;

template<class G, class Tag, class Actions, class Ctx = detail::default_rule_context_t<G>>
concept TypedRuleFor = !FixedValueActions<Actions> && detail::HasRuleValue<G, Tag, Actions, Ctx>;

} // namespace peg
