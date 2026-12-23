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
# On MSVC, one at a time: the translation units that hold the Lua frontend
# (the bench, the frontend tests) take up to 8 GB each while they compile, and
# two of them together do not fit in 16 GB.
cmake -S . -B build-bench \
    -DPEGLIB_BUILD_BENCHMARKS=ON \
    -DPEGLIB_BUILD_YUESHI=OFF
cmake --build build-bench --config Release --target yueshi_frontend_bench -- -m:1

# Single-configuration generators:
build-bench/test/yueshi_frontend_bench --quick
# The Visual Studio Release configuration:
build-bench/test/Release/yueshi_frontend_bench.exe --quick

# Separate recognition/fold/destruction phases and algorithm counters:
cmake --build build-bench --config Release --target yueshi_frontend_phases yueshi_frontend_stats
build-bench/test/Release/yueshi_frontend_phases.exe --suite corpus
build-bench/test/Release/yueshi_frontend_phases.exe --sizes
build-bench/test/Release/yueshi_frontend_stats.exe --stats-only --suite corpus
build-bench/test/Release/yueshi_frontend_stats.exe --rule-stats --suite corpus

# A measurement run, then an alternating comparison of two builds:
build-bench/test/yueshi_frontend_bench
sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench

# The pinned comparison of two builds in one run: fingerprints, A/B with
# same-binary controls, phases, stats and memory, every process on one logical
# processor, each burst started only when the machine has settled:
powershell -File test/perf/frontend_pinned.ps1 -Base <old>/Release -New <new>/Release -Out <results> -Memory

# The same for several builds in one run: -New against -Base, then each of the
# chain against the one before it, each a complete comparison under -Out:
powershell -File test/perf/frontend_pinned.ps1 -Base <old>/Release -New <step 1>/Release `
    -Chain <step 2>/Release,<step 3>/Release -Out <results> -Memory
```

The machine matters as much as the load on it. This one is a laptop on S0
low-power idle: on its battery it enters modern standby three minutes after
the last input, pinned bursts or not, and leaves it again at irregular
intervals. In the two runs of 2026-12-20, 80 of the 164 calibrations were
taken in standby and read normal, but for up to five minutes after each leave
(Kernel-Power 506 and 507 in the System log) they read from 2.5% fast to 15%
slow: one leave fell in the middle of a run and voided the full-policy A/B of
its first step. `frontend_pinned.ps1` holds the system and the display on
while it runs, and plugged in the machine does not standby at all. Read the
calibrations next to a section before its numbers, and the System log when
they jump.

The default is three timed iterations per file. `--quick` uses one; `--iterations N`
selects another positive count. Every iteration has a fresh Context and includes
Token/AST ownership and destruction. File reading, grammar initialization,
reference-output formatting, fingerprinting and warmup are outside the timed
region. Every timed iteration still checks success, consumption, output counts
and the root result; an error stops the run with a nonzero exit status.

Options:

- `--suite corpus` selects the 33 root-level `.lua` files in the checked-in
  official Lua 5.4.8 corpus, sorted by path.
- `--suite micro` selects five valid generated Lua inputs (`lex-scan`,
  `expr-dense`, `stat-dispatch`, `list-dense`, `numeral-dense`), syntax and
  lexical errors, and a separate peglib recovery workload.
- `--suite all` is the default. Positional `.lua` paths instead select custom
  successful inputs.
- `--capture` uses `parse_ast_capture` for the Lua lexer and parser in `lex`,
  `parse` and `full`. The separate recovery workload still uses the compatibility executor.
- `--diag-single` selects the single-expectation diagnostic policy for `lex`,
  `parse`, `full` and the two error workloads. The lexer and the complete
  compile then run through `BasicTokenizer<peg::diag_single>` and
  `compile_source<peg::diag_single>`, the same code as the default classes with
  that `Context`. It composes with `--capture`. The recovery workload keeps the
  tree executor and the full policy.
- `--full-only` (or its explicit alias `--frontend-ast-only`) emits only
  `frontend-ast` rows and suppresses the separate recovery workload.
  `--workload NAME` selects one file from `--suite corpus` or `--suite micro`.
  These options support the official Lua reference below.

Canonical `stage` names since M5.0: `lex`, `parse-ast` (formerly `parse`, pre-lexed
Tokens → AST), `frontend-ast` (formerly `full`, `compile_source`: source → AST)
and `official-full` (official `luaL_loadbuffer` source → Proto/bytecode, formerly
`full` in `yueshi_official_bench`). Future bytecode stages are named
`compile-bytecode`, `execute-bytecode` and `load-and-run` (see
`docs/BYTECODE_ISA.md` section 8). CLI compatibility flags `--full-only` and
`--stage full`/`--stage parse` remain accepted, and `frontend_paired.sh` plus
`frontend_pinned.ps1` canonicalize old stage names when comparing against older
baseline binaries. Historical tables below keep the labels they were recorded
with.
- `yueshi_official_bench` accepts the same workload, iteration and per-file
  selection for `corpus` or `micro`, but measures only official Lua's complete
  frontend. It defaults to corpus; micro requires a workload because the
  official compiler rejects `lex-scan` as explained below.

`frontend_paired.sh` runs each executable seven times in AB/BA order and takes a
median for every stage/workload. Pass a positive third argument for more rounds;
an even count gives both executables the same number of first/second positions.
`FRONTEND_BENCH_ARGS` passes the same options to both executables, and the two
sides may run different modes, for example:

```sh
FRONTEND_BENCH_ARGS="--suite corpus" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench
FRONTEND_BENCH_ARGS="--suite micro --per-file" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench <new>/yueshi_frontend_bench
FRONTEND_BENCH_ARGS_B="--capture" \
    sh test/perf/frontend_paired.sh <new>/yueshi_frontend_bench <new>/yueshi_frontend_bench
FRONTEND_BENCH_ARGS="--capture" FRONTEND_BENCH_ARGS_B="--diag-single" \
    sh test/perf/frontend_paired.sh <new>/yueshi_frontend_bench <new>/yueshi_frontend_bench
```

`FRONTEND_BENCH_ARGS_A` and `FRONTEND_BENCH_ARGS_B` append options to only one
side. The third example compares the two executors in one binary and the fourth
the two diagnostic policies.

A row has fifteen tab-separated fields: `suite`, `stage`, `workload`, `files`,
`bytes`, `iterations`, `ms`, `mib_s`, `tokens`, `nodes`, `memo`,
`semantic_digest`, `diagnostic_digest`, `mode` and `ok`. `mode` is the executor
and the diagnostic policy the row ran with, `tree` or `capture` and `diag_full`
or `diag_single`, as in `capture/diag_single`; the official reference prints
`official/lua-5.4.8`.

Current optimization keep/reject decisions use eight balanced rounds and 20 timed
iterations, with a same-executable noise control:

```sh
FRONTEND_BENCH_ARGS="--capture --full-only --suite corpus --iterations 20" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench.exe \
                                    <new>/yueshi_frontend_bench.exe 8
FRONTEND_BENCH_ARGS="--capture --full-only --suite corpus --iterations 20" \
    sh test/perf/frontend_paired.sh <new>/yueshi_frontend_bench.exe \
                                    <new>/yueshi_frontend_bench.exe 8
```

Run the five directed micro workloads with the same round/iteration counts.
`--quick` is a correctness smoke check only. Effects within the same-executable
noise range are reported as unproven. The full protocol, phase/counter targets and
correctness gates are summarized in `docs/PERFORMANCE.md` section 5.1.

For the different-output official comparison, `FRONTEND_BENCH_REFERENCE=1`
keeps the metadata and per-engine stability checks but does not compare the two
engines' fingerprints or their token-count fields. Use it with `--full-only` on
the yueshi side. Ordinarily, the script rejects missing rows, failed checks,
changed metadata, unstable counts, a semantic fingerprint that differs between
the two sides, and a diagnostic fingerprint that differs between two sides
running one diagnostic policy. When the sides run different policies the
diagnostic fingerprints are expected to differ; what must still agree is that an
error workload produced an error on both. Node/memo changes **between** versions
are reported, because reducing them can be the purpose of an optimization. Do
not run other CPU-heavy work while sampling. Numbers from different machines or
compiler options are separate baselines.

## What is measured

| stage | work included | source bytes used for throughput |
|---|---|---|
| `lex` | actual `Tokenizer`: source copy, first-line `#` handling, char PEG, actions, complete Token vector and EOS | source size |
| `parse-ast` (was `parse`) | a fresh `Context<Token>` over an already prepared Token vector, `LuaParser::parse_ast` or `parse_ast_capture`, AST destruction | source size, for comparison with lex/frontend-ast |
| `frontend-ast` (was `full`) | actual `compile_source`, including lexing, parsing, diagnostics and destruction | source size |
| `official-full` (was `full` in official bench) | fresh `lua_State` + `luaL_loadbuffer` (source → Proto/bytecode + scope/codegen) + `lua_close`, never executed | source size |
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
# Add -DiagSingle to either command to measure every stage under the single policy.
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

For an ownership breakdown, run the allocation-instrumented executable directly
with `--ownership` (the normal launcher and TSV schema are unchanged):

```powershell
build-bench/test/Release/yueshi_frontend_memory.exe `
    --stage full --suite corpus --capture --ownership
# Also use --stage lex or --stage parse.
```

The extra columns report reserved capacities for owned source, decoded text,
the Token vector, synthetic text, AST payloads, AST list buffers and arena
overhead, plus total arena node count. The full result owns its TextStore.
Standalone parse shares the prepared external TokenStream, so its source,
decoded and Token capacities are intentionally zero in this incremental-output
report. These are capacity/ownership categories, not an alternative allocation
counter: inline storage, shared-control blocks, allocator headers and other
small retained objects mean the columns must not be summed and equated with
`retained_bytes`. The existing global-new `retained_bytes` remains the total
returned-object measurement.

Memory runs validate success, consumption and expected errors without producing
S-expressions or fingerprints. That formatting is deliberately done by the
separate throughput executable, whose quick/paired runs remain the Token/AST /
diagnostic fingerprint gate. The two kinds of executable therefore measure the
same frontend operations without letting validation strings inflate the peak.
`node_count` still excludes children arrays, hash buckets, Token payloads, AST
Boxes/vectors and arena bookkeeping; final `memo_count` is not a high-water mark.

Token fingerprints cover ids, exact numeric/string payloads and byte ranges. AST
fingerprints cover the existing S-expression printer's node kinds, fields,
children and emitted source spans. The two are a workload's **semantic
fingerprint**: what every executor and diagnostic policy must produce alike. An
error workload's is its token stream, with a lexical error's sentinel in it, and
where the compile failed: the `<chunk>:<line>:` prefix and the `near '<token>'`
suffix of each error. The **diagnostic fingerprint** is the complete wording of
the errors, and `-` when there are none; the full and the single policy word an
error differently, so it is compared between two runs of one policy. Direct
pre-lexed and full ASTs must agree. A suite's two digests identify its workloads
over their per-workload digests. Changing the debug printer's or the diagnostics'
format changes these fingerprints and requires a new fingerprint baseline.

### Recognition, fold and destruction phases

`yueshi_frontend_phases` uses the real Lua grammar but times recognition, fold,
returned-value destruction and parser-state destruction separately. Recognition
with the capture executor is timed for both of its logs, each with output kept
and with storage compiled out, under the full policy and under the single one.
`lex_capture` and `parse_capture` are the linked graph the executor kept before
sparse events; `lex_events` and `parse_events` are the semantic events it
records for a rule that reaches no left recursion, which the frontend's rules
do, so those are what `LexerMode::capture` and `ParserMode::capture` run. The
event columns come after the graph's, so the first sixteen keep their meaning.
`lex_events_norecord_single` and `parse_events_norecord_single` are the events
executor's no-storage control under the single policy. An events column minus
its no-record column is what writing the events costs; a capture column minus
the events column is what the linked graph cost over them; the full column
minus the single column is what the complete expectation set costs over one
expectation. `lex_tree` and `lex_fold` share one tree parse; `ast_fold` follows
the storing graph parse under the full policy and `ast_event_fold` the storing
events parse. `lex_events_fold` is the Token fold from the events of the
storing single-policy lex, what the lexer's actions cost without the
recognition. The lexer phases apply Tokenizer's leading-`#` line handling.
Every iteration checks success, consumption, Token count and AST root kind;
the full Token/AST and diagnostic fingerprint gate remains
`yueshi_frontend_bench`.

The deterministic plans change what the counters see (`docs/DESIGN.md` 4.3.3).
A rule matched over the trie of its literals (`ops`, `linebreak`) makes no
choice to count, so its `choice_*` columns stay at zero while its evaluations
are counted. The levels of an operator chain that the entry rule's body runs
are not rule evaluations any more: from `or_exp` down, only `or_exp` is
evaluated as a rule, and the rule events, the repetition events and the
failures of the levels in between are gone with their frames.

`yueshi_frontend_stats --stats-only` is a separate `PEGLIB_CAPTURE_STATS` build.
It reports one fresh lex and parser run per file, including rule evaluations,
active-chain visits/depth, simple and generic rule frames, failed alternatives
and repetitions, rewind operations, final/reachable/rewound records and capture
storage. The reachable records are also counted by what they stand for: a rule
with a value, a value leaf, an alternation with its winner, a repetition or
sequence, and a boundary kept for diagnostics alone (a void rule). Statistics
builds mark a value leaf's record, which otherwise has no tag and no winner to
tell it from an empty repetition; the timing builds never do. The same row also
runs the sparse executor, whose columns come after the graph's: `events_written`
counts every event, backtracked ones included, `events_rewound` those backtracking
removed, and `events` those left, by kind (`events_rule`, `events_leaf`,
`events_choice`, `events_repetition`), with their storage. `tokens` and
`ast_nodes` are the outputs both stand for, so records and events over `tokens`
are the two logs' events-per-Token. Counts are summed over files; max depth and
storage live peak are maxima. The lexer statistics retain captures, matching
`LexerMode::capture`. Neither instrumented executable is used for ordinary
throughput numbers.

## Official Lua target baseline on 2026-12-14

`yueshi_official_bench` measures the unmodified Lua 5.4.8 core as an end-to-end
frontend reference. The source is vendored under `third_party/lua-5.4.8`; it
came from <https://www.lua.org/ftp/lua-5.4.8.tar.gz>, SHA-256
`4f18ddae154e793e46eeab727c59ef1c0c0c2b744e7b94219710d76f530629ae`.
Only the core and `lauxlib.c` enter the benchmark library. The host's Lua 5.5
executable is not involved.

The measured operation creates a fresh Lua state, calls `luaL_loadbuffer`,
checks for a function or the intended syntax error, and closes the state. It
never executes the chunk. State construction and destruction are inside the
timed region, as are the AST's ownership and destruction in the existing
`compile_source` measurement. A leading `#` line retains one newline, matching
the official `luaL_loadfile` and yueshi tokenizer behavior. Binary chunks and
syntax-error fingerprints are produced by a separate reference call, outside
the timed region. Every timed iteration still checks status and result type.

This is a **source-to-Proto/bytecode** reference; yueshi produces a source-to-
AST result. Official Lua also performs scope analysis and code generation.
The ratio is therefore an engineering target for the complete frontend, not a
strict same-output bound or a timing correctness test. Each engine's output
fingerprint must remain stable, but AST and bytecode fingerprints are not
compared with each other. The existing Token/AST/diagnostic comparisons between
tree and capture remain unchanged.

`--full-only` limits `yueshi_frontend_bench` to the comparable `full` rows.
`--workload NAME` selects one file from a named suite in either executable.
`FRONTEND_BENCH_REFERENCE=1` makes `frontend_paired.sh` require identical input
metadata and stable per-engine digests while allowing different output kinds:

```sh
FRONTEND_BENCH_REFERENCE=1 \
FRONTEND_BENCH_ARGS="--suite corpus" \
FRONTEND_BENCH_ARGS_A="--full-only --capture" \
sh test/perf/frontend_paired.sh \
    build-perf-msvc/test/Release/yueshi_frontend_bench.exe \
    build-perf-msvc/test/Release/yueshi_official_bench.exe 7

# Use --suite micro --workload expr-dense (or stat-dispatch, list-dense,
# numeral-dense, error-syntax, error-lex) for a directed comparison.
```

Seven alternating runs used the same MSVC Release toolchain, logical processor
0 and high priority as the other current measurements. Times are median
milliseconds. The official column is from the capture/official alternation;
the tree/official run had its own independent official samples.

| workload | yueshi tree | yueshi capture | official Lua | capture / official |
|---|---:|---:|---:|---:|
| corpus, 33 files | 932.506 | 832.374 | 8.525 | 97.6x |
| expr-dense | 53.352 | 38.480 | 0.619 | 62.2x |
| stat-dispatch | 118.379 | 100.660 | 0.755 | 133.3x |
| error-syntax | 3.733 | 2.514 | 0.057 | 44.1x |
| error-lex | 0.184 | 0.192 | 0.006 | about 32x |

The corpus ratio is approximately two orders of magnitude even though the
official implementation also emits bytecode. It establishes substantial
execution-model overhead; it does not assign that overhead to parsing alone
within the `full` stage. The very short error-lex row is sensitive to timer and
process noise and is not a target by itself.

Official Lua rejects `lex-scan` at line 333: its 384 local variables exceed the
official limit of 200. That workload remains in the yueshi regression suite,
but there is no official timing for it and no official whole-micro aggregate.
The other three valid/error workloads listed above are measured individually.
No failing input is silently dropped from an official comparison.

The official corpus bytecode digest is `0x935dffdbd1e79992`; expr-dense,
stat-dispatch, error-syntax and error-lex respectively produced
`0x2f3e79bde8ae4e3e`, `0x02bb7c8ce67793e8`, `0x3ac4b9fd7d4f3782` and
`0xe068259e1d7280bf`. Binary-chunk digests are specific to this build and
architecture, unlike the cross-compiler AST fingerprints.

### Official reference memory

`yueshi_official_memory` uses a custom `lua_Alloc` to count requested bytes and
live allocations, including state construction, compilation and `lua_close`.
`yueshi_official_rss` has no allocation instrumentation and queries the same
Windows process-lifetime peaks as the frontend probe. The existing launcher
can join them:

```powershell
powershell -ExecutionPolicy Bypass -File test/perf/frontend_memory.ps1 `
    -AllocationBench build-perf-msvc/test/Release/yueshi_official_memory.exe `
    -RssBench build-perf-msvc/test/Release/yueshi_official_rss.exe `
    -Suite corpus -Workload corpus
```

The following corpus `full` rows use one fresh process per engine and the same
per-file memory protocol. Official allocation counters cover the Lua allocator,
not C++ harness allocations; yueshi counters cover global C++ `new`. Official
live peak is the maximum per-file Lua-state allocation, and retained is the sum
of per-file live state plus Proto allocations immediately before `lua_close`.
It is not an AST-retained equivalent. Process peaks include the respective
harnesses and are the more direct whole-program memory comparison.

| measurement | yueshi tree | yueshi capture | official Lua |
|---|---:|---:|---:|
| allocated bytes | 1,197,767,317 | 934,918,781 | 3,396,494 |
| allocation calls | 8,762,358 | 3,804,078 | 22,949 |
| live peak bytes | 20,881,734 | 8,505,625 | 149,296 |
| retained bytes, different output/state kinds | 12,209,578 | 12,209,578 | 1,380,437 |
| peak working set bytes | 30,453,760 | 15,917,056 | 5,656,576 |
| peak private bytes | 26,718,208 | 12,234,752 | 1,966,080 |

The official `realloc` counter adds each requested new size and adjusts live
bytes by Lua's supplied old size; allocator bookkeeping and temporary old/new
buffer overlap are observed only by the separate process measurement. These
numbers establish a memory target as well as a timing target, without claiming
that the different retained outputs can be substituted for one another.

## Left-edge plans, zero-copy input and capture lexing on 2026-12-15

This is a combined comparison of three changes against an independently built
`c5a15a4`: contiguous/paged input elements are read by const reference; rules
whose left-edge graph cannot return to themselves skip the active capture chain
and seed/grow protocol; and `--capture` also runs the real Lua lexer through
capture. The static proof conservatively treats rule references as nullable and
unknown custom leaves as requiring the general path. Simple rules retain their
Context diagnostic frame, quiet/cut behavior and capture wrapping.

Seven alternating runs of the same workloads used the standard paired harness.
All Token/AST/diagnostic fingerprints and metadata agreed. The lexer and parser
both report zero TreeNodes and memo entries in the new capture mode; recovery
stays on the compatibility executor.

| suite | stage | c5a15a4 ms | new ms | change |
|---|---|---:|---:|---:|
| corpus | lex | 451.231 | 179.752 | -60.2% |
| corpus | parse | 358.270 | 256.554 | -28.4% |
| corpus | full | 815.947 | 435.809 | -46.6% |
| micro | lex | 92.068 | 33.813 | -63.3% |
| micro | parse | 54.727 | 43.986 | -19.6% |
| micro, including errors | full | 149.327 | 79.911 | -46.5% |
| recovery | recover | 0.262 | 0.262 | +0.0% |

Before the left-edge plan, one fresh corpus parser pass had 2,394,933 rule
evaluations and 63,574,597 active-chain visits, with maximum depth 169 and no
actual LR seed hit or growth. Afterwards every one of those rule evaluations
uses the simple plan and active visits are zero. Final and rewound capture
counts remain exactly 1,476,431 and 3,265,433. Rewind operations drop from
6,954,617 to 5,814,235 because failed simple rules do not repeat the generic
attempt/final rewind pair. These counters establish removed work; the timing
table above establishes the observed end-to-end effect.

Fresh-process allocation and Windows memory measurements now cover capture in
both lexer and parser. Corpus totals are:

| measurement | c5a15a4 capture | new capture | change |
|---|---:|---:|---:|
| lex allocated bytes | 836,890,000 (documented decimal-MB baseline) | 57,000,976 | about -93.2% |
| full allocated bytes | 934,918,781 | 153,729,701 | -83.6% |
| full allocation calls | 3,804,078 | 232,902 | -93.9% |
| full live peak bytes | 8,505,625 | 8,505,625 | 0.0% |
| full retained AST bytes | 12,209,578 | 12,209,578 | 0.0% |
| full peak working set | 15,917,056 | 15,433,728 | -3.0% |
| full peak private commit | 12,234,752 | 11,190,272 | -8.5% |

Standalone corpus parse allocated 96,283,921 bytes in 187,366 calls, versus
97,583,617 bytes in 213,806 calls before the combined change; its live peak and
retained AST remain 7,557,547 and 12,209,578 bytes. Micro memory also passed all
three valid inputs, both error paths and recovery. Its full total was 29,887,641
allocated bytes in 39,755 calls, with an 11,424,959-byte live peak and 2,931,581
retained bytes. The small process-peak change relative to the large cumulative-
allocation reduction makes the retained AST, prepared Tokens and live output
layout the next memory target.

A separate seven-round comparison against official Lua, with each engine's
absolute times sampled in that run, gives:

| workload | new capture full ms | official ms | ratio |
|---|---:|---:|---:|
| corpus | 546.180 | 10.579 | 51.6x |
| expr-dense | 21.755 | 0.661 | 32.9x |
| stat-dispatch | 65.357 | 1.152 | 56.7x |

The absolute corpus full time differs from the old/new run because these are
independent samples under different machine conditions; ratios are calculated
only within each alternating run. The official target still emits Proto /
bytecode while yueshi emits its AST. The remaining gap is substantial, and the
next candidates are deterministic dispatch, sparse semantic capture and the
Token/AST layout rather than a claim that the target has been reached.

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
reference has been measured yet, so these tables do not claim a strict
same-output handwritten ratio. The official Lua target above is an end-to-end
frontend reference with a different output; a same-AST reference remains a
separate step if a strict ratio is needed.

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

## FIRST/shared-prefix plans and compact AST on 2026-12-15

This iteration adds conservative FIRST dispatch, shared rule-prefix suffix plans,
transparent-rule forwarding and a 40-byte capture record. The Lua AST stores
alternatives larger than 72 bytes through `Boxed<T>`; logical alternative indices
and `holds/get/visit_ast` types are unchanged. `yueshi_frontend_phases --sizes`
reports the MSVC x64 layout, and `--rule-stats` provides per-rule counters.

| object | previous bytes | current bytes | change |
|---|---:|---:|---:|
| `CaptureRecord` | 48 | 40 | -16.7% |
| `AstNode` | 152 | 80 | -47.4% |
| `Token` | 64 | 64 | 0% |

Seven alternating full-only runs against an independent `b0d0171` build gave
corpus full 493.026 -> 301.593 ms (**-38.8%**). These absolute times belong to
that paired run and are not combined with the phase sample below. Directed
20-iteration, seven-round pre-AST/current comparisons gave stat-dispatch
39.274 -> 39.222 ms (-0.1%) and expr-dense 17.028 -> 17.355 ms (+1.9%).
Pre-AST corpus-full runs were too variable to attribute a reliable small AST
time effect; the layout is retained for the measured retained/process-memory
benefit and neutral directed stat result, with the expr cost recorded.

Seven-run same-pair official Lua comparisons gave corpus 297.899 / 8.931 ms
(**33.4x**), expr-dense 15.072 / 0.633 ms (**23.8x**) and stat-dispatch
35.519 / 0.811 ms (**43.8x**). The preceding recorded ratios were 51.6x, 32.9x
and 56.7x respectively. Official Lua emits Proto/bytecode and performs scope
analysis, so these remain complete-frontend engineering ratios, not same-AST
bounds.

One quick phase sample reported no-record lex recognition 132.749 ms, parser
capture recognition 84.697 ms, AST fold 44.949 ms, AST destruction 2.458 ms and
capture-state destruction 4.500 ms. The previous 220.303 ms recognition sample
is a separate quick run, but the new phase decomposition shows that output fold
is now a substantial fraction of parser time. The 100 ms full milestone has not
been reached.

Algorithm counters from one instrumented corpus pass are:

| counter | `b0d0171` | current | change |
|---|---:|---:|---:|
| lexer rule evaluations | 1,021,117 | 657,570 | -35.6% |
| parser rule evaluations | 2,394,933 | 593,338 | -75.2% |
| lexer rewind operations | 5,690,967 | 1,464,706 | -74.3% |
| parser rewind operations | 5,814,235 | 789,645 | -86.4% |
| lexer final records | 514,586 | 341,221 | -33.7% |
| parser final records | 1,476,431 | 1,376,108 | -6.8% |
| lexer rewound records | 163,909 | 931 | -99.4% |
| parser rewound records | 3,265,433 | 370,743 | -88.6% |
| parser reserved capture bytes | 71,049,216 | 55,183,360 | -22.3% |

The common-prefix plan also removes nested work that used to be repeated inside
a shared prefix; this is why expression/block rule counts fall along with
`prefixexp`. Final Token/AST/diagnostic fingerprints remain
`0x7ad0c3252e7f549c`, `0xfc90a4035ab98d92` and `0x2bc55d40a20f6b14`.
The 253 core doctests passed with 38,832 assertions, including full/single
ordered-suffix fallback and matcher-side-effect fallback. Final `ALL_BUILD`
succeeded and all 32 CTest tests passed. The tree, capture and capture+
diag-single quick frontend modes accepted every corpus/micro/error/recovery
fingerprint.

Independent-process corpus full memory measurements are:

| measurement | `b0d0171` | current | change |
|---|---:|---:|---:|
| allocated bytes | 153,729,701 | 119,113,333 | -22.5% |
| allocation calls | 232,902 | 232,416 | -0.2% |
| live peak bytes | 8,505,625 | 6,606,395 | -22.3% |
| AST retained bytes | 12,209,578 | 7,011,218 | -42.6% |
| peak working set bytes | 15,433,728 | 13,615,104 | -11.8% |
| peak private bytes | 11,190,272 | 9,080,832 | -18.8% |

Micro full, including both error inputs, allocated 22,108,282 bytes in 40,322
calls; live peak was 8,830,305 bytes and retained 1,704,429 bytes. Its process
peaks were 15,470,592 working-set and 11,333,632 private bytes. Allocation and
RSS executables both accepted the expected success/error behavior.

The Windows configuration does not link the POSIX yueshi evaluator. Its modified
`evaluator.cpp`, `free_vars.cpp` and `goto_check.cpp` were additionally compiled
as MSVC object files with `/W4 /WX`; the temporary object-only target suppressed
only the pre-existing C4100 unreferenced-parameter warnings at evaluator.cpp:1859
and free_vars.cpp:96. No evaluator runtime result is claimed from that check.


## Repetition-suffix FIRST and bounded cut-scope elision on 2026-12-15

This iteration adds a FIRST preflight for two-element `ops >> operand`
repetition suffixes. A failed preflight records the same expectations without
opening and rewinding that iteration's sequence/choice records. Successful
iterations and final captures keep their existing shape. Alternations and
predicates omit their Context cut scopes only when their subtree contains
neither cut nor unbounded repetition. Rule analysis expands one level; nested
or recursive rule references, matchers and unknown leaves conservatively keep
the scope. Unbounded repetitions can advance the backtrack floor, so an outer
choice/predicate scope remains necessary when it must rewind across one.

One instrumented corpus pass gives:

| parser counter | previous | current | change |
|---|---:|---:|---:|
| rule evaluations | 593,338 | 593,338 | 0% |
| alternative failures | 989,406 | 604,250 | -38.9% |
| repetition failures | 391,663 | 391,663 | 0% |
| rewind operations | 789,645 | 135,589 | -82.8% |
| final records | 1,376,108 | 1,376,108 | 0% |
| rewound records | 370,743 | 43,715 | -88.2% |
| reserved capture bytes | 55,183,360 | 55,183,360 | 0% |

The unchanged final record count is intentional: this plan removes abandoned
work, not semantic output. Lexer final/rewound records remain 341,221/931;
lexer rewind operations change only from 1,464,706 to 1,447,890 (-1.1%).

The first seven alternating full-only corpus runs gave 1020.274 -> 960.785 ms
(**-5.8%**). Absolute times in that environment were about three times slower
than earlier runs; the cause was not isolated. A later quick rerun after the
machine state recovered reported corpus lex 139.251 ms, parse 97.056 ms and
full 240.344 ms. Seven fresh alternating full-only corpus runs then gave
272.779 -> 255.278 ms (**-6.4%**). This normal-state paired result supersedes
the initial -5.8% as the primary corpus comparison. Directed 20-
iteration, seven-round comparisons gave expr-dense 51.457 -> 46.166 ms
(**-10.3%**) and stat-dispatch 122.068 -> 120.767 ms (**-1.1%**). Single-
iteration directed runs were too variable to use for the keep decision.

Independent-process corpus full memory measurements are:

| measurement | previous | current | change |
|---|---:|---:|---:|
| allocated bytes | 119,113,333 | 119,113,333 | 0% |
| allocation calls | 232,416 | 232,416 | 0% |
| live peak bytes | 6,606,395 | 6,606,395 | 0% |
| AST retained bytes | 7,011,218 | 7,011,218 | 0% |
| peak working set bytes | 13,520,896 | 13,479,936 | -0.3% |
| peak private bytes | 9,216,000 | 9,023,488 | -2.1% |

Allocation and retained-memory neutrality agrees with the unchanged capture
reservation. The small process-peak differences are not claimed as an
allocation optimization.

Final MSVC `ALL_BUILD` succeeded and all 32 CTest tests passed. The 254 core
doctests passed 38,896 assertions. Tree, capture and capture+diag-single quick
modes accepted all corpus/micro/error/recovery fingerprints, which remain
`0x7ad0c3252e7f549c`, `0xfc90a4035ab98d92` and `0x2bc55d40a20f6b14`.

## Consuming Token fold, compact Tokens and scalar lexer loops on 2026-12-15

The explicit `parse_ast_consuming` / `parse_ast_capture_consuming` entries move
fold values from mutable contiguous input after successful recognition. Plain
`parse_ast` / `parse_ast_capture` retain their input. `fold_value_at` passes an
action either a const reference or a consuming rvalue reference, avoiding an
intermediate Token copy; the Lua capture frontend uses it for names and strings.
Const or paged input rejects the consuming entry, and failed recognition moves
nothing.

Lua Token replaces its wide string variant with a 16-byte numeric/text payload.
Text up to 15 bytes is inline and longer text owns a string; source spans remain
`size_t`. The MSVC x64 Token size falls from 64 to 40 bytes. `integer()`,
`floating()`, `text()` and `take_text()` replace `std::get` access. Name scanning
fills the representation directly from the source view, while decoded and long
strings transfer an existing string. Capture also compiles `*` / `+` over a void
single-element character/range/set/predicate/token-id/any leaf into one scalar
loop. Terminating diagnostics and the repetition backtrack floor are preserved;
value captures, literals, composite expressions and multi-element `eol` keep the
generic path.

Early ABAB... comparisons ranged from a 10.2% speedup to a 6.9% slowdown for
the same configuration. Reversing the executable order also reversed the sign,
exposing a second-position bias. `frontend_paired.sh` now alternates AB/BA; an
even round count balances first and second positions. An eight-round, 20-
iteration same-executable control still measured -1.5%, which is the residual
noise scale for these small effects.

The final eight-round, 20-iteration corpus comparison against the independent
`b0c2d91` executable was 293.337 -> 301.471 ms (**+2.8%**). This is a small
end-to-end time cost, alongside the memory benefits below, not a full-compile
speedup. Balanced directed full comparisons were lex-scan 5.135 -> 5.193 ms
(+1.1%), expr-dense 12.723 -> 12.925 ms (+1.6%) and stat-dispatch
30.602 -> 30.530 ms (-0.2%). They are near the control's noise scale.

A separate eight-round, 20-iteration comparison disabled only the scalar scan
loop while holding compact Tokens and non-consuming fold constant. Lex changed
145.038 -> 144.300 ms (-0.5%), parse 104.546 -> 105.733 ms (+1.1%, although the
parser plan was untouched), and full 253.130 -> 253.139 ms (0.0%). The scanner's
large rewind-count reduction therefore has no demonstrated end-to-end time
benefit yet. It remains a verified execution-plan building block, not a claimed
handwritten-scanner equivalence result.

The instrumented corpus confirms the scanner's narrower algorithmic effect:

| lexer counter | previous | current | change |
|---|---:|---:|---:|
| rule evaluations | 657,570 | 657,570 | 0% |
| rewind operations | 1,447,890 | 1,217,283 | -15.9% |
| final records | 341,221 | 341,221 | 0% |
| rewound records | 931 | 931 | 0% |
| reserved capture bytes | 13,803,520 | 13,803,520 | 0% |

Parser counters remain at 593,338 rule evaluations, 135,589 rewinds, 1,376,108
final records and 43,715 rewound records. The scalar loop removes per-character
repetition protocol; it does not reduce rule dispatch or diagnostic expectations.

Independent-process allocation measurements show where the representation pays:

| measurement | previous | current | change |
|---|---:|---:|---:|
| lex allocated bytes | 47,420,614 | 43,474,430 | -8.3% |
| lex allocation calls | 47,487 | 48,452 | +2.0% |
| lex live peak bytes | 2,574,732 | 2,246,212 | -12.8% |
| lex retained Token bytes | 10,663,863 | 6,716,031 | -37.0% |
| full allocated bytes | 119,113,333 | 114,912,221 | -3.5% |
| full allocation calls | 232,416 | 232,416 | 0% |
| full live peak bytes | 6,606,395 | 6,265,811 | -5.2% |
| full AST retained bytes | 7,011,218 | 7,011,586 | +368 bytes |

The additional 965 lex allocations are string objects for long text; consuming
fold removes 965 AST text copies, leaving full's call count unchanged. Standalone
parse allocated 71,247,915 -> 71,048,043 bytes (-0.3%), with allocation calls,
live peak and AST retained unchanged. Separate uninstrumented processes measured
lex working-set/private peaks 8,691,712/5,222,400 -> 7,856,128/5,148,672 bytes
(-9.6%/-1.4%), and full peaks 13,524,992/9,101,312 -> 13,160,448/8,818,688 bytes
(-2.7%/-3.1%). Thus the retained-Token improvement is substantial, while the
whole-process improvement is smaller.

Final MSVC `ALL_BUILD` succeeded and all 32 CTest tests passed. The 257 core
doctests passed 39,006 assertions. Tree, capture and capture+diag-single quick
modes accepted every corpus/micro/error/recovery input with unchanged fingerprints
`0x7ad0c3252e7f549c`, `0xfc90a4035ab98d92` and `0x2bc55d40a20f6b14`.
The 100 ms full milestone has not been reached.

## Owning TokenStream and single-materialization AST on 2026-12-15

`Tokenizer::tokenize_stream()` now returns an owning `TokenStream` (source
string, decoded-text arena and `vector<StreamToken>`). `StreamToken` is a
24-byte trivially copyable value: names and unescaped strings are `TextRef`
source slices, escaped strings append only decoded bytes to the arena, and
long-bracket bodies remain source slices. No hot-path token allocates or owns a
`std::string`. The legacy `tokenize()` vector and `Parser(vector<Token>)` keep
working as compatibility adapters that materialize owned strings.

The parser grammar consumes `StreamToken` through
`Context<StreamToken, TokenText>`; `fold_text` resolves one AST string per name
or literal from the source/arena. Transient `Name` payloads are moved into
their consumer nodes (fields, methods, params, loop variables, locals, goto and
label names, funcname components), eliminating the second copy. AST nodes still
own their final strings, so `AstNode` lifetime and the evaluator are unchanged;
a full `AstDocument`/`TextRef` AST remains the next stage.

An eight-round AB/BA-balanced, 20-iteration corpus full-only comparison against
the independent `7b1cefb` executable gave:

| stage/workload | old ms | new ms | change |
|---|---:|---:|---:|
| corpus full | 242.031 | 236.507 | -2.3% |
| micro full `lex-scan` | 5.552 | 5.281 | -4.9% |
| micro full `expr-dense` | 12.330 | 11.944 | -3.1% |
| micro full `stat-dispatch` | 30.484 | 29.096 | -4.6% |

The same-executable eight-round control measured -0.8%, so the corpus and
directed changes are above the residual noise scale. Rule-evaluation,
alternative-failure, rewind, final-record and reserved-capture counters are
unchanged from the previous baseline, and tree/capture/AST/diagnostic
fingerprints remain identical (`0x7ad0c3252e7f549c`, `0xfc90a4035ab98d92`,
`0x2bc55d40a20f6b14`).

Independent-process allocation measurements with `--capture` on corpus:

| measurement | previous | current | change |
|---|---:|---:|---:|
| lex allocated bytes | 43,474,430 | 40,760,723 | -6.2% |
| lex allocation calls | 48,452 | 46,770 | -3.5% |
| lex live peak bytes | 2,246,212 | 2,005,242 | -10.7% |
| lex retained bytes | 6,716,031 | 4,434,744 | -34.0% |
| parse allocated bytes | 71,048,043 | 70,914,251 | -0.2% |
| full allocated bytes | 114,912,221 | 111,672,302 | -2.8% |
| full allocation calls | 232,416 | 231,657 | -0.3% |
| full live peak bytes | 6,265,811 | 6,036,496 | -3.7% |
| full AST retained bytes | 7,011,586 | 7,011,218 | -0.0004% |
| full peak working set bytes | 15,745,024 | 15,368,192 | -2.4% |
| full peak private bytes | 10,555,392 | 10,047,488 | -4.8% |

`yueshi_frontend_phases --sizes` reports `StreamToken` 24 bytes, legacy `Token`
40 bytes, `AstNode` 80 bytes, `Box` 8 bytes and `CaptureRecord` 40 bytes. The
modest parse-byte change is expected: token-string ownership was removed from
the lex/Token stage, while parse allocations are dominated by AST nodes,
boxes, vectors and capture storage; the `Name` move removes the secondary
string copy but AST strings are still materialized once.

MSVC `ALL_BUILD` targets, all 34 CTest tests (including the new cross-platform
`peglib_yueshi_frontend_test` and `peglib_yueshi_compat_test` with the official
Lua corpus), and quick tree/capture/capture+diag-single frontend modes passed.
The 100 ms full milestone has not been reached.

## Initial arena AstDocument / TextRef AST on 2026-12-16

The parser now returns an owning `AstDocument` rather than a materialized
`AstNode` tree. The document shares the `TokenStream`'s `TextStore` (source +
decoded arena) and owns the AST nodes in per-type stable-address slab stores.
`AstNode`/`Box` are 16-byte `(arena*, uint32 id)` handles; each arena slot is a
16-byte `variant<T*>` tag + pointer, and payload structs live once in their
slab with exact size (no max-alternative padding, no per-node heap allocation).
Every AST string field is `AstText` (16 bytes: `TextStore*` + `TextRef`), so
names, unescaped strings and long-bracket bodies are source slices, escaped
strings reference the decoded arena, and no AST node owns a `std::string`.
Synthetic `self` is materialized in a document-owned auxiliary store, avoiding
mutation of the shared TokenStream store during parsing.

`Context<StreamToken, ParserUser>` passes both the TextStore and AstDocument to
grammar actions; actions allocate nodes directly into the arena. A node handle
is valid while its `AstDocument` lives; both `AstDocument` and `AstText` remain
valid across document moves because the arena and TextStore are heap-owned.
`Evaluator::run`, `retain_chunk_ast`, `analyze_free_vars` and
`check_goto_scopes` take/use the owning document so parsed chunks and closure
bodies stay alive. `yueshi_frontend_phases --sizes` now reports:

| value | bytes |
|---|---:|
| `Token` | 40 |
| `StreamToken` | 24 |
| `AstNode` / `Box` handle | 16 |
| `AstText` | 16 |
| `AstSlot` (arena index) | 16 |
| `CaptureRecord` | 40 |

Eight-round AB/BA-balanced, 20-iteration corpus full-only comparisons (run
under concurrent machine load, so use within-run ratios; absolute values are
inflated relative to the earlier quiet-machine runs):

| comparison | reference ms | arena ms | change |
|---|---:|---:|---:|
| corpus full vs `7b1cefb` | 963.717 | 895.302 | -7.1% |
| corpus full vs previous TokenStream phase | 946.192 | 874.490 | -7.6% |

Directed micro full-only, same balanced protocol:

| workload | vs `7b1cefb` | vs previous phase |
|---|---:|---:|
| `lex-scan` | +0.7% | +1.3% |
| `expr-dense` | -11.1% | -6.3% |
| `stat-dispatch` | -1.4% | -7.9% |

`lex-scan` is within noise; the arena changes expression/statement-heavy
parsing most. Independent-process allocation measurements on corpus:

| measurement | previous phase | arena | change |
|---|---:|---:|---:|
| parse allocated bytes | 70,914,251 | 69,644,282 | -1.8% |
| parse allocation calls | 184,953 | 117,332 | -36.6% |
| parse live peak bytes | 5,658,317 | 5,701,114 | +0.8% |
| parse AST retained bytes | 7,011,218 | 8,028,742 | +14.5% |
| full allocated bytes | 111,672,302 | 110,443,517 | -1.1% |
| full allocation calls | 231,657 | 164,069 | -29.2% |
| full live peak bytes | 6,036,496 | 6,079,293 | +0.7% |
| full AST retained bytes | 7,011,218 | 8,485,135 | +21.0% |
| full peak working set bytes | 15,495,168 | 14,897,152 | -3.8% |
| full peak private bytes | 10,133,504 | 9,629,696 | -5.0% |

The allocation-call reduction comes from eliminating per-child `Box`
allocations and all AST-owned string allocations. Parse retained bytes rise
because the arena keeps transient parser carrier nodes (list Blocks, moved-out
FuncBody/FuncName/LocalDecl carriers) and copied `TableCtor::FieldEntry`
payloads that the old move-only tree freed immediately. Full retained also
includes the newly owned source and decoded TextStore; its pre-lexed parse row
shares the external TokenStream instead, so the two retained scopes are not
interchangeable. The final revision below removes those transient carriers and
adds an explicit ownership breakdown. Micro `lex-scan` parse calls fell
4,830 → 2,905 and small AST retained rose 239,583 → 257,630 (+7.5%) for the
same carrier reason.

MSVC `ALL_BUILD` and all 34 CTest tests passed, including the expanded
`peglib_yueshi_frontend_test` (arena ownership, TextRef source/decoded checks,
document move) and `peglib_yueshi_compat_test`. The POSIX evaluator could not
be linked in this Windows environment; evaluator/free_vars/goto_check/state/
packagelib were MSVC syntax-checked and a Windows-linked smoke executable
(stubbing only stdlib installers) validated closures, method `self`, escaped
strings, goto/loops and `load()` chunk retention. Fingerprints for tree/capture/
full remain identical.


## Shared chunk ownership and slot-free arena on 2026-12-16

The final D3 revision removes the intermediate arena's slot array and transient
structural carriers. `AstNode`/`Box` are still 16 bytes and remain trivially
copyable, but now directly contain `variant<T*>` pointing to a stable payload.
`AstNode::index()` again reports the logical alternative index. Payloads live in
per-type slabs; there is no per-node `AstSlot`, arena-index lookup or child Box
allocation. `AstText` remains a 16-byte `(TextStore*, TextRef)` view.

`explist`, `namelist`, parameter lists and field lists return ordinary vectors;
`FuncBody`, `FuncName`, the `LocalDecl` parser carrier and `FieldEntry` remain
fold values until their final consumer moves them. FieldEntry nodes and their
copies into `TableCtor` are gone. The fold protocol moves these values through
rule boundaries. `Parser` creates one local AstDocument per parse rather than
allocating one in its constructor and replacing it in `parse()`.

Every Lua closure now shares a `ChunkOwner`, which owns the AstDocument, its
free-variable analysis, label caches and chunk name. Active `FrameInfo`s share
the same owner, and nested functions inherit it from the executing frame.
`load`, `dofile` and package chunks use the same owner; the old evaluator-lifetime
`m_loaded_chunks`, raw-pointer upvalue map, chunk-source map and global label
cache are removed. Source text is read from the owned TextStore. This covers
main-chunk closures stored in `_G`, closures escaping as `run()` return values,
nested loaded closures and GC release. The evaluator regression tests include
these cases and a weak-owner check after collection.

### Final timing against the independent `7b1cefb` source

Eight AB/BA-balanced rounds and 20 timed iterations per file/run, without
concurrent builds:

| workload/comparison | old ms | final ms | change | final same-executable control |
|---|---:|---:|---:|---:|
| corpus full | 242.728 | 219.506 | -9.6% | +0.8% |
| lex-scan full | 5.094 | 4.467 | -12.3% | +0.8% |
| expr-dense full | 12.366 | 10.933 | -11.6% | -0.4% |
| stat-dispatch full | 29.736 | 26.965 | -9.3% | -3.3% |

A separate comparison between the saved pre-carrier D3 executable and the final
revision gave corpus full 220.375 -> 214.564 ms (-2.6%). The corpus control
above estimates that run's residual noise; it is not an intermediate-build
control. All old/new Token/AST/diagnostic fingerprints and input metadata agreed.

An independent same-round official Lua comparison measured final capture full
212.333 ms and official `luaL_loadbuffer` 8.085 ms (26.3x). Official Lua emits
Proto/bytecode and performs scope analysis; yueshi emits the AST, so this is the
existing complete-frontend engineering ratio. The 100 ms milestone is not met.

### Final allocation and process memory

Fresh-process corpus measurements against independently built `7b1cefb`
executables:

| measurement | `7b1cefb` | final | change |
|---|---:|---:|---:|
| lex allocated bytes | 43,474,430 | 40,760,723 | -6.2% |
| lex retained bytes | 6,716,031 | 4,434,744 | -34.0% |
| parse allocated bytes | 71,048,043 | 65,677,299 | -7.6% |
| parse allocation calls | 184,962 | 84,472 | -54.3% |
| parse live peak bytes | 5,658,317 | 5,420,339 | -4.2% |
| parse retained bytes | 7,011,218 | 4,789,640 | -31.7% |
| full allocated bytes | 114,912,221 | 106,435,350 | -7.4% |
| full allocation calls | 232,416 | 131,176 | -43.6% |
| full live peak bytes | 6,265,811 | 5,798,518 | -7.5% |
| full retained bytes | 7,011,586 | 5,246,033 | -25.2% |
| full peak working set bytes | 12,881,920 | 12,206,080 | -5.2% |
| full peak private bytes | 8,749,056 | 8,126,464 | -7.1% |

The initial arena revision's retained regression is therefore resolved: its
8,028,742-byte parse and 8,485,135-byte full retained values fell to the final
4,789,640 and 5,246,033 bytes after carrier removal and slot elimination.

### Retained ownership breakdown

`yueshi_frontend_memory --ownership` produced these reserved-capacity totals for
the corpus. Source/decoded/Token are zero for parse because its prepared
TokenStream is external to the measured output. Full includes its shared source
and decoded arena after the internal TokenStream is destroyed.

| stage | source | decoded | Tokens | AST payload | AST lists | arena overhead | nodes |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| lex | 446,351 | 6,541 | 3,977,064 | 0 | 0 | 0 | 0 |
| parse | 0 | 0 | 0 | 3,749,240 | 786,724 | 252,984 | 85,753 |
| full | 446,351 | 6,541 | 0 | 3,749,240 | 786,724 | 252,984 | 85,753 |

Synthetic text accounts for another 323 bytes in parse/full. Arena overhead
includes the AstArena allocation and outer slab-vector storage; payload includes
reserved per-type element slabs, and lists include the buffers owned by their
`std::vector` members. These columns are for ownership attribution and are not
summed to replace the global-new retained total: control blocks, inline storage,
allocator details and other small retained objects remain outside some columns.
The full retained total is 5,246,033 bytes and the parse incremental-output total
is 4,789,640 bytes, measured by the existing live-allocation sampler.

A separate three-iteration phase snapshot reported no-record lexer recognition
121.231 ms, parser capture recognition 70.085 ms, AST fold 20.645 ms, AST
destruction 0.676 ms and capture-state destruction 3.248 ms. These are current
phase observations, not paired before/after phase percentages. Capture counters
remain at 657,570 lexer and 593,338 parser rule evaluations, with 341,221 lexer
and 1,376,108 parser final records; this revision changes representation and
ownership rather than PEG recognition work.

### Verification

Final MSVC `ALL_BUILD` succeeded and all 34 CTest tests passed. Tree, capture and
capture+diag-single accepted all corpus, directed, error and recovery inputs;
fingerprints remain `0x7ad0c3252e7f549c`, `0xfc90a4035ab98d92` and
`0x2bc55d40a20f6b14`. The new frontend ownership tests cover capacity accounting
and synthetic text as well as moves, escapes, embedded NUL and compatibility.

The full POSIX evaluator suite was not linked on Windows. A separate MSVC-linked
smoke used the real evaluator, heap, analyses and frontend, and compiled the
debug-library translation unit; stdlib installers were stubbed for the
unavailable POSIX runtime. It passed main-
chunk global and returned closures, escaped text, loaded nested upvalues, method
`self`, and weak-owner expiration after GC. `packagelib.cpp` was also compiled
against the new owner API. Pre-existing MSVC unused-parameter/local warnings in
evaluator/free-vars/dblib and `getenv` warnings in package code were scoped to
that temporary check; they are not runtime coverage claims.


## Static choice plans, nullable FIRST and classified matchers on 2026-12-18

The capture executor now decides an alternation from one static plan. A rule
body that is a choice of at least four branches whose deciding elements are all
characters, or all token ids below 512, gets a choice table: for every element
the first branch that may match and how many may (`direct`, `group`,
`no_match`, `generic`). FIRST is computed through known nullable prefixes, and
a nullable rule passed on the way to a deciding element no longer records a
failure of its own. Predicates and matchers can declare a symbol class
(`peg::predicate_class`, `peg::matcher_class`); the Lua lexer's name, line-break
and string-body predicates and its long-bracket matcher carry one. A cut, a
`commit` / `attempt` region, an unclassified matcher, recovery or left recursion
on the way to a deciding element keeps the branch on the ordered path. No Lua
`RULE` or `ACT` changed.

### Timing

Both sides are independent MSVC Release builds from the recorded commits
(`bbfe93e` and this change). Every process was pinned to logical processor 0 at
high priority; eight AB/BA rounds of 20 timed iterations, medians, `--capture`.
The same-binary control of each set ran in the same session.

| workload | base ms | new ms | change | control |
|---|---:|---:|---:|---:|
| corpus `lex` | 160.261 | 127.767 | -20.3% | -0.5% |
| corpus `parse` | 105.513 | 103.030 | -2.4% | -1.6% |
| corpus `full` | 271.462 | 237.473 | -12.5% | -0.2% |
| micro `lex-scan` | 5.761 | 5.292 | -8.1% | -0.2% |
| micro `expr-dense` | 13.727 | 12.308 | -10.3% | +0.3% |
| micro `stat-dispatch` | 33.876 | 30.075 | -11.2% | +0.1% |
| micro `error-syntax` | 1.113 | 1.018 | -8.5% | -3.2% |
| micro `error-lex` | 0.075 | 0.085 | +14.0% | +0.7% |

Under `diag_full` the parse stage is within its control, so it is unproven
either way. With `--diag-single` on the standalone parse stage (the option does
not reach `lex` or `full` yet) the same comparison is `lex` -20.6%, `parse`
91.381 → 86.061 ms (-5.8%), `full` -13.6%. `error-lex` differs by 10 µs on a
75 µs input, so it is at the resolution of that workload: earlier and later runs
of the same pair measured +0.6% and -3.7%.

The build from the final source state was compared once more, in a faster
machine state (absolute times are lower and not compared across sessions):
corpus `lex` -20.3%, `parse` -1.7%, `full` -13.3%; micro `lex-scan` -10.8%,
`expr-dense` -13.3%, `stat-dispatch` -12.7%, `error-syntax` -10.3%,
`error-lex` -3.7%, total -11.6%.

### Counters

`yueshi_frontend_stats --stats-only --suite corpus`, one corpus pass:

| counter | base | new | change |
|---|---:|---:|---:|
| lexer rule evaluations | 657,570 | 346,466 | -47.3% |
| lexer alternative failures | 2,563,599 | 1,893,483 | -26.1% |
| lexer rewind operations | 1,217,283 | 85,374 | -93.0% |
| lexer final records | 341,221 | 341,221 | 0 |
| parser rule evaluations | 593,338 | 587,308 | -1.0% |
| parser alternative failures | 604,250 | 599,024 | -0.9% |
| parser rewind operations | 135,589 | 123,931 | -8.6% |
| parser final records | 1,376,108 | 1,376,108 | 0 |

The choice outcomes explain where the lexer gain comes from. `token` is
`direct` for 157,375 of its 165,744 decisions (94.9%), `group` for 5,570 and
`generic` for 2,766; before its long-bracket matcher carried a class it was
`direct` for none, `group` for 96,530 and `generic` for 69,214. `ops` is
`direct` for 38,845, `group` for 8,846 and `generic` for 4,262. In the parser
only `stat` (direct 849, group 9,710, no match 2,222, generic 739) and
`simple_exp` (direct 30,157, no match 751, generic 613) have tables; most
`stat` statements begin with a name or `(`, which three branches share, so the
table saves the probes of the thirteen branches before that group and nothing
of the group itself. The ordered path still makes 662,561 FIRST probes in the
lexer and 374,340 in the parser and skips 545,135 and 436,997 rule branches.

### Allocation and process memory

Independent processes per stage, corpus, `--capture`, through
`frontend_memory.ps1`:

| measurement | base | new | change |
|---|---:|---:|---:|
| lex allocated bytes | 40,760,723 | 40,848,483 | +0.2% |
| lex allocation calls | 46,770 | 46,765 | 0 |
| lex live peak bytes | 2,005,242 | 2,007,178 | +0.1% |
| lex retained bytes | 4,434,744 | 4,434,744 | 0 |
| parse allocated bytes | 65,677,299 | 66,951,070 | +1.9% |
| parse allocation calls | 84,472 | 86,871 | +2.8% |
| parse live peak bytes | 5,420,339 | 5,444,411 | +0.4% |
| parse retained bytes | 4,789,640 | 4,789,640 | 0 |
| full allocated bytes | 106,435,350 | 107,796,881 | +1.3% |
| full allocation calls | 131,176 | 133,570 | +1.8% |
| full live peak bytes | 5,798,518 | 5,822,590 | +0.4% |
| full retained bytes | 5,246,033 | 5,246,033 | 0 |
| full peak working set | 12,623,872 | 12,648,448 | +0.2% |
| full peak private bytes | 8,265,728 | 8,114,176 | -1.8% |

The output is unchanged, so the retained bytes are. The parser's extra
allocations are the expectation records of the branches that nullable-prefix
FIRST can now skip.

### What the parser regression of the first plan was

Commit `ae75db1` ran every rule body through a `static const CaptureRulePlan`
whose constructor is not `constexpr`. The object was therefore dynamically
initialized, and every rule evaluation went through the thread-safe
initialization guard. Three builds of that commit isolated it, each against
`bbfe93e` in one session: with the choice tables disabled the parse stage was
still +6.0%; with nullable-prefix FIRST disabled as well, +5.4%; with the
original `static const Body` restored for the rules without a table, +2.7%,
which is the parse stage's noise in that session. Rules without a table now
use the original form, and a table whose body is a constant expression is
built at compile time into a constant-initialized object. The `Probe = false`
instantiation of every branch of a planned alternation was removed as well: the
chosen branch is probed once more on the ordered path, against a second copy
of each branch's code.

`ae75db1`'s commit message reports a 5.3% corpus `full` regression. The
baseline binary of that comparison
(`build-perf-msvc/baseline-d4a/yueshi_frontend_bench.exe`) is byte-identical to
the `static-first-sparse-wip` build, which rewrites the lexer grammar; against
`bbfe93e`, `ae75db1` was -7.1%.

Compiling `yueshi/src/lua/parser.cpp` takes about four and a half minutes under
`/O2` in every variant (`bbfe93e` 263 s, `ae75db1` 216 s, this change 260 s);
the new analysis adds nothing measurable.

### Verification

`ALL_BUILD` without warnings, 34/34 CTest, and 263 doctest cases with 39,995
assertions in `peglib_test`. The `tree`, `capture` and `--capture
--diag-single` digests are those of `bbfe93e` on the corpus, the micro suite
with both error workloads and the recovery workload, 117 rows each with the
output check set. New cases cover a nullable rule on a skipped left edge, the
call counts of a classified predicate and matcher, cut, `commit`, `attempt`,
an unclassified matcher and left recursion on a left edge, the entries of
constant-expression choice tables for characters and token ids, and the
`StaticInfo` and `OutputPlan` classification. One of the full CTest runs of the
final build, started right after `ALL_BUILD`, failed `peglib_as_subproject`; it
passed alone and in the next full run. That test configures and builds a
throw-away subproject and does not run the executor, and its output of the
failed run was not kept.

## Diagnostic levels, record kinds and the single policy on every stage on 2026-12-19

The harness changes of this date are described above: `--diag-single` reaches
`lex`, `parse`, `full` and the error workloads; every row names its mode and
carries a semantic and a diagnostic fingerprint; `yueshi_frontend_phases` times
capture recognition with and without records under both policies;
`yueshi_frontend_stats` counts the reachable records by kind. This section is
what they measured on `0d1236a`, whose engine is that of `823fe8b`.

Every timing below is a median of seven or eight runs in which each process was
pinned to logical processor 0 at high priority, on an otherwise idle machine.
Absolute times drift with the machine's state: the capture executor under the
full policy measured 237 ms on this corpus two days earlier and 213 ms here.
Compare within one table.

### Records by kind

`yueshi_frontend_stats --stats-only`, one pass, capture:

| | corpus lex | corpus parse | micro lex | micro parse |
|---|---:|---:|---:|---:|
| Tokens / AST nodes | 106,737 | 106,737 / 85,753 | 23,746 | 23,746 / 20,776 |
| rule evaluations | 346,466 | 587,308 | 84,686 | 111,838 |
| reachable records | 341,221 | 1,376,108 | 82,062 | 269,567 |
| records per Token | 3.20 | 12.89 | 3.46 | 11.35 |
| a rule with a value | 165,744 | 453,793 | 40,455 | 86,358 |
| a value leaf | 244 | 8,983 | 128 | 5,216 |
| an alternation with its winner | 173,365 | 98,902 | 41,348 | 24,770 |
| a repetition or sequence | 1,868 | 814,430 | 131 | 153,223 |
| kept for diagnostics alone | 0 | 0 | 0 | 0 |
| rewound records | 931 | 38,489 | 0 | 4,066 |

The lexer's rule records are 106,737 Tokens, one for each of the rules with an
action (`name` 40,741, `ops` 51,953, `numeral` 8,224, `string_short` 5,580,
`string_long` 239), and 58,974 records of `ws` (43,303), `linebreak` (13,836),
`comment_line` (1,830) and `comment_long` (5): they yield the default Token
that the `lexer` action drops. The first three have a void body and no action
in a grammar whose result type is `StreamToken`, so they yield that Token;
`comment_long`'s action returns it. Nothing is kept for diagnostics alone, in
either stage. The lexer writes 3.2 records per Token, of which 1.62 are
alternation records and 0.55 are the dropped trivia Tokens. The parser writes
12.9 records per Token and 16.0 per AST node, and 59% of them are repetitions
and sequences: a level of the expression chain, `operand >> *(operator >>
operand)`, opens a sequence record and a repetition record on every evaluation,
and the chain is evaluated about 400,000 times per corpus pass. This is the
events-per-Token baseline of a sparse event log.

### Recognition phases

`yueshi_frontend_phases`, milliseconds:

| | lex no records, full | lex no records, single | lex capture, full | lex capture, single | parse no records, full | parse no records, single | parse capture, full | parse capture, single |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| corpus | 114.461 | 24.959 | 120.273 | 30.416 | 51.222 | 34.094 | 76.535 | 57.841 |
| lex-scan | 2.337 | 0.714 | 2.543 | 0.891 | 0.826 | 0.643 | 1.472 | 1.195 |
| expr-dense | 3.616 | 1.621 | 4.217 | 2.129 | 2.577 | 1.405 | 4.028 | 3.009 |
| stat-dispatch | 13.375 | 2.824 | 13.910 | 3.342 | 5.186 | 3.654 | 8.732 | 6.777 |

The rest of one corpus pass: tree lexing 435.897 and its destruction 20.150,
Token fold 9.406, AST fold 27.876, AST destruction 0.724, capture state
destruction 1.570 (lexer) and 3.467 (parser).

What the differences say, on the corpus:

- **Writing the records costs the lexer 5.8 ms of 120.3 (4.8%) under the full
  policy and 5.5 of 30.4 (17.9%) under the single one.** The parser's records
  cost 25.3 of 76.5 ms (33.1%) and 23.7 of 57.8 ms (41.1%).
- **The complete expectation set costs the lexer 89.9 of 120.3 ms (74.7%) and
  the parser 18.7 of 76.5 ms (24.4%).** With no records kept it is 89.5 and
  17.1 ms, so the two costs are additive.
- Recognition without records and without the complete set is 25.0 ms for the
  lexer and 34.1 ms for the parser: the lexer spends three quarters of its
  capture recognition on diagnostics, the parser a quarter on diagnostics and a
  third on records.

### Four diagnostic levels in one binary

A throwaway build, not in the repository, completes the picture below the single
policy. It is a copy of this commit with two switches in the engine, run in one
process: `none` makes `records_failure_at` return false, so no failure is
recorded, every summary stays empty and every merge returns at once, while each
simple rule still opens its LR frame; `bare` is `none` and lets a simple rule
run without the frame. The calls into the fail functions remain in both, so
`none` is a conservative ceiling of a `diag_none` engine. The full-policy cells
are 3% (lexer) and 9% (parser) above the phases tool's: another binary, another
layout. Compare within the table.

| corpus, records kept | full | single | none | bare |
|---|---:|---:|---:|---:|
| lexer recognition | 123.624 | 29.511 | 26.819 | 24.320 |
| parser recognition | 83.318 | 61.447 | 58.435 | 56.435 |

| corpus, no records | full | single | none | bare |
|---|---:|---:|---:|---:|
| lexer recognition | 115.921 | 24.152 | 22.999 | 21.089 |
| parser recognition | 54.592 | 34.854 | 32.361 | 30.603 |

| micro, records kept | full | single | none | bare |
|---|---:|---:|---:|---:|
| lexer recognition | 20.941 | 6.172 | 5.694 | 5.064 |
| parser recognition | 14.923 | 11.665 | 11.194 | 11.163 |

- The single policy takes 76.1% off lexer recognition and 26.3% off parser
  recognition. Not recording anything takes 78.3% and 29.9%; without the simple
  rules' frames 80.3% and 32.3%.
- So `diag_single` already has most of what a `diag_none` engine could give. What
  it could add on top is 5.2 ms per corpus pass in the lexer (17.6% of the
  single-policy recognition) and 5.0 ms in the parser (8.2%): about 10 ms of the
  116 ms the single configuration takes for `full`. The frames alone are 2.5 and
  2.0 ms.
- Under the single policy the records are 18.2% of lexer recognition and 43.3%
  of parser recognition. The 1.38 million parser records, 59% of them
  repetitions and sequences, are the larger remaining cost.

### The single policy on lex, parse and full

`yueshi_frontend_bench`, one binary, `--capture`, A under the full policy and B
under `--diag-single`, eight AB/BA rounds of 20 iterations:

| workload | full ms | single ms | change | control, full | control, single |
|---|---:|---:|---:|---:|---:|
| corpus `lex` | 115.795 | 34.995 | -69.8% | +2.0% | 0.0% |
| corpus `parse` | 92.238 | 79.626 | -13.7% | -0.8% | -1.8% |
| corpus `full` | 212.499 | 116.306 | -45.3% | +1.5% | -0.7% |
| micro `lex` | 21.003 | 7.476 | -64.4% | +1.7% | -0.1% |
| micro `parse` | 16.554 | 13.787 | -16.7% | +2.7% | +0.6% |
| micro `full` | 38.629 | 22.084 | -42.8% | +1.5% | +0.9% |

The two control columns are same-mode comparisons of the same binary in the same
session. The recovery row, which keeps the full policy, is -2.0%. Semantic
fingerprints agree in every row; the two error workloads word their diagnostics
differently and report them at the same Token.

### Memory under the single policy

Corpus, `--capture`, through `frontend_memory.ps1`, full policy → single:

| measurement | lex | parse | full |
|---|---:|---:|---:|
| allocated bytes | 40,848,483 → 19,161,988 (-53.1%) | 66,951,070 → 62,940,972 (-6.0%) | 107,796,881 → 82,100,288 (-23.8%) |
| allocation calls | 46,765 → 3,473 (-92.6%) | 86,871 → 72,320 (-16.8%) | 133,570 → 75,727 (-43.3%) |
| live peak bytes | 2,007,178 → 1,564,475 (-22.1%) | 5,444,411 → 5,364,724 (-1.5%) | 5,822,590 → 5,742,903 (-1.4%) |
| retained bytes | 4,434,744 → 4,434,744 | 4,789,640 → 4,789,640 | 5,246,033 → 5,246,033 |

The lexer's 43,292 dropped allocation calls are the complete expectation sets:
`ExpectSet` items and their interned sets. The output is the same, so the
retained bytes are.

### Verification

`ALL_BUILD` without warnings, 34/34 CTest, 263 doctest cases with 39,995
assertions in `peglib_test`, and 9 cases with 147 assertions in
`peglib_yueshi_frontend_test`; its new case checks that the single policy gives
the same Tokens and AST as the default and reports a syntax error and a lexical
one at the same place naming the same Token. With `--quick --per-file`, the
`tree`, `capture` and `capture --diag-single` runs agree in the semantic
fingerprint of all 117 rows, and the semantic fingerprint of every successful
workload is the combined digest the same modes produced before this change; the
error workloads and the recovery row have a new semantic fingerprint by design.
`frontend_paired.sh` was run end to end against itself in one mode, between the
two policies and, in reference mode, against `yueshi_official_bench`; its
comparison rules were checked on synthetic rows as well. The repository's files
are not formatted with its own `.clang-format` (clang-format 22 reflows
unrelated lines), so the new code follows the surrounding layout by hand.

## Sparse semantic events on 2026-12-19

The capture executor now records semantic events for a rule that reaches no
left recursion (`docs/DESIGN.md` 4.3.2, `docs/PERFORMANCE.md` 4.6 and 4.7).
Every rule of the Lua lexer and parser does, so `LexerMode::capture` and
`ParserMode::capture` run the sparse log. A rule with an action, an alternation
with a value and a repetition over a value keep one event each; sequences,
transparent rules and rules whose void body yields a default value record
nothing; backtracking truncates the log. The baseline is `6531089`, whose engine
is that of `823fe8b`; both sides are MSVC Release builds of the recorded
sources. No Lua `RULE` or `ACT` changed.

**How it was measured.** `test/perf/frontend_pinned.ps1`, in one run on an
otherwise idle machine, 20:40 to 20:53: every process on logical processor 0 at
high priority; each burst started only when two calibration runs of the baseline
bench agreed to within 5%, and followed by a third. The calibrations stayed
within 32.2 to 34.3 ms for `lex`, 70.2 to 76.3 for `parse` and 103.5 to 109.8 for
`full` throughout, and the same-binary controls are within 1.4% in every workload
but the quarter-millisecond recovery one. An earlier attempt the same afternoon,
with other applications active, was discarded: the baseline's `full` moved
between 106 and 168 ms, the tree executor, which this change does not touch,
between 392 and 567 ms, and a set taken right after a 25-minute build read 30%
high in its untouched columns. That is what the calibration gate is for.

| calibration: baseline bench, single, capture, corpus | lex | parse | full |
|---|---:|---:|---:|
| before A/B, single | 33.853, 33.229 | 73.407, 72.448 | 108.620, 107.559 |
| after it; before control, single | 32.422; 32.584, 32.634 | 70.836; 71.114, 71.028 | 104.703; 104.650, 105.817 |
| after it; before A/B, full | 32.452; 33.134, 32.215 | 70.765; 71.070, 71.252 | 104.308; 103.730, 103.453 |
| after it; before control, full | 32.453; 32.325, 32.377 | 70.755; 70.515, 70.839 | 104.805; 104.477, 104.655 |
| after it; before phases | 32.381; 32.295, 32.174 | 70.982; 70.208, 70.487 | 104.632; 104.170, 103.981 |
| after phases | 34.268 | 76.260 | 109.811 |
| before memory; after memory | 32.924, 32.586; 32.652 | 72.236, 71.614; 71.994 | 106.352, 105.350; 106.178 |

### Events by kind

`yueshi_frontend_stats --stats-only`, one pass, capture:

| | corpus lex | corpus parse | micro lex | micro parse |
|---|---:|---:|---:|---:|
| Tokens / AST nodes | 106,737 | 106,737 / 85,753 | 23,746 | 23,746 / 20,776 |
| rule evaluations | 346,466 | 587,308 | 84,686 | 111,838 |
| records: the linked graph | 341,221 | 1,376,108 | 82,062 | 269,567 |
| per Token, per AST node | 3.20 | 12.89, 16.05 | 3.46 | 11.35, 12.97 |
| events: the sparse log | 280,417 | 958,143 | 65,228 | 188,493 |
| per Token, per AST node | 2.63 (-17.8%) | 8.98, 11.17 (-30.4%) | 2.75 (-20.5%) | 7.94, 9.07 (-30.2%) |
| a rule with an action | 106,775 | 453,793 | 23,749 | 86,358 |
| a value leaf | 244 | 8,983 | 128 | 5,216 |
| an alternation with its winner | 173,365 | 98,902 | 41,348 | 24,770 |
| a repetition over a value | 33 | 396,465 | 3 | 72,149 |
| events written, backtracked ones included | 286,810 | 1,036,342 | 68,108 | 207,249 |
| events backtracking removed | 6,393 | 78,199 | 2,880 | 18,756 |
| record storage allocated | 13,843,608 | 55,350,352 | 3,317,024 | 10,831,312 |
| event storage allocated | 9,134,080 | 30,916,496 | 2,113,160 | 6,075,184 |

The parser's 814,430 repetition and sequence records split into 417,965
sequences, which are gone, and 396,465 repetitions with a value, which each keep
one event for their count. Its 453,793 rule events and 98,902 alternation events
are what those records were. The lexer loses the 58,969 records of the rules
that yield the default Token (`ws`, `linebreak`, `comment_line`, and the five
`comment_long` ones); what it writes is one alternation event per Token, for
`token`'s seven-branch choice, and one per comment for `comment`'s: 173,365 of
its 280,417 events. Only 7.5% of the parser's events are backtracked: FIRST
dispatch and the repetition prechecks fail a branch without opening it. The
counts are the same in the discarded attempt and in the quick run of the script:
they do not depend on the machine.

### Recognition and fold, one binary

`yueshi_frontend_phases --suite corpus` and `--suite micro`, medians of seven
pinned runs, ms. The graph columns are the linked capture log, the events
columns the sparse one; both are in the same binary.

| | lex, graph | lex, events | parse, graph | parse, events | AST fold, graph | AST fold, events |
|---|---:|---:|---:|---:|---:|---:|
| corpus, single policy | 27.397 | 24.265 | 52.613 | 34.396 | 24.047 | 12.729 |
| lex-scan, single policy | 0.849 | 0.712 | 1.141 | 0.684 | 0.467 | 0.252 |
| expr-dense, single policy | 1.973 | 1.651 | 2.387 | 1.572 | 0.983 | 0.495 |
| stat-dispatch, single policy | 3.111 | 2.818 | 6.392 | 3.716 | 2.829 | 1.332 |
| micro, single policy | 5.939 | 5.199 | 9.920 | 5.967 | 4.299 | 2.084 |
| corpus, full policy | 101.956 | 99.129 | 66.862 | 45.130 | | |

What writing the output costs, corpus, single policy: recognition with storage
minus the same executor compiled with none, divided by what it wrote.

| | no storage | recognition | writing | per output written |
|---|---:|---:|---:|---:|
| lexer, graph | 23.223 | 27.397 | 4.174 | 12.2 ns per record |
| lexer, events | 22.117 | 24.265 | 2.148 | 7.7 ns per event |
| parser, graph | 31.392 | 52.613 | 21.221 | 15.4 ns per record |
| parser, events | 26.057 | 34.396 | 8.339 | 8.7 ns per event |

- **The parser's recognition is 34.6% faster under the single policy and 32.5%
  under the full one; the lexer's 11.4% and 2.8%.** The AST fold takes 47.1% of
  the time it did: 12.729 against 24.047 ms for 85,753 nodes.
- **Writing an event is about half the work of linking a record**: 8.7 against
  15.4 ns in the parser, 7.7 against 12.2 in the lexer, and there are fewer to
  write.
- **The events executor's no-storage control is itself faster than the graph's**,
  26.057 against 31.392 ms in the parser. They are two instantiations of one
  executor, and the graph's keeps branches on records that are never there. Of
  the 18.2 ms between the graph's and the events' parser recognition, 8.3 is
  writing and 5.3 that difference in the control flow; how the two were compiled
  is the rest, which the same-binary A/B below does not carry.
- Destroying the capture state is 2.248 → 2.179 ms in the parser and 0.973 →
  1.245 in the lexer: within 0.3 ms for a log that is half the size.

### End to end

`yueshi_frontend_bench`, `--capture`, eight AB/BA rounds of 20 timed iterations,
medians; the control columns are the new binary against itself in the same run.

| workload | single: base | new | change | control | full: base | new | change | control |
|---|---:|---:|---:|---:|---:|---:|---:|---:|
| corpus `lex` | 32.628 | 29.097 | -10.8% | -1.4% | 107.496 | 103.848 | -3.4% | 0.2% |
| corpus `parse` | 71.664 | 43.559 | -39.2% | -1.4% | 84.311 | 55.393 | -34.3% | -0.1% |
| corpus `full` | 105.751 | 73.799 | -30.2% | -0.4% | 195.692 | 161.785 | -17.3% | -0.3% |
| micro `lex` | 7.047 | 6.223 | -11.7% | -0.4% | 19.319 | 18.447 | -4.5% | 0.6% |
| micro `parse` | 12.743 | 7.496 | -41.2% | 0.3% | 15.263 | 9.750 | -36.1% | -0.1% |
| micro `full` | 20.364 | 14.220 | -30.2% | 0.4% | 35.907 | 29.175 | -18.7% | 0.3% |
| `core-recovery` | 0.261 | 0.266 | 1.9% | 1.2% | 0.262 | 0.265 | 1.1% | 0.2% |

Under the single policy every round of a side is within 1% of its median on the
corpus: `full` 105.373 .. 106.890 against 73.330 .. 74.579 ms. Under the full
policy the micro workloads have one round about a fifth above the rest, on both
sides alike, which the medians do not carry. The recovery workload does not go
through capture and is a quarter of a millisecond; its columns are the
resolution of that workload.

**Corpus `full` under the single policy is 73.8 ms**, from 105.8: the first time
under the 100 ms of section C of the plan. The official parser took 8.085 ms for
the same corpus on 2026-12-16, so this is about nine times that, from different
runs. Under the full policy the change is -17.3%: the lexer's expectation sets
are four fifths of `lex` there, and its -3.4% is ten times its control.

### Memory

Corpus, `--capture --diag-single`, through `frontend_memory.ps1`, in the same
run: baseline → new.

| measurement | lex | parse | full |
|---|---:|---:|---:|
| allocated bytes | 19,161,988 → 14,443,217 (-24.6%) | 62,940,972 → 38,443,546 (-38.9%) | 82,100,288 → 52,884,091 (-35.6%) |
| allocation calls | 3,473 → 3,219 (-7.3%) | 72,320 → 70,660 (-2.3%) | 75,727 → 73,813 (-2.5%) |
| live peak bytes | 1,564,475 → 1,176,286 (-24.8%) | 5,364,724 → 3,180,071 (-40.7%) | 5,742,903 → 3,558,250 (-38.0%) |
| retained bytes | 4,434,744 → 4,434,744 | 4,789,640 → 4,789,640 | 5,246,033 → 5,246,033 |
| peak working set bytes | 7,008,256 → 6,598,656 (-5.8%) | 12,619,776 → 12,169,216 (-3.6%) | 12,378,112 → 9,740,288 (-21.3%) |
| peak private bytes | 3,514,368 → 3,219,456 (-8.4%) | 9,023,488 → 7,909,376 (-12.3%) | 8,073,216 → 5,816,320 (-28.0%) |

Under the full policy, from the discarded attempt (its allocation counts are
exact and were the same under the single policy): `full` allocated
107,796,881 → 78,580,684 bytes (-27.1%) in 133,570 → 131,656 calls (-1.4%), with
a live peak of 5,822,590 → 3,637,937 (-37.5%).

The parser's log is 24.5 MB less to allocate per corpus pass (55.4 → 30.9 MB in
the statistics build), and the allocation calls fall by exactly the 1,660 blocks
that is: every other count is the AST's and the Context's. The output is the
same, so the retained bytes are.

### Verification

`ALL_BUILD` without warnings, 34/34 CTest, 270 doctest cases with 40,870
assertions in `peglib_test`, 80 cases with 1,780 in `peglib_yueshi_compat_test`
and 9 with 147 in `peglib_yueshi_frontend_test`. The bench, phases, stats,
memory and RSS binaries were rebuilt from the final source before this run.
Compiling `parser.cpp` takes 75 s against 60 s in the baseline tree: the
reachability walk and the event fold's instantiations.

With `--per-file`, the semantic and the diagnostic fingerprints of all 117 rows
agree with the baseline in tree, in `--capture` and in `--capture --diag-single`
(351 comparisons, the script's gate), which covers the Token stream of every
corpus file through the sparse lexer, the AST through the sparse parser, and the
two error workloads' wording and place. `capture_events_test.cpp` holds the
hand-derived event log of a small grammar and passed in a Debug build as well,
with the cursor's assertions in. MSVC only; there is no GCC or Clang on this
machine.

## Deterministic capture plans and a static lexicon on 2026-12-20

The capture executor now decides four more shapes at compile time
(`docs/DESIGN.md` 4.3.3, `docs/PERFORMANCE.md` 4.5 and 5.1): an alternation of
literals walks a trie, a long FIRST chain tests a 256-bit table, a repetition
over one classified leaf or over `A… | S` scans a run of elements, and a
precedence ladder runs as one loop from its entry rule. The trie is a table
with a row of 256 entries a node, and the pass over the literals that failed
stops at the winner and at the first record the position does not keep; the
first form of it was slower than what it replaced (below). The Lua lexer's
`name_token` and `operator_token` look a word up in a static lexicon (`lex.h`)
instead of two `std::map`s. The baseline is `816ca63`. No Lua `RULE` or `ACT`
changed.

**How it was measured.** `test/perf/frontend_pinned.ps1 -Chain`, in one run on
an otherwise idle machine, 19:44 to 20:24, on the machine's battery, and the
first step once more from 21:00 to 21:14, plugged in. Three steps, each a
complete comparison (fingerprints, A/B with same-binary controls, the micro
loads, phases, stats, memory) of one build against the one before it:

| step | recorded source | what it adds |
|---|---|---|
| 1 | `1de4454` | the lexer engine's plans: the trie, the FIRST table, the scans; the `std::map` lexicon as before |
| 2 | `07e1ce2` | the static lexicon |
| 3 | `3521f3f` | the operator chain; this is the final source |

Every comparison is the run the Reproduce section describes: the fingerprint
gate, the A/B and the same-binary control under the single and under the full
policy, the three micro loads, the phases and the statistics of the new build,
and memory. The chain run's steps are `build-perf-d4b/pinned/1-b0`, `2-b1` and
`3-b2`; the second run of the first step is `build-perf-d4b/pinned-s1`; the
first run, with the trie's first form, is under `pinned-trie1`. The steps join
on the binaries they share: `b0` reads 169.110 and 169.165 ms on corpus `full`
under the full policy, as step 2's base and as step 1's new in the second run,
`b1` 167.647 and 167.253 in step 3's base and in step 2, and 23.508 and 23.504
under the single one.

The chain run's first step has no full-policy columns below. The machine left
modern standby at 19:47:52, in the middle of their A/B (the Reproduce section):
that A/B and its control read 12% to 14% slow on both sides, with controls of
5% to 6%. The second run supplies them, and repeats the single-policy ones to
within half a point: `lex` -18.4% against -18.1%, `full` -8.1% against -7.6%,
the micro loads -8.6%, -1.3% and -11.9% against -8.5%, -2.3% and -12.0%.

The calibrations, corpus `full` of the baseline bench under the single policy:
71.4 to 74.7 ms in 74 of the chain run's 81, and 72.2 to 74.1 in 24 of the
second run's 27. The chain's seven outside are the minutes around leaving
standby: 77.3 at 19:47:41, in it; 83.1, 82.9 and 81.8 from 19:51:05 to
19:51:16; and 75.3, 77.6 and 75.6 from 20:21:37 to 20:22:24. The second run's
three are 76.7, 76.2 and 75.5 from 21:03:05 to 21:03:16: its single-policy A/B
ran 4% slow in its last five rounds, both sides alike, its rounds from -17.3%
to -19.3% on `lex`. The same-binary controls are within 0.8% in every workload
but the quarter-millisecond recovery one (2.0%) and one micro load (1.6%), under
both policies and in both runs.

### The trie's first form

The chain was run once before this, 13:02 to 13:47 the same day, with the
trie's first form: `capture_trie_run` took the rule's literals as one argument
each, 33 for `ops`, was not inlined, and its pass over what to record went over
every literal whatever the winner. The sources were `de8b662`, `f56b840` and
`2aaf812`; the calibrations were 71.0 to 73.8 ms for `full` in 75 of 83 runs and
the controls within 1.8%. Its first step, against `816ca63`: `lex` -5.0% and
`full` -2.3% under the single policy (28.649 → 27.223 and 72.448 → 70.802 ms),
`lex` +2.4% and micro `lex` +2.9% under the full one; lex-scan -6.5%,
**expr-dense +4.9%**, stat-dispatch -3.8%. The phases tool agreed: the lexer's
recognition of expr-dense 1.651 → 1.868 ms. Its second and third steps read as
the chain run's do: the lexicon -4.9% on `lex` with the Token fold 5.416 →
4.219 ms, the operator chain -24.8% on `parse`.

To find what in the first step moved expr-dense, the lexer's recognition alone
(sparse log, single policy, the contexts made and destroyed outside the clock)
was timed from one small program compiled against the baseline's headers, the
first step as it was first built, and the first step's remade headers with
each combination of the trie, the FIRST table and the scans switched off; every
process on logical processor 0 at high priority, the ten builds in alternation,
19:08 to 19:09, medians of nine runs, µs, against the baseline's headers:

| headers | lex-scan | expr-dense | stat-dispatch | corpus |
|---|---:|---:|---:|---:|
| the baseline's, `816ca63` | 820.4 | 1,934.2 | 3,309.4 | 27,368.5 |
| the first form: its trie, the table, the scans | 699.1 (-14.8%) | 2,221.1 (**+14.8%**) | 3,110.7 (-6.0%) | 26,951.7 (-1.5%) |
| the remade trie's, no plan | 822.8 (+0.3%) | 1,933.8 (0.0%) | 3,337.5 (+0.9%) | 27,551.2 (+0.7%) |
| the scans | 701.3 (-14.5%) | 1,900.0 (-1.8%) | 3,259.5 (-1.5%) | 26,416.7 (-3.5%) |
| the trie | 747.2 (-8.9%) | 1,919.2 (-0.8%) | 2,723.0 (-17.7%) | 24,097.2 (-12.0%) |
| the FIRST table | 807.5 (-1.6%) | 1,887.1 (-2.4%) | 3,237.7 (-2.2%) | 26,604.5 (-2.8%) |
| the table and the scans | 698.5 (-14.9%) | 1,858.9 (-3.9%) | 3,112.8 (-5.9%) | 25,106.1 (-8.3%) |
| the trie and the scans | 633.8 (-22.7%) | 1,874.2 (-3.1%) | 2,640.0 (-20.2%) | 23,026.5 (-15.9%) |
| the trie and the table | 732.4 (-10.7%) | 1,858.1 (-3.9%) | 2,579.6 (-22.1%) | 22,732.3 (-16.9%) |
| all three: the recorded first step, `1de4454` | 615.2 (-25.0%) | 1,844.2 (-4.7%) | 2,470.0 (-25.4%) | 21,742.0 (-20.6%) |

One round in nine read 8% above the median on the corpus, on the baseline's
headers and on the FIRST table alone; the medians do not carry it.

- **The plans are the whole of the difference.** The remade headers with no
  plan are the baseline's within 0.9%; and in a run of eight of these builds
  just before, the first form without its trie against the remade headers
  without theirs, which are the same code, read 25,409.9 against 25,410.7 µs
  on the corpus. That run's five builds in common with this one agree to
  within 1.5%.
- **The trie is most of it**: -12.0% alone, -13.4% on top of the table and
  the scans (25,106.1 → 21,742.0), and it is stat-dispatch's, -17.7% there.
  The FIRST table takes 5.6% off on top of the trie and the scans
  (23,026.5 → 21,742.0) and 2.8% alone; the scans 4.4% on top of the trie and
  the table (22,732.3 → 21,742.0) and 3.5% alone, and they are lex-scan's,
  -14.5% there. The table and the scans together give -8.3%, more than the
  -2.8% and -3.5% they give alone.
- **The first form's trie cost what the plan saves.** Against the same headers
  with the trie switched off (the run before), it put 5.8% on the corpus
  (25,409.9 → 26,879.9) and 19.9% on expr-dense (1,857.1 → 2,227.4); the
  remade trie takes 15.6% off the corpus (25,410.7 → 21,438.7) and 1.6% off
  expr-dense. So the trie's call and its pass were the cost, and all three
  plans now take a fifth off the lexer's recognition of the corpus, where the
  first form, with the same table and scans, had taken 1.5%.

### What the plans apply to

Asked of every rule the executor's own questions (`capture_chain_v`,
`capture_trie_rule_v`, `capture_first_table_rule`, `capture_scalar_leaf_v`,
`capture_scalar_tail`), from the two start rules:

| plan | in the Lua frontend |
|---|---|
| literal trie | `ops` (33 literals) and `linebreak` (3): a table with a row of 256 entries a node, 12.0 KB of constant data for `ops` (34 nodes in 45 rows) and 1.3 KB for `linebreak` |
| FIRST table | `token` (47 leaves) and `ops` (33) |
| scalar scan | `name`'s continuation, `ws`, a line comment's characters, ten sites in `numeral`, and in each short-string quote the whitespace after `\z`, the two digits of `\x` and the digits of `\u{…}` |
| tail scan | the body of both short-string quotes: `*((ch('\\') >> …) \| pred(body_char<Q>))` |
| operator chain | `or_exp` → `and_exp` → `rel_exp` → `bor_exp` → `bxor_exp` → `band_exp` → `shift_exp` → `concat_exp` → `add_exp` → `mul_exp`, ten levels with `concat_exp` to the right and `unop_exp` the operand; `mul_exp` entered alone is a chain of one |

The table is the executor's own: each plan says of a rule whether it applies,
and these are the rules under the two start rules, `lexer` and `block`, that
answer yes. The trie and the FIRST table need an input of 8-bit elements, so
the Token-keyed rules of the parser get neither and keep the choice plans of
D4a. `ops` answers yes to both and the trie goes first, so the table's work is
`token`'s. The operator chain needs the sparse log, and `mul_exp`, entered
alone, is a chain of one level. The first step's counters (below) are the
lexer plans' work: two thirds of the lexer's alternative failures and of the
branches its FIRST sets skipped are gone, and the records and the events are
the same 341,221 and 280,417.

### Counters

`yueshi_frontend_stats --stats-only`, one pass, capture: the counters, the
frames and the records are those of one run of the linked-graph executor, the
events those of one run of the sparse one, both under the tool's default
contexts, the full policy. The lexer columns are the first step's and do not
move after it; the parser's are the third step's.

| | corpus lex | micro lex | corpus parse | micro parse |
|---|---:|---:|---:|---:|
| rule evaluations | 346,466 → 346,466 | 84,686 → 84,686 | 587,308 → 587,308 | 111,838 → 111,838 |
| alternative failures | 1,893,483 → 626,168 (-66.9%) | 365,859 → 136,578 (-62.7%) | 599,024 → 599,024 | 151,552 → 151,552 |
| FIRST probes | 662,561 → 293,963 (-55.6%) | 152,486 → 67,204 (-55.9%) | 374,340 → 374,340 | 112,988 → 112,988 |
| branches FIRST skipped | 1,537,248 → 529,757 (-65.5%) | 278,434 → 113,410 (-59.3%) | 320,520 → 320,520 | 78,680 → 78,680 |
| rules FIRST skipped | 545,135 → 545,135 | 117,890 → 117,890 | 436,997 → 436,997 | 96,746 → 96,746 |
| choices: direct, grouped, generic | 196,220 / 14,416 / 7,028 → 157,375 / 5,570 / 2,766 | 45,796 / 4,576 / 1,984 → 37,828 / 2,496 / 128 | 31,006 / 9,710 / 1,352 → the same | 8,833 / 1,568 / 0 → the same |
| rewind operations | 85,374 → 71,939 (-15.7%) | 21,990 → 17,542 (-20.2%) | 123,931 → 123,931 | 23,439 → 23,439 |
| records, the linked graph | 341,221 → 341,221 | 82,062 → 82,062 | 1,376,108 → 1,376,108 | 269,567 → 269,567 |
| events | 280,417 → 280,417 | 65,228 → 65,228 | 958,143 → 428,649 (-55.3%) | 188,493 → 103,866 (-44.9%) |
| per Token | 2.63 → 2.63 | 2.75 → 2.75 | 8.98 → 4.02 | 7.94 → 4.37 |
| per AST node | - | - | 11.17 → 5.00 | 9.07 → 5.00 |
| a rule with an action | 106,775 → 106,775 | 23,749 → 23,749 | 453,793 → 203,384 (-55.2%) | 86,358 → 47,789 |
| a value leaf | 244 → 244 | 128 → 128 | 8,983 → 8,983 | 5,216 → 5,216 |
| an alternation with its winner | 173,365 → 173,365 | 41,348 → 41,348 | 98,902 → 93,533 (-5.4%) | 24,770 → 20,898 |
| a repetition | 33 → 33 | 3 → 3 | 396,465 → 122,749 (-69.0%) | 72,149 → 29,963 |
| events written | 286,810 → 286,810 | 68,108 → 68,108 | 1,036,342 → 500,089 | 207,249 → 122,622 |
| events rewound | 6,393 → 6,393 | 2,880 → 2,880 | 78,199 → 71,440 | 18,756 → 18,756 |
| event storage allocated | 9,134,080 → 9,134,080 | 2,113,160 → 2,113,160 | 30,916,496 → 13,936,248 (-54.9%) | 6,075,184 → 3,353,528 |
| in allocations of | 1,408 → 1,408 | 293 → 293 | 4,158 → 2,028 | 782 → 446 |
| event storage peak | 770,800 → 770,800 | 1,074,280 → 1,074,280 | 2,731,728 → 1,197,720 (-56.2%) | 3,649,232 → 1,713,816 |

The lexer plans leave two thirds of the alternative failures, and of the
branches the FIRST sets skipped, behind, and what is written is the same. The
parser's counters of the graph run do not move at all: the chain is a plan of
the sparse log only, and there the ladder is still ten rules. In the sparse
run it takes 250,409 rule events and 273,716 repetition events away, and
5,369 alternation events. The counts are the same in the first run, with the
trie's first form.

### Recognition and fold

`yueshi_frontend_phases --suite corpus` and `--suite micro`, medians of seven
pinned runs, ms, the new build of each step. The baseline column is the record
of 2026-12-19, whose engine is the baseline's, from another session: `b0` and
`b1` have the baseline's parser and read within 2.5% of it under both
policies, so the two sessions are at one level.

| corpus, single policy | baseline | `b0` | `b1` | `b2` |
|---|---:|---:|---:|---:|
| lexer, graph | 27.397 | 22.683 | 22.595 | 22.824 |
| lexer, events | 24.265 | 19.329 | 19.391 | 18.985 |
| lexer, events, no storage | 22.117 | 17.665 | 17.859 | 17.426 |
| Token fold | - | 5.298 | 4.260 | 4.126 |
| parser, graph | 52.613 | 50.688 | 50.561 | 50.805 |
| parser, events | 34.396 | 33.529 | 33.662 | 23.103 |
| parser, events, no storage | 26.057 | 26.038 | 26.019 | 19.654 |
| AST fold, graph | 24.047 | 23.213 | 23.156 | 23.457 |
| AST fold, events | 12.729 | 12.540 | 12.409 | 11.968 |
| destroyed, graph → events | 2.248 → 2.179 | 2.002 → 2.194 | 1.839 → 2.003 | 1.903 → 1.626 |

| corpus, full policy | baseline | `b0` | `b1` | `b2` |
|---|---:|---:|---:|---:|
| lexer, graph | 101.956 | 106.117 | 114.086 | 105.333 |
| lexer, events | 99.129 | 102.330 | 109.959 | 101.565 |
| parser, graph | 66.862 | 66.485 | 66.938 | 65.873 |
| parser, events | 45.130 | 44.695 | 45.492 | 35.406 |

| micro, single policy | baseline | `b0` | `b1` | `b2` |
|---|---:|---:|---:|---:|
| lex-scan: lexer, events | 0.712 | 0.551 | 0.562 | 0.554 |
| expr-dense: lexer, events | 1.651 | 1.566 | 1.567 | 1.544 |
| stat-dispatch: lexer, events | 2.818 | 2.107 | 2.115 | 2.043 |
| micro: lexer, events | 5.199 | 4.235 | 4.313 | 4.153 |
| micro: Token fold | - | 1.041 | 0.796 | 0.799 |
| lex-scan: parser, events | 0.684 | 0.671 | 0.665 | 0.444 |
| expr-dense: parser, events | 1.572 | 1.548 | 1.582 | 1.313 |
| stat-dispatch: parser, events | 3.716 | 3.898 | 3.816 | 2.644 |
| micro: parser, events | 5.967 | 6.105 | 6.040 | 4.374 |
| micro: AST fold, events | 2.084 | 2.028 | 2.063 | 1.933 |

The second run of `b0` reads 19.442 and 17.706 ms for the lexer with and
without storage, 5.328 for the fold and 33.633 for the parser.

- **The lexer's recognition under the single policy is 20.3% faster, 24.265 →
  19.329 ms**, with the same 280,417 events: without storage 22.117 → 17.665
  (-20.1%), writing 2.148 → 1.664. It is the harness's number for the plans,
  -20.6% on this corpus. On the micro inputs lex-scan is -22.6%, expr-dense
  -5.1% and stat-dispatch -25.2%, where the harness has -25.0%, -4.7% and
  -25.4%.
- **The lexicon is the Token fold**: 5.298 → 4.260 ms (-19.6%), and 1.041 →
  0.796 on the micro inputs; the recognition columns are within 1% of `b0`'s.
- **The operator chain takes a third off the parser's recognition under the
  single policy, 33.662 → 23.103 ms (-31.4%), and 22.2% under the full one.**
  Without storage it goes 26.019 → 19.654: the loop runs the ten levels
  without their frames. Writing goes 7.643 → 3.449 ms for half the events
  (Counters), destroying the state 2.003 → 1.626 ms, and the AST fold, with
  fewer events to walk, 12.409 → 11.968 ms (-3.6%).
- **Under the full policy this tool does not arbitrate the lexer.** It has
  `b0` at 102.330 against the baseline's 99.129, +3.3%, where the bench's A/B
  reads +8.7% (End to end), and `b1`, whose recognition code is `b0`'s, at
  109.959: the column moves by 7% between builds. The A/B is the number.

### End to end

`yueshi_frontend_bench`, `--capture`, eight AB/BA rounds of 20 timed iterations,
medians, ms. Each cell is base → new (change; control), each step against the
one before it; the last column is the product of the three, the baseline's
against the final build's.

| single policy | step 1 | step 2 | step 3 | `816ca63` → `3521f3f` |
|---|---:|---:|---:|---:|
| corpus `lex` | 28.714 → 23.508 (-18.1%; -0.1%) | 23.504 → 22.361 (-4.9%; 0.4%) | 22.392 → 22.398 (0.0%; 0.0%) | 28.714 → 22.398 (-22.0%) |
| corpus `parse` | 42.933 → 42.757 (-0.4%; -0.3%) | 42.685 → 42.711 (0.1%; 0.5%) | 42.889 → 32.149 (-25.0%; 0.3%) | 42.933 → 32.149 (-25.1%) |
| corpus `full` | 72.659 → 67.128 (-7.6%; -0.1%) | 67.427 → 66.201 (-1.8%; 0.1%) | 66.096 → 55.318 (-16.3%; 0.7%) | 72.659 → 55.318 (-23.9%) |
| micro `lex` | 6.135 → 5.133 (-16.3%; 0.4%) | 5.120 → 4.870 (-4.9%; 0.2%) | 4.908 → 4.877 (-0.6%; -0.8%) | 6.135 → 4.877 (-20.5%) |
| micro `parse` | 7.370 → 7.401 (0.4%; 0.5%) | 7.401 → 7.426 (0.3%; -0.2%) | 7.429 → 5.807 (-21.8%; 0.0%) | 7.370 → 5.807 (-21.2%) |
| micro `full` | 14.015 → 12.962 (-7.5%; 0.2%) | 12.900 → 12.650 (-1.9%; 0.1%) | 12.687 → 10.998 (-13.3%; 0.2%) | 14.015 → 10.998 (-21.5%) |
| `core-recovery` | 0.262 → 0.261 (-0.4%; 0.6%) | 0.257 → 0.253 (-1.6%; 1.0%) | 0.257 → 0.256 (-0.2%; 2.0%) | 0.262 → 0.256 (-2.3%) |

| full policy, step 1 from the second run | step 1 | step 2 | step 3 | `816ca63` → `3521f3f` |
|---|---:|---:|---:|---:|
| corpus `lex` | 103.048 → 112.053 (**8.7%**; 0.2%) | 111.703 → 110.136 (-1.4%; 0.1%) | 110.243 → 107.285 (-2.7%; -0.4%) | 103.048 → 107.285 (**4.1%**) |
| corpus `parse` | 55.094 → 54.845 (-0.5%; -0.2%) | 54.443 → 55.753 (2.4%; -0.1%) | 55.556 → 45.208 (-18.6%; 0.3%) | 55.094 → 45.208 (-17.9%) |
| corpus `full` | 160.268 → 169.165 (**5.6%**; -0.1%) | 169.110 → 167.253 (-1.1%; 0.1%) | 167.647 → 153.636 (-8.4%; -0.6%) | 160.268 → 153.636 (-4.1%) |
| micro `lex` | 18.294 → 19.881 (8.7%; 0.2%) | 19.892 → 19.320 (-2.9%; 0.8%) | 19.216 → 18.647 (-3.0%; 0.4%) | 18.294 → 18.647 (1.9%) |
| micro `parse` | 9.714 → 9.651 (-0.6%; -0.2%) | 9.766 → 9.802 (0.4%; -0.3%) | 9.803 → 8.194 (-16.4%; -0.2%) | 9.714 → 8.194 (-15.6%) |
| micro `full` | 28.909 → 30.428 (5.3%; -0.1%) | 30.204 → 29.834 (-1.2%; 0.7%) | 29.955 → 27.723 (-7.4%; 0.0%) | 28.909 → 27.723 (-4.1%) |
| `core-recovery` | 0.261 → 0.261 (0.0%; 1.6%) | 0.254 → 0.256 (1.0%; 1.8%) | 0.254 → 0.255 (0.6%; -0.4%) | 0.261 → 0.255 (-2.3%) |

**Corpus `full` under the single policy is 55.3 ms, from 72.7 (-23.9%)**: `lex`
28.7 → 22.4 and `parse` 42.9 → 32.1. Under the full policy it is 153.6 from
160.3 (-4.1%): the operator chain's -18.6% on `parse` pays for **the lexer
plans' +8.7% on `lex`**.

- Every round of the first step under the single policy is within 1% of its
  median, `lex` 28.565 to 28.796 against 23.388 to 23.597 ms. The first form's
  first step gave -5.0% there, and +4.9% on expr-dense.
- The third step leaves the lexer alone, 0.0% with a control of 0.0%: its
  16.3% of corpus `full` is the parser's.
- **Under the full policy the lexer plans cost `lex` 8.7%, on the corpus and
  on the micro input alike, and corpus `full` 5.6%**, with controls within
  0.4%. The first form's first step cost 2.4% and 2.9% there. What that policy
  adds is every failure: `Context::records_failure_at` is always true under
  it, so the trie records each literal before the winner, as many of `ops`'s
  thirty-three as precede it, where under the single policy the position
  keeps them for a moment only. And the remade trie finds the literal to
  record by a chain of comparisons on its index: in the listing of
  `capture_trie_run`'s lambda, `cmp dword ptr [rcx], 0`, then `…, 1`, `…, 2`
  and so on to 32, a call and a walk down that chain for every record. The
  first form's pass was a straight line of calls. So the cost looks like the
  record pass's dispatch and not the plan; a pass that is a straight line
  again would say.
- Under the full policy the last two steps move `lex` by -1.4% and -2.7% with
  no change to the lexer's recognition, and `parse` by 2.4% with no change to
  the parser's: one build moves a stage there by about 3%. The final build is
  4.1% above the baseline on `lex`, 1.9% on the micro input, and 4.1% below it
  on `full`.

### Micro loads

`yueshi_frontend_bench --full-only`, each load on its own, end to end under
the single policy, the same rounds and iterations. The last column is the
product of the steps.

| load | step 1 | step 2 | step 3 | `816ca63` → `3521f3f` | the first form's step 1 |
|---|---:|---:|---:|---:|---:|
| lex-scan | 1.833 → 1.676 (-8.5%; 1.0%) | 1.676 → 1.654 (-1.3%; -0.1%) | 1.729 → 1.353 (-21.7%; 0.0%) | 1.833 → 1.353 (-26.2%) | -6.5% |
| expr-dense | 4.664 → 4.557 (-2.3%; 0.9%) | 4.552 → 4.477 (-1.6%; -0.7%) | 4.459 → 4.000 (-10.3%; 0.4%) | 4.664 → 4.000 (-14.2%) | +4.9% |
| stat-dispatch | 9.311 → 8.195 (-12.0%; 0.5%) | 8.467 → 8.322 (-1.7%; 1.6%) | 8.159 → 6.754 (-17.2%; -0.2%) | 9.311 → 6.754 (-27.5%) | -3.8% |

The second run of the first step reads -8.6%, -1.3% and -11.9%, with controls
of 0.4%, -0.6% and 0.9%.

Each load is the lexing, the parsing and the two folds of one input, so a
change to one of them is a fraction of it. The lexer's recognition alone is
-25.0%, -4.7% and -25.4% on these three (the harness above) and the parser's
-33.2%, -17.0% and -30.7% (Recognition and fold). The first form's +4.9% on
expr-dense is gone. stat-dispatch, heavy in statements, gains from both steps
that touch anything: -12.0% from the trie and the scans, -17.2% from the
chain.

### Memory

Corpus, `--capture --diag-single`, through `frontend_memory.ps1`, in the chain
run. The first two steps allocate as the baseline does, to the byte; the
third:

| measurement | lex | parse | full |
|---|---:|---:|---:|
| allocated bytes | 14,443,217 → 14,443,217 | 38,443,546 → 21,404,699 (-44.3%) | 52,884,091 → 35,845,244 (-32.2%) |
| allocation calls | 3,219 → 3,219 | 70,660 → 69,002 (-2.3%) | 73,813 → 72,155 (-2.2%) |
| live peak bytes | 1,176,286 → 1,176,286 | 3,180,071 → 1,638,770 (-48.5%) | 3,558,250 → 2,016,949 (-43.3%) |
| retained bytes | 4,434,744 → 4,434,744 | 4,789,640 → 4,789,640 | 5,246,033 → 5,246,033 |
| peak working set bytes | 6,680,576 → 6,684,672 (0.1%) | 12,333,056 → 12,181,504 (-1.2%) | 9,871,360 → 8,183,808 (-17.1%) |
| peak private bytes | 3,207,168 → 3,211,264 (0.1%) | 7,970,816 → 7,966,720 (-0.1%) | 5,763,072 → 4,042,752 (-29.9%) |

The parser's log is 17.0 MB less to allocate per corpus pass, in 1,658 calls
fewer, and its live peak is half; the output is the same, so the retained
bytes are. The process peaks of corpus `full`, which the first two steps
allocate no differently, read 5.53 → 5.43, 5.48 → 5.73 and 6.07 → 5.70 MB of
private bytes in the chain's first step, its second run and the second step
(-1.9%, 4.5%, -6.0%): a reading of them moves by that much between runs. The
third step's -29.9% is beyond it.

### Verification

`ALL_BUILD` without warnings and 34/34 in CTest on `3521f3f`, the final
source, and `ALL_BUILD` without warnings on `1de4454` and `07e1ce2`.
`peglib_test` was built once more in Release from the working tree, which has
two cases more in `capture_deterministic_test.cpp` than the snapshot: without
warnings, 282 cases, 105,604 assertions.

With `--per-file`, the semantic and the diagnostic fingerprints of all 351
rows agree with the baseline's for each of the three builds, by hand before
the runs and in each comparison's gate, in tree, in `--capture` and in
`--capture --diag-single`: the Token stream of every corpus file through the
sparse lexer, the AST through the sparse parser, and the two error workloads'
wording and place under both policies. `capture_deterministic_test.cpp` holds
the two cases the remade trie got, bytes above 127 under two literals of one
first byte, and input of elements wider than a byte, where the trie is the
ordered choice; with them it is 8 cases, 2,920 assertions in a Debug build,
with the cursor's assertions in. A Debug build of `peglib_test` under `/WX`
fails on C4702, unreachable code, in `capture_alt` as `capture_test.cpp` and
`capture_events_test.cpp` instantiate it; the baseline `816ca63` fails the
same way on the same function, and built in Debug without `/WX` its tests
pass. MSVC only; there is no GCC or Clang on this machine.

## The trie's record pass as a straight line on 2026-12-21

The trie of the day before found the literal to record by its number: a loop
over the literals before the winner whose body was a fold comparing `index`
with every `I`, which MSVC made a chain of compares, `cmp dword ptr [rcx], 0`,
then `…, 1`, `…, 2` and so on to 32, around a call to
`capture_trie_record_indexed<I>`. Under the full policy every failed literal
before the winner is recorded; under the single one the first is, and the next
ends the pass. Either way the loop, its closure and the chain ran for each
evaluation of `ops`.

The pass is now `capture_trie_record_pass`, one instantiation for a trie: the
literals laid out one after another, each with its limit, its failure test and
its own record call, `keeps_failure_at` inlined and the record out of line in
the cold part. A literal at the limit ends the pass at once, `limit` 0 with the
first compare. The first form of the change, the same fold inside a `[&]`
lambda, stayed out of line and reloaded its captures through pointers for
every literal, six loads a literal in the listing; the functions with explicit
arguments are what is committed.

### How measured

Two comparisons of `b2`, the build of `f083b3b` (the build the record above
ends with), against `b3`, the build of the tree of this commit, the same two
binaries both times (`frontend_pinned.ps1 -Base … -New … -Memory`): the first
from 22:46 to 23:01 on 2026-12-20, the second from 08:38 to 08:52 on
2026-12-21. The calibrations, `b2`'s bench on the corpus under the single
policy, read 60.1–69.0 ms in the first run, whose single-policy section moved
from 60 to 66 within its bursts, and 58.3–66.3 in the second, the rest of
which is within 58–63.

### End to end

`yueshi_frontend_bench --capture`, eight AB/BA rounds of 20 timed iterations,
medians, ms; each cell is base → new (change; control).

| | first run | second run |
|---|---|---|
| full policy, `lex` corpus | 122.685 → 110.775 (**-9.7%**; 0.2%) | 113.479 → 103.435 (**-8.9%**; 0.2%) |
| full policy, `lex` micro | 21.236 → 19.366 (-8.8%; 0.4%) | 20.008 → 18.045 (-9.8%; -1.3%) |
| full policy, `full` corpus | 176.300 → 166.708 (-5.4%; 0.5%) | 163.799 → 153.720 (-6.2%; -0.4%) |
| full policy, `parse` corpus | 51.668 → 51.895 (0.4%; 1.1%) | 48.102 → 48.218 (0.2%; 0.0%) |
| single policy, `lex` corpus | 24.639 → 23.650 (**-4.0%**; 1.5%) | 24.340 → 23.323 (**-4.2%**; 0.4%) |
| single policy, `lex` micro | 5.439 → 5.164 (-5.0%; 3.9%) | 5.301 → 5.069 (-4.4%; -1.3%) |
| single policy, `full` corpus | 60.936 → 60.170 (-1.3%; 4.3%) | 61.002 → 59.582 (-2.3%; -1.7%) |
| single policy, `parse` corpus | 35.385 → 35.365 (-0.1%; 2.9%) | 35.515 → 35.574 (0.2%; -0.5%) |

The micro loads on their own (`--full-only`, the single policy), the first run
and the second: lex-scan 1.535 → 1.517 (-1.2%; -0.2%) and 1.409 → 1.388
(-1.5%; 0.1%), expr-dense 4.540 → 4.425 (-2.5%; -0.7%) and 4.243 → 4.234
(-0.2%; 0.8%), stat-dispatch 7.724 → 7.566 (-2.1%; 1.3%) and 7.187 → 6.727
(-6.4%; -1.1%).

- **Under the full policy the cost of the record pass is gone: `lex` reads 9%
  lower, 9.7% and 8.9% on the corpus and 8.8% and 9.8% on the micro input,
  with controls within 1.3%, and corpus `full` 5.4% and 6.2% lower.** The
  record above left `lex` 4.1% above `816ca63` and `full` 4.1% below; the
  product of the medians puts `lex` at 96.9–97.8 ms, 5.1–6.0% below the
  baseline's 103.048, and `full` at 144.2–145.3, 9.3–10.0% below 160.268.
- **Under the single policy `lex` reads 4% lower as well**, 4.0% and 4.2% on
  the corpus and 4.4% and 5.0% on the micro input. The pass does the same
  work there, one record and the one that ends it for each evaluation of
  `ops`; what went is the loop, the closure and the chain around the two, on
  this corpus 51,953 evaluations a pass. Every round of the first run is
  lower, -0.8% to -8.3%, in a section whose calibration moved by 8%; the
  second run's control is 0.4%. With the record above, `lex` stands at
  21.5 ms against the baseline's 28.714 (-25.1% and -25.3%) and `full` at
  54.0–54.6 against 72.659 (-24.8% to -25.6%).

### Recognition and fold

`yueshi_frontend_phases --suite corpus` on `b3`, medians of seven pinned
runs, ms, the first run and the second: the lexer with events 20.435 and
18.939, without storage 18.465 and 16.560, the Token fold 4.768 and 4.434; the
parser with events 26.288 and 24.364, without storage 22.176 and 20.638, the
AST fold from the events 13.697 and 12.728. One build read in two sessions a
tenth apart: the comparisons above are the numbers.

### Memory

Corpus, `--capture --diag-single`: allocated bytes, allocation calls, live
peak and retained bytes are the same to the byte on both sides in both runs;
the process peaks move by less than 1%.

### Verification

`ALL_BUILD` without warnings and 34/34 in CTest on the tree of this commit:
32 in the batch, where `peglib_configure_is_clean` and `peglib_as_subproject`
failed because the shell that ran CTest carried a variable named `RC`, which
CMake takes for the resource compiler, and both passed at once in a shell
without it. `peglib_test` in Release: 282 cases, 105,604 assertions. The
semantic and the diagnostic fingerprints of all 351 rows agree in both
comparisons. A Debug build under `/WX` still stops at C4702 in `capture_alt`;
that is the next commit's.

## The factored alternation's condition under Debug /WX on 2026-12-21

`capture_alt` chose the factoring in a nested `if constexpr`: the outer on
the plan, the inner on whether the shared prefix produces a record, with a
`return` in the inner, and the unfactored path after the block. MSVC takes the
end of a nested `if constexpr` whose branch returns for the end of the block
around it, and reports what follows as unreachable, C4702, in a Debug build
only: 56 errors in `capture_events_test.cpp` and as many in
`capture_test.cpp`, seven statements for eight instantiations. It is the shape
the changelog has for `parseSeq` and `parseAlt`: a statement after an
`if constexpr` block whose taken branch always returns.

One condition decides now, `Factor && PrefixPlan::enabled &&
(!Sparse || PrefixPlan::uniform_events) && capture_prefix_node<Prefix,
Ctx>::value`, and the unfactored path is its `else`. The last conjunct is a
trait of its own: `Prefix` is `void` for a branch without a shared prefix,
`OutputPlan<void>` has no `produces_node`, and MSVC instantiates the right
operand of an `&&` in an `if constexpr` condition even when the left one is
false.

### Verification

`peglib_test` in Debug under `/WX` builds without a warning and passes: 282
cases, 105,604 assertions. `ALL_BUILD` in Release without warnings and 34/34
in CTest.

The Release code is not the same byte for byte: in
`yueshi_frontend_bench.exe` 44 bytes of `.text` differ, in 31 places of one or
two, the displacements of branches around the factoring. One comparison of the
trie commit's build against this commit's (`frontend_pinned.ps1`, 09:43–09:58;
the calibrations read 59.6–76.7 ms, the machine growing slower towards the
end, with rounds of the full-policy section at up to twice their time):

| | full policy | control | single policy | control |
|---|---:|---:|---:|---:|
| `lex` corpus | 112.238 → 113.415 (1.0%) | 2.7% | 24.924 → 24.559 (-1.5%) | 1.4% |
| `parse` corpus | 53.070 → 52.598 (-0.9%) | 2.1% | 37.455 → 36.951 (-1.3%) | 1.1% |
| `full` corpus | 170.780 → 168.435 (-1.4%) | 2.1% | 63.060 → 62.686 (-0.6%) | 0.0% |
| `lex` micro | 19.844 → 19.865 (0.1%) | -2.0% | 5.325 → 5.366 (0.8%) | -0.1% |
| `parse` micro | 9.674 → 9.635 (-0.4%) | -3.7% | 6.627 → 6.585 (-0.6%) | 2.1% |
| `full` micro | 30.128 → 30.511 (1.3%) | -1.4% | 12.483 → 12.376 (-0.9%) | 0.3% |

Every reading is within its control: the Release code did not move in time.
The fingerprints of all 351 rows agree.

## A sampling profile of the recognition without storage on 2026-12-21

What the two no-storage columns of the phases tool are made of: the 37 ms
that the record of 2026-12-20 leaves as the largest part of corpus `full`
under the single policy, 17.4 ms of lexer and 19.7 ms of parser.

### How measured

A scratch tool outside the repository. A thread suspends the worker every
250 µs, reads its context and walks the stack through the unwind tables
(`RtlLookupFunctionEntry`, `RtlVirtualUnwind`); the addresses are resolved
afterwards through DIA, the inline frames included. The worker runs what
`lex_recognition` and `parse_recognition` run for `lex_events_norecord_single`
and `parse_events_norecord_single`, `CaptureRecognitionContext` over the
single-policy Context, over the 33 corpus files: 4000 passes in one process
built with the product's Release flags and debug information, on the tree of
`2f8903b`. 127,549 samples of the lexer and 134,685 of the parser; a stack is
12 frames deep in the lexer and 43 in the parser at the median, no sample
holds an address outside every image, and 535 of the parser's, 0.4%, are cut
at 160 frames. The first form of the walker lost a frame in a tenth of the
samples: a leaf left the context one slot low for the next `RtlVirtualUnwind`,
and a saved register passed for a return address.

The shares are the profile's. The milliseconds are them on the phases tool's
17.426 and 19.654 ms of 2026-12-20: the harness read 20.5 and 21.5 ms of
thread time a pass at 09:58–10:06, when the machine was no longer idle (the
same tool read 22.98 and 27.08 without storage half an hour later).

### By what the instruction was doing

| | lexer | parser | both | share |
|---|---:|---:|---:|---:|
| diagnostics: the single policy's failure records | 5.53 | 3.55 | 9.08 | 24.5% |
| cut scopes: `init_cut`, `cut`, `iteration_matched`, `remove_cut` | 3.69 | 2.95 | 6.64 | 17.9% |
| the frame of a rule: `capture_simple_rule` around its body | 2.31 | 4.43 | 6.74 | 18.2% |
| `rule_entity`: its initialized static | 1.61 | 1.79 | 3.40 | 9.2% |
| alternation: `capture_alt`, the choice plans, the FIRST probes | 2.43 | 2.42 | 4.85 | 13.1% |
| the operator chain | - | 2.51 | 2.51 | 6.8% |
| repetition | 1.37 | 1.22 | 2.59 | 7.0% |
| sequence | 0.05 | 0.44 | 0.49 | 1.3% |
| the literal trie | 0.15 | - | 0.15 | 0.4% |
| the input, the skipper, the rest | 0.28 | 0.34 | 0.62 | 1.7% |
| together | 17.43 | 19.65 | 37.08 | |

- **Failure records are 9.1 ms.** Half is `record_lazy` over `leaves.h`'s
  producers, 2.87 ms in the lexer and 1.68 in the parser. Every leaf that
  fails asks `records_failure_at`, and one further than the rule's so far is
  built and kept: a numeral tried on a `.`, `string_literal` on a `[`, the
  element that ends a name or a run of spaces, a token leaf in the parser.
  The rules' own failures are next, `record_capture_input_failure` at 0.60
  and 0.55 ms; and `strlen` on the literals and names that FIRST's failure
  records carry is 0.57 ms in the lexer. The probe of 2026-12-19 put
  diagnostics at 18% of the lexer and 8% of the parser by leaving them out;
  the profile, which counts what is executed and not what a cheaper path
  replaces, reads 32% and 18%.
- **Cut scopes are 6.6 ms, and the grammars have no cut.** yueshi's lexer and
  parser use no `cut`, `commit` or `attempt`, and every alternation,
  repetition and predicate opens a scope all the same:
  `m_cut.push_back(CutRecord{...})` in `init_cut` is 70% of the bucket (2.59
  and 1.99 ms), `cut()`'s scan down to the rule's depth 9%, the rest
  `iteration_matched` and `cut_depth`.
- **The frame of a rule is 6.7 ms.** In the parser, where a rule's body is
  called through `capture_planned_rule_body`, the call and its return are
  1.32 ms, the two `frame.working = {}` 0.70, `merge_failure` 0.40, the
  entry that makes the `LRFrame` 0.23, the exit 0.29, the failure path 0.29
  and `absorb` 0.23. In the lexer, 2.31 ms in all.
- **`rule_entity` is 3.4 ms for a guard.** Each rule evaluation asks for the
  rule's entity, a function-local `static const` whose initialization MSVC
  checks on every call: 0.87 and 1.18 ms on the line of the `static`, the
  rest on the function's entry and exit, for the 346,466 and 330,140
  evaluations of a pass.
- **What recognizes is 10.6 ms**: the alternations 4.85, the repetitions 2.59,
  the operator chain 2.51, the sequences 0.49 and the trie 0.15.

### By rule

The rule nearest to the instruction, so each sample is counted once.

| lexer | share | | parser | share |
|---|---:|---|---|---:|
| `token` | 55.7% | | `or_exp`, the chain's loop | 19.2% |
| `numeral` | 8.4% | | `prefixexp` | 13.6% |
| `name` | 7.4% | | `simple_exp` | 11.9% |
| `ws` | 6.7% | | `stat` | 11.0% |
| `ops` | 6.5% | | `unop_exp` | 8.7% |
| `lexer` | 6.2% | | `pow_exp` | 5.0% |
| `string_short` | 3.6% | | `explist` | 3.8% |
| `linebreak` | 1.7% | | `args_paren`, `primary` | 3.4% |
| | | | `args`, `exp` | 2.5% |
| | | | `stat_assign`, `block` | 1.9%, 1.6% |

`token` is the alternation over the seven kinds of trivia and token, with its
scope and its frame: the work of dispatching is half of the lexer.

### The trie's record pass, the same way

A second sampling, the same tool on `f083b3b`'s headers next to this tree's,
4000 passes each: the lexer's recognition reads 21.80 and 20.49 ms of thread
time a pass (-6.0%), and in it the trie 1.54 and 0.18 ms; every other
category is within 0.15 ms. That is the -4% of `lex` under the single policy
of the first section above. Under that policy the pass records twice for
every evaluation of `ops`, the first failed literal and the one that ends the
pass, and the loop, its closure and the chain around the two were a seventh of
the lexer's recognition.

## Cut-free sparse capture entries (2026-12-22)

The comparison is `2dd7df3` against the cut-free working tree. Both sets of
binaries were built from their recorded sources with MSVC Release. The old
source was checked out separately under `build-perf-msvc/baseline-2dd7df3-src`;
the raw samples and `summary.md` are under `build-perf-msvc/cut-free-pinned`.

### Execution plan and correctness

`capture_reaches_lr` now carries the scope effects of the same reachable
expression graph that selects the sparse executor. A rule back-edge adds no
effect; an unknown leaf or unclassified matcher is unknown. A non-LR entry
with no cut, commit, attempt, recovery or unknown capability selects
`CaptureCutFree`, which removes alternation, predicate and repetition scopes
and all `iteration_matched()` calls at compile time. Every other entry keeps
the tracked protocol.

The first separate graph walk reached `C1202` and the 1000-level MSVC
template limit on the Lua grammar. Sharing the LR walk and making each rule
node a plain template specialization removed the recursive lambda dependency
context. `tok_t` keeps the old LR boundary: a rule reference inside it is
unknown for cut capability rather than another deep graph walk.

`ALL_BUILD` passed and CTest passed 34/34. The focused suite covered direct
and indirect recursion, backtracking over an inner repetition, predicates,
commit/attempt and paged input under both diagnostic policies. A counting
Context observed zero scope/floor operations on the cut-free path and nonzero
scope operations on a committed path. All 351 per-file semantic and diagnostic
fingerprint rows agreed between the two benches (`tree`, `capture`, and
`capture + diag_single`).

### Time

Eight pinned AB/BA rounds of 20 timed iterations on the i5-1340P, logical
processor 0, using `frontend_pinned.ps1`. The corpus same-binary controls were
within 0.4%; the micro `full` control was 0.9%. The three directed controls
were -2.4%, -0.3% and 0.5%, respectively. Calibrations bracketing the corpus
A/B sections were stable; later absolute calibration drift is retained in the
raw summary and is not mixed into these ratios.

| workload | full policy: base -> new ms | change | control | single policy: base -> new ms | change | control |
|---|---:|---:|---:|---:|---:|---:|---:|
| lex/corpus | 101.058 -> 99.153 | -1.9% | 0.1% | 22.308 -> 19.560 | -12.3% | 0.4% |
| parse/corpus | 47.406 -> 46.064 | -2.8% | 0.4% | 33.772 -> 32.320 | -4.3% | 0.0% |
| full/corpus | 150.466 -> 147.437 | -2.0% | 0.3% | 56.991 -> 52.677 | -7.6% | 0.1% |
| lex/micro | 17.659 -> 17.308 | -2.0% | 0.2% | 4.879 -> 4.235 | -13.2% | 0.0% |
| parse/micro | 8.689 -> 8.299 | -4.5% | -0.4% | 6.131 -> 5.713 | -6.8% | 0.0% |
| full/micro | 27.195 -> 26.483 | -2.6% | 0.3% | 11.338 -> 10.245 | -9.6% | 0.9% |

| directed, single | base -> new ms | change | control |
|---|---:|---:|---:|
| lex-scan | 1.495 -> 1.314 | -12.1% | -2.4% |
| expr-dense | 4.207 -> 3.785 | -10.0% | -0.3% |
| stat-dispatch | 7.652 -> 6.975 | -8.8% | 0.5% |

The single corpus `full` improvement is 4.314 ms. This is below the 6.64 ms
sampling attribution above, as expected: that number is an instruction-cost
upper bound from an older binary, not a predicted end-to-end delta. The full
policy retains its expectation-set work, so its end-to-end gain is smaller.

### Memory

Corpus, capture and the single policy, independent allocation and uninstrumented
Windows process measurements:

| measurement | lex | parse | full |
|---|---:|---:|---:|
| allocated bytes | 14,443,217 -> 14,424,929 (-0.1%) | 21,404,699 -> 21,329,315 (-0.4%) | 35,845,244 -> 35,751,572 (-0.3%) |
| allocation calls | 3,219 -> 3,028 (-5.9%) | 69,002 -> 68,698 (-0.4%) | 72,155 -> 71,660 (-0.7%) |
| live peak bytes | 1,176,286 -> 1,176,070 (0.0%) | 1,638,770 -> 1,637,762 (-0.1%) | 2,016,949 -> 2,015,941 (0.0%) |
| retained bytes | 4,434,744 -> 4,434,744 (0.0%) | 4,789,640 -> 4,789,640 (0.0%) | 5,246,033 -> 5,246,033 (0.0%) |
| peak working set bytes | 6,545,408 -> 6,549,504 (0.1%) | 11,972,608 -> 11,984,896 (0.1%) | 8,101,888 -> 8,056,832 (-0.6%) |
| peak private bytes | 3,194,880 -> 3,215,360 (0.6%) | 7,831,552 -> 7,868,416 (0.5%) | 4,349,952 -> 4,046,848 (-7.0%) |

The semantic event counts and AST output are unchanged. This is a time and
allocation-call optimization; it does not reduce AST retained size or the live
high-water mark materially. The private-peak figure is this run's process
sample, while the working-set peaks are effectively unchanged.


## Static rule bodies and entities (2026-12-22)

The first step after cut-free capture reused `constexpr_rule_body_v` in the
capture executor and the ordinary rule entity. A constant body without recovery
uses namespace-scope `inline const` entity storage; a dynamic body or recovery
keeps lazy function-local initialization. Capture's generic body paths now use
`capture_body()` as well. Recovery exceptions therefore remain parse-time
errors. `peglib_test` passed 289 cases and 106,425 assertions, and all 351
semantic/diagnostic fingerprint rows agreed with `648e0b6`.

The comparison used the independently built baseline under
`build-perf-msvc/baseline-648e0b6`, the working-tree binaries saved under
`build-perf-msvc/step1-static`, and `frontend_pinned.ps1` with eight pinned
AB/BA rounds of 20 iterations on logical processor 0. The complete samples are
under `build-perf-msvc/static-pinned`.

| workload | full policy: base -> new ms | change | control | single policy: base -> new ms | change | control |
|---|---:|---:|---:|---:|---:|---:|
| lex/corpus | 114.059 -> 114.842 | +0.7% | -5.5% | 23.471 -> 23.481 | 0.0% | -0.9% |
| parse/corpus | 53.605 -> 53.660 | +0.1% | -4.9% | 39.443 -> 37.488 | -5.0% | 1.1% |
| full/corpus | 171.926 -> 170.824 | -0.6% | -4.1% | 64.700 -> 60.923 | -5.8% | 0.7% |
| lex/micro | 20.626 -> 18.997 | -7.9% | -2.1% | 5.079 -> 4.928 | -3.0% | -2.0% |
| parse/micro | 10.221 -> 9.115 | -10.8% | -2.0% | 6.792 -> 6.416 | -5.5% | -1.0% |
| full/micro | 31.821 -> 29.428 | -7.5% | -2.0% | 11.872 -> 11.846 | -0.2% | -0.2% |

| directed, single | base -> new ms | change | control |
|---|---:|---:|---:|
| lex-scan | 1.414 -> 1.526 | +7.9% | 1.4% |
| expr-dense | 4.234 -> 4.138 | -2.3% | 1.1% |
| stat-dispatch | 7.205 -> 6.688 | -7.2% | -1.1% |

The single corpus `full` result supports keeping the static initialization.
The full-policy corpus difference is within this run's noise. The directed
loads do not all improve: in particular, lex-scan regresses while corpus lex is
unchanged and micro full is effectively unchanged. These are recorded as
workload/layout trade-offs rather than additional speedups. Calibration moved
with machine activity during this run, so its absolute times are not joined to
the quieter cut-free run above.


## Lightweight diagnostic frames (2026-12-22)

`DiagnosticFrame` separates the active failure summary from LR control state.
A non-LR, cut-free rule under full/single pushes only this frame, restores its
quiet boundary and absorbs one working summary. It no longer creates an LR
identity/cut frame or merges working/history. LR/tracked entries retain their
protocol, and full/single expectation GC scans both lightweight working frames
and LR history. The independently saved source was under
`build-perf-msvc/step2-light-src`; binaries compared with the static step are
under `build-perf-msvc/step2-light-bin`.

`peglib_test` passed 289 cases and 106,431 assertions. The new operation-count
checks observe no LR push on a cut-free entry and retain LR pushes on a tracked
entry. All 351 semantic and diagnostic fingerprint rows agreed with the static
step. Eight pinned AB/BA rounds of 20 iterations on logical processor 0 gave:

| workload | full policy: static -> light ms | change | control | single policy: static -> light ms | change | control |
|---|---:|---:|---:|---:|---:|---:|
| lex/corpus | 118.178 -> 113.532 | -3.9% | -0.1% | 23.950 -> 20.847 | -13.0% | 1.6% |
| parse/corpus | 55.069 -> 51.305 | -6.8% | 0.1% | 38.112 -> 35.722 | -6.3% | 0.4% |
| full/corpus | 174.778 -> 170.331 | -2.5% | -0.9% | 62.406 -> 56.640 | -9.2% | 2.5% |
| lex/micro | 19.607 -> 19.252 | -1.8% | -1.8% | 5.108 -> 4.489 | -12.1% | 1.1% |
| parse/micro | 9.755 -> 9.270 | -5.0% | -2.1% | 6.509 -> 6.070 | -6.7% | 1.6% |
| full/micro | 30.396 -> 29.711 | -2.3% | -1.3% | 11.932 -> 10.900 | -8.6% | -2.4% |
| recover/core-recovery | 0.313 -> 0.312 | -0.3% | 0.2% | 0.329 -> 0.349 | +6.1% | 2.0% |

| directed, single | static -> light ms | change | control |
|---|---:|---:|---:|
| lex-scan | 1.557 -> 1.385 | -11.0% | -2.3% |
| expr-dense | 4.705 -> 4.182 | -11.1% | -3.0% |
| stat-dispatch | 7.427 -> 6.883 | -7.3% | 0.3% |

The main single corpus result exceeds its same-binary control. The full-policy
corpus gain is smaller, as expected while complete expectation sets still
dominate. The tiny recovery workload moves in the other direction under single;
its absolute values and control are retained rather than folded into a general
claim. Raw samples and calibrations are under `build-perf-msvc/light-pinned`.


## `diag_none` success paths and diagnostic retry (2026-12-22)

### Implementation and correctness

The final step added the explicit `diag_none` policy, bare non-LR/cut-free rule
execution and `recognize_capture()`. Failure recording, lazy producers, quiet
transitions and summary transfer are compiled out for that policy. The new
recognition entry never folds and never invokes ACT.

yueshi's capture lexer/parser first recognizes with `diag_none`, folding a PEG
success at the original point. A failure or incomplete parse is recognized
again with the requested policy: full restores the complete expectation set,
single restores one expectation. The second pass does not fold. An
`EscapeError` or another action exception from the first fold propagates
without a retry. The independent `parse` bench still calls
`parse_ast_capture` directly and therefore measures the library's one-pass
full/single path; `compile_source` uses the retrying BasicParser. These timing
paths are not added together.

`ALL_BUILD` passed and CTest passed 34/34. `peglib_test` passed 292 cases and
106,491 assertions; `peglib_yueshi_frontend_test` passed 10 cases and 167
assertions. Tests include continuous, paged and tree `diag_none` recognition,
zero lazy-producer/action calls where required, frame counts, recovery's lazy
exception behavior, and exact tree-versus-retry diagnostics for syntax errors,
incomplete input, unterminated strings, invalid characters and `EscapeError`.
All 351 semantic and diagnostic fingerprint rows agreed with `648e0b6`.

### End to end

Eight pinned AB/BA rounds of 20 iterations on logical processor 0, with the
independent `648e0b6` baseline and the final working-tree binaries. Raw data is
under `build-perf-msvc/d1-pinned`.

| workload | full policy: base -> new ms | change | control | single policy: base -> new ms | change | control |
|---|---:|---:|---:|---:|---:|---:|
| lex/corpus | 108.153 -> 8.862 | -91.8% | -0.6% | 20.639 -> 8.884 | -57.0% | -0.4% |
| parse/corpus | 51.137 -> 47.780 | -6.6% | -1.0% | 35.601 -> 32.287 | -9.3% | 0.8% |
| full/corpus | 161.465 -> 32.363 | -80.0% | -0.2% | 57.258 -> 32.540 | -43.2% | 1.0% |
| lex/micro | 18.988 -> 1.788 | -90.6% | 0.8% | 4.462 -> 1.771 | -60.3% | 1.1% |
| parse/micro | 9.109 -> 8.427 | -7.5% | -0.3% | 6.168 -> 5.532 | -10.3% | 0.1% |
| full/micro | 28.640 -> 5.902 | -79.4% | -0.1% | 10.937 -> 5.757 | -47.4% | 0.3% |
| recover/core-recovery | 0.289 -> 0.299 | +3.5% | 5.6% | 0.286 -> 0.305 | +6.8% | 0.7% |

| directed, single | base -> new ms | change | control |
|---|---:|---:|---:|
| lex-scan | 1.379 -> 0.850 | -38.4% | 1.7% |
| expr-dense | 3.967 -> 2.369 | -40.3% | 0.5% |
| stat-dispatch | 6.958 -> 3.912 | -43.8% | 0.6% |

The recovery workload remains on the tree executor and is not a D1 result.
The corpus same-binary controls are within 1.0%. Full and single successful
compiles converge because both now avoid expectation recording until an error
is known to have occurred.

The new no-record recognition columns (read from `phases-corpus.tsv`) show the
library-level increment independently of Token/AST fold:

| sparse recognition | single ms | none ms | change |
|---|---:|---:|---:|
| lexer, no output storage | 13.294 | 4.440 | -66.6% |
| parser, no output storage | 16.447 | 7.799 | -52.6% |

The first 200-iteration error run had double-digit same-binary noise on the
43-byte lexical error, so it was discarded for the decision. The following
table uses 2000 iterations, eight pinned AB/BA rounds and a same-binary control
for each row. Absolute times are compared only within this run.

| error workload | full policy: base -> new ms | change | control | single policy: base -> new ms | change | control |
|---|---:|---:|---:|---:|---:|---:|
| error-syntax | 0.704 -> 0.257 | -63.6% | 2.2% | 0.279 -> 0.233 | -16.5% | 0.0% |
| error-lex | 0.082 -> 0.088 | +8.6% | -4.0% | 0.018 -> 0.029 | +58.3% | 1.8% |

The second recognition is observable on the short lexical error. The larger
syntax error remains faster in both policies because the first pass avoids the
old diagnostic work and the engine's other reductions also apply.

### Memory, single policy

Corpus, independent allocation and uninstrumented Windows process runs:

| measurement | lex | parse | full |
|---|---:|---:|---:|
| allocated bytes | 14,424,929 -> 15,181,817 (+5.2%) | 21,329,315 -> 21,329,315 (0.0%) | 35,751,572 -> 37,265,348 (+4.2%) |
| allocation calls | 3,028 -> 3,292 (+8.7%) | 68,698 -> 68,698 (0.0%) | 71,660 -> 72,188 (+0.7%) |
| live peak bytes | 1,176,070 -> 1,199,006 (+2.0%) | 1,637,762 -> 1,637,762 (0.0%) | 2,015,941 -> 2,038,877 (+1.1%) |
| retained bytes | 4,434,744 -> 4,434,744 (0.0%) | 4,789,640 -> 4,789,640 (0.0%) | 5,246,033 -> 5,246,033 (0.0%) |
| peak working set bytes | 6,287,360 -> 6,516,736 (+3.6%) | 11,792,384 -> 11,780,096 (-0.1%) | 7,794,688 -> 7,651,328 (-1.8%) |
| peak private bytes | 3,203,072 -> 3,293,184 (+2.8%) | 7,974,912 -> 7,987,200 (+0.2%) | 4,079,616 -> 4,378,624 (+7.3%) |

The lex increment is exactly 22,936 bytes and eight allocation calls per file;
the full increment is exactly twice that, 45,872 bytes and 16 calls. The live
peak also increases by 22,936 bytes in lex and full. This is the fixed cost of
the additional fast Context per stage, not AST or diagnostic-set growth. Lazy
initialization of Context-owned default containers is the next candidate for
this cost.

### Memory, full policy

The separate full-policy corpus runs are in `memory-full-corpus-{base,new}.tsv`.

| measurement | lex | parse | full |
|---|---:|---:|---:|
| allocated bytes | 36,016,384 -> 15,182,345 (-57.9%) | 24,779,062 -> 24,658,698 (-0.5%) | 60,792,774 -> 37,266,404 (-38.7%) |
| allocation calls | 46,183 -> 3,325 (-92.8%) | 82,477 -> 81,280 (-1.5%) | 128,594 -> 72,254 (-43.8%) |
| live peak bytes | 1,616,949 -> 1,199,022 (-25.8%) | 1,706,041 -> 1,704,889 (-0.1%) | 2,084,220 -> 2,038,893 (-2.2%) |
| retained bytes | 4,434,744 -> 4,434,744 (0.0%) | 4,789,640 -> 4,789,640 (0.0%) | 5,246,033 -> 5,246,033 (0.0%) |
| peak working set bytes | 7,090,176 -> 6,500,352 (-8.3%) | 11,669,504 -> 11,730,944 (+0.5%) | 8,036,352 -> 7,729,152 (-3.8%) |
| peak private bytes | 3,964,928 -> 3,280,896 (-17.3%) | 7,839,744 -> 7,925,760 (+1.1%) | 4,259,840 -> 4,096,000 (-3.9%) |

Avoiding full expectation construction outweighs the fast Context's fixed
allocation. Retained Token/AST size is unchanged in both policies.

### Memory, error workloads

The single and full all-suite runs also sampled the two error inputs. Retained
bytes are unchanged in every row.

| policy / workload | allocated bytes | allocation calls | live peak bytes |
|---|---:|---:|---:|
| single, error-syntax | 248,415 -> 368,606 (+48.4%) | 531 -> 563 (+6.0%) | 160,286 -> 183,222 (+14.3%) |
| single, error-lex | 67,623 -> 130,053 (+92.3%) | 63 -> 85 (+34.9%) | 35,713 -> 58,689 (+64.3%) |
| full, error-syntax | 420,396 -> 380,604 (-9.5%) | 977 -> 602 (-38.4%) | 207,751 -> 192,205 (-7.5%) |
| full, error-lex | 253,213 -> 312,499 (+23.4%) | 636 -> 622 (-2.2%) | 115,862 -> 137,838 (+19.0%) |

These figures are the memory counterpart of the retry trade-off: successful
single/full compiles and full-policy allocation improve substantially, while
short lexical failures pay for two Contexts and two recognition passes.


## Separated lists, rule loops and regular scanning (2026-12-22)

### Implementation and correctness

This stage added three static capture plans without changing RULE or ACT:

- `SeparatedListPlan` handles `x >> *(sep >> x)` and `x >> +(sep >> x)` for
  cut-free sparse inputs when the item types coincide, the separator has no
  value and its FIRST is known and non-null. FIRST only rejects an iteration;
  the original separator performs the consuming test. The fold shares
  `SeparatedListShape`, reserves one extra tail slot and lets `list_of` reuse
  that buffer for the first element.
- `RuleLoopPlan` repeats a constant, choice-planned bound rule. Ordinary rules
  and loop iterations share `capture_cut_free_rule_body()` and
  `capture_rule_plan()`. Full/single retain their diagnostic frames and rule
  events; none stays bare.
- `RegularScanPlan` scans a constant void character rule body only on
  contiguous one-byte input without a skipper, in cut-free sparse `diag_none`.
  It preserves ordered choice, greedy repetition, zero-width termination and
  literal rollback. Predicates consume through their actual functor. Full,
  single, paged, dynamic and unsupported expressions use the generic path.

`ALL_BUILD` and CTest 34/34 passed. The core had 294 cases and 107,216
assertions; the frontend had 10 cases and 167 assertions, and the compatibility
and corpus suite had 81 cases and 1,884 assertions. The two new directed loads,
`list-dense` and `numeral-dense`, bring the complete tree/capture/single
fingerprint matrix to 369 rows, all agreeing with the baseline. Directed static
assertions cover plan selection, the separated fold, values, consumption,
full/single diagnostics and the paged fallback.

The independent baseline source was `3030f70` with only the new workload
definitions added, under `build-perf-msvc/static-loops-base-src`. Its executables
were built separately in `static-loops-base-build`. The complete pinned run is
under `build-perf-msvc/static-loops-pinned`.

### Time

Eight pinned AB/BA rounds of 20 iterations on logical processor 0:

| workload | full policy: base -> new ms | change | control | single policy: base -> new ms | change | control |
|---|---:|---:|---:|---:|---:|---:|
| lex/corpus | 8.712 -> 8.248 | -5.3% | -1.9% | 8.707 -> 8.243 | -5.3% | +0.6% |
| parse/corpus | 45.222 -> 44.819 | -0.9% | -3.5% | 30.035 -> 29.637 | -1.3% | +0.1% |
| full/corpus | 30.856 -> 29.782 | -3.5% | -3.0% | 30.684 -> 29.885 | -2.6% | +1.3% |
| lex/micro | 3.031 -> 2.947 | -2.8% | -1.0% | 3.039 -> 2.918 | -4.0% | -0.6% |
| parse/micro | 13.719 -> 13.363 | -2.6% | -1.1% | 8.666 -> 8.826 | +1.8% | -4.5% |
| full/micro | 9.306 -> 9.117 | -2.0% | -2.0% | 9.185 -> 9.076 | -1.2% | -6.1% |

| directed, single | base -> new ms | change | control |
|---|---:|---:|---:|
| lex-scan | 0.943 -> 0.929 | -1.5% | +2.6% |
| expr-dense | 2.293 -> 2.274 | -0.8% | -4.1% |
| stat-dispatch | 4.076 -> 3.829 | -6.1% | -0.9% |
| list-dense | 3.334 -> 3.344 | +0.3% | -0.5% |
| numeral-dense | 1.159 -> 1.057 | -8.8% | +2.2% |

The lex improvement is visible in both policies and exceeds its controls, as
does the numeral-directed gain. The single corpus full change is small but
exceeds its control. The full-policy corpus full change is approximately the
same as its control and is therefore not independent evidence of a speedup.
Micro parse/full controls are too large for a general micro claim. In
particular, the separated-list workload is time-neutral; it is retained for its
deterministic allocation reduction below, not for a claimed throughput gain.

The new corpus phases report 3.899 ms of lexer recognition with no output
storage under none, 7.263 ms for the corresponding parser column, and 12.867 ms
for AST event fold. Corpus and micro algorithm counters, including final event
counts and event kinds, are identical to the baseline. These plans remove
execution protocol rather than semantic events.

### Memory

Independent allocation-instrumented processes used the same `--capture`
configuration. Retained bytes and live peaks are measured separately from
process working-set/private peaks.

| policy / workload | allocated bytes | allocation calls | live peak bytes | retained bytes |
|---|---:|---:|---:|---:|
| single, list-dense | 4,657,964 -> 4,593,452 (-64,512) | 1,721 -> 1,657 (-64) | 2,873,225 -> 2,873,225 | 661,686 -> 661,686 |
| single, corpus full | 37,265,348 -> 37,172,692 (-92,656) | 72,188 -> 68,479 (-3,709) | 2,038,877 -> 2,038,877 | 5,246,033 -> 5,246,033 |
| full, corpus full | 37,266,404 -> 37,173,748 (-92,656) | 72,254 -> 68,545 (-3,709) | 2,038,893 -> 2,038,893 | 5,246,033 -> 5,246,033 |

The list-dense reduction is exactly 64 calls and 64 x 1,008 bytes, corresponding
to the parameter and expression lists in the 32 generated functions. Its AST
list capacity remains 304,128 bytes and its AST node count remains 7,458.
`numeral-dense` is unchanged at 1,774,347 allocated bytes, 2,009 calls,
977,566 live-peak bytes and 217,526 retained bytes. Process peak samples vary
independently and are not attributed to these plans.

The separated-list work is therefore an allocation optimization with neutral
directed time. Further expansion of that shape or compression of individual
events is not justified by this run. The none-only regular scanner and the rule
loop are the lexer-side changes; this combined comparison does not isolate their
individual time contributions. Parser execution and AST fold remain the larger
corpus costs.


## Capture-only static ACT continuation

Baseline source is `18984d4`, archived independently under
`build-perf-msvc/fold-continuation-base-src` and built in
`build-perf-msvc/fold-continuation-base-build`. The new build is
`build-perf-msvc` using MSVC Release and the Visual Studio 18 2026 generator.

Only capture event fold changes. A rule with an ACT whose body is a sequence
and has a tuple result now folds values one at a time into stack locals and
invokes ACT directly. Earlier values are referenced by downstream lambdas until
the call, so move-only values are moved only at that call. `SeparatedListFold`
directly produces first/rest and still reserves `count + 1` tail elements. Other
tuple sources, operator `rule_event_plan`, chain/LR paths and tree fold retain
their previous implementation. Repetition result types remain `std::vector`,
and no RULE/ACT signature, AST layout or event count changes.

### Correctness

`ALL_BUILD` and `yueshi_frontend_memory` completed in MSVC Release. CTest passed
34/34. The core suite has 297 cases and 107,488 assertions, the frontend suite
10 cases and 167 assertions, and the compatibility/corpus suite 81 cases and
1,884 assertions. All 369 semantic and diagnostic fingerprint rows match
between tree, capture and capture + single.

The new tests cover three producing values with move-only results, exact values
and argument order, three moves into the direct capture ACT, full/single/none
policies, tree parity, retained values during later folds, all objects destroyed
after success and exceptions, Context reuse after second/third child exceptions
and parent-ACT exceptions, and an ACT that only throws (MSVC C4702 under `/WX`).
Separated-list first/rest and results are checked in all three policies.

### End-to-end time

Eight fixed-core AB/BA rounds of 20 iterations on logical processor 0. The
controls compare the new binary with itself. Absolute medians are in
`build-perf-msvc/fold-continuation-pinned/summary.md`.

| workload | full policy: base -> new ms | change | control | single policy: base -> new ms | change | control |
|---|---:|---:|---:|---:|---:|---:|
| lex/corpus | 8.066 -> 8.026 | -0.5% | -1.4% | 8.561 -> 8.502 | -0.7% | +0.5% |
| parse/corpus | 43.386 -> 43.385 | 0.0% | -0.8% | 30.591 -> 30.872 | +0.9% | +1.2% |
| full/corpus | 28.811 -> 28.631 | -0.6% | -1.6% | 30.637 -> 30.627 | 0.0% | +0.7% |
| lex/micro | 2.782 -> 2.833 | +1.8% | -1.6% | 3.037 -> 2.988 | -1.6% | -1.4% |
| parse/micro | 12.677 -> 12.926 | +2.0% | +0.1% | 8.968 -> 8.909 | -0.7% | -2.1% |
| full/micro | 8.648 -> 8.740 | +1.1% | -2.4% | 9.304 -> 9.190 | -1.2% | -0.9% |

The directed single-policy results are mixed and do not independently support
an end-to-end speedup:

| workload | base -> new ms | change | control |
|---|---:|---:|---:|
| lex-scan | 0.743 -> 0.745 | +0.3% | -1.3% |
| expr-dense | 2.273 -> 2.203 | -3.1% | +4.9% |
| stat-dispatch | 3.465 -> 3.402 | -1.8% | +2.7% |
| list-dense | 3.251 -> 3.206 | -1.4% | 0.0% |
| numeral-dense | 1.030 -> 1.050 | +1.9% | +0.3% |

### Fold phases

Because the standard pinned script runs phases only for the new binary, a
separate script paired baseline and new `yueshi_frontend_phases` runs in AB/BA
order. It used seven runs and five corpus iterations, pinned to processor 0.
The control then ran the new binary against itself with the same protocol.

| series / phase | baseline median ms | new median ms | change |
|---|---:|---:|---:|
| A/B, `ast_event_fold` | 11.701 | 11.409 | -2.50% |
| control, `ast_event_fold` | 11.412 | 11.488 | +0.67% |
| A/B, `parse_events` | 31.812 | 32.036 | +0.70% |
| control, `parse_events` | 32.057 | 32.250 | +0.60% |

The fold reduction exceeds its same-binary control, while parser recognition
moves with its control. This meets the plan's retention gate even though
end-to-end corpus medians are unchanged within noise. It removes about 0.292 ms
from this fold phase; the change is not described as a corpus full speedup.

### Memory

Allocation and retained values are measured in independent processes. None of
these metrics changes:

- single corpus full: 37,172,692 allocated bytes, 68,479 calls,
  2,038,877 live-peak bytes and 5,246,033 retained bytes on both sides.
- full-policy corpus full: 37,173,748 allocated bytes, 68,545 calls,
  2,038,893 live-peak bytes and 5,246,033 retained bytes on both sides.
- `list-dense` full: 4,593,452 allocated bytes, 1,657 calls,
  2,873,225 live-peak bytes and 661,686 retained bytes on both sides.
- corpus `ast_list_capacity_bytes` remains 786,724, `ast_payload_capacity_bytes`
  3,749,240, AST nodes 85,753; `list-dense` list capacity remains 304,128 and
  payload capacity 246,688. Process working-set/private samples vary and are not
  attributed to this change.

Raw results are under `build-perf-msvc/fold-continuation-pinned`,
`build-perf-msvc/fold-continuation-extra` and
`build-perf-msvc/fold-continuation-control`.

The result supports keeping the narrow continuation change, but does not justify
extending it mechanically to tree fold, operator chains or all carriers. Tuple
materialization is only a small share of fold cost; later work should target list
and value construction or semantic work done by ACT itself.


## Direct separated-list fold and semantic container reuse

The baseline is the preceding capture-only continuation working tree. Its
executables were saved in `build-perf-msvc/list-fold-base-bin` before this
experiment. The new executables are in `build-perf-msvc/test/Release`.

A rule body of the form `x >> *(separator >> x)` or
`x >> +(separator >> x)`, with a void separator, now has two valid ACT forms:
the existing `(first, rest)` arguments or one `std::vector<T>` containing all
elements. The legacy form wins when both are callable. Tree and capture fold
implement both forms. The direct form folds the first value into a local,
reads the repetition count, reserves `count + 1` once, moves the first value,
and appends the remaining values. It creates neither a separate rest vector
nor a head insertion. No event, recognition plan or grammar change is needed.

Yueshi uses the direct form for `explist` and `namelist`; `fieldlist` retains
the old form because its body has an additional trailing separator. Actions
for function parameters, if branches, generic-for names, local declarations,
function names and assignment targets reserve their known final counts. The
block action moves its input `stats` buffer into the final AST and compacts it
in place. Operator-chain fold invokes ACT directly with its existing first
and rest locals instead of constructing a two-element tuple for `std::apply`.
There is no new list type, builder, event pre-scan or recognition-time ACT.

### Correctness

MSVC Release `ALL_BUILD` and CTest 34/34 passed. The core suite has 299 cases
and 107,645 assertions, the frontend suite 10 cases and 173 assertions, and
the compatibility/corpus suite 81 cases and 1,884 assertions. All 369 semantic
and diagnostic fingerprint rows agree across tree, capture and capture plus
single. Tests cover direct-list exact capacity, move-only values, post-order,
all three diagnostic policies, parent-action exceptions, destruction and
Context reuse. Existing first/rest cases remain as regression coverage.

### End-to-end time

Eight fixed-core AB/BA rounds of 20 iterations on logical processor 0. The
controls compare the new binary with itself. Raw samples and the complete
report are in `build-perf-msvc/list-fold-pinned`.

| workload | full policy: base -> new ms | change | control | single policy: base -> new ms | change | control |
|---|---:|---:|---:|---:|---:|---:|
| lex/corpus | 7.859 -> 8.130 | +3.5% | -0.2% | 7.995 -> 7.937 | -0.7% | -0.5% |
| parse/corpus | 42.754 -> 41.930 | -1.9% | +0.8% | 28.382 -> 27.027 | -4.8% | +0.8% |
| full/corpus | 28.071 -> 27.702 | -1.3% | -1.0% | 28.166 -> 27.555 | -2.2% | +0.7% |
| lex/micro | 2.763 -> 2.780 | +0.6% | +0.4% | 2.762 -> 2.773 | +0.4% | -0.1% |
| parse/micro | 12.831 -> 12.308 | -4.1% | -0.4% | 8.189 -> 7.873 | -3.9% | +1.0% |
| full/micro | 8.592 -> 8.396 | -2.3% | -1.8% | 8.433 -> 8.291 | -1.7% | +0.9% |

The single-policy corpus and micro improvements exceed their controls. The
full-policy corpus `full` change is close to its control and is not claimed as
an independently established improvement. Lexer time is unchanged by the
implementation; its movement is not attributed to this work.

A supplemental directed run used 16 AB/BA rounds of 100 iterations, with a
new-binary control. It gave `stat-dispatch` 2.978 -> 3.043 ms (+2.18%) with a
-4.50% control, so the smaller first-run regression is not stable evidence of
a slowdown. `list-dense` was 3.126 -> 3.097 ms (-0.94%) with a +1.01%
control. These directed results are under `build-perf-msvc/list-fold-extra`.

### Fold phases

Seven paired phase runs, five corpus iterations each, pinned to processor 0:

| series / phase | baseline median ms | new median ms | change |
|---|---:|---:|---:|
| A/B, `ast_event_fold` | 11.522 | 10.107 | -12.28% |
| control, `ast_event_fold` | 10.151 | 10.097 | -0.53% |
| A/B, `parse_events` | 32.101 | 32.317 | +0.67% |
| control, `parse_events` | 32.299 | 33.274 | +3.02% |

The fold improvement is the source of the measured gain. Recognition events
and their counts are unchanged, and parser recognition does not regress
relative to its control.

### Allocation and retained memory

The independent allocation measurements show the same deltas for the single
and full diagnostic strategies:

| measurement | single baseline -> new | full baseline -> new |
|---|---:|---:|
| corpus allocated bytes | 37,172,692 -> 36,596,407 | 37,173,748 -> 36,597,463 |
| corpus allocation calls | 68,479 -> 61,789 | 68,545 -> 61,855 |
| corpus live-peak bytes | 2,038,877 -> 2,019,950 | 2,038,893 -> 2,019,966 |
| corpus retained bytes | 5,246,033 -> 5,225,798 | 5,246,033 -> 5,225,798 |

This is a reduction of 576,285 allocated bytes (-1.6%), 6,690 allocation
calls (-9.8% in the single-policy row), 18,927 live-peak bytes and 20,235
retained bytes. Process working-set and private-commit samples vary and are
not attributed to the change.

For `list-dense`, allocated bytes fell 4,593,452 -> 4,307,308 (-6.2%),
allocation calls 1,657 -> 1,293 (-22.0%), live peak 2,873,225 -> 2,834,825
and retained bytes 661,686 -> 622,806 (-5.9%).

### List ownership accounting

`AstDocument::memory_usage()` and the frontend ownership report now expose
list element size, capacity, unused capacity, list count and non-empty block
count. The previous `list_bytes` aggregate capacity remains available. Vector
headers embedded in AST payloads are not counted again as allocator block
overhead; allocator metadata remains a concern of the independent allocation
instrumentation.

Corpus ownership now reports:

- list element size: 754,743 bytes;
- list capacity: 766,567 bytes, down from 786,724;
- unused capacity: 11,824 bytes, about 1.5% of capacity;
- 26,337 lists and 22,866 non-empty list storage blocks;
- 85,753 AST nodes and 5,225,798 retained bytes.

`list-dense` reports element size and capacity both equal to 265,248 bytes,
zero unused capacity, 290 lists and 257 non-empty blocks. Its previous list
capacity was 304,128 bytes. Raw ownership and full-policy allocation rows are
in `build-perf-msvc/list-fold-ownership`.

The measured waste does not justify a general AstList or arena-list
migration. Direct construction and reuse have removed the target temporary
allocations and the directed workload's excess capacity. Further recognition
and semantic-construction fusion requires an explicit pure-action contract
to preserve backtracking, post-order and exception behavior. Operator-chain
rest reservation needs its own cost evidence before adding a count or a
pre-scan; it does not follow from the separated-list result.
