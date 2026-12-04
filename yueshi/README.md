# yueshi

A Lua 5.4 interpreter built on
[peglib](https://github.com/jiarui/peglib), a C++20 header-only PEG library
with packrat memoization, left-recursion support, and a cut operator.

## Status

The **lexer**, **parser**, and **evaluator** are implemented. The lexer covers
full Lua 5.4 lexical syntax (numerals incl. hex floats, escape decoding,
long-bracket strings/comments, all operators and keywords) with peglib-backed
error diagnostics. The **parser** produces a typed 38-node AST (14-level
precedence ladder, suffix-loop `prefixexp`, S-expression printer) and passes
**56/56** structural unit tests (1 534 assertions) plus the **official Lua
5.4.8 test suite as a corpus** (33/33 clean parses, with a known-failure
allowlist as a regression guard). The **evaluator** is a GC-first
tree-walking interpreter: a tagged-union value model with an intrusive
mark-sweep collector (no `shared_ptr` — ownership is singular, in the Heap),
Lua 5.4 integer/float subtype arithmetic, closures, tables, multires, the
full **metatable/metamethod** system (all arithmetic/bitwise/concat/ordering/
equality events, `__index`/`__newindex` chains, `__call`, `__len`,
`__tostring`, `setmetatable`/`getmetatable`), **goto/labels**
(`goto name` / `::name::`, backward and forward, in/out of any block or
loop, with a per-block memoized label cache), **error handling**
(`pcall`/`xpcall`/`error` with arbitrary-value error objects), the
**string library** (`len`/`sub`/`upper`/`lower`/`rep`/`reverse`/`byte`/
`char`/`format` with `%a`/`%q`/`%p`, and the full pattern engine:
`find`/`match`/`gmatch`/`gsub` with captures, `%b` balanced, `%f` frontier,
back-references, all 3 gsub replacement kinds), the **table library**
(`insert`/`remove`/`concat`/`pack`/`unpack`/`move`/`sort` with a median-of-3
quicksort that dispatches user comparators through the evaluator), and the
**math library** (constants `pi`/`huge`/`maxinteger`/`mininteger`, subtype-
preserving `abs`/`ceil`/`floor`/`min`/`max`, all `<cmath>` wrappers incl.
`asin`/`acos`/`atan`, `tointeger`/`type`, and `random`/`randomseed` backed by
a per-evaluator xorshift64* PRNG). Short strings are interned (GC-managed)
and a per-type string metatable enables `("hi"):upper()`. The standard
library also includes the **`io`** and **`os`** libraries (full file-handle
I/O via a `Userdata` GC type, and the OS/time/process functions), **`utf8`**
(`len`/`offset`/`codepoint`/`char`/`codes` + canonical `charpattern`),
**`require`/`package`** (Lua-source module loading), **`load`/`dofile`**, a
corrected **integer/float number core** (string-to-number coercion per §3.4.3,
the canonical cross-subtype comparison algorithm from `lvm.c`, NaN-ordering
semantics), and the basic builtins (`print`/`type`/`tostring`/`tonumber`/
`error`/`assert`/`pcall`/`xpcall`/`ipairs`/`pairs`/`next`/`select`/`rawget`/
`rawset`/`rawequal`/`rawlen`/`warn`/`collectgarbage`). The **memory model** is
fully wired: the mark-sweep collector runs at statement boundaries (root
enumeration via the active environment stack + temporary roots pinned by C++
builtins), with **`__gc` finalizers** (resurrection queue, post-collect run),
**weak tables** (`__mode` k/v/kv), and **`<close>`/`__close`** deterministic
scope-exit finalization. The **`debug`** library provides `getinfo`/`traceback`/
`getlocal`/`setlocal`/`getupvalue`/`setupvalue`/`upvalueid`/`upvaluejoin`/
`getmetatable`/`setmetatable`/`getregistry`/`sethook`/`gethook` (a call-frame
stack + free-variable upvalue analysis + shared `UpVal` cells + per-thread
hooks back it). The **`coroutine`** library
(`create`/`resume`/`yield`/`status`/`running`/`isyieldable`/`wrap`) runs each
coroutine on its own native stack via POSIX `ucontext` fibers.
It passes **327/327** evaluator unit tests (19 360 assertions), a **17/17** GC
unit suite, a **20/20** pattern engine suite, and **22 official-suite corpus
gates** (tpack, vararg, sort, verybig, utf8, pm, bitwise, closure, big, api,
**goto-full**, + 9 WARN-gated known-limitation runners: constructs, literals,
files, nextvar, coroutine, errors, locals, calls, db), all green under ASan +
UBSan with leak detection.
The remaining work is incremental/generational GC, a bytecode VM, and
error-message-exact-text / `next()`-ordering polish — see the corpus
runnability matrix in [TODO.md](TODO.md) for exactly which official-suite files
each milestone unblocks.

## Architecture

yueshi uses a **double-pass + interpret** architecture:

1. **Lexer** (char → token): Tokenizes Lua source into `Token` objects with
   `TokenID`, `TokenValue` (variant of int/float/string), and source position.
   A peglib grammar (`lua/lex_grammar.h`) whose result type is `Token`
   lexes the whole input in one parse.
2. **Parser** (token → AST): Parses the token stream into a typed AST using
   explicit 14-level operator precedence (not PEG left-recursion, which is
   precedence-unaware).
3. **Evaluator** (AST → values): A tree-walking interpreter over the typed
   AST. Runtime values are a tagged union (`LuaValue`); collectable objects
   (`String`/`Table`/`Closure`/`Builtin`/`Environment`) derive an intrusive
   `GCObject` header and are owned exclusively by the `Heap`, which reclaims
   them via stop-the-world mark-sweep from a root set (the live environment
   chain). No `shared_ptr`: aliasing is non-owning pointers, and cycles are
   collected by reachability — the whole point of designing GC in at the
   floor rather than bolting it on. Tables (and closures) carry a per-value
   `metatable` pointer traced by the collector; the full metamethod event set
   (arithmetic, bitwise, concat, ordering, equality, `__index`/`__newindex`,
   `__call`, `__len`, `__tostring`) routes through it.

## Project Layout

```
include/
  lua/             Lua frontend
    lex.h          Token types, Tokenizer
    lex_grammar.h  The lexer, as a peglib grammar
    parser.h       Parser
    parser_grammar.h  The token-level grammar, as a peglib grammar, and its actions
    ast.h          Typed 38-node std::variant AST
    ast_print.h    S-expression AST printer
    value.h        Runtime value model (LuaValue, GCObject, Table, ...)
    heap.h         Heap: owner of GC objects + mark-sweep collector
    numops.h       Number-aware arithmetic (Lua 5.4 int/float subtypes)
    evaluator.h    Tree-walking evaluator
    strlib.h       String library + per-type string metatable installer
    tablib.h       Table library installer
    mathlib.h      Math library installer
    iolib.h        io library installer (file handles as Userdata)
    oslib.h        os library installer
    utf8lib.h      utf8 library installer
    packagelib.h   require / package library installer
    dblib.h        debug library installer (getinfo/traceback/getlocal/...)
    corolib.h      coroutine library installer (create/resume/yield/...)
    pattern.h      Pure-C++ Lua pattern engine
    goto_check.h   Static goto/label scope analysis (R1–R4)
    free_vars.h    Free-variable (upvalue) analysis for the debug library
    compile.h      Parse entry point (lex+parse → AST; shared by State/load/dofile)
    state.h        Interpreter State (owns Heap + drives lex→parse→eval)
src/
  lua/
    lex.cpp        Token string maps, operator<<
    parser.cpp     Parser implementation
    heap.cpp       Heap + GC tracer + key normalization
    numops.cpp     Arithmetic + comparison primitives (int/float/NaN-correct)
    evaluator.cpp  Evaluator + builtins
    strlib.cpp     String library (basic, format, pattern wrappers, pack/unpack)
    tablib.cpp     Table library (insert/remove/concat/pack/unpack/move/sort)
    mathlib.cpp    Math library (constants, cmath wrappers, random PRNG)
    iolib.cpp      io library (file handles, stdin/stdout/stderr)
    oslib.cpp      os library (time/date/execute/environment)
    utf8lib.cpp    utf8 library
    packagelib.cpp require / package (Lua-source module loading)
    dblib.cpp      debug library (getinfo/traceback/getlocal/getupvalue/...)
    corolib.cpp    coroutine library (create/resume/yield via ucontext fibers)
    pattern.cpp    Pattern engine implementation
    goto_check.cpp Static goto/label scope analysis
    free_vars.cpp  Free-variable (upvalue) analysis
    compile.cpp    compile_source (lex + parse → AST)
    state.cpp      State driver (run_string / run_file)
  yueshi.cpp       Interpreter CLI (yueshi <file.lua>)
  yueshic.cpp      Compiler CLI (stub — bytecode VM is M5)
test/
  doctest_main.cpp        Shared doctest main
  test.cpp                Early lexer smoke tests
  lex_correctness.cpp     Lexer correctness / regression suite
  parser_test.cpp         Parser structural unit tests (precedence, statements)
  parser_structure.cpp    Structural navigation tests over the typed AST
  ast_check.h             Header-only typed AST accessors (used by the above)
  evaluator_test.cpp      Evaluator unit tests (values, operators, control flow,
                          closures, tables, multires, metatables, builtins, libs)
  gc_test.cpp             Heap/GC unit tests (mark-sweep, cycles, escaping envs)
  pattern_test.cpp        Pattern engine unit tests (pure C++)
  parser_corpus.cpp       Official-suite parser corpus acceptance (parse-only)
  pack_corpus.cpp         tpack.lua (string.pack/unpack/packsize)
  vararg_corpus.cpp       vararg.lua
  sort_corpus.cpp         sort.lua (_soft=true)
  verybig_corpus.cpp      verybig.lua (_soft=true)
  utf8_corpus.cpp         utf8.lua
  pm_corpus.cpp           pm.lua (_soft=true, full pattern engine)
  goto_corpus.cpp         goto.lua (FULL official file: goto checks + upvalueid
                          topology + <close> scope closing)
  bitwise_corpus.cpp      bitwise.lua (+ require"bwcoercion" via package.path)
  closure_corpus.cpp      closure.lua (upvalueid/upvaluejoin + debug integration)
  big_corpus.cpp          big.lua (_soft=true)
  nextvar_corpus.cpp      nextvar.lua (WARN-gated; main-thread modeling blocker)
  api_corpus.cpp          api.lua (vacuous — entire file testC-gated)
  coroutine_corpus.cpp    coroutine.lua (_soft=true, WARN-gated)
  errors_corpus.cpp       errors.lua (_soft=true, WARN-gated)
  locals_corpus.cpp       locals.lua (_soft + T stub, WARN-gated)
  calls_corpus.cpp        calls.lua (WARN-gated; string.dump M5-blocked)
  db_corpus.cpp           db.lua (WARN-gated; string.dump M5-blocked)
  constructs_corpus.cpp   constructs.lua (_soft=true, WARN-gated; operator-load
                          stress section M5-perf-blocked)
  literals_corpus.cpp     literals.lua (WARN-gated; lexerror near-token wording)
  files_corpus.cpp        files.lua (_soft=true, WARN-gated; binary I/O M5-blocked)
  strings_corpus.cpp      strings.lua (NOT wired; section times out — M5 perf)
  corpus/lua-5.4.8-tests/ Lua 5.4.8 official test suite (checked in)
  corpus/m3.5/            goto_runtime.lua (legacy M3.5 fixture; unused since M4.8a)
  corpus/require_test/    require/module fixtures
```

## Build

yueshi is a subdirectory of the [peglib](https://github.com/jiarui/peglib)
repository (it used to be a separate repository consuming peglib as a
submodule). From the repository root:

```sh
git clone <repo-url> peglib
cd peglib
cmake -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

This builds peglib's tests, yueshi and yueshi's tests; `-DPEGLIB_BUILD_TESTS=OFF`
leaves only yueshi's. yueshi needs POSIX (`ucontext.h` for coroutines,
`unistd.h`, `sys/wait.h`): on Windows the directory is skipped with a notice
and only peglib is built.

Run a Lua file through the interpreter:

```sh
./build/yueshi/yueshi path/to/script.lua
```

(Multi-config generators such as Visual Studio put the executable under
`build/yueshi/Debug/` or `Release/`.)

To run everything under ASan + UBSan (the correctness gate used by CI):

```sh
cmake -B build -DCMAKE_BUILD_TYPE=Debug -DPEGLIB_ENABLE_SANITIZERS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

CI is the peglib repository's `build-test` workflow: GCC 15, Clang 22
and MSVC v145 (windows-2025), each in Debug and Release, plus a GCC 15 Debug +
ASan/UBSan job. The MSVC jobs build peglib's tests only.

## Dependencies

- **peglib** (the repository root; CMake target `peglib`) — C++20 PEG library
- **doctest** (bundled in peglib's `third_party/`) — unit testing
- C++20 compiler on a POSIX system (CI: GCC 15 / Clang 22 on
  Linux; Clang 17 does not compile peglib). No Windows port: coroutines are
  `ucontext` fibers.

## License

[Apache License 2.0](LICENSE).
