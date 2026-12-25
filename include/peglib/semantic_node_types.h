// Static type algebra for typed SemanticActions over expression nodes:
// box/no_value type lists, rule result lookup, node_value and branch_args_of
// (for both bound bind_t ASTs and unbound rule_ref/lexeme ASTs), shared branch
// call classification (normal reduce, separated-list vector, transparent
// identity/void) and rule-tag reachability collection. Depends only on
// SemanticActions, not on executors; never instantiates bound_rule class bodies.
#pragma once

#include "peglib/semantic_actions.h"

#include <cstddef>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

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

template<std::size_t I, class... Ts>
struct ListAtImpl;
template<class T, class... Ts>
struct ListAtImpl<0, T, Ts...>
{
    using type = T;
};
template<std::size_t I, class T, class... Ts>
struct ListAtImpl<I, T, Ts...>
{
    using type = typename ListAtImpl<I - 1, Ts...>::type;
};
template<std::size_t I, class List>
struct ListAt;
template<std::size_t I, class... Ts>
struct ListAt<I, typelist<Ts...>>
{
    using type = typename ListAtImpl<I, Ts...>::type;
};
template<std::size_t I, class List>
using list_at_t = typename ListAt<I, List>::type;

template<class E>
struct UnwrapOuterLexeme
{
    using type = std::remove_cvref_t<E>;
};
template<class A>
struct UnwrapOuterLexeme<lexeme<A>>
{
    using type = typename UnwrapOuterLexeme<std::remove_cvref_t<A>>::type;
};
template<class E>
using unwrap_outer_lexeme_t = typename UnwrapOuterLexeme<std::remove_cvref_t<E>>::type;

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

// Pure table lookup used inside relaxation and at reduction time: never
// expands other rule bodies. Priority: fixed Actions::value_type, then
// RULE(name, T) declared anchor, then current map binding. Checking declared
// before Map guarantees an anchor is never shadowed by an inferred candidate.
template<class Tag, class Actions, class Map>
consteval auto lookup_rule()
{
    if constexpr (FixedValueActions<Actions>) {
        return box<typename std::remove_cvref_t<Actions>::value_type>{};
    } else if constexpr (!std::is_void_v<tag_declared_t<Tag>>) {
        return box<tag_declared_t<Tag>>{};
    } else if constexpr (!std::is_void_v<action_result_hint_t<Actions, Tag>>) {
        return box<action_result_hint_t<Actions, Tag>>{};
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

// Single expression node value box (box<V> or no_value). Works on both bound
// ASTs (bind_t output, bound_rule nodes) and unbound ASTs (rule_ref and lexeme
// nodes); the changing relaxation environment is a function template parameter
// on run(), so one node_value<E> class serves all passes and Maps.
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

template<class Tag>
struct node_value<rule_ref<Tag>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return lookup_rule<Tag, Actions, Map>();
    }
};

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
struct node_value<lexeme<A>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return node_value<A>::template run<G, Ctx, Actions, Map>();
    }
};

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
// directly (no collapse-to-tuple then flat_args round trip); lexeme, commit
// and attempt forward their child's argument list transparently (matching
// bind_t unwrapping outer lexeme and keeping commit/attempt transparent to
// branch_args_of).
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
template<class A>
struct branch_args_of<lexeme<A>> : branch_args_of<A>
{};

template<class Actions, class Tag, class... Args>
concept RuleReduceInvocable = requires(std::remove_cvref_t<Actions>& a) {
    a.reduce(std::declval<Tag>(), std::declval<Span>(), std::declval<Args>()...);
};

enum class BranchCallMode : unsigned char
{
    reduce,           // call actions.reduce with positional branch arguments
    separated_list,   // call actions.reduce with one flat vector<Item> argument
    transparent_one,  // return the single branch argument unchanged
    transparent_zero, // no reduce: void outcome (R{} for an anchored rule)
    invalid           // branch arguments do not fit any rule outcome
};

// Separated-list single-vector argument box: box<std::vector<ItemVal>> when B
// (outer lexeme unwrapped, matching bind_t) is Item >> *(Sep >> Item) or
// Item >> +(Sep >> Item) with a void Sep and non-void Item node value.
template<class G, class B, class Ctx, class Actions, class Map>
consteval auto separated_list_arg_box()
{
    using Clean = unwrap_outer_lexeme_t<B>;
    if constexpr (!SeparatedListShape<Clean>::value) {
        return no_value{};
    } else {
        using Shape = SeparatedListShape<Clean>;
        using SepBox =
            decltype(node_value<typename Shape::Separator>::template run<G, Ctx, Actions, Map>());
        using ItemBox =
            decltype(node_value<typename Shape::ItemType>::template run<G, Ctx, Actions, Map>());
        if constexpr (boxed<SepBox> && boxed<ItemBox>) {
            using SepVal = typename SepBox::type;
            using ItemVal = typename ItemBox::type;
            if constexpr (std::is_void_v<SepVal> && !std::is_void_v<ItemVal>) {
                return box<std::vector<ItemVal>>{};
            } else {
                return no_value{};
            }
        } else {
            return no_value{};
        }
    }
}

template<class G, class Tag, class B, class Ctx, class Actions, class Map, class ArgsList>
struct BranchModeForArgs;

template<class G, class Tag, class B, class Ctx, class Actions, class Map, class... Args>
struct BranchModeForArgs<G, Tag, B, Ctx, Actions, Map, typelist<Args...>>
{
    static consteval BranchCallMode run()
    {
        if constexpr (RuleReduceInvocable<Actions, Tag, Args...>) {
            return BranchCallMode::reduce;
        } else {
            using ListBox = decltype(separated_list_arg_box<G, B, Ctx, Actions, Map>());
            if constexpr (boxed<ListBox>) {
                if constexpr (RuleReduceInvocable<Actions, Tag, typename ListBox::type>) {
                    return BranchCallMode::separated_list;
                } else if constexpr (sizeof...(Args) == 1) {
                    return BranchCallMode::transparent_one;
                } else if constexpr (sizeof...(Args) == 0) {
                    return BranchCallMode::transparent_zero;
                } else {
                    return BranchCallMode::invalid;
                }
            } else if constexpr (sizeof...(Args) == 1) {
                return BranchCallMode::transparent_one;
            } else if constexpr (sizeof...(Args) == 0) {
                return BranchCallMode::transparent_zero;
            } else {
                return BranchCallMode::invalid;
            }
        }
    }
};

// Single source of truth for both compile-time branch_outcome and runtime
// typed branch reduction, so deduction and reduction cannot drift.
template<class G, class Tag, class B, class Ctx, class Actions, class Map>
consteval BranchCallMode branch_call_mode()
{
    using B0 = unwrap_outer_lexeme_t<B>;
    using Args = decltype(branch_args_of<B0>::template run<G, Ctx, Actions, Map>());
    if constexpr (!std::is_same_v<Args, no_value>) {
        return BranchModeForArgs<G, Tag, B0, Ctx, Actions, Map, Args>::run();
    } else {
        return BranchCallMode::invalid;
    }
}

template<class Actions, class Tag, class... Args>
consteval auto normal_branch_reduce_box(typelist<Args...>)
{
    using R = std::remove_cvref_t<decltype(std::declval<std::remove_cvref_t<Actions>&>().reduce(
        std::declval<Tag>(), std::declval<Span>(), std::declval<Args>()...))>;
    return box<R>{};
}

// Kept for compatibility with the R0 detail helper name; branch_outcome below
// uses the unified BranchCallMode classification instead.
template<class Actions, class Tag>
consteval auto outcome_from_branch_args(no_value)
{
    return no_value{};
}

template<class Actions, class Tag, class... Args>
consteval auto outcome_from_branch_args(typelist<Args...>)
{
    if constexpr (RuleReduceInvocable<Actions, Tag, Args...>) {
        return normal_branch_reduce_box<Actions, Tag>(typelist<Args...>{});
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
    constexpr BranchCallMode mode = branch_call_mode<G, Tag, B, Ctx, Actions, Map>();
    if constexpr (mode == BranchCallMode::reduce) {
        using B0 = unwrap_outer_lexeme_t<B>;
        using Args = decltype(branch_args_of<B0>::template run<G, Ctx, Actions, Map>());
        return normal_branch_reduce_box<Actions, Tag>(Args{});
    } else if constexpr (mode == BranchCallMode::separated_list) {
        using ListBox = decltype(separated_list_arg_box<G, B, Ctx, Actions, Map>());
        using ListArg = typename ListBox::type;
        using R = std::remove_cvref_t<decltype(std::declval<std::remove_cvref_t<Actions>&>().reduce(
            std::declval<Tag>(), std::declval<Span>(), std::declval<ListArg>()))>;
        return box<R>{};
    } else if constexpr (mode == BranchCallMode::transparent_one) {
        using B0 = unwrap_outer_lexeme_t<B>;
        using Args = decltype(branch_args_of<B0>::template run<G, Ctx, Actions, Map>());
        return box<std::remove_cvref_t<list_at_t<0, Args>>>{};
    } else if constexpr (mode == BranchCallMode::transparent_zero) {
        return box<void>{};
    } else {
        return no_value{};
    }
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

} // namespace detail
} // namespace peg
