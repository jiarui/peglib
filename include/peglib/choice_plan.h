// Choice dispatch table (8-bit character keys) and shared rule-prefix plan for
// alternation on unbound recognition ASTs. Non-table keys use the ordered
// single-pass FIRST skip path in recognizer_choice.h.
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

namespace choice_plan_detail
{

template<class G, class List>
struct AltKeyKind;

template<class G, class... B>
struct AltKeyKind<G, typelist<B...>>
{
    static consteval RecKeyKind run()
    {
        RecKeyKind k = RecKeyKind::unknown;
        auto add = [&](auto tag) {
            using X = typename decltype(tag)::type;
            if constexpr (RecStaticInfo<G, X>::dispatchable) {
                k = rec_common_key(k, RecStaticInfo<G, X>::key_kind);
            }
        };
        (add(std::type_identity<B>{}), ...);
        return k;
    }
};

template<class G, class E>
constexpr RecKeyKind alt_key_kind()
{
    using List = decltype(std::declval<const E&>().map_children(
        [](const auto&... b) { return typelist<rec_clean_t<decltype(b)>...>{}; }));
    return AltKeyKind<G, List>::run();
}

// Namespace-level probe shared by every alt plan with the same Key type, so
// rec_first_matches specializations are shared across alts rather than forming
// an (Alt x Probe) instantiation product.
template<class Key>
struct TableProbe
{
    using value_type = Key;
    Key key;
    constexpr bool ended() const noexcept { return false; }
    constexpr Key current() const noexcept { return key; }
};

} // namespace choice_plan_detail

template<class G, AltExpr Alt, class Ctx>
class RecChoicePlan
{
    using CleanAlt = rec_clean_t<Alt>;
    using Elem = typename Ctx::value_type;

public:
    static constexpr RecKeyKind element_kind =
        choice_plan_detail::alt_key_kind<G, CleanAlt>();
    static constexpr bool supported =
        element_kind == RecKeyKind::character ? std::is_integral_v<Elem> : false;
    static constexpr bool table_mode =
        supported && element_kind == RecKeyKind::character && sizeof(Elem) == 1;

private:
    using Key = std::conditional_t<std::is_integral_v<Elem>, Elem, int>;
    static constexpr std::size_t storage_size = table_mode ? 256 : 1;

public:
    constexpr explicit RecChoicePlan(const CleanAlt& e)
    {
        m_outside = classify<false>(e, Key{});
        if constexpr (table_mode) {
            m_table.fill(m_outside);
            for (std::size_t v = 0; v < 256; ++v) {
                m_table[v] = classify<true>(e, static_cast<Key>(v));
            }
        }
    }

    constexpr RecChoiceEntry entry(Key key) const
    {
        if constexpr (table_mode) {
            const auto index = static_cast<std::size_t>(static_cast<unsigned char>(key));
            return m_table[index];
        } else {
            (void)key;
            return {entry_nil_value, RecChoiceResult::generic};
        }
    }

    constexpr RecChoiceEntry choose(const Ctx& ctx) const
    {
        if constexpr (table_mode) {
            if (ctx.ended()) {
                return m_outside;
            }
            return entry(static_cast<Key>(ctx.current()));
        } else {
            (void)ctx;
            return {entry_nil_value, RecChoiceResult::generic};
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
        choice_plan_detail::TableProbe<Key> probe{key};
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

    RecChoiceEntry m_outside{};
    std::array<RecChoiceEntry, storage_size> m_table{};
};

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
        if constexpr (!rec_may_left_recurse<G, P>()) {
            return std::type_identity<P>{};
        } else {
            return std::type_identity<void>{};
        }
    }

    template<class P, class... Rest>
    static constexpr auto branch_tag(std::type_identity<seq<rule_ref<P>, Rest...>>)
    {
        if constexpr (!rec_may_left_recurse<G, P>()) {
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

template<class G, AltExpr Alt>
struct RecPrefixPlan
{
private:
    using Impl = RecPrefixImpl<G>;
    using CleanAlt = rec_clean_t<Alt>;
    static constexpr auto prefix_tag_type() noexcept
    {
        return Impl::first_tag(std::type_identity<CleanAlt>{});
    }
    static constexpr RecPrefixSpec spec_value = Impl::spec(std::type_identity<CleanAlt>{});

public:
    using PrefixTag = typename decltype(prefix_tag_type())::type;
    static constexpr bool enabled = spec_value.enabled;
    static constexpr std::size_t count = spec_value.count;
};

} // namespace peg::detail::rec
