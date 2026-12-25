> **历史快照档案**：本文件记录的是旧执行器（tree/capture/direct）与已退役 benchmark 驱动在 R3 之前的基线数据；相关源码已在 R3 删除，数字仅作历史参考，benchmark 将在 R4 基于新公开 API 重建。

# Lua frontend benchmark and baseline

`yueshi_frontend_bench` measures yueshi's real lexer, token-level parser and
`compile_source`; `yueshi_official_bench` measures unmodified official Lua 5.4.8
`luaL_loadbuffer` as a handwritten-frontend engineering reference. The optimization
plan and reference-layer rules are in
[docs/PERFORMANCE.md](../../docs/PERFORMANCE.md); generic PEG grammar benchmarks
are in [BASELINE.md](BASELINE.md) and design semantics in
[DESIGN.md](../../docs/DESIGN.md).

Both targets are controlled by `PEGLIB_BUILD_BENCHMARKS` (off by default) and are
not registered with CTest. `yueshi_frontend_bench` compiles only `lex.cpp`,
`parser.cpp`, `compile.cpp` and the harness: it builds on Windows with
`PEGLIB_BUILD_YUESHI=OFF` and needs none of the POSIX-only evaluator sources.

Per-experiment measurement logs from 2026-12-12 through 2026-12-22 were removed
from this file to keep it readable; they remain in git history, and `CHANGELOG.md`
summarizes each step's deltas and commit baseline. This file records the
measurement protocol, the current baselines and the retained experimental lessons.

## Build and reproduce

On MSVC, build frontend targets **one at a time** (`-m:1`): the translation units
holding the Lua frontend (bench, frontend tests) can each take up to ~8 GB while
compiling, and two together do not fit in 16 GB RAM.

```sh
cmake -S . -B build-bench \
    -DPEGLIB_BUILD_BENCHMARKS=ON \
    -DPEGLIB_BUILD_YUESHI=OFF
cmake --build build-bench --config Release --target yueshi_frontend_bench yueshi_official_bench -- -m:1
cmake --build build-bench --config Release --target yueshi_frontend_phases yueshi_frontend_stats -- -m:1

# Visual Studio multi-config paths (use build-bench/test/<name> for Ninja/Make):
build-bench/test/Release/yueshi_frontend_bench.exe --quick
build-bench/test/Release/yueshi_official_bench.exe --quick

# Separate recognition/fold/destruction phases and algorithm counters:
build-bench/test/Release/yueshi_frontend_phases.exe --suite corpus
build-bench/test/Release/yueshi_frontend_phases.exe --sizes
build-bench/test/Release/yueshi_frontend_stats.exe --stats-only --suite corpus
build-bench/test/Release/yueshi_frontend_stats.exe --rule-stats --suite corpus
```

Paired and pinned comparisons (details in [Measurement protocol](#measurement-protocol)):

```sh
# Non-pinned AB/BA (default 7 rounds; 3rd argument sets round count):
sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench
FRONTEND_BENCH_ARGS="--capture --full-only --suite corpus --iterations 20" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench.exe <new>/yueshi_frontend_bench.exe 8
```

```powershell
# Formal pinned self A/B (fingerprints, single/full A/B + controls, phases, stats, optional memory):
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/frontend_pinned.ps1 `
    -Base <base Release dir> -New <new Release dir> -Out build-review/ab [-Memory]

# Multi-step chain: -New vs -Base, then each Chain entry vs the one before it:
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/frontend_pinned.ps1 `
    -Base <base Release dir> -New <step1 Release dir> -Chain <step2>,<step3> -Out build-review/chain

# Quick smoke (1 round, 1 iteration, no settle/phases/stats/memory):
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/frontend_pinned.ps1 `
    -Base <base Release dir> -New <new Release dir> -Out build-review/quick-ab -Quick

# Official same-round engineering reference (formal and quick):
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/frontend_pinned.ps1 `
    -New build-perf-msvc/test/Release -Official build-perf-msvc/test/Release `
    -Out build-review/official-pinned [-Quick]
```

`frontend_pinned.ps1` takes `-Base`, `-New` and each `-Chain` entry as **directories**
containing the built executables (e.g. `.../test/Release`). `-Official` accepts a
directory or a direct path to `yueshi_official_bench.exe`; `-Official` mode requires
`-New` (the yueshi directory) and rejects `-Base`, `-Chain` and `-Memory`.

## What is measured

| canonical `stage` (old label) | work included | source bytes for throughput |
|---|---|---|
| `lex` | actual `BasicTokenizer` (`Tokenizer` by default): source copy, leading-`#` line handling, char PEG, lexer ACTs, Token vector and EOS | source size |
| `parse-ast` (`parse`) | fresh `Context` over an already prepared Token vector calling `LuaParser::parse_ast_capture` or `LuaParser::parse_ast` directly; AST fold and destruction | source size (for comparison with `lex`/`frontend-ast`) |
| `frontend-ast` (`full`) | actual `compile_source`: lexing, parsing, diagnostics, AST construction and destruction | source size |
| `official-full` (`full` in official bench) | fresh `lua_State` + `luaL_loadbuffer` (source → Proto/bytecode with scope/codegen) + `lua_close`; never executed | source size |
| `recover` (workload `core-recovery`) | separate small `PEG_RECOVER` char grammar with tree executor and recovery diagnostics; emitted by yueshi bench only | generated input size |

Important path differences:

- `parse-ast` bypasses the `Parser` ownership wrapper and calls
  `parse_ast_capture`/`parse_ast` directly, so it is a **library-level single-pass**
  measurement under the selected diagnostic policy. It deliberately excludes
  source/token copying and lexing to isolate PEG engine + AST fold cost. With
  `--capture`, `lex` (`BasicTokenizer`) and `frontend-ast` (`compile_source`) use
  yueshi's `diag_none` first pass + requested-policy diagnostic retry on failure,
  while `parse-ast` does not; therefore independent stage times do not add up to
  `frontend-ast`.
- The recovery row (`stage = recover`, `workload = core-recovery`) always uses the compatibility tree executor and `diag_full`
  (yueshi's Lua grammar declares no `PEG_RECOVER`), and is excluded by `--full-only`.
- CLI compatibility aliases `--stage full` / `--stage parse` and
  `--full-only` (alias `--frontend-ast-only`) remain accepted. `frontend_paired.sh`
  and `frontend_pinned.ps1` canonicalize old stage names when comparing against
  older baseline binaries. Future bytecode stages (`compile-bytecode`,
  `execute-bytecode`, `load-and-run`, see `docs/BYTECODE_ISA.md` §8) belong to
  bytecode benchmarks, never to parse-rate comparisons.

Suites and options:

- `--suite corpus`: the 33 root-level `.lua` files of official Lua 5.4.8 in the
  checked-in corpus, sorted by path (446,121 source bytes total).
- `--suite micro`: five valid generated inputs (`lex-scan`, `expr-dense`,
  `stat-dispatch`, `list-dense`, `numeral-dense`), two error inputs
  (`error-syntax`, `error-lex`), and (in yueshi's bench) `core-recovery`.
  `list-dense` covers long argument/expression/field lists; `numeral-dense` covers
  dense decimal and hexadecimal numerals.
- `--suite all` is yueshi's default; positional `.lua` paths instead select custom
  successful inputs.
- `--capture` uses `parse_ast_capture` (and capture `LexerMode::capture` inside
  `BasicTokenizer`) for `lex`, `parse-ast` and `frontend-ast`; it composes with
  `--diag-single` (selects `BasicTokenizer<diag_single>`,
  `BasicParser<diag_single>` and `compile_source<diag_single>`; `diag_full` is the
  default template argument of `Tokenizer`/`Parser`/`compile_source`).
- `--full-only` emits only `frontend-ast` rows. `--workload NAME` selects one file
  from a suite. `--per-file` emits per-file rows in addition to suite totals.
- `yueshi_official_bench` accepts the same `--workload`, `--per-file`, `--suite`
  and `--iterations` options but only produces `official-full` rows. Outside
  `--quick` it defaults to `corpus` and `--suite micro` requires `--workload`
  (selecting from the six official-accepted micro inputs).

Timed region and TSV schema:

- Every timed iteration uses a fresh Context (yueshi) or fresh `lua_State`
  (official), and includes Token/AST/`lua_State` ownership and destruction.
  File reading, grammar initialization, reference-output formatting, bytecode
  dump / error-string fingerprint generation and warmup are outside the timed
  region. Every iteration checks success, consumption, output counts and root
  result (or expected error and nonempty diagnostic on error workloads); any
  mismatch stops with nonzero exit status.
- `--iterations N` sets timed iterations per file (default 3 outside `--quick`);
  `--quick` always forces **1 warmup + 1 timed iteration**, overriding
  `--iterations` regardless of argument order.
- A row has **15 TSV fields**: `suite`, `stage`, `workload`, `files`, `bytes`,
  `iterations`, `ms`, `mib_s`, `tokens`, `nodes`, `memo`, `semantic_digest`,
  `diagnostic_digest`, `mode`, `ok`. `mode` is e.g. `tree/diag_full`,
  `capture/diag_single` or `official/lua-5.4.8`.
- A suite's `ms` is the sum of its files' per-file means, not one concatenated
  parse; `mib_s` is total source bytes divided by that sum (1024² bytes per MiB).
  `files`, `tokens`, `nodes` and `memo` are sums over applicable inputs. Error
  inputs contribute to micro `ms` and `bytes` but have no Token count. `nodes` is
  `TreeNode` allocations in one fresh Context including abandoned backtracking
  nodes (`0` for capture, whose records/events are separate storage — not a
  memory ratio); `memo` is final live memo entries, not cumulative insertions or
  peak count. `frontend-ast`'s internal Contexts are not exposed, so its `nodes`
  and `memo` fields are `-` (not zero and not inferred from stages). `ok=1` means
  the expected outcome held (success and expected root, or expected failure with
  diagnostic and no AST).

Fingerprints:

- **Semantic fingerprint** (`semantic_digest`) covers Token ids, exact numeric and
  string payloads and byte ranges for tokens, and node kinds, fields, children and
  emitted source spans of the S-expression AST printer for ASTs. On error
  workloads it is the token stream (with lexical-error sentinel) plus where
  compilation failed: the `<chunk>:<line>:` prefix and `near '<token>'` suffix.
  It is identical across tree, capture and full/single policies for yueshi.
- **Diagnostic fingerprint** (`diagnostic_digest`) is the complete wording of
  errors (`-` when none). `diag_full` compares full sets between full-policy runs;
  `diag_single` compares against itself across runs of the same policy (single
  keeps the first expectation in evaluation/merge order at the furthest position,
  which is not guaranteed to equal the first item of full's sorted set). Direct
  pre-lexed and full ASTs must agree.
- Changing the debug S-expression printer or diagnostic wording changes these
  fingerprints and requires establishing a new fingerprint baseline. Official
  Lua's semantic fingerprint is a bytecode dump and its diagnostic fingerprint
  is the error message: both are only checked for stability across runs of the
  official binary itself (bytecode dumps are build/architecture specific).

## Measurement protocol

Three distinct comparison layers — never mix them in one ratio or subtraction:

| layer | what must agree | purpose and gate |
|---|---|---|
| **Self A/B, same policy (strict criterion)** | same `mode`, `stage` and inputs; same Token/AST/semantic digest and same-policy diagnostic digest; identical row set and stable counts | Only basis for keep/reject of an optimization: fixed-core 8 balanced AB/BA rounds × 20 timed iterations plus same-binary self-control. Effects inside the self-control range are reported as **unproven**. |
| **Official Lua 5.4.8 engineering reference** | same source files, fresh `lua_State` / Context, ownership destruction inside timing, each side `ok=1`; each engine's digests stable across rounds **within that engine only** | Same-round ratio `median(yueshi ms) / median(official ms)` of `frontend-ast` over `official-full` (only these two source→output stages). Engineering reference of magnitude, **not** a strict same-output pure-parser ratio. |
| **`diag_full` self comparison** | complete expectation sets and current full diagnostic semantics | Grammar-development compatibility and isolated full-policy cost; compared only old-vs-new under `diag_full`, never called "same config" against single or official. |

Main performance configuration is yueshi **capture + `diag_single`** (`--capture
--diag-single`), which for `lex`/`frontend-ast` means `diag_none` first pass and
`diag_single` recomputation on error. This is the benchmark's chosen performance
profile; the public library and yueshi API defaults remain `tree` / `diag_full`
until a separate default-migration acceptance.

Rules specific to the official reference:

- Unmodified Lua **5.4.8** source is vendored at `third_party/lua-5.4.8` from
  <https://www.lua.org/ftp/lua-5.4.8.tar.gz>, SHA-256
  `4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae`. Only the
  core C files and `lauxlib.c` enter the benchmark static library; the host's Lua
  5.5 executable is not used.
- Official `luaY_parser` couples parsing with scope analysis and Proto/codegen
  (no VM execution). We never modify official source, never estimate or subtract
  codegen time, and do not execute chunks. A leading `#` line keeps one newline,
  matching `luaL_loadfile` and yueshi's tokenizer.
- Only `frontend-ast` (source → `AstDocument`) is divided by `official-full`
  (source → Proto). `parse-ast` starts from pre-lexed Tokens and is reported only
  as an internal breakdown — never divided by `official-full`. Yueshi bytecode,
  VM and `load-and-run` stages and any "self-built second handwritten Lua parser"
  are not part of this benchmark.
- AST digests and official bytecode-dump digests are different outputs and are
  never compared with each other.
- Official micro covers only the six workloads official Lua accepts
  (`expr-dense`, `stat-dispatch`, `list-dense`, `numeral-dense`, `error-syntax`,
  `error-lex`), paired individually with per-load self-controls and **never**
  synthesized into an official micro aggregate. `lex-scan` has 384 local
  variables, exceeding official Lua's limit of 200 (rejected at line 333); it
  stays in yueshi's regression suite with no official row.

Quick mode (smoke only — never used for performance, regression or "Nx" claims):

- `yueshi_frontend_bench --quick`: 1 warmup + 1 timed iteration (overrides any
  `--iterations`), default `--suite all` = 33 corpus files + all 7 micro inputs
  (including both errors) + `core-recovery`; out-of-timer preparation, Token/AST
  fingerprint and count/position checks all still run; same 15-column TSV and
  `stage`/`mode` values as formal runs.
- `yueshi_official_bench --quick`: also forces 1 + 1; when no explicit `--suite` is
  given, runs `corpus` (33 files) plus all 6 official-accepted micro inputs
  including both error workloads. Explicit `--quick --suite corpus` or
  `--quick --suite micro --workload NAME` still narrow the scope.
- `frontend_pinned.ps1 -Quick`: 1 AB/BA round of 1 iteration, keeping core pinning,
  High priority and full yueshi fingerprint checks across tree / capture /
  capture+single, skipping the 5% settle wait loop, bracket-drift remeasurement,
  phases, stats and `-Memory` (one initial calibration run is still recorded).
- `frontend_pinned.ps1 -Official ... -Quick`: runs yueshi cross-executor
  fingerprints, official 33-file digest stability, corpus A/B, both corpus
  self-controls and 6 micro A/B pairs (micro self-controls shown as `-`); output
  `summary.md` is marked `QUICK SMOKE`.

Formal timing and machine discipline:

- Pin every process to one logical processor (`-Processor`, default 0) at High
  priority and hold keep-awake. On hybrid P/E CPUs unpinned corpus times drift by
  tens of percent through core migration (`frontend_paired.sh` does not set CPU
  affinity — use it only for rough checks or pair it with its noise control).
- Power state matters: this laptop enters S0 modern standby on battery three
  minutes after last input, and for up to five minutes after waking can read from
  2.5% fast to 15% slow (Kernel-Power 506/507 in the System log). On 2026-12-20
  standby transitions during runs voided a full-policy A/B. Run plugged in with
  keep-awake; read bracketing calibrations next to results and check the System log
  when calibrations jump.
- 8 AB/BA rounds give each side 4 first and 4 second positions; `--iterations 20`
  timed iterations per file after warmup. Run same-binary controls for single and
  full in self A/B, and both engines' self-controls in official mode. Never report
  an improvement whose size is within its self-control drift.
- `frontend_pinned.ps1` runs bracketing calibrations before and after each burst
  (yueshi single `lex`/`parse-ast`/`frontend-ast`, plus official corpus in
  `-Official` mode). A burst starts only after two consecutive calibrations agree
  within `-Settle` (default 5%, up to `-SettleChecks` = 30 checks with 30 s sleeps,
  else it fails). Bracket drift above 5% automatically remeasures the burst (up to
  3 attempts, then fails rather than reporting drifted numbers).
- Error workloads are reported separately and never mixed into the success corpus
  ratio. Beyond `error-syntax` and `error-lex` (an unterminated short string),
  targeted correctness cases should include missing `end`, unexpected tokens,
  invalid characters, unclosed strings/escapes and unclosed long brackets. Note
  that some lexical-error wordings are outside `error-lex`'s fingerprint, so
  fingerprints alone are not exhaustive for diagnostic text. Sub-10-µs rows
  (`error-lex` official is ~7 µs) are timer-resolution sensitive: treat their
  ratios as order-of-magnitude only unless a larger inner batch is used.
- Build both baseline and candidate from source with **recorded commit hashes**;
  label uncommitted working trees explicitly and never present them as a commit.
  Saved binaries of unverified provenance must not be used as a baseline (a
  `baseline-d4a` directory once held a static-first build and produced an
  inverted conclusion against `main`). Never concatenate absolute times across
  different rounds, machines, compilers, flags or power states; ratios are only
  computed within the same round.

Other harness tools:

- `frontend_paired.sh` runs two executables in AB/BA order (default 7 rounds; pass
  an even third argument to balance first/second positions). `FRONTEND_BENCH_ARGS`
  sets shared options; `FRONTEND_BENCH_ARGS_A` / `FRONTEND_BENCH_ARGS_B` append
  per-side options (e.g. `_A="--capture"` vs `_B="--capture --diag-single"` in one
  binary). It rejects missing rows, failed checks, changed input metadata,
  unstable counts, differing semantic digests, and differing diagnostic digests
  when both sides use the same diagnostic policy (when policies differ, both
  sides must still agree an error workload is an error). Node/memo changes
  between versions are reported, not rejected. `FRONTEND_BENCH_REFERENCE=1`
  relaxes cross-engine digest/count equality only for different-output reference
  runs — never use it to hide semantic differences between two yueshi executors.
- `frontend_pinned.ps1 -Chain <dir>,<dir>,...` runs a sequence of complete A/B
  comparisons in one session: `-New` vs `-Base` into `1-...`, then each chain
  entry vs its predecessor. Calibrations always run `-Base`'s bench so all steps'
  calibration rows can be read side by side.

## Memory, phase and counter tools

### Frontend and official memory

MSVC builds `yueshi_frontend_memory` (replaces global `new`/`delete` to count
requested payload bytes and live allocations; headers excluded) and
`yueshi_frontend_rss` (uninstrumented `new`/`delete`, queries `GetProcessMemoryInfo`
process-lifetime peaks). Allocation instrumentation is never linked into
`yueshi_frontend_bench`. Run from a developer PowerShell:

```powershell
cmake --build build-bench --config Release --target yueshi_frontend_memory yueshi_frontend_rss
powershell -ExecutionPolicy Bypass -File test/perf/frontend_memory.ps1 `
    -AllocationBench build-bench/test/Release/yueshi_frontend_memory.exe `
    -RssBench build-bench/test/Release/yueshi_frontend_rss.exe `
    -Suite all [-Capture] [-DiagSingle] [-Workload NAME] > memory.tsv

# Ownership-capacity breakdown (direct executable, not through launcher TSV):
build-bench/test/Release/yueshi_frontend_memory.exe `
    --stage frontend-ast --suite corpus --capture --ownership
```

The launcher runs a fresh process per stage/workload, checks input metadata
matches between the two executables and joins rows (`--stage` accepts canonical
and legacy names).

| memory TSV column | meaning |
|---|---|
| `allocated_bytes` | cumulative requested payload bytes in global `new`/`new[]` (includes temporaries) |
| `allocations` | count of those calls (direct `malloc` and non-C++ allocations are outside this counter) |
| `live_peak_bytes` | max simultaneously live requested payload bytes (real-time high-water mark, excludes allocator bookkeeping) |
| `retained_bytes` | tracked bytes still owned by the Token/AST/diagnostic result after its Context is gone, sampled before result destruction |
| `peak_working_set_bytes` | Windows process-lifetime peak working set from the uninstrumented process |
| `peak_private_bytes` | Windows process-lifetime peak private committed bytes from that same process |

A suite total sums `allocated_bytes`, `allocations` and `retained_bytes` over its
files and takes the **maximum per-file `live_peak_bytes`** (it does not hold every
file's AST simultaneously). Process peaks include executable startup, source
loading, warmup and preparation of input Token vectors, and are the more direct
whole-program comparison. Memory runs validate success/consumption/expected errors
without building S-expressions or fingerprints, so validation strings do not
inflate peaks; `node_count` in throughput rows likewise excludes child arrays,
buckets, Token payloads, AST vectors and arena bookkeeping.

`--ownership` adds reserved-capacity columns (owned source, decoded text, Token
vector, synthetic text, AST payload capacity, AST list capacity plus
`AstDocument::memory_usage()`'s list element/capacity/unused/list-count/block-count
fields, arena overhead and arena node count). `AstDocument` owns its shared
`TextStore`; standalone `parse-ast` shares the prepared external TokenStream, so
its source/decoded/Token incremental capacities are intentionally 0. These
capacity categories overlap inline/shared objects and must **not** be summed and
equated with global-`new` `retained_bytes`.

Official memory uses `yueshi_official_memory` (custom `lua_Alloc` covering state
creation, compilation and `lua_close`) and uninstrumented `yueshi_official_rss`,
joined by the same launcher:

```powershell
powershell -ExecutionPolicy Bypass -File test/perf/frontend_memory.ps1 `
    -AllocationBench build-perf-msvc/test/Release/yueshi_official_memory.exe `
    -RssBench build-perf-msvc/test/Release/yueshi_official_rss.exe `
    -Suite corpus -Workload corpus
```

Official `realloc` counts add each requested new size and adjust live bytes by
Lua's supplied old size. Official allocation counters cover only the Lua
allocator (not C++ harness allocations); yueshi's cover global C++ `new`.
Official `live_peak_bytes` is the maximum per-file Lua-state allocation, and
`retained_bytes` is the sum of per-file live Lua state plus Proto allocations
immediately before `lua_close` — **not** an AST-equivalent retained measure.
Compare whole-program peaks directly; put retained/allocation figures side by
side as order-of-magnitude context only, without equating or taking ratios.

### Phases and algorithm counters

`yueshi_frontend_phases` times recognition, fold, returned-value destruction and
parser-state destruction separately on the real grammar (every iteration checks
success, consumption, Token count and AST root kind; fingerprint gating stays in
`yueshi_frontend_bench`). `lex_tree` and `lex_fold` share one tree parse. Under
capture, `lex_capture`/`parse_capture` time the linked record graph (before sparse
events) and `lex_events`/`parse_events` the semantic-event log that non-LR frontend
rules actually use (`LexerMode::capture` / `ParserMode::capture`); each log has
storing and no-storage (`*_norecord_*`) variants and full/single policies.
`ast_fold` follows the storing full-policy graph parse, `ast_event_fold` the
storing sparse-events parse, and `lex_events_fold_ms` folds Tokens from stored
events of the single-policy lex (isolating lexer ACT cost without recognition).
Useful differences: events − its norecord = cost of writing events; linked graph
− events = linked-graph cost over sparse events; full − single = cost of full
expectation sets over single. With `diag_none` columns present, those give the
diagnostic-free recognition baseline on the same run. It applies Tokenizer's
leading-`#` handling and prints `--sizes` (`token_bytes` = legacy `Token` 40,
`stream_token_bytes` 24, `ast_node_bytes` 16, `box_bytes` 16, `ast_text_bytes` 16,
`capture_record_bytes` 40, `sparse_event_bytes` 32 on MSVC x64 currently).

`yueshi_frontend_stats` is a separate `PEGLIB_CAPTURE_STATS` build (never used for
throughput numbers). It reports one fresh lex and parser run per file: rule
evaluations, active-chain visits/max depth, simple and generic rule frames, failed
alternatives and repetitions, rewinds, final/reachable/rewound records by kind
(value rule, value leaf, choice, repetition/sequence, diagnostic-only void
boundary; stats builds tag value-leaf records, timing builds never do) and capture
log storage. Sparse columns report `events_written` (including later-backtracked
events), `events_rewound` and surviving `events` by kind
(`events_rule`/`leaf`/`choice`/`repetition`) with their storage. `tokens` and
`ast_nodes` are the common output denominators (records/Token vs events/Token).
Counts sum over files; max depth and live storage peak take maxima. Lexer stats
retain captures matching `LexerMode::capture`.

Counter interpretation under deterministic plans (`DESIGN.md` 4.3.3): a rule
matched by its literal trie (`ops`, `linebreak`) records no `choice_*`; operator
chain levels run inside one entry rule's loop rather than as separate rule
evaluations from `or_exp` down, so intermediate rule/repetition/failure records and
events disappear with their frames. Expect counter drops from these structural
changes and confirm them with timing, not the reverse.

## Current baselines (2026-12-23, MSVC Release)

Environment and provenance for all numbers in this section: CPU
`13th Gen Intel(R) Core(TM) i5-1340P` on AC power, Windows 11, MSVC Release compiler
`19.51.36260` (Visual Studio 18 2026 Community). Source was HEAD
`f2dd83a2456b93300723cbb664de7fd1ee72f828` plus this round's benchmark-protocol and
`capture_first_leaves` `if constexpr` changes (recorded before commit without
inventing a commit hash). Formal binaries were copied unmodified to
`build-review/formal-bin/`; no builds or tests ran during timing. MSVC Release
`ALL_BUILD`, CTest 68/68 and all benchmark/script `--quick` verifications passed.

Raw rounds, per-file tables, calibration logs and memory TSVs are in
`build-review/measure/` (`official-formal/`, `frontend-memory.tsv`,
`official-memory.tsv`). Internal self-baseline identity from the preceding
list-fold A/B round (8 AB/BA × 20 iterations, single policy): `parse-ast`
**27.027 ms** and `frontend-ast` **27.555 ms** — retained as that internal A/B's
B-side medians. They belong to a different round from the official comparison
below and must **never** be subtracted from or combined with official times to
form ratios.

### Official same-round reference (8 AB/BA rounds × 20 iterations)

Command (with `-New` and `-Official` both pointing at `build-review/formal-bin`):
`frontend_pinned.ps1 -New <dir> -Official <dir> -Rounds 8 -Iterations 20 -MicroIterations 20 -Settle 0.05 -Processor 0`.
Side A runs `yueshi_frontend_bench --capture --diag-single --full-only` (`mode`
`capture/diag_single`, `stage` `frontend-ast`); side B runs
`yueshi_official_bench` (`mode` `official/lua-5.4.8`, `stage` `official-full`).
Corpus has 33 files, 446,121 bytes; suite time is the sum of per-file means.
Fingerprint checks passed for yueshi tree / capture / capture+single (369 rows,
semantic digests agree across all three, full-policy diagnostic digests agree
between tree and capture) and official (all 33 files and 6 micro workloads
`ok=1`, digests stable). Bracketing calibrations ranged 30.087–32.170 ms for yueshi
`frontend-ast` and 8.530–9.115 ms for official `official-full` (calibration
medians: yueshi `lex` 8.673 ms, `parse-ast` 30.551 ms, `frontend-ast` 31.148 ms;
official `official-full` 8.806 ms — `parse-ast` and `lex` are internal breakdown
only, never divided by official). Some bursts waited 30 s once for overlapping
first/second settle spread slightly over 5%; all measured bursts passed with
drift ≤ 5% and no discarded samples.

**Corpus summary:**

| metric | yueshi `frontend-ast` (source → AST) | official `official-full` (source → Proto, incl. codegen) |
|---|---:|---:|
| median time (8 rounds, 20 iterations each) | 30.932 ms | 9.025 ms |
| range of per-round medians | 30.568..31.296 ms | 8.743..9.680 ms |
| median throughput (from median time) | 13.75 MiB/s | 47.14 MiB/s |
| same-binary / same-program self-control | -0.9% | +0.1% |

- **Same-round `yueshi / official` time ratio = 3.427x** (per-round ratios
  3.20x..3.54x; below 1 would mean yueshi faster). This is an engineering
  reference ratio: official also performs scope handling and Proto/codegen and
  outputs bytecode, while yueshi outputs `AstDocument`.
- Per-file ratios across all 33 files (`corpus/<file>` median ratio): min
  **2.07x**, median **3.39x**, max **4.03x**; 9 of 33 files are ≤ 3.0x. The full
  33-row table with ranges and self-controls is in
  `build-review/measure/official-formal/summary.md`.

**Micro per-workload comparison** (no official micro aggregate is synthesized;
`lex-scan` is not in official comparison):

| micro workload | bytes | yueshi ms (range) | yueshi MiB/s | official ms (range) | official MiB/s | yueshi/official | yueshi self-control | official self-control |
|---|---:|---|---:|---|---:|---:|---:|---:|
| expr-dense | 39,268 | 2.359 (2.273..2.558) | 15.88 | 0.689 (0.664..0.815) | 54.35 | 3.423x | -0.9% | -0.6% |
| stat-dispatch | 49,334 | 3.816 (3.583..4.330) | 12.33 | 0.841 (0.814..1.176) | 55.94 | 4.537x | -5.6% | +0.0% |
| list-dense | 96,066 | 3.452 (3.382..3.568) | 26.54 | 0.819 (0.799..0.842) | 111.93 | 4.217x | -0.7% | +1.8% |
| numeral-dense | 19,346 | 1.103 (1.069..1.569) | 16.73 | 0.244 (0.222..0.251) | 75.61 | 4.518x | +0.1% | +1.0% |
| error-syntax | 2,606 | 0.343 (0.338..0.347) | 7.26 | 0.058 (0.046..0.085) | 43.22 | 5.957x | -0.9% | -2.8% |
| error-lex | 43 | 0.067 (0.057..0.070) | 0.62 | 0.007 (0.006..0.011) | 5.86 | 9.500x | -0.8% | -6.7% |

Notes on micro noise: `stat-dispatch`'s yueshi self-control was -5.6% (slightly
outside 5% — its 3.816 ms sits inside a wide control distribution, so micro
numbers are per-load context rather than precision ratios). `error-lex` official
is ~7 µs (per-round ratio range about 5.8x..11.3x) and is sensitive to timer
resolution; only its order of magnitude is meaningful.

### Current memory baseline (separate processes from timing)

Measured with `frontend_memory.ps1 -Capture -DiagSingle` on corpus for yueshi and
`frontend_memory.ps1` for `yueshi_official_memory`/`_rss` (`official-full`) on
corpus, one fresh process per file. All rows `ok=1`.

| engine / stage | allocated_bytes | allocations | live_peak_bytes (max per file) | retained_bytes | peak WS | peak Private |
|---|---:|---:|---:|---:|---:|---:|
| yueshi capture+single `lex` | 15,181,817 | 3,292 | 1,199,006 | 4,434,744 | 6,451,200 | 3,264,512 |
| yueshi capture+single `parse-ast` | 20,660,598 | 58,299 | 1,618,835 | 4,769,405 | 11,743,232 | 7,987,200 |
| yueshi capture+single `frontend-ast` | 36,597,107 | 61,793 | 2,019,950 | 5,225,798 | 7,573,504 | 4,063,232 |
| official Lua `official-full` | 3,396,494 | 22,949 | 149,296 | 1,380,437 | 5,197,824 | 1,945,600 |

Read with the memory caveats above: yueshi `retained_bytes` sums returned Token
vectors (`lex` and `parse-ast` both retain materialized Tokens, hence similar sums)
or the owned `AstDocument` including its source (`frontend-ast`); official
`retained_bytes` sums live `lua_State` + Proto before `lua_close` and official
allocations cover only the Lua allocator. Process peaks are comparable whole-
program figures. `parse-ast` has higher RSS peaks here partly because its process
prepares and holds the input Token vector before parsing.

List ownership accounting (`AstDocument::memory_usage()` on corpus):
list element bytes **754,743**, capacity **766,567** (down from 786,724 before
direct list fold), unused capacity **11,824** (~1.5% of capacity), **26,337** lists
and **22,866** non-empty list blocks; **85,753** AST nodes. On `list-dense`, element
and capacity bytes are both **265,248** (0 unused, 290 lists, 257 non-empty
blocks; previously 304,128 capacity).

## Retained experimental findings and lessons

Historical per-step tables (2026-12-12 to 2026-12-22) are in git history and their
deltas in `CHANGELOG.md`. Below is the compressed arc and the lessons that still
govern optimization decisions. Times from different rounds below are each labeled
with their own comparison and are **not** chained into a compound speedup.

### Evolution of corpus end-to-end time and official ratio

| stage (each measured in its own round) | corpus end-to-end result | structural change behind it |
|---|---|---|
| 2026-12-14 initial capture prototype | tree `full` 932.506 ms, capture 832.374 ms vs official 8.525 ms (**97.6x**, expr-dense 62.2x, stat-dispatch 133.3x) | first opt-in `parse_ast_capture` for parser; parser `parse` 591.7 → 442.3 ms (-25.2%) and TreeNodes 2,139,336 → 0 vs tree. Lexer still tree; capture full still allocated 934.9 MB in 3.80M calls and retained 12.21 MB AST (same as tree). |
| 2026-12-15 left-edge plans, const-ref input, capture lexing | `full` 815.947 → 435.809 ms (-46.6% vs `c5a15a4`); lex -60.2%, parse -28.4%; another same-round official ratio 51.6x | proven non-left-recursive rules skip active capture chain and seed/grow; active-chain visits dropped **63,574,597 → 0** (2,394,933 rule evaluations previously averaged 26.5 chain visits, max depth 169, with zero real LR seed hits/growth). Cumulative full allocation fell 934.9 → 153.7 MB (calls 3.80M → 232,902) but AST retained stayed 12.21 MB and WS fell only 3%. |
| 2026-12-15 FIRST/shared-prefix plans + selective `Boxed<T>` AST | `full` 493.026 → 301.593 ms (-38.8% vs `b0d0171`); AST retained 12.21 → 7.01 MB (-42.6%) | conservative FIRST skip + shared-prefix capture; parser rule evals 2.39M → 593,338, rewinds 5.81M → 789,645. `AstNode` 152 → 80 B via `Boxed<T>` on >72 B alternatives; WS/Private peaks -11.8%/-18.8%. Follow-up repetition-suffix FIRST + bounded cut-scope elision cut parser rewinds -82.8% and `full` -6.4% (272.779 → 255.278 ms) with no memory change. |
| 2026-12-15..16 compact Token & D3 unified text ownership | D3 final vs `7b1cefb`: `full` 242.728 → 219.506 ms (-9.6%, ctrl +0.8%); same-round official ratio 26.3x (212.333 / 8.085 ms) | consuming fold, 40 B Token (later 24 B `StreamToken` in `TokenStream`), then `AstDocument` owning shared `TextStore` + typed arena payload + 16 B pointer-variant `AstNode` (no AstSlot/Box heap churn, `AstText` 16 B view). Full alloc calls 232,416 → 131,176 (-43.6%), full retained 7.01 → 5.25 MB (-25.2%), pre-lexed parse retained -31.7%. |
| 2026-12-20 D4a StaticInfo + predicate traits + ChoicePlan | vs `bbfe93e` (`823fe8b`): corpus `full` -12.5% (lex -20.3%, parse -2.4%), micro -10.4% | engine-only FIRST tables/predicate classes (`token` decisions 94.9% direct): lexer rule evals 657,570 → 346,466 (-47.3%), rewinds -93.0%. Parser stayed flat (`stat` has 3 branches sharing Name/`(` first), triggering the pre-agreed pivot from wider FIRST tables to D2 output reduction. |
| 2026-12-19 `diag_single` on all stages + fixed-core gating | same-binary capture `full`→`single`: corpus lex -69.8%, `full` 212.5 → 116.3 ms (-45.3%), lex alloc bytes -53.1%, calls -92.6% | showed full-policy lex time was mostly expectation bookkeeping (at that engine: lex capture 120.3 ms of which full sets cost 89.9 ms / 74.7%; parser 76.5 ms of which diagnostics 18.7 ms and records 25.3 ms). Established semantic vs diagnostic fingerprint split and calibration gating. |
| 2026-12-19 D2 sparse semantic events | vs `6531089`: single `full` 105.751 → 73.799 ms (-30.2%, first <100 ms); single full alloc bytes -35.6%, live peak -38.0% | non-LR reachable entries write `SemanticEvent`s and fold with forward cursor: parser output records 1,376,108 (12.89/Token) → 958,143 events (8.98/Token); same-binary parse recognition 52.6 → 34.4 ms, AST fold 24.0 → 12.7 ms. (Earlier two-log same-binary comparison, 7 rounds.) |
| 2026-12-20..21 D4b deterministic plans + static lexicon (+ straight-line trie backfill) | vs `816ca63` 3-step chain: single corpus lex -22.0%, parse -25.1% (42.9 → 32.1 ms), `full` 72.659 → 55.318 ms (-23.9%) | 256-wide literal trie (`ops`, `linebreak`), 256-bit FIRST table for long char chains (`token` 47 leaves), scalar/loop scans, 10-level operator chain loop (`or_exp` down) and `std::map`-free `name_token`/`operator_token` lexicon. Parser events 958,143 → 428,649 (4.02/Token); parse alloc -44.3%, full live peak -43.3%. Straight-line backfill fixed full-policy lex regression. |
| 2026-12-22 cut-free entries, constant entities, lightweight frames | `CaptureCutFree` vs `2dd7df3`: single `full` 56.991 → 52.677 ms (-7.6%); constant `inline const` entities vs `648e0b6`: 64.700 → 60.923 ms (-5.8%); `DiagnosticFrame` next: 62.406 → 56.640 ms (-9.2% on its base) | each step kept semantics/fingerprints and cut single corpus `full` by 7.6%, 5.8% and 9.2% against its own predecessor with corpus self-controls within ~0.4–2.5% (constant-entity full-policy change -0.6% and some micro moves were inside noise and not claimed). |
| 2026-12-22 D1 `diag_none` + failure retry | vs `648e0b6`: single corpus `full` 57.258 → 32.540 ms (-43.2%); full-policy `full` 161.465 → 32.363 ms (-80.0%) | first pass `diag_none` without diagnostic frames/summaries on non-LR cut-free rules; fresh-Context second pass without ACT on failure/incomplete. Error trade-off: `error-syntax` improved (-16.5% single), tiny `error-lex` regressed (0.018 → 0.029 ms, +58.3% single). Single `full` alloc bytes +4.2% from extra Contexts; full-policy alloc bytes -38.7%; retained unchanged. |
| 2026-12-22 static loops (`SeparatedListPlan`, `RuleLoopPlan`, `RegularScanPlan`) | vs `3030f70`: single corpus lex -5.3% (8.707 → 8.243 ms), `full` 30.684 → 29.885 ms (-2.6%, ctrl +1.3%), `numeral-dense` -8.8% | separated-list recognition/fold sharing `SeparatedListShape` with `list_of` buffer reuse; `+token` rule-loop fusion via `CaptureRulePlan`; whole-body `RegularScanPlan` only on cut-free `diag_none` 1-byte contiguous constant void bodies (full/single stay on general path). `list-dense` time was flat (+0.3%) but list alloc calls dropped by exactly 64. Full-policy `full` -3.5% (ctrl -3.0%) not claimed. |
| 2026-12-22 static ACT continuation (capture-only narrow form) | single corpus `full` 30.637 → 30.627 ms (0.0%, ctrl +0.7%); phase `ast_event_fold` -2.50% | sequence / separated-list multi-value ACT folds values onto stack and calls ACT directly instead of building an argument tuple. Kept as narrow fold win, not an end-to-end win. |
| 2026-12-22 direct list fold & container reuse | single corpus `parse-ast` 28.382 → 27.027 ms (-4.8%), `frontend-ast` 28.166 → **27.555 ms** (-2.2%, ctrl +0.7%); `ast_event_fold` -12.28% | single-`std::vector<T>` ACT form for `x >> *(sep >> x)` / `+(sep >> x)` with `reserve(count+1)` and no rest vector/head insertion; known-count reserves in AST actions; `block` moves and compacts `stats` in place; operator chain calls ACT without temporary tuple. Alloc calls -9.8% (68,479 → 61,789), retained 5,246,033 → 5,225,798 B. Full-policy `full` -1.3% (ctrl -1.0%) not claimed. |

### Durable lessons (including rejected approaches)

- **Engine improvements, not grammar rewrites (`perf/static-first-sparse-wip`,
  2026-12-19).** That branch's `-11.4%` corpus `full` gain came from a new `discard`
  combinator that inlined the Lua lexer trivia loop into `token`'s grammar. With
  grammar edits reverted and only its engine changes kept, corpus `lex` was
  **+6.5%** and `full` **+3.1%** (worse): deleting `capture_first<plus>` stopped
  FIRST-skipping `ws = +set(...)`, raising lexer rule evaluations 657,570 → 778,176
  and repetition failures 241,444 → 478,697. Rules this established: FIRST facts
  for `plus`/`star`/`opt` must only grow, never shrink below a previously skipped
  precheck; traversed nullable rules on a skipped path must not be logged as failed
  rule names (ordered choice backfills only up to the first nullable branch);
  grammar rewrites can silently change error text outside `error-lex`'s fingerprint.
- **FIRST trait classification is a superset for exclusion, never an exact
  consumption predicate.** A `predicate_class` specialization's `contains(c)` may
  cover more characters than `operator()(c)` accepts: dispatch and FIRST skips may
  use it to rule branches out, but actual consumption (e.g. scalar repeat loops)
  must still test the original predicate (or an exact matcher). Similarly, unknown
  custom leaves can return `Abort` — capability analysis must treat unknown effects
  conservatively and failure paths must propagate `aborted` explicitly, never
  turning it into ordinary backtrackable failure.
- **Static initialization guards and provenance cost real milliseconds.** Wrapping
  every `CaptureRulePlan` in a function-local non-`constexpr` `static const` put a
  dynamic-init guard on every rule evaluation and caused a parser regression
  (`ae75db1`); namespace-scope `inline const` for constant bodies/entities and
  `constexpr` construction removed it. Using a `static const` local with constexpr
  initializer still emits guard checks in some MSVC paths, which is why constant
  entities live at namespace scope.
- **Baseline binary provenance.** `build-perf-msvc/baseline-d4a` once contained a
  static-first grammar-rewriting build while labeled as baseline; a comparison
  against it reported a "regression" opposite to the true `main` delta. Always
  verify binary provenance/commit before recording a comparison.
- **Literal trie forms (2026-12-20 / 2026-12-21 — cited by `DESIGN.md` 4.3.3).**
  The first trie form (passing 33 literals individually without inlining and
  scanning all literals on every backfill) was slower than the choice plan it
  replaced on parts of micro (`expr-dense` +4.9%). Using a per-node 256-entry `next`
  row and stopping backfill at the winner (or at the first unkept expectation under
  single) fixed that. Later, backfilling by linear `index == I` lookup over indices
  made MSVC emit a compare chain in fold and regressed full-policy `lex` by +8.7%
  inside D4b; rewriting backfill as a straight-line sequence of per-literal bound
  checks and record calls recovered it (2026-12-21 runs: full-policy `lex` -9.7% and
  -8.9%, single `lex` -4.0% and -4.2% against the indexed-backfill build).
  Literal tries always pick the first matching literal **in grammar order**, never
  longest match (longest match only where the grammar expresses it).
- **Storage container choice for logs (generic LR measurements, Dec 2026).**
  `std::deque` lowered peak storage but was **44.8% / 50.4% slower** (full/single)
  than vector. 256-record fixed segments avoided relocation and realloc overlap
  (`-31.5%` / `-32.5%` vs vector), and reusing the seed index instead of cloning the
  root removed 4,999 unreachable replaced-seed records (34,998 → 29,999 reachable
  records, log high-water 3.277 → 1.494 MB). Combined with the specialized
  `root = tail | base` loop plan, 5,000-operand LR went from tree 6.915 ms to capture
  1.652 ms (-76.1%, later ~1.2–1.5 ms in current generic baselines).
- **`TreeNode == 0` and cumulative allocation cuts do not imply lower memory.**
  Early capture LR eliminated all TreeNodes yet raised private peak +18.6% on its
  linked log/seed history before segmented storage and seed reuse. Left-edge plans
  cut cumulative `full` allocation from 934.9 to 153.7 MB while AST retained stayed
  12.21 MB and working-set peak moved only ~3%. Always judge memory with
  `live_peak_bytes`, retained breakdown and uninstrumented process peaks separately.
- **Single vs full is not a uniform memory win on tree executors.** On generic
  memoized tree workloads, `diag_single` enlarges `FailureSummary` from 16 to 32 B
  and raises process peaks by ~6% even as `lua chunk` time drops 25%. Capture (which
  has no completed-rule memo on the sparse path) plus `diag_none` avoids that memo
  trade-off on the success path, at the cost of re-running recognition on errors
  and paying fresh-Context construction (~22,936 bytes and 8 allocations per extra
  Context in single — lazy Context allocation is a candidate, not yet done).
- **Counter reductions and scalar micro-optimizations need time proof.** Consuming
  fold + scalar lexer loops cut lexer rewinds by 15.9% and `lex` retained by 37%,
  yet balanced AB/BA showed no scalar-loop time gain (`lex` -0.5%, `full` 0.0%, and
  one earlier corpus `full` run was +2.8% time cost — recorded as a time/memory
  trade-off, not a speedup). Early ABAB-only ±10% claims were withdrawn for order
  bias; AB/BA plus same-binary controls became mandatory.
- **Where time sits after D1/D4b (phases, non-summing columns).** After the static
  loops, `diag_none` no-storage recognition was ~3.90 ms (lexer) and ~7.26 ms
  (parser), while AST event fold was ~12.87 ms (~10.11 ms after direct list fold).
  Writing events themselves had already shrunk to ~5 ms combined at D4b. Remaining
  end-to-end cost is dominated by parser execution semantics (matching, backtrack,
  leaf tests) and ACT/AST value construction, not event storage bytes. Narrow tuple
  continuation elision proved that general tuple materialization is only a small
  fraction of fold; direct container allocation elimination and list reuse moved
  both fold time (-12.28%) and allocations (-9.8% calls).
- **AST list representation decision.** Direct construction and container reuse
  reduced corpus list capacity to 766,567 B against 754,743 B of elements — only
  **11,824 B (~1.5%)** of unused capacity, and `list-dense` to zero. That measurement
  rejected introducing a new list type (`peg::List`), builder or arena-list
  migration just to reclaim capacity. Operator-chain `Rest` reservation was also
  left unchanged pending evidence that vector growth outweighs an extra level count
  or pre-scan. `x >> *(sep >> x)` keeps dual ACT support: legacy `(first, rest)` wins
  if an action is callable both ways, so existing user grammars are unaffected.
- **Semantic fusion boundary.** Ordinary `ACT` may have side effects and throw
  (`EscapeError`), and capture never executes actions on backtracked branches.
  Folding into containers and moving values after recognition is safe today;
  constructing AST/semantic values *during* recognition requires the explicit
  pure-action contract, output transactions and deferred branch exceptions designed
  in [docs/EAGER_SEMANTICS.md](../../docs/EAGER_SEMANTICS.md).
