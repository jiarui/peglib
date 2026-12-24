// Target public parse API for the RecognitionTable architecture:
//   auto parsed = G::parse(ctx);              // seal(root) table, no Actions
//   auto v      = G::parse(ctx, actions);     // recognize + direct reduction
//   bool ok     = G::recognize(ctx);          // Drop semantic body output
//
// R1 scope: recognition is defined (G::recognize two overloads run the packrat
// recognizer with Drop body output and diag_none contexts). G::parse four
// overloads, ParseResult::reduce and RecognitionTable::seal remain declared,
// not defined, until R2 adds reduction/seal. Until R3 retires the legacy bool
// parse(ctx) on PEG_GRAMMAR, new-API grammars opt in with:
//     struct Calc : peg::recognition_grammar<Calc> { ... };
#pragma once

#include "peglib/recognizer_rule.h"
#include "peglib/semantic_reduce_typed.h"

#include <optional>
#include <string_view>
#include <type_traits>
#include <utility>

namespace peg
{

template<class Derived>
struct recognition_grammar;

// Owns the sealed RecognitionTable and its root EntryRef. Move-only; moving a
// ParseResult transfers the backing arrays, so EntryRef values stay valid and
// EntryView objects obtained before the move still address live entries as long
// as the moved-from result is not destroyed. The input Context referenced by
// the stored ActionContext must outlive reduce() calls. Ctx records the input
// Context type so reduce() deduces leaf types from the real input (tok yields
// Ctx::value_type) without requiring G::element_type.
template<class G, class Tag, class Ctx = detail::default_rule_context_t<G>>
class ParseResult
{
public:
    using grammar_type = G;
    using tag_type = Tag;
    using input_context_type = Ctx;

    // A default-constructed result represents recognition failure.
    ParseResult() = default;
    ParseResult(const ParseResult&) = delete;
    ParseResult& operator=(const ParseResult&) = delete;
    ParseResult(ParseResult&&) noexcept = default;
    ParseResult& operator=(ParseResult&&) noexcept = default;
    ~ParseResult() = default;

    [[nodiscard]] explicit operator bool() const noexcept
    {
        const EntryView root_view = root();
        return root_view.valid() && root_view.status() == MatchStatus::match;
    }

    [[nodiscard]] EntryView root() const noexcept { return m_table.view(m_root); }
    [[nodiscard]] RecognitionView view() const noexcept { return m_table.view(); }
    [[nodiscard]] const ActionContext& action_context() const noexcept { return m_context; }

    // Defined in R2: returns this Actions backend's result for Tag on the final
    // accepted path. Two different Actions types may return different types.
    template<class Actions>
        requires(FixedValueActions<Actions> || TypedRuleFor<G, Tag, Actions, Ctx>)
    auto reduce(Actions& actions) -> rule_semantic_value_t<G, Tag, Actions, Ctx>;

private:
    friend struct recognition_grammar<G>;

    ParseResult(RecognitionTable&& table, EntryRef root, ActionContext context) noexcept
        : m_table{std::move(table)}, m_context{context}, m_root{root}
    {}

    RecognitionTable m_table;
    ActionContext m_context;
    EntryRef m_root = EntryRef::nil();
};

namespace detail
{

template<class R>
struct ShortcutResult
{
    using type = std::optional<std::remove_cvref_t<R>>;
};

// Keep the void specialization: std::conditional_t would still instantiate
// std::optional<void> and fail its static_assert.
template<>
struct ShortcutResult<void>
{
    using type = bool;
};

template<class G, class Tag>
concept GrammarRuleTag = requires { Tag::template body<G>(); };

template<class G, class Tag, class Actions, class Ctx>
concept ShortcutActionsFor = FixedValueActions<Actions> || TypedRuleFor<G, Tag, Actions, Ctx>;

template<class G, class Tag, class Actions, class Ctx>
using shortcut_result_t =
    typename ShortcutResult<rule_semantic_value_t<G, Tag, Actions, Ctx>>::type;

} // namespace detail

// Leaf names in rule bodies without grammar<Derived, NodeType>'s legacy parse
// surface or grammar-wide default AST result type.
struct recognition_leaves
{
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
};

// CRTP base for new-API grammars. R3 switches PEG_GRAMMAR to this shape and
// removes legacy parse_* overloads once all callers are migrated.
template<class Derived>
struct recognition_grammar : recognition_leaves
{
    using grammar_type = Derived;

public:
    // G is a member-function template default parameter so G::_peg_start in the
    // return type and constraints is only substituted at parse() instantiation,
    // when the CRTP Derived class is complete and has _peg_start.
    template<class Ctx, class G = Derived>
        requires(requires { G::_peg_start; })
    static ParseResult<G, typename decltype(G::_peg_start)::tag, Ctx> parse(Ctx& ctx);

    template<class Tag, class Ctx>
        requires detail::GrammarRuleTag<Derived, Tag>
    static ParseResult<Derived, Tag, Ctx> parse(rule_ref<Tag>, Ctx& ctx);

    template<class Ctx, class Actions, class G = Derived>
        requires(requires { G::_peg_start; }) &&
                detail::ShortcutActionsFor<G, typename decltype(G::_peg_start)::tag, Actions, Ctx>
    static auto parse(Ctx& ctx, Actions& actions)
        -> detail::shortcut_result_t<G, typename decltype(G::_peg_start)::tag, Actions, Ctx>;

    template<class Tag, class Ctx, class Actions>
        requires detail::GrammarRuleTag<Derived, Tag> &&
                 detail::ShortcutActionsFor<Derived, Tag, Actions, Ctx>
    static auto parse(rule_ref<Tag>, Ctx& ctx, Actions& actions)
        -> detail::shortcut_result_t<Derived, Tag, Actions, Ctx>;

    // R1 supports diag_none contexts only (R3 widens this constraint as
    // full/single diagnostics land); internal static_assert stays as backstop.
    template<class Ctx>
        requires(requires { Derived::_peg_start; }) && detail::rec::DiagNoneContext<Ctx>
    static bool recognize(Ctx& ctx)
    {
        using Tag = typename decltype(Derived::_peg_start)::tag;
        RecognitionTable table;
        return detail::rec::recognize_into_table<Derived, Tag, Ctx, false>(ctx, table);
    }

    template<class Tag, class Ctx>
        requires detail::GrammarRuleTag<Derived, Tag> && detail::rec::DiagNoneContext<Ctx>
    static bool recognize(rule_ref<Tag>, Ctx& ctx)
    {
        RecognitionTable table;
        return detail::rec::recognize_into_table<Derived, Tag, Ctx, false>(ctx, table);
    }
};

} // namespace peg
