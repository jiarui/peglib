// R2 compile-scale and clang-tidy probe: includes only <peglib/parse.h> and
// <peglib/context.h>. Instantiates real G::parse / seal / reduction function
// bodies for typed and fixed value_type SemanticActions.
//   1: typed Actions shortcuts, sealed parse + .reduce, recognize
//   2: fixed value_type Actions (enter/reduce/custom/leaf/list/opt) + chain hooks
//   3: one sealed ParseResult consumed by typed A, typed B and fixed value_type
#include "peglib/context.h"
#include "peglib/parse.h"

#include <memory>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef RECOGNITION_R2_PROBE_MODE
#define RECOGNITION_R2_PROBE_MODE 3
#endif

namespace recognition_r2_probe
{

struct Calc : peg::recognition_grammar<Calc>
{
    RULE(number) { return +tok(digit); };
    RULE(factor) { return number | (ch('(') >> expr >> ch(')')); };
    RULE(term) { return factor >> *(ch('*') >> factor); };
    RULE(expr) { return term >> *((tok(ch('+')) | tok(ch('-'))) >> term); };
    RULE(list) { return number >> *(ch(',') >> number); };
    RULE(pair_c) { return number >> ch(',') >> number; };
    PEG_START(expr);
};

struct CToken
{
    int id = 0;
    int val = 0;
};
using TokenCtx = peg::Context<CToken, void, peg::diag_none>;

struct ChainG : peg::recognition_grammar<ChainG>
{
    static constexpr auto tk(int id) { return peg::tok(peg::tok_is<CToken, int>{id}); }
    RULE(base) { return tk(1); };
    RULE(mul_l) { return base >> *((tk(2) | tk(3)) >> base); };
    RULE(add_l) { return mul_l >> *((tk(4) | tk(5)) >> mul_l); };
    PEG_START(add_l);
};

struct AstNode
{
    std::unique_ptr<int> node = std::make_unique<int>(0);
    explicit AstNode(int v) : node{std::make_unique<int>(v)} {}
    AstNode() = default;
    AstNode(AstNode&&) noexcept = default;
    AstNode& operator=(AstNode&&) noexcept = default;
    AstNode(const AstNode&) = delete;
    AstNode& operator=(const AstNode&) = delete;
};

struct IrNode
{
    int op = 0;
};

struct AstActions
{
    AstNode reduce(Calc::number_tag, peg::Span, const std::vector<char>& digits)
    {
        int n = 0;
        for (char c : digits) {
            n = n * 10 + (c - '0');
        }
        return AstNode{n};
    }

    AstNode reduce(Calc::term_tag, peg::Span, AstNode first, const std::vector<AstNode>& rest)
    {
        for (const AstNode& item : rest) {
            *first.node += *item.node;
        }
        return first;
    }

    AstNode reduce(Calc::expr_tag,
                   peg::Span,
                   AstNode first,
                   const std::vector<std::tuple<char, AstNode>>& rest)
    {
        for (const auto& item : rest) {
            *first.node +=
                std::get<0>(item) == '+' ? *std::get<1>(item).node : -*std::get<1>(item).node;
        }
        return first;
    }

    AstNode reduce(Calc::list_tag, peg::Span, const std::vector<AstNode>& values)
    {
        int sum = 0;
        for (const auto& v : values) {
            sum += *v.node;
        }
        return AstNode{sum};
    }

    AstNode reduce(Calc::pair_c_tag, peg::Span, AstNode a, AstNode b)
    {
        return AstNode{*a.node * 10 + *b.node};
    }
};

struct IrActions
{
    IrNode reduce(Calc::number_tag, peg::Span, const std::vector<char>&) { return {1}; }
    IrNode reduce(Calc::term_tag, peg::Span, IrNode, const std::vector<IrNode>&) { return {2}; }
    IrNode reduce(Calc::expr_tag, peg::Span, IrNode, const std::vector<std::tuple<char, IrNode>>&)
    {
        return {3};
    }
    IrNode reduce(Calc::list_tag, peg::Span, const std::vector<IrNode>&) { return {4}; }
    IrNode reduce(Calc::pair_c_tag, peg::Span, IrNode, IrNode) { return {5}; }
};

struct SemValue
{
    std::unique_ptr<int> handle = std::make_unique<int>(0);
    SemValue() = default;
    explicit SemValue(int v) : handle{std::make_unique<int>(v)} {}
    SemValue(SemValue&&) noexcept = default;
    SemValue& operator=(SemValue&&) noexcept = default;
    SemValue(const SemValue&) = delete;
    SemValue& operator=(const SemValue&) = delete;
};

struct ValueActions
{
    using value_type = SemValue;

    template<class Tag>
    void enter(peg::ActionContext&, peg::EntryView)
    {}

    template<class Tag>
    SemValue reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<SemValue> args)
    {
        return SemValue{static_cast<int>(args.size())};
    }

    template<class Tag>
        requires std::is_same_v<Tag, Calc::pair_c_tag>
    SemValue reduce_custom(peg::ActionContext&, peg::EntryCursor& cursor, peg::EntryView)
    {
        using Act = ValueActions;
        SemValue a = peg::reduce_cursor_child<Calc,
                                              Calc::number_tag,
                                              peg::Context<char, void, peg::diag_none>,
                                              Act>(cursor);
        SemValue b = peg::reduce_cursor_child<Calc,
                                              Calc::number_tag,
                                              peg::Context<char, void, peg::diag_none>,
                                              Act>(cursor);
        return SemValue{*a.handle + *b.handle};
    }

    template<class E>
    SemValue leaf(peg::ActionContext&, peg::Span)
    {
        return SemValue{1};
    }

    SemValue make_list(peg::ActionContext&, peg::ArgRange<SemValue> r)
    {
        return SemValue{static_cast<int>(r.size())};
    }

    SemValue make_optional(peg::ActionContext&, SemValue v, bool present)
    {
        if (!present) {
            return SemValue{};
        }
        return v;
    }
};

struct ChainActions
{
    using value_type = SemValue;

    template<class E>
    SemValue leaf(peg::ActionContext&, peg::Span)
    {
        return SemValue{1};
    }

    template<class Tag>
    SemValue reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<SemValue> args)
    {
        return args.empty() ? SemValue{} : SemValue{*args[0].handle};
    }

    template<class LevelTag>
    void chain_begin(peg::ActionContext&)
    {}

    template<class LevelTag>
    SemValue chain_pre_rhs(peg::ActionContext&, SemValue acc, const SemValue&)
    {
        return acc;
    }

    template<class LevelTag>
    SemValue chain_step(peg::ActionContext&, std::size_t, SemValue acc, SemValue, SemValue)
    {
        return acc;
    }

    template<class LevelTag>
    SemValue chain_finish(peg::ActionContext&, SemValue acc)
    {
        return acc;
    }
};

using ProbeContext = peg::Context<char, void, peg::diag_none>;

static_assert(peg::TypedRuleFor<Calc, Calc::expr_tag, AstActions, ProbeContext>);
static_assert(peg::FixedValueActions<ValueActions>);
static_assert(peg::has_value_reduce_custom_v<ValueActions, Calc::pair_c_tag>);
static_assert(!peg::has_value_reduce_custom_v<ValueActions, Calc::number_tag>);

int probe_typed(ProbeContext& ctx, AstActions& ast, IrActions& ir)
{
    auto start_value = Calc::parse(ctx, ast);
    ctx.reset(0);
    auto list_value = Calc::parse(Calc::list, ctx, ast);
    ctx.reset(0);
    auto parsed = Calc::parse(ctx);
    int out = (start_value ? 1 : 0) + (list_value ? 2 : 0);
    if (parsed) {
        AstNode a = parsed.reduce(ast);
        IrNode b = parsed.reduce(ir);
        out += (a.node ? 4 : 0) + (b.op & 0);
    }
    ctx.reset(0);
    out += Calc::recognize(ctx) ? 8 : 0;
    return out;
}

int probe_value(ProbeContext& ctx, ValueActions& sem, TokenCtx& tctx, ChainActions& csem)
{
    auto start_value = Calc::parse(ctx, sem);
    ctx.reset(0);
    auto pair_value = Calc::parse(Calc::pair_c, ctx, sem);
    ctx.reset(0);
    auto parsed = Calc::parse(ctx);
    int out = (start_value ? 1 : 0) + (pair_value ? 2 : 0);
    if (parsed) {
        SemValue v = parsed.reduce(sem);
        out += v.handle ? 4 : 0;
    }
    auto cparsed = ChainG::parse(tctx);
    if (cparsed) {
        SemValue cv = cparsed.reduce(csem);
        out += cv.handle ? 16 : 0;
    }
    return out;
}

int probe_all_reuse(ProbeContext& ctx,
                    TokenCtx& tctx,
                    AstActions& ast,
                    IrActions& ir,
                    ValueActions& sem,
                    ChainActions& csem)
{
    auto parsed = Calc::parse(ctx);
    if (!parsed) {
        return Calc::recognize(ctx) ? 1 : 0;
    }
    AstNode ast_value = parsed.reduce(ast);
    IrNode ir_value = parsed.reduce(ir);
    SemValue sem_value = parsed.reduce(sem);
    auto moved = std::move(parsed);
    peg::EntryRef root_ref = moved.root().ref();
    AstNode ast_value2 = moved.reduce(ast);

    auto v1 = Calc::parse(ctx, ast);
    ctx.reset(0);
    auto v2 = Calc::parse(Calc::list, ctx, ir);
    ctx.reset(0);
    auto v3 = Calc::parse(ctx, sem);
    static_assert(std::is_same_v<decltype(v1), std::optional<AstNode>>);
    static_assert(std::is_same_v<decltype(v2), std::optional<IrNode>>);
    static_assert(std::is_same_v<decltype(v3), std::optional<SemValue>>);
    auto cparsed = ChainG::parse(tctx);
    int chain_bit = cparsed ? cparsed.reduce(csem).handle != nullptr : false;
    return (ast_value.node ? 1 : 0) ^ (ir_value.op & 1) ^ (sem_value.handle ? 2 : 0) ^
           (ast_value2.node ? 4 : 0) ^ (root_ref.is_nil() ? 8 : 0) ^ (v1 ? 16 : 0) ^ (v2 ? 32 : 0) ^
           (v3 ? 64 : 0) ^ (chain_bit ? 128 : 0);
}

} // namespace recognition_r2_probe

int recognition_r2_probe_entry(
    peg::Context<char, void, peg::diag_none>& ctx,
    peg::Context<recognition_r2_probe::CToken, void, peg::diag_none>& tctx,
    recognition_r2_probe::AstActions& ast,
    recognition_r2_probe::IrActions& ir,
    recognition_r2_probe::ValueActions& sem,
    recognition_r2_probe::ChainActions& csem)
{
#if RECOGNITION_R2_PROBE_MODE == 1
    (void)sem;
    (void)csem;
    (void)tctx;
    return recognition_r2_probe::probe_typed(ctx, ast, ir);
#elif RECOGNITION_R2_PROBE_MODE == 2
    (void)ast;
    (void)ir;
    return recognition_r2_probe::probe_value(ctx, sem, tctx, csem);
#else
    return recognition_r2_probe::probe_all_reuse(ctx, tctx, ast, ir, sem, csem);
#endif
}
