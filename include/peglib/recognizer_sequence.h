// Sequence, predicates, lexeme, commit and attempt recognition.
// All combinators restore input, table position and innermost scratch on
// fail/abort, and never let scopes leak to their caller.
#pragma once

#include "peglib/recognizer_scan.h"

#include <cstddef>

namespace peg::detail::rec
{

template<class G, bool Skip, bool Build, SeqExpr E, class Ctx>
MatchStatus recognize_seq_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    const auto entry_mark = rctx.mark();
    MatchStatus status = MatchStatus::match;
    std::size_t index = 0;
    e.map_children([&](const auto&... kids) {
        auto step = [&](const auto& kid) {
            const std::size_t i = index++;
            if (status != MatchStatus::match) {
                return;
            }
            if constexpr (Skip) {
                if (i > 0) {
                    run_joint_skipper(*rctx.input);
                }
            }
            status = recognize_expr<G, Skip, Build>(rctx, kid);
            if (status != MatchStatus::match) {
                rctx.rewind(entry_mark);
            }
        };
        (step(kids), ...);
    });
    return status;
}

template<class G, bool Skip, bool Build, bool Negate, class Kid, class Ctx>
MatchStatus recognize_predicate(peg::RecognizerContext<Ctx>& rctx, const Kid& kid)
{
    const auto entry_mark = rctx.mark();
    ScopeDepthGuard scope_guard{*rctx.table};
    rctx.open_scope(ScopeKind::pred);
    const MatchStatus inner = recognize_expr<G, Skip, Build>(rctx, kid);
    // Predicates rewind input and discard all inner scratch BodyItems whatever
    // the result; inner abort still propagates unchanged.
    rctx.rewind(entry_mark);
    scope_guard.release();
    if (inner == MatchStatus::abort) {
        return MatchStatus::abort;
    }
    if constexpr (Negate) {
        return inner == MatchStatus::match ? MatchStatus::fail : MatchStatus::match;
    } else {
        return inner == MatchStatus::match ? MatchStatus::match : MatchStatus::fail;
    }
}

template<class G, bool Skip, bool Build, NotExpr E, class Ctx>
MatchStatus recognize_not_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_predicate<G, Skip, Build, true>(rctx, e.kid);
}

template<class G, bool Skip, bool Build, AndExpr E, class Ctx>
MatchStatus recognize_and_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_predicate<G, Skip, Build, false>(rctx, e.kid);
}

template<class G, bool Skip, bool Build, LexemeExpr E, class Ctx>
MatchStatus recognize_lexeme_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_expr<G, false, Build>(rctx, e.kid);
}

template<class G, bool Skip, bool Build, CommitExpr E, class Ctx>
MatchStatus recognize_commit_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    const auto entry_mark = rctx.mark();
    ScopeDepthGuard scope_guard{*rctx.table};
    rctx.open_scope(ScopeKind::commit);
    MatchStatus status = recognize_expr<G, Skip, Build>(rctx, e.kid);
    if (status == MatchStatus::match) {
        // A successful commit drops its own cut flag for its caller.
        rctx.close_scope();
        scope_guard.release();
        return MatchStatus::match;
    }
    // Check cut_active() while commit scope is still on the stack.
    if (status == MatchStatus::fail && rctx.table->cut_active()) {
        status = MatchStatus::abort;
    }
    rctx.rewind(entry_mark);
    scope_guard.release();
    return status;
}

template<class G, bool Skip, bool Build, AttemptExpr E, class Ctx>
MatchStatus recognize_attempt_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    const auto entry_mark = rctx.mark();
    ScopeDepthGuard scope_guard{*rctx.table};
    rctx.open_scope(ScopeKind::attempt);
    const MatchStatus status = recognize_expr<G, Skip, Build>(rctx, e.kid);
    if (status == MatchStatus::match) {
        rctx.close_scope();
        scope_guard.release();
        return MatchStatus::match;
    }
    // attempt is the only explicit Abort -> Fail downgrade.
    rctx.rewind(entry_mark);
    scope_guard.release();
    return MatchStatus::fail;
}

} // namespace peg::detail::rec
