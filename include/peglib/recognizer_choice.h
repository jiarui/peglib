// Alternation recognition: generic ordered branches, FIRST dispatch (8-bit
// character table via RecChoicePlan; single-pass FIRST skip for other keys),
// plus shared rule-prefix factoring via RecPrefixPlan. force_generic=true runs
// pure sequential branches with no FIRST skips, used by tests to prove plan
// acceleration is observationally equivalent.
#pragma once

#include "peglib/choice_plan.h"
#include "peglib/recognizer_repeat.h"

#include <cstddef>

namespace peg::detail::rec
{

// Runs branches [first_branch, last_branch) inside an already-open alt scope.
// Precondition: choice placeholder header already pushed when Build, marks
// entry_mark (before scope+header) and branch_mark (after scope+header) taken.
// Postcondition: finishes the alt completely -- on match patches choice header
// and pops alt scope; on fail/abort rewinds to entry_mark (popping alt scope and
// header). Returns the final MatchStatus.
template<class G, bool Skip, bool Build, class Ctx, AltExpr E>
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
            const MatchStatus st = recognize_expr<G, Skip, Build>(rctx, b);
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

// Tail of one shared-prefix branch after PrefixTag already matched. On match
// leaves position and scratch at tail end; on ordinary fail (without cut)
// rewinds to tail_mark and returns fail; on abort or fail with cut returns abort.
template<class G, bool Skip, bool Build, class Ctx, class B>
MatchStatus run_branch_tail(peg::RecognizerContext<Ctx>& rctx,
                            const B& b,
                            const RecognitionTable::Mark& tail_mark)
{
    MatchStatus tstatus = MatchStatus::match;
    if constexpr (RuleRefExpr<B>) {
        tstatus = MatchStatus::match; // bare rule_ref<P> branch: no tail
    } else {
        std::size_t k = 0;
        b.map_children([&](const auto&... kids) {
            auto step = [&](const auto& kid) {
                const std::size_t j = k++;
                if (j == 0 || tstatus != MatchStatus::match) {
                    return;
                }
                if constexpr (Skip) {
                    run_joint_skipper(*rctx.input);
                }
                tstatus = recognize_expr<G, Skip, Build>(rctx, kid);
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

template<class G, bool Skip, bool Build, AltExpr E, class Ctx>
MatchStatus alt_factored(peg::RecognizerContext<Ctx>& rctx,
                         const E& e,
                         std::uint32_t header_rel,
                         const RecognitionTable::Mark& entry_mark,
                         const RecognitionTable::Mark& branch_mark)
{
    using PrefixPlan = RecPrefixPlan<G, E, Skip>;
    using PrefixTag = typename PrefixPlan::PrefixTag;
    constexpr std::size_t count = PrefixPlan::count;
    static_assert(count >= 2, "peglib: factored alt requires at least two shared branches");

    const RuleMatch pm = recognize_rule<G, PrefixTag, Skip, Build>(rctx);
    if (pm.status == MatchStatus::abort) {
        rctx.rewind(entry_mark);
        return MatchStatus::abort;
    }
    if (pm.status != MatchStatus::match) {
        if (rctx.table->cut_here()) {
            rctx.rewind(entry_mark);
            return MatchStatus::abort;
        }
        rctx.rewind(branch_mark);
        return alt_branches<G, Skip, Build>(
            rctx, e, count, E::arity, true, header_rel, entry_mark, branch_mark);
    }

    // Prefix matched: its child item (if Build) is already in scratch right
    // after the choice header and belongs to whichever shared branch wins.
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
            const MatchStatus t = run_branch_tail<G, Skip, Build>(rctx, b, tail_mark);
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
        // All shared tails failed ordinarily: drop the prefix items (rewind to
        // branch_mark, keeping choice header and alt scope) and try the rest.
        rctx.rewind(branch_mark);
        status = alt_branches<G, Skip, Build>(
            rctx, e, count, E::arity, true, header_rel, entry_mark, branch_mark);
    }
    return status;
}

template<class G, bool Skip, bool Build, AltExpr E, class Ctx>
MatchStatus
recognize_alt_expr(peg::RecognizerContext<Ctx>& rctx, const E& e, bool force_generic = false)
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
    if (force_generic) {
        status = alt_branches<G, Skip, Build>(
            rctx, e, 0, E::arity, false, header_rel, entry_mark, branch_mark);
    } else {
        if constexpr (RecPrefixPlan<G, E, Skip>::enabled) {
            status = alt_factored<G, Skip, Build>(rctx, e, header_rel, entry_mark, branch_mark);
        } else {
            using Plan = RecChoicePlan<G, E, Ctx>;
            if constexpr (Plan::table_mode) {
                static const Plan plan{e};
                const RecChoiceEntry ce = plan.choose(*rctx.input);
                if (ce.result == RecChoiceResult::no_match) {
                    rctx.rewind(entry_mark);
                    status = MatchStatus::fail;
                } else if (ce.result == RecChoiceResult::direct) {
                    status = alt_branches<G, Skip, Build>(
                        rctx, e, ce.first, ce.first + 1, true, header_rel, entry_mark, branch_mark);
                } else if (ce.result == RecChoiceResult::group) {
                    status = alt_branches<G, Skip, Build>(
                        rctx, e, ce.first, E::arity, true, header_rel, entry_mark, branch_mark);
                } else {
                    status = alt_branches<G, Skip, Build>(
                        rctx, e, 0, E::arity, true, header_rel, entry_mark, branch_mark);
                }
            } else {
                // Non-table keys (token_id, wide elements, mixed/unknown kinds):
                // one ordered FIRST-skipping pass avoids classifying all branches
                // and then scanning them a second time in alt_branches, and keeps
                // no static AST copy for these alt nodes.
                status = alt_branches<G, Skip, Build>(
                    rctx, e, 0, E::arity, true, header_rel, entry_mark, branch_mark);
            }
        }
    }

    // Every planned branch path above closed alt scope or rewound to entry_mark.
    scope_guard.release();
    return status;
}

} // namespace peg::detail::rec
