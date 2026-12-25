// Static type algebra for typed SemanticActions over unbound expression nodes:
// rule result lookup, node_value, branch_args_of and shared branch call mode
// classification. Typelist and rule-reachability tools come from expr.h and
// static_info.h.
#pragma once

#include "peglib/expr.h"
#include "peglib/semantic_actions.h"
#include "peglib/static_info.h"

#include <cstddef>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{
namespace detail
{

template<class Tag, class R>
struct RuleBinding
{
    using tag = Tag;
    using type = R;
};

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

template<class Tag, class Actions, class Map>
consteval auto lookup_rule()
{
    if constexpr (FixedValueActions<Actions>) {
        return box<typename std::remove_cvref_t<Actions>::value_type>{};
    } else if constexpr (!std::is_void_v<tag_declared_t<Tag>>) {
        return box<tag_declared_t<Tag>>{};
    } else if constexpr (boxed<decltype(reducer_seed_box<Actions, Tag>())>) {
        return decltype(reducer_seed_box<Actions, Tag>()){};
    } else {
        return find_binding<Tag>(Map{});
    }
}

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
        using Args = concat_lists_t<std::conditional_t<std::is_void_v<typename Bs::type>,
                                                       typelist<>,
                                                       typelist<typename Bs::type>>...>;
        return Args{};
    }
}

template<class E>
struct node_value
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return box<void>{};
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

template<class E>
struct node_value<tok_t<E>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return box<typename Ctx::value_type>{};
    }
};

template<std::size_t N>
struct node_value<tok_lit_t<N>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return box<Span>{};
    }
};

template<class F>
struct node_value<matcher_t<F>>
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return box<Span>{};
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
        using Values = concat_lists_t<std::conditional_t<std::is_void_v<typename Bs::type>,
                                                         typelist<>,
                                                         typelist<typename Bs::type>>...>;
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

template<class... A>
struct node_value<seq<A...>>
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

template<class A>
struct node_value<star<A>> : RepValueOf<A>
{};
template<class A>
struct node_value<plus<A>> : RepValueOf<A>
{};
template<class A>
struct node_value<times<A>> : RepValueOf<A>
{};
template<class A>
struct node_value<opt<A>> : OptValueOf<A>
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

template<class E>
struct branch_args_of
{
    template<class G, class Ctx, class Actions, class Map>
    static consteval auto run()
    {
        return value_args(node_value<E>::template run<G, Ctx, Actions, Map>());
    }
};

template<class... A>
struct branch_args_of<seq<A...>>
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

enum class BranchCallMode : unsigned char
{
    reduce,
    separated_list,
    transparent_one,
    transparent_zero,
    invalid
};

template<class G, class B, class Ctx, class Actions, class Map>
consteval auto separated_list_arg_box()
{
    if constexpr (!SeparatedListShape<B>::value) {
        return no_value{};
    } else {
        using Shape = SeparatedListShape<B>;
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
        if constexpr (RuleReducerInvocable<Actions, Tag, Args...>) {
            return BranchCallMode::reduce;
        } else {
            using ListBox = decltype(separated_list_arg_box<G, B, Ctx, Actions, Map>());
            if constexpr (boxed<ListBox>) {
                if constexpr (RuleReducerInvocable<Actions, Tag, typename ListBox::type>) {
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

template<class G, class Tag, class B, class Ctx, class Actions, class Map>
consteval BranchCallMode branch_call_mode()
{
    using Args = decltype(branch_args_of<B>::template run<G, Ctx, Actions, Map>());
    if constexpr (!std::is_same_v<Args, no_value>) {
        return BranchModeForArgs<G, Tag, B, Ctx, Actions, Map, Args>::run();
    } else {
        return BranchCallMode::invalid;
    }
}

template<class Actions, class Tag, class... Args>
consteval auto normal_branch_reduce_box(typelist<Args...>)
{
    using R = std::remove_cvref_t<reducer_call_result_t<Actions, Tag, Args...>>;
    return box<R>{};
}

template<class G, class Tag, class B, class Ctx, class Actions, class Map>
consteval auto branch_outcome()
{
    constexpr BranchCallMode mode = branch_call_mode<G, Tag, B, Ctx, Actions, Map>();
    if constexpr (mode == BranchCallMode::reduce) {
        using Args = decltype(branch_args_of<B>::template run<G, Ctx, Actions, Map>());
        return normal_branch_reduce_box<Actions, Tag>(Args{});
    } else if constexpr (mode == BranchCallMode::separated_list) {
        using ListBox = decltype(separated_list_arg_box<G, B, Ctx, Actions, Map>());
        using ListArg = typename ListBox::type;
        using R = std::remove_cvref_t<reducer_call_result_t<Actions, Tag, ListArg>>;
        return box<R>{};
    } else if constexpr (mode == BranchCallMode::transparent_one) {
        using Args = decltype(branch_args_of<B>::template run<G, Ctx, Actions, Map>());
        return box<std::remove_cvref_t<list_at_t<0, Args>>>{};
    } else if constexpr (mode == BranchCallMode::transparent_zero) {
        // TypedTransparentZeroCall<R> returns R{} for non-void R; a non-void
        // Reducer seed determines R even before Map binds the tag.
        using Seed = decltype(reducer_seed_box<Actions, Tag>());
        if constexpr (boxed<Seed>) {
            if constexpr (!std::is_void_v<typename Seed::type>) {
                return Seed{};
            } else {
                return box<void>{};
            }
        } else {
            return box<void>{};
        }
    } else {
        return no_value{};
    }
}

template<class R, class From>
concept StaticCastToR = std::is_void_v<R> || requires { static_cast<R>(std::declval<From>()); };

template<class R>
concept BraceInitializableR = std::is_void_v<R> || requires { R{}; };

template<class Actions, class Tag, class R, class... Args>
consteval bool reduce_call_casts_to_r(typelist<Args...>)
{
    using CallRet = reducer_call_result_t<Actions, Tag, Args...>;
    return StaticCastToR<R, CallRet>;
}

// Whether runtime branch reduction for Tag can produce R using the same mode
// and expressions as TypedValueReducer::reduce_branch. RULE(name, T) anchors
// and void seeds verify their branches with this directly; non-void seeds and
// Map-bound rules also require AllBranchesMatch (no seed type drift, and
// transparent_zero checks R{} well-formedness).
template<class G, class Tag, class B, class Ctx, class Actions, class Map, class R>
consteval bool branch_reduces_to_r()
{
    constexpr BranchCallMode mode = branch_call_mode<G, Tag, B, Ctx, Actions, Map>();
    if constexpr (mode == BranchCallMode::invalid) {
        return false;
    } else if constexpr (mode == BranchCallMode::reduce) {
        using Args = decltype(branch_args_of<B>::template run<G, Ctx, Actions, Map>());
        return reduce_call_casts_to_r<Actions, Tag, R>(Args{});
    } else if constexpr (mode == BranchCallMode::separated_list) {
        using ListBox = decltype(separated_list_arg_box<G, B, Ctx, Actions, Map>());
        using ListArg = typename ListBox::type;
        using CallRet = reducer_call_result_t<Actions, Tag, ListArg>;
        return StaticCastToR<R, CallRet>;
    } else if constexpr (mode == BranchCallMode::transparent_one) {
        using Args = decltype(branch_args_of<B>::template run<G, Ctx, Actions, Map>());
        using Arg0 = list_at_t<0, Args>;
        return StaticCastToR<R, Arg0>;
    } else {
        return BraceInitializableR<R>;
    }
}

template<class G, class Tag, class List, class Ctx, class Actions, class Map, class R>
struct AllBranchesReducibleToR;

template<class G, class Tag, class... B, class Ctx, class Actions, class Map, class R>
struct AllBranchesReducibleToR<G, Tag, typelist<B...>, Ctx, Actions, Map, R>
    : std::bool_constant<(branch_reduces_to_r<G, Tag, B, Ctx, Actions, Map, R>() && ...)>
{};

// Root commit/attempt wrappers emit no BodyItem of their own, so a rule body
// like commit(alt(...)) has the same body layout as alt(...) and splits into
// the inner alternation's branches for deduction and typed reduction.
template<class E>
struct UnwrapRootControl
{
    using type = E;
};
template<class A>
struct UnwrapRootControl<commit<A>> : UnwrapRootControl<A>
{};
template<class A>
struct UnwrapRootControl<attempt<A>> : UnwrapRootControl<A>
{};
template<class E>
using unwrap_root_control_t = typename UnwrapRootControl<E>::type;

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
template<class A>
struct BodyBranches<commit<A>> : BodyBranches<A>
{};
template<class A>
struct BodyBranches<attempt<A>> : BodyBranches<A>
{};

} // namespace detail
} // namespace peg
