// The deterministic plans of the capture executor:
//
//   a trie over an alternation of literals (capture_trie_rule)
//   the FIRST table of a rule over 8-bit elements (capture_first_table)
//   the scan of a repetition whose last branch is one single-element leaf
//     (capture_scalar_tail, capture_tail_scan), and the pointer loop of a
//     repetition of one leaf (capture_scalar_repeat)
//
// The tree executor runs none of them. So each plan's grammar goes through
// parse_ast_capture and through parse_ast, on the result, on what was
// consumed and on the report of both policies; and through parse_ast_capture
// again over a paged input, where the plans that read the input array are
// off and the loops step through the Context. The FIRST table is checked
// against the chain it stands for, value by value.

#include "doctest.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "support.hpp"
#include "peglib/capture.h"
#include "peglib/file.h"

namespace
{

using peg::detail::CaptureFirstTable;
using peg::detail::CaptureKeyKind;
using peg::detail::CaptureKeyProbe;

// A predicate with no class: the FIRST of a rule that starts with it is
// unknown, which keeps the chain.
struct Never
{
    constexpr bool operator()(char) const noexcept
    {
        return false;
    }
};

// FIRST classification is allowed to be a superset. The repetition's actual
// consumption must still use the predicate itself.
struct OnlyA
{
    static constexpr bool classified = true;

    static constexpr bool contains(char c) noexcept
    {
        return c == 'a' || c == 'b';
    }
    constexpr bool operator()(char c) const noexcept
    {
        return c == 'a';
    }
};

struct PEG_GRAMMAR(CapturePredicateSuperset, int)
{
    RULE(run) { return +pred(OnlyA{}) >> eof; };
    PEG_START(run);
};

struct PEG_GRAMMAR(CaptureCutFreeShapes, int)
{
    RULE(backtrack) { return (*digit >> ch('!')) | *digit; };
    RULE(predicate) { return !(*digit >> ch('!')) >> +digit; };
    RULE(right) { return digit >> -(ch(',') >> right); };
    ACT(right) = [](std::optional<int> next) -> int { return next.value_or(0); };
    RULE(committed) { return commit(*digit >> cut >> ch('!')) | *digit; };
    RULE(attempted) { return attempt(*digit >> ch('!')) | *digit; };
    PEG_START(backtrack);
};

static_assert(peg::detail::capture_cut_free_v<CaptureCutFreeShapes, CaptureCutFreeShapes::backtrack_tag>);
static_assert(peg::detail::capture_cut_free_v<CaptureCutFreeShapes, CaptureCutFreeShapes::predicate_tag>);
static_assert(peg::detail::capture_cut_free_v<CaptureCutFreeShapes, CaptureCutFreeShapes::right_tag>);
static_assert(!peg::detail::capture_cut_free_v<CaptureCutFreeShapes, CaptureCutFreeShapes::committed_tag>);
static_assert(!peg::detail::capture_cut_free_v<CaptureCutFreeShapes, CaptureCutFreeShapes::attempted_tag>);
static_assert((static_cast<unsigned>(peg::detail::capture_rule_scope_effects_v<
                   CaptureCutFreeShapes, CaptureCutFreeShapes::backtrack_tag>) &
               static_cast<unsigned>(peg::detail::CaptureScopeEffect::floor)) != 0);
static_assert(peg::detail::capture_sparse_v<CaptureCutFreeShapes, CaptureCutFreeShapes::right_tag>);

template<class G, class Tag>
using body_of = peg::detail::bind_t<G, decltype(Tag::template body<G>()), true>;

template<class G, class Tag, std::size_t I>
using child_of =
    std::remove_cvref_t<decltype(peg::detail::get<I>(std::declval<body_of<G, Tag>>().kids))>;

// The one child of *, + or -.
template<class E>
using kid_of = std::remove_cvref_t<decltype(std::declval<E>().kid)>;

// ---------------------------------------------------------------------------
// The trie
// ---------------------------------------------------------------------------

// word = "ab" | "a" | "abc" | "b": an order that is not longest-first, with
// three literals over one prefix. The winner is the first of them in the
// grammar's order that matches, whatever is longer.
//
// observe = (word >> !any) | bare, bare = "b" >> !any: the check after a
// word that matched consumes nothing, so when it fails the next branch fails
// at the word's own start, and what word recorded before its winner (the
// literals that did not match) is part of the report.
struct PEG_GRAMMAR(CaptureTrie, int)
{
    RULE(word) { return lit("ab") | lit("a") | lit("abc") | lit("b"); };
    RULE(after) { return word; };
    // A rule, like word: both branches of observe yield a value.
    RULE(bare) { return lit("b") >> !any; };
    RULE(observe) { return (word >> !any) | bare; };
    PEG_START(after);
};

static_assert(peg::detail::capture_trie_rule_v<CaptureTrie, CaptureTrie::word_tag, true>);
// Not a rule body that is an alternation of literals: the ordered path.
static_assert(!peg::detail::capture_trie_rule_v<CaptureTrie, CaptureTrie::after_tag, true>);
static_assert(!peg::detail::capture_trie_rule_v<CaptureTrie, CaptureTrie::observe_tag, true>);

// One line break as a rule's whole body: two literals over "\r", the longer
// first, so "\r\n" is one break and a lone "\r" comes to the third branch.
struct PEG_GRAMMAR(CaptureTrieBreak, int)
{
    static constexpr auto newline = lit("\r\n") | ch('\n') | ch('\r');
    RULE(linebreak) { return newline; };
    RULE(lines, std::vector<int>) { return +linebreak; };
    PEG_START(lines);
};

static_assert(
    peg::detail::capture_trie_rule_v<CaptureTrieBreak, CaptureTrieBreak::linebreak_tag, true>);

// Bytes above 127: negative as char, and the trie's table is indexed by their
// value as unsigned char. Two of the literals leave the same first byte, and
// one of them is a single byte that comes last.
struct PEG_GRAMMAR(CaptureTrieBytes, int)
{
    static constexpr char first = static_cast<char>(0xC3);
    static constexpr char high = static_cast<char>(0x80);
    RULE(word)
    {
        return lit("\xC3\xA9") | lit("\x80" "z") | lit("\xC3") | ch(high) | ch('z');
    };
    RULE(after) { return word; };
    PEG_START(after);
};

static_assert(peg::detail::capture_trie_rule_v<CaptureTrieBytes, CaptureTrieBytes::word_tag, true>);

// ---------------------------------------------------------------------------
// The scan
// ---------------------------------------------------------------------------

// The character of a string's body: not the quote, not a line break. The
// backslash is one too, so that an escape that fails leaves the backslash as
// an ordinary character.
struct BodyChar
{
    static constexpr bool classified = true;

    static constexpr bool contains(char c) noexcept
    {
        return c != '"' && c != '\n' && c != '\r';
    }
    constexpr bool operator()(char c) const noexcept
    {
        return contains(c);
    }
};

// string = '"' *(escape | body character) '"', where an escape is a
// backslash and one of three. A backslash before anything else makes the
// escape fail, and is then a body character itself.
//
// run = +("!=" | letter): a plus this time, the tail a range.
//
// observe = (string >> !any) | bare, bare = "x" >> !any: as for the trie, a
// failure that consumes nothing after a match brings the report back to the
// start.
struct PEG_GRAMMAR(CaptureScan, int)
{
    static constexpr auto body_char()
    {
        return pred(BodyChar{});
    }
    static constexpr auto escape()
    {
        return ch('\\') >> (ch('n') | ch('t') | ch('"'));
    }
    static constexpr auto letter()
    {
        return rng('a', 'z');
    }
    RULE(string) { return ch('"') >> *(escape() | body_char()) >> ch('"'); };
    RULE(run) { return +((ch('!') >> ch('=')) | letter()); };
    RULE(bare) { return lit("x") >> !any; };
    RULE(observe) { return (string >> !any) | bare; };
    PEG_START(string);
};

// string = ch >> *(escape | body character) >> ch: the repetition is the
// second of the three, and the alternation is what it repeats.
template<class G, class Tag>
using body_alternation_of = kid_of<child_of<G, Tag, 1>>;

static_assert(peg::detail::capture_scalar_tail<
                  body_alternation_of<CaptureScan, CaptureScan::string_tag>>::value);
static_assert(
    peg::detail::capture_scalar_tail<kid_of<body_of<CaptureScan, CaptureScan::run_tag>>>::value);
// The body character's class lets a string's end be decided without a call:
// the scan stops there.
static_assert(peg::detail::capture_first<
                  body_alternation_of<CaptureScan, CaptureScan::string_tag>,
                  peg::detail::typelist<>>::known);

// ---------------------------------------------------------------------------
// The FIRST table
// ---------------------------------------------------------------------------

// A predicate with a class.
struct Vowel
{
    static constexpr bool classified = true;

    static constexpr bool contains(char c) noexcept
    {
        return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
    }
    constexpr bool operator()(char c) const noexcept
    {
        return contains(c);
    }
};

// FIRST sets of the shapes a table is built from, and one it is not for.
struct PEG_GRAMMAR(CaptureFirstShapes, int)
{
    static constexpr auto vowel()
    {
        return pred(Vowel{});
    }
    RULE(any_of) { return ch('x') | rng('0', '9') | set("abc") | lit("if") | vowel(); };
    RULE(through_nullable) { return *ch('n') >> (ch('y') | eol); };
    RULE(via_rule) { return any_of | through_nullable; };
    // Twenty-one leaf tests: a chain long enough to be worth a table. The
    // three before it are shorter, and run as chains.
    RULE(wide) { return via_rule | via_rule | any_of; };
    RULE(with_unknown) { return pred(Never{}) | ch('q'); };
    PEG_START(wide);
};

template<class G, class Tag, class Key>
using first_table_of = peg::detail::capture_first_table_rule<G, Tag, true, Key>;

static_assert(first_table_of<CaptureFirstShapes, CaptureFirstShapes::wide_tag, char>::value);
// A chain shorter than the threshold keeps the chain.
static_assert(!first_table_of<CaptureFirstShapes, CaptureFirstShapes::any_of_tag, char>::value);
static_assert(
    !first_table_of<CaptureFirstShapes, CaptureFirstShapes::through_nullable_tag, char>::value);
static_assert(!first_table_of<CaptureFirstShapes, CaptureFirstShapes::via_rule_tag, char>::value);
// An unknown FIRST keeps the chain, and so does an element wider than a byte.
static_assert(
    !first_table_of<CaptureFirstShapes, CaptureFirstShapes::with_unknown_tag, char>::value);
static_assert(!first_table_of<CaptureFirstShapes, CaptureFirstShapes::wide_tag, char16_t>::value);

struct IdToken
{
    int id;
};

// A rule over tokens: its FIRST is decided by a token id, not a character.
struct PEG_GRAMMAR(CaptureFirstTokens, int)
{
    static constexpr auto one_of()
    {
        return tok_is<IdToken, int>{1} | tok_is<IdToken, int>{2} | tok_is<IdToken, int>{300};
    }
    RULE(any_of) { return one_of(); };
    PEG_START(any_of);
};

static_assert(!first_table_of<CaptureFirstTokens, CaptureFirstTokens::any_of_tag, IdToken>::value);

// ---------------------------------------------------------------------------
// Static loops
// ---------------------------------------------------------------------------

struct PEG_GRAMMAR(CaptureStaticLoops, std::vector<int>)
{
    RULE(digit, int) { return tok('0') | tok('1') | tok('2') | tok('3'); };
    ACT(digit) = [](auto&, peg::Span, char value) -> int { return value - '0'; };
    RULE(tokens) { return +digit; };
    RULE(number, int) { return lexeme(+tok(peg::digit)); };
    ACT(number) = [](auto&, peg::Span, std::vector<char> digits) -> int {
        int value = 0;
        for (char element : digits) value = value * 10 + element - '0';
        return value;
    };
    RULE(list) { return number >> *(ch(',') >> number); };
    ACT(list) = [](std::vector<int> values) -> std::vector<int> {
        REQUIRE(values.capacity() == values.size());
        return values;
    };
    RULE(required) { return number >> +(ch(',') >> number); };
    ACT(required) = [](int first, std::vector<int> rest) -> std::vector<int> {
        rest.insert(rest.begin(), first);
        return rest;
    };
    RULE(root) { return tokens >> eof; };
    PEG_START(root);
};

using CaptureTokenLoop = body_of<CaptureStaticLoops, CaptureStaticLoops::tokens_tag>;
using CaptureSeparatedList = body_of<CaptureStaticLoops, CaptureStaticLoops::list_tag>;
using CaptureRequiredList = body_of<CaptureStaticLoops, CaptureStaticLoops::required_tag>;
static_assert(peg::detail::RuleLoopPlan<CaptureTokenLoop, peg::Context<char>, true,
                                        peg::detail::CaptureCutFree>::value);
static_assert(peg::detail::SeparatedListPlan<CaptureSeparatedList, peg::Context<char>, true,
                                             peg::detail::CaptureCutFree>::value);
static_assert(peg::detail::SeparatedListPlan<CaptureRequiredList, peg::Context<char>, true,
                                             peg::detail::CaptureCutFree>::value);
static_assert(peg::detail::SeparatedListFold<CaptureSeparatedList, peg::Context<char>>::value);
static_assert(peg::detail::SeparatedListFold<CaptureRequiredList, peg::Context<char>>::value);
static_assert(peg::detail::direct_separated_list_action<
              CaptureStaticLoops, CaptureStaticLoops::list_tag, peg::Context<char>>());
static_assert(!peg::detail::direct_separated_list_action<
              CaptureStaticLoops, CaptureStaticLoops::required_tag, peg::Context<char>>());

struct PEG_GRAMMAR(CaptureRegularNumeral, std::string)
{
    static constexpr auto decimal() { return +digit; }
    static constexpr auto fractional()
    {
        return (*digit >> ch('.') >> +digit) | (+digit >> ch('.') >> *digit);
    }
    static constexpr auto signed_decimal() { return -(ch('+') | ch('-')) >> decimal(); }
    static constexpr auto hexadecimal()
    {
        return ch('0') >> (ch('x') | ch('X')) >>
               ((+xdigit >> -(ch('.') >> *xdigit)) | (ch('.') >> +xdigit)) >>
               -((ch('p') | ch('P')) >> +signed_decimal());
    }
    RULE(numeral)
    {
        return hexadecimal() |
               ((fractional() | decimal()) >> -((ch('e') | 'E') >> -signed_decimal()));
    };
    ACT(numeral) = [](auto& c, peg::Span sp) -> std::string { return std::string{c.slice(sp)}; };
    PEG_START(numeral);
};

using CaptureRegularBody = body_of<CaptureRegularNumeral, CaptureRegularNumeral::numeral_tag>;
static_assert(peg::detail::RegularScanPlan<CaptureRegularBody, peg::Context<char>>::value);

// ---------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------

// What one entry of one grammar came to: whether it matched, how far it got,
// and the report when there is one.
struct Outcome
{
    bool matched = false;
    std::size_t consumed = 0;
    std::vector<std::string> expected;
    std::size_t position = 0;
};

// From a Context that ran an entry: the rest of the outcome.
template<class Diag>
Outcome outcome_of(peg::Context<char, void, Diag>& context, bool matched)
{
    Outcome out;
    out.matched = matched;
    out.consumed = context.mark();
    if (const auto& error = context.take_error()) {
        out.position = error->position();
        for (const auto& item : error->expected()) {
            out.expected.push_back(item.text);
        }
    }
    return out;
}

// Through parse_ast_capture.
template<class G, class Tag, class Diag>
Outcome run_capture(const std::string& input)
{
    peg::Context<char, void, Diag> context{input};
    const peg::rule_ref<Tag> rule{};
    return outcome_of<Diag>(context, G::template parse_ast_capture(rule, context).has_value());
}

// Through the tree executor.
template<class G, class Tag, class Diag>
Outcome run_tree(const std::string& input)
{
    peg::Context<char, void, Diag> context{input};
    const peg::rule_ref<Tag> rule{};
    return outcome_of<Diag>(context, G::template parse_ast(rule, context).has_value());
}

// Through parse_ast_capture over a paged input, eight elements to a page.
template<class G, class Tag, class Diag>
Outcome run_paged(const std::string& path)
{
    peg::FileSource<char, 8> source{path};
    peg::Context<char, void, Diag> context{std::move(source)};
    const peg::rule_ref<Tag> rule{};
    return outcome_of<Diag>(context, G::template parse_ast_capture(rule, context).has_value());
}

void check_same(const Outcome& capture, const Outcome& tree, const Outcome& paged)
{
    CHECK(capture.matched == tree.matched);
    CHECK(capture.consumed == tree.consumed);
    CHECK(capture.expected == tree.expected);
    CHECK(capture.position == tree.position);
    CHECK(paged.matched == tree.matched);
    CHECK(paged.consumed == tree.consumed);
    CHECK(paged.expected == tree.expected);
    CHECK(paged.position == tree.position);
}

// One input of one entry: capture against the tree executor, and against
// capture over a paged input, under both policies.
template<class G, class Tag>
void check_alike(const std::string& input)
{
    static int serial = 0;
    const v2test::TmpFile file{"deterministic-" + std::to_string(serial++) + ".tmp", input};
    check_same(run_capture<G, Tag, peg::diag_full>(input), run_tree<G, Tag, peg::diag_full>(input),
               run_paged<G, Tag, peg::diag_full>(file.path));
    check_same(run_capture<G, Tag, peg::diag_single>(input),
               run_tree<G, Tag, peg::diag_single>(input),
               run_paged<G, Tag, peg::diag_single>(file.path));
}

bool lists(const Outcome& out, const char* text)
{
    return std::ranges::find(out.expected, text) != out.expected.end();
}

// The FIRST of a rule's body, for one value: the chain's answer, and what
// asks it through the rule (the table, where the rule has one).
template<class G, class Tag>
std::pair<bool, bool> first_of(char value)
{
    using Body = body_of<G, Tag>;
    using Rule = peg::detail::bound_rule<G, Tag, true>;
    CaptureKeyProbe<char, CaptureKeyKind::character> probe{value};
    const Rule rule{};
    return {peg::detail::capture_first<Body, peg::detail::typelist<Tag>>::matches(
                probe, peg::detail::capture_body<G, Tag, true>()),
            peg::detail::capture_first<Rule>::matches(probe, rule)};
}

template<class G, class Tag>
void check_first_table_like_chain()
{
    constexpr bool tabled = first_table_of<G, Tag, char>::value;
    std::size_t members = 0;
    for (int value = 0; value < 256; ++value) {
        const char element = static_cast<char>(value);
        const auto [chain, asked] = first_of<G, Tag>(element);
        CHECK(asked == chain);
        if constexpr (tabled) {
            const bool indexed =
                first_table_of<G, Tag, char>::table.test(static_cast<unsigned char>(element));
            CHECK(indexed == chain);
        }
        members += chain ? 1u : 0u;
    }
    CHECK(members != 0);
    CHECK(members != 256);
}

} // namespace

TEST_CASE("capture: diag_none agrees on continuous, paged and tree recognition")
{
    for (const std::string input : {std::string{"x"}, std::string{"q"}}) {
        const v2test::TmpFile file{"deterministic-none-" + input + ".tmp", input};
        const auto expected = run_capture<CaptureFirstShapes, CaptureFirstShapes::wide_tag,
                                          peg::diag_single>(input);
        const auto capture = run_capture<CaptureFirstShapes, CaptureFirstShapes::wide_tag,
                                         peg::diag_none>(input);
        const auto tree = run_tree<CaptureFirstShapes, CaptureFirstShapes::wide_tag,
                                   peg::diag_none>(input);
        const auto paged = run_paged<CaptureFirstShapes, CaptureFirstShapes::wide_tag,
                                     peg::diag_none>(file.path);
        for (const auto* actual : {&capture, &tree, &paged}) {
            CHECK(actual->matched == expected.matched);
            CHECK(actual->consumed == expected.consumed);
            CHECK(actual->expected.empty());
            CHECK(actual->position == 0);
        }
    }
}

TEST_CASE("capture trie: the first literal in the grammar's order wins, not the longest")
{
    using G = CaptureTrie;
    using Tag = G::after_tag;

    // "ab" comes first: "abc" stops after "ab".
    for (const auto& [input, consumed] : std::vector<std::pair<std::string, std::size_t>>{
             {"", 0}, {"a", 1}, {"ab", 2}, {"abc", 2}, {"abcd", 2}, {"b", 1}, {"ba", 1}, {"abz", 2}}) {
        const auto plan = run_capture<G, Tag, peg::diag_single>(input);
        CHECK(plan.matched == (consumed != 0));
        CHECK(plan.consumed == consumed);
        check_alike<G, Tag>(input);
    }
}

TEST_CASE("capture trie: what the failed literals recorded before the winner is reported")
{
    using G = CaptureTrie;
    using Tag = G::observe_tag;

    // "a!": "ab" did not match and is expected at 0 together with "b", the
    // second branch of observe, which fails there too. The single policy
    // keeps the first of them.
    const auto single = run_capture<G, Tag, peg::diag_single>("a!");
    CHECK(!single.matched);
    CHECK(single.position == 0);
    CHECK(single.expected == std::vector<std::string>{"\"ab\""});
    const auto full = run_capture<G, Tag, peg::diag_full>("a!");
    CHECK(full.position == 0);
    CHECK(lists(full, "\"ab\""));
    CHECK(lists(full, "\"b\""));
    CHECK(!lists(full, "\"a\""));
    CHECK(!lists(full, "\"abc\""));

    // "abc!": "ab" won, nothing was recorded on the way, and only "b" is
    // expected at 0.
    const auto longest = run_capture<G, Tag, peg::diag_full>("abc!");
    CHECK(longest.position == 0);
    CHECK(lists(longest, "\"b\""));
    CHECK(!lists(longest, "\"ab\""));
    CHECK(!lists(longest, "\"a\""));
    CHECK(!lists(longest, "\"abc\""));

    // "b!": every literal before "b" failed, and each is expected at 0; "b"
    // itself matched, and so did the "b" of the second branch.
    const auto last = run_capture<G, Tag, peg::diag_full>("b!");
    CHECK(last.position == 0);
    for (const auto* literal : {"\"ab\"", "\"a\"", "\"abc\""}) {
        CHECK(lists(last, literal));
    }
    CHECK(!lists(last, "\"b\""));
    CHECK(run_capture<G, Tag, peg::diag_single>("b!").expected ==
          std::vector<std::string>{"\"ab\""});

    // "": nothing matches, and every literal is expected at 0.
    const auto none = run_capture<G, Tag, peg::diag_full>("");
    CHECK(none.position == 0);
    for (const auto* literal : {"\"ab\"", "\"a\"", "\"abc\"", "\"b\""}) {
        CHECK(lists(none, literal));
    }

    for (const auto* input : {"", "a", "ab", "abc", "b", "a!", "ab!", "abc!", "b!", "ba!"}) {
        check_alike<G, Tag>(input);
    }
}

TEST_CASE("capture trie: one line break, with the two literals over a carriage return")
{
    using G = CaptureTrieBreak;
    using Tag = G::lines_tag;

    for (const auto& [input, consumed] : std::vector<std::pair<std::string, std::size_t>>{
             {"", 0}, {"\n", 1}, {"\r\n", 2}, {"\r", 1}, {"\r\n\r", 3}, {"\n\n\n", 3}, {"\rx", 1}}) {
        const auto plan = run_capture<G, Tag, peg::diag_single>(input);
        CHECK(plan.matched == (consumed != 0));
        CHECK(plan.consumed == consumed);
        check_alike<G, Tag>(input);
    }
}

TEST_CASE("capture trie: bytes above 127, two literals over one first byte")
{
    using G = CaptureTrieBytes;
    using Tag = G::after_tag;

    // "\xC3" alone wins at the third literal; "\x80" at the fourth, after
    // the literal that starts with it and needs one more byte.
    for (const auto& [input, consumed] : std::vector<std::pair<std::string, std::size_t>>{
             {"", 0}, {"\xC3\xA9", 2}, {"\xC3\xA9z", 2}, {"\xC3x", 1}, {"\xC3", 1},
             {"\x80z", 2}, {"\x80y", 1}, {"\x80", 1}, {"z", 1}, {"a", 0}}) {
        const auto plan = run_capture<G, Tag, peg::diag_single>(input);
        CHECK(plan.matched == (consumed != 0));
        CHECK(plan.consumed == consumed);
        check_alike<G, Tag>(input);
    }
}

TEST_CASE("capture trie: over an input of elements wider than a byte it is the ordered choice")
{
    using G = CaptureTrie;
    using Tag = G::after_tag;
    const peg::rule_ref<Tag> rule{};

    // The trie's shape, on a char32_t input: capture and the tree executor
    // agree as they do for any rule without a plan, under both policies.
    const auto alike = [&]<class Diag>(const std::u32string& input) {
        const auto outcome = [&](bool capture) {
            peg::Context<char32_t, void, Diag> context{input};
            const auto result = capture ? G::template parse_ast_capture(rule, context)
                                        : G::template parse_ast(rule, context);
            Outcome out;
            out.matched = result.has_value();
            out.consumed = context.mark();
            if (const auto& error = context.take_error()) {
                out.position = error->position();
                for (const auto& item : error->expected()) {
                    out.expected.push_back(item.text);
                }
            }
            return out;
        };
        const auto plan = outcome(true);
        const auto tree = outcome(false);
        CHECK(plan.matched == tree.matched);
        CHECK(plan.consumed == tree.consumed);
        CHECK(plan.position == tree.position);
        CHECK(plan.expected == tree.expected);
    };
    for (const auto* text : {U"", U"a", U"ab", U"abc", U"b", U"ba", U"\u4E2D"}) {
        const std::u32string input{text};
        alike.template operator()<peg::diag_full>(input);
        alike.template operator()<peg::diag_single>(input);
    }
}

TEST_CASE(
    "capture scan: a string's body is scanned; its escapes and its end are the ordered path's")
{
    using G = CaptureScan;
    using Tag = G::string_tag;

    // Each escape is one the grammar knows; a backslash before anything else
    // fails the escape and is a body character.
    for (const auto& input : std::vector<std::string>{
             "\"\"", "\"a\"", "\"abc\"", "\"a\\\"b\"", "\"a\\nb\"", "\"a\\tb\"", "\"\\n\\t\\\"\"",
             "\"\\q\"", "\"\\\\a\"", "\"ab\\ cd\"", "\"a b c\""}) {
        const auto plan = run_capture<G, Tag, peg::diag_single>(input);
        CHECK(plan.matched);
        CHECK(plan.consumed == input.size());
        check_alike<G, Tag>(input);
    }

    // Unterminated, or a quote or a line break inside: the report is where
    // the tree executor's is.
    for (const auto& input : std::vector<std::string>{
             "\"", "\"a", "\"abc", "\"a\\n", "\"a\\", "\"\\\"", "\"\\\\\"", "\"a\n\"", "\"a\r\n\"",
             "\"ab\"x"}) {
        check_alike<G, Tag>(input);
    }

    // A failure after a match that consumed nothing brings the report back
    // to the start: the body's own records are the same there.
    using Observe = G::observe_tag;
    for (const auto* input : {"\"ab\"", "\"a\\nb\"", "\"ab\"x", "\"a\"!", "x!", "", "\"\"", "\""}) {
        check_alike<G, Observe>(input);
    }
}

TEST_CASE("capture scan: a plus over an escape and a range, with at least one iteration")
{
    using G = CaptureScan;
    using Tag = G::run_tag;

    for (const auto& [input, consumed] : std::vector<std::pair<std::string, std::size_t>>{
             {"", 0}, {"a", 1}, {"abc", 3}, {"a!=b", 4}, {"a=", 1}, {"!=a", 3}, {"!", 0}, {"!=", 2},
             {"a!b", 1}, {"ABC", 0},
             {"abcdefghijklmnopqrstuvwxyz!=abcdefghijklmnopqrstuvwxyz", 54}}) {
        const auto plan = run_capture<G, Tag, peg::diag_single>(input);
        CHECK(plan.matched == (consumed != 0));
        CHECK(plan.consumed == consumed);
        check_alike<G, Tag>(input);
    }
}

TEST_CASE("capture FIRST table: what the chain answers for each of the 256 values")
{
    check_first_table_like_chain<CaptureFirstShapes, CaptureFirstShapes::wide_tag>();
    // No table for these: the rule asks the chain.
    check_first_table_like_chain<CaptureFirstShapes, CaptureFirstShapes::any_of_tag>();
    check_first_table_like_chain<CaptureFirstShapes, CaptureFirstShapes::through_nullable_tag>();
    check_first_table_like_chain<CaptureFirstShapes, CaptureFirstShapes::via_rule_tag>();
    check_first_table_like_chain<CaptureFirstShapes, CaptureFirstShapes::with_unknown_tag>();
}

TEST_CASE("capture scan: a predicate's FIRST superset never consumes for it")
{
    using G = CapturePredicateSuperset;
    for (const auto* input : {"", "a", "aa", "b", "ab", "ba", "aab", "aaba"}) {
        check_alike<G, G::run_tag>(input);
    }
    const auto rejected = run_capture<G, G::run_tag, peg::diag_single>("b");
    CHECK(!rejected.matched);
    CHECK(rejected.consumed == 0);
}

TEST_CASE("capture cut-free scopes preserve backtracking, predicates and paged input")
{
    using G = CaptureCutFreeShapes;
    for (const auto* input : {"", "1", "123", "123!", "12x", "!", "12345678901234567890"}) {
        check_alike<G, G::backtrack_tag>(input);
    }
    for (const auto* input : {"", "1", "123", "123!", "12345678901234567890"}) {
        check_alike<G, G::predicate_tag>(input);
    }
    for (const auto* input : {"", "1", "1,2", "1,2,3", "1,", "1,2,3,4,5,6,7,8,9"}) {
        check_alike<G, G::right_tag>(input);
    }
}

TEST_CASE("capture scope analysis keeps commit and attempt on the tracked path")
{
    using G = CaptureCutFreeShapes;
    for (const auto* input : {"", "1", "123", "123!", "12x", "12345678901234567890"}) {
        check_alike<G, G::committed_tag>(input);
        check_alike<G, G::attempted_tag>(input);
    }
}

TEST_CASE("capture static loops: rule repetitions and separated lists agree in every policy")
{
    const auto none = []<class G, class Tag>(peg::rule_ref<Tag> rule, const std::string& input) {
        peg::Context<char, void, peg::diag_none> tree{input};
        peg::Context<char, void, peg::diag_none> capture{input};
        const auto expected = G::template parse_ast(rule, tree);
        const auto actual = G::template parse_ast_capture(rule, capture);
        REQUIRE(expected.has_value() == actual.has_value());
        if (expected) {
            CHECK(*actual == *expected);
        }
        CHECK(capture.mark() == tree.mark());
    };
    for (const std::string input : {std::string{""}, std::string{"0"}, std::string{"0123"},
                                    std::string{"012x"}, std::string{"4"}}) {
        check_alike<CaptureStaticLoops, CaptureStaticLoops::tokens_tag>(input);
        none.operator()<CaptureStaticLoops>(CaptureStaticLoops::tokens, input);
    }
    for (const std::string input : {std::string{""}, std::string{"1"}, std::string{"1,2,33"},
                                    std::string{"1,"}, std::string{"1,x"}, std::string{",1"},
                                    std::string{"12,3,4,5,6"}}) {
        check_alike<CaptureStaticLoops, CaptureStaticLoops::list_tag>(input);
        check_alike<CaptureStaticLoops, CaptureStaticLoops::required_tag>(input);
        none.operator()<CaptureStaticLoops>(CaptureStaticLoops::list, input);
        none.operator()<CaptureStaticLoops>(CaptureStaticLoops::required, input);
    }
}

TEST_CASE("capture regular scan: ordered numeral recognition, values and paged fallback")
{
    static int serial = 0;
    for (const std::string input : {std::string{""}, std::string{"0"}, std::string{"42"},
                                    std::string{".5"}, std::string{"1."}, std::string{"1.25"},
                                    std::string{"1e"}, std::string{"1e+"}, std::string{"1e+2"},
                                    std::string{"0x"}, std::string{"0x."}, std::string{"0xFF"},
                                    std::string{"0X.8"}, std::string{"0x.0p-3"},
                                    std::string{"0x1p"}, std::string{"0x1p+4"},
                                    std::string{"123xyz"}}) {
        check_alike<CaptureRegularNumeral, CaptureRegularNumeral::numeral_tag>(input);
        peg::Context<char, void, peg::diag_none> tree{input};
        peg::Context<char, void, peg::diag_none> capture{input};
        const auto expected = CaptureRegularNumeral::parse_ast(tree);
        const auto actual = CaptureRegularNumeral::parse_ast_capture(capture);
        REQUIRE(expected.has_value() == actual.has_value());
        if (expected) {
            CHECK(*actual == *expected);
        }
        CHECK(capture.mark() == tree.mark());
        const v2test::TmpFile file{"regular-none-" + std::to_string(serial++) + ".tmp", input};
        const auto paged = run_paged<CaptureRegularNumeral, CaptureRegularNumeral::numeral_tag,
                                     peg::diag_none>(file.path);
        CHECK(paged.matched == expected.has_value());
        CHECK(paged.consumed == tree.mark());
        CHECK(paged.expected.empty());
    }
}

namespace
{

// Two tiny rules that reach each other through a rule reference: the Seen
// cycle guard of capture_first_leaves must stop instantiation on a's re-entry.
struct PEG_GRAMMAR(CaptureFirstLeavesCycle, void)
{
    RULE(a) { return b | ch('x'); };
    RULE(b) { return ch('b') | a; };
    PEG_START(a);
};

using CycleARef = peg::detail::bound_rule<CaptureFirstLeavesCycle,
                                          CaptureFirstLeavesCycle::a_tag,
                                          true>;
static_assert(peg::detail::capture_first_leaves<CycleARef>::value == 2);

using LeafType = peg::ch<char>;
using OptLeafType = peg::opt<false, LeafType>;
using AltPairType = peg::alt<LeafType, LeafType>;
static_assert(peg::detail::capture_first_leaves<
                  peg::seq<false, LeafType, AltPairType>>::value == 1);
static_assert(peg::detail::capture_first_leaves<
                  peg::seq<false, OptLeafType, AltPairType>>::value == 3);

// JSON-shaped cycle with a nullable ws rule and non-nullable delimiters: the
// rule's FIRST is known, non-nullable and character-based, so FIRST tables
// instantiate capture_first_leaves over the rule graph.
struct PEG_GRAMMAR(CaptureCyclicFirstJson, void)
{
    RULE(ws) { return *ch(' '); };
    RULE(number) { return +digit; };
    RULE(atom) { return number | (ch('(') >> value >> ch(')')); };
    RULE(value) { return atom | (ch('[') >> list >> ch(']')); };
    RULE(list) { return value >> *(ch(',') >> value); };
    RULE(json) { return ws >> value >> ws; };
    PEG_START(json);
};

using CyclicValueBody = peg::detail::bind_t<
    CaptureCyclicFirstJson,
    decltype(CaptureCyclicFirstJson::value_tag::template body<CaptureCyclicFirstJson>()),
    true>;
static_assert(peg::detail::capture_first_leaves<CyclicValueBody>::value == 3);

template<class G, class Tag, class Diag>
Outcome run_void_recognition(const std::string& input, bool capture)
{
    peg::Context<char, void, Diag> context{input};
    const peg::rule_ref<Tag> rule{};
    const bool matched = capture ? G::recognize_capture(rule, context)
                                 : G::parse(rule, context);
    return outcome_of<Diag>(context, matched);
}

template<class G, class Tag, class Diag>
Outcome run_void_paged_recognition(const std::string& path)
{
    peg::FileSource<char, 8> source{path};
    peg::Context<char, void, Diag> context{std::move(source)};
    const peg::rule_ref<Tag> rule{};
    return outcome_of<Diag>(context, G::recognize_capture(rule, context));
}

template<class G, class Tag>
void check_void_recognition_alike(const std::string& input)
{
    static int serial = 0;
    const v2test::TmpFile file{"void-first-leaves-" + std::to_string(serial++) + ".tmp", input};
    check_same(run_void_recognition<G, Tag, peg::diag_full>(input, true),
               run_void_recognition<G, Tag, peg::diag_full>(input, false),
               run_void_paged_recognition<G, Tag, peg::diag_full>(file.path));
    check_same(run_void_recognition<G, Tag, peg::diag_single>(input, true),
               run_void_recognition<G, Tag, peg::diag_single>(input, false),
               run_void_paged_recognition<G, Tag, peg::diag_single>(file.path));
}

} // namespace

TEST_CASE("capture FIRST leaves: recursive rule cycles terminate and agree across executors")
{
    for (const std::string input : {std::string{""}, std::string{" "}, std::string{"1"},
                                    std::string{" (1, [2, 34]) "}, std::string{"[1,2,]"},
                                    std::string{"[1, x]"}, std::string{"("},
                                    std::string{"[1,2"}, std::string{"(1))"}}) {
        check_void_recognition_alike<CaptureCyclicFirstJson, CaptureCyclicFirstJson::json_tag>(input);
        check_void_recognition_alike<CaptureCyclicFirstJson, CaptureCyclicFirstJson::value_tag>(input);
        check_void_recognition_alike<CaptureCyclicFirstJson, CaptureCyclicFirstJson::list_tag>(input);
        check_void_recognition_alike<CaptureCyclicFirstJson, CaptureCyclicFirstJson::atom_tag>(input);
    }
    for (const std::string input : {std::string{"x"}, std::string{"b"}, std::string{"bx"},
                                    std::string{"y"}, std::string{""}}) {
        check_void_recognition_alike<CaptureFirstLeavesCycle, CaptureFirstLeavesCycle::a_tag>(input);
        check_void_recognition_alike<CaptureFirstLeavesCycle, CaptureFirstLeavesCycle::b_tag>(input);
    }
}
