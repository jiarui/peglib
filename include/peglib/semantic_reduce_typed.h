// Static plan side of heterogeneous typed reduction. R0 provides C++20 rule
// result deduction for typed SemanticActions: optional RULE(name, T) anchors
// plus fixed-point seed propagation from non-recursive branches, followed by
// full branch outcome verification. Recursive argument/EntryCursor traversal
// itself lands in R2. Depends only on SemanticActions, not on executors.
#pragma once

#include "peglib/semantic_actions.h"

namespace peg
{
namespace detail
{

// ---- Type-level rule result deduction ------------------------------------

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

template<class List>
struct ListSize;
template<class... Ts>
struct ListSize<typelist<Ts...>> : std::integral_constant<std::size_t, sizeof...(Ts)>
{};
template<class List>
inline constexpr std::size_t list_size_v = ListSize<List>::value;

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

template<class Tag, class R>
struct RuleBinding
{
    using tag = Tag;
    using type = R;
};

template<class Tag, class List>
struct FindBinding;
template<class Tag>
struct FindBinding<Tag, typelist<>>
{};

template<class Tag, class Head, class... Rest>
    requires std::is_same_v<Tag, typename Head::tag>
struct FindBinding<Tag, typelist<Head, Rest...>>
{
    using type = typename Head::type;
};

template<class Tag, class Head, class... Rest>
    requires(!std::is_same_v<Tag, typename Head::tag>)
struct FindBinding<Tag, typelist<Head, Rest...>> : FindBinding<Tag, typelist<Rest...>>
{};

template<class Tag, class List>
concept HasListBinding = requires { typename FindBinding<Tag, List>::type; };

template<class B, bool LookupOnly>
struct TypeState
{
    using bindings = B;
    static constexpr bool lookup_only = LookupOnly;
};

using empty_rule_state = TypeState<typelist<>, false>;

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

template<class T>
struct IsSemanticCombinator : std::false_type
{};
template<bool S, class... A>
struct IsSemanticCombinator<seq<S, A...>> : std::true_type
{};
template<class... A>
struct IsSemanticCombinator<alt<A...>> : std::true_type
{};
template<bool S, class A>
struct IsSemanticCombinator<star<S, A>> : std::true_type
{};
template<bool S, class A>
struct IsSemanticCombinator<plus<S, A>> : std::true_type
{};
template<bool S, class A>
struct IsSemanticCombinator<times<S, A>> : std::true_type
{};
template<bool S, class A>
struct IsSemanticCombinator<opt<S, A>> : std::true_type
{};
template<class A>
struct IsSemanticCombinator<commit<A>> : std::true_type
{};
template<class A>
struct IsSemanticCombinator<attempt<A>> : std::true_type
{};
template<class A>
struct IsSemanticCombinator<not_<A>> : std::true_type
{};
template<class A>
struct IsSemanticCombinator<and_<A>> : std::true_type
{};
template<class A>
struct IsSemanticCombinator<lexeme<A>> : std::true_type
{};
template<>
struct IsSemanticCombinator<cut_t> : std::true_type
{};
template<class G, class Tag, bool S>
struct IsSemanticCombinator<bound_rule<G, Tag, S>> : std::true_type
{};

template<class G, class Tag, class Actions, class State, class Enable = void>
struct rule_value
{};

template<class G, class E, class Actions, class State, class Enable = void>
struct semantic_value
{};

template<class G, class Tag, class Actions, class State>
concept HasRuleValue = requires { typename rule_value<G, Tag, Actions, State>::type; };

template<class G, class E, class Actions, class State>
concept HasSemanticValue = requires { typename semantic_value<G, E, Actions, State>::type; };

template<class List>
struct CommonValueOf;
template<class T, class... Rest>
    requires((std::is_same_v<T, Rest>) && ...)
struct CommonValueOf<typelist<T, Rest...>>
{
    using type = T;
};

template<class G, class E, class Actions, class State>
    requires(!IsSemanticCombinator<std::remove_cv_t<E>>::value) &&
            requires { typename expr_result<SemanticInputContext<grammar_element_t<G>>, E>::type; }
struct semantic_value<G, E, Actions, State, void>
{
    using type = expr_result_t<SemanticInputContext<grammar_element_t<G>>, E>;
};

template<class G, class G2, class Tag, bool Skip, class Actions, class State>
    requires HasRuleValue<G2, Tag, Actions, State>
struct semantic_value<G, bound_rule<G2, Tag, Skip>, Actions, State, void>
{
    using type = typename rule_value<G2, Tag, Actions, State>::type;
};

template<class G, bool Skip, class... A, class Actions, class State>
    requires(HasSemanticValue<G, A, Actions, State> && ...)
struct semantic_value<G, seq<Skip, A...>, Actions, State, void>
{
    using type = collapse_t<
        typename filter_void<typelist<>,
                             typename semantic_value<G, A, Actions, State>::type...>::type>;
};

template<class G, class Actions, class State, class... A>
concept AltCommonValue = (HasSemanticValue<G, A, Actions, State> && ...) && requires {
    typename CommonValueOf<typelist<typename semantic_value<G, A, Actions, State>::type...>>::type;
};

template<class G, class... A, class Actions, class State>
    requires AltCommonValue<G, Actions, State, A...>
struct semantic_value<G, alt<A...>, Actions, State, void>
{
    using type = typename CommonValueOf<
        typelist<typename semantic_value<G, A, Actions, State>::type...>>::type;
};

template<class G, bool Skip, class A, class Actions, class State>
    requires HasSemanticValue<G, A, Actions, State>
struct semantic_value<G, star<Skip, A>, Actions, State, void>
{
    using type = rep_of_t<typename semantic_value<G, A, Actions, State>::type>;
};

template<class G, bool Skip, class A, class Actions, class State>
    requires HasSemanticValue<G, A, Actions, State>
struct semantic_value<G, plus<Skip, A>, Actions, State, void>
{
    using type = rep_of_t<typename semantic_value<G, A, Actions, State>::type>;
};

template<class G, bool Skip, class A, class Actions, class State>
    requires HasSemanticValue<G, A, Actions, State>
struct semantic_value<G, times<Skip, A>, Actions, State, void>
{
    using type = rep_of_t<typename semantic_value<G, A, Actions, State>::type>;
};

template<class G, bool Skip, class A, class Actions, class State>
    requires HasSemanticValue<G, A, Actions, State>
struct semantic_value<G, opt<Skip, A>, Actions, State, void>
{
    using type = opt_of_t<typename semantic_value<G, A, Actions, State>::type>;
};

template<class G, class A, class Actions, class State>
    requires HasSemanticValue<G, A, Actions, State>
struct semantic_value<G, commit<A>, Actions, State, void>
{
    using type = typename semantic_value<G, A, Actions, State>::type;
};

template<class G, class A, class Actions, class State>
    requires HasSemanticValue<G, A, Actions, State>
struct semantic_value<G, attempt<A>, Actions, State, void>
{
    using type = typename semantic_value<G, A, Actions, State>::type;
};

template<class G, class A, class Actions, class State>
    requires HasSemanticValue<G, A, Actions, State>
struct semantic_value<G, lexeme<A>, Actions, State, void>
{
    using type = typename semantic_value<G, A, Actions, State>::type;
};

template<class G, class A, class Actions, class State>
struct semantic_value<G, not_<A>, Actions, State, void>
{
    using type = void;
};

template<class G, class A, class Actions, class State>
struct semantic_value<G, and_<A>, Actions, State, void>
{
    using type = void;
};

template<class G, class Actions, class State>
struct semantic_value<G, cut_t, Actions, State, void>
{
    using type = void;
};

// Typed reduce outcome for one branch's positional Args. An invocable reduce
// overload wins; otherwise a single-argument branch is transparent (identity)
// and a zero-argument branch is void.
template<class Actions, class Tag, class... Args>
concept RuleReduceInvocable = requires(Actions& a) {
    a.reduce(std::declval<Tag>(), std::declval<Span>(), std::declval<Args>()...);
};

template<class Actions, class Tag, class Args, class Enable = void>
struct BranchOutcome
{};

template<class Actions, class Tag, class... Args>
    requires RuleReduceInvocable<Actions, Tag, Args...>
struct BranchOutcome<Actions, Tag, typelist<Args...>, void>
{
    using type = std::remove_cvref_t<decltype(std::declval<Actions&>().reduce(
        std::declval<Tag>(), std::declval<Span>(), std::declval<Args>()...))>;
};

template<class Actions, class Tag, class A>
    requires(!RuleReduceInvocable<Actions, Tag, A>)
struct BranchOutcome<Actions, Tag, typelist<A>, void>
{
    using type = std::remove_cvref_t<A>;
};

template<class Actions, class Tag>
    requires(!RuleReduceInvocable<Actions, Tag>)
struct BranchOutcome<Actions, Tag, typelist<>, void>
{
    using type = void;
};

template<class G, class Tag, class B, class Actions, class State, class Enable = void>
struct BranchCandidate
{};

template<class G, class Tag, class B, class Actions, class State>
    requires HasSemanticValue<G, B, Actions, State> &&
             HasTypeMember<
                 BranchOutcome<Actions,
                               Tag,
                               flat_args_t<typename semantic_value<G, B, Actions, State>::type>>>
struct BranchCandidate<G, Tag, B, Actions, State, void>
{
private:
    using BodyValue = typename semantic_value<G, B, Actions, State>::type;

public:
    using type = typename BranchOutcome<Actions, Tag, flat_args_t<BodyValue>>::type;
};

template<class G, class Tag, class B, class Actions, class State, class R>
consteval bool branch_matches()
{
    if constexpr (HasTypeMember<BranchCandidate<G, Tag, B, Actions, State>>) {
        return std::is_same_v<typename BranchCandidate<G, Tag, B, Actions, State>::type, R>;
    } else {
        return false;
    }
}

template<class G, class Tag, class List, class Actions, class State, class R>
struct VerifyBranches;

template<class G, class Tag, class... B, class Actions, class State, class R>
struct VerifyBranches<G, Tag, typelist<B...>, Actions, State, R>
    : std::bool_constant<(branch_matches<G, Tag, B, Actions, State, R>() && ...)>
{};

// Collect rule tags referenced in an expression AST (stops at rule_ref, so
// recursive rule bodies never recurse in type space).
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

struct EmptyBox
{};

// First branch whose positional arguments and reduce overload are computable
// using only the current map (lookup_only=true). Self/mutual unknown children
// are skipped here and enter in a later relaxation pass.
template<class G, class Tag, class List, class Actions, class MapState>
struct FirstCandidate;

template<class G, class Tag, class Actions, class MapState>
struct FirstCandidate<G, Tag, typelist<>, Actions, MapState>
{
    static consteval auto run() { return EmptyBox{}; }
};

template<class G, class Tag, class B, class... Rest, class Actions, class MapState>
struct FirstCandidate<G, Tag, typelist<B, Rest...>, Actions, MapState>
{
    static consteval auto run()
    {
        if constexpr (HasTypeMember<BranchCandidate<G, Tag, B, Actions, MapState>>) {
            return std::type_identity<
                typename BranchCandidate<G, Tag, B, Actions, MapState>::type>{};
        } else {
            return FirstCandidate<G, Tag, typelist<Rest...>, Actions, MapState>::run();
        }
    }
};

template<class G, class Tag, class Map, class Box>
struct RelaxBoxResult
{
    using type = Map;
};
template<class G, class Tag, class Map, class R>
struct RelaxBoxResult<G, Tag, Map, std::type_identity<R>>
{
    using type = prepend_list_t<RuleBinding<Tag, R>, Map>;
};

template<class G, class Tag, class Map, class Actions>
struct RelaxUnboundTag
{
private:
    using BoundBody = bind_t<G, decltype(Tag::template body<G>()), true>;
    using Branches = typename BodyBranches<BoundBody>::type;
    using MapState = TypeState<Map, true>;
    using Box = decltype(FirstCandidate<G, Tag, Branches, Actions, MapState>::run());

public:
    using type = typename RelaxBoxResult<G, Tag, Map, Box>::type;
};

template<class G, class Tag, class Map, class Actions, bool = HasListBinding<Tag, Map>>
struct RelaxTagStep;

template<class G, class Tag, class Map, class Actions>
struct RelaxTagStep<G, Tag, Map, Actions, true>
{
    using type = Map;
};

template<class G, class Tag, class Map, class Actions>
struct RelaxTagStep<G, Tag, Map, Actions, false>
{
    using type = typename RelaxUnboundTag<G, Tag, Map, Actions>::type;
};

template<class G, class List, class Map, class Actions>
struct RelaxPass;
template<class G, class Map, class Actions>
struct RelaxPass<G, typelist<>, Map, Actions>
{
    using type = Map;
};
template<class G, class T, class... Rest, class Map, class Actions>
struct RelaxPass<G, typelist<T, Rest...>, Map, Actions>
{
private:
    using next_map = typename RelaxTagStep<G, T, Map, Actions>::type;

public:
    using type = typename RelaxPass<G, typelist<Rest...>, next_map, Actions>::type;
};

template<class G, class Tags, class Map, std::size_t Passes, class Actions>
struct FixedPointMap;
template<class G, class Tags, class Map, class Actions>
struct FixedPointMap<G, Tags, Map, 0, Actions>
{
    using type = Map;
};
template<class G, class Tags, class Map, std::size_t Passes, class Actions>
    requires(Passes > 0)
struct FixedPointMap<G, Tags, Map, Passes, Actions>
{
private:
    using next_map = typename RelaxPass<G, Tags, Map, Actions>::type;

public:
    using type = typename FixedPointMap<G, Tags, next_map, Passes - 1, Actions>::type;
};

template<class G, class Tag, class Actions, class MapState>
consteval bool inferred_rule_verified()
{
    if constexpr (FixedValueActions<Actions> || (!std::is_void_v<tag_declared_t<Tag>>)) {
        return true;
    } else if constexpr (!HasListBinding<Tag, typename MapState::bindings>) {
        return false;
    } else {
        using R = typename FindBinding<Tag, typename MapState::bindings>::type;
        using BoundBody = bind_t<G, decltype(Tag::template body<G>()), true>;
        using Branches = typename BodyBranches<BoundBody>::type;
        return VerifyBranches<G, Tag, Branches, Actions, MapState, R>::value;
    }
}

template<class G, class List, class Actions, class MapState>
struct VerifyAllRules;
template<class G, class... T, class Actions, class MapState>
struct VerifyAllRules<G, typelist<T...>, Actions, MapState>
    : std::bool_constant<(inferred_rule_verified<G, T, Actions, MapState>() && ...)>
{};

template<class G, class Tag, class Actions>
struct InferenceData
{
    using tags = reachable_tags_t<G, Tag>;
    using map = typename FixedPointMap<G, tags, typelist<>, list_size_v<tags>, Actions>::type;
    using map_state = TypeState<map, true>;
    static constexpr bool ok =
        HasListBinding<Tag, map> && VerifyAllRules<G, tags, Actions, map_state>::value;
};

template<class G, class Tag, class Actions, class State, class Enable = void>
struct inferred_rule
{};

template<class G, class Tag, class Actions, class State>
    requires InferenceData<G, Tag, Actions>::ok
struct inferred_rule<G, Tag, Actions, State, void>
{
    using type = typename FindBinding<Tag, typename InferenceData<G, Tag, Actions>::map>::type;
};

// Mutually exclusive resolution order:
//   1. fixed Actions::value_type for every rule,
//   2. binding in the current type map (verified or relaxation pass),
//   3. RULE(name, T) local declared anchor,
//   4. fixed-point inference over reachable rules (only when lookup_only is
//      false; map lookups never recurse into other rule bodies).
template<class G, class Tag, class Actions, class State>
    requires FixedValueActions<Actions>
struct rule_value<G, Tag, Actions, State, void>
{
    using type = typename Actions::value_type;
};

template<class G, class Tag, class Actions, class State>
    requires(!FixedValueActions<Actions>) && HasListBinding<Tag, typename State::bindings>
struct rule_value<G, Tag, Actions, State, void>
{
    using type = typename FindBinding<Tag, typename State::bindings>::type;
};

template<class G, class Tag, class Actions, class State>
    requires(!FixedValueActions<Actions>) && (!HasListBinding<Tag, typename State::bindings>) &&
            (!std::is_void_v<tag_declared_t<Tag>>)
struct rule_value<G, Tag, Actions, State, void>
{
    using type = tag_declared_t<Tag>;
};

template<class G, class Tag, class Actions, class State>
    requires(!FixedValueActions<Actions>) && (!HasListBinding<Tag, typename State::bindings>) &&
            std::is_void_v<tag_declared_t<Tag>> && (!State::lookup_only) &&
            HasTypeMember<inferred_rule<G, Tag, Actions, State>>
struct rule_value<G, Tag, Actions, State, void>
{
    using type = typename inferred_rule<G, Tag, Actions, State>::type;
};

} // namespace detail

template<class G, class Tag, class Actions>
using rule_semantic_value_t = typename detail::
    rule_value<G, Tag, std::remove_cvref_t<Actions>, detail::empty_rule_state>::type;

template<class G, class Tag, class Actions>
concept TypedRuleFor =
    !FixedValueActions<Actions> &&
    detail::HasRuleValue<G, Tag, std::remove_cvref_t<Actions>, detail::empty_rule_state>;

} // namespace peg
