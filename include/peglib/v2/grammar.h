// The writing surface (v2): PEG_GRAMMAR and the per-rule lines RULE, PEG_START,
// PEG_SKIPPER, PEG_LABEL, PEG_RECOVER, plus the parse entries.
//
//   PEG_GRAMMAR(Calc, Expr)
//   {
//       RULE(number) { return +digit; };
//       RULE(expr)   { return term >> +('+' >> term); };
//       RULE(term)   { return factor >> *('*' >> factor); };
//       RULE(factor) { return '(' >> expr >> ')' | number; };
//       PEG_START(expr);
//   };
//
//   peg::Context ctx{input};
//   Calc::parse(ctx);                    // bool, from PEG_START
//   Calc::parse(Calc::factor, ctx);      // from a given rule
//   Calc::parse_tree(Calc::factor, ctx); // peg::TreeNode*, for introspection
//
// No name list: every RULE line declares its own handle, tag and body
// function, and the body is a member function body (a complete-class
// context), so rules reference each other in any order and a grammar has as
// many rules as it likes. The macros only use #, ## and __VA_ARGS__.
//
// The macros are verified on MSVC 14.51 (new and traditional preprocessor)
// and GCC 15 (docs/DESIGN.md, appendix A). Keep library macros this simple.
#pragma once
#include "peglib/v2/expr.h"

#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>

// ---------------------------------------------------------------------------
// Macro plumbing
// ---------------------------------------------------------------------------
#define PEG_EXPAND(x) x
#define PEG_STR_(...) #__VA_ARGS__
#define PEG_STR(...) PEG_STR_(__VA_ARGS__)
#define PEG_CAT_(a, b) a##b
#define PEG_CAT(a, b) PEG_CAT_(a, b)
#define PEG_HEAD_I(x, ...) x
#define PEG_HEAD(...) PEG_EXPAND(PEG_HEAD_I(__VA_ARGS__))
#define PEG_TAIL_I(x, ...) __VA_ARGS__
#define PEG_TAIL(...) PEG_EXPAND(PEG_TAIL_I(__VA_ARGS__))

// RULE(name) { return body; };
// RULE(name, T) { return body; };          T = the rule's result type
//
// Expands to the function header; the user's `{ return ...; }` is the body
// of name_body(), and the trailing `;` is an empty declaration in the class.
//   name_tag   : the rule's compile-time identity (name, result type, slots)
//   name       : the handle, of type rule_ref<name_tag>, usable in any body
//   name_body(): an ordinary member function, not a template
// The tag's members take the grammar type G, which defers lookup until the
// grammar class is complete.
#define RULE(...)                                                                                  \
    struct PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)                                                    \
    {                                                                                              \
        using declared = typename ::peg::decl<PEG_TAIL(__VA_ARGS__)>::type;                        \
        static constexpr ::std::string_view name = PEG_STR(PEG_HEAD(__VA_ARGS__));                 \
        template<class G>                                                                          \
        static constexpr auto body()                                                               \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)();                                     \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_action()                                                         \
        {                                                                                          \
            return requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _act); };                          \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_label()                                                          \
        {                                                                                          \
            return requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label); };                        \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_recover()                                                        \
        {                                                                                          \
            return requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _recover); };                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr auto action()                                                             \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _act);                                        \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr const auto& label()                                                       \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label);                                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr const auto& recover()                                                     \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _recover);                                    \
        }                                                                                          \
    };                                                                                             \
    static constexpr ::peg::rule_ref<PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)> PEG_HEAD(               \
        __VA_ARGS__){};                                                                            \
    static constexpr auto PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)()

#define PEG_GRAMMAR(Name, NodeType) struct Name : ::peg::grammar<Name, NodeType>

// The per-rule extra lines name their rule, so they come after its RULE line.
#define PEG_IS_RULE(name)                                                                          \
    std::is_same_v<std::remove_cv_t<decltype(name)>, ::peg::rule_ref<PEG_CAT(name, _tag)>>
#define PEG_START(name)                                                                            \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_START(name): no RULE(name) before this line");   \
    static constexpr ::std::type_identity_t<decltype(name)> _peg_start {}
#define PEG_SKIPPER(name)                                                                          \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_SKIPPER(name): no RULE(name) before this line"); \
    static constexpr ::std::type_identity_t<decltype(name)> _peg_skipper {}
#define PEG_LABEL(name, text)                                                                      \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_LABEL(name, ...): no RULE(name) before this line");                 \
    static constexpr ::peg::fixed_string PEG_CAT(name, _label){text};
// Variadic: the spec is an arbitrary expression; braces do not shield commas.
// The member keeps the spec's exact type (not just RecoverSpec): a predicate
// spec carries its element type, which the rule checks against the Context.
#define PEG_RECOVER(name, ...)                                                                     \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_RECOVER(name, ...): no RULE(name) before this line");               \
    static inline const auto PEG_CAT(name, _recover) = (__VA_ARGS__);

namespace peg
{

// RULE(name, T...) splices its optional result type through this wrapper:
// decl<> is void (= the grammar's node type), decl<T> is T. No argument
// counting, so T may contain commas.
template<class T = void>
struct decl
{
    using type = T;
};

namespace detail
{

// The grammar's skipper rule entity, or null when there is no PEG_SKIPPER.
// PEG_SKIPPER's static_assert checks that its argument is a rule handle; a
// handle of another grammar fails in rule_entity (see there).
template<class G, class Ctx>
const RuleEntity<Ctx>* skipper_of() noexcept
{
    if constexpr (requires { G::_peg_skipper; }) {
        return std::addressof(rule_entity<G, typename decltype(G::_peg_skipper)::tag, Ctx>());
    } else {
        return nullptr;
    }
}

// The parse entry (DESIGN.md I5): install the grammar's skipper, consume
// leading whitespace, run the rule.
//
// A cut-committed failure (peg::ParseError) is swallowed and reported as a
// plain failure - the diagnostic is in ctx.take_error(). Any other exception
// (from a match-time predicate, or from an action in parse_ast) propagates.
// Either way the memo is cleared before the entry is left: a growth loop cut
// short leaves partially grown seeds in it, which a later parse must not
// see. The LR and cut stacks need no cleanup here - every frame on them is
// owned by a ScopeGuard, which unwinds them as the exception passes.
template<class G, class Tag, class Ctx>
ParseResult run_rule(Ctx& ctx)
{
    ctx.set_skipper(skipper_of<G, Ctx>());
    ctx.run_skipper();
    try {
        return rule_entity<G, Tag, Ctx>().match(ctx);
    } catch (const ParseError&) {
        ctx.clear_memo();
        return {false, nullptr};
    } catch (...) {
        ctx.clear_memo();
        throw;
    }
}

} // namespace detail

// Base class of every grammar (PEG_GRAMMAR is the shorthand). NodeType is the
// default result type of the grammar's rules.
template<class Derived, class NodeType>
struct grammar
{
    using node_type = NodeType;
    using grammar_type = Derived;

    // The leaves, in the grammar's scope so rule bodies name them bare
    // (`+digit`, `cut`, `lit("if")`). They are members of this base, which
    // unqualified lookup reaches from any member function body of Derived; a
    // RULE that takes one of these names hides the leaf in that grammar.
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
    // ch('x'): one character, as a leaf in its own right (a lone 'x' is only
    // an expression next to a peg operand: `'x' >> rule`).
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
    static constexpr auto lexeme(E e)
    {
        return ::peg::lexeme(e);
    }

    // Parse from the rule PEG_START declared (compile error if there is none).
    template<class Ctx>
    static bool parse(Ctx& ctx)
    {
        return parse(Derived::_peg_start, ctx);
    }

    // Partial match: true if the rule matches at ctx.mark(), even if input
    // remains. For whole-input consumption put `>> eof` in the start rule.
    template<class Tag, class Ctx>
    static bool parse(rule_ref<Tag> /*rule*/, Ctx& ctx)
    {
        return detail::run_rule<Derived, Tag>(ctx).success;
    }

    // The rule's node, or nullptr on failure. Pure structure, for
    // introspection (offsets, children, rule numbers via rule_name()); the
    // node lives as long as the Context.
    template<class Tag, class Ctx>
    [[nodiscard]] static TreeNode* parse_tree(rule_ref<Tag> /*rule*/, Ctx& ctx)
    {
        return detail::run_rule<Derived, Tag>(ctx).node;
    }
    template<class Ctx>
    [[nodiscard]] static TreeNode* parse_tree(Ctx& ctx)
    {
        return parse_tree(Derived::_peg_start, ctx);
    }

    // Convenience: copies the input and parses it with the rule.
    template<class Tag>
    static bool parse_string(rule_ref<Tag> rule, std::string_view input)
    {
        const std::string owned{input};
        Context ctx{owned};
        return parse(rule, ctx);
    }
    static bool parse_string(std::string_view input)
    {
        return parse_string(Derived::_peg_start, input);
    }
};

} // namespace peg
