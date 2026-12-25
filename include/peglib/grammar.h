// The writing surface: PEG_GRAMMAR, RULE, PEG_START, PEG_LABEL and the six
// static entry points on peg::grammar<Derived>. Pure grammar declarations;
// entry point definitions and ParseResult live in peglib/parse.h, which both
// <peglib.h> and <peglib/parse.h> include after this header.
//
//   struct PEG_GRAMMAR(Calc)
//   {
//       RULE(number) { return +digit; };
//       RULE(expr)   { return number >> +('+' >> number); };
//       PEG_START(expr);
//   };
//
//   peg::Context ctx{input};
//   auto parsed = Calc::parse(ctx);          // peg::ParseResult (sealed table)
//   bool ok     = Calc::recognize(ctx);      // recognition only, Drop body
#pragma once

#include "peglib/expr.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{

template<class G, class Tag, class Ctx>
class ParseResult;

namespace detail
{

template<class...>
inline constexpr bool always_false = false;

template<class M>
struct is_rule_handle : std::false_type
{};
template<class Tag>
struct is_rule_handle<rule_ref<Tag>> : std::true_type
{};
template<class M>
inline constexpr bool is_rule_handle_v = is_rule_handle<std::remove_cvref_t<M>>::value;

template<class G, class Tag>
consteval bool tag_in_grammar()
{
    if constexpr (requires { Tag::template in_grammar<G>(); }) {
        return Tag::template in_grammar<G>();
    } else {
        return false;
    }
}

template<class G, class Tag>
inline constexpr bool tag_in_grammar_v = tag_in_grammar<G, Tag>();

template<class G>
consteval bool has_peg_start()
{
    return requires { typename decltype(G::_peg_start)::tag; };
}

template<class G, class Tag, class Ctx>
ParseResult<G, Tag, Ctx> parse_table_entry(Ctx& ctx);

template<class G, class Tag, class Ctx, class Actions>
auto parse_shortcut_entry(Ctx& ctx, Actions& actions);

template<class G, class Tag, class Ctx>
bool recognize_table_entry(Ctx& ctx);

// to_dot() support: breadth-first over rules reachable from the drawn root.
class DotGraph
{
public:
    struct Pending
    {
        std::string_view name;
        void (*walk)(DotGraph&);
    };

    explicit DotGraph(std::string_view start_) : m_start{start_} {}

    void rule(std::string_view name_, void (*walk_)(DotGraph&))
    {
        if (std::find(m_drawn.begin(), m_drawn.end(), name_) == m_drawn.end()) {
            m_drawn.push_back(name_);
            m_pending.push_back({name_, walk_});
        }
    }

    void reference(std::string_view to_, void (*walk_)(DotGraph&))
    {
        for (std::size_t i_ = m_first_edge; i_ < m_edges.size(); ++i_) {
            if (m_edges[i_].second == to_) {
                return;
            }
        }
        m_edges.emplace_back(m_current, to_);
        rule(to_, walk_);
    }

    void walk()
    {
        for (std::size_t i_ = 0; i_ < m_pending.size(); ++i_) { // NOLINT(modernize-loop-convert)
            m_current = m_pending[i_].name;
            m_first_edge = m_edges.size();
            m_pending[i_].walk(*this);
        }
    }

    [[nodiscard]] std::string finish() const
    {
        std::string out_;
        out_ += "digraph peglib_grammar {\n";
        out_ += "  node [shape=box];\n";
        out_ += "  rankdir=LR;\n";
        for (const std::string_view name_ : m_drawn) {
            out_ += "  \"";
            out_ += name_;
            if (name_ == m_start) {
                out_ += "\" [peripheries=2];\n";
            } else {
                out_ += "\";\n";
            }
        }
        for (const auto& [from_, to_] : m_edges) {
            out_ += "  \"";
            out_ += from_;
            out_ += "\" -> \"";
            out_ += to_;
            out_ += "\";\n";
        }
        out_ += "}\n";
        return out_;
    }

private:
    std::string_view m_start;
    std::vector<Pending> m_pending;
    std::vector<std::string_view> m_drawn;
    std::vector<std::pair<std::string_view, std::string_view>> m_edges;
    std::string_view m_current;
    std::size_t m_first_edge = 0;
};

template<class E, class OnRule>
void walk_refs(const E& e, OnRule&& on_rule)
{
    if constexpr (is_container_v<E>) {
        e.map_children([&](const auto&... k) { (walk_refs(k, on_rule), ...); });
    } else if constexpr (requires { typename E::tag; }) {
        on_rule(e);
    }
}

template<class G, class Tag>
void dot_edges(DotGraph& g)
{
    walk_refs(Tag::template body<G>(), [&g](const auto& ref) {
        using Ref = std::remove_cvref_t<decltype(ref)>;
        g.reference(Ref::tag::name, &dot_edges<G, typename Ref::tag>);
    });
}

} // namespace detail

template<class T = void>
struct decl
{
    using type = T;
};

// Internal macro plumbing. Verified on MSVC (new and traditional preprocessor),
// GCC and Clang: uses only #, ##, __VA_ARGS__ and indirection for expansion.
#define PEG_EXPAND(x) x
#define PEG_STR_(...) #__VA_ARGS__
#define PEG_STR(...) PEG_STR_(__VA_ARGS__)
#define PEG_CAT_(a, b) a##b
#define PEG_CAT(a, b) PEG_CAT_(a, b)
#define PEG_HEAD_I(x, ...) x
#define PEG_HEAD(...) PEG_EXPAND(PEG_HEAD_I(__VA_ARGS__))
#define PEG_TAIL_I(x, ...) __VA_ARGS__
#define PEG_TAIL(...) PEG_EXPAND(PEG_TAIL_I(__VA_ARGS__))

// Single-parameter, non-variadic base clause: `struct PEG_GRAMMAR(Name) { ... };`.
// clang-format off
#define PEG_GRAMMAR(Name) Name : ::peg::grammar<Name>
// clang-format on

#define PEG_IS_RULE(name)                                                                          \
    std::is_same_v<std::remove_cv_t<decltype(name)>, ::peg::rule_ref<PEG_CAT(name, _tag)>>

#define PEG_START(name)                                                                            \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_START(name): no RULE(name) before this line");   \
    [[maybe_unused]] static constexpr ::std::type_identity_t<decltype(name)> _peg_start {}

#define PEG_LABEL(name, text)                                                                      \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_LABEL(name, ...): no RULE(name) before this line");                 \
    [[maybe_unused]] static constexpr ::peg::fixed_string PEG_CAT(name, _label)                    \
    {                                                                                              \
        text                                                                                       \
    }

#define RULE(...)                                                                                  \
    struct PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)                                                    \
    {                                                                                              \
        using declared = typename ::peg::decl<PEG_TAIL(__VA_ARGS__)>::type;                        \
        [[maybe_unused]] static constexpr ::std::string_view name =                                \
            PEG_STR(PEG_HEAD(__VA_ARGS__));                                                        \
        template<class G>                                                                          \
        static consteval bool in_grammar()                                                         \
        {                                                                                          \
            if constexpr (requires { typename G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag); }) {        \
                return std::is_same_v<PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag),                        \
                                      typename G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)>;           \
            } else {                                                                               \
                return false;                                                                      \
            }                                                                                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr auto body()                                                               \
        {                                                                                          \
            if constexpr (in_grammar<G>()) {                                                       \
                return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)();                                 \
            } else {                                                                               \
                static_assert(in_grammar<G>(),                                                     \
                              "peglib: rule handle is not a RULE of this grammar");                \
                return ::peg::eps;                                                                 \
            }                                                                                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_label()                                                          \
        {                                                                                          \
            if constexpr (requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label); }) {               \
                using M = decltype(G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label));                     \
                return !::peg::detail::is_rule_handle_v<M>;                                        \
            } else {                                                                               \
                return false;                                                                      \
            }                                                                                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr const auto& label()                                                       \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label);                                      \
        }                                                                                          \
    };                                                                                             \
    [[maybe_unused]] static constexpr ::peg::rule_ref<PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)>        \
        PEG_HEAD(__VA_ARGS__){};                                                                   \
    static constexpr auto PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)()

// CRTP grammar base. Carries bare leaf names, DOT introspection and the six
// static entry points (bodies in this header forward to detail entry points
// whose definitions live in peglib/parse.h).
template<class Derived>
struct grammar
{
    using grammar_type = Derived;

    static constexpr ::peg::any_t any = ::peg::any;
    static constexpr ::peg::eof_t eof = ::peg::eof;
    static constexpr ::peg::eol_t eol = ::peg::eol;
    static constexpr ::peg::cut_t cut = ::peg::cut;
    static constexpr ::peg::eps_t eps = ::peg::eps;
    static constexpr ::peg::pred_t<::peg::detail::digit_fn> digit = ::peg::digit;
    static constexpr ::peg::pred_t<::peg::detail::xdigit_fn> xdigit = ::peg::xdigit;
    static constexpr ::peg::pred_t<::peg::detail::alpha_fn> alpha = ::peg::alpha;
    static constexpr ::peg::pred_t<::peg::detail::alnum_fn> alnum = ::peg::alnum;
    static constexpr ::peg::pred_t<::peg::detail::upper_fn> upper = ::peg::upper;
    static constexpr ::peg::pred_t<::peg::detail::lower_fn> lower = ::peg::lower;
    static constexpr ::peg::pred_t<::peg::detail::space_fn> space = ::peg::space;
    static constexpr ::peg::pred_t<::peg::detail::blank_fn> blank = ::peg::blank;
    static constexpr ::peg::pred_t<::peg::detail::punct_fn> punct = ::peg::punct;

    template<class F>
    static constexpr auto pred(F f)
    {
        return ::peg::pred(f);
    }

    template<class V>
    static constexpr auto ch(V v)
    {
        return ::peg::ch<V>{v};
    }

    template<class A, class B>
    static constexpr auto rng(A lo, B hi)
    {
        return ::peg::rng(lo, hi);
    }

    template<std::size_t N>
    static constexpr auto set(const char (&s)[N])
    {
        return ::peg::set(s);
    }

    template<std::size_t N>
    static constexpr auto lit(const char (&s)[N])
    {
        return ::peg::lit(s);
    }

    template<class T, class V>
    using tok_is = ::peg::tok_is<T, V>;

    template<class E>
    static constexpr auto tok(E e)
    {
        return ::peg::tok(e);
    }

    template<std::size_t N>
    static constexpr auto tok_lit(const char (&s)[N])
    {
        return ::peg::tok_lit(s);
    }

    template<class F>
    static constexpr auto matcher(F f)
    {
        return ::peg::matcher(f);
    }

    template<class E>
    static constexpr auto commit(E e)
    {
        return ::peg::commit(e);
    }

    template<class E>
    static constexpr auto attempt(E e)
    {
        return ::peg::attempt(e);
    }

    template<class Ctx>
        requires(!detail::is_rule_handle_v<std::remove_cvref_t<Ctx>>)
    static auto parse(Ctx& ctx)
    {
        if constexpr (detail::has_peg_start<Derived>()) {
            using Tag = typename decltype(Derived::_peg_start)::tag;
            return detail::parse_table_entry<Derived, Tag, Ctx>(ctx);
        } else {
            static_assert(detail::always_false<Ctx>,
                          "peglib: parse(ctx) requires PEG_START in grammar");
            return false;
        }
    }

    template<class Tag, class Ctx>
    static auto parse(rule_ref<Tag> /*rule*/, Ctx& ctx)
    {
        if constexpr (detail::tag_in_grammar_v<Derived, Tag>) {
            return detail::parse_table_entry<Derived, Tag, Ctx>(ctx);
        } else {
            static_assert(detail::always_false<Tag>,
                          "peglib: rule handle is not a RULE of this grammar");
            return false;
        }
    }

    template<class Ctx, class Actions>
        requires(!detail::is_rule_handle_v<std::remove_cvref_t<Ctx>>)
    static auto parse(Ctx& ctx, Actions& actions)
    {
        if constexpr (detail::has_peg_start<Derived>()) {
            using Tag = typename decltype(Derived::_peg_start)::tag;
            return detail::parse_shortcut_entry<Derived, Tag, Ctx, Actions>(ctx, actions);
        } else {
            static_assert(detail::always_false<Ctx>,
                          "peglib: parse(ctx) requires PEG_START in grammar");
            return false;
        }
    }

    template<class Tag, class Ctx, class Actions>
    static auto parse(rule_ref<Tag> /*rule*/, Ctx& ctx, Actions& actions)
    {
        if constexpr (detail::tag_in_grammar_v<Derived, Tag>) {
            return detail::parse_shortcut_entry<Derived, Tag, Ctx, Actions>(ctx, actions);
        } else {
            static_assert(detail::always_false<Tag>,
                          "peglib: rule handle is not a RULE of this grammar");
            return false;
        }
    }

    template<class Ctx>
        requires(!detail::is_rule_handle_v<std::remove_cvref_t<Ctx>>)
    static bool recognize(Ctx& ctx)
    {
        if constexpr (detail::has_peg_start<Derived>()) {
            using Tag = typename decltype(Derived::_peg_start)::tag;
            return detail::recognize_table_entry<Derived, Tag, Ctx>(ctx);
        } else {
            static_assert(detail::always_false<Ctx>,
                          "peglib: recognize(ctx) requires PEG_START in grammar");
            return false;
        }
    }

    template<class Tag, class Ctx>
    static bool recognize(rule_ref<Tag> /*rule*/, Ctx& ctx)
    {
        if constexpr (detail::tag_in_grammar_v<Derived, Tag>) {
            return detail::recognize_table_entry<Derived, Tag, Ctx>(ctx);
        } else {
            static_assert(detail::always_false<Tag>,
                          "peglib: rule handle is not a RULE of this grammar");
            return false;
        }
    }

    [[nodiscard]] static std::string to_dot() { return to_dot(Derived::_peg_start); }
    template<class Tag>
    [[nodiscard]] static std::string to_dot(rule_ref<Tag> /*rule*/)
    {
        detail::DotGraph g{Tag::name};
        g.rule(Tag::name, &detail::dot_edges<Derived, Tag>);
        g.walk();
        return g.finish();
    }
};

} // namespace peg
