// Streaming parse + backtrack-floor eviction end-to-end.
// Ported from the v1 streaming_test.cpp (the structural cases; the ones that
// needed actions are covered by reading the tree instead).
//
// Contract under test: a parse over a paged FileSource produces a tree
// identical to the same parse over a contiguous span, even when release_before
// at the memo's floor evicts the pages holding earlier offsets. Every
// FileSource case is paired with a span reference parse of the same input.
// Both Contexts stay alive while the trees are compared: each owns its nodes.
//
// Scope semantics reminder:
//   - cut arms only an explicit lexical commit region.
//   - release_before follows the lowest reach of every open scope; an armed
//     commit cannot advance it past an outer scope that can still rewind.
#include "doctest.h"

#include <string>

#include "support.hpp"
#include "peglib/file.h"

// Two alternatives, each consuming a discriminator token, a run of padding,
// a cut inside its own commit region, then a tail. The enclosing choice keeps
// the pages before the cut reachable until the whole alternative succeeds.
//
// Tree of a match (I3): the rule node, the alternation, the winning sequence,
// and the tok node as the sequence's only child - the runs of rng are void,
// so they produce no node.
struct PEG_GRAMMAR(Stream, void)
{
    RULE(line, char)
    {
        return commit(tok('a') >> +rng('p', 'p') >> cut >> +rng('x', 'x')) |
               commit(tok('b') >> +rng('q', 'q') >> cut >> +rng('y', 'y'));
    };
    // Same shape with NO cut: never evicts. Negative control.
    RULE(line_nocut, char)
    {
        return (tok('a') >> +rng('p', 'p') >> +rng('x', 'x')) |
               (tok('b') >> +rng('q', 'q') >> +rng('y', 'y'));
    };
    RULE(word) { return +rng('a', 'a'); };
    RULE(g) { return commit(word >> cut >> ';') | (word >> ','); };
    // Same without the cut: the first branch may backtrack over `word`.
    RULE(g_nocut) { return (word >> ';') | (word >> ','); };
    PEG_START(line);
};

// ---------------------------------------------------------------------------
// Case 1: inner commits over FileSource match the span reference. The outer
// choice can still rewind, so its start remains the backtracking floor.
// ---------------------------------------------------------------------------
TEST_CASE("streaming: inner commits preserve the outer choice's page floor")
{
    for (const std::string& input : {std::string("appppxxxxx"), std::string("bqqqqyyyyy")}) {
        v2test::Parsed<Stream> ref{Stream::line, input};
        REQUIRE(ref.t != nullptr);
        CHECK(ref.pos == input.size());

        // FileSource with PageSize=4: cut@5 cannot release [0,4) while the
        // enclosing alternative can still rewind to offset zero.
        v2test::TmpFile tmp{"streaming_case1.tmp", input};
        auto ctx = peg::from_file<char, 4>(tmp.path);
        peg::TreeNode* tree = Stream::parse_tree(Stream::line, ctx);
        REQUIRE(tree != nullptr);
        CHECK(ctx.mark() == input.size());
        // The rule node wraps the alternation that wraps the winning branch.
        CHECK(v2test::trees_equal(ref.t, tree));
        CHECK(v2test::tree_to_string(tree) == v2test::tree_to_string(ref.t));
    }
}

// ---------------------------------------------------------------------------
// Case 2: small-page stress. PageSize=8 over an 80-element input amplifies
// the disk re-read path. Inner cuts still cannot evict across the outer choice.
// ---------------------------------------------------------------------------
TEST_CASE("streaming: small-page stress across inner commits stays equivalent")
{
    const std::string padding(39, 'p');
    const std::string tail(40, 'x');
    const std::string input = "a" + padding + tail; // 80 chars, cut@40

    v2test::Parsed<Stream> ref{Stream::line, input};
    REQUIRE(ref.t != nullptr);
    CHECK(ref.pos == input.size());

    v2test::TmpFile tmp{"streaming_case2.tmp", input};
    auto ctx = peg::from_file<char, 8>(tmp.path);
    peg::TreeNode* tree = Stream::parse_tree(Stream::line, ctx);
    REQUIRE(tree != nullptr);
    CHECK(ctx.mark() == input.size());
    CHECK(v2test::trees_equal(ref.t, tree));
}

// ---------------------------------------------------------------------------
// Case 3: a captured token remains readable after an inner commit. The token
// at offset zero survives in the final tree; reading it through ctx.at() works
// whether its page is still resident or has to be fetched again.
// ---------------------------------------------------------------------------
TEST_CASE("streaming: tok capture remains readable after an inner commit")
{
    const std::string input = "appppxxxxx"; // cut@5, with an outer backtrack floor at zero

    v2test::Parsed<Stream> ref{Stream::line, input};
    REQUIRE(ref.t != nullptr);
    CHECK(ref.pos == input.size());
    REQUIRE(ref.t->children.size() == 1);
    REQUIRE(ref.t->children[0]->children.size() == 1); // the winning sequence
    const peg::TreeNode* branch = ref.t->children[0]->children[0];
    REQUIRE(branch->children.size() == 1); // tok('a') is all the sequence contributes
    CHECK(branch->children[0]->start == 0);

    v2test::TmpFile tmp{"streaming_case3.tmp", input};
    auto ctx = peg::from_file<char, 4>(tmp.path);
    peg::TreeNode* tree = Stream::parse_tree(Stream::line, ctx);
    REQUIRE(tree != nullptr);
    REQUIRE(v2test::trees_equal(ref.t, tree));
    const peg::TreeNode* tok = tree->children[0]->children[0]->children[0];
    CHECK(tok->start == 0);
    CHECK(tok->end == 1);
    CHECK(ctx.at(tok->start) == 'a'); // the tree remains readable from the source
    CHECK(ctx.slice(0, 1) == "a");
}

// ---------------------------------------------------------------------------
// Case 4: no-cut control. Both parses must match the span reference. If the
// commit cases failed but this passed, the difference would be in commit and
// floor handling rather than in the paged reader itself.
// ---------------------------------------------------------------------------
TEST_CASE("streaming: no-cut control is equivalent to the span reference")
{
    for (const std::string& input : {std::string("appppxxxxx"), std::string("bqqqqyyyyy")}) {
        v2test::Parsed<Stream> ref{Stream::line_nocut, input};
        REQUIRE(ref.t != nullptr);
        CHECK(ref.pos == input.size());

        v2test::TmpFile tmp{"streaming_case4.tmp", input};
        auto ctx = peg::from_file<char, 4>(tmp.path);
        peg::TreeNode* tree = Stream::parse_tree(Stream::line_nocut, ctx);
        REQUIRE(tree != nullptr);
        CHECK(ctx.mark() == input.size());
        CHECK(v2test::trees_equal(ref.t, tree));
    }
}

// ---------------------------------------------------------------------------
// Case 5: an inner commit on FileSource. The first alternative consumes
// "word" greedily, commits via cut, then matches the terminator. The outer
// choice can still rewind over "word", so neither its memo entries nor its
// pages are dead at that cut. Re-parsing may hit the memo or read pages again.
// ---------------------------------------------------------------------------
TEST_CASE("streaming: inner commit and re-parse are equivalent on FileSource")
{
    const std::string input = "aaaaaaaa;"; // 8 'a's + ';', cut@8

    v2test::Parsed<Stream> ref{Stream::g, input};
    REQUIRE(ref.t != nullptr);
    CHECK(ref.pos == input.size());

    v2test::TmpFile tmp{"streaming_case5.tmp", input};
    auto ctx = peg::from_file<char, 4>(tmp.path);
    peg::TreeNode* tree = Stream::parse_tree(Stream::g, ctx);
    REQUIRE(tree != nullptr);
    CHECK(ctx.mark() == input.size());
    CHECK(v2test::trees_equal(ref.t, tree));

    // Re-parsing from before the cut still gives the same answer. With no
    // scope open the floor is the position itself, so nothing is dead:
    // `word` is found in the memo if the lazy sweep has not taken it yet and
    // parsed again if it has, either way reading the pages released before
    // the cut back from disk.
    ctx.reset(0);
    CHECK(Stream::parse(Stream::word, ctx));
    CHECK(ctx.mark() == 8);
    ctx.reset(0);
    peg::TreeNode* again = Stream::parse_tree(Stream::g, ctx);
    REQUIRE(again != nullptr);
    CHECK(v2test::trees_equal(tree, again));
}

// ---------------------------------------------------------------------------
// Case 6: backtracking across an evicted page. The first alternative consumes
// "word" and fails on ';' *without* a cut, so the second one re-reads the
// same positions - through evicted-or-not pages, with memo entries intact.
// ---------------------------------------------------------------------------
TEST_CASE("streaming: backtracking over a FileSource re-reads consistently")
{
    const std::string input = "aaaaaaa,"; // 7 'a's + ','
    v2test::Parsed<Stream> ref{Stream::g_nocut, input};
    REQUIRE(ref.t != nullptr);
    CHECK(ref.pos == input.size());

    v2test::TmpFile tmp{"streaming_case6.tmp", input};
    auto ctx = peg::from_file<char, 4>(tmp.path);
    peg::TreeNode* tree = Stream::parse_tree(Stream::g_nocut, ctx);
    REQUIRE(tree != nullptr);
    CHECK(ctx.mark() == input.size());
    CHECK(v2test::trees_equal(ref.t, tree));
}

// ---------------------------------------------------------------------------
// Case 7: values. The fold reads every captured element of the final tree
// after the parse - i.e. after the cut released the pages those elements lie
// in. tok yields the element through ctx.at(), which re-reads from the file.
// ---------------------------------------------------------------------------
struct PEG_GRAMMAR(StreamVals, std::vector<char>)
{
    RULE(line) { return commit(tok('a') >> +tok(rng('p', 'p')) >> cut >> +tok(rng('x', 'x'))); };
    ACT(line) = [](auto&, peg::Span, char first, std::vector<char> padding, std::vector<char> tail)
        -> std::vector<char> {
        std::vector<char> out{first};
        out.insert(out.end(), padding.begin(), padding.end());
        out.insert(out.end(), tail.begin(), tail.end());
        return out;
    };
    PEG_START(line);
};

TEST_CASE("streaming: values are read back from evicted pages")
{
    // 80 elements, cut@40, pages of 8: [0,40) is released before the fold.
    const std::string input = "a" + std::string(39, 'p') + std::string(40, 'x');

    const std::string owned{input};
    peg::Context span_ctx{owned};
    auto want = StreamVals::parse_ast(StreamVals::line, span_ctx);

    v2test::TmpFile tmp{"streaming_case7.tmp", input};
    auto ctx = peg::from_file<char, 8>(tmp.path);
    auto got = StreamVals::parse_ast(StreamVals::line, ctx);
    REQUIRE(got.has_value());
    REQUIRE(want.has_value());
    CHECK(*got == *want);
    CHECK(std::string(got->begin(), got->end()) == input);
    CHECK(ctx.mark() == input.size());
}
