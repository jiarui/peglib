# RecognitionTable：以 Entry 表为核心的新解析架构

> **计划状态说明（R3 收尾时补注，以下正文保持原文不变）**
>
> 本文件是 RecognitionTable 的 **R0–R5 总计划**。其中：
>
> - **已实施完成**：§9 第 1–4 项（R0 `2b8cb68`、R1 `a5b783d`、R2 `0e0dd18`/`f4145f5`、R3 `845028f`/`8dcc97f`）。现行硬契约已并入 [`docs/DESIGN.md`](../DESIGN.md)，R0–R3 过程浓缩见 [`docs/archive/recognition-table-r0-r3-log.md`](../archive/recognition-table-r0-r3-log.md)。
> - **尚未实施**：§9 第 5 项 **R4（重新建立 benchmark）** 与第 6 项 **R5（依据新基线优化）**，以及 §1、§5、§6、§7 中明确留待“重构后 benchmark / 新基线 / 新 benchmark 峰值数据”再决定的候选项（物理压缩/24 B header 比较、无 memo 或静态省略 memo、Drop/Eager、容量上限驱逐与摊销分块 mark/sweep 的取舍等）。这些事项的当前汇总索引见根 [`TODO.md`](../../TODO.md) 的 Open 列表。
>
> 阅读正文时注意历史语境：Context / Key changes / Verification / Assumptions 中的“本轮只落设计文档”“本轮不修改 `include/`、`yueshi/` 或 `test/`”仅是**最初规划回合**的范围约束；正文中引用的 `RECOGNITION_TABLE.md` 是当时的合并设计文档，已在 R3 收尾退休——现行规范见 [`docs/DESIGN.md`](../DESIGN.md)，原文保存在 git 提交 `8dcc97f` 中；`ACT`、`direct`、旧 `parse_*` 等对比对象均已删除，只作历史参照。相对 pre-R3 的接口迁移见 [`CHANGELOG.md`](../../CHANGELOG.md)。

## Context

新分支的目标不是再增加一套长期并存的执行器，而是验证并最终迁移到：

```text
RULE 只负责识别
→ RecognitionTable 保存 RecognitionEntry
→ packrat 与 cut 直接操作表中的 entry
→ SemanticActions 在识别后消费表，生成值、AST 或 bytecode
→ 一个 G::parse API 替代旧公开执行器
```

当前 capture/direct 只作为实验期参照。新架构允许非向后兼容迁移，最终删除 ACT 宏、旧 `parse_*` 公开入口及失去依赖的内部组件。本轮只落设计文档，不修改解析器源码。

## Approach

新增 `docs/plan/RECOGNITION_TABLE.md`，更新 `docs/plan/README.md`。设计以 RecognitionTable 为唯一核心，不把 EntryStore、MemoValue、session 等并列成新的复杂协议。

### 1. 性能认识与验收时机

该架构不保证所有负载都快于现有实现。相对 capture，它仍需要识别记录和后置归约；相对 direct，写表、memo 查询和最终归约是额外工作。默认 packrat 提供固定文法下的线性识别上界，但在无重访输入上可能增加常数与内存。

因此重构阶段不设“每一步必须跑赢 capture/direct”的硬性能门。先完成正确性、能力覆盖、内存安全、API 与代码规模迁移；之后重新建立 benchmark，测量识别、memo、表发布、Actions、AST/bytecode、实时/retained 内存和编译成本，再设优化目标。旧数据只作历史参照。

### 2. 目标公开 API：一个 `parse` 族

```cpp
// 识别并发布最终接受路径的 RecognitionTable，不执行 Actions。
auto parsed = G::parse(ctx);
auto parsed_at_rule = G::parse(G::rule, ctx);

if (parsed) {
    auto ast = parsed.reduce(ast_actions);
    auto ir  = parsed.reduce(ir_actions);
}

// 常用捷径：识别 + 直接归约，不复制/发布一份长期表。
auto value = G::parse(ctx, actions);
auto value_at_rule = G::parse(G::rule, ctx, actions);

// 只验证；保留 memo 识别答案，但 Drop 语义 entry 输出。
bool ok = G::recognize(ctx);
```

`ParseResult<G, Tag>` 拥有 seal 后的 RecognitionTable 和根 EntryRef。EntryView/EntryCursor/EntryRange 是只读非 owning view；EntryRef 使用稳定下标，移动 ParseResult 不失效。Context 拥有输入、位置和诊断，语义输出由 Actions/调用方拥有。

最终不再保留 `parse_table`、`parse_with`、`parse_ast_*`、`parse_direct`、`parse_semantic_capture` 等公开变体。RecognitionTable 是语义识别 IR；若需要无损 CST，应实现明确的完整记录模式，而不是保留另一套 TreeNode 执行器。

### 3. SemanticActions：脱离 grammar 类，取消 `ACT(name)`

目标写法（typed Actions 单入口 `reducer(Tag{})` 定稿，替代早期草稿的 `actions.reduce(Tag{}, ...)`）：

```cpp
struct CalcActions {
    struct NumberReducer {
        long long operator()(peg::Span, std::vector<char> digits);
    };
    struct ExprReducer {
        long long operator()(peg::Span, long long first, CalcRest rest);
    };

    NumberReducer reducer(Calc::number_tag) { return {}; }
    ExprReducer reducer(Calc::expr_tag) { return {}; }
    // 也可写单个 template<class Tag> auto reducer(Tag) + if constexpr
    // 返回显式 -> R 的 lambda；未匹配 Tag 返回 void 即表示该规则无 Reducer。
};

CalcActions actions;
auto value = Calc::parse(ctx, actions);
```

typed Actions 的唯一归约调用形式是 `actions.reducer(Tag{})(peg::Span, body args...)`；公开入口 `G::parse(ctx, actions)` 与 `parsed.reduce(actions)` 不变。这样把“按 Tag 选择归约器”和“按 `Args...` 选择分支重载”拆成两步，使结果类型查询只依赖 `Tag`、不再依赖完整 `Args...`：规则结果类型种子优先取 `Reducer::result_type`（允许模板、重载和 `auto` 返回的 `operator()`），否则取唯一非模板**显式返回类型** `operator()` 的返回类型。这统一了类型声明入口并消除了单签名 Reducer 的类型重复（多重载 `operator()` 若需提前播种仍写局部 `using result_type = R;`，未播种的规则照常走单调松弛）。不提供 `reducer`（或 selector 对该 Tag 返回 `void`）的规则走按分支单参/零参透明回退；无独立种子的纯透明递归环可用 `peg::ResultOnlyReducer<R>`（只提供类型种子、不调用 `operator()`）或 `RULE(name, T)` 承接。

RULE 保留识别表达式；可选 `RULE(name, T)` 局部结果类型锚点只用于异构 typed Actions 的递归类型推导与参数检查（优先级高于 Reducer 静态种子），不影响识别或 memo key。`PEG_GRAMMAR` 不再用 grammar-wide NodeType 给所有规则指定默认 AST 类型。不恢复 `ACT` 宏，核心也不再提供 `Actions::result_type<Tag>` 提示（首轮 R2 的临时提示已移除）。种子提取的 `auto` 硬约束、整图验证边界与运行时 selector 语义详见 `RECOGNITION_TABLE.md` §8.2 与第 15 节。

高级固定 value_type Actions 使用同一入口：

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

leaf/list/optional/chain hooks 是可选静态能力，无规则热路径 virtual。bytecode 所需 pre-order enter、post-order reduce、自定义列表/规则和 chain 顺序均为正式契约。Actions 只在最终接受路径执行，子项从左到右，异常原样传播，识别失败不构造语义输出。

### 4. RecognitionTable 是唯一核心所有者

不再设计包含多个并列 store 的 RecognitionSession。识别器只持有：

```cpp
struct RecognizerContext {
    InputContext* input;
    RecognitionTable* table;
};
```

所有识别产物、memo 状态与回溯控制都属于 RecognitionTable：

```cpp
class RecognitionTable {
public:
    struct Mark {
        std::size_t input_position;
        std::uint32_t scratch_size;
        std::uint32_t scope_depth;
    };

    EntryRef find_or_open(RuleId, SkipMode, std::size_t position);
    EntryRef succeed(EntryRef, std::size_t end);
    EntryRef fail(EntryRef, MatchStatus);
    Mark mark() const noexcept;
    void rewind(Mark);
    void cut();
    void iteration_matched(std::size_t end);
    RecognitionTable seal(EntryRef root) &&;

private:
    EntryStorage entries_;       // RecognitionEntry：规则答案 + memo 项
    BodyStorage body_;           // 各 entry 的已接受 BodyItem 范围
    MemoBuckets memo_buckets_;   // 只保存 EntryRef，不复制答案
    ScratchStack scratch_;       // 活动规则直接子项，O(开放规则深度/参数)
    ScopeStack scopes_;          // alt/rep/predicate/commit，O(作用域深度)
    AuxiliaryData auxiliary_;    // 可选诊断、宽偏移等冷数据
    EntryRef root_;
};
```

这些成员是一个表的内部实现，不是调用方需要组装的策略。BodyStorage 与 EntryStorage 采用不同物理数组是为了对齐、遍历和空间效率；强行把固定 header、变长 body、临时 scope 全塞进同一种 slot 会增加浪费和指针追逐，不代表更好的“单表”设计。

### 5. RecognitionEntry 同时是语义 entry 与 memo 答案

逻辑布局：

```cpp
struct RecognitionEntry {
    Offset source_begin;       // memo key 的 position
    Offset source_end;         // Match 的输入终点；其他状态按契约解释
    ItemIndex body_begin;      // Match 的 body；Fail 可复用为诊断侧表索引
    std::uint32_t body_count;
    EntryRef memo_next;        // 哈希冲突链；nil 表示无
    RuleId rule;               // grammar-local
    EntryFlags flags;          // evaluating/match/fail/abort、skip、memo_linked 等
};
```

因此 MemoKey 已存在于 entry 的 `(rule, source_begin, skip)` 中，MemoValue 也已存在于 `(flags, source_end, body range, auxiliary)` 中。MemoBuckets 只做：

```text
(rule, position, skip) → EntryRef
```

不再另设一份 MemoValue 复制 status/end/output。memo 命中由 bucket 找到 RecognitionEntry，直接恢复 `source_end`、重放其诊断扩展并返回同一个 EntryRef。成功 entry 的 body 不复制，失败 entry 的 body_count 为 0。

`evaluating` entry 在规则开始时插入，供重入检测和后续 LR seed/grow 使用；成功/失败原地发布不可变答案。正在求值的工作诊断仍留在活动规则帧，发布后才成为 entry 的不可变摘要。

公开 Actions 只看待匹配成功的 RULE entry。body 内子规则 EntryRef、值叶 span、choice winner、repetition/optional count 使用紧凑 BodyItem；void/sequence/predicate 不记录。Choice/repetition 是 body 控制项，不暴露成 AST 式节点。

RuleId 是 checked grammar-local 整数，不复用进程全局注册顺序相关的 `rule_number()`。首版可选 24 B header 与 checked 32 位位置/下标；超限使用宽布局或明确拒绝，绝不截断。物理压缩在重构后 benchmark 中再比较，首版不承诺跨版本二进制序列化。

### 6. 表上的 packrat、回溯与 cut 算法

规则识别：

```text
find_or_open(rule, skip, pos)
  ├─ memo done 命中：返回已有 EntryRef
  └─ miss：追加 evaluating RecognitionEntry 并链接到 memo bucket

规则体执行：
  子规则成功 → 当前 scratch frame 追加子 EntryRef
  值叶/控制  → 追加必要 BodyItem
  分支失败   → rewind：恢复输入、scratch 和 scope；不覆盖已发布 entry

succeed(entry, end)
  → 将当前 scratch frame 的 BodyItem 复制到 BodyStorage
  → 更新同一 RecognitionEntry 为 match
  → scratch 回到父 frame
  → 返回同一 EntryRef

fail(entry, status)
  → 更新同一 RecognitionEntry 为 fail/abort
  → scratch 回到父 frame
```

ScratchStack 是全局可复用数组，通过 mark 嵌套；没有逐规则 vector。它只保存尚未形成 entry 的直接 body 项，不能删除，否则 RULE 成功时需要重新遍历子树才能构造 body。

packrat 默认开启。无 memo 对照或静态省略 memo 是重构后的优化；核心 EntryRef 与回溯语义从一开始就与 memo 兼容，避免后补时重写。

回溯不通过 EntryStorage.resize 删除 memo 可能引用的 entry。`Mark` 只有输入位置、scratch 大小和 scope 深度，因而很小；rewind 恢复活动状态，完成 entry 是否仍有效由 memo/floor 决定。

cut/commit 是 RecognitionTable 操作：

- 更新 ScopeStack 的 reach/floor 和 cut 标志；
- 删除不再可达的 memo bucket 链接，并将对应 entry 标为不再 memo-pinned；
- 保护 evaluating entry、LR seed、活动 scratch 可达 entry 和已接受根；
- repetition 接受一轮时推进 floor，但不能删除父 Actions 仍需的 body；
- cut 不执行 Actions，也不意味着整个根解析不会失败。

首版不在每次 cut 做全表扫描或逐 entry refcount。被解除 memo pin 的 entry 可在 seal 时统一回收；若需要识别期降低峰值，采用摊销的分块 mark/sweep：根来自活动 scratch、evaluating/LR 帧和仍有效 memo entry，只有整个块无存活对象时释放。是否启用分块 GC 由新 benchmark 的峰值数据决定。容量上限驱逐仍可重访答案时，必须明确放弃严格线性保证。

### 7. 表发布与归约，区分临时表和最终表

识别成功后：

- `G::parse(ctx, actions)`：直接从根 EntryRef 归约，然后析构整个 RecognitionTable；不做表复制。
- `G::parse(ctx)`：`seal(root)` 从根沿 BodyItem 做可达性遍历，生成只含最终接受路径的不可变 RecognitionTable，释放 memo buckets、scratch、scopes 和不可达投机 entry。由于 body 只由 `succeed` 在子规则完成后追加且终态不可变，引用图天然是 DAG（无环）；实现采用线性三段非递归算法（标记可达 → 按老下标顺序分配密集新下标并精确 `reserve` → 顺序拷贝并重映射 child 下标），共享子树只拷一份，无需 GC 式 `visiting/done` 状态机。
- `G::recognize(ctx)`：Drop 输出；memo 只保存识别状态和终点，成功规则无需发布 BodyItem/语义 entry，失败答案仍可轻量缓存。

seal 后 ParseResult 不保留 MemoBuckets，因此调用方长期持有的是紧凑 RecognitionTable，不是 packrat 工作区。显式 `parse(ctx)` 始终保留一个根 entry，即使该规则在普通静态计划中本可透明省略。

typed Actions 按静态 expression type 构造异构参数，固定参数不装箱、不建立逐规则临时 vector；列表按 count reserve。固定 value_type Actions 使用可复用 ReductionArena<V>：

```text
enter → value stack mark → 从左到右归约子项并压栈
→ reduce(EntryView, 连续 ArgRange<V>)
→ 弹出并析构参数 → 压入父结果
```

ArgRange 仅在当前 hook 内有效。自定义规则通过同一 EntryCursor 继续归约，异常按逆序清理已构造 V。seal 后的表可被多个 Actions 顺序复用，每个引用位置独立执行其语义归约，不错误共享某个 backend 的输出。

### 8. 静态计划与头文件规模

识别复用现有 StaticInfo/FIRST、ChoicePlan、公共前缀、SeparatedList、RuleLoop、RegularScan、chain、cut-free 与诊断分析；正式替换前将共享计划抽离 capture，不让新核心依赖旧执行器。

目标文件边界：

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

每个新头文件目标约 300–600 行，超过约 800 行需继续按表达式族或冷/热路径拆分并评审。RecognitionTable/MemoBuckets 尽量使用非模板实现；识别只实例化一次，多个 Actions 只实例化 reduction。R0 起记录 MSVC 编译时间、峰值内存和二进制规模。

### 9. 实施与重构后 benchmark

1. **R0：API 与表骨架**。编译无 ACT 的 typed/固定 V Actions、显式表复用示例；实现 Entry/BodyItem、RecognitionTable Mark 与 MemoBuckets 的基础不变量。只验接口和编译规模。
2. **R1：默认 packrat 识别核心**。非 LR、无 skipper/recovery、`diag_none`；验证成功/失败/Abort、memo 命中与重入、scratch rewind、cut/floor、move-only、列表、chain、消费位置和内存安全。
3. **R2：Actions 与表发布**。实现 typed/ReductionArena 归约和 seal；接入 yueshi AST/bytecode，同表多消费者；验证 enter/reduce/custom/chain、异常和输出指纹。
4. **R3：能力迁移与旧实现删除**。覆盖 full/single、skipper/recovery/LR 或明确决定能力边界；迁移测试与公开调用，删除 ACT 宏、旧 `parse_*` 和无依赖组件。验收依据正确性，不是跑赢旧执行器。
5. **R4：重新建立 benchmark**。以新公开 API 为对象，提供 quick/full，分解识别、memo hit/miss、entry/body 写入、seal、Actions、AST/bytecode；覆盖成功/失败、重访/病态回溯、实时与 retained 内存、编译规模。先记录新基线，再设目标。
6. **R5：依据新基线优化**。评估 MemoBuckets 布局、静态省略 memo、无 memo 对照、Drop/Eager、Entry 压缩和摊销块回收；每项再独立做配对验收。

## Key changes（本轮实际文件改动）

- 新增 `docs/plan/RECOGNITION_TABLE.md`：写入上述 parse/Actions API、以 RecognitionEntry 为中心的 RecognitionTable、表内 packrat/cut 算法、seal/reduction、头文件预算和 R0–R5。
- 更新 `docs/plan/README.md`：链接新设计，标明其目标是用一个 parse 族替代旧执行器。
- 本轮不修改 `include/`、`yueshi/` 或 `test/`。

## Verification

- 对照 `grammar.h`、`semantic_fold.h`、`capture_fold.h`、`direct.h`、`context.h` 和 `bytecode_backend.h` 复核现有行为与依赖。
- 检查 RecognitionEntry 本身完整承载 memo key/answer，MemoBuckets 不重复保存答案。
- 检查 rewind 不覆盖 memo 引用，cut 保护活动/接受 entry，seal 后无 memo 工作区 retained。
- 检查 ScratchStack/ScopeStack 仅作 O(深度) 辅助，而不是另一套语义输出图。
- 检查无 ACT 示例可表达 typed、固定 V、pre/post-order、自定义遍历与 move-only。
- `git diff --check`，最终 diff 只含设计文档与索引。

## Assumptions

- 默认 packrat 是核心识别算法，不是后补插件；无 memo/静态省略 memo 留待新基线决定。
- RecognitionTable 是核心所有者；辅助数组的存在不改变“entry 同时是识别产物和 memo 项”的模型。
- 默认 Actions 在最终接受路径执行；direct 的局部副作用语义不是新 API 默认。
- 新架构最终允许非向后兼容迁移，旧实现只作实验期参照。
- 首轮实现以 MSVC 为验收平台，重构完成后再建立性能目标。
