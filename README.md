# peglib

A Parsing Expression Grammar library for C++20. Header-only, with packrat
memoization, direct/indirect/mutual left recursion, a `cut`/`commit` operator,
three diagnostic policies (`diag_full`/`diag_single`/`diag_none`), and external
typed or fixed-`value_type` SemanticActions. A grammar is a C++ class, so the
compiler checks it: a misspelled rule, a rule defined twice, a missing start
rule, or an `Actions` backend that cannot reduce a rule are compile errors.

```cpp
#include <peglib.h>

#include <optional>
#include <string>
#include <tuple>
#include <vector>

struct PEG_GRAMMAR(Calc)
{
    RULE(number, long long) { return +tok(digit); };
    RULE(expr) { return number >> *((tok(ch('+')) | tok(ch('-'))) >> number); };
    PEG_START(expr);
};

struct CalcActions
{
    const peg::Context<char>* input;

    struct NumReducer
    {
        using result_type = long long;
        long long operator()(peg::Span, const std::vector<char>& digits) const
        {
            long long n = 0;
            for (char c : digits) n = n * 10 + (c - '0');
            return n;
        }
    };
    struct ExprReducer
    {
        using result_type = long long;
        long long operator()(peg::Span, long long first,
                             std::vector<std::tuple<char, long long>> rest) const
        {
            for (const auto& [op, v] : rest) {
                first = (op == '+') ? first + v : first - v;
            }
            return first;
        }
    };

    NumReducer reducer(Calc::number_tag) const { return {}; }
    ExprReducer reducer(Calc::expr_tag) const { return {}; }
};

std::optional<long long> evaluate(const std::string& input) // "10-2-3" -> 5
{
    peg::Context ctx{input};
    CalcActions actions{&ctx};
    return Calc::parse(ctx, actions);
}
```

There is no name list and no registration: every `RULE` line is a rule, in any
order, and a rule body is ordinary C++ over `>>`, `|`, `*`, `+`, `-`, `!`, `&`,
`n * e`, `commit`, `attempt`, and leaves. Semantic values are computed by an
external `Actions` object after recognition succeeds — never by grammar
`ACT` members, and never during recognition itself.

[yueshi](yueshi/) is a complete Lua 5.4 frontend and runtime in this
repository whose lexer, parser and bytecode compiler all run on this API
(`yueshi/include/lua/lex_grammar.h`, `lex_actions.h`, `parser_grammar.h`,
`parser_actions.h`, `bytecode_backend.h`).

## Contents

- [Writing a grammar](#writing-a-grammar)
- [Entry points and ParseResult](#entry-points-and-parseresult)
- [Typed SemanticActions](#typed-semanticactions)
- [Fixed value_type SemanticActions](#fixed-value_type-semanticactions)
- [Whitespace](#whitespace)
- [Cut, commit and attempt](#cut-commit-and-attempt)
- [Left recursion](#left-recursion)
- [Errors and diagnostic policies](#errors-and-diagnostic-policies)
- [Token streams and match-time matchers](#token-streams-and-match-time-matchers)
- [Inputs, files, user data](#inputs-files-user-data)
- [Capability support table](#capability-support-table)
- [Build and test](#build-and-test)

## Writing a grammar

Use `struct PEG_GRAMMAR(Name) { ... };` (a single-parameter macro expanding to
`Name : ::peg::grammar<Name>`), or write `struct Name : peg::grammar<Name>` by hand:

```cpp
struct PEG_GRAMMAR(Expr)
{
    RULE(num)      { return +digit; };
    RULE(atom)     { return ch('(') >> expr >> ch(')') | num; };
    RULE(term)     { return atom >> *(ch('*') >> atom); };
    RULE(expr)     { return term >> *(ch('+') >> term); };
    PEG_LABEL(expr, "arithmetic expression");
    PEG_START(expr);
};
```

Only four macro forms are provided:

| Macro | Effect |
|---|---|
| `PEG_GRAMMAR(Name)` | Single-argument CRTP base clause (`Name : ::peg::grammar<Name>`) |
| `RULE(name)` / `RULE(name, T)` | Declares tag `name_tag` (`declared`, `name`, `body<G>()`, `has_label<G>()`, `label<G>()`), handle `name`, and `name_body()` |
| `PEG_START(name)` | Marks the default start rule handle |
| `PEG_LABEL(name, text)` | Attaches a display label reported on rule failure |

`RULE(name, T)` may carry types containing commas (`RULE(kv, std::map<std::string, int>)`).
`T` is a **type seed anchor** for typed SemanticActions only; it does not change
recognition or memo keys.

Base-class leaves and factories available bare inside rule bodies:

- Named leaves: `digit`, `xdigit`, `alpha`, `alnum`, `upper`, `lower`, `space`,
  `blank`, `punct`, `any`, `eof`, `eol`, `cut`, `eps`.
- Factories: `pred(f)` (with optional `F::name` label), `ch(v)`, `rng(lo, hi)`,
  `set("abc")`, `lit("if")`, `tok(e)`, `tok_lit("if")`, `tok_is<T, V>` (matches
  token with `token.id == v`), `matcher(f)`, `commit(e)`, `attempt(e)`.
- Also available: namespace-level `peg::cut`, `peg::eps`, `peg::digit`, etc.
  A rule handle `rule` is already an expression; `'x' >> rule` wraps a lone
  character operand next to a peg operand automatically, though `ch('x')` is
  clearer on its own.

Operators: `a >> b` sequence (flattens nested sequences), `a | b` ordered choice
(flattens nested alternatives), `*a` zero or more, `+a` one or more, `-a` optional,
`n * a` exactly `n` times (`n` is `std::size_t`), `!a` negative predicate (quiet),
`&a` positive predicate (not quiet), `commit(a)`, `attempt(a)`. Calling `*`, `+` or
`-` twice is idempotent (`* * a` equals `* a`).

`to_dot()` and `to_dot(rule)` return a Graphviz `digraph` of the rules reachable
from the start (or given) rule. There is no rule-name list, so unreachable rules
are not drawn.

## Entry points and ParseResult

All six entry points live on `peg::grammar<Derived>` and require
`#include <peglib.h>` or `#include <peglib/parse.h>` (`<peglib/parse.h>` is
self-contained and transitively includes `Context`):

```cpp
// Recognition + seal: returns ParseResult<G, Tag, Ctx> (Build=true, sealed table).
auto p1 = G::parse(ctx);             // from PEG_START
auto p2 = G::parse(G::other, ctx);   // from an explicit rule of G

// Recognition + direct reduction from the working table (no seal, no table copy).
auto v1 = G::parse(ctx, actions);            // std::optional<R>, or bool when R is void
auto v2 = G::parse(G::other, ctx, actions);  // same

// Recognition only: Drop semantic body, keeps recognition memo and diagnostic
// summaries during the call. Works for all three diagnostic policies.
bool ok1 = G::recognize(ctx);
bool ok2 = G::recognize(G::other, ctx);
```

- **Partial vs whole match**: `G::parse` and `G::recognize` match the entry rule at
  `ctx.mark()` and succeed on a prefix. To require whole-input consumption, put
  `>> eof` in the grammar or check `ctx.mark() == ctx.input_size()` (for yueshi's
  token streams with a trailing EOS sentinel, check `mark() + 1 >= stream.size()`).
- **No Actions on failure**: if recognition of the rule fails, `G::parse(ctx, actions)`
  returns `std::nullopt` (or `false` for `R = void`) and runs **zero** Reducer/hooks.
  Backtracked speculative branches never run Actions either: Actions only run on
  the accepted path.
- **`ParseResult<G, Tag, Ctx>`**: move-only, default-constructible failure result.
  `explicit operator bool()` is true iff it holds a `match` root. `root()` returns
  an `EntryView` of the root; `view()` returns a `RecognitionView` over all published
  entries; `table()` returns `const RecognitionTable&`. `reduce(actions)` reduces
  the root for that Actions backend and returns `R` directly (not `optional`);
  calling it on a failed/default result throws `std::logic_error`. One sealed
  `ParseResult` can be reduced repeatedly with different Actions. `ParseResult`
  holds an `ActionContext` referencing `ctx`; keep `ctx` alive while calling
  `reduce` (and keep `ctx.user()` resources valid for Actions that use them).
  `reduce` on non-reducible Actions fails a fixed body `static_assert` with
  `"peglib: Actions cannot reduce this rule"`.
- **Illegal entry arguments**: `G::parse(ctx)` without `PEG_START` fails with
  `"peglib: parse(ctx) requires PEG_START in grammar"`; passing a rule handle of
  another grammar to `parse(rule, ...)` or `recognize(rule, ...)` fails with
  `"peglib: rule handle is not a RULE of this grammar"`; a `RULE` body that is not
  a peg expression fails with `"peglib: RULE body must be a peg expression"`.
  These are function-body `static_assert`s rather than `requires` overload
  removal, so write negative tests with actual instantiations, not SFINAE probes.

`peg::grammar<Derived>` has no `NodeType` and no `G::node_type`. `Context` is not
part of grammar types; leaf `tok(...)` values come from the actual `Ctx::value_type`
of the `Context` passed to `parse`/`recognize`.

## Typed SemanticActions

A typed `Actions` object provides `actions.reducer(Tag{})` returning a Reducer
object (or `void` — for example by falling off the end of an `if constexpr`
selector without a final `else` — meaning "no Reducer for this Tag").

The Reducer is called as `reducer(peg::Span rule_span, body_values...)`:

- `peg::Span` is the matched span of the **rule** (in input element units).
- A `tok(e)` leaf yields `Ctx::value_type` (the matched element); `tok_lit` and
  `matcher` yield `peg::Span`; plain character/string leaves (`ch`, `lit`, `digit`,
  `rng`, `set`, ...) yield **no** value (`void`) and are omitted from Reducer
  arguments. Wrap a leaf in `tok(...)` or use `matcher(...)` if its value is needed.
- Inside a `seq`, non-void direct child values are passed positionally (a single
  non-void value is unwrapped, multiple values are passed as separate arguments
  to Reducers — not packed into `std::tuple` at call boundaries).
- `*e`/`+e`/`n*e` of a value-producing child yield `std::vector<T>`; `-e` yields
  `std::optional<T>` (`void` stays `void`).
- `commit(e)` and `attempt(e)` are transparent to values; predicates and `cut`
  yield `void`.
- A rule's body alternation (`a | b`, including `commit(a | b)` / `attempt(a | b)`)
  dispatches on the winning branch and calls **the enclosing rule's own**
  Reducer with that branch's values. Nested `alt` inside a `seq` is a value node
  whose branches must share a common value type.

Example branch-overload Reducer for `start = n | tok_lit("x")` where `n` reduces to `int`:

```cpp
struct StartReducer
{
    using result_type = int; // explicit seed for heterogeneous operators/overloads
    int operator()(peg::Span, int v) const { return v; }
    int operator()(peg::Span, peg::Span) const { return -1; }
};
```

**Branch call modes** (shared by compile-time deduction and runtime reduction):

1. `reduce`: positional `(Span, args...)` call to the rule's Reducer.
2. `separated_list`: for a `item >> *(sep >> item)` body (`sep` valueless, item
   value `Item`) when the positional overload does not fit but a single
   `std::vector<Item>` Reducer call does, the reducer is called **once** with all
   items in one flat `vector<Item>`.
3. `transparent_one`: when there is no matching Reducer and exactly 1 non-void
   argument, that value passes through unchanged (`static_cast<R>`).
4. `transparent_zero`: when there is no matching Reducer and 0 non-void arguments,
   child BodyItems are still consumed and child rules reduced; returns `void`
   if `R` is `void`, or `R{}` if `R` is non-void.
5. Otherwise the branch is non-reducible and `TypedRuleFor` is false.

**Result type seeds and `InferenceData`**: a rule's result type resolves in order:
`RULE(name, T)` `declared` anchor → Reducer static seed (`Reducer::result_type`, or
a single non-template `operator()` with an explicit non-`auto` return type) →
inferred fixed-point map `InferenceData::map` (`lookup_rule`).

- Use `result_type` on Reducers with overloaded or templated `operator()`.
- `peg::ResultOnlyReducer<R>` supplies only a seed (`R`, including `void`) without
  a Reducer call — useful for pure transparent cycles or `transparent_zero`.
- For non-`void` seeds on `transparent_zero`, deduction and runtime both produce
  `R{}`.
- Deduction always runs whole-graph verification (`AllRulesVerified`) over all
  reachable rules from the root, not just the root: a broken or non-reducible
  reachable child makes `TypedRuleFor` false. `TypedRuleFor<G, Tag, Actions, Ctx>`
  and `rule_semantic_value_t<G, Tag, Actions, Ctx>` are public compile-time queries.
  `TypedRuleFor` is strictly false for fixed-`value_type` Actions.

Reducer objects can be stateless (returned by value from `reducer`), reference
`Actions` state, or capture a long-lived pointer / `this` in a lambda. Never capture
locals of `reducer(...)` by reference in a returned closure. `Actions` methods and
Reducer `operator()` should not take `&&`-qualified overloads for the contract.
Move-only results (`std::unique_ptr<T>`, move-only structs) are supported: values
are forwarded as xvalues and evaluated left to right without intermediate
tuples.

## Fixed `value_type` SemanticActions

Fixed Actions define `using value_type = V;` (non-void, default-constructible and
movable) and implement static hooks — no virtual calls:

- `reduce<Tag>(peg::ActionContext&, peg::EntryView, peg::ArgRange<V>)` -> `V`
  (the main rule hook; `value_reduce_fits_v` probes `Tag` support).
- `enter<Tag>(peg::ActionContext&, peg::EntryView)` -> `void` (optional pre-order hook).
- `reduce_custom<Tag>(peg::ActionContext&, peg::EntryCursor&, peg::EntryView)` -> `V`
  (optional custom cursor traversal for selected Tags; must finish with
  `cursor.at_end()` and `cursor.depth() == 1`, checked by the reducer).
- `leaf<E>(peg::ActionContext&, peg::Span)` -> `V` (optional value-leaf hook).
- `make_list(peg::ActionContext&, peg::ArgRange<V>)` and
  `make_optional(peg::ActionContext&, V, bool)` (optional list/optional builders).
- Chain hooks for operator-chain rule shapes (`rec_chain_v<G, Tag>`): `chain_begin<LevelTag>(ActionContext&)`,
  `chain_pre_rhs<LevelTag>(ActionContext&, V acc, const V& op)`,
  `chain_step<LevelTag>(ActionContext&, std::size_t rhs_tok, V acc, V op, V rhs)`
  (or 3-value `chain_step(ActionContext&, acc, op, rhs)`), and
  `chain_finish<LevelTag>(ActionContext&, V acc)`.

`peg::ActionContext` type-erases the input `Context` without virtual calls; hooks
recover the concrete input with `actx.input<Ctx>()` or slice strings via
`actx.slice(sp)` when supported. `peg::ArgRange<V>` is a non-owning span valid only
during the hook. Custom rules can use `peg::reduce_cursor_child<G, Tag, Ctx, Actions>(cursor)`
and `peg::reduce_entry_value<G, Tag, Ctx, Actions>(cursor, child_view)` to reduce
children through the active reducer.

Values live in a reusable `ReductionArena<V>`: arguments live on an arena stack
and are popped (in reverse construction order on both normal exit and exceptions)
after `reduce` returns. Default dispatch precedence per rule is `enter` →
`reduce_custom` (if provided for `Tag`) → chain hooks (if chain rule with chain
hooks) → default body argument packing + `reduce`. `G::parse(ctx, fixed_actions)`
and `ParseResult::reduce(fixed_actions)` work with fixed Actions just like typed
Actions, returning `std::optional<V>` / `V` (never `bool`, since `value_type` is non-void).

## Whitespace

`PEG_SKIPPER` and `lexeme` are **not supported** and have been removed. Write an
explicit grammar rule (for example `ws`) and place it where whitespace belongs:

```cpp
struct PEG_GRAMMAR(Names)
{
    RULE(ws)    { return *blank; };
    RULE(word)  { return alpha >> *alnum; };
    RULE(list)  { return ws >> word >> *(ws >> ch(',') >> ws >> word) >> ws >> eof; };
    PEG_START(list);
};
```

A `ws` rule with a void body and no Reducer reduces via `transparent_zero` (so it
contributes no arguments to enclosing Reducers while its repetition items are
fully consumed), or give it a `Token`/`StreamToken` anchor to produce `R{}` and
filter sentinel values in a parent Reducer (as yueshi's lexer does).

## Cut, commit and attempt

`cut` is legal **only lexically inside `commit(...)`** without crossing repetition,
optional, predicates, `attempt` or a rule boundary; violating this fails
compilation with `"peglib: cut must be inside commit(...)"`.

- `commit(e)` opens a cut scope. Inside it, reaching `cut` arms that scope.
  If a subsequent failure inside the same scope (without an intervening
  `attempt`) encounters an armed cut, the failure becomes `MatchStatus::abort`
  and cannot backtrack out of the commit scope.
- A `commit` scope that fails without reaching `cut` fails ordinarily (`fail`) and
  its enclosing choice may try other branches. This differs from parsers where
  `commit(e)` commits merely on branch failure — use `cut` to commit.
- `attempt(e)` runs `e` in an attempt scope: any `abort` from `e` is downgraded to
  ordinary `fail` so the caller can backtrack. `attempt` does not silence
  diagnostics. `!e` silences leaf diagnostics inside it (`quiet_failures`).

## Left recursion

Direct, indirect and mutual left recursion are supported on the default packrat
engine and with `G::recognize`, `G::parse`, `ParseResult::reduce` and both typed
and fixed Actions. Write recursive branches **before** base branches so seed-grow
can grow (`e = (e >> ch('-') >> num) | num`):

```cpp
struct PEG_GRAMMAR(LrExpr)
{
    RULE(num)  { return tok(digit); };
    RULE(expr) { return expr >> ch('-') >> num | num; };
    PEG_START(expr);
};
// With a typed Reducer mapping `num` -> int and `expr` branch `(a, b)` -> a - b:
// "10-2-3" reduces to 5 (left associative: (10-2)-3).
```

Grammar ordered choice still applies between distinct branch shapes: PEG's
precedence-unaware left recursion cannot turn `expr = expr '+' expr` with mixed
operators into a precedence parser. Use an explicit precedence ladder (as
`yueshi`'s `LuaParser` does) or distinct branch shapes that naturally grow
longest-first.

How it works (versioned Warth seed/grow):

- Each published `RecognitionEntry` is immutable after its `evaluating → match/fail/abort`
  transition (28-byte header, 16-byte `BodyItem`, unchanged).
- The memo bucket chain always points to the **current best** version for
  `(rule, source_begin)`. Growth rounds create candidate entries via
  `open_lr_candidate` that are **not linked into memo** until a strictly longer
  `match` atomically replaces the old best in the bucket chain
  (`MemoBuckets::replace` / `RecognitionTable::replace_memo`, no allocation and
  `m_size` unchanged). Failed or shorter rounds leave the previous `best` intact.
- `EntryFlags` are `none`, `status_mask` (`0x03`), `memo_linked` (`0x04`), `lr_seed`
  (`0x08`, protects the active head's current memo answer from sibling/floor
  invalidation), and `lr_reentered` (`0x10`, marks first-round reentry). Only
  `status_mask` survives `seal`.
- Replaced-out old versions stay in `m_entries` with their original status, span
  and body slice untouched. Any `child` BodyItem referencing them still points to
  a valid entry (the graph is strictly a DAG of older versions). `seal` copies
  whichever versions are reachable from the accepted root; unreachable speculative
  versions are dropped.
- Sibling invalidation uses persistent per-position round thresholds plus lazy
  unlink on lookup and **survivor re-stamping** (`refresh_entry_round` on final
  best / `end_lr_head` / `replace_memo`), so nested heads sharing a `start_pos`
  do not evict each other's current answers. Pure non-LR parses (or LR rules that
  never reenter) allocate none of the LR invalidation map/vectors.
- Active LR head `start_pos` values (`m_lr_head_starts`, O(nested active heads))
  clamp `lowest_reach()` so memo sweeps and `FileSource::release_before` never
  release pages an active head still needs to re-read.
- Actions only run on the **final accepted path**, never per speculative growth
  round, and in strict left-to-right post-order.
- Depth: recognition (`G::recognize`/`recognize_into_table`) and `seal` are
  non-recursive on body graphs, and entry chains can be walked iteratively for
  very long inputs (tested at 5,000 terms). Typed/fixed `reduce` recursion depth
  follows the left-nesting depth of the parse (like recursive fold); keep
  `reduce` chains moderate (e.g. 150–200 on default 1 MB MSVC stacks) or reduce
  long chains explicitly. Iterative post-order reduction of extreme LR chains
  is a documented follow-up optimization, not a representation change.

## Errors and diagnostic policies

`peg::Context<CharT, UserData = void, Diag = peg::diag_full>` supports three
diagnostic policies via its `Diag` parameter:

| Policy | Behavior |
|---|---|
| `peg::diag_full` (default) | Records the complete set of expectations at the furthest failure position |
| `peg::diag_single` | Records one expectation at the furthest failure position |
| `peg::diag_none` | No expectation recording or summary allocations; control flow identical |

All six entry points work with all three policies. After `G::recognize(ctx)` or
`G::parse(...)` (or `recognize_into_table`) returns `false`:

```cpp
peg::Context ctx{input};
if (!Calc::recognize(ctx)) {
    if (auto d = ctx.take_error()) {       // std::optional<peg::Diagnostic>
        std::size_t pos = d->position();   // furthest failure element offset
        const auto& items = d->expected(); // ExpectedSet (iterable of ExpectedItem)
        // Diagnostic::format is defined by peglib/diagnostic_format.h (via file.h / peglib.h):
        peg::SourceMap map{std::string_view{input}};
        std::string message = d->format(map, "input");
    }
}
```

- `Context` also exposes `has_error()`, `expected()`, `furthest_failure_pos()`,
  `record_failure` / `record_failure_lazy` (internal/public expectation helpers).
  `take_error()` returns `std::optional<peg::Diagnostic>` and resets the current
  report fields (`has_error()` becomes false). `begin_parse()` resets report
  fields and quiet state and is called automatically at the start of recognition.
- Leaf expectations follow the input element type: character leaves render
  escaped (`'a'`, `'\n'`, `'\\U00004E2D'`), sets/ranges render `'a'..'z'` or
  comma-joined characters, `lit` renders quoted strings, `tok_is` renders
  `<name>` (`<token>` by default or its explicit `name`), `any` renders
  `<any element>`, `pred` uses `F::name` if present else `<terminal>`.
  Non-integral elements render via ADL `to_display(const T&)` (`to_display_cpo`)
  in angle brackets unless the hook returns `<token>`. `matcher` failure itself
  adds no expectation; a failing enclosing rule adds `RuleLabel` (from
  `PEG_LABEL`) or `RuleName` at its start position.
- Positive predicate `&e` records inner failures; `!e` is quiet inside.
  `PEG_LABEL` replaces the rule's own `RuleName` with `ExpectedKind::RuleLabel`.
- Per-entry diagnostic summaries are published and replayed on memo hits
  (`Context::rec_*` methods). `diag_full`/`diag_single` recognition uses ordered
  branch evaluation (no FIRST-branch pruning/factoring) so failure summaries
  match sequential PEG branch evaluation; `diag_none` uses `FIRST`/choice tables
  and prefix factoring for speed. For non-LR rules `diag_full`/`diag_single`
  match sequential expectations at the furthest position, and `diag_single`
  reports one item at that position.
- Throwing parse errors from the engine is not part of the contract: `peg::ParseError` remains a
  public value exception class (`position()`, `expected()`, `to_diagnostic()`,
  `what()`) that applications may throw/catch themselves.

`PEG_RECOVER` / recovery (`take_diagnostics`, recovery specs) are **not supported**
and have been removed.

## Token streams and match-time matchers

For token input, pass a `std::vector<Token>&` (or `std::vector<T>` lvalue) to
`Context` via CTAD or explicit template args:

```cpp
struct Tok { int id; int val; };
peg::tok_is<Tok, int> is_num{1, "a number"};   // matches by t.id == 1, label "a number"
// Rule body: peg::tok(is_num) yields the whole Tok value (Ctx::value_type) to Reducers.
```

`matcher(f)` is the match-time escape hatch for things PEG syntax cannot express
(e.g. Lua long-bracket strings or balanced delimiters). `f(ctx, sp)` returns
`std::optional<peg::Span>`: `nullopt` rejects (without recording its own leaf
expectation) and any returned span must satisfy `start == sp.start` and
`start <= end <= input_size()` (invalid spans throw `std::logic_error`).
A `matcher` leaf produces a `peg::Span` value for typed Reducers and `FixedProduces`.

## Inputs, files, user data

`peg::Context` holds a non-owning view of contiguous input (`Range&` lvalue of
matching `CharT`: `std::string`, `std::string_view`, `std::vector<char>`,
`std::u32string`, array), or takes ownership of a paged `FileSource` rvalue:

- `Context(Range& r)` / `Context(Range& r, U user)` — never from an rvalue range
  (`Context(Range&&) = delete`). CTAD is supported.
- `ctx.user()` returns `UserData&` (`static_assert` if `UserData` is `void`).
- `from_file<CharT, PageSize>(path)` and `from_file<CharT, PageSize>(path, user)`
  return `Context<CharT>` / `Context<CharT, U>` over a `FileSource`. Page-size
  template argument defaults to 4096 elements.
- `ctx.at(i)`, `ctx.current()`, `ctx.next()`, `ctx.reset(pos)`, `ctx.mark()`,
  `ctx.ended()`, `ctx.input_size()`, `ctx.slice(sp)` (integral `CharT`),
  `ctx.contiguous_data()` (`nullptr` for paged file input), `ctx.input()`.
- On paged input, cuts and amortized memo sweeps call `release_before(floor)`
  (via `Context::rec_release_before`) to drop pages strictly below the rewind
  floor. Evicted pages are transparently re-read from disk on subsequent `at()`
  or `slice()` access — including during later `ParseResult::reduce` value reads.

`peg::grammar` grammars can also be entered at a non-zero `ctx.mark()`; on
recognition failure `ctx` rewinds to the starting position of the call, and on
exception `recognize_into_table` resets the whole working table (`table.clear()`),
clears per-entry summaries and furthest-failure report fields, resets position
to `start_pos`, and rethrows so the same `Context` and `RecognitionTable` can be
reused. Exception-unwinding rule frames and LR heads also clear their `lr_seed`/
`lr_reentered` flags (without re-stamping an unfinished best's round), so
`invariants_hold()` also holds when callers catch locally around
`detail::rec::recognize_rule` and reuse the non-empty table.

## Capability support table

| Capability | Status |
|---|---|
| Default packrat (`MemoBuckets` + `RecognitionEntry`, 28 B entry / 16 B item) | Supported |
| Direct / indirect / mutual left recursion (versioned Warth seed/grow) | Supported |
| `commit` / `attempt` / `cut` (cut only inside `commit`) | Supported |
| `diag_full` / `diag_single` / `diag_none` | Supported |
| `PEG_LABEL` and `Context::take_error()` | Supported |
| Contiguous memory, token sequences, `FileSource` paging & `release_before` | Supported |
| Typed `actions.reducer(Tag{})` and fixed `value_type` Actions | Supported |
| `ParseResult` multi-consumer reduce and `seal` DAG publication | Supported |
| `to_dot()`, `SourceMap`, `Diagnostic::format`, `FileSource` / `from_file` | Kept |
| `PEG_SKIPPER` / `lexeme` automatic skipping; `PEG_RECOVER` / `take_diagnostics` | **Not supported (removed)** |
| `ACT` / `parse_tree` / `parse_ast*` / `parse_direct` / `recognize_*_capture` / `parse_string` / `parse_recognition` / `recognition_grammar` / `core.h` | **Removed in R3** |
| `transaction` / `AstUndo` experimental components | **Removed in R3** |
| Benchmarks (`PEGLIB_BUILD_BENCHMARKS` target block) | Removed in R3; rebuilt in R4 |

## Build and test

CMake options:

- `PEGLIB_BUILD_TESTS` (`ON` when peglib is top-level)
- `PEGLIB_BUILD_YUESHI` (`ON` when peglib is top-level)
- `PEGLIB_BUILD_BENCHMARKS` (accepted placeholder; legacy drivers removed, R4 rebuilds)
- `PEGLIB_ENABLE_CLANG_TIDY` (`ON` configures `peglib_tidy_check` with `clang-tidy`)

Typical MSVC verification:

```powershell
cmake -S . -B build-r3-msvc -G "Visual Studio 18 2026" -A x64 -DCMAKE_CONFIGURATION_TYPES=Release -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON
cmake --build build-r3-msvc --config Release
ctest --test-dir build-r3-msvc -C Release --output-on-failure
```

Design and implementation records:

- [`docs/DESIGN.md`](docs/DESIGN.md) — R3 architecture and public API design
- [`docs/plan/RECOGNITION_TABLE.md`](docs/plan/RECOGNITION_TABLE.md) — RecognitionTable
  detailed design, §16 R3 implementation record, and R0–R2 historical baselines
