# peglib 设计（R3 定稿）：编译期 PEG 文法与 RecognitionTable 内核

本文描述 **R3 完成后**的现行公开 API 与内核架构。RecognitionTable 的字段级契约、BodyItem 布局、版本化 LR 细节及 R0–R2 阶段基线见 [docs/plan/RECOGNITION_TABLE.md](plan/RECOGNITION_TABLE.md)（其第 16 节为 R3 实施记录，第 12–15 节为 R0–R2 历史快照）。

R3 之前的 tree / capture / direct 执行器、`ACT` 宏、`PEG_SKIPPER`/`lexeme`、`PEG_RECOVER`、`parse_*` 旧入口、`core.h`、`transaction`/`AstUndo` 实验组件均已删除；本文不再描述这些已删接口。早期历史方案稿 `docs/plan/DIRECT_SEMANTICS.md` 与 `test/perf/BASELINE.md` 仅作历史档案保留。

---

## 1. 目标与非目标

### 目标

- 文法是 C++ 编译期类型：`struct PEG_GRAMMAR(Name) { ... };`（单参数宏）或 `struct Name : peg::grammar<Name>`。
- 识别与语义归约严格分离：识别器只写 `RecognitionTable`（Entry/BodyItem 与 memo），`SemanticActions`（typed 或固定 `value_type`）只在最终接受路径上执行。
- 默认 packrat（memo 与 Entry 合一，`MemoBuckets` 只存 `EntryRef`），支持直接/间接/互递归左递归、cut/commit/attempt 与三种诊断策略。
- 同一 sealed `RecognitionTable` 可被多个不同 Actions 顺序归约而不互相干扰。
- 头文件按职责分层、依赖无环；公开头 ASCII-only；新核心头及 `expr.h`/`leaves.h`/`context.h`/`recognition_table.h` 保持 `< 800` 行。

### 非目标（本阶段明确不做）

- 不做自动空白跳过（`PEG_SKIPPER`/`lexeme` 已删）与错误恢复（`PEG_RECOVER`/`take_diagnostics` 已删）：文法显式写 `ws` 规则，错误通过 `Context::take_error()` 一次性报告。
- 不做无损 CST 树执行器或逐节点 `TreeNode` 池；`seal` 发布的是按规则组织的 `RecognitionTable` DAG。
- R3 不设运行时间性能门：R4 才基于新公开 API 重建 benchmark 与性能基线。
- 不把极长左递归链的递归归约改成显式 post-order（识别与 `seal` 本身非递归；`reduce` 沿 `child` 链递归的深度特征同递归 fold，极长链留作后续优化）。

---

## 2. 核心不变量

1. **文法类型纯净（I1/I2）**：`expr.h`/`leaves.h` 只是按值保存的纯 AST 值类型（`is_peg` 标签、`rule_ref<Tag>` 句柄、`child_list` 存储），不包含 `Context`、`TreeNode`、`fold` 或 `.parse()`。`expr.h` 与 `leaves.h` 均不包含 `context.h`。
2. **Rule 身份（RuleId 与 Tag）**：`RULE` 展开生成 `name_tag`（含 `declared`/`name`/`body<G>()`/`in_grammar<G>()`/`has_label<G>()`/`label<G>()`）、`static constexpr rule_ref<name_tag> name` 与 `static constexpr auto name_body()`。`rule_ref<Tag>` 不绑定文法实例状态；跨文法句柄进入规则体或入口函数时触发固定 `static_assert` `"peglib: rule handle is not a RULE of this grammar"`。`grammar_rule_id<G, Tag>()` 为文法本地 32 位规则编号，不使用进程全局注册表。
3. **Entry 终态不可变（版本化 LR）**：每个 `RecognitionEntry`（28 B）只经历一次 `evaluating → match/fail/abort` 原地终态发布（`fail` 时 `body_count == 0`、`source_end == source_begin`）；发布后 status、span 和 `m_body` 切片不再被覆盖。左递归增长通过产生新版本 entry 并切换 memo 桶链接实现，旧版本 entry 保持完整、可被已有 `child` 引用，因此从根沿 `child` 引用的图严格是 DAG。`EntryRef` 是数组下标而非裸指针，跨 `vector` 扩容稳定；代码只在局部生命周期内使用 `EntryView`。
4. **packrat memo 唯一键与活动保护**：任意时刻 `MemoBuckets` 中同一 `(rule, source_begin)` 至多一个带 `memo_linked` 的 entry。`lookup_or_open` 普通 miss 前桶中无该 key；`open_lr_candidate` 建**不入桶**的 `evaluating` 候选；`replace_memo`（底层 `MemoBuckets::replace`）原地一出一进并转移 `memo_linked` 与 `lr_seed`，`m_size` 不变。`unlink_below`、sweep 和懒惰阈值失效都跳过 `evaluating` 与带 `lr_seed` 的 entry。
5. **回溯与 cut 不破坏 memo 引用**：`RecognitionTable::Mark` 只含 `input_position`、`scratch_size`、`scope_depth`；`rewind` 收回 scratch 帧/项与 scope 深度，不通过 `EntryStorage::resize` 抹掉 memo 仍引用的 entry。已被摘除桶链的 entry 仍可被开放帧或已发布 body 的 `child` 引用。
6. **Actions 只在最终接受路径执行**：投机分支、失败分支、LR 中间增长候选都不执行任何 Reducer 或固定 hook。memo 命中只重放识别状态、终点与诊断摘要，不重放 Actions 结果；多消费者可各自调用 `reduce` 得到各自类型与状态的输出。
7. **I5 异常安全与可复用**：`recognize_into_table` 开头调用 `input->begin_parse()`（仅当表为空时 `rec_reset_summaries` 清空上轮诊断摘要、furthest 报告字段与 interned 集）；若识别抛出异常，外层 `catch (...)` 调 `table.clear()`（**重置整张工作表**：清空 entries/body/memo/scratch/scopes/LR 冷态/`m_root`）+ `input->rec_reset_summaries()`、恢复位置到 `start_pos` 后原样重抛。`RuleFrameGuard`/`RuleDiagGuard` 在 `succeed`/`fail` 关帧后立即 `release()`，析构兜底时收回帧、清 `lr_seed`/`lr_reentered` 并摘除 memo 链接；`recognize_lr_rule` 的 `LrBestFlagGuard` 在析构时清当前 `best` 的 `lr_seed`/`lr_reentered` 而**不刷新 `m_entry_round`**（正常路径已 `end_lr_head` 幂等），使未生长完的半成品 `best` 因轮次低于本轮 `note_invalidation` 阈值而被 `stale_memo_entry` 懒惰淘汰，而非被当成最终答案或永久豁免失效。因此即便调用方绕过 `recognize_into_table` 直接局部 catch `detail::rec::recognize_rule`，`invariants_hold()` 与 `memo_buckets().invariants_hold()` 也保持成立，同一张非空表可直接重跑识别自愈。归约期抛异常时工作表随栈析构，已构造 arena 参数按逆序析构，不留下部分发布的 sealed 表。

---

## 3. 书写面与公开 API

### 3.1 文法宏与基类

公开头：

- `<peglib.h>`：包含 `peglib/context.h`、`peglib/grammar.h`、`peglib/parse.h`、`peglib/file.h`，提供完整新 API（含 `FileSource`/`from_file`、`SourceMap`、`Diagnostic::format`、SemanticActions hooks）。
- `<peglib/parse.h>`：可独立包含并传递包含 `Context` 与 `grammar.h`。
- `<peglib/file.h>`：定义 `Context(FileSource&&)` 构造与 `from_file`。

四个宏：

- `PEG_GRAMMAR(Name)`：**单参数非变参**宏，展开为 `Name : ::peg::grammar<Name>`（传第二参数直接预处理报错）。
- `RULE(name)` / `RULE(name, T)`：variadic `__VA_ARGS__` 配合 `PEG_HEAD`/`PEG_TAIL` 允许 `T` 内含逗号。`Tag` 上保留 `declared`（`decl<...>::type`，无 `T` 为 `void`）、`name`、`body<G>()`、`has_label<G>()`、`label<G>()`，以及内部 `in_grammar<G>()`（纯 `requires` 检查 `G::name_tag` 存在且与 `Tag` 同类型，不实例化函数体）。已删除 `has_action`/`action`/`has_recover`/`recover`。
- `PEG_START(name)`：保留 `PEG_IS_RULE` 静态检查，声明 `_peg_start`。
- `PEG_LABEL(name, text)`：保留 `PEG_IS_RULE` 检查，声明 `fixed_string name_label`。

`peg::grammar<Derived>`：

- 无 `NodeType`/`node_type`；提供裸名叶子（`any`/`eof`/`eol`/`cut`/`eps`/`digit`/`xdigit`/`alpha`/`alnum`/`upper`/`lower`/`space`/`blank`/`punct`）和工厂（`pred`/`ch`/`rng`/`set`/`lit`/`tok_is`/`tok`/`tok_lit`/`matcher`/`commit`/`attempt`，**无 `lexeme`**）。
- `to_dot()` / `to_dot(rule)`：从根规则广度优先遍历引用关系生成 Graphviz DOT，起点 `peripheries=2`，无 skipper 虚线边。
- 4 个 `parse` 与 2 个 `recognize` 静态成员模板：成员体内只做轻量前置 `if constexpr` 检查（缺 start、外来句柄）后转发给 `peg::detail` 入口函数模板（声明在 `grammar.h`、定义在 `parse.h`），消除 `grammar.h ↔ parse.h` 环。

### 3.2 `expr.h` 与 `leaves.h`

- `seq<A...>`/`alt<A...>`/`star<A>`/`plus<A>`/`opt<A>`/`times<A>`/`not_<A>`/`and_<A>`/`commit<A>`/`attempt<A>` 均只有一个模板参数形态（无 `Skip` 布尔模板首参）；`child_list` 以 `slot<T, I>` 基类避免 `tuple` 嵌套深度爆炸，支持 `visit` 与 `map_children`。`make_seq`/`make_alt` 拍平同种相邻容器；`*`/`+`/`-` 幂等；`2 * e` 构造 `times<E>`。
- 共享 typelist 工具集中在 `peg::detail`：`typelist`/`head`/`collapse_t`/`list_at_t`/`prepend_list_t`/`concat_two_t`/`concat_lists_t`/`ListContains`（不再使用 `RecListAt`/`rec_list_at_t`）。其他保留工具：`rep_of_t`/`opt_of_t`、`SeparatedListShape`（无 skip 字段，含 `minimum`）、`is_container_v`、`cut_check`、`child`/`child_t`、`is_*_v`。
- `cut_check` 是纯 trait（类体不放 `static_assert`，避免在 `requires` 或无关推导中硬触发）；`recognizer_rule.h` 的 `recognize_rule` 在体内对非 `PegExpr` body 报 `"peglib: RULE body must be a peg expression"`，对非法 cut 嵌套报 `"peglib: cut must be inside commit(...) without crossing repetition, optional, predicate, attempt, or a rule reference"`，并用 `if constexpr` 隔离后续求值避免次生错误刷屏。
- `leaves.h` 只含 `diagnostic.h` 与 `input_core.h`：保留 `fixed_string`、叶类型与工厂、`PegExpr`/`element_operand`/`as_expr`/`is_single_leaf_v`、`detail::record_*` 供识别器失败路径记录期望。

### 3.3 `Context`（`context.h`）

`Context<CharT, UserData = void, Diag = diag_full>` 只持有输入源（`unique_ptr<InputSourceBase<CharT>>`、缓存的 `m_fast_data`/`m_input_size`）、当前位置 `m_position`、诊断报告状态（furthest 位置、`expected`、quiet 计数、诊断帧栈指针）、`diag_full` interned 集合存储（`std::deque<unique_ptr<ExpectSet>>` + 开放寻址扩展表 + `list` 自有字符串池）、按 `EntryRef` 下标对齐的 `m_rec_summaries`（`FailureSummary` 向量）与 `m_user`。不再含 `TreeNode`/节点池/旧 memo 容器/cut 栈/LR 栈/skipper/recovery/`ConsumingFold`/`VerboseContext`。

公开成员要点：

- 构造：`Context(Range&)`、`Context(Range&, U user)`（`U` 归一要求与 `UserData` 一致，`Context(Range&&) = delete` 禁止悬垂临时区间）、`Context(FileSource&&)`（定义在 `file.h`）与 CTAD；不可拷贝、可 `noexcept` 移动。
- 读取：`mark`/`ended`/`next`/`reset`/`at`/`current`/`slice`/`input`/`contiguous_data`/`input_size`/`user`。
- 诊断：`diag_full`/`diag_single`/`diag_none` 三个 tag 类型；`diagnostics_enabled`/`full_diagnostics` 常量；`quiet_failures`/`unquiet_failures`、`begin_parse`（只重置 quiet/`has_error`/furthest/`expected`）、`open_rule`/`restore_quiet`/`diagnostic_push`/`diagnostic_pop`、`record_failure`（`detail::Expectation` 与 `ExpectedItem` 两个重载，后者把文本拷贝入 `m_owned` 池走 `Form::owned`）/`record_failure_lazy`（`records_failure_at` 门控通过后才调用 producer）、`merge_failure`/`absorb`、`furthest_failure_pos`/`expected`/`has_error`/`take_error`。
- 内部桥（供识别器与表同步，对调用方可见）：`rec_entry_opened`/`rec_publish_summary`/`rec_replay_summary`（`absorb` 自带 `m_quiet != 0` 屏障，quiet 调用不漏摘要）/`rec_reset_summaries`（清空 `m_rec_summaries`，重置 `m_has_error`/`m_furthest_failure_pos`/`m_expected` 报告字段，并调私有 `clear_expectation_storage`）/`rec_release_before`（转发 `InputSourceBase::release_before`）。`diag_none` 下这些方法全部被 `if constexpr` 裁成空内联，零堆分配。

### 3.4 `G::parse`、`G::recognize` 与 `ParseResult`

- `G::parse(ctx)` → `ParseResult<G, StartTag, Ctx>`（要求 `Derived` 有 `_peg_start`，缺时体内 `static_assert` `"peglib: parse(ctx) requires PEG_START in grammar"`）。
- `G::parse(rule, ctx)` → `ParseResult<G, Tag, Ctx>`（保留显式根 entry；非本语法句柄 `static_assert` `"peglib: rule handle is not a RULE of this grammar"`）。
- `G::parse(ctx, actions)` / `G::parse(rule, ctx, actions)` → `R` 非 void 为 `std::optional<R>`，`R` 为 `void` 为 `bool`（`parse_shortcut_entry` 以 `if constexpr (std::is_void_v<R>)` 分支直接返回 `std::optional<R>` 或 `bool`，无独立返回类型模板，避免 `std::optional<void>` 硬错）。返回类型写 `auto`，在 `parse_shortcut_entry` 体内先检查 `ShortcutActionsFor`（`FixedValueActions || TypedRuleFor`），不可归约时 `static_assert` `"peglib: Actions cannot reduce this rule"`，`if constexpr` 分支内推导 `R` 与执行归约。`parse(ctx, actions)` 带 `requires (!detail::is_rule_handle_v<...>)` 排除规则句柄误匹配。
- 4 个 `parse` 和 2 个 `recognize` 对全部合法调用无歧义，`decltype` 精确等于上述类型（`recognition_table_test.cpp` 用 `static_assert(std::is_same_v<...>)` 逐一锁定）。
- `parse(ctx)`/`parse(rule, ctx)` 用 `Build=true` 识别到局部 `RecognitionTable`，成功 `std::move(table).seal(root)` 后连同根 `EntryRef` 与 `ActionContext` 构造 `ParseResult`（保留公开 `(RecognitionTable&&, EntryRef, Ctx&)` 构造函数）；失败返回默认空 `ParseResult`。`ParseResult` move-only，公开 `explicit operator bool`/`root`/`view`/`table`/`reduce(actions)`（返回 `R`，空结果抛 `std::logic_error`），无 `action_context()` getter。模板默认参数 `Ctx = detail::default_rule_context_t<G>`（`SemanticInputContext`）**仅供默认构造空结果对象与纯类型查询占位**：`SemanticInputContext` 没有 `mark`/`input_size`，三参构造在省略 `Ctx` 时无法传入真实 `Context`，且不同 `Ctx` 特化间无隐式转换；手写接收 `G::parse` 返回值或要 `reduce` 时必须写 `auto`/`decltype` 或完整 `ParseResult<G, Tag, 真实Ctx>`。
- `parse(ctx, actions)` 从工作表根 `table.root()` 直接归约（不 seal 不复制表），识别失败不执行任何 Actions。
- `G::recognize` 两个重载用 `Build=false` Drop 识别（保留 memo 状态/终点/诊断摘要于工作表生命周期内，函数结束释放表），返回 `bool`，支持三种 `Diag`。
- 所有入口都是**前缀匹配**：要整串匹配须文法自带 `>> eof` 或调用方检查 `ctx.mark()`（或 yueshi token 流的 EOS 哨兵位置）。

已删除过渡符号：`peg::recognition_grammar`、`peg::recognition_leaves`、`peg::parse_recognition`（2 个）、`G::parse_string`、`VerboseContext`。

---

## 4. SemanticActions 契约

### 4.1 typed Actions

单入口 `actions.reducer(Tag{})` 选择 Reducer 对象，随后以 `reducer(peg::Span rule_span, body_args...)` 调用：

- **值叶与 void 叶**：`node_value` 显式偏特化：`tok_t<E>` → `box<typename Ctx::value_type>`（运行时 `token_at` 简化为 `m_input->at(sp.start)`），`tok_lit_t<N>`/`matcher_t<F>` → `box<Span>`；其余叶/谓词/`cut` 默认 `box<void>`（不贡献参数）。`node_value` 主模板提供 `box<void>`，因此新增叶类型无需特化即可作 void 叶。
- **规则类型解析 `lookup_rule<Tag, Actions, Map>`**：固定 `value_type` → `RULE(name, T)` 非 void 锚点 `tag_declared_t` → `reducer_seed_box`（`result_type` 或单一非模板显式返回 `operator()`，支持 `void`）→ `Map`（`find_binding`）。锚点与种子都不进 `Map`，保证 `relax_tag` 单调增长与 `fixed_point_map` 不动点收敛；规则可达 Tag 集 `reachable_tags_t<G, Tag>` 是 DFS 后序拓扑序（依赖在前，1–2 轮收敛）。
- **分支模式 `BranchCallMode`（编译期 `branch_call_mode` 与运行时 `reduce_branch` 同一判定源）**：
  1. `reduce`：位置参数 Reducer 可调用 → `TypedReduceCall` 调用并以 `static_cast<R>` 返回（`R` 为 void 时 `void` 返回）。
  2. `separated_list`：普通位置不可调用但满足 `SeparatedListShape`（`Sep` 为 void、`Item` 非 void）且单向量 `vector<Item>` Reducer 可调用 → 先归约首 `Item`、再逐 `group` 归约 `Suffix` 收集到 `reserve(count+1)` 的 `vector`，作为唯一参数调用一次 Reducer。
  3. `transparent_one`：`Args` 恰 1 个 → `TypedTransparentOneCall<R>` 透传并 `static_cast<R>`（嵌套 `alt` 走 `TypedExprOps<alt>` 而非规则分支 Reducer）。
  4. `transparent_zero`：`Args` 为空 → 先 `reduce_node<B>` 完整消费 BodyItem（包括内部子规则归约），再由 `TypedTransparentZeroCall<R>` 对 `void` 返回 `void`、非 void 返回 `R{}`。推导侧 `branch_outcome` 对非 void `Reducer` 种子也返回对应 `Seed`（`box<Seed>`），与运行时 `R{}` 严格一致。
  5. `invalid`：非锚点规则 `TypedRuleFor` 为 false；锚点规则若实际走到体内由 `static_assert` 报出。
- **根 `commit(alt)` / `attempt(alt)` 切分统一**：`commit`/`attempt` 在 `m_body` 中不产生自己的包装项（内部 `alt` 的 `choice` 头直接是规则 body 第一项），因此 `UnwrapRootControl`（`unwrap_root_control_t`）在 `BodyBranches` 与 `TypedValueReducer::reduce_rule` 根处统一解包，使 `relax_tag`/`rule_verified` 的 `BodyBranches<Body>` 与运行时 `RootBody` 分支切分完全同源；非 `alt` 的 `else` 分支保留原 `Body` 供 `branch_args_of`/`TypedBranchRunner` 一致处理。嵌套 `seq` 内的 `alt` 是 `TypedExprOps<alt>` 值节点（读 `choice` 头、`common_value_box` 同类型分支值）。
- **未绑定 AST 与共享 `Map`**：`TypedValueReducer` 只遍历未绑定 AST（`rule_ref` 直接可见，无任何 `bound_rule`），所有子规则类型通过顶层唯一一份 `InferenceData<G, Tag, Ctx, Act>::map` 纯查表；`InferenceData::ok` 要求根类型可解析且 `AllRulesVerified` 对全部可达规则通过（锚点规则 `rule_verified` 按契约短路，其余核对实际选中分支模式的 `branch_outcome` 与目标 `box<R>` 严格 `std::is_same_v`）。查询 `TypedRuleFor` 对固定 `value_type` 恒 false。
- **执行顺序与值类别**：`TypedSeqFold` 严格左到右归约（局部变量持有中间值），回调以 `std::forward<Vals>(vals)...` 传右值给 `actions.reducer(Tag{})(span, ...)`，一次完整表达式内物化临时 Reducer；支持 move-only 参数与返回值、`void` Reducer 返回。selector 每次分支归约执行一次，透明分支不执行 selector。

### 4.2 固定 `value_type` Actions

- 概念 `FixedValueActions` 要求非 void `value_type`；`FixedValueReducer<G, Ctx, Act>` 持有一个 `ActionContext` 与一个可复用 `ReductionArena<V>`，hook 全部静态 concept 分派无虚函数。
- 规则分派顺序：`enter<Tag>` → `reduce_custom<Tag>`（仅当该 Tag 的 `reduce_custom` hook 可调用——由 Actions 自身约束筛选，如 yueshi 的 `kBytecodeCustomRule<Tag>`；结束校验 `cursor.depth() == 1 && cursor.at_end()`）→ `rec_chain_v<G, Tag>` 且有 chain hook 时的 `chain_level_run<Tag, 0>` → `FixedRuleBodyArgs<Body>` 默认参数打包与 `reduce<Tag>`。
- `rec_chain_v`/`RecChain<G, Tag>`（`RecChain` 无 Skip 模板参）基于 `rule_plan.h` 的 `LevelShape`（含 `left`、`ops_type`、`OperandTag`）与 `OpsInfo`（`tok_t<tok_is>` 或其非单 `alt` 组合）判定层形状，`valid_chain` 用 `constexpr` 局部 `std::int64_t ids[64]` 数组收集算子 id 检查 `<= 64` 与两两唯一并要求 `rec_cut_free<G, rule_ref<Base>>()`（外层 `valid_chain` 为 `consteval`，内部辅助用 `constexpr` 以避开 MSVC 19.51 嵌套 `consteval` 引用实参 C7595 限制）。
- `FixedProduces`/`fixed_produces_value_v`（`lexeme` 分支已删）与 `FixedExprOps`/`FixedRuleBodyArgs` 解外层 `commit`/`attempt` 消费 BodyItems：零值项照常递归消费控制头与子 `child` 不漏 Actions；`FixedRuleBodyArgs` 顶层 `seq` 按产值直接子项压栈、`fixed_sep_list` 平铺压入 item 值。chain 层 `chain_step` 支持带 `rhs_tok`（`rhs_view.source_begin()`）优先于 3 值版本，支持 `chain_pre_rhs` 与 `chain_finish`。
- 公开辅助：`ActionContext`（`void*` 存储 + 类型 tag 指针，`input<Input>()` 非 const/const 重载，`slice` 可选函数指针）、`ArgRange<V>`、`ResultOnlyReducer<R>`、`peg::reduce_cursor_child<G, Tag, Ctx, Actions>` 与 `peg::reduce_entry_value<G, Tag, Ctx, Actions>`、`ReductionArena<V>`。`EntryCursor` 提供 `index`/`advance_to`/`reducer_context`/`child`/`enter`/`leave`/`next`/`item`/`at_end`/`depth`（已删 `advance()`/`current()` 别名）及公开嵌套 RAII `EntryCursor::Scope`：`FixedValueReducer` 成员 `m_cursor` 跨规则复用同一个底层帧向量（无逐 `reduce_custom` 临时 vector/堆分配），每个 hook 通过 `Scope` 设定逻辑基址 `m_base` 使 hook 内 `depth()` 仍为 1、`enter()` 后为 2，且 `leave()` 在逻辑深度 0 时抛 `logic_error`（不会弹出外层 hook 的帧）；`Scope` 析构（含异常展开）恢复向量大小、`m_base` 与 `m_view_source`。`advance_to` 对空 body（`begin == nullptr`）目标 0 直接写 `nullptr`，不做空指针算术。

---

## 5. 内核架构与头依赖 DAG

### 5.1 表、memo 与 BodyItem

- `RecognitionEntry` 28 B、`BodyItem` 16 B（`static_assert` 固定；不新增 BodyItem 种类）。`EntryFlags`：`none=0`、`status_mask=0x03`、`memo_linked=0x04`、`lr_seed=0x08`、`lr_reentered=0x10`；`seal` 只保留 `status_mask`（已删 `skip`、`memo_pinned`、`with_flag`）。`RecognitionTable` 仍是非模板类。
- `MemoBuckets`：`find`/`link`/`unlink`/`replace`/`rehash`/`unlink_below`/`clear`/`invariants_hold`（去 `skip`/`skip_of`/`memo_pinned`；`unlink_below` 跳过 `evaluating` 与 `lr_seed`）。`replace` 先只读校验（两个 ref 有效且不同、`old` 已链接、`new` 未链接且 `memo_next` nil、key 相同、`new` 为 `match` 或 `abort`），校验后 `noexcept` 原地拼接（先带步数上界找前驱，再换桶头或前驱 `memo_next`，转移 `lr_seed`、清旧位、`m_size` 与 `m_swept_memo_links` 不变），无内存分配。
- `RecognitionTable` 非模板方法支持：`lookup_or_open(rule, pos)`（去 `SkipMode`；miss 统一走私有 `append_entry` 维护懒分配 `m_entry_round`；命中先做 `stale_memo_entry` 懒惰阈值判定，过期且非 `evaluating`、无 `lr_seed` 则 `unlink_from_memo` 落入 miss，过期判定在 `m_position`/`m_root` 副作用之前）、`open_lr_candidate`（不链接 memo 的 `evaluating` entry + 新 scratch 帧，强异常回滚）、`replace_memo`（`m_memo.replace` + `refresh_entry_round`）、`mark_lr_anchor`/`mark_lr_reentered`/`end_lr_head`/`set_lr_flag`/`refresh_entry_round`、`note_invalidation(pos)`（`++m_lr_round`、懒分配 `m_entry_round`、写 `m_invalidated_from[pos]` 与 `m_min_invalidated_pos`）、`set_root_ref`（非 nil 校验 `match`）、`push_lr_head_start`/`pop_lr_head_start`/`lr_head_count`、`clear()`（重置整张工作表：清空 entries/body/memo/scratch/scopes/LR 冷态/阈值 map/`m_root`，复位轮次与 swept 计数；由旧名 `clear_memo` 改名）`invariants_hold`（`live_evaluating` 统计**所有** `status == evaluating` entry，与不入桶候选帧的开放 scratch 一一对应）。
- BodyItem 契约与 R2 定稿一致（`group` 头、`one`/`zero`/`variable` 三种 shape、区间下标相对所属 entry body、子规则帧结束只向父 scratch 推一次 `EntryRef`），详见 `RECOGNITION_TABLE.md` §6.3。`recognize_rule` 返回 `MatchStatus`（已删 `RuleMatch` 结构），普通路径直接跑一轮 body 后 `succeed`/`fail`，LR 路径按 `rec_may_left_recurse<G, Tag>()` `if constexpr` 分流。
- `seal` 在独立冷代码头 `recognition_table_seal.h` 定义并由 `recognition_table.h` 底部包含（`recognition_table.h` 实测 <800 行）：非递归可达标记 → 精确 `reserve` → 按老下标升序拷贝并重映射 `child`；新表 `m_memo`/`m_scratch`/`m_scopes`/LR 阈值状态全为空默认，`invariants_hold()` 成立。

### 5.2 识别器内部清理（阶段 A 定稿沿用至 R3）

- `recognizer_scan.h` 已删 `RegularScan`/`RegularScanner`/`rec_regular_scan` 等独立机器（仅保留叶匹配与 `matcher` span 合法性检查），显式处理 `any_t`。
- `choice_plan.h` 的 `RecChoicePlan` 收敛为 8 位字符表模式：删除 `RecProbeToken`/`RecKeyProbe`/`rec_choice_key_*`/`key_kind`/`m_alt` 与非表 `entry` 分支，只保留 `table_mode`/`choose` 与表分派。`choice_plan_detail::TableProbe<Key>` 是**命名空间级模板**而非 `RecChoicePlan` 的嵌套私有类型：同一 `Key` 的所有 `Alt` 共享同一个探针类型，避免 `rec_first_matches<G, Probe, E>` 按 `Probe × AST` 笛卡尔积爆炸实例化（修复 MSVC `C1128` 节数超限与 >120s 编译）。
- `rule_plan.h` 已删 `RecSeparatedListInfo`/`rec_separated_list_min`/`rec_separated_list_skip`、64 槽 `RecChainTable` 等表机器、`RecPrefixPlan` 的 `prefix_tag()`/`spec`（保留 `PrefixTag`/`enabled`/`count`）；`RecPrefixPlan` 对 LR 前缀 `enabled == false`。
- 规则可达 Tag 统一由 `static_info.h` 的 `RuleTagsOfExpr` + `reachable_tags_t<G, RootTag>` 提供（DFS 后序、每个 Tag 只访问一次），cut BFS 用的 `FreshTagList`/`TagBfs`/`ReachableRuleTags` 移在 `static_effects.h` 的 `cut_reach_detail`。删 `outcome_from_branch_args`、`rec_rule_cut_free`（保留 `rec_cut_free`/`rec_cut_free_v`）、`RecMayAbort`/`rec_may_abort`、`DiagNoneContext`/`rec_diag_none`、`rec_check_runtime_capabilities`；保留 `rec_may_left_recurse` 与 `rec_may_left_recurse_v`。
- `EntryView` 保留 `entry(ref)` 等只读视图；删 `EntryRange::cbegin/cend`、`ScratchStack::frame`、`AuxiliaryData`；`RuleLookup` 的 `owns_evaluation`/`reentrant`/`matched` 保留。

### 5.3 版本化 LR 精确协议摘要

`rec_may_left_recurse<G, Tag>() == true` 时 `recognize_lr_rule` 执行（完整步骤见 R3 计划 §3.5 与 `RECOGNITION_TABLE.md` §7.3）：

- `lookup_or_open` 命中 `match`：恢复位置、重放摘要、若 `Build` 且父帧开放推 1 个 `child`；命中 `fail`/`abort`：重放摘要回起点返回状态；`reentrant()`（首轮 `anchor` 开放中）：`mark_lr_reentered`、重放空摘要、回起点返回 `fail`。
- miss（打开 `anchor`）：调 `rec_entry_opened`，建立外层 RAII `LrHeadStackGuard`（push/pop `m_lr_head_starts`）与 `RuleDiagGuard`（整个 head 只压一个 `DiagnosticFrame` 并 `open_rule` 暂置 quiet=0），`mark_lr_anchor(anchor)` 置 `lr_seed`。
- 第 1 轮 `body_mark` 只取一次（`input_position == pos`、scratch 为 `anchor` 帧基址、scope 深度为入口深度）：`st == abort` 先 `note_invalidation(pos)` 再 `fail(anchor, abort)`、清 `lr_seed`、清根、发布/重放累计 `history` 后返回 `abort`；`st == fail` 在 dframe 仍存活时记录 `RuleLabel`/`RuleName`（用静态存储指针：`Tag::label<G>()` 静态成员或 `Tag::name`），merge `history` 后按失败收尾；`st == match` 发布 `anchor` 为 `best`（`lr_seed` 保留、摘要发布），若 `!reentered || end1 <= pos` 直接进成功收尾，否则进入增长循环。
- 增长循环每轮先 `rctx.rewind(body_mark)` 回同一基址，再 `note_invalidation(pos)`（`best` 靠 `lr_seed` 保护），再 `open_lr_candidate` 开不入桶候选帧并跑 body：`match` 且 `end_pos > last_pos` 才 `replace_memo(best, cand)` 更新 `best`/`last_pos`/摘要并继续；`match` 未变长则候选留作不可达孤儿 entry（`seal` 丢弃）并 `break`；`fail` 保留旧 `best` 并 `break`；`abort` 则 `note_invalidation` → `fail(cand, abort)` → `replace_memo(best, cand)`（允许 `abort`）→ 进入整体 `abort` 收尾（不设 `m_root`、不推 `child`）。
- 成功收尾：`set_position(last_pos)` → `end_lr_head(best)`（清 `lr_seed`/`lr_reentered` 并刷新 `entry_round`）→ `diag_guard.finish()` → 发布并吸收一次累计 `history` → 最外层 `set_root_ref(best)`（非最外层 `m_root` 不动）→ `if constexpr (Build)` 且父帧开放时只 `push_child(best)` 一次。

### 5.4 三种诊断接入与 `FileSource` `release_before`

- `RuleDiagGuard`/`RuleFrameGuard` 对自定义无 `DiagnosticFrame`/`FailureSummary` 的 Ctx 用空壳类型替代，普通规则与 LR 规则共用摘要收尾逻辑：规则成功直接把累计 `history` 发布到 entry 摘要槽供 memo 命中重放；规则失败在 dframe 未弹栈时记录标签/规则名、merge 进 `history` 后关帧，再发布与重放（`absorb` 内部有 quiet 屏障，故 quiet 规则摘要在后续非 quiet 重放时才生效——与 legacy 对齐由差分验证）。
- 叶子失败在 `recognizer_scan.h` 按 legacy `leaves.h` 逐项调 `record_*`（`pred` `F::name` 或 `"terminal"`、`tok_is` `e.name`、`any` `"any element"`、`ch`/`rng`/`set`/`lit`/`tok_lit`/`eof`/`eol`；`matcher` 失败不记录叶期望），全部经 `record_failure_lazy` 由 `m_quiet` 与 `diag_single` 位置门控决定是否调用 producer。`neg` 谓词包 quiet RAII（`&` 不 quiet，`attempt` 不解 quiet）。
- **FIRST 裁剪与诊断的关系（R3 定稿决策）**：`recognize_alt_expr` 在 `ForceGeneric || rec_has_diagnostics<Ctx>()` 时走纯顺序 `alt_branches(..., use_first_skip=false)`（不做 FIRST 分支跳过与 `RecPrefixPlan` 前缀分解），因为 FIRST 跳过会省略被跳过叶/规则的期望记录，导致 `diag_full`/`diag_single` 与 legacy 出现差异；`diag_none` 才走 `RecPrefixPlan`/`RecChoicePlan` 表与 `use_first_skip=true`。阶段 A 实测禁 FIRST 裁剪后 8.14M 次诊断差分检查为 0 差异，token 序列与 `FileSource` 跨页 LR/cut 差分亦 0 差异。非 LR 随机/固定种子测试与 LR 测试同时覆盖三 `Diag` 的一致性。
- `RecognizerContext::cut()` 调 `table->cut()` 后（`requires` 探测）调 `input->rec_release_before(table->lowest_reach())`；`iteration_matched` 在摊销 sweep 使 `memo_buckets().size()` 变小时同样调 `rec_release_before(lowest_reach())`。`lowest_reach()` 取 scope floor 与 `m_lr_head_starts` 最小值之 min，保证分页输入在 cut/sweep 释放页面后，归约或回溯仍可磁盘重读。

### 5.5 头文件依赖 DAG（无环）

- `input_core.h`、`diagnostic.h`（独立基础头）；`context.h` → `diagnostic.h`, `input_core.h`。
- `leaves.h` → `diagnostic.h`, `input_core.h`；`expr.h` → `leaves.h`。
- `static_info.h` → `expr.h`；`static_effects.h` → `static_info.h`；`choice_plan.h` → `static_effects.h`, `recognition_entry.h`。
- `recognition_entry.h` → `input_core.h`；`recognition_memo.h`/`recognition_scope.h` → `recognition_entry.h`；`recognition_table.h` → 两者（底部含 `recognition_table_seal.h`）；`rule_plan.h` → `recognition_table.h`, `static_effects.h`。
- 五个 `recognizer_*.h` 保持链式包含（`recognizer_rule.h` 显式含 `static_effects.h` 并依赖 `choice_plan.h`/`recognizer_choice.h` 等链）。
- `semantic_actions.h` → `recognition_entry.h`（只含标准库，不含 `grammar.h`）；`semantic_node_types.h` → `semantic_actions.h`, `expr.h`, `static_info.h`；`semantic_type_deduce.h` → `semantic_node_types.h`；`semantic_reduce_typed.h` → `semantic_type_deduce.h`, `rule_plan.h`；`semantic_value_items.h` → `rule_plan.h`, `semantic_actions.h`；`semantic_reduce_value.h` → `semantic_value_items.h`。
- `grammar.h` → `expr.h`（不含 `context.h`/`parse.h`）；`parse.h` → `grammar.h`, `context.h`, `recognizer_rule.h`, `semantic_reduce_typed.h`, `semantic_reduce_value.h`；`peglib.h` → `context.h`, `grammar.h`, `parse.h`, `file.h`。
- 已删的 7 个旧头 `capture.h`、`capture_fold.h`、`direct.h`、`fold.h`、`semantic_fold.h`、`transaction.h`、`core.h` 均不存在；`input.h` 仅保留为含 `file.h` 的薄兼容包含（无人依赖）。

---

## 6. 规则诊断契约与 `compile_fail` 固定文案

`test/compile_fail/check.cmake` 用 `string(FIND)` 匹配唯一子串。跨 MSVC/GCC/Clang 稳定的做法是把需要固定文案的检查放在**函数体 `static_assert` + `if constexpr`**，因此这类负向检查不能用 `requires`/`decltype` 当 SFINAE 探测（函数体 `static_assert` 不在替换立即上下文中，会硬报错）：

| 场景 | 固定文案（`// expect:` 原文） |
|---|---|
| `parse(ctx)` / `parse(ctx, actions)` 缺 `PEG_START` | `peglib: parse(ctx) requires PEG_START in grammar` |
| `parse(rule, ...)` / `recognize(rule, ...)` 或嵌套引用跨文法句柄 | `peglib: rule handle is not a RULE of this grammar` |
| `parse(ctx, actions)`、`parse(rule, ctx, actions)` 或 `ParseResult::reduce` 不可归约 Actions | `peglib: Actions cannot reduce this rule` |
| `RULE` body 非 `PegExpr`（如 lone `'a'`） | `peglib: RULE body must be a peg expression` |
| `cut` 不在 `commit` 内或跨 repetition/opt/predicate/attempt 边界 | `peglib: cut must be inside commit` |
| 双 `RULE` 同名、`PEG_START`/`PEG_LABEL` 早于规则、未声明规则名 | 编译器原生重定义/未声明诊断（匹配 `a_tag`/`entry`/`missing_rule`） |

`TypedRuleFor` trait 本身仍可作为正向/负向类型级 `static_assert` 条件使用（其内部走 `rule_box` → `no_value`，不触发函数体 `static_assert`）。

---

## 7. yueshi 迁移形态（生产接入）

- **`LuaParser`**：`yueshi/include/lua/parser_grammar.h` 为纯文法（65 条规则，无 `ACT` 宏；其中 58 条有对应动作 lambda，7 条 `parlist`/`field`/`args`/`primary`/`simple_exp`/`exp`/`stat` 走锚点或 `transparent_one`；优先级阶梯不改写成 LR）。正式 typed Actions `BasicLuaAstActions<Ctx>`（`parser_actions.h`，CTAD，成员 `Ctx* input`、`std::size_t reduce_calls`）通过 `kAstActionTag<Tag>` 与 `ast_action<Tag>()` 承载原 58 个 lambda，参数 `(auto& c, peg::Span, ...)` 等原形态保留；非动作规则由 `ActReducer` 在 1 参时透传。
- **`Parser`**（`parser.h`/`parser.cpp`）：无 `ParserMode`；`parse()` 无参，开头 `m_context.reset(0)` 后运行 `LuaParser::parse(m_context, actions)`，检查 `m_consumed + 1 >= m_stream.size()` 才交付 `AstDocument`。`take_errors()` 保留 `take_error()` 与 `d->position() > m_consumed` 过滤，共享格式化辅助 `parser_diagnostic_text` 与 `format_chunk_error` 供 `bytecode_entry.cpp` 复用。
- **`LuaLexer` 与 `BasicTokenizer`**：`lex_grammar.h` 纯文法（`ws`/`linebreak`/`comment_line` 带 `StreamToken` 锚点，`lexer` 保留 `vector<StreamToken>` 锚点）；`BasicLuaLexerActions<Ctx>`（`lex_actions.h`）仅为 `numeral`/`name`/`string_short`/`string_long`/`comment_long`/`ops`/`lexer` 7 个 Tag 返回 Reducer，其余返回 `void` 走透明/`transparent_zero`。`BasicTokenizer` 单参构造（无 `LexerMode`），在 `Diag` `m_context` 上直接 `LuaLexer::parse(m_context, actions)`；保留 `#!` 跳过、`EscapeError` 哨兵与 `take_error()` 逐字格式化。
- **`BytecodeBackend`**：直接实现固定 `value_type` hooks（`InputCtx` 保持 `Context<StreamToken, ParserUser, diag_none>`，`value_type = SemValue`），公开计数器 `enter_calls`/`reduce_calls`/`custom_calls`；删除 `SemanticBackendBase`、`custom_rule`、`custom_fold` 与全部 `fold_*_custom` 及 `recognition_actions.h` 桥接层。普通 `fold_*` worker 保留 `InputCtx&` 签名，由 hooks 通过 `actx.input<InputCtx>()` 传入；`reduce_custom` 在 `EntryCursor` 上执行 10 个 custom 规则的 lowering。
- **`compile_bytecode`**：去掉 `bool capture` 参数，在 `FastCtx`（`diag_none`）上 `LuaParser::parse(fast)` 一次识别，仅当 `parsed` 成功且 `!(fast.mark() + 1 < stream.size())` 且 `!lex_failed` 时初始化 `LoweringContext` 并 `parsed.reduce(backend)`；否则不跑 lowering，保留 `lex_errors` 并在 `Context<StreamToken, ParserUser, Diag>` 上跑 `LuaParser::recognize(dctx)` 以共享格式化函数生成与 `BasicParser::take_errors()` 逐字一致的语法错误（`bytecode_compiler_test` 的 `bc.errors == pr.errors` 已验证）。

---

## 8. 验证与构建约定

- 文法测试目标在 MSVC 上使用 `/W4 /WX /utf-8 /bigobj`，GCC/Clang 使用 `-Wall -Wextra -Wpedantic -Werror`（`peglib_test_warnings`）；`warnings_check.cpp` 验证警告即错误未被关掉。`compile_fail` 各用例 `EXCLUDE_FROM_ALL` + `RUN_SERIAL` 由 CTest 构建并要求失败且日志含 `// expect:` 子串。
- CI 矩阵（`.github/workflows/ci.yml`、`.github/workflows/quality.yml`）步骤不改：GCC 15 / Clang 22 全构建与全 CTest、GCC ASan+UBSan、Clang 22 `clang-format`（`include`/`test` 非 doctest `.h`/`.cpp`）与 `include/` ASCII 检查、`clang-tidy`（`peglib_tidy_check`）及 GCC `gcovr` 行覆盖 ≥ 80% 由 CI 执行。本机 MSVC 验收与 clang-tidy/clang-format 实测数据见 `RECOGNITION_TABLE.md` §16。
- 仓库内自包含/无 `/bigobj` 单头编译对公开核心头做“单独包含”与“先 `<peglib.h>` 后该头”两种顺序验证（`cl /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8 /c`，不加 `/bigobj`）。
