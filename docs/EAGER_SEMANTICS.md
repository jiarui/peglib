# 即时语义值与延迟副作用：设计及可行性研究

状态：设计提案，未实施（历史档案）。本文以 `eb2dade` 的代码和测量为基线，原文保留作研究记录；文中所述 tree、capture、`ACT`、事件与 `parse_direct` 执行模型已在 R3 删除，现行识别+后置归约架构见 [DESIGN.md](DESIGN.md) 与 [plan/RECOGNITION_TABLE.md](plan/RECOGNITION_TABLE.md) 第 16 节。

## 1. 摘要

目标是在保留现有 PEG RULE 和类型化 ACT 的前提下，让符合条件的规则在识别期间直接构造语义值：

```text
当前：识别 → SemanticEvent[] → 游标 fold → ACT → AST
候选：识别 → 类型化子值 → ACT/BUILD → AST
```

候选路径可以删除规则、选择和重复事件，以及对应的第二次事件遍历。它不能删除 AST 分配、列表构造和 ACT 本身的实际工作，并会新增投机值析构、输出回滚和异常传输成本。

研究结论如下：

1. **语义上可行，工程上属于高风险、高收益实验。** 首版必须限制在非 LR、cut-free、无 skipper/recovery、只读连续输入、整个可达图都支持即时值的入口。
2. **pure 标记本身不够。** 必须同时提供输出事务、随分支保存的延迟异常，以及公共前缀的延迟 ACT；否则分别破坏输出所有权、异常语义和 move-only 值。
3. **识别计划必须保持一致。** ChoicePlan、公共前缀、operator chain、SeparatedListPlan、RuleLoopPlan 和 RegularScanPlan 都要有即时值版本。用一个退回线性试探的原型对比当前优化后的 capture，无法判断语义融合本身的收益。
4. **先小型差分原型，再 Lua parser，最后 lexer。** 首版增加显式实验入口，现有 parse_ast_capture 保持为语义参照。没有稳定端到端收益就停止，不扩大到 LR。
5. **16 字节热事件是独立的低风险内存方向。** 当前事件同时保留两个 64 位位置、运行时 kind 和恒零 flags；fold 已按静态类型分派，release 热路径可以研究 checked 32 位位置加静态 kind/flags 移除。它与即时值共享同一份事件基线，但应分开测量。

推荐顺序：

```text
补齐 fold/ACT/事件成本分解
  → 16 字节事件及内存对照
  → 小型即时值执行器与异常/回滚差分
  → yueshi AST 输出事务
  → Lua parser 全计划垂直切片
  → 依据结果决定 lexer 即时 Token
```

严格同 Token、同 AST 的手写 Lua 前端仍是最终性能判据。最新 single corpus full 为 27.555 ms，已进入原 25–30 ms 工程区间；是否值得把即时值推进为主路径，应由严格参照、稳定配对收益和内存共同决定。

## 2. 历史与当前实现

### 2.1 SemanticAction 的历史

最早的 untyped `SemanticAction` 在识别期执行，并把值写入 `node->value`。它会对后来被回溯的匹配执行，因此后来改为解析后的 `on_match`。现在 ACT 所继承的 typed semantic action 从一开始就是两阶段模型：

1. 识别建立结构和位置。
2. fold 最终接受结构，自底向上构造值并调用 ACT。

该模型保证最终路径动作、post-order 和 move-only 值所有权。本文研究的是有选择地恢复“识别时构造值”，不是恢复 `std::function + ParseTreeNode` 的值通道。

### 2.2 当前 sparse capture

非 LR 入口使用 `EventLog<SemanticEvent>`。一条事件当前为 32 字节：

```cpp
struct SemanticEvent {
    std::size_t source_start;
    std::size_t source_end;
    std::uint32_t kind;
    std::uint32_t flags;       // 当前为 0
    std::uint32_t subtree_end;
    std::uint32_t auxiliary;   // winner 或 repetition count
};
```

规则事件在 body 之前写入，成功时回填 span 和 `subtree_end`；alternation 回填 winner；repetition 回填 count。失败通过截断日志回滚。fold 按表达式静态类型读取，只有链等专用计划需要在 release 中读取额外边界。

当前 ACT 只在识别成功后运行，入口是 `parse_ast_capture`；yueshi 第一遍使用 diag_none，失败或未到 EOS 时以 fresh Context 重算请求的 full/single 诊断。消费式 fold 也发生在识别成功之后。

### 2.3 成本与可消除部分

D4b 插桩记录的一次 corpus parser 为：

| 项目 | 数量 |
|---|---:|
| 最终事件 | 428,649 |
| 写入事件 | 500,089 |
| 回滚事件 | 71,440 |
| 带 ACT 的规则事件 | 203,384 |
| 值叶子事件 | 8,983 |
| alternation winner 事件 | 93,533 |
| repetition count 事件 | 122,749 |
| 事件存储分配 | 13,936,248 字节 |
| 事件存储峰值 | 1,197,720 字节 |
| 最终 AST 节点 | 85,753 |

词法另有 280,417 条最终事件、9,134,080 字节事件存储分配和 770,800 字节峰值。最新列表优化后的配对 phases 中，`ast_event_fold` 为 10.107 ms；静态循环阶段的 none 语法识别为 7.263 ms。这些数字来自不同测量区，不能拼成一次 full。

即时值主要消除：

- 规则事件的 open/close、winner/count 回填及事件游标读取；
- 非专用计划中用于恢复 fold 形状的边界；
- 一部分中间值移动和 Token 重复读取。

以下工作仍然存在：

- `make_ast`、AST payload 构造和 vector 分配；
- ACT 的运算、字符串/文本视图处理；
- operator chain 的 first/rest 参数，除非另行修改动作形状；
- PEG 识别、FIRST 探测、matcher/predicate 和诊断。

所以 10.107 ms 不是可以全部删除的时间。投机分支还可能新增 AST 构造与析构，实际收益必须测量。

## 3. 必须保持的语义

### 3.1 识别

- Match、普通 Fail、Abort、cut/commit/attempt 的结果与消费位置不变。
- 有序选择、最长匹配、公共前缀和 operator chain 的胜出分支不变。
- matcher/predicate 调用次数及其对 Context 的识别期观察不变。
- full/single 的最远失败位置、期望集合、quiet 和诊断顺序不变。
- 整体失败和未到 EOS 的处理不变。

### 3.2 语义值

- 普通 ACT 的外部可见效果只发生在最终接受路径。
- 最终接受路径的 ACT 顺序仍为 post-order，sequence 从左到右。
- move-only 值可以组合，不要求默认构造，不因公共前缀而复制。
- 最终 AST、Token、列表形状、span、所有权和返回对象生命周期一致。
- 识别失败不移动消费式输入，不留下语义输出或恢复诊断。
- 用户语义异常在最终接受路径按原顺序离开入口；被放弃分支的异常不影响结果。
- 异常离开前释放临时值、恢复输出事务并清理 Context 内部帧。

“纯构造在放弃分支运行过”本身不作为可观察行为；日志、全局状态、外部计数器和用户可见错误仍必须遵守上述约束。

## 4. 能力契约

### 4.1 动作声明

首版保留 ACT 签名，在 ACT 后增加显式能力声明。名称可在实现时按宏风格调整，语义固定为：

```cpp
ACT(rule) = [](auto& ctx, peg::Span sp, A a, B b) -> R {
    return make_r(ctx, sp, std::move(a), std::move(b));
};
PEG_PURE(rule);
```

`PEG_PURE` 承诺：

1. 结果只由 Span、类型化子值和只读输入决定。
2. 不写日志、全局状态或任意外部对象。
3. 对 Context 输出的修改仅通过已登记的 `SemanticTransaction` 覆盖；析构和回滚后无外部可见残留。
4. 不读取或依赖此前 ACT 的投机执行次数。
5. 不启用 consuming fold，不移动输入元素。
6. 可以抛出异常，但异常必须能够由 `std::exception_ptr` 保存并延迟到最终接受路径重抛。

未声明的 ACT 继续使用当前事件 fold。首版不做 lambda 代码自动 purity 推断。

pure 在这里是“可回滚边界内的可推测构造”，不是数学意义上禁止一切内存分配。yueshi 的 `AstDocument::make` 可以进入该能力，前提是 document 提供完整事务；直接修改 ParserUser 中其他字段的动作不能进入。

### 4.2 输出事务

逻辑接口：

```cpp
template<class Ctx>
struct SemanticTransaction {
    using Mark = /* EmptyMark 或实现定义 */;
    static Mark mark(Ctx&) noexcept;
    static void rewind(Ctx&, Mark) noexcept; // 值析构之后调用
};
```

要求：

- 无输出修改的 Context 使用 EmptyMark，编译期消除所有事务操作。
- Mark 可复制、足够小；正常成功路径 commit 不做事。
- rewind 不抛异常，并释放该点之后的全部事务输出。
- 同一 Context 的嵌套 Mark 严格 LIFO。
- 所有允许修改的输出都由同一个事务覆盖，不能只回滚 AST 节点而遗漏文本、侧表或所有权记录。

事务只处理输出。输入位置、诊断、cut 栈和识别期 matcher 状态仍由原识别协议处理。

### 4.3 首版入口能力

`eager_compatible_v<G, Tag, Ctx>` 沿 start 的可达规则图求值，首版要求：

| 能力 | 首版要求 |
|---|---|
| 左递归 | 不可达；存在时整个入口回退 capture |
| cut/commit/attempt | 不可达，复用 cut-free 分析 |
| skipper / recovery | 不支持，回退 |
| 输入 | 连续、只读；不启用 ConsumingFold |
| 值叶子 | 已证明的只读内建 fold；未知自定义 fold 回退 |
| ACT | 全部显式 pure，且 Context 事务覆盖其输出 |
| matcher / 自定义叶子 | 未证明能力时保守回退 |
| 诊断 | 首个垂直切片仅 diag_none；full/single 使用现有 capture 或重算 |
| 执行计划 | 当前入口实际命中的计划均有即时值版本 |

首版按整个可达图选择，不提供 eager/event 混合边界。这样可以避免在边界引入类型擦除 value slot。后续若确需混合，事件只保存类型化 slot 索引，slot 的所有权和析构由具体表达式计划管理。

### 4.4 显式入口

增加独立实验入口和 yueshi 模式：

```cpp
G::parse_ast_eager(rule, ctx);
ParserMode::eager;
```

不满足能力时优先在入口选择现有 capture；开发构建可增加 static_assert 模式，用来发现意外回退。默认 tree/capture 入口暂不改变。只有完整语义、诊断、性能和内存验收后，才讨论把 compile_source 的 capture 默认迁移到 eager。

## 5. 类型化执行模型

### 5.1 逻辑结果

```cpp
struct EvalStatus {
    bool success;
    bool aborted;
    std::uint32_t deferred_error; // 0 表示无异常，否则为错误日志下标 + 1
};

template<class T>
struct EvalResult {
    EvalStatus status;
    std::optional<T> value;
};
```

void 表达式不携带 value。识别成功和语义值是否存在是两种状态：动作异常被延迟时，识别仍成功，value 为空，`deferred_error` 非零。

这是逻辑模型。物理实现需要比较三种 ABI：

1. `EvalResult<T>` 返回值；
2. `CaptureResult + std::optional<T>& out`；
3. 类型化 continuation，值留在调用栈，状态单独返回。

选择标准是 MSVC x64 的实际内联、栈槽和移动次数。不能为了接口直观默认引入大对象返回，也不能要求 T 默认构造。move-only 值从子结果到 ACT 的参数移动次数必须与现有 continuation fold 一样受控。

### 5.2 表达式行为

| 表达式 | 即时值行为 |
|---|---|
| void 叶子 | 原识别，不产生值 |
| 只读值叶子 | 识别成功后直接调用已证明的 fold |
| sequence | 从左到右求值；产生值的子项留在局部量；全部成功后交给父规则 |
| alternation | 每个分支带输入、输出和异常日志 Mark；胜出分支直接转发值，不写 winner |
| `*` / `+` / `n*` | 直接 push 到结果 vector；每轮可回滚；不写 repetition count |
| `-e` | 无值则 nullopt，有值则直接移动子结果 |
| 透明规则 | 直接转发 body 值；void body 在成功时构造 Result{} |
| 带 ACT 规则 | body 全部成功后以完整 rule span 调用 ACT |
| predicate | 以 Suppress 模式识别，不 fold 叶子、不调用 ACT、不构造输出 |
| commit / attempt | 首版回退；以后作为值透明包装处理 |
| LR | 首版回退；seed/grow 值替换另行设计 |

失败时先析构局部语义值，再恢复输出 Mark。RAII guard 的声明顺序必须保证这一点，不能先析构 arena payload，再让持有其句柄的复杂值析构。

### 5.3 规则求值

逻辑流程：

```text
rule entry:
    保存输入位置、输出 Mark、异常日志 Mark
    求值 body

body 普通失败：
    恢复输入
    析构局部值并恢复输出/异常 Mark
    返回原 Fail/Abort

body 成功且已有延迟异常：
    跳过本规则 ACT
    保留识别结束位置
    向上传播异常编号

body 成功且无异常：
    以 rule span 和 body 值调用 ACT
    ACT 成功：返回 Result
    ACT 抛出：记录异常，识别仍按成功处理；本规则无结果值

入口最终结果：
    整体识别失败：丢弃全部分支异常，不执行最终 ACT，返回 nullopt
    整体成功且有延迟异常：恢复入口输出，rethrow_exception
    整体成功且无异常：返回 Result
```

动作抛异常后，本规则及祖先不再构造依赖该值的父节点，但识别继续。后续兄弟表达式用 Suppress 模式完成识别，避免执行无意义的后续语义动作，并保留“第一个 post-order 异常获胜”。

### 5.4 公共前缀是关键特例

公共前缀计划不能在每个 factored 分支试探结束时立即调用该分支 ACT。设共享前缀值为 P：

1. 第一个分支的 ACT 可能按值移动 P。
2. 该分支 suffix 后续失败。
3. 第二个分支仍需要原 P；move-only P 无法复制。

因此 factored plan 必须把“识别分支”和“执行胜出规则 ACT”分开：

```text
求值共享前缀一次，P 保持在组作用域
for branch in ordered group:
    只识别并构造该分支 suffix，P 不被消费
    suffix 失败：恢复到 prefix_end，P 保持可用
    suffix 成功：现在才以 P + suffix 调用胜出分支 ACT
组全部失败：析构 P，恢复组 Mark
```

共享前缀自己的 pure ACT 可以投机执行一次；factored rule 的 ACT 必须等 suffix 胜出。异常也随组分支保存和回滚。该设计同时避免重复 prefix ACT 和 move-only 复制，是 Lua `stat_assign/stat_assign1/stat_call` 能否进入即时值的必要条件。

### 5.5 Operator chain

即时 chain 复用当前 `capture_chain_run` 的层级和操作符分派，同时携带每层 first/rest：

- base operand 直接返回值。
- 每个成功的 operator + rhs 追加到当前层 Rest。
- rhs 失败时恢复到操作符之前，丢弃本轮 suffix 值，保留 first 和此前 Rest。
- 当前层完成时，以与 `fold_chain_level` 相同的 start/finish 和参数调用该层 ACT。
- 左结合和右结合递归方向保持原计划。

它删除中间层规则/重复事件，但 ACT 仍接收原 first/rest，因此不会自动删除 Rest vector。把每轮直接合并成 AST 是另一个需要专用 ACT 形状的优化，不混入首个实验。

### 5.6 列表容量

当前事件 fold 在读到 count 后可以 `reserve(count + 1)`；即时 repetition 在完成前不知道 count，直接 push 可能重新引入容量增长和 retained 浪费。

首版保持自然 vector 增长并单独记录：

- 分配调用、累计字节和列表 capacity；
- 与当前精确预留路径的差值；
- 是否抵消事件删除带来的收益。

不预先增加一次事件预扫描，也不引入 builder 或新列表类型。若列表成本证明显著，再研究静态已知上限、小型内嵌缓冲或专用 ACT 形状。

## 6. 延迟异常设计

### 6.1 为什么不能直接抛出

纯函数仍可能抛出。若一个被放弃分支的 ACT 直接抛出，而当前两阶段模型不会执行该 ACT，解析结果会改变。要求所有动作 `noexcept` 又不适合会分配内存的 AST 构造。

因此异常是即时值方案的一等状态，不是实现尾声再补的边界。

### 6.2 分支异常日志

EagerContext 持有只在异常时增长的日志：

```cpp
struct DeferredErrors {
    std::vector<std::exception_ptr> values;
    std::size_t mark() const noexcept;
    void rewind(std::size_t) noexcept;
};
```

普通结果只携带 32 位编号。异常下标按分支日志管理：

- 分支失败时，rewind 删除该分支异常。
- 分支成功时，编号随结果向上传播。
- 已有异常时跳过依赖它的父 ACT 和后续语义构造。
- 根成功时只重抛最终接受分支的第一个 post-order 异常。
- 根失败时不抛任何延迟 ACT 异常。

正常路径不发生 `exception_ptr` 构造和日志分配。MSVC 异常表和代码尺寸仍需计入构建成本。

### 6.3 异常与输出回滚顺序

动作抛异常时：

1. 捕获 `std::current_exception()`，写入分支日志。
2. 以“识别成功、语义值缺失”继续控制流。
3. 局部 body/参数值先析构。
4. 输出事务恢复到本规则起点，释放该规则已构造的部分 AST。
5. 输入位置保持本规则识别结束处，供后续识别和诊断使用。

若外层最终选择另一分支，异常和该分支输出一起消失。若外层最终接受该分支，根入口在识别结束后重抛；此时 Context 位置与当前“识别完成后再 fold 并抛异常”的位置一致。

 matcher、predicate 或其他识别期代码抛出的异常不走延迟日志，仍沿原识别异常路径立即展开。

## 7. yueshi AST 输出事务

### 7.1 当前所有权的适应性

`AstDocument` 已拥有 TextStore、按类型分块的稳定 payload 和 root。`AstNode` 是 16 字节 pointer variant；子链接不拥有节点。parser 的文本主要来自共享 TextStore 的只读 TextRef，合成 `self` 进入 document 私有的 synthetic TextStore。

这些特点适合即时构造：

- 子节点地址在 outer block vector 增长时稳定。
- 失败分支的 AstNode 句柄本身不需要逐节点 delete。
- payload 中 vector 析构必须保留，不能只回收字节。
- 返回 document 后没有活动事务，现有 closure 持有 ChunkOwner 的生命周期不变。

### 7.2 原型：单调 arena

最小原型可以允许被回溯 payload 留在 arena 中，最终 root 不引用它们。它容易验证 AST 指纹和即时执行器，但会改变：

- `node_count()`；
- payload capacity、retained 和实时高水位；
- 合成文本数量；
- 失败分支的构造成本。

因此单调原型只用于估算时间和丢弃量，不能直接作为内存等价的主路径。插桩必须报告 `speculative_nodes`、`discarded_nodes`、`discarded_payload_bytes` 和峰值。

### 7.3 主路径：全局分配撤销日志

AstArena 有 38 个 ChunkedStore。每个 alternation/repetition 保存 38 份 block/size 水位会把一个小 Mark 变成数百字节，不可接受。主路径采用全局分配顺序的撤销日志：

```text
AstDocument::Mark = undo_log.size()

make<T>:
    正常分配 T
    undo_log.append(NodeEntry{type_id<T>})

add_synthetic_text:
    记录 synthetic store 的创建、文本修改及修改前大小

rewind(mark):
    按 undo_log 的逆序：
        析构对应类型最后一个对象并 pop
        必要时释放该类型新出现的空 block
        或恢复 synthetic text 大小
    恢复 AstArena::size
```

逆序覆盖所有类型，所以每个类型的“最后一个对象”就是需要撤销的对象；Entry 不必保存对象地址。普通节点 Entry 逻辑上只需类型 ID，文本修改可以使用稀疏的扩展记录。最终物理布局在 1 字节类型流与定宽 Entry 之间测量，不先锁定。

关键性质：

- 分支 Mark 只有一个日志下标。
- 成功分支保留日志，因为外层仍可能回滚。
- 根入口接受并处理完延迟异常后才能清空日志。
- 回滚按全局逆序析构，vector、optional 和合成文本所有权完整。
- 日志正常路径增加一次追加，成本必须与当前 32 字节规则事件比较。

兼容 tree/capture 不应为每次 `make` 增加运行时事务分支。可以通过 eager Context 的 `if constexpr` 选择 tracked 构造入口，或让 yueshi 的 `make_ast` 在两种 Context 类型上实例化不同代码。

### 7.4 容量和文本边界

回滚 size 不自动恢复 vector/string capacity。需要分别记录逻辑节点数和容量高水位：

- ChunkedStore 新 block 在回滚时释放，已存在 block 的容量保留。
- outer block vector 的 capacity 可能保留高水位。
- synthetic decoded 的 size 可恢复，capacity 可能保留高水位。

若这些差异影响 retained，可再使用拥有独立 block 的存储和 checked shrink；不能在 rewind 中引入可能抛异常的隐式分配。文本引用使用 offset，不保存裸字符指针，容量变化不会破坏 TextRef 的解析方式。

### 7.5 事务验收

- 嵌套选择、重复失败、整根失败和异常都恢复原节点数。
- 回滚不触碰 Mark 前的节点地址、AstText 或 AST 列表。
- payload 中 vector 的析构次数与构造匹配。
- synthetic `self` 在成功、失败和 document move 后均有效。
- 重复 Context/Document 使用不继承旧 undo 状态。
- 事务日志自身分配纳入累计分配和实时高水位。

## 8. 诊断、错误输入与消费式输入

### 8.1 yueshi 的 diag_none 成功路径

首个 Lua 垂直切片沿用现有 D1：

1. 第一遍 diag_none + eager，识别同时构造 AST。
2. 根规则成功且有延迟异常时先重抛，保持当前 fold 先于 EOS 检查的异常时点。
3. 识别成功、无异常且到 EOS，返回 AstDocument。
4. 识别失败或未到 EOS，丢弃第一遍 document，以 fresh Context 做请求的 full/single 纯识别，不执行 ACT。
5. 第二遍的诊断、消费位置和现有 capture 重算一致。

识别期异常仍立即抛出。语义异常不触发第二遍诊断，因为当前 fold 异常也不会触发。

### 8.2 库级 full/single

首版 full/single 可以回退现有 capture，不要求即时值同时复制诊断协议。后续若把 eager 扩展到 full/single，必须复用相同规则帧、quiet、failure producer 和 First::fail 补记，不能借助 diag_none 的成功路径数据宣称 full 收益。

### 8.3 ConsumingFold

消费式 fold 只有在最终接受路径才能移动输入。即时识别无法安全恢复已 move-from 的 Token，因此首版遇到 consuming 入口直接选择 capture。

以后可采用两种独立能力：

- 只移动 trivially relocatable、可恢复的输入表示；或
- 延迟实际移动，即时值只保存索引。

两者都不是 pure ACT 标记自动授予的能力。

## 9. 与现有静态计划的关系

即时值是新的输出策略，不是新的文法或另一套决策算法。共享：

- `expr_result_t`、`action_fits`、`invoke_action`；
- StaticInfo、ChoicePlan 和谓词精确消费边界；
- `SeparatedListShape`；
- cut-free、LR 可达图和规则常量 body 分析；
- operator chain 的静态层级和操作符映射。

| 计划 | 即时值适配 | 首版必要性 |
|---|---|---|
| ChoicePlan | 决策后只求值候选，胜出不写 winner | Lua 必需 |
| 公共前缀 | P 保持在组作用域，胜出后才调用规则 ACT | Lua 必需 |
| SeparatedListPlan | 直接形成 vector，分隔符无值 | Lua 必需 |
| RuleLoopPlan | 每轮直接追加规则值，规则包装只执行一次 | lexer 必需 |
| RegularScanPlan | void body 扫描后只执行入口规则 ACT | numeral/lexer 必需 |
| Operator chain | 每层携带 first/rest，完成时调用该层 ACT | Lua 必需 |
| LR seed graph | 临时值替换、共享和最终路径异常未解决 | 首版回退 |

实现上可以新增 `eager.h` 以控制首版风险，但不能复制一套FIRST/链形判定。若后续证明值得保留，再抽共同的识别算法策略；不要为了共用函数签名而把任意值塞进 `std::any` 或运行时 value arena。

## 10. 可行性判断

### 10.1 正确性可行性：有条件可行

三个主要语义难点都有明确解法：

- 回溯副作用：仅 pure BUILD 可投机，普通 ACT 保持最终 fold。
- 分支异常：错误编号随识别结果传播，失败分支截断，最终接受根重抛。
- move-only 公共前缀：suffix 试探期间不消费 P，只给胜出分支移动 P。

输出事务必须覆盖所有允许修改的状态。只要允许未登记副作用，以上证明即失效。

### 10.2 时间可行性：存在收益空间，但上限低于“删除全部 fold”

有利因素：

- parser 有 203,384 条规则事件和 93,533 条选择事件可删除。
- AST 构造可以内联进规则求值，减少事件读写和值搬运。
- Lua 已具有较强的确定性分派，投机失败相对较少。

不利因素：

- `parse_events` 的无存储识别仍要执行；ACT 和 arena 分配也仍要执行。
- operator chain 的 Rest 和即时 repetition 的 vector 增长仍在。
- `EvalResult<T>`、异常编号和事务 Mark 可能增大栈帧。
- 每个 AST 节点的撤销日志追加会抵消部分事件节省。
- 投机失败会提前做当前 fold 不做的工作。

保留门槛应是 corpus parse/full 的稳定配对收益，而非单个小型文法或事件数下降。若即时值只把同样的 10 ms 移到识别阶段，应停止扩展。

### 10.3 内存可行性：依赖撤销日志与列表容量

潜在收益是删除 parser 事件容量和 fold 临时生命周期。新增成本包括：

- AST undo 日志；
- 更大的即时值栈帧；
- 失败分支临时 AST；
- repetition 非精确容量；
- 异常日志的冷路径分配。

最终 AST retained 应保持一致，列表 capacity 单独报告。累计分配、实时高水位、事件/undo 峰值和进程峰值不能只凭事件数推断。

### 10.4 MSVC 构建可行性：主要工程风险之一

当前 capture 已包含大量静态计划，chain 还有多层运行期下标到编译期层级的分派。即时值为每个表达式新增带值实例化，可能显著增加：

- parser 翻译单元编译时间和 `/bigobj` 对象规模；
- C1202 递归类型依赖风险；
- 优化器内联后的代码尺寸；
- 调试构建栈使用量。

控制方式：

- eager 入口独立翻译单元和显式实例化；
- 默认构建不实例化完整 Lua eager，由性能目标选择；
- 保持规则边界，避免无界 continuation 扩张；
- 记录编译时间、对象大小和最终二进制大小，作为保留门槛。

### 10.5 首版不做混合边界的原因

eager 子树向 event 父树传值，需要保存任意类型 T 及其析构；event 子树向 eager 父级传值则仍需完整事件和 fold。首版同时支持两者会把事务、游标和类型化 slot 三套协议叠加。

整个入口回退虽然保守，却能给出清楚的性能结论。只有 Lua 全图证明收益、且真实文法确实需要局部混合时，才增加 GraphRef/ValueRef 适配。

## 11. 分阶段实施

### P0：成本分解与小型 ABI 探针

- 在现有 phases 基础上区分事件遍历、值构造、ACT 实际工作和 arena 分配。
- 比较 `EvalResult<T>`、out-parameter 和 continuation 的 MSVC 栈/内联行为。
- 增加即时值专用计数：构造规则数、丢弃值数、丢弃 AST 节点、事务回滚数、延迟异常数、undo 日志峰值。
- 固定当前 369 行指纹和 full/single 错误样例。

### P1：通用小型执行器

覆盖 seq/alt/repetition/optional、透明规则、只读值叶子和 pure ACT，不含 chain/factoring。验证：

- 最终结果、post-order、move-only、非默认构造类型；
- 放弃分支无外部效果，放弃分支异常不抛出；
- 最终路径第一个异常、输入位置、Context 重用；
- predicate Suppress、零宽重复、Abort；
- 空事务的编译期消除。

性能比较必须使用同一决策计划；若暂时没有 ChoicePlan 适配，只把结果用于正确性和 ABI 判断，不据此宣称融合收益。

### P2：AstDocument 单调原型与撤销日志

先跑单调原型取得投机节点和内存上限，再实现全局 undo。比较两者的时间、分配和 retained，决定 undo 是否正常路径可接受。

### P3：Lua parser 全计划垂直切片

实现 ChoicePlan、公共前缀延迟 ACT、SeparatedList、RuleLoop 和 operator chain 的即时值版本，增加 `ParserMode::eager`。保持现有 capture 为默认，使用相同 none 成功路径和 full/single 失败重算。

只有本阶段 corpus parse/full 有稳定收益，且内存没有不可接受的取舍，才讨论默认化。

### P4：Lua lexer 即时 Token

`+token` 直接生成最终 Token vector，删除每 Token 的规则/选择事件和 Token fold。TextStore 修改纳入事务；EscapeError 使用延迟异常机制。词法与 parser 分开验收，避免把两种收益混成一项。

### P5：能力扩展

仅在主路径收益成立后研究：

- full/single 即时值；
- cut/attempt 的透明事务；
- eager/event 局部边界；
- LR seed 值的替换和撤销；
- AOT 生成同类静态计划。

## 12. 验收矩阵

### 12.1 通用差分

tree、capture、diag_none eager 对同一文法比较值、消费位置、Abort 和最终路径行为；full/single 由 capture 或重算路径比较诊断。

至少覆盖：

1. `(pair >> 'x') | pair`：第一分支内部成功后回溯，最终动作和值一致。
2. 整体失败：无最终动作、无延迟异常、输出 Mark 恢复。
3. 放弃分支 ACT 抛异常，另一分支成功：正常返回。
4. 最终分支不同子动作抛异常：第一个 post-order 异常离开，后续 ACT 不执行。
5. 父 ACT 抛异常：子值、部分父输出和入口状态清理。
6. move-only、非默认构造、const-ref 和 by-value ACT。
7. 公共前缀的 move-only P：suffix 多次失败不移动 P，胜出 ACT 只消费一次。
8. alternation winner、空/有界/零宽 repetition、optional。
9. predicate 内带 ACT 规则：不执行任何语义构造。
10. operator chain 左右结合、rhs 失败、操作符回滚和 span。
11. Context reset/reuse、异常后 memo/frame 清理。
12. consuming、LR、skipper、recovery 和未知自定义叶子确实回退。

### 12.2 yueshi

- corpus/micro/error/recovery 的 Token、AST、诊断和消费位置指纹。
- 未到 EOS 但 chunk 已匹配时，异常与第二遍诊断顺序和当前一致。
- AST 节点数、文本所有权、列表大小/容量、document move、closure 持有期间生命周期。
- EscapeError 只被最终路径报告，失败重算不重复 AST 或 Token fold。
- 无效属性、合成 self、转义文本和长文本的 TextRef 有效。

### 12.3 构建与性能

- MSVC Release `ALL_BUILD`、完整 CTest、无新增警告。
- 固定逻辑核 8 轮 AB/BA、20 次迭代和同二进制噪声对照。
- 同时报告 corpus/micro 的 lex、parse、full，以及 expr/stat/list/numeral 定向负载。
- phases 报告识别、事件写入、AST/Token fold、即时构造、析构和事务回滚。
- 独立进程报告累计分配、调用次数、实时高水位、事件/undo 峰值、进程峰值和 retained。
- 编译时间、对象大小、代码尺寸出现明显增长时单独列出。

## 13. 后续性能方向排序

### F0：严格同输出参照与成本分解

建立同 StreamToken、同 AstDocument 的手写 Lua parser 参照，才能把“是否达到手写级别”从官方 Lua 的不同输出工程比值变成严格结论。在此之前，优先保留能够明确降低自身时间或内存的改动。

### F1：16 字节热事件，独立内存优化

当前 release fold 的 kind 检查来自静态类型，flags 恒为零；这两个字段不必占据每条热事件。结合 checked 32 位源位置，可研究：

```cpp
struct SemanticEvent32 {
    std::uint32_t source_start;
    std::uint32_t source_end;
    std::uint32_t subtree_end;
    std::uint32_t auxiliary;
}; // 16 字节
```

- chain 所需的 source span 和 `subtree_end` 全部保留。
- Debug/Stats 用并行 kind sidecar 或独立布局保留断言与分类统计。
- flags 若未来支持 recovery，再由对应能力布局增加，不占当前 sparse 热路径。
- 输入位置超过 32 位时选择 64 位日志，不能静默截断。
- 256 项分块和游标不变，测量缓存收益与更频繁块切换。

按现有最终事件数，仅有效载荷从 32 降到 16 字节就减少 parser 3,429,192 字节、lexer 2,243,336 字节的写入量；实际容量、峰值和累计分配由分块取整及调用路径决定，需独立采样。该方向不改变 AST retained，也不承诺提速。

### F2：即时语义值实验

这是 parser 时间和事件内存的主要结构性候选，按 P0–P4 设置停止门槛。它的优先级高于继续扩张 tuple continuation或列表类型，因为后两者的目标负载剩余浪费已经很小。

### F3：AstArena 分配快路径

当前 ChunkedStore 使用 `vector<vector<T>>`，一次 add 同时经过 block 选择、固定容量检查和内层 vector emplace。可独立实验原始 slab + 当前指针/结束指针：

- 正常 add 是指针比较、placement construction 和指针推进。
- 元素地址稳定，析构仍按实际构造范围遍历。
- undo journal 可以直接复用全局逆序 pop。
- 与即时值分开测量，避免把 arena 改进误记为语义融合收益。

该方向直接作用于 ACT 的真实工作，可能比进一步压缩 fold 调度更有效。

### F4：即时 lexer 与 Token 输出

parser 结果成立后再覆盖 lexer。首字符表、正规扫描和静态 lexicon 已把识别成本压低，下一步更可能是删除 Token 事件与第二次 fold，而不是继续增加局部 FIRST 预检。

### F5：通用能力和长期工具

LR 局部 sparse、skipper/recovery、AOT 和 SIMD 保留为后续能力。AOT 只生成已经验证的计划；SIMD 只展开可证明的扫描叶子。它们不替代即时值、事件布局和 arena 的成本论证。

## 14. 决策结论

值得实施的是一个小范围、可回退的即时值实验，不是一次性替换 capture。进入 Lua 全图之前必须证明：

1. 延迟异常能覆盖被放弃分支和最终路径顺序。
2. 公共前缀不复制 move-only 值，且胜出 ACT 只执行一次。
3. AstDocument 撤销日志的时间和内存低于它删除的事件成本。
4. MSVC 实例化规模可维护。

若任一前提失败，现有 sparse capture 仍是更合适的通用执行器；16 字节事件和 AstArena 快路径可以继续独立交付。若前提成立，即时值有机会同时减少 parser 事件、fold 遍历和临时分配，再向 lexer 扩展，形成“确定性识别 + 直接语义输出”的完整路径。
