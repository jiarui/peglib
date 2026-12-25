// Rule-body static plans for recognition: BodyItem shape contract, recognizer
// forward declarations, separated-list shape predicate and operator-chain level
// structure / validity checks. All AST patterns are on unbound types.
#pragma once

#include "peglib/recognition_table.h"
#include "peglib/static_effects.h"

#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace peg::detail::rec
{

enum class BodyItemShapeKind : unsigned char
{
    zero,
    one,
    variable
};

namespace body_shape_detail
{

template<class E>
constexpr BodyItemShapeKind shape_of_tag(std::type_identity<E>)
{
    if constexpr (RuleRefExpr<E> || ValueLeafExpr<E>) {
        return BodyItemShapeKind::one;
    } else if constexpr (CutExpr<E> || PredicateExpr<E> || VoidLeafExpr<E>) {
        return BodyItemShapeKind::zero;
    } else if constexpr (CommitExpr<E> || AttemptExpr<E>) {
        using Kid = std::remove_cvref_t<decltype(std::declval<const E&>().kid)>;
        return shape_of_tag(std::type_identity<Kid>{});
    } else {
        return BodyItemShapeKind::variable;
    }
}

} // namespace body_shape_detail

template<class E>
consteval BodyItemShapeKind body_item_shape()
{
    using Clean = rec_clean_t<E>;
    return body_shape_detail::shape_of_tag(std::type_identity<Clean>{});
}

template<class E>
inline constexpr BodyItemShapeKind body_item_shape_v = body_item_shape<E>();

template<class G, bool Build, class Ctx, class E>
MatchStatus recognize_expr(peg::RecognizerContext<Ctx>& rctx, const E& e);

template<class G, class Tag, bool Build, class Ctx>
MatchStatus recognize_rule(peg::RecognizerContext<Ctx>& rctx);

template<class E>
consteval bool rec_separated_list()
{
    using Clean = rec_clean_t<E>;
    if constexpr (!detail::SeparatedListShape<Clean>::value) {
        return false;
    } else {
        using Shape = detail::SeparatedListShape<Clean>;
        using Sep = typename Shape::Separator;
        using Item = typename Shape::ItemType;
        return body_item_shape_v<Sep> == BodyItemShapeKind::zero &&
               body_item_shape_v<Item> != BodyItemShapeKind::zero;
    }
}

template<class E>
inline constexpr bool rec_separated_list_v = rec_separated_list<E>();

namespace chain_detail
{

constexpr std::int64_t id_number(const auto& v)
{
    using V = std::remove_cvref_t<decltype(v)>;
    if constexpr (std::is_enum_v<V>) {
        return static_cast<std::int64_t>(static_cast<std::underlying_type_t<V>>(v));
    } else {
        return static_cast<std::int64_t>(v);
    }
}

template<class Ops>
struct OpsInfo
{
    static constexpr bool value = false;
    static constexpr std::size_t count = 0;
    using token = void;
};

template<class T, class V>
struct OpsInfo<tok_t<tok_is<T, V>>>
{
    static constexpr bool value = true;
    static constexpr std::size_t count = 1;
    using token = T;
};

template<class A, class... Rest>
consteval bool alt_ops_valid()
{
    if constexpr (!OpsInfo<A>::value) {
        return false;
    } else {
        using Tok = typename OpsInfo<A>::token;
        return ((OpsInfo<Rest>::value && std::is_same_v<Tok, typename OpsInfo<Rest>::token>) &&
                ...);
    }
}

template<class... A>
struct OpsInfo<alt<A...>>
{
    static constexpr bool value = (sizeof...(A) >= 2) && alt_ops_valid<A...>();
    static constexpr std::size_t count = sizeof...(A);
    using token = void;
};

template<bool Left, bool Right, class Operand, class Ops>
struct LevelShape
{
    static constexpr bool matched = true;
    static constexpr bool left = Left;
    using OperandTag = Operand;
    using OpsType = Ops;
    using ops_type = Ops;
};

struct NoLevelShape
{
    static constexpr bool matched = false;
    static constexpr bool left = false;
    using OperandTag = void;
    using OpsType = void;
    using ops_type = void;
};

template<class Tag, class Next, class Ops, class Next2>
constexpr auto
match_level(std::type_identity<seq<rule_ref<Next>, star<seq<Ops, rule_ref<Next2>>>>>)
{
    if constexpr (std::is_same_v<Next, Next2> && OpsInfo<Ops>::value) {
        return LevelShape<true, false, Next, Ops>{};
    } else {
        return NoLevelShape{};
    }
}

template<class Tag, class Next, class Ops, class SelfRef>
constexpr auto
match_level(std::type_identity<seq<rule_ref<Next>, opt<seq<Ops, rule_ref<SelfRef>>>>>)
{
    if constexpr (std::is_same_v<Tag, SelfRef> && OpsInfo<Ops>::value) {
        return LevelShape<false, true, Next, Ops>{};
    } else {
        return NoLevelShape{};
    }
}

template<class Tag, class Body>
constexpr auto match_level(std::type_identity<Body>)
{
    return NoLevelShape{};
}

} // namespace chain_detail

template<class Tag, class Body>
using rec_chain_level_info =
    decltype(chain_detail::match_level<Tag>(std::type_identity<Body>{}));

template<class G>
struct RecChainWalk
{
    template<class Tag, class... Seen>
    static constexpr bool is_level(typelist<Seen...> seen)
    {
        if constexpr (rec_tag_in_list<Tag>(seen)) {
            return false;
        } else {
            using Level = decltype(chain_detail::match_level<Tag>(
                std::type_identity<rec_rule_body_t<G, Tag>>{}));
            return Level::matched;
        }
    }

    template<class Tag, class... Seen>
    static constexpr auto levels_walk(typelist<Seen...> seen)
    {
        if constexpr (!is_level<Tag>(seen)) {
            return typelist<>{};
        } else {
            using Level = decltype(chain_detail::match_level<Tag>(
                std::type_identity<rec_rule_body_t<G, Tag>>{}));
            using Operand = typename Level::OperandTag;
            const auto below = levels_walk<Operand>(rec_prepend(std::type_identity<Tag>{}, seen));
            return rec_prepend(std::type_identity<Tag>{}, below);
        }
    }

    template<class Tag, class... Seen>
    static constexpr auto base_walk(typelist<Seen...> seen)
    {
        if constexpr (!is_level<Tag>(seen)) {
            return std::type_identity<Tag>{};
        } else {
            using Level = decltype(chain_detail::match_level<Tag>(
                std::type_identity<rec_rule_body_t<G, Tag>>{}));
            using Operand = typename Level::OperandTag;
            return base_walk<Operand>(rec_prepend(std::type_identity<Tag>{}, seen));
        }
    }
};

template<class G, class Tag>
struct RecChain
{
private:
    using Walk = RecChainWalk<G>;

public:
    using Levels = decltype(Walk::template levels_walk<Tag>(typelist<>{}));
    using Base = typename decltype(Walk::template base_walk<Tag>(typelist<>{}))::type;
    static constexpr std::size_t count = Levels::size;
};

namespace chain_detail
{

template<class T, class V>
constexpr void collect_ops_ids(const tok_t<tok_is<T, V>>& ops,
                               std::int64_t* ids,
                               std::size_t& n,
                               std::size_t cap)
{
    if (n < cap) {
        ids[n] = id_number(ops.inner.v);
    }
    ++n;
}

template<class... A>
constexpr void collect_ops_ids(const alt<A...>& ops,
                               std::int64_t* ids,
                               std::size_t& n,
                               std::size_t cap)
{
    ops.map_children([&](const auto&... branch) {
        (collect_ops_ids(branch, ids, n, cap), ...);
    });
}

template<class G, class List>
struct ChainOpsCollector;

template<class G, class... L>
struct ChainOpsCollector<G, typelist<L...>>
{
    static constexpr std::size_t run(std::int64_t* ids, std::size_t cap)
    {
        std::size_t n = 0;
        auto one = [&](auto tag) {
            using LT = typename decltype(tag)::type;
            constexpr auto body = LT::template body<G>();
            const auto& rep = get<1>(body.kids);
            const auto& ops = get<0>(rep.kid.kids);
            collect_ops_ids(ops, ids, n, cap);
        };
        (one(std::type_identity<L>{}), ...);
        return n;
    }
};

template<class G, class Tag>
consteval bool valid_chain()
{
    using Chain = RecChain<G, Tag>;
    if constexpr (Chain::count == 0) {
        return false;
    } else {
        constexpr std::size_t cap = 64;
        std::int64_t ids[cap]{};
        const std::size_t n = ChainOpsCollector<G, typename Chain::Levels>::run(ids, cap);
        if (n > cap) {
            return false;
        }
        for (std::size_t i = 0; i < n; ++i) {
            for (std::size_t j = 0; j < i; ++j) {
                if (ids[i] == ids[j]) {
                    return false;
                }
            }
        }
        using Base = typename Chain::Base;
        return rec_cut_free<G, rule_ref<Base>>();
    }
}

} // namespace chain_detail

template<class G, class Tag>
inline constexpr bool rec_chain_v = chain_detail::valid_chain<G, Tag>();

} // namespace peg::detail::rec
