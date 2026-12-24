// Rule-body static plans for recognition: BodyItem shape contract, recognizer
// forward declarations, separated-list shape info and operator-chain level
// tables. All AST patterns are on unbound types (rule_ref children) and never
// query ACT/has_action/expr_result or instantiate bound_rule.
#pragma once

#include "peglib/recognition_table.h"
#include "peglib/static_effects.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace peg::detail::rec
{

// How many BodyItems a matched expression appends to its owning rule body:
//   one      -> exactly 1 item (child for rule_ref, leaf for value leaves)
//   zero     -> 0 items (void leaves, cut, predicates, eps)
//   variable -> any number (containers; commit/attempt/lexeme are transparent)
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
    } else if constexpr (LexemeExpr<E> || CommitExpr<E> || AttemptExpr<E>) {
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

struct RuleMatch
{
    MatchStatus status = MatchStatus::fail;
    EntryRef ref = EntryRef::nil();
};

// Forward declarations for two-stage lookup from recognizer_*.h headers;
// defined in recognizer_rule.h (same pattern as fold.h's fold_expr).
template<class G, bool Skip, bool Build, class Ctx, class E>
MatchStatus recognize_expr(peg::RecognizerContext<Ctx>& rctx, const E& e);

template<class G, class Tag, bool Skip, bool Build, class Ctx>
RuleMatch recognize_rule(peg::RecognizerContext<Ctx>& rctx);

// ---------------------------------------------------------------------------
// Separated list shape info (Item >> *(Sep >> Item) and Item >> +(Sep >> Item))
// ---------------------------------------------------------------------------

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
consteval std::size_t rec_separated_list_min()
{
    using Clean = rec_clean_t<E>;
    if constexpr (detail::SeparatedListShape<Clean>::value) {
        return detail::SeparatedListShape<Clean>::minimum;
    } else {
        return 0;
    }
}

template<class E>
consteval bool rec_separated_list_skip()
{
    using Clean = rec_clean_t<E>;
    if constexpr (detail::SeparatedListShape<Clean>::value) {
        return detail::SeparatedListShape<Clean>::skip;
    } else {
        return false;
    }
}

template<class E>
struct RecSeparatedListInfo
{
    static constexpr bool value = rec_separated_list<E>();
    static constexpr std::size_t minimum = rec_separated_list_min<E>();
    static constexpr bool skip = rec_separated_list_skip<E>();
};

template<class E>
inline constexpr bool rec_separated_list_v = rec_separated_list<E>();

// ---------------------------------------------------------------------------
// Operator chain static level table (no ACT / has_action / bound_rule)
// ---------------------------------------------------------------------------

struct RecChainOp
{
    std::int64_t id = 0;
    std::uint32_t level = 0;
};

inline constexpr std::size_t rec_chain_table_size = 64;
using RecChainTable = std::array<RecChainOp, rec_chain_table_size>;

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
    using OperandTag = Operand;
    using OpsType = Ops;
};

struct NoLevelShape
{
    static constexpr bool matched = false;
    using OperandTag = void;
    using OpsType = void;
};

// Context skip mode: bind_type overrides container Skip parameters with the
// context Skip, so unbound S parameters are ignored and rule_refs carry Skip.
template<class Tag, bool S0, class Next, bool S1, class Ops, bool S2, class Next2>
constexpr auto
match_level(std::type_identity<seq<S0, rule_ref<Next>, star<S1, seq<S2, Ops, rule_ref<Next2>>>>>)
{
    if constexpr (std::is_same_v<Next, Next2> && OpsInfo<Ops>::value) {
        return LevelShape<true, false, Next, Ops>{};
    } else {
        return NoLevelShape{};
    }
}

template<class Tag, bool S0, class Next, bool S1, class Ops, bool S2, class SelfRef>
constexpr auto
match_level(std::type_identity<seq<S0, rule_ref<Next>, opt<S1, seq<S2, Ops, rule_ref<SelfRef>>>>>)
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

template<class G, bool Skip>
struct RecChainWalk
{
    template<class Tag, class... Seen>
    static constexpr bool is_level(typelist<Seen...> seen)
    {
        if constexpr (rec_tag_in_list<Tag>(seen) || rec_has_recover<G, Tag>()) {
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

template<class G, class Tag, bool Skip = true>
struct RecChain
{
private:
    using Walk = RecChainWalk<G, Skip>;

public:
    using Levels = decltype(Walk::template levels_walk<Tag>(typelist<>{}));
    using Base = typename decltype(Walk::template base_walk<Tag>(typelist<>{}))::type;
    static constexpr std::size_t count = Levels::size;
};

constexpr void
rec_chain_put(RecChainTable& table, std::size_t& at, std::int64_t id, std::size_t level)
{
    if (at < table.size()) {
        table[at] = RecChainOp{id, static_cast<std::uint32_t>(level)};
    }
    ++at;
}

template<class T, class V>
constexpr void rec_chain_add_ops(RecChainTable& table,
                                 std::size_t& at,
                                 std::size_t level,
                                 const tok_t<tok_is<T, V>>& ops)
{
    rec_chain_put(table, at, chain_detail::id_number(ops.inner.v), level);
}

template<class... A>
constexpr void
rec_chain_add_ops(RecChainTable& table, std::size_t& at, std::size_t level, const alt<A...>& ops)
{
    ops.map_children([&](const auto&... branch) {
        (rec_chain_put(table, at, chain_detail::id_number(branch.inner.v), level), ...);
    });
}

namespace chain_detail
{

template<class G, bool Skip, class... LevelTags>
constexpr void fill_levels(RecChainTable& table, std::size_t& at, typelist<LevelTags...>)
{
    std::size_t level = 0;
    auto one = [&](auto tag) {
        using LT = typename decltype(tag)::type;
        constexpr auto body = LT::template body<G>();
        const auto& rep = get<1>(body.kids);
        const auto& ops = get<0>(rep.kid.kids);
        rec_chain_add_ops(table, at, level, ops);
        ++level;
    };
    (one(std::type_identity<LevelTags>{}), ...);
}

template<class G, class Tag, bool Skip>
constexpr std::size_t op_count()
{
    RecChainTable scratch{};
    std::size_t at = 0;
    fill_levels<G, Skip>(scratch, at, typename RecChain<G, Tag, Skip>::Levels{});
    return at;
}

template<class G, class Tag, bool Skip>
constexpr RecChainTable table_value()
{
    RecChainTable table{};
    std::size_t at = 0;
    using Chain = RecChain<G, Tag, Skip>;
    fill_levels<G, Skip>(table, at, typename Chain::Levels{});
    const auto none_level = static_cast<std::uint32_t>(Chain::count);
    const std::int64_t below = (std::numeric_limits<std::int64_t>::min)();
    for (std::size_t slot = at; slot < table.size(); ++slot) {
        table[slot] = RecChainOp{below + static_cast<std::int64_t>(slot), none_level};
    }
    return table;
}

template<class G, class Tag, bool Skip>
consteval bool valid_chain()
{
    using Chain = RecChain<G, Tag, Skip>;
    if constexpr (Chain::count == 0) {
        return false;
    } else {
        constexpr std::size_t ops = op_count<G, Tag, Skip>();
        if constexpr (ops > rec_chain_table_size) {
            return false;
        } else {
            constexpr RecChainTable table = table_value<G, Tag, Skip>();
            for (std::size_t i = 0; i < ops; ++i) {
                for (std::size_t j = 0; j < i; ++j) {
                    if (table[i].id == table[j].id) {
                        return false;
                    }
                }
            }
            using Base = typename Chain::Base;
            return rec_cut_free<G, rule_ref<Base>>();
        }
    }
}

} // namespace chain_detail

template<class G, class Tag, bool Skip = true>
consteval RecChainTable rec_chain_table()
{
    return chain_detail::table_value<G, Tag, Skip>();
}

template<class G, class Tag, bool Skip = true>
inline constexpr bool rec_chain_v = chain_detail::valid_chain<G, Tag, Skip>();

// Level of operator token id `id` in the prebuilt table; entry_nil_value when
// id is not an operator of this chain.
constexpr std::uint32_t rec_chain_level_of(const RecChainTable& table, std::int64_t id) noexcept
{
    for (std::size_t i = 0; i < rec_chain_table_size; ++i) {
        if (table[i].id == id) {
            return table[i].level;
        }
    }
    return entry_nil_value;
}

template<class G, class Tag, bool Skip = true>
std::uint32_t rec_chain_level_of(std::int64_t id) noexcept
{
    static constexpr RecChainTable table = rec_chain_table<G, Tag, Skip>();
    return rec_chain_level_of(table, id);
}

} // namespace peg::detail::rec
