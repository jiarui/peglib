# Changelog

All notable changes to peglib will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

Earlier unreleased entries (pre-R3 experiments and superseded R0/R1/R2 drafts) are archived in [docs/archive/CHANGELOG-history.md](docs/archive/CHANGELOG-history.md).
Only net changes relative to `main` (`a155efd`) are listed below.

## [Unreleased]

This is a deliberate source-incompatible rewrite: `RecognitionTable` is the sole engine, `RULE` bodies are pure PEG expressions, and semantics run afterwards via
external `SemanticActions`. Normative contract: [docs/DESIGN.md](docs/DESIGN.md);
usage and canonical build/test commands: [README.md](README.md).

### Removed (breaking)

- **Old engines and entry points**: `ACT`, grammar-wide `NodeType`, `TreeNode` and
  `parse_tree` / `parse_ast*` / `parse_direct` / `recognize_direct` / `parse_with` /
  `parse_table` / `parse_semantic_capture` / `recognize_*_capture` / `parse_string`
  and old free `parse_*`; R2 bridges `recognition_grammar`, `recognition_leaves`,
  `peg::parse_recognition` and `ParseResult::action_context()`.
- **Implicit whitespace and error recovery**: `PEG_SKIPPER` / `lexeme` / `Skip` /
  `SkipMode` / `EntryFlags::skip` / `EntryView::skipped()` and `PEG_RECOVER` /
  `RecoverSpec` / `recover_*` / `Context::take_diagnostics` recovery queues.
- **Fold and transaction experiments**: `transaction` / `SemanticTransaction` /
  `UndoJournal` / `AstUndo` (including yueshi's `AstUndoBackend`), `ConsumingFold`,
  `VerboseContext`, `Context::memo_limit` / `memo_count`.
- **Headers and symbols**: the seven headers `peglib/{core,capture,capture_fold,
  direct,fold,semantic_fold,transaction}.h`, plus unused compatibility wrapper
  `include/peglib/input.h` and unused `peg::SourceRange` (`SourceLocation` and
  `SourceMap` remain). Also removed zero-byte `yueshi/include/utils.h` and
  `yueshi/include/yueshi.h` and the unused fixture directory
  `yueshi/test/corpus/m3.5/`.
- **yueshi old compatibility APIs**: `ParserMode`, `LexerMode`, the
  `parser_tree_*.cpp`/`parser_capture_*.cpp`/`parser_executor.h` files and R2
  `recognition_actions.h`/`fold_*_custom` bridge; owning-string `Token` (`SmallText`,
  `TokenInfo`, `operator<<`, `operator==`), `BasicTokenizer::tokenize()`,
  `BasicParser(std::vector<Token>)`, `TokenText`, `str2tkid`,
  `BasicParser::set_source`, and benchmark-only `AstDocument::memory_usage()` /
  `AstMemoryUsage`.
- **Benchmarks and stage scaffolding**: all pre-R3 benchmark drivers, helper headers
  and shell/PowerShell benchmark scripts; legacy engine/transaction/skipper/recovery
  test files and their `compile_fail` cases. Removed all 12
  `peglib_recognition_r*_probe_*` CMake `ALL` targets, R0/R1 stage probe sources, and
  `recognition_r{0,1,2}_scale.ps1`.
- **Duplicate tests**: `peglib_yueshi_compat_test` (recompiled and re-ran the same
  81 cases as yueshi's own lexer/parser/corpus targets) and the peglib-side
  `peglib_yueshi_frontend_test` target are gone; tests run once under their owner.

### Changed (breaking)

- **Grammar and entry points**: single-parameter `PEG_GRAMMAR(Name)` (or
  `struct Name : peg::grammar<Name>`), only four user macros (`PEG_GRAMMAR`, `RULE`
  with optional type seed anchor `RULE(name, T)`, `PEG_START`, `PEG_LABEL`). `G` has
  exactly 4 `parse` overloads (`(ctx)`, `(rule, ctx)` returning move-only
  `ParseResult<G, Tag, Ctx>`; `(ctx, actions)`, `(rule, ctx, actions)` returning
  `std::optional<R>` or `bool` for `R = void` from direct working-table reduction
  without seal) and 2 `G::recognize` overloads (Drop-body packrat, returns `bool`).
  `ParseResult` exposes `explicit operator bool()`, `root()`, `view()`, `table()`,
  `reduce(actions)` (returns `R`, throws `std::logic_error` on failed result). Entry
  errors use fixed function-body `static_assert` messages (`docs/DESIGN.md` §6).
- **SemanticActions**:
  - Typed Actions use only `actions.reducer(Tag{})(peg::Span, args...)` with
    `BranchCallMode` (`reduce`, flat-vector `separated_list`, `transparent_one`,
    `transparent_zero`, `invalid`) and static result seeds (`Reducer::result_type`
    or a single non-template explicit non-`auto` `operator()`), plus
    `ResultOnlyReducer<R>`. No `Actions::result_type<Tag>` hint or dual call form.
  - Fixed-`value_type` Actions implement `value_type` and statically dispatched
    member template hooks (`enter`/`reduce`/`reduce_custom`/`leaf`/`make_list`/
    `make_optional`/chain hooks) over `ReductionArena<V>` and a shared `EntryCursor`.
  - `TypedRuleFor` now verifies **every reachable rule, including anchors**:
    anchored rules verify each branch's runtime expression against `R`
    (`branch_reduces_to_r`: `static_cast<R>` / `R{}` validity); non-`void` seed and Map
    rules keep exact `AllBranchesMatch` too; `void` seeds discard results.
    `reduce_branch` isolates `invalid` mode so misuse gives one clear static_assert.
- **Diagnostics**: `Context<CharT, UserData, Diag>` (`diag_full`/`diag_single`/
  `diag_none`) works on all six entries; `PEG_LABEL` and one-shot `take_error()` give
  furthest-failure expectations. `diag_full`/`diag_single` use plain ordered
  alternation so furthest-failure sets match sequential PEG; `diag_none` uses
  `FIRST` tables, `RecChoicePlan` and `RecPrefixPlan`.
- **yueshi production**: `LuaLexer`/`LuaParser` are pure grammars with external
  `BasicLuaLexerActions` / `BasicLuaAstActions` (`lex_actions.h`, `parser_actions.h`)
  and direct `BytecodeBackend` fixed-`value_type` hooks (10 `reduce_custom` rules).
  One lexer entry `tokenize_stream()` producing `TokenStream`; one parser entry
  `BasicParser(TokenStream)::parse()`. `BasicParser` takes source text from
  `m_stream.store().source` and records `m_last_failed` per `parse()`.
- **yueshi syntax diagnostics**: `BasicParser::take_errors()` and `compile_bytecode`
  failures share `collect_parser_syntax_errors` (reports `take_error()` at furthest
  failure with no `position() > consumed` filter). Lexical failures report the
  lexer error once; neither `compile_source` nor `compile_bytecode` runs the parser
  on a `-1`-sentinel token stream after a lex stall.
- **CMake and CI**:
  - `peglib` / `peglib::peglib` are pure header-only `INTERFACE` targets.
    `PEGLIB_BUILD_TESTS` and `PEGLIB_BUILD_YUESHI` default ON at top level and OFF
    for subproject consumers; root `enable_testing()` runs only at top level when
    tests are enabled. `PEGLIB_BUILD_LUA_EXAMPLES` defaults to top-level-only.
  - `yueshi_frontend` (renamed from `peglib_yueshi_frontend` and moved into
    `yueshi/CMakeLists.txt`) and all yueshi targets exist only under
    `PEGLIB_BUILD_YUESHI=ON`. `yueshi_frontend` links `peglib_test_warnings`
    privately itself, so `PEGLIB_BUILD_TESTS=OFF` no longer drops its `/utf-8` or
    `/W4 /WX` flags. `peglib_test_warnings` is defined unconditionally at root
    scope (internal only, never linked into public `peglib`), and the yueshi
    targets covering the formerly duplicated TUs link it directly.
  - `YUESHI_BUILD_TESTS` is defined at root with default `${PEGLIB_BUILD_TESTS}` and
    applies only when `PEGLIB_BUILD_YUESHI=ON`. `PEGLIB_BUILD_BENCHMARKS` stays an
    OFF placeholder with no targets for R4; `third_party/lua-5.4.8` is kept in-tree
    for R4's official-reference benchmark. Removed the empty
    `if(CMAKE_EXPORT_COMPILE_COMMANDS)` and global `*.cmake` ignore rule.
  - `PEGLIB_ENABLE_CLANG_TIDY` is GNU/Clang-only (clear configure-time error on
    MSVC `cl`) and creates `EXCLUDE_FROM_ALL` `peglib_tidy_check` built explicitly.
  - `ci.yml` passes `PEGLIB_BUILD_YUESHI=ON` explicitly on all build/sanitizer jobs,
    omits `-DCMAKE_BUILD_TYPE` on Windows multi-config (no `unused-cli` CMake
    warning), and drops the stale POSIX-only comment. `quality.yml` builds
    `--target peglib_tidy_check` for tidy.
- **CTest shape and locks**: full top-level CTest has **64 tests** — 43 doctest
  executables (7 peglib + 36 yueshi, including `yueshi_lua_frontend_test`), 18
  `compile_fail` cases, and 3 CMake checks. Those 18 plus
  `peglib_warnings_are_errors` use `RESOURCE_LOCK peglib_build_tree` instead of
  `RUN_SERIAL` (mutually exclusive builds, non-blocking to other tests at `-j`).

### Added

- **Core and LR**: 28-byte `RecognitionEntry` holding both memo key and answer
  (checked 32-bit offsets via `checked_u32` → `std::length_error`), 16-byte
  `BodyItem` with group/control headers and body-relative ranges, `MemoBuckets`
  of `EntryRef` chains, Mark/rewind that preserves published entries, cut/floor
  amortized sweep and `FileSource::release_before` clamped by LR head starts;
  versioned Warth LR (direct/indirect/mutual) with immutable versions, unlinked
  candidates, `MemoBuckets::replace` slot swap, lazy sibling thresholds with
  survivor round re-stamping, and non-recursive `seal` keeping only `status_mask`
  and dropping packrat working state. Includes `EntryCursor`/`RecognitionView`
  read-only views over tables and sealed results.
- **Tests**: table/memo/cursor, plan, core, LR (`recognition_lr_test.cpp`),
  typed/fixed reduction (`recognition_reduce_test.cpp`, `recognition_value_test.cpp`),
  and yueshi sealed-table AST/bytecode consumer tests (`yueshi/test/recognition_test.cpp`);
  new anchor/transparent static/runtime consistency checks and 4 added
  `compile_fail` cases (18 total: 14 matching 6 fixed `peglib:` messages, 4 matching
  distinctive native identifiers `a_tag`/`missing_rule`/`start_handle_missing`/
  `label_handle_missing`). Added exact syntax-error line/`near` pins, single
  lexical error checks, and repeated-parse drain tests.
- **Scripts**: unified `test/perf/compile_scale.ps1` (MSVC direct `cl`, no
  `/bigobj`, parameterized samples/output, explicit mode records) for
  `test/perf/compile_scale_probe.cpp` (`COMPILE_SCALE_PROBE_MODE` 1..5: typed,
  value_type, reuse, anchored DAG, unanchored DAG) and
  `test/perf/compile_scale_yueshi_probe.cpp`; `test/perf/compile_time.cmake` stays
  a cross-platform CMake compile-timing script.
- **Docs**: single normative `docs/DESIGN.md`, concise root `README.md` / `TODO.md`,
  `yueshi/README.md` and `yueshi/TODO.md` for current state; yueshi ISA moved to
  `yueshi/docs/BYTECODE_ISA.md`; historical records indexed in
  `docs/archive/README.md`.

### Fixed

- **LR unwind and candidate hygiene**: unwind clears `lr_seed`/`lr_reentered`
  without re-stamping unfinished `best` rounds (partial answers lazily evicted,
  local catches keep `invariants_hold()` true); non-growing candidates skip
  `succeed` and write no dead body.
- **Cursor/arena hygiene**: `EntryCursor::Scope` reuses one cursor stack vector
  while preserving per-hook logical `depth() == 1` and bounded `leave()`;
  `advance_to` avoids `nullptr + 0` on empty bodies; `clear()` names full-table
  reset; `rec_reset_summaries()` clears report fields too; Debug `chain_step`
  unreachable return (`C4702`), `noexcept` allocation on `clear()`, and doctest
  `C5285` warnings are fixed. `BasicParser` guards `user().doc` on all exits and
  resets `m_consumed` and report state on exceptions.
- **Typed anchor false positives**: anchors with non-convertible bodies previously
  passed `TypedRuleFor` and then failed inside `TypedTransparentOneCall` with
  `C2440` instead of `"peglib: Actions cannot reduce this rule"`; `parse` and
  `ParseResult::reduce` now fail with that fixed message, and non-default-constructible
  `transparent_zero` targets fail cleanly at `TypedRuleFor`.
- **yueshi dropped/mislocated syntax errors**: `position() > consumed` filtering
  discarded furthest-failure diagnostics on failed parses (e.g. `")"`, `"return )"`
  produced **empty** error lists) while weak tests (`!ast || !errs.empty()`, or
  comparing two equally empty error lists) passed. Shared helper + independent
  pins fix this, remove `near ''` lexical cascades, and eliminate empty `m_source`
  misformatting on the removed compatibility constructor.

### Migration from pre-R3

| Pre-R3 API / feature | Current replacement |
|---|---|
| `PEG_GRAMMAR(Name, Node)` / `ACT(name)` | `PEG_GRAMMAR(Name)` (or `peg::grammar<Name>`) + external `Actions` (`reducer(Tag{})` or fixed `value_type` hooks) |
| `parse_tree` / `parse_ast*` / `parse_ast_capture` | `auto p = G::parse(ctx)` (or `G::parse(rule, ctx)`), then `p.reduce(actions)` |
| `parse_direct` / `recognize_direct` | `G::parse(ctx, actions)` (shortcut) or `G::recognize(ctx)` (Drop recognition) |
| `parse_table` / `parse_with` / `parse_semantic_capture` / `recognize_*_capture` | The 4 `G::parse` + 2 `G::recognize` overloads on `peg::grammar` |
| `peg::parse_recognition` / `recognition_grammar` (R2 bridge) | Inherit `peg::grammar<Name>` directly; call `G::parse` / `G::recognize` |
| `PEG_GRAMMAR` `NodeType` / grammar-bound context | `Context<CharT, UserData, Diag>` independent of `G`; `tok()` uses `Ctx::value_type` |
| `PEG_SKIPPER` / `lexeme` | Explicit `ws` rules in the grammar |
| `PEG_RECOVER` / `recover_*` / `take_diagnostics` | Not built in: `PEG_LABEL` + `take_error()` plus application-level retry if needed |
| Throwing parser helpers / `parse_string` | Non-throwing `G::parse`/`G::recognize`; throw/catch `peg::ParseError` yourself if needed |
| `core.h` / `capture.h` / `fold.h` / `direct.h` / `semantic_fold.h` | `<peglib.h>` (or `<peglib/parse.h>` for grammar, entries and `Context` without file helpers) |
| `peglib/input.h` | `<peglib/file.h>` (paged files, `from_file`, SourceMap bridge) or `<peglib.h>` |
| `transaction.h`, `transaction`, `AstUndo` | Removed; keep rollback/undo in application state if required |
| `SourceRange` | Removed (`SourceLocation` and `SourceMap` unchanged) |
| yueshi `Tokenizer{s}.tokenize()` (`vector<Token>`) | `Tokenizer{s}.tokenize_stream()` → `TokenStream` (`stream.text(tok)`, `stream.text_at(i)`) |
| yueshi `Parser(std::vector<Token>)` / `ParserMode` | `Parser{std::move(stream)}` (`TokenStream`), then `p.parse()` |
| yueshi `p.set_source(src)` | Removed; source is read from `stream.store().source` |
| yueshi `compile_source(s, name, ParserMode::capture)` | `compile_source<Diag>(s, name)` (`Diag` = `peg::diag_full` or `peg::diag_single`) |
| yueshi `compile_bytecode(heap, s, name, capture)` | `compile_bytecode<Diag>(heap, s, name)` (`Diag` = `diag_full` or `diag_single`) |
| yueshi `AstDocument::memory_usage()` / `str2tkid` | Removed; use `doc.node_count()` / `keyword_id` and `operator_id` |
