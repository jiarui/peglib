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
- `--per-file` reports each input before the suite totals.

`frontend_paired.sh` runs each executable seven times alternately and takes a
median for every stage/workload. `FRONTEND_BENCH_ARGS` passes the same options to
both executables, for example:

```sh
FRONTEND_BENCH_ARGS="--suite corpus" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench
FRONTEND_BENCH_ARGS="--suite micro --per-file" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench
```

The script rejects missing rows, failed checks, changed metadata, unstable counts
and differing fingerprints. Node/memo changes **between** versions are reported,
because reducing them can be the purpose of an optimization. Do not run other
CPU-heavy work while sampling. Numbers from different machines or compiler
options are separate baselines.

## What is measured

| stage | work included | source bytes used for throughput |
|---|---|---|
| `lex` | actual `Tokenizer`: source copy, first-line `#` handling, char PEG, actions, complete Token vector and EOS | source size |
| `parse` | a fresh `Context<Token>` over an already prepared Token vector, `LuaParser::parse_ast`, AST destruction | source size, for comparison with lex/full |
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

This baseline records structural counts, not allocated bytes or peak RSS.
`node_count` does not include the separate children arrays, hash buckets, Token
string payloads, AST Boxes/vectors, expectation sets or arena bookkeeping. The
final `memo_count` is not a high-water mark, and full's two internal Contexts
overlap in ways that the separate lex/parse counts do not capture.

Consequently, these numbers cannot answer how many bytes a complete parse peaks
at. A subsequent memory-only mode should run one stage/workload per process and
separately report cumulative allocated bytes, live-memory high water, process
peak RSS, and the retained Token/AST output. Windows and Unix need their own
process-memory queries. Instrumentation should stay out of the timing path; the
same output fingerprints must be checked in that mode as well. Reference AST
formatting needs a separate validation run or streaming so that its temporary
strings do not contaminate the measured peak.

Token fingerprints cover ids, exact numeric/string payloads and byte ranges. AST
fingerprints cover the existing S-expression printer's node kinds, fields,
children and emitted source spans. Errors include their formatted diagnostics; recovery
includes tree structure, flags, spans and expected items. Direct pre-lexed and
full ASTs must agree. A combined digest identifies each workload and its corpus
aggregation. Changing the debug printer's format also changes this harness's
fingerprint version and requires a new fingerprint baseline.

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
