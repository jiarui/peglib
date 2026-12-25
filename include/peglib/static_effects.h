// Static left-recursion, left-edge effect, StaticInfo and cut reachability
// analyses for unbound recognition ASTs. Depends on static_info.h only.
#pragma once

#include "peglib/static_info.h"

#include <type_traits>

namespace peg::detail::rec
{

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

    template<class... A, class... Seen>
    static constexpr bool run(std::type_identity<seq<A...>>, typelist<Seen...> seen)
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
                 CommitExpr<U> || AttemptExpr<U>)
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

    template<class... A, class... Seen>
    static constexpr RecEffect run(std::type_identity<seq<A...>>, typelist<Seen...> seen)
    {
        return seq_run(seen, typelist<A...>{});
    }
    template<class... A, class... Seen>
    static constexpr RecEffect run(std::type_identity<alt<A...>>, typelist<Seen...> seen)
    {
        return (RecEffect::none | ... | run(std::type_identity<A>{}, seen));
    }

    template<class U, class... Seen>
        requires(StarExpr<U> || PlusExpr<U> || TimesExpr<U> || OptExpr<U> || PredicateExpr<U>)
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
        if constexpr (rec_may_left_recurse<G, Tag>()) {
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

    static constexpr bool dispatchable =
        first.known && !first.nullable && effects == RecEffect::none;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const E& e)
    {
        return rec_first_matches<G>(ctx, e);
    }
};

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
        } else if constexpr (PredicateExpr<E> || StarExpr<E> || PlusExpr<E> || TimesExpr<E> ||
                             OptExpr<E>) {
            using K = std::remove_cvref_t<decltype(std::declval<const E&>().kid)>;
            return run(std::type_identity<K>{});
        } else if constexpr (rec_is_tok_v<E>) {
            using Inner = std::remove_cvref_t<decltype(std::declval<const E&>().inner)>;
            return run(std::type_identity<Inner>{});
        } else {
            return false;
        }
    }

    template<class... A>
    static constexpr bool seq_or_alt(std::type_identity<seq<A...>>)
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

template<class NewL, class SeenL>
struct FreshTagList;

template<class SeenL>
struct FreshTagList<typelist<>, SeenL>
{
    using type = typelist<>;
};

template<class H, class... T, class SeenL>
struct FreshTagList<typelist<H, T...>, SeenL>
{
private:
    static constexpr bool dup = detail::ListContains<H, SeenL>::value;
    using next_seen = std::conditional_t<
        dup, SeenL, detail::concat_two_t<SeenL, detail::typelist<H>>>;
    using rest = typename FreshTagList<detail::typelist<T...>, next_seen>::type;

public:
    using type = std::conditional_t<
        dup, rest, detail::concat_two_t<detail::typelist<H>, rest>>;
};

template<class G, class QueueL, class SeenL>
struct TagBfs;

template<class G, class SeenL>
struct TagBfs<G, detail::typelist<>, SeenL>
{
    using type = SeenL;
};

template<class G, class Head, class... Tail, class SeenL>
struct TagBfs<G, detail::typelist<Head, Tail...>, SeenL>
{
private:
    using body_refs = typename detail::RuleTagsOfExpr<rec_rule_body_t<G, Head>>::type;
    using fresh = typename FreshTagList<body_refs, SeenL>::type;
    using next_seen = detail::concat_two_t<SeenL, fresh>;
    using next_queue = detail::concat_two_t<detail::typelist<Tail...>, fresh>;

public:
    using type = typename TagBfs<G, next_queue, next_seen>::type;
};

template<class G, class E>
struct ReachableRuleTags
{
private:
    using init_refs = typename detail::RuleTagsOfExpr<E>::type;
    using init_tags = typename FreshTagList<init_refs, detail::typelist<>>::type;

public:
    using type = typename TagBfs<G, init_tags, init_tags>::type;
};

} // namespace cut_reach_detail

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

template<class G, class E>
consteval bool rec_reaches_cut()
{
    using Clean = rec_clean_t<E>;
    if constexpr (RecLocalCut<G>::run(std::type_identity<Clean>{})) {
        return true;
    } else {
        using Reachable = typename cut_reach_detail::ReachableRuleTags<G, Clean>::type;
        return AnyRuleLocalCut<G, Reachable>::run();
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

} // namespace peg::detail::rec
