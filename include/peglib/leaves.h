// Leaves: named predicates, character / set / range / predicate matchers,
// literals, token leaves and match-time matchers. Leaves are constexpr objects
// of literal types carrying their data by value; they have no parse executor.
#pragma once

#include "peglib/diagnostic.h"
#include "peglib/input_core.h"

#include <concepts>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace peg
{

template<std::size_t N>
struct fixed_string
{
    char v[N]{};

    constexpr fixed_string() = default;
    constexpr fixed_string(const char (&s)[N])
    {
        for (std::size_t i = 0; i < N; ++i) {
            v[i] = s[i];
        }
    }
    constexpr operator std::string_view() const { return {v, N - 1}; }

    [[nodiscard]] constexpr std::size_t size() const noexcept { return N - 1; }
    constexpr char operator[](std::size_t i) const { return v[i]; }
    [[nodiscard]] constexpr const char* begin() const noexcept { return v; }
    [[nodiscard]] constexpr const char* end() const noexcept { return v + (N - 1); }
};

namespace detail
{

template<class E>
constexpr std::uint32_t code_of(const E& e) noexcept
{
    static_assert(std::is_integral_v<E>,
                  "peglib: this leaf matches characters; the Context's element type is not one");
    return static_cast<std::uint32_t>(e);
}

inline constexpr std::uint32_t code_of(char c) noexcept
{
    return static_cast<std::uint8_t>(c);
}
inline constexpr std::uint32_t code_of(signed char c) noexcept
{
    return static_cast<std::uint8_t>(c);
}
inline constexpr std::uint32_t code_of(unsigned char c) noexcept
{
    return c;
}

template<class A, class B>
constexpr bool elem_eq(const A& a, const B& b) noexcept
{
    if constexpr (std::is_integral_v<A> && std::is_integral_v<B>) {
        using U = std::make_unsigned_t<std::common_type_t<A, B>>;
        return static_cast<U>(a) == static_cast<U>(b); // NOLINT(bugprone-signed-char-misuse)
    } else {
        return a == b;
    }
}

template<class A, class B>
constexpr bool elem_le(const A& a, const B& b) noexcept
{
    if constexpr (std::is_integral_v<A> && std::is_integral_v<B>) {
        using U = std::make_unsigned_t<std::common_type_t<A, B>>;
        return static_cast<U>(a) <= static_cast<U>(b);
    } else {
        return a <= b;
    }
}

template<class Ctx, class Make>
void record_lazy(Ctx& ctx, Make make)
{
    ctx.record_failure_lazy(ctx.mark(), [&] { return make(); });
}

template<class Ctx, class V>
void record_char(Ctx& ctx, const V& v)
{
    if constexpr (std::is_integral_v<V>) {
        constexpr bool wide = sizeof(V) != 1;
        record_lazy(ctx, [&] {
            return detail::Expectation{ExpectedKind::Literal,
                                       wide ? detail::Form::char_wide : detail::Form::char1,
                                       static_cast<std::uint32_t>(v),
                                       0,
                                       nullptr};
        });
    } else {
        record_lazy(ctx, [&] {
            return ExpectedItem{.kind = ExpectedKind::Literal, .text = escape_char_for_expected(v)};
        });
    }
}

template<class Ctx, class V>
void record_range(Ctx& ctx, const V& lo, const V& hi)
{
    constexpr bool wide = sizeof(V) != 1;
    record_lazy(ctx, [&] {
        return detail::Expectation{ExpectedKind::Range,
                                   wide ? detail::Form::range_wide : detail::Form::range1,
                                   static_cast<std::uint32_t>(lo),
                                   static_cast<std::uint32_t>(hi),
                                   nullptr};
    });
}

template<class Ctx>
void record_set(Ctx& ctx, std::string_view chars)
{
    record_lazy(ctx, [&] {
        return detail::Expectation{ExpectedKind::Range,
                                   detail::Form::set,
                                   static_cast<std::uint32_t>(chars.size()),
                                   0,
                                   chars.data()};
    });
}

template<class Ctx>
void record_literal(Ctx& ctx, std::string_view text)
{
    record_lazy(ctx, [&] {
        return detail::Expectation{ExpectedKind::Literal,
                                   detail::Form::literal,
                                   static_cast<std::uint32_t>(text.size()),
                                   0,
                                   text.data()};
    });
}

template<class Ctx>
void record_name(Ctx& ctx, std::string_view name)
{
    record_lazy(ctx, [&] {
        return detail::Expectation{ExpectedKind::Literal,
                                   detail::Form::name,
                                   static_cast<std::uint32_t>(name.size()),
                                   0,
                                   name.data()};
    });
}

} // namespace detail

template<class F>
struct pred_t
{
    using is_peg = void;
    F f{};
};

template<class F>
constexpr auto pred(F f)
{
    static_assert(std::is_empty_v<F> || std::is_pointer_v<F>,
                  "peglib: pred(fn): the predicate must be captureless (it is stored by type)");
    return pred_t<F>{f};
}

namespace detail
{

struct digit_fn
{
    static constexpr char name[] = "digit";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return c >= 0x30 && c <= 0x39;
    }
};

struct xdigit_fn
{
    static constexpr char name[] = "hex digit";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return (c >= 0x30 && c <= 0x39) || (c >= 0x41 && c <= 0x46) || (c >= 0x61 && c <= 0x66);
    }
};

struct alpha_fn
{
    static constexpr char name[] = "letter";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return (c >= 0x41 && c <= 0x5A) || (c >= 0x61 && c <= 0x7A);
    }
};

struct alnum_fn
{
    static constexpr char name[] = "alphanumeric";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return (c >= 0x30 && c <= 0x39) || (c >= 0x41 && c <= 0x5A) || (c >= 0x61 && c <= 0x7A);
    }
};

struct upper_fn
{
    static constexpr char name[] = "uppercase letter";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return c >= 0x41 && c <= 0x5A;
    }
};

struct lower_fn
{
    static constexpr char name[] = "lowercase letter";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return c >= 0x61 && c <= 0x7A;
    }
};

struct space_fn
{
    static constexpr char name[] = "whitespace";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return (c >= 0x09 && c <= 0x0D) || c == 0x20;
    }
};

struct blank_fn
{
    static constexpr char name[] = "blank";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return c == 0x09 || c == 0x20;
    }
};

struct punct_fn
{
    static constexpr char name[] = "punctuation";
    template<class E>
    constexpr bool operator()(const E& e) const noexcept
    {
        const std::uint32_t c = code_of(e);
        return (c >= 0x21 && c <= 0x2F) || (c >= 0x3A && c <= 0x40) || (c >= 0x5B && c <= 0x60) ||
               (c >= 0x7B && c <= 0x7E);
    }
};

} // namespace detail

inline constexpr pred_t<detail::digit_fn> digit{};
inline constexpr pred_t<detail::xdigit_fn> xdigit{};
inline constexpr pred_t<detail::alpha_fn> alpha{};
inline constexpr pred_t<detail::alnum_fn> alnum{};
inline constexpr pred_t<detail::upper_fn> upper{};
inline constexpr pred_t<detail::lower_fn> lower{};
inline constexpr pred_t<detail::space_fn> space{};
inline constexpr pred_t<detail::blank_fn> blank{};
inline constexpr pred_t<detail::punct_fn> punct{};

struct any_t
{
    using is_peg = void;
};
inline constexpr any_t any{};

struct eof_t
{
    using is_peg = void;
};
inline constexpr eof_t eof{};

struct eol_t
{
    using is_peg = void;
};
inline constexpr eol_t eol{};

template<class V>
struct ch
{
    using is_peg = void;
    V v{};
};

template<class V>
struct rng_t
{
    using is_peg = void;
    V lo{};
    V hi{};
};

template<class A, class B>
constexpr auto rng(A lo, B hi)
{
    using V = std::common_type_t<A, B>;
    static_assert(std::is_integral_v<V>, "peglib: rng(lo, hi): character bounds expected");
    return rng_t<V>{lo, hi};
}

template<std::size_t N>
struct set_t
{
    using is_peg = void;
    fixed_string<N> chars{};
};

template<std::size_t N>
constexpr auto set(const char (&s)[N])
{
    return set_t<N>{s};
}

template<std::size_t N>
struct lit_t
{
    using is_peg = void;
    fixed_string<N> text{};
};

template<std::size_t N>
constexpr auto lit(const char (&s)[N])
{
    return lit_t<N>{s};
}

template<class E>
concept PegExpr = requires { typename std::remove_cvref_t<E>::is_peg; };

namespace detail
{

template<class T>
concept element_operand = requires {
    typename std::remove_cvref_t<T>;
    requires(std::is_integral_v<std::remove_cvref_t<T>> &&
             (std::same_as<std::remove_cvref_t<T>, char> ||
              std::same_as<std::remove_cvref_t<T>, signed char> ||
              std::same_as<std::remove_cvref_t<T>, unsigned char> ||
              std::same_as<std::remove_cvref_t<T>, wchar_t> ||
              std::same_as<std::remove_cvref_t<T>, char8_t> ||
              std::same_as<std::remove_cvref_t<T>, char16_t> ||
              std::same_as<std::remove_cvref_t<T>, char32_t>));
};

template<PegExpr E>
[[nodiscard]] constexpr E as_expr(E e)
{
    return e;
}
template<element_operand V>
[[nodiscard]] constexpr ch<std::remove_cvref_t<V>> as_expr(V v)
{
    return ch<std::remove_cvref_t<V>>{v};
}

} // namespace detail

template<class T, class V>
struct tok_is
{
    using is_peg = void;
    V v{};
    std::string_view name{"token"};

    constexpr bool operator()(const T& t) const { return t.id == v; }
};

template<class E>
inline constexpr bool is_single_leaf_v = false;
template<class V>
inline constexpr bool is_single_leaf_v<ch<V>> = true;
template<class V>
inline constexpr bool is_single_leaf_v<rng_t<V>> = true;
template<std::size_t N>
inline constexpr bool is_single_leaf_v<set_t<N>> = true;
template<class F>
inline constexpr bool is_single_leaf_v<pred_t<F>> = true;
template<class T, class V>
inline constexpr bool is_single_leaf_v<tok_is<T, V>> = true;
template<>
inline constexpr bool is_single_leaf_v<any_t> = true;

template<class E>
struct tok_t
{
    using is_peg = void;
    E inner{};
    static_assert(is_single_leaf_v<E>, "peglib: tok(e): e must match exactly one element");
};

template<class T>
constexpr auto tok(T x)
{
    return ::peg::tok_t<decltype(detail::as_expr(x))>{detail::as_expr(x)};
}

template<std::size_t N>
struct tok_lit_t
{
    using is_peg = void;
    fixed_string<N> text{};
};

template<std::size_t N>
constexpr auto tok_lit(const char (&s)[N])
{
    return tok_lit_t<N>{s};
}

template<class F>
struct matcher_t
{
    using is_peg = void;
    F f{};

    static_assert(std::is_empty_v<F> || std::is_pointer_v<F>,
                  "peglib: matcher(fn): fn must be captureless (it is stored by type)");
};

template<class F>
constexpr auto matcher(F f)
{
    return matcher_t<F>{f};
}

struct eps_t
{
    using is_peg = void;
};
inline constexpr eps_t eps{};

} // namespace peg
