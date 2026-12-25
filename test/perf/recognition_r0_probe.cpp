// R0 compile-scale probe: no ACT, no grammar-wide NodeType.
// Compile three times with RECOGNITION_PROBE_MODE = 1, 2, 3:
//   1: typed SemanticActions shortcuts + table reduce
//   2: fixed value_type SemanticActions shortcuts + table reduce
//   3: both plus explicit table reuse by three consumers with distinct result types
// OBJECT-only target: R1/R2 define parse/seal/reduce bodies later, so these
// declarations are instantiated into external call sites without linking.
#include "peglib/context.h"
#include "peglib/parse.h"

#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#ifndef RECOGNITION_PROBE_MODE
#define RECOGNITION_PROBE_MODE 3
#endif

namespace recognition_r0_probe
{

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

struct AstNode
{
    std::unique_ptr<int> node = std::make_unique<int>(0);
    AstNode() = default;
    explicit AstNode(int v) : node{std::make_unique<int>(v)} {}
    AstNode(AstNode&&) noexcept = default;
    AstNode& operator=(AstNode&&) noexcept = default;
    AstNode(const AstNode&) = delete;
    AstNode& operator=(const AstNode&) = delete;
};

struct IrNode
{
    int op = 0;
};

struct Calc : peg::recognition_grammar<Calc>
{
    RULE(number) { return +tok(digit); };
    RULE(factor) { return number | (ch('(') >> expr >> ch(')')); };
    RULE(term) { return factor >> *(ch('*') >> factor); };
    RULE(expr) { return (expr >> ch('+') >> term) | term; };
    RULE(list) { return number >> *(ch(',') >> number); };
    PEG_START(expr);
};

// R1 recognize() requires diag_none Context; all API type checks below use this alias.
// No local RULE(name, T) types: number, list, term, factor and recursive expr
// all infer AstNode from non-recursive seed branches + branch verification.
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

    struct ListReducer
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
        AstNode operator()(peg::Span, AstNode lhs, AstNode rhs)
        {
            *lhs.node += *rhs.node;
            return lhs;
        }
    };

    NumberReducer reducer(Calc::number_tag) { return {}; }
    TermReducer reducer(Calc::term_tag) { return {}; }
    ListReducer reducer(Calc::list_tag) { return {}; }
    ExprReducer reducer(Calc::expr_tag) { return {}; }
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
        } else if constexpr (std::is_same_v<Tag, Calc::list_tag>) {
            return [](peg::Span, IrNode, const std::vector<IrNode>&) -> IrNode {
                return {3};
            };
        } else if constexpr (std::is_same_v<Tag, Calc::expr_tag>) {
            return [](peg::Span, IrNode, IrNode) -> IrNode {
                return {4};
            };
        }
    }
};

struct BytecodeLikeActions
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
    SemValue reduce_custom(peg::ActionContext&, peg::EntryCursor& cursor, peg::EntryView)
    {
        while (!cursor.at_end()) {
            cursor.next();
        }
        return SemValue{};
    }

    template<class E>
    SemValue leaf(peg::ActionContext&, peg::Span)
    {
        return SemValue{};
    }

    SemValue make_list(peg::ActionContext&, peg::ArgRange<SemValue>) { return SemValue{}; }

    SemValue make_optional(peg::ActionContext&, SemValue v, bool present)
    {
        if (!present) {
            return SemValue{};
        }
        return v;
    }

    template<class LevelTag>
    void chain_begin(peg::ActionContext&)
    {}

    template<class LevelTag>
    SemValue chain_step(peg::ActionContext&, SemValue acc, SemValue, SemValue rhs)
    {
        return rhs;
    }

    template<class LevelTag>
    SemValue chain_finish(peg::ActionContext&, SemValue acc)
    {
        return acc;
    }
};

static_assert(!peg::FixedValueActions<AstActions>);
static_assert(peg::TypedRuleFor<Calc, Calc::expr_tag, AstActions>);
static_assert(peg::TypedRuleFor<Calc, Calc::expr_tag, IrActions>);
static_assert(
    std::is_same_v<peg::rule_semantic_value_t<Calc, Calc::expr_tag, AstActions>, AstNode>);
static_assert(std::is_same_v<peg::rule_semantic_value_t<Calc, Calc::expr_tag, IrActions>, IrNode>);
static_assert(peg::FixedValueActions<BytecodeLikeActions>);
static_assert(peg::has_value_enter_v<BytecodeLikeActions, Calc::expr_tag>);
static_assert(peg::value_reduce_fits_v<BytecodeLikeActions, Calc::expr_tag>);
static_assert(peg::has_value_reduce_custom_v<BytecodeLikeActions, Calc::expr_tag>);
static_assert(peg::has_value_make_list_v<BytecodeLikeActions>);
static_assert(peg::has_value_make_optional_v<BytecodeLikeActions>);

// Explicit rule entry points and one-call shortcut types.
using ProbeContext = peg::Context<char, void, peg::diag_none>;
using StartTableResult = decltype(Calc::parse(std::declval<ProbeContext&>()));
static_assert(
    std::is_same_v<StartTableResult, peg::ParseResult<Calc, Calc::expr_tag, ProbeContext>>);
static_assert(std::is_same_v<decltype(Calc::parse(Calc::list, std::declval<ProbeContext&>())),
                             peg::ParseResult<Calc, Calc::list_tag, ProbeContext>>);

#if RECOGNITION_PROBE_MODE == 1
int probe_typed_only(peg::Context<char, void, peg::diag_none>& ctx, AstActions& ast)
{
    auto start_value = Calc::parse(ctx, ast);
    auto list_value = Calc::parse(Calc::list, ctx, ast);
    auto parsed = Calc::parse(ctx);
    AstNode reduced{};
    if (parsed) {
        reduced = parsed.reduce(ast);
    }
    bool recognized = Calc::recognize(ctx) && Calc::recognize(Calc::list, ctx);
    return (start_value ? 1 : 0) + (list_value ? 2 : 0) + (recognized ? 4 : 0) +
           (reduced.node ? 0 : 8);
}

#elif RECOGNITION_PROBE_MODE == 2
int probe_value_only(peg::Context<char, void, peg::diag_none>& ctx, BytecodeLikeActions& sem)
{
    auto start_value = Calc::parse(ctx, sem);
    auto list_value = Calc::parse(Calc::list, ctx, sem);
    auto parsed = Calc::parse(Calc::list, ctx);
    SemValue reduced{};
    if (parsed) {
        reduced = parsed.reduce(sem);
    }
    bool recognized = Calc::recognize(ctx);
    return (start_value ? 1 : 0) + (list_value ? 2 : 0) + (recognized ? 4 : 0) +
           (reduced.handle ? 0 : 8);
}

#else
int probe_all_and_reuse(peg::Context<char, void, peg::diag_none>& ctx,
                        AstActions& ast,
                        IrActions& ir,
                        BytecodeLikeActions& sem)
{
    // Explicit table reuse: one sealed table, three independent consumers.
    auto parsed = Calc::parse(ctx);
    if (!parsed) {
        return Calc::recognize(ctx) ? 1 : 0;
    }
    AstNode ast_value = parsed.reduce(ast);
    IrNode ir_value = parsed.reduce(ir);
    SemValue sem_value = parsed.reduce(sem);

    // EntryRef is index-based; moving ParseResult preserves it. Views are
    // obtained after the move from the destination object.
    auto moved = std::move(parsed);
    peg::EntryRef root_ref = moved.root().ref();

    auto v1 = Calc::parse(ctx, ast);
    auto v2 = Calc::parse(Calc::list, ctx, ir);
    auto v3 = Calc::parse(ctx, sem);
    static_assert(std::is_same_v<decltype(v1), std::optional<AstNode>>);
    static_assert(std::is_same_v<decltype(v2), std::optional<IrNode>>);
    static_assert(std::is_same_v<decltype(v3), std::optional<SemValue>>);
    return (ast_value.node ? 1 : 0) ^ (ir_value.op & 1) ^ (sem_value.handle ? 2 : 0) ^
           (moved.view().size() == 0 ? 4 : 0) ^ (root_ref.is_nil() ? 8 : 0) ^ (v1 ? 16 : 0) ^
           (v2 ? 32 : 0) ^ (v3 ? 64 : 0);
}

#endif

} // namespace recognition_r0_probe

int recognition_r0_probe_entry(peg::Context<char, void, peg::diag_none>& ctx,
                               recognition_r0_probe::AstActions& ast,
                               recognition_r0_probe::IrActions& ir,
                               recognition_r0_probe::BytecodeLikeActions& sem)
{
#if RECOGNITION_PROBE_MODE == 1
    (void)ir;
    (void)sem;
    return recognition_r0_probe::probe_typed_only(ctx, ast);
#elif RECOGNITION_PROBE_MODE == 2
    (void)ast;
    (void)ir;
    return recognition_r0_probe::probe_value_only(ctx, sem);
#else
    return recognition_r0_probe::probe_all_and_reuse(ctx, ast, ir, sem);
#endif
}
