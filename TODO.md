# peglib TODO

peglib is a header-only C++20 PEG library whose sole recognition engine produces a
`RecognitionTable`; semantics run afterwards through external typed or fixed-`value_type`
SemanticActions. The normative architecture contract lives in
[docs/DESIGN.md](docs/DESIGN.md), user usage and build/test commands in
[README.md](README.md), and the net change / migration guide in
[CHANGELOG.md](CHANGELOG.md). Completed R0–R3 items are not repeated here.

## Open

1. **Unreachable rules are not checked, and `to_dot()` draws only reachable rules.**
   Without a name list the library only knows rules reachable from `PEG_START` (or the
   explicitly passed rule). An optional list macro would serve introspection alone.
2. **Memo layout, static memo elision, and Entry footprint (R5).** `MemoBuckets` store
   `EntryRef` chain heads into flat `RecognitionEntry` storage. Candidates to evaluate
   **each independently with paired A/B runs against R4 baselines** (master plan
   [§9 item 6](docs/plan/wolverine-lightray-big-barda.md)): bucket array sizing/hash
   mix, statically eliding memo for rules proven never revisited, a no-memo comparison
   mode, Drop (`G::recognize`) vs Eager/Build output trade-offs, Entry physical
   compaction (e.g. evaluating a 24 B `RecognitionEntry` header — today fixed at 28 B
   by `DESIGN.md` §5 — or narrower flags/offsets with explicit overflow policy, never
   silent truncation), and **amortized chunked mark/sweep block reclamation** during
   recognition (roots: active scratch frames, evaluating/LR frames, and still-pinned
   memo entries; free only whole unreferenced blocks; enable only if R4 peak-memory
   data justifies it). Any capacity-cap eviction that still allows re-visiting evicted
   answers **must explicitly forgo the strict linear-time guarantee**.
3. **Deep nesting and long left-recursive chains need C++ stack during `reduce`.**
   Recognition and `seal` are non-recursive over entry graphs, but typed/fixed `reduce`
   recurses along left-recursive `child` chains (and nested bodies recurse during
   reduction). Today's mitigations are explicit `ws`/loops over right recursion where
   possible, a larger stack (`/STACK` on MSVC or a thread with a larger stack), and
   moderate reduction chains. Targeted follow-up: explicit post-order reduction for
   very long LR chains, plus R4 re-measurement of recognizer/reducer frame costs on the
   current engine (pre-R3 stack numbers in
   [docs/archive/BASELINE-pre-R3.md](docs/archive/BASELINE-pre-R3.md) are historical).
4. **Rebuild benchmarks on the new API (R4).** Per master plan
   [§9 item 5](docs/plan/wolverine-lightray-big-barda.md), build quick/full harnesses
   separating recognition (memo hit/miss, entry/body writes), table publication
   (`seal`), and Actions (typed AST / fixed-`value_type` bytecode), covering
   success/failure, revisit-heavy and pathological backtracking, live vs retained
   memory and compile scale. **Record the new baselines first; only then set time or
   memory targets** (pre-R3 numbers are historical context, not gates). Notes for R4:
   - `third_party/lua-5.4.8` is intentionally retained in-tree as the pinned official
     Lua 5.4.8 source for the reference `luaL_loadbuffer` benchmark (its tarball
     SHA-256 and prior reference protocol are recorded in
     [docs/archive/FRONTEND_BASELINE-pre-R3.md](docs/archive/FRONTEND_BASELINE-pre-R3.md)).
     If R4 decides not to include an official-reference benchmark, remove this
     unreferenced vendor directory or fetch it by pinned URL+SHA-256 on demand.
   - Existing developer compile-measurement helpers (neither is in CTest or default
     CMake targets): `test/perf/compile_scale.ps1` (MSVC direct-`cl` wall time / peak
     working set / `.obj` size on `compile_scale_probe.cpp` and
     `compile_scale_yueshi_probe.cpp`, MSVC-only) and `test/perf/compile_time.cmake`
     (cross-platform CMake cold compile timing). R4 decides whether to fold compile
     scale into one cross-platform quick/full harness. The stage-naming table for
     frontend stages lives in [yueshi/docs/BYTECODE_ISA.md](yueshi/docs/BYTECODE_ISA.md) §8.
5. **Lazy LR invalidation lookup cost on memo hits (R4/R5).** After any LR head calls
   `note_invalidation`, `stale_memo_entry` runs
   `m_invalidated_from->find(e.source_begin)` on memo hits at
   `position >= m_min_invalidated_pos`. Because all three `note_invalidation` call
   sites pass LR head start positions, in a mixed LR-head + non-LR-tail grammar a head
   at position 0 lowers `m_min_invalidated_pos` to 0 and adds an `unordered_map`
   lookup to memo hits across the rest of the input. Prefilter positions with an
   allocation-free mask (e.g. a 64-bit Bloom summary with zero false negatives,
   falling back to `find` only on positive, or a tiny sorted key cache) and measure on
   paired mixed-LR benchmarks. yueshi's Lua grammar currently has no LR rules.
6. **Iterative post-order reduction for extreme chains (optional).** Same direction
   as Open 3 but scoped to `TypedValueReducer` / `FixedValueReducer` only; keep hook
   ordering and arena LIFO destruction unchanged.

## Ruled out

- **Tracer callbacks, hit counters, per-rule timing in the engine.** Use `EntryView`
  inspection on a sealed table and external profilers instead.
- **A bytecode VM for grammar recognition.** Semantics would have to be defined twice;
  packrat `RecognitionTable` already bounds backtracking.
- **A textual grammar format with a runtime compiler.** Rules are C++ types checked by
  the C++ compiler.
- **An `atomic()` sugar that hides a cut.** Explicit `commit`/`attempt` and `cut` keep
  commitment visible to the reader of the grammar.
- **Parameterized rules as grammar macros.** Ordinary C++ (`static constexpr` factory
  functions or function templates over expressions) already does this.
- **Captures and backreferences.** No consumer has asked; backreferences would need
  backtracking-managed state on `Context`.
- **Implicit whitespace skipping and built-in speculative error recovery.**
  Explicit `ws` rules and furthest-failure diagnostics (`PEG_LABEL` + `take_error()`)
  cover the supported use cases without extra memo key dimensions or speculative
  recovery state. Any future multi-error/LSP recovery proposal must be a fresh design
  on `RecognitionTable`, not a resurrection of deleted APIs.

## Ideas, not scheduled

- **A configurable nesting-depth limit for untrusted input.** Deeper nesting than the
  C++ stack supports crashes instead of reporting a diagnostic; a limit checked via
  input/context depth or a counter accessible to `pred`/`matcher` could turn it into
  an ordinary parse failure.
- **Unicode convenience leaves.** Today `char32_t` input works when the caller decodes
  UTF-8; built-in UTF-8 decoding leaves and codepoint-aware helpers could be added.
- **A precedence operator sugar.** Collapse explicit precedence ladders like
  yueshi's `YS_BIN_LEFT` into one declaration form without hiding branch order.
- **A `peglint` CLI.** Check a grammar's static diagnostics, dump its rule graph
  (`to_dot`) or sealed `RecognitionTable` structure, and time a parse.
