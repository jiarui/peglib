// Public parse/recognize entry point definitions and ParseResult for the
// RecognitionTable architecture. Include <peglib/parse.h> (or <peglib.h>)
// directly; it supplies Context, the grammar macros and peg::grammar.
#pragma once

#include "peglib/context.h"
#include "peglib/grammar.h"
#include "peglib/recognizer_rule.h"
#include "peglib/semantic_reduce_typed.h"
#include "peglib/semantic_reduce_value.h"

#include <optional>
#include <stdexcept>
#include <string_view>
#include <type_traits>
#include <utility>

namespace peg
{

namespace detail
{

// Shared reduction dispatch: fixed value_type Actions run ReductionArena<V>
// reduction; typed Actions share one InferenceData map per (G, Tag, Ctx, Act).
template<class G, class Tag, class Ctx, class Actions>
auto reduce_rule_root(EntryView root_view, Ctx& input, Actions& actions)
{
    if constexpr (FixedValueActions<Actions>) {
        return rec::reduce_fixed_entry<G, Tag, Ctx>(root_view, input, actions);
    } else {
        return rec::reduce_typed_entry<G, Tag>(root_view, input, actions);
    }
}

template<class G, class Tag>
concept GrammarRuleTag = tag_in_grammar_v<G, Tag>;

template<class G, class Tag, class Actions, class Ctx>
concept ShortcutActionsFor = FixedValueActions<Actions> || TypedRuleFor<G, Tag, Actions, Ctx>;

template<class G, class Tag, class Ctx>
ParseResult<G, Tag, Ctx> parse_table_entry(Ctx& ctx)
{
    RecognitionTable table;
    if (!rec::recognize_into_table<G, Tag, Ctx, true>(ctx, table)) {
        return ParseResult<G, Tag, Ctx>{};
    }
    const EntryRef root = table.root_ref();
    RecognitionTable sealed = std::move(table).seal(root);
    const EntryRef sealed_root = sealed.root_ref();
    return ParseResult<G, Tag, Ctx>{std::move(sealed), sealed_root, ctx};
}

// Recognizes into a working table and reduces directly from its root without
// sealing or copying the table. Failure runs no Actions and returns nullopt/false.
template<class G, class Tag, class Ctx, class Actions>
auto parse_shortcut_entry(Ctx& ctx, Actions& actions)
{
    if constexpr (!ShortcutActionsFor<G, Tag, Actions, Ctx>) {
        static_assert(always_false<Actions>, "peglib: Actions cannot reduce this rule");
        return false;
    } else {
        using R = typename decltype(rule_box<G, Tag, Ctx, std::remove_cvref_t<Actions>>())::type;
        RecognitionTable table;
        if (!rec::recognize_into_table<G, Tag, Ctx, true>(ctx, table)) {
            if constexpr (std::is_void_v<R>) {
                return false;
            } else {
                return std::optional<R>{std::nullopt};
            }
        }
        const EntryView root_view = table.root();
        if (!root_view || root_view.status() != MatchStatus::match) {
            if constexpr (std::is_void_v<R>) {
                return false;
            } else {
                return std::optional<R>{std::nullopt};
            }
        }
        if constexpr (std::is_void_v<R>) {
            detail::reduce_rule_root<G, Tag>(root_view, ctx, actions);
            return true;
        } else {
            R result = detail::reduce_rule_root<G, Tag>(root_view, ctx, actions);
            return std::optional<R>{std::move(result)};
        }
    }
}

template<class G, class Tag, class Ctx>
bool recognize_table_entry(Ctx& ctx)
{
    RecognitionTable table;
    return rec::recognize_into_table<G, Tag, Ctx, false>(ctx, table);
}

} // namespace detail

// Owns a sealed RecognitionTable and its root EntryRef. Move-only; a default
// constructed result represents recognition failure. The input Context must
// outlive reduce() calls. Default Ctx (SemanticInputContext) is only for
// default-constructed empty results and type queries; G::parse always returns
// ParseResult<G, Tag, RealCtx> (bind with auto or write the real Ctx explicitly).
template<class G, class Tag, class Ctx = detail::default_rule_context_t<G>>
class ParseResult
{
public:
    using grammar_type = G;
    using tag_type = Tag;
    using input_context_type = Ctx;

    ParseResult() = default;
    ParseResult(const ParseResult&) = delete;
    ParseResult& operator=(const ParseResult&) = delete;
    ParseResult(ParseResult&&) noexcept = default;
    ParseResult& operator=(ParseResult&&) noexcept = default;
    ~ParseResult() = default;

    ParseResult(RecognitionTable&& table, EntryRef root, Ctx& input) noexcept
        : m_table{std::move(table)}, m_context{input}, m_root{root}
    {}

    [[nodiscard]] explicit operator bool() const noexcept
    {
        const EntryView root_view = root();
        return root_view.valid() && root_view.status() == MatchStatus::match;
    }

    [[nodiscard]] EntryView root() const noexcept { return m_table.view(m_root); }
    [[nodiscard]] RecognitionView view() const noexcept { return m_table.view(); }
    [[nodiscard]] const RecognitionTable& table() const noexcept { return m_table; }

    // Reduces the accepted root for this Actions backend and returns R (not
    // optional). Throws std::logic_error on a failed or default-constructed
    // result. Non-reducible Actions fail with a fixed body static_assert.
    template<class Actions>
    auto reduce(Actions& actions)
    {
        if constexpr (!detail::ShortcutActionsFor<G, Tag, Actions, Ctx>) {
            static_assert(detail::always_false<Actions>, "peglib: Actions cannot reduce this rule");
            return;
        } else {
            const EntryView root_view = root();
            if (!root_view || root_view.status() != MatchStatus::match) {
                throw std::logic_error{"peglib: ParseResult::reduce on failed parse result"};
            }
            Ctx& input = m_context.template input<Ctx>();
            return detail::reduce_rule_root<G, Tag>(root_view, input, actions);
        }
    }

private:
    RecognitionTable m_table;
    ActionContext m_context;
    EntryRef m_root = EntryRef::nil();
};

} // namespace peg
