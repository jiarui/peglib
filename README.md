# peglib

A Parsing Expression Grammar library for C++20. Header-only, with packrat
memoization, left recursion, a cut operator, error recovery, automatic
whitespace skipping and typed actions. A grammar is a C++ class, so the
compiler checks it: a misspelled rule, a rule defined twice, a missing start
rule or an action that does not fit its rule are compile errors, at the line
you wrote.

```cpp
#include "peglib.h"

struct PEG_GRAMMAR(Calc, int)
{
    RULE(number) { return +digit; };
    ACT(number) = [](auto& c, peg::Span sp) -> int {
        return std::stoi(c.slice(sp));
    };
    RULE(expr) { return term >> *('+' >> term); };
    ACT(expr) = [](auto&, peg::Span, int first, const std::vector<int>& rest) -> int {
        for (int v : rest)
            first += v;
        return first;
    };
    RULE(term) { return factor >> *('*' >> factor); };
    ACT(term) = [](auto&, peg::Span, int first, const std::vector<int>& rest) -> int {
        for (int v : rest)
            first *= v;
        return first;
    };
    RULE(factor) { return '(' >> expr >> ')' | number; };
    RULE(start) { return expr >> eof; };
    PEG_START(start);
};

int evaluate(const std::string& input) // "(1+2)*3" -> 9
{
    peg::Context ctx{input};
    return Calc::parse_ast(ctx).value_or(0); // std::optional<int>
}
```

There is no name list and no registration: every `RULE` line is a rule, in any
order, and a rule body is ordinary C++. [yueshi](yueshi/), a Lua 5.4 frontend
living in this repository, is the real-world grammar: its lexer and parser are
written this way (`yueshi/include/lua/lex_grammar.h`, `parser_grammar.h`).

## Contents

- [Writing a grammar](#writing-a-grammar): rules, leaves, operators
- [Values: `ACT` and `parse_ast`](#values-act-and-parse_ast)
- [Parsing](#parsing): entries, the Context, errors
- [Whitespace](#whitespace-the-skipper)
- [Cut: committed choice](#cut-committed-choice)
- [Left recursion](#left-recursion)
- [Error recovery](#error-recovery)
- [Token streams](#token-streams)
- [Match-time predicates: `matcher`](#match-time-predicates-matcher)
- [Inputs, files, user data, wide characters](#inputs-files-user-data-wide-characters)
- [The tree and the picture](#the-tree-and-the-picture)
- [Portability notes](#portability-notes)
- [Performance](#performance): the measurements, and nesting depth against the C++ stack
- [Requirements](#requirements), [Build & Test](#build--test), [Layout](#layout)

## Writing a grammar

```cpp
struct PEG_GRAMMAR(Name, NodeType)
{
    RULE(a) { return body; };            // any order; a may reference b
    RULE(b, SomeType) { return body; };  // declares the rule's result type
    ACT(b) = lambda;                     // how b's value is built
    PEG_START(a);                        // where G::parse(ctx) starts
};
```

`PEG_GRAMMAR(Name, NodeType)` expands to `Name : ::peg::grammar<Name, NodeType>`.
`NodeType` is the default result type of the rules (it may contain commas);
`void` makes a grammar that only recognizes (it has no `parse_ast`).

- **Rules.** A rule is referenced by its bare name. A rule without `ACT` is
  *transparent*: its value is its body's value, and a body whose type differs
  from the rule's needs an `ACT` that converts (as `expr` does above, from
  `std::tuple<int, std::vector<int>>` to `int`).
- **Checks at compile time.** A reference to a rule that does not exist is a
  name-lookup error. Two `RULE` lines with one name, an `ACT` / `PEG_START` /
  `PEG_LABEL` / `PEG_RECOVER` that names no rule or precedes it, an alternation
  whose branches disagree on type, an action whose parameters do not match its
  body, a `parse(ctx)` on a grammar without `PEG_START`: all compile errors.
- **Rule names** must not be macro names or the names of the leaves below
  (`digit`, `cut`, ...), nor another rule's generated `name_tag` or
  `name_body`.

### Leaves

| leaf | matches | value |
|---|---|---|
| `'x'` (next to a peg operand: `'x' >> r`), `ch('x')` | one element | void |
| `rng('a', 'z')`, `set("abc")` | one element of a range / set | void |
| `lit("if")` | a string, element by element | void |
| `digit` `xdigit` `alpha` `alnum` `upper` `lower` `space` `blank` `punct` | one element of the class | void |
| `any`, `eof`, `eol` | any element / the end of the input / a line break | void |
| `pred(fn)` | one element for which a captureless `fn(c)` is true | void |
| `tok(x)` | one element equal to `x` | the element |
| `tok_lit("..")` | a string | `peg::Span` |
| `tok_is<Token, int>{id}` | one element whose `.id` equals `id` | void |
| `matcher(fn)` | what `fn(ctx, span)` says it consumed, or nothing | `peg::Span` |
| `cut`, `eps`, `lexeme(e)`, `eof` | see below | void, void, `e`'s, void |
| `commit(e)`, `attempt(e)` | a lexical commit region / downgrade an aborted failure | `e`'s |

`pred` and `matcher` take captureless lambdas or stateless functors (they are
stored by type); state lives in the Context's user data.

### Operators

| operator | meaning | result type |
|---|---|---|
| `a >> b` | sequence | the non-void results of the children: nothing, one type, or `std::tuple<A, B, ...>` |
| `a \| b` | ordered choice | all branches must have one type |
| `*a`, `+a`, `n * a` | repetition | `std::vector<A>` (void if `a` is void) |
| `-a` | optional | `std::optional<A>` (void if `a` is void) |
| `!a`, `&a` | not / lookahead | void |
| `lexeme(a)` | `a` with the skipper switched off | `a`'s |

`a >> b >> c` and `a | b | c | ...` can be as long as you like: a lexer's
operator table with dozens of branches compiles as fast as a short one.

### Helpers

Anything constexpr that returns an expression can name a piece of a body:

```cpp
struct PEG_GRAMMAR(Ini, void)
{
    static constexpr auto newline = lit("\r\n") | ch('\n') | ch('\r'); // no parameter: an object
    static constexpr auto blank_line() { return *blank >> newline; }    // no state: a function
    template<char Q>
    struct body_char
    {
        constexpr bool operator()(char c) const { return c != Q && c != '\n' && c != '\r'; }
    };
    template<char Q>
    static constexpr auto quoted()
    {
        return ch(Q) >> *(ch('\\') >> newline | pred(body_char<Q>{})) >> ch(Q);
    }

    RULE(line) { return +alpha >> '=' >> quoted<'"'>() >> newline; };
    RULE(file) { return line >> *(blank_line() >> line) >> -blank_line() >> eof; };
    PEG_START(file);
};
```

A parameterless helper is a `static constexpr` member **object**. As a
function it would be called by rule bodies, which are templates, and on MSVC
a chain of two such calls fails to compile (see [portability notes](#portability-notes)).

## Values: `ACT` and `parse_ast`

`ACT(name) = lambda;` gives a rule its value. The lambda receives a
`Context&`, the rule's `peg::Span` and the body's results, positionally, in
the order of the table above; the first two parameters may be dropped. For
`x >> *(separator >> x)` or `x >> +(separator >> x)` with a void separator,
the action can instead receive one `std::vector` containing all the `x`
values. Both tree and capture fold construct this final vector directly.

```cpp
struct PEG_GRAMMAR(KeyValues, std::map<std::string, std::string>)
{
    RULE(key, std::string) { return lexeme(alpha >> *alnum); };
    ACT(key) = [](auto& c, peg::Span sp) -> std::string { return c.slice(sp); };
    RULE(value, std::string) { return +pred([](char c) { return c != '\n' && c != ';'; }); };
    ACT(value) = [](auto& c, peg::Span sp) -> std::string { return c.slice(sp); };
    RULE(pair, std::pair<std::string, std::string>) { return key >> '=' >> value; };
    ACT(pair) = [](auto&, peg::Span, std::string k, std::string v) {
        return std::pair{k, v};
    };
    RULE(all) { return pair >> *(';' >> pair) >> eof; }; // the grammar's own type
    ACT(all) = [](auto&, peg::Span, std::pair<std::string, std::string> first,
                  std::vector<std::pair<std::string, std::string>> rest) {
        std::map<std::string, std::string> out{std::move(first)};
        for (auto& p : rest)
            out.emplace(std::move(p));
        return out;
    };
    PEG_START(all);
};
// KeyValues::parse_ast over "a=1;b=2" gives the map
```

A rule whose value is not the grammar's type declares it (`RULE(pair,
std::pair<std::string, std::string>)`); the others take the grammar's.

- An action runs **once per match of the final tree**, never for a branch
  that was backtracked, and never while the input is being parsed: the tree is
  parsed first and folded afterwards. An ordinary rule's body runs once per
  actual evaluation, and a `matcher` in it is called once per evaluation;
  memo hits do not call it, and diagnostics never cause a second pass.
- Parameters are taken as the action wants them (`const std::vector<int>&`,
  `int`, `T&&`): the check is that the action is callable with the body's
  results. Move-only result types compose (a `std::unique_ptr` inside an AST).
- An action may throw. The exception leaves `parse_ast` as is, after the memo
  is cleared; the Context is reusable.
- A recovered match (see below) yields a default-constructed value.
- A sub-expression that is not a rule cannot have an action of its own: make
  it a rule (`value` above turns the characters it consumed into a string).
  A character leaf yields nothing, so there is nothing to collect from it.

## Parsing

| entry | returns |
|---|---|
| `G::parse(ctx)`, `G::parse(G::rule, ctx)` | `bool`: the rule matched at `ctx.mark()` (a partial match; add `>> eof` for the whole input) |
| `G::parse_tree(ctx)`, `G::parse_tree(G::rule, ctx)` | `peg::TreeNode*` or `nullptr`: the structure, for inspection |
| `G::parse_ast(ctx)`, `G::parse_ast(G::rule, ctx)` | `std::optional<result type>` |
| `G::parse_ast_capture(ctx)`, `G::parse_ast_capture(G::rule, ctx)` | experimental capture executor, the same AST result |
| `G::recognize_direct(ctx)`, `G::recognize_direct(G::rule, ctx)` | experimental direct pure recognition (`bool`), no events or ACT |
| `G::parse_direct(ctx)`, `G::parse_direct(G::rule, ctx)` | experimental direct local reduction (`std::optional<result type>`, opt-in ACT contract below) |
| `G::parse_ast_consuming(...)`, `G::parse_ast_capture_consuming(...)` | move fold values out of mutable contiguous input after successful recognition |
| `G::parse_string(input)`, `G::parse_string(G::rule, input)` | `bool`, from a `std::string_view` |
| `G::to_dot()`, `G::to_dot(G::rule)` | the Graphviz picture, a `std::string` |

The `*_direct` entries run a separate opt-in execution model (details and measured
boundaries in [docs/PERFORMANCE.md](docs/PERFORMANCE.md) section 3.7 and
[docs/plan/DIRECT_SEMANTICS.md](docs/plan/DIRECT_SEMANTICS.md) section 17).
`parse_direct` runs an action as soon as a rule body matches locally and passes
typed child values on the C++ stack, so an action can run on a branch that later
backtracks (its local value is then destroyed), and an action exception aborts the
parse immediately. `recognize_direct` is different: it statically forces `Drop`
everywhere, calls no `ACT` and writes no semantic events, while keeping the same
rule recognition and diagnostic policy. Both require a non-left-recursive grammar
without skipper or recovery and reject active `ConsumingFold` rather than silently
falling back to another action protocol. Existing `parse`, `parse_ast*`,
`parse_tree` and `parse_ast_capture` contracts are unchanged.

The Context owns the input's view, the memo, the node arena and the error
state. One Context, one input; it can be reused for later parses on the same
input, from any position.

The capture entry builds no intermediate TreeNodes and writes no rule memo. It
supports direct, indirect and mutual left recursion with seed/grow state on
active rule frames. Records live in fixed-size segments; shared seed references
use rollbackable sibling links, and only the final result is folded. A static
base/suffix loop handles the provably equivalent `root = tail | base;
tail = root suffix` shape without a second LR frame. Skippers and recovery are
not supported, and custom value leaves need a capture adapter. Without
memoization, pathological backtracking can repeat work and matcher/predicate
call counts can differ from `parse_ast`.

### Errors

A failed parse leaves the furthest failure position and the set of what was
expected there.

```cpp
struct PEG_GRAMMAR(Assign, void)
{
    RULE(ws) { return *blank; };
    PEG_SKIPPER(ws);
    RULE(assign) { return alpha >> '=' >> digit >> eof; };
    PEG_LABEL(assign, "an assignment");
    PEG_START(assign);
};

void report(const std::string& input)
{
    peg::Context ctx{input};
    if (!Assign::parse(ctx)) {
        if (auto err = ctx.take_error()) {
            peg::SourceMap map{std::string_view{input}};
            std::cerr << err->format(map, "input") << '\n';
        }
    }
}
// report("x = ?"):  input:1:5: error: expected <digit>
// report("= 5"):   input:1:1: error: expected an assignment or <letter>
```

The message lists what was expected at the position the parse got furthest.
Two things are left out of it: what the operand of a `!e` tried, since that is
what the grammar forbids there, and whether the skipper found a blank.

```cpp
struct PEG_GRAMMAR(Name, void)
{
    RULE(keyword) { return lit("if") | lit("then") | lit("else"); };
    RULE(name) { return !keyword >> alpha >> *alnum >> eof; };
    PEG_START(name);
};
// on "= 5":  input:1:1: error: expected name or <letter>
// on "if x": input:1:1: error: expected name
```

A rule's `PEG_LABEL` is what the rule itself reports when it fails at its
start; without one that is the rule's name. A successful parse can also leave
an exploration summary: `take_error()` then describes the furthest backtracked
failure, not an error in the successful parse.

`take_error()` and `take_diagnostics()` only take the report; they do not
invalidate the memo. Every parse is single-pass. A rule publishes its furthest-
failure summary with its match, failure or abort, and a memo hit merges that
immutable summary without running the rule again. There is no diagnostic second
pass, no repeated matcher calls and no quiet/loud re-evaluation. Recovery
diagnostics come from the recovered markers in the final tree, not from a
side-effect log kept while rules run.

`Diagnostic::position()` and `expected()` are public, so a tool can build its
own message; `peg::SourceMap` turns an offset into a line and a column.

## Whitespace: the skipper

One line installs a skipper; it runs between adjacent children of a sequence
and between the iterations of a repetition, nowhere else. Leading whitespace is
consumed when the parse starts.

```cpp
struct PEG_GRAMMAR(Arith, int)
{
    RULE(ws) { return *blank; };
    PEG_SKIPPER(ws);

    RULE(number) { return lexeme(+digit); }; // the digits stay contiguous
    ACT(number) = [](auto& c, peg::Span sp) -> int { return std::stoi(c.slice(sp)); };
    RULE(expr) { return term >> *('+' >> term); };
    ACT(expr) = [](auto&, peg::Span, int first, const std::vector<int>& rest) -> int {
        for (int v : rest)
            first += v;
        return first;
    };
    RULE(term) { return factor >> *('*' >> factor); };
    ACT(term) = [](auto&, peg::Span, int first, const std::vector<int>& rest) -> int {
        for (int v : rest)
            first *= v;
        return first;
    };
    RULE(factor) { return '(' >> expr >> ')' | number; };
    RULE(line) { return expr >> eof; };
    PEG_START(line);
};
// Arith::parse_string(" 12 + 3 * (4 + 1) ") is true.
```

- `lexeme(e)` switches the skipper off inside `e`: `"12 34"` is two numbers.
- The skipper's boundary is an implicit `attempt`: an aborted skipper match
  becomes "nothing to skip" and rewinds, including at the leading skip. A
  `commit` in the skipper or in a rule it references cannot commit the main
  parse. At each joint only the skipper's body runs; it leaves no node and no
  memo entry of its own, so it must not be left-recursive.
- **The skipper runs between any two children of a sequence, `cut`
  included.** `(number >> commit(cut))` on `"1 "` consumes the trailing space
  before the cut. End the start rule with `>> eof` when the whole input must
  go.

## Cut: committed choice

Expressions return a match, an ordinary failure, or an aborted failure.
`cut` arms an explicit lexical `commit(e)` region: an ordinary failure after
it becomes an aborted failure, so no enclosing choice or repetition can
backtrack. The aborted result is a value, not an exception.

```cpp
struct PEG_GRAMMAR(Calls, void)
{
    RULE(number) { return +digit; };
    RULE(name) { return alpha >> *alnum; };
    RULE(call) { return name >> '(' >> commit(cut >> arguments >> ')'); };
    RULE(arguments) { return -(number >> *(',' >> number)); };
    RULE(primary) { return call | number | name; };
    PEG_START(primary);
};
// Calls::parse_string("f(1,2)") is true.
// Calls::parse_string("f(1,)") is false, and the diagnostic is:
//     input:1:5: error: expected number or <digit>
// Without the cut, `call` would fail quietly, `name` would read the "f", and
// the parse would return true after half a call.
```

- The diagnostic names the place where the input really went wrong, here the
  missing number after the comma. Without the cut, the alternatives run and
  each reports what it wanted, typically at the start of the construct.
- The lexical path from a cut to its `commit` may cross only sequences,
  choices and `lexeme`. It cannot cross a repetition, optional, predicate,
  `attempt` or rule reference: that is a compile error. Give the nested
  construct its own region: `*(commit(x >> cut >> y))`, not
  `commit(*(x >> cut >> y))`.
- A successful commit region leaves no effect for its caller. To commit a
  later failure too, make the region wide enough: `commit(a >> cut >> b)`.
- `attempt(e)` is the only explicit downgrade: an aborted result becomes an
  ordinary failure and the input is rewound. Use `-attempt(a)` when an
  optional must speculate on `a`; ordinary `-a` propagates an abort.
- A rule caches its own match, failure or abort, never an effect on its
  caller. Recomputing under a smaller `memo_limit` therefore gives the same
  result and final position.
- A committed failure is not recovered (below).

## Left recursion

Direct, indirect and mutual left recursion work: a left-recursive rule grows
its match from a seed, one step per iteration.

```cpp
struct PEG_GRAMMAR(Expr, void)
{
    RULE(expr) { return (expr >> '+' >> number) | number; };
    RULE(number) { return +digit; };
    PEG_START(expr);
};
// Expr::parse_string("1+2+3") == true
```

For values, a repetition builds the same tree with less machinery: the
`*('+' >> number)` of the calculator is the preferred form, and a rule's body
runs once per growth step of a left-recursive head. An aborted growth step
is final: it replaces any provisional seed rather than falling back to it.
A final recovered success invalidates entries computed from the temporary
failure seed just as a successful growth step does.

Each growth round publishes a complete result and diagnostic snapshot. Once a
public parse has used left recursion, the next public parse starts by dropping
that old memo generation, so reusing a Context gives the same answer as a fresh
Context. Grammars without left recursion keep cross-entry memo reuse. Repeating
an overlapping LR entry therefore reparses it; the benchmark's `LR reused
entry` and `arith reused entry` workloads measure that deliberate trade-off.

Diagnostics for ordinary rules and growing left recursion replay their cached
summaries. For complex mutually left-recursive cycles, only a fixed public
entry is guaranteed to be deterministic: the expected set need not be identical
to one produced by another entry order or by another `memo_limit`. Recognition
is not affected by this diagnostic boundary.

## Error recovery

`PEG_RECOVER(rule, spec)` makes a rule resynchronize. When its body returns
an ordinary failure (not an abort), the rule scans forward to the next sync
element, consumes it, marks a recovered node at the place where it failed
and reports a recovered match. One bad statement no longer hides the rest
of the file. Recovery depends only on the rule's own result: a commit in an
enclosing rule does not disable it. To recover an inner committed failure,
put an `attempt` in an outer recoverable rule, so the order is commit ->
attempt -> recovery.

```cpp
struct PEG_GRAMMAR(Stats, void)
{
    RULE(stat) { return +alpha >> '=' >> +digit >> ';'; }; // ends with its terminator
    PEG_LABEL(stat, "an assignment");
    PEG_RECOVER(stat, peg::sync_set({';'}));
    RULE(file) { return *stat >> eof; };
    PEG_START(file);
};

// "a=1;b?;c=3;" parses; ctx.diagnostics() holds one entry, at the 'b':
//     input:1:5: error: expected an assignment
```

The recovery consumes the sync element, so a statement rule ends with it:
the next statement starts right after.

The end of the input ends a recovery. A rule that fails there is not
recovered, so `*stat >> eof` ends without a diagnostic. On a token stream the
end of the input is the end of what the Context holds: leave a lexer's EOF
token out of it. To a recovery it is one more element, taken with the garbage
before the sync element, and a rule that expects it after the list
(`*stat >> eof_token`) then fails on every input. End the stream at its last
token and write `eof`.

The diagnostics follow the matches. A recovery reports its diagnostic only if
nothing undoes the match that recovered: not from a branch that is given up,
an iteration that fails, the operand of a `!e` or `&e`, or a rule that fails
after it. A parse that fails reports no recovery at all. What is left after a
parse is one diagnostic per recovery that stands, in the order of the input.

| spec | syncs at |
|---|---|
| `peg::sync_set({';', '}'}, "label")` | any of the elements (integers or enums); on a token stream, a token whose `.id` is one of them |
| `peg::recover_eol("label")`, `peg::recover_eof("label")` | the next line break / never (eats the rest) |
| `peg::recover_predicate(fn, "label")` | an element for which captureless `fn(c)` is true; `fn` may take the element by value or by `const` reference, be generic (`[](const auto& c)`) or a function pointer |

A spec that cannot match does not compile: `sync_set` over an element that is
neither an integer, an enum nor a token with an `.id`, `recover_eol` over a
token stream, or a predicate the element cannot be passed to.

`PEG_LABEL(rule, "text")` names a rule in diagnostics ("expected text") and is
what a recovery without its own label reports. The diagnostics are read with
`ctx.diagnostics()` or `ctx.take_diagnostics()`, each a `Diagnostic` with
`position()` and `format(map, filename)`. They are generated by walking the
recovered markers in the final tree; taking them leaves the memo intact.

## Token streams

A grammar works over any element type: `Context<Token>` parses what a lexer
produced. Tokens are matched by id, and an action reads the rest of the token
through the Context. `fold_at(index)` copies in an ordinary fold and moves in an
explicit `parse_ast_consuming` / `parse_ast_capture_consuming` fold.
`fold_value_at(index, fn)` projects a payload without an intermediate Token:
`fn` receives a const reference ordinarily and an rvalue reference when consuming.
Those entries require mutable contiguous input; failed recognition consumes nothing. The stream
ends where the input ends: `eof` is its end,
and no EOF token is needed.

```cpp
struct Token
{
    int id;
    long long value;
};
inline constexpr int TK_NUM = 1, TK_PLUS = 2;

constexpr auto num = peg::tok_is<Token, int>{TK_NUM};
constexpr auto plus = peg::tok_is<Token, int>{TK_PLUS};

struct PEG_GRAMMAR(TokSum, long long)
{
    RULE(number) { return num; };
    ACT(number) = [](auto& c, peg::Span sp) -> long long { return c.at(sp.start).value; };
    RULE(sum) { return number >> *(plus >> number) >> eof; };
    ACT(sum) = [](auto&, peg::Span, long long first, std::vector<long long> rest) -> long long {
        for (long long v : rest)
            first += v;
        return first;
    };
    PEG_START(sum);
};

long long sum_of(const std::vector<Token>& tokens)
{
    peg::Context ctx{tokens};
    return TokSum::parse_ast(ctx).value_or(-1);
}
```

A `tok_is` leaf is reported as `<token>` unless it is given a name:
`peg::tok_is<Token, int>{TK_NUM, "a number"}` is `<a number>`. A token
matched in another way (by value, `tok(ch(token))`) is rendered through an
ADL hook `std::string to_display(const Token&)` in the token's namespace, in
angle brackets; without one it is `<token>`.

The lexer itself can be a peglib grammar whose result type is the token, with
`+token` parsing the whole input in one go: see `yueshi/include/lua/lex_grammar.h`
and the smaller one in `test/lua_test.cpp`.

## Match-time predicates: `matcher`

`matcher(fn)` matches what only runtime information can decide: Lua long
brackets, balanced delimiters, indentation. `fn` takes the Context, read-only,
and the span of the position; it returns the span it consumed or
`std::nullopt`.

```cpp
constexpr auto long_bracket = [](auto& c, peg::Span sp) -> std::optional<peg::Span> {
    // "[=*[ ... ]=*]": the level is the number of '=' in the opening bracket.
    std::size_t i = sp.start + 1;
    while (i < c.input_size() && c.at(i) == '=')
        ++i;
    if (i >= c.input_size() || c.at(i) != '[')
        return std::nullopt;
    std::size_t level = i - sp.start - 1;
    std::size_t j = i + 1;
    while (j + level + 1 < c.input_size()) {
        // the closing bracket is ']', `level` times '=', ']'
        if (c.at(j) == ']' && c.at(j + level + 1) == ']') {
            bool only_equals = true;
            for (std::size_t k = j + 1; k <= j + level; ++k)
                only_equals = only_equals && c.at(k) == '=';
            if (only_equals)
                return peg::Span{sp.start, j + level + 2};
        }
        ++j;
    }
    return std::nullopt;
};

struct PEG_GRAMMAR(Lua, std::string)
{
    RULE(long_string) { return matcher(long_bracket); };
    ACT(long_string) = [](auto& c, peg::Span /*rule*/, peg::Span whole) -> std::string {
        return c.slice(whole);
    };
    RULE(chunk) { return long_string >> eof; };
    PEG_START(chunk);
};
// Lua::parse_string("[==[a]=]b]==]") -> std::string("[==[a]=]b]==]")
```

A body that is a matcher yields a `Span`, so its action takes that span as an
extra parameter after the rule's own.

## Inputs, files, user data, wide characters

```cpp
peg::Context ctx{input};                 // any contiguous lvalue range (std::string, std::vector)
peg::Context<char, MyData> ctx{input, MyData{}}; // + data the grammar's actions and matchers reach with c.user()
auto fctx = peg::from_file<char, 4096>("big.json"); // streamed by pages
auto gctx = peg::from_file<char, 4096>("big.json", MyData{}); // the same, with data
peg::Context wide{u32text};              // a std::u32string: the grammar is the same type
peg::Context<char, void, peg::diag_single> single{input}; // one expected item
peg::VerboseContext<char> verbose{input}; // the complete expected set
```

The default diagnostic policy is `diag_full`, which preserves the complete
expected set. `diag_single` retains only the first expectation accepted at the
furthest position; its memo, quiet and left-recursion summaries still replay
normally, and recognition, AST actions and recovery diagnostics are unchanged.
Choose it through the Context type; the grammar and parse entries are the same.

- The same grammar type parses a `char`, a `char32_t` or a token input; only
  leaves that name a character (`'a'`, `lit("if")`, `rng`) tie it to one
  element type.
- `from_file(path, data)` takes the data the way `Context{input, data}`
  does: by value, so an lvalue is copied and what you pass names the type of
  the data.
- A `FileSource` input is paged: pages before the lowest position the parse
  can still backtrack to are released, and memo entries behind that position
  are swept in amortized fashion. An armed commit advances that floor only
  when no outer scope can still rewind; a successful commit is not itself a
  release guarantee. A grammar that moves forward, a repetition of statements
  with or without cuts, parses a long input in bounded memory.
- `FileSource` seeks with 64-bit offsets, so a file of any size is read on
  64-bit platforms, Windows included. A path that is not a regular file, a
  directory or a pipe, is refused when it is opened, by
  `std::filesystem::file_size`. A read error on the first two pages is
  reported too (`std::runtime_error`), where it made a shorter file.
- A paged input costs more than one in memory. Reading an element is a
  virtual call: about 4 to 6 times the cost of a plain read on its own, 5 to
  13 % more on a parse with a cut per statement. Each page is one `fseek` and
  one `fread` when it is first touched, so where those are slow, on a network
  share or a Windows drive under WSL, they dominate: three to four times
  slower there with 4 KB pages, 1.4 times with 64 KB. Take larger pages
  there (`from_file<char, 65536>`); two are held, so that is 128 KB.
- A grammar of nested containers (JSON is one) can still backtrack to its
  start until the outermost container closes, so its memo grows with the
  input. `ctx.memo_limit(n)` caps the memo at about `n` entries, dropping the
  lowest positions; what it drops is parsed again if the grammar does
  backtrack there, with the same result. Cached diagnostic summaries replay
  without another parse; complex mutually left-recursive cycles are the
  exception described above. `ctx.memo_count()` is the current number of
  entries. With `diag_full`, `ctx.expectation_set_count()` exposes retained
  diagnostic sets; `diag_single` does not build those sets and returns zero.
- `ctx.mark()`, `ctx.reset(pos)`, `ctx.at(i)`, `ctx.current()`, `ctx.next()`,
  `ctx.ended()`, `ctx.slice(span)` are public; `matcher`s and actions may read
  them. `reset` is for the engine's backtracking: a matcher must not move the
  position, it reports the span instead.
- **The tree, the values of a fold's children and every `Span` refer to the
  Context's arena and input**: a `TreeNode*` from `parse_tree` is valid as long
  as the Context lives. `parse_ast` returns a value that owns everything.

## The tree and the picture

`parse_tree` returns the bare structure: a node per rule match and per
expression with a value, `node->start` / `node->end` offsets, `node->tag` and
`peg::rule_name(tag)`. `G::to_dot()` draws the rules reachable from the start
rule (a node per rule, an edge per reference, the skipper dashed):

```cpp
std::cout << Calc::to_dot(); // | dot -Tsvg > calc.svg
```

## Portability notes

Tested on GCC 15, Clang 22 and MSVC (VS 2026), in Debug and Release, with
`-Wall -Wextra -Wpedantic -Werror` and `/W4 /WX`. Clang 17 does not compile
the library: it rejects `lexeme(e)` in a rule body, where the template
argument is deduced from a parenthesized aggregate initialization (C++20).

Copying `include/` needs no compiler definition. Under `/W4 /WX` the
headers are clean without `_CRT_SECURE_NO_WARNINGS`: the one call MSVC
reports as unsafe, `std::fopen` in `FileSource`, is scoped with a pragma.

Two things are MSVC's `/W4` only:

- In a grammar, an `ACT` lambda and the rule bodies are members of the same
  class as the rule handles, so a local or parameter named like a rule is
  C4458 (`args` in a grammar with a rule `args`).
- A helper of a rule body that takes no parameter is a `static constexpr`
  member object, as above (C3779 otherwise, for two chained calls).

[docs/DESIGN.md](docs/DESIGN.md) section 5 lists every known cost and limit,
with the reasons.

## Performance

Everything the previous API did is faster now, with a third of the nodes or
less. Measured against it, the two builds run alternately seven times
(`test/perf/paired.sh`), medians of ns/parse over the five workloads of
`test/perf` (a wide JSON array, deeply nested JSON, backtracking arithmetic,
left-recursive expressions, a Lua chunk): on GCC 15 `-O2` 32 % to 92 % less
time, on MSVC Release 31 % to 85 %. Deep nesting takes time linear in its
depth, where the previous API's grew with about its cube. The numbers, how
they were taken, and what the grammars cost to compile are in
[test/perf/BASELINE.md](test/perf/BASELINE.md). For the real Lua frontend,
[yueshi_frontend_bench](test/perf/FRONTEND_BASELINE.md) measures lexing, pre-lexed
parsing and `compile_source`, with Token/AST/diagnostic fingerprints. The
grammar-preserving optimization plan is in [docs/PERFORMANCE.md](docs/PERFORMANCE.md).
The design and feasibility study for eager typed semantic values, transactional
AST construction and deferred branch exceptions is in
[docs/EAGER_SEMANTICS.md](docs/EAGER_SEMANTICS.md); it is a proposal, not a
current execution mode.

### Nesting depth and the C++ stack

A rule reference is a C++ call, so input nested N levels deep puts N frame
chains on the C++ stack. How many levels fit is a property of the binary and
of the stack, and `peglib_bench --depth` measures it: with the benchmark's
JSON grammar and an 8 MB stack, about 4750 levels under GCC `-O2` and 2500
with MSVC Release; 350 with MSVC's default 1 MB; 600 under AddressSanitizer.
Input nested deeper than that is a crash, not a diagnostic. What can be done:
a bigger stack (`/STACK:` on MSVC, or a thread with one), and repetition
rather than right recursion where the input is flat, since a right-recursive
rule turns input length into stack depth.

## Requirements

| Toolchain | Verified |
|---|---|
| GCC | 15 |
| Clang | 22 |
| MSVC | v145 (VS 2026) |
| CMake | 3.22 |

C++20 is required (`std::span`, concepts, ranges).

## Build & Test

```sh
git clone <repo-url> peglib
cd peglib
cmake -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

This builds peglib's tests and yueshi with its tests. yueshi needs POSIX
(`ucontext.h`, `unistd.h`, `sys/wait.h`), so on Windows it is skipped with a
notice and only peglib is built.

To embed peglib, add this directory with `add_subdirectory` or FetchContent
and link `peglib::peglib`; or copy `include/`. A project that adds the
directory gets the library alone: the tests and yueshi are off there unless
that project sets `PEGLIB_BUILD_TESTS` or `PEGLIB_BUILD_YUESHI`, and it is its
own `enable_testing()`, called before `add_subdirectory`, that puts their
tests into its `ctest`.

| Option | Default | |
|---|---|---|
| `PEGLIB_BUILD_TESTS` | `ON` for this repository, `OFF` when another project adds it | peglib's tests |
| `PEGLIB_BUILD_LUA_EXAMPLES` | `ON` | the Lua example test |
| `PEGLIB_BUILD_YUESHI` | `ON` for this repository, `OFF` when another project adds it | `yueshi/` and, with it, `YUESHI_BUILD_TESTS` |
| `PEGLIB_BUILD_BENCHMARKS` | `OFF` | `peglib_bench`, not a test |
| `PEGLIB_COVERAGE` | `OFF` | coverage instrumentation (GCC/Clang) |
| `PEGLIB_ENABLE_SANITIZERS` | `OFF` | ASan/UBSan (GCC/Clang), whole tree |
| `PEGLIB_ENABLE_CLANG_TIDY` | `OFF` | run clang-tidy on `test/tidy_check.cpp`; `CLANG_TIDY_EXE` names the binary |

## Layout

`peglib.h` remains the complete umbrella. To reduce compilation work, include
`peglib/core.h` for tree parsing over memory, add `peglib/capture.h` only for
`parse_ast_capture`, add `peglib/direct.h` for the experimental direct entries
(`direct.h` includes `capture.h`), and add `peglib/file.h` only for
`FileSource`/`from_file`.
`Diagnostic::format` is provided by `peglib/diagnostic_format.h` (also included
by `file.h`). The capture and file headers provide opt-in out-of-line member
definitions and adapters, so grammar types keep one definition in every TU.

```
include/
  peglib.h            complete umbrella: core + capture + file
  peglib/
    core.h            tree executor and memory input
    grammar.h         PEG_GRAMMAR, RULE, ACT, PEG_*, the entries
    expr.h, leaves.h  operators and leaves
    fold.h            the TreeNode/CaptureView fold behind parse_ast
    capture.h         capture executor and parse_ast_capture definitions
    capture_fold.h    sparse semantic-event fold
    context.h         the engine: memo, left recursion, cut, recovery
    diagnostic.h      Diagnostic, ParseError, recovery specs
    diagnostic_format.h SourceMap-backed Diagnostic formatting
    input_core.h      Span, InputSourceBase, SpanSource
    input.h           compatibility input entry, including file support
    file.h            FileSource Context/SourceMap adapters and from_file
    file_source.h     paged FileSource and its input adapter
    sourcemap.h       offset <-> line and column
test/
  *_test.cpp          the tests (peglib_test), test/compile_fail/ (grammars
                      that must not compile), test/perf/ (bench.cpp,
                      compile_time.cmake, BASELINE.md)
  warnings_check.cpp,
  configure_check.cmake,
  subproject/         three checks on the build files: a warning is an error
                      on every compiler, the configure step is silent, and
                      peglib added to another project
yueshi/               a Lua 5.4 frontend: lexer, parser, evaluator, its tests
docs/DESIGN.md        what and why, the limits, the migration table from the previous API
docs/PERFORMANCE.md   measured optimization plan and retained experiment results
docs/EAGER_SEMANTICS.md proposed eager values, output transactions and deferred exceptions
CHANGELOG.md
```

## License

[Apache License 2.0](LICENSE).
