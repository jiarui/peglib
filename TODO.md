# peglib TODO

peglib is a **generic** header-only C++20 PEG library. A grammar is a C++ class
(`struct PEG_GRAMMAR(Name, NodeType) { RULE(r) { return body; }; ... };`), and
the compiler checks it. That redesign is specified in
[docs/DESIGN.md](docs/DESIGN.md); all five of its phases are done
(2026-12-04), and the previous API is gone.

Application-specific work lives in consumer projects or in this repository:
[yueshi](yueshi/) is the Lua 5.4 frontend, a real-world grammar built on
peglib.

## Done

- Grammars as compile-time types: `PEG_GRAMMAR`, `RULE`, `ACT`, `PEG_START`,
  `PEG_SKIPPER`, `PEG_LABEL`, `PEG_RECOVER`; `parse`, `parse_tree`,
  `parse_ast`, `parse_string`, `to_dot`.
- The operators `>>`, `|`, `*` `+` `-` `n*e`, `!`, `&`, `cut`, `lexeme()`;
  leaves for characters, strings, tokens and match-time predicates.
- Packrat memoization; cut with amortized memo eviction; direct, indirect and
  mutual left recursion; streaming `FileSource` input; error recovery with
  many diagnostics per parse; automatic whitespace; `SourceMap`.
- "Must not compile" tests: every grammar the compiler has to reject is a test
  that builds it and wants the failure (`test/compile_fail/`).
- yueshi's lexer and parser are peglib grammars.
- Faster than the previous API on every benchmark workload
  (`test/perf/BASELINE.md`).
- Parameters and locals of the headers' non-template functions end in an
  underscore (`offset_`), so that no global object of the user's translation
  unit can collide with one under MSVC `/W4 /WX` (DESIGN.md 5.13).
- The data files of the text-grammar era (`meta/peg.peg`,
  `test/lua_syntax`) are gone.

## Open

1. **Expected sets mention the skipper's leaves.** With a skipper, a failure
   reads "expected `<blank>` or `<digit>`". The engine could ignore the
   failures recorded while the skipper itself runs (a flag of its own:
   `skip_enabled` is also off inside `lexeme()`).
2. **Unreachable rules are not checked**, and `to_dot()` draws only what is
   reachable from the start rule: without a name list the library does not
   know the other rules exist (DESIGN.md 3.2, 5.6). An optional list macro
   would serve introspection alone.
3. **The memo allocates.** Two `std::unordered_map`s, one allocation per
   (position, rule) entry. An open-addressing table would cut parse time
   further. Nothing has been profiled since the rewrite: profile before
   touching it.
4. **Deep nesting needs C++ stack.** The engine is recursive descent: one
   frame chain per nesting level, about 1.8 KB under GCC `-O2`, 3.3 KB under
   MSVC Release, 13 KB under AddressSanitizer (`test/perf/BASELINE.md`).
   With the json deep nest grammar an 8 MB stack takes about 4750 levels
   (GCC `-O2`), 2500 on MSVC Release and 600 under AddressSanitizer; MSVC's
   default 1 MB takes 350, and an unoptimized MSVC build takes 175. Today's
   answers are a bigger stack (`/STACK` on MSVC, or a thread with one) and
   repetitions instead of right recursion where the grammar allows. Frames on
   the heap would be an engine rewrite; it is not planned.
5. **CI.** The first run on 2026-12-04 failed for what the workflow did, not
   for what the code is: `cl` was not on PATH on the Windows runner, and
   `cmake --build -j` without a number started every translation unit at
   once. With that fixed, GCC 15, Clang 22 and MSVC v145 pass in Debug and
   Release on CI, the GCC 15 ASan/UBSan job passes, and so do `clang-format`
   and `coverage`. Clang 17 is not
   supported and no longer built: it rejects `lexeme(e)`, a class template
   argument deduced from a parenthesized aggregate initialization (C++20);
   where between 17 and 22 the library starts to compile has not been tested.
   The `clang-tidy` job is fixed, on two levels (2026-12-04). It had been
   running the runner image's own clang-tidy, an older one that the plain
   name `clang-tidy` resolves to, not the `clang-tidy-22` the workflow
   installs (it reported a deleted constructor as hiding the move
   constructor, which the check stopped doing in LLVM 19); the workflow names
   the binary now. And clang-tidy 22 has five places in the headers, all
   fixed: two `lock_guard`s, a `noexcept` on a function whose first call
   builds a rule entity and can throw, and two false positives kept with
   `NOLINT` (`to_dot`'s worklist loop, `elem_eq`). None of them was visible
   locally before: `.clang-tidy`'s header filter did not match a Windows
   path (`include\peglib/grammar.h`), so a local run showed no header
   diagnostic at all. The filter takes both separators now and the headers
   are clean on clang-tidy 22.1.3 with MSVC's STL; the job on CI (Linux,
   libstdc++) is the next push.
   Still open: MSVC's traditional preprocessor is not on CI at
   all, though the test units compile under it locally; and Clang's benchmark
   numbers, `peglib_bench --depth` included, have not been measured.

## Ruled out

- **Tracer callbacks, hit counters, per-rule timing.** The parse tree, the
  furthest-failure diagnostic and a system profiler each do the job better.
- **A bytecode VM.** Every semantic change would be made twice, for a speed-up
  bounded by memo and tree allocation, and no consumer needs persistence,
  bindings or sandboxing.
- **A textual grammar format with a runtime compiler.** Superseded: rules are
  C++ now, and the compiler checks them.
- **An `atomic()` sugar that hides a cut.** A cut is a commitment the reader
  of the grammar must see; `lexeme()` and `cut` compose.
- **Parameterized rules.** Ordinary C++ already has them: a `static constexpr`
  function or function template over an expression (`list(item, sep)`).
- **Captures and backreferences.** No consumer has asked; they would need a
  stack on the Context with backtracking discipline of its own.

## Ideas, not scheduled

- A nesting-depth limit for untrusted input. Today input nested deeper than
  the C++ stack takes is a crash, not a diagnostic (Open 5). A counter the
  grammar could read from a `pred` or a `matcher`, and fail on, would turn it
  into a parse error at a depth of the grammar's choosing.
- Unicode: UTF-8 decoding leaves and a codepoint-aware `any`. Today a
  `char32_t` input works when the caller decodes.
- A precedence operator, so that a ladder of operator levels is one
  declaration. yueshi's `YS_BIN_LEFT` macro is the proof of concept.
- A `peglint` command line: check a grammar, dump a tree, time a parse.
