// Rule recognition, memo lookup/publish/reentry protocol, expression dispatch
// and top-level recognition entry points into a RecognitionTable.
//
// Non-LR packrat semantics:
//   - memo match hit: resume input/table at entry.source_end, push one child
//     BodyItem into an enclosing open rule frame (never copy body).
//   - memo fail/abort hit: return cached status without pushing child.
//   - evaluating reentry: non-LR seed failure -> MatchStatus::fail, leaving the
//     open frame and entry untouched so the outer rule can finish its branches
//     and publish in place. No Warth LR seed/grow in R1 (LR is an R3 decision).
#pragma once

#include "peglib/recognizer_choice.h"

#include <cstddef>
#include <exception>
#include <stdexcept>

namespace peg::detail::rec
{

// On exception unwinding, restores scratch/scope/position back to rule entry,
// publishes fail for this still-evaluating entry and unlinks it from memo so
// reusing the same table never serves an exception-interrupted answer.
template<class Ctx>
struct RuleEvalGuard
{
    Ctx* input;
    RecognitionTable* table;
    EntryRef ref;
    RecognitionTable::Mark body_mark;
    bool active = true;

    RuleEvalGuard(Ctx* input_,
                  RecognitionTable* table_,
                  EntryRef ref_,
                  RecognitionTable::Mark mark_) noexcept
        : input{input_}, table{table_}, ref{ref_}, body_mark{mark_}
    {}

    RuleEvalGuard(const RuleEvalGuard&) = delete;
    RuleEvalGuard& operator=(const RuleEvalGuard&) = delete;

    void release() noexcept { active = false; }

    ~RuleEvalGuard() noexcept
    {
        if (!active) {
            return;
        }
        try {
            table->rewind(body_mark);
            input->reset(body_mark.input_position);
            table->fail(ref, MatchStatus::fail);
            table->unlink_from_memo(ref);
        } catch (...) {
            std::terminate();
        }
    }
};

template<class G, class Tag, bool Skip, bool Build, class Ctx>
RuleMatch recognize_rule(peg::RecognizerContext<Ctx>& rctx)
{
    using BodyExpr = rec_rule_body_t<G, Tag>;
    static_assert(PegExpr<BodyExpr>, "peglib: RULE body must be a peg expression");
    static_assert(!rec_has_recover<G, Tag>(),
                  "peglib: R1 recognition does not support PEG_RECOVER (R3 scope)");
    static_assert(detail::cut_check<BodyExpr>::value,
                  "peglib: invalid cut/commit nesting in RULE(name)");

    const RuleId rule_id = grammar_rule_id<G, Tag>();
    const SkipMode skip_mode = Skip ? SkipMode::skip : SkipMode::no_skip;
    const std::size_t pos = rctx.input->mark();
    RuleLookup lk = rctx.table->lookup_or_open(rule_id, skip_mode, pos);

    if (!lk.owns_evaluation()) {
        if (lk.status == MatchStatus::match) {
            const std::size_t end = rctx.table->entry(lk.entry).source_end;
            rctx.set_position(end);
            if constexpr (Build) {
                if (rctx.table->open_rule_count() > 0) {
                    rctx.table->push_child(lk.entry);
                }
            }
            return RuleMatch{MatchStatus::match, lk.entry};
        } else if (lk.reentrant()) {
            // Non-LR seed failure: open frame, entry and input stay untouched
            // (lookup_or_open set table position to pos, input is at pos).
            return RuleMatch{MatchStatus::fail, lk.entry};
        } else {
            // fail/abort memo hit: input already at pos, no child item pushed.
            return RuleMatch{lk.status, lk.entry};
        }
    } else {
        const EntryRef ref = lk.entry;
        const auto body_mark = rctx.table->mark(pos);
        RuleEvalGuard<Ctx> guard{rctx.input, rctx.table, ref, body_mark};
        const auto& body = rec_rule_body<G, Tag>();
        const MatchStatus st = recognize_expr<G, Skip, Build>(rctx, body);
        if (st == MatchStatus::match) {
            const std::size_t end = rctx.position();
            rctx.table->succeed(ref, end);
            guard.release();
            if constexpr (Build) {
                if (rctx.table->open_rule_count() > 0) {
                    rctx.table->push_child(ref);
                }
            }
            return RuleMatch{MatchStatus::match, ref};
        } else {
            rctx.rewind(body_mark);
            const MatchStatus final_status =
                st == MatchStatus::abort ? MatchStatus::abort : MatchStatus::fail;
            rctx.table->fail(ref, final_status);
            guard.release();
            return RuleMatch{final_status, ref};
        }
    }
}

template<class G, bool Skip, bool Build, class Ctx, class E>
MatchStatus recognize_expr(peg::RecognizerContext<Ctx>& rctx, const E& e)
{
    using Clean = rec_clean_t<E>;
    static_assert(RecognizableExpr<Clean>,
                  "peglib: unsupported expression type in recognition grammar");
    if constexpr (RuleRefExpr<Clean>) {
        using Tag = typename Clean::tag;
        return recognize_rule<G, Tag, Skip, Build>(rctx).status;
    } else if constexpr (SeqExpr<Clean>) {
        return recognize_seq_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (AltExpr<Clean>) {
        return recognize_alt_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (StarExpr<Clean>) {
        return recognize_star_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (PlusExpr<Clean>) {
        return recognize_plus_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (TimesExpr<Clean>) {
        return recognize_times_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (OptExpr<Clean>) {
        return recognize_opt_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (NotExpr<Clean>) {
        return recognize_not_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (AndExpr<Clean>) {
        return recognize_and_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (LexemeExpr<Clean>) {
        return recognize_lexeme_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (CommitExpr<Clean>) {
        return recognize_commit_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (AttemptExpr<Clean>) {
        return recognize_attempt_expr<G, Skip, Build>(rctx, e);
    } else if constexpr (LeafExpr<Clean>) {
        return recognize_leaf_expr<G, Skip, Build>(rctx, e);
    } else {
        static_assert(!sizeof(Clean*), "peglib: unreachable recognize_expr branch");
        return MatchStatus::fail;
    }
}

template<class Ctx>
void rec_check_runtime_capabilities(const Ctx& input)
{
    if constexpr (requires(const Ctx& c) { c.has_skipper(); }) {
        if (input.has_skipper()) {
            throw std::logic_error{
                "peglib: R1 recognition cannot run with an installed runtime skipper"};
        }
    }
    if constexpr (requires(const Ctx& c) { c.consuming_fold_active(); }) {
        if (input.consuming_fold_active()) {
            throw std::logic_error{
                "peglib: R1 recognition cannot run inside an active consuming fold"};
        }
    }
}

// Runs Tag at input.mark() into table. Build=true records BodyItems in
// accepted rule entries; Build=false (Drop) records no BodyItems while keeping
// recognition memo entries. Returns true on match (table.root_ref() valid);
// false on fail/abort (root_ref() nil, input and table position restored to
// entry start_pos, matching legacy RuleEntity behavior on failure).
template<class G, class Tag, class Ctx, bool Build>
bool recognize_into_table(Ctx& input, RecognitionTable& table)
{
    static_assert(
        !requires { G::_peg_skipper; },
        "peglib: R1 recognition does not support PEG_SKIPPER (R3 scope)");
    static_assert(DiagNoneContext<Ctx>, "peglib: R1 recognition requires a diag_none Context");
    rec_check_runtime_capabilities(input);
    if constexpr (requires { input.begin_parse(); }) {
        input.begin_parse();
    }
    const std::size_t start_pos = input.mark();
    table.set_position(start_pos);
    peg::RecognizerContext<Ctx> rctx{&input, &table};

    try {
        const RuleMatch res = recognize_rule<G, Tag, true, Build>(rctx);
        if (res.status == MatchStatus::match) {
            const std::size_t end = table.entry(res.ref).source_end;
            input.reset(end);
            table.set_position(end);
            return true;
        }
        input.reset(start_pos);
        table.set_position(start_pos);
        return false;
    } catch (...) {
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
