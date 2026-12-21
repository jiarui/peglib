// The sparse event executor: what parse_ast_capture runs for a rule that
// reaches no left recursion (capture.h, capture_fold.h). The events recognition
// writes, the values the cursor fold builds from them, and the boundary that
// keeps left recursion on the linked executor.

#include "doctest.h"

#include <cstddef>
#include <cstdint>
#include <optional>
#include <ranges>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "support.hpp"
#include "peglib/capture.h"

namespace
{

using peg::detail::EventKind;
using peg::detail::SemanticEvent;

// What the actions of the grammars below were called for, in order, through
// the Context's user data.
struct Calls
{
    std::vector<std::string> names;
};

// An action notes its call where the Context keeps a place for one.
template<class Ctx>
void note(Ctx& c, const char* name)
{
    if constexpr (requires { c.user().names; }) {
        c.user().names.push_back(name);
    }
}

struct PEG_GRAMMAR(CaptureEventShapes, int)
{
    RULE(number, int) { return lexeme(+tok(digit)); };
    ACT(number) = [](auto& c, peg::Span, std::vector<char> digits) -> int {
        note(c, "number");
        int value = 0;
        for (char element : digits) {
            value = value * 10 + element - '0';
        }
        return value;
    };
    // "-n" or "n": a choice between a sequence and a rule, both with a value.
    RULE(signed_number, int) { return (ch('-') >> number) | number; };
    ACT(signed_number) = [](auto& c, peg::Span, int value) -> int {
        note(c, "signed_number");
        return value;
    };
    // Transparent: no action, the body's value.
    RULE(item) { return signed_number; };
    // A void body and no action: the rule's value is the default one (the
    // grammar's node type, as for any rule that declares nothing), and there
    // is nothing to record for it.
    RULE(sep) { return ch(','); };
    // An action over a void body: nothing but the rule's own event.
    RULE(end, int) { return eof; };
    ACT(end) = [](auto& c, peg::Span sp) -> int {
        note(c, "end");
        return static_cast<int>(sp.start);
    };
    RULE(list, int)
    {
        return item >> *(sep >> item) >> -(ch(';') >> number) >> end;
    };
    ACT(list) = [](auto& c, peg::Span, int first, std::vector<std::tuple<int, int>> rest,
                   std::optional<int> last, int) -> int {
        note(c, "list");
        int value = first;
        for (const auto& [separator, other] : rest) {
            value += separator + other;
        }
        if (last) {
            value += *last;
        }
        return value;
    };
    RULE(twice, int) { return 2 * item >> end; };
    ACT(twice) = [](auto& c, peg::Span, std::vector<int> items, int) -> int {
        note(c, "twice");
        return items.at(0) + items.at(1);
    };
    PEG_START(list);
};

struct PEG_GRAMMAR(CaptureEventFactored, std::string)
{
    RULE(name, std::string) { return lexeme(+tok(alpha)); };
    ACT(name) = [](auto& c, peg::Span sp, std::vector<char> letters) -> std::string {
        note(c, "name");
        (void)sp;
        return {letters.begin(), letters.end()};
    };
    // assign, call and bare all start with a name, and all three have an
    // action: the executor runs the name once for them, after one rule
    // event that stands for whichever of them wins.
    RULE(assign, std::string) { return name >> ch('=') >> name; };
    ACT(assign) = [](auto& c, peg::Span, std::string lhs, std::string rhs) -> std::string {
        note(c, "assign");
        return lhs + "=" + rhs;
    };
    RULE(call, std::string) { return name >> ch('(') >> ch(')'); };
    ACT(call) = [](auto& c, peg::Span, std::string function) -> std::string {
        note(c, "call");
        return function + "()";
    };
    RULE(bare, std::string) { return name; };
    ACT(bare) = [](auto& c, peg::Span, std::string value) -> std::string {
        note(c, "bare");
        return value;
    };
    // A transparent branch among them: the factoring is off for this one in
    // a sparse log, as one rule event cannot stand for all four.
    RULE(use) { return name; };
    RULE(bang) { return name >> ch('!'); };
    RULE(statement) { return assign | call | bare; };
    RULE(mixed) { return assign | call | bare | use; };
    // None with an action: the factoring runs with no rule event at all. The
    // more specific branch is first, as an ordered choice wants it.
    RULE(plain) { return bang | use; };
    PEG_START(statement);
};

// Left recursion, directly and through another rule, and two entries: one
// that reaches it and one that does not.
struct PEG_GRAMMAR(CaptureEventReach, int)
{
    RULE(number, int) { return lexeme(+tok(digit)); };
    ACT(number) = [](auto&, peg::Span, std::vector<char> digits) -> int {
        int value = 0;
        for (char element : digits) {
            value = value * 10 + element - '0';
        }
        return value;
    };
    RULE(plus, int) { return sum >> ch('+') >> number; };
    ACT(plus) = [](auto&, peg::Span, int lhs, int rhs) -> int { return lhs + rhs; };
    RULE(sum, int) { return plus | number; };
    RULE(root, int) { return number >> eof; };
    RULE(total, int) { return sum >> eof; };
    PEG_START(root);
};

static_assert(peg::detail::capture_sparse_v<CaptureEventShapes, CaptureEventShapes::list_tag>);
static_assert(peg::detail::capture_sparse_v<CaptureEventFactored, CaptureEventFactored::plain_tag>);
static_assert(peg::detail::capture_sparse_v<CaptureEventReach, CaptureEventReach::root_tag>);
static_assert(!peg::detail::capture_sparse_v<CaptureEventReach, CaptureEventReach::total_tag>);
static_assert(!peg::detail::capture_sparse_v<CaptureEventReach, CaptureEventReach::sum_tag>);
static_assert(!peg::detail::capture_sparse_v<CaptureEventReach, CaptureEventReach::plus_tag>);

// The prefix plan of a rule whose body is a choice.
template<class Body>
struct prefix_plan_of
{
    static constexpr bool enabled = false;
    static constexpr bool rule_event = false;
    static constexpr bool uniform_events = true;
};
template<class... A>
struct prefix_plan_of<peg::alt<A...>>
{
    using type = peg::detail::capture_prefix_plan<0, A...>;
    static constexpr bool enabled = type::enabled;
    static constexpr bool rule_event = type::rule_event;
    static constexpr bool uniform_events = type::uniform_events;
};

template<class G, class Tag>
using body_of = peg::detail::bind_t<G, decltype(Tag::template body<G>()), true>;

using StatementPlan =
    prefix_plan_of<body_of<CaptureEventFactored, CaptureEventFactored::statement_tag>>;
using MixedPlan = prefix_plan_of<body_of<CaptureEventFactored, CaptureEventFactored::mixed_tag>>;
using PlainPlan = prefix_plan_of<body_of<CaptureEventFactored, CaptureEventFactored::plain_tag>>;
static_assert(StatementPlan::enabled && StatementPlan::rule_event && StatementPlan::uniform_events);
static_assert(MixedPlan::enabled && !MixedPlan::uniform_events);
static_assert(PlainPlan::enabled && !PlainPlan::rule_event);

const char* describe(EventKind kind)
{
    switch (kind) {
    case EventKind::leaf:
        return "leaf";
    case EventKind::rule:
        return "rule";
    case EventKind::choice:
        return "choice";
    case EventKind::repetition:
        return "rep";
    }
    return "?";
}

// One event as the expectations below spell them: kind, source range, where
// what it heads ends, and the winner (w) or the count (n).
std::string describe(const SemanticEvent& event)
{
    const auto kind = static_cast<EventKind>(event.kind);
    std::string out{describe(kind)};
    out += " " + std::to_string(event.source_start) + "-" + std::to_string(event.source_end);
    if (kind != EventKind::leaf) {
        out += " >" + std::to_string(event.subtree_end);
    }
    if (kind == EventKind::choice) {
        out += " w" + std::to_string(event.auxiliary);
    } else if (kind == EventKind::repetition) {
        out += " n" + std::to_string(event.auxiliary);
    }
    return out;
}

// What the sparse executor records for one input, from a rule.
template<class G, class Tag>
struct Recognized
{
    bool success = false;
    std::size_t consumed = 0;
    std::size_t events = 0;
    std::string log;
};

template<class G, class Tag>
Recognized<G, Tag> recognize(const std::string& input)
{
    peg::Context<char> plain{input};
    peg::detail::CaptureContext<peg::Context<char>, true> capture{plain};
    const auto result = peg::detail::run_capture<G, Tag>(capture);
    Recognized<G, Tag> out;
    out.success = result.success;
    out.consumed = plain.mark();
    out.events = capture.log.size();
    for (std::size_t index = 0; index < capture.log.size(); ++index) {
        const auto& event = capture.log[index];
        CHECK(event.flags == 0);
        // What an event heads ends after it and inside the log; a leaf is
        // its own extent.
        CHECK(event.subtree_end > index);
        CHECK(event.subtree_end <= capture.log.size());
        if (event.kind == static_cast<std::uint32_t>(EventKind::leaf)) {
            CHECK(event.subtree_end == index + 1);
        }
        if (!out.log.empty()) {
            out.log += '\n';
        }
        out.log += describe(event);
    }
    return out;
}

// One rule through the tree executor and through parse_ast_capture: result,
// consumption and diagnostics.
template<class G, class Tag, class Diag>
void check_events_like_tree(const std::string& input)
{
    peg::Context<char, void, Diag> ordinary{input};
    peg::Context<char, void, Diag> sparse{input};
    const peg::rule_ref<Tag> rule{};
    const auto expected = G::template parse_ast(rule, ordinary);
    const auto actual = G::template parse_ast_capture(rule, sparse);
    REQUIRE(expected.has_value() == actual.has_value());
    if (expected) {
        CHECK(*actual == *expected);
    }
    CHECK(sparse.mark() == ordinary.mark());
    CHECK(sparse.node_count() == 0);
    CHECK(sparse.memo_count() == 0);
    const auto reference = ordinary.take_error();
    const auto error = sparse.take_error();
    REQUIRE(reference.has_value() == error.has_value());
    if (reference) {
        CHECK(error->position() == reference->position());
        CHECK(std::ranges::equal(error->expected(), reference->expected()));
    }
}

template<class G, class Tag>
void check_events_like_tree_both(const std::string& input)
{
    check_events_like_tree<G, Tag, peg::diag_full>(input);
    check_events_like_tree<G, Tag, peg::diag_single>(input);
}
} // namespace

TEST_CASE("capture events: rule, choice, repetition and leaf events in a pre-order log")
{
    // list = item >> *(sep >> item) >> -(ch(';') >> number) >> end
    //
    // Each rule with an action is one event ahead of its body; item (no
    // action) and sep (void body) are nowhere; the choice names its winner
    // and each repetition its count.
    const auto expected = std::string{
        "rule 0-4 >13\n"      // list
        "rule 0-2 >7\n"       // signed_number
        "choice 0-2 >7 w1\n"  //    | number
        "rule 0-2 >7\n"       //    number
        "rep 0-2 >7 n2\n"     //      +tok(digit)
        "leaf 0-1\n"
        "leaf 1-2\n"
        "rep 2-2 >8 n0\n"     // *(sep >> item): no iteration
        "rep 2-4 >12 n1\n"    // -(ch(';') >> number): present
        "rule 3-4 >12\n"      //    number
        "rep 3-4 >12 n1\n"
        "leaf 3-4\n"
        "rule 4-4 >13" // end: eof consumed nothing
    };
    const auto actual = recognize<CaptureEventShapes, CaptureEventShapes::list_tag>("12;3");
    CHECK(actual.success);
    CHECK(actual.consumed == 4);
    CHECK(actual.events == 13);
    CHECK(actual.log == expected);
}

TEST_CASE("capture events: empty repetition, absent optional and the other winner")
{
    // The same with the optional absent, the first branch of the choice
    // winning, and a repetition that matched nothing.
    const auto dashes = recognize<CaptureEventShapes, CaptureEventShapes::list_tag>("-7");
    REQUIRE(dashes.success);
    CHECK(dashes.log == std::string{
                           "rule 0-2 >9\n"      // list
                           "rule 0-2 >6\n"      // signed_number
                           "choice 0-2 >6 w0\n" //    (ch('-') >> number)
                           "rule 1-2 >6\n"      //    number
                           "rep 1-2 >6 n1\n"
                           "leaf 1-2\n"
                           "rep 2-2 >7 n0\n" // *(sep >> item)
                           "rep 2-2 >8 n0\n" // -(ch(';') >> number): absent
                           "rule 2-2 >9"   // end
                       });

    // Two iterations under one repetition, in order.
    const auto pair = recognize<CaptureEventShapes, CaptureEventShapes::list_tag>("1,2");
    REQUIRE(pair.success);
    CHECK(pair.log == std::string{
                         "rule 0-3 >14\n"      // list
                         "rule 0-1 >6\n"       // signed_number
                         "choice 0-1 >6 w1\n"  //    number
                         "rule 0-1 >6\n"       //    number
                         "rep 0-1 >6 n1\n"
                         "leaf 0-1\n"
                         "rep 1-3 >12 n1\n"    // *(sep >> item): one iteration
                         "rule 2-3 >12\n"      //    item: signed_number
                         "choice 2-3 >12 w1\n" //       number
                         "rule 2-3 >12\n"      //       number
                         "rep 2-3 >12 n1\n"
                         "leaf 2-3\n"
                         "rep 3-3 >13 n0\n"    // -(ch(';') >> number): absent
                         "rule 3-3 >14"      // end
                     });
}

TEST_CASE("capture events: a failed parse leaves no event behind")
{
    // list matched "1" and the separator, and then failed at the end: the
    // events of everything it tried go with it.
    const auto failed = recognize<CaptureEventShapes, CaptureEventShapes::list_tag>("1,");
    CHECK_FALSE(failed.success);
    CHECK(failed.events == 0);
    CHECK(failed.consumed == 0);

    const auto empty = recognize<CaptureEventShapes, CaptureEventShapes::list_tag>("");
    CHECK_FALSE(empty.success);
    CHECK(empty.events == 0);
}

TEST_CASE("capture events: one rule event stands for whichever factored branch wins")
{
    // statement = assign | call | bare, all `name ...`: the name runs once.
    // For "f()" assign is tried first, after the same rule event, and fails
    // on '(': call takes the event over.
    const auto call = recognize<CaptureEventFactored, CaptureEventFactored::statement_tag>("f()");
    REQUIRE(call.success);
    CHECK(call.events == 5);
    CHECK(call.log == std::string{
                         "choice 0-3 >5 w1\n" // statement's choice
                         "rule 0-3 >5\n"      // call
                         "rule 0-1 >5\n"      //    name
                         "rep 0-1 >5 n1\n"    //      +tok(alpha)
                         "leaf 0-1"
                     });

    const auto assign = recognize<CaptureEventFactored, CaptureEventFactored::statement_tag>("x=y");
    REQUIRE(assign.success);
    CHECK(assign.log == std::string{
                           "choice 0-3 >8 w0\n" // statement's choice
                           "rule 0-3 >8\n"      // assign
                           "rule 0-1 >5\n"      //    name
                           "rep 0-1 >5 n1\n"
                           "leaf 0-1\n"
                           "rule 2-3 >8\n" //    name
                           "rep 2-3 >8 n1\n"
                           "leaf 2-3"
                       });

    // A branch that is the prefix itself.
    const auto bare = recognize<CaptureEventFactored, CaptureEventFactored::statement_tag>("z");
    REQUIRE(bare.success);
    CHECK(bare.log == std::string{
                         "choice 0-1 >5 w2\n" // statement's choice
                         "rule 0-1 >5\n"      // bare
                         "rule 0-1 >5\n"      //    name
                         "rep 0-1 >5 n1\n"
                         "leaf 0-1"
                     });

    // Factored branches without an action open no rule event: the name's
    // events follow the choice's directly, whichever of the two wins.
    const auto bang = recognize<CaptureEventFactored, CaptureEventFactored::plain_tag>("a!");
    REQUIRE(bang.success);
    CHECK(bang.log == std::string{
                         "choice 0-2 >4 w0\n" // bang | use
                         "rule 0-1 >4\n"      //    name
                         "rep 0-1 >4 n1\n"
                         "leaf 0-1"
                     });
    const auto use = recognize<CaptureEventFactored, CaptureEventFactored::plain_tag>("a");
    REQUIRE(use.success);
    CHECK(use.log == std::string{
                        "choice 0-1 >4 w1\n" // bang failed on eof after the name; use
                        "rule 0-1 >4\n"      //    name
                        "rep 0-1 >4 n1\n"
                        "leaf 0-1"
                    });
}

TEST_CASE("capture events: the cursor fold builds what the tree executor does")
{
    using Shapes = CaptureEventShapes;
    for (const std::string input : {std::string{"12;3"}, std::string{"-7"}, std::string{"1,2"},
                                    std::string{"5"}, std::string{"1,2;3"}, std::string{"x"},
                                    std::string{""}, std::string{"1,"}, std::string{";"},
                                    std::string{"1;"}, std::string{"12;3;4"}}) {
        check_events_like_tree_both<Shapes, Shapes::list_tag>(input);
    }
    // n* over a value.
    for (const std::string input : {std::string{"1,2"}, std::string{"1,2,3"}, std::string{"1"}}) {
        check_events_like_tree_both<Shapes, Shapes::twice_tag>(input);
    }

    using Factored = CaptureEventFactored;
    for (const std::string input : {std::string{"x=y"}, std::string{"f()"}, std::string{"z"},
                                    std::string{"a!"}, std::string{"="}, std::string{""},
                                    std::string{"x="}, std::string{"f("}}) {
        check_events_like_tree_both<Factored, Factored::statement_tag>(input);
        check_events_like_tree_both<Factored, Factored::mixed_tag>(input);
        check_events_like_tree_both<Factored, Factored::plain_tag>(input);
    }

    // The values themselves, once spelled out. (A Context over a string
    // literal would take the terminator for input: it is a range.)
    {
        const std::string sum{"1,2;3"};
        peg::Context<char> first{sum};
        const auto value = Shapes::parse_ast_capture(first);
        REQUIRE(value.has_value());
        CHECK(*value == 6);
    }
    {
        const std::string call{"f()"};
        peg::Context<char> second{call};
        const auto value = Factored::parse_ast_capture(second);
        REQUIRE(value.has_value());
        CHECK(*value == "f()");
    }
}

TEST_CASE("capture events: actions run once each, in post-order, for the accepted path only")
{
    const auto calls = [](const std::string& input) {
        peg::Context<char, Calls> ctx{input, Calls{}};
        const auto value = CaptureEventFactored::parse_ast_capture(CaptureEventFactored::statement, ctx);
        REQUIRE(value.has_value());
        return ctx.user().names;
    };
    // assign was tried for "f()" and matched its name: its action, and a
    // second name action, are not in the log.
    CHECK(calls("f()") == std::vector<std::string>{"name", "call"});
    CHECK(calls("x=y") == std::vector<std::string>{"name", "name", "assign"});
    CHECK(calls("z") == std::vector<std::string>{"name", "bare"});

    const std::string sum{"1,2;3"};
    peg::Context<char, Calls> ctx{sum, Calls{}};
    REQUIRE(CaptureEventShapes::parse_ast_capture(ctx).has_value());
    CHECK(ctx.user().names == std::vector<std::string>{"number", "signed_number", "number",
                                                        "signed_number", "number", "end", "list"});
}

TEST_CASE("capture events: a rule that reaches left recursion keeps the linked executor")
{
    // root reaches no left-recursive rule; total reaches sum, which grows
    // through plus.
    static_assert(peg::detail::capture_sparse_v<CaptureEventReach, CaptureEventReach::root_tag>);
    static_assert(!peg::detail::capture_sparse_v<CaptureEventReach, CaptureEventReach::total_tag>);
    check_events_like_tree_both<CaptureEventReach, CaptureEventReach::root_tag>("42");
    check_events_like_tree_both<CaptureEventReach, CaptureEventReach::total_tag>("1+2+3");
    check_events_like_tree_both<CaptureEventReach, CaptureEventReach::total_tag>("7+");
    check_events_like_tree_both<CaptureEventReach, CaptureEventReach::total_tag>("");

    const std::string sum{"1+2+3"};
    peg::Context<char> left{sum};
    const auto total = CaptureEventReach::parse_ast_capture(CaptureEventReach::total, left);
    REQUIRE(total.has_value());
    CHECK(*total == 6);
    CHECK(left.mark() == 5);
}
