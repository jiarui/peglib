// Compile-scale probe compiled directly with cl.exe /c by compile_scale.ps1
// (no /bigobj, no linking). Includes only <peglib/parse.h> and
// <peglib/context.h> and instantiates real G::parse / seal / reduction bodies
// for typed and fixed value_type SemanticActions. Modes
// (COMPILE_SCALE_PROBE_MODE):
//   1: typed Actions shortcuts, sealed parse + .reduce, recognize
//   2: fixed value_type Actions (enter/reduce/custom/leaf/list/opt) + chain hooks
//   3: one sealed ParseResult consumed by typed A, typed B and fixed value_type
//   4: anchored root (RULE(name, T)) over an 80-rule DAG + typed reduction
//   5: unanchored root over the same 80-rule DAG + typed reduction
#include "peglib/context.h"
#include "peglib/parse.h"

#include <memory>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef COMPILE_SCALE_PROBE_MODE
#define COMPILE_SCALE_PROBE_MODE 3
#endif

namespace compile_scale_probe
{

struct Calc : peg::grammar<Calc>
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

struct ChainG : peg::grammar<ChainG>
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
    struct NumberReducer
    {
        AstNode operator()(peg::Span, const std::vector<char>& digits)
        {
            int n = 0;
            for (char c : digits) {
                n = n * 10 + (c - '0');
            }
            return AstNode{n};
        }
    };

    struct TermReducer
    {
        AstNode operator()(peg::Span, AstNode first, const std::vector<AstNode>& rest)
        {
            for (const AstNode& item : rest) {
                *first.node += *item.node;
            }
            return first;
        }
    };

    struct ExprReducer
    {
        AstNode
        operator()(peg::Span, AstNode first, const std::vector<std::tuple<char, AstNode>>& rest)
        {
            for (const auto& item : rest) {
                *first.node +=
                    std::get<0>(item) == '+' ? *std::get<1>(item).node : -*std::get<1>(item).node;
            }
            return first;
        }
    };

    struct ListReducer
    {
        AstNode operator()(peg::Span, const std::vector<AstNode>& values)
        {
            int sum = 0;
            for (const auto& v : values) {
                sum += *v.node;
            }
            return AstNode{sum};
        }
    };

    struct PairReducer
    {
        AstNode operator()(peg::Span, AstNode a, AstNode b)
        {
            return AstNode{*a.node * 10 + *b.node};
        }
    };

    NumberReducer reducer(Calc::number_tag) { return {}; }
    TermReducer reducer(Calc::term_tag) { return {}; }
    ExprReducer reducer(Calc::expr_tag) { return {}; }
    ListReducer reducer(Calc::list_tag) { return {}; }
    PairReducer reducer(Calc::pair_c_tag) { return {}; }
};

struct IrActions
{
    template<class Tag>
    auto reducer(Tag)
    {
        if constexpr (std::is_same_v<Tag, Calc::number_tag>) {
            return [](peg::Span, const std::vector<char>&) -> IrNode {
                return {1};
            };
        } else if constexpr (std::is_same_v<Tag, Calc::term_tag>) {
            return [](peg::Span, IrNode, const std::vector<IrNode>&) -> IrNode {
                return {2};
            };
        } else if constexpr (std::is_same_v<Tag, Calc::expr_tag>) {
            return [](peg::Span, IrNode, const std::vector<std::tuple<char, IrNode>>&) -> IrNode {
                return {3};
            };
        } else if constexpr (std::is_same_v<Tag, Calc::list_tag>) {
            return [](peg::Span, const std::vector<IrNode>&) -> IrNode {
                return {4};
            };
        } else if constexpr (std::is_same_v<Tag, Calc::pair_c_tag>) {
            return [](peg::Span, IrNode, IrNode) -> IrNode {
                return {5};
            };
        }
    }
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

#if COMPILE_SCALE_PROBE_MODE == 4 || COMPILE_SCALE_PROBE_MODE == 5
// 80-rule wide 8-tier DAG used by mode 4 (anchored root) and mode 5
// (unanchored root) to compare unified full-graph verification on the
// exact same reachable subgraph. Reference depth is only 8 rule hops;
// each rule has one left-corner rule reference on branch 0 and branch 1
// starts with `number`, so left-corner/nullable analyses stay cheap.
struct BigDagG : peg::grammar<BigDagG>
{
    RULE(number) { return +tok(digit); };
    RULE(g0_0)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_1)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_2)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_3)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_4)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_5)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_6)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_7)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_8)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g0_9)
    {
        return (number >> ch(',') >> number) | (number >> ch(',') >> number >> ch(',') >> number);
    };
    RULE(g1_0)
    {
        return (g0_0 >> ch(',') >> g0_3) | (number >> ch(',') >> g0_1 >> ch(',') >> number);
    };
    RULE(g1_1)
    {
        return (g0_1 >> ch(',') >> g0_4) | (number >> ch(',') >> g0_2 >> ch(',') >> number);
    };
    RULE(g1_2)
    {
        return (g0_2 >> ch(',') >> g0_5) | (number >> ch(',') >> g0_3 >> ch(',') >> number);
    };
    RULE(g1_3)
    {
        return (g0_3 >> ch(',') >> g0_6) | (number >> ch(',') >> g0_4 >> ch(',') >> number);
    };
    RULE(g1_4)
    {
        return (g0_4 >> ch(',') >> g0_7) | (number >> ch(',') >> g0_5 >> ch(',') >> number);
    };
    RULE(g1_5)
    {
        return (g0_5 >> ch(',') >> g0_8) | (number >> ch(',') >> g0_6 >> ch(',') >> number);
    };
    RULE(g1_6)
    {
        return (g0_6 >> ch(',') >> g0_9) | (number >> ch(',') >> g0_7 >> ch(',') >> number);
    };
    RULE(g1_7)
    {
        return (g0_7 >> ch(',') >> g0_0) | (number >> ch(',') >> g0_8 >> ch(',') >> number);
    };
    RULE(g1_8)
    {
        return (g0_8 >> ch(',') >> g0_1) | (number >> ch(',') >> g0_9 >> ch(',') >> number);
    };
    RULE(g1_9)
    {
        return (g0_9 >> ch(',') >> g0_2) | (number >> ch(',') >> g0_0 >> ch(',') >> number);
    };
    RULE(g2_0)
    {
        return (g1_0 >> ch(',') >> g1_3) | (number >> ch(',') >> g1_1 >> ch(',') >> number);
    };
    RULE(g2_1)
    {
        return (g1_1 >> ch(',') >> g1_4) | (number >> ch(',') >> g1_2 >> ch(',') >> number);
    };
    RULE(g2_2)
    {
        return (g1_2 >> ch(',') >> g1_5) | (number >> ch(',') >> g1_3 >> ch(',') >> number);
    };
    RULE(g2_3)
    {
        return (g1_3 >> ch(',') >> g1_6) | (number >> ch(',') >> g1_4 >> ch(',') >> number);
    };
    RULE(g2_4)
    {
        return (g1_4 >> ch(',') >> g1_7) | (number >> ch(',') >> g1_5 >> ch(',') >> number);
    };
    RULE(g2_5)
    {
        return (g1_5 >> ch(',') >> g1_8) | (number >> ch(',') >> g1_6 >> ch(',') >> number);
    };
    RULE(g2_6)
    {
        return (g1_6 >> ch(',') >> g1_9) | (number >> ch(',') >> g1_7 >> ch(',') >> number);
    };
    RULE(g2_7)
    {
        return (g1_7 >> ch(',') >> g1_0) | (number >> ch(',') >> g1_8 >> ch(',') >> number);
    };
    RULE(g2_8)
    {
        return (g1_8 >> ch(',') >> g1_1) | (number >> ch(',') >> g1_9 >> ch(',') >> number);
    };
    RULE(g2_9)
    {
        return (g1_9 >> ch(',') >> g1_2) | (number >> ch(',') >> g1_0 >> ch(',') >> number);
    };
    RULE(g3_0)
    {
        return (g2_0 >> ch(',') >> g2_3) | (number >> ch(',') >> g2_1 >> ch(',') >> number);
    };
    RULE(g3_1)
    {
        return (g2_1 >> ch(',') >> g2_4) | (number >> ch(',') >> g2_2 >> ch(',') >> number);
    };
    RULE(g3_2)
    {
        return (g2_2 >> ch(',') >> g2_5) | (number >> ch(',') >> g2_3 >> ch(',') >> number);
    };
    RULE(g3_3)
    {
        return (g2_3 >> ch(',') >> g2_6) | (number >> ch(',') >> g2_4 >> ch(',') >> number);
    };
    RULE(g3_4)
    {
        return (g2_4 >> ch(',') >> g2_7) | (number >> ch(',') >> g2_5 >> ch(',') >> number);
    };
    RULE(g3_5)
    {
        return (g2_5 >> ch(',') >> g2_8) | (number >> ch(',') >> g2_6 >> ch(',') >> number);
    };
    RULE(g3_6)
    {
        return (g2_6 >> ch(',') >> g2_9) | (number >> ch(',') >> g2_7 >> ch(',') >> number);
    };
    RULE(g3_7)
    {
        return (g2_7 >> ch(',') >> g2_0) | (number >> ch(',') >> g2_8 >> ch(',') >> number);
    };
    RULE(g3_8)
    {
        return (g2_8 >> ch(',') >> g2_1) | (number >> ch(',') >> g2_9 >> ch(',') >> number);
    };
    RULE(g3_9)
    {
        return (g2_9 >> ch(',') >> g2_2) | (number >> ch(',') >> g2_0 >> ch(',') >> number);
    };
    RULE(g4_0)
    {
        return (g3_0 >> ch(',') >> g3_3) | (number >> ch(',') >> g3_1 >> ch(',') >> number);
    };
    RULE(g4_1)
    {
        return (g3_1 >> ch(',') >> g3_4) | (number >> ch(',') >> g3_2 >> ch(',') >> number);
    };
    RULE(g4_2)
    {
        return (g3_2 >> ch(',') >> g3_5) | (number >> ch(',') >> g3_3 >> ch(',') >> number);
    };
    RULE(g4_3)
    {
        return (g3_3 >> ch(',') >> g3_6) | (number >> ch(',') >> g3_4 >> ch(',') >> number);
    };
    RULE(g4_4)
    {
        return (g3_4 >> ch(',') >> g3_7) | (number >> ch(',') >> g3_5 >> ch(',') >> number);
    };
    RULE(g4_5)
    {
        return (g3_5 >> ch(',') >> g3_8) | (number >> ch(',') >> g3_6 >> ch(',') >> number);
    };
    RULE(g4_6)
    {
        return (g3_6 >> ch(',') >> g3_9) | (number >> ch(',') >> g3_7 >> ch(',') >> number);
    };
    RULE(g4_7)
    {
        return (g3_7 >> ch(',') >> g3_0) | (number >> ch(',') >> g3_8 >> ch(',') >> number);
    };
    RULE(g4_8)
    {
        return (g3_8 >> ch(',') >> g3_1) | (number >> ch(',') >> g3_9 >> ch(',') >> number);
    };
    RULE(g4_9)
    {
        return (g3_9 >> ch(',') >> g3_2) | (number >> ch(',') >> g3_0 >> ch(',') >> number);
    };
    RULE(g5_0)
    {
        return (g4_0 >> ch(',') >> g4_3) | (number >> ch(',') >> g4_1 >> ch(',') >> number);
    };
    RULE(g5_1)
    {
        return (g4_1 >> ch(',') >> g4_4) | (number >> ch(',') >> g4_2 >> ch(',') >> number);
    };
    RULE(g5_2)
    {
        return (g4_2 >> ch(',') >> g4_5) | (number >> ch(',') >> g4_3 >> ch(',') >> number);
    };
    RULE(g5_3)
    {
        return (g4_3 >> ch(',') >> g4_6) | (number >> ch(',') >> g4_4 >> ch(',') >> number);
    };
    RULE(g5_4)
    {
        return (g4_4 >> ch(',') >> g4_7) | (number >> ch(',') >> g4_5 >> ch(',') >> number);
    };
    RULE(g5_5)
    {
        return (g4_5 >> ch(',') >> g4_8) | (number >> ch(',') >> g4_6 >> ch(',') >> number);
    };
    RULE(g5_6)
    {
        return (g4_6 >> ch(',') >> g4_9) | (number >> ch(',') >> g4_7 >> ch(',') >> number);
    };
    RULE(g5_7)
    {
        return (g4_7 >> ch(',') >> g4_0) | (number >> ch(',') >> g4_8 >> ch(',') >> number);
    };
    RULE(g5_8)
    {
        return (g4_8 >> ch(',') >> g4_1) | (number >> ch(',') >> g4_9 >> ch(',') >> number);
    };
    RULE(g5_9)
    {
        return (g4_9 >> ch(',') >> g4_2) | (number >> ch(',') >> g4_0 >> ch(',') >> number);
    };
    RULE(g6_0)
    {
        return (g5_0 >> ch(',') >> g5_3) | (number >> ch(',') >> g5_1 >> ch(',') >> number);
    };
    RULE(g6_1)
    {
        return (g5_1 >> ch(',') >> g5_4) | (number >> ch(',') >> g5_2 >> ch(',') >> number);
    };
    RULE(g6_2)
    {
        return (g5_2 >> ch(',') >> g5_5) | (number >> ch(',') >> g5_3 >> ch(',') >> number);
    };
    RULE(g6_3)
    {
        return (g5_3 >> ch(',') >> g5_6) | (number >> ch(',') >> g5_4 >> ch(',') >> number);
    };
    RULE(g6_4)
    {
        return (g5_4 >> ch(',') >> g5_7) | (number >> ch(',') >> g5_5 >> ch(',') >> number);
    };
    RULE(g6_5)
    {
        return (g5_5 >> ch(',') >> g5_8) | (number >> ch(',') >> g5_6 >> ch(',') >> number);
    };
    RULE(g6_6)
    {
        return (g5_6 >> ch(',') >> g5_9) | (number >> ch(',') >> g5_7 >> ch(',') >> number);
    };
    RULE(g6_7)
    {
        return (g5_7 >> ch(',') >> g5_0) | (number >> ch(',') >> g5_8 >> ch(',') >> number);
    };
    RULE(g6_8)
    {
        return (g5_8 >> ch(',') >> g5_1) | (number >> ch(',') >> g5_9 >> ch(',') >> number);
    };
    RULE(g6_9)
    {
        return (g5_9 >> ch(',') >> g5_2) | (number >> ch(',') >> g5_0 >> ch(',') >> number);
    };
    RULE(g7_0)
    {
        return (g6_0 >> ch(',') >> g6_3) | (number >> ch(',') >> g6_1 >> ch(',') >> number);
    };
    RULE(g7_1)
    {
        return (g6_1 >> ch(',') >> g6_4) | (number >> ch(',') >> g6_2 >> ch(',') >> number);
    };
    RULE(g7_2)
    {
        return (g6_2 >> ch(',') >> g6_5) | (number >> ch(',') >> g6_3 >> ch(',') >> number);
    };
    RULE(g7_3)
    {
        return (g6_3 >> ch(',') >> g6_6) | (number >> ch(',') >> g6_4 >> ch(',') >> number);
    };
    RULE(g7_4)
    {
        return (g6_4 >> ch(',') >> g6_7) | (number >> ch(',') >> g6_5 >> ch(',') >> number);
    };
    RULE(g7_5)
    {
        return (g6_5 >> ch(',') >> g6_8) | (number >> ch(',') >> g6_6 >> ch(',') >> number);
    };
    RULE(g7_6)
    {
        return (g6_6 >> ch(',') >> g6_9) | (number >> ch(',') >> g6_7 >> ch(',') >> number);
    };
    RULE(g7_7)
    {
        return (g6_7 >> ch(',') >> g6_0) | (number >> ch(',') >> g6_8 >> ch(',') >> number);
    };
    RULE(g7_8)
    {
        return (g6_8 >> ch(',') >> g6_1) | (number >> ch(',') >> g6_9 >> ch(',') >> number);
    };
    RULE(g7_9)
    {
        return (g6_9 >> ch(',') >> g6_2) | (number >> ch(',') >> g6_0 >> ch(',') >> number);
    };
    RULE(root_anchored, long long) { return g7_0 >> ch(',') >> g7_3 >> ch(',') >> g7_6; };
    RULE(root_unanchored) { return g7_0 >> ch(',') >> g7_3 >> ch(',') >> g7_6; };
    PEG_START(root_unanchored);
};

struct BigDagActions
{
    struct NumReducer
    {
        long long operator()(peg::Span, const std::vector<char>& d)
        {
            long long n = 0;
            for (char c : d) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };

    // Two overloads: no operator() seed extraction, so all 80 tier rules
    // enter Map through monotone relaxation and full branch verification.
    struct LayerReducer
    {
        long long operator()(peg::Span, long long a, long long b) { return a + b; }
        long long operator()(peg::Span, long long a, long long b, long long c) { return a + b + c; }
    };

    struct RootReducer
    {
        long long operator()(peg::Span, long long a, long long b, long long c) { return a + b + c; }
    };

    NumReducer reducer(BigDagG::number_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_0_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_1_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_2_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_3_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_4_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_5_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_6_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_7_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_8_tag) { return {}; }
    LayerReducer reducer(BigDagG::g0_9_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_0_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_1_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_2_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_3_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_4_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_5_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_6_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_7_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_8_tag) { return {}; }
    LayerReducer reducer(BigDagG::g1_9_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_0_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_1_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_2_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_3_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_4_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_5_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_6_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_7_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_8_tag) { return {}; }
    LayerReducer reducer(BigDagG::g2_9_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_0_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_1_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_2_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_3_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_4_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_5_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_6_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_7_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_8_tag) { return {}; }
    LayerReducer reducer(BigDagG::g3_9_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_0_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_1_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_2_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_3_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_4_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_5_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_6_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_7_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_8_tag) { return {}; }
    LayerReducer reducer(BigDagG::g4_9_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_0_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_1_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_2_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_3_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_4_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_5_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_6_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_7_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_8_tag) { return {}; }
    LayerReducer reducer(BigDagG::g5_9_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_0_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_1_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_2_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_3_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_4_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_5_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_6_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_7_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_8_tag) { return {}; }
    LayerReducer reducer(BigDagG::g6_9_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_0_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_1_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_2_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_3_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_4_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_5_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_6_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_7_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_8_tag) { return {}; }
    LayerReducer reducer(BigDagG::g7_9_tag) { return {}; }
    RootReducer reducer(BigDagG::root_anchored_tag) { return {}; }
    RootReducer reducer(BigDagG::root_unanchored_tag) { return {}; }
};

static_assert(peg::TypedRuleFor<BigDagG, BigDagG::root_anchored_tag, BigDagActions, ProbeContext>);
static_assert(
    peg::TypedRuleFor<BigDagG, BigDagG::root_unanchored_tag, BigDagActions, ProbeContext>);
#endif // COMPILE_SCALE_PROBE_MODE == 4 || COMPILE_SCALE_PROBE_MODE == 5

// External non-inline functions in a TU are always emitted into .obj even when
// uncalled, so each probe_big_dag_* body must be guarded to its own mode only.
#if COMPILE_SCALE_PROBE_MODE == 4
int probe_big_dag_anchored(ProbeContext& ctx)
{
    BigDagActions dag;
    auto v = BigDagG::parse(BigDagG::root_anchored, ctx, dag);
    ctx.reset(0);
    auto p = BigDagG::parse(BigDagG::root_anchored, ctx);
    long long out = v ? *v : 0;
    if (p) {
        out += p.reduce(dag);
    }
    return static_cast<int>(out & 0x7fffffffLL);
}
#endif // COMPILE_SCALE_PROBE_MODE == 4

#if COMPILE_SCALE_PROBE_MODE == 5
int probe_big_dag_unanchored(ProbeContext& ctx)
{
    BigDagActions dag;
    auto v = BigDagG::parse(BigDagG::root_unanchored, ctx, dag);
    ctx.reset(0);
    auto p = BigDagG::parse(BigDagG::root_unanchored, ctx);
    long long out = v ? *v : 0;
    if (p) {
        out += p.reduce(dag);
    }
    return static_cast<int>(out & 0x7fffffffLL);
}
#endif // COMPILE_SCALE_PROBE_MODE == 5

} // namespace compile_scale_probe

int compile_scale_probe_entry(peg::Context<char, void, peg::diag_none>& ctx,
                              peg::Context<compile_scale_probe::CToken, void, peg::diag_none>& tctx,
                              compile_scale_probe::AstActions& ast,
                              compile_scale_probe::IrActions& ir,
                              compile_scale_probe::ValueActions& sem,
                              compile_scale_probe::ChainActions& csem)
{
#if COMPILE_SCALE_PROBE_MODE == 1
    (void)sem;
    (void)csem;
    (void)tctx;
    return compile_scale_probe::probe_typed(ctx, ast, ir);
#elif COMPILE_SCALE_PROBE_MODE == 2
    (void)ast;
    (void)ir;
    return compile_scale_probe::probe_value(ctx, sem, tctx, csem);
#elif COMPILE_SCALE_PROBE_MODE == 3
    return compile_scale_probe::probe_all_reuse(ctx, tctx, ast, ir, sem, csem);
#elif COMPILE_SCALE_PROBE_MODE == 4
    (void)ast;
    (void)ir;
    (void)sem;
    (void)csem;
    (void)tctx;
    return compile_scale_probe::probe_big_dag_anchored(ctx);
#elif COMPILE_SCALE_PROBE_MODE == 5
    (void)ast;
    (void)ir;
    (void)sem;
    (void)csem;
    (void)tctx;
    return compile_scale_probe::probe_big_dag_unanchored(ctx);
#else
#error "COMPILE_SCALE_PROBE_MODE must be one of 1, 2, 3, 4, 5"
#endif
}
