// Repetition (star/plus/times) and optional recognition following expr.h's
// repeat_parse protocol, including rep scope floor advancement and BodyItem
// repetition/optional and per-iteration group headers.
#pragma once

#include "peglib/recognizer_sequence.h"

#include <cassert>
#include <cstddef>
#include <cstdint>

namespace peg::detail::rec
{

// IsOpt selects optional BodyItem encoding and disables iteration_matched
// floor advances and joint skip (bounded scope, same as repeat_parse 0..1).
template<class G, bool Skip, bool Build, bool IsOpt, class Kid, class Ctx>
MatchStatus recognize_repeat_loop(peg::RecognizerContext<Ctx>& rctx,
                                  const Kid& kid,
                                  std::size_t min_rep,
                                  std::int64_t max_rep)
{
    const bool unbounded = max_rep < 0;
    const auto entry_mark = rctx.mark();
    rctx.open_scope(unbounded ? ScopeKind::rep : ScopeKind::bounded);
    ScopeDepthGuard scope_guard{*rctx.table};

    std::uint32_t header_rel = 0;
    if constexpr (Build) {
        if constexpr (IsOpt) {
            header_rel = rctx.table->push_body(BodyItem::optional(false, 0, 0));
        } else {
            header_rel = rctx.table->push_body(BodyItem::repetition(0, 0, 0));
        }
    }

    std::size_t count = 0;
    bool exited_via_failure = false;
    std::size_t last_success_pos = entry_mark.input_position;
    constexpr bool var_inner = body_item_shape_v<Kid> == BodyItemShapeKind::variable;

    while (true) {
        if (max_rep >= 0 && count >= static_cast<std::size_t>(max_rep)) {
            break;
        }
        if constexpr (Skip) {
            if (count > 0) {
                run_joint_skipper(*rctx.input);
            }
        }
        const std::size_t iter_input_pos = rctx.position();
        // Mark taken before this iteration's group header so a failed or
        // aborted iteration removes its group header and partial items.
        const auto iter_mark = rctx.mark();
        std::uint32_t group_rel = 0;
        if constexpr (Build && !IsOpt) {
            if constexpr (var_inner) {
                group_rel = rctx.table->push_body(BodyItem::group(0, 0));
            }
        }

        const MatchStatus st = recognize_expr<G, Skip, Build>(rctx, kid);
        if (st != MatchStatus::match) {
            rctx.rewind(iter_mark);
            if (st == MatchStatus::abort) {
                rctx.rewind(entry_mark);
                scope_guard.release();
                return MatchStatus::abort;
            }
            exited_via_failure = true;
            break;
        }

        ++count;
        last_success_pos = rctx.position();
        assert(rctx.table->scope_depth() == entry_mark.scope_depth + 1);
        if (unbounded) {
            rctx.iteration_matched(last_success_pos);
        }
        if constexpr (Build && !IsOpt) {
            if constexpr (var_inner) {
                const std::uint32_t inner_begin = group_rel + 1;
                const std::uint32_t inner_end = rctx.table->body_item_count();
                rctx.table->set_scratch_item(group_rel, BodyItem::group(inner_begin, inner_end));
            }
        }
        if (rctx.position() == iter_input_pos) {
            break; // no progress (after ++count / iteration_matched, as legacy)
        }
    }

    if (count < min_rep) {
        // Insufficient minimum is an ordinary Fail (commit/alt apply cut).
        rctx.rewind(entry_mark);
        scope_guard.release();
        return MatchStatus::fail;
    }
    if (exited_via_failure) {
        rctx.set_position(last_success_pos);
    }
    if constexpr (Build) {
        const std::uint32_t range_begin = header_rel + 1;
        const std::uint32_t range_end = rctx.table->body_item_count();
        if constexpr (IsOpt) {
            rctx.table->set_scratch_item(header_rel,
                                         BodyItem::optional(count != 0, range_begin, range_end));
        } else {
            rctx.table->set_scratch_item(header_rel,
                                         BodyItem::repetition(count, range_begin, range_end));
        }
    }
    rctx.close_scope();
    scope_guard.release();
    return MatchStatus::match;
}

template<class G, bool Skip, bool Build, StarExpr E, class Ctx>
MatchStatus recognize_star_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_repeat_loop<G, Skip, Build, false>(rctx, e.kid, 0, -1);
}

template<class G, bool Skip, bool Build, PlusExpr E, class Ctx>
MatchStatus recognize_plus_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_repeat_loop<G, Skip, Build, false>(rctx, e.kid, 1, -1);
}

template<class G, bool Skip, bool Build, TimesExpr E, class Ctx>
MatchStatus recognize_times_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_repeat_loop<G, Skip, Build, false>(
        rctx, e.kid, e.n, static_cast<std::int64_t>(e.n));
}

template<class G, bool Skip, bool Build, OptExpr E, class Ctx>
MatchStatus recognize_opt_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_repeat_loop<G, Skip, Build, true>(rctx, e.kid, 0, 1);
}

} // namespace peg::detail::rec
