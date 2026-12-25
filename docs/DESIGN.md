# peglib 设计：编译期 PEG 文法与 RecognitionTable 内核

本文是 **RecognitionTable 唯一引擎**下的现行架构与契约规范。用户向用法与代码示例见根 [README.md](../README.md)，相对 pre-R3 的非兼容变更与迁移对照表见 [CHANGELOG.md](../CHANGELOG.md)。R0–R3 的分阶段过程记录与 pre-R3 性能/方案历史已归档至 [archive/README.md](archive/README.md)，均不是现行规范。

---

## 1. 目标与能力边界

### 1.1 目标

- **文法是 C++ 编译期类型**：`struct PEG_GRAMMAR(Name) { ... };` 或手写 `struct Name : peg::grammar<Name>`；文法成员只写纯 PEG 表达式（`RULE`），不绑定 `NodeType`，不含动作宏。
- **识别与语义严格分离**：识别器只写 `RecognitionTable`（`RecognitionEntry` / `BodyItem` 与 packrat memo），`SemanticActions`（外部 typed 或固定 `value_type`）只在最终接受路径上执行。
- **单一核心数据结构**：`RecognitionEntry` 同时承载 memo key 与 memo answer，`MemoBuckets` 只保存 `EntryRef` 桶链头；packrat、回溯、cut 与左递归都在表上操作。
- **多消费者复用**：同一 sealed `ParseResult` 可被多个不同 Actions 顺序归约，互不共享后端输出。
- **结构与头文件约束**：头文件依赖无环、公开头 ASCII-only、所有 `include/` 下头文件 `< 800` 行；识别模板随文法/诊断/Build 实例化，`RecognitionTable`/`MemoBuckets`/`EntryCursor` 等非模板化。

### 1.2 能力边界（明确不做）

- **自动空白跳过**：不做隐式 skipper；文法显式写 `ws` 规则并放在需要的位置。这样 memo key 保持 `(rule, source_begin)` 单维，不引入 skip 分维。
- **内置错误恢复**：不做恢复集/同步宏驱动的多错误恢复；报告最远失败位置的期望集合，配 `PEG_LABEL` 与 `Context::take_error()`。需要恢复语义的调用方可在应用层自行分段重试。
- **无损 CST 树执行器**：`seal` 发布的是按规则组织的 `RecognitionTable` DAG；若未来需要无损 CST，应以明确的完整记录模式实现，而不是并存第二套执行器。
- **投机副作用提交**：`Actions` 不在识别期运行，局部投机副作用回滚模型不属于本架构。

---

## 2. 核心不变量

1. **文法类型纯净**：`expr.h` 与 `leaves.h` 是按值保存的纯表达式类型（`is_peg` 标签、`rule_ref<Tag>` 句柄、`child_list` 存储），不包含 `Context` 指针、执行器或 `.parse()`；`expr.h` 与 `leaves.h` 均不包含 `context.h`。归约器直接遍历未绑定表达式类型，不实例化任何按规则绑定的包装类。
2. **规则身份文法本地化**：`RULE` 生成 `name_tag`、`static constexpr rule_ref<name_tag> name` 和 `name_body()`。`grammar_rule_id<G, Tag>()` 是文法本地 32 位规则编号，不使用进程全局注册序号。跨文法句柄进入 `body` 或公开入口触发固定 `static_assert`。
3. **Entry 终态不可变、引用图是 DAG**：每个 `RecognitionEntry` 只经历一次 `evaluating → match/fail/abort` 原地终态发布；`fail` 时 `body_count == 0`。发布后 status、span 与 `m_body` 切片不被改写。左递归增长通过产生新版本 entry 并在桶内原位替换当前 best 实现；旧版本保持完整供已引用它的父 body `child` 读取。`EntryRef` 是稳定数组下标而非指针，`m_entries` 扩容不使其失效（但视图自身的生命周期不超过表与输入 Context）。
4. **memo 唯一键与桶内唯一当前答案**：memo key 为 `(rule, source_begin)`。任意时刻 `MemoBuckets` 中同一 key 至多一个带 `memo_linked` 的 entry（当前 best）。普通 miss 在查桶前桶内无该 key；LR 生长候选由 `open_lr_candidate` 创建且**不提前入桶**；`replace_memo`（底层 `MemoBuckets::replace`）原地一出一进并转移 `memo_linked` 与 `lr_seed`，桶大小 `m_size` 不变。
5. **回溯与 floor 清理不破坏可达引用**：`Mark` 只含输入位置、scratch 大小和 scope 深度；`rewind` 收回活动 scratch/scope，不通过 `resize` 删除 memo 或开放 body 仍引用的 entry。桶链接摘除（cut/摊销 sweep/懒惰失效）只清 `memo_next`/`memo_linked`，保留 entry 的 status、span 和 body 供已有 `child` 引用读取，不可达孤儿 entry 由 `seal` 丢弃。
6. **Actions 只在最终接受路径执行**：投机分支、失败分支与 LR 中间候选都不执行 Reducer 或固定 hook；memo 命中只恢复终点、状态并**重放诊断摘要**，不重放 Actions 输出。识别失败时 Actions 零调用。
7. **异常安全与可复用**：`recognize_into_table` 开头在表非空或需要时重置诊断摘要并调用 `input->begin_parse()`；识别期抛出异常时外层 `catch (...)` 调 `table.clear()`（重置整张工作表的 entries/body/memo/scratch/scopes/LR 冷态与 `m_root`）与 `input->rec_reset_summaries()`，恢复输入位置到 `start_pos` 后原样重抛。`RuleFrameGuard`/`RuleDiagGuard` 在 `succeed`/`fail` 后立即 `release()`，析构兜底时收回帧并清 `lr_seed`/`lr_reentered`；LR head 的 `LrBestFlagGuard` 在异常路径只清 `best` 的 `lr_seed`/`lr_reentered` 而**不刷新 `m_entry_round`**，使半成品 `best` 因轮次低于本轮阈值而被懒惰淘汰。因此调用方即使绕过 `recognize_into_table` 在 `detail::rec::recognize_rule` 外层局部 catch，`invariants_hold()` 与 `memo_buckets().invariants_hold()` 也成立。归约期抛异常时 arena 参数按构造逆序析构，工作表随栈销毁。
8. **固定布局与 32 位下标检查**：`RecognitionEntry` 为 28 B、`BodyItem` 为 16 B（均有 `sizeof` 与 `trivially_copyable` 静态断言）。位置、下标与偏移经 `detail::checked_u32` 检查，达到 32 位上限抛 `std::length_error`，绝不静默截断。

---

## 3. 文法书写面、公开入口与 Context

### 3.1 公开头与四个宏

- `<peglib.h>`（`include/peglib.h`）：包含 `peglib/context.h`、`peglib/file.h`、`peglib/grammar.h`、`peglib/parse.h`，提供完整 API（含 `FileSource`/`from_file`、`SourceMap`、`Diagnostic::format`、全部识别与 Actions 接口）。
- `<peglib/parse.h>`：可独立包含，传递包含 `Context` 与 `grammar.h`，定义 4 个 `G::parse` / 2 个 `G::recognize` 成员模板体和 `ParseResult`。公开成员函数体在 `parse.h` 定义、声明在 `grammar.h`（两者通过前置声明协作，无头包含环）。
- `<peglib/file.h>`：定义 `Context(FileSource&&)` 构造与 `from_file`。

只有四个面向用户的宏：

| 宏 | 展开与语义 |
|---|---|
| `PEG_GRAMMAR(Name)` | 单参数、非变参基类子句：`Name : ::peg::grammar<Name>` |
| `RULE(name)` / `RULE(name, T)` | 声明 `name_tag`（含 `declared`、`name`、`body<G>()`、`in_grammar<G>()`、`has_label<G>()`、`label<G>()`）、句柄 `name` 和 `name_body()`；variadic `__VA_ARGS__` 配合 `PEG_HEAD`/`PEG_TAIL` 允许 `T` 含逗号 |
| `PEG_START(name)` | 要求 `name` 是前序已声明 `RULE` 句柄（`PEG_IS_RULE` 检查），声明 `_peg_start` |
| `PEG_LABEL(name, text)` | 同样要求前序 `RULE`，声明 `fixed_string name_label` 供失败报告 |

`RULE(name, T)` 中的 `T`（`tag_declared_t<Tag>`，非 void 时生效）是 **typed Actions 结果类型锚点**：优先级高于 Reducer 静态种子，用于类型推导和分支参数检查；不改变识别、memo key 或识别位置。

`peg::grammar<Derived>` 提供裸名叶（`any`/`eof`/`eol`/`cut`/`eps`/`digit`/`xdigit`/`alpha`/`alnum`/`upper`/`lower`/`space`/`blank`/`punct`）、工厂（`pred`/`ch`/`rng`/`set`/`lit`/`tok_is`/`tok`/`tok_lit`/`matcher`/`commit`/`attempt`）、`to_dot()`/`to_dot(rule)` 与 4 个 `parse`、2 个 `recognize` 静态成员模板。无 grammar-wide `NodeType`/`node_type`。

### 3.2 六个入口与 `ParseResult`

| 调用 | 返回类型 | 行为 |
|---|---|---|
| `G::parse(ctx)` | `ParseResult<G, StartTag, Ctx>` | `Build=true` 识别 → 成功 `seal`；失败返回默认空 `ParseResult`；不执行 Actions |
| `G::parse(rule, ctx)` | `ParseResult<G, Tag, Ctx>` | 同上，显式指定根 `rule`（即使该规则本可透明省略也保留根 entry） |
| `G::parse(ctx, actions)` | `R` 非 void 为 `std::optional<R>`，`R` 为 `void` 为 `bool` | `Build=true` 识别到工作表后从根 `EntryView` **直接归约**（不 seal、不复制表），随后释放工作表；失败返回 `std::nullopt` 或 `false` |
| `G::parse(rule, ctx, actions)` | 同上 | 同上，显式根 `rule` |
| `G::recognize(ctx)` / `G::recognize(rule, ctx)` | `bool` | `Build=false` Drop 语义 body（`body_count` 与 `BodyStorage` 恒 0），保留识别 memo 至调用结束 |

约束与边界：

- `(ctx, ...)` 重载带 `requires (!detail::is_rule_handle_v<...>)` 以排除把规则句柄误作 `ctx`；这只是重载区分，不是能力 SFINAE。
- 能力约束用**函数体固定文案 `static_assert`**（见第 6 节）。`TypedRuleFor` 仅作类型查询 concept。
- 所有入口都是**前缀匹配**：在 `ctx.mark()` 处开始匹配；要整串匹配须文法自带 `>> eof` 或调用方检查 `ctx.mark()`（yueshi token 流有 EOS 哨兵，检查 `mark() + 1 >= stream.size()`）。识别失败或异常时位置回到调用前起点。
- `ParseResult<G, Tag, Ctx = detail::default_rule_context_t<G>>` 为 move-only、默认可构造（失败态）。公开 `explicit operator bool()`（根有效且 `match`）、`root()`、`view()`、`table()`、`reduce(actions)`。`reduce` 返回 `R` 本身（不包 `optional`），失败/默认空结果抛 `std::logic_error`，不可归约 Actions 触发固定 `static_assert`。`ParseResult` 通过内部 `ActionContext` 保存输入上下文指针，`ctx` 及其 `user()` 资源必须活到 `reduce` 完成；无跨 `Ctx` 特化隐式转换。默认模板实参 `SemanticInputContext<...>` 仅供默认构造空结果和纯类型查询使用，不能由 `G::parse` 直接赋给省略 `Ctx` 的 `ParseResult<G, Tag>`。

### 3.3 `Context` 与三种诊断策略

`peg::Context<CharT, UserData = void, Diag = peg::diag_full>` 持有非 owning 连续输入视图或拥有的分页 `FileSource`、当前位置 `m_position`、诊断报告状态、`diag_full` 的期望集合 interned 存储、按 `EntryRef` 下标对齐的 `m_rec_summaries` 以及 `m_user`。

| `Diag` 策略 | 行为 |
|---|---|
| `diag_full`（默认） | 记录最远失败位置的完整期望集合（`FailureSet`/`ExpectedSet` 可迭代） |
| `diag_single` | 最远失败位置只保留一个期望项 |
| `diag_none` | 不记录期望、不分配摘要容器；成功/失败/abort 状态与消费位置与前两者一致 |

要点：

- 构造支持左值 `Range&`（`Range&&` 删除以禁止悬垂区间）、`Context(Range&, U user)`、`Context(FileSource&&)` 与 CTAD；不可拷贝、可 `noexcept` 移动。`user()` 返回 `UserData&`（`void` 时 `static_assert`）。
- 读取成员：`at`/`current`/`next`/`mark`/`reset`/`ended`/`input_size`/`slice`（积分元素）/`contiguous_data`（分页返回 `nullptr`）/`input`。
- `take_error()` 返回 `std::optional<peg::Diagnostic>` 并清空当前报告字段（`has_error()` 变 false），是一次性取值接口。`begin_parse()` 在每次识别入口自动调用，重置 quiet、`has_error`、furthest 与 `expected` 报告字段。
- 内部同步桥（公开可见供识别器调用）：`rec_entry_opened`/`rec_publish_summary`/`rec_replay_summary`（`absorb` 自带 `m_quiet != 0` 屏障，quiet 内摘要在后续非 quiet 重放时才生效）/`rec_reset_summaries`（清空 `m_rec_summaries` 并重置 `m_has_error`/`m_furthest_failure_pos`/`m_expected` 和期望存储）/`rec_release_before`。`diag_none` 下这些方法经 `if constexpr` 编译为空。
- 叶期望渲染：字符叶转义（`'a'`、`'\n'`、`'\U00004E2D'` 形式），`set`/`rng` 渲染范围或字符列表，`lit` 带引号，`tok_is` 渲染其名字（默认 `<token>`），`any` 渲染 `<any element>`，`pred` 用 `F::name` 或 `<terminal>`；非积分元素经 ADL `to_display_cpo`（除非返回 `<token>`）。`matcher` 自身失败不记叶期望；`PEG_LABEL` 将规则自身的 `RuleName` 期望替换为 `ExpectedKind::RuleLabel`。`!e` 内 quiet，`&e` 不 quiet，`attempt` 不解 quiet。
- `peg::ParseError` 保留为普通公开值异常类（`position()`/`expected()`/`to_diagnostic()`/`what()`），供调用方自行 throw/catch；引擎本身不抛 `ParseError`。
- `FileSource` 分页：在 cut 和摊销 sweep 实际推进/清理时调用 `input->rec_release_before(lowest_reach())` 释放 floor 之前的页面，后续 `at()`/`slice()`（包括 `ParseResult::reduce` 时）透明重读磁盘。

---

## 4. SemanticActions 契约

共同原则：Actions 只在识别成功后执行（`parse` 类入口在识别失败时不调用任何 Reducer/hook；`ParseResult::reduce` 对空结果先抛 `logic_error`），子项严格从左到右，异常原样传播并逆序析构已构造中间值。

### 4.1 typed Actions（`actions.reducer(Tag{})`）

#### 选择器与 Reducer 探测

typed `Actions` 提供 `actions.reducer(Tag{})`，返回 Reducer 对象（或 `void` 表示该 Tag 无 Reducer——例如模板 selector 的 `if constexpr` 链无兜底 `else` 落到末尾自然返回 `void`）。唯一归约调用形式为：

```cpp
actions.reducer(Tag{})(peg::Span rule_span, body_args...);
```

`semantic_actions.h` 中的 `peg::detail` 探测类型：

- `tag_reducer_t<Actions, Tag>` = `remove_cvref_t<decltype(Actions::reducer(Tag{}))>`；selector 返回表达式保留 cvref 于 `reducer_call_result_t<Actions, Tag, Args...>` = `decltype(std::declval<Actions>().reducer(Tag{})(Span, Args...))`。`RuleReducerInvocable` 为 `requires { std::declval<reducer_call_result_t<...>>(); }`（兼容 `void` 返回与非默认构造返回）。因此非 const `operator()` 配 `const Red&` selector 返回、`&` 限定 `operator()` 配按值返回等在静态探测与运行时同样不可调用；`TypedRuleFor` 统一对 `Actions` 做 `remove_cvref_t`。
- `reducer_seed_box<Actions, Tag>`（静态结果种子，返回 `box<R>` 或 `no_value`，`R` 为 `remove_cvref_t` 且允许 `void`）：
  1. 无 Reducer（`tag_reducer_t` 为 `void`）→ `no_value`；
  2. `Red::result_type` 存在 → `box<remove_cvref_t<typename Red::result_type>>`（支持 `void`；不实例化 `&Red::operator()` 或 `operator()` 体）；
  3. 否则 `&Red::operator()` 无歧义且匹配 12 种非 volatile 成员函数指针形态（cv/`&`/`&&` × 有无 `noexcept`）→ `box<remove_cvref_t<返回类型>>`；
  4. 否则 → `no_value`（重载无 `result_type`、模板 `operator()` 无 `result_type` 走晚期松弛）。
- **`auto` 返回契约**：无 `result_type` 的唯一非模板 `operator()` 必须写显式非 `auto` 返回类型（lambda 写 `-> R`）；对 `auto` 函数体取成员指针地址会强制实例化函数体，可能产生硬错误或递归实例化。有 `result_type` 时允许模板/重载/`auto` `operator()`（`result_type` 只避免种子阶段实例化 `operator()` 体，后续验证和运行时仍会实例化真实调用）。
- `Actions` 为 `const` 或 selector 返回 `const Red&` 时与上述 `remove_cvref_t`/`declval` 规则一致；`ResultOnlyReducer<R>` 只有 `using result_type = R`，用于给纯透明环/透明分支播种，本身不可调用，运行时透明分支也不执行 selector。

#### 节点值与分支参数

未绑定表达式 `node_value<E>` 与 `branch_args_of<E>`：

- 规则引用 `rule_ref<Tag>` 为 1 个子值（类型经 `lookup_rule` 解析）；子规则归约为 `void` 时不向父参数列表贡献参数，但运行时仍完整执行其归约。
- 值叶：`tok_t` 产出 `Ctx::value_type`（运行时 `input->at(sp.start)`）；`tok_lit` 与 `matcher` 产出 `peg::Span`（`leaf` 项的 `source_span`）。普通字符/字符串叶、`lit`、谓词 `!`/`&`、`cut` 均为 `void` 值、不贡献参数。
- `seq`：非 void 直接子值按位置平铺成参数（单个参数不加 tuple，多个参数作为独立实参传递）。`*`/`+`/`times` 把值子项收成 `std::vector<T>`，`-` 收成 `std::optional<T>`（子值为 `void` 时保持 `void` 但仍消费/归约内部项）。`commit`/`attempt` 对值透明。
- 规则根若是 `alt`（`UnwrapRootControl` 先剥根外层 `commit`/`attempt`），按 `BodyBranches` 切分支（对 `commit<A>`/`attempt<A>` 递归透明），调**本规则自己的** Reducer；嵌套在 `seq` 内的 `alt` 是值节点，要求各分支共享同一值类型。
- 游标消费与 BodyItem 区间严格对应：每个分支/节点结束校验 `pos`/`branch_end`/`range_end` 与 body 末尾，不一致抛 `std::logic_error`。谓词内没有父 body 项，谓词内匹配的规则不触发任何 Actions。

#### 类型解析、不动点 Map 与整图验证

`lookup_rule<Tag, Actions, Map>` 优先级：`RULE(name, T)` 非 void 锚点（`box<tag_declared_t<Tag>>`）→ Reducer 静态种子（`reducer_seed_box`）→ Map（`find_binding<Tag>(Map)`）。锚点与种子**都不进入 Map**。

`InferenceData<G, Tag, Ctx, Actions>`（每个顶层查询特化缓存一份）：

- `tags = reachable_tags_t<G, Tag>`（DFS 后序去重可达规则 Tag 集）。
- `map = fixed_point_map`：`relax_tag` 跳过 Map 已绑定、`tag_declared_t` 非 void、有 Reducer 种子的 Tag；其余取 `FirstCandidate`（`BodyBranches` 中第一个 `branch_outcome` 返回 `box<...>` 的分支）往 Map 头部 prepend 一个 `RuleBinding<Tag, R>`，直到不动点（`std::is_same_v<NextMap, Map>`）或最多 `tags::size` 轮。
- 类型提取：锚点与种子不进 Map，因此往 Map 添加绑定不会覆盖锚点/种子；未锚定未种子规则在 `relax_tag` 时 `lookup_rule` 未命中而返回候选原始类型，单调增长并至多绑定一次。

`BranchCallMode`（`branch_call_mode` 为编译期与运行时 `reduce_branch` 共用的模式选择器）优先级：

1. `reduce`：`RuleReducerInvocable<Actions, Tag, Args...>` 为 true；
2. `separated_list`：`reduce` 不可调用、`B` 匹配 `SeparatedListShape`（`Sep` 的 `node_value` 为 void、`Item` 非 void）且对 `std::vector<ItemVal>` 单参数 Reducer 可调用；
3. `transparent_one`：前两者不可调用且 `Args` 恰 1 个；
4. `transparent_zero`：前三者均不满足且 `Args` 为 0 个；
5. `invalid`：`branch_args_of` 为 `no_value` 或参数多于 1 且无 Reducer 匹配等。

`branch_outcome` 用于非锚点 Map/种子的精确类型推导：`reduce`/`separated_list` 返回 `box<remove_cvref_t<reducer_call_result_t>>`；`transparent_one` 返回 `box<Arg0>`；`transparent_zero` 对有非 void 种子返回 `Seed` box，其余返回 `box<void>`；`invalid` 返回 `no_value`。

**整图归约校验（`rule_verified` 与 `branch_reduces_to_r`）**：

`branch_reduces_to_r` 按运行时 `reduce_branch` 的同一模式和同一表达式检查分支是否真的能产出目标类型 `R`：

- `reduce` / `separated_list`：调用可调用结果可 `static_cast<R>`（`R` 为 `void` 时丢弃返回值恒合法）；
- `transparent_one`：`static_cast<R>(arg)` 合法（`R` 为 `void` 时丢弃参数恒合法）；
- `transparent_zero`：`R` 为 `void` 或 `R{}` 合法；
- `invalid` 恒 false。

`rule_verified` 规则：

- **锚点规则**（`tag_declared_t` 非 void）：用 `AllBranchesReducibleToR`（所有分支 `branch_reduces_to_r(..., R=锚点类型)` 为真）验证。因此锚点允许 `int` → `long long` 等 `static_cast` 兼容转换（运行时 `TypedReduceCall`/`TypedTransparentOneCall` 也执行同一 `static_cast<R>`），而不可转换分支使 `TypedRuleFor` 干净为 `false`，在公开入口触发固定 `static_assert`。
- **非锚点带种子规则（`SeedR` 非 void）**：要求 `AllBranchesMatch`（各分支 `branch_outcome` 与 `box<SeedR>` 严格 `std::is_same_v`——即 Reducer 原始返回类型与种子精确一致，不做 `int`→`long long` 漂移，也不因 Reducer 不可调用而掩盖 2 参以上分支）**且** `AllBranchesReducibleToR`（补 `transparent_zero` 的 `R{}` 合法性等运行时合法性）。
- **非锚点带 `void` 种子规则**（`result_type = void` 或 `ResultOnlyReducer<void>`；`void` 是 `tag_declared_t` 的无锚点哨兵，不能作 `RULE(name, T)` 锚点）：只要求 `AllBranchesReducibleToR`，不要求 `AllBranchesMatch`。因为运行时 `R = void` 在 `reduce`/`separated_list`/`transparent_one`/`transparent_zero` 各模式下都直接丢弃归约结果或参数（`TypedReduceCall<void>`/`TypedTransparentOneCall<void>`/`TypedTransparentZeroCall<void>`），而 `AllBranchesReducibleToR` 仍拒绝 `mode == invalid` 的不可归约分支。
- **非锚点 Map 规则**：要求 `find_binding` 命中 Map 且 `AllBranchesMatch` 与 `AllBranchesReducibleToR` 均通过。

`InferenceData::ok` = 根 `lookup_rule` 为 `boxed` 且 `AllRulesVerified`（**全部可达规则**，包括锚点与种子子规则，均通过 `rule_verified`）。`rule_box` 在 `Data::ok` 时返回根 `lookup_rule`，否则 `no_value`；`TypedRuleFor<G, Tag, Actions, Ctx> = !FixedValueActions<Actions> && HasRuleValue`，`rule_semantic_value_t` 为根结果类型（无结果时替换失败）。公开入口的约束不在 concept 层 SFINAE，而在函数体固定 `static_assert`。

验证只针对**实际选中的调用模式**：未被任何分支选中的 `operator()` 重载返回类型不做核对；某分支因参数不匹配落入透明回退时不核对该 Reducer 重载。

#### 运行时执行与 selector 契约

- 一次顶层 typed 归约只实例化一份 `TypedValueReducer` 与 `InferenceData::map`；子规则通过 `lookup_rule` 纯查表取结果类型，不递归实例化 `InferenceData`。
- 参数经 `TypedSeqFold` 串行左到右求值：每层先把子值存进局部变量再递归，终点以 `std::move` 右值传给 `actions.reducer(Tag{})(span, ...)`（`TypedReduceCall` 对非 void `R` 执行 `static_cast<R>`，void `R` 调用后 `return;`），不建中间 tuple、不装箱；`move-only` 返回值与参数沿 xvalue 移动。支持 `void` Reducer 返回。
- 运行时只在执行到 `reduce` 或 `separated_list` 分支终点时求值一次 selector；透明分支不执行 selector；同一 sealed 表重复 `reduce` 会重新执行 selector（不缓存 selector 结果）。`transparent_zero` 先完整归约消费内部项再返回 `void` 或 `R{}`。
- 生命周期与捕获约束：临时按值返回的 Reducer 活在一次完整调用表达式内；返回闭包**不得按引用捕获 selector 的局部变量或形参**（捕获 `this`、长生命周期外部对象的引用或按值指针安全）。Reducer 的 `operator()` 不要写 `&&` 限定（与 `declval` 探测一致）；写 `auto` 返回的 lambda 作为被直接探测 Reducer 时遵循上述显式返回/`result_type` 约定。selector 体本身只应轻量构造/返回 Reducer（`auto` selector 的 `decltype` 会实例化 selector 体）。

### 4.2 固定 `value_type` Actions

概念 `FixedValueActions<Actions>` 只要求 `typename Actions::value_type` 存在且非 `void`。`FixedValueActions` 实现的 hook 是**静态分派的成员模板函数**（无虚函数；不要求也不应为 C++ `static` 函数）：

| hook | 签名与语义 |
|---|---|
| `reduce<Tag>`（主 hook） | `V reduce<Tag>(peg::ActionContext&, peg::EntryView, peg::ArgRange<V>)`（或兼容 `value_type` 的可调用形式，由 `value_reduce_fits_v` 等 concept 探测） |
| `enter<Tag>`（可选） | `void enter<Tag>(peg::ActionContext&, peg::EntryView)`（pre-order） |
| `reduce_custom<Tag>`（可选） | `V reduce_custom<Tag>(peg::ActionContext&, peg::EntryCursor&, peg::EntryView)`（自定义游标遍历；返回前须 `at_end()` 且逻辑 `depth() == 1`） |
| `leaf<E>`（可选） | 从叶 `Span` 构造 `V` |
| `make_list` / `make_optional`（可选） | 列表/可选值构造 |
| chain hooks（可选） | `chain_begin<LevelTag>`、`chain_pre_rhs<LevelTag>(actx, acc, const V& op)`、`chain_step<LevelTag>(actx, rhs_tok, acc, op, rhs)`（优先）或 3 值 `chain_step(actx, acc, op, rhs)`、`chain_finish<LevelTag>` |

固定 `value_type` 运行时语义：

- **归约流程与 `ReductionArena<V>`**：每个规则先建 arena mark（`ArenaFrameGuard` 保存整数下标而非跨扩容指针），左到右归约子值压入可复用 arena 栈，形成连续 `[mark, top)` 参数区间，调用 hook 后先收回 arena 到 mark 再返回结果；异常时析构函数 `pop_to(mark)` 以 `pop_back()` 循环逆序析构参数。`ArgRange<V>` 只在当前 hook 内有效（`reduce` hook 拿不到归约器引用，不会在持有 `ArgRange` 时再涨 arena）。
- **规则分派顺序**：`view` 须有效且 `match` → `enter<Tag>`（若提供）→ `reduce_custom<Tag>`（若该 Tag 可调用，由 Actions 自身 `requires` 筛选）→ chain 归约（若 `rec_chain_v<G, Tag>` 且提供 chain 主 hook）→ 默认 body 参数打包后调 `reduce<Tag>`（无 `reduce` hook 时回退：1 个参数移动透传 `args[0]`，否则 `V{}`）。arena 中的 `value_type` 须可移动；在未提供对应 hook 的回退路径（如无 `reduce` 且非单参回退、缺省 `make_optional` 分支、`transparent` 等路径）会用到 `V{}`，走这些回退路径的 `value_type` 须默认可构造。
- **参数打包与 `fixed_produces_value_v`**：`fixed_produces_value_v` 表示子表达式是否向父 `seq` 贡献值参数（`rule_ref` 与值叶 true，void 叶/谓词/`cut` false，`seq` 取 `||`，`alt` 取 `&&`，`commit`/`attempt` 与重复/可选取子项属性）。`reduce_value` 恒返回 `V` 且**总是消费对应 BodyItems 与子规则 child**——即使不产值也递归消费控制头并归约其中的子规则（不返回部分占位而漏掉子规则 Actions）。规则顶层 `seq`：分隔列表（`fixed_sep_list`）把全部 item 平铺压入 `ArgRange`（不调 `make_list`）；普通 `seq` 把每个产值直接子项各压 1 个 `V`；非 `seq` 压 0 或 1 个。嵌套表达式位置的 `seq`/`alt`/列表/`opt` 分别按值规则与 `make_list`/`make_optional`（或缺省回退）处理。
- **chain 时序**：chain 根规则先 `enter<Tag>`，逐层 `chain_level_run<I>`（中间层递归不重复调中间层 `enter`/`reduce`），每轮先归约 `op`，可选调 `chain_pre_rhs`，读取 `rhs` 子 entry 的 `source_begin()` 作为 `rhs_tok`，归约 `rhs` 后优先调 4 参带 `rhs_tok` 的 `chain_step`，否则 3 参 `chain_step`；末尾可选 `chain_finish`。链根规则结束后若有 `reduce` hook 以 1 元 `ArgRange` 调一次 `reduce<Tag>`，否则直接返回 chain 结果。`RecChain` 最多支持 64 个两两唯一算子 id 层形并检查 `rec_cut_free`。
- **`ActionContext` 与游标辅助**：`ActionContext` 类型擦除非 const 输入 `Ctx`（非 virtual），hook 用 `actx.input<Input>()`（非 const 或 const 重载）取回具体上下文，或用 `actx.slice(sp)`（支持切片时）。`peg::reduce_cursor_child<G, Tag, Ctx, Actions>(cursor)` 校验当前项为指定 Tag 的 `child`，经 `cursor.reducer_context()` 归约该子规则并 `cursor.next()` 前进 1 项（`reducer_context` 为空抛 `logic_error`）；`peg::reduce_entry_value<G, Tag, Ctx, Actions>(cursor, child_view)` 归约指定子 entry 而不移动游标。
- **`EntryCursor` 与 `Scope` 复用**：`FixedValueReducer` 持有一个共享成员 `m_cursor`，每次 `reduce_custom` 用公开嵌套 RAII `EntryCursor::Scope(cursor, root_view)` 压入根帧并把私有逻辑基址 `m_base` 设为压入前大小，使当前 hook 内 `depth() == 1`（`enter()` 后为 2）。`Scope` 析构（`noexcept`，`pop_back` 循环无分配）恢复进入前 vector 大小、`m_base` 与 `m_view_source`。`leave()` 在逻辑 `depth() == 0` 时抛 `logic_error`（绝不会弹入外层 hook 的帧）；若 hook 弹掉本层根帧后返回，归约器的外层检查 `depth() != 1 || !at_end()` 抛 `logic_error`。`advance_to(target)` 校验目标在当前帧 `[index(), body_size]` 内并在空 body（`begin == nullptr`）时写 `nullptr`（不做空指针加零运算）；`reducer_context()` 由 `Scope`/归约器维护，独立构造的 `EntryCursor(EntryView)` 行为相同。

### 4.3 多消费者与归约栈深边界

- `seal` 后的 `ParseResult` 可被不同 typed/固定 `value_type` Actions 顺序反复 `reduce`；每个引用位置独立执行归约，即使 `seal` 对共享子树只保留一份 entry/body，同一 DAG 节点在不同引用位置也会按引用位置各自执行 Actions（由引用位置数决定调用次数，而非按 entry 唯一性合并输出）。
- 识别、`seal` 和非递归 `EntryCursor` 遍历不随 entry 链深度递归 C++ 栈；但 typed/固定 `reduce` 沿左递归 `child` 链递归下降（链深等于运算项数）。极长链（数千项）应在应用侧或后续优化中用显式后序归约，本契约不承诺默认栈上无界链深归约（测试覆盖到 200 项带精确值归约与 5000 项识别/seal/游标遍历）。

---

## 5. 识别内核：RecognitionTable、packrat、cut、LR 与 seal

### 5.1 表组成、`RecognitionEntry` 与 `MemoBuckets`

识别器上下文只有：

```cpp
template<class InputContext>
struct RecognizerContext
{
    InputContext* input;
    RecognitionTable* table;
};
```

`RecognitionTable`（非模板）内部持有：

- `m_entries`（`EntryStorage`）：`RecognitionEntry` 数组，布局 `{ Offset source_begin; Offset source_end; ItemIndex body_begin; uint32_t body_count; EntryRef memo_next; RuleId rule; EntryFlags flags; }`，共 28 B；
- `m_body`（`BodyStorage`）：已接受 `match` entry 的连续 `BodyItem` 切片（16 B 项）；`fail`/`abort` entry 的 `body_count == 0`；
- `m_memo`（`MemoBuckets`）：只保存桶头 `EntryRef` 与冲突链（`find`/`link`/`unlink`/`replace`/`rehash`/`unlink_below`/`clear`/`invariants_hold`）；不另存 MemoValue；
- scratch 与 scope 栈（`ScratchStack`/`ScopeStack`）：只保存活动规则帧的直接子项与 alt/rep/predicate/commit 作用域，空间 O(开放深度)；`ScopeStack` 记录 `reach`/`floor`/`cut` 标志；
- LR 与轮次冷态：`m_lr_head_starts`（活动 LR head 起点，O(活动 head)）、`m_entry_round`（懒分配的平行 `vector<uint32_t>`）、`m_invalidated_from`（懒分配的 `unique_ptr<unordered_map<uint32_t,uint32_t>>`）、`m_min_invalidated_pos` 与 `m_lr_round`。纯非 LR 识别不分配 `m_invalidated_from`，未发生 `note_invalidation` 前 `m_entry_round` 为空。

`EntryFlags`：`none = 0`、`status_mask = 0x03`、`memo_linked = 0x04`、`lr_seed = 0x08`、`lr_reentered = 0x10`。`seal` 只保留 `status_mask`（清除 memo 链与 LR 标志，`memo_next = nil`）。

`invariants_hold()` 与 `MemoBuckets::invariants_hold()` 校验：桶链无环且归属哈希正确、`memo_linked` 计数等于桶表 `m_size`、非链接 entry `memo_next` 为 nil 且无 `lr_seed`、非 `match` entry `body_count == 0`、`match` body 切片不越界、`m_root` 为 `match`（或 nil），以及 **`status == evaluating` 的 entry 总数与开放 scratch 帧数严格相等且一一对应**（含未入桶的 LR 候选）。`clear()` 重置整张工作表并复用容器容量（不缩容交换）。

### 5.2 BodyItem 精确契约

BodyItem 只记录：`child`（子规则 `EntryRef`）、`leaf`（值叶 span）、控制头（`choice` winner/branch end、`repetition`/`optional` count 与范围、`group` 组头）。void 叶、`sequence`、谓词和透明包装不写项。

`rule_plan.h` 的 `BodyItemShapeKind`（`body_item_shape_v<E>`）描述单个静态子表达式匹配一次向**所属规则 entry 的 body** 追加多少项：

- `one`：子规则 `rule_ref`（无论子规则 body 是否 void）或值叶 `tok_t`/`tok_lit_t`/`matcher_t` → 恰 1 项（`child` 或 `leaf`）；
- `zero`：void 标量叶、`lit_t`、`eol`/`eof`/`eps`、`cut`、谓词 `!e`/`&e` → 0 项；
- `variable`：`seq`/`alt`/`star`/`plus`/`times`/`opt`；`commit`/`attempt` 对子项 shape 透明转发。

`BodyItem` 有 `group(begin, end)` 工厂（`first()` 为 0，区间读 `range_begin()`/`range_end()`）。**所有控制头位于其区间之前，所有区间下标（含 `branch_end`）相对所属 entry 自身 body**（seal 拷贝后无需改写相对下标）。设头在所属 body 下标 `k`，下一兄弟位置为 `next`：

- `child`/`leaf`：`next = k + 1`（`leaf` 区间为 `[source_begin, source_end)`）；
- `choice`：`winner()` 为分支下标，`branch_end()` 为胜者切片右端；胜者项在 `[k + 1, branch_end())`，`next = branch_end()`；失败分支的 scratch 项全部 rewind 清除，`alt` 只留胜者分支项；
- `optional`：`count()` 为 0 或 1，`range_begin() == k + 1`，内层项在 `[range_begin(), range_end())`，`next = range_end()`；未匹配时也写 `count=0, begin=k+1, end=k+1` 的空区间头；
- `repetition`：`count()` 为成功轮数，`range_begin() == k + 1`，`next = range_end()`；零消费无进展终止前已匹配的本轮计入 `count`。区间 `[range_begin(), range_end())` 内按子项 shape：
  - `one`：恰 `count()` 个 `child`/`leaf`（`range_end - range_begin == count`）；
  - `zero`：空区间（`range_begin == range_end`）；
  - `variable`：平铺 `count()` 个迭代组，每组 `[group 头][本轮内层项]`，`group.range_begin() == 组头下标 + 1`，内层项在 `[group.range_begin(), group.range_end())`，下一组组头在 `group.range_end()`，末组 `group.range_end() == repetition.range_end()`。

Build/Drop：`succeed` 把当前规则 scratch 帧切片拷入 `BodyStorage` 并原地发布 `match`，帧弹回父帧。子规则 `succeed` 后（以及子规则 memo `match` 命中后）由 `recognize_rule` 在**父**开放帧统一推 1 个 `child`（body 不复制）；根 entry 设置 `m_root`。Drop 下不推任何 BodyItem。

### 5.3 普通规则 packrat、回溯与静态计划边界

- `lookup_or_open(rule, pos)` 先查当前轮次阈值 `stale_memo_entry`（见 5.5），过期非 `evaluating`、非 `lr_seed` 的旧 entry 先摘链落入 miss；有效命中直接返回 `match`/`fail`/`abort`（恢复 `source_end`、重放摘要、Build 且父帧开放时推 1 个 `child`；`fail`/`abort` 重放摘要并回起点，不推 child）。miss 追加 `evaluating` entry 并链接入桶、开新 scratch 帧。
- 非左递归规则（`rec_may_left_recurse<G, Tag>() == false`）遇到 `evaluating` 重入（`reentrant()`）按种子失败处理：返回 `MatchStatus::fail`，不动开放帧、不改该 entry、不推 child，输入停原位；外层开放规则继续跑其余分支。左递归规则走 `recognize_lr_rule`。
- `rewind(Mark)` 恢复 `m_position`、scratch 大小与 scope 深度，不覆盖已发布 entry。`RuleFrameGuard`/`RuleDiagGuard` 保护异常展开（`RuleFrameGuard` 析构 `fail` 关帧、清 `lr_seed`/`lr_reentered` 并摘除未链接帧 entry 的桶链）。
- 诊断摘要：非重入规则挂一个 `DiagnosticFrame`，结束时把 `working` 合入累计 `history`，发布到 entry 摘要槽并在 memo 命中时重放。LR 与非 LR 共用摘要收尾。
- 静态分析与计划（全部独立于识别器执行状态）：
  - `static_info.h`：表达式概念、`rec_nullable`/`rec_nullable_v`、FIRST 集合/8 位字符表、`RuleTagsOfExpr` 与 `reachable_tags_t`（DFS 后序去重可达 Tag）；
  - `static_effects.h`：左边缘/左递归 `rec_may_left_recurse`、cut 可达 `rec_reaches_cut` 与 `rec_cut_free`（`cut_reach_detail` 内入队去重 BFS，消除大菱形 DAG 上的指数路径枚举）；
  - `choice_plan.h`：`RecChoicePlan`（8 位字符表模式分派）与命名空间级 `choice_plan_detail::TableProbe<Key>`（同一 `Key` 的所有 `Alt` 共享探针类型，避免 `Probe × AST` 实例化笛卡尔积爆炸）；
  - `rule_plan.h`：`body_item_shape_v`、`SeparatedListShape`、`RecPrefixPlan`（LR 规则禁用前缀计划）、`RecChain`/`rec_chain_v` 等共享静态计划。
- **FIRST 裁剪与诊断**：`recognize_alt_expr` 在 `ForceGeneric || rec_has_diagnostics<Ctx>()`（`diag_full`/`diag_single`）时走纯顺序 `alt_branches(..., use_first_skip=false)`，不做 FIRST 分支跳过与 `RecPrefixPlan` 前缀分解，以保留顺序 PEG 最远失败处的完整期望集合；只有 `diag_none` 使用 `RecChoicePlan`/`RecPrefixPlan` 和 `use_first_skip = true`。

### 5.4 `commit`/`attempt`/`cut` 与摊销 sweep

- `cut` 只在词法上位于 `commit(...)` 内、且不跨 repetition/optional/谓词/`attempt`/规则引用边界时合法（`cut_check` 是纯 trait；`recognize_rule` 在函数体报固定 `static_assert`，`compile_fail` 覆盖全部五类边界）。
- `commit(e)` 打开 cut scope：scope 内到达 `cut` 时武装该 scope；随后在同一 scope 内（未跨 `attempt`）发生失败时转为 `MatchStatus::abort` 阻止回溯出 commit scope。scope 未到达 `cut` 就失败仍是普通 `fail`。
- `attempt(e)` 打开 attempt scope，把内部 `abort` 降级为普通 `fail` 使调用方可以回溯；不改变 quiet 状态或已记录诊断。
- 回溯 `Mark` 只含 `input_position`/`scratch_size`/`scope_depth`。
- cut 与 repetition floor：直接更新 `ScopeStack` 的 reach/floor/cut 标志，并做摊销桶链清理。摊销阈值条件为 `m_memo.size() >= 2 * m_swept_memo_links + 64`（也可显式调 `sweep_memo_below_floor()`）：
  - `sweep_memo_below_floor()` 先收集、排序去重受保护 `EntryRef`（`m_root`、所有开放 scratch 帧 entry、当前 `m_scratch` 内所有 `child` 引用的 entry——**先分配完再碰桶链**，分配失败不改变链），再调非分配、`noexcept` 的 `MemoBuckets::unlink_below(floor, entries, protected_sorted)` 单趟摘除 `source_begin < floor` 的桶链接；`unlink_below` 无条件跳过 `evaluating` 与带 `lr_seed` 的 entry。摘链只改 `memo_next`/`memo_linked` 与 `m_size`，不改 entry status/span/body，不缩数组。
  - 桶链接清理挂在 `cut()` 与 `iteration_matched()` 等 floor 推进点上，保证链接数摊销有界；保护 `evaluating`、活动 scratch 可达与已接受根。
  - `lowest_reach()` 取 scope floor 与 `m_lr_head_starts` 最小值的 min；`cut` 后和 sweep 摘除链接时调用 `input->rec_release_before(lowest_reach())` 释放分页输入页面。

### 5.5 版本化 Warth 左递归协议

`rec_may_left_recurse<G, Tag>()` 为真时 `recognize_rule` 走 `recognize_lr_rule`。文法书写约定：同一左递归头的递归分支（带后缀可扩展）放在 base 分支之前（ordered choice 下递归分支先尝试才能生长）；混合算子优先级用显式优先级阶梯而非单个 `e op e` LR 规则。

协议步骤：

1. **入口、anchor 与首轮 seed**：
   - `lookup_or_open` 命中 `match`/`fail`/`abort`：按普通 memo 命中恢复（重入 `evaluating` 且非本 head 首轮路径按重入分支处理）；首轮 reentrant 命中 `anchor`（`status == evaluating`）时调 `mark_lr_reentered`、重放当前摘要、位置复位到 `pos` 并返回 `fail`。
   - 新 head（`lookup_or_open` miss 获得求值权）：建 `LrHeadStackGuard`（push/pop `m_lr_head_starts`）、单一 `RuleDiagGuard`（整个 head 一个 `DiagnosticFrame`，跨轮 `history` 累积，每轮只清 `dframe.working`）和 `LrBestFlagGuard`；`mark_lr_anchor(anchor)` 置 `lr_seed`（并清 `lr_reentered`）。
   - 记录一次 `body_mark`（`input_position == pos`、scratch 为 anchor 帧基址、scope 深度为入口深度），求值一轮规则体作为 seed：
     - `abort`：先 `note_invalidation(pos)`，再 rewind、`fail(anchor, abort)` 并走失败收尾；
     - `fail`：dframe 仍存活时记录规则标签/名字（`Tag::label<G>()` 或 `Tag::name` 静态存储）并 merge 进 `history`，走失败收尾；
     - `match`：`succeed(anchor, end1)` 做**原地唯一一次终态发布**作为初始 `best`（保留 `lr_seed`），若 `!reentered || end1 <= pos` 直接进成功收尾，否则进入 grow 循环。
2. **grow 循环与不入桶候选**：每轮先 `rctx.rewind(body_mark)` 回同一基址、`note_invalidation(pos)`（`++m_lr_round`、懒分配 `m_entry_round` 与 `m_invalidated_from`、写阈值 `m_invalidated_from[pos] = m_lr_round` 并更新 `m_min_invalidated_pos`；当前 `best` 因 `lr_seed` 受保护），再 `open_lr_candidate(rule_id, pos)` 追加未入桶的 `evaluating` 候选并开独立 `cand_mark` scratch 帧与 `RuleFrameGuard`：
   - 候选 `match` 且 `end_pos > last_pos`（严格增长）：先 `succeed(cand, end_pos)` 再 `guard.release()`，调 `replace_memo(best, cand)` → `MemoBuckets::replace` 先只读校验全部前置条件与前驱（校验失败抛对应异常且链不变），随后非分配、`noexcept` 拼接换入桶内原 best 槽位并转移 `memo_linked`/`memo_next`/`lr_seed`（`m_size` 不变；允许新 entry 为 `match` 或 `abort`），再 `refresh_entry_round(cand)` 盖章当前轮次；更新 `best`/`last_pos` 与累计摘要后继续下一轮。
   - 候选 `match` 但 `end_pos <= last_pos`（固定点或回退）：**不调 `succeed`、不写 `m_body`**，直接 `rctx.rewind(cand_mark)` + `fail(cand, fail)` + `guard.release()`，留下未入桶、`body_count == 0`、无 `lr_seed`、不被任何 `child` 引用的孤儿 `fail` entry 后停止生长（`m_body` 严格等于所有 `match` entry 的 body 拼接）。
   - 候选 `fail`：rewind `cand_mark` + `fail(cand, fail)` 关帧后停止生长，保留旧 `best`。
   - 候选 `abort`：`note_invalidation(pos)` → `fail(cand, abort)` → `replace_memo(best, cand)`（用 abort 版本替换桶内槽位）→ 进入 head 整体 `abort` 收尾（不设 `m_root`、不推父 `child`）。
3. **成功/失败收尾**：成功时位置复位到 `last_pos`，`end_lr_head(best)` 幂等清 `lr_seed`/`lr_reentered` 并 `refresh_entry_round(best)`，关诊断帧并发布累计摘要、重放一次；最外层（无开放父规则）`set_root_ref(best)`；Build 且存在父开放规则时只推 **1 个最终 `best`** 的 `child`（父 body 不引用中间版本，中间版本若被别的缓存子 body 引用则自然保留在 DAG 中）。
4. **异常展开**：`RuleFrameGuard` 异常析构对未提交帧执行 rewind + `fail` + 清 `lr_seed`/`lr_reentered` + 摘除桶链（anchor 与候选都不会留下带 `lr_seed` 的未链接 entry）。`LrBestFlagGuard` 析构幂等清当前 `best` 的 `lr_seed`/`lr_reentered` 而**不调 `end_lr_head`、不刷新轮次**：异常发生在 grow 轮内时，半成品 `best` 保持旧 `m_entry_round`（小于本轮开头 `note_invalidation(pos)` 刚写入的阈值），下次 `lookup_or_open` 被 `stale_memo_entry` 懒惰摘链重算；若仍处首轮 seed 抛错，异常 guard 也已摘除未发布 anchor 的链接。经 `recognize_into_table` 的异常则在外层统一 `table.clear()`。
5. **兄弟阈值懒惰失效与幸存者重盖章**：LR 生长对 `pos` 记录阈值后，早于该轮生成、在 `pos` 之后位置开 entry 的兄弟 memo 答案会过期。`stale_memo_entry` 在 `lookup_or_open` 命中时懒惰判断：仅当 `m_invalidated_from` 非空且查询 `position >= m_min_invalidated_pos` 时查 `m_invalidated_from[e.source_begin]`，若 `m_entry_round[ref] < threshold_round`（且非 `evaluating`、无 `lr_seed`）先 `unlink_from_memo` 再按 miss 重算；本轮新生成或经 `refresh_entry_round` 重盖章的幸存 entry 满足 `round >= threshold_round` 而正常命中。所有冷容器都不增加 28 B entry 头字段。后续预检优化（减少非 LR 尾部命中时的 map 查找）记录在 `TODO.md` Open 项，属 R4/R5 优化而非契约变化。

### 5.6 `seal` 与 `RecognitionTable` 工作区释放

- `parse(ctx, actions)` 捷径不 seal：识别成功直接从工作表根归约后随函数销毁工作表（含所有投机/孤儿 entry 与 memo 桶）。
- `parse(ctx)`（不带 Actions）对成功工作表执行 `std::move(table).seal(root)`。`seal` 为线性三段非递归算法（定义在 `recognition_table_seal.h`，由 `recognition_table.h` 末尾包含）：
  1. **标记可达**：`remap` 初始全 nil，用显式 `todo` vector 从 `root` 扫描每个可达 entry 的连续 body 切片，把未访问的 `child` `EntryRef` 入栈并把 `remap` 置非 nil（含 `child` 下标范围检查）；body 内区间下标相对所属 entry body，不改写。
  2. **编号与精确分配**：按老下标 `0 .. m_entries.size()-1` 升序扫描活 entry，依次赋予新下标 `0..k-1`（原地覆盖 `remap[i]`）并累加 `body_total`，对新表 `out.m_entries.reserve(k)`、`out.m_body.reserve(body_total)`。
  3. **顺序拷贝**：按老下标升序拷贝 entry header 与连续 body 切片；`child` 项的 `EntryRef` 换成 `remap[old_child]`，其余 `BodyItem` 原样拷贝（相对区间下标不变）。新 entry `flags` 只保留 `status_mask`，`memo_next = nil`。设置 `out.m_root = remap[root]`、`out.m_position = root.source_end`；新表 `m_memo`/`m_scratch`/`m_scopes`/LR 冷态保持默认空，`out.invariants_hold()` 成立，不保留 packrat 工作区。
- 前提与异常：`root` 必须为有效范围内 `match` entry；nil/越界抛 `std::out_of_range`，非 `match` 抛 `std::invalid_argument`。可将任意匹配子 entry 作为发布根。引用图按 entry 完成顺序天然是 DAG，无需 `visiting/done` 三态检测；被多处引用的共享子树只复制一份 entry/body（多个 `child` 指向同一新 `EntryRef`）。

### 5.7 头文件分层与依赖 DAG（无环）

`include/peglib/` 共 31 个头，加伞头 `include/peglib.h` 共 32 个头，全部 `< 800` 行且 ASCII-only。按层分组（`→` 表示该层头包含的下层依赖）：

- 输入与诊断基础：`input_core.h`（输入源抽象/内存与分页源基础）← `context.h`（`Context`、`diag_*` 策略使用）与 `file_source.h`（`FileSource` 分页实现）← `file.h`（`Context(FileSource&&)`、`from_file` 与 SourceMap 文件构造桥）；`diagnostic.h`（期望项、`Diagnostic`、`ParseError`、`diag_*` tag、ADL `to_display`）；`diagnostic_format.h`（`Diagnostic::format`，依赖 `sourcemap.h`）；`sourcemap.h`（`SourceLocation`、`SourceMap`）。
- 纯表达式层：`leaves.h` → `diagnostic.h`、`input_core.h`；`expr.h` → `leaves.h`（组合子、操作符、`child_list`、typelist 工具、`SeparatedListShape`、`cut_check`、`to_dot` 支撑工具等）。`grammar.h` → `expr.h`（宏、`decl`、`DotGraph`、`peg::grammar`，不含 `context.h`/`parse.h`）。
- 表与静态计划层：`recognition_entry.h` → `input_core.h`（`RecognitionEntry`、`BodyItem`、`EntryRef`、`EntryView`/`EntryRange`/`EntryCursor`、`RecognitionView` 等）；`recognition_memo.h`、`recognition_scope.h` → `recognition_entry.h`；`recognition_table.h` → 两者（末尾包含 `recognition_table_seal.h`；`recognition_table_seal.h` 反向包含 `recognition_table.h` 并由其保护 pragma once，外部也可直接包含）；`static_info.h` → `expr.h`；`static_effects.h` → `static_info.h`；`choice_plan.h` → `recognition_entry.h`、`static_effects.h`；`rule_plan.h` → `recognition_table.h`、`static_effects.h`。
- 识别器层（链式包含，公共内部入口只经 `parse.h` 引出）：`recognizer_scan.h` → `rule_plan.h`（叶、`tok`、`matcher` 匹配与期望记录）→ `recognizer_sequence.h`（sequence/谓词）→ `recognizer_repeat.h`（重复/optional/times）→ `recognizer_choice.h` → `recognizer_repeat.h`、`choice_plan.h`（alt/前缀分派）→ `recognizer_rule.h` → `recognizer_choice.h`、`static_effects.h`（规则帧、memo、版本化 LR 与 `recognize_into_table`）。`recognizer_scan.h` 只含叶匹配，不含独立正则扫描器机器。
- SemanticActions 层：`semantic_actions.h` → `recognition_entry.h`（不含 `grammar.h`：concept、`TagReducer`/`reducer_call_result_t`/种子 traits、`box`/`no_value`、`ResultOnlyReducer`、`ActionContext`、`ArgRange`、`ReductionArena<V>`、`SemBodyCursor`、chain/游标概念探测）；`semantic_node_types.h` → `expr.h`、`semantic_actions.h`、`static_info.h`；`semantic_type_deduce.h` → `semantic_node_types.h`；`semantic_reduce_typed.h` → `rule_plan.h`、`semantic_type_deduce.h`；`semantic_value_items.h` → `rule_plan.h`、`semantic_actions.h`；`semantic_reduce_value.h` → `semantic_value_items.h`。
- 顶层：`parse.h` → `context.h`、`grammar.h`、`recognizer_rule.h`、`semantic_reduce_typed.h`、`semantic_reduce_value.h`；`peglib.h` → `context.h`、`file.h`、`grammar.h`、`parse.h`。

---

## 6. 负向编译契约与测试锁定

`test/compile_fail/` 用例以首行 `// expect: <子串>` 声明预期诊断；`test/compile_fail/check.cmake` 通过 `cmake --build --target <case>` 构建对应 `EXCLUDE_FROM_ALL` OBJECT 目标，要求**构建必须失败且完整输出包含 `// expect` 子串**（防止因语法笔误或 include 缺失而“错误地通过”）。

### 6.1 固定文案 `static_assert`（14 个用例覆盖 6 种文案）

跨 MSVC/GCC/Clang 稳定输出的固定文案检查放在**函数体 `static_assert` + `if constexpr`** 中（不用 `requires`/`decltype` SFINAE 硬错误探测）。`test/compile_fail` 中的固定文案用例及文案对应：

| 触发场景 | 固定文案（完整字符串或其稳定前缀子串） |
|---|---|
| `RULE` body 非 `PegExpr`（如 lone `'a'`） | `peglib: RULE body must be a peg expression` |
| `cut` 不在 `commit` 内或跨 repetition / optional / predicate / attempt（5 个用例） | `peglib: cut must be inside commit`（完整文案以 `... without crossing ...` 续写） |
| 跨文法句柄（或 `Tag::body` 非本 `G`） | `peglib: rule handle is not a RULE of this grammar` |
| `parse(ctx)` 或 `parse(ctx, actions)` 缺 `PEG_START`（2 个用例） | `peglib: parse(ctx) requires PEG_START in grammar` |
| `recognize(ctx)` 缺 `PEG_START` | `peglib: recognize(ctx) requires PEG_START in grammar` |
| 不可归约 Actions（锚点根/非锚点根 `parse(ctx, actions)`、锚点根 `ParseResult::reduce` 等） | `peglib: Actions cannot reduce this rule` |

内部防御性 `static_assert`（公开入口已由上述外层 `if constexpr` 先行拦截，正常调用不会走到）：`recognize_expr` 的 `"peglib: unsupported expression type in recognition grammar"`、`reduce_branch` 对 `invalid` 模式的 `"peglib: typed rule branch has no matching Reducer call or transparent form"`（且 `mode == invalid` 用独立 `if constexpr` 分支隔离，不再二次实例化 `TypedReduceCall` 产生转换错误噪声）、`reduce_typed_entry` 的 `"peglib: rule is not typed-reducible for this Actions and input Context"`。

`TypedRuleFor` 本身可作正向/负向类型级 `static_assert` 条件使用（内部经 `rule_box` → `no_value` 干净返回 false，不触发函数体 `static_assert`）。

### 6.2 原生名字查找诊断（4 个用例）

以下 4 个场景在名字查找/类型粘贴阶段就产生编译器原生错误，`// expect:` 匹配唯一标识符或粘贴标签名而非固定 `peglib:` 文案：

- `duplicate_rule.cpp`（`a_tag`）：同一 `RULE(a)` 两次展开导致结构/tag/句柄重定义；
- `typo_rule.cpp`（`missing_rule`）：规则体引用未声明的规则名；
- `start_before_rule.cpp`（`start_handle_missing`）与 `label_before_rule.cpp`（`label_handle_missing`）：`PEG_START`/`PEG_LABEL` 写在对应 `RULE` 之前，`PEG_IS_RULE(name)` 内的 `decltype(name)` 与 `name##_tag` 先产生未声明标识符/类型错误（宏里的 `static_assert` 文案在这些编译器上不一定输出，因此用足够独特的句柄标识符做子串匹配，不用宽泛的 `entry` 单词）。

其余声明点检查：`PEG_START(name)`/`PEG_LABEL(name, ...)` 宏含 `PEG_IS_RULE` 静态检查（当 `name` 与 `name##_tag` 可解析但类型不匹配时给固定宏文案）；规则体引用外部句柄在 `Tag::body` 内有 `"peglib: rule handle is not a RULE of this grammar"`。

### 6.3 构建互斥与警告即错误自检

- 18 个 `compile_fail` 测试与 `peglib_warnings_are_errors` 都在同一构建目录调 `cmake --build`，因此统一设置 CTest 属性 `RESOURCE_LOCK peglib_build_tree`：它们彼此不会并发执行（避免 Visual Studio `ZERO_CHECK`/MSBuild 日志冲突），但在 `ctest --parallel N` 下**不会阻塞**其他不带该锁的 doctest 测试可执行文件（不使用 `RUN_SERIAL`）。
- 仓库测试统一链接 `peglib_test_warnings`（内部 `INTERFACE` 目标，定义在根 `CMakeLists.txt` 且无条件存在，不链接到公开 `peglib` 目标）：MSVC `/W4 /WX /utf-8 /bigobj`、GCC/Clang `-Wall -Wextra -Wpedantic -Werror`（并对 Clang 22+ 加 `-Wno-c2y-extensions`、对 doctest `__COUNTER__`/`#warning` 做 SYSTEM include 与 `-Wno-#warnings` 处理）。`warnings_check.cpp`（含未使用局部变量）经 `peglib_warnings_are_errors` 验证这些 flag 未被意外关闭。
- 三个 CMake 构建自检（均非 `RUN_SERIAL`）：`peglib_warnings_are_errors`、`peglib_configure_is_clean`（顶层干净配置、无 `CMake Warning`）、`peglib_as_subproject`（外部 consumer 经 `add_subdirectory` 链接 `peglib::peglib`，验证 `PEGLIB_BUILD_TESTS`/`PEGLIB_BUILD_YUESHI` 默认 OFF、无 `/bigobj` 编译运行 consumer）。

---

## 7. yueshi 在新架构上的接入形态

yueshi 的生产词法、语法树构建与 bytecode lowering 全部直接运行在上述六个入口上（无 `ParserMode`/`LexerMode`、无 R2 桥接层、无旧 `Token` 适配类型）：

- **`LuaLexer` 与 `BasicTokenizer<Diag>`**：`lex_grammar.h` 是纯文法（显式 `ws`/`linebreak`/`comment_line` 规则；需要给父序列值的规则带 `StreamToken`/`vector<StreamToken>` 锚点）。外部 typed `BasicLuaLexerActions<Ctx>`（`lex_actions.h`）只对 7 个需要构造/收集 `StreamToken` 的 Tag 提供带显式 `result_type` 的 Reducer，其余返回 `void` 走透明/零参回退。`BasicTokenizer(std::string)` 单参构造，`tokenize_stream()` 是唯一词法入口（内部 `lex_stream()` 在 `Context<char, TextStore*, Diag>` 上跑 `LuaLexer::parse`），返回拥有 `shared_ptr<TextStore>`（`source` + `decoded` arena）和 `vector<StreamToken>` 的 `TokenStream`；词法错误在 EOS 前放 `id == -1` 哨兵（越界 escape 捕获 `EscapeError` 记 `m_escape_error` 并直接产出哨兵 + EOS），`take_error()` 返回格式化词法错误。
- **`LuaParser`、`BasicLuaAstActions` 与 `BasicParser<Diag>`**：`parser_grammar.h` 为纯文法（65 条 `RULE`，14 级显式优先级阶梯而非 LR；`YS_BIN_LEFT` 宏展开规则；部分规则带类型锚点，无 Reducer 的规则走透明回退）。正式 typed Actions `BasicLuaAstActions<Ctx>`（`parser_actions.h`）按 `kAstActionTag<Tag>`/`ast_action<Tag>()` 分发，把节点写进 `ParserUser::doc` 指向的 `AstDocument` arena，名字/字符串用 `TextRef` 引用 `TokenStream` 共享的 `TextStore`（合成 `"self"` 标识符经 `AstDocument::add_text` 存入文档自有 `m_synthetic` `TextStore`，不修改共享 `TextStore`）。`AstDocument` 只保留节点 arena、文本存储与 `root`/`node_count`/`add_text` 等核心接口，不含旧 benchmark 内存统计 API。
- **`BasicParser` 与统一语法诊断**：唯一构造为 `BasicParser(TokenStream)`，持有 `m_stream`、`Context<StreamToken, ParserUser, Diag>` 与最近一次匹配终点 `m_consumed`、失败标志 `m_last_failed`。`parse()` 重置位置与报告状态，用文档局部 guard 管理 `m_context.user().doc`（所有出口置回 `nullptr`），执行 `LuaParser::parse(m_context, actions)`；规则匹配且消费到 `m_consumed + 1 >= stream.size()` 才交付 `AstDocument`，否则返回 `std::nullopt`；异常时重置 `m_consumed`/`m_last_failed` 并 `rec_reset_summaries()` 后重抛。`take_errors()` 在 `m_last_failed` 为假时返回空，否则调用共享 helper。
  - 共享 helper `collect_parser_syntax_errors(ctx, stream, chunkname, consumed)`（`parser.cpp` 显式实例化 `diag_full`/`diag_single`）弹出一次 `ctx.take_error()`：有 `d` 时在 `d->position()` 用 `format_chunk_error` 与 `parser_diagnostic_text` 输出一条错误，无 `d` 时以 `consumed` 为 token 下标兜底输出 `"syntax error"`。**不做 `position() > consumed` 过滤**（规则失败 `mark` 已回起点，过滤会丢掉最远失败就在起点的错误）。
  - `compile_source<Diag>`：先用 `BasicTokenizer<Diag>` 词法并检查 `-1` 哨兵确定 `lex_failed`；`lex_failed` 时只收集 `tok.take_error()`（词法错误报告一次，不对带 `-1` 哨兵的残缺 token 流跑 parser 产生 `near ''` 级联误报），`!lex_failed` 时才运行 `BasicParser` 并收集其语法错误。
- **`BytecodeBackend` 与 `compile_bytecode`**：`BytecodeBackend`（`bytecode_backend.h`）直接实现固定 `value_type` hooks（`using value_type = SemValue`，`InputCtx` 为 `Context<StreamToken, ParserUser, diag_none>`），无基类适配层；公开 `enter`/`reduce`/`reduce_custom`（`requires` 约束在 10 个自定义 Tag 上）/`leaf`/`make_list`/`make_optional`/`chain_*` 及计数器（`enter_calls`/`reduce_calls`/`custom_calls`）。内部 `fold_*` 函数（`bytecode_expr.cpp`/`bytecode_stmt.cpp`）是 lowering worker 辅助函数命名，由 hooks 通过 `actx.input<InputCtx>()` 调用，与旧语义 fold 执行器无关。`AstDocument`/`Prototype` 等是 Actions 的输出产物，不是 peglib 执行器节点。
  - `compile_bytecode<Diag>` 先词法到 `TokenStream`，在 `FastCtx`（`diag_none`）上 `LuaParser::parse(fast)` 得到 sealed `ParseResult`，仅当解析成功、`!lex_failed` 且消费覆盖到 EOS 前哨兵时才初始化 `LoweringContext` 并 `parsed.reduce(backend)`（直接在 sealed 表上 lowering，不经 `AstDocument`）；否则返回失败并把 `lex_errors` 放入 `result.errors`——`!lex_failed` 时在 `Context<StreamToken, ParserUser, Diag>` 上 `LuaParser::recognize(dctx)` 后调用同一个 `collect_parser_syntax_errors(dctx, stream, chunkname, consumed)`。因此在相同 `Diag` 下语法失败的 `bc.errors == pr.errors` 不仅逐字相等，且两侧都保证非空并带正确的行号与 `near` 源码切片。
- 构建位置：yueshi 前端 4 个 TU（`lex.cpp`、`parser.cpp`、`compile.cpp`、`compile_single.cpp`）由 `yueshi/CMakeLists.txt` 内的 `yueshi_frontend` OBJECT 库统一编译（链接公开 `peglib` 与私有 `peglib_test_warnings`），与 peglib 自身的 `test/` 目录互不耦合；yueshi 的词法/语法单测与前端测试都注册在 `yueshi/test/` 下且只运行一次。

---

## 8. 验证与构建约定

- 顶层选项语义（详见 [README.md](../README.md#build-and-test)）：`PEGLIB_BUILD_TESTS` 与 `PEGLIB_BUILD_YUESHI` 默认在 peglib 为顶层项目时 ON、作为子项目嵌入时 OFF；`YUESHI_BUILD_TESTS` 默认取 `${PEGLIB_BUILD_TESTS}`，仅当 `PEGLIB_BUILD_YUESHI=ON` 时在 `yueshi/` 内生效。`PEGLIB_BUILD_BENCHMARKS` 为 R4 预留占位选项，当前不生成任何 benchmark 目标；`third_party/lua-5.4.8` 预留给 R4 官方 Lua 参照基准。根目录只在有测试开启且为顶层项目时调用 `enable_testing()`。
- 全量默认配置（`PEGLIB_BUILD_TESTS=ON`、`PEGLIB_BUILD_YUESHI=ON`、`YUESHI_BUILD_TESTS` 默认 ON）的 CTest 构成为 **64 项**：
  - **43 个 doctest 测试可执行文件**：peglib 自身 7 个（`peglib_test`、`peglib_commit_test`、`peglib_recognition_table_test`、`peglib_recognition_core_test`、`peglib_recognition_reduce_test`、`peglib_json_test`、`peglib_lua_test`）+ yueshi 侧 36 个（`yueshi/test/` 下统一注册，含 `yueshi_lua_frontend_test`、`yueshi_lua_recognition_test`、各语料与 VM/GC/运行时测试）；
  - **18 个 `compile_fail` 负向编译测试**；
  - **3 个 CMake 构建自检**（`peglib_warnings_are_errors`、`peglib_configure_is_clean`、`peglib_as_subproject`）。
- `PEGLIB_ENABLE_CLANG_TIDY` 仅支持 GNU/Clang 编译器工具链（在 MSVC `cl` 配置下会于配置阶段给出明确 `FATAL_ERROR`，因为 CMake 默认给 cl 模式 clang-tidy 传 `-std:c++20`/`/RTC1` 参数）。启用时创建 `EXCLUDE_FROM_ALL` 目标 `peglib_tidy_check`（只包含 `tidy_check.cpp` 专用 TU 并设置 `CXX_CLANG_TIDY`，不带 `peglib_test_warnings` 以免把警告策略混成 tidy 参数），使用方以 `cmake --build <dir> --target peglib_tidy_check` 显式构建（CI `quality.yml` 在 Ubuntu `clang++-22` 上执行同一命令）。
- CI（`.github/workflows/ci.yml` 与 `quality.yml`）覆盖：Linux GCC 15、Clang 22 与 Windows MSVC v145 在 Debug/Release 的全量构建与全量 CTest（均显式 `PEGLIB_BUILD_TESTS=ON`、`PEGLIB_BUILD_YUESHI=ON`；Windows 多配置生成器不传 `CMAKE_BUILD_TYPE`），Linux GCC 15 Debug ASan+UBSan 全量测试，`clang-format-22` 格式检查（`include/` 与 `test/` 非 doctest 文件）与 `include/` ASCII 检查，Clang 22 `clang-tidy` 专用目标检查，以及 GCC 15 `gcovr` 对 `include/` 的行覆盖率 `>= 80%`（`quality.yml` 的 tidy/coverage 显式 `PEGLIB_BUILD_YUESHI=OFF`）。
- 编译规模与编译耗时辅助脚本（按需运行，不属于 CTest 或默认构建目标）：`test/perf/compile_scale.ps1`（MSVC 直调 `cl.exe`、无 `/bigobj` 的编译时间/峰值工作集/`.obj` 大小脚本，驱动 `compile_scale_probe.cpp` 与 `compile_scale_yueshi_probe.cpp`）和 `test/perf/compile_time.cmake`（跨平台 CMake 目标冷编译耗时采样脚本）。
