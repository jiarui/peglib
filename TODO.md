# peglib TODO

peglib is a **generic** header-only C++20 PEG library. A grammar is a C++ class
(`struct PEG_GRAMMAR(Name) { RULE(r) { return body; }; ... };`) deriving from
`peg::grammar<Name>`; recognition produces a `RecognitionTable` and semantics run
afterwards through external SemanticActions. The current contract is specified in
[docs/DESIGN.md](docs/DESIGN.md) and
[docs/plan/RECOGNITION_TABLE.md](docs/plan/RECOGNITION_TABLE.md) (§1–§10 and §16).

Application-specific work lives in consumer projects or in this repository:
[yueshi](yueshi/) is the Lua 5.4 frontend, a real-world grammar built on
peglib.

## Done

- R3 RecognitionTable architecture is the sole engine: four macros
  (`PEG_GRAMMAR(Name)` single-argument, `RULE(name)`/`RULE(name, T)`, `PEG_START`,
  `PEG_LABEL`), four `G::parse` overloads, two `G::recognize` overloads and
  move-only `ParseResult` (`table()`/`root()`/`view()`, multi-consumer `reduce`).
- External SemanticActions without `ACT`: typed `actions.reducer(Tag{})(Span, ...)`
  with static result seeds (`result_type`, explicit non-`auto` `operator()` return
  type, or `peg::ResultOnlyReducer<R>`) and fixed `value_type` hooks
  (`enter`/`reduce`/`reduce_custom`/`leaf`/`make_list`/`make_optional`/chain hooks)
  over `ReductionArena<V>`.
- Default packrat with `RecognitionEntry` (28 B, carries both key and answer) and
  `MemoBuckets` (`EntryRef` chains only); memo key is `(rule, source_begin)`.
  Versioned Warth left recursion (direct, indirect and mutual) grows by publishing
  immutable version entries and swapping the current best into its bucket slot via
  `MemoBuckets::replace`, with lazy sibling-threshold invalidation and survivor
  round re-stamping.
- `cut` (inside `commit(...)` only), `attempt`, `commit`, amortized memo link sweep
  below floor, and paged `FileSource` input with `release_before` (including active
  LR head start clamping of `lowest_reach`).
- Three diagnostic policies `diag_full`, `diag_single`, `diag_none` on
  `peg::Context<CharT, UserData, Diag>` with `PEG_LABEL` and one-shot
  `Context::take_error()`; `SourceMap` and `Diagnostic::format`.
- Removal of legacy engines and experiments: `ACT`, `PEG_SKIPPER`/`lexeme`,
  `PEG_RECOVER`, `SkipMode`, `TreeNode`, old `parse_*` entries,
  `recognition_grammar`/`parse_recognition`, `transaction`/`AstUndo`, `ConsumingFold`,
  `VerboseContext`, `Context::memo_limit`/`memo_count`, and the seven old headers
  (`core.h`, `capture.h`, `capture_fold.h`, `direct.h`, `fold.h`, `semantic_fold.h`,
  `transaction.h`).
- yueshi's production lexer, AST parser and bytecode compiler run directly on the
  new public API (`BasicLuaLexerActions`, `BasicLuaAstActions`, `BytecodeBackend`).
- `"Must not compile"` tests in `test/compile_fail/` assert fixed body
  `static_assert` messages (14 cases).

## Open

1. **Unreachable rules are not checked**, and `to_dot()` draws only what is
   reachable from the start rule (or the explicitly passed rule): without a name
   list the library does not know the other rules exist. An optional list macro
   would serve introspection alone.
2. **Memo layout and static memo elision (R5)**. Memo buckets now store `EntryRef`
   heads into flat `RecognitionEntry` storage, removing per-position hash-map nodes.
   Further gains to evaluate after the R4 baseline exist: `MemoBuckets` bucket array
   sizing/hash mix, statically eliding memo for rules proven never to be revisited,
   and no-memo comparison modes. Each needs paired measurements, not assumptions.
3. **Deep nesting needs C++ stack.** The recognizer and the typed/fixed reducers
   recurse on the C++ stack (left-recursive chains grow iteratively during
   recognition, but their left-child entry chain is reduced recursively). Older
   measurements on the pre-R3 engine (`test/perf/BASELINE.md`, historical snapshot)
   showed only a few thousand nesting levels fit in an 8 MB stack under sanitizers
   and far fewer on a default 1 MB MSVC stack; R4 must re-measure frame costs on
   the new engine. Today's answers are a bigger stack (`/STACK` on MSVC, or a thread
   with one) and repetitions instead of right recursion where the grammar allows.
   Explicit post-order reduction of very long LR chains (where recognition/seal
   handle 5,000+ terms iteratively) is a possible targeted improvement.
4. **Rebuild benchmarks on the new API (R4).** R3 removed all pre-R3 benchmark
   drivers (`bench.cpp`, `frontend_*`, `official_lua_bench`, direct/transaction
   benches) because they targeted deleted executors. R4 should rebuild quick/full
   harnesses separating recognition (memo hit/miss, entry/body writes), `seal` and
   Actions (typed AST / fixed-V bytecode), covering success/failure, revisit-heavy
   backtracking, live/retained memory and compile scale, before setting time gates.
5. **CI and compiler coverage.** CI runs GCC 15, Clang 22 and MSVC v145 in Debug
   and Release, GCC 15 ASan+UBSan, `clang-format` + header ASCII check, `clang-tidy`
   22 (`peglib_tidy_check` TU) and `gcovr` line coverage >= 80%. Local development
   on Windows covers MSVC builds and `clang-format`/`clang-tidy` 22.1.3; GCC-only
   warnings (e.g. `-Wmaybe-uninitialized` from codegen) and libstdc++/libc++ header
   differences rely on CI. A future cleanup may evaluate running clang-tidy on
   additional dedicated TUs (currently one TU is used to avoid doctest macro
   false positives under `bugprone-unchecked-optional-access`).
6. **Lazy LR invalidation lookup cost on memo hits (R4/R5).** Once an LR head
   calls `note_invalidation`, `m_entry_round` (`vector<uint32_t>`, 4 B per entry)
   and `m_invalidated_from` (`unordered_map<uint32_t, uint32_t>`) materialize and
   `m_min_invalidated_pos` only decreases. All three `note_invalidation` call sites
   pass the LR head start `pos`, so the map's keys are exclusively LR head start
   positions (usually few distinct keys), yet `stale_memo_entry` runs
   `m_invalidated_from->find(e.source_begin)` on every memo hit at
   `position >= m_min_invalidated_pos` (in a mixed LR-head + non-LR-tail grammar, a
   head growing at position 0 disables the min-position early-out for the whole
   rest of the input, adding an `unordered_map` hash lookup per memo hit).
   Pre-filter positions before touching the map (e.g. an allocation-free `uint64_t`
   Bloom mask member with no false negatives, falling back to map `find` only on
   positive, or a tiny sorted key cache for small key sets) and measure on paired
   mixed-LR benchmarks in R4/R5. `m_entry_round` materialization itself is inherent
   to the current round-tag design. yueshi's Lua grammar currently has no LR rules,
   so this only affects user grammars that combine LR with non-LR backtracking.

## Ruled out

- **Tracer callbacks, hit counters, per-rule timing.** The furthest-failure
  diagnostic, `EntryView` inspection on a sealed table and a system profiler each
  do the job better.
- **A bytecode VM for grammar recognition.** Every semantic change would be made
  twice; packrat `RecognitionTable` already bounds backtracking.
- **A textual grammar format with a runtime compiler.** Superseded: rules are
  C++ types and the compiler checks them.
- **An `atomic()` sugar that hides a cut.** A cut is a commitment the reader of
  the grammar must see; explicit `commit`/`attempt` compose and stay visible.
- **Parameterized rules as grammar macros.** Ordinary C++ already has them: a
  `static constexpr` function or function template over an expression
  (`list(item, sep)`).
- **Captures and backreferences.** No consumer has asked; they would need a
  stack on the Context with backtracking discipline of its own.
- **Automatic whitespace skipping and built-in error recovery.** Removed in R3
  (`PEG_SKIPPER`/`lexeme`, `PEG_RECOVER`): explicit `ws` rules and
  `PEG_LABEL`/`take_error()` cover the supported use cases without extra memo
  dimensions or speculative recovery state.

## Ideas, not scheduled

- A nesting-depth limit for untrusted input. Input nested deeper than the C++
  stack takes is a crash, not a diagnostic (Open 3). A counter the grammar could
  read from a `pred` or a `matcher`, and fail on, would turn it into a parse error
  at a depth of the grammar's choosing.
- Unicode: UTF-8 decoding leaves and a codepoint-aware `any`. Today a
  `char32_t` input works when the caller decodes.
- A precedence operator, so that a ladder of operator levels is one
  declaration. yueshi's `YS_BIN_LEFT` macro is the proof of concept.
- A `peglint` command line: check a grammar, dump its rule graph (`to_dot`) or
  sealed `RecognitionTable` structure, and time a parse.
