# Lua frontend benchmark and baseline

`yueshi_frontend_bench` measures the real lexer, token-level parser and
`compile_source`. It complements `peglib_bench`'s small grammars; the optimization
plan and the reasons for this order of work are in
[docs/PERFORMANCE.md](../../docs/PERFORMANCE.md).

The target is controlled by `PEGLIB_BUILD_BENCHMARKS` and is not registered with
CTest. It compiles only `lex.cpp`, `parser.cpp`, `compile.cpp` and the harness. It
therefore works on Windows and with `PEGLIB_BUILD_YUESHI=OFF`; none of the
POSIX-only evaluator sources is needed.

## Reproduce

```sh
cmake -S . -B build-bench \
    -DPEGLIB_BUILD_BENCHMARKS=ON \
    -DPEGLIB_BUILD_YUESHI=OFF
cmake --build build-bench --config Release --target yueshi_frontend_bench

# Single-configuration generators:
build-bench/test/yueshi_frontend_bench --quick
# The Visual Studio Release configuration:
build-bench/test/Release/yueshi_frontend_bench.exe --quick

# A measurement run, then an alternating comparison of two builds:
build-bench/test/yueshi_frontend_bench
sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench
```

The default is three timed iterations per file. `--quick` uses one; `--iterations N`
selects another positive count. Every iteration has a fresh Context and includes
Token/AST ownership and destruction. File reading, grammar initialization,
reference-output formatting, fingerprinting and warmup are outside the timed
region. Every timed iteration still checks success, consumption, output counts
and the root result; an error stops the run with a nonzero exit status.

Options:

- `--suite corpus` selects the 33 root-level `.lua` files in the checked-in
  official Lua 5.4.8 corpus, sorted by path.
- `--suite micro` selects three valid generated Lua inputs, syntax and lexical
  errors, and a separate peglib recovery workload.
- `--suite all` is the default. Positional `.lua` paths instead select custom
  successful inputs.
- `--capture` uses `parse_ast_capture` for the Lua parser in `parse` and `full`.
  Lexing and the separate recovery workload still use the compatibility executor.
- `--diag-single` selects `Context<Token, void, diag_single>` for the standalone
  `parse` stage only. It composes with `--capture`; `lex`, `full` and `recover`
  still use their existing Contexts and diagnostic fingerprints.

`frontend_paired.sh` runs each executable seven times alternately and takes a
median for every stage/workload. `FRONTEND_BENCH_ARGS` passes the same options to
both executables, for example:

```sh
FRONTEND_BENCH_ARGS="--suite corpus" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench
FRONTEND_BENCH_ARGS="--suite micro --per-file" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench
FRONTEND_BENCH_ARGS_B="--capture" \
    sh test/perf/frontend_paired.sh <new>/yueshi_frontend_bench <new>/yueshi_frontend_bench
```

`FRONTEND_BENCH_ARGS_A` and `FRONTEND_BENCH_ARGS_B` append options to only one
side. The last example therefore compares the two parser executors in one binary.
The script rejects missing rows, failed checks, changed metadata, unstable counts
and differing fingerprints. Node/memo changes **between** versions are reported,
because reducing them can be the purpose of an optimization. Do not run other
CPU-heavy work while sampling. Numbers from different machines or compiler
options are separate baselines.

## What is measured

| stage | work included | source bytes used for throughput |
|---|---|---|
| `lex` | actual `Tokenizer`: source copy, first-line `#` handling, char PEG, actions, complete Token vector and EOS | source size |
| `parse` | a fresh `Context<Token>` over an already prepared Token vector, `LuaParser::parse_ast` or `parse_ast_capture`, AST destruction | source size, for comparison with lex/full |
| `full` | actual `compile_source`, including lexing, parsing, diagnostics and destruction | source size |
| `recover` | a separate small `PEG_RECOVER` char grammar, including its tree and recovery diagnostics | generated input size |

`parse` deliberately excludes source/token copying and lexing. It isolates the
PEG engine and AST fold rather than measuring the `Parser` ownership wrapper.
The recovery workload covers the library's recovery protocol; the current Lua
grammar does not declare `PEG_RECOVER`.

A suite's `ms` is the sum of its files' per-file means, not one large concatenated
parse. `mib_s` is total source bytes divided by that sum (1024² bytes per MiB).
The `files`, `tokens`, `nodes` and `memo` columns are sums over the applicable
inputs. The two error inputs contribute to micro/full time and bytes, but have no
Token count. `nodes` is the number of `TreeNode` allocations in one fresh Context,
including abandoned backtracking nodes; `memo` is the final retained entry count,
not cumulative insertions or a high-water mark.

The full public entry does not expose its internal Contexts, so full's node/memo
fields are `-`. They are not zero and are not inferred from the separate stages.
`ok=1` means the expected behavior held; the two error workloads expect no AST
and a nonempty diagnostic, rather than a successful parse.

### Memory coverage

MSVC builds two additional targets, `yueshi_frontend_memory` and
`yueshi_frontend_rss`. The first replaces global `new`/`delete` to count requested
bytes and live allocations; the second has no allocation instrumentation and
uses `GetProcessMemoryInfo` for the process peak working set and peak private
commit. This instrumentation is never present in `yueshi_frontend_bench`.
Run the launcher from the developer environment:

```powershell
cmake --build build-bench --config Release `
    --target yueshi_frontend_memory yueshi_frontend_rss
powershell -ExecutionPolicy Bypass -File test/perf/frontend_memory.ps1 `
    -AllocationBench build-bench/test/Release/yueshi_frontend_memory.exe `
    -RssBench build-bench/test/Release/yueshi_frontend_rss.exe `
    -Suite all > memory.tsv
# The same measurements with the capture parser:
powershell -ExecutionPolicy Bypass -File test/perf/frontend_memory.ps1 `
    -AllocationBench build-bench/test/Release/yueshi_frontend_memory.exe `
    -RssBench build-bench/test/Release/yueshi_frontend_rss.exe `
    -Suite all -Capture > capture-memory.tsv
# Add -DiagSingle to either command for the standalone parser's single policy.
```

The launcher starts a fresh process for every stage/workload, checks that both
executables see the same input metadata, and joins their rows. `-Suite corpus`
or `-Suite micro` selects a suite; `-Workload NAME` selects one file or the
suite total with the suite's name. Direct `--list` and measurement options are
available through `yueshi_frontend_memory --help`.

The memory TSV columns mean:

| column | meaning |
|---|---|
| `allocated_bytes` | cumulative requested payload bytes in global `new`/`new[]`, including temporary allocations |
| `allocations` | number of those calls; direct `malloc` and non-C++ allocations are outside this counter |
| `live_peak_bytes` | high-water mark of tracked requested payload bytes that remain live, excluding allocator bookkeeping |
| `retained_bytes` | tracked bytes still owned by the Token/AST/diagnostic result after its Context is gone, sampled before result destruction |
| `peak_working_set_bytes` | Windows process-lifetime peak working set from the uninstrumented process |
| `peak_private_bytes` | Windows process-lifetime peak private committed memory from that same process |

A suite total sums allocation counts and retained output over its files and
takes the maximum per-file live peak; it does not retain every file's AST
simultaneously. Process peaks include executable startup, source loading and
the identical warmup. The parse process also includes preparation of its input
Token vector. They are whole-process comparisons, not a sum of parsing objects.
Allocation headers used by the instrumented executable are excluded from its
requested-byte counters, which is why process memory is measured in the other
executable. Full's internal lex/parse Contexts are included naturally.

Memory runs validate success, consumption and expected errors without producing
S-expressions or fingerprints. That formatting is deliberately done by the
separate throughput executable, whose quick/paired runs remain the Token/AST /
diagnostic fingerprint gate. The two kinds of executable therefore measure the
same frontend operations without letting validation strings inflate the peak.
`node_count` still excludes children arrays, hash buckets, Token payloads, AST
Boxes/vectors and arena bookkeeping; final `memo_count` is not a high-water mark.

Token fingerprints cover ids, exact numeric/string payloads and byte ranges. AST
fingerprints cover the existing S-expression printer's node kinds, fields,
children and emitted source spans. Errors include their formatted diagnostics; recovery
includes tree structure, flags, spans and expected items. Direct pre-lexed and
full ASTs must agree. A combined digest identifies each workload and its corpus
aggregation. Changing the debug printer's format also changes this harness's
fingerprint version and requires a new fingerprint baseline.

## Capture prototype on 2026-12-14

The explicit `--capture` mode uses the same grammar and static AST fold as the
compatibility parser. It does not build TreeNodes or memoize rule results;
recovery and skippers are outside this prototype. Left recursion has a separate
capture seed/grow path, which these Lua workloads do not exercise. The
benchmark prepares its reference Token/AST/error fingerprints with the original
parser in both modes. All 33 corpus files, the directed inputs and the two error
inputs agreed, including the corpus, micro and recovery aggregate fingerprints. The new core
capture tests also cover backtracking, action order and exceptions, move-only
values, predicates, cut and left-recursion rejection.

The following compares **two modes of the same MSVC Release binary**, with seven
alternating full runs pinned to logical processor 0 at high priority. The `ms`
column is the median in milliseconds; it is not a cross-compiler or historical
timing baseline.

| stage | workload | tree | capture | change |
|---|---|---:|---:|---:|
| parse | corpus | 591.667 | 442.321 | -25.2% |
| parse | micro | 113.184 | 69.726 | -38.4% |
| full | corpus | 1149.422 | 1016.575 | -11.6% |
| full | micro, including errors | 238.849 | 185.531 | -22.3% |

The corpus parse allocated 2,139,336 TreeNodes and retained 164,605 memo entries
in tree mode, and zero of either in capture mode. The micro parse went from
419,076 nodes and 6,839 memo entries to zero. Lexing and the recovery workload
do not use capture; their output counts and fingerprints stayed unchanged.

Memory was then measured with the same tree/capture switch in separate processes.
The table compares this binary in both modes, rather than mixing the older
pre-lifetime-change process baseline into the percentage. Bytes are requested
payload bytes; live peak is the maximum per-file value, and retained is the
Token/AST/diagnostic result after its Context is gone.

| suite/workload | stage | allocated bytes, tree -> capture | allocation calls, tree -> capture | live peak bytes, tree -> capture | retained bytes |
|---|---|---:|---:|---:|---:|
| corpus | parse | 360,432,153 -> 287,462,607 | 5,172,086 -> 208,476 | 20,201,800 -> 11,155,125 | 12,209,578 |
| corpus | full | 1,197,767,317 -> 1,124,797,771 | 8,762,358 -> 3,798,748 | 20,881,734 -> 12,102,867 | 12,209,578 |
| micro | parse | 72,136,431 -> 54,628,761 | 1,052,433 -> 37,063 | 19,520,827 -> 16,636,053 | 2,930,942 |
| micro, including errors | full | 260,075,817 -> 242,408,788 | 1,901,595 -> 865,781 | 20,815,433 -> 17,930,659 | 2,931,581 |
| stat-dispatch | full | 181,396,765 -> 173,407,342 | 1,104,803 -> 505,583 | 20,815,433 -> 17,930,659 | 1,388,919 |

Retained AST bytes did not change. The uninstrumented corpus parse process peak
working set was 30,154,752 bytes in tree mode and 21,295,104 in capture mode;
corpus full was 30,134,272 -> 19,238,912 bytes, with peak private commit
26,566,656 -> 17,625,088 bytes. These are process measurements including startup
and preparation, not sums of Context fields.

This prototype establishes the value of the capture representation on the real
Lua grammar. It does not establish asymptotic bounds for arbitrary PEGs without
memoization, or cover the advanced capabilities listed above.

## Capture segmented storage, 2026-12-14

After the vector log was replaced by 256-record segments and rollbackable seed
links, the same frontend benchmark was run for seven alternating rounds in each
mode, pinned to logical processor 0 at high priority. All seven workload
fingerprints and input metadata agreed. Times are median milliseconds:

| stage | workload | tree | capture | change |
|---|---|---:|---:|---:|
| lex | corpus | 451.463 | 451.676 | +0.0% |
| parse | corpus | 469.449 | 366.506 | -21.9% |
| full | corpus | 927.511 | 830.126 | -10.5% |
| lex | micro | 93.336 | 93.452 | +0.1% |
| parse | micro | 90.191 | 57.666 | -36.1% |
| full | micro | 190.626 | 156.898 | -17.7% |
| recover | core-recovery | 0.274 | 0.283 | +3.3% |

Corpus parse memory was measured in fresh allocation-instrumented and
uninstrumented processes. The retained AST is identical in both modes:

| measurement | tree | capture | change |
|---|---:|---:|---:|
| allocated bytes | 360,432,153 | 97,583,617 | -72.9% |
| allocation calls | 5,172,086 | 213,806 | -95.9% |
| live peak bytes | 20,201,800 | 7,557,547 | -62.6% |
| retained bytes | 12,209,578 | 12,209,578 | 0.0% |
| peak working set bytes, uninstrumented | 30,498,816 | 15,794,176 | -48.2% |
| peak private bytes, uninstrumented | 26,681,344 | 11,751,424 | -56.0% |

Relative to the original capture prototype above, cumulative allocated bytes
fell from 287,462,607 to 97,583,617 (-66.1%) and live peak bytes from 11,155,125
to 7,557,547 (-32.2%). Allocation calls rose slightly from 208,476 to 213,806
(+2.6%): segmented storage makes more, smaller block allocations while avoiding
vector's large relocation buffers. The diagnostic-policy measurements below
predate this storage change and isolate the policy within the older capture
layout; they are not current full-memory totals.

## Diagnostic policy prototype on 2026-12-14

The standalone parser benchmark's `--diag-single` switch selects the policy at
the Context type; it does not change the grammar or AST actions. It composes
with `--capture`. The `lex`, `full` and `recover` stages keep their existing
Contexts, so the reference error fingerprints are unchanged too. Lua's public
`Parser` and `compile_source` continue to use the default `diag_full`; this is
a measurement entry, not a new frontend default.

Two independent seven-round comparisons isolate the policy within each
executor. Both used the same MSVC Release binary, pinned to logical processor 0
at high priority. Every Token/AST/diagnostic fingerprint and input metadata
check passed. Times are median milliseconds:

| workload | tree full | tree single | change | capture full | capture single | change |
|---|---:|---:|---:|---:|---:|---:|
| corpus parse | 657.408 | 573.407 | -12.8% | 440.066 | 387.648 | -11.9% |
| micro parse | 118.260 | 118.328 | +0.1% | 78.462 | 57.416 | -26.8% |

The two `full` columns in the paired raw output measure the same policy and
only indicate run-to-run variation; they are not evidence of a single-policy
improvement. The micro tree comparison likewise shows no established gain.

Corpus memory was measured in fresh processes for all four parse combinations.
The AST was kept alive until the retained-bytes sample and the Context was
already destroyed. All four retained 12,209,578 bytes:

| executor | allocated bytes, full -> single | allocation calls, full -> single | live peak bytes, full -> single |
|---|---:|---:|---:|
| tree | 360,432,153 -> 372,197,153 (+3.3%) | 5,172,086 -> 5,135,534 (-0.7%) | 20,201,800 -> 21,322,937 (+5.5%) |
| capture | 287,462,607 -> 283,794,816 (-1.3%) | 208,476 -> 189,989 (-8.9%) | 11,155,125 -> 11,084,462 (-0.6%) |

The corresponding uninstrumented parse process peak working sets were
30,343,168 -> 31,404,032 bytes for tree and 19,357,696 -> 20,185,088 for
capture. They include executable startup and Token preparation. Together with
the generic benchmark's larger default-suite peaks, these measurements show
that the inline 24-byte `Expectation` trades memory for time on memo-heavy
inputs. Capture avoids the larger memo entries and slightly lowers its live
peak, but its whole-process peak did not decrease in this observation. The
full/single size table and the generic results are in
[BASELINE.md](BASELINE.md#compile-time-diagnostic-policies-2026-12-14).

## Baseline on 2026-12-12

Machine: Intel Core i5-1340P (12 cores, 16 threads), Windows 11 build 26300.
Compilers: MSVC 19.51 (Visual Studio 18 2026), Release `/O2`; GCC 15.2 under
WSL2 (Linux 6.18.58.1), direct `-O2 -DNDEBUG` with the project's strict warnings.
The source revision is the commit that introduces this document.

The GCC executable for this exact local build can be produced without CMake:

```sh
mkdir -p build-bench
g++ -std=c++20 -O2 -DNDEBUG -Wall -Wextra -Wpedantic -Werror \
    -Iinclude -Iyueshi/include \
    -DYUESHI_CORPUS_DIR=\"$(pwd)/yueshi/test/corpus/lua-5.4.8-tests\" \
    test/perf/frontend_bench.cpp \
    yueshi/src/lua/lex.cpp yueshi/src/lua/parser.cpp yueshi/src/lua/compile.cpp \
    -o build-bench/yueshi_frontend_bench
```

MSVC was pinned to logical processor 0 (a P core) at high priority. GCC was
pinned with `taskset -c 0`. Both used three iterations per file and seven
alternating runs; the A median of the self-comparison is recorded below. These
are this machine's starting measurements, not cross-machine thresholds.

### Official corpus

Times are milliseconds for the sum of per-file means over all 33 files.

| stage | GCC ms | GCC MiB/s | MSVC ms | MSVC MiB/s |
|---|---:|---:|---:|---:|
| lex | 382.706 | 1.112 | 490.096 | 0.868 |
| parse (pre-lexed) | 350.054 | 1.215 | 521.077 | 0.816 |
| full `compile_source` | 731.015 | 0.582 | 1032.951 | 0.412 |

### Memory baseline on 2026-12-12

The following is the pre-optimization MSVC measurement, using the two executables
and launcher above. `alloc MB` and `live max MB` are decimal MB; `retained` and
Windows peaks are MiB. A total is one measured pass per file, not a concatenated
source. `stat-dispatch` is the directed workload with the largest live peak.

| suite/workload | stage | alloc MB | allocations | live max MB | retained MiB | peak working set MiB | peak private MiB |
|---|---|---:|---:|---:|---:|---:|---:|
| corpus | lex | 836.890 | 3,590,305 | 5.285 | 10.170 | 11.969 | 7.910 |
| corpus | parse | 360.432 | 5,172,086 | 20.202 | 11.646 | 28.617 | 25.275 |
| corpus | full | 1197.767 | 8,762,358 | 24.290 | 11.646 | 32.766 | 29.541 |
| micro valid inputs | lex | 184.098 | 811,096 | 7.644 | 2.524 | 13.457 | 10.105 |
| micro valid inputs | parse | 72.136 | 1,052,433 | 19.521 | 2.795 | 28.963 | 25.804 |
| micro, including errors | full | 260.076 | 1,901,595 | 27.214 | 2.795 | 35.873 | 32.983 |
| stat-dispatch | full | 181.397 | 1,104,803 | 27.214 | 1.324 | 36.486 | 33.463 |
| core-recovery | recover | 0.527 | 4,690 | 0.193 | 0 | 4.527 | 1.042 |

The complete per-file baseline also covers all 33 corpus files, all directed
inputs, the error paths and the suite totals. Memory fields are process metrics
and allocation metrics, so their scopes must not be substituted for each other.
The original throughput and fingerprint tables below remain the timing baseline.

### Directed workloads

Times are milliseconds for one input, again the median of seven alternating
runs. Counts are identical on the two compilers. `full` has no exposed internal
node/memo counts. The aggregate micro/full row includes both error inputs.
Aggregate times are medians of per-run sums, so they need not equal the sum of
independently selected per-file medians.

| workload | stage | GCC ms | MSVC ms | nodes | final memo |
|---|---|---:|---:|---:|---:|
| lex-scan | lex | 7.756 | 12.903 | 18,819 | 319 |
| lex-scan | parse | 4.558 | 10.238 | 40,981 | 178 |
| lex-scan | full | 12.865 | 23.573 | - | - |
| expr-dense | lex | 14.896 | 25.075 | 66,067 | 112 |
| expr-dense | parse | 21.095 | 36.075 | 123,098 | 5,814 |
| expr-dense | full | 39.183 | 62.901 | - | - |
| stat-dispatch | lex | 47.484 | 69.425 | 78,851 | 359 |
| stat-dispatch | parse | 38.692 | 61.816 | 254,997 | 847 |
| stat-dispatch | full | 86.116 | 140.163 | - | - |
| error-syntax | full | 2.081 | 3.735 | - | - |
| error-lex | full | 0.077 | 0.128 | - | - |
| core-recovery | recover | 0.186 | 0.326 | 1,027 | 52 |
| **micro aggregate** | **lex** | **69.359** | **106.700** | **163,737** | **790** |
| **micro aggregate** | **parse** | **64.693** | **108.477** | **419,076** | **6,839** |
| **micro aggregate** | **full** | **141.660** | **229.331** | **-** | **-** |

| fingerprint scope | value, identical on GCC and MSVC |
|---|---|
| 33-file corpus | `0x7ad0c3252e7f549c` |
| directed micro suite | `0xfc90a4035ab98d92` |
| recovery | `0x2bc55d40a20f6b14` |


The corpus contains 33 files and 446,121 source bytes. One lex/parse pass produces
106,770 Tokens including EOS, 678,495 lexer nodes and 2,139,336 parser nodes.
Final memo totals are 7,990 and 164,605 respectively. No handwritten same-AST
reference has been measured yet, so these tables do not claim a handwritten
speedup ratio. Adding that reference is a subsequent step in the performance
plan; the official Lua compiler performs additional work and is not a substitute.

## Verification for this baseline

- MSVC Release built `yueshi_frontend_bench`, `peglib_bench` and the core tests
  with `/W4 /WX`; GCC built the frontend with the strict warnings above.
- All 32 CTest tests passed under MSVC Release, including the compile-failure,
  warning, clean-configure and subproject checks.
- `--quick` accepted all 33 corpus files, all generated inputs, both error paths
  and recovery on both compilers. The aggregate fingerprints agree across them.
- `frontend_paired.sh` accepted identical builds and rejected deliberately
  changed fingerprints. The full parser corpus and structural tests continue to
  be the semantic gates; the timing harness is not a timing-threshold test.
