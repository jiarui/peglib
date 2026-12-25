#pragma once

// Experimental R2 RecognitionTable SemanticActions bridges for yueshi's Lua
// grammar and AST / register-bytecode backends (docs/plan/RECOGNITION_TABLE.md).
//
// - LuaAstActions is heterogeneous typed Actions reusing parser_grammar.h's
//   rule ACT lambdas and transparent rule shapes (no grammar edit required).
// - LuaBytecodeActions is fixed value_type Actions wrapping BytecodeBackend
//   (enter/reduce/leaf/list/optional/chain pass-throughs) and re-expressing the
//   10 custom rules on EntryCursor over RecognitionTable peg::BodyItems.
//
// Header-only bridge: existing yueshi sources and executors are untouched.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include <peglib/parse.h>

#include "lua/ast.h"
#include "lua/bytecode_backend.h"
#include "lua/bytecode_compiler.h"
#include "lua/heap.h"
#include "lua/lex.h"
#include "lua/parser_grammar.h"

namespace ys
{
    namespace lua
    {
        using RecognitionInputCtx =
            peg::Context<StreamToken, ParserUser, peg::diag_none>;

        namespace rec_bridge_detail
        {
            template<class G, class Ctx, class Tag, class... Args>
            consteval bool ast_act_callable()
            {
                if constexpr (!Tag::template has_action<G>()) {
                    return false;
                } else {
                    using F = std::remove_cvref_t<decltype(Tag::template action<G>())>;
                    return std::is_invocable_v<const F&, Ctx&, peg::Span, Args&&...> ||
                           std::is_invocable_v<const F&, peg::Span, Args&&...> ||
                           std::is_invocable_v<const F&, Args&&...>;
                }
            }

            template<class G, class Tag, class... Args>
            consteval bool ast_rule_reduce_allowed()
            {
                if constexpr (Tag::template has_action<G>()) {
                    return true;
                } else {
                    return sizeof...(Args) == 1;
                }
            }
        } // namespace rec_bridge_detail

        // -------------------------------------------------------------------
        // Typed AST Actions over LuaParser tags.
        // -------------------------------------------------------------------

        struct LuaAstActions
        {
            using grammar_type = parserconv::LuaParser;
            using input_context_type = RecognitionInputCtx;

            // Typed rule result hint: every rule on LuaParser that has an ACT or
            // is transparent produces AstNode unless its own RULE(name, T)
            // declared anchor (FieldEntry, vector<...>, FuncBody, ...) overrides
            // it. Avoids modifying LuaParser rules and seeds type lookup directly.
            template<class Tag>
            using result_type = AstNode;

            RecognitionInputCtx* input;

            explicit LuaAstActions(RecognitionInputCtx& ctx) noexcept
                : input{std::addressof(ctx)}
            {}

            std::size_t reduce_calls = 0;

            template<class Tag, class... Args>
                requires(rec_bridge_detail::ast_rule_reduce_allowed<
                             grammar_type, Tag, Args...>() &&
                         (!Tag::template has_action<grammar_type>() ||
                          rec_bridge_detail::ast_act_callable<
                              grammar_type, RecognitionInputCtx, Tag, Args...>()))
            auto reduce(Tag, peg::Span sp, Args&&... args)
            {
                ++reduce_calls;
                if constexpr (!Tag::template has_action<grammar_type>()) {
                    return (std::forward<Args>(args), ...);
                } else {
                    constexpr auto act = Tag::template action<grammar_type>();
                    using F = std::remove_cvref_t<decltype(act)>;
                    if constexpr (std::is_invocable_v<const F&, RecognitionInputCtx&,
                                                     peg::Span, Args&&...>) {
                        return act(*input, sp, std::forward<Args>(args)...);
                    } else if constexpr (std::is_invocable_v<const F&, peg::Span, Args&&...>) {
                        return act(sp, std::forward<Args>(args)...);
                    } else {
                        return act(std::forward<Args>(args)...);
                    }
                }
            }
        };

        // Entry point via sealed ParseResult table (G::parse equivalent).
        template<class Ctx = RecognitionInputCtx>
        std::optional<AstNode> parse_ast_recognition_sealed(
            Ctx& input, AstDocument& doc, std::size_t* reduce_calls = nullptr)
        {
            input.user().doc = &doc;
            auto parsed =
                peg::parse_recognition<parserconv::LuaParser,
                                       parserconv::LuaParser::chunk_tag>(input);
            if (!parsed) {
                return std::nullopt;
            }
            LuaAstActions actions{input};
            AstNode root = parsed.reduce(actions);
            if (reduce_calls) {
                *reduce_calls = actions.reduce_calls;
            }
            return root;
        }

        // Entry point via direct shortcut parse_recognition(ctx, actions)
        // (working table reduced directly and discarded without seal).
        template<class Ctx = RecognitionInputCtx>
        std::optional<AstNode> parse_ast_recognition_direct(
            Ctx& input, AstDocument& doc, std::size_t* reduce_calls = nullptr)
        {
            input.user().doc = &doc;
            LuaAstActions actions{input};
            auto out = peg::parse_recognition<parserconv::LuaParser,
                                              parserconv::LuaParser::chunk_tag>(input,
                                                                               actions);
            if (reduce_calls) {
                *reduce_calls = actions.reduce_calls;
            }
            return out;
        }

        // -------------------------------------------------------------------
        // Fixed value_type bytecode Actions wrapping BytecodeBackend.
        // -------------------------------------------------------------------

        class LuaBytecodeActions
        {
        public:
            using Grammar = parserconv::LuaParser;
            using InputCtx = RecognitionInputCtx;
            using value_type = SemValue;

            BytecodeBackend backend;

            std::size_t enter_calls = 0;
            std::size_t reduce_calls = 0;
            std::size_t custom_calls = 0;

            explicit LuaBytecodeActions(LoweringContext& lc) : backend{lc} {}

            SemValue make_list(InputCtx& in, const SemValue* items, std::size_t n)
            {
                return backend.make_list(in, items, n);
            }

            SemValue make_list(peg::ActionContext& actx, peg::ArgRange<SemValue> items)
            {
                return backend.make_list(actx.input<InputCtx>(), items.data(), items.size());
            }

            SemValue make_optional(peg::ActionContext& actx, SemValue v, bool present)
            {
                return backend.make_optional(actx.input<InputCtx>(), v, present);
            }

            template<class E>
            SemValue leaf(peg::ActionContext& actx, peg::Span sp)
            {
                return backend.leaf<E>(actx.input<InputCtx>(), sp);
            }

            template<class Tag>
            void enter(peg::ActionContext& actx, peg::EntryView view)
            {
                ++enter_calls;
                backend.rule_enter<Tag>(
                    actx.input<InputCtx>(),
                    Tag::template has_action<Grammar>()
                        ? std::optional<peg::Span>{view.span()}
                        : std::nullopt);
            }

            template<class Tag>
            SemValue reduce(peg::ActionContext& actx, peg::EntryView view,
                            peg::ArgRange<SemValue> args)
            {
                ++reduce_calls;
                return backend.rule_fold<Tag>(
                    actx.input<InputCtx>(), std::optional<peg::Span>{view.span()},
                    args.data(), args.size());
            }

            template<class LevelTag>
            void chain_begin(peg::ActionContext& actx)
            {
                backend.chain_begin<LevelTag>(actx.input<InputCtx>());
            }

            template<class LevelTag>
            SemValue chain_pre_rhs(peg::ActionContext& actx, SemValue acc, const SemValue& op)
            {
                return backend.chain_pre_rhs<LevelTag>(actx.input<InputCtx>(), std::move(acc), op);
            }

            template<class LevelTag>
            SemValue chain_step(peg::ActionContext& actx, std::size_t rhs_tok, SemValue acc,
                                SemValue op, SemValue rhs)
            {
                return backend.chain_step<LevelTag>(actx.input<InputCtx>(), rhs_tok,
                                                   std::move(acc), std::move(op),
                                                   std::move(rhs));
            }

            template<class LevelTag>
            SemValue chain_finish(peg::ActionContext& actx, SemValue acc)
            {
                return backend.chain_finish<LevelTag>(actx.input<InputCtx>(), std::move(acc));
            }

            template<class Tag>
                requires(BytecodeBackend::template custom_rule<Tag>::value)
            SemValue reduce_custom([[maybe_unused]] peg::ActionContext& actx,
                                   peg::EntryCursor& cursor,
                                   [[maybe_unused]] peg::EntryView view)
            {
                ++custom_calls;
                LoweringContext& lc = backend.lc;

                if constexpr (std::is_same_v<Tag, typename Grammar::explist_tag>) {
                    auto fold_exp_item = [&]() -> ExprDesc {
                        SemValue sv = take_rule<typename Grammar::exp_tag>(cursor);
                        return std::get<ExprDesc>(sv.v);
                    };

                    ExprDesc first = fold_exp_item();
                    const peg::BodyItem rev = take_header(cursor, peg::BodyItemKind::repetition,
                                                     "explist missing repetition item");
                    const std::uint32_t count = rev.count();
                    const std::size_t rep_end = rev.range_end();
                    const std::uint32_t total = count + 1;

                    std::vector<SemValue> vals;
                    vals.reserve(total);
                    vals.emplace_back(count == 0 ? first : lc.exp2freshreg(first));
                    for (std::uint32_t i = 0; i < count; ++i) {
                        const std::size_t group_end = take_group_end(cursor);
                        ExprDesc e = fold_exp_item();
                        expect_index(cursor, group_end, "explist group end mismatch");
                        if (i + 1 < count) {
                            e = lc.exp2freshreg(e);
                        }
                        vals.emplace_back(e);
                    }
                    expect_index(cursor, rep_end, "explist repetition end mismatch");

                    const auto begin = static_cast<std::uint32_t>(lc.arena.size());
                    for (auto& v : vals) {
                        lc.arena.push_back(v);
                    }
                    ExprListSem out;
                    out.items = SemListRef{begin, total};
                    return SemValue{out};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::fieldlist_tag>) {
                    const std::uint32_t field_wm = lc.fs().next_reg;
                    FieldSem first = std::get<FieldSem>(
                        take_rule<typename Grammar::field_tag>(cursor).v);
                    const peg::BodyItem rev = take_header(cursor, peg::BodyItemKind::repetition,
                                                     "fieldlist missing repetition item");
                    const std::uint32_t count = rev.count();
                    const std::size_t rep_end = rev.range_end();

                    emit_table_field_write(first, count == 0);
                    lc.fs().next_reg = field_wm;
                    for (std::uint32_t i = 0; i < count; ++i) {
                        const std::size_t group_end = take_group_end(cursor);
                        // Skip void fieldsep alternation (choice header + empty slice).
                        const peg::BodyItem sep_choice = take_header(
                            cursor, peg::BodyItemKind::choice,
                            "fieldsep missing choice item");
                        cursor.advance_to(sep_choice.branch_end());
                        FieldSem f = std::get<FieldSem>(
                            take_rule<typename Grammar::field_tag>(cursor).v);
                        expect_index(cursor, group_end, "fieldlist group end mismatch");
                        emit_table_field_write(f, i + 1 == count);
                        lc.fs().next_reg = field_wm;
                    }
                    expect_index(cursor, rep_end, "fieldlist repetition end mismatch");

                    const peg::BodyItem tail_opt = take_header(
                        cursor, peg::BodyItemKind::optional, "fieldlist missing optional item");
                    cursor.advance_to(tail_opt.range_end());
                    return SemValue{};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::prefixexp_tag>) {
                    SemValue psv = take_rule<typename Grammar::primary_tag>(cursor);
                    ExprDesc acc = std::get<ExprDesc>(psv.v);

                    const peg::BodyItem rev = take_header(cursor, peg::BodyItemKind::repetition,
                                                     "prefixexp missing repetition item");
                    const std::uint32_t count = rev.count();
                    const std::size_t rep_end = rev.range_end();

                    for (std::uint32_t i = 0; i < count; ++i) {
                        const bool is_last = (i + 1 == count);
                        const std::size_t group_end = take_group_end(cursor);
                        const peg::BodyItem cev = take_header(
                            cursor, peg::BodyItemKind::choice, "prefixexp missing choice item");
                        const std::uint32_t winner = cev.winner();
                        const std::size_t choice_end = cev.branch_end();

                        if (winner == 0) {
                            SemValue sv = take_rule<typename Grammar::suffix_field_tag>(cursor);
                            expect_index(cursor, choice_end, "suffix_field end mismatch");
                            const SuffixSem suf = std::get<SuffixSem>(sv.v);
                            acc = (lc.in_lvalue_here() && is_last)
                                ? prefix_field_lvalue(acc, suf.name, suf.start_byte)
                                : prefix_field_value(acc, suf.name, suf.start_byte);
                        } else if (winner == 1) {
                            SemValue sv = take_rule<typename Grammar::suffix_index_tag>(cursor);
                            expect_index(cursor, choice_end, "suffix_index end mismatch");
                            const SuffixSem suf = std::get<SuffixSem>(sv.v);
                            acc = (lc.in_lvalue_here() && is_last)
                                ? prefix_index_lvalue(acc, suf.key, suf.start_byte)
                                : prefix_index_value(acc, suf.key, suf.start_byte);
                        } else if (winner == 2) {
                            SemValue sv = take_rule<typename Grammar::args_tag>(cursor);
                            expect_index(cursor, choice_end, "args suffix end mismatch");
                            const SuffixSem suf = std::get<SuffixSem>(sv.v);
                            if (lc.in_lvalue_here() && is_last) {
                                ExprDesc bad{};
                                bad.kind = ExprDesc::Kind::Call;
                                bad.a = kNoInstrPc;
                                bad.source_offset = suf.start_byte;
                                acc = bad;
                            } else {
                                ExprDesc call = lc.emit_call_after_args(acc, suf.list,
                                                                       suf.start_byte);
                                acc = is_last ? call : lc.exp2freshreg(call);
                            }
                        } else if (winner == 3) {
                            const peg::EntryView method_view = cursor.child();
                            if (!method_view) {
                                throw std::logic_error("suffix_method expected child item");
                            }
                            const auto mstart = static_cast<std::uint32_t>(method_view.source_begin());
                            cursor.enter(method_view);
                            lc.cur_line = lc.line_for_tok(mstart);

                            SemValue nmsv = take_rule<typename Grammar::name_token_tag>(cursor);
                            const std::string_view mname = std::get<NameRefSem>(nmsv.v).text;
                            if (lc.in_lvalue_here() && is_last) {
                                (void)take_rule<typename Grammar::args_tag>(cursor);
                                ExprDesc bad{};
                                bad.kind = ExprDesc::Kind::Call;
                                bad.a = kNoInstrPc;
                                bad.source_offset = lc.byte_of_tok(mstart);
                                acc = bad;
                            } else {
                                const std::size_t mbyte = lc.byte_of_tok(mstart);
                                const std::uint32_t obj_r = lc.exp2anyreg(acc);
                                const std::uint32_t s_func = lc.emit_self_pair(obj_r, mname, mbyte);
                                SemValue asv = take_rule<typename Grammar::args_tag>(cursor);
                                const SuffixSem asuf = std::get<SuffixSem>(asv.v);
                                ExprDesc call = lc.emit_method_call_after_self(
                                    s_func, asuf.list, mbyte);
                                acc = is_last ? call : lc.exp2freshreg(call);
                            }
                            if (!cursor.at_end()) {
                                throw std::logic_error("suffix_method body not consumed");
                            }
                            cursor.leave();
                            cursor.next(); // past child(suffix_method) in parent frame
                            expect_index(cursor, choice_end, "suffix_method end mismatch");
                        } else {
                            throw std::logic_error("prefixexp bad suffix winner");
                        }
                        expect_index(cursor, group_end, "prefixexp group end mismatch");
                    }
                    expect_index(cursor, rep_end, "prefixexp repetition end mismatch");
                    return SemValue{acc};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_assign_tag> ||
                                     std::is_same_v<Tag, typename Grammar::stat_assign1_tag>) {
                    constexpr bool single =
                        std::is_same_v<Tag, typename Grammar::stat_assign1_tag>;
                    const peg::Span span = view.span();
                    std::vector<ExprDesc> targets;
                    {
                        LValueGuard guard{lc};
                        SemValue first = take_rule<typename Grammar::prefixexp_tag>(cursor);
                        targets.push_back(std::get<ExprDesc>(first.v));
                        if (!single) {
                            const peg::BodyItem rev = take_header(
                                cursor, peg::BodyItemKind::repetition,
                                "stat_assign missing repetition item");
                            const std::uint32_t count = rev.count();
                            const std::size_t rep_end = rev.range_end();
                            targets.reserve(static_cast<std::size_t>(count) + 1);
                            for (std::uint32_t i = 0; i < count; ++i) {
                                const std::size_t group_end = take_group_end(cursor);
                                SemValue sv =
                                    take_rule<typename Grammar::prefixexp_tag>(cursor);
                                expect_index(cursor, group_end,
                                             "stat_assign target group end mismatch");
                                targets.push_back(std::get<ExprDesc>(sv.v));
                            }
                            expect_index(cursor, rep_end,
                                         "stat_assign repetition end mismatch");
                        }
                    }

                    SemValue expsv = take_rule<typename Grammar::explist_tag>(cursor);
                    const ExprListSem values = std::get<ExprListSem>(expsv.v);
                    do_assignment(targets, values, lc.byte_of_tok(span.start));
                    return SemValue{};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_if_tag>) {
                    const peg::Span span = view.span();
                    const std::uint32_t line = lc.line_for_tok(span.start);
                    std::int32_t end_jumps = kEmptyJumps;
                    std::int32_t prev_false_j = kEmptyJumps;

                    auto run_branch = [&]() {
                        const peg::EntryView cond_view = cursor.child();
                        if (!cond_view) {
                            throw std::logic_error("stat_if expected exp child item");
                        }
                        lc.cur_line = lc.line_for_tok(cond_view.source_begin());
                        SemValue csv = take_rule<typename Grammar::exp_tag>(cursor);
                        const ExprDesc cond = std::get<ExprDesc>(csv.v);
                        const std::uint32_t cr = lc.exp2anyreg(cond);
                        lc.cur_line = line;
                        lc.emit_abc(OpCode::TEST, cr, 0, 0, false);
                        const std::int32_t fj = lc.emit_jump();
                        prev_false_j = fj;

                        (void)take_rule<typename Grammar::block_tag>(cursor);

                        lc.cur_line = line;
                        const std::int32_t ej = lc.emit_jump();
                        lc.link_jump(end_jumps, ej);
                    };

                    run_branch();

                    const peg::BodyItem rev = take_header(
                        cursor, peg::BodyItemKind::repetition,
                        "stat_if missing elseif repetition item");
                    const std::uint32_t ecount = rev.count();
                    const std::size_t rep_end = rev.range_end();
                    for (std::uint32_t i = 0; i < ecount; ++i) {
                        const std::size_t group_end = take_group_end(cursor);
                        const auto next_pc = static_cast<std::uint32_t>(f_proto_code_size(lc));
                        lc.patch_jump_list(prev_false_j, next_pc);
                        run_branch();
                        expect_index(cursor, group_end, "stat_if elseif group end mismatch");
                    }
                    expect_index(cursor, rep_end, "stat_if elseif repetition end mismatch");

                    const peg::BodyItem oev = take_header(
                        cursor, peg::BodyItemKind::optional, "stat_if missing else optional item");
                    const bool has_else = oev.count() != 0;
                    const std::size_t opt_end = oev.range_end();
                    if (has_else) {
                        const auto else_pc = static_cast<std::uint32_t>(f_proto_code_size(lc));
                        lc.patch_jump_list(prev_false_j, else_pc);
                        prev_false_j = kEmptyJumps;
                        (void)take_rule<typename Grammar::block_tag>(cursor);
                    }
                    expect_index(cursor, opt_end, "stat_if optional end mismatch");

                    lc.cur_line = line;
                    const auto after_pc = static_cast<std::uint32_t>(f_proto_code_size(lc));
                    lc.emit_j(OpCode::JMP, 0);
                    if (prev_false_j != kEmptyJumps) {
                        lc.patch_jump_list(prev_false_j, after_pc);
                    }
                    lc.patch_jump_list(end_jumps, after_pc);
                    return SemValue{};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_while_tag>) {
                    const peg::Span span = view.span();
                    const std::uint32_t line = lc.line_for_tok(span.start);
                    FunctionState& f = lc.fs();
                    const auto loop_start = static_cast<std::uint32_t>(f.proto.code().size());

                    LoopCtx lp;
                    lp.outer_block_count = f.blocks.size();
                    f.loop_stack.push_back(lp);

                    const peg::EntryView cond_view = cursor.child();
                    if (!cond_view) {
                        throw std::logic_error("stat_while expected exp child item");
                    }
                    lc.cur_line = lc.line_for_tok(cond_view.source_begin());
                    SemValue csv = take_rule<typename Grammar::exp_tag>(cursor);
                    const ExprDesc cond = std::get<ExprDesc>(csv.v);
                    const std::uint32_t cr = lc.exp2anyreg(cond);
                    lc.cur_line = line;
                    lc.emit_abc(OpCode::TEST, cr, 0, 0, false);
                    const std::int32_t exit_j = lc.emit_jump();

                    (void)take_rule<typename Grammar::block_tag>(cursor);

                    lc.cur_line = line;
                    const std::int32_t back_j = lc.emit_jump();
                    f.proto.patch_j(static_cast<std::uint32_t>(back_j), loop_start);

                    std::int32_t exit_jumps = kEmptyJumps;
                    lc.link_jump(exit_jumps, exit_j);
                    lc.finish_loop_tail(exit_jumps, false);
                    return SemValue{};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_repeat_tag>) {
                    const peg::Span span = view.span();
                    const std::uint32_t line = lc.line_for_tok(span.start);
                    FunctionState& f = lc.fs();
                    const auto loop_start = static_cast<std::uint32_t>(f.proto.code().size());

                    LoopCtx lp;
                    lp.outer_block_count = f.blocks.size();
                    f.loop_stack.push_back(lp);

                    const std::size_t prev_depth = f.repeat_defer_depth;
                    f.repeat_defer_depth = f.blocks.size() + 1;
                    (void)take_rule<typename Grammar::block_tag>(cursor);
                    f.repeat_defer_depth = prev_depth;

                    const peg::EntryView cond_view = cursor.child();
                    if (!cond_view) {
                        throw std::logic_error("stat_repeat expected exp child item");
                    }
                    lc.cur_line = lc.line_for_tok(cond_view.source_begin());
                    SemValue csv = take_rule<typename Grammar::exp_tag>(cursor);
                    const ExprDesc cond = std::get<ExprDesc>(csv.v);
                    const std::uint32_t cr = lc.exp2anyreg(cond);

                    lc.cur_line = line;
                    lc.leave_block();

                    lc.emit_abc(OpCode::TEST, cr, 0, 0, true);
                    std::int32_t exit_jumps = kEmptyJumps;
                    const std::int32_t exit_j = lc.emit_jump();
                    lc.link_jump(exit_jumps, exit_j);

                    const std::int32_t back_j = lc.emit_jump();
                    f.proto.patch_j(static_cast<std::uint32_t>(back_j), loop_start);

                    lc.finish_loop_tail(exit_jumps, false);
                    return SemValue{};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_numfor_tag>) {
                    const peg::Span span = view.span();
                    const std::uint32_t line = lc.line_for_tok(span.start);
                    FunctionState& f = lc.fs();

                    SemValue nmsv = take_rule<typename Grammar::name_token_tag>(cursor);
                    const NameRefSem varname = std::get<NameRefSem>(nmsv.v);

                    lc.enter_block();
                    const std::size_t loop_block_index = f.blocks.size() - 1;
                    const auto a_base = static_cast<std::uint32_t>(f.locals.size());

                    static constexpr std::string_view hidden_names[3] = {
                        "(for index)", "(for limit)", "(for step)"};
                    for (const std::string_view hidden_name : hidden_names) {
                        push_tracked_local(lc, hidden_name, false, true);
                    }
                    lc.release_to_local_watermark();

                    const peg::EntryView init_view = cursor.child();
                    if (!init_view) {
                        throw std::logic_error("stat_numfor expected init exp item");
                    }
                    lc.cur_line = lc.line_for_tok(init_view.source_begin());
                    SemValue isv = take_rule<typename Grammar::exp_tag>(cursor);
                    lc.exp2reg(std::get<ExprDesc>(isv.v), a_base);

                    SemValue lsv = take_rule<typename Grammar::exp_tag>(cursor);
                    lc.exp2reg(std::get<ExprDesc>(lsv.v), a_base + 1);

                    const peg::BodyItem sev = take_header(
                        cursor, peg::BodyItemKind::optional, "stat_numfor missing step optional item");
                    const bool has_step = sev.count() != 0;
                    const std::size_t step_end = sev.range_end();
                    if (has_step) {
                        SemValue stsv = take_rule<typename Grammar::exp_tag>(cursor);
                        lc.exp2reg(std::get<ExprDesc>(stsv.v), a_base + 2);
                    } else {
                        ExprDesc one;
                        one.kind = ExprDesc::Kind::Int;
                        one.a = f.proto.add_int(1);
                        lc.exp2reg(one, a_base + 2);
                    }
                    expect_index(cursor, step_end, "stat_numfor step end mismatch");

                    lc.release_to_local_watermark();
                    push_tracked_local(lc, varname.text, false, false);
                    lc.release_to_local_watermark();

                    lc.cur_line = line;
                    const std::uint32_t forprep_pc = lc.emit_asbx(OpCode::FORPREP, a_base, 0);
                    const auto body_start = static_cast<std::uint32_t>(f.proto.code().size());

                    LoopCtx lp;
                    lp.outer_block_count = loop_block_index;
                    f.loop_stack.push_back(lp);

                    (void)take_rule<typename Grammar::block_tag>(cursor);

                    lc.cur_line = line;
                    if (f.blocks[loop_block_index].needs_close) {
                        lc.emit_abc(OpCode::CLOSE, a_base, 0, 0, false);
                    }
                    const auto loop_pc = static_cast<std::uint32_t>(f.proto.code().size());
                    const auto sbx_back = static_cast<std::int32_t>(
                        static_cast<std::int64_t>(body_start) -
                        static_cast<std::int64_t>(loop_pc) - 1);
                    lc.emit_asbx(OpCode::FORLOOP, a_base, sbx_back);

                    lc.leave_block();
                    lc.finish_loop_tail(kEmptyJumps, true);
                    f.proto.patch_asbx(forprep_pc, loop_pc + 1);
                    return SemValue{};
                } else {
                    static_assert(std::is_same_v<Tag, typename Grammar::stat_genfor_tag>,
                                  "unhandled custom rule tag");
                    const std::uint32_t line = lc.line_for_tok(view.span().start);
                    FunctionState& f = lc.fs();

                    lc.enter_block();
                    const std::size_t loop_block_index = f.blocks.size() - 1;
                    const auto a_base = static_cast<std::uint32_t>(f.locals.size());

                    static constexpr std::string_view hidden_names[4] = {
                        "(for iterator)", "(for state)", "(for control)", "(for closing)"};
                    for (const std::string_view hidden_name : hidden_names) {
                        push_tracked_local(lc, hidden_name, false, true);
                    }
                    f.locals.back().is_close = true;
                    lc.release_to_local_watermark();

                    SemValue nlsv = take_rule<typename Grammar::namelist_tag>(cursor);
                    const SemListRef names_ref = std::get<SemListRef>(nlsv.v);
                    std::vector<NameRefSem> names(names_ref.count);
                    for (std::uint32_t i = 0; i < names_ref.count; ++i) {
                        names[i] = std::get<NameRefSem>(lc.arena[names_ref.begin + i].v);
                    }

                    SemValue exsv = take_rule<typename Grammar::explist_tag>(cursor);
                    const ExprListSem exprs = std::get<ExprListSem>(exsv.v);

                    lc.emit_list_fixed(exprs, a_base, 4);
                    lc.emit_abc(OpCode::TBC, a_base + 3, 0, 0, false);
                    lc.mark_block_captured(a_base + 3);
                    lc.release_to_local_watermark();

                    for (const NameRefSem& nm : names) {
                        push_tracked_local(lc, nm.text, false, false);
                    }
                    lc.release_to_local_watermark();
                    const auto nvars = static_cast<std::uint32_t>(names.size());

                    lc.cur_line = line;
                    const auto init_j = static_cast<std::int32_t>(lc.emit_j(OpCode::JMP, 0));
                    const auto body_start = static_cast<std::uint32_t>(f.proto.code().size());

                    LoopCtx lp;
                    lp.outer_block_count = loop_block_index;
                    f.loop_stack.push_back(lp);

                    (void)take_rule<typename Grammar::block_tag>(cursor);

                    lc.cur_line = line;
                    if (f.blocks[loop_block_index].needs_close) {
                        lc.emit_abc(OpCode::CLOSE, a_base + 4, 0, 0, false);
                    }
                    const auto tforcall_pc = static_cast<std::uint32_t>(f.proto.code().size());
                    lc.emit_abc(OpCode::TFORCALL, a_base, 0, nvars, false);
                    const auto tforloop_pc = static_cast<std::uint32_t>(f.proto.code().size());
                    const auto sbx_back = static_cast<std::int32_t>(
                        static_cast<std::int64_t>(body_start) -
                        static_cast<std::int64_t>(tforloop_pc) - 1);
                    lc.emit_asbx(OpCode::TFORLOOP, a_base, sbx_back);
                    f.proto.patch_j(static_cast<std::uint32_t>(init_j), tforcall_pc);

                    lc.leave_block();
                    lc.finish_loop_tail(kEmptyJumps, true);
                    return SemValue{};
                }
            }

        private:
            void emit_table_field_write(const FieldSem& f, bool is_last)
            {
                backend.emit_table_field_write(f, is_last);
            }

            void do_assignment(const std::vector<ExprDesc>& targets,
                               const ExprListSem& values, std::size_t off)
            {
                backend.do_assignment(targets, values, off);
            }

            ExprDesc prefix_field_value(const ExprDesc& obj, std::string_view name,
                                        std::size_t off)
            {
                return backend.prefix_field_value(obj, name, off);
            }

            ExprDesc prefix_field_lvalue(const ExprDesc& obj, std::string_view name,
                                         std::size_t off)
            {
                return backend.prefix_field_lvalue(obj, name, off);
            }

            ExprDesc prefix_index_value(const ExprDesc& obj, const ExprDesc& key,
                                        std::size_t off)
            {
                return backend.prefix_index_value(obj, key, off);
            }

            ExprDesc prefix_index_lvalue(const ExprDesc& obj, const ExprDesc& key,
                                         std::size_t off)
            {
                return backend.prefix_index_lvalue(obj, key, off);
            }

            static void push_tracked_local(LoweringContext& lc, std::string_view name,
                                           bool is_const, bool is_hidden)
            {
                FunctionState& f = lc.fs();
                LocalVar lv;
                lv.name = name;
                lv.reg = static_cast<std::uint32_t>(f.locals.size());
                lv.is_const = is_const;
                lv.is_hidden = is_hidden;
                lv.start_pc = static_cast<std::uint32_t>(f.proto.code().size());
                lv.debug_index = static_cast<std::uint32_t>(f.proto.locals().size());
                const std::uint32_t name_const = f.proto.add_string(*lc.heap, name);
                f.proto.add_local(name_const, lv.reg, lv.start_pc, lv.start_pc);
                lc.note_reg(lv.reg);
                f.locals.push_back(lv);
                if (!is_hidden) {
                    ++f.nactvar;
                }
                f.next_reg = static_cast<std::uint32_t>(f.locals.size());
            }

            struct LValueGuard
            {
                LoweringContext& lc;
                std::uint32_t prev_depth;

                explicit LValueGuard(LoweringContext& l)
                    : lc(l), prev_depth(l.lvalue_exp_depth)
                {
                    lc.lvalue_mode = true;
                    lc.lvalue_exp_depth = l.exp_rule_depth;
                }
                ~LValueGuard()
                {
                    lc.lvalue_mode = false;
                    lc.lvalue_exp_depth = prev_depth;
                }
            };

            template<class Tag>
            static SemValue take_rule(peg::EntryCursor& cursor)
            {
                return peg::reduce_cursor_child<Grammar, Tag, InputCtx, LuaBytecodeActions>(
                    cursor);
            }

            static peg::BodyItem take_header(peg::EntryCursor& cursor, peg::BodyItemKind kind,
                                        const char* what)
            {
                if (cursor.at_end() || cursor.item().kind() != kind) {
                    throw std::logic_error{what};
                }
                const peg::BodyItem item = cursor.item();
                cursor.next();
                return item;
            }

            static std::size_t take_group_end(peg::EntryCursor& cursor)
            {
                const peg::BodyItem group = take_header(
                    cursor, peg::BodyItemKind::group, "expected group header item");
                if (cursor.index() != group.range_begin()) {
                    throw std::logic_error{"group range_begin mismatch"};
                }
                return group.range_end();
            }

            static void expect_index(peg::EntryCursor& cursor, std::size_t index,
                                     const char* what)
            {
                if (cursor.index() != index) {
                    throw std::logic_error{what};
                }
            }

            static std::size_t f_proto_code_size(const LoweringContext& lc)
            {
                return lc.func_stack.back().proto.code().size();
            }
        };

        // Replicates BytecodeContext setup from bytecode_entry.cpp on `fast` so
        // both legacy and RecognitionTable lowering share identical initial state.
        inline void init_recognition_lowering(LoweringContext& lc, Heap& heap,
                                              RecognitionInputCtx& fast,
                                              const TokenStream& stream,
                                              const std::string& chunkname,
                                              const std::string& source)
        {
            lc.heap = &heap;
            lc.chunkname = chunkname;
            lc.in = &fast;
            lc.token_lines.resize(stream.size(), 1);
            std::uint32_t line = 1;
            std::size_t byte_pos = 0;
            for (std::size_t i = 0; i < stream.size(); ++i) {
                std::size_t st = stream[i].start;
                if (st > source.size()) {
                    st = source.size();
                }
                while (byte_pos < st) {
                    if (source[byte_pos] == '\n') {
                        ++line;
                    }
                    ++byte_pos;
                }
                lc.token_lines[i] = line;
            }

            lc.push_function(false);
            FunctionState& root_fs = lc.fs();
            root_fs.proto.set_vararg(true);
            root_fs.proto.set_param_count(0);
            root_fs.params_bound = true;
            const std::uint32_t env_name_idx = root_fs.proto.add_string(heap, "_ENV");
            root_fs.proto.add_upvalue({env_name_idx, 0, false, false});
        }

        // Lowers an already tokenized stream through RecognitionTable R2 using
        // caller-owned actions (so callers can inspect hook counters). On
        // recognition failure or partial parse returns nullptr WITHOUT running
        // any SemanticAction. seal_table selects the published sealed-table
        // entry or direct shortcut reduction (no seal).
        inline Prototype* lower_stream_recognition_into(Heap& heap, const TokenStream& stream,
                                                       const std::string& chunkname,
                                                       bool seal_table,
                                                       LuaBytecodeActions& actions)
        {
            Heap::GcSuppressGuard gc_suppress(heap);
            RecognitionInputCtx fast{stream.tokens(), ParserUser{&stream.store(), nullptr}};
            using Tag = parserconv::LuaParser::chunk_tag;
            if (seal_table) {
                auto parsed = peg::parse_recognition<parserconv::LuaParser, Tag>(fast);
                if (!parsed || fast.mark() + 1 < stream.size()) {
                    return nullptr;
                }
                init_recognition_lowering(actions.backend.lc, heap, fast, stream, chunkname,
                                          stream.store().source);
                (void)parsed.reduce(actions);
                return actions.backend.lc.built_root;
            }

            // Direct shortcut path: precheck recognition and full consumption
            // on a probe context so partial chunks never run lowering actions.
            {
                RecognitionInputCtx probe{stream.tokens(), ParserUser{&stream.store(), nullptr}};
                peg::RecognitionTable probe_table;
                const bool recognized =
                    ::peg::detail::rec::recognize_into_table<parserconv::LuaParser, Tag,
                                                             RecognitionInputCtx, false>(
                        probe, probe_table);
                if (!recognized || probe.mark() + 1 < stream.size()) {
                    return nullptr;
                }
            }
            init_recognition_lowering(actions.backend.lc, heap, fast, stream, chunkname,
                                      stream.store().source);
            (void)peg::parse_recognition<parserconv::LuaParser, Tag>(fast, actions);
            return actions.backend.lc.built_root;
        }

        // Lowers an already tokenized stream through RecognitionTable R2.
        inline Prototype* lower_stream_recognition(Heap& heap, const TokenStream& stream,
                                                  const std::string& chunkname,
                                                  bool seal_table)
        {
            Heap::GcSuppressGuard gc_suppress(heap);
            LoweringContext lc;
            LuaBytecodeActions actions{lc};
            return lower_stream_recognition_into(heap, stream, chunkname, seal_table, actions);
        }

        // Full source -> Prototype entry using R2 RecognitionTable + actions.
        inline BytecodeCompileResult compile_bytecode_recognition(
            Heap& heap, std::string source, const std::string& chunkname = "input",
            bool seal_table = true)
        {
            Heap::GcSuppressGuard gc_suppress(heap);
            BytecodeCompileResult result;
            bool lex_failed = false;
            std::vector<std::string> lex_errors;
            TokenStream stream;
            {
                BasicTokenizer<peg::diag_full> tok{source, LexerMode::capture};
                tok.set_chunkname(chunkname);
                stream = tok.tokenize_stream();
                for (std::size_t i = 0; i + 1 < stream.size(); ++i) {
                    if (stream[i].id == -1) {
                        lex_failed = true;
                    }
                }
                if (lex_failed) {
                    if (auto le = tok.take_error()) {
                        lex_errors.push_back(*le);
                    }
                }
            }

            if (lex_failed) {
                result.errors = std::move(lex_errors);
                return result;
            }

            // Compiler wrapper catches lowering errors into result.errors like
            // compile_bytecode; underlying parse/reduce APIs propagate unchanged.
            LoweringContext lc;
            LuaBytecodeActions actions{lc};
            Prototype* root = nullptr;
            try {
                root = lower_stream_recognition_into(heap, stream, chunkname, seal_table,
                                                     actions);
            } catch (const LuaError& e) {
                std::string msg = e.what();
                if (!e.from_error()) {
                    std::string src = e.has_position() ? e.position() : std::string{};
                    if (src.empty()) {
                        const std::size_t off = e.offset();
                        std::size_t ln = 1;
                        for (std::size_t i = 0; i < off && i < source.size(); ++i) {
                            if (source[i] == '\n') {
                                ++ln;
                            }
                        }
                        msg = chunkname + ":" + std::to_string(ln) + ": " + msg;
                    }
                }
                result.errors.push_back(std::move(msg));
                return result;
            } catch (const std::invalid_argument& e) {
                result.errors.emplace_back(e.what());
                return result;
            } catch (const std::length_error& e) {
                result.errors.emplace_back(e.what());
                return result;
            } catch (const std::out_of_range& e) {
                result.errors.emplace_back(e.what());
                return result;
            }
            if (!root) {
                result.errors.push_back(chunkname + ": parse failed");
                return result;
            }
            std::string verify_err;
            if (!verify(*root, verify_err)) {
                result.errors.push_back("internal bytecode verification failed: " + verify_err);
                return result;
            }
            result.proto = root;
            result.closure = nullptr;
            return result;
        }

    } // namespace lua
} // namespace ys
