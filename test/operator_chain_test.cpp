// Operator chains: the capture executor's plan for a precedence ladder
// written as rules (capture.h, "Operator chains"). The ladder's rules stay
// as they are; the entry rule's body runs the levels as one loop, and the
// fold calls each level's action as the ladder's fold would.
//
// The tree executor runs none of this. A grammar with six levels, one of
// them binding to the right, over an operand that may hold the whole
// expression in parentheses, goes through both executors on random token
// sequences: result, consumption, the report of both policies, and every
// call the actions made, in order, with span and arguments.

#include "doctest.h"

#include <cstdint>
#include <optional>
#include <random>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "support.hpp"
#include "peglib/capture.h"

namespace
{

struct Tok
{
    int id = 0;
};

// Token ids: the single-character operators are their characters.
enum : int
{
    tk_number = 1000,
    tk_name,
    tk_le = 1100,
    tk_ge,
    tk_ne,
    tk_eq,
    tk_cat,
    tk_idiv,
    tk_semi, // starts nothing
};

// What the actions of the grammars below were called with, in order.
struct Trace
{
    std::vector<std::string> calls;
};

template<class Ctx>
void note(Ctx& c, const char* rule, peg::Span sp, std::size_t rest)
{
    if constexpr (requires { c.user().calls; }) {
        c.user().calls.push_back(std::string{rule} + " " + std::to_string(sp.start) + "-" +
                                 std::to_string(sp.end) + " " + std::to_string(rest));
    }
}

std::string spelled(int id)
{
    switch (id) {
    case '|':
        return "|";
    case '&':
        return "&";
    case '<':
        return "<";
    case '>':
        return ">";
    case tk_le:
        return "<=";
    case tk_ge:
        return ">=";
    case tk_ne:
        return "~=";
    case tk_eq:
        return "==";
    case tk_cat:
        return "..";
    case '+':
        return "+";
    case '-':
        return "-";
    case '*':
        return "*";
    case '/':
        return "/";
    case '%':
        return "%";
    case tk_idiv:
        return "//";
    default:
        return "?";
    }
}

// Six levels, lowest precedence first: or, and, the relational operators,
// the concatenation (to the right), the sums, the products. The operand is a
// number, a name, or the whole expression in parentheses.
//
//   exp        = or_exp                    (no action: the ladder's entry)
//   or_exp     = and_exp  *( "|"   and_exp )
//   and_exp    = rel_exp  *( "&"   rel_exp )
//   rel_exp    = cat_exp  *( rel_op cat_exp )
//   concat_exp = add_exp   -( ".." concat_exp )
//   add_exp    = mul_exp  *( add_op mul_exp )
//   mul_exp    = primary *( mul_op primary )
//   primary    = paren | number | name
struct PEG_GRAMMAR(ChainExpr, std::string)
{
    static constexpr auto the(int id)
    {
        return tok_is<Tok, int>{id};
    }
    static constexpr auto op(int id)
    {
        return tok(tok_is<Tok, int>{id});
    }
    static constexpr auto rel_op()
    {
        return op('<') | op('>') | op(tk_le) | op(tk_ge) | op(tk_ne) | op(tk_eq);
    }
    static constexpr auto add_op()
    {
        return op('+') | op('-');
    }
    static constexpr auto mul_op()
    {
        return op('*') | op('/') | op('%') | op(tk_idiv);
    }

    RULE(number, std::string) { return the(tk_number); };
    ACT(number) = [](auto& c, peg::Span sp) -> std::string {
        note(c, "number", sp, 0);
        return "n";
    };
    RULE(name, std::string) { return the(tk_name); };
    ACT(name) = [](auto& c, peg::Span sp) -> std::string {
        note(c, "name", sp, 0);
        return "x";
    };
    RULE(paren, std::string) { return the('(') >> exp >> the(')'); };
    ACT(paren) = [](auto& c, peg::Span sp, std::string inner) -> std::string {
        note(c, "paren", sp, 0);
        return "(" + inner + ")";
    };
    // No action: the value is the branch's.
    RULE(primary, std::string) { return paren | number | name; };

    // One level that binds to the left: a node per (operator, operand),
    // nested from the left.
    static std::string left(std::string first, const std::vector<std::tuple<Tok, std::string>>& rest)
    {
        for (const auto& [token, value] : rest) {
            first = "(" + spelled(token.id) + " " + first + " " + value + ")";
        }
        return first;
    }
    // One that binds to the right: one operator at most, its right side the
    // same level.
    static std::string right(std::string first, const std::optional<std::tuple<Tok, std::string>>& rest)
    {
        if (rest) {
            return "(" + spelled(std::get<0>(*rest).id) + " " + first + " " + std::get<1>(*rest) + ")";
        }
        return first;
    }

    RULE(mul_exp, std::string) { return primary >> *((mul_op()) >> primary); };
    ACT(mul_exp) = [](auto& c, peg::Span sp, std::string first,
                      std::vector<std::tuple<Tok, std::string>> rest) -> std::string {
        note(c, "mul_exp", sp, rest.size());
        return left(std::move(first), rest);
    };
    RULE(add_exp, std::string) { return mul_exp >> *((add_op()) >> mul_exp); };
    ACT(add_exp) = [](auto& c, peg::Span sp, std::string first,
                      std::vector<std::tuple<Tok, std::string>> rest) -> std::string {
        note(c, "add_exp", sp, rest.size());
        return left(std::move(first), rest);
    };
    RULE(concat_exp, std::string) { return add_exp >> -((op(tk_cat)) >> concat_exp); };
    ACT(concat_exp) = [](auto& c, peg::Span sp, std::string first,
                         std::optional<std::tuple<Tok, std::string>> rest) -> std::string {
        note(c, "concat_exp", sp, rest ? 1u : 0u);
        return right(std::move(first), rest);
    };
    RULE(rel_exp, std::string) { return concat_exp >> *((rel_op()) >> concat_exp); };
    ACT(rel_exp) = [](auto& c, peg::Span sp, std::string first,
                      std::vector<std::tuple<Tok, std::string>> rest) -> std::string {
        note(c, "rel_exp", sp, rest.size());
        return left(std::move(first), rest);
    };
    RULE(and_exp, std::string) { return rel_exp >> *((op('&')) >> rel_exp); };
    ACT(and_exp) = [](auto& c, peg::Span sp, std::string first,
                      std::vector<std::tuple<Tok, std::string>> rest) -> std::string {
        note(c, "and_exp", sp, rest.size());
        return left(std::move(first), rest);
    };
    RULE(or_exp, std::string) { return and_exp >> *((op('|')) >> and_exp); };
    ACT(or_exp) = [](auto& c, peg::Span sp, std::string first,
                     std::vector<std::tuple<Tok, std::string>> rest) -> std::string {
        note(c, "or_exp", sp, rest.size());
        return left(std::move(first), rest);
    };

    RULE(exp, std::string) { return or_exp; };
    // The whole input: what is left over is a failure.
    RULE(program, std::string) { return exp >> eof; };
    PEG_START(exp);
};

static_assert(peg::detail::capture_cut_free_v<ChainExpr, ChainExpr::exp_tag>);
static_assert(peg::detail::capture_sparse_v<ChainExpr, ChainExpr::exp_tag>);

// The chain from the entry: the six levels, and primary as the operand.
static_assert(peg::detail::capture_chain_v<ChainExpr, ChainExpr::or_exp_tag, true>);
static_assert(peg::detail::capture_chain<ChainExpr, ChainExpr::or_exp_tag, true>::count == 6);
static_assert(std::is_same_v<peg::detail::capture_chain<ChainExpr, ChainExpr::or_exp_tag, true>::Base,
                            ChainExpr::primary_tag>);
// From a level in the middle: the levels from there up, the concatenation
// and the sums and the products.
static_assert(peg::detail::capture_chain<ChainExpr, ChainExpr::rel_exp_tag, true>::count == 4);
// The operand is no level, and neither is the entry that only refers to one.
static_assert(!peg::detail::capture_chain_v<ChainExpr, ChainExpr::primary_tag, true>);
static_assert(!peg::detail::capture_chain_v<ChainExpr, ChainExpr::exp_tag, true>);
static_assert(!peg::detail::capture_chain_v<ChainExpr, ChainExpr::program_tag, true>);

// A value as text, to compare one with another whatever its type.
template<class T>
std::string shown(const T& value)
{
    if constexpr (std::is_same_v<T, std::string>) {
        return value;
    } else {
        return std::to_string(value);
    }
}

// What one entry came to through one executor.
struct Outcome
{
    bool matched = false;
    std::string value;
    std::size_t consumed = 0;
    std::size_t position = 0;
    std::vector<std::string> expected;
    std::vector<std::string> calls;
};

template<class G, class Tag, class Diag>
Outcome run_tree(const std::vector<Tok>& tokens)
{
    peg::Context<Tok, Trace, Diag> context{tokens, Trace{}};
    const peg::rule_ref<Tag> rule{};
    Outcome out;
    if (const auto value = G::template parse_ast(rule, context)) {
        out.matched = true;
        out.value = shown(*value);
    }
    out.consumed = context.mark();
    if (const auto& error = context.take_error()) {
        out.position = error->position();
        for (const auto& item : error->expected()) {
            out.expected.push_back(item.text);
        }
    }
    out.calls = context.user().calls;
    return out;
}

template<class G, class Tag, class Diag>
Outcome run_capture(const std::vector<Tok>& tokens)
{
    peg::Context<Tok, Trace, Diag> context{tokens, Trace{}};
    const peg::rule_ref<Tag> rule{};
    Outcome out;
    if (const auto value = G::template parse_ast_capture(rule, context)) {
        out.matched = true;
        out.value = shown(*value);
    }
    out.consumed = context.mark();
    if (const auto& error = context.take_error()) {
        out.position = error->position();
        for (const auto& item : error->expected()) {
            out.expected.push_back(item.text);
        }
    }
    out.calls = context.user().calls;
    return out;
}

void check_same(const Outcome& capture, const Outcome& tree)
{
    CHECK(capture.matched == tree.matched);
    CHECK(capture.consumed == tree.consumed);
    CHECK(capture.position == tree.position);
    if (tree.matched) {
        CHECK(capture.value == tree.value);
    }
    CHECK(capture.expected == tree.expected);
    CHECK(capture.calls == tree.calls);
}

// One input through both executors, under both policies: the tree executor
// is the reference.
template<class G, class Tag>
void check_alike(const std::vector<Tok>& tokens)
{
    check_same(run_capture<G, Tag, peg::diag_full>(tokens), run_tree<G, Tag, peg::diag_full>(tokens));
    check_same(run_capture<G, Tag, peg::diag_single>(tokens),
               run_tree<G, Tag, peg::diag_single>(tokens));
}

std::vector<Tok> tokens(const std::vector<int>& ids)
{
    std::vector<Tok> out;
    for (const int id : ids) {
        out.push_back(Tok{id});
    }
    return out;
}

// The tokens a random sequence is drawn from: the operands, every operator
// of every level, the parentheses, and one token that starts nothing.
constexpr int vocabulary[]{tk_name, tk_name, tk_name, tk_number, tk_number, '(', ')',
                           '|',   '&',      '<',      '>',        tk_le,      tk_ge,
                           tk_ne, tk_eq,    tk_cat,   tk_cat,     '+',        '-',
                           '*',   '/',      '%',     tk_idiv,    tk_semi};

} // namespace

TEST_CASE("operator chain: the ladder's values, spans and action calls, on the shapes that matter")
{
    using G = ChainExpr;
    using Exp = G::exp_tag;
    using Program = G::program_tag;

    struct Shape
    {
        const char* name;
        std::vector<int> ids;
        const char* value;
    };
    const Shape shapes[]{
        {"name", {tk_name}, "x"},
        {"sum", {tk_name, '+', tk_name}, "(+ x x)"},
        {"left", {tk_name, '-', tk_name, '-', tk_name}, "(- (- x x) x)"},
        {"product", {tk_name, '*', tk_number, '+', tk_name}, "(+ (* x n) x)"},
        {"right", {tk_name, tk_cat, tk_name, tk_cat, tk_number}, "(.. x (.. x n))"},
        {"levels", {tk_number, tk_ge, tk_name, tk_cat, tk_number, '|', tk_name},
         "(| (>= n (.. x n)) x)"},
        {"paren", {'(', tk_name, '+', tk_number, ')', '*', '(', tk_name, ')'},
         "(* ((+ x n)) (x))"},
        {"paren whole", {'(', tk_name, '+', tk_number, ')'}, "((+ x n))"},
        {"operator at the start", {'+', tk_name}, nullptr},
        {"operator at the end", {tk_name, '+'}, "x"},
        {"two operands", {tk_name, tk_name}, "x"},
        {"nothing", {}, nullptr},
        {"empty parentheses", {'(', ')'}, nullptr},
        {"unclosed", {'(', tk_name, '+', tk_number}, nullptr},
    };
    for (const auto& shape : shapes) {
        const auto input = tokens(shape.ids);
        const auto capture = run_capture<G, Exp, peg::diag_single>(input);
        const auto tree = run_tree<G, Exp, peg::diag_single>(input);
        if (shape.value != nullptr) {
            CHECK_MESSAGE(capture.matched, shape.name);
            CHECK_MESSAGE(capture.value == shape.value, shape.name);
        } else {
            CHECK_MESSAGE(!capture.matched, shape.name);
        }
        check_alike<G, Exp>(input);
        check_alike<G, Program>(input);
        (void)tree;
    }

    // The whole input: what is left over is a failure at the first token
    // that is left.
    const auto leftover = run_capture<G, Program, peg::diag_single>(tokens({tk_name, '+', tk_name, tk_semi, tk_name}));
    CHECK(!leftover.matched);
    CHECK(leftover.consumed == 0);
    check_alike<G, Program>(tokens({tk_name, '+', tk_name, tk_semi, tk_name}));
    check_alike<G, Program>(tokens({tk_name, tk_semi}));
    check_alike<G, Program>(tokens({tk_name}));

    // A level in the middle is an entry of its own: the chain starts there.
    check_alike<G, G::add_exp_tag>(tokens({tk_name, '+', tk_name, tk_cat, tk_name}));
    check_alike<G, G::mul_exp_tag>(tokens({tk_name, '*', tk_name, '+', tk_name}));
}

TEST_CASE("operator chain: random token sequences through both executors")
{
    using G = ChainExpr;
    constexpr std::size_t rounds = 3000;
    std::mt19937 random{20261220u};
    std::size_t matched = 0;
    for (std::size_t round = 0; round < rounds; ++round) {
        std::vector<Tok> input;
        const std::size_t length = random() % 13;
        for (std::size_t i = 0; i < length; ++i) {
            input.push_back(Tok{vocabulary[random() % (sizeof(vocabulary) / sizeof(vocabulary[0]))]});
        }
        const auto tree = run_tree<G, G::exp_tag, peg::diag_full>(input);
        matched += tree.matched ? 1u : 0u;
        check_alike<G, G::exp_tag>(input);
        check_alike<G, G::program_tag>(input);
    }
    // Both kinds of outcome were exercised.
    CHECK(matched > rounds / 10);
    CHECK(matched < rounds - rounds / 10);
}

// ---------------------------------------------------------------------------
// A default-valued operand with no event, and an Abort from a custom leaf
// ---------------------------------------------------------------------------

// A void body without an action yields the grammar's default node value and
// writes no sparse event. A chain cannot take its action's start from the
// operand's first event: that event may be the following operator, or absent.
struct PEG_GRAMMAR(ChainDefaultBase, int)
{
    using Token = Tok;
    static constexpr auto the(int id)
    {
        return tok_is<Tok, int>{id};
    }
    static constexpr auto op(int id)
    {
        return tok(tok_is<Tok, int>{id});
    }
    static int value(peg::Span sp, std::size_t count)
    {
        return static_cast<int>(sp.start * 1000 + sp.end * 10 + count);
    }
    RULE(atom, int) { return the(tk_name); };
    RULE(mul, int) { return atom >> *(op('*') >> atom); };
    ACT(mul) = [](auto& c, peg::Span sp, int, std::vector<std::tuple<Tok, int>> rest) -> int {
        note(c, "mul", sp, rest.size());
        return value(sp, rest.size());
    };
    RULE(add, int) { return mul >> *((op('+') | op('-')) >> mul); };
    ACT(add) = [](auto& c, peg::Span sp, int, std::vector<std::tuple<Tok, int>> rest) -> int {
        note(c, "add", sp, rest.size());
        return value(sp, rest.size());
    };
    RULE(cat, int) { return add >> -(op(tk_cat) >> cat); };
    ACT(cat) = [](auto& c, peg::Span sp, int, std::optional<std::tuple<Tok, int>> rest) -> int {
        note(c, "cat", sp, rest ? 1u : 0u);
        return value(sp, rest ? 1u : 0u);
    };
    RULE(program, int) { return cat >> eof; };
    PEG_START(program);
};

static_assert(peg::detail::capture_sparse_v<ChainDefaultBase, ChainDefaultBase::cat_tag>);
static_assert(peg::detail::capture_chain_v<ChainDefaultBase, ChainDefaultBase::cat_tag, true>);
static_assert(peg::detail::capture_chain<ChainDefaultBase, ChainDefaultBase::cat_tag, true>::count == 3);

TEST_CASE("operator chain: an eventless default-valued operand keeps every action's span")
{
    using G = ChainDefaultBase;
    for (const auto& input : {tokens({tk_name}),
                              tokens({tk_name, '*', tk_name}),
                              tokens({tk_name, '*', tk_name, '+', tk_name}),
                              tokens({tk_name, '+', tk_name, tk_cat, tk_name, tk_cat, tk_name}),
                              tokens({tk_name, '*', tk_name, tk_cat, tk_name, '+', tk_name})}) {
        check_alike<G, G::cat_tag>(input);
        check_alike<G, G::program_tag>(input);
    }
    const auto single = run_capture<G, G::cat_tag, peg::diag_single>(tokens({tk_name}));
    REQUIRE(single.matched);
    CHECK(single.value == "10");
}

// Custom expressions implement the same ParseResult protocol as the built-in
// ones, so one may return Abort even though the static chain analysis does not
// know the expression. Such an operand is a capability barrier. The runtime
// chain also propagates Abort explicitly, rather than treating it as an
// ordinary mismatch that admits a fallback or ends a repetition.
struct AbortOnName
{
    using is_peg = void;
    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
    {
        const bool abort = ctx.mark() != 0 && ctx.at(ctx.mark() - 1).id == tk_name;
        return {!abort, nullptr, abort};
    }
};
inline constexpr AbortOnName abort_on_name{};

struct PEG_GRAMMAR(ChainAbort, int)
{
    using Token = Tok;
    static constexpr auto the(int id)
    {
        return tok_is<Tok, int>{id};
    }
    static constexpr auto op(int id)
    {
        return tok(tok_is<Tok, int>{id});
    }
    RULE(atom, int) { return (the(tk_number) | the(tk_name)) >> abort_on_name; };
    ACT(atom) = [](auto&, peg::Span) -> int { return 1; };
    RULE(sum, int) { return atom >> *(op('+') >> atom); };
    ACT(sum) = [](auto&, peg::Span, int, std::vector<std::tuple<Tok, int>> rest) -> int {
        return 3 + static_cast<int>(rest.size());
    };
    RULE(fallback, int) { return the(tk_name); };
    ACT(fallback) = [](auto&, peg::Span) -> int { return 7; };
    RULE(root, int) { return sum | fallback; };
    PEG_START(root);
};

static_assert(!peg::detail::capture_chain_v<ChainAbort, ChainAbort::sum_tag, true>);

TEST_CASE("operator chain: a custom operand's Abort is never a fallback or repetition end")
{
    using G = ChainAbort;
    // The first operand aborts after its token.
    check_alike<G, G::root_tag>(tokens({tk_name}));
    // The operand after the operator aborts; the operator cannot be rolled
    // back as though the repetition had merely ended.
    check_alike<G, G::root_tag>(tokens({tk_number, '+', tk_name}));
    for (const auto& input : {tokens({tk_number}), tokens({tk_number, '+', tk_number}),
                              tokens({tk_number, '+', tk_number, '+', tk_name})}) {
        check_alike<G, G::root_tag>(input);
    }
    const auto aborted = run_capture<G, G::root_tag, peg::diag_single>(tokens({tk_name}));
    CHECK(!aborted.matched);
    CHECK(aborted.value.empty());

    // Exercise the runtime propagation too, independently of the capability
    // barrier that keeps this custom operand off the public chain fast path.
    const auto direct = []<class Diag>(const std::vector<Tok>& input) {
        peg::Context<Tok, Trace, Diag> context{input, Trace{}};
        context.begin_parse();
        peg::detail::CaptureContext<decltype(context), true> capture{context};
        const auto result =
            peg::detail::capture_chain_run<G, G::sum_tag, true, decltype(context), true, 0>(capture);
        CHECK(!result.success);
        CHECK(result.aborted);
        CHECK(context.mark() == 0);
        CHECK(capture.log.size() == 0);
    };
    for (const auto& input : {tokens({tk_name}), tokens({tk_number, '+', tk_name})}) {
        direct.template operator()<peg::diag_full>(input);
        direct.template operator()<peg::diag_single>(input);
    }
}

// ---------------------------------------------------------------------------
// What keeps the chain off
// ---------------------------------------------------------------------------

// A rule of the ladder's shape without an action is not a level: its value
// is its body's, a pair.
struct PEG_GRAMMAR(ChainNoAction, int)
{
    using Token = Tok;
    static constexpr auto the(int id)
    {
        return tok_is<Tok, int>{id};
    }
    static constexpr auto op(int id)
    {
        return tok(tok_is<Tok, int>{id});
    }
    using Rest = std::vector<std::tuple<Tok, int>>;
    RULE(atom, int) { return the(tk_name); };
    ACT(atom) = [](auto&, peg::Span) -> int { return 1; };
    // Its value is its body's: the first operand and the rest.
    RULE(sum, std::tuple<int, Rest>) { return atom >> *(op('+') >> atom); };
    RULE(twice, int) { return sum >> the(tk_semi); };
    ACT(twice) = [](auto&, peg::Span, int, Rest) -> int { return 2; };
    PEG_START(twice);
};

// No level: sum has no action. So no chain from it, and none from twice.
static_assert(!peg::detail::capture_chain_v<ChainNoAction, ChainNoAction::sum_tag, true>);
static_assert(!peg::detail::capture_chain_v<ChainNoAction, ChainNoAction::twice_tag, true>);

// An operator of two levels: the next token would not say which level takes
// it.
struct PEG_GRAMMAR(ChainSharedOperator, int)
{
    using Token = Tok;
    static constexpr auto the(int id)
    {
        return tok_is<Tok, int>{id};
    }
    static constexpr auto op(int id)
    {
        return tok(tok_is<Tok, int>{id});
    }
    RULE(atom, int) { return the(tk_name); };
    ACT(atom) = [](auto&, peg::Span) -> int { return 1; };
    RULE(sum, int) { return atom >> *((op('+') | op('-')) >> atom); };
    ACT(sum) = [](auto&, peg::Span, int, std::vector<std::tuple<Tok, int>>) -> int { return 3; };
    RULE(diff, int) { return sum >> *((op('-') | op('*')) >> sum); };
    ACT(diff) = [](auto&, peg::Span, int, std::vector<std::tuple<Tok, int>>) -> int { return 4; };
    PEG_START(diff);
};

static_assert(peg::detail::capture_chain<ChainSharedOperator, ChainSharedOperator::diff_tag, true>::count == 2);
static_assert(!peg::detail::capture_chain_v<ChainSharedOperator, ChainSharedOperator::diff_tag, true>);
// From the level below, the operator is no one else's.
static_assert(peg::detail::capture_chain_v<ChainSharedOperator, ChainSharedOperator::sum_tag, true>);

// A commit under the operand: an Abort could stop the ladder where the loop
// cannot, so the chain stays off.
struct PEG_GRAMMAR(ChainCut, int)
{
    using Token = Tok;
    static constexpr auto the(int id)
    {
        return tok_is<Tok, int>{id};
    }
    static constexpr auto op(int id)
    {
        return tok(tok_is<Tok, int>{id});
    }
    RULE(atom, int) { return commit(the(tk_name)) | the(tk_number); };
    ACT(atom) = [](auto&, peg::Span) -> int { return 1; };
    RULE(sum, int) { return atom >> *(op('+') >> atom); };
    ACT(sum) = [](auto&, peg::Span, int, std::vector<std::tuple<Tok, int>>) -> int { return 3; };
    PEG_START(sum);
};

static_assert(peg::detail::capture_chain<ChainCut, ChainCut::sum_tag, true>::count == 1);
static_assert(!peg::detail::capture_chain_v<ChainCut, ChainCut::sum_tag, true>);

// The shapes that keep the chain off parse as they did: the tree executor
// again.
TEST_CASE("operator chain: where the chain does not apply, the ladder runs as rules")
{
    for (const auto& input : {tokens({tk_name, '+', tk_name, '-', tk_name, tk_semi}),
                              tokens({tk_name, tk_semi}), tokens({tk_name})}) {
        check_alike<ChainNoAction, ChainNoAction::twice_tag>(input);
    }
    for (const auto& input : {tokens({tk_name, '+', tk_name, '-', tk_name, '*', tk_name}),
                              tokens({tk_name, tk_number}), tokens({tk_name})}) {
        check_alike<ChainSharedOperator, ChainSharedOperator::diff_tag>(input);
    }
    for (const auto& input : {tokens({tk_name, '+', tk_number}), tokens({tk_name}), tokens({tk_number}),
                              tokens({tk_semi})}) {
        check_alike<ChainCut, ChainCut::sum_tag>(input);
    }
}

// ---------------------------------------------------------------------------
// Actions that only throw
// ---------------------------------------------------------------------------

struct Boom
{
};

// Every action of the chain throws: once such an action is inlined, MSVC
// reports whatever follows the call as unreachable code at /O2, an error
// under /WX. The chain's fold compiles with them, and the throw comes out.
struct PEG_GRAMMAR(ChainThrows, int)
{
    using Token = Tok;
    static constexpr auto the(int id)
    {
        return tok_is<Tok, int>{id};
    }
    static constexpr auto op(int id)
    {
        return tok(tok_is<Tok, int>{id});
    }
    RULE(atom, int) { return the(tk_name); };
    ACT(atom) = [](auto&, peg::Span) -> int { throw Boom{}; };
    RULE(inner, int) { return atom >> *(op('*') >> atom); };
    ACT(inner) = [](auto&, peg::Span, int, std::vector<std::tuple<Tok, int>>) -> int { throw Boom{}; };
    RULE(outer, int) { return inner >> *(op('+') >> inner); };
    ACT(outer) = [](auto&, peg::Span, int, std::vector<std::tuple<Tok, int>>) -> int { throw Boom{}; };
    PEG_START(outer);
};

static_assert(peg::detail::capture_chain<ChainThrows, ChainThrows::outer_tag, true>::count == 2);

TEST_CASE("operator chain: actions that only throw")
{
    const auto input = tokens({tk_name, '+', tk_name, '*', tk_name});
    {
        peg::Context<Tok, void, peg::diag_single> context{input};
        const peg::rule_ref<ChainThrows::outer_tag> rule{};
        CHECK_THROWS_AS(static_cast<void>(ChainThrows::parse_ast_capture(rule, context)), Boom);
    }
    {
        peg::Context<Tok, void, peg::diag_single> context{input};
        const peg::rule_ref<ChainThrows::outer_tag> rule{};
        CHECK_THROWS_AS(static_cast<void>(ChainThrows::parse_ast(rule, context)), Boom);
    }
}
