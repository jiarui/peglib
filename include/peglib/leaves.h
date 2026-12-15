// Leaves, parse side: the named predicates, character /
// set / range / predicate matchers, literals, the value leaf tok(...), the
// span leaves tok_lit(...) and matcher(...), and eps.
//
// Leaves are constexpr objects of literal types. They carry their data by
// value (a character, an integer id, a fixed-length string). Predicates and
// matchers are stored by type, so they must be captureless; state that
// changes per parse lives in ctx.user().
//
// Result types (DESIGN.md 3.3), and hence node production (I3):
//   predicates, characters, literals           -> void   (no node)
//   tok(...)                                   -> CharT  (one node, 1 element)
//   tok_lit("..."), matcher(fn)                -> Span   (one node, the span)
// A value leaf yields its value in the fold through its static fold() (the
// expression protocol, at the end of this file).
//
// Named leaves are ASCII and locale independent (no std::isalpha, which is
// undefined for negative char values).
#pragma once
#include "peglib/context.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace peg
{

// A compile-time string of known length: lets lit("if") and set("abc") be
// constexpr objects that carry their data, with no allocation.
template<std::size_t N>
struct fixed_string
{
    char v[N]{};

    constexpr fixed_string() = default;
    constexpr fixed_string(const char (&s_)[N])
    {
        for (std::size_t i_ = 0; i_ < N; ++i_) {
            v[i_] = s_[i_];
        }
    }
    constexpr operator std::string_view() const { return {v, N - 1}; }

    [[nodiscard]] constexpr std::size_t size() const noexcept { return N - 1; }
    constexpr char operator[](std::size_t i_) const { return v[i_]; }
    [[nodiscard]] constexpr const char* begin() const noexcept { return v; }
    [[nodiscard]] constexpr const char* end() const noexcept { return v + (N - 1); }
};

namespace detail
{

// Code unit of an integral element, zero-extended, for ASCII classification.
template<class E>
constexpr std::uint32_t code_of(const E& e) noexcept
{
    static_assert(std::is_integral_v<E>,
                  "peglib: this leaf matches characters; the Context's element type is not one");
    return static_cast<std::uint32_t>(e);
}

inline constexpr std::uint32_t code_of(char e_) noexcept
{
    return static_cast<std::uint8_t>(e_);
}
inline constexpr std::uint32_t code_of(signed char e_) noexcept
{
    return static_cast<std::uint8_t>(e_);
}
inline constexpr std::uint32_t code_of(unsigned char e_) noexcept
{
    return e_;
}

// Compare an element with a leaf's carried value without signed/unsigned
// surprises (a char bound against a char32_t element, a negative char): in
// the unsigned counterpart of their common type, not by the usual arithmetic
// conversions.
template<class A, class B>
constexpr bool elem_eq(const A& a, const B& b) noexcept
{
    if constexpr (std::is_integral_v<A> && std::is_integral_v<B>) {
        using U = std::make_unsigned_t<std::common_type_t<A, B>>;
        // bugprone-signed-char-misuse reads the operands' own types (a signed
        // against an unsigned char), not the cast that is the point here.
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

// What a failed leaf expected: recorded unworded (detail::Expectation) and
// worded once, with the report. What a leaf names is its own data or a
// string literal, which live as long as the grammar. A token matched by
// value has no such data (its display text comes from to_display): its item
// is worded here and the Context keeps it.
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

// A set is listed comma-joined: 'a', 'b', 'c'.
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

// A named leaf: <digit>, <terminal>, <end of input>, ...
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

// A leaf expression: matches one element with a captureless predicate stored
// by type. `F` is a stateless functor (the named leaves) or a lambda.
template<class F>
struct pred_t
{
    using is_peg = void;
    F f{};

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        if (!ctx.ended() && f(ctx.current())) {
            ctx.next();
            return {true, nullptr};
        }
        if constexpr (requires { F::name; }) {
            detail::record_name(ctx, F::name);
        } else {
            detail::record_name(ctx, "terminal");
        }
        return {false, nullptr};
    }
};

// pred(fn): a captureless predicate over the element.
template<class F>
constexpr auto pred(F f)
{
    static_assert(std::is_empty_v<F> || std::is_pointer_v<F>,
                  "peglib: pred(fn): the predicate must be captureless (it is stored by type)");
    return pred_t<F>{f};
}

// ---------------------------------------------------------------------------
// Named predicates (ASCII). Each is a distinct type so diagnostics can name it.
// ---------------------------------------------------------------------------

namespace detail
{

// Each named predicate is its own functor type; `name` is what a failure
// reports (<digit>, <letter>, ...).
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

// Any single element. `!any` is the "end of input" test; see also `eof`.
struct any_t
{
    using is_peg = void;

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        if (!ctx.ended()) {
            ctx.next();
            return {true, nullptr};
        }
        detail::record_name(ctx, "any element");
        return {false, nullptr};
    }
};
inline constexpr any_t any{};

// Succeeds exactly at the end of the input; consumes nothing.
struct eof_t
{
    using is_peg = void;

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        if (ctx.ended()) {
            return {true, nullptr};
        }
        detail::record_name(ctx, "end of input");
        return {false, nullptr};
    }
};
inline constexpr eof_t eof{};

// One line break: "\r\n", "\n" or a lone "\r".
struct eol_t
{
    using is_peg = void;

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        const std::uint32_t c = ctx.ended() ? 0 : detail::code_of(ctx.current());
        if (c == 0x0D || c == 0x0A) {
            ctx.next();
            if (c == 0x0D && !ctx.ended() && detail::code_of(ctx.current()) == 0x0A) {
                ctx.next();
            }
            return {true, nullptr};
        }
        detail::record_char(ctx, '\n');
        return {false, nullptr};
    }
};
inline constexpr eol_t eol{};

// ---------------------------------------------------------------------------
// Character, range, set
// ---------------------------------------------------------------------------

// One element equal to `v`. Produced by the operators for character operands
// ('a' >> expr); write ch{'x'} for an explicit one.
template<class V>
struct ch
{
    using is_peg = void;
    V v{};

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        if (!ctx.ended() && detail::elem_eq(ctx.current(), v)) {
            ctx.next();
            return {true, nullptr};
        }
        detail::record_char(ctx, v);
        return {false, nullptr};
    }
};

// One element in [lo, hi].
template<class V>
struct rng_t
{
    using is_peg = void;
    V lo{};
    V hi{};

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        if (!ctx.ended() && detail::elem_le(lo, ctx.current()) &&
            detail::elem_le(ctx.current(), hi)) {
            ctx.next();
            return {true, nullptr};
        }
        detail::record_range(ctx, lo, hi);
        return {false, nullptr};
    }
};

template<class A, class B>
constexpr auto rng(A lo, B hi)
{
    using V = std::common_type_t<A, B>;
    static_assert(std::is_integral_v<V>, "peglib: rng(lo, hi): character bounds expected");
    return rng_t<V>{lo, hi};
}

// One element out of a fixed set of characters.
template<std::size_t N>
struct set_t
{
    using is_peg = void;
    fixed_string<N> chars{};

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        if (!ctx.ended()) {
            const auto c = ctx.current();
            for (char s : chars) {
                if (detail::elem_eq(c, s)) {
                    ctx.next();
                    return {true, nullptr};
                }
            }
        }
        detail::record_set(ctx, chars);
        return {false, nullptr};
    }
};

template<std::size_t N>
constexpr auto set(const char (&s)[N])
{
    return set_t<N>{s};
}

// A literal: a contiguous run of elements. Consumes nothing on a partial match.
template<std::size_t N>
struct lit_t
{
    using is_peg = void;
    fixed_string<N> text{};

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        const std::size_t start = ctx.mark();
        for (char c : text) {
            if (ctx.ended() || !detail::elem_eq(ctx.current(), c)) {
                ctx.reset(start);
                detail::record_literal(ctx, text);
                return {false, nullptr};
            }
            ctx.next();
        }
        return {true, nullptr};
    }
};

template<std::size_t N>
constexpr auto lit(const char (&s)[N])
{
    return lit_t<N>{s};
}

// ---------------------------------------------------------------------------
// Expression protocol
// ---------------------------------------------------------------------------
// Every expression type E provides
//   using is_peg = void;
//   template<class Ctx> using result_type = ...;
//   template<class Ctx> static constexpr bool produces_node = ...;
//   template<class Ctx> detail::ParseResult parse(Ctx&) const;
// and the library's containers additionally `map_children(f)` (f over their
// children as a pack) and `rebuild(kids...)` (themselves over new children;
// lexeme, which the binding opens up, has only the first).
//
// The value side (fold.h) is structural for the library's containers. A leaf
// whose result type is non-void says what its node yields:
//   template<class Ctx> static auto fold(Ctx&, const TreeNode*);
template<class E>
concept PegExpr = requires { typename std::remove_cvref_t<E>::is_peg; };

namespace detail
{

// A character operand: one of the character types. Only those, so that
// `'x' >> 'y'` (no peg operand: the built-in shift on two ints) is a compile
// error instead of silently becoming a leaf that matches the value of
// `'x' >> 'y'`. Token grammars use tok_is / pred leaves instead.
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

// The expression behind an operand: itself, or ch<V> for a character.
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

// ---------------------------------------------------------------------------
// Tokens
// ---------------------------------------------------------------------------

// Matches one token whose `.id` equals `v`. T is the token type, V the id
// type. Projects wrap it to keep call sites short:
//   constexpr auto tok_id(int id) { return peg::tok_is<Token, int>{id}; }
// The second value names the token where a failure is reported
// (`tok_is<Token, int>{TK_NUM, "a number"}`); without one it is <token>.
template<class T, class V>
struct tok_is
{
    using is_peg = void;
    V v{};
    std::string_view name{"token"};

    constexpr bool operator()(const T& t) const { return t.id == v; }

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        static_assert(std::is_same_v<std::remove_cv_t<T>, typename Ctx::value_type>,
                      "peglib: tok_is<T, V>: T is not the Context's element type");
        if (!ctx.ended() && (*this)(ctx.current())) {
            ctx.next();
            return {true, nullptr};
        }
        detail::record_name(ctx, name);
        return {false, nullptr};
    }
};

// The single-element matchers tok(...) accepts.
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

// tok(leaf): matches what the single-element `leaf` matches and yields the
// element (CharT); the fold recovers it with ctx.at(span.start).
template<class E>
struct tok_t
{
    using is_peg = void;
    E inner{};
    static_assert(is_single_leaf_v<E>, "peglib: tok(e): e must match exactly one element");

    template<class Ctx>
    using result_type = typename Ctx::value_type;
    template<class Ctx>
    static constexpr bool produces_node = true;

    template<class Ctx>
    static auto fold(Ctx& ctx, const auto& node)
    {
        return ctx.fold_at(detail::node_deref(node).start);
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        const std::size_t start = ctx.mark();
        if (inner.parse(ctx).success) {
            auto* node = ctx.make_node();
            node->start = start;
            node->end = ctx.mark();
            return {true, node};
        }
        return {false, nullptr};
    }
};

// tok(leaf) or tok('a'): the leaf itself, or the character as ch.
template<class T>
constexpr auto tok(T x)
{
    return ::peg::tok_t<decltype(detail::as_expr(x))>{detail::as_expr(x)};
}
// tok_lit("..."): matches the literal and yields its span.
template<std::size_t N>
struct tok_lit_t
{
    using is_peg = void;
    fixed_string<N> text{};

    template<class Ctx>
    using result_type = Span;
    template<class Ctx>
    static constexpr bool produces_node = true;

    template<class Ctx>
    static Span fold(Ctx& /*ctx*/, const auto& node)
    {
        return Span{detail::node_deref(node).start, detail::node_deref(node).end};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        const std::size_t start = ctx.mark();
        if (lit_t<N>{text}.parse(ctx).success) {
            auto* node = ctx.make_node();
            node->start = start;
            node->end = ctx.mark();
            return {true, node};
        }
        return {false, nullptr};
    }
};

template<std::size_t N>
constexpr auto tok_lit(const char (&s)[N])
{
    return tok_lit_t<N>{s};
}

// Match-time primitive (a weakened lpeg.Cmt). `fn` reads the context
// READ-ONLY (it must not call next()/reset()) and returns the span it
// consumed, or nullopt to reject. The expression then advances the position
// to span.end and yields the span. Use it for matches that depend on runtime
// information (Lua long brackets, balanced delimiters, indentation).
template<class F>
struct matcher_t
{
    using is_peg = void;
    F f{};

    static_assert(std::is_empty_v<F> || std::is_pointer_v<F>,
                  "peglib: matcher(fn): fn must be captureless (it is stored by type)");

    template<class Ctx>
    using result_type = Span;
    template<class Ctx>
    static constexpr bool produces_node = true;

    template<class Ctx>
    static Span fold(Ctx& /*ctx*/, const auto& node)
    {
        return Span{detail::node_deref(node).start, detail::node_deref(node).end};
    }

    template<class Ctx>
    detail::ParseResult parse(Ctx& ctx) const
    {
        const std::size_t start = ctx.mark();
        if (std::optional<Span> consumed = f(ctx, Span{start, start})) {
            ctx.reset(consumed->end);
            auto* node = ctx.make_node();
            node->start = start;
            node->end = consumed->end;
            return {true, node};
        }
        return {false, nullptr};
    }
};

template<class F>
constexpr auto matcher(F f)
{
    return matcher_t<F>{f};
}

// Always succeeds, consumes nothing.
struct eps_t
{
    using is_peg = void;

    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    detail::ParseResult parse(Ctx& /*ctx*/) const
    {
        return {true, nullptr};
    }
};
inline constexpr eps_t eps{};

} // namespace peg
