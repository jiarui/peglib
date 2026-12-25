// Expression AST node types, child-list storage, shared typelist utilities,
// cut lexical check, separated-list shape and expression operators. Pure value
// types over unbound rule_ref handles; recognition and reduction live elsewhere.
#pragma once

#include "peglib/leaves.h"

#include <cstddef>
#include <optional>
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
struct commit;
template<class A>
struct attempt;
struct cut_t;

namespace detail
{

template<class... Ts>
struct typelist
{
    static constexpr std::size_t size = sizeof...(Ts);
};

template<class T0, class...>
struct head
{
    using type = T0;
};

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
template<class... Lists>
using concat_lists_t = typename ConcatLists<Lists...>::type;

template<class T, class List>
struct ListContains;
template<class T, class... Ts>
struct ListContains<T, typelist<Ts...>> : std::bool_constant<(std::is_same_v<T, Ts> || ...)>
{};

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

template<class E>
struct SeparatedListShape
{
    static constexpr bool value = false;
};

template<class Item, class Tail>
struct SeparatedListTailShape
{
    static constexpr bool value = false;
};

template<class Item, class Sep, class TailItem>
struct SeparatedListTailShape<Item, star<seq<Sep, TailItem>>>
{
    static constexpr bool value = std::is_same_v<Item, TailItem>;
    using ItemType = Item;
    using Separator = Sep;
    using Suffix = seq<Sep, TailItem>;
    static constexpr std::size_t minimum = 0;
};

template<class Item, class Sep, class TailItem>
struct SeparatedListTailShape<Item, plus<seq<Sep, TailItem>>>
{
    static constexpr bool value = std::is_same_v<Item, TailItem>;
    using ItemType = Item;
    using Separator = Sep;
    using Suffix = seq<Sep, TailItem>;
    static constexpr std::size_t minimum = 1;
};

template<class Item, class Tail>
struct SeparatedListShape<seq<Item, Tail>> : SeparatedListTailShape<Item, Tail>
{};

template<class E>
inline constexpr bool is_container_v =
    requires(const E& e) { e.map_children([](const auto & ...) {}); };

template<class E, bool InCommit = false>
struct cut_check
{
    static constexpr bool value = true;
};
template<bool InCommit>
struct cut_check<cut_t, InCommit>
{
    static constexpr bool value = InCommit;
};
template<class... A, bool InCommit>
struct cut_check<seq<A...>, InCommit>
{
    static constexpr bool value = (cut_check<A, InCommit>::value && ...);
};
template<class... A, bool InCommit>
struct cut_check<alt<A...>, InCommit>
{
    static constexpr bool value = (cut_check<A, InCommit>::value && ...);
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
template<class A, bool InCommit>
struct cut_check<star<A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<class A, bool InCommit>
struct cut_check<plus<A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<class A, bool InCommit>
struct cut_check<opt<A>, InCommit>
{
    static constexpr bool value = cut_check<A, false>::value;
};
template<class A, bool InCommit>
struct cut_check<times<A>, InCommit>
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

template<class T, std::size_t I>
struct slot
{
    T value{};
};

template<std::size_t I, class T>
constexpr const T& slot_value(const slot<T, I>& s) noexcept
{
    return s.value;
}

template<std::size_t I, class List>
using child_type_t = std::remove_cvref_t<decltype(slot_value<I>(std::declval<const List&>()))>;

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

template<std::size_t I, class... A>
[[nodiscard]] constexpr const child_type_t<I, child_list<A...>>&
get(const child_list<A...>& list) noexcept
{
    return slot_value<I>(list);
}

template<class... A, class B>
[[nodiscard]] constexpr auto append_child(const child_list<A...>& list, B&& last)
{
    return list.visit([&](const auto&... elems) {
        return child_list<A..., std::decay_t<B>>{elems..., std::forward<B>(last)};
    });
}

template<class E, class... B>
[[nodiscard]] constexpr auto prepend_child(const E& first, const child_list<B...>& list)
{
    return list.visit([&](const auto&... elems) { return child_list<E, B...>{first, elems...}; });
}

template<class... A, class... B>
[[nodiscard]] constexpr auto concat_children(const child_list<A...>& a, const child_list<B...>& b)
{
    return a.visit([&](const auto&... xs) {
        return b.visit([&](const auto&... ys) { return child_list<A..., B...>{xs..., ys...}; });
    });
}

} // namespace detail

template<class Tag>
struct rule_ref
{
    using is_peg = void;
    using tag = Tag;
};

template<class... A>
struct seq
{
    using is_peg = void;
    detail::child_list<A...> kids{};
    static constexpr std::size_t arity = sizeof...(A);

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return kids.visit(std::forward<F>(f));
    }
};

template<class... A>
struct alt
{
    using is_peg = void;
    detail::child_list<A...> kids{};
    static constexpr std::size_t arity = sizeof...(A);

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return kids.visit(std::forward<F>(f));
    }
};

template<class A>
struct star
{
    using is_peg = void;
    A kid{};
    static constexpr std::size_t arity = 1;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
};

template<class A>
struct plus
{
    using is_peg = void;
    A kid{};
    static constexpr std::size_t arity = 1;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
};

template<class A>
struct times
{
    using is_peg = void;
    A kid{};
    std::size_t n = 0;
    static constexpr std::size_t arity = 1;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
};

template<class A>
struct opt
{
    using is_peg = void;
    A kid{};
    static constexpr std::size_t arity = 1;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
};

template<class A>
struct not_
{
    using is_peg = void;
    A kid{};
    static constexpr std::size_t arity = 1;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
};

template<class A>
struct and_
{
    using is_peg = void;
    A kid{};
    static constexpr std::size_t arity = 1;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
};

template<class A>
struct commit
{
    using is_peg = void;
    A kid{};
    static constexpr std::size_t arity = 1;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
};

template<class A>
struct attempt
{
    using is_peg = void;
    A kid{};
    static constexpr std::size_t arity = 1;

    template<class F>
    constexpr decltype(auto) map_children(F&& f) const
    {
        return std::forward<F>(f)(kid);
    }
};

struct cut_t
{
    using is_peg = void;
    static constexpr std::size_t arity = 0;
};
inline constexpr cut_t cut{};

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

} // namespace peg
