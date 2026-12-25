# yueshi TODO

Current open work for the Lua 5.4 frontend and runtime. The lexer, AST parser,
bytecode compiler, tree-walking evaluator, and register VM are implemented and run
on peglib's `RecognitionTable` engine; milestone-by-milestone completion logs and
the older M4 corpus matrix are archived in
[docs/archive/yueshi-todo-history.md](../docs/archive/yueshi-todo-history.md)
(non-normative). Architecture and build instructions are in [README.md](README.md),
and the ISA specification is [docs/BYTECODE_ISA.md](docs/BYTECODE_ISA.md).

## Open

1. **Wire the `yueshic` CLI to the implemented compiler (`src/yueshic.cpp`).**
   `yueshic.cpp` is still a stub that prints `"bytecode compilation not yet
   implemented (M5)"` and returns 1, even though `compile_bytecode` and the register
   VM are implemented and tested. Decide its contract (e.g. compile-and-run or
   emit bytecode / dump disassembly via existing `disassemble`) and cover it with
   a smoke test. `yueshi` (`src/yueshi.cpp`) currently runs `State::run_file` with
   the default `ExecBackend::Tree`; consider a CLI flag to select
   `ExecBackend::Bytecode` once its semantics are settled.

2. **Official Lua 5.4.8 corpus remaining buckets.** `yueshi/test/bytecode_corpus_test.cpp`
   partitions every `.lua` file of the official suite into explicit sets (the
   partition exhaustiveness and disjointness are asserted in that file; treat
   those sets there as the single source of truth):
   - `exact_ok` / `timing_only` pass differential execution against the AST
     tree-walker (up to timing-only differences for `sort.lua`).
   - `exact_err` (`all.lua`, `attrib.lua`, `db.lua`, `errors.lua`, `events.lua`,
     `files.lua`, `gc.lua`, `literals.lua`, `math.lua`, `nextvar.lua`, `strings.lua`)
     are gated on exact error outcomes/progress. Close remaining runtime/stdlib
     error-message and semantic differences (e.g. `string.dump` stripped-code
     sections gated on debug/ltests tooling, `math` constant-fold load-time checks,
     formatting edge cases) and move files into `exact_ok` as they clear.
   - `vm_progress_gated` (`calls.lua`, `locals.lua`): the VM runs substantially
     further than the tree-walker before hitting later shared stdlib/limitations;
     close the VM blockers and promote toward exact differential checks.
   - `vm_only_ok` (`constructs.lua`, `coroutine.lua`, `cstack.lua`): pass fully in
     VM mode, while the AST tree-walker fails earlier because it lacks
     `coroutine.close`, limited TBC tail calls / C-stack handling, or specific VM
     auto-GC behavior at those points. Decide whether the tree-walker remains a
     bounded reference subset (document and narrow expectations) or close these
     gaps for cross-backend parity.
   - `m5_or_harness_gated` (`heavy.lua`, `main.lua`): `heavy.lua` intentionally
     drives multi-GB OOM loops unsuitable for normal CTest; `main.lua` spawns an
     external interpreter process via `arg`/`os.execute` and needs an external
     harness binary. Keep both build/verify-only in CTest and run them only in a
     dedicated external harness if desired.

3. **True incremental or generational GC.** `Heap` today implements a stop-the-world
   mark-sweep collector with threshold doubling (`heap.h`). `GcMode::Incremental`
   vs `Generational` and `pause`/`stepmul` are stored labels/values only so
   `collectgarbage` mode/pause APIs behave compatibly; they do not change collector
   scheduling. Implement genuine incremental/generational stepping or narrow the
   public documentation to stop-the-world behavior.

4. **Nesting depth and stack guards for untrusted input.** Very deep expressions or
   left-recursive grammar chains recurse on the C++ stack during reduction and AST
   evaluation. Peglib's recognizer/`seal` are non-recursive over entry graphs, but
   reduction and AST traversal are not. Coordinate with peglib's Open item on
   depth limits / iterative reduction, and audit C-stack limit handling across the
   tree-walker and VM (`cstack.lua` currently exercises related behavior).

5. **Multiple-error reporting for REPL/LSP use cases (needs fresh design).**
   peglib's old built-in recovery (`PEG_RECOVER`, `recover_set`/`recover_eol`,
   `set_recovery`) was deleted in R3 and will not be restored. Today `BasicParser`
   and `compile_source` report one furthest-failure syntax diagnostic per parse
   (plus one lexical diagnostic if lexing failed). If multi-error IDE diagnostics
   become a requirement, design either an explicit yueshi statement-boundary retry
   loop on `TokenStream` or a new opt-in `RecognitionTable` diagnostic feature—do
   not reintroduce implicit recovery state into `RecognitionEntry`.

6. **Parser, frontend and bytecode benchmarks (coordinate with peglib R4/R5).**
   Peglib R3 removed the old benchmark executables. When peglib R4 establishes new
   benchmarks on `RecognitionTable`, include frontend and VM stages using the
   stage/measure names in [docs/BYTECODE_ISA.md](docs/BYTECODE_ISA.md) §8
   (`lex`, `parse-ast`, `frontend-ast`, `compile-bytecode`, `execute-bytecode`,
   `load-and-run`, `official-*`) and compare against official Lua 5.4.8 built from
   peglib's retained `third_party/lua-5.4.8` source (or fetch it by pinned SHA-256).
   Do not refer to the deleted `yueshi_frontend_bench`/`yueshi_official_bench`
   binaries as available targets.

7. **Test-infrastructure polish (non-blocking).**
   - `yueshi/test/` tests other than the lexer/parser/corpus/frontend/recognition
     targets currently compile without `peglib_test_warnings` (`-Wall -Wextra
     -Werror` / `/W4 /WX`); widening that is a separate cleanup once any surfaced
     warnings are fixed.
   - Official `testC`/`ltests` (`T` library) sections remain skipped/gated by
     `_soft` and testC guards in corpus runners; enabling them requires a
     deliberate internal-testing shim and is not required for normal Lua 5.4 use.

## Current design decisions (kept)

| Area | Decision | Rationale |
| --- | --- | --- |
| Parsing pipeline | Lexer (`TokenStream`) then token-level `LuaParser`, or direct lowering from the sealed `RecognitionTable` to bytecode | Keeps tokens reusable for AST and bytecode paths while allowing bytecode compilation to skip AST allocation entirely |
| Precedence | Explicit 14-level precedence ladder in grammar (no PEG left-recursion for Lua expressions) | Ordered-choice PEG left recursion is precedence-unaware |
| Recognition engine | peglib `RecognitionTable` with external `SemanticActions` only (no `ACT`, skipper, recovery, `ParserMode`/`LexerMode`) | One recognition engine and deterministic post-recognition reduction |
| Token text ownership | `StreamToken` carries `TextRef` into a shared `TextStore` (`source` + `decoded` arena); synthetic AST names live in `AstDocument`'s own `TextStore` | Trivially copyable tokens, no per-token string heap traffic, document owns what it synthesizes without mutating shared streams |
| AST storage | Stable-address slab arena (`ChunkedStore`) and handle `AstNode` in `AstDocument` | Stable addresses for non-owning AST views and compact memory layout |
| GC ownership | Single-owner `Heap` with stop-the-world mark-sweep, non-owning references inside objects | Collects cycles without `shared_ptr` reference cycles |
| Execution backends | Keep tree-walking `Evaluator` and register `VM` side by side (`ExecBackend`), default `Tree` until parity milestones close | Tree-walker serves as an executable reference for differential testing |
| peglib integration | Subdirectory `yueshi/` of the peglib repo; root options `PEGLIB_BUILD_YUESHI` and `YUESHI_BUILD_TESTS` | Shared CI and single vendored `doctest.h` |

## Ideas, not scheduled

- More complete REPL/debugger tooling on top of existing `debug` and bytecode
  disassembly support.
- Precompiled chunk (binary bytecode serialization) format and loader—only if a
  concrete embedding consumer asks for it (the current ISA spec intentionally does
  not promise cross-version binary serialization).
