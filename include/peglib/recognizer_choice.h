// Alternation recognition: generic ordered branches, 8-bit character FIRST
// dispatch table (RecChoicePlan), non-table single-pass FIRST skip and shared
// rule-prefix factoring (RecPrefixPlan). ForceGeneric runs pure ordered branches
// with no FIRST skips to prove plan acceleration is observationally equivalent.
#pragma once

#include "peglib/choice_plan.h"
#include "peglib/recognizer_repeat.h"

#include <cstddef>

namespace peg::detail::rec
{

template<class G, bool Build, class Ctx, AltExpr E>
MatchStatus alt_branches(peg::RecognizerContext<Ctx>& rctx,
                         const E& e,
                         std::size_t first_branch,
                         std::size_t last_branch,
                         bool use_first_skip,
                         std::uint32_t header_rel,
                         const RecognitionTable::Mark& entry_mark,
                         const RecognitionTable::Mark& branch_mark)
{
    MatchStatus status = MatchStatus::fail;
    bool finished = false;
    std::size_t index = 0;
    e.map_children([&](const auto&... branches) {
        auto step = [&](const auto& b) {
            const std::size_t i = index++;
            if (finished || i < first_branch || i >= last_branch) {
                return;
            }
            using B = rec_clean_t<decltype(b)>;
            if (use_first_skip) {
                if constexpr (RecStaticInfo<G, B>::dispatchable) {
                    if (!RecStaticInfo<G, B>::matches(*rctx.input, b)) {
                        return;
                    }
                }
            }
            const MatchStatus st = recognize_expr<G, Build>(rctx, b);
            if (st == MatchStatus::match) {
                if constexpr (Build) {
                    rctx.table->set_scratch_item(
                        header_rel, BodyItem::choice(i, rctx.table->body_item_count()));
                }
                rctx.close_scope();
                status = MatchStatus::match;
                finished = true;
            } else if (st == MatchStatus::abort) {
                rctx.rewind(entry_mark);
                status = MatchStatus::abort;
                finished = true;
            } else {
                if (rctx.table->cut_here()) {
                    rctx.rewind(entry_mark);
                    status = MatchStatus::abort;
                    finished = true;
                } else {
                    rctx.rewind(branch_mark);
                }
            }
        };
        (step(branches), ...);
    });
    if (!finished) {
        rctx.rewind(entry_mark);
        status = MatchStatus::fail;
    }
    return status;
}

template<class G, bool Build, class Ctx, class B>
MatchStatus run_branch_tail(peg::RecognizerContext<Ctx>& rctx,
                            const B& b,
                            const RecognitionTable::Mark& tail_mark)
{
    MatchStatus tstatus = MatchStatus::match;
    if constexpr (RuleRefExpr<B>) {
        tstatus = MatchStatus::match;
    } else {
        std::size_t k = 0;
        b.map_children([&](const auto&... kids) {
            auto step = [&](const auto& kid) {
                const std::size_t j = k++;
                if (j == 0 || tstatus != MatchStatus::match) {
                    return;
                }
                tstatus = recognize_expr<G, Build>(rctx, kid);
            };
            (step(kids), ...);
        });
    }

    if (tstatus == MatchStatus::match) {
        return MatchStatus::match;
    }
    if (tstatus == MatchStatus::abort) {
        return MatchStatus::abort;
    }
    if (rctx.table->cut_here()) {
        return MatchStatus::abort;
    }
    rctx.rewind(tail_mark);
    return MatchStatus::fail;
}

template<class G, bool Build, AltExpr E, class Ctx>
MatchStatus alt_factored(peg::RecognizerContext<Ctx>& rctx,
                         const E& e,
                         std::uint32_t header_rel,
                         const RecognitionTable::Mark& entry_mark,
                         const RecognitionTable::Mark& branch_mark)
{
    using PrefixPlan = RecPrefixPlan<G, E>;
    using PrefixTag = typename PrefixPlan::PrefixTag;
    constexpr std::size_t count = PrefixPlan::count;
    static_assert(count >= 2, "peglib: factored alt requires at least two shared branches");

    const MatchStatus pm = recognize_rule<G, PrefixTag, Build>(rctx);
    if (pm == MatchStatus::abort) {
        rctx.rewind(entry_mark);
        return MatchStatus::abort;
    }
    if (pm != MatchStatus::match) {
        if (rctx.table->cut_here()) {
            rctx.rewind(entry_mark);
            return MatchStatus::abort;
        }
        rctx.rewind(branch_mark);
        return alt_branches<G, Build>(
            rctx, e, count, E::arity, true, header_rel, entry_mark, branch_mark);
    }

    const auto tail_mark = rctx.mark();
    MatchStatus status = MatchStatus::fail;
    bool done = false;
    std::size_t index = 0;
    e.map_children([&](const auto&... branches) {
        auto step = [&](const auto& b) {
            const std::size_t i = index++;
            if (done || i >= count) {
                return;
            }
            const MatchStatus t = run_branch_tail<G, Build>(rctx, b, tail_mark);
            if (t == MatchStatus::match) {
                if constexpr (Build) {
                    rctx.table->set_scratch_item(
                        header_rel, BodyItem::choice(i, rctx.table->body_item_count()));
                }
                rctx.close_scope();
                status = MatchStatus::match;
                done = true;
            } else if (t == MatchStatus::abort) {
                rctx.rewind(entry_mark);
                status = MatchStatus::abort;
                done = true;
            }
        };
        (step(branches), ...);
    });

    if (!done) {
        rctx.rewind(branch_mark);
        status = alt_branches<G, Build>(
            rctx, e, count, E::arity, true, header_rel, entry_mark, branch_mark);
    }
    return status;
}

template<class G, bool Build, bool ForceGeneric = false, AltExpr E, class Ctx>
MatchStatus recognize_alt_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    const auto entry_mark = rctx.mark();
    ScopeDepthGuard scope_guard{*rctx.table};
    rctx.open_scope(ScopeKind::alt);
    std::uint32_t header_rel = 0;
    if constexpr (Build) {
        header_rel = rctx.table->push_body(BodyItem::choice(0, 0));
    }
    const auto branch_mark = rctx.mark();

    MatchStatus status = MatchStatus::fail;
    if constexpr (ForceGeneric || rec_has_diagnostics<Ctx>()) {
        // Ordered branch evaluation without FIRST pruning/factoring is what
        // preserves legacy furthest-failure summaries and first-item order.
        status = alt_branches<G, Build>(
            rctx, e, 0, E::arity, false, header_rel, entry_mark, branch_mark);
    } else {
        if constexpr (RecPrefixPlan<G, E>::enabled) {
            status = alt_factored<G, Build>(rctx, e, header_rel, entry_mark, branch_mark);
        } else {
            using Plan = RecChoicePlan<G, E, Ctx>;
            if constexpr (Plan::table_mode) {
                static const Plan plan{e};
                const RecChoiceEntry ce = plan.choose(*rctx.input);
                if (ce.result == RecChoiceResult::no_match) {
                    rctx.rewind(entry_mark);
                    status = MatchStatus::fail;
                } else if (ce.result == RecChoiceResult::direct) {
                    status = alt_branches<G, Build>(
                        rctx, e, ce.first, ce.first + 1, true, header_rel, entry_mark, branch_mark);
                } else if (ce.result == RecChoiceResult::group) {
                    status = alt_branches<G, Build>(
                        rctx, e, ce.first, E::arity, true, header_rel, entry_mark, branch_mark);
                } else {
                    status = alt_branches<G, Build>(
                        rctx, e, 0, E::arity, true, header_rel, entry_mark, branch_mark);
                }
            } else {
                status = alt_branches<G, Build>(
                    rctx, e, 0, E::arity, true, header_rel, entry_mark, branch_mark);
            }
        }
    }

    scope_guard.release();
    return status;
}

} // namespace peg::detail::rec
