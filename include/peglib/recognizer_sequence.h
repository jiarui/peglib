// Sequence, predicates, commit and attempt recognition. All combinators restore
// input, table position, scratch and scopes on fail/abort.
#pragma once

#include "peglib/recognizer_scan.h"

#include <cstddef>

namespace peg::detail::rec
{

template<class Ctx>
struct QuietFailureGuard
{
    Ctx* input;

    explicit QuietFailureGuard(Ctx* in) : input{in}
    {
        if constexpr (requires { input->quiet_failures(); }) {
            input->quiet_failures();
        }
    }
    QuietFailureGuard(const QuietFailureGuard&) = delete;
    QuietFailureGuard& operator=(const QuietFailureGuard&) = delete;

    ~QuietFailureGuard()
    {
        if constexpr (requires { input->unquiet_failures(); }) {
            input->unquiet_failures();
        }
    }
};

template<class G, bool Build, SeqExpr E, class Ctx>
MatchStatus recognize_seq_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    const auto entry_mark = rctx.mark();
    MatchStatus status = MatchStatus::match;
    e.map_children([&](const auto&... kids) {
        auto step = [&](const auto& kid) {
            if (status != MatchStatus::match) {
                return;
            }
            status = recognize_expr<G, Build>(rctx, kid);
            if (status != MatchStatus::match) {
                rctx.rewind(entry_mark);
            }
        };
        (step(kids), ...);
    });
    return status;
}

template<class G, bool Build, bool Negate, class Kid, class Ctx>
MatchStatus recognize_predicate(peg::RecognizerContext<Ctx>& rctx, const Kid& kid)
{
    const auto entry_mark = rctx.mark();
    ScopeDepthGuard scope_guard{*rctx.table};
    rctx.open_scope(ScopeKind::pred);
    MatchStatus inner = MatchStatus::fail;
    if constexpr (Negate) {
        {
            QuietFailureGuard<Ctx> quiet{rctx.input};
            inner = recognize_expr<G, Build>(rctx, kid);
        }
    } else {
        inner = recognize_expr<G, Build>(rctx, kid);
    }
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

template<class G, bool Build, NotExpr E, class Ctx>
MatchStatus recognize_not_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_predicate<G, Build, true>(rctx, e.kid);
}

template<class G, bool Build, AndExpr E, class Ctx>
MatchStatus recognize_and_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    return recognize_predicate<G, Build, false>(rctx, e.kid);
}

template<class G, bool Build, CommitExpr E, class Ctx>
MatchStatus recognize_commit_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    const auto entry_mark = rctx.mark();
    ScopeDepthGuard scope_guard{*rctx.table};
    rctx.open_scope(ScopeKind::commit);
    MatchStatus status = recognize_expr<G, Build>(rctx, e.kid);
    if (status == MatchStatus::match) {
        rctx.close_scope();
        scope_guard.release();
        return MatchStatus::match;
    }
    if (status == MatchStatus::fail && rctx.table->cut_active()) {
        status = MatchStatus::abort;
    }
    rctx.rewind(entry_mark);
    scope_guard.release();
    return status;
}

template<class G, bool Build, AttemptExpr E, class Ctx>
MatchStatus recognize_attempt_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    const auto entry_mark = rctx.mark();
    ScopeDepthGuard scope_guard{*rctx.table};
    rctx.open_scope(ScopeKind::attempt);
    const MatchStatus status = recognize_expr<G, Build>(rctx, e.kid);
    if (status == MatchStatus::match) {
        rctx.close_scope();
        scope_guard.release();
        return MatchStatus::match;
    }
    rctx.rewind(entry_mark);
    scope_guard.release();
    return MatchStatus::fail;
}

} // namespace peg::detail::rec
