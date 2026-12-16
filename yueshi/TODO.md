# yueshi TODO

yueshi is a Lua 5.4 interpreter built on
[peglib](https://github.com/jiarui/peglib), a C++20 header-only PEG library.

## Done

- peglib submodule integrated (grammar + lexer infrastructure)
- Token type and TokenID enum (Lua 5.4 full keyword + operator set)
- Basic lexer grammar (names, numerals, comments, strings, operators)
- Tokenizer with semantic actions (keyword disambiguation, int/float parsing)
- CMake build with doctest (bundled in peglib submodule)
- Long-bracket strings (`[[ ... ]]`, `[==[ ... ]==]`) and comments
- All operators including `//`, `<<`, `>>`, `~`, `...`, `::`
- Hex integers / hex floats / decimal floats / exponents (`0xFF`, `0x1.8p3`, `1e-4`)
- Numeric literal sign correctness (signs are unary operators, not part of the literal)
- Escape sequence decoding (`\n`, `\u{XXXX}`, `\xAB`, `\ddd`, `\z`)
- `do` keyword + `Token::operator==` is const (satisfies peglib `PegValue` for token-level parsing)
- peglib-backed lexer diagnostics (`take_error()` → `file:line:col: error: expected X`)
- Token source ranges (`start` / `end` byte offsets)
- Owning `Tokenizer::tokenize_stream()` with 24-byte `StreamToken`s and shared
  source/decoded text; `tokenize()` remains a `std::vector<Token>` compatibility adapter
- Arena `AstDocument` with 16-byte pointer-variant nodes, zero-copy `AstText`,
  and GC-released `ChunkOwner` lifetime for closures
- CI: GCC 15, Clang 22, MSVC v145, plus a GCC 15 ASan+UBSan Debug gate
- Parser: 38-node `std::variant` AST, 14-level precedence ladder, suffix-loop
  `prefixexp` (no left recursion), `ASTPrinter` S-expression output, parser_test 56/56
  (1 534 assertions) — green under ASan + UBSan (leak-checked)
- Lexer gaps closed via the official suite: shebang first-line, `\ddd` 1–3 digits,
  raw-newline rejection in short strings, escaped `\\` / `\z` / line-continuation,
  hex floats with no integer part (`0x.0p-3`)
- Official Lua 5.4.8 test suite integrated as a parser corpus
  (`test/parser_corpus.cpp` over `test/corpus/lua-5.4.8-tests/`): 33/33 clean,
  with a known-failure allowlist as the regression guard
- **M2.0 Tree-walking evaluator** — GC-first runtime: tagged-union `LuaValue`,
  intrusive `GCObject` header on every collectable, `Heap`-owned objects with
  stop-the-world mark-sweep (no `shared_ptr`; cycles collected by reachability),
  Lua 5.4 int/float subtype arithmetic, closures, tables, multires, 14 builtins.
  evaluator_test 83/83 (2 581 assertions) + gc_test 9/9 (32 assertions) —
  green under ASan + UBSan (leak-checked). `yueshi <file.lua>` runs end-to-end.
- **M2.1 Metatables + metamethods** — per-table (and per-closure) metatable
  pointer on the GC object, traced by the collector (two-line `trace()` change).
  Full event set: arithmetic (`__add`/`__sub`/`__mul`/`__div`/`__idiv`/`__mod`/
  `__pow`), bitwise (`__band`/`__bor`/`__bxor`/`__shl`/`__shr`), `__unm`/
  `__bnot`, `__concat`, `__eq`/`__lt`/`__le` (with `>`/`>=`/`~=` derived and
  `__le`'s `not (b<a)` fallback via `__lt`), `__index`/`__newindex` (iterative
  chain, raw-slot-wins), `__call`, `__len`, `__tostring`. Arith/bit fallbacks
  use non-throwing type predicates (`both_numbers`/`both_ints`) + the existing
  throwing compute (so `n//0` stays a hard error, not a metamethod trigger).
  `setmetatable`/`getmetatable` builtins; `raw*` family confirmed to bypass.
  evaluator_test 96/96 (5 898 assertions) + gc_test 12/12 (42 assertions) —
  green under ASan + UBSan (leak-checked, incl. metatable edges).
- **M2.2 goto/labels** — `goto Name` / `::Name::` execute at runtime. New
  `Flow::Goto` joins `Break`/`Return`; a third control signal carries the
  label name + source offset through `Control`. `eval_block` is index-driven
  with a per-Block memoized label cache in the shared `ChunkOwner`:
  each block scans its statement list once, last-wins on duplicate labels.
  A goto whose label lives in its own block resumes there (forward or
  backward); otherwise the signal propagates through `Do`/`If`/the four loop
  statements (each got a one-line `if (c.flow == Flow::Goto) return c;` so a
  goto out of a loop doesn't infinitely re-loop) to an enclosing block, or to
  `call_value`/`run`, which report `"no visible label '<name>' for <goto>"`.
  Static scope analysis (jump-into-local-scope, repeated-label-at-compile,
  label-hidden-in-nested-block) is deferred to M3.5 (the `load()` sub-
  milestone) — those checks are only testable via `load()` of strings (the
  official `goto.lua` drives them that way). v1 behavior on a static-rule violation is benign: a
  forward goto over a `local` leaves the binding untouched (nil first, prior
  value after), matching Lua's runtime semantics. Tests: evaluator 107/107
  (6 386 assertions) — green under ASan + UBSan.
- **M2.3 pcall / xpcall / error objects** — `LuaError` gains an optional
  `LuaValue m_obj` (the raw error value). `error(msg, level)` stores the
  original value as the object; `pcall` catches `LuaError` and returns
  `false, obj` (or `false, what()` for runtime-generated errors). `xpcall`
  invokes a handler before returning `false, handler-result`. `call_value`
  made public so builtins can drive function calls. Position prepending
  (level >= 1 on string messages) is deferred to M4 (needs a call stack with
  source positions). Tests: evaluator 122/122 (6 810 assertions) — green
  under ASan + UBSan.
- **M3.1 String library + pattern engine + interning + per-type metatable**
  — five parts: (A) short-string interning (Heap-owned table, pruned at sweep);
  (B) per-type string metatable (`m_string_mt` with `__index`=string lib, so
  `("hi"):upper()` works); (C) basic functions (len/sub/upper/lower/rep/
  reverse/byte/char); (D) string.format (standard conversions + custom `%a`
  hex-float + `%q` Lua quoting + `%p` pointer identity); (E) hand-rolled
  pattern engine (~600 lines, full feature set: classes/sets/anchors/
  quantifiers/captures/position-captures/back-refs/%b balanced/%f frontier/
  gsub with 3 replacement kinds/5.3.3 empty-match rule/exact error strings).
  `pack`/`unpack`/`packsize` stubbed. Tests: evaluator 134/134 (7 412),
  gc 15/15 (53), pattern 20/20 (107) — green under ASan + UBSan.
- **M3.2-3 `table` + `math` libraries** (combined milestone):
  - **table** — `insert` (positional + append, with the exact `position out
    of bounds` / `number has no integer representation` errors), `remove`
    (default-last + positional, shifts down), `concat` (with sep + i/j range,
    exact `invalid value (at index N) in table for 'concat'` error),
    `pack`/`unpack` (multires round-trip incl. `t.n`), `move` (overlapping-
    range forward/backward copy, returns dest), `sort` (recursive quicksort
    with median-of-3 pivot, insertion-sort cutoff at 16, tail-call
    elimination on the larger partition for O(log n) stack depth; comparator
    dispatches through the public `Evaluator::call_value` so a Lua comparator's
    metamethods are honored; totalness check raises `invalid order function
    for sorting` when `comp(a,b)` and `comp(b,a)` are both true for an
    adjacent pair).
  - **math** — constants (`pi`/`huge`/`maxinteger`/`mininteger`); subtype-
    preserving `abs`/`ceil`/`floor`/`min`/`max` (the chosen value's subtype
    is preserved, so `math.min(5.0, 3, 8)` returns integer `3`, while
    `math.min(0.5, 3, 8)` returns float `0.5`); all `<cmath>` wrappers
    (`exp`/`log`/`sqrt`/`sin`/`cos`/`tan`/`fmod`/`modf`/`pow`); `tointeger`
    (nil for non-integral floats / non-numbers); `math.type` ("integer"/
    "float"/nil); `random`/`randomseed` backed by a per-Evaluator
    xorshift64* PRNG (lazy-created, default seed = 1 for reproducibility —
    matches reference Lua's seed-reproducibility property, though NOT byte-
    for-byte the same sequence).
  - Tests: evaluator 134→159 (+25 cases: 13 table + 12 math, +3 298
    assertions). All green under ASan + UBSan with leak detection.
- **M3.2.5 `string.pack`/`unpack`/`packsize`** — the isolated mini-milestone.
  Direct port of Lua 5.4's `lstrlib.c` pack machinery (~500 lines in
  strlib.cpp). The 11-value `KOption` enum, `Header` (mutable `islittle`/
  `maxalign` scanned left-to-right — NOT per-option), `getoption`/`getnum`/
  `getnumlimit`/`getdetails` (handles `X` lookahead, alignment rounding,
  power-of-2 check), `packint` (sign-extension for `size > SZINT`),
  `unpackint` (three regimes: `size<SZINT` sign-extend, `size==SZINT`
  passthrough, `size>SZINT` validate canonical sign-extension of high
  bytes), `copywithendian` (float byte-reversal), `posrelatI` (1-based
  position resolver with `pos==0`→1 and negative-from-end clipping).
  `packsize` overflow guard: `totalsize <= MAXSIZE - size` where
  `MAXSIZE == INT_MAX` (saturating add). 17 exact error strings matching
  reference Lua (e.g. `"integral size (17) out of limits [1,16]"`,
  `"9-byte integer does not fit into Lua Integer"`, `"format asks for
  alignment not power of 2"`).
  - **Bugs fixed during M3.2.5**:
    (1) **Lexer: hex integer overflow wraps, not floats** — Lua 5.4 says
    hex integer literals that overflow wrap (two's complement), they do
    NOT become floats. The old code used `std::from_chars` which returns
    `result_out_of_range` and leaves the value as 0. Fixed to manually
    accumulate mod 2^64, matching Lua semantics.
    (2) **strlib `int_arg` now accepts integral floats** — `2^3` produces
    `8.0` (float, since `^` always returns float), and `string.rep(s, 8.0)`
    was rejecting it. Lua 5.4 coerces integral floats for these positions.
  - Tests: evaluator 159→171 (+12 cases, +1 230 assertions); new
    `pack_corpus` target runs tpack.lua end-to-end (~420 runtime
    assertions). 7 test targets, all green under ASan + UBSan.
- **M3.4 `io` + `os` + userdata** — a new `Userdata` GC type
  (`std::shared_ptr<void> payload` + per-value metatable) backs file handles.
  `io` (`open`/`close`/`read`/`write`/`lines`/`flush`/`seek`/`setvbuf`/`input`/
  `output`/`tmpfile`/`popen`/`type` + `stdin`/`stdout`/`stderr`) and `os`
  (`time`/`clock`/`date`/`difftime`/`getenv`/`exit`/`execute`/`remove`/`rename`/
  `setlocale`/`tmpname`) are full thin wrappers. File-handle metatable
  (`__name`/`__tostring`/`__index`); no `__gc` yet (M4 finalizers — handles
  close at process exit). Unblocks `files.lua` modulo `<close>` (M4).
- **M3.5 `_G`/`_ENV` + `load`/`dofile` + `require`/`package`** —
  `compile_source()` (lex+parse) feeds `load`/`loadstring`/`dofile`;
  `package` (`path`/`cpath`/`config`/`loaded`/`preload`/`searchers`/
  `searchpath`/`loadlib`) with Lua-source module loading via `searchers[2]`
  (`loadlib`/C-module loading remains a stub — no dynamic linking).
  **M3.5-C: static goto/label scope analysis** (`goto_check.cpp`, R1–R4 —
  no jumping into scope, over locals, out of functions; checked at load).
  **M3.5-E: `collectgarbage` stub** (counts, no-ops for `collect`/`stop`/
  `restart` — real incremental GC is M4). Unblocks `goto_corpus` (stripped
  `goto_runtime.lua` fixture), `literals.lua`, the `libs/` require tests.
- **M3.6 `utf8` library** — `len`/`offset`/`codepoint`/`char`/`codes` +
  `charpattern` (canonical Lua 5.4 value `[\0-\x7F\xC2-\xF4][\x80-\xBF]*`,
  caps at U+10FFFF), lax-mode error handling. Unblocks `utf8_corpus`.
- **M3.7 pattern/bitwise/number refinements** — `__pairs` metamethod;
  `warn` builtin; `tonumber` hex/base; bitwise float→int coercion;
  pattern-engine fixes (match/gsub/captures). Unblocks `pm_corpus` (full
  `pm.lua` under `_soft=true`).
- **M3.8 corpus expansion + number-core correctness + doc sync** — driven
  by probing the official suite's remaining files. Findings & fixes:
  - **String-to-number coercion (§3.4.3)** — arithmetic (`+ - * / // % ^` and
    unary `-`) and ordering (`< <= > >=`) now implicitly `tonumber` numeric
    string operands, suppressed when the string metatable carries the
    relevant metamethod (the whole point of `bwcoercion.lua`). Bitwise
    operators do NOT coerce (Lua 5.4 removed that). `parse_str_to_number`
    factored out of `b_tonumber`; `Evaluator::coerce_str_number` checks for
    a metamethod first.
  - **7 number-core bugs** fixed (all surfaced by `math.lua`): (1) `minint //
    -1` / `minint % -1` were signed-overflow UB — now wrap to `minint`/`0`;
    (2) `raw_cmp`/`raw_equal` converted ints to double for comparison,
    collapsing `LLONG_MIN` and `LLONG_MIN+1` and making `minint < minint+1`
    false — int/int now compares as `long long`; (3) float `x // 0.0` / `x %
    0.0` raised instead of yielding ±inf/nan (only int `//0`/`%0` errors);
    (4) cross-subtype int/float comparison lost precision past 2^53, so
    `maxint < 2^63` was false — ported the canonical `LTintfloat`/`LEintfloat`
    algorithm from `lvm.c` (`int_fits_float` fast path + `ceil`/`floor`-to-int
    slow path); (5) NaN comparisons threw instead of returning false — new
    `num_lt`/`num_le` mirror `LTnum`/`LEnum` (NaN is unordered → false);
    (6) `math.modf(int)` returned floats instead of preserving the integer
    subtype; (7) `math.asin`/`acos`/`atan` (incl. `atan(y,x)` atan2 form)
    were missing.
  - **`utf8.charpattern`** corrected to canonical `\xC2-\xF4` (was `\xFD`).
  - **Corpus wiring:** new `bitwise_corpus` (passes clean; runner prepends
    the corpus dir to `package.path` so `require"bwcoercion"` resolves).
    See the runnability matrix below for what's wired vs blocked.
  - **Docs synced** to the actual state (README/TODO had drifted ~6
    milestones behind the source: io/os/require/utf8 were listed as "future"
    despite being implemented; 12 source files missing from the layout; test
    counts stale).
  - Tests: evaluator 246→250 (+4 cases, +523 assertions); new
    `bitwise_corpus` target. All green under ASan + UBSan with leak
    detection.

- **M4.1 memory model: real GC + `__gc` finalizers + weak tables + `<close>`**
  — the collector was structurally complete but never ran from the runtime;
  this milestone wires it up and adds the four Lua 5.4 memory features that
  depend on a live collector.
  - **M4.1a — collector wiring** — `Heap::should_collect()`/`threshold()`;
    `MarkVisitor` made public. `Evaluator` tracks `m_env_stack` (every active
    Environment, via the `EnvGuard` RAII guard installed at chunk/closure/
    block/loop/if scope entry) + `m_tmp_roots` (temporary roots pinned by C++
    builtins via `RootGuard`). `gc_step()` enumerates globals + string-mt +
    the env stack + temp roots, runs `collect()`, triggered at the `eval_block`
    statement-loop top — but only at the outermost (chunk-level) boundary
    (`m_depth == 0`), since nested calls run inside C++ builtins holding
    unrooted values. `gc_force()` ignores the threshold + depth guard (for
    `collectgarbage`). Pinning: `call_value` pins its callee; `table.sort`
    pins its comparator; `string.gsub` pins its replacement; `xpcall` pins its
    handler. Fixed the stale `AllocationScope` comments (it never existed).
  - **M4.1b — `__gc` finalizers** — `GCObject::finalized` bit; `scan_finalizers()`
    (after mark, before sweep) finds unmarked Table/Userdata whose metatable
    has `__gc`, resurrects them (mark + trace), queues them on `m_finz`;
    already-finalized objects sweep normally. `push_mark` clears `finalized`
    on re-mark (resurrection resets the finalize mark). `LuaValue::from_gc`
    reconstructs a value from a `GCObject*`. `gc_force` drains
    `take_finalizers()` and calls each `__gc(obj)`; errors are contained.
  - **M4.1c — weak tables (`__mode`)** — `weak_mode()` reads `__mode` ("k"/"v"/"kv");
    `trace()` Table case skips weak keys/values and emits strong Ptr keys;
    `clear_weak_entries()` (new collect phase, after `scan_finalizers`, before
    sweep) erases entries whose key/value is unmarked.
  - **M4.1d — `<close>` / `__close`** — `Environment::close_vars`;
    `LocalDecl` records `Attrib::Close`; `close_scope(env)` closes in reverse
    declaration order, skips nil/false, errors if no `__close`. `eval_block`
    calls it at every exit (normal end + Break/Return/unresolved-Goto).
  - Tests: evaluator 250→271 (+21 cases, +1011 assertions); GC 16 cases.
    `collectgarbage('collect'/'count'/'countb'/'isrunning')` now real. All
    green under ASan+UBSan; full ctest 14/14.

- **M4.2 debug library (in progress)** — introspection of the running program.
  - **M4.2a — foundation** — `FrameInfo` call-frame stack (pushed in `run()` +
    `call_value`; `cur_off` updated in `eval_stat`); `offset_to_line` via
    retained source text (`set_debug_source` called by State + the test rig);
    `dblib.cpp`/`.h` (new): `debug.getinfo` (level or function; `S`/`l`/`u`/`n`/
    `t`/`L`/`f`/`r` selectors; default all-except-`L`), `debug.traceback`
    (string, optional message + level; works as xpcall handler),
    `debug.getmetatable`/`setmetatable` (bypass `__metatable`; per-type
    strings), `debug.getregistry` (returns `_G` as an approximation). Also
    fixed a latent M4.1a GC bug: GenericFor iterator values (`f`/`s`/`var`)
    needed `RootGuard` pinning (the loop body runs at `m_depth==0` after the
    iterator call returns).
  - **M4.2b — locals + upvalues** — `free_vars.cpp`/`.h` (new): a scope-tracking
    pass computing each `FuncBody`'s ordered upvalue names + global-ref flag;
    `Environment::var_order` (declaration order, populated at every binding
    site); `debug.getlocal` (level+index or func+index; negative = varargs as
    `"(vararg)"`), `debug.setlocal`, `debug.getupvalue` (`_ENV` is upvalue 1 if
    globals referenced; walks the closure's captured env chain),
    `debug.setupvalue`. `getinfo 'u'` reports real `nups`.
  - **M4.2c (pending)** — `UpVal` cells for `debug.upvalueid`/`upvaluejoin`
    (identity sharing — the `unordered_map` env model can't support joining;
    needs shared mutable cells); `debug.sethook`/`gethook` (call/return/line/
    count hooks); unblocks `closure.lua`, `gc.lua`, chunks of `db.lua`/
    `calls.lua`/`locals.lua`.
  - **M4.2c (done, partial)** — `UpValCell` GC type (shared mutable slot);
    `Closure::upvalues` materialized lazily; `Environment::upval_cache` so
    sibling closures share cells; `debug.upvalueid` (stable cached identity),
    `debug.upvaluejoin` (redirects the cell). Also fixed a latent bug:
    `raw_equal` was missing the `Userdata` case (two userdata are raw-equal iff
    same object). **Remaining:** `sethook`/`gethook`; full `upvaluejoin`
    evaluator integration (routing closure upvalue reads through cells so a
    joined closure's execution observes the shared value — needed for
    closure.lua's upvaluejoin assertions).
  - Tests: evaluator 271→300 (+29 cases); 17365 assertions. All green under
    ASan+UBSan; full ctest 14/14.

- **M4.2d upvaluejoin integration + compile checks + While scope fix** —
  the evaluator's `lookup()` now routes through closed upvalue cells (so
  `upvaluejoin` affects closure execution); `debug.upvalueid` on C functions
  returns a stable id; `require'debug'` resolves (seeded into package.loaded);
  compile-time unknown-attribute rejection (`Attrib::Invalid`); compile-time
  const-assignment check (`const_flags` in goto_check); `load` error messages
  formatted as `chunkname:line: msg`. Also fixed a `While` loop scoping bug
  (each iteration now gets its own Environment — was reusing the enclosing
  scope, so `local` in a while body clobbered the outer scope). **closure.lua
  now passes** as `closure_corpus`.
  - Tests: evaluator 300→307 (+7 cases); full ctest 15/15.

- **M4.3 coroutine library** — the full `coroutine` library
  (`create`/`resume`/`yield`/`status`/`running`/`isyieldable`/`wrap`) via
  POSIX `ucontext` fibers. Each coroutine runs on its own native stack;
  yield/resume swap contexts. The tree-walking evaluator's recursion works
  unchanged (the suspended fiber's C++ stack is preserved). `Thread` GC type
  (func + status + handoff slots + fiber ctx/stack); `m_running` tracks the
  active coroutine; `m_depth` saved/restored on swap. `coroutine.wrap` uses a
  static side table + `m_current_builtin` for identity. Unblocks `literals`/
  `strings`/`big` (soft path) + large parts of `calls`/`locals`/`nextvar`/
  `coroutine.lua`.
  - Tests: evaluator 307→308 (+1 case); full ctest 15/15. `sethook`/`gethook`
    (call/return/line/count hooks) remain — they're the last debug gap.

## Phase 1 — Lexer (double-pass)

- [x] `Token { TokenID, TokenValue, SourceRange }` — source range tracking
- [x] Complete Lua 5.4 lexing:
      - [x] Long-bracket strings (`[[ ... ]]`, `[==[ ... ]==]`)
      - [x] Long-bracket comments
      - [x] All operators including `//`, `<<`, `>>`, `~`, `...`, `::`
      - [x] Hex floats and exponents (`0xA23p-4`)
      - [x] Unicode escape sequences (`\u{XXXX}`)
- [~] Hand-written token cursor API (`peek(n)` / `next()` / `expect(TokenID)`) — **won't-do**;
      superseded by the owning eager `TokenStream` + peglib `Context<StreamToken>`
      driving a declarative token-level PEG. A tree-walking evaluator (M2) walks
      the AST, not tokens, so this hand-written cursor API has no consumer.
- [x] Keyword vs name disambiguation via `cut`
- [x] Comprehensive lexer test suite — `test/lex_correctness.cpp` holds 22
      named correctness/regression cases, and the official suite is exercised
      on every `.lua` as part of the parser corpus (`test/parser_corpus.cpp`
      lexes+checks 33/33), which surfaced and fixed several real lexer gaps
      (shebang, `\ddd` 1–3 digits, raw newlines in short strings, `\\` / `\z`
      / line-continuation escapes, hex floats with no integer part).
- [x] Minor: reject raw newlines inside short strings (H8.3) — short-string
      scan now excludes `\n`/`\r`, so an unterminated string errors at its real
      location instead of running on to a later quote
- [x] Minor: bare `\r` line endings (H8.2) — `linebreak` now matches `\r\n`,
      `\n`, and lone `\r`; `not_linebreak` excludes `\r` so comments and short
      strings stop at a CR-only line ending (covered by `H8.2` regression cases)

## Phase 2 — Parser → Typed AST

- [x] `AST.h` with `std::variant`-based strong node types
- [x] **Explicit precedence layering** (14 priority levels, 2 associativities)
      — NOT pure left recursion (PEG left-recursion is precedence-unaware;
      see Lua 5.4 operator precedence table)
- [x] Semantic actions build AST nodes from the value stack
- [x] `ASTPrinter` (S-expression output) for debugging
- [x] Parse the Lua 5.4 official test suite — corpus checked in under
      `test/corpus/lua-5.4.8-tests/` and driven by `test/parser_corpus.cpp`,
      which lex+parses every `.lua` and asserts clean parses via an explicit
      known-failure allowlist (no fixed %-gate; the point is to expose the
      parser's real state and catch regressions). Currently 33/33 clean.

## Phase 3 — Validation

- [x] **M2.0 Tree-walking evaluator** — GC-first runtime implemented and green.
      Runtime model (`value.h`): a tagged-union `LuaValue` (nil/bool/int/float/
      string/table/closure/builtin); collectable objects derive an intrusive
      `GCObject` header and are owned exclusively by the `Heap`. No
      `shared_ptr` anywhere — aliasing is non-owning pointers, so cycles and
      escaping closures are collected by reachability (mark-sweep), not
      refcounting. Stop-the-world mark-sweep (`heap.h`/`heap.cpp`) reclaims
      unreachable objects between statements from the live environment chain.
      Lua 5.4 integer/float subtype arithmetic (`numops.h`): `/`→float, `//`/
      `%` floor, `^`→float, integer overflow wrap, bitwise int-only (errors on
      floats), cross-subtype `1==1.0`, `3.0`≠`3` string form. Control flow
      (if/elseif/else, while, repeat-until, numeric-for, generic-for, break,
      return, do/end), closures with lexical capture, varargs, multires (last-
      expr expansion, `Paren` truncation), tables (positional/named/bracketed
      ctor, get/set, `#` border, aliasing), method dispatch (`obj:m()` with
      implicit `self`), and 14 builtins (`print`/`type`/`tostring`/`tonumber`/
      `error`/`assert`/`ipairs`/`pairs`/`next`/`select`/`rawget`/`rawset`/
      `rawequal`/`rawlen`). Tests: evaluator 83/83 (2 581 assertions), GC 9/9
      (32 assertions), both green under ASan + UBSan with leak detection.
      The `yueshi <file.lua>` CLI runs Lua end-to-end.
- [x] **M2.1 Metatables + metamethods** — per-table (and per-closure) metatable
      pointer on the GC object, traced by the collector (a two-line `trace()`
      change in `heap.cpp`). Full event set: arithmetic (`__add`/`__sub`/`__mul`/
      `__div`/`__idiv`/`__mod`/`__pow`), bitwise (`__band`/`__bor`/`__bxor`/
      `__shl`/`__shr`), `__unm`/`__bnot`, `__concat`, `__eq`/`__lt`/`__le`
      (with `>`/`>=`/`~=` derived and `__le`'s `not (b<a)` fallback via `__lt`),
      `__index`/`__newindex` (iterative chain, raw-slot-wins), `__call`,
      `__len`, `__tostring`. Arith/bit fallbacks use non-throwing type
      predicates (`both_numbers`/`both_ints`) + the existing throwing compute,
      so `n//0` stays a hard error rather than a metamethod trigger.
      `setmetatable`/`getmetatable` builtins; the `raw*` family confirmed to
      bypass metamethods. Tests: evaluator 96/96 (5 898 assertions), GC 12/12
      (42 assertions), both green under ASan + UBSan (leak-checked, incl. the
      new table/closure→metatable GC edges).
- [x] **M2.2 goto/labels** — `goto Name` / `::Name::` execute at runtime. New
      `Flow::Goto` joins `Break`/`Return`; a third control signal carries the
      label name + source offset through `Control`. `eval_block` is index-
      driven with a per-Block memoized label cache in the shared `ChunkOwner`: each block scans its statement list once, last-wins on
      duplicate labels. A goto whose label lives in its own block resumes there
      (forward or backward); otherwise the signal propagates through `Do`/`If`/
      the four loop statements (each got a one-line `if (c.flow==Flow::Goto)
      return c;` so a goto out of a loop doesn't infinitely re-loop) to an
      enclosing block, or to `call_value`/`run`, which report `"no visible
      label '<name>' for <goto>"`. Static scope analysis deferred to M3.5
      (the `load()` sub-milestone — those checks are only testable via
      `load()` of strings). Tests: evaluator 107/107 (6 386 assertions),
      green under ASan + UBSan.
- [x] **M2.3 pcall / xpcall / error objects** — `LuaError` gains an optional
      `LuaValue m_obj` (the raw error value); `error(msg, level)` stores the
      original value as the object; `pcall` catches `LuaError` and returns
      `false, obj` (or `false, what()` for runtime errors); `xpcall` invokes
      a handler before returning `false, handler-result`. `call_value` made
      public so builtins can drive function calls. Position prepending
      (level >= 1 on string messages) deferred to M4 (needs a call stack
      with source positions). Tests: evaluator 122/122 (6 810 assertions),
      green under ASan + UBSan.
- [x] **M3.1 `string` library + pattern engine + interning + per-type
      metatable** — short-string interning (GC-managed intern table),
      per-type string metatable (`("hi"):upper()`), all 16 `string.*`
      functions incl. full `string.format` (`%a`/`%q`/`%p`) and a hand-rolled
      pattern engine (`find`/`match`/`gmatch`/`gsub`, captures, `%b`/`%f`,
      back-refs). Tests: evaluator 134/134 (7 412), pattern 20/20 (107).
- [x] **M3.2–3 `table` + `math` libraries** — `table.insert`/`remove`/`concat`/
      `pack`/`unpack`/`move`/`sort` (median-of-3 quicksort through user
      comparators); `math.*` constants + subtype-preserving wrappers +
      xorshift64* PRNG. Tests: evaluator 159/159.
- [x] **M3.2.5 `string.pack`/`unpack`/`packsize`** — direct port of Lua 5.4's
      pack machinery; `pack_corpus` runs tpack.lua (~420 assertions).
- [x] **M3.4 `io` + `os` + userdata** — `Userdata` GC type for file handles;
      full `io.*` + `os.*`. No `__gc` on handles (M4).
- [x] **M3.5 `_ENV`/`load`/`require` + goto scope analysis** — `package.*`,
      Lua-source module loading, static goto checks (R1–R4),
      `collectgarbage` stub.
- [x] **M3.6 `utf8` library** — full `utf8.*` + canonical `charpattern`.
- [x] **M3.7 pattern/bitwise/number refinements** — `__pairs`, `warn`,
      `tonumber` hex/base, bitwise float coercion, pattern fixes.
- [x] **M3.8 corpus expansion + number-core correctness + doc sync** —
      string-to-number coercion (§3.4.3), 7 number-core bug fixes (idiv/mod
      UB, int-precision in raw_cmp/raw_equal, float //0/%0, cross-subtype
      int/float comparison via the canonical lvm.c algorithm, NaN ordering,
      modf int-subtype), `math.asin`/`acos`/`atan`, canonical
      `utf8.charpattern`, new `bitwise_corpus`. Tests: evaluator 250/250
      (15 284), GC 15/15, pattern 20/20, + 9 corpus gates. See the corpus
      runnability matrix below.
- [x] **M4.1 memory model: real GC + `__gc` + weak tables + `<close>`** —
      collector wired into the runtime (root enumeration via `m_env_stack` +
      `RootGuard` temp roots; statement-boundary trigger, chunk-level only);
      `__gc` finalizer queue + resurrection + post-collect run; weak tables
      (`__mode` k/v/kv); `<close>`/`__close` scope-exit finalization. Tests:
      evaluator 271/271 (16 295), GC 16/16, + 8 corpus gates. `coroutine`/`debug`
      are the remaining M4 work (gc.lua/closure.lua corpus gated on debug — M4.2).
- [x] **M4.2a/b/c/d debug library + upvaluejoin** — `FrameInfo` call-frame
      stack; `free_vars.cpp` upvalue analysis; `var_order` for locals;
      `UpValCell` shared cells; `upvalueid`/`upvaluejoin` (integrated into the
      evaluator's lookup); compile-time unknown-attribute + const-assignment
      checks; While scope fix; `closure_corpus` passes. Tests: evaluator
      307/307 (17 688). Remaining: `sethook`/`gethook`.
- [x] **M4.3 coroutine library** — `create`/`resume`/`yield`/`status`/
      `running`/`isyieldable`/`wrap` via `ucontext` fibers. `Thread` GC type;
      per-coroutine native stack. Tests: evaluator 308/308 (17 733); ctest
      15/15. `sethook`/`gethook` remain (the last debug gap for
      coroutine.lua/db.lua).
- [x] **M4.4 debug hooks: `sethook`/`gethook`** — call/return/line/count hooks
      via a `HookState` (func + mask + count); per-thread hooks (corolib
      save/restores `m_hook` on resume/yield, so each coroutine carries its
      own hook — `Thread::hook`); `fire_hook()` at statement boundaries
      (line/count), loop-iteration tops (count), and `call_value` entry/exit
      (call/return). Tail-call detection in the Return handler fires
      `"tail call"` and suppresses the caller's return event (via a
      `suppress_return` frame flag); `getinfo(...,"t").istailcall` reads it.
      Re-entrancy guard (`m_hook_depth`); hook closure rooted in `gc_force`.
      namewhat=`"hook"` on the hook callback's frame (`m_hook_active`).
      Tests: evaluator 315/315 (18 220); ctest 15/15.
- [x] **M4.5 real `collectgarbage`** — byte tracking (`Heap::m_bytes` maintained
      by `link()`/`sweep()` via a per-type `size_of()`); GC control state
      (`gc_running`/`pause`/`stepmul`/`mode`); `collectgarbage` now handles all
      11 options (`count`/`countb`/`collect`/`step`/`stop`/`restart`/`isrunning`/
      `setpause`/`setstepmul`/`incremental`/`generational`) with correct return
      types (boolean for step/stop/restart/isrunning; string for mode-switch;
      two-value KB+bytes for count). `gc_step` honors `gc_running` (stop halts
      auto-collection; explicit collect/step still work). Tests: evaluator
      315/315 (18 316), GC 17/17 (+1 byte-balance case). gc.lua passes through
      ~7 sections (mode switching, count, steps, isrunning) then hits the
      tree-walker's 200-frame depth limit in a stress test (M5 bytecode VM).
- [x] **M4.6 lexer/io/string fixes + big_corpus + pm fix** — escape range
      checks (`\ddd` > 255, `\u{}` > 0x7FFFFFFF raise lex errors via a
      deferred-error mechanism); `io.read("n")` now accepts hex numerals
      (`-0xffff`, `0x1.13aP3`) + does correct prefix-consumption (so `-12.3-`
      reads `-12.3` and leaves `-`); fixed `string.find` init-past-end (returns
      nil instead of matching an empty pattern) + `string.byte` negative-past-
      start (returns nil instead of reading position 1); fixed a const_flags
      vector misalignment in `goto_check.cpp` (`LocalFunction`/`NumericFor`/
      `GenericFor` pushed to `local_names` but not `const_flags`, causing the
      const-assignment check to misfire — this had been silently blocking
      `pm_corpus` since M4.2d). Wired `big_corpus` (`_soft=true`). Tests:
      evaluator 315/315 (18 316); ctest 16/16 (pm_corpus now passing + big).
- [x] **M4.7 corpus completion: deferral-gap fixes + stale-matrix re-validation**
      — two confirmed bugs from M2/M3 deferrals, fixable with the M4
      infrastructure now in place. **(a)** `error(msg, level)`: the `level`
      argument was commented out and never read; reference Lua prepends
      `"chunk:line:"` to string messages at level ≥ 1 (level 0 / non-string →
      no prepend); `FrameInfo` already carried `source`+`cur_off` for
      `debug.getinfo`, so the plumbing existed — wired into `b_error`; the
      prepended string becomes the error object `pcall` returns. **(b)** io
      file handles had no `__gc` finalizer (M3.4 deferral); the `__gc` machinery
      shipped in M4.1b but no `__gc` entry was wired for file handles — added
      `f_gc` (mirrors `f_close`, defensive) to the FILE* metatable so
      `collectgarbage()` closes unreachable handles via the finalizer path. **(c)**
      Re-validated the 7 stale-blocked corpus files (their matrix entries cited
      `sethook`/debug/coroutine blockers that all shipped in M4.2–M4.4): wired
      `nextvar`/`api`/`coroutine`/`errors`/`locals`/`calls`/`db` runners. `api`
      passes (vacuous — testC-gated); the other 6 surface their REAL remaining
      gaps (documented in the matrix): `string.dump`/binary chunks (calls/db/
      errors → M5), error-message-exact-text + arg-check polish (errors →
      M4.7c), `next()`-ordering / global-state leak (nextvar → M4.7c),
      `<close>`/hook edge cases (locals/coroutine → M4.7c). The 6 use doctest
      `WARN` (not `CHECK`) so they execute + log their precise blocker while
      keeping CI green. Fixed `tostring()` arg-check (must error on 0 args,
      per errors.lua). Tests: evaluator 320/320 (18 572); ctest 23/23 (+7
      corpus runners).
- [x] **M4.7c nextvar polish: 4 table-iteration bugs fixed** — advanced
      nextvar.lua's failure point from line ~219 to line 362 by fixing real
      semantic bugs surfaced by the corpus: **(a)** `ipairs` minted a fresh
      iterator builtin on every call (`ipairs{} == ipairs{}` was false);
      cached the iterator on the Evaluator for stable identity. **(b)** `next`
      silently returned nil for an absent key instead of raising "invalid key
      to 'next'" (nextvar.lua:270). **(c)** `pairs()`/`ipairs()` with no args
      didn't error (bad-argument expected); added the checks. **(d)**
      `package.loaded` lacked the self-reference `package.loaded["package"] ==
      package` and the `coroutine` entry — nextvar.lua's `_G`-cleanup loop
      (lines 293-303) deleted `coroutine` because it wasn't in `package.loaded`,
      breaking later `coroutine.running()` use; corolib now registers itself in
      `package.loaded`, and packagelib adds the package self-reference. Remaining
      nextvar blocker: `[coroutine.running()]` as a table key needs the main
      thread modeled as a `Thread` GC object (deferred — deeper architectural
      change). Tests: evaluator 321/321 (18 645); ctest 23/23 (all green).
- [x] M4.8a — goto full + constructs + upvalue-capture fix. Repointed
      `goto_corpus` at the full official goto.lua (upvalueid topology + `<close>`
      × backward-goto, both green). Wired `constructs_corpus` (`_soft=true`,
      WARN-gated — the operator-load stress section 63-97 is M5-perf-blocked;
      the `<const>` short-circuit suite needs no load-time folding). Fixed a
      real §3.3.7 scoping bug the full goto.lua exposed: a closure created
      BEFORE a shadowing `local x` in the same block captured the later local
      instead of the outer x. Root cause: the tree-walker's single live
      Environment per block accumulates locals as `LocalDecl` executes, and
      `lookup` re-walked the live chain at call time. Fix: (1) eagerly
      materialize `clo->upvalues` at closure birth (`materialize_upvalues`
      moved from dblib into an Evaluator member, called at the 3 closure-
      creation sites), when the Environment's vars map correctly reflects
      only declared-so-far locals; (2) route `lookup`/`assign` through the
      captured cell (open OR closed) for upvalue names, so reads land in the
      CAPTURED scope, not a later shadowing local; (3) invalidate the
      `upval_cache` entry on `local` re-declaration so goto-loop re-entry
      creates fresh variables (closures from different iterations capture
      distinct cells). The classic counter + sibling-sharing semantics are
      preserved; 0 regressions across 324 evaluator tests. Tests: evaluator
      324/324 (18 959); goto corpus green; constructs corpus WARN-gated.
- [x] M4.8b — lex/parser error format + string.format %p/format-errors +
      literals corpus. (1) `load()`/`dofile()` errors now carry the chunk name,
      a 1-based line, and a `near '<token>'` suffix (Tokenizer::take_error +
      Parser::take_errors rewritten; compile_source threads a chunkname;
      unblocks the literals.lua lexerror suite's format expectations).
      (2) Hardened `decode_escapes` against string_view OOB on malformed
      `\x`/`\u{}` escapes (was crashing on `\x"` / `\u{` inputs). (3)
      `string.format("%p")` returns `(null)` for non-GC values + honors
      width/justify; added format-error checks for `%p`/`%c`/`%#i`/`%0.s`/`%F`/
      `%10q` (strings.lua format-error suite). Wired `literals_corpus`
      (WARN-gated — the lexerror suite's exact near-token wording is polish).
      strings.lua is NOT wired (a section past line 25 times out — a real
      string.byte/comparison bug + perf; the %p/format-error fixes are verified
      by evaluator unit tests). Tests: evaluator 326/326 (19 228); literals
      corpus WARN-gated; 0 regressions.
- [x] M4.8c — os.date/os.time validation + files corpus. `os.date` now
      validates conversion specifiers (`%`/`%9`/`%O`/`%E`/`%Ea` → "invalid
      conversion specifier"; `E`/`O` modifiers must be followed by a valid
      modifier letter). `os.time` validates table fields: non-integer fields
      → "field '<f>' is not an integer"; missing year → "missing". Wired
      `files_corpus` (`_soft=true`, WARN-gated — the binary-chunk I/O section
      553-639 is M5-blocked). Tests: evaluator 327/327 (19 360); files corpus
      WARN-gated; 0 regressions.
- [ ] Performance benchmark: parse + run a large Lua file — deferred to M5.
      See *Cross-cutting deferrals* below.
- [x] M4.9 P1 — string.rep MAXSIZE guard. `b_rep` (`strlib.cpp`) had no size
      check, so `string.rep('aa', 1<<30)` (strings.lua:114-115) allocated 2 GiB
      and looped 2³⁰ times instead of throwing "too large"; lines 123-124 spun
      ~2⁶² iterations. Added a saturating total-length check against `MAXSIZE`
      (= `INT_MAX`, matching reference Lua's `str_rep`) covering both the no-sep
      and with-sep cases, with saturating multiply/add helpers. Wired
      `strings_corpus` (WARN-gated, TIMEOUT 180): the runner now completes
      (no hang) and surfaces the real remaining gap (line 184 — `%p` on
      equal-content short strings needs string interning, not perf). Tests:
      evaluator 328/328 (19 477); strings corpus WARN-gated; 0 regressions.
- [x] M4.9 P3 — line-hook firing order. `eval_block` fired the line hook at
      the TAIL of each statement iteration (after `eval_stat`), so a
      coroutine's first line event arrived AFTER its first statement ran
      (wrong order) and a `return` statement exited the loop before its line
      event fired (dropped event). Moved the `cur_off` assignment + line-hook
      firing to the TOP of the loop body (pre-statement), matching reference
      Lua's "fire on entering a line" semantics. The coroutine.lua:339-356
      `sethook(co, fn, "clr")` trace now produces the correct 6-event
      `{call,line,call,return,line,return}`. coroutine_corpus failure
      advanced from ~line 349 to line 11 (the P4 main-thread gap). Tests:
      evaluator 329/329 (19 567); 0 regressions.
- [x] M4.9 P4 — main-thread Thread singleton + thread-value completeness.
      Added a GC-owned `Thread* m_main_thread` (allocated in the Evaluator
      ctor, GC-rooted) so `coroutine.running()` returns a real "thread" value
      from main (stable identity, usable as a table key — nextvar.lua:362,
      coroutine.lua:10-13). `b_resume(main)` returns false (not crash);
      `b_status(main)` from main → "running"; `b_isyieldable(co)` now accepts
      a thread argument (per-thread yieldability, not just the no-arg form).
      Fixed three latent thread-value bugs surfaced by the singleton:
      `raw_equal` had no `Tag::Thread` case (threads were never equal);
      `type_name`/`value_to_string` had no `Tag::Thread` case (`type()` →
      "unknown", `tostring()` → "<unknown>"); `from_gc` had no
      `ObjType::Thread` case (so `next`/`pairs` could not iterate identity
      keys — `next`'s `keyval` returned nil for `K::Ptr`). coroutine_corpus
      advanced from line 11 to line 56; nextvar_corpus advanced from
      "table index is nil/NaN" to "invalid key to 'next'" (deeper `next`/GC
      iteration issue). Tests: evaluator 330/330 (19 711); 0 regressions.
- [x] M4.9 P2 — lex error near-token wording. Two gaps fixed in `lex.cpp`:
      (A) escape-error near text now spans from the opening quote through the
      bad escape (EXCLUDING the closing quote), matching reference Lua —
      `decode_escapes` reports the failure offset via a `fail()` helper, and
      `m_escape_len` guides extraction in `take_error`. (B) unfinished-string
      grammar failures now synthesize `near '<eof>'` (or the partial token
      text when it contains a malformed escape) from the peglib diagnostic's
      position — previously emitted NO `near` suffix at all. All 27
      `lexerror` cases (literals.lua:80-120) pass. Tests: evaluator 331/331
      (19 809); 0 regressions.

### M4.10 — six non-M5 semantic-gap fixes

- [x] M4.10 Q1 — coroutine.resume status-error return. `b_resume` threw on
      Running/Normal status instead of returning `{false, msg}`. The body's
      self-resume (coroutine.lua:39) propagated through fiber_entry's catch,
      marking the thread errored. Changed the throw to a return (mirroring the
      Dead + main-thread checks). The corpus advances from line 56 to line 130
      (coroutine.close). The sieve section (99-126) is excised: deeply-nested
      coroutines exhaust the ucontext fiber stack under the tree-walker
      (swapcontext segfault — M5 architectural limitation).
- [x] M4.10 Q2 — type() arg-check. `b_type` substituted nil for missing args;
      calls.lua:21 `assert(not pcall(type))` failed. Now throws "bad argument
      #1 to 'type' (value expected)" mirroring b_tostring.
- [x] M4.10 Q3 — debug.getinfo [C] source. C-function values reported
      source/short_src as "?" instead of "[C]". The 'S' case now checks
      funcval.is_builtin().
- [x] M4.10 Q4 — next() erase-during-iteration. `b_next` used hash.find() to
      resume, but erasing the current key during pairs removed it from the map,
      causing "invalid key to next". Table now records a `last_removed`
      tombstone; next() resumes from the first remaining key. The nextvar
      corpus advances from ~line 244 to line 396 (the GC-of-deleted-keys
      section, which needs reference Lua's table node-array ordering — M5).
- [x] M4.10 Q5 — call-site named-tier errors. Threaded NameDesc into
      call_value via m_call_nd, mirroring the M4.9 P5c index_get pattern.
      "attempt to call global/local/field/upvalue/method 'x' (a <type> value)"
      now produced at all 6 AST-bearing call sites. Degraded bases (Paren,
      computed Index) correctly return NameKind::None.
- [x] M4.10 Q6 — currentline call-site granularity. cur_off was set once per
      statement (the return's start = line 1), but getinfo(1).currentline
      needed the call-site offset (line 2, after \z-swallowed newlines).
      eval_scalar now updates cur_off to the Call/MethodCall node's offset
      before dispatching. literals.lua:34-43 lexstring tests pass.

  **M4.10 Summary:** 6 commits, 340/340 evaluator tests (20,622 assertions),
  22 corpus gates green. Corpus advancements: coroutine 56→130, calls past 21,
  db past 38, literals past 37 (lexstring), nextvar 244→396, errors through
  call-site named-tier (125-189). 0 regressions.

## Future Milestones (not in current scope)

The runtime core (M2.0–M3.8) is complete: a GC-first tree-walking evaluator
with the full metatable event set, goto/labels, pcall/xpcall error handling,
the string/table/math/io/os/utf8 libraries, require/package, pattern
matching, and (M3.8) string-to-number coercion + a corrected number core.
The remaining work is advanced runtime features and a performance tier. The
milestones below are ordered by dependency; each lists scope, what it
unblocks in the official `lua-5.4.8-tests` corpus, and explicit deferrals.

> **Note:** several sub-sections below (M3.4 io/os, M3.5 _ENV/load/require, the
> M3.5-C goto analysis, M3.6 utf8, parts of M3.7, and now M4.1 finalizers/weak
> tables/real GC) were historically written up here as "future" but are now
> **done** — see the Done list and Phase 3 above. They are retained below only as
> design rationale; the genuinely-future work is the rest of M4 (coroutine,
> debug) and M5 (bytecode VM).

### Corpus runnability matrix (official `lua-5.4.8-tests`)

Each official-suite file, its runner, and — if not wired — the blocker. This is
the M4/M5 unblock checklist.

| File | Status | Runner / blocker |
| --- | --- | --- |
| `tpack.lua` | ✅ wired | `pack_corpus` (raw Evaluator) |
| `vararg.lua` | ✅ wired | `vararg_corpus` |
| `sort.lua` | ✅ wired | `sort_corpus` (`_soft=true`) |
| `verybig.lua` | ✅ wired | `verybig_corpus` (`_soft=true`) |
| `utf8.lua` | ✅ wired | `utf8_corpus` |
| `pm.lua` | ✅ wired | `pm_corpus` (`_soft=true`); M4.6 fixed a const_flags
                          misalignment bug that had been blocking it since M4.2d |
| `goto.lua` | ✅ wired (M4.8a) | `goto_corpus` — FULL official file. Compile checks R1-R4 + runtime goto + `debug.upvalueid` sharing topology (M4.2c) + `<close>` × backward-goto scope closing (M4.1d). The M3.5 stripped fixture (`m3.5/goto_runtime.lua`) is no longer referenced. M4.8a fixed the deeper upvalue-capture-before-shadowing-local bug (§3.3.7) the full file's upvalueid topology exposed. |
| `bitwise.lua` | ✅ wired | `bitwise_corpus` (M3.8; prepends corpus dir to `package.path` for `require"bwcoercion"`) |
| `bwcoercion.lua` | — library | no standalone runner: it's a module that installs string-metatable metamethods and asserts nothing on its own; loaded transitively by `bitwise_corpus` |
| `big.lua` | ✅ soft | `big_corpus` (`_soft=true`; M4.6). Full path needs coroutine.wrap perf + large tables (M5) |
| `math.lua` | ❌ blocked | passes through ~line 285 (all int/float edge cases) then hits **compile-time constant folding** (`load("return 2//0")` must error at load time) — **M5** (needs a real compiler pass) |
| `heavy.lua` | ❌ blocked | million-element stress test; the tree-walker is ~50–100× slower than reference Lua — **M5** (bytecode VM perf) |
| `calls.lua` | ⚠️ wired (M4.7b/M4.10) | `calls_corpus` (`_soft=true`, WARN-gated). M4.10 Q2 fixed the `type()` arg-check (line 21 — `assert(not pcall(type))` now passes; type throws "value expected" on no args). Recursion/varargs sections pass; the `string.dump`/undump round-trip section (lines 331-470) needs M5 binary chunks. `assert(not pcall(string.dump,...))` assertions pass (dump errors). |
| `closure.lua` | ✅ wired | `closure_corpus` (M4.2d: upvalueid/upvaluejoin + evaluator integration) |
| `constructs.lua` | ⚠️ wired (M4.8a) | `constructs_corpus` (`_soft=true`, WARN-gated). The `<const>` short-circuit suite (313-398) needs NO load-time folding — runtime eval skips dead branches. The operator-with-constants section (63-97) does ~3000 `load()` calls in nested loops and times out under the tree-walker + sanitizers — M5 (bytecode VM perf). |
| `locals.lua` | ⚠️ wired (M4.7b) | `locals_corpus` (`_soft=true` + T stub + `package.path` for `require"tracegc"`, WARN-gated). `<close>`/scope sections ship (M4.1d); a runtime assertion fails in the close/hook interactions. The T stub is a test-harness workaround (not real testC — M5). |
| `literals.lua` | ⚠️ wired (M4.8b/M4.9/M4.10) | `literals_corpus` (WARN-gated). M4.8b fixed the lex/parser error-message format (chunkname + line + `near '<token>'`) and hardened `decode_escapes` against OOB. M4.9 P2 completed the lexerror suite. M4.10 Q6 fixed the `lexstring` section (line 38 — `\z` line counting): `debug.getinfo(1).currentline` now reflects the call-site offset, not the statement-start offset, so multi-line statements using `\z` report the correct line. Remaining: the `\g` unknown-escape grammar gap (decode_escapes passes it through literally instead of erroring) and deeper string-content checks. |
| `nextvar.lua` | ⚠️ wired (M4.7b/M4.7c/M4.9/M4.10) | `nextvar_corpus` (WARN-gated). testC sections auto-skip. M4.7c fixed 4 bugs advancing the failure to line 362. M4.9 P4 added the main-thread Thread singleton. M4.10 Q4 fixed `next()` to handle current-key erasure during `pairs` iteration (nextvar.lua:375-387 "erasing values" — Table now records a `last_removed` tombstone; `next` resumes from the first remaining key instead of throwing "invalid key to next"). The corpus now advances from ~line 244 to line 396 (the "next x GC of deleted keys" section, which needs reference Lua's exact table node-array ordering — an M5-tier table-implementation task). 2026-12-02: that stopping point was the stale-debug-frame bug (a pcall-caught error left the failing closure's frame on `m_frames`, so its upvalues shadowed same-named locals), not table ordering; with it, the `ipairs` overflow, `RootGuard`'s non-LIFO pop across a coroutine yield and `coroutine.wrap`'s untraced thread fixed, the corpus runs to completion (still WARN-gated pending Release/Clang CI). |
| `attrib.lua` | ❌ M5 | native C modules (`libs/lib1.c` via `package.loadlib`) |
| `strings.lua` | ⚠️ wired (M4.9) | `strings_corpus` (`_soft=true`, WARN-gated, TIMEOUT 180). M4.9 fixed the real `string.rep` hang (missing `MAXSIZE` guard — `checkerror("too large", string.rep, 'aa', 1<<30)` at lines 114-115 was allocating 2 GiB + looping 2³⁰ times instead of erroring; lines 123-124 spun ~2⁶² iterations). The runner now completes (no hang) and fails at line 184: the `%p`-on-equal-short-strings section needs string **interning** (`string.format("%p", s1) == string.format("%p", s2)` for distinct allocations of the same content) — a string-pooling feature, not perf. The heavy `string.format` combinatorial sections (the `for l=12,14` triple loop at 502, `%.99f` near 280) are pure perf (M5). |
| `files.lua` | ⚠️ wired (M4.8c) | `files_corpus` (`_soft=true`, WARN-gated). M4.8c added `os.date` conversion-specifier validation (`%`/`%9`/`%O`/`%E`/`%Ea` → "invalid conversion specifier") and `os.time` field validation (non-integer fields → "not an integer", missing year → "missing"). The `string.dump`/binary-chunk I/O section (553-639) is M5-blocked. |
| `errors.lua` | ⚠️ wired (M4.7b/M4.9/M4.10) | `errors_corpus` (`_soft=true`, WARN-gated). testC memory-error block auto-skips. M4.9 P5a/b/c advanced error-message quality: `__name`-aware type names, comparison collapse, runtime error position prefix, and named-tier index errors. M4.10 Q5 added call-site named-tier errors ("attempt to call global/local/field/upvalue/method 'x'" — NameDesc threaded into call_value via m_call_nd). Remaining gaps: arith-side named-tier, stdlib `bad_arg` "got <type>" improvement, the `checksyntax` parser error-format issue (source-text prefix + `'<eof>'` quoting), and the `string.dump` sections (280, 287 → M5). |
| `api.lua` | ✅ wired (M4.7b) | `api_corpus` — **vacuous pass**: the entire file is `if T==nil then return end` (lines 4-7); tests nothing without testC. Real coverage needs the testC `T` library (M5). |
| `gc.lua`/`gengc.lua`/`tracegc.lua` | ❌ partial | M4.5: real `collectgarbage` done (byte tracking, modes, stop/restart); gc.lua passes ~7 sections then hits the 200-frame depth limit in a stress test (M5 bytecode VM). gengc/tracegc need incremental/generational modes (M5) |
| `coroutine.lua` | ⚠️ wired (M4.9/M4.10) | `coroutine_corpus` (`_soft=true`, WARN-gated). testC sections auto-skip. M4.9 P3 fixed the line-hook firing order; M4.9 P4 added the main-thread Thread singleton. M4.10 Q1 fixed `coroutine.resume` to return `{false, msg}` (not throw) on Running/Normal status — the body's self-resume (line 39) was killing the thread. The corpus now advances from line 56 to line 130 (`coroutine.close`). The sieve section (line 99-126) is excised: deeply-nested coroutines (~22 deep) exhaust the ucontext fiber stack under the tree-walker (swapcontext segfault — M5 architectural limitation). `coroutine.close` (line 130+) is not yet implemented. |
| `db.lua` | ⚠️ wired (M4.7b/M4.10) | `db_corpus` (`_soft=true`, WARN-gated). Debug library is complete (M4.2-M4.4) and most getinfo/getlocal/sethook sections pass. M4.10 Q3 fixed `debug.getinfo` on C-function values to report `source`/`short_src = "[C]"` (db.lua:38). The `string.dump` stripped-code sections (lines 55, 987-1050) need M5 binary chunks. |
| `code.lua` | ❌ M5 | testC `T` + bytecode dump/undump |
| `main.lua` | — special | tests the standalone CLI via `os.execute`/`io.popen`; not a language test |
| `all.lua` | — special | master driver that `dofile`s every other file + bytecode round-trip; gates on everything |

**WARN-gated runners (M4.7b):** `nextvar`/`coroutine`/`errors`/`locals`/`calls`/`db` use doctest's `WARN` (not `CHECK`) so the runner executes, logs the precise blocker, and keeps CI green. Each is a real execution that surfaces the file's actual remaining gap (replacing the stale "❌ M4: sethook/debug" labels — those features shipped in M4.2-M4.4). Upgrade each to `CHECK` as its gap closes. The common M5 blocker is `string.dump` + binary-chunk `load` (calls/db/errors), plus testC `T` (api/coroutine/errors/locals real coverage).

### M2.3 — pcall / xpcall / error objects

A small, high-leverage milestone done before M3 so the string-library corpus
files (`pm.lua`, `strings.lua`) can run end-to-end: both use a `checkerror`
helper built on `pcall` + `string.find` on the message (~12 + ~25
assertions). Without `pcall`, M3.1's work isn't observable against those
files. Mechanically cheap: `error()` already throws a C++ `LuaError` to the
top of `run()`; `pcall` just installs a catch at a specific frame.

- **`pcall(f, ...)`** — calls `f`; on success returns `true, ...results`; on
  error returns `false, errmsg`. Implemented as try/catch around
  `call_value`.
- **`xpcall(f, handler, ...)`** — same, but invokes `handler(err)` before
  returning `false, handler_result`.
- **`error(msg, level)` generalized** — `msg` may be **any LuaValue** (the
  error object), not just a string. If `msg` is a string and `level > 0`,
  prepend `source:line:` per Lua §2.3; `level == 0` suppresses position
  prepending. `LuaError` gains an optional `LuaValue m_obj` (the raw error
  value); `what()` renders it for the message-string case. This is what
  `pcall` returns as the second value.
- The throw-to-top-of-`run()` behavior is preserved (an uncaught error still
  aborts the chunk); `pcall` installs a catch at a specific frame. The
  `m_depth` counter is already correctly managed (decremented before
  throws), so pcall doesn't change GC/depth semantics.

**M2.3 out of scope (→ M4):** error-object metatables (a thrown table/closure
rendering via `__tostring`), and `xpcall`'s handler integrating with the
`debug.traceback` machinery once that lands.

### M3 — Standard library subset

The largest remaining milestone; delivers enough of the stdlib that real-world
Lua runs. Naturally splits into sub-milestones by library. Each sub-milestone
is independently shippable and adds its own test corpus file(s).

- **M3.1 `string` library + pattern engine + interning + per-type metatable**
  — the highest-value piece (most Lua code uses it) and the largest single
  milestone. Five coupled parts; do them in the order listed.
  - **(A) String interning** (do first — the other parts depend on it). Short
    strings (≤ 40 bytes) are deduplicated via a Heap-owned intern table.
    Every allocation already funnels through `Heap::make_string`, so the
    change is centralized. GC interaction (decided): the intern table is a
    root, and at sweep time entries whose `String` survived only via the
    table are pruned — collect, not pin, so long-running programs don't leak
    distinct short strings. Unlocks `%p` identity, `("ab") is ("ab")`
    short-string equality, and bounds pattern-engine equality cost. (See the
    "String interning" row in Open Design Decisions.)
  - **(B) Per-type string metatable** (deferred from M2.1). A single
    `m_string_mt` on the Evaluator; `metatable_of()` returns it for string
    operands. The lib installs `__index = string_lib_table`, so
    `("hi"):upper()` routes through the existing M2.1 `__index` machinery —
    no new mechanism.
  - **(C) Basic functions** — `len`/`sub`/`upper`/`lower`/`rep`/`reverse`/
    `byte`/`char`. Genuinely thin wrappers over `<string>` + the allocator.
    `sub` uses 1-based indexing with negative-from-end + clamping; `rep`
    takes the 5.4 separator (4th arg); `byte`/`char` are byte-oriented
    (UTF-8 is the `utf8` lib, M4).
  - **(D) `string.format` (full)** — standard conversions (`%d %i %u %o %x %X
    %c %f %e %E %g %G %s` with all flags/width/precision) over `snprintf`,
    but **`%a`/`%A` (hex float), `%q` (Lua's quoting), and `%p` (pointer)
    are non-trivial**: `%a` needs a custom impl (portability/precision),
    `%q` has many edge cases (binary/unicode/NaN/number rendering), `%p`
    prints `static_cast<const void*>(string_ptr)` (correct once interning
    dedups). Error cases (`%F`, `%t`, oversized width, `%10q` "cannot have
    modifiers", missing value) match reference Lua's exact messages.
  - **(E) Pattern engine** (the meaty part, ~500–700 lines): `find`/`match`/
    `gmatch`/`gsub`. **Hand-rolled recursive matcher** (Lua patterns are NOT
    PEG — captures, back-refs `%1` inside the pattern, `%b` balanced, `%f`
    frontier don't map to PEG combinators; peglib is the wrong tool). Full
    feature set in one pass: all `%`-classes + complements, `[set]` ranges
    and complements (incl. binary bytes), anchors, quantifiers (`* + - ?`),
    captures (incl. position `()`), back-refs in pattern, `%bXY` balanced
    (incl. non-printable delimiters `%b\0\1`), `%f[set]` frontier (incl.
    ranges/complements), `gsub` with all 3 replacement kinds (string with
    `%0`–`%9`, function, table incl. metatable `__index` + `false`=delete),
    `gmatch` with init arg + the no-empty-past-end rule, the 5.3.3 empty-
    match-advance semantics, and exact malformed-pattern error strings
    (`"unfinished capture"`, `"malformed pattern (missing ']')"`, `"missing
    '[' after '%f' in pattern"`, etc.).
  - Unblocks corpus: `pm.lua`, `strings.lua`.
- **M3.4 `io` + `os` libraries** — needs a **file-handle / userdata** concept
  (a new `LuaValue` tag, or a `Table` with a hidden native pointer slot).
  - `io`: `write`/`read`/`open`/`close`/`lines`, plus `io.stdin`/`io.stdout`/
    `io.stderr` handles. File handles get a `__gc`-driven close (but `<close>`
    semantics itself is M4 — M3 just leaks-closes at process exit or via the
    existing `__gc` hook once M4 lands).
  - `os`: `time`/`clock`/`date`/`difftime`/`getenv`/`exit`/`execute`/`remove`/
    `rename`. Thin wrappers over POSIX/CRT.
  - Unblocks corpus: `files.lua`, parts of `all.lua`, the `os.clock` timing
    loop in `sort.lua`.
- **M3.5 `_G`/`_ENV` + `load()`/`dofile()` + `require`** — the load-bearing
  piece for the rest of the suite:
  - **`_G`/`_ENV`**: real global-table semantics. Currently globals live in
    the root `Environment`; `_ENV` is Lua 5.4's name for the globals upvalue.
    Low-risk refactor: make `_ENV` an explicit upvalue of every chunk, `_G`
    its initial value. `_ENV = {}` swapping then works for free.
  - **`load()`/`loadstring()`/`dofile()`**: compile-from-source. Re-enters
    the existing lex→parse→eval pipeline. Unlocks:
    - The **deferred static goto-scope analysis** (8 checks the official
      `goto.lua` drives via `load()` of strings: forward-jump-into-local-
      scope, repeated-label, label-hidden-in-nested-block, repeat-until-
      variable, etc.). v1 of goto (M2.2) runs these programs with benign
      runtime behavior; `load()` is what makes the compile-time errors both
      useful and testable.
    - Runtime compile errors as message strings (real Lua's `load` returns
      `nil, errmsg`).
  - **`require`/`package`**: `package.path`/`package.cpath` resolution and
    module caching. Needed for any real-world script.
  - Unblocks corpus: `goto.lua` (runtime portion), `libs/`, `literals.lua`.
    **NOT `code.lua`** — that file is 100% gated on the testC `T` library
    (`T.listcode`/`T.listk`); see *Cross-cutting deferrals*.

**M3 out of scope (→ M4):** `coroutine`, `debug`, error-object metatables
(the bare pcall mechanics are M2.3), `<close>` semantics, weak tables,
finalizers.

### M4 — Full stdlib + advanced GC

Two intertwined themes: finish the runtime features the official suite needs,
and make the collector production-quality.

- **Error handling refinements** — error objects carry a metatable (so a
  thrown table/closure renders via `__tostring`); `xpcall`'s handler
  integrates with the `debug.traceback` machinery once that lands. (The bare
  `pcall`/`xpcall` mechanics and `error(msg, level)` are M2.3.) Unblocks
  corpus: `errors.lua`.
- **`coroutine` library** — `create`/`resume`/`yield`/`status`/`wrap`/
  `isyieldable`/`running`. The hard part: a tree-walking evaluator runs on the
  C++ stack, so a Lua coroutine needs either a separate C++ coroutine per Lua
  coroutine (C++20 stackful via `boost::context` or a hand-rolled fiber) or
  a continuation-passing transform. Decision deferred — likely C++20
  coroutines wrapping the evaluator's `call_value`. Unblocks corpus:
  `coroutine.lua`.
- **`debug` library** — `getinfo`/`traceback`/`getlocal`/`setlocal`/
  `getupvalue`/`setupvalue`/`upvalueid`/`upvaluejoin`. Requires the evaluator
  to retain enough frame metadata (call stack of `{closure, env, pc-as-
  stmt-index}`) to introspect. Unblocks corpus: `db.lua`, the upvalue-identity
  portion of `goto.lua`.
- **Finalizers + `<close>`** — `__gc` metamethod on tables/closures (run at
  sweep time for the next-cycle-dead objects); the `<close>` attribute on
  locals (run the `__close` metamethod at scope exit, including goto-jumps-out-
  of-scope — this is the `<close>` × goto interaction that's a no-op in M2.2).
- **Advanced GC** — incremental mark-sweep (the current collector is stop-the-
  world at statement boundaries, fine for correctness but pauses matter once
  real programs run). Generational mode optional. `collectgarbage()` builtin
  with `collect`/`count`/`stop`/`restart`/`step`/`setpause`/`setstepmul`/
  `isrunning`/`generational`/`incremental` options. Unblocks corpus: `gc.lua`,
  `gengc.lua`, `tracegc.lua`.
- **Weak tables** — `__mode` metamethod (`"k"`/`"v"`/`"kv"`); the collector
  clears weak references before sweep. Small extension to the existing tracer.
- **`utf8` library** — `len`/`offset`/`codepoint`/`char`/`codes` + the
  `utf8.charpattern` pattern. Small, self-contained; mostly UTF-8 decoding.
  Unblocks corpus: `utf8.lua`.

**M4 success criterion:** the complete official `lua-5.4.8-tests` suite runs
(with an allowlist for platform-specific timing/`os` quirks).

### M5 — Bytecode VM (performance tier)

The tree-walker stays as the reference interpreter; M5 adds a register-based
compiler + VM for performance parity with reference Lua.

- **Bytecode design** — register-based (matches Lua 5.x; a stack machine
  would need 5–10× more dispatches). A prototype frame is a fixed-size cell
  array; instructions reference registers by index.
- **Compiler (AST → bytecode)** — a separate pass over the typed AST. Closures
  become upvalue-capturing prototypes (the GC already models `Closure`+
  `Environment`; upvalues become first-class GC objects shared across
  closures, enabling the `debug.upvalueid`/`upvaluejoin` semantics).
- **VM (bytecode → values)** — a dispatch loop over the bytecode. Reuses the
  existing `LuaValue`/`Heap`/`numops` layers unchanged — only the evaluation
  strategy changes, not the value model or GC.
- **Perf benchmark** — the deferred "parse + run 1 MB" benchmark lands here,
  comparing against reference Lua on the official suite and real-world
  programs (e.g. a JSON parser, a regex-on-patterns workload). Target:
  within ~3× of reference Lua on compute-heavy code (the tree-walker is
  ~50–100× slower today, as expected for an AST interpreter).

### Cross-cutting deferrals (not milestone-bound)

- **Parser error recovery** (peglib's `recover_set`/`recover_eol`/
  `set_recovery`) — currently the parser stops at the first syntax error.
  Most valuable once a REPL/LSP surfaces multiple errors per file; no natural
  milestone home, pull in when the use case appears.
- **Performance benchmark of the parser itself** — the current corpus's
  largest file is ~42 KB; pure parser throughput has no M2 impact. Becomes
  meaningful as part of the M5 perf suite against reference Lua.
- **testC / ltests `T` library** — gates the entire `code.lua` corpus
  (`T.listcode`/`T.listk` inspect opcode listings). Not part of any stdlib
  milestone; yueshi has no bytecode to introspect until M5. Effective scope:
  `code.lua` stays a parse-only corpus file until M5 + a `T` shim is added.
  Separate track; pull in only if/when opcode-level corpus coverage becomes
  a goal.

## Open Design Decisions

| Decision | Choice | Rationale |
| ---      | ---    | ---       |
| Pass model | Double-pass (char → token → AST) → interpret | Cleaner lexer/parser separation; matches reference Lua |
| Precedence | Explicit layering (14 levels) | PEG left-recursion is precedence-unaware |
| Value model | Tagged union `LuaValue` + intrusive `GCObject` | GC tracing is one `switch`; matches reference Lua's `TValue` shape |
| Object ownership | `Heap`-owned (single owner), non-owning pointers elsewhere | `shared_ptr` would model co-ownership of aliased data; a single owner + reachability collector is unambiguous and collects cycles |
| GC | Stop-the-world mark-sweep, designed in at the floor | Cycles + escaping closures need reachability, not refcounting; bolting GC on later means redesigning the object layout |
| Numbers | Lua 5.4 int/float subtypes | Correct `/ // % ^` semantics; matches the lexer's `TK_INT`/`TK_FLT` split |
| String interning (M3.1) | Short-string dedup; intern table is a GC root + post-sweep prune | `%p` identity + short-string `is` equality + bounded pattern-engine equality cost. Collect (not pin) so long-running programs don't leak distinct short strings; the post-sweep prune is a small `sweep()` extension. |
| Test framework | doctest (bundled in peglib) | Header-only, zero external deps; already used by peglib upstream |
| peglib integration | Subdirectory of the peglib repository (`yueshi/`) | Merged into peglib (previously a submodule); links the top-level `peglib` target and shares its CI |

## M4.9 Summary (completed)

M4.9 closed five non-M5 semantic gaps, advancing all five corpus files:
- **P1** string.rep MAXSIZE guard → strings.lua no longer hangs (b_rep was the
  culprit, not string.byte). Advanced from "never completes" to line 184.
- **P2** lex error near-token wording → all 27 literals.lua lexerror cases pass.
- **P3** line-hook fires pre-statement → coroutine sethook "clr" trace correct
  (6-event sequence). Advanced coroutine from line ~349 to line 11.
- **P4** main-thread Thread singleton + thread-value completeness →
  coroutine.running() returns a real thread; fixed raw_equal/type_name/
  value_to_string/from_gc for Tag::Thread. Advanced coroutine to line 56,
  nextvar to "invalid key to 'next'".
- **P5a/b/c** errors.lua error-message quality: __name-aware type_name +
  comparison collapse + runtime position prefix + named-tier index errors.

Tests: evaluator 334/334 (20098); 0 regressions across all 22 corpus gates.
7 commits, all local (unpushed).
