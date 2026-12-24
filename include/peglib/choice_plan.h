// Choice dispatch plan and shared rule-prefix plan for alternation on unbound
// recognition ASTs. Self-contained: depends only on static_effects.h, never on
// capture.h. Choice tables classify on the first element only for branches
// whose StaticInfo is dispatchable.
#pragma once

#include "peglib/recognition_entry.h"
#include "peglib/static_effects.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace peg::detail::rec
{

enum class RecChoiceResult : unsigned char
{
    no_match,
    direct,
    group,
    generic
};

struct RecChoiceEntry
{
    std::uint32_t first = entry_nil_value;
    RecChoiceResult result = RecChoiceResult::no_match;
};

static_assert(sizeof(RecChoiceEntry) == 8);

constexpr std::int64_t rec_choice_number(const auto& v)
{
    using V = std::remove_cvref_t<decltype(v)>;
    if constexpr (std::is_enum_v<V>) {
        return static_cast<std::int64_t>(static_cast<std::underlying_type_t<V>>(v));
    } else {
        return static_cast<std::int64_t>(v);
    }
}

template<class Key>
struct RecProbeToken
{
    Key id;
};

template<class Key, RecKeyKind Kind>
struct RecKeyProbe
{
    using value_type = Key;
    Key key;

    constexpr bool ended() const noexcept { return false; }
    constexpr auto current() const noexcept
    {
        if constexpr (Kind == RecKeyKind::token_id) {
            return RecProbeToken<Key>{key};
        } else {
            return key;
        }
    }
};

template<class G>
struct RecAltKeyKind
{
    template<class... A>
    static constexpr RecKeyKind of(std::type_identity<alt<A...>>)
    {
        RecKeyKind k = RecKeyKind::unknown;
        auto add = [&](auto tag) {
            using B = typename decltype(tag)::type;
            if constexpr (RecStaticInfo<G, B>::dispatchable) {
                k = rec_common_key(k, RecStaticInfo<G, B>::key_kind);
            }
        };
        (add(std::type_identity<A>{}), ...);
        return k;
    }
};

template<class G, class Alt>
consteval RecKeyKind rec_alt_key_kind()
{
    using Clean = rec_clean_t<Alt>;
    return RecAltKeyKind<G>::of(std::type_identity<Clean>{});
}

template<class Ctx, RecKeyKind Kind>
consteval auto rec_choice_key_type()
{
    using Elem = typename Ctx::value_type;
    if constexpr (Kind == RecKeyKind::token_id) {
        if constexpr (requires(const Elem& e) { e.id; }) {
            return std::type_identity<std::remove_cv_t<decltype(std::declval<const Elem&>().id)>>{};
        } else {
            return std::type_identity<Elem>{};
        }
    } else {
        return std::type_identity<Elem>{};
    }
}

template<class Ctx, RecKeyKind Kind>
consteval bool rec_choice_key_supported()
{
    using Elem = typename Ctx::value_type;
    if constexpr (Kind == RecKeyKind::character) {
        return std::is_integral_v<Elem>;
    } else if constexpr (Kind == RecKeyKind::token_id) {
        if constexpr (requires(const Elem& e) { e.id; }) {
            using Id = std::remove_cv_t<decltype(std::declval<const Elem&>().id)>;
            return std::is_integral_v<Id> || std::is_enum_v<Id>;
        } else {
            return false;
        }
    } else {
        return false;
    }
}

// Choice plan of one alternation for input Ctx. For character keys over an
// 8-bit value_type builds a 256-entry table once; other keys classify per key
// on demand. Stores a copy of the small unbound AST value (no bound_rule).
template<class G, AltExpr Alt, class Ctx>
class RecChoicePlan
{
    using CleanAlt = rec_clean_t<Alt>;

public:
    static constexpr RecKeyKind element_kind = rec_alt_key_kind<G, CleanAlt>();
    static constexpr bool supported = rec_choice_key_supported<Ctx, element_kind>();
    static constexpr bool table_mode =
        supported && element_kind == RecKeyKind::character && sizeof(typename Ctx::value_type) == 1;

private:
    using Key = typename decltype(rec_choice_key_type<Ctx, element_kind>())::type;
    static constexpr std::size_t storage_size = table_mode ? 256 : 1;

public:
    constexpr explicit RecChoicePlan(const CleanAlt& e) : m_alt{e}
    {
        if constexpr (!supported) {
            m_outside = {entry_nil_value, RecChoiceResult::generic};
        } else {
            m_outside = classify<false>(e, Key{});
        }
        if constexpr (table_mode) {
            m_table.fill(m_outside);
            for (std::size_t v = 0; v < 256; ++v) {
                m_table[v] = classify<true>(e, static_cast<Key>(v));
            }
        }
    }

    static constexpr RecKeyKind key_kind() noexcept { return element_kind; }

    constexpr RecChoiceEntry entry(Key key) const
    {
        if constexpr (!supported) {
            (void)key;
            return {entry_nil_value, RecChoiceResult::generic};
        } else if constexpr (table_mode) {
            const auto index = static_cast<std::size_t>(static_cast<unsigned char>(key));
            return m_table[index];
        } else {
            return classify<true>(m_alt, key);
        }
    }

    constexpr RecChoiceEntry choose(const Ctx& ctx) const
    {
        if constexpr (!supported) {
            return {entry_nil_value, RecChoiceResult::generic};
        } else if (ctx.ended()) {
            return m_outside;
        } else if constexpr (element_kind == RecKeyKind::token_id) {
            return entry(ctx.current().id);
        } else {
            return entry(static_cast<Key>(ctx.current()));
        }
    }

private:
    template<bool Match>
    static constexpr RecChoiceEntry classify(const CleanAlt& e, Key key)
    {
        RecChoiceEntry out{};
        std::uint32_t candidates = 0;
        bool stopped = false;
        std::size_t index = 0;
        RecKeyProbe<Key, element_kind> probe{key};
        e.map_children([&](const auto&... branches) {
            auto branch = [&](const auto& value) {
                const std::size_t i = index++;
                if (stopped) {
                    return;
                }
                using B = rec_clean_t<decltype(value)>;
                using Info = RecStaticInfo<G, B>;
                if constexpr (Info::dispatchable && Info::key_kind == element_kind) {
                    if constexpr (Match) {
                        if (Info::matches(probe, value)) {
                            if (out.first == entry_nil_value) {
                                out.first = static_cast<std::uint32_t>(i);
                            }
                            ++candidates;
                        }
                    }
                } else {
                    if (out.first == entry_nil_value) {
                        out.first = static_cast<std::uint32_t>(i);
                        out.result = RecChoiceResult::generic;
                    } else {
                        ++candidates;
                    }
                    stopped = true;
                }
            };
            (branch(branches), ...);
        });
        if (out.result != RecChoiceResult::generic) {
            out.result = out.first == entry_nil_value
                             ? RecChoiceResult::no_match
                             : (candidates == 1 ? RecChoiceResult::direct : RecChoiceResult::group);
        }
        return out;
    }

    CleanAlt m_alt;
    RecChoiceEntry m_outside{};
    std::array<RecChoiceEntry, storage_size> m_table{};
};

// ---------------------------------------------------------------------------
// Shared rule prefix plan (unbound rule_ref heads)
// ---------------------------------------------------------------------------

struct RecPrefixSpec
{
    bool enabled = false;
    std::size_t count = 0;
};

template<class G>
struct RecPrefixImpl
{
    template<class B>
    static constexpr auto branch_tag(std::type_identity<B>)
    {
        return std::type_identity<void>{};
    }

    template<class P>
    static constexpr auto branch_tag(std::type_identity<rule_ref<P>>)
    {
        if constexpr (!rec_has_recover<G, P>() && !rec_may_left_recurse<G, P>()) {
            return std::type_identity<P>{};
        } else {
            return std::type_identity<void>{};
        }
    }

    template<bool S, class P, class... Rest>
    static constexpr auto branch_tag(std::type_identity<seq<S, rule_ref<P>, Rest...>>)
    {
        if constexpr (!rec_has_recover<G, P>() && !rec_may_left_recurse<G, P>()) {
            return std::type_identity<P>{};
        } else {
            return std::type_identity<void>{};
        }
    }

    template<class PrefixTag>
    static constexpr std::size_t run_count(typelist<>)
    {
        return 0;
    }

    template<class PrefixTag, class B0, class... Bs>
    static constexpr std::size_t run_count(typelist<B0, Bs...>)
    {
        if constexpr (!std::is_same_v<PrefixTag, void>) {
            using HeadTag = typename decltype(branch_tag(std::type_identity<B0>{}))::type;
            if constexpr (std::is_same_v<HeadTag, PrefixTag>) {
                return 1 + run_count<PrefixTag>(typelist<Bs...>{});
            } else {
                return 0;
            }
        } else {
            return 0;
        }
    }

    template<class Alt>
    static constexpr auto first_tag(std::type_identity<Alt>)
    {
        return std::type_identity<void>{};
    }

    template<class A0, class... As>
    static constexpr auto first_tag(std::type_identity<alt<A0, As...>>)
    {
        return branch_tag(std::type_identity<A0>{});
    }

    template<class Alt>
    static constexpr RecPrefixSpec spec(std::type_identity<Alt>)
    {
        return {false, 0};
    }

    template<class A0, class... As>
    static constexpr RecPrefixSpec spec(std::type_identity<alt<A0, As...>>)
    {
        using PrefixTag = typename decltype(first_tag(std::type_identity<alt<A0, As...>>{}))::type;
        const std::size_t n = run_count<PrefixTag>(typelist<A0, As...>{});
        return {n >= 2, n >= 2 ? n : 0};
    }
};

template<class G, AltExpr Alt, bool Skip = true>
struct RecPrefixPlan
{
private:
    using Impl = RecPrefixImpl<G>;
    using CleanAlt = rec_clean_t<Alt>;

public:
    static constexpr auto prefix_tag() noexcept
    {
        return Impl::first_tag(std::type_identity<CleanAlt>{});
    }
    using PrefixTag = typename decltype(prefix_tag())::type;
    static constexpr RecPrefixSpec spec = Impl::spec(std::type_identity<CleanAlt>{});
    static constexpr bool enabled = spec.enabled;
    static constexpr std::size_t count = spec.count;
};

} // namespace peg::detail::rec
