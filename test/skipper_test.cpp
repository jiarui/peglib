// The skipper (PEG_SKIPPER) and lexeme(e), ported from v1's skipper_test.cpp.
//
// The skipper fires between adjacent children of a sequence and between the
// iterations of a repetition, and nowhere else: not before the first child,
// not inside lexeme(e), and never for a rule on its own. The parse entry
// consumes leading whitespace once, so no rule has to start with `ws >>`.
// The skipper belongs to the grammar (v1: to the Grammar object, and
// clear_skipper() could remove it again).
#include "doctest.h"

#include <optional>
#include <string>
#include <vector>

#include "support.hpp"

namespace
{

constexpr auto is_space = [](char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
};

constexpr auto is_space32 = [](char32_t c) {
    return c == U' ' || c == U'\t' || c == U'\n';
};

// How many times an action ran.
struct Runs
{
    int runs = 0;
};

} // namespace

struct PEG_GRAMMAR(SkAb, void)
{
    RULE(abc) { return ch('a') >> 'b' >> 'c'; };
    RULE(ab) { return ch('a') >> 'b'; };
    PEG_START(abc);
};

struct PEG_GRAMMAR(SkAbSkip, void)
{
    RULE(ws) { return *pred(is_space); };
    RULE(abc) { return ch('a') >> 'b' >> 'c'; };
    RULE(ab) { return ch('a') >> 'b'; };
    PEG_SKIPPER(ws);
    PEG_START(abc);
};

struct PEG_GRAMMAR(SkList, void)
{
    RULE(ws) { return *pred(is_space); };
    RULE(list) { return *ch('a') >> ';'; };
    PEG_SKIPPER(ws);
    PEG_START(list);
};

struct PEG_GRAMMAR(SkTwo, void)
{
    RULE(ws) { return *pred(is_space); };
    RULE(number) { return lexeme(+rng('0', '9')); };
    RULE(two_nums) { return number >> number; };
    RULE(word) { return lexeme(lexeme(+rng('a', 'z'))); };
    RULE(two_words) { return word >> word; };
    PEG_SKIPPER(ws);
    PEG_START(two_nums);
};

struct PEG_GRAMMAR(SkBack, void)
{
    RULE(ws) { return *pred(is_space); };
    RULE(root) { return (ch('a') >> 'b') | 'x'; };
    RULE(elem) { return rng('a', 'z'); };
    RULE(list) { return elem >> -(';' >> list); };
    PEG_SKIPPER(ws);
    PEG_START(root);
};

struct PEG_GRAMMAR(Sk32, void)
{
    RULE(ws) { return *pred(is_space32); };
    RULE(ab) { return ch(U'a') >> ch(U'b'); };
    PEG_SKIPPER(ws);
    PEG_START(ab);
};

// A skipper is a recognizer: its matches are not part of the final tree, so
// an action on the skipper rule never runs.
struct PEG_GRAMMAR(SkAct, int)
{
    RULE(ws) { return *pred(is_space); };
    ACT(ws) = [](auto& c, peg::Span) -> int {
        ++c.user().runs;
        return 0;
    };
    RULE(n) { return lexeme(+tok(digit)); };
    ACT(n) = [](auto& c, peg::Span sp, std::vector<char>) -> int {
        return std::stoi(c.slice(sp));
    };
    RULE(sum) { return n >> +('+' >> n); };
    ACT(sum) = [](auto&, peg::Span, int first, std::vector<int> rest) -> int {
        for (int v : rest) {
            first += v;
        }
        return first;
    };
    PEG_SKIPPER(ws);
    PEG_START(sum);
};

TEST_CASE("skipper: sequence children may be separated by whitespace")
{
    CHECK(SkAbSkip::parse_string(SkAbSkip::abc, "abc"));
    CHECK(SkAbSkip::parse_string(SkAbSkip::abc, "a b c"));
    CHECK(SkAbSkip::parse_string(SkAbSkip::abc, "a\tb\nc"));
    CHECK(SkAbSkip::parse_string(SkAbSkip::abc, "  a   b c  ")); // partial match
}

TEST_CASE("skipper: leading whitespace is consumed at the grammar boundary")
{
    CHECK(SkAbSkip::parse_string(SkAbSkip::ab, "ab"));
    CHECK(SkAbSkip::parse_string(SkAbSkip::ab, "  ab"));
    CHECK(SkAbSkip::parse_string(SkAbSkip::ab, "\t\n  a b"));
    const std::string in{"  ab"};
    peg::Context ctx{in};
    CHECK(SkAbSkip::parse(SkAbSkip::ab, ctx));
    CHECK(ctx.mark() == in.size());
    // The whitespace was not part of the match: ab's own node starts at 2.
    ctx.reset(0);
    const peg::TreeNode* t = SkAbSkip::parse_tree(SkAbSkip::ab, ctx);
    REQUIRE(t != nullptr);
    CHECK(t->start == 2);
    CHECK(t->end == 4);
}

TEST_CASE("skipper: a grammar without PEG_SKIPPER is strict")
{
    CHECK(SkAb::parse_string("abc"));
    CHECK_FALSE(SkAb::parse_string("a b c"));
    CHECK_FALSE(SkAb::parse_string(" ab"));
    // The skipper is the grammar's, not the Context's.
    const std::string in{"  ab"};
    peg::Context ctx{in};
    CHECK_FALSE(SkAb::parse(SkAb::ab, ctx));
    CHECK_FALSE(ctx.has_skipper());
    CHECK(SkAbSkip::parse(SkAbSkip::ab, ctx));
    CHECK(ctx.has_skipper());
}

TEST_CASE("skipper: repetition iterations may be separated by whitespace")
{
    CHECK(SkList::parse_string(SkList::list, "aaa;"));
    CHECK(SkList::parse_string(SkList::list, "a a a ;"));
    CHECK(SkList::parse_string(SkList::list, "  a   a  a  ;"));
    CHECK(SkList::parse_string(SkList::list, "a;a;a")); // partial: the first "a;"
    // The skipper runs before the ';' too, and the list stops at it.
    const std::string in{"a a ;a"};
    peg::Context ctx{in};
    CHECK(SkList::parse(SkList::list, ctx));
    CHECK(ctx.mark() == 5);
    CHECK_FALSE(SkList::parse_string(SkList::list, "a a a")); // no ';'
}

TEST_CASE("skipper: lexeme keeps a token contiguous")
{
    CHECK(SkTwo::parse_string(SkTwo::two_nums, "12 34"));
    CHECK_FALSE(SkTwo::parse_string(SkTwo::two_nums, "1234")); // one number, then nothing
    CHECK(SkTwo::parse_string(SkTwo::two_nums, "1 2 3 4"));    // partial: the first two
    CHECK(SkTwo::parse_string(SkTwo::two_nums, "  12   34 "));
    // Nested lexeme is lexeme once. Outside a lexeme the skipper still
    // separates the two words, so "h e llo" is "h" and "e".
    const std::string in{"h e llo"};
    peg::Context ctx{in};
    CHECK(SkTwo::parse(SkTwo::two_words, ctx));
    CHECK(ctx.mark() == 3);
    ctx.reset(0);
    CHECK(SkTwo::parse(SkTwo::word, ctx));
    CHECK(ctx.mark() == 1); // lexeme: "h", not "h e llo"
    ctx.reset(0);
    CHECK(SkTwo::parse(SkTwo::two_words, ctx)); // and the lexeme left skipping on
    CHECK(ctx.mark() == 3);
    CHECK_FALSE(SkTwo::parse_string(SkTwo::two_words, "hello"));
}

TEST_CASE("skipper: a failed branch backtracks to the position before the skip")
{
    CHECK_FALSE(SkBack::parse_string("a x")); // 'a' matched, 'b' failed, 'x' is not at 0
    CHECK_FALSE(SkBack::parse_string("a "));
    CHECK(SkBack::parse_string("x"));
    CHECK(SkBack::parse_string("ab"));
    CHECK(SkBack::parse_string("a  b"));
    CHECK(SkBack::parse_string("x y"));
}

TEST_CASE("skipper: a recursive rule keeps its memoization consistent")
{
    CHECK(SkBack::parse_string(SkBack::list, "a;b;c"));
    CHECK(SkBack::parse_string(SkBack::list, "a ; b ; c"));
    CHECK(SkBack::parse_string(SkBack::list, "  x ;  y ;z"));
    CHECK_FALSE(SkBack::parse_string(SkBack::list, ";a")); // an element is required
    // An empty element ends the list: the match stops before the second ';'.
    const std::string in{"a;;b"};
    peg::Context ctx{in};
    CHECK(SkBack::parse(SkBack::list, ctx));
    CHECK(ctx.mark() == 1);
}

TEST_CASE("skipper: a char32_t grammar has one too")
{
    for (const char32_t* s : {U"ab", U"a b", U"  a  b  "}) {
        const std::u32string in{s};
        peg::Context ctx{in};
        CHECK(Sk32::parse(ctx));
        // Leading and inner whitespace is skipped, trailing whitespace is not.
        CHECK(ctx.mark() == in.find(U'b') + 1);
    }
    const std::u32string in{U"ab c"};
    peg::Context ctx{in};
    CHECK(Sk32::parse(ctx));
    CHECK(ctx.mark() == 2);
}

TEST_CASE("skipper: the skipper's own action never runs")
{
    const std::string in{"  1 +  2 "};
    peg::Context<char, Runs> ctx{in, Runs{}};
    auto sum = SkAct::parse_ast(ctx);
    REQUIRE(sum.has_value());
    CHECK(*sum == 3);
    CHECK(ctx.user().runs == 0);
    CHECK(ctx.has_skipper());
}

// The skipper's match is not a rule application: at a joint its body runs, and
// that is all. No node and no memo entry come of it, however much the input
// has between its tokens: the nodes and the entries are the grammar's rules'.
struct PEG_GRAMMAR(SkBare, void)
{
    RULE(ws) { return *pred(is_space); };
    RULE(word) { return lexeme(+rng('a', 'z')); };
    RULE(pair) { return word >> word; };
    PEG_SKIPPER(ws);
    PEG_START(pair);
};

TEST_CASE("skipper: the skipper's own match makes no node and no memo entry")
{
    const std::string in{"  ab  cd "};
    peg::Context ctx{in};
    REQUIRE(SkBare::parse(ctx));
    CHECK(ctx.mark() == in.size() - 1); // the trailing blank is nobody's joint
    CHECK(ctx.node_count() == 3);       // pair, word, word
    CHECK(ctx.memo_count() == 3);
}

// A rule that lexeme() wraps and the same rule in a body outside one are the
// same body under two skip modes. The memo keeps their matches apart: an
// alternation tries its next branch fresh, and a later parse on the same
// Context finds what its own mode matched.
struct PEG_GRAMMAR(SkLexMemo, void)
{
    RULE(ws) { return *pred(is_space); };
    RULE(word) { return +rng('a', 'z'); };
    RULE(two) { return (lexeme(word) >> '!') | (word >> ';'); };
    RULE(lexed) { return lexeme(word) >> ';'; };
    RULE(bare) { return word >> ';'; };
    PEG_SKIPPER(ws);
    PEG_START(two);
};

TEST_CASE("skipper: a rule inside lexeme() and outside it does not share a memo entry")
{
    // One parse. The first branch leaves word's match under lexeme() ("ab")
    // behind; the second still finds the bare one ("ab cd").
    CHECK(SkLexMemo::parse_string("ab!"));
    CHECK(SkLexMemo::parse_string("ab cd;"));

    // Two parses on one Context, in both orders.
    const std::string in{"ab cd;"};
    peg::Context ctx{in};
    CHECK_FALSE(SkLexMemo::parse(SkLexMemo::lexed, ctx)); // "ab", then ';' expected at 'c'
    ctx.reset(0);
    CHECK(SkLexMemo::parse(SkLexMemo::bare, ctx)); // "ab cd;"
    CHECK(ctx.mark() == in.size());

    peg::Context ctx2{in};
    CHECK(SkLexMemo::parse(SkLexMemo::bare, ctx2));
    ctx2.reset(0);
    CHECK_FALSE(SkLexMemo::parse(SkLexMemo::lexed, ctx2));
}

// A skipper that is a body of its own, over rules of its own. Nothing inside
// it skips: its sequence and repetition joints do not call it again, and the
// rules it reaches do not either. A skipper that skipped would not stop.
struct PEG_GRAMMAR(SkComment, void)
{
    RULE(space) { return +pred(is_space); };
    RULE(comment) { return lit("/*") >> *(!lit("*/") >> any) >> lit("*/"); };
    RULE(skip) { return *(space | comment); };
    RULE(pair) { return lexeme(+rng('a', 'z')) >> lexeme(+rng('0', '9')); };
    PEG_SKIPPER(skip);
    PEG_START(pair);
};

TEST_CASE("skipper: a skipper of several rules skips nothing inside itself")
{
    CHECK(SkComment::parse_string("ab12"));
    CHECK(SkComment::parse_string(" /**/ ab /* between */ 12"));
    CHECK(SkComment::parse_string("/* a */ /* b */ ab/**/12"));
    // At the joints of a lexeme the skipper does not run, comment or not.
    CHECK_FALSE(SkComment::parse_string("a/**/b12")); // the digits are expected at '/'
    // A comment that does not close is not whitespace: it ends the skip where
    // it starts, and the digits are expected there.
    CHECK_FALSE(SkComment::parse_string("ab /* open 12"));
}
