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
external `Actions` object after recognition succeeds — never during
recognition itself.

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

`Context` is not part of grammar types; leaf `tok(...)` values come from the actual
`Ctx::value_type` of the `Context` passed to `parse`/`recognize`.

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

1. `reduce`: positional `RuleReducerInvocable` `(Span, args...)` call to the rule's
   Reducer (when invocable, this mode wins; it does not silently fall through to
   a transparent mode if its result type fails later checks).
2. `separated_list`: for a `item >> *(sep >> item)` body (`sep` valueless, item
   value `Item`) when the positional overload is not invocable but a single
   `std::vector<Item>` Reducer call is, the reducer is called **once** with all
   items in one flat `vector<Item>` (again, wins over transparent fallbacks).
3. `transparent_one`: when neither Reducer call is invocable and there is exactly
   1 non-void argument, the value is passed through `static_cast<R>` (or discarded
   when `R` is `void`).
4. `transparent_zero`: when there are 0 non-void arguments, child BodyItems and
   inner rules are still consumed and reduced; returns `void` if `R` is `void`,
   or `R{}` if `R` is non-void.
5. `invalid`: none of the above.

**Result type seeds and `InferenceData`**: a rule's result type `R` resolves in
order: `RULE(name, T)` non-void `declared` anchor → Reducer static seed
(`Reducer::result_type`, or a single non-template `operator()` with an explicit
non-`auto` return type; `R` may be `void`) → inferred fixed-point map
`InferenceData::map` (`lookup_rule`). Anchors and seeds never enter `Map`.

- Use `result_type` on Reducers with overloaded or templated or `auto`-returning
  `operator()`. Without `result_type`, a single non-template `operator()` must
  declare an explicit non-`auto` return type (lambdas write `-> R`), because
  taking `&Red::operator()` on an `auto` return instantiates its body early.
- `peg::ResultOnlyReducer<R>` supplies only a seed (`R`, including `void`) without
  an `operator()` call — useful for pure transparent cycles or `transparent_zero`.
  Its selector is not executed at runtime on transparent branches.
- Verification of a chosen branch mode against resolved `R` is mode-specific:
  - **Anchored rules** (`RULE(name, T)` with non-`void` `T`): every branch of the
    rule must be runtime-compatible with `R` (`branch_reduces_to_r`) — `reduce`
    and `separated_list` check `static_cast<R>` on the Reducer call result,
    `transparent_one` checks `static_cast<R>(arg)` (or discard for `void` `R`),
    and `transparent_zero` checks `R{}` well-formedness. Thus anchors accept
    conversions such as an `int`-returning Reducer for `RULE(n, long long)` via
    `static_cast`, and reject non-convertible bodies cleanly.
  - **Non-anchor seeded rules with non-`void` `SeedR` and Map-inferred rules**:
    branches are first checked with exact `AllBranchesMatch` result types
    (`branch_outcome` uses the Reducer's `remove_cvref_t` raw return type for
    `reduce`/`separated_list`, the argument type for `transparent_one`, and the
    non-void seed type or `void` for `transparent_zero`), and must also satisfy
    `branch_reduces_to_r` (which adds `R{}` well-formedness for
    `transparent_zero`). Non-`void` Reducer seed types therefore do not silently
    coerce a differing raw return type.
  - **`void`-seeded rules** (`result_type = void` or `ResultOnlyReducer<void>`;
    `void` is the unanchored sentinel and cannot be a `RULE(name, T)` anchor):
    checked only by `branch_reduces_to_r` (which rejects `invalid` mode), because
    runtime reduction with `R = void` discards branch results/arguments in every
    branch mode.
- Verification (`InferenceData::ok` → `AllRulesVerified`) covers **all reachable
  rules from the root, including anchored rules**, not just the root. `TypedRuleFor<G,
  Tag, Actions, Ctx>` and `rule_semantic_value_t<G, Tag, Actions, Ctx>` are public
  compile-time queries; `TypedRuleFor` is strictly false for fixed-`value_type`
  Actions. Public `G::parse` and `ParseResult::reduce` enforce reducibility with
  the fixed function-body `static_assert` (`"peglib: Actions cannot reduce this rule"`).
- Verification only checks the **selected** call mode of each branch: an
  `operator()` overload never chosen by any branch is not type-checked, and a
  branch that falls back to a transparent mode does not invoke its Reducer.

Reducer objects can be stateless (returned by value from `reducer`), reference
`Actions` state, or capture a long-lived pointer / `this` in a lambda. Never capture
locals of `reducer(...)` by reference in a returned closure. `Actions` methods and
Reducer `operator()` should not take `&&`-qualified overloads for the contract.
Move-only results (`std::unique_ptr<T>`, move-only structs) are supported: values
are forwarded as xvalues and evaluated left to right without intermediate
tuples.

## Fixed `value_type` SemanticActions

Fixed Actions define `using value_type = V;` and implement statically dispatched
member template hooks (no virtual calls; they are ordinary member functions, not
C++ `static` functions). The `FixedValueActions` concept itself requires only a
non-`void` `value_type`. Values stored in the arena must be movable; paths that
fall back to `V{}` (such as default-less `reduce` on a non-single argument or
default-less `make_optional`) require `V` to be default-constructible when used:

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

Whitespace is written explicitly as an ordinary grammar rule (for example `ws`)
and placed where whitespace belongs:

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
  follows the left-nesting depth of the parse (like recursive AST reduction); keep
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

All six entry points work with all three policies. After `G::recognize(...)`
returns `false` (or a `G::parse(...)` overload reports failure):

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

Error reporting is a single furthest-failure diagnostic per parse (or one
expectation under `diag_single`); applications that need multi-error recovery can
segment input and retry explicitly.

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
| `to_dot()`, `SourceMap`, `Diagnostic::format`, `FileSource` / `from_file` | Supported |
| Whitespace placement | Explicit `ws` rules in the grammar (no implicit skipper) |
| Error reporting | Furthest-failure expectations with `PEG_LABEL` and `take_error()` (no built-in multi-error recovery) |
| Benchmarks | Rebuilt on the new API in R4; `PEGLIB_BUILD_BENCHMARKS` is currently an empty OFF placeholder |

For migrating pre-R3 grammars, `ACT` grammars, old headers and yueshi parser
calls, see the mapping table in [CHANGELOG.md](CHANGELOG.md#migration-from-pre-r3).

## Build and test

The library itself is header-only (`peglib` / `peglib::peglib` `INTERFACE` target,
C++20). CMake options:

| Option | Default | Effect |
|---|---|---|
| `PEGLIB_BUILD_TESTS` | `ON` top-level, `OFF` as subproject | Build peglib's own tests under `test/` (never pulls in yueshi when `PEGLIB_BUILD_YUESHI=OFF`) |
| `PEGLIB_BUILD_YUESHI` | `ON` top-level, `OFF` as subproject | Build all of yueshi (`yueshi_frontend` object library, runtime, `yueshi` and `yueshic` CLIs, and—when `YUESHI_BUILD_TESTS` is ON—yueshi's tests) |
| `YUESHI_BUILD_TESTS` | `${PEGLIB_BUILD_TESTS}` | Build yueshi's tests; only effective when `PEGLIB_BUILD_YUESHI=ON`. Setting `PEGLIB_BUILD_TESTS=OFF` disables all tests by default unless `YUESHI_BUILD_TESTS=ON` is passed explicitly |
| `PEGLIB_BUILD_LUA_EXAMPLES` | `ON` top-level, `OFF` as subproject | Build `peglib_lua_test` (used only when `PEGLIB_BUILD_TESTS=ON`) |
| `PEGLIB_BUILD_BENCHMARKS` | `OFF` | Reserved placeholder for R4; currently builds **no** targets even when `ON` (`third_party/lua-5.4.8` is kept for R4's official-reference benchmark) |
| `PEGLIB_ENABLE_CLANG_TIDY` | `OFF` | GNU/Clang toolchains only (configure-time error on MSVC `cl`); creates `EXCLUDE_FROM_ALL` target `peglib_tidy_check` analyzed with clang-tidy |
| `PEGLIB_ENABLE_SANITIZERS` | `OFF` | Add `-fsanitize=address,undefined -fno-omit-frame-pointer` (GNU/Clang only) |
| `PEGLIB_COVERAGE` | `OFF` | Add `--coverage -O0 -g` (GNU/Clang only) |

In a full top-level build (`PEGLIB_BUILD_TESTS=ON`, `PEGLIB_BUILD_YUESHI=ON`,
default `YUESHI_BUILD_TESTS`), CTest registers **64 tests**: 7 peglib and 36 yueshi
doctest executables (43 total), 18 `compile_fail` negative compile tests, and 3
CMake build checks (`warnings_are_errors`, `configure_is_clean`, `as_subproject`).
The `compile_fail` tests and `warnings_are_errors` share CTest `RESOURCE_LOCK
peglib_build_tree` rather than `RUN_SERIAL`, so with `ctest --parallel N` they
never build the same tree at the same time but also do not block other tests.

Canonical commands (these are the single maintained build/test command block;
other docs link here):

```sh
# Linux / Unix Makefiles or Ninja (GCC or Clang): pass -DCMAKE_BUILD_TYPE here
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON
cmake --build build --parallel 3
ctest --test-dir build --output-on-failure
```

```powershell
# Windows Visual Studio (multi-config generator): do not pass CMAKE_BUILD_TYPE
cmake -S . -B build-msvc -G "Visual Studio 18 2026" -A x64 `
  -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON
cmake --build build-msvc --config Release --parallel 4
ctest --test-dir build-msvc -C Release --output-on-failure

# Parallel local run (compile-fail MSBuild builds stay mutually locked)
ctest --test-dir build-msvc -C Release --parallel 2 --output-on-failure
```

clang-tidy on a GNU/Clang toolchain (Linux example):

```sh
cmake -S . -B build-tidy -DCMAKE_BUILD_TYPE=Debug \
  -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=OFF \
  -DPEGLIB_ENABLE_CLANG_TIDY=ON -DCLANG_TIDY_EXE=clang-tidy-22
cmake --build build-tidy --target peglib_tidy_check -j 2
```

Developer compile-measurement helpers (optional; neither is in default CMake
targets or CTest):

- `test/perf/compile_scale.ps1`: Windows/MSVC script that runs `vcvars64` once and
  compiles standalone probe TUs (`test/perf/compile_scale_probe.cpp` with
  `COMPILE_SCALE_PROBE_MODE` = 1 typed, 2 value_type, 3 reuse, 4 anchored DAG, 5
  unanchored DAG, plus `test/perf/compile_scale_yueshi_probe.cpp` for yueshi's full
  grammar unless `-SkipYueshi`) directly with `cl.exe /W4 /WX` **without**
  `/bigobj`. Reports wall time, peak working set and `.obj` size to JSON/CSV in
  `-OutDir` (default `build-compile-scale`). Example:
  `powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/compile_scale.ps1 -Samples 1`.
- `test/perf/compile_time.cmake`: cross-platform CMake scratch-project cold
  compile timing for representative grammar/example/yueshi TUs:
  `cmake -DBUILD_DIR=build-compile-time -P test/perf/compile_time.cmake` (results
  written to `compile_time_samples.txt` inside `BUILD_DIR`).

Current documentation:

- [`docs/DESIGN.md`](docs/DESIGN.md) — normative architecture and SemanticActions contract
- [`CHANGELOG.md`](CHANGELOG.md) — net changes under `[Unreleased]` and pre-R3 migration table
- [`TODO.md`](TODO.md) — open items and ruled-out directions
- [`yueshi/README.md`](yueshi/README.md) and [`yueshi/TODO.md`](yueshi/TODO.md) — the bundled Lua 5.4 frontend/runtime
- [`yueshi/docs/BYTECODE_ISA.md`](yueshi/docs/BYTECODE_ISA.md) — yueshi bytecode ISA specification
- [`docs/archive/README.md`](docs/archive/README.md) — historical pre-R3 and R0–R3 snapshots (non-normative)
