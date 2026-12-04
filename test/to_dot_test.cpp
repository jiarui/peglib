// G::to_dot(): the rules reachable from the start rule, as a Graphviz digraph.
//
// There is no list of a grammar's rules, so the picture is what is reachable
// from the rule it is drawn from: a node per rule, an edge per reference, the
// start rule with a double border. A rule that nothing reachable references
// is not in the picture. The walk follows the references in order, so the
// output is deterministic. Same format as v1's Grammar::to_dot().
#include "doctest.h"

#include <string>
#include <string_view>

#include "support.hpp"

namespace
{

std::size_t count(std::string_view text, std::string_view part)
{
    std::size_t n = 0;
    for (std::size_t pos = text.find(part); pos != std::string_view::npos;
         pos = text.find(part, pos + part.size())) {
        ++n;
    }
    return n;
}

// Position of the node declaration of rule `name` (its line starts with it).
std::size_t node_line(std::string_view dot, std::string_view name)
{
    return dot.find("  \"" + std::string{name} + "\"");
}

} // namespace

struct PEG_GRAMMAR(DotCalc, void)
{
    RULE(expr) { return term >> *(tok('+') >> term); }; // term twice: one arrow
    RULE(term) { return factor >> *(tok('*') >> factor); };
    RULE(factor) { return '(' >> expr >> ')' | number; };
    RULE(number) { return +digit; };
    RULE(dead) { return lit("unused"); }; // referenced by nothing
    PEG_START(expr);
};

struct PEG_GRAMMAR(DotLoop, void)
{
    RULE(a) { return a >> 'x' | 'y'; };
    RULE(b) { return lit("bb"); };
    RULE(c) { return b >> a; };
    PEG_START(a);
};

struct PEG_GRAMMAR(DotMutual, void)
{
    RULE(even) { return tok('0') | (tok('1') >> odd); };
    RULE(odd) { return tok('1') | (tok('0') >> even); };
    PEG_START(even);
};

struct PEG_GRAMMAR(DotLexeme, void)
{
    RULE(inner) { return ch('x'); };
    RULE(outer) { return lexeme(inner); };
    PEG_START(outer);
};

struct PEG_GRAMMAR(DotSkip, void)
{
    RULE(ws) { return *blank; }; // referenced by no body: only the skipper uses it
    RULE(word) { return lexeme(alpha >> *alnum); };
    RULE(words) { return +word; };
    PEG_SKIPPER(ws);
    PEG_START(words);
};

TEST_CASE("to_dot: a digraph with header and closing brace")
{
    const std::string dot = DotCalc::to_dot();
    CHECK(dot.starts_with("digraph peglib_grammar {\n"));
    CHECK(dot.ends_with("}\n"));
    CHECK(dot.find("  node [shape=box];\n") != std::string::npos);
    CHECK(dot.find("  rankdir=LR;\n") != std::string::npos);
}

TEST_CASE("to_dot: every reachable rule is a node, and only those")
{
    const std::string dot = DotCalc::to_dot();
    for (std::string_view name : {"expr", "term", "factor", "number"}) {
        CHECK(node_line(dot, name) != std::string::npos);
    }
    CHECK(node_line(dot, "dead") == std::string::npos);
    // All node lines come before all edge lines.
    CHECK(dot.find(" -> ") > node_line(dot, "number"));
}

TEST_CASE("to_dot: the start rule has a double border, and only it")
{
    const std::string dot = DotCalc::to_dot();
    CHECK(dot.find("\"expr\" [peripheries=2];\n") != std::string::npos);
    CHECK(count(dot, "[peripheries=2]") == 1);
    CHECK(dot.find("\"number\";\n") != std::string::npos);
}

TEST_CASE("to_dot: rule references are edges, one per referenced rule")
{
    const std::string dot = DotCalc::to_dot();
    CHECK(dot.find("\"expr\" -> \"term\";\n") != std::string::npos);
    CHECK(dot.find("\"term\" -> \"factor\";\n") != std::string::npos);
    CHECK(dot.find("\"factor\" -> \"expr\";\n") != std::string::npos);
    CHECK(dot.find("\"factor\" -> \"number\";\n") != std::string::npos);
    CHECK(count(dot, "\"expr\" -> \"term\";") == 1);
    // Edges point along references: nothing refers back to expr but factor.
    CHECK(dot.find("\"number\" -> ") == std::string::npos);
    CHECK(dot.find("\"term\" -> \"number\";") == std::string::npos);
}

TEST_CASE("to_dot: nodes come in reference order, breadth-first")
{
    const std::string dot = DotCalc::to_dot();
    CHECK(node_line(dot, "expr") < node_line(dot, "term"));
    CHECK(node_line(dot, "term") < node_line(dot, "factor"));
    CHECK(node_line(dot, "factor") < node_line(dot, "number"));
}

TEST_CASE("to_dot: a recursive rule has a self-loop")
{
    const std::string dot = DotLoop::to_dot();
    CHECK(dot.find("\"a\" -> \"a\";\n") != std::string::npos);
    // b and c are not reachable from a.
    CHECK(node_line(dot, "b") == std::string::npos);
    CHECK(node_line(dot, "c") == std::string::npos);
}

TEST_CASE("to_dot: mutually recursive rules render fully")
{
    const std::string dot = DotMutual::to_dot();
    CHECK(dot.find("\"even\" -> \"odd\";\n") != std::string::npos);
    CHECK(dot.find("\"odd\" -> \"even\";\n") != std::string::npos);
}

TEST_CASE("to_dot: lexeme does not hide the rules inside it")
{
    const std::string dot = DotLexeme::to_dot();
    CHECK(dot.find("\"outer\" -> \"inner\";\n") != std::string::npos);
    CHECK(node_line(dot, "inner") != std::string::npos);
}

TEST_CASE("to_dot: the skipper is drawn, on a dashed edge from the start")
{
    const std::string dot = DotSkip::to_dot();
    CHECK(node_line(dot, "ws") != std::string::npos);
    CHECK(dot.find("\"words\" -> \"ws\" [style=dashed];\n") != std::string::npos);
    CHECK(dot.find("\"words\" -> \"word\";\n") != std::string::npos);
}

TEST_CASE("to_dot: from a given rule, that rule is the start")
{
    // A leaf rule: a digraph of one node.
    CHECK(DotCalc::to_dot(DotCalc::number) == "digraph peglib_grammar {\n"
                                              "  node [shape=box];\n"
                                              "  rankdir=LR;\n"
                                              "  \"number\" [peripheries=2];\n"
                                              "}\n");
    // Everything reachable from term, term included, and nothing else marked.
    const std::string dot = DotCalc::to_dot(DotCalc::term);
    CHECK(dot.find("\"term\" [peripheries=2];\n") != std::string::npos);
    CHECK(count(dot, "[peripheries=2]") == 1);
    for (std::string_view name : {"term", "factor", "expr", "number"}) {
        CHECK(node_line(dot, name) != std::string::npos);
    }
    CHECK(node_line(dot, "dead") == std::string::npos);
    // c = b >> a reaches a only through its body: b and a, in that order.
    const std::string c = DotLoop::to_dot(DotLoop::c);
    CHECK(node_line(c, "b") < node_line(c, "a"));
    CHECK(c.find("\"c\" -> \"b\";\n") != std::string::npos);
    CHECK(c.find("\"c\" -> \"a\";\n") != std::string::npos);
}

struct PEG_GRAMMAR(Tiny, void)
{
    RULE(a) { return b >> 'x'; };
    RULE(b) { return digit; };
    PEG_START(a);
};

TEST_CASE("to_dot: the exact text for a small grammar")
{
    CHECK(Tiny::to_dot() == R"(digraph peglib_grammar {
  node [shape=box];
  rankdir=LR;
  "a" [peripheries=2];
  "b";
  "a" -> "b";
}
)");
}
