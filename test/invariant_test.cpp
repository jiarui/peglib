// Invariants of the v2 engine (docs/DESIGN.md section 2) and the regression
// tests for the fixes it lists (section 4.5).
//
//   I3  an expression produces a node iff its result type is non-void, and a
//       container's children are exactly the child expressions that produce one
//   I4  a rule match owns its node; a memoized node is never rewritten
//   I5  Context stacks unwind after user exceptions and remain reusable
//   I6  Abort propagates through repetition and predicates unless attempt
//       explicitly downgrades it; invalid cut/commit nesting is rejected
//   I9  the memo keeps an entry while something can still rewind to its
//       position, and no longer: a rule is never applied below the floor
//   I13 a memo entry holds a complete Match/Fail/Abort; a left-recursive
//       Abort replaces its seed and final recovery invalidates dependents
//   +   a cut inside a left-recursive rule's body no longer truncates growth,
//       wherever the cut's scope sits; an ordinary rule runs its body once;
//       a choice may backtrack past a committed cut
#include "doctest.h"

#include <optional>
#include <ranges>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <vector>

#include "support.hpp"

namespace
{

constexpr auto is_x = [](char c) {
    return c == 'x';
};

// A match-time predicate that always throws. The flag is volatile so that the
// optimizer cannot prove it: with a plainly unconditional throw it marks the
// rest of matcher_t::parse unreachable (MSVC C4702, an error under /WX).
constexpr auto boom = [](auto& ctx, peg::Span) -> std::optional<peg::Span> {
    static_cast<void>(ctx);
    static volatile const bool always = true;
    if (always) {
        throw std::runtime_error("boom");
    }
    return std::nullopt;
};

// A match-time predicate that consumes two elements.
constexpr auto take2 = [](auto& ctx, peg::Span sp) -> std::optional<peg::Span> {
    if (ctx.input_size() - sp.start >= 2) {
        return peg::Span{sp.start, sp.start + 2};
    }
    return std::nullopt;
};

// What a bare parse tells us: success, whether it produced a node, the node, where it stopped.
struct Bare
{
    bool ok = false;
    bool node = false; // a node was produced
    std::uint32_t tag = 0;
    std::size_t start = 0;
    std::size_t end = 0;
    std::size_t children = 0;
    std::size_t winner = static_cast<std::size_t>(-1);
    std::size_t child_start = 0;
    std::size_t child_end = 0;
    std::size_t pos = 0;
};

template<class E>
Bare run_bare(E e, std::string_view input)
{
    const std::string in{input};
    peg::Context ctx{in};
    auto r = e.parse(ctx);
    Bare out;
    out.ok = r.success;
    out.pos = ctx.mark();
    if (out.ok && r.node != nullptr) { // the node dies with ctx: copy what we test
        const peg::TreeNode& n = *r.node;
        out.node = true;
        out.tag = n.tag;
        out.start = n.start;
        out.end = n.end;
        out.children = n.children.size();
        out.winner = n.alt_winner;
        if (!n.children.empty()) {
            out.child_start = n.children[0]->start;
            out.child_end = n.children[0]->end;
        }
    }
    return out;
}
} // namespace

// ---------------------------------------------------------------------------
// I3, bare expressions (no rules): (tree != nullptr) == produces_node<E>,
// and a container has exactly one child per non-void child expression.
// ---------------------------------------------------------------------------
TEST_CASE("I3: bare expressions produce a node iff their result type is non-void")
{
    using Ctx = peg::Context<char>;

    SUBCASE("leaves")
    {
        static_assert(!decltype(peg::digit)::template produces_node<Ctx>);
        static_assert(!decltype(peg::any)::template produces_node<Ctx>);
        static_assert(!decltype(peg::eof)::template produces_node<Ctx>);
        static_assert(!decltype(peg::cut)::template produces_node<Ctx>);
        static_assert(!decltype(peg::eps)::template produces_node<Ctx>);
        static_assert(!decltype(peg::ch<char>{})::template produces_node<Ctx>);
        static_assert(!decltype(peg::rng('a', 'z'))::template produces_node<Ctx>);
        static_assert(!decltype(peg::set("abc"))::template produces_node<Ctx>);
        static_assert(!decltype(peg::pred(is_x))::template produces_node<Ctx>);
        static_assert(!decltype(peg::lit("if"))::template produces_node<Ctx>);

        {
            const Bare r = run_bare(peg::digit, "7");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 1);
        }
        {
            const Bare r = run_bare(peg::lit("if"), "ifx");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 2);
        }
        {
            // cut outside any scope is a no-op
            const Bare r = run_bare(peg::cut, "x");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }
    }

    SUBCASE("value and span leaves: one node, no children")
    {
        static_assert(decltype(peg::tok(peg::digit))::template produces_node<Ctx>);
        static_assert(decltype(peg::tok_lit("ab"))::template produces_node<Ctx>);
        static_assert(decltype(peg::matcher(take2))::template produces_node<Ctx>);
        static_assert(
            std::is_same_v<decltype(peg::tok(peg::digit))::template result_type<Ctx>, char>);
        static_assert(
            std::is_same_v<decltype(peg::tok_lit("ab"))::template result_type<Ctx>, peg::Span>);

        {
            const Bare r = run_bare(peg::tok(peg::digit), "7");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.start == 0);
            CHECK(r.end == 1);
            CHECK((r.children == 0));
            CHECK(r.tag == peg::combinator_tag);
            CHECK(r.pos == 1);
        }
        {
            const Bare r = run_bare(peg::tok_lit("ab"), "abc");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.start == 0);
            CHECK(r.end == 2);
            CHECK((r.children == 0));
            CHECK(r.pos == 2);
        }
        {
            const Bare r = run_bare(peg::matcher(take2), "abc");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.end == 2);
            CHECK(r.pos == 2);
        }
        {
            // a rejected matcher produces nothing
            const Bare r = run_bare(peg::matcher(take2), "a");
            CHECK_FALSE(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }
    }

    SUBCASE("sequence")
    {
        constexpr auto typed = peg::tok(peg::digit) >> '+' >> peg::tok(peg::digit);
        static_assert(decltype(typed)::template produces_node<Ctx>);
        static_assert(
            std::is_same_v<decltype(typed)::template result_type<Ctx>, std::tuple<char, char>>);
        {
            const Bare r = run_bare(typed, "1+2");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.start == 0);
            CHECK(r.end == 3);
            // two children: the tok nodes; '+' is void and contributes none
            CHECK(r.children == 2);
            CHECK(r.pos == 3);
        }
        {
            // a failed sequence produces no node and rewinds
            const Bare r = run_bare(typed, "1+");
            CHECK_FALSE(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }

        constexpr auto untyped = '+' >> peg::digit;
        static_assert(!decltype(untyped)::template produces_node<Ctx>);
        {
            const Bare r = run_bare(untyped, "+7");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 2);
        }
        // lexeme is transparent: same result type and the same node
        constexpr auto lex = peg::lexeme(peg::tok(peg::digit));
        static_assert(decltype(lex)::template produces_node<Ctx>);
        {
            const Bare r = run_bare(lex, "7");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.start == 0);
            CHECK(r.end == 1);
            CHECK(r.pos == 1);
        }
    }

    SUBCASE("alternation owns its node; the winner is its child")
    {
        constexpr auto typed = peg::tok(peg::digit) | peg::tok(peg::alpha);
        static_assert(decltype(typed)::template produces_node<Ctx>);
        {
            const Bare r = run_bare(typed, "x");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.winner == 1);
            REQUIRE(r.children == 1);
            CHECK(r.child_start == 0);
            CHECK(r.child_end == 1);
            CHECK(r.pos == 1);
        }
        {
            const Bare r = run_bare(typed, "7");
            CHECK(r.ok);
            REQUIRE(r.node);
            CHECK(r.winner == 0);
        }
        constexpr auto untyped = peg::digit | peg::alpha;
        static_assert(!decltype(untyped)::template produces_node<Ctx>);
        {
            const Bare r = run_bare(untyped, "x");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 1);
        }
    }

    SUBCASE("repetition family")
    {
        constexpr auto typed = *peg::tok(peg::digit);
        static_assert(
            std::is_same_v<decltype(typed)::template result_type<Ctx>, std::vector<char>>);
        {
            const Bare r = run_bare(typed, "123x");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.children == 3);
            CHECK(r.pos == 3);
        }
        {
            // zero iterations still produce the (empty) repetition node
            const Bare r = run_bare(typed, "x");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK((r.children == 0));
            CHECK(r.pos == 0);
        }
        static_assert(!decltype(*peg::digit)::template produces_node<Ctx>);
        {
            const Bare r = run_bare(*peg::digit, "123x");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 3);
        }

        constexpr auto one_or_more = +peg::tok(peg::digit);
        static_assert(decltype(one_or_more)::template produces_node<Ctx>);
        {
            const Bare r = run_bare(one_or_more, "12x");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.children == 2);
            CHECK(r.pos == 2);
        }
        {
            const Bare r = run_bare(one_or_more, "x");
            CHECK_FALSE(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }

        constexpr auto optional = -peg::tok(peg::digit);
        static_assert(
            std::is_same_v<decltype(optional)::template result_type<Ctx>, std::optional<char>>);
        {
            const Bare r = run_bare(optional, "7x");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.children == 1);
            CHECK(r.pos == 1);
        }
        {
            const Bare r = run_bare(optional, "x");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK((r.children == 0)); // nullopt: a node with no child
            CHECK(r.pos == 0);
        }

        constexpr auto twice = 2 * peg::tok(peg::digit);
        static_assert(
            std::is_same_v<decltype(twice)::template result_type<Ctx>, std::vector<char>>);
        {
            const Bare r = run_bare(twice, "123");
            CHECK(r.ok);
            CHECK(r.node);
            REQUIRE(r.node);
            CHECK(r.children == 2);
            CHECK(r.pos == 2);
        }
        {
            const Bare r = run_bare(twice, "1");
            CHECK_FALSE(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }
    }

    SUBCASE("predicates produce nothing and consume nothing")
    {
        static_assert(!decltype(!peg::tok(peg::digit))::template produces_node<Ctx>);
        static_assert(!decltype(&peg::tok(peg::digit))::template produces_node<Ctx>);
        {
            const Bare r = run_bare(!peg::digit, "x");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }
        {
            const Bare r = run_bare(&peg::tok(peg::digit), "7");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }
        // !!e and & &e are plain double predicates (the v1 collapsing overloads
        // did not compile and are gone)
        {
            const Bare r = run_bare(!!peg::digit, "7");
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }
        {
            const Bare r = run_bare(&(&peg::digit), "7"); // parentheses: clang-format joins "& &"
            CHECK(r.ok);
            CHECK_FALSE(r.node);
            CHECK(r.pos == 0);
        }
    }
}

// ---------------------------------------------------------------------------
// I3, through rules: the rule node's children are [body node] or empty; the
// body node has one child per non-void child expression.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Nodes, char)
{
    RULE(d) { return tok(digit); };
    RULE(many, std::vector<char>) { return *d; };
    RULE(two, std::tuple<char, char>) { return d >> d; };
    RULE(either) { return d | tok(alpha); };
    RULE(maybe, std::optional<char>) { return -tok(alpha); };
    RULE(exactly2, std::vector<char>) { return 2 * d; };
    RULE(guard, char) { return &tok(digit) >> tok(digit); };
    RULE(top, std::tuple<std::vector<char>, std::optional<char>, std::vector<char>>)
    {
        return many >> maybe >> exactly2;
    };
    PEG_START(top);
};

// Rules whose result type is void produce no node in their parent's children.
struct PEG_GRAMMAR(Voids, void)
{
    RULE(a) { return digit; };
    RULE(b) { return a >> a; };
    RULE(c) { return a | alpha; };
    RULE(s) { return *a; };
    PEG_START(s);
};

TEST_CASE("I3: through rules, children are exactly the non-void child expressions")
{
    using G = Nodes;
    const auto tag_d = v2test::rule_tag<G, G::d_tag>();

    SUBCASE("a rule node wraps its body node")
    {
        v2test::Parsed<G> p{G::d, "7"};
        REQUIRE(p.t != nullptr);
        CHECK(v2test::rule_tag<G, G::d_tag>() == p.t->tag);
        REQUIRE(p.t->children.size() == 1);
        CHECK(p.t->children[0]->tag == peg::combinator_tag); // the tok node
        CHECK(p.t->children[0]->start == 0);
        CHECK(p.t->children[0]->end == 1);
        CHECK(p.pos == 1);
    }
    SUBCASE("repetition body")
    {
        v2test::Parsed<G> p{G::many, "123x"};
        REQUIRE(p.t != nullptr);
        CHECK(p.t->children.size() == 1);
        REQUIRE(p.t->children[0]->children.size() == 3);
        for (const peg::TreeNode* d : p.t->children[0]->children) {
            CHECK(d->tag == tag_d);
        }
        CHECK(p.pos == 3);
    }
    SUBCASE("sequence body")
    {
        v2test::Parsed<G> p{G::two, "12"};
        REQUIRE(p.t != nullptr);
        CHECK(p.t->children.size() == 1);
        REQUIRE(p.t->children[0]->children.size() == 2);
        CHECK(p.pos == 2);
    }
    SUBCASE("alternation body: one child, the winning branch's node")
    {
        {
            v2test::Parsed<G> p{G::either, "7x"};
            REQUIRE(p.t != nullptr);
            REQUIRE(p.t->children.size() == 1);
            const peg::TreeNode* alt = p.t->children[0];
            CHECK(alt->alt_winner == 0);
            REQUIRE(alt->children.size() == 1);
            CHECK(alt->children[0]->tag == tag_d);
            CHECK(p.pos == 1);
        }
        {
            v2test::Parsed<G> p{G::either, "x"};
            REQUIRE(p.t != nullptr);
            REQUIRE(p.t->children.size() == 1);
            const peg::TreeNode* alt = p.t->children[0];
            CHECK(alt->alt_winner == 1);
            REQUIRE(alt->children.size() == 1);
            CHECK(alt->children[0]->tag == peg::combinator_tag); // tok(alpha)
            CHECK(p.pos == 1);
        }
    }
    SUBCASE("optional body: present and absent")
    {
        {
            v2test::Parsed<G> p{G::maybe, "a"};
            REQUIRE(p.t != nullptr);
            CHECK(p.t->children.size() == 1);
            REQUIRE(p.t->children[0]->children.size() == 1);
            CHECK(p.pos == 1);
        }
        {
            v2test::Parsed<G> p{G::maybe, "7"};
            REQUIRE(p.t != nullptr);
            CHECK(p.t->children.size() == 1);
            CHECK(p.t->children[0]->children.empty());
            CHECK(p.pos == 0);
        }
    }
    SUBCASE("counted body and a predicate that contributes nothing")
    {
        {
            v2test::Parsed<G> p{G::exactly2, "12"};
            REQUIRE(p.t != nullptr);
            CHECK(p.t->children.size() == 1);
            CHECK(p.t->children[0]->children.size() == 2);
            CHECK(p.pos == 2);
        }
        {
            v2test::Parsed<G> p{G::guard, "7"};
            REQUIRE(p.t != nullptr);
            CHECK(p.t->children.size() == 1);
            CHECK(p.t->children[0]->children.size() == 1); // &tok(digit) is void: no child
            CHECK(p.pos == 1);
        }
    }
    SUBCASE("nested")
    {
        v2test::Parsed<G> p{G::top, "123a45"};
        REQUIRE(p.t != nullptr);
        CHECK(p.pos == 6);
        REQUIRE(p.t->children.size() == 1);
        const peg::TreeNode* body = p.t->children[0];
        REQUIRE(body->children.size() == 3);
        // Each is a rule node: its single child is the rule's body node.
        for (const peg::TreeNode* rule : body->children) {
            REQUIRE(rule->children.size() == 1);
            CHECK(rule->tag != peg::combinator_tag);
        }
        CHECK(body->children[0]->tag == v2test::rule_tag<G, G::many_tag>());
        CHECK(body->children[0]->children[0]->children.size() == 3); // *d: d d d
        CHECK(body->children[1]->children[0]->children.size() == 1); // -tok(alpha): present
        CHECK(body->children[2]->children[0]->children.size() == 2); // 2*d: d d
    }
    SUBCASE("void rules: the rule node exists but is nobody's child")
    {
        {
            const std::string in{"123"};
            peg::Context ctx{in};
            peg::TreeNode* t = Voids::parse_tree(Voids::b, ctx);
            REQUIRE(t != nullptr);
            CHECK(t->tag == v2test::rule_tag<Voids, Voids::b_tag>());
            CHECK(t->children.empty()); // a is void
            CHECK(ctx.mark() == 2);
        }
        {
            const std::string in{"123"};
            peg::Context ctx{in};
            peg::TreeNode* t = Voids::parse_tree(Voids::s, ctx);
            REQUIRE(t != nullptr);
            CHECK(t->children.empty());
            CHECK(ctx.mark() == 3);
        }
    }
}

// ---------------------------------------------------------------------------
// I4: every rule match owns its node. (v1's transparent rule renamed the
// aliased rule's memoized node - review case F.)
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Alias, char)
{
    RULE(B) { return ch('b'); };
    RULE(A) { return B; };
    RULE(S) { return (A >> '!') | (B >> 'b'); }; // char: the leaves are void
    PEG_START(S);
};

TEST_CASE("I4: a rule match owns its node; a memoized node is never rewritten")
{
    const auto tag_a = v2test::rule_tag<Alias, Alias::A_tag>();
    const auto tag_b = v2test::rule_tag<Alias, Alias::B_tag>();

    const std::string in{"bb"};
    peg::Context ctx{in};

    // B at 0 is memoized first.
    peg::TreeNode* memo_b = Alias::parse_tree(Alias::B, ctx);
    REQUIRE(memo_b != nullptr);
    CHECK(memo_b->tag == tag_b);
    ctx.reset(0);

    // S: branch 0 runs A (= alias of B) at 0 and fails afterwards; branch 1
    // references B at 0 and wins.
    peg::TreeNode* t = Alias::parse_tree(Alias::S, ctx);
    REQUIRE(t != nullptr);
    REQUIRE(t->children.size() == 1);
    const peg::TreeNode* alt = t->children[0];
    REQUIRE(alt->alt_winner == 1);
    REQUIRE(alt->children.size() == 1);
    const peg::TreeNode* won = alt->children[0];
    REQUIRE(won->children.size() == 1); // B's node; the character leaf is void

    // The first element of the winning sequence is B's memoized node itself,
    // untouched by A's match: same node, same name.
    peg::TreeNode* child = won->children[0];
    CHECK(child == memo_b);
    CHECK(child->tag == tag_b);
    CHECK(peg::rule_name(child->tag) == "B");
    CHECK(child->start == 0);
    CHECK(child->end == 1);
    CHECK(peg::rule_name(tag_a) == "A");

    // A's own match made a node of its own, wrapping the same B node.
    ctx.reset(0);
    peg::TreeNode* a = Alias::parse_tree(Alias::A, ctx);
    REQUIRE(a != nullptr);
    CHECK(a->tag == tag_a);
    REQUIRE(a->children.size() == 1);
    CHECK(a->children[0] == memo_b);
}

// ---------------------------------------------------------------------------
// I5: after an exception leaves a parse, the Context is consistent and reusable.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Cut, void)
{
    RULE(committed) { return commit(cut >> 'x') | 'y'; };
    RULE(y) { return ch('y'); };
    PEG_START(committed);
};

struct PEG_GRAMMAR(Thrower, void)
{
    RULE(bomb, peg::Span) { return matcher(boom); };
    // Left-recursive with a throwing branch: the throw happens inside a
    // growth loop, an alternation scope and a repetition scope at once.
    RULE(bad, peg::Span) { return (bad >> eps) | bomb; };
    RULE(outer, std::optional<peg::Span>) { return -bad; };
    RULE(ok) { return eps; };
    PEG_START(outer);
};

struct PEG_GRAMMAR(SkipBoom, void)
{
    RULE(ws, peg::Span) { return matcher(boom); };
    RULE(two) { return eps >> eps; };
    PEG_SKIPPER(ws);
    PEG_START(two);
};

// A skipper that works, on a grammar of its own: what the Context is used
// with afterwards.
struct PEG_GRAMMAR(SkipAfter, void)
{
    RULE(ws) { return *blank; };
    RULE(abc) { return ch('a') >> 'b' >> 'c'; };
    PEG_SKIPPER(ws);
    PEG_START(abc);
};

TEST_CASE("I5: an aborted failure leaves a reusable Context")
{
    const std::string in{"y"};
    peg::Context ctx{in};
    CHECK_FALSE(Cut::parse(Cut::committed, ctx));
    auto err = ctx.take_error();
    REQUIRE(err.has_value());
    CHECK(err->position() == 0); // where 'x' was expected
    CHECK(ctx.lr_top() == nullptr);
    CHECK(ctx.cut_depth() == 0);

    // Reuse: the same Context parses correctly afterwards.
    ctx.reset(0);
    CHECK(Cut::parse(Cut::y, ctx));
    CHECK(ctx.mark() == 1);
    CHECK_FALSE(ctx.has_error());
    ctx.reset(0);
    CHECK_FALSE(Cut::parse(Cut::committed, ctx)); // and fails again, the same way
    CHECK(ctx.take_error().has_value());
    CHECK(ctx.lr_top() == nullptr);
    CHECK(ctx.cut_depth() == 0);
}

TEST_CASE("I5: an exception thrown out of a growth loop unwinds every stack")
{
    const std::string in{"abc"};
    peg::Context ctx{in};
    CHECK_THROWS_AS(Thrower::parse(Thrower::bad, ctx), std::runtime_error);
    CHECK(ctx.lr_top() == nullptr);
    CHECK(ctx.cut_depth() == 0);

    CHECK_THROWS_AS(Thrower::parse(Thrower::outer, ctx), std::runtime_error);
    CHECK(ctx.lr_top() == nullptr);
    CHECK(ctx.cut_depth() == 0);

    // The Context still parses.
    CHECK(Thrower::parse(Thrower::ok, ctx));
    CHECK_FALSE(ctx.has_error());
}

TEST_CASE("I5: a throwing skipper leaves a reusable Context")
{
    const std::string in{"a bc"};
    peg::Context ctx{in};
    CHECK_THROWS_AS(SkipBoom::parse(ctx), std::runtime_error);
    CHECK(ctx.lr_top() == nullptr);

    // Reuse: the skipper of another grammar runs on the same Context.
    ctx.reset(0);
    CHECK(SkipAfter::parse(ctx));
    CHECK(ctx.mark() == in.size());
}

// ---------------------------------------------------------------------------
// I6 and the repetition / predicate fixes (DESIGN.md 4.5).
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Rep, void)
{
    RULE(zero) { return 0 * digit; };
    RULE(plus_cut) { return +(commit(cut >> 'x')) | 'y'; };
    RULE(seq_star) { return (commit(cut >> 'x')) >> *(commit(cut >> 'x')) | 'y'; };
    RULE(plus_after) { return +(commit('x' >> cut)) | 'y'; };
    RULE(star_cut) { return *(commit(cut >> 'x')) | 'y'; };
    RULE(pred_and) { return &(attempt(commit(cut >> 'b'))) | 'c'; };
    RULE(pred_not) { return (!(attempt(commit(cut >> 'b'))) >> 'q') | 'c'; };
    RULE(pred_throw) { return &(commit((cut >> 'b') | 'q')) | 'c'; };
    PEG_START(zero);
};

struct PEG_GRAMMAR(RepTok, void)
{
    RULE(zero, std::vector<char>) { return 0 * tok(digit); };
    PEG_START(zero);
};

TEST_CASE("I6: 0*e matches the empty input")
{
    const std::string in{"123"};
    peg::Context ctx{in};
    CHECK(Rep::parse(Rep::zero, ctx));
    CHECK(ctx.mark() == 0); // v1 consumed all three digits

    const std::string in2{"123"};
    peg::Context ctx2{in2};
    peg::TreeNode* t = RepTok::parse_tree(RepTok::zero, ctx2);
    REQUIRE(t != nullptr);
    REQUIRE(t->children.size() == 1);
    CHECK(t->children[0]->children.empty());
    CHECK(ctx2.mark() == 0);
}

TEST_CASE("I6: +e and e e* escalate a cut-committed first iteration alike")
{
    // The same answer for the two spellings of "one or more", on every input.
    for (const std::string in : {"y", "x", "xx", "xxy"}) {
        peg::Context plus_ctx{in};
        peg::Context seq_ctx{in};
        const bool plus_ok = Rep::parse(Rep::plus_cut, plus_ctx);
        const bool seq_ok = Rep::parse(Rep::seq_star, seq_ctx);
        CHECK(plus_ok == seq_ok);
        CHECK(plus_ctx.mark() == seq_ctx.mark());
    }
    {
        // The first iteration fails after its cut: that failure is final.
        // v1 matched 'y' here, having returned the plain "too few iterations"
        // failure before it looked at the cut.
        const std::string in{"y"};
        peg::Context ctx{in};
        CHECK_FALSE(Rep::parse(Rep::plus_cut, ctx));
        auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 0);
    }
    {
        // Only a cut that was reached commits: 'x' failing before it is an
        // ordinary first-iteration failure, and 'y' is tried as usual.
        const std::string in{"y"};
        peg::Context ctx{in};
        CHECK(Rep::parse(Rep::plus_after, ctx));
        CHECK(ctx.mark() == 1);
    }
    {
        // ... and where the first iteration matches, + is +.
        const std::string in{"xxy"};
        peg::Context ctx{in};
        CHECK(Rep::parse(Rep::plus_after, ctx));
        CHECK(ctx.mark() == 2);
    }
    {
        // The star admits zero iterations, but a cut that was reached is a
        // commitment all the same: its first iteration's failure is final.
        const std::string in{"y"};
        peg::Context ctx{in};
        CHECK_FALSE(Rep::parse(Rep::star_cut, ctx));
        CHECK(ctx.take_error().has_value());
    }
}

TEST_CASE("I6: a cut inside a predicate stays inside it")
{
    const std::string in{"c"};
    {
        // &(...) fails; the cut it contains must not commit the outer branch
        peg::Context ctx{in};
        CHECK(Rep::parse(Rep::pred_and, ctx)); // v1 threw here
        CHECK(ctx.mark() == 1);
    }
    {
        // !(...) succeeds, leaving its cut behind in v1: the ordinary failure
        // that follows then looked cut-committed, and 'c' was never tried.
        peg::Context ctx{in};
        CHECK(Rep::parse(Rep::pred_not, ctx));
        CHECK(ctx.mark() == 1);
    }
    {
        // A cut-committed failure of an alternation INSIDE the predicate is
        // still a cut-committed failure: it throws out of the predicate.
        peg::Context ctx{in};
        CHECK_FALSE(Rep::parse(Rep::pred_throw, ctx));
        CHECK(ctx.cut_depth() == 0);
    }
}

// ---------------------------------------------------------------------------
// A cut inside a left-recursive rule's body. v1 evicted the head's own memo
// entry when the cut's scope closed, and the growth loop then stopped early:
// "1+2+3+4" parsed as "1+2". (Found while porting; not in the review list.)
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(LrCut, void)
{
    RULE(n) { return +digit; };
    RULE(e) { return (e >> '+' >> commit(cut >> n)) | n; };
    RULE(tail) { return commit('+' >> cut >> n); };
    RULE(e3) { return (e3 >> tail) | n; };   // the same, the cut inside a sub-rule
    RULE(p) { return (p >> '+' >> n) | n; }; // baseline without cut
    PEG_START(e);
};

TEST_CASE("LR + cut: a cut in a left-recursive body does not truncate growth")
{
    auto consumed = [](auto rule, std::string_view in) {
        const std::string input{in};
        peg::Context ctx{input};
        const bool ok = LrCut::parse(rule, ctx);
        return std::tuple{ok, ctx.mark()};
    };
    {
        auto [ok, pos] = consumed(LrCut::e, "1+2+3+4");
        CHECK(ok);
        CHECK(pos == 7); // v1: 3
    }
    {
        auto [ok, pos] = consumed(LrCut::e3, "1+2+3+4");
        CHECK(ok);
        CHECK(pos == 7);
    }
    {
        // baseline without cut, for reference
        auto [ok, pos] = consumed(LrCut::p, "1+2+3+4");
        CHECK(ok);
        CHECK(pos == 7);
    }
    {
        // the cut still means what it says: an operand missing after '+' is final
        const std::string in{"1+2+"};
        peg::Context ctx{in};
        CHECK_FALSE(LrCut::parse(LrCut::e, ctx));
        auto err = ctx.take_error();
        REQUIRE(err.has_value());
        CHECK(err->position() == 4);
        CHECK(ctx.lr_top() == nullptr);
        CHECK(ctx.cut_depth() == 0);

        peg::Context ctx3{in};
        CHECK_FALSE(LrCut::parse(LrCut::e3, ctx3));
        CHECK(ctx3.cut_depth() == 0);
        CHECK(ctx3.lr_top() == nullptr);
    }
}

// ---------------------------------------------------------------------------
// The same bug one rule deeper. When the cut's choice is the body of a
// sub-rule of the left-recursive body (c below), the choice closes while the
// frame below the last one popped is not the head's. The phase-3 engine
// derived from the LR stack which positions could still hold rules under
// evaluation, and got that case wrong: it evicted the head's own entry, and
// the growth loop stopped after its first step ("1+2+3+4" parsed as "1+2").
// Found in phase 5, measuring the json deep nest benchmark. Now the entry
// itself says whether its rule is being evaluated (RuleState::in_progress).
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(LrCutDeep, void)
{
    RULE(n) { return +digit; };
    RULE(b) { return n; };
    RULE(c) { return commit((b >> cut) | ch('?')); };
    RULE(e) { return (e >> '+' >> c) | n; };
    RULE(q) { return p; };
    RULE(p) { return (q >> '+' >> c) | n; }; // the same through a mutual cycle
    RULE(deep) { return (ch('[') >> deep >> ch(']')) | n; };
    RULE(ed) { return (ed >> '+' >> commit(cut >> deep)) | deep; };
    PEG_START(e);
};

TEST_CASE("LR + cut: the cut's choice inside a sub-rule of the body does not truncate growth")
{
    auto consumed = [](auto rule, const std::string& in) {
        peg::Context ctx{in};
        return std::tuple{LrCutDeep::parse(rule, ctx), ctx.mark()};
    };
    {
        auto [ok, pos] = consumed(LrCutDeep::e, "1+2+3+4");
        CHECK(ok);
        CHECK(pos == 7); // the phase-3 engine: 3
    }
    {
        auto [ok, pos] = consumed(LrCutDeep::p, "1+2+3+4");
        CHECK(ok);
        CHECK(pos == 7);
    }
    {
        // deep nesting between two growth steps
        auto [ok, pos] = consumed(LrCutDeep::ed, "1+[2]+[[3]]+[4]");
        CHECK(ok);
        CHECK(pos == 15);
    }
    {
        // Long enough for the eviction to really sweep the memo. The head's
        // own entry lies below every cut of its growth, and is still the
        // seed each step grows from.
        std::string in{"1"};
        for (int i = 1; i < 300; ++i) {
            in += "+1";
        }
        auto [ok, pos] = consumed(LrCutDeep::e, in);
        CHECK(ok);
        CHECK(pos == in.size());
    }
}

// ---------------------------------------------------------------------------
// An ordinary rule runs its body once. v1 (and the phase-3 engine) ran every
// rule's body twice and kept the second run, which could only confirm the
// first. A left-recursive head still runs once per growth step. Counted by a
// match-time predicate at the start of the body (in the body itself: a
// sub-rule would be answered from the memo in the second run).
// ---------------------------------------------------------------------------
struct Ticks
{
    std::size_t plain = 0;
    std::size_t lr = 0;
};

constexpr auto tick_plain_fn = [](auto& c, peg::Span sp) -> std::optional<peg::Span> {
    ++c.user().plain;
    return peg::Span{sp.start, sp.start};
};
constexpr auto tick_lr_fn = [](auto& c, peg::Span sp) -> std::optional<peg::Span> {
    ++c.user().lr;
    return peg::Span{sp.start, sp.start};
};

struct PEG_GRAMMAR(RunOnce, void)
{
    RULE(plain) { return matcher(tick_plain_fn) >> +digit; };
    ACT(plain) = [](auto& /*ctx*/, peg::Span /*rule*/, peg::Span /*tick*/) {
    };
    RULE(twice) { return plain >> '+' >> plain; };
    RULE(lr_alt) { return (lr >> '+' >> +digit) | +digit; };
    RULE(lr) { return matcher(tick_lr_fn) >> lr_alt; };
    ACT(lr) = [](auto& /*ctx*/, peg::Span /*rule*/, peg::Span /*tick*/) {
    };
    PEG_START(twice);
};

TEST_CASE("an ordinary rule runs its body once; a head once per growth step")
{
    {
        const std::string in{"12+34"};
        peg::Context<char, Ticks> ctx{in, Ticks{}};
        REQUIRE(RunOnce::parse(RunOnce::twice, ctx));
        CHECK(ctx.ended());
        CHECK(ctx.user().plain == 2); // v1: 4
    }
    {
        const std::string in{"1+2+3"};
        peg::Context<char, Ticks> ctx{in, Ticks{}};
        REQUIRE(RunOnce::parse(RunOnce::lr, ctx));
        CHECK(ctx.ended());
        // once per run: the seed, two growth steps, the run that cannot grow
        CHECK(ctx.user().lr == 4);
    }
}

// ---------------------------------------------------------------------------
// An enclosing choice may backtrack past a committed cut: its branch failed
// after the cut's scope closed. The choice can still rewind to where the cut
// was, so those entries are not dead (I9): `aa` is found in the memo the
// second time, not parsed again. (v1 released them at once.)
// ---------------------------------------------------------------------------
namespace
{
int aa_runs = 0;
}

// Fails, after counting the run of the body it stands in: behind `!` it ticks
// and matches nothing.
constexpr auto tick_fail_fn = [](char) {
    ++aa_runs;
    return false;
};

struct PEG_GRAMMAR(PastCut, void)
{
    RULE(aa) { return !pred(tick_fail_fn) >> commit((ch('a') >> cut >> ch('a')) | ch('b')); };
    RULE(x) { return (aa >> ch('!')) | (aa >> ch('?')); };
    PEG_START(x);
};

TEST_CASE("a choice may backtrack past a committed cut")
{
    for (const char* in : {"aa?", "aa!", "b?", "b!"}) {
        const std::string input{in};
        peg::Context ctx{input};
        aa_runs = 0;
        if (!PastCut::parse(ctx)) {
            FAIL("failed to parse ", in);
        }
        CHECK(ctx.ended());
        // `aa` runs once: where the choice can still rewind to, the entry stays
        CHECK(aa_runs == 1);
    }
    {
        // the cut still commits its own choice: no second 'a', nothing to
        // fall back to
        const std::string in{"ab?"};
        peg::Context ctx{in};
        CHECK_FALSE(PastCut::parse(ctx));
        CHECK(ctx.cut_depth() == 0);
    }
}

// ---------------------------------------------------------------------------
// I9: the memo keeps an entry while something can still rewind to its
// position, and no longer. The floor is the lowest position an open scope or
// a growing left-recursive rule can rewind to (DESIGN.md 4.5); a rule is
// never applied below it. v2 took the floor from committed cuts alone, and a
// repetition's cut scope is the whole repetition: inside `*stat` it never
// moved, and the memo grew with the input, cut or no cut.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(Window, void)
{
    RULE(stat) { return +alpha >> '=' >> +digit >> ';'; };
    RULE(file) { return *stat; };
    PEG_START(file);
};

TEST_CASE("I9: a repetition drops the memo behind it, cut or no cut")
{
    // One entry per statement, 20,001 for the whole file. What is left is the
    // last statements' (the sweep is amortized: the memo within twice its live
    // size). The nodes stay: the tree is the parse's.
    std::string in;
    for (int i = 0; i < 20000; ++i) {
        in += "ab=12;";
    }
    peg::Context ctx{in};
    REQUIRE(Window::parse(ctx));
    CHECK(ctx.ended());
    CHECK(ctx.memo_count() < 200);
    CHECK(ctx.node_count() == 20001);
}

// What a predicate parsed is asked for again right behind it: the second look
// is a memo hit. The predicate's scope keeps the floor at its start until it
// closes, the repetition's at the end of its last iteration.
struct PEG_GRAMMAR(Look, void)
{
    RULE(item) { return matcher(tick_plain_fn) >> +digit; };
    ACT(item) = [](auto& /*ctx*/, peg::Span /*rule*/, peg::Span /*tick*/) {
    };
    RULE(stat) { return &item >> item >> ';'; };
    RULE(file) { return *stat; };
    PEG_START(file);
};

TEST_CASE("I9: what a predicate parsed is found in the memo right after it")
{
    std::string in;
    for (int i = 0; i < 2000; ++i) {
        in += "7;";
    }
    peg::Context<char, Ticks> ctx{in, Ticks{}};
    REQUIRE(Look::parse(ctx));
    CHECK(ctx.ended());
    // once per statement, and once more for the statement that is not there
    // at the end of the input
    CHECK(ctx.user().plain == 2001);
    CHECK(ctx.memo_count() < 200);
}

// A left-recursive rule in every iteration. Its growth loop rewinds to the
// rule's start and reads the memo back up to where the seed grew, so nothing
// from the lowest head's position on is dropped.
struct PEG_GRAMMAR(LrFile, void)
{
    RULE(num) { return +digit; };
    RULE(expr) { return matcher(tick_lr_fn) >> ((expr >> '+' >> num) | num); };
    ACT(expr) = [](auto& /*ctx*/, peg::Span /*rule*/, peg::Span /*tick*/) {
    };
    RULE(file) { return *(expr >> ';'); };
    PEG_START(file);
};

TEST_CASE("I9: a left-recursive rule grows whole in every iteration of a repetition")
{
    const std::string in{"1+2+3;1+2+3;1+2+3;"};
    peg::Context<char, Ticks> ctx{in, Ticks{}};
    REQUIRE(LrFile::parse(ctx));
    CHECK(ctx.ended());
    // four runs per statement, as for one expression alone (above): the
    // seed, two growth steps, the run that cannot grow; and one for the
    // expression that is not there at the end of the input
    CHECK(ctx.user().lr == 13);
    CHECK(ctx.memo_count() < 200);
}

// ---------------------------------------------------------------------------
// The memo limit. A grammar of nested containers keeps an outer choice or an
// optional open across everything inside it, so the floor never rises in it:
// every entry stays reachable and the memo grows with the input until the
// parse is over. memo_limit caps it all the same. What it drops is parsed
// again if a choice does rewind there, with the same result; what a growth
// loop reads back is never dropped.
// ---------------------------------------------------------------------------
struct Peak
{
    std::size_t most = 0;
};

// Notes the largest memo it sees.
constexpr auto peek_fn = [](auto& c, peg::Span sp) -> std::optional<peg::Span> {
    if (c.user().most < c.memo_count()) {
        c.user().most = c.memo_count();
    }
    return peg::Span{sp.start, sp.start};
};

struct PEG_GRAMMAR(Nest, void)
{
    RULE(value) { return matcher(peek_fn) >> (arr | +digit); };
    ACT(value) = [](auto& /*ctx*/, peg::Span /*rule*/, peg::Span /*peek*/) {
    };
    RULE(arr) { return ch('[') >> -items >> ch(']'); };
    RULE(items) { return value >> *(ch(',') >> value); };
    PEG_START(value);
};

TEST_CASE("the memo limit caps a grammar the floor cannot help")
{
    std::string in{"["};
    for (int i = 0; i < 200; ++i) {
        in += "[1,2,3,4,5,6],";
    }
    in += "7]";

    peg::Context<char, Peak> whole{in, Peak{}};
    peg::TreeNode* reference = Nest::parse_tree(whole);
    REQUIRE(reference != nullptr);
    CHECK(whole.ended());
    CHECK(whole.user().most > 1000); // it grew with the input
    CHECK(whole.memo_limit() == peg::Context<char>::no_memo_limit);

    peg::Context<char, Peak> ctx{in, Peak{}};
    ctx.memo_limit(64);
    CHECK(ctx.memo_limit() == 64);
    peg::TreeNode* capped = Nest::parse_tree(ctx);
    REQUIRE(capped != nullptr);
    CHECK(ctx.ended());
    CHECK(ctx.user().most <= 64);
    CHECK(ctx.memo_count() <= 64);
    CHECK(v2test::trees_equal(reference, capped));

    // A growing head keeps what it reads back, under the smallest limit there
    // is: the same runs as without one.
    const std::string sums{"1+2+3;4+5;"};
    peg::Context<char, Ticks> one_by_one{sums, Ticks{}};
    REQUIRE(LrFile::parse(one_by_one));
    const std::size_t runs = one_by_one.user().lr;
    peg::Context<char, Ticks> capped_sums{sums, Ticks{}};
    capped_sums.memo_limit(1);
    REQUIRE(LrFile::parse(capped_sums));
    CHECK(capped_sums.ended());
    CHECK(capped_sums.user().lr == runs);
}

// ---------------------------------------------------------------------------
// I13: a memo entry contains the rule's complete Match/Fail/Abort. attempt
// transforms the result only at its caller; it does not change that answer.
// Evicting and evaluating again is therefore indistinguishable from a hit.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(PassedCut, void)
{
    RULE(a) { return commit(ch('x') >> cut >> ch('y')); };
    RULE(r) { return (-attempt(a) >> ch('q')) | (a >> ch('z')); };
    RULE(s) { return r | (ch('x') >> ch('!')); };
    RULE(t) { return (&attempt(a)) | (a >> ch('z')) | (ch('x') >> ch('!')); };
    RULE(u) { return (a >> ch('z')) | (ch('x') >> ch('!')); };
    PEG_START(s);
};

// The optional and the predicate each use attempt(a), then plain a. Both the
// memoized Abort and a fresh evaluation stop the later choice.
TEST_CASE("I13: a memoized Abort is independent of attempt and the memo limit")
{
    constexpr std::size_t limits[]{peg::Context<char>::no_memo_limit, 0, 1, 2, 3, 8};
    for (const std::size_t limit : limits) {
        for (const bool by_predicate : {false, true}) {
            const std::string in{"x!"};
            peg::Context ctx{in};
            ctx.memo_limit(limit);
            const bool ok =
                by_predicate ? PassedCut::parse(PassedCut::t, ctx) : PassedCut::parse(ctx);
            CHECK_FALSE_MESSAGE(ok, "limit ", limit, ", by predicate: ", by_predicate);
            const auto err = ctx.take_error();
            REQUIRE(err.has_value());
            CHECK(err->position() == 1); // where 'y' was expected: the failure is final
            CHECK(err->expected().begin()->text == "'y'");
            CHECK(ctx.cut_depth() == 0);
        }
    }

    // Parse a directly (its own Abort), then u through a choice on the same
    // Context: the cached answer is the same Abort.
    const std::string in{"x!"};
    peg::Context ctx{in};
    CHECK_FALSE(PassedCut::parse(PassedCut::a, ctx));
    CHECK_FALSE(PassedCut::parse(PassedCut::u, ctx));
    const auto err = ctx.take_error();
    REQUIRE(err.has_value());
    CHECK(err->position() == 1);
}

// The optional uses attempt around a commit: its Abort is downgraded locally,
// so b can fail ordinarily and t can take a fallback.
struct PEG_GRAMMAR(OwnCut, void)
{
    RULE(b) { return -(attempt(commit(ch('x') >> cut >> ch('y')))) >> ch('k'); };
    RULE(t) { return (&b) | (b >> ch('z')) | (ch('x') >> ch('!')); };
    PEG_START(t);
};

TEST_CASE("I13: attempt isolates speculation without changing the cached Abort")
{
    constexpr std::size_t limits[]{peg::Context<char>::no_memo_limit, 0, 1, 4};
    for (const std::size_t limit : limits) {
        const std::string in{"x!"};
        peg::Context ctx{in};
        ctx.memo_limit(limit);
        REQUIRE_MESSAGE(OwnCut::parse(ctx), "limit ", limit);
        CHECK(ctx.ended());
    }
}

// The shape, among 2,500 random grammars, whose parse moved under a limit:
// left recursion, a cut inside an iteration, an optional around the recursion.
struct PEG_GRAMMAR(LimitAlike, void)
{
    RULE(list) { return +item; };
    RULE(item)
    {
        return (rng('a', 'b') | ch('a')) >> -item >> commit(cut >> list >> ch('a') >> item >> cut);
    };
    PEG_START(list);
};

// Where a failed parse stops is part of the result: after a committed failure
// it is where the failure was. Under a limit a rule may run again where it was
// a hit before; that changes nothing.
TEST_CASE("I13: a limit on the memo changes neither a result nor where a parse ends")
{
    constexpr std::size_t limits[]{0, 1, 2, 3, 4, 5, 6, 7, 8, 16, 64};
    for (int len = 0; len <= 5; ++len) {
        for (int code = 0; code < (1 << len); ++code) {
            std::string in(static_cast<std::size_t>(len), 'a');
            for (int i = 0; i < len; ++i) {
                if ((code >> i) & 1) {
                    in[static_cast<std::size_t>(i)] = 'b';
                }
            }
            peg::Context<char> whole{in};
            const bool ok = LimitAlike::parse(whole);
            for (const std::size_t limit : limits) {
                peg::Context<char> ctx{in};
                ctx.memo_limit(limit);
                CHECK_MESSAGE(LimitAlike::parse(ctx) == ok, in, ", limit ", limit);
                CHECK_MESSAGE(ctx.mark() == whole.mark(), in, ", limit ", limit);
            }
        }
    }
}

// A mutual-LR entry order whose cached answer used to depend on whether the
// same Context had previously parsed from the beginning of the input.
struct PEG_GRAMMAR(ReusedLeftRecursion, void)
{
    RULE(r0) { return +(commit(*(r1) >> (r2 | rng('a', 'b')) >> cut >> !r1)); };
    RULE(r1) { return (r0 >> ch('b') >> rng('a', 'b')) | r0; };
    RULE(r2) { return ch('a'); };
    PEG_START(r0);
};

TEST_CASE("LR cache: a public entry never reuses the previous entry's seed history")
{
    const std::string in{"aa"};
    constexpr std::size_t limits[]{peg::Context<char>::no_memo_limit, 0, 1, 8};
    for (const std::size_t limit : limits) {
        for (int i = 0; i < 3; ++i) {
            peg::Context fresh{in};
            fresh.memo_limit(limit);
            fresh.reset(1);
            REQUIRE(ReusedLeftRecursion::parse(fresh));
        }

        peg::Context reused{in};
        reused.memo_limit(limit);
        CHECK_FALSE(ReusedLeftRecursion::parse(reused));
        REQUIRE(reused.take_error().has_value());
        for (int i = 0; i < 3; ++i) {
            reused.reset(1);
            CHECK(ReusedLeftRecursion::parse(reused));
            (void)reused.take_error();
        }
    }
}

struct PEG_GRAMMAR(CycleDiagnostics, void)
{
    RULE(r0) { return (r1 >> (ch('a') | ch('b') | r0)) | lit("a;"); };
    RULE(r1) { return (r2 >> !attempt(r2)) | (r2 >> ch('a') >> ch(';')); };
    RULE(r2) { return r1; };
    PEG_RECOVER(r2, peg::recover_eol("R2"));
    PEG_START(r0);
};

TEST_CASE("LR diagnostics: published rounds are deterministic across public entries")
{
    const std::string in{"a"};
    peg::Context fresh{in};
    CHECK_FALSE(CycleDiagnostics::parse(fresh));
    const auto reference = fresh.take_error();
    REQUIRE(reference.has_value());

    peg::Context reused{in};
    (void)CycleDiagnostics::parse(CycleDiagnostics::r2, reused);
    (void)reused.take_error();
    (void)reused.take_diagnostics();
    for (int i = 0; i < 3; ++i) {
        reused.reset(0);
        CHECK_FALSE(CycleDiagnostics::parse(reused));
        const auto actual = reused.take_error();
        REQUIRE(actual.has_value());
        CHECK(actual->position() == reference->position());
        CHECK(std::ranges::equal(actual->expected(), reference->expected()));
    }
}
