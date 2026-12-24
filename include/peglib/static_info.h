// Static analysis for unbound recognition ASTs: expression concepts, rule body
// access, predicate/matcher classification, nullability and FIRST.
//
// Pure C++20: concepts, std::type_identity overloads on static member function
// templates (complete-class context finds all overloads regardless of order)
// and fold expressions. No enable_if/void_t, no trait inheritance chains, no
// capture.h dependency, and never instantiates bound_rule / result_type.
#pragma once

#include "peglib/expr.h"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace peg::detail::rec
{

template<class T>
using rec_clean_t = std::remove_cvref_t<T>;

// ---------------------------------------------------------------------------
// Expression concepts (unbound AST types; children are rule_ref, not bound_rule)
// ---------------------------------------------------------------------------

template<class T>
inline constexpr bool rec_is_rule_ref_v = false;
template<class Tag>
inline constexpr bool rec_is_rule_ref_v<rule_ref<Tag>> = true;
template<class T>
inline constexpr bool rec_is_not_v = false;
template<class A>
inline constexpr bool rec_is_not_v<not_<A>> = true;
template<class T>
inline constexpr bool rec_is_and_v = false;
template<class A>
inline constexpr bool rec_is_and_v<and_<A>> = true;
template<class T>
inline constexpr bool rec_is_commit_v = false;
template<class A>
inline constexpr bool rec_is_commit_v<commit<A>> = true;
template<class T>
inline constexpr bool rec_is_attempt_v = false;
template<class A>
inline constexpr bool rec_is_attempt_v<attempt<A>> = true;
template<class T>
inline constexpr bool rec_is_tok_v = false;
template<class E>
inline constexpr bool rec_is_tok_v<tok_t<E>> = true;
template<class T>
inline constexpr bool rec_is_tok_lit_v = false;
template<std::size_t N>
inline constexpr bool rec_is_tok_lit_v<tok_lit_t<N>> = true;
template<class T>
inline constexpr bool rec_is_matcher_v = false;
template<class F>
inline constexpr bool rec_is_matcher_v<matcher_t<F>> = true;
template<class T>
inline constexpr bool rec_is_lit_v = false;
template<std::size_t N>
inline constexpr bool rec_is_lit_v<lit_t<N>> = true;
template<class T>
inline constexpr bool rec_is_ch_v = false;
template<class V>
inline constexpr bool rec_is_ch_v<ch<V>> = true;
template<class T>
inline constexpr bool rec_is_rng_v = false;
template<class V>
inline constexpr bool rec_is_rng_v<rng_t<V>> = true;
template<class T>
inline constexpr bool rec_is_set_v = false;
template<std::size_t N>
inline constexpr bool rec_is_set_v<set_t<N>> = true;
template<class T>
inline constexpr bool rec_is_tok_is_v = false;
template<class T, class V>
inline constexpr bool rec_is_tok_is_v<tok_is<T, V>> = true;
template<class T>
inline constexpr bool rec_is_pred_v = false;
template<class F>
inline constexpr bool rec_is_pred_v<pred_t<F>> = true;

template<class T>
concept RuleRefExpr = rec_is_rule_ref_v<rec_clean_t<T>>;
template<class T>
concept SeqExpr = detail::is_seq_v<rec_clean_t<T>>;
template<class T>
concept AltExpr = detail::is_alt_v<rec_clean_t<T>>;
template<class T>
concept StarExpr = detail::is_star_v<rec_clean_t<T>>;
template<class T>
concept PlusExpr = detail::is_plus_v<rec_clean_t<T>>;
template<class T>
concept TimesExpr = detail::is_times_v<rec_clean_t<T>>;
template<class T>
concept OptExpr = detail::is_opt_v<rec_clean_t<T>>;
template<class T>
concept RepeatExpr = StarExpr<T> || PlusExpr<T> || TimesExpr<T>;
template<class T>
concept NotExpr = rec_is_not_v<rec_clean_t<T>>;
template<class T>
concept AndExpr = rec_is_and_v<rec_clean_t<T>>;
template<class T>
concept PredicateExpr = NotExpr<T> || AndExpr<T>;
template<class T>
concept LexemeExpr = detail::is_lexeme_v<rec_clean_t<T>>;
template<class T>
concept CommitExpr = rec_is_commit_v<rec_clean_t<T>>;
template<class T>
concept AttemptExpr = rec_is_attempt_v<rec_clean_t<T>>;
template<class T>
concept CutExpr = std::is_same_v<rec_clean_t<T>, cut_t>;

template<class T>
concept ContainerExpr = SeqExpr<T> || AltExpr<T> || RepeatExpr<T> || OptExpr<T> ||
                        PredicateExpr<T> || LexemeExpr<T> || CommitExpr<T> || AttemptExpr<T>;

template<class T>
concept ValueLeafExpr = rec_is_tok_v<rec_clean_t<T>> || rec_is_tok_lit_v<rec_clean_t<T>> ||
                        rec_is_matcher_v<rec_clean_t<T>>;
template<class T>
concept ScalarLeafExpr = is_single_leaf_v<rec_clean_t<T>>;
template<class T>
concept VoidLeafExpr =
    ScalarLeafExpr<T> || rec_is_lit_v<rec_clean_t<T>> || std::is_same_v<rec_clean_t<T>, eof_t> ||
    std::is_same_v<rec_clean_t<T>, eol_t> || std::is_same_v<rec_clean_t<T>, eps_t>;
template<class T>
concept LeafExpr = ValueLeafExpr<T> || VoidLeafExpr<T> || CutExpr<T>;

template<class T>
concept RecognizableExpr = RuleRefExpr<T> || ContainerExpr<T> || LeafExpr<T>;

template<class Ctx>
concept RecInputContext = requires(Ctx& ctx, std::size_t pos) {
    typename Ctx::value_type;
    { ctx.mark() } -> std::convertible_to<std::size_t>;
    ctx.reset(pos);
    ctx.next();
    { ctx.current() };
    ctx.at(pos);
    { ctx.ended() } -> std::convertible_to<bool>;
    { ctx.input_size() } -> std::convertible_to<std::size_t>;
};

template<class Ctx>
constexpr bool rec_diag_none()
{
    if constexpr (requires { Ctx::diagnostics_enabled; }) {
        return !static_cast<bool>(Ctx::diagnostics_enabled);
    } else {
        return true;
    }
}

template<class Ctx>
concept DiagNoneContext = rec_diag_none<Ctx>();

// ---------------------------------------------------------------------------
// Small compile-time helpers (Seen lists only ever contain rule Tag types)
// ---------------------------------------------------------------------------

template<class Tag, class... Ts>
constexpr typelist<Tag, Ts...> rec_prepend(std::type_identity<Tag>, typelist<Ts...>)
{
    return {};
}

template<class Tag, class... Seen>
constexpr bool rec_tag_in_list(typelist<Seen...>)
{
    return (std::is_same_v<Tag, Seen> || ...);
}

template<class G, class Tag>
constexpr bool rec_has_recover()
{
    if constexpr (requires { Tag::template has_recover<G>(); }) {
        return Tag::template has_recover<G>();
    } else {
        return false;
    }
}

// Unbound body of a rule cached once per (G, Tag); children are rule_ref.
template<class G, class Tag>
const auto& rec_rule_body()
{
    static const auto body = Tag::template body<G>();
    return body;
}

template<class G, class Tag>
using rec_rule_body_t = decltype(Tag::template body<G>());

// Predicate and matcher functor classification (no void_t).
template<class F>
constexpr bool rec_builtin_pred()
{
    return std::is_same_v<F, detail::digit_fn> || std::is_same_v<F, detail::xdigit_fn> ||
           std::is_same_v<F, detail::alpha_fn> || std::is_same_v<F, detail::alnum_fn> ||
           std::is_same_v<F, detail::upper_fn> || std::is_same_v<F, detail::lower_fn> ||
           std::is_same_v<F, detail::space_fn> || std::is_same_v<F, detail::blank_fn> ||
           std::is_same_v<F, detail::punct_fn>;
}

template<class F>
constexpr bool rec_pred_classified()
{
    if constexpr (requires { F::classified; }) {
        return static_cast<bool>(F::classified);
    } else {
        return false;
    }
}

// F::contains(const Elem&) is callable and returns bool-convertible (the second
// half of capture.h's predicate_class / matcher_class contract, as a concept).
template<class F, class Elem>
concept RecClassContains = requires(const rec_clean_t<Elem>& e) {
    { F::contains(e) } -> std::convertible_to<bool>;
};

template<class F>
constexpr bool rec_pred_first_known()
{
    return rec_builtin_pred<F>() || rec_pred_classified<F>();
}

template<class F, class Elem>
constexpr bool rec_pred_class_known_for()
{
    return rec_pred_classified<F>() && RecClassContains<F, Elem>;
}

template<class F, class Elem>
constexpr bool rec_pred_first_matches(const pred_t<F>& p, const Elem& e)
{
    // classified without a usable contains for Elem has an unknown class:
    // fall back to the exact predicate instead of treating it as no-match.
    if constexpr (rec_builtin_pred<F>() || !rec_pred_class_known_for<F, Elem>()) {
        return static_cast<bool>(p.f(e));
    } else {
        return static_cast<bool>(F::contains(e));
    }
}

template<class F>
constexpr bool rec_matcher_classified()
{
    if constexpr (requires {
                      F::classified;
                      F::zero_width;
                  }) {
        return static_cast<bool>(F::classified);
    } else {
        return false;
    }
}

template<class F>
constexpr bool rec_matcher_zero_width()
{
    if constexpr (requires { F::zero_width; }) {
        return static_cast<bool>(F::zero_width);
    } else {
        return true;
    }
}

template<class F>
constexpr bool rec_matcher_first_known()
{
    return rec_matcher_classified<F>() && !rec_matcher_zero_width<F>();
}

template<class F, class Elem>
constexpr bool rec_matcher_class_known_for()
{
    return rec_matcher_classified<F>() && RecClassContains<F, Elem>;
}

enum class RecKeyKind : unsigned char
{
    unknown,
    character,
    token_id,
    mixed
};

constexpr RecKeyKind rec_common_key(RecKeyKind a, RecKeyKind b)
{
    if (a == RecKeyKind::unknown) {
        return b;
    }
    if (b == RecKeyKind::unknown) {
        return a;
    }
    return a == b ? a : RecKeyKind::mixed;
}

enum class RecEffect : unsigned
{
    none = 0,
    cut = 1,
    matcher = 2,
    recovery = 4,
    left_recursion = 8,
    unknown = 16
};

constexpr RecEffect operator|(RecEffect a, RecEffect b) noexcept
{
    return static_cast<RecEffect>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}

constexpr RecEffect& operator|=(RecEffect& a, RecEffect b) noexcept
{
    a = a | b;
    return a;
}

// ---------------------------------------------------------------------------
// Nullability (matches capture_nullable conservatism, on unbound AST)
// ---------------------------------------------------------------------------

template<class G>
struct RecNullable
{
    template<class E, class... Seen>
    static constexpr bool run(std::type_identity<E>, typelist<Seen...>)
    {
        return true;
    }

    template<class... Seen>
    static constexpr bool run(std::type_identity<eof_t>, typelist<Seen...>)
    {
        return true;
    }
    template<class... Seen>
    static constexpr bool run(std::type_identity<eol_t>, typelist<Seen...>)
    {
        return true;
    }
    template<class... Seen>
    static constexpr bool run(std::type_identity<eps_t>, typelist<Seen...>)
    {
        return true;
    }
    template<class... Seen>
    static constexpr bool run(std::type_identity<cut_t>, typelist<Seen...>)
    {
        return true;
    }
    template<std::size_t N, class... Seen>
    static constexpr bool run(std::type_identity<lit_t<N>>, typelist<Seen...>)
    {
        return N == 1;
    }
    template<std::size_t N, class... Seen>
    static constexpr bool run(std::type_identity<tok_lit_t<N>>, typelist<Seen...>)
    {
        return N == 1;
    }
    template<class F, class... Seen>
    static constexpr bool run(std::type_identity<matcher_t<F>>, typelist<Seen...>)
    {
        return true;
    }

    template<class A, class... Seen>
        requires(ScalarLeafExpr<A>)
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
        return (run(std::type_identity<A>{}, seen) && ...);
    }
    template<class... A, class... Seen>
    static constexpr bool run(std::type_identity<alt<A...>>, typelist<Seen...> seen)
    {
        return (run(std::type_identity<A>{}, seen) || ...);
    }
    template<bool S, class A, class... Seen>
    static constexpr bool run(std::type_identity<star<S, A>>, typelist<Seen...>)
    {
        return true;
    }
    template<bool S, class A, class... Seen>
    static constexpr bool run(std::type_identity<opt<S, A>>, typelist<Seen...>)
    {
        return true;
    }
    template<bool S, class A, class... Seen>
    static constexpr bool run(std::type_identity<times<S, A>>, typelist<Seen...>)
    {
        return true;
    }
    template<class A, class... Seen>
    static constexpr bool run(std::type_identity<not_<A>>, typelist<Seen...>)
    {
        return true;
    }
    template<class A, class... Seen>
    static constexpr bool run(std::type_identity<and_<A>>, typelist<Seen...>)
    {
        return true;
    }

    template<class U, class... Seen>
        requires(PlusExpr<U> || LexemeExpr<U> || CommitExpr<U> || AttemptExpr<U>)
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
            using Body = rec_rule_body_t<G, Tag>;
            return run(std::type_identity<Body>{}, rec_prepend(std::type_identity<Tag>{}, seen));
        }
    }
};

template<class G, class E>
consteval bool rec_nullable()
{
    using Clean = rec_clean_t<E>;
    return RecNullable<G>::run(std::type_identity<Clean>{}, typelist<>{});
}

template<class G, class E>
inline constexpr bool rec_nullable_v = rec_nullable<G, E>();

// ---------------------------------------------------------------------------
// FIRST (matches capture_first: nullable here is FIRST nullability, known is
// whether the deciding element set is statically known)
// ---------------------------------------------------------------------------

struct RecFirstInfo
{
    bool known = false;
    bool nullable = false;
    RecKeyKind key_kind = RecKeyKind::unknown;
};

template<class G>
struct RecFirst
{
    template<class E, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<E>, typelist<Seen...>)
    {
        return {false, false, RecKeyKind::unknown};
    }

    template<class A, class... Seen>
        requires(rec_is_ch_v<A> || rec_is_rng_v<A> || rec_is_set_v<A> || std::is_same_v<A, eol_t>)
    static constexpr RecFirstInfo run(std::type_identity<A>, typelist<Seen...>)
    {
        return {true, false, RecKeyKind::character};
    }
    template<class T, class V, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<tok_is<T, V>>, typelist<Seen...>)
    {
        return {true, false, RecKeyKind::token_id};
    }
    template<class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<any_t>, typelist<Seen...>)
    {
        return {true, false, RecKeyKind::unknown};
    }
    template<class F, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<pred_t<F>>, typelist<Seen...>)
    {
        return {rec_pred_first_known<F>(), false, RecKeyKind::character};
    }
    template<class F, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<matcher_t<F>>, typelist<Seen...>)
    {
        constexpr bool known = rec_matcher_first_known<F>();
        return {known, !known, RecKeyKind::character};
    }
    template<std::size_t N, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<lit_t<N>>, typelist<Seen...>)
    {
        return {N > 1, false, RecKeyKind::character};
    }
    template<std::size_t N, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<tok_lit_t<N>>, typelist<Seen...>)
    {
        return {N > 1, false, RecKeyKind::character};
    }
    template<class E, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<tok_t<E>>, typelist<Seen...> seen)
    {
        return run(std::type_identity<E>{}, seen);
    }

    template<class... A, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<alt<A...>>, typelist<Seen...> seen)
    {
        RecFirstInfo out{true, false, RecKeyKind::unknown};
        auto add = [&](auto tag) {
            using B = typename decltype(tag)::type;
            const RecFirstInfo f = run(std::type_identity<B>{}, seen);
            out.known = out.known && f.known;
            out.nullable = out.nullable || f.nullable;
            out.key_kind = rec_common_key(out.key_kind, f.key_kind);
        };
        (add(std::type_identity<A>{}), ...);
        return out;
    }

    template<bool S, class... A, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<seq<S, A...>>, typelist<Seen...> seen)
    {
        return seq_run(seen, typelist<A...>{});
    }

    template<bool S, class A, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<plus<S, A>>, typelist<Seen...> seen)
    {
        return run(std::type_identity<A>{}, seen);
    }
    template<bool S, class A, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<star<S, A>>, typelist<Seen...> seen)
    {
        const RecFirstInfo inner = run(std::type_identity<A>{}, seen);
        return {inner.known, true, inner.key_kind};
    }
    template<bool S, class A, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<opt<S, A>>, typelist<Seen...> seen)
    {
        const RecFirstInfo inner = run(std::type_identity<A>{}, seen);
        return {inner.known, true, inner.key_kind};
    }

    template<class Tag, class... Seen>
    static constexpr RecFirstInfo run(std::type_identity<rule_ref<Tag>>, typelist<Seen...> seen)
    {
        if constexpr (rec_tag_in_list<Tag>(seen)) {
            return {false, false, RecKeyKind::unknown};
        } else {
            constexpr RecFirstInfo body_first = run(std::type_identity<rec_rule_body_t<G, Tag>>{},
                                                    rec_prepend(std::type_identity<Tag>{}, seen));
            return {body_first.known && !rec_has_recover<G, Tag>(),
                    body_first.nullable,
                    body_first.key_kind};
        }
    }

private:
    template<class... Seen>
    static constexpr RecFirstInfo seq_run(typelist<Seen...>, typelist<>)
    {
        return {true, true, RecKeyKind::unknown};
    }
    template<class... Seen, class Head, class... Rest>
    static constexpr RecFirstInfo seq_run(typelist<Seen...> seen, typelist<Head, Rest...>)
    {
        constexpr RecFirstInfo h = run(std::type_identity<Head>{}, seen);
        if constexpr (!h.nullable) {
            return {h.known, false, h.key_kind};
        } else {
            constexpr RecFirstInfo t = seq_run(seen, typelist<Rest...>{});
            return {h.known && t.known, t.nullable, rec_common_key(h.key_kind, t.key_kind)};
        }
    }
};

template<class G, class E>
consteval RecFirstInfo rec_first()
{
    using Clean = rec_clean_t<E>;
    return RecFirst<G>::run(std::type_identity<Clean>{}, typelist<>{});
}

template<class Ctx>
concept RecFirstProbe = requires(Ctx& ctx) {
    { ctx.ended() } -> std::convertible_to<bool>;
    ctx.current();
};

// Runtime FIRST probe on unbound AST values. Exact match for dispatchable
// expressions; also defined for nullable/unknown ones as capture_first does.
template<class G, RecFirstProbe Ctx, class E>
constexpr bool rec_first_matches(Ctx& ctx, const E& e)
{
    using Clean = rec_clean_t<E>;
    if constexpr (rec_is_rule_ref_v<Clean>) {
        using Tag = typename Clean::tag;
        return rec_first_matches<G>(ctx, rec_rule_body<G, Tag>());
    } else if constexpr (rec_is_tok_v<Clean>) {
        return rec_first_matches<G>(ctx, e.inner);
    } else if constexpr (AltExpr<Clean>) {
        return e.map_children([&](const auto&... branches) {
            bool any_hit = false;
            auto one = [&](const auto& b) {
                if (!any_hit && rec_first_matches<G>(ctx, b)) {
                    any_hit = true;
                }
            };
            (one(branches), ...);
            return any_hit;
        });
    } else if constexpr (SeqExpr<Clean>) {
        bool decided = false;
        bool matched = false;
        e.map_children([&](const auto&... kids) {
            auto step = [&](const auto& kid) {
                if (decided) {
                    return;
                }
                using K = rec_clean_t<decltype(kid)>;
                if (rec_first_matches<G>(ctx, kid)) {
                    matched = true;
                    decided = true;
                } else if constexpr (!rec_first<G, K>().nullable) {
                    decided = true;
                }
            };
            (step(kids), ...);
        });
        return matched;
    } else if constexpr (StarExpr<Clean> || PlusExpr<Clean> || OptExpr<Clean>) {
        return rec_first_matches<G>(ctx, e.kid);
    } else if constexpr (std::is_same_v<Clean, any_t>) {
        return !ctx.ended();
    } else if constexpr (std::is_same_v<Clean, eol_t>) {
        if constexpr (std::is_integral_v<typename Ctx::value_type>) {
            if (ctx.ended()) {
                return false;
            }
            const std::uint32_t c = detail::code_of(ctx.current());
            return c == 0x0D || c == 0x0A;
        } else {
            return false;
        }
    } else if constexpr (rec_is_lit_v<Clean> || rec_is_tok_lit_v<Clean>) {
        return !ctx.ended() && detail::elem_eq(ctx.current(), e.text[0]);
    } else if constexpr (rec_is_ch_v<Clean>) {
        return !ctx.ended() && detail::elem_eq(ctx.current(), e.v);
    } else if constexpr (rec_is_rng_v<Clean>) {
        return !ctx.ended() && detail::elem_le(e.lo, ctx.current()) &&
               detail::elem_le(ctx.current(), e.hi);
    } else if constexpr (rec_is_set_v<Clean>) {
        if (ctx.ended()) {
            return false;
        }
        for (char c : e.chars) {
            if (detail::elem_eq(ctx.current(), c)) {
                return true;
            }
        }
        return false;
    } else if constexpr (rec_is_tok_is_v<Clean>) {
        return !ctx.ended() && ctx.current().id == e.v;
    } else if constexpr (rec_is_pred_v<Clean>) {
        return !ctx.ended() && rec_pred_first_matches(e, ctx.current());
    } else if constexpr (rec_is_matcher_v<Clean>) {
        using F = std::remove_cv_t<decltype(e.f)>;
        using Elem = rec_clean_t<decltype(ctx.current())>;
        if constexpr (!rec_matcher_classified<F>()) {
            return false;
        } else if constexpr (!rec_matcher_class_known_for<F, Elem>()) {
            // Class unknown for this element type: non-EOF probes conservatively
            // return true so !matches never excludes the branch; zero_width=false
            // still excludes EOF.
            return !ctx.ended();
        } else {
            return !ctx.ended() && static_cast<bool>(F::contains(ctx.current()));
        }
    } else {
        return false;
    }
}

} // namespace peg::detail::rec
