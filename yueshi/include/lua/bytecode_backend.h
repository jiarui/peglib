#pragma once

// Internal semantic backend for lowering Lua RecognitionTable reductions directly
// to yueshi register bytecode: fixed value_type SemanticActions implemented
// directly (enter/reduce/reduce_custom/leaf/list/optional/chain hooks).
// Public entry point: compile_bytecode() in lua/bytecode_compiler.h.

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
#include <peglib/parse.h>

namespace ys
{
namespace lua
{
inline constexpr std::uint32_t kNoInstrPc = 0xFFFFFFFFu;
inline constexpr std::int32_t kEmptyJumps = -1;

struct SemListRef
{
    std::uint32_t begin{0};
    std::uint32_t count{0};
};

struct ExprDesc
{
    enum class Kind : std::uint8_t
    {
        Void,
        Nil,
        Bool,
        Int,
        Flt,
        Constant,
        Local,
        Upvalue,
        Indexed,
        Global,
        Relocatable,
        Call,
        Vararg,
        Jump
    };
    Kind kind{Kind::Void};
    std::uint32_t a{0}; // reg / const idx / upvalue idx / table reg / call pc / vararg pc
    std::uint32_t b{0}; // key reg or key const idx / call result base reg
    std::int32_t true_jumps{kEmptyJumps};
    std::int32_t false_jumps{kEmptyJumps};
    std::size_t source_offset{0}; // source byte offset
    bool parenthesized{false};
    bool key_is_const{false}; // Indexed: b is string constant index (GETFIELD)
};

struct ExprListSem
{
    SemListRef items{}; // arena range of ExprDesc SemValues (count = items.count)
};

struct NameRefSem
{
    std::string_view text{};
    Attrib attrib{Attrib::None};
    std::size_t start_byte{0};
    std::uint32_t decl_reg{kNoInstrPc};
};

struct FieldSem
{
    enum class Kind : std::uint8_t
    {
        Positional,
        Bracketed,
        Named
    };
    Kind kind{Kind::Positional};
    ExprDesc key{};
    ExprDesc value{};
    std::string_view name{};
    std::size_t start_byte{0};
};

struct SuffixSem
{
    enum class Kind : std::uint8_t
    {
        Field,
        Index,
        Args,
        Method
    };
    Kind kind{Kind::Field};
    ExprDesc key{};
    ExprListSem list{};
    std::string_view name{};
    std::size_t start_byte{0};
    std::size_t end_byte{0};
};

struct ParamListSem
{
    SemListRef names{};
    bool is_vararg{false};
};

struct FuncNameSem
{
    SemListRef fields{};
    std::string_view method{};
    bool has_method{false};
};

struct LogicChainCtx
{
    std::uint32_t acc_reg{kNoInstrPc};
    std::int32_t end_jumps{kEmptyJumps};
    bool is_and{true};
};

struct LocalVar
{
    std::string_view name{};
    std::uint32_t reg{0};
    bool is_const{false};
    bool is_close{false};
    bool captured{false};
    bool is_hidden{false};
    std::uint32_t start_pc{0};
    std::uint32_t debug_index{0};
};

struct BlockState
{
    std::size_t first_local{0};
    std::uint32_t reg_base{0};
    std::size_t base_nactvar{0};
    std::size_t first_label{0};
    std::size_t first_goto{0};
    bool needs_close{false};
};

struct LoopCtx
{
    std::int32_t break_jumps{kEmptyJumps};
    std::uint32_t close_min_reg{kNoInstrPc};
    bool needs_close{false};
    std::size_t outer_block_count{0};
};

struct LabelInfo
{
    std::string name;
    std::size_t nactvar{0};
    std::size_t byte_off{0};
    std::uint32_t target_pc{0};
    std::uint32_t close_reg{0};
};

struct PendingGoto
{
    std::string name;
    std::size_t nactvar{0};
    std::size_t byte_off{0};
    std::uint32_t line{1};
    std::uint32_t jmp_pc{0};
};

struct ResolvedGoto
{
    std::uint32_t jmp_pc{0};
    std::uint32_t target_pc{0};
    std::uint32_t close_reg{0};
};

struct FunctionState
{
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
    return (ins & ~(kField8Mask << kAShift)) | ((a & kField8Mask) << kAShift);
}

inline Instruction with_c_field(Instruction ins, std::uint32_t c) noexcept
{
    return (ins & ~(kField8Mask << kCShift)) | ((c & kField8Mask) << kCShift);
}

struct StmtMark
{
    std::size_t arena_mark{0};
};

struct TableBuildCtx
{
    std::uint32_t table_reg{kNoInstrPc};
    std::uint32_t next_array_index{1};
};

struct SemValue
{
    using Var = std::variant<std::monostate,
                             ExprDesc,
                             StreamToken,
                             NameRefSem,
                             Attrib,
                             FieldSem,
                             SuffixSem,
                             ParamListSem,
                             FuncNameSem,
                             ExprListSem,
                             SemListRef>;
    Var v{};
    bool present{true};

    SemValue() = default;
    template<class T>
        requires std::is_constructible_v<Var, T&&>
    SemValue(T&& x) : v(std::forward<T>(x))
    {}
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

    std::uint32_t
    emit_abc(OpCode op, std::uint32_t a, std::uint32_t b, std::uint32_t c, bool k = false);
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
    ExprDesc resolve_var_in(FunctionState& fn, std::string_view name, bool& out_const);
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

    ExprDesc emit_unop_expr(UnOpKind kind, const ExprDesc& operand, std::size_t src_off);
    ExprDesc
    emit_binop_expr(BinOpKind kind, const ExprDesc& lhs, const ExprDesc& rhs, std::size_t src_off);
    ExprDesc emit_cmp_jump_expr(BinOpKind kind,
                                const ExprDesc& lhs,
                                const ExprDesc& rhs,
                                std::size_t src_off);

    void emit_set_int_key(std::uint32_t table_reg, long long key, const ExprDesc& val);
    void emit_set_const_key(std::uint32_t table_reg, std::uint32_t key_const, const ExprDesc& val);
    std::uint32_t emit_get_const_key(const ExprDesc& table_obj, std::uint32_t key_const);
    // Places `want` adjusted values into [target_base, target_base+want),
    // evaluating every item in `list` for side effects.
    void emit_list_fixed(const ExprListSem& list, std::uint32_t target_base, std::uint32_t want);
    // Places a sequence starting at returned seq_base and sets frame.top
    // to one past its last value. Slots [seq_base-3, seq_base) are reserved
    // scratch registers >= locals.size(). out_ml receives whether the last
    // item was a non-parenthesized Call/Vararg.
    std::uint32_t emit_list_open(const ExprListSem& list, bool* out_ml = nullptr);
    std::uint32_t emit_self_pair(std::uint32_t obj_r, std::string_view method, std::size_t src_off);
    ExprDesc
    emit_method_call_after_self(std::uint32_t s_func, const ExprListSem& list, std::size_t src_off);
    ExprDesc emit_call_after_args(const ExprDesc& fn, const ExprListSem& args, std::size_t src_off);
};

template<class Tag>
inline constexpr bool kBytecodeCustomRule =
    std::is_same_v<Tag, typename parserconv::LuaParser::explist_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::fieldlist_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::prefixexp_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::stat_assign_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::stat_assign1_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::stat_if_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::stat_while_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::stat_repeat_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::stat_numfor_tag> ||
    std::is_same_v<Tag, typename parserconv::LuaParser::stat_genfor_tag>;

class BytecodeBackend
{
public:
    using Grammar = parserconv::LuaParser;
    using InputCtx = peg::Context<StreamToken, ParserUser, peg::diag_none>;
    using value_type = SemValue;

    LoweringContext& lc;

    std::size_t enter_calls = 0;
    std::size_t reduce_calls = 0;
    std::size_t custom_calls = 0;

    explicit BytecodeBackend(LoweringContext& l) : lc(l) {}

    SemValue make_list(peg::ActionContext&, peg::ArgRange<SemValue> items)
    {
        const std::uint32_t begin = static_cast<std::uint32_t>(lc.arena.size());
        const std::size_t n = items.size();
        const SemValue* data = items.data();
        for (std::size_t i = 0; i < n; ++i)
            lc.arena.push_back(data[i]);
        return SemValue{SemListRef{begin, static_cast<std::uint32_t>(n)}};
    }

    SemValue make_optional(peg::ActionContext&, SemValue v, bool present)
    {
        if (!present)
            v = SemValue{};
        v.present = present;
        return v;
    }

    template<class E>
    SemValue leaf(peg::ActionContext& actx, peg::Span sp)
    {
        lc.cur_line = lc.line_for_tok(sp.start);
        lc.cur_byte_off = lc.byte_of_tok(sp.start);
        return SemValue{actx.input<InputCtx>().at(sp.start)};
    }

    template<class Tag>
    void enter(peg::ActionContext& actx, peg::EntryView view)
    {
        ++enter_calls;
        rule_enter<Tag>(actx.input<InputCtx>(),
                        is_no_act_tag<Tag> ? std::nullopt : std::optional<peg::Span>{view.span()});
    }

    template<class Tag>
    SemValue reduce(peg::ActionContext& actx, peg::EntryView view, peg::ArgRange<SemValue> args)
    {
        ++reduce_calls;
        return rule_fold<Tag>(actx.input<InputCtx>(),
                              std::optional<peg::Span>{view.span()},
                              args.data(),
                              args.size());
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
    SemValue
    rule_fold(InputCtx& in, std::optional<peg::Span> span_opt, const SemValue* args, std::size_t n)
    {
        peg::Span sp = span_opt.value_or(peg::Span{0, 0});
        if (span_opt) {
            lc.cur_line = lc.line_for_tok(sp.start);
            lc.cur_byte_off = lc.byte_of_tok(sp.start);
        }
        if constexpr (std::is_same_v<Tag, typename Grammar::exp_tag>) {
            if (lc.exp_rule_depth > 0)
                --lc.exp_rule_depth;
        }

        if constexpr (is_no_act_tag<Tag>) {
            if constexpr (std::is_same_v<Tag, typename Grammar::args_tag>) {
                return fold_args_wrap(args, n, sp.start);
            } else if constexpr (std::is_same_v<Tag, typename Grammar::parlist_tag>) {
                return fold_parlist_bind(args, n);
            } else if constexpr (std::is_same_v<Tag, typename Grammar::primary_tag>) {
                return fold_primary_wrap(args, n);
            } else if constexpr (std::is_same_v<Tag, typename Grammar::stat_tag>) {
                (void)args;
                (void)n;
                pop_stmt_mark_cleanup();
                return SemValue{};
            } else {
                return (n > 0) ? args[0] : SemValue{};
            }
        } else if constexpr (peg::detail::rec::rec_chain_v<Grammar, Tag>) {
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

    template<class LevelTag>
    void chain_begin(peg::ActionContext&);

    template<class LevelTag>
    SemValue chain_pre_rhs(peg::ActionContext&, SemValue acc, const SemValue& op);

    template<class LevelTag>
    SemValue
    chain_step(peg::ActionContext&, std::size_t rhs_tok, SemValue acc, SemValue op, SemValue rhs);

    template<class LevelTag>
    SemValue chain_finish(peg::ActionContext&, SemValue acc);

    template<class Tag>
    SemValue reduce_custom(peg::ActionContext&, peg::EntryCursor& cursor, peg::EntryView view)
        requires kBytecodeCustomRule<Tag>
    {
        ++custom_calls;

        if constexpr (std::is_same_v<Tag, typename Grammar::explist_tag>) {
            auto fold_exp_item = [&]() -> ExprDesc {
                SemValue sv = take_rule<typename Grammar::exp_tag>(cursor);
                return std::get<ExprDesc>(sv.v);
            };

            ExprDesc first = fold_exp_item();
            const peg::BodyItem rev = take_header(
                cursor, peg::BodyItemKind::repetition, "explist missing repetition item");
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
            FieldSem first = std::get<FieldSem>(take_rule<typename Grammar::field_tag>(cursor).v);
            const peg::BodyItem rev = take_header(
                cursor, peg::BodyItemKind::repetition, "fieldlist missing repetition item");
            const std::uint32_t count = rev.count();
            const std::size_t rep_end = rev.range_end();

            emit_table_field_write(first, count == 0);
            lc.fs().next_reg = field_wm;
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::size_t group_end = take_group_end(cursor);
                // Skip void fieldsep alternation (choice header + empty slice).
                const peg::BodyItem sep_choice =
                    take_header(cursor, peg::BodyItemKind::choice, "fieldsep missing choice item");
                cursor.advance_to(sep_choice.branch_end());
                FieldSem f = std::get<FieldSem>(take_rule<typename Grammar::field_tag>(cursor).v);
                expect_index(cursor, group_end, "fieldlist group end mismatch");
                emit_table_field_write(f, i + 1 == count);
                lc.fs().next_reg = field_wm;
            }
            expect_index(cursor, rep_end, "fieldlist repetition end mismatch");

            const peg::BodyItem tail_opt =
                take_header(cursor, peg::BodyItemKind::optional, "fieldlist missing optional item");
            cursor.advance_to(tail_opt.range_end());
            return SemValue{};
        } else if constexpr (std::is_same_v<Tag, typename Grammar::prefixexp_tag>) {
            SemValue psv = take_rule<typename Grammar::primary_tag>(cursor);
            ExprDesc acc = std::get<ExprDesc>(psv.v);

            const peg::BodyItem rev = take_header(
                cursor, peg::BodyItemKind::repetition, "prefixexp missing repetition item");
            const std::uint32_t count = rev.count();
            const std::size_t rep_end = rev.range_end();

            for (std::uint32_t i = 0; i < count; ++i) {
                const bool is_last = (i + 1 == count);
                const std::size_t group_end = take_group_end(cursor);
                const peg::BodyItem cev =
                    take_header(cursor, peg::BodyItemKind::choice, "prefixexp missing choice item");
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
                        ExprDesc call = lc.emit_call_after_args(acc, suf.list, suf.start_byte);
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
                        ExprDesc call = lc.emit_method_call_after_self(s_func, asuf.list, mbyte);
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
            constexpr bool single = std::is_same_v<Tag, typename Grammar::stat_assign1_tag>;
            const peg::Span span = view.span();
            std::vector<ExprDesc> targets;
            {
                LValueGuard guard{lc};
                SemValue first = take_rule<typename Grammar::prefixexp_tag>(cursor);
                targets.push_back(std::get<ExprDesc>(first.v));
                if (!single) {
                    const peg::BodyItem rev = take_header(cursor,
                                                          peg::BodyItemKind::repetition,
                                                          "stat_assign missing repetition item");
                    const std::uint32_t count = rev.count();
                    const std::size_t rep_end = rev.range_end();
                    targets.reserve(static_cast<std::size_t>(count) + 1);
                    for (std::uint32_t i = 0; i < count; ++i) {
                        const std::size_t group_end = take_group_end(cursor);
                        SemValue sv = take_rule<typename Grammar::prefixexp_tag>(cursor);
                        expect_index(cursor, group_end, "stat_assign target group end mismatch");
                        targets.push_back(std::get<ExprDesc>(sv.v));
                    }
                    expect_index(cursor, rep_end, "stat_assign repetition end mismatch");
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
                cursor, peg::BodyItemKind::repetition, "stat_if missing elseif repetition item");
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
            const auto sbx_back = static_cast<std::int32_t>(static_cast<std::int64_t>(body_start) -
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
                static_cast<std::int64_t>(body_start) - static_cast<std::int64_t>(tforloop_pc) - 1);
            lc.emit_asbx(OpCode::TFORLOOP, a_base, sbx_back);
            f.proto.patch_j(static_cast<std::uint32_t>(init_j), tforcall_pc);

            lc.leave_block();
            lc.finish_loop_tail(kEmptyJumps, true);
            return SemValue{};
        }
    }

    // Non-template workers (defined in bytecode_compiler.cpp / bytecode_expr.cpp /
    // bytecode_stmt.cpp).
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
    ExprDesc prefix_field_value(const ExprDesc& obj, std::string_view name, std::size_t start_byte);
    ExprDesc
    prefix_field_lvalue(const ExprDesc& obj, std::string_view name, std::size_t start_byte);
    ExprDesc prefix_index_value(const ExprDesc& obj, const ExprDesc& key, std::size_t start_byte);
    ExprDesc prefix_index_lvalue(const ExprDesc& obj, const ExprDesc& key, std::size_t start_byte);
    SemValue fold_funcbody(std::optional<peg::Span> span, const SemValue* args, std::size_t n);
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
                       const ExprListSem& values,
                       std::size_t src_off);
    SemValue fold_stat_call(const SemValue* args, std::size_t n);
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

    SemValue fold_stat_break(peg::Span sp);
    SemValue fold_stat_goto(const SemValue* args, std::size_t n, peg::Span sp);
    SemValue fold_stat_label(InputCtx& in, const SemValue* args, std::size_t n, peg::Span sp);

private:
    template<class Tag>
    static constexpr bool is_no_act_tag = std::is_same_v<Tag, typename Grammar::parlist_tag> ||
                                          std::is_same_v<Tag, typename Grammar::field_tag> ||
                                          std::is_same_v<Tag, typename Grammar::args_tag> ||
                                          std::is_same_v<Tag, typename Grammar::primary_tag> ||
                                          std::is_same_v<Tag, typename Grammar::simple_exp_tag> ||
                                          std::is_same_v<Tag, typename Grammar::exp_tag> ||
                                          std::is_same_v<Tag, typename Grammar::stat_tag>;

    static void
    push_tracked_local(LoweringContext& lc, std::string_view name, bool is_const, bool is_hidden)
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

        explicit LValueGuard(LoweringContext& l) : lc(l), prev_depth(l.lvalue_exp_depth)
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
        return peg::reduce_cursor_child<Grammar, Tag, InputCtx, BytecodeBackend>(cursor);
    }

    static peg::BodyItem
    take_header(peg::EntryCursor& cursor, peg::BodyItemKind kind, const char* what)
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
        const peg::BodyItem group =
            take_header(cursor, peg::BodyItemKind::group, "expected group header item");
        if (cursor.index() != group.range_begin()) {
            throw std::logic_error{"group range_begin mismatch"};
        }
        return group.range_end();
    }

    static void expect_index(peg::EntryCursor& cursor, std::size_t index, const char* what)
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

// Chain hooks: templates only on LevelTag, forwarding to non-template helpers.
template<class LevelTag>
void BytecodeBackend::chain_begin(peg::ActionContext&)
{
    lc.fs().chain_watermarks.push_back(lc.fs().next_reg);
    if constexpr (std::is_same_v<LevelTag, typename Grammar::and_exp_tag>) {
        lc.fs().logic_stack.push_back(LogicChainCtx{kNoInstrPc, kEmptyJumps, true});
    } else if constexpr (std::is_same_v<LevelTag, typename Grammar::or_exp_tag>) {
        lc.fs().logic_stack.push_back(LogicChainCtx{kNoInstrPc, kEmptyJumps, false});
    }
}

template<class LevelTag>
SemValue BytecodeBackend::chain_pre_rhs(peg::ActionContext&, SemValue acc, const SemValue&)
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
SemValue BytecodeBackend::chain_step(
    peg::ActionContext&, std::size_t rhs_tok, SemValue acc, SemValue op, SemValue rhs)
{
    const std::uint32_t wm = lc.fs().chain_watermarks.empty() ? 0 : lc.fs().chain_watermarks.back();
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
        return reclaim(logic_chain_step(std::is_same_v<LevelTag, typename Grammar::and_exp_tag>,
                                        std::move(rhs)));
    } else {
        const StreamToken& tok = std::get<StreamToken>(op.v);
        lc.cur_line = lc.line_for_tok(rhs_tok);
        if constexpr (std::is_same_v<LevelTag, typename Grammar::rel_exp_tag>) {
            BinOpKind rk = Grammar::rel_kind(tok);
            return reclaim(SemValue{lc.emit_cmp_jump_expr(rk,
                                                          std::get<ExprDesc>(acc.v),
                                                          std::get<ExprDesc>(rhs.v),
                                                          lc.byte_of_tok(rhs_tok))});
        } else {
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
            return reclaim(SemValue{lc.emit_binop_expr(
                kind, std::get<ExprDesc>(acc.v), std::get<ExprDesc>(rhs.v), lc.byte_of_tok(rhs_tok))});
        }
    }
}

template<class LevelTag>
SemValue BytecodeBackend::chain_finish(peg::ActionContext&, SemValue acc)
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
