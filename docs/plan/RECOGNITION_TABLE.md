# RecognitionTable：统一识别、packrat 与 SemanticActions

状态：分支 `perf/recognition-table`；**R0 已实施并通过验收**（API 与表骨架，见第 12 节），R1–R5 未实施。
评审与实施背景：[wolverine-lightray-big-barda.md](wolverine-lightray-big-barda.md)。
前置研究：[DIRECT_SEMANTICS.md](DIRECT_SEMANTICS.md)。

## 1. 目标与最终形态

新架构把解析分成两个明确阶段：

```text
RULE：只识别输入
  ↓
RecognitionTable：保存 RecognitionEntry，直接支持 packrat、回溯和 cut
  ↓
SemanticActions：消费最终接受路径，生成普通值、AST、bytecode 或其他产物
```

最终公开 API 围绕一个 `G::parse` 族收敛。实验期旧执行器用于正确性和历史性能参照；迁移完成后取消 `ACT(name)`、旧 `parse_*` 公开入口及失去依赖的 Tree/capture/direct 组件。

核心目标：

- 文法、识别结果和语义动作职责清晰；
- 同一识别表可被多个 Actions 复用；
- 默认 packrat 避免一般 PEG 的最坏指数重算；
- RecognitionEntry 本身同时是识别产物和 memo 答案；
- cut 与回溯直接操作表，不构造投机 AST；
- 常用路径无逐规则临时 vector、无逐 entry 虚调用；
- 头文件按职责拆分，避免再形成单体巨型执行器。

## 2. 性能边界与验收时机

该架构不保证所有负载都快于现有实现：

- 相对 capture，仍有识别记录和后置归约，收益主要来自更少的记录、分配和间接访问；
- 相对 direct，写表、memo 查询和归约是额外工作，确定性轻量语义可能回退；
- 默认 packrat 提供固定文法下的线性识别上界，但无重访输入仍需支付查询与存储成本。

旧 tree 在 `memo-revisit` 中把 matcher 调用从 34,017 降至 2,001，却仍比无 memo capture 慢约 4 倍。这证明旧 tree 的哈希、规则帧、诊断合并和 TreeNode 图常数高，不能用来否定新的轻量 memo。

因此重构阶段不设置“每一步必须快于 capture/direct”的硬性能门。先完成语义正确性、能力覆盖、内存安全、API 和代码规模迁移；随后重新建立 benchmark，以新基线决定后续优化。

## 3. 公开 API

### 3.1 一个 `parse` 族

```cpp
// 识别并发布最终接受路径的 RecognitionTable，不执行 Actions。
auto parsed = G::parse(ctx);
auto parsed_at_rule = G::parse(G::rule, ctx);

if (parsed) {
    auto ast = parsed.reduce(ast_actions);
    auto ir  = parsed.reduce(ir_actions);
}

// 常用捷径：识别 + 直接归约，不发布长期表。
auto value = G::parse(ctx, actions);
auto value_at_rule = G::parse(G::rule, ctx, actions);

// 只验证；保留轻量 memo 答案，Drop 语义 body 输出。
bool ok = G::recognize(ctx);
```

`ParseResult<G, Tag, Ctx>` 拥有 seal 后的 RecognitionTable 与根 EntryRef，并记录输入 Context 类型 `Ctx`（第三模板参数有默认值供手写类型时省略；由 `G::parse` 返回时总是携带真实 `Ctx`），并提供：

```cpp
explicit operator bool() const noexcept;
EntryView root() const noexcept;
RecognitionView view() const noexcept;

template<class Actions>
auto reduce(Actions& actions);
```

EntryRef 是稳定下标，EntryView/EntryCursor/EntryRange 是只读非 owning view。移动 ParseResult 不使 EntryRef 失效；view 的生命周期不超过 ParseResult 和输入 Context。

Context 拥有输入、位置和诊断；语义输出由 Actions 或调用方拥有。识别失败返回空结果，Actions 不运行。

最终不再保留 `parse_table`、`parse_with`、`parse_ast_*`、`parse_direct` 或 `parse_semantic_capture` 等长期公开名称。

### 3.2 表不是另一套 TreeNode

RecognitionTable 是后端无关的语义识别 IR：

- 公开 entry 以 RULE 为单位；
- choice winner、repetition count 等是 rule body 的内部控制项；
- void、sequence、predicate 和透明结构不生成无意义语义节点；
- 需要无损 CST 时，应增加明确的完整记录模式，而不是保留第二个树执行器。

## 4. SemanticActions

### 4.1 独立、有状态、无 ACT 宏

目标写法：

```cpp
struct CalcActions {
    long long reduce(Calc::number_tag, peg::Span,
                     std::vector<char> digits);

    long long reduce(Calc::expr_tag, peg::Span,
                     long long first, CalcRest rest);
};

CalcActions actions;
auto value = Calc::parse(ctx, actions);
```

规则 Tag 是编译期分派键，不在热路径使用 virtual。Actions 对象可以持有输出文档、诊断或代码生成状态。

RULE 保留识别表达式。可选 rule-local 结果类型只用于异构 typed Actions 的递归类型推导和参数检查，不影响识别或 memo key。`PEG_GRAMMAR` 不再通过 grammar-wide NodeType 给所有规则指定默认 AST 类型。R0 用递归文法验证是否可以进一步删除局部类型标注。

### 4.2 固定 value_type 的高级 Actions

AST/bytecode 等后端可以使用统一 value_type：

```cpp
struct BytecodeActions {
    using value_type = SemValue;

    template<class Tag>
    void enter(ActionContext&, EntryView);

    template<class Tag>
    SemValue reduce(ActionContext&, EntryView, ArgRange<SemValue>);

    template<class Tag>
    SemValue reduce_custom(ActionContext&, EntryCursor&, EntryView);
};
```

可选静态 hooks 覆盖：

- `leaf<E>`：从源范围构造叶值；
- list/optional 构造；
- operator-chain begin/step/finish；
- custom rule 的自主游标遍历。

bytecode 当前依赖的 block/function enter、语句局部回滚、自定义列表和 chain 顺序必须保留。

统一语义契约：

1. Actions 只在最终接受路径执行；
2. 子项从左到右，规则默认 post-order，显式 enter 为 pre-order；
3. 识别失败不构造 AST/bytecode；
4. Actions 异常原样传播，已构造值按逆序析构；
5. memo 缓存识别答案，不缓存或重放某个 Actions 的输出；
6. 外部副作用由调用方在 parse 成功后提交。

## 5. RecognitionTable：唯一核心所有者

识别器只持有输入和表：

```cpp
struct RecognizerContext {
    InputContext* input;
    RecognitionTable* table;
};
```

不存在需要调用方组装的 RecognitionSession。所有识别产物、memo 状态和回溯控制由 RecognitionTable 内部持有：

```cpp
class RecognitionTable {
public:
    struct Mark {
        std::size_t input_position;
        std::uint32_t scratch_size;
        std::uint32_t scope_depth;
    };

    RuleLookup lookup_or_open(RuleId, SkipMode, std::size_t position);
    EntryRef succeed(EntryRef, std::size_t end);
    EntryRef fail(EntryRef, MatchStatus);

    Mark mark() const noexcept;
    void rewind(Mark);
    void cut();
    bool cut_active() const noexcept;
    bool cut_here() const noexcept;
    void iteration_matched(std::size_t end);
    RecognitionTable seal(EntryRef root) &&;

private:
    EntryStorage entries_;
    BodyStorage body_;
    MemoBuckets memo_buckets_;
    ScratchStack scratch_;
    ScopeStack scopes_;
    AuxiliaryData auxiliary_;
    EntryRef root_;
};
```

辅助数组成员不改变“单表核心”模型：

- EntryStorage 保存 RecognitionEntry；
- BodyStorage 保存每个 entry 已接受的连续 BodyItem；
- MemoBuckets 只保存 EntryRef；
- ScratchStack 只保存活动规则的直接子项，空间为 O(开放规则深度和参数)；
- ScopeStack 只保存 alternation/repetition/predicate/commit 状态，空间为 O(作用域深度)；
- AuxiliaryData 保存诊断、宽偏移等冷数据。

固定 header、变长 body 和临时 scope 使用不同物理数组，是为了对齐、遍历和空间效率。把它们全部编码成同一种 entry slot 会增加浪费和指针追逐，并不更快。

## 6. RecognitionEntry：识别产物与 memo 项合一

### 6.1 逻辑布局

```cpp
struct RecognitionEntry {
    Offset source_begin;       // memo key：输入位置
    Offset source_end;         // Match：消费终点
    ItemIndex body_begin;      // Match：body 范围；Fail 可复用为诊断索引
    std::uint32_t body_count;
    EntryRef memo_next;        // memo 哈希冲突链
    RuleId rule;               // grammar-local
    EntryFlags flags;          // 状态、skip、memo_linked 等
};
```

memo key 已包含在：

```text
(rule, source_begin, skip)
```

memo answer 已包含在：

```text
(flags 中的状态, source_end, body range, auxiliary)
```

MemoBuckets 不另存 MemoValue：

```text
hash(key) → EntryRef → RecognitionEntry
```

这消除了 entry 与 memo 答案之间的重复字段和第二次答案写入。

### 6.2 状态与不变量

状态为：

```text
evaluating → match
evaluating → fail
evaluating → abort
```

- miss 时追加 evaluating entry，并链接到 memo bucket；
- 普通规则完成后原地发布一次终态；
- 已发布答案和 BodyItem 不可变；
- LR seed/grow 是后续显式协议，不能用普通“多次覆盖终态”代替；
- EntryRef 是下标，跨 append 只保存 EntryRef，不保存 vector 元素引用或裸指针；
- RuleId 使用 checked grammar-local 整数，不使用进程全局注册序号；
- 首版可采用 24 B header 和 checked 32 位位置/下标；超限使用宽布局或明确拒绝，不能截断。

### 6.3 BodyItem

BodyItem 逻辑上承载：

```text
子规则 EntryRef
值叶 source span
choice winner / branch end
repetition / optional count 与范围
```

void 叶子、sequence、predicate 和透明结构不记录。Actions 看到的是 RULE entry，BodyItem 由静态归约计划解释。

## 7. 表上的 packrat、回溯与 cut

### 7.1 规则识别与 memo 发布

`lookup_or_open` 返回 EntryRef、当前状态和本次调用是否负责求值：

```text
lookup_or_open(rule, skip, pos)
  ├─ done 命中：返回已有 EntryRef
  ├─ evaluating 重入：报告重入，供 LR 协议处理
  └─ miss：追加 evaluating entry 并链接到 bucket

规则体：
  子规则成功 → 当前 scratch frame 追加子 EntryRef
  值叶/控制  → 追加必要 BodyItem
  分支失败   → rewind，不覆盖已发布 entry

succeed(entry, end)
  → 把当前 scratch frame 的 BodyItem 复制到 BodyStorage
  → 原地发布 match
  → scratch 回到父 frame
  → 返回同一 EntryRef

fail(entry, status)
  → 原地发布 fail/abort
  → scratch 回到父 frame
```

全局 ScratchStack 通过 mark 嵌套。子规则提交后恢复自己的 scratch 区间，父 frame 只追加一个子 EntryRef，因此没有逐规则 vector 分配。

memo 命中恢复输入终点和诊断摘要，将已有 EntryRef 放入父 scratch。body 不复制，失败 entry 的 body_count 为 0。

### 7.2 回溯

RecognitionTable::Mark 只含：

```text
input_position + scratch_size + scope_depth
```

rewind 恢复活动状态，不通过 `EntryStorage.resize()` 覆盖 memo 仍可能引用的 entry。entry 是否继续有效由 memo、活动 scratch、evaluating/LR 帧和最终根可达性决定。

### 7.3 cut 与 repetition floor

cut/commit 是 RecognitionTable 操作：

- 更新 ScopeStack 的 reach/floor 和 cut 标志；
- 删除不再可达的 memo bucket 链接，将对应 entry 标记为不再 memo-pinned；
- 保护 evaluating entry、LR seed、活动 scratch 可达 entry 和接受根；
- repetition 接受一轮时推进 floor；
- 父 Actions 仍需的 body 不能因输入 floor 前移而删除；
- cut 不执行 Actions，也不意味着整个根解析不会失败。

首版不在每次 cut 全表扫描，也不维护逐 entry refcount。解除 memo pin 的 entry 可在 seal 时统一回收。

若识别期峰值需要下降，后续采用摊销分块 mark/sweep：根来自活动 scratch、evaluating/LR 帧和有效 memo entry；只有整个块无存活对象时释放。容量上限如果驱逐仍可重访的答案，必须明确放弃严格 packrat 线性保证。

## 8. 表发布与语义归约

### 8.1 三种入口的不同物化成本

- `G::parse(ctx, actions)`：直接从根 EntryRef 归约，随后释放整个表，不复制最终表；
- `G::parse(ctx)`：`seal(root)` 生成只含最终接受路径的不可变 RecognitionTable；
- `G::recognize(ctx)`：Drop 语义 body，memo 只保留识别状态、终点和诊断摘要。

显式 `parse(ctx)` 始终保留一个根 entry，即使该规则在普通静态计划中本可透明省略。

seal 从根沿 BodyItem 做可达性遍历：

- 复制最终可达 entry/body；
- 释放 memo buckets、scratch、scopes 和不可达投机 entry；
- 用 visiting/done 检查异常环并处理共享子树；
- seal 后 ParseResult 不保留 packrat 工作区。

### 8.2 typed Actions

typed Actions 按静态 expression type 构造异构参数：

- 固定参数不装箱为 variant；
- 不建立逐规则临时 vector；
- repetition 根据 count reserve；
- move-only 值只沿最终接受路径移动。

### 8.3 固定 V 的 ReductionArena

```text
enter
→ value stack mark
→ 从左到右归约子项并压栈
→ 当前直接参数形成连续 [mark, top)
→ reduce(EntryView, ArgRange<V>)
→ 弹出并析构参数
→ 压入父结果
```

list 直接消费连续范围，optional 使用 presence/count，自定义规则通过同一 EntryCursor 继续归约。ArgRange 只在当前 hook 内有效；hook 不得保存该指针后再次触发会增长 arena 的递归。

seal 后的表可以被多个 Actions 顺序复用。每个引用位置独立执行其语义归约，不错误共享某个 backend 的输出。

## 9. 静态计划与头文件边界

识别复用现有 StaticInfo/FIRST、ChoicePlan、公共前缀、SeparatedList、RuleLoop、RegularScan、chain、cut-free 和诊断分析。正式替换前将共享计划抽离 capture，新核心不反向包含旧执行器。

目标文件：

```text
recognition_entry.h       Entry/BodyItem/Ref/View/Flags
recognition_table.h       Entry/Body storage、Scratch、Mark、rewind、seal
recognition_memo.h        MemoBuckets、lookup/open/publish/eviction
recognition_scope.h       ScopeStack、floor、cut/repetition
static_info.h             FIRST/nullable/effects
choice_plan.h             ChoicePlan 与分派后端
rule_plan.h               规则体、列表、chain 等共享计划
recognizer_rule.h         规则执行与 memo 发布协议
recognizer_sequence.h     sequence/predicate
recognizer_choice.h       alternation/prefix
recognizer_repeat.h       repetition/optional/scalar loop
recognizer_scan.h         trie/regular scan/chain
semantic_actions.h        Actions concept 与 views
semantic_reduce_typed.h   异构 typed reduction
semantic_reduce_value.h   ReductionArena<V> 与固定 V reduction
parse.h                   G::parse / recognize
```

每个新头文件目标约 300–600 行；超过约 800 行需继续按表达式族或冷/热路径拆分并评审。RecognitionTable/MemoBuckets 尽量采用非模板实现。识别只实例化一次，多个 Actions 只实例化各自 reduction。

## 10. 实施顺序

1. **R0：API 与表骨架**（已实施，记录见第 12 节）
   编译无 ACT 的 typed/固定 V Actions、显式表复用示例；实现 Entry/BodyItem、RecognitionTable Mark 和 MemoBuckets 的基础不变量。只验接口与编译规模。

2. **R1：默认 packrat 识别核心**
   非 LR、无 skipper/recovery、`diag_none`；验证成功/失败/Abort、memo 命中与重入、scratch rewind、cut/floor、move-only、列表、chain、消费位置和内存安全。

3. **R2：Actions 与表发布**
   实现 typed/ReductionArena 归约和 seal；接入 yueshi AST/bytecode，同表多消费者；验证 enter/reduce/custom/chain、异常和输出指纹。

4. **R3：能力迁移与旧实现删除**
   覆盖 full/single、skipper/recovery/LR，或明确决定能力边界；迁移测试与公开调用，删除 ACT 宏、旧 `parse_*` 和无依赖组件。验收依据正确性。

5. **R4：重新建立 benchmark**
   以新公开 API 为对象，提供 quick/full；分解识别、memo hit/miss、entry/body 写入、seal、Actions、AST/bytecode；覆盖成功/失败、重访/病态回溯、实时与 retained 内存、编译规模。先记录新基线，再设目标。

6. **R5：依据新基线优化**
   评估 MemoBuckets 布局、静态省略 memo、无 memo 对照、Drop/Eager、Entry 压缩和摊销块回收；每项独立做配对验收。

## 11. 关键正确性检查

以下是**全架构迁移期**的总检查清单；各阶段门禁以第 10 节对应阶段和 R0 实际边界（第 12 节）为准（例如 R0 没有 seal、LR、full/single 诊断和归约产物，不要求 R0 本地跑与 R0 无依赖的旧执行器全套测试）。

- RecognitionEntry 本身完整承载 memo key/answer，MemoBuckets 不复制答案；
- EntryRef 跨扩容稳定，代码不长期保存元素引用；
- rewind 不覆盖 memo 引用的 entry；
- cut 不删除活动、接受路径或 LR seed entry；
- seal 后没有 memo 工作区 retained；
- ScratchStack/ScopeStack 只作 O(深度) 辅助，不形成第二套语义图；
- memo 命中不会重复或漏掉最终接受路径的 Actions；
- full/single 诊断摘要和 quiet 规则在 memo 命中时一致；
- Actions 失败与异常路径不留下部分发布的根 entry；
- MSVC Release 构建、完整 CTest 和差分 AST/Token/bytecode 指纹通过。

## 12. R0 实施记录与基线（2026-12-24）

### 12.1 范围与验收结论

R0 已按第 10 节第 1 项完成：无 `ACT` 的 typed Actions、固定 `value_type` Actions、显式表复用与多消费者示例均可编译；`Entry`/`BodyItem`、`RecognitionTable::Mark`、回溯和 `MemoBuckets` 基础不变量有真实运行实现与单测；MSVC 编译时间、峰值内存和对象文件规模已记录。**R0 不设运行时间门。**

严格遵守“只验接口与编译规模”的阶段边界：

- `RecognitionTable::lookup_or_open`、`succeed`、`fail`、`push_body`/`push_child`/`push_leaf`、`Mark`/`rewind`、`open_scope`/`close_scope`、scope 态 `cut()`/`cut_active()`/`cut_here()`/`iteration_matched()`、视图与 `invariants_hold()` 已实现并可直接运行。
- 下列目标入口**只有声明、没有函数体**（采用仓库既有的“声明后后续阶段定义”模式，与 `fold.h` 的 `action_mismatch` 同理），因此**故意不链接成可执行文件**，只用编译期类型检查与 OBJECT 探针验证：
  - `G::parse` 全部四个重载、`G::recognize` 两个重载（在 `peg::recognition_grammar` 上）；
  - `ParseResult<G, Tag, Ctx>::reduce`；
  - `RecognitionTable::seal(EntryRef) &&`。
- `ParseResult` 的存储、move-only、空状态（默认构造即识别失败结果）、`explicit operator bool()`、`root()`、`view()` 已实现。第三模板参数 `Ctx`（默认 `detail::default_rule_context_t<G>`，`parse` 返回时填实际输入 `Ctx`）让 `reduce` 按真实输入元素类型推导叶子值类型，同时不改变默认构造空状态与只持有非 owning `ActionContext` 的结构。R2 定义 `seal` 后，`ParseResult` 持有 seal 后的表、显式保存的 `root_`（下标稳定，不假设根一定是 0）以及绑定输入 `Context` 的非 owning `ActionContext`。

### 12.2 文件与头文件规模

新核心头文件只包含 `input_core.h`、`grammar.h`/`expr.h`/`context.h`（经由 `semantic_actions.h`/`semantic_reduce_typed.h`）和标准库，**不反向包含 `capture.h`、`direct.h` 或 `semantic_fold.h`**。`<peglib/parse.h>` 可独立使用。**R0–R2 实验期刻意不把 `parse.h` 放进旧伞头 `<peglib.h>`**：否则所有包含 `<peglib.h>` 的旧测试、compile-fail 用例和子项目消费者都会无意义地依赖新头并在改新头时重编（R0 中期分析后发现并纠正了这一点）。R3 正式替换公开入口时再由统一入口/伞头暴露新 `parse`。CI 的 clang-tidy 覆盖则通过 `test/tidy_check.cpp` 显式 `#include "peglib/parse.h"` 保证（该 TU 是唯一的 tidy 检查目标，不会扩散到普通编译目标）。`test/recognition_table_test.cpp` 自身也只包含 `<peglib/core.h>` 与 `<peglib/parse.h>`，不拉入 capture/direct 执行器。

| 文件 | 行数（clang-format 22.1.3 后） | R0 内容 | 后续阶段补充 |
|---|---:|---|---|
| `recognition_entry.h` | 631 | `RuleId`/`EntryRef`/`Offset`/`ItemIndex`、统一 `checked_u32` 范围检查、`MatchStatus`/`SkipMode`/`EntryFlags`、`RecognitionEntry`、`BodyItem`、`EntryRange`/`EntryView`/`RecognitionView`/`EntryCursor`、`grammar_rule_id` | 诊断辅助索引视图按需补充 |
| `recognition_memo.h` | 283 | 非模板 `MemoBuckets`：`EntryRef` 桶头 + `memo_next` 链、查找/链接/解链/rehash/clear/不变量检查 | R1 cut 触发不可达链接清除 |
| `recognition_scope.h` | 188 | 非模板 `ScopeStack`、`ScopeKind`/`ScopeRecord`、reach/floor/cut/iteration（cut 相关接口 `boundary` 显式必传）、按 `Mark.scope_depth` 回溯 | R1 接入 memo 驱逐验证 |
| `recognition_table.h` | 490 | `ScratchStack`（LIFO frame 元数据）、`RuleLookup`、`RecognitionTable`（含按规则边界封装的 `cut`/`cut_active`/`cut_here`）、`RecognizerContext` | R1 cut 驱逐；R2 `seal` 定义 |
| `semantic_actions.h` | 257 | `ActionContext`（带 `mark`/`input_size`/复合 `slice` 约束）、`ArgRange<V>`、统一 `remove_cvref_t` 的 `FixedValueActions`、固定 V 各 hook（enter/reduce/custom/leaf/list/optional/chain begin-step-finish）的 concept 与变量模板检测 | 与 R2 归约分派共用 |
| `semantic_reduce_typed.h` | 723 | typed 规则的静态参数与返回类型推导（`node_value<E>` 模式偏特化 + `box<T>`/`no_value` + `consteval` 提前收敛不动点 + 全分支验证；叶子按真实 `Ctx` 查 `expr_result`；不实例化绑定 `bound_rule`/`seq` 类体） | R2 typed 递归归约与参数检查 |
| `parse.h` | 237 | `ParseResult<G, Tag, Ctx>`、独立 `recognition_leaves`、CRTP `recognition_grammar<Derived>` 的 `parse`/`recognize` 声明 | R2 `parse`/`reduce` 定义（`recognize` 可于 R1 先定义） |

所有已创建的 R0 新头文件均低于约 800 行的拆分硬上限（当前最高的 `semantic_reduce_typed.h` 为 723 行），并使用 C++20 concepts、`requires` 表达式、`std::type_identity`（`box<T>` 别名）、类模板偏特化模式分派 + 成员模板 `static consteval run()` 和零值参 `consteval` 函数模板；推导代码中**没有 `enable_if` 或 `void_t`**。所有新头文件都单独做了 MSVC `/W4 /WX`（不带 `/bigobj`）编译测试。`recognition_entry.h` 因同时按第 9 节目标放五个非 owning view 类型为 631 行，略高于 300–600 目标带但仍明显低于 800 行；若后续视图接口继续增长，优先把 `EntryCursor`/多入口 view 拆出而非膨胀本文件。

R1 共享静态计划抽离目标（`static_info.h`、`choice_plan.h`、`rule_plan.h`）和各 `recognizer_*.h`、R2 的 `semantic_reduce_value.h` 尚未创建，按计划留到对应阶段，避免本轮出现无内容的空壳头文件。

### 12.3 公开 API 迁移桥与返回类型约定

旧 `PEG_GRAMMAR` 展开为 `::peg::grammar<G, NodeType>`，已经占用 `G::parse(ctx) -> bool` 和 `G::parse(rule, ctx) -> bool`，并且带有 grammar-wide `node_type`。在 R3 迁移所有旧调用方之前直接把 `parse(ctx)` 改成返回表会立即破坏现有测试和调用者。因此 R0 新增显式 opt-in CRTP 基类：

```cpp
struct Calc : peg::recognition_grammar<Calc>
{
    RULE(number) { return +tok(digit); };
    RULE(expr) { return (expr >> ch('+') >> number) | number; }; // 无 ACT，可省略局部 T
    PEG_START(expr);
};
```

- 规则书写仍使用现有 `RULE`（含可选 `RULE(name, T)`）和 `PEG_START` 宏；**没有 `ACT`，也没有 grammar-wide `NodeType` 参与类型推导**。`recognition_leaves` 直接提供 `digit`/`lit`/`tok`/`ch`/`rng`/`set`/`matcher`/`lexeme`/`commit`/`attempt`/`cut`/`eps`/`any` 等叶接口，不继承 `peg::grammar`，因此新文法表面不会漏出 `parse_tree`/`parse_ast*`/`parse_direct` 等旧入口。
- R3 切换 `PEG_GRAMMAR` 到新基类/新形状并删除旧公开入口，届时 `recognition_grammar` 这一过渡名可以合并或去掉。

R0 固定的返回类型约定（R2 实现按此兑现）：

| 入口 | 返回类型 | 说明 |
|---|---|---|
| `G::parse(ctx)` | `ParseResult<G, StartTag, Ctx>` | 识别失败为空结果，`explicit operator bool()` 为 false，Actions 不执行；成功持有 seal 表；`Ctx` 为实际输入 Context 类型 |
| `G::parse(G::rule, ctx)` | `ParseResult<G, Tag, Ctx>` | 指定规则入口，显式根 entry 始终保留；`Ctx` 同上供 `reduce` 推导叶子类型 |
| `G::parse(ctx, actions)` | 非 void `R` 时 `std::optional<R>`；`R = void` 时 `bool` | 识别 + 直接归约的捷径，不发布长期表，不复制表 |
| `G::parse(G::rule, ctx, actions)` | 同上，按 `Tag` 计算 `R` | 指定规则的捷径 |
| `parsed.reduce(actions)` | `R`（直接是 Actions 归约结果，非 optional） | 契约要求只在 `if (parsed)` 后调用；不同 Actions 的 `R` 可完全不同 |
| `G::recognize(ctx)` / `G::recognize(G::rule, ctx)` | `bool` | Drop 语义 body，保留轻量识别 memo（R1 执行核心落地时定义） |

### 12.4 表、memo、scratch 与 Mark/rewind 的实现细则

1. **checked 32 位与布局选择**
   - `RuleId` 和 `EntryRef` 是 4 字节强类型包装。公开构造检查 `< UINT32_MAX`（`max_recognition_offset` 为不含上界的 `4294967295`），`UINT32_MAX` 专作 `nil`；超限抛 `std::length_error`，绝不截断。内部位置、计数和索引统一走同一个 `detail::checked_u32(value, what)`（原先逐字重复的 `checked_u32_index` 已合并，错误文案仍由调用方传入的 `what` 区分）。
   - `grammar_rule_id<G, Tag>()` 为每个 `G` 提供独立计数器（每个 `Tag` 首次请求时在互斥锁内取号并缓存到函数局部 `static const`），从 0 起递增，**不调用 `detail::rule_number()`，也不受其它文法或全局名称注册顺序影响**。同一 `Tag` 重复查询同号；不同 `Tag` 在同一 `G` 内唯一。表只在一个 `G` 内解释 RuleId。
   - `RecognitionEntry` 采用 **28 B** 而非“可选 24 B”：六个 4 字节成员（`source_begin`、`source_end`、`body_begin`、`body_count`、`memo_next`、`rule`）加一个 1 字节 `EntryFlags`（含低 2 位状态 `MatchStatus` 和 `skip`/`memo_linked`/`memo_pinned`/`lr_seed` 预留位），按 4 字节对齐自然为 28 B，`trivially_copyable`。首版优先字段直白、无位域共享，不用指针或引用跨 vector 扩容持有元素。
   - `BodyItem` 为 **16 B**（三个 32 位字段 + `BodyItemKind`），承载 child `EntryRef`、叶 `Span`、choice winner 与 branch end、repetition/optional 的 count 与区间。内部区间（含 choice 的 `branch_end`）一律相对**所属规则 entry 自身 body** 的 BodyItem 下标，因此 R2 `seal` 把 body 重定位到新 `BodyStorage` 时无需改写 BodyItem 内部区间。
2. **memo 单对象承载答案**
   - `MemoBuckets` 数据成员只有 `std::vector<EntryRef>` 桶头和计数 `size_t`（不存任何 MemoValue/状态/end/body 副本）。哈希键为 `(rule.value(), source_begin, skip bool)` 的纯函数混合（`noexcept`），桶数组大小始终为 2 的幂（`>= 4`），自动扩容保持负载因子 `<= 0.75`。
   - `link` 拒绝已链接 entry 和重复活键；插入头插，`memo_next` 串冲突链，并置 `memo_linked | memo_pinned`。`unlink` 更新前驱 `memo_next` 或桶头，清链指针与标志，**不删除 `entries_` 或 body**。`rehash` 先分配新桶数组（强异常保证），再沿旧链先存 `following` 后改 `memo_next` 完成重链接，中途不再分配。
   - `invariants_hold()` 验证：链不越界、不成环、不重复出现在两个桶、每条 entry 落在其 key 对应的桶内；`memo_linked` 与桶中出现次数一一对应；未链接 entry 的 `memo_next` 为 nil 且不带 `memo_pinned`；`size()` 与实数链长相等。测试还做了人工篡改链表指针后的负向检查。
3. **scratch frame 与完成协议**
   - `ScratchStack` 是全局一个 `vector<BodyItem>`，外加 O(开放规则深度) 的 `Frame{entry, scratch_begin, scope_depth}` 栈；没有逐规则 vector。`lookup_or_open` miss 先追加 `evaluating` entry，再压 scratch frame，再链接 memo；若中间分配抛异常会逆序回滚刚压的 frame/entry，保持强异常保证。
   - `succeed(ref, end)` 只接受**最内层开放且仍为 `evaluating`** 的 entry，要求 `end >= source_begin` 且位置/区间不溢出；把当前帧 `[scratch_begin, scratch.size())` 一次性复制到 `BodyStorage`，原地发布 `match`，把 scratch 收回到 `scratch_begin` 并弹出帧。外层最内层帧（根调用）完成时更新 `root_`。
   - 返回 `ref` 后，**由调用方决定是否/如何记入父 frame**：子规则成功时调用 `push_child(ref)`（要求子 entry 状态为 `match`）。`lookup_or_open` 命中（done hit 或 evaluating 重入）不会自动压入父 scratch，也不会开新 frame，避免重入或调用方误推重复项。
   - memo 命中的标准识别侧顺序（R1 `recognizer_rule.h` 遵循）：`status == match` 时把 `input` 位置恢复到 `entry.source_end`，再 `push_child(lookup.entry)`；失败命中只恢复相应状态/诊断摘要不推 child body。因为 EntryRef 相同且 `body` 不动，成功命中不会复制 body。表侧同步约定：`lookup_or_open` 命中时不开帧，但会把 `m_position` 更新为 `entry.source_end`（`match` 命中，与上述恢复输入终点后调 `table.mark()` 一致）或保持为 `position`（失败/`evaluating` 重入命中）；当调用时没有开放规则帧（最外层规则查询），`match` 命中把 `m_root` 设为该命中 entry、非 `match` 命中把 `m_root` 清为 `nil`（与最外层 miss 后 `succeed`/`fail` 的 `m_root` 结果一致），有外层开放帧时不动 `m_root`（留给外层 `succeed` 发布）。
   - `fail(ref, status)` 只接受 `fail`/`abort`，原地发布状态，`body_count = 0`、`body_begin = 0`、`source_end = source_begin`，收回当前 scratch 帧；失败 entry 仍保留在 memo 中供命中，终态不可被普通 `succeed`/`fail` 覆盖。外层根失败不会留下部分发布的 `root_`（内层已成功 entry 仍独立有效）。
4. **Mark 与 rewind 精确契约**
   - `Mark` 只有文档规定的三字段（`size_t input_position + uint32_t scratch_size + uint32_t scope_depth`，64 位平台 16 B）。无参 `table.mark()` 取表内最近记录的 `m_position`；有真实输入时推荐 `RecognizerContext::mark()`，它直接读 `input->mark()`。
   - `table.rewind(m)` 先一次性校验 `m.scratch_size <= 当前 scratch`、`m.scope_depth <= 当前 scope_depth` 以及**最内层开放帧的 `scratch_begin <= m.scratch_size`**（因各帧 base 单调不减，查栈顶即 O(1) 检查全部开放帧），全部通过后才收缩 scratch、scope 并设置 `m_position`。不修改 `entries_`、`body_`，不触碰任何 memo 链。
   - `RecognizerContext::rewind(m)` 先调用 `table.rewind(m)`，确认成功后再调用 `input->reset(m.input_position)`，所以非法 mark 抛错不会只移动输入位置而留下表未回滚。
   - **结构性前提**（R1 识别器天然满足，也写入实现注释）：调用 `rewind` 时，凡是在该 mark 之后才打开的嵌套规则都已经通过 `succeed`/`fail` 关闭。顺序组合/分支/循环表达式在规则内部建立 mark，子规则边界在返回调用方前已自行发布终态并弹帧，因此该前提成立。rewind 保留外层已打开帧的 scratch 内容和已提交的 scope cut 决策。
5. **Scope/cut 的 R0/R1 边界**
   - `ScopeStack` 移植现有 `Context` 已验证的 `Scope` 语义（`alt`/`rep`/`bounded`/`pred`/`attempt`/`commit`，`reach()`、`armed_at_entry`、attempt/pred 隔离、`iteration_matched` 推进 rep start 与前缀 floor、`apply_cut` 标记内部 alt/rep 并更新 floor），改为 checked 32 位偏移，存储为 12 B `ScopeRecord`。
   - 表内 `cut()`、`cut_active()`、`cut_here()` 以**最内层开放规则打开时的 `scope_depth`** 为边界（无开放规则时为 0），因此子规则的 cut 不会越过规则边界误武装调用方的 commit，`cut_active()`/`cut_here()` 也不会跨规则边界读到外层 commit。`ScopeStack` 自身的 `push`/`cut_active`/`cut_here`/`apply_cut` 的 `boundary` 参数已去掉 `= 0` 默认值、强制显式传参，防止 R1 绕过表直接调 `m_scopes.cut_here()` 时默认按全栈 `0` 越界读取；`RecognizerContext` 同样提供 `cut()`/`cut_active()`/`cut_here()` 转发到表。`rewind_to` 只弹掉 mark 之后新开的 scope 记录；在 mark 之前就打开的 commit 记录上发生的 cut 决策按 PEG 提交语义保留，且前缀 floor 不依赖被删除的内层记录，自洽不变。
   - **R0 `cut()` 尚未执行 memo 桶链接清除**：所有 miss 链接保持 `memo_linked | memo_pinned`，`recognition_table.h` 的 `cut()` 注释明确标注。R1 实现并验收 floor 以下的不可达 memo 链接清除（以及保护 evaluating、活动 scratch 可达项、LR seed 预留位与已接受根），不能把 R0 的 scope-only `cut()` 当成完整 cut GC。
6. **视图与生命周期**
   - `EntryRange` 是单个 entry 的 BodyItem 只读区间；`EntryView` 提供 `ref()`、`rule()`、`status()`、`span()`、`skipped()`、`body()`、`child_at()` 等；`RecognitionView` 按 `EntryRef`/下标只读解析 entry。空视图方法安全返回空值或 0，`operator bool` 显式判断有效性。
   - `EntryCursor` 是共享于自定义遍历的非 owning DFS 游标：内部栈元素只是 BodyItem 区间的首尾指针，`enter(view)` 压入子 body，`leave()` 弹出，`next()`/`advance()` 只在当前帧内前进，`item()`/`child()` 取当前位置。R2 归约器调用 `reduce_custom` 前把游标定位在当前规则 body，返回时按深度与消费终点做断言检查（对应现有 `sem_expect_cursor` 契约）。
   - `ParseResult` 移动通过移动底层 vector 完成，搬移后不重新分配底层缓冲区，所以既有 `EntryRef` 与已取得的 `EntryView` 指向的地址保持有效（视图生命周期不超过持有目标缓冲区的移动后 `ParseResult`）。工作表继续 `push_back` 扩容时裸指针视图失效，因此跨扩容必须持有 `EntryRef` 再重新 `view(ref)`；测试覆盖了 64 次扩容后的稳定性。

### 12.5 SemanticActions 契约与“能否删除局部类型标注”实验

#### 12.5.1 hook 形态与静态能力检测

- typed Actions 采用 `actions.reduce(Tag{}, peg::Span, body args...)`。成员函数 `reduce` 是跨 tag 的普通重载集（也可以写模板重载），不用宏，不用 virtual。
- 固定 `value_type` Actions 采用 `enter<Tag>(ActionContext&, EntryView)`、`reduce<Tag>(ActionContext&, EntryView, ArgRange<V>)`、可选 `reduce_custom<Tag>(ActionContext&, EntryCursor&, EntryView)`。可选 `leaf<E>(ActionContext&, Span)`、`make_list(ActionContext&, ArgRange<V>)`、`make_optional(ActionContext&, V, bool)` 与 chain 三个 hook 都有独立 concept，静态探测能力、热路径无 virtual。
- chain 的 R0 能力概念写为 `chain_begin<LevelTag>(ActionContext&)`、`chain_step<LevelTag>(ActionContext&, V acc, V op, V rhs) -> V`、`chain_finish<LevelTag>(ActionContext&, V acc) -> V`。对照现有 `BytecodeBackend` 与 `SemanticBackendBase` 后确认 R2 有两项明确适配工作：现有后端还有 `chain_pre_rhs(in, acc, op)` 与 `chain_step(in, rhs_tok, acc, op, rhs)` 的 `rhs_tok` 位置参数，R2 必须通过 BodyItem 的 operator/操作数区间与可选 pre_rhs hook 保留这些行为，不能简单丢掉 `chain_pre_rhs`。
- `ActionContext` 不绑定 RTTI，也不做规则热路径虚调用：保存输入 `Context*`（以 `const void*` 形式）、编译期类型标签地址和三个无捕获函数指针（读 `mark()`、`input_size()`、`slice(Span)`）。固定 V hook 通过 `input<具体 Ctx 类型>()` 无 RTTI 取回真实 `Context` 再读 `at()`/`current()` 等；`slice()` 对非字符串切片的 token 输入明确抛 `logic_error`。构造函数 `requires` 显式要求 `Ctx` 非 const、提供 `mark()` 与 `input_size()`，`slice` 用复合要求 `{ c.slice(s) } -> std::convertible_to<std::string>` 一次判定（`std::constructible_from<ActionContext, T>` 对外部类型干净返回 false，不会进 lambda 体报深层模板错误）。
- typed `reduce(Tag{}, peg::Span, Args...)` 的参数静态探测统一用 `std::declval<Args>()`（xvalue/右值；`Span` 同样以右值探测）。右值探测是支持 move-only 按值参数（如 `AstNode lhs`）的必要条件——若改为 `declval<Args&>()` 左值探测，重载决议会尝试拷贝构造而直接漏掉 move-only 参数。值类别后果：`T&&` 与 `const T&` 重载同时存在时选中 `T&&`；只有非 const 左值引用参数（如 `vector<char>&`）的重载不被匹配（单参数分支回退透明、多参数分支推导失败）。**R2 归约调用必须按相同值类别转发参数**（例如对局部归约结果值 `std::move` 或以右值临时对象传给 `reduce`），保证运行时选中的重载与静态推导一致。
- typed `reduce` 的结果类型取返回值的 `std::remove_cvref_t`：即使 `reduce` 声明返回 `T&` 或 `const T&`，推导出的规则类型仍是按值 `T`（`parse` 捷径非 void 包成 `std::optional<T>`，void 为 `bool`；`parsed.reduce` 直接返回 `R`）。`FixedValueActions` 内部统一经 `remove_cvref_t` 取 `value_type` 并排除 `void`，`TypedRuleFor`、`ShortcutActionsFor`、`G::parse`/`ParseResult::reduce` 的 `requires` 以及所有 `has_value_*_v`/`value_*_fits_v` hook 检测都对 `Actions` 做同样的 cvref 归一，因此 `Actions`、`Actions&`、`const Actions&` 结果一致（固定 V Actions 始终 `FixedValueActions == true`、`TypedRuleFor == false`）。

#### 12.5.2 参数与透明规则的类型规则

1. 子规则引用在父规则 body 里贡献的语义值是**该子规则 Actions 的结果类型 `R_child`**（`declared` 锚点类型、固定 `Actions::value_type` 或不动点推导出的 `R`），不是子规则体参数的拼合。松弛期的纯查表 `lookup_rule<Tag, Actions, Map>` 按固定 `value_type` -> `declared` 锚点 -> `Map` 顺序解析，**绝不展开其它规则的 `body()`**。
2. 叶子值类型用**真实输入 `Ctx`** 查 `expr_result_t<Ctx, E>`（仅对叶子查 `result_type`，不碰组合子的旧 `result_type`）：`G::parse(ctx, ...)` 把 `ctx` 的模板类型 `Ctx` 传进推导，`ParseResult<G, Tag, Ctx>` 也把 `Ctx` 存在模板参数里供 `reduce` 使用，所以 `tok(...)` 总是得到真实的 `Ctx::value_type`，即使文法没声明 `element_type` 也不会把 token 错猜成 `char`；`tok_lit`/`matcher` 为 `Span`，void 叶（`ch`、谓词等）不产生参数。`using element_type = Token` 只用于**不显式给 `Ctx` 的无上下文查询回退默认值**：即 3 参数 `rule_semantic_value_t<G, Tag, Actions>`、`TypedRuleFor<G, Tag, Actions>` 或手写 `ParseResult<G, Tag>` 时的默认 `Ctx = SemanticInputContext<G::element_type>`（无 `element_type` 时为 `char`）。谓词 `not_`/`and_` 与 `cut` 值为 `void`（不实例化被包裹子表达式的值类型），`*`/`+`/`n*` 为 `vector<T>`、`-` 为 `optional<T>`（子值为 void 时整个为 void），`commit`/`attempt` 透明转发子值。`node_value` 在 `bind_t` 绑定后的 AST 上求值，`lexeme(e)` 已被 `bind_t` 展开为 `Skip=false` 的 `e`，因此推导里无需也不再有 `lexeme` 分支。
3. 分支传给 `reduce` 的**位置参数列表 `Args...`** 直接从各子节点的值盒子（`box<V>`/`no_value`）构造：分支为 `seq`（或 `commit`/`attempt` 包裹的 `seq`——二者对参数列表透明转发子节点）时，每个非 void 子值各贡献**一个**位置参数，经 `ConcatLists` 拼接 `conditional_t<is_void_v<V>, typelist<>, typelist<V>>` 滤掉 void（避免旧 `filter_void` 逐元素 `append_t` 重建的 O(k²) 链）；非 `seq` 分支的单个非 void 值贡献一个参数、`void` 值贡献零个参数。这里**不再先 `collapse_t` 折成 tuple 再 `flat_args_t` 拆回**：`collapse_t` 只留给 `seq` 嵌套在 `star`/`opt`/`alt` 等需要单个值的位置时折叠用（0 -> `void`、1 -> `T`、多值 -> `tuple`），因此子规则若返回 `std::tuple<...>`，在父分支里作为**一个** tuple 参数传给 `reduce`，不会被误拆成多个位置参数。
4. 对分支的位置参数包 `Args...` 计算该规则分支的产出类型（`outcome_from_branch_args` 返回 `box<R>` 或 `no_value`）：
   - 若 `actions.reduce(Tag{}, Span, Args...)` 可调用，则取该重载返回值的 `remove_cvref_t`；
   - 否则若 `Args` 恰有一个元素，该分支按**透明单参数分支**返回该参数类型本身（同样取 `remove_cvref_t`）；
   - 否则若 `Args` 为空，透明产 `void`；
   - 多参数且无匹配 `reduce` 的分支不可推导（返回 `no_value`）——不能把多个子值静默当成合法结果（例如 `term = factor >> *('*' >> factor)` 有两个非 void 子值，必须写 `term` 的 `reduce`）。

**透明粒度说明（留 R2 复审确认）**：R0 采用“按分支”透明回退，因此一个定义了二元归约的递归规则可以省略基例一元 `reduce`，由基例分支透明透传 `long long`；代价是用户漏写某个单参数分支专属重载时会退化成恒等透传。若 R2 接 yueshi 时发现这容易掩盖拼写错误，可在静态归约计划里加“规则已定义同名 tag 重载集合则要求所有分支显式命中”的检查选项，不影响识别表结构。

#### 12.5.3 局部类型标注实验结论：可以删一部分，但不能全部删除

**实现方法演进（重要）**：最初写成“每求一个子规则的最终值就立即对它的所有分支做验证”，在链式互递归 `expr -> term -> factor -> expr` 上会卡死：为了算 `expr` 的种子分支 `term`，必须完整验证 `factor`，而 `factor` 的另一分支又需要尚未定型的 `expr` 参数类型，导致 `factor` 验证提前失败、`term` 种子拿不到。R0 最终采用两阶段**类型映射不动点**（`semantic_reduce_typed.h`）：

1. 纯类型遍历表达式 AST 收集从查询 Tag 出发的所有可达规则 Tag（遇到 `rule_ref` 即记录并停止，不展开 `body()`，因此递归规则在 AST 类型遍历里天然终止），去重得到有限集合 `U`，大小 `N = |U|`。
2. 做至多 `N` 轮单调松弛 `Known`（代码中的 `Map`，类型为 `typelist<RuleBinding<Tag, R>...>`，只新增绑定、不改写已有绑定）：`relax_tag` 只处理**尚未在 `Map` 中绑定、且没有非 void `declared` 锚点**的规则（有锚点的规则根本不进入 `Map`，固定 `value_type` 也由查表直接短路）。求候选时只用**当前 `Map` + 局部 `declared` 锚点 + 固定 `value_type`** 的纯查表 `lookup_rule`（未知子规则查表得到 `no_value`、绝不递归展开对方 `body()`），取第一个可计算分支产出作为候选 `R` 加入 `Map`。由于锚点从不入表且 `lookup_rule` 先查 `declared` 再查 `Map`，**往 `Map` 添加任何绑定都不会改变已有锚点或已绑定规则的查询结果**——每个 Tag 的查询结果严格单调地从“未绑定”变为唯一绑定后保持不变（真正的格上单调，而非仅映射集合不减；早期版本允许锚点入 `Map` 且先查 `Map` 后查 `declared`，曾导致透明候选 `long long` 遮蔽 `std::string` 锚点并破坏单调性，已修复并有顺序无关回归测试）。`fixed_point_map` 是零值参 `consteval` 函数模板，用 `if constexpr (std::is_same_v<NextMap, Map>)` 在本轮 `Map` 未变化时立即提前退出（不用 `std::conditional_t` 包递归，因为 `conditional_t` 不做惰性实例化），递归外壳深度是实际收敛轮数 `d` 而非固定 `N`。因为每轮若有变化至少新增一个 `U` 中元素且永不删除，最多 `N` 轮必达不动点，且跨越了“求值顺序在 `Tags` 列表里逆拓扑排列”的最坏链长。
3. 收敛后在完整 `Map` 环境下统一验证（`AllRulesVerified`/`AllBranchesMatch`）：`U` 中每个无 `declared` 锚点的规则（非固定 V）都必须已绑定到 `R`，并且它**所有分支**的参数列表在该环境下可计算、分支产出与绑定 `R` 严格同类型（`box<R>` 匹配，不玩跨分支隐式转换漂移）。`declared` 锚点规则本身类型已知（其 `reduce` 签名由 R2 实例化归约调用时精确检查），其父分支参数检查负责验证父规则能否消费这个锚点类型。任何一步不满足都干净地得到 `no_value`（公开别名 `rule_semantic_value_t` 无 `::type`，公开概念 `TypedRuleFor<G, Tag, Actions, Ctx>` 为 false）。顶层 `rule_box`（固定 V -> `declared` -> 不动点推导）与松弛期 `lookup_rule`（固定 V -> `declared` -> `Map`）拆成两个零值参 `consteval` 函数，函数体内用顺序 `if constexpr` 表达优先级，原先 4 条 `rule_value` 偏特化的手工否定阶梯、`TypeState`/`lookup_only` 状态位（旧代码所有非空 `Map` 恰好都是 `lookup_only=true`，布尔位完全冗余）、`FirstCandidate`/`RelaxBoxResult`/`BranchOutcome`/`BranchCandidate`/`EmptyBox` 多次打包拆包与 `inferred_rule` 未使用的 `State` 参数均已删除；`find_binding` 也改为对 `RuleBinding` 列表线性递归的 `consteval` 函数（不再用逐层继承链）。

**实验结论**：

- **非递归规则通常可以完全省略 `RULE(name, T)`**：只要各分支按上述参数规则可调用到匹配的 `reduce`（或单参数/零参数透明）。`number`（`reduce(number_tag, Span, vector<char>) -> long long`）、`factor`（两个分支都是单参数透明）均已实测省略成功。
- **有非递归种子分支的直接递归、多级间接递归与互递归，也能省略局部类型标注**：
  - 直接自递归 `expr = (expr >> '+' >> number) | number`，只写二元 `reduce(expr_tag, Span, long long, long long)` 和 `number` 的 `reduce`、不写一元 `reduce`，从基例分支 seed 出 `long long` 并验证递归分支通过（`SelfGrammar`/`ChainCalc` 单测断言）。
  - 多级循环 `expr -> term -> factor -> expr` 在 `term`/`number` 有明确归约、`factor` 透明时无需任何局部类型标注即可推出完整链（`ChainCalc` + `ChainTypedA`）。
  - 互递归 `a = b | number`、`b = a >> ch('x')` 没有任何局部类型标注时，`a` 的非递归分支先 seed 出类型，下一轮 `b` 借用 `a` 的类型入表，最后两规则所有分支在完整映射下验证一致（`MutualBase` 单测断言）。
- **不能无条件删除所有局部类型标注**，纯 C++20 元编程也无法改变信息论上的锚点需求：
  1. **无种子的纯类型循环**：如 `cycle = cycle >> 'x'`、互相只有引用的 `m1 -> m2 -> m1`（没有非递归叶/已锚定规则分支能给出第一个参数类型），映射表无法自然诞生第一个类型，`TypedRuleFor` 干净地为 false。此时必须给一个环节点写 `RULE(name, T)` 局部锚点，或使用固定 `Actions::value_type`（固定 V 对所有规则直接给出 `V`，无需任何局部类型）。这正是“局部类型只服务于异构 typed Actions 递归类型推导，不影响识别与 memo key”的具体边界。
  2. **分支返回类型不一致**不会被隐式强转掩盖：测试中 `expr` 基例 seed 为 `long long` 而二元重载返回 `int` 时，`TypedRuleFor` 为 false；多分支确实需要统一返回类型。
  3. **不能沿用旧 `expr_result_t` / `bound_rule::result_type` 给新识别做约束**：旧 `alt_result` 用 `all_same_v` 强制要求两个分支的**识别体表达式结果类型**相同（例如左递归分支 seq 为 `tuple<...>`、基例分支为 `T` 时直接 static_assert），但新语义里这两支只需要各自的位置参数包分别命中返回同一 `R` 的 `reduce` 重载，不必让识别 AST 的 `result_type` 相等。因此新推导完全绕过旧 `E::result_type`/`produces_node` 对组合子的计算（仅对最终非组合子叶子查叶 `result_type`），使 `RULE(expr) { return (expr >> '+' >> term) | term; }` 这种剥离 `ACT` 的表达式类型本身可以存在。R1 识别器也绝不能为了节点/body 控制项去实例化旧 `produces_node`/`result_type`。

**C++20 模板实现结构与 MSVC 实例化边界**：节点值推导用 `node_value<E>` 类偏特化只做 AST 形状模式分派、成员函数模板 `template<class G, class Ctx, class Actions, class Map> static consteval auto run()` 内写普通 `if constexpr` 控制流并返回 `box<T>`（`std::type_identity<T>`）或 `no_value`，公共基类（`VoidNodeValue`/`RepValueOf`/`OptValueOf`）复用重复形状逻辑，`commit`/`attempt` 一行转发。`node_value<E>` 只依赖 `E`（不随 `Map` 变化重复实例化外壳类），`Map`/`Ctx` 等变化环境放在 `run()` 模板参数上。主模板 `run()` 只对真正的叶子实例化，因此不需要旧 `IsSemanticCombinator`、`HasSemanticValue`、`Enable = void` 占位，也不需要把 4 个分支 14 个 `requires` 特化手工取反。
这里有一条实测确认的 **MSVC 19.51 硬约束**（已写入 `semantic_reduce_typed.h` 顶部注释，后续维护不得违反）：`G` 继承 `recognition_grammar<G>`（无 `G::node_type`）时，`bound_rule<G, Tag, Skip>` 类体一旦被完整实例化就报错——MSVC 会提前检查成员别名模板 `result_type` 里的 `G::node_type`。触发源包括：`seq`/`alt` 类体实例化（`slot<T, I>` 按值持有 `T` 从而连带实例化 `bound_rule`）、对绑定 AST 调 `is_container_v`/`map_children`/`expr_result`，以及**把含 `bound_rule` 的 `typelist` 或 `type_identity<bound_rule>` 作为函数实参按值传入**。安全的做法（当前实现严格遵守）是：类模板偏特化匹配（`node_value<seq<...>>`、`AllBranchesMatch<..., typelist<B...>, ...>`）与零值参 `consteval` 函数/静态 `run()`（AST 类型只放模板实参，按值函数实参只传 `box<V>`/`no_value` 或仅含 `RuleBinding`/规则 Tag 的 `typelist`）。`ExprRefs` 仍只在未绑定 AST（子节点是 `rule_ref` 而非 `bound_rule`，无 `result_type`）上用 `is_container_v` 收集引用，保持安全分工；`ListSize`/`list_size_v` 已删（直接用 `typelist::size`）。

#### 12.5.4 R2 编译规模注意点

R0 的 `InferenceData<G, RootTag, Ctx, Actions>` 是按**单次顶层查询根和输入 `Ctx`** 的可达规则集计算映射，证明了语义可行。编译器按模板特化参数缓存实例化：同一 TU 内对同一 `(G, RootTag, Ctx, Actions)` 的 `parse(ctx, a)` 与 `parsed.reduce(a)` 重复查询共享同一份 `InferenceData` 实例，不会每次从头重算；真正的重复计算来自**不同查询根 Tag 各自对重叠可达集各跑一遍不动点**（以及松弛中间不同 `Map` 产生的 `relax_pass`/`relax_tag` 函数特化）。R2 正式接入 typed 归约时必须做两件事控制大文法（如 yueshi 上百条规则）的实例化量：

- **按 `(G, Ctx, Actions)`（或静态规则计划实例）共享一张覆盖所需规则的类型映射**，不要在每个子规则的归约函数模板里各自以不同根从头求一次可达集合不动点。否则 `k` 个不同根查询各自重算重叠可达集，最坏接近 `O(k · N²)` 次候选计算。可以在 `rule_plan.h` 为每个计划保存一次共享映射类型，所有子规则只从这张映射表取 `R_child`（子规则内部查表走纯查表 `lookup_rule`，不展开其它规则 `body()`）。
- **控制嵌套模板深度与分轮工作**：`fixed_point_map` 已改为 `if constexpr (std::is_same_v<NextMap, Map>)` 提前收敛退出的 `consteval` 函数模板，不动点外层递归深度是实际收敛轮数 `d`（通常远小于 `N`，因为 `ReachableTags` 把 `Seen` 前插使 `tags` 大致依赖在前，非循环 DAG 常 1～2 轮收敛），最坏循环图至多 `N` 轮；`relax_pass` 单轮按 `Tags` 逐个串联（深度 `O(|U|)`）；`ReachableTags` 的 `next_frontier` 未预去重，重复 Tag 在后续轮弹出跳过，其链深上界是**累计入队的规则引用次数**（扇入密集的大图会大于 `N`）。对 `N` 接近上千且引用密集的超大规则集仍有接近 MSVC 默认模板深度（1024）的风险。必要时按强连通分量（SCC）做凝聚图拓扑归并对入队去重：只对每个循环 SCC 做不动点，SCC 之间是 DAG 无环传播，可同时缩短 `ReachableTags` 与不动点链并缩小单点规模。R2 接入 yueshi AST/bytecode 文法时应把“同一 `(G, Ctx, Actions)` 共享一次类型映射”和编译耗时列入验收。

### 12.6 验证记录

- **MSVC Release（平台：Windows x64，Visual Studio 18 Community，MSVC 19.51.36260 / toolset `14.51.36231`）**：
  - 配置命令：`cmake -S . -B build-r0-msvc -G "Visual Studio 18 2026" -A x64 -DCMAKE_CONFIGURATION_TYPES=Release`（保留默认 `PEGLIB_BUILD_YUESHI=ON`、测试开启）。复现 R0 定向验收只需构建下面 4 个目标并跑一个测试：
    ```powershell
    cmake --build build-r0-msvc --config Release --target peglib_recognition_table_test peglib_recognition_r0_probe_1 peglib_recognition_r0_probe_2 peglib_recognition_r0_probe_3
    ctest --test-dir build-r0-msvc -C Release -R '^peglib_recognition_table_test$' --output-on-failure
    ```
  - 定向构建 `peglib_recognition_table_test`（链接仓库 `/W4 /WX /utf-8 /bigobj` 严格测试选项）与 `peglib_recognition_r0_probe_1`、`_2`、`_3`（三个 OBJECT 目标均在默认 `ALL` 集合中，跨编译器持续校验 API 示例）通过。
  - `peglib_recognition_table_test` 独立可执行测试 **16 个 test case 全通过**（279 个断言），覆盖：checked 类型溢出与 28/16/12 B 布局、`grammar_rule_id` 与全局注册隔离、memo 冲突三元链/中头尾 unlink/去重/强异常 rehash 篡改检测、`SkipMode` 键区分、`evaluating` 重入与 LIFO 检查、终态不可覆盖、fail/abort 轻量缓存、跨 64 次扩容 `EntryRef` 与 body 稳定、memo 命中（最外层 match/fail 命中与嵌套命中）后的 `m_position`/`m_root` 约定、`Mark` 回溯后 memo/body 保留与命中不复制 body、非法 rewind 验证前不改状态、子规则失败根无部分根、Scope cut/reach/pred/attempt 隔离与规则 cut 边界（含 `ScopeStack` 显式边界参数与表/`RecognizerContext` 的 `cut_active()`/`cut_here()` 封装）、视图与游标栈操作及异常、`ParseResult` move-only/默认失败状态、typed 推导各正负案例、**declared 锚点不被 `Map` 透明候选遮蔽且与声明顺序/查询根无关**（回归）、**无 `element_type` 文法按真实输入 `Ctx` 推导 token 叶子与 `parse`/`ParseResult::reduce` 类型**（回归）、**`FixedValueActions`/`TypedRuleFor`/hook 检测的 `Actions` cvref 一致性**（回归）、reduce 值类别契约（move-only 按值、`T&&`、`const T&` 匹配而非 const 左值引用不匹配；`T&&` 与 `const T&` 并存选中 `T&&`）与 `reduce` 返回引用的 `remove_cvref` 结果类型、`commit`/`attempt` 包裹 `seq` 的位置参数透传与子规则返回 `std::tuple` 不拆参（回归）、固定 V 与 move-only hooks 检测、`ActionContext` 构造约束（`mark`/`input_size` 与复合 `slice` 要求）与无 `PEG_START` 文法的 `parse` 重载门控、`ActionContext`/`ArgRange` 行为及所有公开 `parse`/`reduce`/`recognize` 精确 `decltype` 与负向 concept。
  - 7 个新头文件每一个单独 `#include`（单头及与 `peglib.h` 组合两种）以 MSVC `/std:c++20 /EHsc /O2 /W4 /WX /utf-8`（不带 `/bigobj`）编译成 `.obj` 通过。
  - **评审修正后复验（同日，MSVC 19.51.36260）**：修正锚点被 `Map` 遮蔽/单调性破坏、叶子默认猜 `char` 而不用真实 `Ctx`、`TypedRuleFor`/`FixedValueActions` cvref 不一致三处推导缺陷，完成上述 C++20 推导重构，并修 `ScopeStack` `boundary` 默认值、`lookup_or_open` 命中 `m_position`/`m_root`、`checked_u32` 重复实现、`ActionContext` 构造约束与 `parse.h` 默认模板参数简化后：4 个 R0 目标 Release 重新构建通过，CTest `peglib_recognition_table_test` 通过（**16 用例 / 279 断言**）；7 个头文件单头与 `peglib.h` 组合共 14 个 TU 及 `test/tidy_check.cpp` 以 `/std:c++20 /EHsc /O2 /W4 /WX /utf-8`（不带 `/bigobj`）直接 `cl /c` 编译通过；`recognition_table_test.cpp` 另以 `/Od /D_DEBUG /W4 /WX` 编译通过；全部改动 `.h`/`.cpp` 通过 `clang-format 22.1.3 --style=file --dry-run -Werror` 与 `include/` ASCII 检查。另用 `git show HEAD:...` 提取修正前三头做负面对照编译，确认旧实现确实产出锚点父规则类型 `long long`（应 `int`）、token `parse` 捷径 `std::optional<char>`（应 `std::optional<int>`）与 `TypedRuleFor<..., FixedV&> == true`（应 `false`），证明新回归测试确实锁住这三处缺陷。本轮按任务要求未重跑 Clang/clang-tidy 与 GCC；下文 clang-tidy 22.1.3 的 0 诊断记录对应修正前 R0 初版，后续提交 CI 前仍须按 CI compile database 复跑 tidy。

#### 本地 R0 构建/测试依赖边界（为什么不全跑旧 ALL / 全部 CTest）

前期一次验证误在**新建空目录** `build-r0-msvc` 上执行不带 `--target` 的 `cmake --build`（默认构建 `ALL_BUILD` 全部 55 个编译目标），同时初版还曾把 `parse.h` 加进旧伞头 `peglib.h`。前者导致所有无关目标因“新构建目录第一次构建”而从头编译，后者额外把旧消费者耦合到了新头文件。后台全量构建在确认无关后即停止（无残留 `cl`/`MSBuild` 进程），纠正耦合后按精确构建图重新验证如下。

依据 CMake 已生成的 `ALL_BUILD.vcxproj`（精确 `ALL` 成员）、各 `.vcxproj` 的 `ClCompile` 源文件与 `ProjectReference` 目标依赖，计算每个目标**全部参与构建的源文件及其 `#include` 传递闭包**是否包含 7 个新 R0 头文件：

| 指标（默认配置：`PEGLIB_BUILD_TESTS=ON`、`PEGLIB_BUILD_YUESHI=ON`、bench/tidy OFF） | 耦合时（`peglib.h` 含 `parse.h`） | 解耦后（当前实现） |
|---|---:|---:|
| 默认 `ALL_BUILD` 中的编译目标总数 | 55 | 55 |
| A：目标自身源文件闭包含 R0 头 | 7（4 个 R0 + `direct_test`/`ast_undo_test`/`yueshi_direct_test`） | **4**（`peglib_recognition_table_test` + 3 个 R0 probe） |
| B：自身不含、仅因链接的 OBJECT 依赖含 R0 头 | 0 | **0** |
| C：整个构建闭包完全不含 R0 头 | 48 | **51**（占 51/55 = 92.7%） |
| 非 `ALL` 编译目标中含 R0 头（主要是 `EXCLUDE_FROM_ALL` 的 compile-fail 目标） | 25（仅因 `peglib.h` 间接拉入） | **0** |

解耦后 51 个完全不依赖 R0 头的 `ALL` 目标分三类：

- **18 个自身 TU 使用 `capture.h` 或 `direct.h`**：如 `peglib_test`（21 个 TU）、`peglib_yueshi_frontend`（8 个大型 Lua 语法 TU）、`yueshi_runtime_base`（23 个运行时 TU）、`yueshi_state`、`peglib_direct_test`、`peglib_ast_undo_test`、`peglib_yueshi_direct_test`、`peglib_yueshi_compat_test`、`peglib_yueshi_frontend_test` 和多个 yueshi bytecode/evaluator 测试。R0 对这些头一个字符都没改。
- **28 个使用其它 peglib 头但不碰 capture/direct**：如 `peglib_commit_test`、`peglib_json_test`、`peglib_lua_test`、`peglib_transaction_test`、`yueshi` CLI 和其余多数 Lua runtime/pattern/GC/VM 测试。
- **5 个自身源文件不直接包含 peglib 头**：`peglib_test_main`、`yueshi_test_main`、`yueshi_lua_bytecode_test`、`yueshi_lua_pattern_test`、`yueshic`（经项目链接关系构建也均不含 R0 头）。

当前 `ctest -N` 注册 **73 个唯一测试**（VS 工程文件内按配置分支重复书写，去重后为 73）：

- **1 个 R0 测试**：`peglib_recognition_table_test`。
- **72 个在 R0 不可能触达新代码的旧测试**：
  - 10 个旧 peglib 可执行测试（tree/capture/direct/commit/transaction/json/lua 等；R0 公开入口未定义函数体，这些二进制没有 R0 调用符号）；
  - 34 个 `yueshi_*` 词法/语法/语料/GC/VM/bytecode/协程测试（yueshi 的 AST/bytecode 接入排在 R2）；
  - 25 个 `peglib_compile_fail_*`（每个 CTest 现场调用 `cmake --build --target ...` 串行编译“必须编译失败”的旧文法，验证旧静态诊断文案；解耦后它们也不再包含 R0 头）；
  - 3 个构建元测试（`peglib_warnings_are_errors` 现场重编告警样例、`peglib_configure_is_clean` 另起 scratch 目录重新 configure、`peglib_as_subproject` 另配工程并编译消费者）。

阶段门禁约定（R0–R2 通用，除非改动共享旧头）：

- **本地 R0 只跑 4 个受影响构建目标 + 1 个 R0 CTest**。R1/R2 同理只跑各自新增的 recognizer/reduction 测试与编译探针目标（加 R0 单测做回归）。这完全覆盖 R0 所有可运行代码与所有目标 API 实例化；72 个旧测试在 R0 没有任何新代码路径可执行。
- **完整旧 `ALL` 与 73 项全量 CTest**在以下情形再跑：改动共享旧头（`grammar.h`、`context.h`、`expr.h`、`fold.h`、`capture.h`、`direct.h`、`core.h`）或 `peglib.h`，或进入 **R3** 迁移/删除旧执行器与公开入口的阶段。同时 CI 的 `ci.yml`（多编译器矩阵全量 build + ctest）和 `quality.yml` 每次推送都会跑全量兜底，本地 R0 缩减门禁不会降低远端回归保障。
- **实证增量检查（已在本机通过）**：先定向构建两个旧控制目标 `peglib_commit_test` 与 `peglib_direct_test`，再对 `recognition_table.h` 和 `semantic_reduce_typed.h` 做 `touch`（只改 mtime、不改内容）：
  - 重新 `cmake --build ... --target peglib_commit_test peglib_direct_test`：两个 `.cpp` 均未重编（输出无对应编译项），两个 exe 的 mtime **逐纳秒不变**；
  - 随后构建 R0 目标：`recognition_table_test.cpp` 与 `recognition_r0_probe.cpp` **均真实重编**、产物 mtime 前进（证明 touch 确实被依赖检查感知，对照实验有效）；
  - 运行上述两个旧控制测试 + R0 测试共 3 项 CTest：**3/3 通过，总耗时 0.37 秒**。这也证明移出 `parse.h` 后，连包含 `peglib.h` 的旧 `direct_test` 都不会因改 R0 头而重编。

- **格式与静态分析**：
  - 新增 `.h/.cpp` 均用 VS 自带 `clang-format 22.1.3` 按仓库 `.clang-format` 格式化。
  - 使用与 CI 同大版本的 **LLVM/clang-tidy 22.1.3** 对 `test/perf/recognition_r0_probe.cpp` 运行仓库根目录 `.clang-tidy` 全规则集（手写参数 `-std=c++20`，MSVC INCLUDE 环境，不依赖链接）：7 个新头文件与探针自身 **0 条诊断、`clang-diagnostic-error` 为 0**（Clang 前端同时验证了 concept 偏特化、`consteval` 类型推导，额外发现了 MSVC 放过的 `concept` 非末参数包写法并已修正）。
  - 在 `test/tidy_check.cpp` 显式包含 `parse.h` 后的完整上下文（`peglib.h` + `parse.h`）复跑 clang-tidy 22.1.3：新 R0 头文件诊断仍为 **0**；同一 `tidy_check.cpp` 用 MSVC `/W4 /WX`（不带 `/bigobj`）直接编译为 `.obj` **通过（exit 0）**。全文件本地手工参数的 clang-tidy 仍非零退出，原因均非 R0：手工 `-std=c++20`（非 CI compile database）下旧头有基线 `bugprone-branch-clone` 等告警，且 `direct.h:273`（HEAD `a155efd` 已存在，已用 `git show HEAD:` 核实）在 `direct_out_t` 前多写了一行 `template<class G, class Tag, class CtxT, DirectDemand Demand, bool Skip = true>`，Clang 在 `direct.h:276` 起报出 19 条连锁 `clang-diagnostic-error` 而 MSVC 接受。按“不顺手修无关问题”原则未改 `direct.h`，建议单独小提交删掉那一行多余模板头后按 CI 的 compile database 参数跑完整 `tidy_check`（由于旧 `peglib.h` 本来就包含 `direct.h`，这一问题在 R0 之前就存在于分支上）。

### 12.7 MSVC 编译规模基线（R0 起点）

测量脚本与探针：

```powershell
powershell -NoProfile -ExecutionPolicy Bypass `
  -File test/perf/recognition_r0_scale.ps1 -Samples 3 -OutDir build-recognition-r0-scale
```

- 探针文法：`test/perf/recognition_r0_probe.cpp`，文法 `Calc` 有 `number`、`factor`、`term`、`expr`（直接递归 + 经 `factor` 的多级互递归）、`list` 共 5 条规则，**没有 `ACT`、没有 `RULE(name, T)`、没有 grammar-wide NodeType**。
  - 模式 1（`typed`）：实例化 `AstActions`（返回 move-only `AstNode`）的 `parse` 捷径、表上 `.reduce`、`recognize`。
  - 模式 2（`value_type`）：实例化 move-only `SemValue` 的固定 V `BytecodeLikeActions`（实现 enter/reduce/custom/leaf/list/optional/chain 全部 hook 签名，类型检查触发）的捷径、表上 `.reduce`、`recognize`。
  - 模式 3（`all+reuse`）：同一 `ParseResult` 上的 `AstActions`、`IrActions`（返回不同 `IrNode`）和固定 V Actions **三个消费者**的 `.reduce`，加 `std::move(parsed)` 后取 `EntryRef`/视图以及三类 `parse` 捷径。
  - 辅助函数本体放进 `#if RECOGNITION_PROBE_MODE` 内，避免外部链接函数在非目标模式下仍被编译器发射进 `.obj`（早期未隔离函数体时三份 `.obj` 符号几乎相同的教训已排除）。
- 方法：`vswhere` 找最新带 MSVC x64 工具集的 VS，执行一次 `vcvars64.bat` 导出环境；每次样本直接启动 `cl.exe` 进程（`UseShellExecute=false`、`CreateNoWindow=true`，stdout/stderr 异步读取防死锁），**不计 vcvars 与 MSBuild 时间**。flags 为 `/nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8`，**故意不加 `/bigobj`**。编译耗时为该 `cl.exe` 进程墙钟时间（含进程创建）；峰值工作集为运行期 5 ms 轮询 `WorkingSet64` 最大值与退出前句柄可读的 `PeakWorkingSet64` 较大者（MSVC 14.51 在 `cl.exe` 进程内编译单 TU，不派生 `c1xx.exe`）；规模指标为生成的 `.obj` 字节数。
- **口径限制**：R0 的 `parse`/`reduce`/`seal` 只有声明没有定义，本表测量的是**头文件解析 + C++20 约束/不动点类型推导 + 调用点与返回对象（如 `std::optional<move-only>`）封装代码**的编译成本与目标文件规模，不是 R1 识别器函数体或 R2 递归归约函数体的最终代码生成规模；R1/R2 必须用同一脚本/文法重新测量并对比。

评审修正（含 `Ctx` 进推导、`ParseResult` 第三模板参数与 `consteval` 不动点重构）后重新实测 3 个样本（2026-12-24，`cl.exe` FileVersion `19.51.36260.0`）：

| 模式 | 3 次编译耗时（ms） | 耗时 min–max（ms） | 峰值 WS 字节范围 | 峰值 WS（MiB，约） | `.obj` 字节 |
|---|---|---|---|---|---:|
| 1 `typed` | 1248 / 1245 / 1232 | 1232–1248 | 167,493,632–168,480,768 | 159.8–160.7 | **35,112** |
| 2 `value_type` | 1220 / 1176 / 1241 | 1176–1241 | 166,252,544–167,301,120 | 158.6–159.6 | **35,046** |
| 3 `all+reuse` | 1265 / 1249 / 1237 | 1237–1265 | 169,238,528–170,299,392 | 161.4–162.4 | **48,778** |

观察（仅作后续阶段对照，不设性能硬门）：

- 固定 V 与 typed 单模式耗时接近（最小值差约 56 ms，区间重叠），与修正前 R0 初版基线（min 约 1,175–1,204 ms、约 160 MiB、`.obj` 34.9/34.9/48.3 KB）相比耗时与峰值内存基本持平，说明 C++20 偏特化 + `consteval` 重构没有带来编译规模回退；无 C1202/模板深度问题，也无需 `/bigobj`。
- 三消费者+全组合 `.obj`（48,778 B）比单模式（约 35.0–35.1 KB）大约 **+39%**，但比两份独立模式 `.obj` 直接相加（70,158 B）少约 **30.5%**，符合“公共 `ParseResult`/表声明与调用胶水在 TU 内合并”的预期。峰值内存模式间差异在 1% 左右。
- 头文件行数已在上表列出；后续 R1/R2 每阶段用同一探针重跑本脚本，观察识别函数体实例化一次与多个 Actions 各自归约实例化的真实增量，再决定共享计划拆分粒度。
