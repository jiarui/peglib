> **历史快照档案**：本文件记录的是旧执行器（tree/capture/direct）与已退役 benchmark 驱动在 R3 之前的基线数据；相关源码已在 R3 删除，数字仅作历史参考，benchmark 将在 R4 基于新公开 API 重建。

# peglib performance baseline

Benchmark tools and reference numbers for generic PEG grammars. The performance
criterion is in [docs/DESIGN.md](../../docs/DESIGN.md) section 8 (a regression over
5% must be explained or removed); the architecture plan is in
[docs/PERFORMANCE.md](../../docs/PERFORMANCE.md). The Lua frontend and official
Lua 5.4.8 reference have their own [frontend baseline](FRONTEND_BASELINE.md).

Nothing here is a test: benchmark targets are gated by
`PEGLIB_BUILD_BENCHMARKS=ON` (off by default) and are not registered with CTest.
Per-experiment measurement logs from 2026-12-12 through 2026-12-22 and the pre-v2
callgrind log (July 2026) are kept in git history and summarized in `CHANGELOG.md`;
this file keeps the measurement protocol, the current baselines and the historical
reference numbers still cited by `DESIGN.md`.

| question | tool | section |
|---|---|---|
| Parse time, recognition, AST fold, LR, memo revisit? | `peglib_bench` (`diag_full`), `peglib_bench_single` (`diag_single`) | [Workloads](#workloads) |
| Capture `diag_none` vs direct `Drop`/`Build` (`parse_direct`/`recognize_direct`)? | `peglib_bench_none` + `generic_pinned.ps1 -Kind direct -Policy none` | [Generic benchmark protocol](#generic-benchmark-protocol) |
| Core-pinned formal A/B or tree/capture timing with self-controls? | `generic_pinned.ps1` (or non-pinned `paired.sh`) | [Generic benchmark protocol](#generic-benchmark-protocol) |
| Allocation calls/bytes, live peak, retained state, process peaks? | `peglib_bench_memory` + `peglib_bench_rss` via `generic_memory.ps1` | [Independent memory and counters](#independent-memory-and-counters) |
| Capture frames, LR growth, records/events, log storage? | `peglib_capture_stats --capture-stats` | [Independent memory and counters](#independent-memory-and-counters) |
| How much C++ stack does deep nesting take? | `peglib_bench --depth` | [Deep nesting and the stack](#deep-nesting-and-the-stack) |
| Grammar compile time and peak compiler memory? | `compile_time.cmake` | [Compile time](#compile-time) |

## How to reproduce

```sh
cmake -S . -B build-bench -DPEGLIB_BUILD_BENCHMARKS=ON
cmake --build build-bench --target peglib_bench peglib_bench_single peglib_bench_none peglib_capture_stats
# Experimental direct semantic entry probe (capture diag_none vs direct):
build-bench/test/Release/peglib_bench_none --quick
build-bench/test/Release/peglib_bench_none --executor capture --mode ast --quick
build-bench/test/Release/peglib_bench_none --executor direct --mode ast --quick

build-bench/test/peglib_bench                       # diag_full, default all suites
build-bench/test/peglib_bench --quick               # smoke: reduced sizes, 1 warmup + 1 timed
build-bench/test/peglib_bench_single --quick        # same, with diag_single
build-bench/test/peglib_bench --mode json,ast --quick
build-bench/test/peglib_bench --mode ast --executor capture --iterations 20
build-bench/test/peglib_bench --sizes               # type sizes for both policies
build-bench/test/peglib_bench --capture-lr          # legacy CaptureExprLR-only pair
build-bench/test/peglib_capture_stats --capture-stats [--quick]

# MSVC-only independent memory drivers (never used for timing):
cmake --build build-bench --config Release --target peglib_bench_memory peglib_bench_rss
powershell -File test/perf/generic_memory.ps1 `
    -AllocationBench build-bench/test/Release/peglib_bench_memory.exe `
    -RssBench build-bench/test/Release/peglib_bench_rss.exe [-Quick]

# Core-pinned formal generic comparisons (Windows PowerShell):
powershell -File test/perf/generic_pinned.ps1 -Base <old Release dir> -New <new Release dir> -Out <out dir>
powershell -File test/perf/generic_pinned.ps1 -New build-bench/test/Release -Kind executors -Out <out dir>
powershell -File test/perf/generic_pinned.ps1 -New build-bench/test/Release `
    -Kind direct -Policy none -Modes json,ast,memo -Out <direct-out dir>

# Non-pinned shell AB/BA and compile-time measurement:
sh test/perf/paired.sh <old>/test/peglib_bench <new>/test/peglib_bench 8 -- --mode legacy
cmake -DBUILD_DIR=build-bench/ct -P test/perf/compile_time.cmake
```

Build and run in Release: on GCC and Clang the target adds `-O2` in every
configuration; MSVC Debug stays unoptimized. Debug and AddressSanitizer builds use
a default nest depth of 500 instead of 1500 ([below](#deep-nesting-and-the-stack)).
On MSVC the targets link with `/STACK:8388608` (8 MB), which the default depth-1500
JSON nest needs.

All formal numbers come from one laptop, a Core i5-1340P (12 cores, 16 threads,
P/E hybrid) running Windows 11 on AC power, MSVC 19.51 (`19.51.36260`, Visual
Studio 18 2026) Release. Numbers from another machine, compiler or power state are
a separate baseline and must never be concatenated with these. On the hybrid CPU,
unpinned runs migrate between cores and drift widely: pin processes to logical
processor 0 at High priority and hold `SetThreadExecutionState` keep-awake during
formal runs (on battery S0 standby this laptop enters modern standby after three
minutes and can stay slow for minutes after waking). Timing runs must not share
the machine with builds or other CPU-heavy work.

The generic timing binaries print TSV with a header and 16 columns:
`pair workload suite bytes iters ms mib_s nodes memo matcher_calls mode semantic_digest diagnostic_digest ok consumed counters`.
The last two columns are the canonical-pass consumed position (`ctx.mark()`) and a
reserved executor/counters field (`-` when not populated).
`workload` is globally unique; rows of one logical workload share `pair`. The
legacy `workload` names and timed bodies are unchanged from the original baseline
(including `json end failure` calling `take_error()` inside the timed region and
`diag positional text` at `memo_limit(0)`). Column meanings:

- `nodes`: `ctx.node_count()` of the last timed iteration (TreeNodes in the
  Context's arena; `0` for capture, whose records/events are separate storage).
- `memo`: `ctx.memo_count()` (live memo entries after floor sweeps, not cumulative
  hits).
- `matcher_calls`: match-time `matcher(...)` invocations in that parse, counted
  through `ctx.user()` for the `memo` suite and `0` where no counting matcher runs.
- `semantic_digest`: hashes success, the folded value on AST rows, and `mark()` on
  success (or `furthest_failure_pos()` on failure). Computed in an **untimed
  canonical pass**, never inside the timed loop. Every run verifies `ok = 1` and
  that all rows in one `pair` share `semantic_digest`, exiting 1 otherwise.
- `diagnostic_digest`: hashes furthest failure position and expected items.
  Compare full with full and single with single (`mode` records both executor and
  policy), never across policies; across executors only `semantic_digest` is
  enforced.

## Workloads

The `legacy` suite keeps the original nine workloads. Its rows parse to full
consumption (`ok` is 1) except `json end failure` and `diag positional text`,
which keep their historical checks. `reused entry` rows keep one Context and call
`ctx.reset(0)` each iteration: `Arith` reuses its memo, while LR pays generation
invalidation.

| workload | grammar | input | default iters | what it stresses | nodes |
|---|---|---|---:|---|---:|
| `json wide array` | `Json` | `[{"k":0},{"k":0},...]`, 4000 members, 32,001 B | 100 | repetition; memo and node allocation | 52,006 |
| `json deep nest` | `Json` | `[[[...42...]]]`, depth 1500, 3,002 B | 100 | recursion: a memo entry and a node per level | 7,505 |
| `arith dense (backtrack)` | `Arith` | `a+b-c*d/...`, 5000 operands, 9,999 B | 300 | ordered choice and its failure paths | 7,501 |
| `expr left-recursive` | `ExprLR` | `0+1+2+...`, 5000 operands, 9,999 B | 300 | seed-and-grow loop of a left-recursive rule | 5,002 |
| `lua chunk` | `Lua` | `a=10+10+10+10;` 2000 times, 28,000 B | 100 | many rules; a left-recursive expression | 42,002 |
| `json end failure` | `Json` | wide array without final `]` | 100 | failure summaries and taking the report | 52,002 |
| `arith reused entry` | `Arith` | 50 operands; 1500 entries on one Context | 1500 | ordinary cross-entry memo hits | 0 |
| `LR reused entry` | `ExprLR` | 50 operands; 1500 entries on one Context | 1500 | LR generation invalidation and re-evaluation | 52 |
| `diag positional text` | `Diagnostics` | 8192 positions; distinct custom text | 100 | expectation-set and owned-string collection (`memo_limit(0)`) | 8,193 |

Four additional suites compare tree and capture executors on the same grammar and
input (`--mode all|legacy,json,ast,lr,memo`, comma-separated, default `all`;
`--executor all|tree|capture|direct`, default `all`). Grammars are in `bench.cpp`,
inputs in `fixtures.hpp`. `peglib_bench`/`peglib_bench_single` keep their historical
default row set; direct rows appear in those binaries only when `--executor direct`
is passed. `peglib_bench_none` (`PEGLIB_BENCH_DIAG_NONE`, `Context<..., diag_none>`)
includes capture-none and direct rows for `--mode all`, and `--executor direct`
selects only the direct rows. Direct-only `pair` additions are:

- `typed-arith-rec` / `typed-arith-rec-failure`: pure recognition of the typed
  `TypedArith` grammar (`TypedArith::recognize_capture` vs `TypedArith::recognize_direct`).
  This is the key comparison where capture still writes semantic events during
  recognition while direct `Drop` writes none.
- `numeric-list`: `NumericList` (`x >> *(sep >> x)` list with ACT) comparing
  `parse_ast_capture` and `parse_direct`.
- `long-scalar-num`: `LongScalar` (`+tok(digit)` value vector) comparing
  `parse_ast_capture` and `parse_direct`.
- `json-*-rec` and `memo-revisit` and `typed-arith` also get `direct-.../diag_none`
  rows under `peglib_bench_none` sharing the existing `pair` ids (semantic digests
  verified equal).

| suite / `pair` | rows (`workload`) | grammar & entry | default input / iters | what it checks and stresses |
|---|---|---|---|---|
| `json` `json-wide-rec` | `json wide rec tree` / `json wide rec capture` | void `Json`, tree `parse` vs `recognize_capture` | wide 4000 (32,001 B), 100 | recognition + `ctx.ended()` equivalence |
| `json` `json-deep-rec` | `json deep rec tree` / `json deep rec capture` | same | nest depth 1000 (2,002 B), 100 | recursive descent in both executors |
| `json` `json-unclosed-rec` | `json unclosed tree` / `json unclosed capture` | same | wide array missing final `]` (32,000 B), 100 | EOF failure position and diagnostics |
| `json` `json-mid-failure` | `json mid failure tree` / `json mid failure capture` | same | middle `{"k":0}` → `{"k":tru}` (32,003 B), 100 | mid-input backtracking and failure summaries |
| `ast` `typed-arith` | `typed arith tree` / `typed arith capture` | non-LR `TypedArith` (`long long`), `parse_ast` vs sparse `parse_ast_capture` | `numeric_arithmetic(3000)` (22,499 B), 100 | ACT, `lexeme`, disjoint-FIRST choice, repetition, parens/unary minus fold; capture `node_count()==0` |
| `ast` `typed-arith-failure` | `typed arith failure tree` / `typed arith failure capture` | same | `numeric_arithmetic(2000)` + trailing `+` (15,000 B), 100 | typed fold failure and `pair` diagnostic parity |
| `lr` `lr-span` | `LR tree AST` / `LR capture AST` | `CaptureExprLR` (`peg::Span`), `parse_ast` vs `parse_ast_capture` | `left_recursive_chain(5000)` (9,999 B), 300 | seed/grow and linked-log fold |
| `lr` `lr-sum` | `lr sum tree` / `lr sum capture` | `LrArith` (`long long` sum, `s = expr >> eof`), `parse_ast` vs `parse_ast_capture` | `left_recursive_chain(5000)` (9,999 B), 300 | LR value fold equality (not just spans) |
| `memo` `memo-revisit` | `memo revisit tree` / `memo revisit capture` | `MemoRevisit`, tree `parse` vs `recognize_capture` | 2000 segments of `12345678,` (18,000 B), 100 | `item` re-requested at same position: 16 failing `item >> ch(letter)` branches plus bare `item` per segment |

Iteration options: `--iterations N` overrides the inner timed count for all
emitted rows (defaults in the tables above apply only when it is omitted);
`--warmup N` overrides warmups (default 3 non-quick, 1 for `--quick`). `--quick`
forces **1 warmup + 1 timed iteration** regardless of flag order with
`--iterations`, and uses reduced sizes (`wide 400`, `deep 300`, `typed arith 300`,
`lr 500`, `memo 200` segments, `diag 1024`). `--capture-lr` (with `--lr-tree` /
`--lr-capture`) still selects just the legacy `CaptureExprLR` pair.

On `memo-revisit`, `item` is a rule wrapping a counting `matcher` that consumes a
run of digits. Each segment `12345678,` makes the 16 branches `item >> ch('a')` ..
`item >> ch('p')` consume digits, fail on `,` and rewind before bare `item`
succeeds. Tree memoizes `item` per position (one `matcher` call per segment
position plus one failing `*seg` probe at EOF: `segments + 1` calls); capture has
no rule memo and re-evaluates `item` on every branch (`17 * (segments + 1)` calls).
At formal sizes that is **2,001 vs 34,017** `matcher_calls`. Read `matcher_calls`
together with time and `nodes`: `memo` only reports surviving entries.

## Generic benchmark protocol

`test/perf/generic_pinned.ps1` runs fixed-core comparisons on Windows with every
process pinned to `-Processor` (default 0) at High priority and
`SetThreadExecutionState` keep-awake. Formal defaults are 8 AB/BA rounds (four
first/second positions per side) of `--iterations 20`, same-binary (or
same-executor) self-controls, bracketing calibrations that must agree within
`-Settle` (5%) before a burst starts, and automatic remeasurement when bracket
drift exceeds 5% (up to 3 attempts, then the script fails rather than reporting
drifted numbers).

- `-Kind ab` (default when `-Base` is given): A = `-Base`, B = `-New`, identical
  `--mode` (`-Modes`, default `all`) and `--iterations` (default 20). Pass
  `-Iterations 0` to omit `--iterations` and keep each row's built-in count (needed
  for legacy `reused entry` per-entry timing). `-Policy full|single|both` (default
  `both`). Preflight requires identical `pair|mode` row sets and equal
  `semantic_digest` **and** `diagnostic_digest` on every row; timed rounds recheck
  digests and `nodes`/`memo`/`matcher_calls` stability per side.
- `-Kind executors` (default when `-Base` is omitted; default `-Modes
  json,ast,lr,memo`): A = `peglib_bench --executor tree`, B = `peglib_bench
  --executor capture` on `-New` in separate pinned processes, interleaved AB/BA.
  Pair key is `pair`; preflight and every round require tree and capture
  `semantic_digest` to match. Tree-vs-tree and capture-vs-capture self-controls
  bound noise.
- `-Kind direct` (use with `-Policy none` or omitted; script runs policy `none`):
  `peglib_bench_none.exe` on `-New` with A = `--executor capture` (capture `diag_none`)
  and B = `--executor direct`. Preflight and rounds require equal `semantic_digest`
  on shared `pair` keys. Controls are capture-none vs capture-none and direct vs
  direct. Use `-Modes json,ast,memo` for the non-LR direct-covered pairs.
- S1 ABI comparison: build `peglib_direct_abi_bench` and run it (no `--quick` for
  2,000 inner iterations); its map file at `test/direct_abi.map` records entry and
  core evaluator symbol addresses.
- `-Quick`: 1 round of 1 timed iteration with no settle loop (smoke only, never a
  performance conclusion).
- S1 ABI comparison: build `peglib_direct_abi_bench` and run it (no `--quick` for
  2,000 inner iterations); its map file at `test/direct_abi.map` records entry and
  core evaluator symbol addresses.
- S2 template scale: compile `test/perf/direct_compile_probe.cpp` three times with
  `DIRECT_PROBE_MODE=1` (Build `parse_direct` only), `2` (Drop `recognize_direct`
  only) and `3` (both), recording compile time, compiler peak memory and `.obj` size.
- Different groups use different process flags and inner loop counts, so compare
  absolute times only within one group and compute ratios within each alternating
  round.
- `paired.sh` is the non-pinned POSIX shell AB/BA alternative (default 8 rounds,
  bench args after `--`). It preflights `--quick`, checks `ok` and identical
  `workload` sets, and reads `workload` names from the TSV rather than hard-coding
  legacy names.

### Independent memory and counters

Timing executables never define `PEGLIB_CAPTURE_STATS` or allocation-tracking
macros. Counts and memory are measured in separate processes:

1. `generic_memory.ps1` joins `peglib_bench_memory.exe` (global `operator new`
   tracking) and `peglib_bench_rss.exe` (uninstrumented) by running **one case per
   process** for eight cases (tree and capture of `json-wide`, `typed-arith`,
   `lr-sum`, `memo-revisit` at non-quick sizes unless `-Quick` is passed). Each
   process runs one untracked warmup, then one tracked parse in an inner scope:
   - `allocated_bytes` / `allocations`: cumulative requested bytes and call count
     during the parse;
   - `live_peak_bytes`: maximum simultaneously live requested bytes during the
     parse (real-time high-water mark, not cumulative);
   - `retained_bytes`: requested bytes still live just after parse returns while
     `Context` and result are still in scope (before scope teardown). This includes
     live Context arena/memo/log buffers — for scalar ASTs (`long long`, `Span`) the
     heap AST payload is zero, so `retained_bytes` is retained parse state, not AST
     payload. After scope teardown the driver verifies `live_bytes == 0` (no leaks
     or escaping allocations).
   - `peak_working_set_bytes` / `peak_private_bytes`: Windows process-lifetime peaks
     taken only from the uninstrumented `rss` process so allocation headers never
     pollute process peaks.
   Both executables cross-check `bytes`/`nodes`/`memo`/`matcher_calls`/`ok`; a
   mismatch exits non-zero.
2. `peglib_capture_stats --capture-stats` prints a multi-row TSV (`workload` first):
   - `typed-arith-sparse`: non-LR sparse `parse_ast_capture` on `TypedArith`
     (`events`, `events_rule/leaf/choice/rep`, `records` = 0 for sparse,
     `reserved_bytes` from event capacity);
   - `lr-sum-lr` and `lr-span-lr`: left-recursive linked-graph `parse_ast_capture`
     on `LrArith` and `CaptureExprLR` (`records`, `reachable` / `unreachable`,
     `lr_attempts`, `growth`, `seed_hits`, `undo`/`rewound`, `storage_*`).
   `record_bytes` and `event_bytes` report `sizeof(CaptureRecord)` (40 B currently)
   and `sizeof(SemanticEvent)` (32 B). `--quick` uses reduced inputs.

## Current generic baseline (2026-12-23)

Environment and provenance: MSVC `19.51.36260` Release (VS 18 2026 Community),
Core i5-1340P on AC power, processes pinned to logical processor 0 at High priority
with keep-awake. Source was HEAD `f2dd83a2456b93300723cbb664de7fd1ee72f828` plus
this round's benchmark-protocol changes and the `capture_first_leaves` `?:` →
`if constexpr` fix (which fixes cyclic-FIRST template instantiation depth and
changes no numeric FIRST result). Formal executables were copied to
`build-review/formal-bin/` before measuring; no builds or tests ran during timing.
MSVC Release `ALL_BUILD`, full CTest (68/68) and all benchmark/script `--quick`
checks passed. Raw rounds and summaries are under `build-review/measure/`:
`generic-legacy-default-formal/`, `generic-ab-formal/`, `generic-exec-formal/`,
`generic-memory.tsv`, `capture-stats.tsv`.

All three groups passed `ok=1`, per-policy diagnostic fingerprint stability and
pair `semantic_digest` checks; formal bursts passed 5% settle and 5% bracket-drift
gates without discarded samples.

### Legacy workloads at built-in inner iteration counts

`generic_pinned.ps1 -Kind ab -Policy both -Modes legacy -Iterations 0` with A and B
pointing at the same binary (self-paired baseline and noise bound), 8 AB/BA rounds
keeping the built-in 100/300/1500 inner iterations. Values are B-side round
medians with the min..max of the 8 round means; controls are `full / single`.

| workload | `diag_full` median ms (range) | `diag_single` median ms (range) | nodes | live memo | self-control (full / single) |
|---|---:|---:|---:|---:|---|
| json wide array | 22.417 (22.069..23.146) | 22.686 (22.024..24.313) | 52,006 | 64,009 | -0.2% / +1.3% |
| json deep nest | 2.773 (2.515..3.000) | 2.423 (2.358..3.017) | 7,505 | 12,006 | -2.2% / -0.3% |
| arith dense (backtrack) | 1.555 (1.527..1.676) | 1.568 (1.523..1.706) | 7,501 | 83 | +0.7% / +0.3% |
| expr left-recursive | 1.396 (1.351..1.435) | 1.416 (1.349..1.644) | 5,002 | 5,001 | -2.4% / +3.0% |
| lua chunk | 36.991 (36.534..37.283) | 27.330 (27.080..28.196) | 42,002 | 286 | +0.5% / +0.6% |
| json end failure | 20.221 (19.782..20.578) | 19.784 (19.296..20.568) | 52,002 | 64,009 | -0.1% / +0.7% |
| arith reused entry | 97 ns | 40 ns | 0 | 77 | +0.5% / +2.5% |
| LR reused entry | 13,419 ns | 12,690 ns | 52 | 51 | -7.9% / -0.1% |
| diag positional text | 4.258 (4.203..4.386) | 3.240 (3.124..3.384) | 8,193 | 2 | 0.0% / -2.1% |

`reused entry` rows are per public entry (ns/parse); the other rows are ms/parse.
On microsecond-scale `LR reused entry`, per-batch noise reaches several percent
(the -7.9% full self-control here), so only the built-in-iteration run is meaningful
and small deltas are unproven. A separate `generic-ab-formal` run of all 27 rows at
uniform `--iterations 20` (A and B identical) also passed and is retained in
`build-review/measure/generic-ab-formal/summary.md`; it is omitted below because
its information duplicates the self-controls and executor tables.

### Tree versus capture, process-interleaved (`generic-exec-formal`)

`-Kind executors -Policy both -Modes json,ast,lr,memo`: `--executor tree` and
`--executor capture` run in separate pinned processes, 8 AB/BA rounds of 20 timed
iterations. `capture/tree` is median(B ms) / median(A ms); smaller means capture is
faster. Controls are `tree self / capture self`. `semantic_digest` matched between
tree and capture in every round.

**`diag_full`**:

| pair | tree ms (range) | capture ms (range) | capture/tree | round ratio range | self-control tree/cap | tree nodes |
|---|---|---|---|---|---|---|
| `json-wide-rec` | 22.184 (21.167..23.399) | 1.730 (1.717..1.754) | 0.078x | 0.075x..0.082x | -1.4% / 0.0% | 52,006 |
| `json-deep-rec` | 2.266 (2.185..2.966) | 0.270 (0.261..0.304) | 0.119x | 0.090x..0.122x | -4.6% / +0.1% | 5,005 |
| `json-unclosed-rec` | 22.323 (21.898..24.115) | 1.745 (1.695..1.924) | 0.078x | 0.071x..0.088x | +1.5% / +0.4% | 52,002 |
| `json-mid-failure` | 10.944 (10.533..11.769) | 0.872 (0.847..0.887) | 0.080x | 0.074x..0.083x | -2.1% / -0.3% | 26,007 |
| `typed-arith` | 25.611 (25.535..27.084) | 2.510 (2.462..2.625) | 0.098x | 0.092x..0.103x | -0.2% / +0.6% | 135,752 |
| `typed-arith-failure` | 14.528 (13.943..15.296) | 1.339 (1.328..1.388) | 0.092x | 0.087x..0.100x | +0.2% / +1.3% | 90,508 |
| `lr-span` | 5.416 (5.163..6.125) | 1.533 (1.522..1.793) | 0.283x | 0.250x..0.327x | -1.6% / +0.8% | 30,005 |
| `lr-sum` | 4.977 (4.779..5.654) | 1.348 (1.324..1.406) | 0.271x | 0.249x..0.282x | +1.1% / -0.7% | 30,007 |
| `memo-revisit` | 5.076 (4.904..5.868) | 1.245 (1.221..1.361) | 0.245x | 0.211x..0.255x | +1.5% / +0.5% | 42,020 |

**`diag_single`**:

| pair | tree ms (range) | capture ms (range) | capture/tree | round ratio range | self-control tree/cap | tree nodes |
|---|---|---|---|---|---|---|
| `json-wide-rec` | 22.615 (21.934..22.951) | 1.100 (1.084..1.129) | 0.049x | 0.048x..0.051x | -0.8% / -0.2% | 52,006 |
| `json-deep-rec` | 2.136 (2.081..2.662) | 0.166 (0.156..0.169) | 0.078x | 0.062x..0.081x | -6.7% / -1.3% | 5,005 |
| `json-unclosed-rec` | 21.881 (21.722..22.573) | 1.104 (1.075..1.111) | 0.050x | 0.049x..0.051x | -0.9% / +0.4% | 52,002 |
| `json-mid-failure` | 10.512 (10.344..11.103) | 0.553 (0.543..0.581) | 0.053x | 0.050x..0.055x | +0.6% / -0.5% | 26,007 |
| `typed-arith` | 25.502 (23.780..26.437) | 2.311 (2.267..2.434) | 0.091x | 0.086x..0.097x | -1.4% / 0.0% | 135,752 |
| `typed-arith-failure` | 14.135 (13.175..15.201) | 1.200 (1.174..1.297) | 0.085x | 0.077x..0.090x | -3.3% / -0.1% | 90,508 |
| `lr-span` | 5.179 (4.654..5.805) | 1.678 (1.557..1.720) | 0.324x | 0.288x..0.359x | -0.6% / +0.4% | 30,005 |
| `lr-sum` | 4.944 (4.532..5.986) | 1.441 (1.390..2.645) | 0.292x | 0.266x..0.442x | +1.8% / -1.0% | 30,007 |
| `memo-revisit` | 4.447 (4.400..5.103) | 1.096 (1.071..1.333) | 0.246x | 0.234x..0.261x | +2.6% / +0.1% | 42,020 |

Observations (what this baseline establishes, not a forecast of further gains):

- Non-LR `json` recognition (success and failure) and non-LR `typed-arith` (sparse
  events + ACT fold) run at **0.05x–0.12x** of tree time; the LR pairs run at
  **0.27x–0.32x**, with identical values and consumed positions.
- `memo-revisit` isolates why: tree's memo limits `matcher` calls to **2,001** while
  capture recomputes **34,017** times (17x), yet tree is still about **4x slower**
  (`capture/tree` 0.245x/0.246x). A tree memo hit still pays `RuleEntity::match`
  hash lookup, rule frame/summary merging and node graph costs, whereas capture's
  unmemoized replay goes through a lightweight matcher-leaf path. Improving generic
  PEG memoization therefore means reducing memo-hit/frame constant costs or adding
  selective memo, not turning global packrat back on; unmemoized capture still
  exposes general PEG backtracking to exponential worst cases.

### Independent memory and CaptureStats results

From `generic_memory.ps1` (non-quick sizes, one case per process, tracked and RSS
fields cross-checked equal):

| case | input bytes | allocated_bytes | allocations | live_peak_bytes | retained_at_end (incl. ctx) | nodes | RSS peak WS | RSS peak Private |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| json-wide-tree | 32,001 | 16,548,487 | 164,254 | 15,503,238 | 15,503,238 | 52,006 | 21,856,256 | 19,042,304 |
| json-wide-capture | 32,001 | 37,991 | 79 | 36,559 | 36,559 | 0 | 4,157,440 | 991,232 |
| typed-arith-tree | 22,499 | 21,917,648 | 368,385 | 11,484,860 | 10,733,997 | 135,752 | 17,879,040 | 15,159,296 |
| typed-arith-capture | 22,499 | 2,595,691 | 13,119 | 2,509,410 | 35,143 | 0 | 6,930,432 | 3,915,776 |
| lr-sum-tree | 9,999 | 4,927,680 | 85,086 | 4,135,766 | 4,135,726 | 30,007 | 9,498,624 | 6,373,376 |
| lr-sum-capture | 9,999 | 1,384,891 | 5,178 | 1,291,000 | 33,711 | 0 | 7,360,512 | 4,608,000 |
| memo-revisit-tree | 18,000 | 4,519,555 | 90,151 | 3,272,405 | 3,272,325 | 42,020 | 8,261,632 | 5,222,400 |
| memo-revisit-capture | 18,000 | 174,359 | 112 | 170,975 | 39,047 | 0 | 4,276,224 | 1,044,480 |

For capture rows, `retained_at_end` is sampled while the caller's `ctx` is still
alive: `parse_ast_capture`'s internal log/event segments are freed before return,
so that column is mainly Context diagnostic/expectation state — neither the
capture log peak nor AST heap payload. `live_peak_bytes` captures the log during
the parse. Capture RSS peaks also include process startup and warmup.

CaptureStats (`peglib_capture_stats --capture-stats`, non-quick; `record_bytes` =
40 B, `event_bytes` = 32 B; `reserved_bytes` is reserved log/event capacity, not
bytes written):

| workload | rules evaluated | simple_frames | lr_head_frames | lr_attempts | growth | seed_hits | records | events | reserved_bytes |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| typed-arith-sparse | 42,751 | 42,751 | 0 | 0 | 0 | 0 | 0 | 75,000 | 2,400,256 |
| lr-sum-lr | 15,003 | 5,002 | 1 | 5,001 | 4,999 | 5,000 | 30,000 | 0 | 1,208,320 |
| lr-span-lr | 15,002 | 5,001 | 1 | 5,001 | 4,999 | 5,000 | 29,999 | 0 | 1,208,320 |

`typed-arith-sparse` has `generic_frames` = 0 and `loop_frames` = 0 (pure sparse
events); the two LR rows use the linked graph with 5,000 seed hits out of 5,001 LR
attempts. Full per-field rows (`choice_*`, `undo`, `reachable`, `storage_*`) are in
`build-review/measure/capture-stats.tsv`.

## Deep nesting and the stack

peglib's tree executor is recursive descent: input nested N levels puts N rule-call
frame chains (`value` → `array` → `value_list` → `value`) on the C++ stack. Time per
level is roughly constant (MSVC Release with an 8 MB stack measured ~2276 ns at
depth 1500, 2150 at 2000, 2343 at 2500; GCC `-O2` ~958 ns at depth 1500 rising to
~1407 ns at 24000). Stack capacity per level is a property of the compiled binary:
inlining and translation-unit layout change frame size, so measure the binary at
hand with `peglib_bench --depth` (one depth per run; past the ceiling the process
crashes).

Each cell is `depth that parses / next depth that fails` at one nesting per call.

| binary | approx. bytes per level | 1 MB stack | 8 MB stack |
|---|---:|---|---|
| GCC 15.2 `-O2` | 1.8 KB | 575 / 600 | 4750 / 5000 |
| GCC 15.2 `-O0` | 3.2 KB | 300 / 325 | 2500 / 2750 |
| GCC 15.2 `-O2`, AddressSanitizer + UBSan | 13 KB | 75 / 100 | 600 / 700 |
| MSVC 19.51 Release (`/O2`) | 3.3 KB | 350 / 375 | 2500 / 2750 |
| MSVC 19.51 Debug (`/Od`) | 8.4 KB | 175 / 200 | 1000 / 1250 |

8 MB is Linux's default stack and what CMake links on MSVC (`/STACK:8388608`); 1 MB
is MSVC's link default. The MSVC Debug cells come from the CMake Debug target and a
direct `cl /Od` build, which differ in `/RTC1` and debug CRT. GCC per-level sizes
come from bisecting `ulimit -s` at depth 1000; MSVC sizes are 8 MB divided by the
depth that parses. A standalone one-off JSON grammar under GCC `-O2` took 1554 B per
level versus 1775 B in four-grammar `bench.cpp`.

What helps and what does not:

- Bigger stacks (`/STACK:`, `ulimit -s`, or a thread with a larger stack).
- Keep flat input flat in the grammar: use repetition (`item >> *(',' >> item)`),
  not right recursion (`item >> (',' >> list) | item`), which turns input length
  into C++ stack depth.
- AddressSanitizer multiplies frame size several-fold; a parse that fits normally
  can fail with `AddressSanitizer: stack-overflow`.
- Untrusted input can nest deeper than any stack allows: there is no depth limit
  today, so exceeding the stack is a crash, not a diagnostic. Heap-allocated parse
  frames are a different engine and are ruled out.

## Compile time

### Peak compiler memory (2026-12-21)

Visual Studio 18 / MSVC `19.51` Release, default `ALL_BUILD`, `--parallel 1`.
Compiler process-tree `PeakWorkingSet64` was polled every 75 ms and the largest
single-compiler peak recorded. Both builds succeeded. This machine changed power
state during the comparison, so wall times were not compared; **8878.5 MiB** is the
compile-memory baseline for subsequent compile-memory work.

| version | peak compiler memory | change |
|---|---:|---:|
| modular headers, before constexpr probe deduplication | 9265.5 MiB | baseline |
| reuse the body probe for FIRST/choice-table initialization | 8878.5 MiB | -4.2% |

### Translation-unit compile time

`compile_time.cmake` builds each translation unit three times from scratch,
reports the best, and subtracts the build tool's own startup/project load time
(~0.9 s on this machine, fluctuating 2.3–3.1 s between samples; WSL reading Windows
drives over `/mnt/d` adds several hundred ms). Measured 2026-12-10; GCC Release is
`-O3`, MSVC is `/O2`. The `bench.cpp` row predates the 2026-12-23 extra suites and
measured its then four-grammar version.

| translation unit | GCC 15.2 `-O3` | MSVC 19.51 Release |
|---|---:|---:|
| `#include "peglib.h"` in an empty unit | 661 ms | 1360 ms |
| `test/perf/bench.cpp` (then four grammars over `char`, no actions) | 6936 ms | 5977 ms |
| `test/json_test.cpp`: a DOM through typed actions, a skipper | 5316 ms | 4984 ms |
| `test/lua_test.cpp`: a `Token` grammar; a grammar with left recursion | 8352 ms | 9267 ms |
| `yueshi/src/lua/lex.cpp`: yueshi's lexer, 13 rules | 4730 ms | 6492 ms |
| `yueshi/src/lua/parser.cpp`: yueshi's token grammar, 65 rules | 13,701 ms | 14,816 ms |

Samples of one unit vary by up to a third on MSVC, and a difference of a few hundred
milliseconds means nothing. The largest grammar takes about 14 s on both compilers.
The MSVC limit to watch is C1202 / template instantiation depth (`DESIGN.md` 4.5),
which yueshi stays well below.

## Retained historical references

Facts below are cited by `docs/DESIGN.md` or explain current layout choices; they
are historical measurements, not current baselines.

- **Type sizes (`--sizes`, MSVC x64 Release, re-verified 2026-12-23).** Sizes are
  compile-time policy properties (`Context<CharT, UserData, Diag>`):

  | policy | FailureSummary | RuleState | LRFrame | `Context<char>` |
  |---|---:|---:|---:|---:|
  | full | 16 | 48 | 88 | 544 |
  | single | 32 | 64 | 120 | 472 |

  Single inlines one 24-byte `Expectation` per summary (32-byte summary) instead of
  a 16-byte `{pos, ExpectSet*}`, so it removes expectation-set tables from Context
  yet enlarges memo entries and rule/LR frames; an independent linked diagnostic
  stack added one pointer to Context and LRFrame (earlier tables show 536/464 and
  80/88). In a Dec-14 process sample of the generic default workloads, single's
  peak working set / private bytes were +6.0% / +6.8% over full — one reason full
  remains the library default and `diag_none` is a separate policy.
- **Cross-entry LR generation invalidation (I14, `DESIGN.md` §5.21).** With 50
  operands and 1500 public entries on one reused Context, generation invalidation
  costs ~19.8 ms per 1500-entry batch (~13 µs/entry; also ~13 µs in the current
  baseline above) versus ~0.03 ms for an ordinary memo hit. An independent
  overlapping-entry probe measured 84 ms on old `main`, 104 ms at lexical-commit
  `90709e6` and 452 ms with generations. This trades repeated-entry throughput for
  cross-entry LR correctness (interlocking cycles across entries); non-LR grammars
  and fresh-Context throughput are unaffected.
- **Previous API (v1, commit `a1d6188`) comparison (`DESIGN.md` §5.1, §8.5).**
  Measured 2026-12-04 against v1 headers built with that commit's harness (plus a
  node counter), `paired.sh` 7 alternating rounds, medians in ns/parse. The current
  engine (`v2`) builds a TreeNode per rule match rather than per combinator,
  amortizes cut sweeps, keeps in-progress memo entries alive instead of sweeping
  them cubically with depth, evaluates ordinary rule bodies once instead of twice,
  and publishes complete memo snapshots without hash writeback on every hit.

  | workload | GCC v1 ns | GCC v2 ns | GCC Δ | MSVC v1 ns | MSVC v2 ns | MSVC Δ | nodes v1 → v2 |
  |---|---:|---:|---:|---:|---:|---:|---:|
  | json wide array | 13,201,252 | 8,908,841 | -32.5% | 32,930,476 | 22,598,148 | -31.4% | 164,015 → 52,006 |
  | json deep nest | 16,816,448 | 1,434,226 | -91.5% | 21,093,058 | 3,194,797 | -84.9% | 22,521 → 7,505 |
  | arith dense (backtrack) | 2,147,944 | 744,545 | -65.3% | 4,877,705 | 1,730,951 | -64.5% | 30,004 → 7,501 |
  | expr left-recursive | 1,768,645 | 698,805 | -60.5% | 3,319,149 | 1,395,088 | -58.0% | 15,003 → 5,002 |
  | lua chunk | 38,917,989 | 20,422,158 | -47.5% | 70,465,795 | 41,017,698 | -41.8% | 246,025 → 42,002 |

  Those v2 numbers are the 2026-12-04 baseline, before capture, `diag_single` and
  later tree-engine changes; use the 2026-12-23 tables above for current work.
