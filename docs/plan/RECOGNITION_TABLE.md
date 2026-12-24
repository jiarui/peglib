# RecognitionTable：统一识别、packrat 与 SemanticActions

状态：设计评审稿，分支 `perf/recognition-table`；尚未实现。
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

`ParseResult<G, Tag>` 拥有 seal 后的 RecognitionTable 与根 EntryRef，并提供：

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

1. **R0：API 与表骨架**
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
