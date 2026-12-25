# Changelog

All notable changes to peglib will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Changed — R3 breaking rewrite (RecognitionTable becomes the sole engine)

This release candidate completes R3 of `docs/plan/RECOGNITION_TABLE.md` (current contract in
sections 1–10 and implementation/gate record in section 16). It is deliberately
source-incompatible with every pre-R3 grammar and parser call.

- **Macros and grammar declaration**: `PEG_GRAMMAR(Name)` now takes **one** argument (no
  grammar-wide `NodeType`); `struct Name : peg::grammar<Name>` remains the hand-written form.
  Only four macros exist: `PEG_GRAMMAR(Name)`, `RULE(name)` / `RULE(name, T)`, `PEG_START(name)`
  and `PEG_LABEL(name, text)`. `ACT` is removed; rule bodies are pure PEG expressions.
- **Public parse/recognize surface**: `peg::grammar<Derived>` provides exactly four `G::parse`
  overloads (`parse(ctx)`, `parse(rule, ctx)` returning `ParseResult<G, Tag, Ctx>`; and
  `parse(ctx, actions)`, `parse(rule, ctx, actions)` returning `std::optional<R>` or `bool` for
  `R = void`) and two `G::recognize` overloads (`recognize(ctx)`, `recognize(rule, ctx)`) returning
  `bool` over a Drop-body packrat table. `ParseResult` is move-only, default-constructs to a failed
  state, and exposes `explicit operator bool()`, `root()`, `view()`, `table()` and `reduce(actions)`
  (returns `R` directly, throws `std::logic_error` on failed results). Constraints are enforced by
  fixed-message `static_assert`s inside function bodies (`"peglib: Actions cannot reduce this rule"`,
  `"peglib: parse(ctx) requires PEG_START in grammar"`,
  `"peglib: rule handle is not a RULE of this grammar"`,
  `"peglib: RULE body must be a peg expression"`, `"peglib: cut must be inside commit(...)"` etc.);
  `peg::TypedRuleFor` remains a type-query concept only. `<peglib.h>` now includes the complete new
  API (`context.h`, `grammar.h`, `parse.h`, `file.h`), and `<peglib/parse.h>` also works standalone.
- **Removed entry points, types and headers**: `ACT`, `PEG_SKIPPER`/`lexeme`/`Skip`/`SkipMode` and
  automatic whitespace skipping (grammars use explicit `ws` rules), `PEG_RECOVER` and error recovery
  (`RecoverSpec`, `recover_predicate`/`sync_set`/`recover_eol`, `Context::take_diagnostics`), `TreeNode`,
  `parse_tree`, `parse_ast*`, `parse_direct`, `recognize_*_capture`, `parse_string`,
  `parse_table`/`parse_with`/`parse_semantic_capture`, `recognition_grammar`, `recognition_leaves`,
  `peg::parse_recognition`, `ParseResult::action_context()`, `VerboseContext`, `ConsumingFold`,
  `Context::memo_limit`/`memo_count` and `SkipMode`/`EntryFlags::skip`/`EntryView::skipped()` are all
  removed. The seven headers `peglib/core.h`, `peglib/capture.h`, `peglib/capture_fold.h`,
  `peglib/direct.h`, `peglib/fold.h`, `peglib/semantic_fold.h` and `peglib/transaction.h` are deleted,
  along with `transaction`/`AstUndo` and yueshi's `AstUndoBackend` hookup. `peg::ParseError` remains a
  plain public value exception class for callers to throw themselves. The transitional R2
  `recognition_grammar`/`parse_recognition` bridge and `yueshi/include/lua/recognition_actions.h`
  are removed.
- **Diagnostics**: `peg::Context<CharT, UserData = void, Diag = diag_full>` supports all three
  policies `diag_full`, `diag_single` and `diag_none` (the old `DiagNoneContext` restriction on
  `G::recognize` is gone). `PEG_LABEL` and `Context::take_error()` (returning
  `std::optional<peg::Diagnostic>` once) provide error reporting with `peg::SourceMap` and
  `Diagnostic::format`. `diag_full`/`diag_single` evaluate alternatives in plain ordered sequence so
  furthest-failure expectations match sequential PEG semantics; `diag_none` uses `FIRST` tables,
  `RecChoicePlan` and `RecPrefixPlan` fast paths.
- **Versioned Warth left recursion**: direct, indirect and mutual left recursion are supported on a
  versioned immutable-entry protocol. Each version entry undergoes exactly one in-place
  `evaluating -> match/fail/abort` publication; growth rounds evaluate unlinked candidates
  (`RecognitionTable::open_lr_candidate`) against the current bucket best and atomically swap a
  strictly longer published candidate into the best's bucket slot via `MemoBuckets::replace`
  (moving `memo_linked`/`memo_next`/`lr_seed`, keeping bucket count `m_size` unchanged and never
  overwriting an older published entry or its body). Sibling memo answers made stale by growth use a
  persistent threshold table with lazy unlink-on-hit and `m_entry_round` survivor re-stamping
  (no extra bytes in the 28 B `RecognitionEntry`); active `lr_seed` flags protect live heads from
  sweeps, and `m_lr_head_starts` clamps `lowest_reach()` so paged `FileSource::release_before` never
  releases input pages still needed by an active LR head (invoked from cut and amortized sweeps).
- **Memo/entry layout**: `MemoBuckets` stores only `EntryRef` bucket heads; key is
  `(rule, source_begin)` and answer lives in `RecognitionEntry` (28 B, `status` kept by `seal` via
  `status_mask` only; `BodyItem` is 16 B; 32-bit offsets/indices checked with `std::length_error`).
- **SemanticActions**: typed Actions use the single entry `actions.reducer(Tag{})(peg::Span, args...)`
  with per-branch `BranchCallMode` dispatch (`reduce`, flat `vector<Item>` `separated_list`,
  `transparent_one`, `transparent_zero` returning `R{}` for non-void seeds) and shared
  `InferenceData` whole-graph verification. Fixed `value_type` Actions implement `value_type` plus
  static hooks (`reduce<Tag>`, optional `enter`/`reduce_custom`/`leaf`/`make_list`/`make_optional`,
  and `chain_begin`/`chain_pre_rhs`/`chain_step`/`chain_finish`) run over `ReductionArena<V>`.
- **yueshi migration (all production paths)**: `LuaParser` (`parser_grammar.h`) and `LuaLexer`
  (`lex_grammar.h`) are pure grammars; new `parser_actions.h` (`BasicLuaAstActions<Ctx>`) and
  `lex_actions.h` (`BasicLuaLexerActions<Ctx>`) supply external reducers, and `BytecodeBackend`
  implements fixed-`value_type` hooks directly (`reduce_custom<Tag>` covers the 10 custom rules).
  `ParserMode` and `LexerMode` are removed: `BasicParser<Diag>` uses single-argument `parse()` and
  `take_errors()` (`diag_full`/`diag_single` explicit instantiations), `BasicTokenizer` takes only
  the input string, and `compile_source<Diag>(source, chunkname)` / `compile_bytecode` drop the
  mode/`capture` parameters (bytecode failure diagnostics use `LuaParser::recognize` +
  `format_chunk_error`, matching `BasicParser::take_errors()`). Removed
  `parser_executor.h`, `parser_tree_*.cpp`, `parser_capture_*.cpp`, `recognition_actions.h` and the
  legacy `fold_*_custom` bytecode hooks.
- **Tests, compile-fail suite and benchmarks**: migrated all unit tests to `peg::grammar` and the six
  entry points, adding `test/recognition_lr_test.cpp` (13 test cases covering Warth LR semantics,
  invalidation/re-stamping, Build/Drop parity, exceptions including local-catch table invariants,
  non-growing candidate handling, long chains and paged `FileSource` LR).
  `compile_fail` now has 14 cases checking fixed `static_assert` messages. Removed nine legacy test
  files and all pre-R3 benchmark drivers and PowerShell benchmark scripts; `PEGLIB_BUILD_BENCHMARKS`
  remains an option placeholder with no targets until R4 rebuilds benchmarks on the new API. CI
  step matrices are unchanged.

### Fixed — R3 review hardening

- **LR exception unwinding preserves table invariants**: `RuleFrameGuard::~RuleFrameGuard` now also
  clears `lr_seed`/`lr_reentered` on the failed/unlinked frame entry, and a head-level `LrBestFlagGuard`
  in `recognize_lr_rule` clears those flags on the current `best` on scope exit **without**
  `refresh_entry_round`. Unfinished partial `best` entries keep their older round (below the current
  grow round's invalidation threshold) and are lazily evicted by `stale_memo_entry` on the next lookup
  instead of being permanently pinned by `lr_seed` or served as a finished answer. Previously a local
  catch outside `recognize_into_table` left an unlinked `fail` anchor with `lr_seed` (breaking
  `invariants_hold()` even immediately after seed/grow throws) and/or a memo-linked `best` with
  `lr_seed` exempt from invalidation and sweeps. Public `G::parse`/`G::recognize` remained protected by
  `recognize_into_table`'s outer full-table reset; `docs/plan/RECOGNITION_TABLE.md` §16.2 now matches code.
- **Non-growing LR candidates skip body publication**: grow candidates matching `end_pos <= last_pos`
  no longer call `succeed` (which appended their entire scratch body into `m_body` before discarding
  them); they `rewind(cand_mark)` + `fail(cand, fail)` into unlinked, `body_count == 0` orphan entries
  that `seal` never copies and `m_body` never stores. Bucket best, `last_pos` and recognition results
  are unchanged (`m_body` still equals the concatenation of all `match` entries' body slices).
- **Fixed-`value_type` `reduce_custom` reuses one cursor frame vector**: `FixedValueReducer` owns one
  `EntryCursor` member (like `m_arena`) and scopes each custom hook with `EntryCursor::Scope` over a
  private logical base `m_base`. Nested custom child reductions reuse the shared `std::vector<Frame>`
  capacity (no per-custom-node temporary vector / heap allocation) while every active hook still
  observes `depth() == 1`, `enter()` -> `depth() == 2`, and `leave()` bounded to its own root frame;
  normal/exception scope exit restores vector size, `m_base` and `m_view_source`. Standalone
  `EntryCursor(EntryView)` semantics are unchanged, and `EntryCursor::advance_to` no longer performs
  `nullptr + target` arithmetic on empty bodies.
- **Table reset naming and dead state**: `RecognitionTable::clear_memo()` renamed to `clear()` (it
  always cleared entries/body/memo/scratch/scopes/LR state and `m_root`, not just memo); removed unused
  `ShortcutResult` and write-only/unused `quiet_call` members (`RuleDiagGuard::quiet_call`,
  `DiagnosticFrame::quiet_call`); `Context::rec_reset_summaries()` now also clears `m_has_error`,
  `m_furthest_failure_pos` and `m_expected` so callers catching an exception do not read an interrupted
  parse's partial report.
- **`ParseResult` default `Ctx` contract clarified**: the default
  `Ctx = detail::default_rule_context_t<G>` (`SemanticInputContext`) is only for default-constructed
  empty results and type queries; `G::parse` always returns `ParseResult<G, Tag, RealCtx>` (use `auto`
  or write the real `Ctx` to hold/reduce a result). No cross-`Ctx` conversion constructor added.
- **yueshi `BasicParser::parse()` exit hygiene**: resets `m_consumed = 0` on entry and on exception,
  uses an RAII guard to reset `ParserUser::doc` to `nullptr` on every exit (previously left dangling to
  the stack-local `AstDocument`), and on exception calls `m_context.rec_reset_summaries()` to clear
  residual report state from either recognition or reduction before rethrowing.

### Added — RecognitionTable R2 SemanticActions reduction, seal and yueshi bridge (historical entry from R2; superseded by R3 above)

- R2 of `docs/plan/RECOGNITION_TABLE.md` defines `RecognitionTable::seal(EntryRef)&&`,
  `ParseResult::reduce` and all four `G::parse` overloads on `recognition_grammar`, and adds free
  `peg::parse_recognition<G, Tag>(ctx)` / `parse_recognition<G, Tag>(ctx, actions)` entry points so
  existing grammars (including yueshi's `PEG_GRAMMAR` `LuaParser`) can use them without changing
  base classes. `<peglib/parse.h>` remains opt-in and is not pulled into `<peglib.h>`; legacy
  `PEG_GRAMMAR` executors, `ACT` and old `parse_*` entries are untouched (R3 scope).
- `seal` uses a non-recursive linear three-pass algorithm (mark reachable `child` entries with
  enqueue-dedup `todo`, assign dense new `EntryRef`s in old-index order with exact `reserve`, copy
  contiguous bodies and remap only child refs). It keeps only status and skip flags, drops memo
  buckets, scratch, scopes and unreachable speculative entries, copies shared subtrees once while
  still allowing each reference position to be reduced independently, and leaves a valid
  `invariants_hold()` table. `parse(ctx, actions)` reduces directly from the working root without
  sealing or copying the table; failed recognition runs zero Actions and returns `nullopt`/`false`.
  `ParseResult` adds read-only `table()` and throws `logic_error` on `reduce` of an empty result.
- Typed Actions use a single reduction entry point `actions.reducer(Tag{})(peg::Span, args...)`:
  `actions.reducer` selects a per-tag Reducer object by `Tag` alone, and that Reducer is then called
  with `(Span, args...)` (positionally, or with one flat `vector<Item>` in the separated-list mode).
  Static rule result seeds come from `Reducer::result_type` (supports templated/overloaded/`auto`
  `operator()`) or, when there is no `result_type`, from a single non-template `operator()` with an
  explicit (non-`auto`) return type (including lambdas with `-> R`). `peg::ResultOnlyReducer<R>` (with
  `void` supported) supplies only a seed for transparent rules/cycles whose branches stay on
  `transparent_one`/`transparent_zero` and never call a Reducer. Seeds resolve after `RULE(name, T)`
  anchors and before `Map` (`box<R>`/`no_value` representation also supports `void` seeds), never
  enter `Map`, and keep lookup monotone. Shared `peg::detail::reducer_call_result_t` and
  `RuleReducerInvocable` (`semantic_actions.h`, which also hosts `box`/`no_value`/`boxed`) keep
  selector cvref and xvalue argument probing identical to runtime invocation. For non-fixed
  `value_type` Actions, `rule_box` always runs shared `InferenceData` verification (`lookup_rule` for
  the root type plus `AllRulesVerified` over all reachable rules) instead of short-circuiting on
  anchored/seeded roots; verification checks the outcome of each branch's actually selected call
  mode (`AllBranchesMatch` strict type equality for Reducer calls, transparent value/`void` for
  transparent branches), not unselected `operator()` overloads. A selector `reducer(Tag{})` is
  executed once per `reduce`/`separated_list` branch invocation after that branch's child values
  are computed (never for transparent branches and never for compile-time seed lookup).
  Runtime reduction (`semantic_reduce_typed.h`) traverses unbound AST types and `BodyItem`s,
  looks up every child rule's result type by pure lookup in one shared `InferenceData::map` per
  top-level query, evaluates children strictly left to right and forwards arguments as xvalues
  without boxing or per-rule temporary vectors (move-only and `void` results supported). Branch
  call classification (`BranchCallMode`) is shared between compile-time `branch_outcome` and
  runtime reduction, including a separated-list single `vector<Item>` fallback (after normal
  positional Reducer call, before transparent 1/0-argument branches). Type deduction lives in
  `semantic_node_types.h` and `semantic_type_deduce.h` (all names still reachable via
  `semantic_reduce_typed.h`); `node_value`/`branch_args_of` support unbound `rule_ref` and
  `lexeme` so `bound_rule` class bodies are never instantiated during reduction.
- Fixed `value_type` Actions reduction adds `ReductionArena<V>` (in `semantic_actions.h`) with RAII
  reverse-order rollback, `FixedValueReducer` and helpers (`semantic_value_items.h`,
  `semantic_reduce_value.h`), and static dispatch `enter` → `reduce_custom` (with cursor
  depth/end validation) → chain → default `reduce`. Chain reduction follows legacy
  `sem_chain_level_run`/`sem_chain_sub` hook ordering over per-level entries (intermediate levels do
  not re-run `enter`/`reduce`), preserving `chain_pre_rhs` (`has_chain_pre_rhs_v`) and `rhs_tok`
  (`has_chain_step_rhs_tok_v`, computed from the rhs entry `source_begin`) alongside 3-argument
  `chain_step`. Custom hooks use `EntryCursor::index()`/`advance_to()`/`reducer_context()` and
  `peg::reduce_cursor_child` / `peg::reduce_entry_value`; `ActionContext` gains a non-const
  `input<T>()` overload and shared `SemBodyCursor` checks BodyItem kinds/ranges. Documented
  fallbacks apply when optional hooks are absent.
- Cross-compiler fix in R1 `static_effects.h`: `RecReachesCut` (`rec_reaches_cut`/`rec_cut_free`)
  enumerated every simple path with path-local `seen`, which exploded exponentially on diamond
  rule DAGs and exceeded Clang's default 1,048,576-step constant-evaluation limit on `LuaParser`
  chain `Base` rules (`rec_chain_v`). It now computes exact equivalent graph reachability via a
  local cut scan plus an enqueue-deduplicated BFS over rule tags (each distinct rule tag expanded at
  most once). Public signatures and boolean results are unchanged (R1/R2 regressions pass), Clang
  default-step `maximum step limit` notes drop to 0, and the yueshi AST probe peak working set drops
  from ~2.10 GB to ~1.07 GB.
- yueshi bridge `yueshi/include/lua/recognition_actions.h` (header-only, no changes to existing
  yueshi sources): `LuaAstActions` (typed, returns per-tag `ActReducer<Tag>` functors via
  `reducer(Tag)` that wrap existing AST `ACT` lambdas with exact `requires` constraints and
  `using result_type = AstNode`, while `RULE(name, T)` anchors on non-`AstNode` rules still win)
  and `LuaBytecodeActions` (fixed
  `value_type`, wraps `BytecodeBackend` hooks and re-implements its 10 `custom_rule` folds over
  `EntryCursor`), plus `parse_ast_recognition_*` and `compile_bytecode_recognition` helpers
  (the compiler wrapper catches lowering errors into `result.errors` like `compile_bytecode`;
  underlying parse/reduce APIs propagate exceptions unchanged).
- Tests, probes and scale baseline: `peglib_recognition_reduce_test` (27 cases / 14,352 doctest
  assertions plus extensive compile-time `static_assert` matrices, including 3,600 random groups
  differential against legacy `parse_ast`, seal/memo sharing, multi-consumer, exceptions with
  reverse destruction, pure type-cycle and pure transparent-cycle seed bootstrapping,
  result-only/`void` seeds, selector/Reducer value categories, selected-mode verification bounds
  and root short-circuit regressions) and `yueshi_lua_recognition_test` (7 cases / 1,220
  assertions: curated + all 33 official Lua 5.4.8 corpus `.lua` files AST S-expression
  differential; recursive `Prototype` fingerprint equality over code, lines, constants,
  upvalues, locals and children plus `verify`; VM execution differential; shared sealed table
  AST+bytecode consumers; zero Actions on failed recognition or non-full chunk).
  `peglib_recognition_r2_probe_1/2/3/5/6` OBJECT targets are in default `ALL` and double as
  clang-tidy TUs; modes 5 (`anchored_dag`) and 6 (`unanchored_dag`) compare an anchored
  `RULE(name, T)` root against an unanchored root over the same 80-rule 8-tier DAG subgraph, and
  `test/perf/recognition_r2_scale.ps1` measures modes 1/2/3/5/6 plus yueshi AST mode 4. On MSVC
  19.51 Release (17 targets built with 0 warnings, 6/6 targeted CTest), Debug `/W4 /WX` (14 peglib
  test/probe targets with 0 warnings and C4702/C4717, 3/3 peglib recognition CTest; yueshi Debug
  target excluded because unchanged legacy `bytecode_backend.h` has Debug-only C4702) and ASan
  (4/4 recognition and yueshi CTest, 0 ASan reports, all 4 executables verified importing the
  ASan runtime DLL), R0 (16/279) and R1 (31 / 2,460,924) regressions, clang-tidy 22.1.3 (0
  diagnostics and 0 step-limit notes on modes 1/2/3/5/6 and the yueshi bridge), single-header
  `/W4 /WX` without `/bigobj` (19/19), clang-format/ASCII/header-size and old-target touch
  zero-rebuild checks pass; details and numbers in `docs/plan/RECOGNITION_TABLE.md` §15 (first-round
  R2 records retained as historical snapshots in §14).

### Added — RecognitionTable R1 default packrat recognition core (experimental, opt-in)

- R1 of `docs/plan/RECOGNITION_TABLE.md` implements the non-LR packrat recognizer and defines
  `recognition_grammar::recognize(ctx)` / `recognize(rule, ctx)` (Drop semantic body output, memo answers
  retained). `detail::rec::recognize_into_table<G, Tag, Ctx, Build>` provides the reusable internal
  Build/Drop entry. `G::parse`, `ParseResult::reduce` and `RecognitionTable::seal` remain declared-only
  for R2, and `<peglib/parse.h>` remains opt-in via `<peglib/parse.h>` and is not pulled into `<peglib.h>`.
- Recognizer templates traverse the unbound AST (`rule_ref` children) directly, never instantiating
  `bound_rule` class bodies and never referencing `Actions`. They use C++20 concepts, `std::type_identity`
  overloads on static `constexpr` member functions with zero-argument `consteval` public wrappers, and fold
  expressions (no `enable_if`/`void_t` or trait inheritance chains). Built with MSVC `/W4 /WX` in Release and
  Debug without C4717/C4702 and without needing `/bigobj`.
- Leaves and combinators cover `seq`/`alt`/repetition/optional/predicates/`lexeme`/`commit`/`cut`/`attempt`,
  all scalar/value leaves and `matcher` (invalid spans throw `std::logic_error`), following legacy
  `repeat_parse`/`predicate_parse`/cut protocols and partial-match position behavior. Default packrat memo
  keys `(rule, source_begin, SkipMode)` distinguish `SkipMode`; `match` hits push one `child` into an open
  parent frame without copying bodies; non-LR `evaluating` reentry fails as a seed without Warth LR growth.
- New headers `static_info.h`, `static_effects.h`, `choice_plan.h`, `rule_plan.h` and five `recognizer_*.h`
  provide FIRST/nullability/left-effects/cut/abort analysis, `RecChoicePlan`, shared-prefix `RecPrefixPlan`
  factoring, `BodyItemShape` and exact Build BodyItem contract (including the new trailing `BodyItemKind::group`
  while keeping `BodyItem` 16 bytes), plus separated-list and operator-chain static tables independent of
  `ACT`/`has_action`/`bound_rule`. Drop records no BodyItems.
- Cut/floor updates stay immediate in `ScopeStack` while memo bucket links are swept amortized on cut/rep
  floor advances (`2 * m_swept + 64`) or explicitly via `sweep_memo_below_floor()`, protecting `m_root`,
  open frames/scratch child refs, `evaluating` and `lr_seed` entries without deleting entries or bodies.
  Rule evaluation guards unwind scratch/scope/position on exceptions and unlink exception-interrupted
  entries so a table can be reused safely. `G::_peg_skipper`, reachable `PEG_RECOVER`, non-`diag_none`
  contexts are rejected by `static_assert`; a runtime-installed skipper or active `ConsumingFold` throws
  `std::logic_error`.
- Hardening and review follow-ups on R1: `classified` predicates and matchers are only probed through
  `F::contains` when a `RecClassContains` concept check confirms `F::contains(const Elem&)` is callable and
  bool-convertible; predicates otherwise fall back to exact `p.f(e)` and matchers conservatively report
  possible match on non-EOF input so FIRST/ChoicePlan never skip a matching branch. Non-`table_mode` alts
  (token ids, wide characters, mixed keys) run one direct FIRST-skipping `alt_branches` pass instead of
  classify-then-rescan and hold no static `RecChoicePlan` copy. `recognize_repeat_loop` constructs its
  `ScopeDepthGuard` before `open_scope`, and `sweep_memo_below_floor` reserves scratch frame capacity only.
  Public `G::recognize` constrains `Ctx` with `requires detail::rec::DiagNoneContext<Ctx>` plus the internal
  `static_assert` backstop; the R0 signature test now probes `recognize`'s `bool` return type with a
  `diag_none` `Context` while leaving all `parse` assertions and the 16-case / 279-assertion counts unchanged.
- Tests and tools: `peglib_recognition_core_test` (`recognition_plan_test.cpp`, `recognition_core_test.cpp`,
  31 cases / 2,460,924 assertions including CommitCore differential, packrat/cut/floor/memo/sweep/move-only
  checks, classified `contains` fallback and scope-guard regressions, a static-type BodyItem consumer
  simulator and 19 rule entries compared against legacy `diag_none` over 5,000+ random strings), three
  `recognition_r1_probe.cpp` OBJECT targets doubling as the clang-tidy TU,
  and `test/perf/recognition_r1_scale.ps1`. MSVC Release/Debug/ASan, clang-tidy 22.1.3, single-header and
  old-target zero-rebuild gates and scale numbers are recorded in `docs/plan/RECOGNITION_TABLE.md` section 13.

### Added — RecognitionTable R0 table skeleton and SemanticActions API (experimental, opt-in)

- R0 of `docs/plan/RECOGNITION_TABLE.md` adds the new architecture's entry/memo/scope/table headers
  (`recognition_entry.h`, `recognition_memo.h`, `recognition_scope.h`, `recognition_table.h`),
  `semantic_actions.h`, typed static result deduction in `semantic_reduce_typed.h`, and `parse.h`.
  During R0–R2 the new API is included explicitly via `<peglib/parse.h>` and is deliberately not
  pulled into `<peglib.h>`, so legacy targets do not gain header dependencies on it. Existing
  `PEG_GRAMMAR` parse executors and ACT semantics are unchanged.
- Opt-in `peg::recognition_grammar<G>` exposes target `G::parse(ctx)` / `G::parse(rule, ctx)` /
  `G::parse(ctx, actions)` / `G::parse(rule, ctx, actions)` and `G::recognize` signatures returning
  `ParseResult<G, Tag, Ctx>` or typed/optional values without ACT or grammar-wide `NodeType`. Function bodies
  for recognition, seal and reduction are declared-only until R1/R2. `ActionContext`, `ArgRange<V>`,
  `EntryView`/`EntryCursor`/`EntryRange`/`RecognitionView` and static optional-hook concepts are defined.
- `RecognitionTable` implements checked `RuleId`/`EntryRef`/`Offset`/`ItemIndex`, 28-byte
  `RecognitionEntry` (entry and memo answer in one object), 16-byte `BodyItem`, `MemoBuckets` holding only
  `EntryRef` heads and `memo_next` chains, LIFO scratch frames, `lookup_or_open`/`succeed`/`fail`,
  3-field `Mark` and non-destructive `rewind`, scope cut/floor state, views and `invariants_hold()`.
- R0 typed-action research uses bounded type-map fixed-point relaxation plus full branch verification:
  non-recursive rules and direct/mutual recursive SCCs with a non-recursive seed branch can omit local
  `RULE(name, T)` result types; pure type cycles without an anchor fail cleanly (`TypedRuleFor` false).
- R0 review hardening of type deduction and skeleton contracts:
  `RULE(name, T)` anchors are skipped by relaxation and checked before `Map` in pure lookup, so inferred
  candidates never shadow anchors and lookup stays monotone. Leaf types are deduced from the real input
  `Ctx` (`ParseResult<G, Tag, Ctx>` carries it into `reduce`) rather than a default `char` guess;
  `element_type` now only backs context-free default-`Ctx` queries. `FixedValueActions`, `TypedRuleFor` and
  fixed-value hook traits normalize `Actions` cvref. Typed `reduce` parameter probing is documented and
  locked to rvalue `std::declval<Args>()` (move-only by-value support; R2 must forward arguments with the
  same value category) and `remove_cvref_t` return types. Deduction is restructured into `node_value<E>`
  pattern specializations with `static consteval run()` returning `box<T>`/`no_value` and an early-exit
  `consteval` fixed-point function (removing `TypeState`/`lookup_only`, the `rule_value` negation ladder and
  the `collapse_t`/`flat_args_t` round trip that split tuple-valued children). `ScopeStack` cut interfaces
  require an explicit `boundary`, with rule-boundary wrappers on `RecognitionTable`/`RecognizerContext`;
  `lookup_or_open` memo hits set `m_position` to `entry.source_end` on match and maintain outermost `m_root`;
  the duplicate `checked_u32_index` helper is merged into `checked_u32`.
- Tests, compile-only probes (`RECOGNITION_PROBE_MODE=1/2/3`) and the MSVC scale script
  `test/perf/recognition_r0_scale.ps1` are in place. Measurements and boundaries are in
  `docs/plan/RECOGNITION_TABLE.md` section 12.

### Added — experimental direct semantic reduction and rollback transactions (opt-in)

- `grammar::parse_direct` and `grammar::recognize_direct` (in `include/peglib/direct.h`, pulled in by
  `peglib.h`) implement a direct typed-reduction executor: rule ACTs run at local rule-body match and values
  travel along the C++ call stack instead of through `SemanticEvent` and a post-parse fold.
  `recognize_direct` instantiates `Drop` everywhere, runs zero ACTs and writes zero semantic events while
  keeping the same recognition and diagnostic policy. These are new experimental entry points; existing
  `parse`/`parse_ast*`/`parse_tree`/`parse_ast_capture` behavior is unchanged.
- Build/Drop propagation, `ChoicePlan`, public prefix factoring with move-only shared prefix values, separated
  lists, rule loops, literal trie, regular scans, operator chains, scalar token loops, cut/attempt tracking and
  continuous/paged input. Unsupported capabilities (left recursion, skipper, recovery, unregistered custom
  leaves, active `ConsumingFold`) are rejected explicitly rather than silently rerouted. Custom leaves can
  opt in through `peg::direct_custom_leaf<E>`.
- Generic `SemanticTransaction<Backend>` and `UndoJournal` in `include/peglib/transaction.h`, plus tracked
  `AstDocument` construction (`AstUndoBackend`, `ChunkedStore` block release and synthetic text rollback).
  `parserconv::make_ast`/`doc_add_text` select tracked construction at compile time only when given a tracked
  `DirectContext`; ordinary capture calls have no added runtime branch. Rollback tests verify LIFO destruction,
  address stability, exact `node_count`, zero-allocation rewind and throwing-constructor guards.
- Gates and deliberate non-default decisions (documented in `docs/plan/DIRECT_SEMANTICS.md` section 17):
  `recognize_direct` on typed grammars beats capture-none recognition by ~5.2x–5.5x with -99% live event peak
  memory; long scalar Build and `memo-revisit` also win. Full direct AST construction with undo was slower
  than capture on speculative workloads even in the monotonic no-log prototype, so per the plan's S4 gate
  Lua's default parser/lexer AST path is not switched and no legacy executor components are deleted.


### Fixed — FIRST-table chain length no longer instantiates discarded recursive branches

- `capture_first_leaves` computed its value with `?:`, which instantiates both sides' types even when the
  condition is false. Its rule-cycle `Seen` guard and its non-nullable sequence-head shortcut therefore never
  stopped template instantiation: a recursive rule graph whose FIRST is known, non-nullable and
  character-based (for example a JSON `value`/`object`/`array` cycle with a `ws` rule entering
  `recognize_capture`) exceeded MSVC's default template depth (`C2999`, depth 1000).
- Both sites now use an immediately invoked lambda with `if constexpr` (the same idiom as
  `capture_left_reentry`). Unselected branches are discarded, numeric chain-length results are unchanged,
  and recursive grammars on this path compile. Covered by compile-time `static_assert`s and full/single,
  contiguous/paged tree/capture parity tests in `test/capture_deterministic_test.cpp`.

### Added — quick, official-reference and generic PEG benchmark protocols

- **Quick smoke contract**: `yueshi_frontend_bench --quick` and `yueshi_official_bench --quick` run one warmup
  plus one timed iteration (`--quick` overrides `--iterations`), covering all 33 corpus files and micro/error
  workloads (for official, all except `lex-scan`) with fingerprints computed outside timing. `peglib_bench
  --quick` uses its reduced inputs with one warmup and one timed iteration. `frontend_pinned.ps1 -Quick` skips
  settle loops, per-burst calibrations, phases, stats and memory while keeping core pinning and fingerprint
  checks. Quick numbers are smoke checks, never performance conclusions.
- **Official Lua engineering reference**: `frontend_pinned.ps1 -Official <dir-or-exe>` compares yueshi
  `frontend-ast` (`--capture --diag-single --full-only`) against Lua 5.4.8 `official-full` (`luaL_loadbuffer`)
  in the same pinned AB/BA rounds, with per-side fingerprint stability checks, `ok=1` and all 33 files
  required, yueshi and official self-controls, 5% settle and bracket-drift remeasurement, and per-workload
  micro tables (never summed into an official micro ratio). Digests are not compared between AST and bytecode
  outputs, and only source-starting `frontend-ast` is divided by `official-full`.
- **Generic PEG benchmark**: `bench.cpp` emits 16-column TSV (`pair`, `workload`, `nodes`, `memo`,
  `matcher_calls`, `mode`, `semantic_digest`, `diagnostic_digest`, `consumed`, `counters`), preserves the nine legacy workloads
  and their sizes/iterations by default, and adds `json` recognition (tree `parse` vs capture
  `recognize_capture`, valid and failure inputs), non-LR `TypedArith` `parse_ast` vs sparse
  `parse_ast_capture` (valid and failure), LR `CaptureExprLR` and `LrArith` pairs, and `memo-revisit` (17
  branch revisits of the same rule/position, reporting memo entries and `matcher` call counts). Selection
  flags `--mode`, `--executor`, `--iterations` and `--warmup` are supported, and each run verifies `ok=1` and
  same-`pair` `semantic_digest` equality. `generic_pinned.ps1` adds pinned formal/quick A/B and tree-vs-capture
  runs with self-controls; `paired.sh` reads TSV columns and actual workload rows dynamically.
- **Independent generic memory and stats**: MSVC-only `peglib_bench_memory` and `peglib_bench_rss` plus
  `generic_memory.ps1` report per-parse cumulative allocated bytes, allocation count, live peak, retained
  bytes at end of parse (asserting zero live bytes after scope teardown) and uninstrumented process working
  set/private peaks for the four new suites. `peglib_capture_stats --capture-stats` now reports CaptureStats
  rows for non-LR sparse and two LR entries. Timing targets keep all instrumentation macros disabled.

### Added — direct separated-list actions and AST list accounting

- A rule whose body is `x >> *(separator >> x)` or `x >> +(separator >> x)`, with a void separator,
  can now accept one `std::vector` of all `x` values instead of `(first, rest)`. Tree and capture fold
  reserve the final element count once and append directly, eliminating the tail container and head
  insertion. Existing first/rest actions keep their previous behavior, including when an overloaded or
  generic action could accept either form. Move-only values, action order, exceptions and all diagnostic
  policies are covered in both executors.
- `AstDocument::memory_usage()` now reports list element size, capacity, unused capacity, list count and
  non-empty allocation-block count in addition to the existing aggregate capacity and arena overhead.
  The frontend ownership report exposes the same fields.

Against the preceding continuation working tree, eight pinned AB/BA rounds reduced single-policy corpus
`full` from 28.166 to 27.555 ms (-2.2%, with a +0.7% same-binary control). Seven paired phase runs reduced
AST event fold by 12.28%. Corpus allocation calls fell by 6,690 and retained bytes by 20,235; `list-dense`
now has zero unused list capacity. Yueshi also reuses the block statement vector and reserves known AST list
sizes, and operator-chain fold invokes ACT without a temporary tuple. The complete measurements are in
`test/perf/FRONTEND_BASELINE.md`.

### Added — static rule initialization, lightweight capture frames and `diag_none`

- **Constant rule bodies and ordinary entities no longer pay an initialization guard on every evaluation.**
  `constexpr_rule_body_v` is shared by capture and `rule_entity`. A constant body without recovery has a
  namespace-scope `inline const` entity; dynamic bodies and recovery specifications keep lazy function-local
  initialization, including their parse-time exceptions. Capture's generic, loop, factored and fallback body
  paths all reuse `capture_body()`.
- **Non-LR, cut-free capture rules use a diagnostic-only frame.** `DiagnosticFrame` holds the one working
  summary and quiet state needed by full/single diagnostics; LR frames extend it with recursion, history and
  cut state. The lightweight rule path no longer pushes an LR frame or merges working/history. Tracked and
  left-recursive entries retain their existing protocol, and diagnostic GC covers both frame kinds.
- **Explicit `diag_none` removes expectation recording.** Lazy expectation producers, quiet transitions,
  summary transfer and the ordinary bare-rule diagnostic frame are compiled out without changing recognition,
  events or fold. `recognize_capture` exposes the same capture recognition without folding or invoking ACT;
  existing full/single defaults and `parse_ast_capture` remain available.
- **yueshi uses a `diag_none` success path and recomputes errors.** Lexer/parser capture first recognizes with
  `diag_none` and folds a successful result at the original point. A failed or incomplete parse is recognized
  again in a fresh requested-diagnostic Context without folding. Full rebuilds the complete expectation set,
  single rebuilds one expectation, and actions (including `EscapeError`) execute at most once. The Lua RULE
  and ACT definitions are unchanged.

Measured against `648e0b6` with eight pinned AB/BA rounds of 20 iterations, single corpus `full` fell
57.258 → 32.540 ms (-43.2%) and full-policy corpus `full` fell 161.465 → 32.363 ms (-80.0%); the
corpus controls were within 1.0%, and all 351 semantic/diagnostic fingerprint rows agreed. Single
cumulative allocated bytes increased 4.2% because each additional Context has a fixed allocation cost,
while full-policy allocated bytes fell 38.7%; retained AST bytes were unchanged. The short lexical-error
workload pays for the second recognition, and its time and allocation costs are recorded separately.
`ALL_BUILD`, all 34 CTest tests, 292 core test cases and the frontend differential tests passed. The full
measurement record is in `test/perf/FRONTEND_BASELINE.md`.

### Changed — cut-free sparse capture entries

- **`parse_ast_capture` proves cut effects over the whole reachable grammar.** The analysis walks every
  bound rule, treats a recursive back-edge as adding no effect, and keeps unknown leaves, unclassified
  matchers, recovery and cut/commit/attempt on the tracked path. A non-left-recursive entry with no cut
  or unknown capability uses `CaptureCutFree`: alternation, predicate and repetition scopes, and their
  `iteration_matched()` floor updates, are removed at compile time. This is valid because capture has no
  completed-rule memo sweep and only `Context::cut()` releases paged input during recognition.
- **The tracked protocol remains the default for every other entry.** Its existing local scope elision,
  cut/Abort behavior and diagnostics are unchanged. Tests cover direct and indirect recursion, outer-choice
  backtracking over an inner repetition, predicates, commit/attempt, both diagnostic policies and paged input;
  a counting Context also checks that cut-free entries perform no scope or floor operations.

Measured against `2dd7df3` with eight pinned AB/BA rounds of 20 iterations, the single policy's corpus
`lex` / `parse` / `full` improved by 12.3% / 4.3% / 7.6% (`full` 56.991 → 52.677 ms); the full policy's
corpus `full` improved by 2.0%. The same-binary corpus controls were within 0.4%, and all 351 semantic and
diagnostic fingerprint rows agreed. The single micro `full` improved by 9.6%. Full cumulative allocated
bytes fell by 0.3%, allocation calls by 0.7%, retained bytes were unchanged, and private peak bytes fell by
7.0% in this run. `ALL_BUILD` and all 34 CTest tests passed. The complete record is in
`test/perf/FRONTEND_BASELINE.md`.

### Added — deterministic plans in the capture executor: a literal trie, a FIRST table, scans and operator chains; a static lexicon

- **An alternation of literals runs a trie.** A rule whose body is `lit("...")` and single
  characters only, and a constant expression, is matched over a trie built at compile time
  (`capture_trie_rule`), for an input of 8-bit elements. The winner is the first literal in
  the grammar's order among those that are a prefix of the input, not the longest. What is
  recorded is what the ordered choice records: nothing for the winner, every literal in
  order on failure, and on success the literals before the winner that do not match, while
  the position keeps expectations (`Context::keeps_failure_at`). The trie is a table with a
  row of 256 entries a node, and the pass over the failed literals stops at the first record
  the position does not keep: a first form that passed every literal along and went over all
  of them each time was slower than the choice plan it replaces.
- **A rule's FIRST can be a 256-bit table.** Where the body is a constant expression, the FIRST
  is known, cannot match empty, is decided by an 8-bit element and its chain has at least
  twelve leaves, the chain is asked once for each value at compile time
  (`capture_first_table_rule`). The table is the same FIRST through another backend;
  everything else keeps the chain. Only long chains get a table: MSVC evaluates a nested
  rule's `constexpr` table again each time a constant evaluation reads it, so a table for every
  rule made `lex.cpp` compile much longer for nothing at run time.
- **Repetitions of one leaf scan the input array** over a contiguous source
  (`Context::contiguous_data()`); a paged one keeps stepping through the Context. A repetition
  of `A... | S`, S one classified leaf and the branches before it each decided by their first
  element, first scans the elements that only S matches, then runs the ordered path where it
  stops. The records it leaves out are never reported: the loop always exits at a later
  element, where the ordered path records those first elements again.
- **A precedence ladder runs as one loop.** Rules `L = N >> *((ops) >> N)` and
  `L = N >> -(ops >> L)`, with an action and operators that are value tokens, are the levels of
  one chain (`capture_chain_v<G, Tag>`): the entry rule's body runs the levels as a loop, the
  operator looked up in a compile-time table by its token id, and the levels in between leave
  no frame and no event. The operand is evaluated as it was. The records replay the ladder's
  rule by rule, and the fold calls each level's action with the span and the arguments the
  ladder's fold gave it, in the same order (`fold_chain_level`; `fold.h` has one hook,
  `rule_event_plan`). A chain needs operators of no two levels alike, at most 64 operators, and
  no cut, commit or attempt reachable under the operand; otherwise the ladder runs as rules.
  yueshi's `or_exp` down to `mul_exp` is one chain of ten levels.
- **yueshi's keyword table is a static lexicon.** `keywords` and `long_operators` in `lex.h`
  are two `constexpr` lists; `keyword_id()` and `operator_id()` compare the length before the
  spelling. `str2tkid` is filled from the same lists, for lookups outside the lexer's actions.
  No RULE and no ACT changed.
- **`frontend_pinned.ps1 -Chain`** measures several builds in one run, each against the one
  before it, all calibrated on `-Base`'s bench. The script keeps the system and the display on
  while it runs: a laptop on its battery enters modern standby three minutes after the last
  input, with the bursts still running, and reads slow for minutes after it leaves.
  **`yueshi_frontend_phases`** has a
  `lex_events_fold_ms` column: the Token fold from the events, the lexer's actions on their own.
- **`capture_deterministic_test.cpp`** checks each plan against the tree executor, which has
  none of them, on the result, the consumption and the report of both policies, and against
  capture over a paged input; the FIRST table against the chain, value by value.
  **`operator_chain_test.cpp`** runs 3000 random token sequences through both executors,
  comparing the value, the report and every action call with its span and its arguments' count,
  and compiles a chain whose actions only throw.

Measured against `816ca63` on the Lua frontend, `test/perf/frontend_pinned.ps1 -Chain` in
three steps on an otherwise idle machine (the record is in `test/perf/FRONTEND_BASELINE.md`).
Under the single policy: corpus `lex` -22.0% (28.7 → 22.4 ms), `parse` -25.1% (42.9 → 32.1 ms)
and `full` -23.9% (72.7 → 55.3 ms); the micro inputs' `full` -21.5%; lex-scan -26.2%,
expr-dense -14.2% and stat-dispatch -27.5%. Of it the lexer plans give `lex` -18.1% and the
operator chain `parse` -25.0%. The parser writes 428,649 events for 958,143 and allocates
44.3% less for its log; what the lexer writes is the same. Under the full policy the lexer
plans cost `lex` 8.7% and the operator chain takes 18.6% off `parse`: `full` -4.1%
(160.3 → 153.6 ms). The cost is in the trie's record pass, which finds the literal to record
through a chain of comparisons on its index; the straight line below takes it back.

### Changed — the trie's record pass is a straight line

- **`capture_trie_record_pass` lays the literals out one after another**, each with its limit,
  its failure test and its own record call; the first record the position does not keep, or a
  literal at the limit, ends the pass. The loop it replaces found the record to call by
  comparing the literal's number with every index, and under the full policy every failed
  literal before the winner made one. Measured twice against `f083b3b`'s build, the same
  binaries both times: under the full policy `lex` -9.7% and -8.9% on the corpus (122.7 →
  110.8 and 113.5 → 103.4 ms), -8.8% and -9.8% on the micro inputs, `full` -5.4% and -6.2%,
  with controls within 1.3%; under the single policy `lex` -4.0% and -4.2%, `full` -1.3% and
  -2.3%. Taken with the chain above, `lex` under the full policy is 5.1–6.0% below `816ca63`
  and `full` 9.3–10.0% below it.

### Fixed — C4702 (unreachable code) in Debug builds, in `capture_alt`

The factoring of an alternation with a shared prefix was chosen in a nested `if constexpr`
whose inner branch returns, with the unfactored path after the block. MSVC reports what
follows that block as unreachable in a Debug build only — an error under the tests'
`/W4 /WX`, as it was for `parseSeq` and `parseAlt` on 2026-12-02. One condition decides now
and the unfactored path is its `else`. The condition asks the new `capture_prefix_node`
whether the prefix produces a record, since a branch without a shared prefix has `void` for
it and MSVC instantiates the right operand of an `&&` in an `if constexpr` condition even
when the left one is false. `peglib_test` builds in Debug under `/WX` and passes; the
Release code differs in 44 bytes of branch displacements in `yueshi_frontend_bench.exe`,
and a pinned comparison against the commit before reads every stage within its
same-binary control.

### Added — sparse semantic events for a rule that reaches no left recursion

- **`parse_ast_capture` writes semantic events for a rule from which no
  left-recursive rule is reachable.** A value leaf records its source range; a
  rule with an action, its range ahead of its body's events; an alternation with
  a value, its winner ahead of the winning branch's; `*`, `+`, `n*` and `-e` over
  a value, the count ahead of the iterations'. Sequences, predicates, `cut`,
  transparent rules and rules whose void body yields a default value record
  nothing. Backtracking truncates the log: nothing links one event to another,
  so there is no sibling link to undo. An event is 32 bytes on MSVC x64, in the
  same 256-item blocks as the records. `peg::detail::SemanticEvent` and
  `EventKind` are in `fold.h`; `peg::detail::CaptureContext<Ctx, Sparse>` selects
  the log.
- **The fold reads the events with a forward cursor**,
  `fold_event<E>(ctx, cursor)` and `fold_events<G, Tag>(ctx, log, end)`: the
  same static types and the same action order, one pass over contiguous events.
  A debug build asserts that the cursor stops where each event that heads others
  says it ends.
- **One executor, two outputs.** The FIRST dispatch, choice tables, cut scopes,
  diagnostics and shared-prefix plans are one implementation for both logs. The
  shared-prefix plan writes one rule event ahead of the shared prefix, for
  whichever factored branch wins, so the factored branches have to agree on
  having an action; when they do not, it takes the ordered path.
- **Left recursion keeps the linked graph.**
  `peg::detail::capture_sparse_v<G, Tag>` walks the rules reachable from the
  start rule. Recovery and skippers keep their boundary.
- **`yueshi_frontend_phases` times the events executor next to the graph**
  (`lex_events*`, `parse_events*`, `ast_event_fold_ms`), in columns after the
  existing ones. **`yueshi_frontend_stats` counts the events by kind**, and
  those written and those backtracking removed.
- **`capture_events_test.cpp`** checks the events a small grammar writes against
  a hand-derived log (rule, choice, repetition and leaf; an empty repetition;
  an absent and a present optional; both winners; a failed parse leaving
  nothing), the fold's values, action order and diagnostics against the tree
  executor, and that a rule reaching left recursion keeps the linked executor.
  The existing capture tests run through the events for every grammar without
  left recursion.

### Added — a diagnostic policy for every frontend stage, split fingerprints and record kinds

- **`ys::lua::BasicTokenizer<Diag>`, `BasicParser<Diag>` and
  `compile_source<Diag>` take the diagnostic policy as a type parameter.**
  `Tokenizer`, `Parser` and `compile_source` remain the names of the default
  policy and keep their declarations. Both lexer policies are instantiated in
  `lex.cpp`. The parser's default policy is instantiated in `parser.cpp` as
  before and another one by the translation unit that names it, because a
  second policy costs about four and a half minutes there; `ParserMode` moved
  from `compile.h` to `parser.h` so that `compile_source` can be a template in
  the header.
- **`yueshi_frontend_bench --diag-single` covers `lex`, `parse`, `full` and the
  two error workloads**, and `-DiagSingle` of the memory launcher every stage.
  The recovery workload keeps its executor and policy.
- **Every benchmark row names its mode and carries two fingerprints.** `mode`
  is the executor and the diagnostic policy, such as `capture/diag_single`.
  The semantic fingerprint is the Token stream and the AST and, for an error
  workload, the line and the Token each error is at; every executor and policy
  must produce it alike. The diagnostic fingerprint is the wording of the
  errors, `-` when there are none. `frontend_paired.sh` requires the semantic
  fingerprint to agree, and the diagnostic one to agree whenever both sides run
  one policy; when they do not, an error workload must still be an error on
  both. `yueshi_official_bench` prints the same fifteen columns.
- **`yueshi_frontend_phases` times capture recognition four times per stage**:
  with records kept and with record storage compiled out, each under the full
  policy and under the single one. The difference between a capture column and
  its no-record column is what writing the records costs; between the full and
  the single column, what the complete expectation set costs.
- **`yueshi_frontend_stats` counts the reachable records by kind**: a rule with
  a value, a value leaf, an alternation with its winner, a repetition or
  sequence, and a boundary kept for diagnostics alone. With `tokens` and
  `ast_nodes` in the same row this is the events-per-Token baseline of a sparse
  event log. Statistics builds mark a value leaf's record (`CaptureLog::open_leaf`,
  `capture_leaf`); without `PEGLIB_CAPTURE_STATS` it is `open`.

### Changed — static choice plans in the capture executor

- **Alternations of at least four branches whose deciding elements are all
  characters, or all token ids below 512, get a compile-time choice table.**
  Each element resolves to one branch (direct), to the first of several that
  share it (group), to none (no match), or to the ordered path from the first
  branch that cannot be decided statically (generic). The branches before the
  candidate record what they would record on failure, in order, and the chosen
  branch runs on the ordered path with its fallbacks, so the winner, the
  records and the diagnostics are those of the generic path. Where the rule
  body is a constant expression the table is built at compile time and the
  plan is a constant-initialized object; no rule acquires a guard.
- **FIRST is computed through known nullable prefixes.** A nullable rule that
  is passed on the way to a deciding element succeeds with nothing consumed, so
  a skipped branch records the failures inside it and no failure of the rule
  itself; an ordered choice records every branch up to its first nullable one.
  Earlier builds recorded the nullable rule as failed, which made the capture
  executor's `diag_full` expectation set differ from the tree executor's.
- **The decision to skip or table a branch is made from one static plan.** The
  first element must be known, the expression must not match empty, and
  nothing observable may happen before the first element: a cut, a `commit` or
  `attempt` region, a matcher without a class, a recovery rule or a rule that
  may left-recurse all make the branch run.
- **`peg::predicate_class<F, CharT>` and `peg::matcher_class<F, CharT>` are
  additive traits that give a predicate or matcher a symbol class.** A functor
  opts in with `static constexpr bool classified` and
  `contains(CharT)`; a matcher also declares `zero_width`. The class must
  cover every element the functor accepts, and the functor must have no side
  effects: a branch whose first element is outside the class is skipped
  without calling it. A matcher that may match empty is nullable and is never
  excluded. Unclassified lambdas keep the generic ordered path.
- **The Lua lexer's predicates and the long-bracket matcher declare their
  classes; no `RULE` or `ACT` changed.** On the Lua corpus the `token` rule is
  direct for 95% of its decisions, and the lexer evaluates 47% fewer rules.
- **`yueshi_frontend_stats` counts the choice outcomes per rule and the FIRST
  probes and skipped rule branches of the ordered path.**

### Added — compile-time diagnostic policies

- **`Context<CharT, UserData, diag_single>` retains the furthest failure and
  one expectation without building or interning expectation sets.** The first
  expectation accepted at that position wins; `expected()` and `take_error()`
  keep their existing shapes, with at most one item. Recognition, AST actions,
  recovery diagnostics, quiet barriers and memo/LR summary replay are preserved.
- **`diag_full` remains the default and preserves the complete expectation
  set.** `VerboseContext<CharT, UserData>` names that policy explicitly. CTAD
  and the grammar parse entries are unchanged. Custom expectation text keeps
  stable ownership and is reclaimed with memo eviction in both policies.
- **The generic benchmark has a separate `peglib_bench_single` target.** It
  compares the two policies without a runtime flag; `--sizes` reports their
  summary, memo-state, LR-frame and Context sizes. The frontend benchmark's
  `--diag-single` covers the standalone parser with either executor, and its
  memory launcher accepts `-DiagSingle`. The generic benchmark's `--capture-lr`
  compares the same typed left-recursive grammar through the tree and capture
  executors.

### Added — an experimental capture executor and frontend memory measurements

- **`G::parse_ast_capture(...)` folds the same grammar from rewindable capture
  records, without materializing intermediate TreeNodes or memoizing rule
  results.** The initial explicit entry covers built-in value leaves, ordinary
  rules, sequences, ordered choices, repetition, optional expressions,
  predicates and commit/attempt. Direct, indirect and mutual left recursion use
  capture seed/grow on active rule frames, retaining the longest body capture
  without introducing rule memoization. Recovery and skippers remain
  unsupported; custom value leaves need a capture adapter. `parse`,
  `parse_tree` and `parse_ast` retain their existing behavior.
- **The Lua frontend has opt-in `LexerMode::capture` and `ParserMode::capture`.**
  `compile_source(..., ParserMode::capture)` uses capture for both lexing and
  parsing; either default tree mode remains available independently. The grammar
  is unchanged. The frontend benchmark's `--capture` switch compares both paths
  with the same Token/AST/diagnostic fingerprints. MSVC measurements and the
  capability boundaries are recorded in `test/perf/FRONTEND_BASELINE.md`.
- **Frontend memory benchmarks measure cumulative allocations, live allocation
  peaks and retained results separately from Windows process peaks.** AST
  formatting and fingerprinting stay in the throughput executable so validation
  strings do not inflate the memory samples. `frontend_paired.sh` supports
  different additional arguments for its two executables and balances AB/BA
  order; an optional round count supports even, position-balanced comparisons.
- **The frontend benchmark has an unmodified Lua 5.4.8 source-to-Proto
  reference.** `yueshi_official_bench` measures `luaL_loadbuffer` and state
  destruction without executing chunks; separate MSVC targets cover its Lua
  allocator and Windows process peaks. `--full-only`, `--workload` and the
  paired script's explicit different-output reference mode align the input
  workloads without comparing AST and bytecode fingerprints as equal outputs.

### Added — owning TokenStream and compact frontend text references

- **The Lua lexer/parser frontend has an owning `TokenStream` with compact
  `StreamToken`s.** `Tokenizer::tokenize_stream()` returns a stream that owns
  the source string and a decoded-text arena (`TextStore`); `StreamToken` is a
  24-byte trivially copyable value carrying a source span and numeric payload or
  an 8-byte `TextRef`. Names and unescaped short strings reference source
  slices; escaped strings append only their decoded bytes to the arena, and
  long-bracket bodies remain source slices. No Token owns a string or has a
  destructor. `Tokenizer::tokenize()` and `Parser(std::vector<Token>)` remain
  as compatibility adapters that materialize owned token strings.
- **The parser grammar consumes `StreamToken` and resolves text through the
  stream's `TextStore`.** `Context<StreamToken, TokenText>` supplies the text
  resolver to actions; `fold_text` materializes each AST name/string once.
  Transient `Name` payloads are moved into consuming fields (`Field`,
  `MethodCall`, `FieldEntry`, `Param`, `Goto`, `Label`, numeric/generic `for`
  variables, locals, `FuncName`), eliminating the second copy. AST nodes still
  own their final strings; the document arena and `TextRef` AST below remove
  that final materialization step.
- **Lua parser output is an owning, slot-free `AstDocument` with `TextRef`
  AST text.** The document shares the `TextStore` and owns stable per-type
  payload slabs. `AstNode`/`Box` are 16-byte, trivially copyable pointer
  variants; `index()` retains its logical-alternative meaning. There is no
  per-node AstSlot or child Box allocation. All AST text fields are 16-byte
  `AstText` views into source/decoded storage, and synthetic `self` lives in a
  document-owned auxiliary store. Lists, function helpers, local-declaration
  carriers and FieldEntry values move through fold without becoming AST nodes.
  `Parser::parse` / `compile_source` return `std::optional<AstDocument>` and
  each parse creates only one document. `AstDocument::memory_usage()` and the
  memory executable's `--ownership` option separate source, decoded text,
  Tokens, AST payload/list capacities, arena overhead and synthetic storage.
- **Closures share the complete chunk owner and release it through GC.**
  `ChunkOwner` contains the AstDocument, upvalue analysis, label caches and
  source name. Main-chunk, nested, load/dofile/package closures and active
  frames share it, covering globals, returned closures and nested loaded
  closures. The old evaluator-lifetime document vector and raw-pointer metadata
  maps are removed; a weak-owner regression test checks release after GC.
- **Final D3 measurements show lower time and retained memory.** Eight-round
  MSVC AB/BA, 20-iteration corpus full against independent `7b1cefb` was
  242.728 → 219.506 ms (-9.6%), with a +0.8% same-executable control. Full
  allocation calls fell 232,416 → 131,176 (-43.6%); full retained bytes fell
  7,011,586 → 5,246,033 (-25.2%), and pre-lexed parse retained fell
  7,011,218 → 4,789,640 (-31.7%). The saved pre-carrier arena executable to
  final revision comparison was -2.6% on corpus full. See
  `test/perf/FRONTEND_BASELINE.md` for directed, memory and ownership tables.
- **Frontend tests cover ownership and compatibility on Windows and POSIX.**
  `peglib_yueshi_frontend_test` checks standalone `TokenStream` lifetime after
  `Tokenizer` destruction, movement, escapes/embedded NUL, trivially copyable
  `StreamToken`, legacy `tokenize()` adapters, AST capacity accounting, and
  tree/capture AST equality. Evaluator regressions cover main/loaded closures
  across runs, returned closures, upvalues and GC owner release. The existing
  yueshi lexer/parser/corpus unit tests are also built as
  `peglib_yueshi_compat_test` on platforms without the POSIX evaluator.

### Changed — capture storage and left-recursive execution

- **Capture records use 256-record segments instead of one reallocating
  vector.** Index links remain stable without the allocation overlap of vector
  growth. A separate instrumented `peglib_capture_stats --capture-stats` reports
  rule evaluations, growth, final reachability, undo storage and the log's
  allocation high-water mark.
- **LR seed references no longer clone a complete root record.** Shared sibling
  links save their previous values; checkpoints include both the record count
  and undo depth so nested choices restore only their own changes. The long-LR
  benchmark retains only records reachable from its final result.
- **A static base/suffix plan handles `root = tail | base; tail = root suffix`.**
  Its suffix graph must not return to the current root or tail. The root remains
  the only LR head and the suffix uses the ordinary rule wrapper and diagnostics;
  right recursion and other cycle shapes keep the general active-frame
  seed/grow path.
- **Rules that cannot re-enter at their starting input position use a single-
  evaluation capture plan.** The type-level left-edge analysis conservatively
  treats rule references as nullable and unknown custom leaves as unsupported
  for the proof. These rules retain their diagnostic LRFrame, quiet/cut behavior
  and capture shape but skip the active-rule chain and seed/grow protocol.
- **Capture ordered choices have conservative FIRST and shared-prefix plans.**
  Provably mismatched branches retain their diagnostic expectations without a
  rule evaluation. Consecutive rule branches sharing one prefix preserve that
  capture and try the original suffixes in order; matcher, nonstandard predicate,
  custom-leaf, commit and LR paths fall back before their side effects.
- **Capture repetitions preflight two-element `ops >> operand` suffixes.**
  When the first part has a known, non-nullable FIRST set, a failed preflight
  records the same expectations without opening and rewinding a sequence/choice
  iteration. Large recursive rule references keep the original repetition plan.
  Successful iterations keep their original capture
  and fold shape. Alternations and predicates whose subtrees contain neither
  cut nor unbounded repetition also omit their Context cut scopes; matchers,
  unknown leaves and nested or recursive rule boundaries remain conservative. Inner
  repetitions retain the outer scope when it is needed as a backtrack floor.
- **Ordinary transparent rules forward their body capture.** Alternation winners
  reuse the internal tag field, reducing an MSVC x64 capture record from 48 to
  40 bytes while preserving the public fold view.
- **Large Lua AST alternatives use selective indirection.** The logical variant
  indices and `holds/get/visit_ast` types are unchanged, while the inline object
  no longer reserves space for the largest statement node. The frontend phase
  benchmark's `--sizes` reports Token, AstNode, Box and capture-record sizes.
- **Element access returns `const value_type&`.** `Context::current()` / `at()`
  and the input-source interface no longer copy an entire Token for an id test.
  Contiguous references point into the input range; paged references remain
  subject to page lifetime and release. Explicit `parse_ast_consuming` and
  `parse_ast_capture_consuming` entries move `tok(...)` and `fold_at()` values
  from mutable contiguous input only after successful recognition. The Lua
  capture frontend uses this to transfer literal/name text into its AST;
  ordinary parse entries retain the input. `fold_value_at()` lets an action
  project a payload directly from a const or consuming reference without an
  intermediate Token copy.
- **Lua Tokens use a compact payload instead of a wide string variant.**
  Numeric values and text share storage, text up to 15 bytes is inline, and
  longer text owns a string. `integer()`, `floating()`, `text()` and
  `take_text()` replace the old `std::get` payload access. Source spans retain
  their size_t representation and Token copies deep-copy owned text.
- **Capture compiles repetitions of single-element void leaves into scalar
  scan loops.** The loops cover character/range/set/predicate/token-id/any
  leaves and retain the same terminating failure, cut scope and backtrack floor.
  Composite expressions, value captures and multi-element line breaks retain
  the generic repetition path.
- **Frontend phase and algorithm-counter benchmarks are available.** The
  `yueshi_frontend_phases` target separates no-record recognition, tree/capture
  recognition, Token/AST fold and destruction. `yueshi_frontend_stats` reports
  real Lua rule evaluations, active-chain visits, frame plans, branch failures,
  rewind operations and capture storage in a separate instrumented build.
  `--rule-stats` aggregates evaluations/failures by rule; MSVC test and benchmark
  targets use `/bigobj` for the larger static-plan instantiation sets.

### Docs — the toolchain table and the record of what was verified

- **README's table of verified toolchains lists Clang 22 only.** It said 17
  as well, while the portability notes in the same file say the library does
  not compile with Clang 17.
- **docs/DESIGN.md's record has the local runs of 2026-12-12 on `main`:**
  GCC through CMake, Release with the whole tree and Debug with ASan/UBSan,
  and MSVC's Debug `ctest`, run directly for the first time.
- **Three citations of the lexical-commit commit name its hash since its
  message was reworded**, `90709e6` for `71caab9`: the change is the same.
- The merge record in docs/DESIGN.md says since when a project that adds
  the repository gets the tests and yueshi off by default.
- Not in this change: the numbers that are measurements (the stack per
  nesting level, a memo entry's size, the parse-time tables of
  `test/perf/BASELINE.md` and the percentages against the previous API)
  date from before the single-pass change and are to be taken again.

### Fixed — a Debug build of the tests fails at an assert instead of waiting

- **MSVC's Debug build of the tests reports a failed assert to stderr, and
  the test fails.** The debug CRT reports an assert in a message box and
  waits for a click: a Debug test program that hit one said nothing until
  `ctest`'s timeout ran out. `test/doctest_main.cpp`, which yueshi's test
  main now includes, sends every report of the debug CRT to stderr. A
  warning does not end the run; an error or a failed assert does, and
  doctest reports the case as crashed. Release builds and the other
  compilers are not touched.

### Fixed — peglib as a subproject of another project

- **A project that adds the repository with `add_subdirectory` or
  FetchContent gets the library alone.** `PEGLIB_BUILD_TESTS` and
  `PEGLIB_BUILD_YUESHI` are off unless that project sets them. They were on,
  so its default build compiled peglib's 30 test targets and yueshi's 28,
  while its `ctest` knew none of them. Both are still on when the repository
  is the top-level project, which is also the only place `enable_testing()`
  is called now.
- **Link `peglib::peglib`.** An alias of the `peglib` target, under a name
  that cannot collide with a target of the consumer's own.
- **The tests find the repository wherever it is in the build.**
  `PEGLIB_PROJECT_ROOT` took the top-level project's source directory, so in
  another project the cases that read the repository's `LICENSE` could not
  find it. `PEGLIB_TEST_DATA_DIR` took the `test/` directory of the checkout,
  and the tests write their temporary files there: it is a directory of the
  build tree now. yueshi's tests looked for doctest in the top-level
  project's `third_party/`.
- **CMake 4 no longer warns the author at `test/CMakeLists.txt`.** The
  closing quote of `"-Wno-#warnings"` stood right before the `>` that ends
  a generator expression.
- Three checks on the build files run with the tests, each with the compiler
  of the build. `warnings_check.cpp` is one plain warning, which must not
  build with the tests' warning flags. The repository, configured as the
  top-level project, must not warn: CMake's warnings to the author are shown
  only there, so a generator expression that is not well formed under GCC or
  Clang would otherwise wait for a developer with that compiler. And
  `test/subproject/` adds the repository to a small project, links
  `peglib::peglib` and runs a parse, after a configure step that leaves the
  tests and yueshi off.

### Changed — CI: the actions at v7, a read-only token, one run at a time

- **Both workflows take `actions/checkout` and `actions/upload-artifact` at
  v7**, their current majors; they were at v4. Every job gets a token that
  can read the repository and nothing else, which is all a checkout needs:
  the jobs report through annotations and one artifact, not through the
  API. And there is one run at a time for a branch or a pull request: a
  newer push to a pull request replaces its older run, a newer push to
  `main` waits for the run before it, so every push to `main` is answered.
  What a job builds and checks did not change. Whether the runs pass is
  known on CI, with the next push.

### Changed — lexical commit makes packrat results independent of the caller

- **Cut no longer crosses rules or searches the caller's choice/repetition.**
  `commit(e)` defines a lexical region; a cut can reach it only through
  sequences, choices and `lexeme`. Crossing a repetition, optional, predicate,
  `attempt` or rule is a compile error. Write `*(commit(x >> cut >> y))` per
  iteration, not `commit(*(x >> cut >> y))`.
- **Parse results are Match, ordinary Fail, or Abort.** `Abort` is a value,
  not `ParseError`. Only `attempt(e)` downgrades it and rewinds. A successful
  commit leaves no effect for its caller. Memo entries therefore contain the
  rule's complete answer; `memo_limit` changes cost, not the result.
- **Recovery is local to the rule.** It handles only the rule's ordinary Fail;
  an outer commit no longer disables it. Use an outer recoverable
  `attempt(inner)` to recover an inner committed failure. During left-recursive
  growth, Abort replaces the provisional seed, and a final recovered success
  invalidates entries computed from the failure seed.
- **Recovery diagnostics come from the final tree.** Recovered subtrees also
  propagate through void rules as diagnostic-only nodes, which folds skip.
  The recovery flag on memo entries, hit-time diagnostic replay and the whole
  undo-log machinery are gone.
- **Ordinary errors are collected in the same single parse.** Immutable
  furthest-failure summaries are published with every memo answer and replayed
  on hits. There is no diagnostic second pass, matcher re-evaluation, event
  journal or quiet/loud rerun. Built-in expectations stay unworded until the
  report is taken; persistent extension sets and owned texts are reclaimed with
  memo eviction. `take_error()` and `take_diagnostics()` do not clear the memo.
- **Left recursion publishes completed rounds, not mutable working state.**
  Each frame separates working and history summaries; Abort and final recovery
  use the same final publication and dependency invalidation as ordinary
  growth. A public parse that used LR invalidates that memo generation before
  the next public parse, so Context reuse cannot freeze an earlier seed-entry
  order. Complex mutual cycles have deterministic diagnostics for a fixed
  entry, but do not promise identical expectation sets under other entry orders
  or memo limits.
- **The skipper is an implicit attempt**, including the leading run, so an
  Abort in it cannot escape into the caller. yueshi's four trailing cuts had
  no remaining failure point and were removed.
- **A bounded repetition that cannot reach its minimum returns ordinary Fail**
  unless its child itself aborted. An outer cut therefore does not incorrectly
  abort choices, optionals or stars opened after that cut.
- Tests cover memo limits, quiet replay, custom diagnostic storage reclamation,
  allocation-free exception unwinding, repeated public LR entries, and five
  compile-fail cases for invalid cut/commit nesting. The allocation-failure
  probe provides sized and nothrow global allocation forms without mixing
  malloc/free with the C++ runtime under GCC and ASan. Benchmarks also cover
  end-of-input failure, ordinary and LR public-entry reuse, and collection of
  position-dependent expectation text.

### Fixed — FileSource seeks with 64-bit offsets: a file of more than 2 GiB is read on Windows

- **`FileSource` positioned with `fseek` and `ftell`, which take a `long`.**
  On Windows, where long has 32 bits, a file of 2 GiB or more opened, and
  its first page beyond that was read out of bounds: a crash in Release, an
  assertion with them on.
- **Positions are 64-bit offsets now**: `_fseeki64` and `_ftelli64` on
  Windows, `fseek` and `ftell` elsewhere, where long has 64 bits on every
  64-bit platform. A file of any size is read. Only a 32-bit POSIX build,
  where long has 32 bits, keeps the limit. The size still comes from
  `std::filesystem::file_size`, as before: taking it from the open file with
  `fseek` and `ftell`, which would have taken `<filesystem>` out of the
  headers, was tried and undone again (docs/DESIGN.md 4.5).
- **A read error on the first two pages is reported**
  (`std::runtime_error`), where it made a shorter file. A read whose
  position cannot be told reads nothing; it used to mark the page as lying
  at a position that does not exist.
- Tests in `file_source_test.cpp`: a file of 2 GiB and a little more, with a
  tail written beyond the mark, is read right at both ends; files around the
  first pages are sized and read right, against
  `std::filesystem::file_size`; a directory is refused; on POSIX a pipe is
  refused. The large file is marked sparse first on Windows, where NTFS
  gives a plain file the whole of its size when it is grown: the added range
  is a hole and takes no space. On the headers before this change the case
  of the large file crashes on Windows.

### Docs — what a paged input costs; the review's "three times slower" was mis-measured

- **The review recorded `FileSource` as three times slower than a
  contiguous input on GCC. That was wrong**: the input file stood on a
  Windows drive under WSL, where every page read is a slow call. The same
  binary, with the file on a Linux filesystem, parses a cut-per-statement
  input 6 to 13 % slower than from memory (5 to 8 % on MSVC). Reading an
  element through a `FileSource` on its own costs 4 to 6 times a plain
  read; in a parse that is a small part of the work.
- **Each page is one `fseek` and one `fread` when it is first touched.**
  Where those are slow (a network share, a Windows drive under WSL) the
  page misses dominate: three to four times slower there with 4 KB pages,
  1.4 times with 64 KB. The README says how to choose a page size. The
  engine is unchanged.

### Fixed — the headers compile under /W4 /WX without `_CRT_SECURE_NO_WARNINGS`

- **A consumer that copies `include/` could not build with MSVC `/W4 /WX`**
  a unit that instantiated `FileSource`: C4996 on `std::fopen`, an error
  under `/WX`. Only the CMake target defined `_CRT_SECURE_NO_WARNINGS`, and
  nothing said so. At the default warning level MSVC reports nothing, under
  `/W4` a warning; Clang for Windows reports the same call as
  `-Wdeprecated-declarations`.
- **The warning is scoped away in the header**, around that one call
  (`#pragma warning` under `_MSC_VER`, which clang-cl defines and honours).
  The define is gone from the `peglib` target: a project that linked it no
  longer gets the define in its own translation units, so its code keeps the
  warnings it writes. peglib's tests are compiled under `/W4 /WX` without
  the define now, the way such a consumer compiles the headers.

### Fixed — from_file takes the user data by value, as the Context constructors do

- **`from_file(path, data)` did not compile when `data` was an lvalue**, a
  `const` lvalue or a string literal: the Context it built was
  `Context<char, Data&>`. A prvalue went through, which is what the one test
  of it used.
- **What is passed names the type of the data**, as with
  `Context{input, data}`: `from_file(path, data)` is the Context that
  `Context{input, data}` is. An lvalue is copied; a move-only lvalue is
  refused, as the constructor refuses it.
- Tests in `context_test.cpp`.

### Docs — a token stream used with a recovery has no EOF token in it

- **A recovery knows one end: the end of what the Context holds.** In a
  stream whose last element is the EOF token, as the README's token example
  ended, that token is one more element to the scan. A rule that fails there
  is "recovered" by taking it, so `*stat >> eof_token` fails on every input,
  valid or not, and since the parse fails it reports nothing. The README's
  example ends with `eof` now, and Error recovery says why: leave the EOF
  token out of what the Context holds. yueshi does. Without a recovery an
  EOF token in the stream is an ordinary token and can be matched.
- Tests in `recover_test.cpp` hold recovery on tokens to the end of the
  input: a statement list ends there without a diagnostic.
- The engine is unchanged.

### Fixed — a token leaf can say which token it expected

- **Every `tok_is` leaf reported `<token>`**, so the errors of a token
  grammar could not say whether a number, a `'+'` or the end marker was
  expected. **A `tok_is` takes an optional name**:
  `tok_is<Token, int>{TK_NUM, "a number"}` is reported as `<a number>`;
  without one it is still `<token>`. A project's wrapper (`tok_id`) can
  give each id its name.
- **A token matched by value printed `<<token>>` without a `to_display`
  hook**: the placeholder came with its brackets and was wrapped again. It
  is `<token>`, as the README says.
- Tests in `token_test.cpp`.

### Fixed — recover_predicate takes what pred takes

- **A predicate taking the element by `const` reference did not compile**
  (`[](const Token& t)`), nor one taking it by a non-const reference, a
  generic one (`[](const auto&)`), a functor with a `const&` parameter, or a
  function pointer, which `pred()` accepts. The element type was deduced
  from the lambda's parameter type, with references left on it.
- **What is required is that the predicate is callable as
  `bool(const Element&)`**, with the Context's element type, whichever way
  it names it. The spec keeps the callable (`RecoverPredicateSpec<F>`,
  `predicate_type`), and the rule entity makes the call for its Context's
  element type (`RuleEntity`), so the check and the call are where the rule
  meets the Context. As with `pred`, an implicit conversion is accepted: a
  predicate taking `int` can be used over characters.
- **A spec converted to plain `RecoverSpec`** keeps the call made for the
  element type the predicate was written for, checked by a type key as
  before (`element_type` names it; `void` for a generic predicate). The call
  of a generic lambda, or of a function pointer, cannot be made without the
  Context, and the rule entity rejects such a spec.
- The must-not-compile case for a mismatched element type is written with a
  token type now: `[](int c)` over characters is a valid predicate.
- Tests in `recover_test.cpp`.

### Fixed — sync_set matches a token by its id, and a spec that cannot match does not compile

- **`sync_set` never matched on a token stream.** The set was compared with
  the whole token, so the scan ran to the end of the input and took every
  statement after the bad one with it: over a list of two statements, one
  bad, `sync_set({';'})` left one statement where a predicate spec left
  two. An enum element type, which the builder accepts, behaved the same
  way, and so did `recover_eol()` over tokens. Nothing said so: a grammar
  does not know the Context's element type, and nothing checked where the
  two meet.
- **A token is compared by its `.id`**, the convention `tok_is` matches by;
  an integer or an enum is compared as it is.
- **What cannot match does not compile**, where the rule meets the Context:
  `sync_set` over an element that is neither an integer, an enum nor a
  token with an `.id`, and `recover_eol` over anything but a character
  stream. For that `sync_set` and `recover_eol` return types of their own
  (`SyncSetSpec`, `EolSpec`), which `PEG_RECOVER` keeps, as it keeps a
  predicate's spec. Assigning either to a `RecoverSpec` still works, and
  then the check is not made.
- Tests in `recover_test.cpp`; two cases in `test/compile_fail/`.

### Fixed — a recovery's diagnostic goes with the match when it is undone

- **A recovery in a branch that was backtracked left its diagnostic
  behind.** The diagnostic was recorded when the recovery happened, while
  actions run for the matches that stand. `(stmt >> '!') | +alpha` on
  `"ok;"` parsed, with no recovered node in its tree and one diagnostic in
  `ctx.diagnostics()`. On two sets of 300 random grammars with recovery
  (72,600 parses), the same recovery was reported twice in 817 parses and
  the diagnostics were out of the order of the input in 1,286.
- **The diagnostics follow the matches now** (DESIGN.md I12). A recovery's
  diagnostic stays only if nothing undoes the match: a branch that is given
  up, an iteration that fails, the operand of a predicate, a rule that fails
  after it, a run of a left-recursive head's body that fails or does not
  grow the match, the run of the skipper, and the whole parse. What is left
  after a parse is one diagnostic per recovery that stands, in the order of
  the input; a parse that fails reports none. On the random grammars every
  outcome is as before, no diagnostic is reported that was not before, and
  neither happens any more.
- **A recovered match found in the memo reports again**
  (`RuleState::recovered`): the match may have been undone since, and its
  diagnostic with it. Taking the diagnostics still drops the memo (I10).
- **What it costs.** Nothing until the first recovery in a Context
  (`recoveries()`); until then each rule application, scope and iteration
  reads one flag. The marks live on the cut scopes, the LR frames and one
  member for the skipper, so nothing new stays alive across a recursive
  call. The five benchmark workloads have no recovery: medians over code
  layouts are 1.00, 1.01, 1.02, 1.01, 1.00 on GCC (five layouts, the median
  of eight rounds each) and 1.02, 0.96, 1.01, 0.97, 1.00 on MSVC (four
  layouts, each run pinned to one processor). A first form that took a mark
  at every scope unconditionally was a steady 3-6% slower on GCC: one more
  local alive across each call, in the loops that run once per character.
- Tests, seven cases in `recover_test.cpp`, one per place a match is undone;
  five of them fail on the previous headers.

### Fixed — nothing is expected from the operand of `!e`, nor from the skipper

- **A failure offered what the grammar forbids there.** The failures
  recorded inside the operand of `!e` stayed in the expected set, whether
  the predicate succeeded or failed: `name = !keyword >> alpha >> *alnum`
  on `"= 5"` said `expected keyword, name, "else", "if", "then" or
  <letter>`. It says `expected name or <letter>` now, and `expected name` on
  `"if x"`. `predicate_parse` has the operand evaluated with failures quiet
  (`Context::quiet_failures`): `record_failure` keeps nothing of it, and its
  lazy form builds no string. `&e` is as it was: when it fails, what `e`
  expected is what was expected.
- **And every failure of a grammar with a skipper said `<blank>`.** That
  there is no blank to skip is not something a failure should offer. The
  skipper runs with failures quiet too, which closes TODO's first open item.
  README's first grammar now says `expected <digit>` on `"x = ?"` and
  `expected an assignment or <letter>` on `"= 5"`. It is faster for it: the
  skipper came up empty at every joint, and each time built a `"<blank>"`
  item to throw away. 200,000 statements with a blank skipper parse in 97 ms
  where they took 123, and 2.1 MB of JSON with a skipper in 479 where it
  took 526.
- **The memo's part.** A rule evaluated with failures quiet is in the memo
  with nothing expected of it. Used outside, it runs again, and is expected
  there (`RuleState::quiet`); without that, `(!num >> ident) | pair` on
  `"= "` would lose `<digit>` within one parse. It happens once per entry,
  and only where a rule is tried inside a `!e` operand and then outside at
  the same position: 2 of 700 random grammars allocated more nodes for it
  (251 to 441, 194 to 257), with every outcome as before. The quiet check
  sits on the paths that would keep a record, so a failure behind the
  furthest one costs nothing more. The five benchmark workloads, which have
  neither `!e` nor a skipper, do not show the change: medians over code
  layouts of 0.95 to 1.00 on GCC and 0.99 to 1.00 on MSVC, with each MSVC
  run pinned to one processor (DESIGN.md 5.21 says why). Rule names stay in
  the expected set as they were. DESIGN.md I11; tests in `error_test.cpp`,
  three cases.

### Fixed — taking a report drops the memo with it

- **A later parse on the same Context reported nothing, or less, after its
  report was taken.** A report comes of running rules, and a memo hit runs
  nothing; `take_error()` and `take_diagnostics()` took the report and left
  the memo. On one Context, after `take_error()`: the same failing rule
  reported nothing, where the first parse had said `1:1: expected an
  assignment or <letter>`; a rule parsed before an enclosing one hid its
  failures, `1:1: expected a statement` where a fresh Context says `1:3:
  expected <digit>`; a rule that succeeded hid what the alternatives inside
  it expected, `1:4: expected <end of input>` where a fresh Context says
  `expected '!', <digit> or <end of input>`; and after
  `take_diagnostics()`, a parse with three recoveries reported none. The memo
  goes with the report now (DESIGN.md I10): a later parse runs its rules
  again and reports what a fresh Context does. Tagging only the failures
  would leave the last two.
- **Interface.** `take_error()` and `take_diagnostics()` drop the memo when
  they take something, so they are for between parses, as `clear_memo()`
  is, and a parse that follows them on the same Context finds nothing
  cached. Nothing changes on the parse path, or for one parse per Context;
  after a failed parse the memo goes with the report. Tests: two cases in
  `error_test.cpp`, one in `recover_test.cpp`.

### Fixed — the memo gives memory back by what can still rewind, not by cuts

- **The memo never shrank inside a repetition.** Entries were swept from the
  lowest committed cut of the parse on, and a repetition's cut scope is the
  whole repetition: in `*(statement)` the floor never moved, with a cut in the
  statement or without. 200,000 statements of `stat = name '=' cut digits ';'`
  left 79 MB behind, 200,000 entries; yueshi's Lua grammars held 26 KB per
  statement in the lexer and 2.8 KB per token in the parser. The floor is now
  the lowest position the parse can still be rewound to (DESIGN.md I9): an
  alternation to its start until a cut commits it, an unbounded repetition
  never behind the end of an iteration that matched, a bounded one and a
  predicate to where they started, a growing left-recursive rule to where it
  grows from. It is read off the open scopes and the growing heads, and no
  scope event looks at the memo: it is swept when it has doubled since the
  last sweep, as before. `*(statement)` drops each statement behind it, cut
  or no cut: the memo peaks at 66 entries where it held 200,000, the parse
  holds 12.7 MB instead of 79 and takes about a third of the time, teardown
  included. Nothing is parsed twice for it: on 700 random grammars (44,100
  parses over cuts, predicates, bounded and unbounded repetitions and left
  recursion) every outcome and the number of nodes are the same as on the
  previous headers, and `rule_state()` asserts in debug builds that a rule is
  never applied below the floor. A `FileSource` releases its pages at each
  cut, as before. yueshi's Lua grammars on 20,000 statements: the lexer holds
  150 MB instead of 500, the parser 385 MB instead of 672. Tests in
  `invariant_test.cpp` (`I9: …`, three cases).
- **A choice that could still backtrack past a committed cut lost what lay
  below the cut.** Those entries were dead for the cut's scope only; when the
  choice did backtrack there, the rules ran again. They now stay until the
  choice itself can no longer rewind there (`a choice may backtrack past a
  committed cut` counts the runs).
- **The position nodes of the memo come from a pool of the Context.** A sweep
  now lets positions go during the parse, and on the heap that is a free per
  node where the whole memo used to be freed at once when the Context died:
  the arith dense benchmark lets 3,300 positions go per parse and took 12%
  longer on GCC for it. With the pool (`NodePool`, `PoolAllocator`) taking a
  position and letting one go are list operations. It pools the position
  nodes only: the entries at a position keep the ordinary allocator, because
  giving them the pool's costs a pointer in every position node, 9% more
  memory on a grammar the floor cannot help, for no measured gain. A block
  holds a position node (80 bytes with libstdc++, 88 with MSVC's library), so
  a position takes no more than it took on the heap; the pool keeps its peak,
  which is bounded with the memo. DESIGN.md 4.4 and 5.19.
- **What it costs and gains.** The five benchmark workloads against the
  previous headers, each the median over code layouts (five on GCC, with
  `-falign-functions` 16 to 128; four on MSVC, with pad functions before the
  engine's code), each layout the median of alternating runs (three rounds on
  GCC, five on MSVC): GCC 0.88, 0.91, 0.95, 0.91, 0.98 and MSVC 0.90, 0.88,
  0.75, 0.94, 0.75, for json wide array, json deep nest, arith dense
  (backtrack), expr left-recursive and lua chunk. Nothing is slower by more
  than the noise; the gains that matter are on the grammars that move
  forward, above. One build's number moves by 10-20% with code placement, on
  either side, which is why these are medians over layouts; an earlier form
  of the floor, computed at every scope event, was 10% slower on expr
  left-recursive and is not the one here. `test/perf/BASELINE.md` is not
  re-baselined.
- **Interface.** `Context::init_cut()` takes the kind of scope it opens, an
  alternation when not said; `Context::reset_cut_floor()` is gone, the floor
  is read off the open scopes and has nothing to restart. What a grammar
  writes is unchanged. `memo_count()` and `memo_limit()` are new (below).

### Changed — the skipper's match is not a rule application

- At every joint the skipper went through `RuleEntity::match`: a memo entry
  (three heap blocks) and a node each time, for a match nothing is read back
  from. With a skipper of one blank, 200,000 statements held 561 MB where the
  grammar without a skipper held 79, and took 2.1 s where it took 0.25 s.
  `run_skipper()` runs the skipper's body alone (`RuleEntity::skip`): no
  entry, no node. The rules the body refers to are applied as usual. With the
  memo change above the two grammars now hold the same 12.7 MB, and the one
  with the skipper takes 0.2 s. On 2.1 MB of JSON, a skipper cost as much as
  threading an explicit `ws` rule (2.3 s against 2.6 s); the skipper grammar
  now takes 0.9 s and holds 242 MB instead of 566. DESIGN.md 4.4 says what,
  5.18 what to know.
- **Interface.** `node_count()` no longer counts the skipper's matches. A
  left-recursive skipper rule is not supported: a re-entry is told by the
  rule's own memo entry, which it does not have now, so it would match one
  step and stop. What a grammar writes is unchanged, and the tests there were
  pass as they are.

### Added — `Context::memo_limit`

- `ctx.memo_limit(n)` keeps the memo near `n` entries, `ctx.memo_count()` is
  how many it holds, `Context::no_memo_limit` is the default. The floor is
  exact and cannot help a grammar whose outer choice or optional stays open
  across a whole container, JSON's shape, early cut or not: there the memo
  still grows with the input. Over the limit the entries at the lowest
  positions go. That is not exact: a choice that does rewind that far parses
  the rule again, with the same result, so a limit trades the linear-time
  bound for memory, for grammars that backtrack farther than the limit. The
  entries of rules being evaluated stay, and so does everything from the
  lowest left-recursive head's position on. Tests in `invariant_test.cpp`:
  under `memo_limit(64)` the tree is the unlimited parse's and the count
  stays within 64; a growing head runs as often under `memo_limit(1)` as
  without it. DESIGN.md 5.17.

### Fixed — a rule's match depends on nothing but the rule and the position

- **A rule's match no longer depends on the state of the Context.** `lexeme()`
  switched a flag on the Context, and the memo is keyed by
  `(position, rule entity)`: a rule matched inside `lexeme()` and the same
  rule matched outside it read each other's entries. One parse of
  `(lexeme(word) >> '!') | (word >> ';')` on `"ab cd;"` failed: the first
  branch left `word`'s match under `lexeme()` ("ab") in the memo, and the
  second branch found it. Whether a joint skips is now part of the type of
  the bound expression: the containers with joints take a leading
  `bool Skip` (`seq<Skip, A...>`, `star<Skip, A>`, `plus`, `opt`, `times`),
  `bind_expr<G, Skip>` opens `lexeme(e)` into `e` bound to skip nothing, and
  a rule reached inside `lexeme()` and elsewhere is two rule entities, so
  two memo namespaces. The skipper's own entity is bound to skip nothing:
  its joints cannot call it again, and the reentrancy guard is gone. A rule
  has one rule number for all its entities (`detail::rule_number`). DESIGN.md
  I8 is the invariant, 4.4 says how, 5.16 what it costs. Regression test in
  `skipper_test.cpp` (a rule inside `lexeme()` and outside it does not share
  a memo entry).
- **No test had a skipper with a joint or a rule reference in its body**,
  which is what the guard was for. `skipper_test.cpp` has one now
  (`skip = *(space | comment)`, block comments); it passes on the old
  headers too.
- **Interface.** `Context::skip_enabled()` and `skip_enabled(bool)` are gone.
  The containers' type names take the leading `bool Skip`, and `lexeme` has
  `map_children` but no `rebuild`. What a grammar writes is unchanged:
  yueshi builds without a source change.
- **What it costs.** A rule that `lexeme()` covers has its body bound twice,
  so the bound on compile time and code is two times; a grammar that does
  not use `lexeme()` pays nothing. Measured on a generated grammar of
  mutually referencing rules with every rule inside `lexeme(r0)`: MSVC 1.75
  and GCC 1.72 at 60 rules, GCC 1.9-2.1 at 150; the grammars of this
  repository compile in 0.92 to 1.03 of the time. Parse time has no
  systematic change (five workloads, both compilers, 0.96-1.06, the sign
  moves with function alignment). On MSVC the limit that comes first is
  the object file's 32767 sections (C1128): that grammar hits it between
  60 and 150 rules, where the flag took it to 150-200; `-bigobj` lifts
  it, and nothing reached C1202 up to 300 rules. The repository's own
  units are at 32-70 percent of the limit.

### Fixed — after the first run of CI

- **The workflows work on GitHub's runners.** `cmake --build -j` without a
  number is unbounded for Makefiles: every translation unit at once, about
  1 GB each and more under the sanitizers, more than a 16 GB runner has. No
  Linux job of `build-test` got through Build in the first run. The builds
  take `-j 3`, the sanitizer and clang-tidy jobs `-j 2`. The Windows job set
  `CC=cl` without a developer environment and failed in Configure; it uses
  the Visual Studio generator now, which finds the toolchain itself. coverage
  runs on pull requests too, so its gate holds before a merge. With that, GCC
  15, Clang 22 and MSVC v145 pass in Debug and Release on CI, the GCC 15
  ASan/UBSan job passes, and so do `clang-format` and `coverage`.
- **Clang 17 is not supported, and no longer built.** It rejects `lexeme(e)`
  in the grammar base class: a class template argument deduced from a
  parenthesized aggregate initialization (C++20). GCC 15, MSVC and Clang 22
  take it. Clang 22 is the one Clang in the matrix; where between 17 and 22
  the library starts to compile has not been tested.
- **A failed job shows what failed as annotations.** A `What failed` step
  runs the step that failed a second time and attaches its first diagnostics
  to the run, so they are in the summary without opening the log.
- **Parameters and locals of the headers' non-template functions end in an
  underscore** (`SourceMap::locate(std::size_t offset_)`). MSVC `/W4`
  reports C4459 when one hides a global object of the including translation
  unit, an error under `/WX`. Measured with every lower-case identifier of
  `include/` as a global in front of all 20 test units: only non-template
  functions are reported, 74 places in `sourcemap.h`, `diagnostic.h`,
  `grammar.h`, `context.h` and `leaves.h`; templates never are, so `ctx`,
  `node` and `sp` stay as they were. All 74 are renamed, together with the
  rest of their functions' parameters and locals, and the same reproducer
  reports none. README's portability notes no longer ask anything of the
  user's global objects.
- **`meta/peg.peg` and `test/lua_syntax` are deleted.** They were data for
  the text grammar compiler that the previous API removed (below); nothing
  referred to them.
- **The `clang-tidy` job runs the clang-tidy it installs.** It installed
  `clang-tidy-22` and then took the first `clang-tidy` on the runner's PATH,
  the image's own, older copy: it reported a deleted constructor as hiding
  the move constructor, which the check stopped doing in LLVM 19. The
  workflow names the binary (`CLANG_TIDY_EXE`), and the configure step
  prints the one the build runs. With that and the five places below, all
  ten jobs of the two workflows pass on CI (2026-12-05).
- **clang-tidy 22's findings in the headers, five places.** Two
  `std::lock_guard`s are `std::scoped_lock`s; `skipper_of` is no longer
  `noexcept`, since its first call builds a rule entity and that constructor
  can throw; and two reports are false positives that stay, with `NOLINT`:
  `to_dot`'s walk is an index loop because a walker appends to the vector
  being walked, and `elem_eq` already casts both operands to one unsigned
  type.
- **`.clang-tidy`'s header filter matches on Windows.** The first separator
  of a header path is a backslash there (`include\peglib/grammar.h`), which
  `include/.*` did not match, so a local run on Windows showed no header
  diagnostic at all, through the whole redesign. The filter is
  `include[\\/].*` now.

### Changed — the redesign is complete: this is the library (phase 5)

- **`#include "peglib.h"` is peglib.** The grammar interface of
  [docs/DESIGN.md](docs/DESIGN.md) — `struct PEG_GRAMMAR(Name, NodeType)` with
  `RULE`, `ACT` and the `PEG_*` lines — is the library, and the previous API
  is gone (below). The headers that lived in `include/peglib/v2/` moved up to
  `include/peglib/`.
- **`PEG_GRAMMAR(Name, NodeType)` takes a node type with commas**
  (`PEG_GRAMMAR(KeyValues, std::map<std::string, std::string>)`), as a
  `RULE`'s declared result type always did. The README's first draft did not
  compile because of it.
- **yueshi's lexer and parser are peglib grammars**:
  `yueshi/include/lua/lex_grammar.h` (13 rules, result type `Token`, the
  whole input in one parse) and `parser_grammar.h` (65 rules, the same rules
  in the same order as before). Over the official Lua 5.4.8 test suite and
  35 other files, the token streams and the ASTs are byte for byte what the
  old front end produced, and the diagnostics keep their positions and their
  `near '...'` texts. What differs on purpose: an out-of-range escape in a
  string stops the lexing right there, so the tokens read before it are not
  returned; and the `expected ...` lists name rules (`ws`, `string_short`,
  ...) where they said `<terminal>`.
- **The benchmark harness is written with grammars** and reports a third
  number next to ns/parse and MB/s: the nodes one parse allocated. On MSVC
  it links with an 8 MB stack, because the default 1 MB overflows on the
  json deep nest workload. `peglib_bench --depth N [N ...]` runs that
  workload at the given depths and so measures time per nesting level and
  where the C++ stack runs out; `test/perf/paired.sh` runs two benchmark
  builds alternately and prints the medians. A build with AddressSanitizer,
  and MSVC's unoptimized Debug configuration, takes a 500-level nest by
  default: 1500 overflows even with 8 MB there.
- `test/perf/compile_time.cmake` measures how long the grammars of this
  repository take to compile. `test/perf/BASELINE.md` holds those numbers,
  the comparison with the previous API, and the C++ stack a nesting level
  takes.
- **`test/compile_fail/check.cmake` is in the repository.** The `*.cmake`
  ignore rule had kept it out since phase 4, so the must-not-compile tests
  could not have run from a checkout.
- README.md and TODO.md are rewritten for this API, DESIGN.md records how
  every phase ended, and the CI check that the headers are ASCII-only now
  covers all of `include/` (the umbrella header sits outside `include/peglib/`).

### Removed — the previous API (v1)

- `Grammar.h`, `Rule.h`, `NonTerminal.h`, `Terminals.h`, `Combinators.h`,
  `Parser.h`, `ParserFwd.h`, `Context.h`, `InputSource.h`, `FileSource.h`,
  `ParseError.h`, `Recover.h`, `ResultType.h`, `SourceMap.h`, `Concepts.h`
  under `include/peglib/`: the runtime `Grammar<>` builder, `g["name"] = body`,
  `set_action`, `on_match`, `set_skipper`, `set_recovery`,
  `undefined_rules()`, `unreachable_rules()`. DESIGN.md section 7 lists what
  replaces each of them.
- Their tests (the ones about the engine were ported; the ones about the
  builder itself have no subject left), and the separate `peglib_v2_*`
  targets. There is one `peglib_test`, `peglib_json_test`, `peglib_lua_test`
  and `peglib_tidy_check`; the must-not-compile cases are
  `peglib_compile_fail_<case>` under `test/compile_fail/`.
- yueshi's `lex_conv.h` and `parser_conv.h`.

### Fixed — the engine, found while measuring phase 5

- **A cut could still truncate left recursion.** The phase-3 fix kept the
  memo entry of a rule that was being evaluated, but decided which
  positions could hold one from the LR stack, and that inference was wrong
  as soon as the cut's choice sat in a sub-rule of the left-recursive body
  (`E = (E '+' C) | n` with `C = (B cut) | n`: `"1+2+3+4"` parsed as
  `"1+2"`). A memo entry now says itself whether its rule is being
  evaluated, and eviction leaves such entries alone wherever they are.
  yueshi was not affected: its expressions use repetition, not recursion.
- **Every cut swept the whole memo**, and on deeply nested input each sweep
  walked the LR stack. Time grew with the third power of the nesting depth:
  parsing the json deep nest input alone (a probe in a translation unit of
  its own) took 30 ms at depth 1500 and 8 s at depth 12000 (v1: 16 ms and
  4.7 s). The sweep is now amortized — the memo is swept when it has doubled
  since the last sweep — and the same probe takes 1.2 ms and 14 ms, linear in
  the depth. The input pages are still released at every cut.
- **Every rule ran its body twice** (v1 did too): the second run could only
  confirm the first, and after a cut it could re-parse a subtree whose
  entries the eviction had just released. An ordinary rule now runs its
  body once; a left-recursive head once per growth step. A `matcher` in a
  rule body is therefore called once per match.
- Memo entries are handed to rules by reference (`MemoHit::state`):
  `update_rule_state`, `memo_get` and the growing-head index are gone, with
  them the hash lookup every memo hit made in that index.

### Changed — found while moving yueshi to the new API

- **A rule may be named like another rule's label, action or recovery
  spec.** yueshi's grammar has `stat` and `stat_label`; the tag found the
  rule where it looked for `stat`'s label. A rule handle is now told from
  those members by its type. (`stat_label` still cannot be a rule next to
  a `PEG_LABEL(stat, ...)` line: that is a redefinition.)
- `Context::node_count()`: how many nodes a Context has allocated. The
  benchmark harness reports it.

### Added — the value side of v2: typed actions, `parse_ast`, `to_dot` (phase 4 of the redesign)

- **`ACT(name) = lambda;`** gives a rule a typed action. It is called with
  the body's results positionally
  (`[](auto& ctx, peg::Span, A first, std::vector<A> rest) -> Result`; the
  `Context&` and `Span` parameters may be omitted), and only for the matches
  of the final tree, never for a backtracked one. The signature is checked
  where the rule is used, by invocability, so `const T&` parameters are
  fine. An action may throw; `parse_ast` clears the memo first and the
  Context stays reusable.
- **`G::parse_ast(G::rule, ctx)` and `G::parse_ast(ctx)`** return
  `std::optional<the rule's result type>`. The tree is parsed as pure
  structure and folded once afterwards, dispatched on types: no
  `std::function`, no `on_match`, no producer pointer. Move-only result
  types compose. A rule without `ACT` is its body's value; a helper rule
  with another type declares it (`RULE(elements, std::tuple<...>)`).
- **`G::to_dot()` and `G::to_dot(G::rule)`**: the Graphviz picture of the
  rules reachable from the start rule, in v1's format.
- **`struct PEG_GRAMMAR(Name, NodeType)`**: the user writes the `struct`.
  clang-format then sees a class and keeps `RULE` lines on one line.
- **Long chains are linear.** `a | b | c ...` and `a >> b >> ...` can be as
  long as a lexer's operator table, and far beyond it (the tests have a
  64-branch alternation and a sequence of 40 children): children are stored
  in a flat list, where appending copies the old list as it is.
- **`test/v2/`**: typed actions, aliases, the skipper, `to_dot`, matchers,
  token-stream grammars, `char32_t` and streamed values ported to v2, and
  the examples as v2 grammars — `peglib_v2_json_test` (a JSON DOM through
  actions, with a skipper) and `peglib_v2_lua_test` (a Lua lexer as a
  `Token` grammar, and a subset of Lua's grammar with left recursion).
- **"Must not compile" tests** (`test/v2/compile_fail/`): a rule referenced
  under a wrong name, a rule defined twice, a missing start, `ACT` /
  `PEG_START` / `PEG_LABEL` before or without their rule, an action that
  does not fit its rule (also when the rule is not the start), an
  alternation whose branches disagree, a capturing action, a
  `recover_predicate` for another element type, another grammar's rule
  handle, a lone character as a body, a value leaf without `fold`. Each is
  built by its own ctest test, which wants the failure and the diagnostic
  the file names.

### Fixed — found while building the value side

- The `static_assert` that compares a `recover_predicate`'s element type
  with the Context's never ran: the spec comes back by reference, the
  reference was not stripped, and the check was skipped. A must-not-compile
  test caught it.
- A recoverable rule that failed at the very end of the input made an empty
  "recovered" match and reported a diagnostic for it. Inside `*` or `+`
  that was a false error at the end of every input (v1 behaves the same).
  At the end of the input a rule now fails plainly instead of recovering.
- MSVC gave `C1202` ("recursive type or function dependency context too
  complex") on a 32-branch operator table as soon as the translation unit
  held one more grammar of ordinary size. `std::tuple_cat` rebuilt the
  children through a constructor that recurses over every element at every
  `>>` and `|`, and that cost accumulates per translation unit. Children
  now live in a flat list, with no recursion; the same lexer compiles next
  to sixteen such grammars.
- The fold called `fold_expr` ahead of its declaration, which Clang rejects
  (argument-dependent lookup cannot find it). clang-tidy found it.
- Two more that only Clang sees (the test targets are `-Werror` there, as
  on the GCC/Clang CI builds). `PEG_LABEL` and `PEG_RECOVER` ended in a
  semicolon of their own, so the user's semicolon made an empty declaration
  in the class (`-Wextra-semi`). A `static constexpr` member of the macros'
  that was never read was reported as unused
  (`-Wunused-const-variable`) in a grammar with internal linkage, as in an
  anonymous namespace. No macro ends in a semicolon now, and the data
  members the macros generate carry `[[maybe_unused]]`. There is no Clang
  compiler on the machine these were built on: they were found by running
  Clang 22's front end (clang-tidy with its checks off) over every v2 test
  file.

### Added — the v2 engine kernel, behind the new interface (phase 3 of the redesign)

- **`include/peglib/v2/`**: the engine kernel ported behind the compile-time
  grammar interface of [docs/DESIGN.md](docs/DESIGN.md). A grammar is a
  class — `struct PEG_GRAMMAR(Name, NodeType) { RULE(r) { return body; }; PEG_START(r); };`
  with `PEG_SKIPPER`, `PEG_LABEL` and `PEG_RECOVER` as extra lines — and
  bodies use `>>`, `|`, `*` `+` `-` `n*e`, `!`, `&`, `cut`, `lexeme()` and
  constexpr leaves. The entries are `G::parse`, `G::parse_tree` and
  `G::parse_string`. Rules go in any order and need no name list; a rule
  referenced under a wrong name, or an alternation whose branches disagree
  on a result type, does not compile. The value side (`ACT`, `parse_ast`,
  `to_dot`) came with phase 4, above.
- **Node contract (invariants I3 and I4 of the design).** An expression
  produces a node iff its result type is non-void, a container's children
  are exactly the nodes of its non-void children, every rule match owns its
  node and a memoized node is never rewritten. A recovered match is a
  flagged marker node instead of a null tree.
- **`RecoverSpec` no longer depends on the element type.** `sync_set`,
  `recover_eol`, `recover_eof` and `recover_predicate` can be written in a
  grammar, which does not know the Context's element type yet.
  `recover_predicate` keeps that type in its own type
  (`RecoverPredicateSpec<E>`), so a predicate written for another element
  type is a compile error.
- **`test/v2/`**: the engine-level tests (context, parser, error, recovery,
  both left-recursion suites, streaming, file source, source map, negative
  paths) ported to the v2 interface as `peglib_v2_test`, plus the invariant
  tests for I3 to I6 and regressions for the fixes below.
  `test/v2/tidy_check.cpp` (target `peglib_v2_tidy_check`) gives clang-tidy
  a v2 translation unit.
- The two generations coexist: same namespace `peg`, so no translation unit
  includes both; v2 sits in a subdirectory because Windows file systems do
  not distinguish `Context.h` from `context.h`.

### Fixed — in the v2 engine kernel

The v1 headers keep these bugs until they are deleted in phase 5.

- **A cut inside a left-recursive rule's body truncated growth.** Closing
  the cut's scope evicted every memo entry before the cut, including the
  head rule's own seed, so the growth loop stopped after its first
  iteration: `E = (E '+' cut n) | n` parsed `"1+2+3+4"` as `"1+2"`. Entries
  of rules still being evaluated at their position now stay.
- `0*e` ran its child like `*e` instead of matching empty.
- `+e` swallowed a cut-committed failure of its first iteration where
  `e e*` escalated it.
- A cut inside `!e` or `&e` committed the enclosing branch.
- After the entry swallowed a cut-committed `ParseError`, or an exception
  left a parse, the Context kept left-recursion frames, a growing head and
  partial seeds. It is now consistent and reusable.
- `SourceMap::offset_of(line, 0)` underflowed; it returns `npos`.

### Changed — yueshi lives in this repository; headers are ASCII-only

- **yueshi merged in.** The Lua 5.4 frontend built on peglib moves from its
  own repository (where it consumed peglib as a submodule) to `yueshi/` in
  this one, as a single squashed commit of jiarui/yueshi @ 2fb8b36. It still
  uses the current API. It links the top-level `peglib` target, and
  `PEGLIB_BUILD_YUESHI` (default `ON`) skips it for consumers embedding
  peglib. It needs POSIX (`ucontext.h` for coroutines, `unistd.h`,
  `sys/wait.h`) and has no Windows port, so its directory contributes no
  targets under MSVC and the Windows CI jobs build peglib's tests only.
  Its `YUESHI_ENABLE_SANITIZERS` option is gone —
  `PEGLIB_ENABLE_SANITIZERS` covers the whole tree — and its CI matrix is
  merged into `build-test`: GCC 15, Clang 17, Clang 22 and MSVC v145, each
  in Debug and Release, plus a GCC 15 Debug + ASan/UBSan job on every push
  and pull request (replacing the push-only sanitizer job).
- **Library headers are ASCII-only.** MSVC reads source files in the
  machine's code page unless `/utf-8` is given; an em-dash in a header
  comment is C4819 on a zh-CN machine (code page 936), an error under
  `/WX`. They are now `-`, `->`, `=>`, `<->`, `>=`, and CI rejects non-ASCII
  bytes in `include/peglib/*.h`. `/utf-8` is set on peglib's test targets
  (their UTF-8 literals are then the same bytes on every machine), not on
  the INTERFACE library: consumers decide for their own targets.

### Fixed — C4702 (unreachable code) in Debug builds

`SequenceExpr::parseSeq` and `AlternationExpr::parseAlt` ended with a
`return` placed after an `if constexpr` block whose taken branch always
returns. MSVC reports C4702 for that statement in Debug builds only — an
error under the tests' `/W4 /WX`, which Release CI never saw. Both `return`s
now sit in the `else` branch.

### Fixed — yueshi: four latent bugs the merged sanitizer job surfaced

None of these is about parsing; they are in yueshi's evaluator and GC and
predate the merge. They stayed invisible because the corpus tests that reach
them stopped earlier, at the first of them.

- **A caught error left the failing closure's debug frame on the stack.**
  `Evaluator::call_value` popped `m_frames` and decremented `m_depth` by
  hand after the body returned, which never ran when the body threw a
  `LuaError` that an enclosing `pcall` caught. Name lookups resolve through
  the top frame's closure first, so an upvalue of the dead closure then
  shadowed a same-named local of the caller: `utf8.lua` failed in
  `checkerror`, where `local s, err = pcall(f, ...)` got back the `s` the
  closure had captured. Frames and depth are now released by an RAII guard.
  This was also the "global-state leak" recorded against `nextvar.lua`.
- **The `ipairs` iterator did `++i` on an `LLONG_MAX` index**: signed
  overflow, and a UBSan abort (`nextvar.lua:77` requires the wrap-around).
  The index now wraps through unsigned arithmetic, as the arithmetic
  operators already do.
- **`RootGuard` popped the last temporary GC root instead of its own.** A
  coroutine that yields while holding guards leaves its entries listed; the
  resuming thread's next `~RootGuard` removed one of those and left its own
  entry pointing at a dead stack slot, which the next collection read
  (`nextvar.lua:393-415`).
- **`coroutine.wrap`'s thread was invisible to the collector.** It lived in
  a static `std::unordered_map<Builtin*, Thread*>`, so a collection while
  the coroutine was suspended freed the thread and its stack under the wrap
  function. `Builtin` now carries a traced `refs` list and the thread lives
  there.

### Fixed — indirect / mutual left-recursion now grows correctly

The seed-grow left-recursion support previously only handled **direct**
left-recursion (a rule whose body begins with itself, e.g. `A → A '+' B | B`).
Indirect and mutual left-recursion — rules that call each other in left
position, such as `A → B`, `B → A 'b' | 'x'`, or `L → M | 'x'`,
`M → L 'm'` — matched only the seed and never grew, leaving input
unconsumed.

This was a defect in an advertised feature (`TODO.md` already promised
"direct/indirect/mutual"). The arithmetic-grammar test passed only because
its cross-rule reference (`num → '(' add ')'`) sits in a non-left position
and so never exercises growth propagating across rules.

- **Root cause**: the grow-loop republished only the head rule's own memo
  entry each iteration. A partner rule in the cycle (e.g. `B`) committed a
  final result to the memo during the head's first iteration, and subsequent
  growth iterations read back that frozen result — the head could not pull
  the partner along.
- **Fix** (Warth, *Packrat Parsers Can Support Left Recursion*, PEPM '08,
  simplified): a transient LR invocation stack detects when a rule recurses
  into itself before advancing (the left-recursion head). While a head grows,
  each iteration clears the sibling memo entries at its position so involved
  partner rules are re-driven against the grown seed. The two-level memo map
  (`m_mem[pos][rule]`) makes this a single inner-map sweep, so Warth's
  `involvedSet`/`evalSet` are unnecessary here.
- **Memo unchanged in shape**: `RuleState { m_last_pos, m_cached_result }`
  keeps both fields (the end position is genuinely part of the cached answer
  — a recovered/null-tree result ends at an arbitrary resync position, not
  derivable from the tree). The grow-loop *progress marker*, however, moved
  off the memo onto the transient `LRFrame::last_pos`, so the memo is written
  only when publishing the seed, not churned every growth iteration. Cut-driven
  eviction is unaffected (it erases whole position rows, which can never
  dangle LR state keyed by value).
- New regression tests in `rule_test.cpp`: `left-recursion-indirect-via-alias`,
  `left-recursion-mutual`, `left-recursion-indirect-via-base`.

### Added — `g.matcher(fn)` (match-time primitive, weakened `lpeg.Cmt`)

A composable match-time primitive for matches that depend on runtime
information not expressible as a static combinator tree — Lua long
brackets/comments, balanced delimiters, indentation-sensitive blocks.

```cpp
g["long_bracket"] = g.matcher([](Context& c, Span) -> std::optional<Span> {
    // Read c read-only (current/at/mark/ended/input_size); return the span
    // consumed, or std::nullopt to reject. MatcherExpr advances the position
    // to span.end and builds a node bracketing the match.
    ...
});
g["long_bracket"].on_match([](Context& c, ParseTreeNodePtr n) {
    // Observe the matched span via n->start_offset / n->end_offset.
});
```

- `fn(Context&, Span) -> std::optional<Span>`: reads the context **read-only**
  (must not call `next()`/`reset()` — `MatcherExpr` owns the single advance to
  `span.end`). The incoming `Span` is `{start, start}`; the returned `Span.end`
  is where consumption stopped.
- `result_of<MatcherExpr>` is **void**: it is a recognizer (filtered from
  sequence results, like `terminal`), not a value source. Observation of what
  it matched flows through `on_match` reading the node's span.
- `MatcherExpr` is the first void-result expression that **builds a node**
  (so `on_match` can observe its span). This surfaced a fold-cursor seam: the
  sequence fold previously assumed "void result = no node pushed". A new
  `pushes_node<E>` trait makes the distinction explicit — the cursor now
  advances past void-result children that push a node.

### Changed — Single value channel; `on_match` side-effect hook

The untyped value channel is retired. A rule now has exactly one value
computation (the typed fold, via `RuleHandle::set_action`) and one side-effect
hook (`Rule::on_match`), both running post-parse in `parse_ast`.

- **`Rule::set_action(SemanticAction)` → `Rule::on_match(OnMatch)`**. The old
  untyped hook returned a `NodeType` stored on `node->value` during parse; the
  new hook returns `void` and fires once per committed-tree node during the
  post-parse fold. This removes the parse-phase backtracking hazard (a hook
  could formerly fire for a match that was later backtracked away) — the
  side-effect walk visits only the accepted tree.
- **`ParseTreeNode::value` removed.** No value is stored on the shared tree;
  move-safety is now a property of the data structure, not just the fold
  algorithm. `parse_tree` returns pure structure for every rule.
- **`ParsingExpr` no longer carries action storage.** The `m_action` member,
  the `SemanticAction` alias, and the action constructor parameter have left
  the CRTP base — they were dead weight on every leaf/combinator expression
  (only `NonTerminal` ever used them). `TerminalExpr` loses its action ctor
  parameter accordingly.
- `on_match` fires via a dedicated pre-order tree walk (`fire_on_match`)
  independent of the typed fold, so a rule with only an `on_match` (no typed
  fold) still has its hook fire. Migration: `g["r"].set_action(...)` →
  `g["r"].on_match(...)` (drop the return value); tokenization loops switch
  `g.parse(...)` → `g.parse_ast(...)` so the hook fires.

### Removed — Dynamic PEG (runtime grammar-text compilation)

The runtime PEG-text layer is removed: `GrammarCompiler`, `DynExpr`, the
bootstrapping `MetaGrammar`, and `PegAst`/`PegAstNode`. peglib is now a
**pure static combinator library** — grammars are built from C++ combinators
(`g["r"] = g.token('+') >> g["x"]`), not parsed from `.peg` text at runtime.

This removes ~2900 lines of a parallel (untyped, tree-walk) expression
hierarchy that no static-grammar user needed, and — more importantly — removes
the static/dynamic coexistence collision that blocked move-only typed actions.
The dynamic path's values were built by Flavor-1 tree-walk (untyped actions
reading `node->children[i]->value` during parse), which fundamentally cannot
interleave with the typed fold (which computes values post-parse). Removing it
lets the typed model collapse to a single, clean two-phase design (below).

- Deleted headers: `DynExpr.h`, `GrammarCompiler.h`, `MetaGrammar.h`,
  `PegAst.h`.
- Deleted tests: `dynexpr_test`, `meta_grammar_test`, `self_parse_test`,
  `from_string_test`, `peg_text_extensions_test`, and the `GrammarCompiler`
  subcases of `skipper_test` / `recursive_leak_test`.
- The untyped `Rule::set_action` hook is **retained** as an escape hatch for
  side-effect actions (e.g. `lua_lex`'s tokenization), but no longer has a
  dynamic-grammar consumer.

### Added — Typed semantic actions (pure two-phase fold model)

Compile-time type-checked semantic actions for the static DSL. The old untyped
`SemanticAction = std::function<NodeType(Context&, ParseTreeNodePtr)>` forced
every action to hand-search the parse tree for sub-results by name
(`find_named`/`pass_through`) — fragile (silent null on typo), O(subtree) per
action, and impossible to reason about positionally. The new typed API derives
each rule's result type from its body at compile time and hands the action
already-typed child results, positionally — no tree search, wrong arity/type is
a hard compile error.

The model is **two-phase and unconditionally move-safe**:

1. **Parse phase** — `parse()` builds the tree (structure + offsets), memoized,
   with `shared_ptr` nodes (required for backtrack-safety). Typed actions do
   **not** run during parse.
2. **Fold phase** — `parse_ast()` walks the final (acyclic) tree **once** and
   builds the AST bottom-up. Each child value is an owned local, moved up to
   the parent exactly once. No value is ever stored at a shared/multi-reader
   location, so a **move-only NodeType** (e.g. an AST with `unique_ptr`
   children, like yueshi's) composes freely — `vector<MoveOnly>`,
   `optional<MoveOnly>`, `tuple<char, MoveNode>` all work, with natural
   by-value action signatures and **no `shared_ptr<AstNode>`** required.

This resolves two defects that blocked yueshi (a move-only AST over a
token-level grammar):
- **Defect 1 (move-only NodeType):** the old extractor `return node->value;`
  copy-removed a move-only type → compile error. The fold owns values
  transitively, so move-only composes. Regression: `typed-action: move-only
  NodeType (Defect 1)`.
- **Defect 2 (alternation-of-tokens):** the old extractor read `node->value`
  (the `NodeType` channel) for alternations, but a `token | token` winner's
  value is a `value_type`. The fold dispatches on the **winning branch's**
  static type via a runtime `alt_winner` index stamped during parse, so there
  is no wrong-channel read. Regression: `typed-action: alternation-of-tokens
  (Defect 2)`.

API surface:
- **`RuleHandle<Context, ExprType>`**: `g["r"] = body` returns a typed handle
  carrying the body's static type. `h.set_action<F>` compile-time-checks that
  `F` is invocable as `F(Context&, Span, Args...)` where `Args` is the body's
  filtered result type, positionally unpacked:
    - void body (`g.terminal`, `g.cut`, predicates)  → `F(Context&, Span)`
    - single result                                  → `F(Context&, Span, T)`
    - multi result                                   → `F(Context&, Span, T0, T1, ...)`
  `set_action` registers the action as a **typed fold** on the producing
  `NonTerminal` (NOT on `m_action`) — the action runs only in the fold.
- **`Span`**: `{ start, end }` mirroring `ParseTreeNode` offsets; char-level
  Context → byte offsets, token-level → token indices (read the token via
  `ctx.at(sp.start)`).
- **`g.terminal(x)` vs `g.token(x)`** (terminal result model):
    - `g.terminal(x)` → `void` (filtered; structural tokens like parentheses
      and keywords never appear as action parameters — no "drop" combinator).
    - `g.token(x)`    → `value_type` (kept; the matched element is recovered
      by the fold from `ctx.at(span.start)` — no value is stashed on the node).
- **`Grammar::parse_ast(rule, ctx) -> std::optional<NodeType>`**: the value
  entry point. Parses then folds. `parse_tree` returns structure for
  introspection/tooling (no typed-action values on the tree); `parse` returns
  boolean success.
- **`result_of<E>`, `fold<E>`, `action_matches`** (`include/peglib/ResultType.h`):
  per-expression result-type derivation, the post-parse fold driver, and the
  arity/type concept.
- `ParseTreeNode::token_value` **removed** — the token's matched element is
  recovered from the span at fold time, not stashed on the node.

#### Migration notes (typed actions)
- `auto h = (g["r"] = body);` then `h.set_action([](Context& c, Span sp, ...) {...});`
- Retrieve the result via `g.parse_ast("r", ctx)` → `std::optional<NodeType>`.
- Structural tokens (parens, keywords, separators): `g.terminal(x)` — they
  won't appear as action parameters.
- Operator/value tokens you need in the action: `g.token(x)`.
- A rule referenced via `g["name"]` is always `node_type`-typed (its body's
  structure is opaque at the reference site), so transparent sub-rules appear
  as positional `NodeType` slots.

### Changed — Token-level grammars with custom NodeType

Support for `Grammar<TokenType, CustomNodeType>` (non-trivially-copyable token
streams feeding a user-defined AST product type), fixing two legacy
`char`-and-`monostate` assumptions.

- **`Context::substr` removed**; input slicing moved to `InputSource`. The old
  `Context::substr` returned `std::basic_string<value_type>`, which is
  ill-formed for a non-trivially-copyable value type (libstdc++ asserts). The
  `PegContext` concept no longer constrains slicing. `Context::input()` exposes
  the `InputSourceBase`, and `InputSourceBase::slice(off, count)` is a
  non-virtual member constrained to `std::is_integral_v<CharT>` — so it does
  not exist for token-level grammars (token actions read payloads via
  `ctx.at(off)`, not via slicing).
- **Free factories removed; `Grammar` member factories added.** `peg::terminal`
  / `terminalSeq` / `empty` / `cut` / `lexeme` hardcoded `Context<elem>`
  (NodeType = `monostate`), so their expressions could not assign into a
  `Rule<Context<CharT, MyNode>>`. These are now `Grammar::terminal` /
  `terminalSeq` / `empty` / `cut` / `lexeme`, which close over the Grammar's
  own `Context` so every expression carries the correct `NodeType` and composes
  freely with `g[...]` handles. The combining operators (`>>`, `|`, `*`, `+`,
  `-`, `!`, `&`, `n*`) remain free functions and deduce `Context` from their
  operands' `context_type`; the mixed-literal forms (`expr >> value`,
  `expr | value`) now build a `TerminalExpr` matching the operand's Context
  instead of calling the removed free `terminal`.
- `MetaGrammar` and `parse_tree_test` no longer hand-write
  `TerminalExpr<Ctx, ...>` aliases — they use `g.terminal(...)`.

### Migration notes

- `terminal(x)` → `g.terminal(x)`; `terminalSeq(...)` → `g.terminalSeq(...)`;
  `empty()` → `g.empty()`; `cut()` → `g.cut()`; `lexeme(e)` → `g.lexeme(e)`.
- `ctx.substr(off, len)` → `ctx.input().slice(off, len)` (character grammars
  only; token grammars have no equivalent and do not need one).
- `terminal<CharT>(pred)` → `g.terminal(pred)` (drop the explicit template
  argument — the Grammar already knows `CharT`).

### Added — Phase 3 (Auto Whitespace) + Phase 5 to_dot() slice

#### Auto whitespace (`set_skipper` + `lexeme`)
- **`Grammar::set_skipper(rule)`**: register a transparent rule that fires
  automatically between adjacent sequence children and between repetition
  iterations — eliminates the manual `>> ws >>` threading that every
  whitespace-tolerant grammar previously needed. Storage is on the Grammar
  (one non-owning `NonTerminal*`); `Grammar::parse` stamps it onto the
  Context at entry so expressions see it without any per-parse setup.
- **`Grammar::clear_skipper()` / `has_skipper()`**: disable auto-skip
  globally or query whether a skipper is configured.
- **`lexeme(expr)` combinator** (`include/peglib/Combinators.h`,
  `LexemeExpr`): locally disable auto-skip for a sub-expression's subtree.
  Token bodies (numbers, identifiers, string literals) whose characters must
  stay contiguous are wrapped in `lexeme(...)`. Implemented as an
  exception-safe save/restore of `Context::skip_enabled` via `ScopeGuard`,
  so nested `lexeme(lexeme(...))` is a no-op-on-the-flag.
- **`ParsingExpr::context_type` trait**: enables `peg::lexeme(expr)` to
  deduce the Context type from any expression object, so users write
  `lexeme(+terminal(...))` with no explicit template arguments.
- **`Context::run_skipper()` / `internal_set_skipper()` / `skip_enabled()` /
  `has_skipper()`**: internal hooks (public only because the expression types
  live in `peg::parsers`). End users drive skip via `Grammar::set_skipper` /
  `lexeme`.
- **Reentrancy guard**: while the skipper itself runs, `skip_enabled` is
  temporarily cleared so the skipper's own internal Repetition/Sequence
  children do not recursively invoke `run_skipper()` (which would
  double-consume input). A skipper is therefore a single self-contained rule
  (typically `*e`) and cannot rely on auto-skip itself.
- **Pest-style leading whitespace**: `Grammar::parse` and `parse_tree`
  invoke `ctx.run_skipper()` once before the start rule, so leading
  whitespace is consumed at the grammar boundary without an explicit `ws >>`
  prefix in the start rule. Trailing whitespace is intentionally NOT consumed
  (parse_string is partial-match; users wanting full consumption append
  `EndOfFile` (`!.`) to the start rule).
- New test files: `skipper_test.cpp` (14 cases), `json_skipper_test.cpp`
  (6 cases, a real-world JSON grammar built with `set_skipper` vs the
  manual threading of `json_test.cpp`).

#### Grammar visualization (Phase 5 to_dot() slice)
- **`Grammar::to_dot()`**: emit a Graphviz DOT digraph of rule dependencies.
  Every defined rule is a node (start rule gets `peripheries=2`); every
  rule reference (via `collect_rule_refs`) is a directed edge; undefined
  references appear as dangling edge targets for spotting typos.
  Implementation reuses the existing DFS / `collect_rule_refs` visitor, so
  no new virtual is introduced. Suitable for piping through `dot -Tsvg`.
- New test file: `to_dot_test.cpp` (11 cases — digraph structure, start-rule
  marking, recursive self-loops, typo detection, DOT-special character
  escaping, empty/unset-start robustness).

#### Skip sites wired (design contract)
- **`SequenceExpr::parseSeq<Index>`**: skip when `Index > 0` (between
  adjacent tuple children; never before the first).
- **`DynSequenceExpr::parse`**: skip between adjacent vector children via a
  `bool first` flag (mirrors the static path).
- **`repeat_parse_impl`**: skip when `loopCount > 0` (between iterations;
  never before the first). The zero-width termination guard is preserved.
- **Excluded by design** (no adjacency): `AlternationExpr`,
  `DynAlternationExpr`, predicates (`NotExpr`/`AndExpr`), NonTerminal
  seed-grow, and `TerminalSeqExpr`'s internal char loop.

### Changed — source erasure + FixSizeBuffer + Tier 1 char (6-phase refactor)

A structural refactor that decouples the storage strategy from the Context
type, makes FileSource embedded-friendly, and clears the char debt so a
non-char `value_type` is first-class. Each phase is an independently
revertable commit.

#### Phase 2 — Source erasure: `Context<CharT, NodeType>`
- **`Context` is now `Context<CharT, NodeType = std::monostate>`** (was
  `Context<InputSource, NodeType>`). The storage strategy (contiguous span
  vs paged FileSource) is type-erased behind `InputSourceBase<CharT>`,
  selected at construction, invisible to the template signature.
- **A single `Grammar<char>` can now drive either a string or a file.**
  Previously `Grammar<>` (span-backed) could not parse a
  `Context<FileSource<char>>` — the type mismatch was structural. This
  friction is gone.
- **`Context::get_input()` is removed.** Use `ctx.substr(off, count)` and
  `ctx.at(off)` (offset-based slice access that works for both span and
  FileSource sources). Meta-grammar actions and all tests migrated.
- **`SpanSource` fills a raw-pointer cache** (`m_fast_data`) at construction;
  the per-character hot path (`current()` / `at()`) indexes it directly with
  zero virtual dispatch for span-backed inputs. FileSource-backed parses go
  through one virtual call per character (I/O-bound anyway).

#### Phase 3 — FixSizeBuffer: `FileSource<CharT, PageSize>`
- **`FileSource` is now `FileSource<CharT, PageSize>`** — each of the two
  buffer pages is a fixed-size `std::array<CharT, PageSize>` instead of a
  `std::vector` that `resize()`d on every read. This drops the per-page heap
  allocation, makes FileSource suitable for embedded/freestanding use, and
  improves cache locality.
- **`FileSource(path)` constructor** drops the runtime `buffer_byte_size`
  parameter; `PageSize` is a compile-time constant. `from_file<CharT,
  PageSize = 4096>(path)` defaults to 4096 so existing calls are unaffected.
- **`SourceMap`'s FileSource constructor is a template over PageSize**; the
  source is held type-erased (`const void*` + size/at function pointers) so
  SourceMap itself stays non-templated.

#### Phase 4 — Tier 1 char: value_type≠char is first-class
- **`escape_char_for_expected` / `escape_string_for_expected` are templated
  over `CharT`.** `char` path preserved; wider non-printable codepoints
  (e.g. `char32_t`) render as `\UNNNNNNNN` (full-width hex) instead of
  `\xNN` (which truncated to the low byte). A minimal UTF-8 encoder
  (`to_display`) renders codepoints for the sequence terminal path.
- **`record_expected` no longer truncates via `static_cast<char>`** — the
  three sites (range lo/hi, set elements, sequence elements) preserve the
  original value_type so diagnostics are correct for any character type.
- **`Context<char32_t>` is a first-class specialization** (satisfies
  `PegContext`), tested by `test/char32_smoke_test.cpp`. Tier 2/3 (UTF-8
  decoder, codepoint-aware `.`, templated `GrammarCompiler`) remain future
  work.

### Removed — custom Context extension point (semantic change)
- **Source erasure removes the ability to plug in a fully custom Context
  type.** Previously a user could write any type satisfying `PegContext` and
  use it as `Grammar`'s template argument. After erasure, `Grammar<CharT,
  NodeType>` instantiates a `Context<CharT, NodeType>` internally — the
  InputSource is no longer a template parameter you control. This is a
  deliberate trade: type-safety and the Grammar-drives-any-source property
  replace the open extension point. If you had a custom Context, port it to
  the `Context<CharT, NodeType>` + custom `InputSourceBase<CharT>` adapter
  pattern (see `SpanSource` / `FileSourceSource` in `InputSource.h`).

### Changed — parse API error contract
- **`Grammar::parse` / `parse_tree` / `parse_string` no longer throw
  `peg::ParseError` for cut-committed failures.** Previously, a cut operator
  inside an alternative or unbounded repetition caused a `peg::ParseError` to
  propagate out of the parse call (despite the `bool` return type suggesting
  all failures were reported via the return value). These exceptions are now
  caught at the `Grammar` boundary and reported as normal failures: callers
  see `false` from `parse` (or `nullptr` from `parse_tree`) and retrieve the
  diagnostic via `ctx.take_error()`, exactly as for a regular parse failure.
  This makes the `bool` return contract self-consistent and unifies error
  handling. **Migration**: any caller code of the form
  `try { g.parse(ctx); } catch (const peg::ParseError&) { ... }` should be
  rewritten as `if (!g.parse(ctx)) { auto err = ctx.take_error(); ... }`.
  `ParseError` is still thrown internally and remains constructible by users
  for ad-hoc diagnostics; only the `Grammar::parse*` call boundary changes.

### Added — PegContext concept enforcement
- **`PegContext<C>` is now applied as a constraint on `Grammar`'s template
  parameter.** The concept was previously defined but unused; it now mirrors
  the full Context API that combinators depend on (position/state, memo, cut,
  error tracking, and all nested types). A custom Context type that's missing
  a required method fails fast at `Grammar` instantiation with a single
  concept diagnostic instead of a deep template error inside a combinator.
- Self-check `static_assert`s verify the three shipped Context specializations
  (`span<const char>`, `span<const char>, PegAstNodePtr`, `FileSource<char>`)
  all satisfy the concept.

### Changed — dead-code cleanup (preparing for concept enforcement)
- **Removed `RuleState::m_last_return`** and the four-argument
  `Context::update_rule_state` overload. Both were write-only leftovers from
  the pre-Phase-2 boolean-returning `parse` model; every memo-hit path now
  uses `RuleState::m_cached_result.success` instead.
- **`Context::State` now exposes `operator==`**, and the combinators
  (`Repetition`, `DynRepeatExpr`) compare `State` values directly instead of
  reaching into `State::m_pos`. This keeps `m_pos` an internal detail so the
  public Context contract (now expressed by `PegContext`) stays clean.

### Fixed — Phase 2 (X4 Rule redesign)
- **shared_ptr cycle leak in recursive grammars**: eliminated at the source
  by making `Rule` a non-owning handle. Previously, recursive grammars
  (both textual via `GrammarCompiler` and the primary C++ DSL) formed
  reference cycles through `shared_ptr<NonTerminal>` edges embedded in
  expression trees; ASan reported ~7720 bytes leaked in 20 allocations
  from 100 recursive grammars + a static JSON grammar. With the X4
  redesign, `~Grammar()` is `= default` — no runtime cycle-breaking
  patches, no `weak_ptr`, no manual `clear_body()`. ASan now reports
  zero leaks.

### Changed — Phase 2 (X4 Rule redesign)
- **`Grammar` now stores `std::shared_ptr<NonTerminal>` directly** in its
  rule map (was via the `Rule` wrapper class). Grammar is the sole owner
  of all rule entities.
- **`Rule` (formerly `RuleProxy`) is now a non-owning handle**: it stores
  a bare `NonTerminal*` plus the rule name, and lives in
  `peg::parsers::`. Returned by `Grammar::operator[]`. Expression trees
  embed `Rule` copies by value (~16 bytes: pointer + string reference).
- **Design constraint**: a `Rule` cannot outlive its `Grammar`. This is
  intentional — it is what eliminates the shared_ptr cycle. Documented
  in README's "Lifetime & Recursive Rules" section.
- **`Rule::operator=(const Rule&)` is now alias assignment** with lazy
  semantics: `g["A"] = g["B"]` makes A's body delegate to B's NonTerminal.
  If B is later reassigned, parsing A sees the update. **Behavior change**:
  the previous `RuleProxy::operator=(RuleProxy)` did a shared_ptr copy
  that made A and B share the same NonTerminal entity (and `set_name`
  then renamed that shared entity to A — effectively mutating B). The
  new semantics keep A and B distinct: only A's body delegates to B.

### Removed — Phase 2 (X4 Rule redesign)
- **Old `Rule` class** (shared_ptr owner wrapper from Phase 2.0) — replaced
  by the non-owning `Rule` (formerly `RuleProxy`).
- **`RuleProxy`** name — class renamed to `Rule`.
- **`RuleRefWrapper`** — `Rule` is itself a `ParsingExpr`, no wrapper needed.
  `GrammarCompiler::compile_ruleref` now uses `make_shared<Rule>(...)`
  directly.
- **`Grammar::at(name)`** — use `has_rule()` + `operator[]` for introspection.
- **`Context::Rule`** typedef — no longer needed.
- **`peg::Rule<>`** namespace alias — removed.
- **`include/peglib/Macros.h`** — empty stub since Phase 2 (PEG_RULE macros
  were removed); now physically deleted.

### Migrated — Phase 2 (X4 Rule redesign)
- `error_test.cpp` 4 cases rewritten from `Ctxt::Rule{peg::terminal('x')}`
  to `Grammar<>` API. Updated `error-terminal-records-expected-on-failure`
  assertion (named rule now contributes both Literal and RuleName to the
  expected set, so size is 2 not 1).
- `recursive_leak_test.cpp` cleaned up: commented-out standalone `Rule<>`
  subcase removed (no longer applicable — standalone Rule is gone).

### Added — Phase 2 (Textual Grammar Format)
- **`GrammarCompiler::from_string(text)`** (`include/peglib/GrammarCompiler.h`):
  compiles PEG text at runtime into a working `Grammar<>`. Supports canonical
  PEG syntax (Ford 2004): rule definitions (`<-`), sequence, ordered choice
  (`/`), repetition (`* + ?`), predicates (`! &`), dot (`.`), character
  classes (`[a-z]`, `[^0-9]`), literals (`'...'`, `"..."` with escapes),
  grouping (`(...)`), and comments (`# ...`).
- **`try_from_string(text, out, err)`**: non-throwing version. Reports
  undefined rule references via `Diagnostic`.
- **`meta_grammar()`** (`include/peglib/MetaGrammar.h`): C++ reference
  PEG-in-PEG parser. Produces `PegAstNode` trees via tree-based actions.
- **`meta/peg.peg`**: authoritative textual PEG spec (20 rules). Used as a
  self-parse regression test.
- **`unreachable_rules()`**: grammar validation helper listing defined rules
  not reachable from the start rule (dead-code detection). Works for both
  C++ and text grammars via `collect_rule_refs()` virtual visitor.
- **`ParseTreeNode`**: immutable record of a match (name, start/end offset,
  children, NodeType value). Returned in `ParseResult`.
- New test files: `from_string_test.cpp` (19 cases), `meta_grammar_test.cpp`
  (20 cases), `self_parse_test.cpp` (3 cases), `dynexpr_test.cpp` (9 cases).

### Changed — Phase 2 (Post-Parse Action Model)
- **Breaking**: `parse()` returns `ParseResult {success, tree}` instead of
  `bool`. `ParseResult` has `explicit operator bool()`.
- **Breaking**: Semantic action signature changed from
  `(Context&, Context::match_range)` to `(Context&, ParseTreeNodePtr)`.
  Actions read `node->children[i]->value` for sub-rule results, and access
  matched text via `ctx.get_input()` + `node->start_offset`/`end_offset`.
- **Breaking**: Value stack removed from `Context`. Deleted: `push_node`,
  `pop_node`, `peek_node`, `node_count`, `truncate_node_stack`, `clear_stack`,
  `m_value_stack`.
- **Memoization**: `RuleState` caches full `ParseResult` (including tree +
  action value). Memo hits return cached result directly — eliminates the
  packrat-vs-action conflict.
- **Seed-grow**: fixed zero-width match (now records result before breaking),
  and updates intermediate `cached_result` for recursive memo hits.

### Added — Phase 2 (Grammar API)
- **`Grammar<Ctx>`** class (`include/peglib/Grammar.h`): the primary user-facing
  API. Container of named rules with lazy creation, auto-naming, and parse
  convenience methods.
- **`RuleProxy<Context>`**: transient handle returned by `Grammar::operator[]`.
  Supports assignment (auto-names the rule), chaining (`set_action`, `set_label`),
  and participates in operator DSL expressions.
- **`parse_string(input)`**: convenience method that creates a Context internally.
- **`set_start(rule)`**: designates the entry-point rule for `parse(ctx)`.
- **`undefined_rules()`**: validation helper listing rules that were accessed
  but never assigned a definition.
- **`rule_names()`, `has_rule()`, `at()`**: introspection methods.
- New test file: `grammar_test.cpp` (10 test cases covering basic grammar,
  recursion, auto-naming, forward references, semantic actions, introspection,
  reusability).

### Changed — Phase 2 (Grammar API)
- **Grammar is the primary API**. `Rule<>` is now an internal implementation
  detail (still accessible in `peg::parsers::` for advanced use, but not
  advertised in documentation or examples).
- **Rules are auto-named** from the Grammar map key — no more `set_name()`
  or `PEG_RULE` macros needed.
- **Recursive rules are trivial**: `g["expr"] = g["expr"] >> '+' >> g["number"]`
  works directly. No forward declarations, no static-initializer lambdas.
- **`PegContext` concept**: removed `typename C::Rule` requirement (Rule is
  no longer a Context member in the public API).

### Removed — Phase 2 (Grammar API)
- **`PEG_RULE`, `PEG_RULE_LABELED`, `PEG_RULE_DEF`, `PEG_RULE_DEF_LABELED`,
  `PEG_RULE_RECURSIVE`** macros — superseded by Grammar auto-naming.
- `peg_rule_name`, `peg_rule_label` helper functions.

### Migrated — Phase 2
- All test files (`rule_test.cpp`, `parser_test.cpp`, `error_test.cpp`,
  `value_stack_test.cpp`, `json_test.cpp`, `lua.cpp`, `lua_lex.cpp`,
  `main.cpp`) migrated from `Rule<>` to `Grammar<>` API.

### Added — Phase 2.0 (Rule Lifetime Redesign)
- **`PEG_RULE_DEF`** and **`PEG_RULE_DEF_LABELED`** macros for recursive rules
  (forward-declare + assign + name in one line).
- **`PEG_RULE_RECURSIVE`** alias for `PEG_RULE_DEF`.
- **Recursive rules** documentation section in README.
- Regression test: `local-rule-in-lambda-does-not-dangle` — verifies that
  Rule variables created inside a lambda survive after the lambda exits.

### Changed — Phase 2.0
- **Breaking**: `Rule` is now a `shared_ptr<NonTerminal>` handle, not a
  `NonTerminal` alias. This fixes the dangling-reference crash when local
  Rule variables go out of scope. Copy is shallow (shared ownership) —
  multiple Rule objects can point to the same NonTerminal identity.
- **Breaking**: `Rule<> r = r >> 'b' | 'a'` (self-referential copy-init) no
  longer works and will crash. Use `Rule<> r; r = r >> 'b' | 'a';` instead,
  or `PEG_RULE_DEF(Context, r, r >> 'b' | 'a')`. This is a C++ language
  constraint — the initializer expression is evaluated before `r` is
  constructed, and copying an uninitialized `shared_ptr` is undefined behavior.
- **Breaking**: `NonTerminal` is now non-copyable. Users interact exclusively
  through `Rule` (the handle).
- `ParsingExpr` move constructor/assignment now defaulted (was `= delete`),
  enabling derived types (including `Rule`) to be copy-assigned.

### Removed — Phase 2.0
- **`NonTerminalRef`** deleted entirely. `Rule` itself is now the reference
  (via shared ownership).
- **`self()`** helper deleted. All operator overloads in `Rule.h` handle
  operands uniformly via `static_cast<const ParsingExprType&>(expr)`.

### Added — Phase 1 (Core Infrastructure for Lua)
- **`SourceMap`** (`include/peglib/SourceMap.h`): byte offset ↔ (line, col)
  mapping. Supports both contiguous (`std::string_view`) and streaming
  (`FileSource<char>`) input sources. O(n) prescan + lazy line re-read for
  `FileSource`. Provides `locate()`, `offset_of()`, `line_view()` (contiguous
  only, O(1)) and `line_content()` (both, O(line length)).
- **`Diagnostic`** and **`ParseError`** (`include/peglib/ParseError.h`):
  - `ExpectedItem` / `ExpectedKind`: structured "expected" set with
    `RuleLabel`, `RuleName`, `Literal`, `Range` variants.
  - `escape_char_for_expected` / `escape_string_for_expected`: printable forms
    for control characters (`\t`, `\n`, `\r`, `\xNN`).
  - `Diagnostic`: value object carrying the furthest-failure position and
    expected set; `format(SourceMap, filename)` produces
    `file:line:col: error: expected A or B` messages.
  - `ParseError`: exception type (derives `std::runtime_error`) thrown on
    cut-committed failure. Convertible to `Diagnostic` via `to_diagnostic()`.
- **Error tracking in `Context`**: `record_failure()`, `furthest_failure_pos()`,
  `expected()`, `has_error()`, `take_error()`. Furthest-wins / same-position-
  accumulates / earlier-ignored update policy.
- **`set_name` / `set_label`** on `NonTerminal`: named rules produce better
  error messages. `PEG_RULE` and `PEG_RULE_LABELED` macros in `Macros.h`
  auto-stringify the rule name.
- **Cut-committed failures now throw `peg::ParseError`** instead of returning
  false. Affects `AlternationExpr::parse` and unbounded `Repetition::parse`.
- **Value stack in `Context`**: `push_node()`, `pop_node()`, `peek_node()`,
  `node_count()`, `clear_stack()`. Semantic-action return values are now pushed
  (previously discarded).
- **`Context<InputSource, NodeType>` template**: second template parameter
  defaults to `std::monostate` for backward compatibility. `Rule` typedef
  carries the NodeType through.
- **`PegContext` concept** (`include/peglib/Concepts.h`): compile-time
  validation of the Context API (typedefs + position + value stack + error).
- **`FileSource::release_before` wired**: cut-driven buffer eviction is now
  invoked from `Context::remove_cut` via `is_context_releasable_v` trait
  (was previously a TODO; only memo was released).
- **`FileSource::seek`, `at`, `size` public API**: enables `SourceMap` and
  other consumers to access file content by position without friendship.
- **`Parser.h` split** into `ParserFwd.h`, `Terminals.h`, `Combinators.h`,
  `NonTerminal.h`. `Parser.h` preserved as an umbrella for backward
  compatibility.
- New tests: `sourcemap_test.cpp` (8 cases), `value_stack_test.cpp` (10 cases),
  expanded `error_test.cpp` (17 cases), `context_test.cpp` gained
  `release_before` integration tests (2 cases).

### Changed — Phase 1
- **Breaking**: `ParsingExpr` template lost its third parameter (`NodeType_`);
  `NodeType` is now derived from `Context::node_type` (defaults to
  `std::monostate`).
- **Breaking**: semantic-action lambdas must now return `Context::node_type`
  (`std::monostate{}` by default) instead of `void`. Updated `lua.cpp`,
  `lua_lex.cpp`, `rule_test.cpp` accordingly.
- **Breaking**: cut-committed failures throw instead of returning false.
  `parser_test.cpp`'s `cut-suppresses-alternatives` renamed to
  `cut-committed-failure-throws-parse-error` and updated to `try/catch`.
- `FileSource::iterator` gained a public `position()` method.
- `Context::remove_cut` now invokes `m_input.release_before(m_last_cut)` for
  `FileSource`-backed inputs via `if constexpr`.

### Added — Phase 0 (pre-existing)
- Vendored doctest 2.4.11 as the test framework (`third_party/doctest.h`).
- Structured test suite split per header: `rule_test`, `parser_test`,
  `context_test`, `file_source_test`, `error_test` (placeholder).
- Modern CMake build: `peglib` INTERFACE target, C++20 required, options for
  coverage / clang-tidy / sanitizers.
- `.clang-format` and `.clang-tidy` configs for consistent style.
- GitHub Actions CI: build-test matrix (GCC/Clang/MSVC on Linux + Windows),
  format-check, clang-tidy, coverage and sanitizer jobs (master-only).
- PR and issue templates.
- This CHANGELOG.

### Changed
- **Breaking**: renamed `emtpy()` → `empty()` in `Rule.h`.
- **Breaking**: renamed `SematicAction` → `SemanticAction` across the library.
- `Context::get_input()` now returns `const InputSource&` (was by-value),
  enabling `FileSource` (move-only) to compile.
- `Context::State` no longer carries the unused `m_matchCount` field.
- `Context::reset()` assertion relaxed: lower-bound (`m_last_cut`) check
  removed so valid post-cut rewinds are not rejected.
- `FileSource` completely rewritten:
  - Constructor parameter is now documented as **bytes** (was ambiguous).
  - Internal sizes (`m_buffer_size`, `m_filesize`) are consistently **items**.
  - `buffer::read` now `resize`s before `fread` (was `reserve` → UB).
  - `iterator` has full comparison operator set (`!=`, `>`, `>=`, `<=`).
  - Cross-iterator comparison asserts same `FileSource` (was silently broken).
- `NonTerminal` gained a default constructor (supports forward-declared
  mutually-recursive rules via assignment).
- `NonTerminal::operator=` now correctly downcasts the RHS (was missing
  `static_cast`, making assignment of recursive grammars fail).
- `empty()` and `cut()` default their `Context` template parameter to match
  `Rule<>`.
- `operator|` for `(ParsingExpr, AlternationExpr)` now uses `decltype(lhs)`
  consistently (was `ParsingExprType::ParseExprType`, causing type mismatch).
- All source files reformatted with clang-format (LLVM base, 4-space, 100-col).
- README rewritten with status, quick start, build instructions, roadmap.
- TODO rewritten with phased Lua milestone roadmap.

### Removed
- Boost.Test dependency (all tests migrated to doctest).
- Dead code: `eval()` helper in old `test/main.cpp` referencing non-existent
  AST APIs.
- Misleading `NonTerminal(ParsingExpr&&)` constructor (was identical to the
  copy constructor).
- Obsolete `test/file_test.cpp` (superseded by `file_source_test.cpp`).

### Fixed
- `FileSource::buffer::read`: `reserve` → `resize` (undefined behavior: `fread`
  wrote to uninitialized memory).
- `FileSource::get`: removed `-1` EOF sentinel (conflicted with `char 0xFF`);
  now asserts in-range on dereference.
- `FileSource` `buffer_size` unit confusion (bytes vs items) — documented and
  made consistent.
- `FileSource::iterator` missing comparison operators (`!=`, `>`, `>=`, `<=`).
- `Context::get_input` returning by-value prevented `FileSource` compilation.
- `operator|` type inconsistency in `Rule.h` (`ParsingExprType::ParseExprType`
  vs `decltype(lhs)`).
- `NonTerminal::operator=` missing downcast (`static_cast<const ExprType&>`).
- `symbolConsumable(std::array)` now asserts `min <= max`.
- `test/file_test.cpp` hardcoded absolute path replaced with
  `CMAKE_CURRENT_SOURCE_DIR`.
- **Zero-width match memoization bug** (`NonTerminal::parseImpl`): when a
  rule's seed-grow loop produced a successful match that did not advance the
  position (e.g. `*ws` matching zero characters), the result was stored in
  the local `RuleState` copy but **not persisted to the memo map**. A second
  lookup at the same position returned the stale initial state `{pos, false}`,
  causing valid input to be rejected. Now calls `update_rule_state` before
  breaking out of the no-progress branch.
- **Repetition position restoration**: `Repetition::parse` did not restore
  the parser position after a child failure in the optional/bounded case.
  A failed child could leave the parser stranded mid-input, causing the next
  sibling expression in a sequence to see corrupted state. Now saves and
  restores `lastSuccessState` on child failure.
