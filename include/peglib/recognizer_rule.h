// Rule recognition, memo lookup/publish, versioned Warth left-recursion growth,
// rule diagnostic summaries and top-level recognition into a RecognitionTable.
#pragma once

#include "peglib/recognizer_choice.h"
#include "peglib/static_effects.h"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <string_view>
#include <type_traits>
#include <utility>

namespace peg::detail::rec
{

struct RecFallbackWorking
{};
struct RecFallbackFrame
{
    RecFallbackWorking working;
};

template<class Ctx, class = void>
struct RecDiagTypes
{
    using frame_type = RecFallbackFrame;
    using summary_type = RecFallbackWorking;
};

template<class Ctx>
struct RecDiagTypes<Ctx, std::void_t<typename Ctx::DiagnosticFrame, typename Ctx::FailureSummary>>
{
    using frame_type = typename Ctx::DiagnosticFrame;
    using summary_type = typename Ctx::FailureSummary;
};

template<class Ctx>
struct RuleDiagGuard
{
    using frame_type = typename RecDiagTypes<Ctx>::frame_type;

    Ctx* input;
    frame_type dframe{};
    std::uint32_t saved_quiet = 0;
    bool finished = false;

    static constexpr bool supported = requires(Ctx& c, bool& b, frame_type* f) {
        { c.open_rule(b) } -> std::convertible_to<std::uint32_t>;
        c.diagnostic_push(f);
        c.diagnostic_pop(f);
        c.restore_quiet(std::uint32_t{});
    };

    explicit RuleDiagGuard(Ctx* in) : input{in}
    {
        if constexpr (supported) {
            bool quiet_call = false;
            saved_quiet = input->open_rule(quiet_call);
            input->diagnostic_push(&dframe);
        }
    }
    RuleDiagGuard(const RuleDiagGuard&) = delete;
    RuleDiagGuard& operator=(const RuleDiagGuard&) = delete;

    void finish() noexcept
    {
        if (!finished) {
            finished = true;
            if constexpr (supported) {
                input->diagnostic_pop(&dframe);
                input->restore_quiet(saved_quiet);
            }
        }
    }

    ~RuleDiagGuard() { finish(); }
};

// Closes a still-open rule frame on unwinding. Normal paths call succeed/fail
// (which close the frame) and immediately release() before any further work.
template<class Ctx>
struct RuleFrameGuard
{
    peg::RecognizerContext<Ctx>* rctx;
    EntryRef ref;
    RecognitionTable::Mark body_mark;
    bool active = true;

    RuleFrameGuard(peg::RecognizerContext<Ctx>* rc, EntryRef r, RecognitionTable::Mark m) noexcept
        : rctx{rc}, ref{r}, body_mark{m}
    {}
    RuleFrameGuard(const RuleFrameGuard&) = delete;
    RuleFrameGuard& operator=(const RuleFrameGuard&) = delete;

    void release() noexcept { active = false; }

    ~RuleFrameGuard() noexcept
    {
        if (!active) {
            return;
        }
        try {
            rctx->rewind(body_mark);
            rctx->table->fail(ref, MatchStatus::fail);
            rctx->table->set_lr_flag(ref, EntryFlags::lr_seed, false);
            rctx->table->set_lr_flag(ref, EntryFlags::lr_reentered, false);
            rctx->table->unlink_from_memo(ref);
        } catch (...) {
            std::terminate();
        }
    }
};

struct LrHeadStackGuard
{
    RecognitionTable* table;

    LrHeadStackGuard(RecognitionTable* t, std::size_t pos) : table{t}
    {
        table->push_lr_head_start(pos);
    }
    LrHeadStackGuard(const LrHeadStackGuard&) = delete;
    LrHeadStackGuard& operator=(const LrHeadStackGuard&) = delete;

    ~LrHeadStackGuard() { table->pop_lr_head_start(); }
};

// Clears lr flags on current best at scope exit (idempotent after normal end_lr_head).
// Never refreshes entry_round: an unfinished best from an unwound grow round keeps its
// older round (< this round's invalidation threshold) so stale_memo_entry evicts it.
struct LrBestFlagGuard
{
    RecognitionTable* table;
    const EntryRef* best;

    LrBestFlagGuard(RecognitionTable* t, const EntryRef* b) noexcept : table{t}, best{b} {}
    LrBestFlagGuard(const LrBestFlagGuard&) = delete;
    LrBestFlagGuard& operator=(const LrBestFlagGuard&) = delete;

    ~LrBestFlagGuard() noexcept
    {
        table->set_lr_flag(*best, EntryFlags::lr_seed, false);
        table->set_lr_flag(*best, EntryFlags::lr_reentered, false);
    }
};

template<class Ctx>
void rec_open_summary(Ctx& input, EntryRef ref)
{
    if constexpr (requires { input.rec_entry_opened(ref.value()); }) {
        input.rec_entry_opened(ref.value());
    }
}

template<class Ctx, class Summary>
void rec_publish_summary(Ctx& input, EntryRef ref, const Summary& summary)
{
    if constexpr (requires { input.rec_publish_summary(ref.value(), summary); }) {
        input.rec_publish_summary(ref.value(), summary);
    }
}

template<class Ctx>
void rec_replay_summary(Ctx& input, EntryRef ref)
{
    if constexpr (requires { input.rec_replay_summary(ref.value()); }) {
        input.rec_replay_summary(ref.value());
    }
}

template<class Ctx, class Summary>
void rec_merge_working(Ctx& input, Summary& history, Summary& working)
{
    if constexpr (requires { input.merge_failure(history, working); }) {
        input.merge_failure(history, working);
    }
    working = {};
}

template<class G, class Tag, class Ctx>
void rec_record_rule_label(Ctx& input, std::size_t pos)
{
    if constexpr (rec_has_diagnostics<Ctx>()) {
        if constexpr (Tag::template has_label<G>()) {
            const auto& lbl = Tag::template label<G>();
            const std::string_view sv = static_cast<std::string_view>(lbl);
            input.record_failure(pos,
                                 detail::Expectation{ExpectedKind::RuleLabel,
                                                     detail::Form::rule_label,
                                                     static_cast<std::uint32_t>(sv.size()),
                                                     0,
                                                     sv.data()});
        } else {
            const std::string_view sv = Tag::name;
            input.record_failure(pos,
                                 detail::Expectation{ExpectedKind::RuleName,
                                                     detail::Form::rule_name,
                                                     static_cast<std::uint32_t>(sv.size()),
                                                     0,
                                                     sv.data()});
        }
    }
}

template<class G, class Tag, bool Build, class Ctx>
MatchStatus recognize_non_lr_rule(peg::RecognizerContext<Ctx>& rctx,
                                  const rec_rule_body_t<G, Tag>& body)
{
    using Summary = typename RecDiagTypes<Ctx>::summary_type;
    Ctx& input = *rctx.input;
    RecognitionTable* const table = rctx.table;
    const RuleId rule_id = grammar_rule_id<G, Tag>();
    const std::size_t pos = rctx.position();
    const RuleLookup lk = table->lookup_or_open(rule_id, pos);

    if (!lk.owns_evaluation()) {
        if (lk.reentrant()) {
            rctx.set_position(pos);
            return MatchStatus::fail;
        }
        rec_replay_summary(input, lk.entry);
        if (lk.status == MatchStatus::match) {
            const std::size_t end = table->entry(lk.entry).source_end;
            rctx.set_position(end);
            if constexpr (Build) {
                if (table->open_rule_count() > 0) {
                    table->push_child(lk.entry);
                }
            }
        } else {
            rctx.set_position(pos);
        }
        return lk.status;
    }

    const EntryRef ref = lk.entry;
    rec_open_summary(input, ref);
    RuleDiagGuard<Ctx> diag_guard{&input};
    const auto body_mark = rctx.mark();
    RuleFrameGuard<Ctx> guard{&rctx, ref, body_mark};
    Summary history{};

    const MatchStatus st = recognize_expr<G, Build>(rctx, body);
    rec_merge_working(input, history, diag_guard.dframe.working);

    if (st == MatchStatus::match) {
        const std::size_t end = rctx.position();
        table->succeed(ref, end);
        guard.release();
        diag_guard.finish();
        rec_publish_summary(input, ref, history);
        rec_replay_summary(input, ref);
        rctx.set_position(end);
        if constexpr (Build) {
            if (table->open_rule_count() > 0) {
                table->push_child(ref);
            }
        }
        return MatchStatus::match;
    }

    const MatchStatus final_status =
        st == MatchStatus::abort ? MatchStatus::abort : MatchStatus::fail;
    rctx.rewind(body_mark);
    table->fail(ref, final_status);
    guard.release();
    rctx.set_position(pos);
    rec_record_rule_label<G, Tag>(input, pos);
    rec_merge_working(input, history, diag_guard.dframe.working);
    diag_guard.finish();
    rec_publish_summary(input, ref, history);
    rec_replay_summary(input, ref);
    return final_status;
}

template<class G, class Tag, bool Build, class Ctx>
MatchStatus recognize_lr_rule(peg::RecognizerContext<Ctx>& rctx,
                              const rec_rule_body_t<G, Tag>& body)
{
    using Summary = typename RecDiagTypes<Ctx>::summary_type;
    Ctx& input = *rctx.input;
    RecognitionTable* const table = rctx.table;
    const RuleId rule_id = grammar_rule_id<G, Tag>();
    const std::size_t pos = rctx.position();
    const RuleLookup lk = table->lookup_or_open(rule_id, pos);

    if (!lk.owns_evaluation()) {
        if (lk.reentrant()) {
            table->mark_lr_reentered(lk.entry);
            rec_replay_summary(input, lk.entry);
            rctx.set_position(pos);
            return MatchStatus::fail;
        }
        rec_replay_summary(input, lk.entry);
        if (lk.status == MatchStatus::match) {
            const std::size_t end = table->entry(lk.entry).source_end;
            rctx.set_position(end);
            if constexpr (Build) {
                if (table->open_rule_count() > 0) {
                    table->push_child(lk.entry);
                }
            }
        } else {
            rctx.set_position(pos);
        }
        return lk.status;
    }

    const EntryRef anchor = lk.entry;
    rec_open_summary(input, anchor);
    LrHeadStackGuard head_guard{table, pos};
    RuleDiagGuard<Ctx> diag_guard{&input};
    const auto body_mark = rctx.mark();
    table->mark_lr_anchor(anchor);
    Summary history{};

    EntryRef best = anchor;
    LrBestFlagGuard best_flag_guard{table, &best};
    std::size_t last_pos = pos;
    std::size_t first_end = pos;
    bool reentered = false;

    auto finish_failure = [&](EntryRef failed_ref, MatchStatus final_status) -> MatchStatus {
        rctx.set_position(pos);
        table->end_lr_head(failed_ref);
        table->set_root_ref(EntryRef::nil());
        rec_record_rule_label<G, Tag>(input, pos);
        rec_merge_working(input, history, diag_guard.dframe.working);
        diag_guard.finish();
        rec_publish_summary(input, failed_ref, history);
        rec_replay_summary(input, failed_ref);
        return final_status;
    };

    {
        RuleFrameGuard<Ctx> guard{&rctx, anchor, body_mark};
        const MatchStatus st = recognize_expr<G, Build>(rctx, body);
        rec_merge_working(input, history, diag_guard.dframe.working);

        if (st == MatchStatus::match) {
            const std::size_t end1 = rctx.position();
            table->succeed(anchor, end1);
            guard.release();
            best = anchor;
            last_pos = end1;
            first_end = end1;
            rec_publish_summary(input, anchor, history);
            reentered = has_flag(table->entry(anchor).flags, EntryFlags::lr_reentered);
            table->set_lr_flag(anchor, EntryFlags::lr_reentered, false);
            rctx.set_position(end1);
        } else {
            const MatchStatus final_status =
                st == MatchStatus::abort ? MatchStatus::abort : MatchStatus::fail;
            if (final_status == MatchStatus::abort) {
                table->note_invalidation(pos);
            }
            rctx.rewind(body_mark);
            table->fail(anchor, final_status);
            guard.release();
            return finish_failure(anchor, final_status);
        }
    }

    if (reentered && first_end > pos) {
        while (true) {
            rctx.rewind(body_mark);
            rctx.set_position(pos);
            table->note_invalidation(pos);

            const EntryRef cand = table->open_lr_candidate(rule_id, pos);
            rctx.set_position(pos);
            const auto cand_mark = rctx.mark();

            enum class RoundAction
            {
                grow,
                stop,
                abort_head
            };
            RoundAction action = RoundAction::stop;
            {
                RuleFrameGuard<Ctx> guard{&rctx, cand, cand_mark};
                diag_guard.dframe.working = {};
                const MatchStatus st = recognize_expr<G, Build>(rctx, body);
                rec_merge_working(input, history, diag_guard.dframe.working);

                if (st == MatchStatus::match) {
                    const std::size_t end_pos = rctx.position();
                    if (end_pos <= last_pos) {
                        rctx.rewind(cand_mark);
                        table->fail(cand, MatchStatus::fail);
                        guard.release();
                        rctx.set_position(pos);
                        action = RoundAction::stop;
                    } else {
                        table->succeed(cand, end_pos);
                        guard.release();
                        table->replace_memo(best, cand);
                        best = cand;
                        last_pos = end_pos;
                        rec_publish_summary(input, best, history);
                        rctx.set_position(last_pos);
                        action = RoundAction::grow;
                    }
                } else if (st == MatchStatus::abort) {
                    table->note_invalidation(pos);
                    rctx.rewind(cand_mark);
                    table->fail(cand, MatchStatus::abort);
                    guard.release();
                    table->replace_memo(best, cand);
                    best = cand;
                    last_pos = pos;
                    rctx.set_position(pos);
                    action = RoundAction::abort_head;
                } else {
                    rctx.rewind(cand_mark);
                    table->fail(cand, MatchStatus::fail);
                    guard.release();
                    rctx.set_position(pos);
                    action = RoundAction::stop;
                }
            }

            if (action == RoundAction::grow) {
                continue;
            }
            if (action == RoundAction::abort_head) {
                return finish_failure(best, MatchStatus::abort);
            }
            break;
        }
    }

    rctx.set_position(last_pos);
    table->end_lr_head(best);
    diag_guard.finish();
    rec_publish_summary(input, best, history);
    rec_replay_summary(input, best);
    if (table->open_rule_count() == 0) {
        table->set_root_ref(best);
    }
    if constexpr (Build) {
        if (table->open_rule_count() > 0) {
            table->push_child(best);
        }
    }
    return MatchStatus::match;
}

template<class G, class Tag, bool Build, class Ctx>
MatchStatus recognize_rule(peg::RecognizerContext<Ctx>& rctx)
{
    using BodyExpr = rec_rule_body_t<G, Tag>;
    if constexpr (!PegExpr<BodyExpr>) {
        static_assert(PegExpr<BodyExpr>, "peglib: RULE body must be a peg expression");
        return MatchStatus::fail;
    } else if constexpr (!detail::cut_check<BodyExpr>::value) {
        static_assert(detail::cut_check<BodyExpr>::value,
                      "peglib: cut must be inside commit(...) without crossing repetition, "
                      "optional, predicate, attempt, or a rule reference");
        return MatchStatus::fail;
    } else if constexpr (rec_may_left_recurse<G, Tag>()) {
        return recognize_lr_rule<G, Tag, Build>(rctx, rec_rule_body<G, Tag>());
    } else {
        return recognize_non_lr_rule<G, Tag, Build>(rctx, rec_rule_body<G, Tag>());
    }
}

template<class G, bool Build, class Ctx, class E>
MatchStatus recognize_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    using Clean = rec_clean_t<E>;
    static_assert(RecognizableExpr<Clean>,
                  "peglib: unsupported expression type in recognition grammar");
    if constexpr (RuleRefExpr<Clean>) {
        using Tag = typename Clean::tag;
        return recognize_rule<G, Tag, Build>(rctx);
    } else if constexpr (SeqExpr<Clean>) {
        return recognize_seq_expr<G, Build>(rctx, e);
    } else if constexpr (AltExpr<Clean>) {
        return recognize_alt_expr<G, Build>(rctx, e);
    } else if constexpr (StarExpr<Clean>) {
        return recognize_star_expr<G, Build>(rctx, e);
    } else if constexpr (PlusExpr<Clean>) {
        return recognize_plus_expr<G, Build>(rctx, e);
    } else if constexpr (TimesExpr<Clean>) {
        return recognize_times_expr<G, Build>(rctx, e);
    } else if constexpr (OptExpr<Clean>) {
        return recognize_opt_expr<G, Build>(rctx, e);
    } else if constexpr (NotExpr<Clean>) {
        return recognize_not_expr<G, Build>(rctx, e);
    } else if constexpr (AndExpr<Clean>) {
        return recognize_and_expr<G, Build>(rctx, e);
    } else if constexpr (CommitExpr<Clean>) {
        return recognize_commit_expr<G, Build>(rctx, e);
    } else if constexpr (AttemptExpr<Clean>) {
        return recognize_attempt_expr<G, Build>(rctx, e);
    } else if constexpr (LeafExpr<Clean>) {
        return recognize_leaf_expr<G, Build>(rctx, e);
    } else {
        static_assert(!sizeof(Clean*), "peglib: unreachable recognize_expr branch");
        return MatchStatus::fail;
    }
}

template<class G, class Tag, class Ctx, bool Build>
bool recognize_into_table(Ctx& input, RecognitionTable& table)
{
    if constexpr (requires { input.begin_parse(); }) {
        input.begin_parse();
    }
    if (table.entry_count() == 0) {
        if constexpr (requires { input.rec_reset_summaries(); }) {
            input.rec_reset_summaries();
        }
    }
    const std::size_t start_pos = input.mark();
    table.set_position(start_pos);
    peg::RecognizerContext<Ctx> rctx{&input, &table};

    try {
        const MatchStatus status = recognize_rule<G, Tag, Build>(rctx);
        if (status == MatchStatus::match) {
            const std::size_t end = rctx.position();
            input.reset(end);
            table.set_position(end);
            return true;
        }
        input.reset(start_pos);
        table.set_position(start_pos);
        return false;
    } catch (...) {
        table.clear();
        if constexpr (requires { input.rec_reset_summaries(); }) {
            input.rec_reset_summaries();
        }
        input.reset(start_pos);
        table.set_position(start_pos);
        throw;
    }
}

template<class G, class Ctx, bool Build>
    requires(requires { G::_peg_start; })
bool recognize_into_table(Ctx& input, RecognitionTable& table)
{
    using Tag = typename decltype(G::_peg_start)::tag;
    return recognize_into_table<G, Tag, Ctx, Build>(input, table);
}

} // namespace peg::detail::rec
