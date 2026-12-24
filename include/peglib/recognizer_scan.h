// Leaf recognition on RecognitionTable and contiguous regular-scan utilities.
// Leaves match directly through InputContext without TreeNode or diagnostics
// recording. ScopeDepthGuard is shared by container recognizers.
#pragma once

#include "peglib/rule_plan.h"

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <type_traits>

namespace peg::detail::rec
{

// Pops scopes above m_depth unless released. Safe to leave running across an
// explicit rewind(mark) that already popped back to the same scope depth.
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

// Central joint-skip hook for R3. R1 rejects skipper grammars at entry and
// checks input.has_skipper() == false, so this is a no-op in R1.
template<class Ctx>
constexpr void run_joint_skipper(Ctx& /*input*/) noexcept
{}

template<class Ctx>
constexpr auto rec_contiguous_ptr(Ctx& input) noexcept
{
    if constexpr (requires { input.contiguous_data(); }) {
        return input.contiguous_data();
    } else {
        return static_cast<const typename Ctx::value_type*>(nullptr);
    }
}

// ---------------------------------------------------------------------------
// Single-element scalar leaf matching (exact predicate, advances on match)
// ---------------------------------------------------------------------------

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
    }
    rctx.next();
    return true;
}

// Matches lit text starting at current position. Never moves input on failure;
// on full match moves input and table position to the end together.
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

// ---------------------------------------------------------------------------
// Regular scan plan and pure pointer scanner (no BodyItems, cut, or scopes)
// ---------------------------------------------------------------------------

namespace regular_detail
{

template<class A>
constexpr bool leaf_in_regular_set(std::type_identity<A>)
{
    return rec_is_ch_v<A> || rec_is_rng_v<A> || rec_is_set_v<A> || rec_is_lit_v<A>;
}

} // namespace regular_detail

template<class E>
struct RecRegularPlan
{
    template<class X>
    static constexpr bool run(std::type_identity<X>)
    {
        return regular_detail::leaf_in_regular_set(std::type_identity<X>{});
    }
    template<class F>
    static constexpr bool run(std::type_identity<pred_t<F>>)
    {
        return rec_pred_first_known<F>();
    }
    template<bool S, class... A>
    static constexpr bool run(std::type_identity<seq<S, A...>>)
    {
        return (run(std::type_identity<A>{}) && ...);
    }
    template<class... A>
    static constexpr bool run(std::type_identity<alt<A...>>)
    {
        return (run(std::type_identity<A>{}) && ...);
    }
    template<bool S, class A>
    static constexpr bool run(std::type_identity<star<S, A>>)
    {
        return run(std::type_identity<A>{});
    }
    template<bool S, class A>
    static constexpr bool run(std::type_identity<plus<S, A>>)
    {
        return run(std::type_identity<A>{});
    }
    template<bool S, class A>
    static constexpr bool run(std::type_identity<times<S, A>>)
    {
        return run(std::type_identity<A>{});
    }
    template<bool S, class A>
    static constexpr bool run(std::type_identity<opt<S, A>>)
    {
        return run(std::type_identity<A>{});
    }
};

template<class E>
consteval bool rec_regular_scan()
{
    return RecRegularPlan<rec_clean_t<E>>::run(std::type_identity<rec_clean_t<E>>{});
}

template<class E>
inline constexpr bool rec_regular_scan_v = rec_regular_scan<E>();

template<class A, class Elem>
constexpr bool regular_repeat_scan(const A& kid,
                                   const Elem* data,
                                   std::size_t size,
                                   std::size_t& position,
                                   std::size_t min_rep,
                                   std::int64_t max_rep);

// Pure pointer runner: static overloads on unbound AST values. Call through
// RegularScanner<E>::run or RegularScanRunner::run.
struct RegularScanRunner
{
    template<class V, class Elem>
    static constexpr bool
    run(const ch<V>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        if (position >= size || !detail::elem_eq(data[position], e.v)) {
            return false;
        }
        ++position;
        return true;
    }

    template<class V, class Elem>
    static constexpr bool
    run(const rng_t<V>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        if (position >= size || !detail::elem_le(e.lo, data[position]) ||
            !detail::elem_le(data[position], e.hi)) {
            return false;
        }
        ++position;
        return true;
    }

    template<std::size_t N, class Elem>
    static constexpr bool
    run(const set_t<N>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        if (position >= size) {
            return false;
        }
        for (char c : e.chars) {
            if (detail::elem_eq(data[position], c)) {
                ++position;
                return true;
            }
        }
        return false;
    }

    template<class F, class Elem>
    static constexpr bool
    run(const pred_t<F>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        if (position >= size || !e.f(data[position])) {
            return false;
        }
        ++position;
        return true;
    }

    template<std::size_t N, class Elem>
    static constexpr bool
    run(const lit_t<N>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        const std::size_t start = position;
        for (char c : e.text) {
            if (position == size || !detail::elem_eq(data[position], c)) {
                position = start;
                return false;
            }
            ++position;
        }
        return true;
    }

    template<bool S, class... A, class Elem>
    static constexpr bool
    run(const seq<S, A...>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        const std::size_t start = position;
        bool ok = true;
        e.map_children([&](const auto&... kids) {
            auto step = [&](const auto& kid) {
                if (!ok) {
                    return;
                }
                if (!RegularScanRunner::run(kid, data, size, position)) {
                    ok = false;
                }
            };
            (step(kids), ...);
        });
        if (!ok) {
            position = start;
        }
        return ok;
    }

    template<class... A, class Elem>
    static constexpr bool
    run(const alt<A...>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        const std::size_t start = position;
        bool ok = false;
        e.map_children([&](const auto&... branches) {
            auto step = [&](const auto& b) {
                if (ok) {
                    return;
                }
                position = start;
                if (RegularScanRunner::run(b, data, size, position)) {
                    ok = true;
                }
            };
            (step(branches), ...);
        });
        if (!ok) {
            position = start;
        }
        return ok;
    }

    template<bool S, class A, class Elem>
    static constexpr bool
    run(const star<S, A>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        return regular_repeat_scan(e.kid, data, size, position, 0, -1);
    }
    template<bool S, class A, class Elem>
    static constexpr bool
    run(const plus<S, A>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        return regular_repeat_scan(e.kid, data, size, position, 1, -1);
    }
    template<bool S, class A, class Elem>
    static constexpr bool
    run(const times<S, A>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        return regular_repeat_scan(
            e.kid, data, size, position, e.n, static_cast<std::int64_t>(e.n));
    }
    template<bool S, class A, class Elem>
    static constexpr bool
    run(const opt<S, A>& e, const Elem* data, std::size_t size, std::size_t& position)
    {
        return regular_repeat_scan(e.kid, data, size, position, 0, 1);
    }
};

template<class A, class Elem>
constexpr bool regular_repeat_scan(const A& kid,
                                   const Elem* data,
                                   std::size_t size,
                                   std::size_t& position,
                                   std::size_t min_rep,
                                   std::int64_t max_rep)
{
    const std::size_t initial = position;
    std::size_t last_success = initial;
    std::size_t count = 0;
    bool failed = false;
    while (max_rep < 0 || count < static_cast<std::size_t>(max_rep)) {
        const std::size_t before = position;
        if (!RegularScanRunner::run(kid, data, size, position)) {
            failed = true;
            break;
        }
        ++count;
        last_success = position;
        if (position == before) {
            break;
        }
    }
    if (count < min_rep) {
        position = initial;
        return false;
    }
    if (failed) {
        position = last_success;
    }
    return true;
}

template<class E>
struct RegularScanner
{
    template<class Element>
    static constexpr bool
    run(const E& e, const Element* data, std::size_t size, std::size_t& position)
    {
        static_assert(rec_regular_scan<E>(), "peglib: RegularScanner on non-regular expr");
        return RegularScanRunner::run(e, data, size, position);
    }
};

// ---------------------------------------------------------------------------
// Leaf recognition
// ---------------------------------------------------------------------------

template<class G, bool Skip, bool Build, LeafExpr E, class Ctx>
MatchStatus recognize_leaf_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    using Clean = rec_clean_t<E>;
    if constexpr (CutExpr<Clean>) {
        rctx.cut();
        return MatchStatus::match;
    } else if constexpr (std::is_same_v<Clean, eof_t>) {
        return rctx.input->ended() ? MatchStatus::match : MatchStatus::fail;
    } else if constexpr (std::is_same_v<Clean, eol_t>) {
        auto* const input = rctx.input;
        if (input->ended()) {
            return MatchStatus::fail;
        }
        if constexpr (std::is_integral_v<typename Ctx::value_type>) {
            const std::uint32_t c = detail::code_of(input->current());
            if (c != 0x0D && c != 0x0A) {
                return MatchStatus::fail;
            }
            rctx.next();
            if (c == 0x0D && !input->ended() && detail::code_of(input->current()) == 0x0A) {
                rctx.next();
            }
            return MatchStatus::match;
        } else {
            return MatchStatus::fail;
        }
    } else if constexpr (std::is_same_v<Clean, eps_t>) {
        return MatchStatus::match;
    } else if constexpr (rec_is_lit_v<Clean>) {
        return rec_match_lit(rctx, e.text) ? MatchStatus::match : MatchStatus::fail;
    } else if constexpr (rec_is_tok_lit_v<Clean>) {
        const std::size_t start = rctx.position();
        if (rec_match_lit(rctx, e.text)) {
            if constexpr (Build) {
                rctx.table->push_leaf(start, rctx.position());
            }
            return MatchStatus::match;
        } else {
            return MatchStatus::fail;
        }
    } else if constexpr (rec_is_tok_v<Clean>) {
        const std::size_t start = rctx.position();
        if (rec_match_scalar(rctx, e.inner)) {
            if constexpr (Build) {
                rctx.table->push_leaf(start, rctx.position());
            }
            return MatchStatus::match;
        } else {
            return MatchStatus::fail;
        }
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
        return rec_match_scalar(rctx, e) ? MatchStatus::match : MatchStatus::fail;
    }
}

} // namespace peg::detail::rec
