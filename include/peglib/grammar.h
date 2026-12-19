// The writing surface: PEG_GRAMMAR and the per-rule lines RULE, ACT,
// PEG_START, PEG_SKIPPER, PEG_LABEL, PEG_RECOVER, plus the parse entries.
//
//   struct PEG_GRAMMAR(Calc, void)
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
//   Calc::parse_ast(Calc::factor, ctx);  // std::optional<the rule's result type>
//
// No name list: every RULE line declares its own handle, tag and body
// function, and the body is a member function body (a complete-class
// context), so rules reference each other in any order and a grammar has as
// many rules as it likes. The macros only use #, ## and __VA_ARGS__.
//
// The macros are verified on MSVC 14.51 (new and traditional preprocessor)
// and GCC 15 (docs/DESIGN.md, appendix A). Keep library macros this simple.
#pragma once
#include "peglib/capture.h"
#include "peglib/fold.h"

#include <algorithm>
#include <cstddef>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{
namespace detail
{

// Whether M is a rule handle. RULE's tag asks whether the grammar has the
// rule's action, label or recovery spec by looking for a member of a known
// name; a rule that is itself named like one of those (`stat_label` next to
// `stat`) is a rule handle, and not that member.
template<class M>
struct is_rule_handle : std::false_type
{};
template<class Tag>
struct is_rule_handle<rule_ref<Tag>> : std::true_type
{};
template<class M>
inline constexpr bool is_rule_handle_v = is_rule_handle<std::remove_cv_t<M>>::value;

} // namespace detail
} // namespace peg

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
//
// The tag finds the rule's action, label and recovery spec by the names the
// other macros give them (name_act, name_label, name_recover). A rule that is
// named like one of those is told apart by its type: it is a rule handle.
// (name_tag and name_body are always generated, so a rule cannot be named
// like them.)
//
// The data members the lines declare are [[maybe_unused]]: a rule that no
// entry of this translation unit reaches leaves its handle, name, action,
// label and recovery spec without a use, and Clang reports unused const
// members of a class with internal linkage (a grammar in an anonymous
// namespace) under -Wall.
#define RULE(...)                                                                                  \
    struct PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)                                                    \
    {                                                                                              \
        using declared = typename ::peg::decl<PEG_TAIL(__VA_ARGS__)>::type;                        \
        [[maybe_unused]] static constexpr ::std::string_view name =                                \
            PEG_STR(PEG_HEAD(__VA_ARGS__));                                                        \
        template<class G>                                                                          \
        static constexpr auto body()                                                               \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)();                                     \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_action()                                                         \
        {                                                                                          \
            if constexpr (requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _act); }) {                 \
                using M = decltype(G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _act));                       \
                return !::peg::detail::is_rule_handle_v<M>;                                        \
            } else {                                                                               \
                return false;                                                                      \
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
        static constexpr bool has_recover()                                                        \
        {                                                                                          \
            if constexpr (requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _recover); }) {             \
                using M = decltype(G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _recover));                   \
                return !::peg::detail::is_rule_handle_v<M>;                                        \
            } else {                                                                               \
                return false;                                                                      \
            }                                                                                      \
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
    [[maybe_unused]] static constexpr ::peg::rule_ref<PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)>        \
        PEG_HEAD(__VA_ARGS__){};                                                                   \
    static constexpr auto PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)()

// The user writes the `struct`: `struct PEG_GRAMMAR(Calc, Expr) { ... };`.
// Formatting tools and IDEs then see a class, and keep RULE lines on one line.
// (clang-format takes the base-clause colon for an access specifier and
// splits this line, so it is left alone.)
//
// NodeType is everything after the name, so it may contain commas
// (std::map<std::string, int>) the way RULE's result type may.
// clang-format off
#define PEG_GRAMMAR(...) PEG_HEAD(__VA_ARGS__) : ::peg::grammar<PEG_HEAD(__VA_ARGS__), PEG_TAIL(__VA_ARGS__)>
// clang-format on

// The per-rule extra lines name their rule, so they come after its RULE line.
// None of them ends in a semicolon: the one the user writes terminates the
// declaration. (A second one would be an empty declaration inside the class,
// which Clang's -Wextra reports, as -Wextra-semi.)
#define PEG_IS_RULE(name)                                                                          \
    std::is_same_v<std::remove_cv_t<decltype(name)>, ::peg::rule_ref<PEG_CAT(name, _tag)>>

// ACT(name) = lambda;
//
// The action turns the rule's body value into the rule's result:
//   [](auto& ctx, peg::Span, /* the body's results, positionally */) -> Result
// It runs once per match in the final tree (parse_ast), never for a
// backtracked match. The Context and Span parameters may be omitted; a body
// with a void result gives no argument after the Span. The signature is
// checked where the rule is used. A lambda at class scope has nothing to
// capture, and one that captures is rejected by the compiler; state that an
// action needs lives in ctx.user().
#define ACT(name)                                                                                  \
    static_assert(PEG_IS_RULE(name), "peglib: ACT(name): no RULE(name) before this line");         \
    [[maybe_unused]] static constexpr auto PEG_CAT(name, _act)

#define PEG_START(name)                                                                            \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_START(name): no RULE(name) before this line");   \
    [[maybe_unused]] static constexpr ::std::type_identity_t<decltype(name)> _peg_start {}
#define PEG_SKIPPER(name)                                                                          \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_SKIPPER(name): no RULE(name) before this line"); \
    [[maybe_unused]] static constexpr ::std::type_identity_t<decltype(name)> _peg_skipper {}
#define PEG_LABEL(name, text)                                                                      \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_LABEL(name, ...): no RULE(name) before this line");                 \
    [[maybe_unused]] static constexpr ::peg::fixed_string PEG_CAT(name, _label)                    \
    {                                                                                              \
        text                                                                                       \
    }
// Variadic: the spec is an arbitrary expression; braces do not shield commas.
// The member keeps the spec's exact type (not just RecoverSpec): where a rule
// meets the Context, the spec is checked against the Context's element type,
// and a predicate's call is bound to it.
#define PEG_RECOVER(name, ...)                                                                     \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_RECOVER(name, ...): no RULE(name) before this line");               \
    [[maybe_unused]] static inline const auto PEG_CAT(name, _recover) = (__VA_ARGS__)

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
// handle of another grammar fails in rule_entity (see there). The entity is
// the one bound to skip nothing: the skipper does not skip inside itself,
// whatever its body, and needs no guard against it. It is built on the first
// call and its constructor can throw, so this is not noexcept: the exception
// reaches the caller as a rule entity's does.
template<class G, class Ctx>
const RuleEntity<Ctx>* skipper_of()
{
    if constexpr (requires { G::_peg_skipper; }) {
        return std::addressof(
            rule_entity<G, typename decltype(G::_peg_skipper)::tag, Ctx, false>());
    } else {
        return nullptr;
    }
}

// The parse entry: install the grammar's skipper, consume leading whitespace,
// run the rule. Recognition returns Match, Fail, or Abort. What a rule tried
// at its furthest failure is part of its memo entry, so the report is there
// after this one pass, whatever was found in the memo. Success derives
// recovery diagnostics from the final tree. Any exception clears the memo and
// propagates; parser control never uses ParseError.
template<class G, class Tag, class Ctx>
ParseResult run_rule(Ctx& ctx)
{
    ctx.begin_parse();
    try {
        ctx.set_skipper(skipper_of<G, Ctx>());
        ctx.run_skipper();
        ParseResult result = rule_entity<G, Tag, Ctx>().match(ctx);
        if (result.success) {
            ctx.collect_diagnostics(result.node);
        }
        return result;
    } catch (...) {
        ctx.clear_memo();
        throw;
    }
}

// to_dot() support. There is no list of a grammar's rules, so the picture is
// the part reachable from the rule it is drawn from: each rule reports the
// rules its body references, and every rule met is drawn and walked in turn.
// The walk is breadth-first, so the order is the reference order.
class DotGraph
{
public:
    struct Pending
    {
        std::string_view name;
        void (*walk)(DotGraph&);
    };

    explicit DotGraph(std::string_view start_) : m_start{start_} {}

    // Draws rule `name` (once) and queues the walk of its body.
    void rule(std::string_view name_, void (*walk_)(DotGraph&))
    {
        if (std::find(m_drawn.begin(), m_drawn.end(), name_) == m_drawn.end()) {
            m_drawn.push_back(name_);
            m_pending.push_back({name_, walk_});
        }
    }

    // A reference, from the rule being drawn, to rule `to`.
    void reference(std::string_view to_, void (*walk_)(DotGraph&))
    {
        // A rule that references another one twice gets one arrow.
        for (std::size_t i_ = m_first_edge; i_ < m_edges.size(); ++i_) {
            if (m_edges[i_].second == to_) {
                return;
            }
        }
        m_edges.emplace_back(m_current, to_);
        rule(to_, walk_);
    }

    // The skipper: drawn like any other rule, with a dashed edge from the start.
    void skipper(std::string_view name_, void (*walk_)(DotGraph&))
    {
        m_dashed.emplace_back(m_start, name_);
        rule(name_, walk_);
    }

    // An index, not a range-for: a walker queues the rules its body meets
    // (rule()), so the end of m_pending moves while the loop runs, and the
    // push may reallocate it, which no reference into it may outlive.
    void walk()
    {
        for (std::size_t i_ = 0; i_ < m_pending.size(); ++i_) { // NOLINT(modernize-loop-convert)
            m_current = m_pending[i_].name;
            m_first_edge = m_edges.size();
            m_pending[i_].walk(*this);
        }
    }

    // Same format as v1's Grammar::to_dot().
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
        for (const auto& [from_, to_] : m_dashed) {
            out_ += "  \"";
            out_ += from_;
            out_ += "\" -> \"";
            out_ += to_;
            out_ += "\" [style=dashed];\n";
        }
        out_ += "}\n";
        return out_;
    }

private:
    std::string_view m_start;
    std::vector<Pending> m_pending;
    std::vector<std::string_view> m_drawn;
    std::vector<std::pair<std::string_view, std::string_view>> m_edges;
    std::vector<std::pair<std::string_view, std::string_view>> m_dashed;
    std::string_view m_current;
    std::size_t m_first_edge = 0;
};

// Reports every rule the expression `e` references.
template<class E, class OnRule>
void walk_refs(const E& e, OnRule&& on_rule)
{
    if constexpr (is_container_v<E>) {
        e.map_children([&](const auto&... k) { (walk_refs(k, on_rule), ...); });
    } else if constexpr (requires { typename E::tag; }) {
        on_rule(e);
    }
}

// The rules the body of rule Tag references. One function per rule of G.
template<class G, class Tag>
void dot_edges(DotGraph& g)
{
    walk_refs(Tag::template body<G>(), [&g](const auto& ref) {
        using Ref = std::remove_cvref_t<decltype(ref)>;
        g.reference(Ref::tag::name, &dot_edges<G, typename Ref::tag>);
    });
}

// PEG_SKIPPER's rule, drawn with a dashed edge from the start, if there is one.
template<class G>
void dot_skipper(DotGraph& g)
{
    if constexpr (requires { G::_peg_skipper; }) {
        using SkipTag = typename decltype(G::_peg_skipper)::tag;
        g.skipper(SkipTag::name, &dot_edges<G, SkipTag>);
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

    // Parse and fold: the rule's value (its ACT over its body's results; for
    // a rule without ACT the body's own value), or std::nullopt when the rule
    // does not match. A recovered match yields the result type's default
    // value, with the diagnostic in ctx.diagnostics().
    //
    // An action may throw; the exception leaves as is. The memo is cleared
    // first, so the Context stays reusable (I5).
    template<class Tag, class Ctx>
    [[nodiscard]] static std::optional<detail::rule_result<NodeType, Tag>>
    parse_ast(rule_ref<Tag> /*rule*/, Ctx& ctx)
    {
        const detail::ParseResult r = detail::run_rule<Derived, Tag>(ctx);
        if (!r.success) {
            return std::nullopt;
        }
        try {
            return detail::fold_rule<Derived, Tag>(ctx, *r.node);
        } catch (...) {
            ctx.clear_memo();
            throw;
        }
    }
    template<class Ctx>
    [[nodiscard]] static auto parse_ast(Ctx& ctx)
    {
        return parse_ast(Derived::_peg_start, ctx);
    }

    // Fold values out of mutable contiguous input. Recognition is unchanged;
    // values are moved only after a successful match, on the final tree.
    template<class Tag, class Ctx>
    [[nodiscard]] static std::optional<detail::rule_result<NodeType, Tag>>
    parse_ast_consuming(rule_ref<Tag> rule, Ctx& ctx)
    {
        const detail::ConsumingFold consuming{ctx};
        return parse_ast(rule, ctx);
    }
    template<class Ctx>
    [[nodiscard]] static auto parse_ast_consuming(Ctx& ctx)
    {
        return parse_ast_consuming(Derived::_peg_start, ctx);
    }

    // Experimental: recognize into rewindable captures, then fold the final
    // captures without allocating TreeNodes or memoizing rule results. Active
    // rule frames grow direct, indirect and mutual left recursion from body
    // capture seeds. Recovery and skippers remain unsupported.
    // Matcher and predicate calls may differ from parse_ast() because there is
    // no memoization. Recognition failure and action exceptions leave the
    // Context with the same error reporting and cleanup guarantees.
    //
    // Two capture executors, chosen by the rule the parse starts from. A rule
    // that reaches no left recursion records semantic events, which the fold
    // reads in order (detail::capture_sparse_v): sequences, transparent rules
    // and void expressions record nothing. Any other rule keeps the linked
    // graph, whose seed graph grows left recursion.
    template<class Tag, class Ctx>
    [[nodiscard]] static std::optional<detail::rule_result<NodeType, Tag>>
    parse_ast_capture(rule_ref<Tag> /*rule*/,
                      Ctx& ctx
#if defined(PEGLIB_CAPTURE_STATS)
                      ,
                      detail::CaptureStats* stats = nullptr
#endif
    )
    {
        if constexpr (detail::capture_sparse_v<Derived, Tag>) {
#if defined(PEGLIB_CAPTURE_STATS)
            detail::CaptureContext<Ctx, true> capture{ctx, stats};
#else
            detail::CaptureContext<Ctx, true> capture{ctx};
#endif
            const auto r = detail::run_capture<Derived, Tag>(capture);
#if defined(PEGLIB_CAPTURE_STATS)
            if (stats != nullptr) {
                *stats = capture.log.statistics(r.capture);
            }
#endif
            if (!r.success) {
                return std::nullopt;
            }
            try {
                return detail::fold_events<Derived, Tag>(ctx, capture.log, r.capture);
            } catch (...) {
                ctx.clear_memo();
                throw;
            }
        } else {
#if defined(PEGLIB_CAPTURE_STATS)
            detail::CaptureContext<Ctx> capture{ctx, stats};
#else
            detail::CaptureContext<Ctx> capture{ctx};
#endif
            const auto r = detail::run_capture<Derived, Tag>(capture);
#if defined(PEGLIB_CAPTURE_STATS)
            if (stats != nullptr) {
                *stats = capture.log.statistics(r.capture);
            }
#endif
            if (!r.success) {
                return std::nullopt;
            }
            try {
                return detail::fold_rule<Derived, Tag>(ctx, capture.log.view(r.capture));
            } catch (...) {
                ctx.clear_memo();
                throw;
            }
        }
    }
    template<class Ctx>
    [[nodiscard]] static auto parse_ast_capture(Ctx& ctx)
    {
        return parse_ast_capture(Derived::_peg_start, ctx);
    }

    template<class Tag, class Ctx>
    [[nodiscard]] static std::optional<detail::rule_result<NodeType, Tag>>
    parse_ast_capture_consuming(rule_ref<Tag> rule,
                                Ctx& ctx
#if defined(PEGLIB_CAPTURE_STATS)
                                ,
                                detail::CaptureStats* stats = nullptr
#endif
    )
    {
        const detail::ConsumingFold consuming{ctx};
#if defined(PEGLIB_CAPTURE_STATS)
        return parse_ast_capture(rule, ctx, stats);
#else
        (void)rule;
        return parse_ast_capture(rule, ctx);
#endif
    }
    template<class Ctx>
    [[nodiscard]] static auto parse_ast_capture_consuming(Ctx& ctx)
    {
        return parse_ast_capture_consuming(Derived::_peg_start, ctx);
    }

    // Graphviz DOT digraph of the rules reachable from the start rule (or
    // from a given rule): a node per rule, an edge per reference, the start
    // rule with a double border, the skipper on a dashed edge. Rules that
    // nothing reachable references are not in the picture: without a name
    // list the library does not know they exist.
    [[nodiscard]] static std::string to_dot() { return to_dot(Derived::_peg_start); }
    template<class Tag>
    [[nodiscard]] static std::string to_dot(rule_ref<Tag> /*rule*/)
    {
        detail::DotGraph g{Tag::name};
        g.rule(Tag::name, &detail::dot_edges<Derived, Tag>);
        detail::dot_skipper<Derived>(g);
        g.walk();
        return g.finish();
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
