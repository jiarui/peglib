// Static left-recursion, left-edge effect, StaticInfo, cut and abort analyses
// for unbound recognition ASTs. Depends on static_info.h only.
#pragma once

#include "peglib/static_info.h"

#include <type_traits>

namespace peg::detail::rec
{

// Left reentry: can evaluating E reach Target on the left edge without first
// consuming input? Used to detect direct and mutual left recursion.
template<class G, class Target>
struct RecLeftReentry
{
    template<class E, class... Seen>
    static constexpr bool run(std::type_identity<E>, typelist<Seen...>)
    {
        return true;
    }

    template<class A, class... Seen>
        requires(LeafExpr<A>)
    static constexpr bool run(std::type_identity<A>, typelist<Seen...>)
    {
        return false;
    }
    template<class E, class... Seen>
    static constexpr bool run(std::type_identity<tok_t<E>>, typelist<Seen...>)
    {
        return false;
    }

    template<bool S, class... A, class... Seen>
    static constexpr bool run(std::type_identity<seq<S, A...>>, typelist<Seen...> seen)
    {
        return seq_run(seen, typelist<A...>{});
    }
    template<class... A, class... Seen>
    static constexpr bool run(std::type_identity<alt<A...>>, typelist<Seen...> seen)
    {
        return (run(std::type_identity<A>{}, seen) || ...);
    }

    template<class U, class... Seen>
        requires(StarExpr<U> || PlusExpr<U> || TimesExpr<U> || OptExpr<U> || PredicateExpr<U> ||
                 LexemeExpr<U> || CommitExpr<U> || AttemptExpr<U>)
    static constexpr bool run(std::type_identity<U>, typelist<Seen...> seen)
    {
        using K = std::remove_cvref_t<decltype(std::declval<const U&>().kid)>;
        return run(std::type_identity<K>{}, seen);
    }

    template<class Tag, class... Seen>
    static constexpr bool run(std::type_identity<rule_ref<Tag>>, typelist<Seen...> seen)
    {
        if constexpr (std::is_same_v<Tag, Target>) {
            return true;
        } else if constexpr (rec_tag_in_list<Tag>(seen)) {
            return false;
        } else {
            return run(std::type_identity<rec_rule_body_t<G, Tag>>{},
                       rec_prepend(std::type_identity<Tag>{}, seen));
        }
    }

private:
    template<class... Seen>
    static constexpr bool seq_run(typelist<Seen...>, typelist<>)
    {
        return false;
    }
    template<class... Seen, class Head, class... Rest>
    static constexpr bool seq_run(typelist<Seen...> seen, typelist<Head, Rest...>)
    {
        if constexpr (run(std::type_identity<Head>{}, seen)) {
            return true;
        } else {
            if constexpr (rec_nullable<G, Head>()) {
                return seq_run(seen, typelist<Rest...>{});
            } else {
                return false;
            }
        }
    }
};

template<class G, class Tag>
consteval bool rec_may_left_recurse()
{
    return RecLeftReentry<G, Tag>::run(std::type_identity<rec_rule_body_t<G, Tag>>{},
                                       typelist<Tag>{});
}

template<class G, class Tag>
inline constexpr bool rec_may_left_recurse_v = rec_may_left_recurse<G, Tag>();

// Left-edge effects: what evaluating an expression may do before its first
// consuming element.
template<class G>
struct RecLeftEffects
{
    template<class E, class... Seen>
    static constexpr RecEffect run(std::type_identity<E>, typelist<Seen...>)
    {
        return RecEffect::unknown;
    }

    template<class A, class... Seen>
        requires(VoidLeafExpr<A>)
    static constexpr RecEffect run(std::type_identity<A>, typelist<Seen...>)
    {
        return RecEffect::none;
    }

    template<class E, class... Seen>
    static constexpr RecEffect run(std::type_identity<tok_t<E>>, typelist<Seen...> seen)
    {
        return run(std::type_identity<E>{}, seen);
    }
    template<std::size_t N, class... Seen>
    static constexpr RecEffect run(std::type_identity<tok_lit_t<N>>, typelist<Seen...>)
    {
        return RecEffect::none;
    }
    template<class F, class... Seen>
    static constexpr RecEffect run(std::type_identity<matcher_t<F>>, typelist<Seen...>)
    {
        return rec_matcher_classified<F>() ? RecEffect::none : RecEffect::matcher;
    }
    template<class... Seen>
    static constexpr RecEffect run(std::type_identity<cut_t>, typelist<Seen...>)
    {
        return RecEffect::cut;
    }

    template<bool S, class... A, class... Seen>
    static constexpr RecEffect run(std::type_identity<seq<S, A...>>, typelist<Seen...> seen)
    {
        return seq_run(seen, typelist<A...>{});
    }
    template<class... A, class... Seen>
    static constexpr RecEffect run(std::type_identity<alt<A...>>, typelist<Seen...> seen)
    {
        return (RecEffect::none | ... | run(std::type_identity<A>{}, seen));
    }

    template<class U, class... Seen>
        requires(StarExpr<U> || PlusExpr<U> || TimesExpr<U> || OptExpr<U> || PredicateExpr<U> ||
                 LexemeExpr<U>)
    static constexpr RecEffect run(std::type_identity<U>, typelist<Seen...> seen)
    {
        using K = std::remove_cvref_t<decltype(std::declval<const U&>().kid)>;
        return run(std::type_identity<K>{}, seen);
    }
    template<class A, class... Seen>
    static constexpr RecEffect run(std::type_identity<commit<A>>, typelist<Seen...> seen)
    {
        return RecEffect::cut | run(std::type_identity<A>{}, seen);
    }
    template<class A, class... Seen>
    static constexpr RecEffect run(std::type_identity<attempt<A>>, typelist<Seen...> seen)
    {
        return RecEffect::cut | run(std::type_identity<A>{}, seen);
    }

    template<class Tag, class... Seen>
    static constexpr RecEffect run(std::type_identity<rule_ref<Tag>>, typelist<Seen...> seen)
    {
        if constexpr (rec_has_recover<G, Tag>()) {
            return RecEffect::recovery;
        } else if constexpr (rec_may_left_recurse<G, Tag>()) {
            return RecEffect::left_recursion;
        } else if constexpr (rec_tag_in_list<Tag>(seen)) {
            return RecEffect::unknown;
        } else {
            return run(std::type_identity<rec_rule_body_t<G, Tag>>{},
                       rec_prepend(std::type_identity<Tag>{}, seen));
        }
    }

private:
    template<class... Seen>
    static constexpr RecEffect seq_run(typelist<Seen...>, typelist<>)
    {
        return RecEffect::none;
    }
    template<class... Seen, class Head, class... Rest>
    static constexpr RecEffect seq_run(typelist<Seen...> seen, typelist<Head, Rest...>)
    {
        constexpr RecEffect head = run(std::type_identity<Head>{}, seen);
        if constexpr (sizeof...(Rest) != 0 && rec_first<G, Head>().nullable) {
            return head | seq_run(seen, typelist<Rest...>{});
        } else {
            return head;
        }
    }
};

template<class G, class E>
consteval RecEffect rec_left_effects()
{
    using Clean = rec_clean_t<E>;
    return RecLeftEffects<G>::run(std::type_identity<Clean>{}, typelist<>{});
}

template<class G, class E>
inline constexpr RecEffect rec_left_effects_v = rec_left_effects<G, E>();

template<class G, class E>
struct RecStaticInfo
{
    static constexpr RecFirstInfo first = rec_first<G, E>();
    static constexpr bool first_known = first.known;
    static constexpr bool nullable = first.nullable;
    static constexpr RecKeyKind key_kind = first.key_kind;
    static constexpr bool may_be_nullable = first.nullable || !first.known;
    static constexpr RecEffect effects = rec_left_effects<G, E>();

    // First element decides: known, cannot match empty and no left-edge effect.
    // For a dispatchable expression, !matches(ctx, e) implies e cannot match
    // and produces no cut/commit/matcher side effect on its left edge.
    static constexpr bool dispatchable =
        first.known && !first.nullable && effects == RecEffect::none;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const E& e)
    {
        return rec_first_matches<G>(ctx, e);
    }
};

// Whether an expression structurally reaches a cut / commit / attempt region.
// This is pure reachability on the AST plus rule-reference graph (not runtime
// evaluation order). Any walk with repeated rule tags yields a simple walk to
// the same cut target by deleting cycles, so this equals: local cut in E itself
// OR local cut in the body of any rule tag reachable from E via rule_ref.
// The old path-'seen' recursive visitor enumerated every simple path on diamond
// DAGs (exponential; exceeded Clang's default constexpr step limit on LuaParser).
// Here an enqueue-deduplicated BFS expands each distinct rule tag at most once,
// and each reachable rule body's local cut check runs at most once.
template<class G>
struct RecLocalCut
{
    template<class E>
    static constexpr bool run(std::type_identity<E>)
    {
        if constexpr (CutExpr<E> || CommitExpr<E> || AttemptExpr<E>) {
            return true;
        } else if constexpr (SeqExpr<E> || AltExpr<E>) {
            return seq_or_alt(std::type_identity<E>{});
        } else if constexpr (LexemeExpr<E> || PredicateExpr<E> || StarExpr<E> || PlusExpr<E> ||
                             TimesExpr<E> || OptExpr<E>) {
            using K = std::remove_cvref_t<decltype(std::declval<const E&>().kid)>;
            return run(std::type_identity<K>{});
        } else if constexpr (rec_is_tok_v<E>) {
            using Inner = std::remove_cvref_t<decltype(std::declval<const E&>().inner)>;
            return run(std::type_identity<Inner>{});
        } else {
            return false;
        }
    }

    template<bool S, class... A>
    static constexpr bool seq_or_alt(std::type_identity<seq<S, A...>>)
    {
        return (run(std::type_identity<A>{}) || ...);
    }
    template<class... A>
    static constexpr bool seq_or_alt(std::type_identity<alt<A...>>)
    {
        return (run(std::type_identity<A>{}) || ...);
    }
};

namespace cut_reach_detail
{

template<class A, class B>
struct ConcatTags;
template<class... A, class... B>
struct ConcatTags<typelist<A...>, typelist<B...>>
{
    using type = typelist<A..., B...>;
};

template<class... Lists>
struct ConcatTagLists;
template<>
struct ConcatTagLists<>
{
    using type = typelist<>;
};
template<class Head, class... Tail>
struct ConcatTagLists<Head, Tail...>
{
    using type = typename ConcatTags<Head, typename ConcatTagLists<Tail...>::type>::type;
};

template<class Tag, class List>
struct PrependTag;
template<class Tag, class... Ts>
struct PrependTag<Tag, typelist<Ts...>>
{
    using type = typelist<Tag, Ts...>;
};

template<class List>
struct RefsInChildren;

template<class E>
struct RuleTagsOfExpr
{
    using type = typelist<>;
};

template<class Tag>
struct RuleTagsOfExpr<rule_ref<Tag>>
{
    using type = typelist<Tag>;
};

template<class E>
    requires is_container_v<E>
struct RuleTagsOfExpr<E>
{
    using child_list_t = decltype(std::declval<const E&>().map_children(
        [](const auto&... kids) { return typelist<std::remove_cvref_t<decltype(kids)>...>{}; }));
    using type = typename RefsInChildren<child_list_t>::type;
};

template<class... C>
struct RefsInChildren<typelist<C...>>
{
    using type = typename ConcatTagLists<typename RuleTagsOfExpr<C>::type...>::type;
};

template<class NewL, class SeenL, class AccL>
struct FreshTagsImpl;

template<class SeenL, class AccL>
struct FreshTagsImpl<typelist<>, SeenL, AccL>
{
    using type = AccL;
};

template<class H, class... T, class SeenL, class AccL>
struct FreshTagsImpl<typelist<H, T...>, SeenL, AccL>
{
private:
    static constexpr bool already = rec_tag_in_list<H>(SeenL{}) || rec_tag_in_list<H>(AccL{});
    using next_acc = std::conditional_t<already, AccL, typename PrependTag<H, AccL>::type>;

public:
    using type = typename FreshTagsImpl<typelist<T...>, SeenL, next_acc>::type;
};

template<class G, class QueueL, class SeenL>
struct BfsTags;

template<class G, class SeenL>
struct BfsTags<G, typelist<>, SeenL>
{
    using type = SeenL;
};

template<class G, class Head, class... Tail, class SeenL>
struct BfsTags<G, typelist<Head, Tail...>, SeenL>
{
private:
    using body_refs = typename RuleTagsOfExpr<rec_rule_body_t<G, Head>>::type;
    using fresh = typename FreshTagsImpl<body_refs, SeenL, typelist<>>::type;
    using next_seen = typename ConcatTags<SeenL, fresh>::type;
    using next_queue = typename ConcatTags<typelist<Tail...>, fresh>::type;

public:
    using type = typename BfsTags<G, next_queue, next_seen>::type;
};

template<class G, class E>
struct ReachableRuleTags
{
private:
    using clean = rec_clean_t<E>;
    using init_refs = typename RuleTagsOfExpr<clean>::type;
    using init_tags = typename FreshTagsImpl<init_refs, typelist<>, typelist<>>::type;

public:
    using type = typename BfsTags<G, init_tags, init_tags>::type;
};

template<class G, class List>
struct AnyRuleLocalCut;

template<class G, class... Tags>
struct AnyRuleLocalCut<G, typelist<Tags...>>
{
    static constexpr bool run()
    {
        return (RecLocalCut<G>::run(std::type_identity<rec_rule_body_t<G, Tags>>{}) || ...);
    }
};

} // namespace cut_reach_detail

// AnyWalk equivalence holds because cut/commit/attempt targets are absorbing
// nodes in this structural walk (no negation or control-flow branch in the OR).
template<class G, class E>
consteval bool rec_reaches_cut()
{
    using Clean = rec_clean_t<E>;
    if constexpr (RecLocalCut<G>::run(std::type_identity<Clean>{})) {
        return true;
    } else {
        using Reachable = typename cut_reach_detail::ReachableRuleTags<G, Clean>::type;
        return cut_reach_detail::AnyRuleLocalCut<G, Reachable>::run();
    }
}

template<class G, class E>
inline constexpr bool rec_reaches_cut_v = rec_reaches_cut<G, E>();

template<class G, class E>
consteval bool rec_cut_free()
{
    return !rec_reaches_cut<G, E>();
}

template<class G, class E>
inline constexpr bool rec_cut_free_v = rec_cut_free<G, E>();

template<class G, class Tag>
consteval bool rec_rule_cut_free()
{
    return rec_cut_free<G, rec_rule_body_t<G, Tag>>();
}

// Whether evaluation can end in Abort (conservative on cycles).
template<class G>
struct RecMayAbort
{
    template<class E, class... Seen>
    static constexpr bool run(std::type_identity<E>, typelist<Seen...>)
    {
        return true;
    }

    template<class A, class... Seen>
        requires(((VoidLeafExpr<A> && !CutExpr<A>) || ValueLeafExpr<A>))
    static constexpr bool run(std::type_identity<A>, typelist<Seen...>)
    {
        return false;
    }

    template<class E, class... Seen>
    static constexpr bool run(std::type_identity<tok_t<E>>, typelist<Seen...>)
    {
        return false;
    }
    template<class... Seen>
    static constexpr bool run(std::type_identity<cut_t>, typelist<Seen...>)
    {
        return true;
    }
    template<class A, class... Seen>
        requires(CommitExpr<A> || AttemptExpr<A> || PredicateExpr<A>)
    static constexpr bool run(std::type_identity<A>, typelist<Seen...>)
    {
        return true;
    }

    template<bool S, class... A, class... Seen>
    static constexpr bool run(std::type_identity<seq<S, A...>>, typelist<Seen...> seen)
    {
        return (run(std::type_identity<A>{}, seen) || ...);
    }
    template<class... A, class... Seen>
    static constexpr bool run(std::type_identity<alt<A...>>, typelist<Seen...> seen)
    {
        return (run(std::type_identity<A>{}, seen) || ...);
    }

    template<class U, class... Seen>
        requires(StarExpr<U> || PlusExpr<U> || TimesExpr<U> || OptExpr<U> || LexemeExpr<U>)
    static constexpr bool run(std::type_identity<U>, typelist<Seen...> seen)
    {
        using K = std::remove_cvref_t<decltype(std::declval<const U&>().kid)>;
        return run(std::type_identity<K>{}, seen);
    }

    template<class Tag, class... Seen>
    static constexpr bool run(std::type_identity<rule_ref<Tag>>, typelist<Seen...> seen)
    {
        if constexpr (rec_tag_in_list<Tag>(seen)) {
            return true;
        } else {
            return run(std::type_identity<rec_rule_body_t<G, Tag>>{},
                       rec_prepend(std::type_identity<Tag>{}, seen));
        }
    }
};

template<class G, class E>
consteval bool rec_may_abort()
{
    using Clean = rec_clean_t<E>;
    return RecMayAbort<G>::run(std::type_identity<Clean>{}, typelist<>{});
}

template<class G, class E>
inline constexpr bool rec_may_abort_v = rec_may_abort<G, E>();

} // namespace peg::detail::rec
