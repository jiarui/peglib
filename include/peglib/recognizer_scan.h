// Leaf recognition on RecognitionTable with policy-gated failure expectations,
// plus ScopeDepthGuard shared by container recognizers.
#pragma once

#include "peglib/rule_plan.h"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <type_traits>

namespace peg::detail::rec
{

class ScopeDepthGuard
{
public:
    explicit ScopeDepthGuard(RecognitionTable& table) noexcept
        : m_table{&table}, m_depth{table.scope_depth()}
    {}
    ScopeDepthGuard(const ScopeDepthGuard&) = delete;
    ScopeDepthGuard& operator=(const ScopeDepthGuard&) = delete;

    void release() noexcept { m_active = false; }

    ~ScopeDepthGuard() noexcept
    {
        while (m_active && m_table->scope_depth() > m_depth) {
            m_table->close_scope_noexcept();
        }
    }

private:
    RecognitionTable* m_table;
    std::size_t m_depth;
    bool m_active = true;
};

template<class Ctx>
consteval bool rec_has_diagnostics()
{
    if constexpr (requires { Ctx::diagnostics_enabled; }) {
        return static_cast<bool>(Ctx::diagnostics_enabled);
    } else {
        return false;
    }
}

template<class Ctx>
constexpr auto rec_contiguous_ptr(Ctx& input) noexcept
{
    if constexpr (requires { input.contiguous_data(); }) {
        return input.contiguous_data();
    } else {
        return static_cast<const typename Ctx::value_type*>(nullptr);
    }
}

template<class Ctx, ScalarLeafExpr E>
bool rec_match_scalar(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    auto* const input = rctx.input;
    if (input->ended()) {
        return false;
    }
    if constexpr (rec_is_ch_v<E>) {
        if (!detail::elem_eq(input->current(), e.v)) {
            return false;
        }
    } else if constexpr (rec_is_rng_v<E>) {
        if (!detail::elem_le(e.lo, input->current()) || !detail::elem_le(input->current(), e.hi)) {
            return false;
        }
    } else if constexpr (rec_is_set_v<E>) {
        bool found = false;
        for (char c : e.chars) {
            if (detail::elem_eq(input->current(), c)) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    } else if constexpr (rec_is_tok_is_v<E>) {
        if (!(input->current().id == e.v)) {
            return false;
        }
    } else if constexpr (rec_is_pred_v<E>) {
        if (!e.f(input->current())) {
            return false;
        }
    } else if constexpr (rec_is_any_v<E>) {
        // any_t matches every non-end element.
    }
    rctx.next();
    return true;
}

template<class Ctx, std::size_t N>
bool rec_match_lit(peg::RecognizerContext<Ctx>& rctx, const fixed_string<N>& text)
{
    auto* const input = rctx.input;
    const std::size_t start = input->mark();
    const std::size_t size = input->input_size();
    const std::size_t n = text.size();
    if (start > size || n > size - start) {
        return false;
    }
    const auto* const raw = rec_contiguous_ptr(*input);
    std::size_t pos = start;
    for (std::size_t i = 0; i < n; ++i) {
        const auto& elem = raw != nullptr ? raw[pos] : input->at(pos);
        if (!detail::elem_eq(elem, text[i])) {
            return false;
        }
        ++pos;
    }
    rctx.set_position(pos);
    return true;
}

template<class Ctx, class E>
void rec_record_scalar_failure(Ctx& ctx, const E& e)
{
    if constexpr (rec_has_diagnostics<Ctx>()) {
        if constexpr (rec_is_tok_is_v<E>) {
            detail::record_name(ctx, e.name);
        } else if constexpr (rec_is_any_v<E>) {
            detail::record_name(ctx, "any element");
        } else if constexpr (rec_is_ch_v<E>) {
            detail::record_char(ctx, e.v);
        } else if constexpr (rec_is_rng_v<E>) {
            detail::record_range(ctx, e.lo, e.hi);
        } else if constexpr (rec_is_set_v<E>) {
            detail::record_set(ctx, e.chars);
        } else if constexpr (rec_is_pred_v<E>) {
            using F = std::remove_cv_t<decltype(e.f)>;
            if constexpr (requires { F::name; }) {
                detail::record_name(ctx, F::name);
            } else {
                detail::record_name(ctx, "terminal");
            }
        }
    }
}

template<class Ctx, std::size_t N>
void rec_record_literal_failure(Ctx& ctx, const fixed_string<N>& text)
{
    if constexpr (rec_has_diagnostics<Ctx>()) {
        detail::record_literal(ctx, text);
    }
}

template<class Ctx>
void rec_record_name_failure(Ctx& ctx, std::string_view name)
{
    if constexpr (rec_has_diagnostics<Ctx>()) {
        detail::record_name(ctx, name);
    }
}

template<class Ctx>
void rec_record_char_failure(Ctx& ctx, char c)
{
    if constexpr (rec_has_diagnostics<Ctx>()) {
        detail::record_char(ctx, c);
    }
}

template<class G, bool Build, LeafExpr E, class Ctx>
MatchStatus recognize_leaf_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    using Clean = rec_clean_t<E>;
    if constexpr (CutExpr<Clean>) {
        rctx.cut();
        return MatchStatus::match;
    } else if constexpr (std::is_same_v<Clean, eof_t>) {
        if (rctx.input->ended()) {
            return MatchStatus::match;
        }
        rec_record_name_failure(*rctx.input, "end of input");
        return MatchStatus::fail;
    } else if constexpr (std::is_same_v<Clean, eol_t>) {
        auto* const input = rctx.input;
        if (!input->ended() && std::is_integral_v<typename Ctx::value_type>) {
            const std::uint32_t c = detail::code_of(input->current());
            if (c == 0x0D || c == 0x0A) {
                rctx.next();
                if (c == 0x0D && !input->ended() &&
                    detail::code_of(input->current()) == 0x0A) {
                    rctx.next();
                }
                return MatchStatus::match;
            }
        }
        rec_record_char_failure(*rctx.input, '\n');
        return MatchStatus::fail;
    } else if constexpr (std::is_same_v<Clean, eps_t>) {
        return MatchStatus::match;
    } else if constexpr (rec_is_lit_v<Clean>) {
        if (rec_match_lit(rctx, e.text)) {
            return MatchStatus::match;
        }
        rec_record_literal_failure(*rctx.input, e.text);
        return MatchStatus::fail;
    } else if constexpr (rec_is_tok_lit_v<Clean>) {
        const std::size_t start = rctx.position();
        if (rec_match_lit(rctx, e.text)) {
            if constexpr (Build) {
                rctx.table->push_leaf(start, rctx.position());
            }
            return MatchStatus::match;
        }
        rec_record_literal_failure(*rctx.input, e.text);
        return MatchStatus::fail;
    } else if constexpr (rec_is_tok_v<Clean>) {
        const std::size_t start = rctx.position();
        if (rec_match_scalar(rctx, e.inner)) {
            if constexpr (Build) {
                rctx.table->push_leaf(start, rctx.position());
            }
            return MatchStatus::match;
        }
        rec_record_scalar_failure(*rctx.input, e.inner);
        return MatchStatus::fail;
    } else if constexpr (rec_is_matcher_v<Clean>) {
        const std::size_t start = rctx.position();
        std::optional<Span> consumed = e.f(*rctx.input, Span{start, start});
        if (!consumed.has_value()) {
            return MatchStatus::fail;
        }
        const std::size_t end = consumed->end;
        if (end < start || end > rctx.input->input_size()) {
            throw std::logic_error{"peglib: matcher(...) returned a span outside input"};
        }
        rctx.set_position(end);
        if constexpr (Build) {
            rctx.table->push_leaf(start, end);
        }
        return MatchStatus::match;
    } else {
        static_assert(ScalarLeafExpr<Clean>, "peglib: unhandled leaf in recognize_leaf_expr");
        if (rec_match_scalar(rctx, e)) {
            return MatchStatus::match;
        }
        rec_record_scalar_failure(*rctx.input, e);
        return MatchStatus::fail;
    }
}

} // namespace peg::detail::rec
