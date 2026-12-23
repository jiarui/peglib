#pragma once

// Internal semantic backend for lowering Lua sparse capture events directly to
// yueshi register bytecode. Public entry point: compile_bytecode() in
// lua/bytecode_compiler.h. Heavy per-rule bodies are non-template member
// functions defined in bytecode_*.cpp; templates below only dispatch by Tag.

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "lua/ast.h"
#include "lua/bytecode.h"
#include "lua/bytecode_compiler.h"
#include "lua/evaluator.h"
#include "lua/lex.h"
#include "lua/parser_grammar.h"
#include "lua/prototype.h"
#include "peglib/semantic_fold.h"

namespace ys
{
    namespace lua
    {
        inline constexpr std::uint32_t kNoInstrPc = 0xFFFFFFFFu;
        inline constexpr std::int32_t kEmptyJumps = -1;

        struct SemListRef {
            std::uint32_t begin{0};
            std::uint32_t count{0};
        };

        struct ExprDesc {
            enum class Kind : std::uint8_t {
                Void, Nil, Bool, Int, Flt, Constant,
                Local, Upvalue, Indexed, Global,
                Relocatable, Call, Vararg, Jump
            };
            Kind kind{Kind::Void};
            std::uint32_t a{0};   // reg / const idx / upvalue idx / table reg / call pc / vararg pc
            std::uint32_t b{0};   // key reg or key const idx / call result base reg
            std::int32_t true_jumps{kEmptyJumps};
            std::int32_t false_jumps{kEmptyJumps};
            std::size_t source_offset{0}; // source byte offset
            bool parenthesized{false};
            bool key_is_const{false}; // Indexed: b is string constant index (GETFIELD)
        };

        struct ExprListSem {
            SemListRef items{}; // arena range of ExprDesc SemValues (count = items.count)
        };

        struct NameRefSem {
            std::string_view text{};
            Attrib attrib{Attrib::None};
            std::size_t start_byte{0};
            std::uint32_t decl_reg{kNoInstrPc};
        };

        struct FieldSem {
            enum class Kind : std::uint8_t { Positional, Bracketed, Named };
            Kind kind{Kind::Positional};
            ExprDesc key{};
            ExprDesc value{};
            std::string_view name{};
            std::size_t start_byte{0};
        };

        struct SuffixSem {
            enum class Kind : std::uint8_t { Field, Index, Args, Method };
            Kind kind{Kind::Field};
            ExprDesc key{};
            ExprListSem list{};
            std::string_view name{};
            std::size_t start_byte{0};
            std::size_t end_byte{0};
        };

        struct ParamListSem {
            SemListRef names{};
            bool is_vararg{false};
        };

        struct FuncNameSem {
            SemListRef fields{};
            std::string_view method{};
            bool has_method{false};
        };

        struct LogicChainCtx {
            std::uint32_t acc_reg{kNoInstrPc};
            std::int32_t end_jumps{kEmptyJumps};
            bool is_and{true};
        };

        struct LocalVar {
            std::string_view name{};
            std::uint32_t reg{0};
            bool is_const{false};
            bool is_close{false};
            bool captured{false};
            bool is_hidden{false};
            std::uint32_t start_pc{0};
            std::uint32_t debug_index{0};
        };

        struct BlockState {
            std::size_t first_local{0};
            std::uint32_t reg_base{0};
            std::size_t base_nactvar{0};
            std::size_t first_label{0};
            std::size_t first_goto{0};
            bool needs_close{false};
        };

        struct LoopCtx {
            std::int32_t break_jumps{kEmptyJumps};
            std::uint32_t close_min_reg{kNoInstrPc};
            bool needs_close{false};
            std::size_t outer_block_count{0};
        };

        struct LabelInfo {
            std::string name;
            std::size_t nactvar{0};
            std::size_t byte_off{0};
            std::uint32_t target_pc{0};
            std::uint32_t close_reg{0};
        };

        struct PendingGoto {
            std::string name;
            std::size_t nactvar{0};
            std::size_t byte_off{0};
            std::uint32_t line{1};
            std::uint32_t jmp_pc{0};
        };

        struct ResolvedGoto {
            std::uint32_t jmp_pc{0};
            std::uint32_t target_pc{0};
            std::uint32_t close_reg{0};
        };

        struct FunctionState {
            FunctionState* parent{nullptr};
            ProtoBuilder proto;
            std::vector<LocalVar> locals;
            std::vector<BlockState> blocks;
            std::vector<LogicChainCtx> logic_stack;
            std::vector<std::uint32_t> chain_watermarks;
            std::vector<LoopCtx> loop_stack;
            std::vector<LabelInfo> labels;
            std::vector<PendingGoto> pending_gotos;
            std::vector<ResolvedGoto> resolved_gotos;
            std::size_t nactvar{0};
            std::uint32_t next_reg{0};
            std::uint32_t max_reg{0};
            bool params_bound{false};
            bool method_self{false};
            std::size_t repeat_defer_depth{0};
        };

        inline Instruction with_a_field(Instruction ins, std::uint32_t a) noexcept
        {
            return (ins & ~(kField8Mask << kAShift)) |
                   ((a & kField8Mask) << kAShift);
        }

        inline Instruction with_c_field(Instruction ins, std::uint32_t c) noexcept
        {
            return (ins & ~(kField8Mask << kCShift)) |
                   ((c & kField8Mask) << kCShift);
        }

        struct StmtMark {
            std::size_t arena_mark{0};
        };

        struct TableBuildCtx {
            std::uint32_t table_reg{kNoInstrPc};
            std::uint32_t next_array_index{1};
        };

        struct SemValue {
            using Var = std::variant<std::monostate, ExprDesc, StreamToken, NameRefSem,
                                     Attrib, FieldSem, SuffixSem, ParamListSem,
                                     FuncNameSem, ExprListSem, SemListRef>;
            Var v{};
            bool present{true};

            SemValue() = default;
            template<class T>
                requires std::is_constructible_v<Var, T&&>
            SemValue(T&& x) : v(std::forward<T>(x)) {}
        };

        class LoweringContext
        {
        public:
            using InputCtx = peg::Context<StreamToken, ParserUser, peg::diag_none>;

            Heap* heap{nullptr};
            std::string chunkname{"input"};
            const InputCtx* in{nullptr};
            std::vector<std::uint32_t> token_lines;
            std::deque<FunctionState> func_stack;
            std::vector<SemValue> arena;
            std::vector<StmtMark> stmt_marks;
            std::vector<TableBuildCtx> table_stack;
            std::uint32_t cur_line{1};
            std::size_t cur_byte_off{0};
            Prototype* built_root{nullptr};

            bool pending_method_self{false};
            bool pending_localfunc_decl{false};
            std::uint32_t exp_rule_depth{0};
            bool lvalue_mode{false};
            std::uint32_t lvalue_exp_depth{0};
            bool in_lvalue_here() const noexcept
            {
                return lvalue_mode && exp_rule_depth == lvalue_exp_depth;
            }

            FunctionState& fs() noexcept { return func_stack.back(); }
            const FunctionState& fs() const noexcept { return func_stack.back(); }

            std::uint32_t line_for_tok(std::size_t tok) const noexcept;
            std::uint32_t line_for_byte(std::size_t byte) const noexcept;
            std::size_t byte_of_tok(std::size_t tok) const noexcept;
            std::size_t end_byte_of_span(peg::Span sp) const noexcept;

            std::uint32_t emit_abc(OpCode op, std::uint32_t a, std::uint32_t b,
                                   std::uint32_t c, bool k = false);
            std::uint32_t emit_abx(OpCode op, std::uint32_t a, std::uint32_t bx);
            std::uint32_t emit_asbx(OpCode op, std::uint32_t a, std::int32_t sbx);
            std::uint32_t emit_j(OpCode op, std::int32_t sj);
            std::uint32_t emit_ax(OpCode op, std::uint32_t ax);

            void note_reg(std::uint32_t r);
            std::uint32_t alloc_reg();
            std::uint32_t alloc_contiguous(std::uint32_t n);
            void release_to_local_watermark();
            void push_function(bool method_self);
            void bind_function_params(const ParamListSem& pl, bool implicit_self);

            void enter_block();
            void leave_block();
            void mark_block_captured(std::uint32_t local_reg);
            void enter_table();

            std::optional<ExprDesc> lookup_local_or_upvalue(std::string_view name);
            ExprDesc resolve_var(std::string_view name, std::size_t byte_off);
            ExprDesc resolve_var_in(FunctionState& fn, std::string_view name,
                                    bool& out_const);
            std::optional<std::size_t> active_local_index_by_reg(std::uint32_t reg) const;

            void exp2reg(const ExprDesc& e, std::uint32_t dst);
            std::uint32_t exp2anyreg(const ExprDesc& e);
            ExprDesc exp2freshreg(const ExprDesc& e);
            void reserve_through(std::uint32_t end_reg);
            void patch_instr_c(std::uint32_t pc, std::uint32_t c_code);
            void emit_load_nil_range(std::uint32_t first_reg, std::uint32_t count);
            void emit_move_open(std::uint32_t dst, std::uint32_t src);
            void emit_parallel_move(const std::vector<std::uint32_t>& srcs,
                                    const std::vector<std::uint32_t>& dsts,
                                    std::uint32_t scratch_reg = kNoInstrPc);

            std::int32_t emit_jump();
            void link_jump(std::int32_t& head, std::int32_t pc);
            void patch_jump_list(std::int32_t head, std::uint64_t target_pc);
            void set_jmp_sj(std::uint32_t pc, std::int32_t sj);
            std::uint32_t finish_loop_tail(std::int32_t exit_jumps, bool needs_fallthrough_skip);
            void resolve_function_gotos(FunctionState& f, std::uint32_t epilogue_return_pc);

            ExprDesc emit_unop_expr(UnOpKind kind, const ExprDesc& operand,
                                    std::size_t src_off);
            ExprDesc emit_binop_expr(BinOpKind kind, const ExprDesc& lhs,
                                     const ExprDesc& rhs, std::size_t src_off);
            ExprDesc emit_cmp_jump_expr(BinOpKind kind, const ExprDesc& lhs,
                                        const ExprDesc& rhs, std::size_t src_off);

            void emit_set_int_key(std::uint32_t table_reg, long long key,
                                  const ExprDesc& val);
            void emit_set_const_key(std::uint32_t table_reg, std::uint32_t key_const,
                                    const ExprDesc& val);
            std::uint32_t emit_get_const_key(const ExprDesc& table_obj,
                                             std::uint32_t key_const);
            // Places `want` adjusted values into [target_base, target_base+want),
            // evaluating every item in `list` for side effects.
            void emit_list_fixed(const ExprListSem& list, std::uint32_t target_base,
                                 std::uint32_t want);
            // Places a sequence starting at returned seq_base and sets frame.top
            // to one past its last value. Slots [seq_base-3, seq_base) are reserved
            // scratch registers >= locals.size(). out_ml receives whether the last
            // item was a non-parenthesized Call/Vararg.
            std::uint32_t emit_list_open(const ExprListSem& list, bool* out_ml = nullptr);
            std::uint32_t emit_self_pair(std::uint32_t obj_r, std::string_view method,
                                         std::size_t src_off);
            ExprDesc emit_method_call_after_self(std::uint32_t s_func,
                                                const ExprListSem& list,
                                                std::size_t src_off);
            ExprDesc emit_call_after_args(const ExprDesc& fn, const ExprListSem& args,
                                          std::size_t src_off);
        };

        class BytecodeBackend : public peg::SemanticBackendBase
        {
        public:
            using Grammar = parserconv::LuaParser;
            using InputCtx = peg::Context<StreamToken, ParserUser, peg::diag_none>;
            using SemLog = typename peg::detail::CaptureContext<InputCtx, true>::Log;
            using SemCursor = peg::detail::EventCursor<SemLog>;
            using value_type = SemValue;

            LoweringContext& lc;

            explicit BytecodeBackend(LoweringContext& l) : lc(l) {}

            SemValue make_list(InputCtx&, const SemValue* items, std::size_t n)
            {
                const std::uint32_t begin = static_cast<std::uint32_t>(lc.arena.size());
                for (std::size_t i = 0; i < n; ++i) lc.arena.push_back(items[i]);
                return SemValue{SemListRef{begin, static_cast<std::uint32_t>(n)}};
            }

            SemValue make_optional(InputCtx&, SemValue v, bool present)
            {
                if (!present) v = SemValue{};
                v.present = present;
                return v;
            }

            template<class E>
            SemValue leaf(InputCtx& in, peg::Span sp)
            {
                lc.cur_line = lc.line_for_tok(sp.start);
                lc.cur_byte_off = lc.byte_of_tok(sp.start);
                return SemValue{in.at(sp.start)};
            }

            template<class Tag>
            void rule_enter(InputCtx&, std::optional<peg::Span> span)
            {
                if (span) {
                    lc.cur_line = lc.line_for_tok(span->start);
                    lc.cur_byte_off = lc.byte_of_tok(span->start);
                }
                if constexpr (std::is_same_v<Tag, typename Grammar::funcbody_tag>) {
                    lc.push_function(lc.pending_method_self);
                    lc.pending_method_self = false;
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_localfunc_tag>) {
                    lc.pending_localfunc_decl = true;
                } else if constexpr (std::is_same_v<Tag, typename Grammar::exp_tag>) {
                    ++lc.exp_rule_depth;
                } else if constexpr (std::is_same_v<Tag, typename Grammar::block_tag>) {
                    lc.enter_block();
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_tag> ||
                                     std::is_same_v<Tag, typename Grammar::retstat_tag>) {
                    lc.stmt_marks.push_back(StmtMark{lc.arena.size()});
                } else if constexpr (std::is_same_v<Tag, typename Grammar::tableconstructor_tag>) {
                    lc.enter_table();
                }
            }

            template<class Tag>
            struct custom_rule : std::false_type {};

            template<class Tag>
            SemValue rule_fold(InputCtx& in, std::optional<peg::Span> span_opt,
                               const SemValue* args, std::size_t n)
            {
                peg::Span sp = span_opt.value_or(peg::Span{0, 0});
                if (span_opt) {
                    lc.cur_line = lc.line_for_tok(sp.start);
                    lc.cur_byte_off = lc.byte_of_tok(sp.start);
                }
                if constexpr (std::is_same_v<Tag, typename Grammar::exp_tag>) {
                    if (lc.exp_rule_depth > 0) --lc.exp_rule_depth;
                }

                if constexpr (!Tag::template has_action<Grammar>()) {
                    if constexpr (std::is_same_v<Tag, typename Grammar::args_tag>) {
                        return fold_args_wrap(args, n, sp.start);
                    } else if constexpr (std::is_same_v<Tag, typename Grammar::parlist_tag>) {
                        return fold_parlist_bind(args, n);
                    } else if constexpr (std::is_same_v<Tag, typename Grammar::primary_tag>) {
                        return fold_primary_wrap(args, n);
                    } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_tag>) {
                        (void)args; (void)n;
                        pop_stmt_mark_cleanup();
                        return SemValue{};
                    } else {
                        return (n > 0) ? args[0] : SemValue{};
                    }
                } else if constexpr (peg::detail::capture_chain_v<Grammar, Tag, true>) {
                    return n > 0 ? args[0] : SemValue{};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::nil_tag>) {
                    return make_simple_kind(ExprDesc::Kind::Nil, 0, sp.start);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::true__tag>) {
                    return make_simple_kind(ExprDesc::Kind::Bool, 1, sp.start);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::false__tag>) {
                    return make_simple_kind(ExprDesc::Kind::Bool, 0, sp.start);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::dots_tag>) {
                    return fold_dots(sp.start);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::number_tag>) {
                    return fold_number(in, sp.start);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::literal_string_tag>) {
                    return fold_string(in, sp.start);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::name_token_tag>) {
                    return fold_name_token(in, sp.start);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::namelist_tag>) {
                    return fold_namelist(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::parlist_names_tag>) {
                    return fold_parlist_names(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::parlist_dots_tag>) {
                    return fold_parlist_dots();
                } else if constexpr (std::is_same_v<Tag, typename Grammar::field_named_tag>) {
                    return fold_field_named(args, n, sp);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::field_bracketed_tag>) {
                    return fold_field_bracketed(args, n, sp);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::field_positional_tag>) {
                    return fold_field_positional(args, n, sp);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::tableconstructor_tag>) {
                    return fold_tableconstructor(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::args_paren_tag>) {
                    return fold_args_paren(args, n, sp.start);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::primary_parens_tag>) {
                    return fold_primary_parens(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::suffix_field_tag>) {
                    return fold_suffix_field(args, n, sp);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::suffix_index_tag>) {
                    return fold_suffix_index(args, n, sp);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::funcbody_tag>) {
                    return fold_funcbody(span_opt, args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::functiondef_tag>) {
                    return n > 0 ? args[0] : SemValue{};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::pow_exp_tag>) {
                    return fold_pow_exp(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::unop_exp_tag>) {
                    return fold_unop_exp(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::concat_exp_tag>) {
                    return fold_concat_exp(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::block_tag>) {
                    return fold_block(span_opt);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::attrib_tag>) {
                    return fold_attrib(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::attnamelist_tag>) {
                    return fold_attnamelist(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_local_tag>) {
                    return fold_stat_local(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_localfunc_tag>) {
                    return fold_stat_localfunc(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::funcname_tag>) {
                    return fold_funcname(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_function_tag>) {
                    return fold_stat_function(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_call_tag>) {
                    return fold_stat_call(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::retstat_tag>) {
                    return fold_retstat(args, n);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_empty_tag> ||
                                     std::is_same_v<Tag, typename Grammar::stat_do_tag>) {
                    return SemValue{};
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_break_tag>) {
                    return fold_stat_break(sp);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_goto_tag>) {
                    return fold_stat_goto(args, n, sp);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_label_tag>) {
                    return fold_stat_label(in, args, n, sp);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::chunk_tag>) {
                    return fold_chunk();
                } else {
                    throw LuaError("bytecode lowering: unsupported rule in backend",
                                   lc.byte_of_tok(sp.start));
                }
            }

            template<class Tag>
            SemValue custom_fold(InputCtx& in, const auto& log, auto& cursor,
                                 peg::Span span, std::uint32_t end)
            {
                if constexpr (std::is_same_v<Tag, typename Grammar::explist_tag>) {
                    return fold_explist_custom(in, log, cursor);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::fieldlist_tag>) {
                    return fold_fieldlist_custom(in, log, cursor);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::prefixexp_tag>) {
                    return fold_prefixexp_custom(in, log, cursor);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_assign_tag>) {
                    return fold_assign_list_custom(in, log, cursor, span, false);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_assign1_tag>) {
                    return fold_assign_list_custom(in, log, cursor, span, true);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_if_tag>) {
                    return fold_stat_if_custom(in, log, cursor, span, end);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_while_tag>) {
                    return fold_stat_while_custom(in, log, cursor, span, end);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_repeat_tag>) {
                    return fold_stat_repeat_custom(in, log, cursor, span, end);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_numfor_tag>) {
                    return fold_stat_numfor_custom(in, log, cursor, span, end);
                } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_genfor_tag>) {
                    return fold_stat_genfor_custom(in, log, cursor, span, end);
                } else {
                    (void)span; (void)end;
                    return SemValue{};
                }
            }

            template<class LevelTag>
            void chain_begin(InputCtx& in);

            template<class LevelTag>
            SemValue chain_pre_rhs(InputCtx& in, SemValue acc, const SemValue& op);

            template<class LevelTag>
            SemValue chain_step(InputCtx& in, std::size_t rhs_tok, SemValue acc,
                               SemValue op, SemValue rhs);

            template<class LevelTag>
            SemValue chain_finish(InputCtx& in, SemValue acc);

            // Non-template workers (defined in bytecode_compiler.cpp / bytecode_expr.cpp / bytecode_stmt.cpp).
            void pop_stmt_mark_cleanup();
            SemValue make_simple_kind(ExprDesc::Kind kind, long long imm, std::size_t start_tok);
            SemValue fold_dots(std::size_t tok);
            SemValue fold_number(InputCtx& in, std::size_t tok);
            SemValue fold_string(InputCtx& in, std::size_t tok);
            SemValue fold_name_token(InputCtx& in, std::size_t tok);
            SemValue fold_namelist(const SemValue* args, std::size_t n);
            SemValue fold_parlist_names(const SemValue* args, std::size_t n);
            SemValue fold_parlist_dots();
            SemValue fold_field_named(const SemValue* args, std::size_t n, peg::Span sp);
            SemValue fold_field_bracketed(const SemValue* args, std::size_t n, peg::Span sp);
            SemValue fold_field_positional(const SemValue* args, std::size_t n, peg::Span sp);
            SemValue fold_tableconstructor(const SemValue* args, std::size_t n);
            SemValue fold_args_paren(const SemValue* args, std::size_t n, std::size_t start_tok);
            SemValue fold_primary_parens(const SemValue* args, std::size_t n);
            SemValue fold_suffix_field(const SemValue* args, std::size_t n, peg::Span sp);
            SemValue fold_suffix_index(const SemValue* args, std::size_t n, peg::Span sp);
            ExprDesc prefix_field_value(const ExprDesc& obj, std::string_view name,
                                        std::size_t start_byte);
            ExprDesc prefix_field_lvalue(const ExprDesc& obj, std::string_view name,
                                         std::size_t start_byte);
            ExprDesc prefix_index_value(const ExprDesc& obj, const ExprDesc& key,
                                        std::size_t start_byte);
            ExprDesc prefix_index_lvalue(const ExprDesc& obj, const ExprDesc& key,
                                         std::size_t start_byte);            SemValue fold_funcbody(std::optional<peg::Span> span, const SemValue* args, std::size_t n);
            SemValue fold_pow_exp(const SemValue* args, std::size_t n);
            SemValue fold_unop_exp(const SemValue* args, std::size_t n);
            SemValue fold_concat_exp(const SemValue* args, std::size_t n);
            SemValue fold_block(std::optional<peg::Span> span);
            SemValue fold_attrib(const SemValue* args, std::size_t n);
            SemValue fold_attnamelist(const SemValue* args, std::size_t n);
            SemValue fold_stat_local(const SemValue* args, std::size_t n);
            SemValue fold_stat_localfunc(const SemValue* args, std::size_t n);
            SemValue fold_funcname(const SemValue* args, std::size_t n);
            SemValue fold_stat_function(const SemValue* args, std::size_t n);
            void do_assignment(const std::vector<ExprDesc>& targets,
                               const ExprListSem& values, std::size_t src_off);            SemValue fold_stat_call(const SemValue* args, std::size_t n);
            SemValue fold_retstat(const SemValue* args, std::size_t n);
            SemValue fold_chunk();

            SemValue fold_args_wrap(const SemValue* args, std::size_t n, std::size_t start_tok);
            SemValue fold_primary_wrap(const SemValue* args, std::size_t n);
            SemValue fold_parlist_bind(const SemValue* args, std::size_t n);
            void emit_table_field_write(const FieldSem& f, bool is_last);

            SemValue logic_chain_pre(bool is_and, SemValue acc);
            SemValue logic_chain_step(bool is_and, SemValue rhs);
            SemValue logic_chain_finish(SemValue acc);
            SemValue arith_chain_step(BinOpKind kind, SemValue acc, SemValue rhs);

            SemValue fold_explist_custom(InputCtx& in, const auto& log, auto& cursor);
            SemValue fold_fieldlist_custom(InputCtx& in, const auto& log, auto& cursor);
            SemValue fold_prefixexp_custom(InputCtx& in, const auto& log, auto& cursor);
            SemValue fold_assign_list_custom(InputCtx& in, const auto& log, auto& cursor,
                                             peg::Span span, bool single);

            SemValue fold_stat_break(peg::Span sp);
            SemValue fold_stat_goto(const SemValue* args, std::size_t n, peg::Span sp);
            SemValue fold_stat_label(InputCtx& in, const SemValue* args, std::size_t n,
                                     peg::Span sp);
            SemValue fold_stat_if_custom(InputCtx& in, const SemLog& log, SemCursor& cursor,
                                         peg::Span span, std::uint32_t end);
            SemValue fold_stat_while_custom(InputCtx& in, const SemLog& log, SemCursor& cursor,
                                            peg::Span span, std::uint32_t end);
            SemValue fold_stat_repeat_custom(InputCtx& in, const SemLog& log, SemCursor& cursor,
                                             peg::Span span, std::uint32_t end);
            SemValue fold_stat_numfor_custom(InputCtx& in, const SemLog& log, SemCursor& cursor,
                                             peg::Span span, std::uint32_t end);
            SemValue fold_stat_genfor_custom(InputCtx& in, const SemLog& log, SemCursor& cursor,
                                             peg::Span span, std::uint32_t end);
        };

        inline SemValue BytecodeBackend::fold_explist_custom(InputCtx& in,
                                                              const auto& log,
                                                              auto& cursor)
        {
            auto fold_exp_item = [&]() -> ExprDesc {
                SemValue sv = peg::fold_semantic_rule<Grammar, typename Grammar::exp_tag>(
                    *this, in, log, cursor);
                return std::get<ExprDesc>(sv.v);
            };

            ExprDesc first = fold_exp_item();
            const auto& ev = *cursor;
            if (ev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::repetition))
                throw std::logic_error("explist missing repetition event");
            const std::uint32_t count = ev.auxiliary;
            const std::uint32_t rep_end = ev.subtree_end;
            ++cursor;
            const std::uint32_t total = count + 1;


            std::vector<SemValue> vals;
            vals.reserve(total);
            vals.emplace_back(count == 0 ? first : lc.exp2freshreg(first));
            for (std::uint32_t i = 0; i < count; ++i) {
                ExprDesc e = fold_exp_item();
                if (i + 1 < count) e = lc.exp2freshreg(e);
                vals.emplace_back(e);
            }

            peg::detail::sem_expect_cursor(cursor.index(), rep_end);
            const std::uint32_t begin = static_cast<std::uint32_t>(lc.arena.size());
            for (auto& v : vals) lc.arena.push_back(std::move(v));
            ExprListSem out;
            out.items = SemListRef{begin, total};
            return SemValue{out};
        }

        inline SemValue BytecodeBackend::fold_fieldlist_custom(InputCtx& in,
                                                                const auto& log,
                                                                auto& cursor)
        {
            auto fold_field_item = [&]() -> FieldSem {
                SemValue sv = peg::fold_semantic_rule<Grammar, typename Grammar::field_tag>(
                    *this, in, log, cursor);
                return std::get<FieldSem>(sv.v);
            };

            const std::uint32_t field_wm = lc.fs().next_reg;
            FieldSem first = fold_field_item();
            const auto& ev = *cursor;
            if (ev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::repetition))
                throw std::logic_error("fieldlist missing repetition event");
            const std::uint32_t count = ev.auxiliary;
            const std::uint32_t rep_end = ev.subtree_end;
            ++cursor;

            emit_table_field_write(first, count == 0);
            lc.fs().next_reg = field_wm;
            for (std::uint32_t i = 0; i < count; ++i) {
                FieldSem f = fold_field_item();
                emit_table_field_write(f, i + 1 == count);
                lc.fs().next_reg = field_wm;
            }
            peg::detail::sem_expect_cursor(cursor.index(), rep_end);
            return SemValue{};
        }

        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::explist_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::fieldlist_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::prefixexp_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::stat_assign_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::stat_assign1_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::stat_if_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::stat_while_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::stat_repeat_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::stat_numfor_tag> : std::true_type {};
        template<>
        struct BytecodeBackend::custom_rule<parserconv::LuaParser::stat_genfor_tag> : std::true_type {};

        inline SemValue BytecodeBackend::fold_prefixexp_custom(InputCtx& in,
                                                                const auto& log,
                                                                auto& cursor)
        {
            SemValue psv = peg::fold_semantic_rule<Grammar, typename Grammar::primary_tag>(
                *this, in, log, cursor);
            ExprDesc acc = std::get<ExprDesc>(psv.v);

            const auto& rev = *cursor;
            if (rev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::repetition))
                throw std::logic_error("prefixexp missing repetition event");
            const std::uint32_t count = rev.auxiliary;
            const std::uint32_t rep_end = rev.subtree_end;
            ++cursor;

            for (std::uint32_t i = 0; i < count; ++i) {
                const bool is_last = (i + 1 == count);
                const auto& cev = *cursor;
                if (cev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::choice))
                    throw std::logic_error("prefixexp missing choice event");
                const std::uint32_t winner = cev.auxiliary;
                const std::uint32_t choice_end = cev.subtree_end;
                ++cursor;

                if (winner == 0) {
                    SemValue sv = peg::fold_semantic_rule<Grammar,
                        typename Grammar::suffix_field_tag>(*this, in, log, cursor);
                    peg::detail::sem_expect_cursor(cursor.index(), choice_end);
                    const SuffixSem suf = std::get<SuffixSem>(sv.v);
                    acc = (lc.in_lvalue_here() && is_last)
                        ? prefix_field_lvalue(acc, suf.name, suf.start_byte)
                        : prefix_field_value(acc, suf.name, suf.start_byte);
                } else if (winner == 1) {
                    SemValue sv = peg::fold_semantic_rule<Grammar,
                        typename Grammar::suffix_index_tag>(*this, in, log, cursor);
                    peg::detail::sem_expect_cursor(cursor.index(), choice_end);
                    const SuffixSem suf = std::get<SuffixSem>(sv.v);
                    acc = (lc.in_lvalue_here() && is_last)
                        ? prefix_index_lvalue(acc, suf.key, suf.start_byte)
                        : prefix_index_value(acc, suf.key, suf.start_byte);
                } else if (winner == 2) {
                    SemValue sv = peg::fold_semantic_rule<Grammar,
                        typename Grammar::args_tag>(*this, in, log, cursor);
                    peg::detail::sem_expect_cursor(cursor.index(), choice_end);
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
                    const auto& mev = *cursor;
                    if (mev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::rule))
                        throw std::logic_error("suffix_method missing rule event");
                    const std::uint32_t mstart = static_cast<std::uint32_t>(mev.source_start);
                    const std::uint32_t mend = mev.subtree_end;
                    ++cursor;
                    lc.cur_line = lc.line_for_tok(mstart);

                    SemValue nmsv = peg::fold_semantic_rule<Grammar,
                        typename Grammar::name_token_tag>(*this, in, log, cursor);
                    const std::string_view mname = std::get<NameRefSem>(nmsv.v).text;
                    if (lc.in_lvalue_here() && is_last) {
                        (void)peg::fold_semantic_rule<Grammar, typename Grammar::args_tag>(
                            *this, in, log, cursor);
                        ExprDesc bad{};
                        bad.kind = ExprDesc::Kind::Call;
                        bad.a = kNoInstrPc;
                        bad.source_offset = lc.byte_of_tok(mstart);
                        acc = bad;
                    } else {
                        const std::size_t mbyte = lc.byte_of_tok(mstart);
                        const std::uint32_t obj_r = lc.exp2anyreg(acc);
                        const std::uint32_t s_func = lc.emit_self_pair(obj_r, mname, mbyte);
                        SemValue asv = peg::fold_semantic_rule<Grammar,
                            typename Grammar::args_tag>(*this, in, log, cursor);
                        const SuffixSem asuf = std::get<SuffixSem>(asv.v);
                        ExprDesc call = lc.emit_method_call_after_self(
                            s_func, asuf.list, mbyte);
                        acc = is_last ? call : lc.exp2freshreg(call);
                    }
                    peg::detail::sem_expect_cursor(cursor.index(), mend);
                } else {
                    throw std::logic_error("prefixexp bad suffix winner");
                }
            }
            peg::detail::sem_expect_cursor(cursor.index(), rep_end);
            return SemValue{acc};
        }

        inline SemValue BytecodeBackend::fold_assign_list_custom(InputCtx& in,
                                                                  const auto& log,
                                                                  auto& cursor,
                                                                  peg::Span span,
                                                                  bool single)
        {
            std::vector<ExprDesc> targets;
            {
                struct Guard {
                    LoweringContext& lc;
                    std::uint32_t prev_depth;
                    explicit Guard(LoweringContext& l)
                        : lc(l), prev_depth(l.lvalue_exp_depth)
                    {
                        lc.lvalue_mode = true;
                        lc.lvalue_exp_depth = l.exp_rule_depth;
                    }
                    ~Guard()
                    {
                        lc.lvalue_mode = false;
                        lc.lvalue_exp_depth = prev_depth;
                    }
                } guard{lc};

                SemValue first = peg::fold_semantic_rule<Grammar, typename Grammar::prefixexp_tag>(
                    *this, in, log, cursor);
                targets.push_back(std::get<ExprDesc>(first.v));
                if (!single) {
                    const auto& rev = *cursor;
                    if (rev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::repetition))
                        throw std::logic_error("stat_assign missing repetition event");
                    const std::uint32_t count = rev.auxiliary;
                    const std::uint32_t rep_end = rev.subtree_end;
                    ++cursor;
                    targets.reserve(static_cast<std::size_t>(count) + 1);
                    for (std::uint32_t i = 0; i < count; ++i) {
                        SemValue sv = peg::fold_semantic_rule<Grammar,
                            typename Grammar::prefixexp_tag>(*this, in, log, cursor);
                        targets.push_back(std::get<ExprDesc>(sv.v));
                    }
                    peg::detail::sem_expect_cursor(cursor.index(), rep_end);
                }
            }

            SemValue expsv = peg::fold_semantic_rule<Grammar, typename Grammar::explist_tag>(
                *this, in, log, cursor);
            const ExprListSem values = std::get<ExprListSem>(expsv.v);
            do_assignment(targets, values, lc.byte_of_tok(span.start));
            return SemValue{};
        }

        // Chain hooks: templates only on LevelTag, forwarding to non-template helpers.
        template<class LevelTag>
        void BytecodeBackend::chain_begin(InputCtx&)
        {
            lc.fs().chain_watermarks.push_back(lc.fs().next_reg);
            if constexpr (std::is_same_v<LevelTag, typename Grammar::and_exp_tag>) {
                lc.fs().logic_stack.push_back(LogicChainCtx{kNoInstrPc, kEmptyJumps, true});
            } else if constexpr (std::is_same_v<LevelTag, typename Grammar::or_exp_tag>) {
                lc.fs().logic_stack.push_back(LogicChainCtx{kNoInstrPc, kEmptyJumps, false});
            }
        }

        template<class LevelTag>
        SemValue BytecodeBackend::chain_pre_rhs(InputCtx&, SemValue acc, const SemValue&)
        {
            if constexpr (std::is_same_v<LevelTag, typename Grammar::and_exp_tag> ||
                          std::is_same_v<LevelTag, typename Grammar::or_exp_tag>) {
                return logic_chain_pre(std::is_same_v<LevelTag, typename Grammar::and_exp_tag>,
                                       std::move(acc));
            } else {
                return acc;
            }
        }

        template<class LevelTag>
        SemValue BytecodeBackend::chain_step(InputCtx&, std::size_t rhs_tok, SemValue acc,
                                            SemValue op, SemValue rhs)
        {
            const std::uint32_t wm = lc.fs().chain_watermarks.empty()
                ? 0 : lc.fs().chain_watermarks.back();
            auto reclaim = [&](SemValue v) -> SemValue {
                const ExprDesc& e = std::get<ExprDesc>(v.v);
                if (e.kind == ExprDesc::Kind::Local) {
                    lc.fs().next_reg = std::max(e.a + 1, wm);
                } else if (e.kind == ExprDesc::Kind::Jump) {
                    lc.fs().next_reg = wm;
                }
                return v;
            };
            if constexpr (std::is_same_v<LevelTag, typename Grammar::and_exp_tag> ||
                          std::is_same_v<LevelTag, typename Grammar::or_exp_tag>) {
                (void)op;
                lc.cur_line = lc.line_for_tok(rhs_tok);
                return reclaim(logic_chain_step(
                    std::is_same_v<LevelTag, typename Grammar::and_exp_tag>,
                    std::move(rhs)));
            } else {
                const StreamToken& tok = std::get<StreamToken>(op.v);
                lc.cur_line = lc.line_for_tok(rhs_tok);
                BinOpKind kind = BinOpKind::Add;
                if constexpr (std::is_same_v<LevelTag, typename Grammar::mul_exp_tag>)
                    kind = Grammar::mul_kind(tok);
                else if constexpr (std::is_same_v<LevelTag, typename Grammar::add_exp_tag>)
                    kind = Grammar::add_kind(tok);
                else if constexpr (std::is_same_v<LevelTag, typename Grammar::shift_exp_tag>)
                    kind = Grammar::shift_kind(tok);
                else if constexpr (std::is_same_v<LevelTag, typename Grammar::band_exp_tag>)
                    kind = BinOpKind::BAnd;
                else if constexpr (std::is_same_v<LevelTag, typename Grammar::bxor_exp_tag>)
                    kind = BinOpKind::BXor;
                else if constexpr (std::is_same_v<LevelTag, typename Grammar::bor_exp_tag>)
                    kind = BinOpKind::BOr;
                else if constexpr (std::is_same_v<LevelTag, typename Grammar::concat_exp_tag>)
                    kind = BinOpKind::Concat;
                else if constexpr (std::is_same_v<LevelTag, typename Grammar::rel_exp_tag>) {
                    BinOpKind rk = Grammar::rel_kind(tok);
                    return reclaim(SemValue{lc.emit_cmp_jump_expr(
                        rk, std::get<ExprDesc>(acc.v), std::get<ExprDesc>(rhs.v),
                        lc.byte_of_tok(rhs_tok))});
                }
                return reclaim(SemValue{lc.emit_binop_expr(
                    kind, std::get<ExprDesc>(acc.v), std::get<ExprDesc>(rhs.v),
                    lc.byte_of_tok(rhs_tok))});
            }
        }

        template<class LevelTag>
        SemValue BytecodeBackend::chain_finish(InputCtx&, SemValue acc)
        {
            SemValue out = std::move(acc);
            if constexpr (std::is_same_v<LevelTag, typename Grammar::and_exp_tag> ||
                          std::is_same_v<LevelTag, typename Grammar::or_exp_tag>) {
                out = logic_chain_finish(std::move(out));
            }
            if (!lc.fs().chain_watermarks.empty()) {
                const std::uint32_t wm = lc.fs().chain_watermarks.back();
                lc.fs().chain_watermarks.pop_back();
                const ExprDesc& e = std::get<ExprDesc>(out.v);
                if (e.kind == ExprDesc::Kind::Local && e.a >= lc.fs().locals.size()) {
                    lc.fs().next_reg = std::max(e.a + 1, wm);
                }
            }
            return out;
        }

    } // namespace lua
} // namespace ys
