// Fixed-point rule result map inference and whole-graph branch verification for
// typed SemanticActions; runtime reduction lives in semantic_reduce_typed.h.
// RULE(name, T) anchors and static Reducer result seeds guide type lookup; neither
// enters Map, and relaxation only adds bindings to Map and never overrides
// anchors or seeds, so lookup results are monotone. Top-level rule_box always
// verifies every reachable rule against its resolved result type (anchors and
// void seeds use branch_reduces_to_r; non-void seeds and Map bindings also require
// exact AllBranchesMatch).
#pragma once

#include "peglib/semantic_node_types.h"

#include <cstddef>
#include <type_traits>
#include <utility>

namespace peg
{
namespace detail
{

// Branch lists are matched ONLY via class template partial specialization
// (see the MSVC constraint note in semantic_node_types.h): B... are never
// passed as by-value function arguments.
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

// Relax one rule tag into Map. Skips tags already bound in Map, tags with a
// non-void RULE(name, T) declared anchor and tags with a static Reducer seed:
// neither anchors nor seeds enter Map, so Map only grows with fresh bindings
// and a tag's lookup_rule result moves from unknown (no binding) to at most one
// fixed binding and never changes afterwards.
template<class G, class T, class Ctx, class Actions, class Map>
consteval auto relax_tag()
{
    if constexpr (HasListBinding<T, Map> || !std::is_void_v<tag_declared_t<T>> ||
                  boxed<decltype(reducer_seed_box<Actions, T>())> || FixedValueActions<Actions>) {
        return Map{};
    } else {
        using Body = rec::rec_rule_body_t<G, T>;
        using Branches = typename BodyBranches<Body>::type;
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
    if constexpr (FixedValueActions<Actions>) {
        return true;
    } else {
        using Body = rec::rec_rule_body_t<G, Tag>;
        using Branches = typename BodyBranches<Body>::type;
        if constexpr (!std::is_void_v<tag_declared_t<Tag>>) {
            using R = tag_declared_t<Tag>;
            return AllBranchesReducibleToR<G, Tag, Branches, Ctx, Actions, Map, R>::value;
        } else if constexpr (boxed<decltype(reducer_seed_box<Actions, Tag>())>) {
            using SeedR = typename decltype(reducer_seed_box<Actions, Tag>())::type;
            if constexpr (std::is_void_v<SeedR>) {
                return AllBranchesReducibleToR<G, Tag, Branches, Ctx, Actions, Map, SeedR>::value;
            } else {
                return AllBranchesMatch<G, Tag, Branches, Ctx, Actions, Map, SeedR>::value &&
                       AllBranchesReducibleToR<G, Tag, Branches, Ctx, Actions, Map, SeedR>::value;
            }
        } else {
            using Found = decltype(find_binding<Tag>(Map{}));
            if constexpr (!boxed<Found>) {
                return false;
            } else {
                using R = typename Found::type;
                return AllBranchesMatch<G, Tag, Branches, Ctx, Actions, Map, R>::value &&
                       AllBranchesReducibleToR<G, Tag, Branches, Ctx, Actions, Map, R>::value;
            }
        }
    }
}

template<class G, class List, class Ctx, class Actions, class Map>
struct AllRulesVerified;

template<class G, class... T, class Ctx, class Actions, class Map>
struct AllRulesVerified<G, typelist<T...>, Ctx, Actions, Map>
    : std::bool_constant<(rule_verified<G, T, Ctx, Actions, Map>() && ...)>
{};

// One type map per top-level query (G, Tag, Ctx, Actions). Runtime typed
// reduction must look child rules up in this shared Map via lookup_rule and
// never instantiate InferenceData per child rule tag. ok requires the root
// type to resolve via lookup_rule (fixed value_type / anchor / seed / Map) AND
// every reachable rule to pass rule_verified, even when the root itself is an
// anchor or seed rule.
template<class G, class Tag, class Ctx, class Actions>
struct InferenceData
{
    using tags = reachable_tags_t<G, Tag>;
    using map = decltype(fixed_point_map<G, tags, typelist<>, tags::size, Ctx, Actions>());
    static constexpr bool ok = boxed<decltype(lookup_rule<Tag, Actions, map>())> &&
                               AllRulesVerified<G, tags, Ctx, Actions, map>::value;
};

// Top-level rule resolution for non-fixed value_type Actions always goes
// through the verified shared InferenceData map (root type read via
// lookup_rule so anchored/seeded roots resolve without entering Map). Priority
// inside lookup_rule is anchor, then Reducer seed, then Map; fixed Actions
// value_type short-circuits above without instantiating InferenceData.
template<class G, class Tag, class Ctx, class Actions>
consteval auto rule_box()
{
    if constexpr (FixedValueActions<Actions>) {
        return box<typename std::remove_cvref_t<Actions>::value_type>{};
    } else {
        using Data = InferenceData<G, Tag, Ctx, Actions>;
        if constexpr (Data::ok) {
            return lookup_rule<Tag, Actions, typename Data::map>();
        } else {
            return no_value{};
        }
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
