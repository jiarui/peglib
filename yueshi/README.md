# yueshi

yueshi is a Lua 5.4 frontend and runtime built inside the
[peglib](../README.md) repository on peglib's C++20 `RecognitionTable` engine. The
production lexer, AST parser, and direct-to-bytecode compiler all run on peglib's
current public API (`G::parse`, `G::recognize`, external typed `SemanticActions`, and
fixed-`value_type` hooks).

## Status

Implemented and wired into the default build and CTest:

- **Lexer**: full Lua 5.4 lexical syntax (decimal/hex numerals and hex floats,
  escape decoding, long-bracket strings and comments, all keywords/operators).
  Runs `LuaLexer` on a `peg::Context<char, TextStore*, Diag>` through external typed
  `BasicLuaLexerActions` and produces an owning `TokenStream` of compact
  `StreamToken`s with `TextRef` payloads (no per-token owning strings, no legacy
  owning-`Token` vector type).
- **Parser**: `LuaParser` (65 rules, explicit 14-level precedence ladder rather than
  left recursion) plus external typed `BasicLuaAstActions` builds a compact arena
  AST (`AstDocument` / `AstNode`, text held as `TextRef` views into the shared
  `TextStore` or a document-owned synthetic `TextStore`). All official Lua 5.4.8
  test files parse cleanly (`yueshi/test/parser_corpus.cpp` keeps an explicit
  known-failure set that is currently empty, so any regression fails).
- **Bytecode compiler and VM**: a register-based compiler/VM and a sealed-table
  lowering backend (`BytecodeBackend`) are implemented. `compile_bytecode` lowers
  directly from a sealed `RecognitionTable` via fixed-`value_type` hooks (including
  `reduce_custom` and operator-chain hooks), verifies the produced prototypes, and
  can execute them on the VM. The bytecode ISA specification is
  [docs/BYTECODE_ISA.md](docs/BYTECODE_ISA.md).
- **Tree-walking evaluator and runtime**: a GC-first interpreter over the arena AST
  with a tagged-union `LuaValue` model, heap-owned objects, stop-the-world mark-sweep
  collection, weak tables, `__gc` and `<close>`/`__close` finalization, Lua 5.4
  integer/float subtypes, closures/upvalues, metatables/metamethods, `goto`/labels
  with static scope checks (`goto_check.h`), `pcall`/`xpcall` error objects, the
  standard libraries (`string` incl. Lua pattern matching and `string.pack`,
  `table`, `math`, `io`, `os`, `utf8`, `package`/`require`, `load`, `debug`,
  `coroutine`), and a bytecode VM runtime with closures, metamethods, and coroutines.
- **Execution backend selection**: `Evaluator` and `State` carry an `ExecBackend`
  (`Tree` or `Bytecode`). The default remains `ExecBackend::Tree` (`evaluator.h`);
  `set_exec_backend(ExecBackend::Bytecode)` switches `State`/`Evaluator` entry
  points to compile-and-run bytecode through `compile_bytecode`.
- **Coroutines and platform layer**: coroutines use a native stack-switching
  abstraction (`platform.h`, `fiber_backend.h`, `src/lua/fiber_backend.cpp`) backed
  by POSIX `ucontext` on Unix and **Win32 Fibers on Windows**. Both Linux GCC/Clang
  and Windows MSVC build and run yueshi in CI.

Remaining work is incremental rather than foundational (corpus error-message
parity buckets, tree-walker parity for selected coroutine/TBC semantics, true
incremental/generational GC, wiring the `yueshic` CLI stub to the implemented
compiler, and benchmarks). See [TODO.md](TODO.md).

## Architecture

Recognition produces a `RecognitionTable`; semantics run after recognition through
external Actions. There are three downstream consumers/paths, all independent of
any deleted peglib tree/capture/direct executor:

1. **Lexer** (`char` source → `TokenStream`): `BasicTokenizer<Diag>::tokenize_stream()`
   runs `lexconv::LuaLexer` via `peg::Context<char, TextStore*, Diag>` and
   `BasicLuaLexerActions`. String escapes and names are resolved through `TextStore`
   (`source` slices for unchanged text, a decoded arena for escapes). A `-1` token
   id before the trailing `TK_EOS` signals a lexical stall; `take_error()` formats
   one lexical diagnostic. No second parser run is done over a token stream that
   already hit a lexical stall.

2. **AST path** (`TokenStream` → `AstDocument`): `BasicParser<Diag>` owns a
   `TokenStream` and a `peg::Context<StreamToken, ParserUser, Diag>`. `parse()` runs
   `LuaParser::parse(m_context, actions)` (typed shortcut reduction directly from
   the working recognition table, no seal copy needed) and delivers an
   `AstDocument` only when the rule matched and consumed everything except the
   trailing EOS sentinel. `BasicLuaAstActions` reducers allocate nodes in the
   document arena and reference token text by `TextRef`. Synthetic identifiers
   (such as `"self"`) use `AstDocument::add_text` into a document-owned auxiliary
   `TextStore` so the shared lexer `TextStore` is never mutated.

   For syntax failures (`!lex_failed`), `BasicParser::take_errors()` formats the
   furthest failure reported by `ctx.take_error()` (no position filtering that
   could drop errors at the start position) into
   `<chunkname>:<line>: <expected...> near '<source slice>'` via the shared
   `collect_parser_syntax_errors` helper.

3. **Direct-to-bytecode path** (`source` → `Prototype` / closure):
   `compile_bytecode<Diag>` tokenizes once, recognizes `LuaParser` on a `diag_none`
   context to obtain a sealed `ParseResult`, and—only when recognition and full
   consumption succeed and no lex error occurred—runs
   `parsed.reduce(backend)` with `BytecodeBackend` (fixed `value_type = SemValue`
   hooks, `enter`/`reduce`/`reduce_custom`/list/optional/chain hooks, reusable
   `ReductionArena` and `EntryCursor`). The result is a verified `Prototype`
   lowered without building an `AstDocument` (`AST retained` is not part of this
   path). When compilation fails for a non-lexical reason, it runs
   `LuaParser::recognize` on a `Context<..., Diag>` and uses the same
   `collect_parser_syntax_errors` helper as `BasicParser`, so `bc.errors` equals
   `compile_source(...).errors` in the same `Diag` policy.

4. **Execution** (`AstDocument` or `Prototype` → values):
   - `Tree` (`Evaluator::run`): walks the arena AST with mark-sweep GC driven at
     statement boundaries and threshold doubling. This is yueshi's **Lua AST
     interpreter**, unrelated to peglib's deleted parse-tree `TreeNode` executor.
   - `Bytecode` (VM): executes verified `Prototype` bytecode (`vm.cpp`). Unit tests
     and `bytecode_corpus_test.cpp` run differential checks between the two
     backends where parity is expected, and pin explicit groups where they are
     intentionally or currently allowed to differ.

## Project layout

Selected layout (paths relative to `yueshi/`):

```text
include/lua/
  lex.h                  TokenID, keyword/operator tables, StreamToken, TokenStream, BasicTokenizer
  lex_grammar.h          Pure LuaLexer grammar (explicit ws rules)
  lex_actions.h          BasicLuaLexerActions typed reducers
  parser.h               BasicParser<Diag> (takes TokenStream), shared syntax error helpers
  parser_grammar.h       Pure LuaParser grammar (65 rules, explicit precedence ladder)
  parser_actions.h       BasicLuaAstActions typed AST reducers
  ast.h                  AstText, AstNode, ChunkedStore/AstArena, AstDocument
  ast_print.h            S-expression AST printer
  text.h                 TextStore, TextRef and string resolution
  compile.h              compile_source<Diag> entry point
  bytecode.h             Bytecode instruction encoding and formats
  bytecode_backend.h     BytecodeBackend fixed value_type hooks and reduce_custom lowering
  bytecode_compiler.h    Prototype lowering/compiler interfaces and compile_bytecode
  prototype.h            Prototype representation, debug data and ProtoBuilder
  vm.h                   Register VM state and execution interfaces
  evaluator.h            Tree-walking Evaluator, ExecBackend and runtime support
  value.h                LuaValue, GCObject, Table, Closure and related runtime types
  heap.h                 Heap (single owner of GC objects, stop-the-world mark-sweep)
  state.h                Interpreter State driver (selectable Tree/Bytecode backend)
  platform.h             Cross-platform fiber/platform abstraction
  fiber_backend.h        Fiber backend interface
  goto_check.h           Static goto/label scope checking (R1–R4)
  free_vars.h            Free-variable analysis for upvalues/debug info
  pattern.h              Pure Lua pattern matcher
  numops.h               Lua number arithmetic/comparison helpers
  argcheck.h             Argument checking helpers
  strlib.h               string library installer and helpers
  tablib.h               table library installer
  mathlib.h              math library installer
  iolib.h                io library installer
  oslib.h                os library installer
  utf8lib.h              utf8 library installer
  packagelib.h           package / require library
  dblib.h                debug library installer
  corolib.h              coroutine library installer
src/
  lua/
    lex.cpp              BasicTokenizer implementation, numeral/escape handling, take_error
    parser.cpp           BasicParser, parser_diagnostic_text, format_chunk_error, collect_parser_syntax_errors
    compile.cpp          compile_source<diag_full> explicit instantiation
    compile_single.cpp   compile_source<diag_single> explicit instantiation
    bytecode_entry.cpp   compile_bytecode implementation and root closure creation
    bytecode_compiler.cpp Prototype compiler/lowering support
    bytecode_expr.cpp    BytecodeBackend expression lowering workers
    bytecode_stmt.cpp    BytecodeBackend statement lowering workers
    evaluator.cpp        Tree-walking evaluator, builtins and runtime semantics
    goto_check.cpp       Static goto/label checks
    free_vars.cpp        Free-variable analysis
    prototype.cpp        Prototype storage, disassembler and verifier helpers
    vm.cpp               Register bytecode VM
    platform.cpp         Platform abstraction implementation
    fiber_backend.cpp    POSIX ucontext / Windows Fiber stack switching backends
    state.cpp            State::run_string / State::run_file / load helpers
    strlib.cpp           string library (incl. format and pack/unpack)
    tablib.cpp           table library
    mathlib.cpp          math library
    iolib.cpp            io library
    oslib.cpp            os library
    utf8lib.cpp          utf8 library
    packagelib.cpp       package / require implementation
    dblib.cpp            debug library
    corolib.cpp          coroutine library
    pattern.cpp          Lua pattern engine
    numops.cpp           Number core helpers
    heap.cpp             GC object allocation, mark-sweep, finalization, weak tables
  yueshi.cpp             Interpreter CLI (`yueshi <file.lua>` → `State::run_file`)
  yueshic.cpp            Compiler CLI entry — currently a stub (exits with an error; see TODO.md)
test/
  test.cpp               Lexer smoke tests over TokenStream
  lex_correctness.cpp    Lexer correctness and regression tests
  parser_test.cpp        Parser unit tests and precedence/statement checks
  parser_structure.cpp   AST structural checks via typed accessors
  ast_check.h            Typed AST view helpers for tests
  parser_corpus.cpp      Parse-only acceptance over official Lua 5.4.8 suite (empty allowlist)
  frontend_test.cpp      TokenStream/AstDocument/TextRef/diagnostic policy tests
  evaluator_test.cpp     Tree-walking evaluator tests (including require fixtures)
  gc_test.cpp            Heap/GC unit tests
  pattern_test.cpp       Pattern engine tests
  platform_test.cpp      Cross-platform fiber/io/os tests
  vm_test.cpp            Hand-built Prototype / register VM tests
  bytecode_test.cpp      Instruction encoding tests
  bytecode_compiler_test.cpp Bytecode lowering tests, parser/compiler diagnostic parity pins
  bytecode_stmt_test.cpp Statement lowering and execution checks
  bytecode_runtime_test.cpp M5.4 runtime integration, GC/debug/coroutine and VM corpus checks
  bytecode_corpus_test.cpp  Official-suite differential runner with explicit category sets
  recognition_test.cpp   Sealed-table multi-consumer reuse and AST/bytecode fingerprint gates
  corpus/
    lua-5.4.8-tests/     Official Lua 5.4.8 test suite (checked in)
    require_test/        Local module fixtures used by evaluator require tests
  (corpus runners)       Per-suite corpus executables built from the remaining corpus .cpp sources
  doctest_main.cpp       Includes peglib's shared doctest main
```

## Build and test

yueshi lives inside the peglib repository and builds from the repository root via
`add_subdirectory(yueshi)`. It is not configured as a standalone top-level CMake
project (its CMake targets expect peglib's parent targets and options).

CMake options controlling yueshi (full option list is in the root
[README](../README.md#build-and-test)):

- `PEGLIB_BUILD_YUESHI` (`ON` at repository root, `OFF` when peglib is embedded via
  `add_subdirectory` unless requested): builds `yueshi_frontend` (lexer/parser/
  `compile*.cpp` object library), runtime object libraries, `yueshi` and `yueshic`.
- `PEGLIB_BUILD_TESTS` (`ON` at root, `OFF` as subproject): builds peglib's own tests.
- `YUESHI_BUILD_TESTS` (defaults to `${PEGLIB_BUILD_TESTS}`, only used when
  `PEGLIB_BUILD_YUESHI=ON`): builds the 36 yueshi test executables under `yueshi/test/`.
  Thus `-DPEGLIB_BUILD_TESTS=OFF` also skips yueshi tests unless you explicitly pass
  `-DYUESHI_BUILD_TESTS=ON`. `YUESHI_BUILD_TESTS` has no effect when
  `PEGLIB_BUILD_YUESHI=OFF`.

Typical builds from the repository root:

```sh
# Linux / Unix Makefiles or Ninja (GCC or Clang)
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON
cmake --build build --parallel 3
ctest --test-dir build --output-on-failure
```

```powershell
# Windows MSVC (Visual Studio 2026 multi-configuration generator)
cmake -S . -B build -G "Visual Studio 18 2026" -A x64 `
  -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON
cmake --build build --config Release --parallel 4
ctest --test-dir build -C Release --output-on-failure
```

With both `PEGLIB_BUILD_TESTS` and `PEGLIB_BUILD_YUESHI` ON, full CTest contains 64
tests (7 peglib test executables, 36 yueshi test executables, 18 `compile_fail`
negative compile tests, and 3 CMake configuration/subproject checks). Only run a
subset during development with CTest `-R` if needed; CI runs the full set.

To run a Lua file through the interpreter CLI:

```sh
./build/yueshi/yueshi path/to/script.lua
# Visual Studio multi-config generator:
./build/yueshi/Release/yueshi.exe path/to/script.lua
```

`yueshi` calls `State::run_file` (default `ExecBackend::Tree`). `yueshic` currently
prints a not-implemented message and exits non-zero; direct bytecode compilation
and execution are available through the library APIs (`compile_bytecode`,
`Evaluator`/`State` with `ExecBackend::Bytecode`) and are exercised by CTest.

ASan + UBSan on Linux (matching CI):

```sh
cmake -S . -B build-asan -DCMAKE_BUILD_TYPE=Debug \
  -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON -DPEGLIB_ENABLE_SANITIZERS=ON
cmake --build build-asan --parallel 2
ASAN_OPTIONS=detect_leaks=1:abort_on_error=1 UBSAN_OPTIONS=print_stacktrace=1:halt_on_error=1 \
  ctest --test-dir build-asan --output-on-failure
```

Note: on Windows, MSVC's standalone ASan runtime does not hook Win32 Fiber stack
switches, so coroutine tests can report stack redzone errors on both pre-R3 and
current builds; Linux ASan+UBSan with `ucontext` is the sanitizer gate.

CI (`.github/workflows/ci.yml` and `quality.yml`) runs GCC 15 and Clang 22 on Linux
and MSVC v145 on Windows in Debug and Release with both `PEGLIB_BUILD_TESTS` and
`PEGLIB_BUILD_YUESHI` ON, plus GCC 15 Debug ASan+UBSan, clang-format/ASCII checks,
clang-tidy on `peglib_tidy_check`, and line coverage on peglib `include/` headers.

## Dependencies

- **peglib**: the parent repository (`include/` and CMake target `peglib::peglib`).
- **doctest**: vendored single header in `third_party/doctest.h` (no network fetch).
- **C++20 compiler**: GCC 15, Clang 22, or MSVC v145 in CI.
- **Platform fibers**: `ucontext.h` on POSIX systems; native Win32 Fibers on Windows.

## License

[Apache License 2.0](LICENSE).
