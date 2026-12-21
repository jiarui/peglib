# peglib performance baseline

The numbers behind the performance criterion of
[docs/DESIGN.md](../../docs/DESIGN.md) section 8 (a regression over 5% must be
explained or removed), and the tools that take them. Nothing here is a test:
the benchmark targets are off by default (`-DPEGLIB_BUILD_BENCHMARKS=ON`) and
are not registered with ctest. The real Lua frontend has a separate
[benchmark and baseline](FRONTEND_BASELINE.md), and the proposed optimization
work is in [docs/PERFORMANCE.md](../../docs/PERFORMANCE.md).

| question | tool | numbers |
|---|---|---|
| How long does a parse take? | `peglib_bench` | [Parse time](#parse-time) |
| How much C++ stack does deep nesting take? | `peglib_bench --depth` | [Deep nesting and the stack](#deep-nesting-and-the-stack) |
| How long does a grammar take to compile? | `compile_time.cmake` | [Compile time](#compile-time) |
| How long do Lua lexing, parsing and `compile_source` take? | `yueshi_frontend_bench` | [Frontend baseline](FRONTEND_BASELINE.md) |
| How many captures survive, and what does their log allocate? | `peglib_capture_stats --capture-stats` | [Capture storage](#capture-storage-and-the-specialized-lr-loop-2026-12-14) |

## How to reproduce

```sh
cmake -S . -B build-bench -DPEGLIB_BUILD_BENCHMARKS=ON
cmake --build build-bench --target peglib_bench peglib_bench_single
build-bench/test/peglib_bench            # a measurement run with diag_full
build-bench/test/peglib_bench --quick    # a smoke run: a tenth of the iterations
build-bench/test/peglib_bench_single --quick       # the same, with diag_single
build-bench/test/peglib_bench_single --sizes       # diagnostic storage sizes
build-bench/test/peglib_bench --capture-lr         # the same LR grammar and AST through tree/capture
cmake --build build-bench --target peglib_capture_stats
build-bench/test/peglib_capture_stats --capture-stats  # records, reachability, undo and allocation high water
cmake -DBUILD_DIR=build-bench/ct -P test/perf/compile_time.cmake
```

Build it in Release. On GCC and Clang the target adds `-O2` in every
configuration; MSVC's Debug configuration stays unoptimized, and it, like any
build with AddressSanitizer, takes a 500-level nest by default instead of 1500
([below](#deep-nesting-and-the-stack)).

`peglib_bench` reports the mean over a batch of parses, each on a fresh
`Context`, so memo and node allocation are in every number; and `nodes`: how
many nodes one parse allocated (`Context::node_count()`). The `reused entry`
workloads instead keep one Context and reset it to the same position: the
ordinary arithmetic grammar reuses its memo, while the LR workload pays for
the deliberate generation invalidation at each public entry. `json end
failure` includes taking the diagnostic; `diag positional text` uses a zero
memo limit to exercise collection of distinct owned expectation strings.
`--capture-lr` runs only `LR tree AST` and `LR capture AST`: the same typed
left-recursive grammar, input and AST span result through the two executors.
`--lr-tree` or `--lr-capture` selects one side in a separate process, including
for process-peak comparisons. The `nodes` column is the Context's TreeNode
count; capture records are a separate, executor-local structure and are not
included in that column.

For the five original workloads, any old `peglib_bench` can be paired with the
new one. To compare the added workloads against an older engine, compile this
same harness against that revision's headers; an old binary does not contain
those rows.

Every number here is from one machine, and numbers from two machines are not
comparable. What the next change is compared against is a run on the same
machine, with the two builds alternated:

```sh
sh test/perf/paired.sh <old>/test/peglib_bench <new>/test/peglib_bench
```

seven runs of each, and per workload the median of each and the ratio:
whatever the machine does meanwhile (thermal state, background load) then
happens to both builds alike. On most machines a difference under about 5% is
noise, and a difference that matters is still there in a second run.

The machine behind the numbers below: a Core i5-1340P (12 cores, 16 threads);
GCC 15.2 under WSL2 (Linux 6.18, 7 GB), MSVC 19.51 (Visual Studio 18 2026) on
Windows 11 build 26300. Measured on 2026-12-04 with nothing else running.

## Workloads

| workload | grammar | input | iters | what it stresses | nodes |
|---|---|---|---:|---|---:|
| `json wide array` | `Json` | `[{"k":0},{"k":0},...]`, 4000 members, 32001 B | 100 | repetition; memo and node allocation | 52,006 |
| `json deep nest` | `Json` | `[[[...42...]]]`, depth 1500, 3002 B | 100 | recursion: a memo entry and a node per level | 7,505 |
| `arith dense (backtrack)` | `Arith` | `a+b-c*d/...`, 5000 operands, 9999 B | 300 | ordered choice and its failure paths | 7,501 |
| `expr left-recursive` | `ExprLR` | `0+1+2+...`, 5000 operands, 9999 B | 300 | the seed-and-grow loop of a left-recursive rule | 5,002 |
| `lua chunk` | `Lua` | `a=10+10+10+10;` 2000 times, 28000 B | 100 | many rules; a left-recursive expression | 42,002 |
| `json end failure` | `Json` | the wide array without its final `]` | 100 | failure summaries and taking the report | 52,002 |
| `arith reused entry` | `Arith` | 50 operands; 1500 entries on one Context | 1500 | ordinary cross-entry memo hits | 0 |
| `LR reused entry` | `ExprLR` | 50 operands; 1500 entries on one Context | 1500 | LR generation invalidation and re-evaluation | 52 |
| `diag positional text` | `Diagnostics` | 8192 positions; distinct custom text | 100 | expectation-set and owned-string collection | 8,193 |

The grammars are in `bench.cpp`, the inputs in `fixtures.hpp`. A parse counts
only when it consumed the whole input (`ok` is 1).

## Parse time

### This baseline

Medians of 7 runs: ns/parse, and MB of input per second.

| workload | GCC 15.2 `-O2` | MB/s | MSVC 19.51 Release | MB/s |
|---|---:|---:|---:|---:|
| json wide array | 8,908,841 | 3.4 | 22,598,148 | 1.4 |
| json deep nest | 1,434,226 | 2.0 | 3,194,797 | 0.9 |
| arith dense (backtrack) | 744,545 | 12.8 | 1,730,951 | 5.5 |
| expr left-recursive | 698,805 | 13.7 | 1,395,088 | 6.8 |
| lua chunk | 20,422,158 | 1.3 | 41,017,698 | 0.7 |

### Single-pass memo snapshots, 2026-12-12

The lexical-commit change briefly used a second diagnostic parse. That design was replaced by immutable
single-pass summaries, explicit LR publication and cache generations, and memo-linked expectation-set
collection. The following is a new MSVC Release comparison against `main`, not a rebaseline of the GCC
numbers above. Both binaries compile this same harness, so the added workloads are measured too. Seven
alternating rounds per binary, pinned to one P core at high priority; medians, all workloads consumed the
whole input or produced the intended end-of-input failure in every round.

| workload | main (ms) | single-pass (ms) | change |
|---|---:|---:|---:|
| json wide array | 23.545 | 22.167 | -5.8% |
| json deep nest | 2.784 | 2.555 | -8.2% |
| arith dense (backtrack) | 1.492 | 1.580 | +5.9% |
| expr left-recursive | 1.446 | 1.432 | -0.9% |
| lua chunk | 35.332 | 35.578 | +0.7% |

The added workloads cover the costs that the original five do not. Reused-entry times are per public
entry, with 1500 entries on one Context. The node column is the number allocated by one entry, not the
Context's cumulative total.

| workload | main | single-pass | change | nodes: main -> single-pass |
|---|---:|---:|---:|---:|
| json end failure | 21.061 ms | 19.207 ms | -8.8% | 52,002 -> 52,002 |
| arith reused entry | 15 ns | 101 ns | +57 ns | 0 -> 0 |
| LR reused entry | 20 ns | 13,185 ns | +13.2 us | 0 -> 52 |
| diag positional text | 2.216 ms | 4.230 ms | +90.9% | 8,193 -> 8,193 |

The arithmetic regression is retained deliberately: an independent 12-round review measured +4.7% and
found that dropping published-summary replay for in-progress entries reduced it to about +1%. That replay
is part of the I10 contract, so it is not removed for this number; the rest is within the code-layout and
machine variation seen in these builds. The ordinary repeated entry still allocates no nodes and stays a
memo hit. The LR entry pays about 19.8 ms per 1500-entry batch instead of about 0.03 ms because every
entry replaces the old generation: this is the explicit correctness trade-off of I14, not steady-state
fresh-Context throughput. An independent overlapping-range probe measured 84 ms on `main`, 104 ms at
the lexical-commit commit (`90709e6`) and 452 ms with generations for 1500 entries.

`diag positional text` forces collection with `memo_limit(0)` and distinct text at every position. The
roughly 2x cost on this small workload buys bounded persistent-set and string storage; built-in leaf
expectations are reused across positions and do not grow with input length. The 4096-position unit test
crosses the collection threshold and keeps its peak below 128 sets, while preserving the final text.

A separate 2.69 MB JSON smoke run (best of three) took 0.79 s for a successful parse and 0.81 s for an
end-of-input failure on `main`, versus 0.75 s and 0.74 s with single-pass snapshots. The failed parse
returned the same seven expectation items. The 20,001-item matcher probe called its matcher exactly 20,001
times on both success and failure; there is no hidden diagnostic evaluation. Peak working set for this
memo-heavy probe was 492.1 MiB on `main` and 535.8 MiB with snapshots (+8.9%): a memo entry carries a
16-byte summary and packed `ParseResult`, and the expectation sets are shared and collected. These smoke
numbers establish the complexity change and its memory cost, not a new timing baseline.

### Compile-time diagnostic policies, 2026-12-14

`peglib_bench_single` instantiates the same grammars and inputs with
`Context<char, void, diag_single>`; the ordinary target explicitly uses
`diag_full`, which remains the library default. There is no runtime policy
branch. The first expectation accepted at the furthest position wins in single
mode, rather than the full set's first item in display order. Both policies
retain memo/quiet/LR summary replay and owned-text collection. Recognition,
node counts and intended failures passed every round.

Seven alternating default runs on the same MSVC Release toolchain, pinned to
logical processor 0 at high priority; medians in ns/parse:

| workload | full | single | change |
|---|---:|---:|---:|
| json wide array | 23,011,841 | 22,546,883 | -2.0% |
| json deep nest | 2,855,558 | 2,586,494 | -9.4% |
| arith dense (backtrack) | 1,625,907 | 1,586,350 | -2.4% |
| expr left-recursive | 1,497,651 | 1,412,299 | -5.7% |
| lua chunk | 38,736,689 | 28,986,526 | -25.2% |
| json end failure | 20,004,053 | 19,888,569 | -0.6% |
| arith reused entry | 83 | 36 | -56.6% |
| LR reused entry | 15,702 | 14,051 | -10.5% |
| diag positional text | 4,684,226 | 3,316,211 | -29.2% |

`--sizes` reports the other side of this trade-off on MSVC x64:

| policy | FailureSummary | RuleState | LRFrame | Context<char> |
|---|---:|---:|---:|---:|
| full | 16 | 48 | 80 | 536 |
| single | 32 | 64 | 112 | 464 |

The consuming-fold input pointer and state later added 16 bytes to both Context
layouts; the table reflects the current `--sizes`, while the process observations
below belong to the original diagnostic-policy experiment. Single removes
expectation-set tables from the Context but stores a complete
24-byte `Expectation` in every nonempty summary. The larger memo entries and LR
frames matter more than the smaller Context on memo-heavy inputs. In one
paired observation of complete default runs, sampling each live process every
2 ms, the maximum working set was 27,734,016 bytes for full and 29,392,896 for
single (+6.0%); maximum private bytes were 24,436,736 and 26,107,904 (+6.8%).
These are whole-process observations, not allocation counts or a general
memory ratio. They are the reason single is opt-in and why a compact static
expectation ID is a separate follow-up experiment, not an assumed improvement.

### Capture left recursion, 2026-12-14

`--capture-lr` uses the same typed `CaptureExprLR` grammar and 9,999-byte,
5,000-operand input through both executors, including the final AST span fold.
Each side ran in a separate process for seven alternating rounds per diagnostic
policy, pinned to logical processor 0 at high priority. The medians below are
ns/parse; every round consumed the whole input. Capture allocates no TreeNodes
and writes no rule memo, including while its active frames grow LR seeds.

| policy | tree | capture | change | TreeNodes, tree -> capture |
|---|---:|---:|---:|---:|
| full | 11,865,815 | 4,723,810 | -60.2% | 30,005 -> 0 |
| single | 11,756,152 | 4,726,652 | -59.8% | 30,005 -> 0 |

The node column does not count capture records, so it is not a memory ratio.
Process peaks were measured independently with `GetProcessMemoryInfo`, polling
each running process every 2 ms and using `PeakWorkingSetSize` and
`PeakPagefileUsage`, the same private-commit field as the frontend probe. These
are medians of three separate default runs per mode, in bytes:

| policy | executor | peak working set | peak private |
|---|---|---:|---:|
| full | tree | 10,649,600 | 7,229,440 |
| full | capture | 11,382,784 | 8,577,024 |
| single | tree | 10,784,768 | 7,376,896 |
| single | capture | 11,313,152 | 8,908,800 |

For full, capture raises the two peaks by 6.9% and 18.6%; for single, by 4.9%
and 20.8%. The retained value is only a `Span` in this probe. The retained seed
history and root-sharing records therefore have a real memory cost despite the
larger speedup and zero TreeNode/memo count; this workload is not evidence of a
memory improvement. Capture records remain call-local and are released before
the next fresh-Context iteration.

### Capture storage and the specialized LR loop, 2026-12-14

The first follow-up measured the log itself instead of inferring memory from
`TreeNode == 0`. `peglib_capture_stats --capture-stats` runs one 5,000-operand
parse with an instrumented allocator. Its storage high water includes the old
and new buffers during a reallocation, segment-pointer storage and sibling undo;
it excludes the input, Context, final AST and the scratch vectors used to count
reachability. Each `CaptureRecord` is 48 bytes and each sibling-undo item is 8
bytes. These counters are not in the throughput executables.

The original vector had 34,998 records and capacity for 40,965. Only 29,999
records were reachable from the final root: 4,999 replaced seed roots were
unreachable, while their children were shared. The storage counters were 27
allocations, 5,899,392 cumulative bytes and a 3,277,200-byte high water. Its
1,966,320-byte final reservation therefore did not describe the growth peak.

Two storage changes were then compared independently:

| experiment | time, full | time, single | storage result |
|---|---:|---:|---|
| `std::deque` | +44.8% | +50.4% | 35,016 allocations; 2,359,264-byte high water |
| 256-record segments | -31.5% | -32.5% | 150 allocations; 1,684,584-byte high water |

The times are medians of seven alternating runs against the then-current
vector. `std::deque` reduced the high water but was rejected on throughput.
The fixed segments avoid both record relocation and per-record blocks; their
storage high water includes the block-pointer vector.

Reusing the seed index instead of cloning its root reduced the final log from
34,998 to 29,999 records, all reachable from the root. The 4,999 retained undo
items reserve 43,160 bytes. Record capacity is 30,208 records (1,449,984 bytes),
and the combined log high water is 1,494,272 bytes. Seven alternating runs
against the segment-only version changed full by -5.4% and single by -4.9%.

The specialized `root = tail | base; tail = root suffix` plan keeps the same
29,999 reachable records and the same 1,494,272-byte log high water. Its suffix
must not lead back to the root or tail; other cycles retain general seed/grow.
The initial empty-tail diagnostic and the final shorter-base fallback are
covered in both diagnostic policies, as are cut/Abort, action order and a suffix
containing right recursion. In a final seven-round alternation, ns/parse:

| policy | tree | previous capture | current capture | current / tree | current / previous |
|---|---:|---:|---:|---:|---:|
| full | 6,914,980 | 1,766,780 | 1,652,360 | -76.1% | -6.5% |
| single | 7,075,223 | 1,753,358 | 1,640,063 | -76.8% | -6.5% |

Previous capture here means segmented storage plus sibling undo, before the
specialized loop. Every round consumed the whole input and produced the same
checked span. Core differential tests additionally check the nested AST/action
behavior and initial/final diagnostics.

Process peaks were sampled independently of the timing runs, using three
separate default runs per mode, polling `GetProcessMemoryInfo` every 2 ms and
taking medians. Bytes are `PeakWorkingSetSize` / `PeakPagefileUsage`:

| policy | tree | capture | working-set change | private change |
|---|---:|---:|---:|---:|
| full | 10,539,008 / 7,163,904 | 8,626,176 / 5,943,296 | -18.2% | -17.0% |
| single | 10,706,944 / 7,319,552 | 8,941,568 / 5,656,576 | -16.5% | -22.7% |

This supersedes the earlier observation that capture increased this workload's
process peaks. It is still a directed LR workload, not a claim that every PEG
uses less memory without memoization.

### The previous API, for the record

The criterion was checked against the previous API: its headers as they were
in commit a1d6188, built with the benchmark harness of that commit (plus one
accessor, so that it could count its nodes too). `paired.sh`, 7 rounds each,
medians in ns/parse.

GCC 15.2 `-O2`:

| workload | previous | this | time | nodes |
|---|---:|---:|---:|---|
| json wide array | 13,201,252 | 8,908,841 | -32.5% | 164,015 to 52,006 |
| json deep nest | 16,816,448 | 1,434,226 | -91.5% | 22,521 to 7,505 |
| arith dense (backtrack) | 2,147,944 | 744,545 | -65.3% | 30,004 to 7,501 |
| expr left-recursive | 1,768,645 | 698,805 | -60.5% | 15,003 to 5,002 |
| lua chunk | 38,917,989 | 20,422,158 | -47.5% | 246,025 to 42,002 |

MSVC 19.51 Release:

| workload | previous | this | time | nodes |
|---|---:|---:|---:|---|
| json wide array | 32,930,476 | 22,598,148 | -31.4% | 164,015 to 52,006 |
| json deep nest | 21,093,058 | 3,194,797 | -84.9% | 22,521 to 7,505 |
| arith dense (backtrack) | 4,877,705 | 1,730,951 | -64.5% | 30,004 to 7,501 |
| expr left-recursive | 3,319,149 | 1,395,088 | -58.0% | 15,003 to 5,002 |
| lua chunk | 70,465,795 | 41,017,698 | -41.8% | 246,025 to 42,002 |

Every workload is faster on both compilers; there is no regression to explain.
What is known about where the time went (nothing was profiled line by line for
this engine; TODO.md's "The memo allocates" is where to start):

- **Nodes.** The previous engine built a node on entering every sequence,
  alternation and repetition; this one builds one per rule match, and one per
  alternation whose result is not void.
- **Deep nesting.** Every cut swept the whole memo, and on nested input each
  sweep walked the LR stack: time grew with about the third power of the
  depth. The sweep is amortized now, and a rule that is being evaluated keeps
  its memo entry wherever it is (CHANGELOG, "the engine, found while measuring
  phase 5").
- **Every rule ran its body twice**; now an ordinary rule runs it once.
- **Memo entries are located by reference and published as complete snapshots**,
  which removed the hash lookup every memo hit made to write its state back;
  diagnostic summaries now use the same publication protocol.

## Deep nesting and the stack

peglib is recursive descent: a rule reference is a C++ call. Input nested N
levels deep puts N frame chains on the C++ stack, one per level for the rules
it descends through (here `value`, `array`, `value_list`, then `value` again).
Two things follow.

**Time is linear in the depth.** `peglib_bench --depth` on the json deep nest
input (GCC `-O2`, stack unlimited):

| depth | ns/parse | per level |
|---:|---:|---:|
| 1500 | 1,436,376 | 958 |
| 3000 | 3,364,222 | 1121 |
| 6000 | 7,327,104 | 1221 |
| 12000 | 15,688,238 | 1307 |
| 24000 | 33,769,022 | 1407 |

**The stack is finite, and how deep it goes is a property of the binary.**
How many bytes a level takes depends on what the compiler inlines: compare
`-O0` with `-O2` below. It depends on the rest of the translation unit too:
a one-off probe with the json grammar alone in a translation unit of its own
took 1554 bytes per level under GCC `-O2`, where `peglib_bench`, with four
grammars in its translation unit, takes 1775. So measure the binary at hand,
with `--depth` and one depth per call: past the ceiling the process dies.

Each cell is the depth that parses / the next one measured, which does not.

| binary | about, per level | 1 MB | 8 MB |
|---|---:|---|---|
| GCC 15.2 `-O2` | 1.8 KB | 575 / 600 | 4750 / 5000 |
| GCC 15.2 `-O0` | 3.2 KB | 300 / 325 | 2500 / 2750 |
| GCC 15.2 `-O2`, AddressSanitizer + UBSan | 13 KB | 75 / 100 | 600 / 700 |
| MSVC 19.51 Release (`/O2`) | 3.3 KB | 350 / 375 | 2500 / 2750 |
| MSVC 19.51 Debug (`/Od`) | 8.4 KB | 175 / 200 | 1000 / 1250 |

8 MB is Linux's default stack (`ulimit -s 8192`) and what the CMake target
links on MSVC (`/STACK:8388608`); 1 MB is MSVC's link default, measured with
`bench.cpp` compiled directly. The two MSVC Debug cells therefore come from
two builds, the CMake Debug target and a direct `cl /Od` one, which differ in
`/RTC1` and in the debug CRT.
On GCC the bytes per level are from a bisection over `ulimit -s` at depth
1000; on MSVC, where the stack size is fixed at link time, 8 MB divided by
the depth that parses.

On MSVC Release with 8 MB, time per level is flat too: 2276 ns at depth
1500, 2150 at 2000, 2343 at 2500.

What there is to do about it:

- **A bigger stack**: `/STACK:` on MSVC, or a thread with one; `ulimit -s` on
  Linux.
- **Keep flat input flat in the grammar**: repetition, not right recursion
  (`item >> *(',' >> item)`, not `item >> (',' >> list) | item`). A
  right-recursive rule turns input length into stack depth.
- **AddressSanitizer multiplies the frames**: a parse that fits in a normal
  build can overflow under it, and a test that is fine otherwise fails with
  `AddressSanitizer: stack-overflow`.
- **Untrusted input can be nested deeper than any stack allows**, and that is
  a crash today, not a diagnostic. No depth limit exists (TODO.md, "Ideas").
- Frames on the heap would be a different engine. It is ruled out.

## Compile time

### Current engine: 2026-12-21 compile-memory baseline

Visual Studio 18 / MSVC 19.51 Release, default `ALL_BUILD`, `--parallel 1`.
The measurement polls the build's compiler process tree every 75 ms and records
`PeakWorkingSet64`; the table uses the largest observed single-compiler peak.
Both complete builds succeeded.

| version | peak compiler memory | change |
|---|---:|---:|
| modular headers, before constexpr probe deduplication | 9265.5 MiB | baseline |
| reuse the body probe for FIRST/choice-table initialization | 8878.5 MiB | -4.2% |

The second value is the baseline for subsequent compile-memory work. The
machine changed power state during the comparison, so wall-clock times are not
compared. Raw process samples and build logs are under
`build-compile-experiment/` when that directory is retained.

### Earlier translation-unit measurements

A grammar is C++, so what it costs to compile is part of what it costs.
`compile_time.cmake` builds each translation unit below three times from
scratch, reports the best, and subtracts the time the build tool takes by
itself (about 0.9 s on this machine).

| translation unit | GCC 15.2 `-O3` | MSVC 19.51 Release |
|---|---:|---:|
| `#include "peglib.h"` in an empty unit | 661 ms | 1360 ms |
| `test/perf/bench.cpp`: four grammars over `char`, no actions | 6936 ms | 5977 ms |
| `test/json_test.cpp`: a DOM through typed actions, a skipper | 5316 ms | 4984 ms |
| `test/lua_test.cpp`: a `Token` grammar; a grammar with left recursion | 8352 ms | 9267 ms |
| `yueshi/src/lua/lex.cpp`: yueshi's lexer, 13 rules | 4730 ms | 6492 ms |
| `yueshi/src/lua/parser.cpp`: yueshi's token grammar, 65 rules | 13,701 ms | 14,816 ms |

GCC's Release is `-O3`; MSVC's is `/O2`. Samples of one translation unit
differ by up to a third on MSVC, and on GCC the first sample, taken right
after the sources were copied, was up to four times slower than the best: the
best of three is reported, and a difference of a few hundred milliseconds
means nothing. The largest grammar of the repository takes about 14 s on both
compilers. The limit to watch on MSVC is not time but C1202, the instantiation
limit (docs/DESIGN.md 4.5), and yueshi is far from it.

## History

The optimization log of the previous API (callgrind profiles and passes A to
D, July 2026) is in this file's git history, at the commit before the
redesign was completed. None of it was measured again for this engine.
