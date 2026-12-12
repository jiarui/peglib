// Actions and the fold behind parse_ast (the value half of the v2 interface).
//
// A rule's ACT turns its body's value into the rule's result. The body's
// value is rebuilt from the final tree by the static fold: a sequence drops
// its void children and collapses what remains (one value, or a tuple), * +
// n* give a vector, -e an optional, an alternation the winning branch. A
// rule without ACT is transparent. Actions run once per match of the final
// tree and never for a backtracked match; nothing is stored on a node, so
// values are moved up and a move-only result type composes.
//
// Ported from v1's typed_action_test.cpp and alias_action_test.cpp, plus
// what v2 adds: left recursion with actions, the three action forms, and
// I5 for an action that throws.
#include "doctest.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "support.hpp"

namespace
{

// Copyable result type. `tag` records which rule's action produced the value.
struct Node
{
    int value = 0;
    int tag = 0;
};

// Move-only result type (an AST with unique_ptr children): the case a fold
// that copies, or stores a value on a shared node, cannot support.
struct MoveNode
{
    int value = 0;
    std::unique_ptr<MoveNode> child;

    MoveNode() = default;
    explicit MoveNode(int v) : value{v} {}
    MoveNode(MoveNode&&) noexcept = default;
    MoveNode& operator=(MoveNode&&) noexcept = default;
    MoveNode(const MoveNode&) = delete;
    MoveNode& operator=(const MoveNode&) = delete;
};

// User data: how many times an action ran, and the spans it was given.
struct State
{
    int runs = 0;
    bool throw_now = false;
    std::vector<peg::Span> spans;
};

// The span an action received, as text.
template<class Ctx>
std::string text(Ctx& ctx, peg::Span sp)
{
    return ctx.slice(sp);
}

} // namespace

// ---------------------------------------------------------------------------
// The grammar of v1's typed_action_test, 1 to 9: one rule per expression shape.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Typed, Node)
{
    RULE(a) { return ch('x'); };
    ACT(a) = [](auto& c, peg::Span sp) -> Node {
        return Node{c.at(sp.start), 1};
    };
    RULE(t) { return tok('x'); };
    ACT(t) = [](auto&, peg::Span, char ch) -> Node {
        return Node{ch, 1};
    };
    RULE(inner) { return tok('1'); };
    ACT(inner) = [](auto&, peg::Span, char) -> Node {
        return Node{7, 2};
    };
    RULE(outer1) { return 'a' >> inner; };
    ACT(outer1) = [](auto&, peg::Span, Node n) -> Node {
        return Node{n.value + 1, 3};
    };
    RULE(outer2) { return tok('a') >> inner; };
    ACT(outer2) = [](auto&, peg::Span, char op, Node n) -> Node {
        return Node{op + n.value, 4};
    };
    RULE(many) { return *inner; };
    ACT(many) = [](auto&, peg::Span, std::vector<Node> rest) -> Node {
        int sum = 0;
        for (const Node& n : rest) {
            sum += n.value;
        }
        return Node{sum, 5};
    };
    RULE(d) { return tok('1'); };
    ACT(d) = [](auto&, peg::Span, char) -> Node {
        return Node{1, 6};
    };
    RULE(expr) { return d >> *(tok('+') >> d); };
    ACT(expr) = [](auto&, peg::Span, Node first, std::vector<std::tuple<char, Node>> rest) -> Node {
        int acc = first.value;
        for (const auto& [operator_, rhs] : rest) { // (a name that hides no rule)
            static_cast<void>(operator_);
            acc += rhs.value;
        }
        return Node{acc, 7};
    };
    RULE(wrap) { return d; };
    RULE(maybe) { return -d; };
    ACT(maybe) = [](auto&, peg::Span, std::optional<Node> n) -> Node {
        return Node{n ? n->value : -1, 8};
    };
    RULE(x) { return tok('a'); };
    ACT(x) = [](auto&, peg::Span, char) -> Node {
        return Node{1, 9};
    };
    RULE(y) { return tok('b'); };
    ACT(y) = [](auto&, peg::Span, char) -> Node {
        return Node{2, 10};
    };
    RULE(choice) { return x | y; };
    ACT(choice) = [](auto&, peg::Span, Node n) -> Node {
        return Node{n.value * 10, 11};
    };
    RULE(op) { return tok('+') | tok('-'); };
    ACT(op) = [](auto&, peg::Span, char op) -> Node {
        return Node{op, 12};
    };
    RULE(pair) { return d >> d; };
    ACT(pair) = [](auto&, peg::Span, Node a, Node b) -> Node {
        return Node{a.value + b.value, 13};
    };
    PEG_START(a);
};

// Counts runs through ctx.user(): `counted` is `a` with a counting action.
struct PEG_GRAMMAR(Counted, Node)
{
    RULE(hit) { return tok('s'); };
    ACT(hit) = [](auto& c, peg::Span, char) -> Node {
        ++c.user().runs;
        return Node{7, 1};
    };
    RULE(p1) { return hit; };
    RULE(p2) { return hit; };
    RULE(shared) { return (p1 >> 'x') | p2; };
    ACT(shared) = [](auto&, peg::Span, Node n) -> Node {
        return Node{n.value + 1, 2};
    };
    // For the cut case: a value is produced, then the cut commits, then 'x' is missing.
    RULE(committed) { return commit(hit >> cut >> 'x'); };
    ACT(committed) = [](auto&, peg::Span, Node n) -> Node {
        return Node{n.value, 3};
    };
    // For recovery: fails on anything but a match followed by ';'.
    RULE(needs_semi) { return tok('1') >> ch(';'); };
    ACT(needs_semi) = [](auto& c, peg::Span, char) -> Node {
        ++c.user().runs;
        return Node{1, 4};
    };
    PEG_RECOVER(needs_semi, peg::sync_set({';'}));
    PEG_START(shared);
};

TEST_CASE("action: a void body gives the action the Context and the Span")
{
    const std::string in{"x"};
    peg::Context ctx{in};
    auto ast = Typed::parse_ast(Typed::a, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 'x');
    CHECK(ast->tag == 1);
}

TEST_CASE("action: tok keeps the matched element")
{
    const std::string in{"x"};
    peg::Context ctx{in};
    auto ast = Typed::parse_ast(Typed::t, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 'x');
    static_assert(std::is_same_v<decltype(ast), std::optional<Node>>);
}

TEST_CASE("action: a sequence drops its void children and unwraps a single result")
{
    const std::string in{"a1"};
    peg::Context ctx{in};
    auto ast = Typed::parse_ast(Typed::outer1, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 8); // inner's 7, +1
    CHECK(ast->tag == 3);
}

TEST_CASE("action: two non-void children give two arguments")
{
    const std::string in{"a1"};
    peg::Context ctx{in};
    auto ast = Typed::parse_ast(Typed::outer2, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 'a' + 7);
    CHECK(ast->tag == 4);
}

TEST_CASE("action: *e yields a vector")
{
    const std::string in{"111"};
    peg::Context ctx{in};
    auto ast = Typed::parse_ast(Typed::many, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 21); // three times 7
    CHECK(ast->tag == 5);
}

TEST_CASE("action: a >> *(op >> a) gives the left-fold shape")
{
    // The operator-precedence shape real grammars use: first, then pairs.
    for (std::string_view in : {"1", "1+1", "1+1+1+1"}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto ast = Typed::parse_ast(Typed::expr, ctx);
        REQUIRE(ast.has_value());
        CHECK(ast->value == static_cast<int>((in.size() + 1) / 2)); // as many as operands
        CHECK(ctx.mark() == in.size());
    }
}

TEST_CASE("action: a rule without ACT passes its body's value through")
{
    const std::string in{"1"};
    peg::Context ctx{in};
    auto ast = Typed::parse_ast(Typed::wrap, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 1); // d's value, untouched
    CHECK(ast->tag == 6);
}

TEST_CASE("action: -e yields an optional")
{
    {
        const std::string in{"1"};
        peg::Context ctx{in};
        auto ast = Typed::parse_ast(Typed::maybe, ctx);
        REQUIRE(ast.has_value());
        CHECK(ast->value == 1);
    }
    {
        const std::string in{""};
        peg::Context ctx{in};
        auto ast = Typed::parse_ast(Typed::maybe, ctx);
        REQUIRE(ast.has_value());
        CHECK(ast->value == -1); // absent
    }
}

TEST_CASE("action: an alternation gives the winning branch's value")
{
    for (auto [in, want] : {std::pair{"a", 10}, std::pair{"b", 20}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto ast = Typed::parse_ast(Typed::choice, ctx);
        REQUIRE(ast.has_value());
        CHECK(ast->value == want);
    }
}

TEST_CASE("action: an alternation of tok leaves yields the matched element")
{
    // v1 defect 2: the alternation's value is the element (char), not a node value.
    for (auto [in, want] : {std::pair{"+", '+'}, std::pair{"-", '-'}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto ast = Typed::parse_ast(Typed::op, ctx);
        REQUIRE(ast.has_value());
        CHECK(ast->value == want);
    }
}

struct PEG_GRAMMAR(Mover, MoveNode)
{
    RULE(d) { return tok('1'); };
    ACT(d) = [](auto&, peg::Span, char) -> MoveNode {
        return MoveNode{1};
    };
    RULE(expr) { return d >> *((tok('+') | tok('-')) >> d); };
    ACT(expr) = [](auto&,
                   peg::Span,
                   MoveNode first,
                   std::vector<std::tuple<char, MoveNode>> rest) -> MoveNode {
        MoveNode acc{first.value};
        acc.child = std::make_unique<MoveNode>(std::move(first));
        for (auto& [op, rhs] : rest) {
            acc.value += op == '+' ? rhs.value : -rhs.value;
        }
        return acc;
    };
    PEG_START(expr);
};

TEST_CASE("action: a move-only result type composes")
{
    // v1 defect 1: values are moved up through by-value parameters and
    // vectors of move-only elements.
    for (std::string_view in : {"1", "1+1", "1+1-1+1"}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto ast = Mover::parse_ast(ctx);
        REQUIRE(ast.has_value());
        CHECK(ast->value == (in == "1+1-1+1" ? 2 : static_cast<int>((in.size() + 1) / 2)));
        REQUIRE(ast->child != nullptr);
        CHECK(ast->child->value == 1);
        CHECK(ast->child->child == nullptr);
    }
    static_assert(!std::is_copy_constructible_v<MoveNode>);
}

TEST_CASE("action: only the final tree is folded (a backtracked match runs no action)")
{
    // On "s": p1 matches hit, then 'x' fails, the branch is backtracked, p2
    // takes the memoized hit. hit's action runs exactly once.
    const std::string in{"s"};
    peg::Context<char, State> ctx{in, State{}};
    auto ast = Counted::parse_ast(ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 8);
    CHECK(ast->tag == 2);
    CHECK(ctx.user().runs == 1);
}

TEST_CASE("action: a cut-committed failure gives nullopt and runs no action")
{
    const std::string in{"s"};
    peg::Context<char, State> ctx{in, State{}};
    CHECK_FALSE(Counted::parse_ast(Counted::committed, ctx).has_value());
    CHECK(ctx.user().runs == 0);
    CHECK(ctx.take_error().has_value());
}

TEST_CASE("action: a recovered rule yields a default value and runs no action")
{
    // v1 returned a null tree for a recovered rule; v2 a marker node (I3), so
    // parse_ast yields the result type's default value instead of nullopt.
    const std::string in{"9;"};
    peg::Context<char, State> ctx{in, State{}};
    auto ast = Counted::parse_ast(Counted::needs_semi, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 0);
    CHECK(ast->tag == 0);
    CHECK(ctx.user().runs == 0);
    REQUIRE(ctx.diagnostics().size() == 1);
    CHECK(ctx.diagnostics()[0].position() == 0);
}

// A recoverable rule inside a repetition. At the end of the input there is
// nothing to resync to: that failure is a plain one. v1 "recovered" it into
// an empty match and reported a diagnostic for every input (DESIGN.md 4.5).
struct PEG_GRAMMAR(RecList, Node)
{
    RULE(item) { return tok('x'); };
    ACT(item) = [](auto&, peg::Span, char) -> Node {
        return Node{1, 1};
    };
    RULE(list, std::vector<Node>) { return +item; };
    ACT(list) = [](auto&, peg::Span, std::vector<Node> v) -> std::vector<Node> {
        return v;
    };
    PEG_RECOVER(item, peg::sync_set({';'}));
    PEG_START(list);
};

TEST_CASE("action: a recoverable rule failing at the end of the input is a plain failure")
{
    {
        const std::string in{"xx"};
        peg::Context ctx{in};
        auto list = RecList::parse_ast(ctx);
        REQUIRE(list.has_value());
        REQUIRE(list->size() == 2);
        CHECK((*list)[0].value == 1);
        CHECK((*list)[1].value == 1);
        CHECK(ctx.ended());
        CHECK(ctx.diagnostics().empty()); // a well-formed input reports nothing
    }
    {
        const std::string in{"x;x"};
        peg::Context ctx{in};
        auto list = RecList::parse_ast(ctx);
        REQUIRE(list.has_value());
        REQUIRE(list->size() == 3);
        CHECK((*list)[0].value == 1);
        CHECK((*list)[1].value == 0); // the recovered item: a default value
        CHECK((*list)[1].tag == 0);
        CHECK((*list)[2].value == 1);
        CHECK(ctx.ended());
        REQUIRE(ctx.diagnostics().size() == 1); // only the real one
        CHECK(ctx.diagnostics()[0].position() == 1);
    }
}

// ---------------------------------------------------------------------------
// Aliases: a rule whose body is one reference. In v2 every rule match owns
// its node (I4), so every action in a chain fires, the inner ones included
// (v1's on_match limitation does not carry over).
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Alias, Node)
{
    RULE(inner) { return tok('1'); };
    ACT(inner) = [](auto& c, peg::Span, char) -> Node {
        ++c.user().runs;
        return Node{1, 1};
    };
    RULE(wrap) { return inner; };
    ACT(wrap) = [](auto& c, peg::Span, Node) -> Node {
        ++c.user().runs;
        return Node{100, 2};
    };
    RULE(c) { return tok('1'); };
    ACT(c) = [](auto&, peg::Span, char) -> Node {
        return Node{1, 1};
    };
    RULE(b) { return c; };
    ACT(b) = [](auto&, peg::Span, Node n) -> Node {
        return Node{n.value + 10, 2};
    };
    RULE(a) { return b; };
    ACT(a) = [](auto&, peg::Span, Node n) -> Node {
        return Node{n.value + 100, 3};
    };
    RULE(middle) { return c; };
    ACT(middle) = [](auto&, peg::Span, Node n) -> Node {
        return Node{n.value * 10, 4};
    };
    RULE(root) { return middle; };
    ACT(root) = [](auto&, peg::Span, Node n) -> Node {
        return Node{n.value, 5};
    };
    RULE(x) { return tok('x'); };
    ACT(x) = [](auto&, peg::Span, char) -> Node {
        return Node{1, 6};
    };
    RULE(y) { return tok('y'); };
    ACT(y) = [](auto&, peg::Span, char) -> Node {
        return Node{2, 7};
    };
    RULE(alternation) { return x | y; };
    PEG_START(wrap);
};

TEST_CASE("alias: an alias with its own action fires that action")
{
    const std::string in{"1"};
    peg::Context<char, State> ctx{in, State{}};
    auto ast = Alias::parse_ast(Alias::wrap, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 100);
    CHECK(ast->tag == 2);
    CHECK(ctx.user().runs == 2); // the inner action ran too
}

TEST_CASE("alias: an alias without ACT passes the value through")
{
    const std::string in{"1"};
    peg::Context ctx{in};
    auto ast = Typed::parse_ast(Typed::wrap, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 1);
    CHECK(ast->tag == 6);
}

TEST_CASE("alias: a chain of aliases composes every layer")
{
    const std::string in{"1"};
    peg::Context ctx{in};
    auto ast = Alias::parse_ast(Alias::a, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 111); // c: 1, b: +10, a: +100
    CHECK(ast->tag == 3);
}

TEST_CASE("alias: a transform reached from a parent composes")
{
    const std::string in{"1"};
    peg::Context ctx{in};
    auto ast = Alias::parse_ast(Alias::root, ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 10); // c: 1, middle: *10, root: as is
    CHECK(ast->tag == 5);
}

TEST_CASE("alias: an alternation gives the winner's value")
{
    for (auto [in, want, tag] : {std::tuple{"x", 1, 6}, std::tuple{"y", 2, 7}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto ast = Alias::parse_ast(Alias::alternation, ctx);
        REQUIRE(ast.has_value());
        CHECK(ast->value == want);
        CHECK(ast->tag == tag);
    }
}

// ---------------------------------------------------------------------------
// The action forms, and declared result types.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Forms, int)
{
    RULE(p) { return tok('p'); };
    ACT(p) = [](auto& c, peg::Span sp, char) -> int {
        return c.at(sp.start);
    };
    RULE(q) { return tok('q'); };
    ACT(q) = [](peg::Span, char) -> int {
        return 1;
    }; // no Context
    RULE(r) { return tok('r'); };
    ACT(r) = [](char ch) {
        return ch;
    }; // neither
    RULE(void_body) { return lit("nil"); };
    ACT(void_body) = [] {
        return 0;
    };
    RULE(concrete) { return tok('c'); };
    ACT(concrete) = [](const peg::Context<char>& c, peg::Span sp, char) -> int {
        return static_cast<int>(c.at(sp.start));
    };
    RULE(ref_param) { return +tok(digit); };
    ACT(ref_param) = [](auto&, peg::Span, const std::vector<char>& digits) -> int {
        int v = 0;
        for (char d : digits) {
            v = v * 10 + (d - '0');
        }
        return v;
    };
    RULE(tbl, std::map<int, int>) { return p >> q; };
    ACT(tbl) = [](auto&, peg::Span, int key, int val) -> std::map<int, int> {
        return {{key, val}};
    };
    RULE(two, std::pair<int, int>) { return q >> r; };
    ACT(two) = [](auto&, peg::Span, int x, int y) -> std::pair<int, int> {
        return {x, y};
    };
    PEG_START(p);
};

TEST_CASE("action: the Context and Span parameters may be omitted")
{
    const std::string in{"pqr"};
    peg::Context ctx{in};
    auto p = Forms::parse_ast(Forms::p, ctx);
    REQUIRE(p.has_value());
    CHECK(*p == 'p');
    ctx.reset(1);
    auto q = Forms::parse_ast(Forms::q, ctx);
    REQUIRE(q.has_value());
    CHECK(*q == 1);
    ctx.reset(2);
    auto r = Forms::parse_ast(Forms::r, ctx);
    REQUIRE(r.has_value());
    CHECK(*r == 'r');
}

TEST_CASE("action: a void body takes no argument after the Span")
{
    const std::string in{"nil"};
    peg::Context ctx{in};
    auto v = Forms::parse_ast(Forms::void_body, ctx);
    REQUIRE(v.has_value());
    CHECK(*v == 0);
    CHECK(ctx.ended());
}

TEST_CASE("action: a concrete Context type and a const reference parameter work")
{
    const std::string in{"c407"};
    peg::Context ctx{in};
    auto c = Forms::parse_ast(Forms::concrete, ctx);
    REQUIRE(c.has_value());
    CHECK(*c == 'c');
    ctx.reset(1);
    auto n = Forms::parse_ast(Forms::ref_param, ctx);
    REQUIRE(n.has_value());
    CHECK(*n == 407);
}

TEST_CASE("action: a declared result type may contain commas")
{
    {
        const std::string in{"pq"};
        peg::Context ctx{in};
        auto tbl = Forms::parse_ast(Forms::tbl, ctx);
        static_assert(std::is_same_v<decltype(tbl), std::optional<std::map<int, int>>>);
        REQUIRE(tbl.has_value());
        CHECK(tbl->at('p') == 1);
        CHECK(ctx.ended());
    }
    {
        const std::string in{"qr"};
        peg::Context ctx{in};
        auto two = Forms::parse_ast(Forms::two, ctx);
        static_assert(std::is_same_v<decltype(two), std::optional<std::pair<int, int>>>);
        REQUIRE(two.has_value());
        CHECK(two->first == 1);
        CHECK(two->second == 'r'); // r's value is its element, as an int
    }
}

// ---------------------------------------------------------------------------
// I5: an action may throw. The exception leaves parse_ast as is, after the
// memo is cleared; the Context is reusable.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Throwing, Node)
{
    RULE(item) { return tok('i'); };
    ACT(item) = [](auto& c, peg::Span, char) -> Node {
        if (c.user().throw_now) {
            throw std::runtime_error("action");
        }
        return Node{1, 1};
    };
    RULE(list) { return item >> *(',' >> item); };
    ACT(list) = [](auto&, peg::Span, Node first, std::vector<Node> rest) -> Node {
        int n = 1;
        for (const Node& r : rest) {
            n += r.value;
        }
        return Node{first.value * n, 2};
    };
    PEG_START(list);
};

TEST_CASE("I5: an exception thrown by an action leaves a reusable Context")
{
    const std::string in{"i,i,i"};
    peg::Context<char, State> ctx{in, State{}};
    ctx.user().throw_now = true;
    CHECK(v2test::throws<std::runtime_error>([&] { (void)Throwing::parse_ast(ctx); }));
    CHECK(ctx.lr_top() == nullptr);
    CHECK(ctx.cut_depth() == 0);

    // Reuse: the same Context, the same input, the action behaving again.
    ctx.user().throw_now = false;
    ctx.reset(0);
    auto ast = Throwing::parse_ast(ctx);
    REQUIRE(ast.has_value());
    CHECK(ast->value == 3);
    CHECK(ctx.ended());

    // And once more, to be sure the memo the exception cleared is rebuilt.
    ctx.reset(0);
    auto again = Throwing::parse_ast(ctx);
    REQUIRE(again.has_value());
    CHECK(again->value == 3);
}

// A grammar may throw out of the middle of a left-recursive rule's actions
// too; the growth loop itself has finished by then (actions run after the
// parse), so nothing is left half-grown.
struct PEG_GRAMMAR(LrThrow, int)
{
    RULE(n) { return +tok(digit); };
    ACT(n) = [](auto& c, peg::Span sp, std::vector<char>) -> int {
        if (c.user().throw_now) {
            throw std::runtime_error("action");
        }
        return std::stoi(c.slice(sp));
    };
    RULE(tail) { return sum >> '+' >> n; };
    ACT(tail) = [](auto&, peg::Span, int l, int r) -> int {
        return l + r;
    };
    RULE(sum) { return tail | n; };
    PEG_START(sum);
};

TEST_CASE("I5: an action's exception out of a left-recursive rule leaves a reusable Context")
{
    const std::string in{"1+2+3"};
    peg::Context<char, State> ctx{in, State{}};
    ctx.user().throw_now = true;
    CHECK(v2test::throws<std::runtime_error>([&] { (void)LrThrow::parse_ast(ctx); }));
    ctx.user().throw_now = false;
    ctx.reset(0);
    auto sum = LrThrow::parse_ast(ctx);
    REQUIRE(sum.has_value());
    CHECK(*sum == 6);
}

// ---------------------------------------------------------------------------
// Left recursion with actions. While a left-recursive rule grows, the
// references to it receive the previous iteration's seed; the fold has to
// turn those into the right values (fold.h, fold_rule). These are v1's
// left-recursion tests, with values.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(LrDirect, int)
{
    RULE(n) { return tok('n'); };
    ACT(n) = [](auto&, peg::Span, char) -> int {
        return 1;
    };
    RULE(tail) { return sum >> ch('+') >> n; };
    ACT(tail) = [](auto&, peg::Span, int l, int r) -> int {
        return l + r;
    };
    RULE(sum) { return tail | n; };
    PEG_START(sum);
};

TEST_CASE("LR + actions: direct left recursion sums up")
{
    for (auto [in, want] : {std::pair{"n", 1},
                            std::pair{"n+n", 2},
                            std::pair{"n+n+n", 3},
                            std::pair{"n+n+n+n+n", 5}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto sum = LrDirect::parse_ast(ctx);
        REQUIRE(sum.has_value());
        CHECK(*sum == want);
        CHECK(ctx.ended());
    }
}

// Indirect, through an alias: A = B; B = (A 'b') | x. The value counts the b's.
struct PEG_GRAMMAR(LrAlias, int)
{
    RULE(x) { return tok('x'); };
    ACT(x) = [](auto&, peg::Span, char) -> int {
        return 0;
    };
    RULE(b) { return (a >> 'b') | x; };
    ACT(b) = [](auto&, peg::Span, int of_a) -> int {
        return of_a + 1;
    };
    RULE(a) { return b; };
    PEG_START(a);
};

TEST_CASE("LR + actions: indirect left recursion through an alias")
{
    for (auto [in, want] :
         {std::pair{"x", 1}, std::pair{"xb", 2}, std::pair{"xbb", 3}, std::pair{"xbbb", 4}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto v = LrAlias::parse_ast(ctx);
        REQUIRE(v.has_value());
        CHECK(*v == want); // x itself is one layer of b
        CHECK(ctx.ended());
    }
    for (std::string_view in : {"", "b"}) {
        const std::string input{in};
        peg::Context ctx{input};
        CHECK_FALSE(LrAlias::parse_ast(ctx).has_value());
        CHECK(ctx.mark() == 0);
    }
}

// Mutual: L = M | x; M = L 'm'. Neither rule refers to itself.
struct PEG_GRAMMAR(LrMutual, int)
{
    RULE(x) { return tok('x'); };
    ACT(x) = [](auto&, peg::Span, char) -> int {
        return 0;
    };
    RULE(m) { return l >> 'm'; };
    ACT(m) = [](auto&, peg::Span, int of_l) -> int {
        return of_l + 1;
    };
    RULE(l) { return m | x; };
    PEG_START(l);
};

TEST_CASE("LR + actions: mutual left recursion")
{
    for (auto [in, want] :
         {std::pair{"x", 0}, std::pair{"xm", 1}, std::pair{"xmm", 2}, std::pair{"xmmmm", 4}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto v = LrMutual::parse_ast(ctx);
        REQUIRE(v.has_value());
        CHECK(*v == want);
        CHECK(ctx.ended());
    }
    for (std::string_view in : {"", "m"}) {
        const std::string input{in};
        peg::Context ctx{input};
        CHECK_FALSE(LrMutual::parse_ast(ctx).has_value());
    }
}

// Through a base rule: L = L M | x; M = 'm'. A rule reference has the rule's
// result type whatever its body: M's body is void, so its value is a
// default-constructed int, and the pair folds two ints.
struct PEG_GRAMMAR(LrBase, int)
{
    RULE(x) { return tok('x'); };
    ACT(x) = [](auto&, peg::Span, char) -> int {
        return 0;
    };
    RULE(m) { return ch('m'); };
    RULE(pair) { return l >> m; };
    ACT(pair) = [](auto&, peg::Span, int of_l, int of_m) -> int {
        return of_l + 1 + of_m;
    };
    RULE(l) { return pair | x; };
    PEG_START(l);
};

TEST_CASE("LR + actions: left recursion whose tail is a rule of its own")
{
    for (auto [in, want] :
         {std::pair{"x", 0}, std::pair{"xm", 1}, std::pair{"xmm", 2}, std::pair{"xmmm", 3}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto v = LrBase::parse_ast(ctx);
        REQUIRE(v.has_value());
        CHECK(*v == want);
        CHECK(ctx.ended());
    }
}

// Arithmetic with the two classic levels, evaluated as it folds: the
// left-recursive branches are rules of their own, since the branches of an
// alternation must share one result type.
struct PEG_GRAMMAR(Arith, int)
{
    RULE(integer) { return lexeme(+tok(digit)); };
    ACT(integer) = [](auto&, peg::Span, std::vector<char> digits) -> int {
        int v = 0;
        for (char d : digits) {
            v = v * 10 + (d - '0');
        }
        return v;
    };
    RULE(paren) { return '(' >> add >> ')'; };
    RULE(num) { return integer | paren; };
    RULE(mul_tail) { return mul >> '*' >> num; };
    ACT(mul_tail) = [](auto&, peg::Span, int l, int r) -> int {
        return l * r;
    };
    RULE(div_tail) { return mul >> '/' >> num; };
    ACT(div_tail) = [](auto&, peg::Span, int l, int r) -> int {
        return l / r;
    };
    RULE(mul) { return mul_tail | div_tail | num; };
    RULE(add_tail) { return add >> '+' >> mul; };
    ACT(add_tail) = [](auto&, peg::Span, int l, int r) -> int {
        return l + r;
    };
    RULE(sub_tail) { return add >> '-' >> mul; };
    ACT(sub_tail) = [](auto&, peg::Span, int l, int r) -> int {
        return l - r;
    };
    RULE(add) { return add_tail | sub_tail | mul; };
    PEG_START(add);
};

TEST_CASE("LR + actions: arithmetic evaluates with precedence")
{
    for (auto [in, want] : {std::pair{"1", 1},
                            std::pair{"1+2", 3},
                            std::pair{"1+2*3", 7},
                            std::pair{"1*2+3", 5},
                            std::pair{"(1+2)*3", 9},
                            std::pair{"1*(2+3)", 5},
                            std::pair{"(1*(2+3))*4", 20},
                            std::pair{"100-2*3", 94},
                            std::pair{"12/4", 3}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto v = Arith::parse_ast(ctx);
        REQUIRE(v.has_value());
        CHECK(*v == want);
        CHECK(ctx.ended());
    }
}

// ---------------------------------------------------------------------------
// A skipper, and a void transparent rule: whitespace is not part of a rule's
// span, and a rule whose body is void yields the result type's default value.
// ---------------------------------------------------------------------------
struct Tok
{
    int id = -1; // -1: no token (the default)
    std::string text;
};

struct PEG_GRAMMAR(Skipped, int)
{
    RULE(number) { return lexeme(+tok(digit)); };
    ACT(number) = [](auto& c, peg::Span sp, std::vector<char>) -> int {
        c.user().spans.push_back(sp);
        return std::stoi(c.slice(sp));
    };
    RULE(sum) { return number >> +('+' >> number); };
    ACT(sum) = [](auto&, peg::Span, int first, std::vector<int> rest) -> int {
        for (int n : rest) {
            first += n;
        }
        return first;
    };
    RULE(ws) { return *blank; };
    PEG_SKIPPER(ws);
    PEG_START(sum);
};

struct PEG_GRAMMAR(VoidTok, Tok)
{
    RULE(ws) { return *blank; };
    RULE(name) { return lexeme(alpha >> *alnum); };
    ACT(name) = [](auto& c, peg::Span sp) -> Tok {
        return Tok{1, c.slice(sp)};
    };
    RULE(item) { return name | ws; }; // ws: a void body, no ACT -> Tok{}
    RULE(items, std::vector<Tok>) { return +item >> eof; };
    ACT(items) = [](auto&, peg::Span, std::vector<Tok> v) -> std::vector<Tok> {
        v.erase(std::remove_if(v.begin(), v.end(), [](const Tok& t) { return t.id == -1; }),
                v.end());
        return v;
    };
    PEG_START(items);
};

TEST_CASE("action: a skipper keeps whitespace out of the values")
{
    const std::string in{" 12 + 3  + 456 "};
    peg::Context<char, State> ctx{in, State{}};
    auto sum = Skipped::parse_ast(ctx);
    REQUIRE(sum.has_value());
    CHECK(*sum == 471);
    REQUIRE(ctx.user().spans.size() == 3);
    CHECK(text(ctx, ctx.user().spans[0]) == "12");
    CHECK(text(ctx, ctx.user().spans[1]) == "3");
    CHECK(text(ctx, ctx.user().spans[2]) == "456");
}

TEST_CASE("action: a void rule without ACT yields a default-constructed value")
{
    const std::string in{"ab  cd"};
    peg::Context ctx{in};
    auto items = VoidTok::parse_ast(ctx);
    static_assert(std::is_same_v<decltype(items), std::optional<std::vector<Tok>>>);
    REQUIRE(items.has_value());
    REQUIRE(items->size() == 2);
    CHECK((*items)[0].text == "ab");
    CHECK((*items)[1].text == "cd");
    CHECK(ctx.ended());
}

// ---------------------------------------------------------------------------
// A grammar is a type. It cannot be local to a function: RULE declares
// static members and member templates, which a local class may not have.
// It can be a class template.
// The grammar as a class template: which branch comes first is a parameter.
// The base is a dependent base here, so the leaves need their qualification.
template<int First>
struct TemplateGrammar : peg::grammar<TemplateGrammar<First>, int>
{
    RULE(low) { return peg::tok(peg::digit); };
    ACT(low) = [](auto&, peg::Span, char ch) -> int {
        return ch - '0';
    };
    RULE(high) { return peg::tok(peg::alpha); };
    ACT(high) = [](auto&, peg::Span, char ch) -> int {
        return ch;
    };
    RULE(first_low) { return low >> high; };
    ACT(first_low) = [](auto&, peg::Span, int d, int a) -> int {
        return d * 1000 + a;
    };
    RULE(first_high) { return high >> low; };
    ACT(first_high) = [](auto&, peg::Span, int a, int d) -> int {
        return a * 1000 + d;
    };
    // The bodies are member functions: this helper may come after its callers.
    template<int P = First>
    static constexpr auto in_order()
    {
        if constexpr (P == 0) {
            return first_low;
        } else {
            return first_high;
        }
    }
    RULE(item) { return in_order(); };
    PEG_START(item);
};

TEST_CASE("grammar: a grammar may be a class template")
{
    {
        const std::string in{"1a"};
        peg::Context ctx{in};
        auto v = TemplateGrammar<0>::parse_ast(ctx);
        REQUIRE(v.has_value());
        CHECK(*v == 1000 + 'a');
        CHECK(ctx.ended());
    }
    {
        const std::string in{"a1"};
        peg::Context ctx{in};
        auto v = TemplateGrammar<1>::parse_ast(ctx);
        REQUIRE(v.has_value());
        CHECK(*v == 'a' * 1000 + 1);
    }
}

// ---------------------------------------------------------------------------
// Long chains. An operator table is thirty-odd branches, and every `|` adds
// one child to its alternation; nothing in the engine rebuilds the list per
// step (detail::child_list, expr.h), and the fold finds the winning branch by
// halving, so a late branch is not a deeper walk.
// ---------------------------------------------------------------------------

// 64 one-character tokens: ASCII 33 to 96.
struct PEG_GRAMMAR(LongAlt, char)
{
    RULE(ops)
    {
        return tok('!') | tok('"') | tok('#') | tok('$') | tok('%') | tok('&') | tok('\'') |
               tok('(') | tok(')') | tok('*') | tok('+') | tok(',') | tok('-') | tok('.') |
               tok('/') | tok('0') | tok('1') | tok('2') | tok('3') | tok('4') | tok('5') |
               tok('6') | tok('7') | tok('8') | tok('9') | tok(':') | tok(';') | tok('<') |
               tok('=') | tok('>') | tok('?') | tok('@') | tok('A') | tok('B') | tok('C') |
               tok('D') | tok('E') | tok('F') | tok('G') | tok('H') | tok('I') | tok('J') |
               tok('K') | tok('L') | tok('M') | tok('N') | tok('O') | tok('P') | tok('Q') |
               tok('R') | tok('S') | tok('T') | tok('U') | tok('V') | tok('W') | tok('X') |
               tok('Y') | tok('Z') | tok('[') | tok('\\') | tok(']') | tok('^') | tok('_') |
               tok('`');
    };
    RULE(start, std::vector<char>) { return +ops >> eof; };
    // 40 children, the only value at the end of them.
    RULE(long_seq)
    {
        return ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >> ch('x') >>
               ch('x') >> ch('x') >> ch('x') >> ch('x') >> tok('y');
    };
    static constexpr std::size_t seq_len = 40;
    PEG_START(start);
};

TEST_CASE("action: an operator table of 64 branches")
{
    static_assert(decltype(LongAlt::ops_body())::arity == 64);
    std::string table;
    for (int c = 33; c <= 96; ++c) {
        table.push_back(static_cast<char>(c));
    }
    // Every branch is found, the last as cheaply as the first.
    for (const char c : table) {
        CHECK(LongAlt::parse_string(LongAlt::ops, std::string(1, c)));
    }
    const std::string in = table + table;
    peg::Context ctx{in};
    auto v = LongAlt::parse_ast(ctx);
    REQUIRE(v.has_value());
    CHECK(std::string(v->begin(), v->end()) == in);
    CHECK(ctx.ended());
    CHECK(LongAlt::to_dot().find("\"ops\"") != std::string::npos);
}

TEST_CASE("action: a sequence of 40 children")
{
    static_assert(decltype(LongAlt::long_seq_body())::arity == LongAlt::seq_len);
    const std::string in = std::string(LongAlt::seq_len - 1, 'x') + 'y';
    peg::Context ctx{in};
    auto v = LongAlt::parse_ast(LongAlt::long_seq, ctx);
    REQUIRE(v.has_value());
    CHECK(*v == 'y');
    CHECK(ctx.ended());
    CHECK_FALSE(LongAlt::parse_string(LongAlt::long_seq, in.substr(1)));
}

// ---------------------------------------------------------------------------
// PEG_GRAMMAR's node type is everything after the name: it may contain
// commas, like a RULE's declared result type. (The README's first std::map
// result type was taken for a third macro argument.) A rule whose result is
// not the node type declares its own, as anywhere else.
// ---------------------------------------------------------------------------
namespace
{

struct PEG_GRAMMAR(Pairs, std::pair<int, int>)
{
    RULE(number, int) { return +digit; };
    ACT(number) = [](auto& c, peg::Span sp) -> int {
        return std::stoi(c.slice(sp));
    };
    RULE(pair) { return number >> ',' >> number >> eof; };
    ACT(pair) = [](auto&, peg::Span, int first, int second) -> std::pair<int, int> {
        return {first, second};
    };
    PEG_START(pair);
};

} // namespace

TEST_CASE("grammar: PEG_GRAMMAR's node type may contain commas")
{
    static_assert(std::is_same_v<decltype(Pairs::parse_ast(std::declval<peg::Context<char>&>())),
                                 std::optional<std::pair<int, int>>>);
    const std::string in{"3,4"};
    peg::Context ctx{in};
    auto v = Pairs::parse_ast(ctx);
    REQUIRE(v.has_value());
    CHECK(v->first == 3);
    CHECK(v->second == 4);
    CHECK(ctx.ended());
    CHECK_FALSE(Pairs::parse_string("3,4;"));
}
