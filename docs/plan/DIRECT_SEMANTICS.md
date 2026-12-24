# 直接语义归约：执行计划与核心数据结构设计

状态：S0–S4 已实施并完成 MSVC 门槛验收；S5–S7 按门槛结论未做默认替换或旧组件删除（见第 17 节）。
基线：`7f31b7d` 及其已提交的 benchmark 体系。
相关文档：[EAGER_SEMANTICS.md](../EAGER_SEMANTICS.md) 是保持旧 ACT 语义的研究；本文研究允许替换 ACT、Tree 和公开入口后的简化模型。

## 1. 核心决策

### 1.1 目标模型

```text
当前非 LR capture：
  识别 → SemanticEvent[] → 游标 fold → ACT → 类型化产物

目标：
  识别 + 类型化局部归约 → ACT → 子值 → 父 ACT → 根产物
```

ACT 在规则体局部成功时执行，子值通过 C++ 类型化调用栈传递。根规则成功时，最终产物已经构造完成。非 LR 主路径不建立 TreeNode、CaptureRecord 或 SemanticEvent，也不存在识别后的 fold。

选择性生成产物通过编译期 `Build/Drop` 实现：

- `Build`：构造规则值并执行所需 ACT。
- `Drop`：只识别，不执行 ACT，不构造输出。
- `parse` 从根产物建立必要的 `Build` 依赖闭包。
- `recognize` 从根开始进行全图 `Drop`。
- predicate 内部始终使用 `Drop`。

### 1.2 允许替换的语义

| 项目 | 当前 typed ACT | 直接语义模型 |
|---|---|---|
| 执行时点 | 整体识别成功后的 fold | 规则体局部成功时 |
| 被回溯分支 | 不执行 ACT | 可以执行 ACT，局部值随后析构 |
| ACT 异常 | 最终接受路径上抛出 | 立即终止解析 |
| 外部副作用 | 只发生于最终接受路径 | 引擎不保证撤销；ACT 应采用构造器式写法 |
| 返回产物 | Tree、AST、纯识别等多种入口 | 类型化 `parse` 与纯 `recognize` |
| 非 LR 中间表示 | SemanticEvent | 无 |
| 公开 TreeNode | 支持 | 迁移完成后可删除 |

新模型不承诺 ACT 调用次数与旧模型一致。成功解析且 ACT 只进行构造时，根产物、子值形状、源位置和 post-order 归约顺序应与旧模型一致。动作调用次数、放弃分支副作用和异常时点是新的显式契约，单独测试，不与旧结果强行比较。

### 1.3 简化收益

该契约直接取消：

- 非 LR SemanticEvent 的 open、close、winner/count 回填；
- 事件游标和 winner 到静态分支的运行期恢复；
- 为兼容旧 ACT 而设计的延迟异常日志；
- eager/event 混合值边界；
- 非 LR 规则事件和 AST arena 之间的二次遍历；
- 最终删除 Tree 后的 TreeNode arena、节点图 memo 和公开树生命周期协议。

保留的实际工作包括 PEG 识别、ACT 运算、最终产物分配、列表构造、诊断和异常展开。

### 1.4 阶段依赖与决策门

```text
S0 契约/测量
  → S1 最小内核与 ABI
  → S2 Build/Drop 与实验 API
  → S3 完整静态计划与通用性能门
  → S4 输出事务
  → S5 yueshi parser/lexer 与主路径性能门
  → S6 LR 和剩余能力
  → S7 API 替换及按依赖删除旧组件
```

| 阶段 | 主要交付 | 进入下一阶段的条件 |
|---|---|---|
| S0 | 新语义测试口径、capture none 对照 | 同口径测量可用 |
| S1 | 最小无 fold 内核、ABI 选择 | 时间或实时内存显示可行性 |
| S2 | 静态选择性产物、实验入口 | 双实例编译规模可控 |
| S3 | 完整计划、通用 benchmark | 完整版本通过第一次保留门槛 |
| S4 | 通用事务、AstDocument undo | 回滚正确且日志成本低于所删工作 |
| S5 | 直接 AST/Token、真实文法验证 | corpus 时间或内存有稳定收益 |
| S6 | LR、skipper、recovery 等能力决策 | 公开语义无静默回退 |
| S7 | 目标 API、旧组件删除 | 每个组件分别满足删除依赖 |

## 2. 目标、边界与完成定义

### 2.1 目标

1. 保留 C++ PEG RULE/表达式组合子和静态规则身份。
2. 用直接类型化归约替代非 LR 的事件与 fold。
3. 用静态需求分析只生成需要的产物。
4. 提供比 `parse_tree/parse_ast/parse_ast_capture` 更简单的公开入口。
5. 同时改善时间、实时内存和实现所有权复杂度。
6. 在通用 PEG 负载上验证，再以 yueshi 为大型真实文法验收。

### 2.2 首版边界

- 非 LR、cut-free、`diag_none`、只读连续输入。
- seq、alt、star、plus、times、opt、透明规则、带 ACT 规则和内建值叶子。
- 不支持 skipper、recovery、ConsumingFold 和复杂自定义 matcher 的入口显式拒绝。
- ChoicePlan、公共前缀、chain 等在基础原型之后逐项适配；缺少计划时不能通过退回线性试探伪造融合收益。

### 2.3 最终完成定义

只有满足以下条件，才能把直接路径提升为唯一主解析路径：

1. 所有保留的公开文法能力具有明确实现或有文档化删除决定。
2. ACT 语义不会随内部是否回退而静默变化；实验入口对未支持能力使用编译期或入口期拒绝。
3. 通用和 yueshi 成功产物的语义指纹通过。
4. MSVC Release `ALL_BUILD` 与完整 CTest 通过。
5. 同轮配对测量证明时间或内存收益，且没有不可接受的列表 retained 回退。
6. 编译时间、编译峰值内存和二进制规模仍可维护。
7. Tree、Event、CaptureRecord 的删除分别通过第 13.2 节的依赖门槛。

## 3. 公开 API 设计

### 3.1 实验期入口

为避免在原型阶段改变现有调用方，新增：

```cpp
G::parse_direct(rule, ctx)  -> std::optional<R>;
G::parse_direct(ctx)        -> std::optional<R>;
G::recognize_direct(rule, ctx) -> bool;
G::recognize_direct(ctx)       -> bool;
```

`parse_direct` 要求 `R` 非 void。void 文法使用 `recognize_direct`。

### 3.2 目标入口

验证成功后，目标公开层收敛为：

```cpp
auto value = G::parse(ctx);          // optional<RootResult>
auto value = G::parse(rule, ctx);    // optional<RuleResult>
bool ok    = G::recognize(ctx);      // 不执行 ACT
```

现有返回 `bool` 的 `parse` 迁移为 `recognize`，现有 typed `parse_ast*` 迁移为 `parse`。迁移期必须提供清楚的编译错误和文档，不能仅依赖返回类型重载。

`parse_string` 的 bool 约定随 `recognize` 保留；如需 typed 字符串便捷入口，再增加名称明确的 `parse_value_string`，避免同一个函数按文法静默改变返回类别。

### 3.3 ACT 书写约束

ACT 继续使用现有静态成员和类型检查，但按构造器使用：

- 返回值拥有自身内容，或持有事务 Builder 中的稳定句柄。
- 不依赖 ACT 被调用的次数。
- 不把不可撤销的外部副作用当作解析控制流。
- 需要拒绝分支时优先使用 PEG predicate/matcher；异常表示终止解析，而非普通候选失败。
- 外部提交动作由调用方在 `parse` 返回成功后执行。

首版不增加 `PEG_PURE` 标记。构造器约束属于整个直接入口的统一语义。

## 4. 核心数据结构设计

### 4.1 识别状态与类型化结果

用三态枚举代替两个可能形成无效组合的 bool：

```cpp
enum class DirectMatch : std::uint8_t {
    fail,
    match,
    abort
};

template<class T>
struct DirectResult {
    DirectMatch status = DirectMatch::fail;
    std::optional<T> value;
};

template<>
struct DirectResult<void> {
    DirectMatch status = DirectMatch::fail;
};
```

逻辑不变量：

- `match` 且 `T != void` 时，`value.has_value()`。
- `fail/abort` 不携带可发布值。
- `Drop` 永远使用 `DirectResult<void>`。
- `Abort` 不经 alternation/repetition 降级为普通失败。
- ACT 异常不编码进 `DirectResult`；入口 RAII 清理后重抛。

`std::optional<T>` 是逻辑布局，支持 move-only 和非默认构造类型。物理 ABI 通过原型比较：

1. `DirectResult<T>` 返回值；
2. `DirectMatch + DirectSlot<T>& out`；
3. 类型化 continuation，值留在调用栈，状态单独返回。

```cpp
template<class T>
struct DirectSlot {
    alignas(T) unsigned char storage[sizeof(T)];
    bool engaged;
    // construct、move_out、destroy 由单一所有者管理
};
```

首版优先使用标准 `optional`，只有 MSVC 采样和汇编证明返回槽/移动成本显著时才引入手工 storage。任何手工 slot 都必须通过构造、异常和析构计数测试。

### 4.2 静态需求与输出计划

```cpp
enum class DirectDemand : std::uint8_t {
    drop,
    build
};

template<class E, class Ctx, DirectDemand Demand>
struct DirectOutputPlan {
    using result_type = /* Drop: void；Build: expr_result_t<Ctx, E> */;
    static constexpr bool builds_value = /* ... */;
    static constexpr bool invokes_action = /* ... */;
    static constexpr bool needs_span = /* ... */;
    static constexpr bool needs_transaction = /* ... */;
};
```

传播规则：

| 表达式 | Build 需求传播 | Drop 行为 |
|---|---|---|
| void 叶子 | 无值 | 原识别 |
| 值叶子 | 构造叶值 | 只识别 |
| sequence | 对产生 body 参数的子项 Build，其余 Drop | 全部 Drop |
| alternation | 所有可能提供胜出值的同构分支 Build | 全部 Drop |
| repetition/optional | 元素按结果需要 Build | 元素 Drop |
| 透明规则 | body Build | body Drop |
| 带 ACT 规则 | body Build，成功后 ACT | body Drop，不执行 ACT |
| predicate | 内部永远 Drop | 内部 Drop |
| unknown 自定义表达式 | 未证明能力时入口拒绝 | 可复用已证明的识别适配器 |

sequence 的需求由静态 `expr_result_t` 和 ACT 参数形状决定，不分析 lambda 函数体，也不猜测某个命名参数是否“实际未使用”。只要值是当前 ACT 签名的一个参数，就必须构造。

同一规则可同时实例化 Build/Drop 两个版本。递归规则引用按规则计划实例化，不能把 `Seen` 中再次出现错误地转成 Drop；LR/递归能力分析继续使用现有可达图算法。

### 4.3 DirectContext

```cpp
template<class Ctx, class Transaction = EmptyTransaction,
         class StatsPolicy = EmptyDirectStats>
struct DirectContext {
    Ctx* input;
    [[no_unique_address]] Transaction output;
    [[no_unique_address]] StatsPolicy stats;
    bool prefix_probe = false;
};
```

职责划分：

- `Ctx` 继续拥有输入、位置、诊断、cut 和 matcher 状态。
- `DirectContext` 不持有 TreeNode、memo 或非 LR 输出日志。
- `Transaction` 管理 Builder 的投机输出。
- `StatsPolicy` 在普通构建为空，在统计构建持有 `DirectStats*`。
- `prefix_probe` 与现有公共前缀识别共享约束。
- 统计构建记录规则 Build/Drop 次数、丢弃值、事务回滚和列表容量。

`EmptyTransaction` 不分配、不保存 Mark，所有方法在 `if constexpr` 后消失。

### 4.4 分支 Mark 与析构顺序

```cpp
template<class Transaction>
struct DirectMark {
    std::size_t input_position;
    typename Transaction::Mark output;
};

template<class Ctx, class Transaction, class StatsPolicy>
class DirectBranch {
    DirectContext<Ctx, Transaction, StatsPolicy>& ctx;
    DirectMark<Transaction> mark;
    bool committed = false;
public:
    void commit() noexcept;
    void rewind() noexcept;
    ~DirectBranch(); // 异常展开时恢复事务
};
```

普通失败顺序固定为：

```text
子表达式返回 Fail
  → 当前作用域内的语义值先析构
  → OutputTransaction::rewind
  → 输入位置恢复
  → 返回 Fail/Abort
```

C++ 局部变量声明顺序必须保证值句柄先于事务 guard 析构。禁止先释放 arena payload，再析构仍持有这些 payload 的 vector/optional/AST carrier。

谓词和 skipper 使用 `Drop + branch mark`，其内部任何输出都会在退出时回滚。

### 4.5 通用输出事务

```cpp
template<class Ctx>
struct SemanticTransaction {
    using Mark = /* EmptyMark 或日志下标 */;
    static Mark mark(Ctx&) noexcept;
    static void rewind(Ctx&, Mark) noexcept;
};
```

要求：

- 所有 Builder 修改都登记在同一个全局顺序中。
- Mark 小且可复制，成功路径 commit 不做事。
- rewind 不抛异常，不在回滚中隐式分配。
- 嵌套 Mark 严格 LIFO。
- 根失败恢复到入口 Mark；根成功后清除事务活动状态，最终产物继续由 owner 持有。
- 外部全局状态不属于事务覆盖范围，这是新 ACT 契约明确不保证的部分。

### 4.6 AST undo journal

AstDocument 有多个类型化 store，不能为每个分支保存数十份 store 水位。采用全局逆序日志：

```cpp
enum class UndoOpKind : std::uint8_t {
    destroy_value,
    release_block,
    restore_text
};

struct UndoOp {
    UndoOpKind kind;
    std::uint8_t type_id;
    std::uint16_t reserved;
    std::uint32_t auxiliary; // 文本扩展记录下标等
};

struct UndoJournal {
    std::vector<UndoOp> ops;
    std::vector<TextUndo> text; // 冷路径扩展，保存完整旧大小
};
```

节点构造流程：

```text
需要新 block：分配并登记 release_block(type)
构造 T：      构造成功后登记 destroy_value(type)
返回稳定句柄
```

日志追加自身可能因扩容而抛出。实现必须用构造 guard 保证：block 登记失败时立即释放新块，节点登记失败时先析构并 pop 新节点，再展开异常；不能留下“已构造但未登记”的对象供以后重复析构。

回滚按 `ops` 逆序执行：

- `destroy_value`：对应类型的 store 析构并 pop 最后一个对象。
- `release_block`：在该类型最后对象已删除后释放对应末块。
- `restore_text`：通过扩展记录恢复文本逻辑大小或合成文本状态。

不变量：

- 全局逆序保证同一类型的“最后一个对象”就是要撤销的对象。
- block 释放与对象析构分开，Mark 前的 block 和地址保持有效。
- 回滚后最终 `node_count` 不包含被丢弃节点。
- capacity 高水位与逻辑 size 分开统计；外层 block vector capacity 可以保留。
- Debug 可额外保存对象地址和全局构造序号，验证 LIFO；Release 不需要地址字段。
- 文本使用 offset/TextRef，不保存会因容量变化失效的裸字符指针。

首版固定宽度 `UndoOp` 是待测布局。`type_id` 的位数必须在 Builder 注册类型数时做编译期检查，超过容量时 widen，不能截断。若统计表明日志成本明显，可比较独立 1 字节 type/op 流与稀疏扩展流；两种布局共享相同回滚语义。

### 4.7 列表与 repetition

首个版本直接构造现有 `std::vector<T>`：

```cpp
template<class T>
struct DirectListState {
    std::vector<T> values;
};
```

- `*`/`+`：每轮成功直接 push；本轮后续失败只撤销本轮值。
- `times`：数量已知时 `reserve(n)`。
- `opt`：直接形成 `nullopt` 或值。
- SeparatedListShape：直接形成一个最终 vector，分隔符 Drop，不创建 first/rest 两份容器。
- operator chain：首版保持 ACT 的 first/rest 形状，Rest 自然增长。

无 count 的重复会重新引入几何扩容。必须独立报告 `size/capacity/waste/allocation_calls`，不能仅凭删除 fold 判定收益。首版不做额外预扫描，也不引入 `peg::List`、AstList 或统一 builder 容器。

若列表成本抵消收益，后续按证据选择：静态已知上限、小型内嵌缓冲、专用 reduction ACT 或新列表表示。每项是独立实验。

### 4.8 值叶子与标量循环

Build 模式下，内建值叶子在识别成功后直接以其静态 fold 构造值：

```cpp
T value = E::fold(ctx, EventLeaf{start, end});
```

`EventLeaf` 可在原型期复用，稳定后改名为与事件无关的 `LeafSpan`，避免保留历史语义。

对于 `+tok(single_element_leaf)`：

- 识别使用连续指针扫描或原精确叶子循环。
- 每消费一个元素直接构造并追加值。
- 不写逐元素事件，也不需要 repetition count 事件。
- full/single 停止失败仍调用原 `First::fail()`。
- predicate 分类超集只用于排除，真实消费仍调用精确谓词。

### 4.9 统计结构

```cpp
struct DirectStats {
    std::size_t rule_evaluations;
    std::size_t build_rules;
    std::size_t drop_rules;
    std::size_t values_constructed;
    std::size_t values_discarded;
    std::size_t actions_called;
    std::size_t action_exceptions;
    std::size_t undo_written;
    std::size_t undo_rewound;
    std::size_t undo_peak_bytes;
    std::size_t list_size_bytes;
    std::size_t list_capacity_bytes;
};
```

统计只能用于归因，保留依据仍是同轮时间和独立内存采样。

## 5. 识别计划复用与代码组织

直接输出策略必须复用当前识别算法：

- `expr_result_t`、`action_fits`、`invoke_action`；
- `capture_body` 与常量规则实体；
- StaticInfo/FIRST/predicate trait/ChoicePlan；
- cut-free 和 LR 可达性分析；
- SeparatedListShape、RuleLoopPlan、RegularScanPlan；
- operator chain 的静态层级和操作符映射；
- full/single 的 failure、quiet 和 First::fail 补记。

原型可新增 `include/peglib/direct.h` 并包含现有 capture 静态设施。进入主路径前，将无输出依赖的识别计划抽成共享头文件：

```text
recognition_plan.h   FIRST、能力、ChoicePlan、循环和链形分析
capture.h            Event/Record 输出及 LR 兼容路径
direct.h             类型化直接归约
capture_fold.h       仅旧 capture 输出需要
```

禁止复制第二套 FIRST、文法绑定、谓词分类或链形判定。模板共享应通过策略和 `if constexpr` 完成，不能为了统一签名引入 `std::any` 或运行期 value arena。

## 6. S0：契约、对照与计数准备

### 目标

固定新语义和测量口径，使后续原型不会被旧 ACT 调用次数或旧诊断重算结论误导。

### 实施

1. 增加独立 direct 测试文件，声明新 ACT 调用与异常契约。
2. 为 generic bench 增加 capture `diag_none` 对照行。
3. 预留 direct 的 semantic digest、消费位置和 counters TSV 字段。
4. 在 frontend phases 中保留 capture none、事件写入和 AST fold 当前值，作为直接路径的分解参照。
5. 明确成功产物可比项与有意改变项：

```text
可比：根值、Token/AST、span、列表顺序、识别位置、诊断恢复
变化：放弃分支 ACT、ACT 调用次数、ACT 异常时点、外部副作用
```

### 核心数据

`DirectStats`、benchmark 行中的 executor/policy 标识，以及独立语义/诊断指纹。

### 验收

- quick 模式可运行 capture none 对照。
- 无生产路径行为变化。
- 文档中的 30.932 ms 等旧数字只作为历史基线；后续收益必须来自新同轮 A/B。

### 停止条件

若无法建立同口径 capture none，对 direct none 的时间结论暂不成立；先修测量再继续。

## 7. S1：最小直接内核与 ABI 探针

### 目标

在小型非 LR 文法上证明无 fold 类型化归约可行，并选择 MSVC 上成本最低的结果传递方式。

### 实施

1. 实现 `DirectMatch`、`DirectResult<T>`、`DirectContext<Ctx, EmptyTransaction>`。
2. 实现 void/值叶子、seq、alt、star、plus、times、opt、透明规则和 ACT 规则。
3. 实现局部值 RAII、Abort 传播和入口异常清理。
4. 实现 predicate 的强制 Drop。
5. 用 `capture_sparse_v` 等分析显式限制入口；LR、cut、skipper、recovery 和未知能力拒绝。
6. 分别实现三个小型 ABI 探针，不先铺开 Lua：
   - `DirectResult<T>`；
   - out-parameter；
   - continuation。

### 核心数据

本节只使用 `DirectResult`、规则静态类型和 EmptyTransaction。无 EventLog、TreeNode 和 undo journal。

### 正确性测试

- 空序列、透明规则、void body 默认值规则。
- `(pair >> 'x') | pair`：放弃分支值析构，最终值一致。
- 最终路径 post-order 与 sequence 左到右。
- move-only、非默认构造、const-ref/by-value ACT。
- 整体失败无根产物，局部 ACT 可以已经调用。
- ACT 异常立即展开，Context 可再次使用。
- alternation/repetition 的 Abort 不降级。
- 零宽 repetition 防护和 optional 0/1。

### 性能与构建验收

- 比较三种 ABI 的内联、栈槽、移动次数和小型文法时间。
- 记录模板实例化规模；continuation 不得无界跨规则展开。
- 此阶段只看原型趋势，不宣称 corpus 收益。

### 停止条件

若所有 ABI 都比同计划 capture none 慢且实时内存没有改善，直接路线停止，返回紧凑事件/ScalarSpanPlan 备选。

## 8. S2：Build/Drop 静态选择与实验公开入口

### 目标

让 `parse_direct` 和 `recognize_direct` 共用识别计划，只通过静态需求改变输出。

### 实施

1. 实现 `DirectDemand` 和 `DirectOutputPlan<E, Ctx, Demand>`。
2. 实现规则 Build/Drop 双实例及需求沿 body 的传播。
3. `parse_direct` 从根 Build；`recognize_direct` 从根 Drop。
4. 保证 predicate 内始终 Drop。
5. 为同一规则的两种上下文生成明确的模板实例，不引入运行期选择分支。
6. 增加能力不满足时的 `static_assert` 或明确异常；不允许静默回退旧 ACT 语义。

### 核心数据

`DirectDemand`、`DirectOutputPlan`、规则级 `DirectRulePlan<G, Tag, Ctx, Demand>`。

### 正确性测试

- `recognize` 全图 ACT 次数为零。
- 根 Build 的所有参数依赖均被构造。
- 未被依赖的 typed 子树完全 Drop。
- 同一规则在 Build/Drop 两种上下文中的识别位置和诊断一致。
- 递归非 LR 引用不会因 Seen 缓存被错误 Drop。
- move-only 值穿过透明规则和嵌套 alternation。

### 构建验收

分别统计只实例化 parse、只实例化 recognize、两者同时存在时的编译时间和峰值内存。Lua 大文法尚未接入，通用测试先暴露双实例膨胀。

### 停止条件

若 Build/Drop 双实例造成不可控模板规模，优先改为“每次入口只实例化一种需求模式”或拆翻译单元，不增加运行期类型擦除。

## 9. S3：完整静态计划、通用 benchmark 与第一次保留门槛

### 目标

让直接路径在与当前优化后 capture 相同的识别决策上比较，避免用简化识别器制造虚假收益。

### 实施顺序

1. ChoicePlan：direct/group/no-match/generic 与原诊断补记一致。
2. 公共前缀：共享值 P 只构造一次，suffix 胜出前不 move P。
3. SeparatedListPlan：直接形成最终 vector。
4. RuleLoopPlan：每轮直接追加规则值，不重复规则包装。
5. RegularScanPlan：void body 扫描后直接调用入口 ACT。
6. Operator chain：携带各层 first/rest，保持左右结合和 span。
7. 连续与分页输入、full/single、cut/attempt 逐项开放；未知能力继续拒绝。
8. 将 direct 加入 generic `typed-arith`、JSON recognition、memo revisit 和必要的列表/长标量定向负载。

### 公共前缀关键结构

```cpp
template<class PrefixValues, class SuffixValues>
struct FactoredValues {
    PrefixValues prefix;       // 组作用域只构造一次
    SuffixValues suffix;       // 每个候选独立回滚
};
```

实际实现按静态类型展开，不建立通用 tuple 容器。父规则 ACT 只在完整分支成功后消费 prefix/suffix。

### 正确性测试

- 重叠 FIRST、nullable、未知谓词和诊断补记。
- 公共前缀 move-only P，多次 suffix 失败后只消费一次。
- chain 左/右结合、rhs 失败、操作符回滚和 span。
- separated list 空/单元素/多元素与尾分隔符。
- matcher Abort、cut、attempt、动作异常。
- 连续/分页和 full/single 的识别位置与诊断。
- direct 与 capture 的成功 semantic digest 一致；ACT 次数按新契约检查。

### 性能与内存

使用现有 quick 和固定核协议：

- A：当前 capture + diag_none；
- B：direct + diag_none；
- 同二进制自对照、语义指纹、时间与 MiB/s；
- 独立进程采样 allocated bytes/calls、live peak、retained、进程峰值；
- 列表额外报告 size/capacity/waste；
- 统计构造值、丢弃值和 ACT 次数。

### 第一次保留门槛

满足以下任一条件才进入 AstDocument 事务：

1. 时间改善稳定超过自对照，且列表 retained 没有不可接受回退；或
2. 时间不退化，同时实时内存和实现复杂度有明确改善。

若时间和内存均退化，停止扩展。若只有去除公共前缀/chain 的原型获胜，而完整计划版本不胜，保留结论以完整版本为准。

## 10. S4：通用输出事务与 AstDocument 适配

### 目标

让直接归约支持稳定句柄型 AST，并保证回溯后无泄漏、无悬空引用和不可达 retained 节点。

### 实施

1. 先实现通用 `SemanticTransaction<Ctx>` 和 `EmptyTransaction`。
2. 用小型测试 arena 验证全局 undo 的逆序析构和 block 回滚。
3. 为 AstDocument 增加 tracked construction 入口和 `UndoJournal`。
4. AstArena 各 ChunkedStore 提供 checked `pop_last`、末块释放和 Debug LIFO 验证。
5. synthetic text、decoded text 与其他可变输出全部纳入事务。
6. 通过 Context 类型在编译期区分 tracked/untracked `make_ast`，不给现有 capture 增加每节点运行期事务分支。
7. 先运行单调 arena 原型仅统计 speculative/discarded 数量，再启用真正 rewind；两者分开计时。

### 核心数据

`UndoJournal`、`UndoOp`、`TextUndo`、`SemanticTransaction`、`DirectBranch`。

### 正确性测试

- 嵌套 alternation、repetition 失败、根失败和 ACT 异常恢复入口 Mark。
- 每个 payload 的构造/析构次数匹配，live bytes 在测试 owner 销毁后归零。
- Mark 前 AstNode、AstText、列表和 block 地址保持稳定。
- 被回滚句柄不会出现在最终 root 中。
- synthetic `self`、转义文本、document move 和 closure 持有生命周期。
- rewind 自身不分配、不抛异常。
- 最终 `node_count` 与 capture AST 一致；单调原型不作为该测试的通过版本。

### 性能门槛

undo 正常路径追加成本必须低于它替代的事件写入和 fold 成本。若日志使收益消失，先比较紧凑 op 流；仍无收益则停止 Lua 全图适配。

## 11. S5：yueshi parser 与 lexer 垂直切片

### 目标

在真实文法上验证直接 AST 和 Token 产物，形成是否替换主路径的最终工程证据。

### 11.1 Parser

1. 新增显式实验 ParserMode，现有 capture 保持参照。
2. 第一遍使用 `diag_none + direct` 构造 AstDocument。
3. 根识别失败或未到 EOS 时销毁第一遍产物，以 fresh Context 执行请求 Diag 的 `recognize`，不执行 ACT。
4. ACT 异常按新契约立即抛出，不进入第二遍诊断。
5. 适配 Lua 实际使用的 ChoicePlan、公共前缀、chain、SeparatedList 和 RuleLoop。
6. AST、span、文本所有权和 closure owner 保持有效。

### 11.2 Lexer

1. 在 parser 直接路径证明有效后实施。
2. `+token` 直接形成最终 `vector<StreamToken>`。
3. TextStore 修改进入同一输出事务。
4. numeral、字符串、注释和操作符复用现有扫描/trie/lexicon。
5. `EscapeError` 按直接 ACT 立即异常语义处理；用定向测试确认期望的错误分类。
6. Token 输出、消费位置和 lexical error sentinel 与指纹契约一致。

### 核心数据

parser 使用 `DirectContext<ParserUser, AstTransaction>`；lexer 使用 Token/TextStore 事务。两者独立实例化和验收，不共享一个无类型的全局 value variant。

### 正确性验收

- corpus/micro/error/recovery 的现有适用测试。
- tree/capture/direct 在迁移期比较成功 Token/AST 和消费位置。
- full/single 第二遍诊断一致。
- 未到 EOS、根失败、ACT 异常和 Context 重用。
- AST 节点数、列表元素、文本引用和 document/closure 生命周期。
- bytecode 编译仍通过现有 capture backend；本阶段不改变 bytecode/VM 性能口径。

### 性能验收

- quick 只作功能和指纹检查。
- 正式采用 8 轮 AB/BA × 20 迭代、固定核、同二进制自对照。
- 同时报告 lex、parse-ast、frontend-ast 和定向 micro。
- 官方 Lua 继续作为同轮工程参照，不与内部 phase 跨轮拼接。
- 独立内存报告事件/undo 峰值、列表容量、AST retained 和进程峰值。
- 只有 corpus 端到端时间或内存有稳定收益，才讨论默认化。

## 12. S6：LR 与剩余能力

### 目标

消除最终统一 API 的能力断点，同时防止内部回退悄悄改变 ACT 契约。

### 12.1 简单 LR 直接值

直接 LR 的难点不是 seed/grow，而是 move-only seed 在失败增长轮中的恢复。可研究受限 `SeedFlowPlan`：

```cpp
template<class T>
struct SeedLoan {
    T* origin;
    std::optional<T> loan;
    // 失败且尚未被 ACT 消费时 move 回 origin；接受增长时 commit
};
```

首版只允许静态证明成立的形状：

- seed 经透明 sequence/choice 传递；
- suffix 失败前没有中间 ACT 消费 seed；
- 只有完整 tail 成功且位置确实增长后，才把 seed move 给归约 ACT；
- 失败增长轮恢复 seed slot；
- ACT 异常终止解析，无需恢复旧 seed。

覆盖 `lr-sum/lr-span` 后再评估相互 LR。复杂相互 LR 继续使用 CaptureRecord seed 图，不作为简单 SeedLoan 的隐式回退。

### 12.2 复杂 LR 的公开语义选择

若复杂 LR 仍需最终图 fold，有两种可接受结果：

1. 为复杂 LR 设计直接值协议，使 ACT 契约统一；或
2. 保留名称明确的 capture LR 入口，说明其不同执行时点和能力。

目标 `parse` 不在内部无提示切换两种 ACT 契约。最终是否能删除全部 CaptureRecord，由这一阶段决定。

### 12.3 Skipper

- 复用绑定后的 Skip 模式和 skipper 双实体。
- skipper 内部强制 Drop。
- skipper 的谓词、quiet、位置和诊断行为与原识别一致。
- 不能把 skipper 开关存成会污染 memo/规则身份的运行期全局状态。

### 12.4 Recovery 与去 Tree 诊断

当前 recovery 诊断从最终 TreeNode 生成。删除 Tree 前需要独立接受路径日志：

```cpp
struct RecoveryEvent {
    std::uint32_t rule_id;
    Span span;
    std::uint32_t diagnostic_index;
};

struct RecoveryJournal {
    std::vector<RecoveryEvent> events;
    // 分支 Mark 截断；只有最终接受路径进入 Context::diagnostics()
};
```

它只保存恢复诊断，不恢复通用语义事件日志。必须覆盖嵌套恢复、放弃分支、谓词、排序和重试位置。

### 12.5 ConsumingFold 与 memo

- ConsumingFold 若无法保证回溯时恢复 move-from 输入，可在新 API 中明确删除该入口，或以后用延迟索引移动实现。
- Tree 删除后，全规则 packrat 随之退出主路径。
- 选择性 memo 由专门的高重算/病态文法驱动，不能为了旧 Tree 兼容性恢复全规则 memo。
- 无 memo PEG 的指数最坏情况继续写入设计文档。

## 13. S7：公开 API 替换与删除顺序

### 13.1 迁移顺序

1. 将新代码和 yueshi 主路径切到 `parse_direct/recognize_direct`。
2. 完成目标命名迁移：`parse_direct → parse`、旧 bool `parse → recognize`。
3. 更新 RULE/ACT 文档，说明投机执行和立即异常。
4. 更新 `DESIGN.md` 中 TreeNode、memo 快照、最终树恢复诊断和 fold 相关不变量。
5. 更新 README、CHANGELOG、测试和 perf 驱动目标。
6. 最后才删除无调用方的实现。

### 13.2 各组件独立删除门槛

| 组件 | 删除前必须满足 |
|---|---|
| 公开 `parse_tree`/TreeNode 执行器 | 无公开调用方；recovery 不再依赖最终树；yueshi ParserMode::tree 已迁移 |
| 非 LR `SemanticEvent/EventLog` | AST、Token 和纯识别均走 direct；无其他事件消费者 |
| `capture_fold.h` | 普通 ACT 不再从事件或 CaptureRecord fold，且保留的 semantic backend 不再引用 EventCursor |
| `semantic_fold.h` | BytecodeBackend 已迁移到直接 backend，或旧 bytecode 事件入口明确删除 |
| `CaptureRecord` | 复杂 LR 已有直接值实现；否则保留为内部 LR 专用结构 |
| Tree memo/NodePool/TreeNode arena | Tree 执行器和公开树均删除，其他 Context 功能不依赖这些成员 |
| ConsumingFold | 有替代实现或明确 API 删除记录 |

### 13.3 BytecodeBackend 是独立依赖

当前 `yueshi/include/lua/bytecode_backend.h` 及多个 bytecode 源文件直接使用 `fold_semantic_rule` 和事件游标。不能用 AST direct 的成功推断这些代码已经可删事件日志。

有两种迁移结果：

- 实现直接 SemanticBackend，让规则在识别期接收已构造子值；或
- 暂时保留 `semantic_fold.h + EventLog` 供 bytecode 使用，主 AST 路径仍可使用 direct。

第一种才能最终删除全部事件设施。第二种不妨碍先删除公开 Tree，但文档必须如实说明 capture 事件仍被 bytecode 使用。bytecode 迁移以正确性为主，不扩大本项目的 bytecode 性能目标。

### 13.4 删除后的测试 oracle

迁移期以 tree/capture 差分为参照。删除后保留：

- 小型文法的显式期望值、动作顺序和异常测试；
- 固定 Token/AST/诊断指纹；
- 消费位置、Abort、cut、分页和 LR 测试；
- 事务构造/析构和地址稳定性测试；
- generic 与 frontend 自身同轮对照。

旧执行器留在 git 历史中，不为了测试永久保留第二套生产执行路径。

## 14. 总体验收矩阵

### 14.1 正确性

- Match/Fail/Abort、cut/commit/attempt、输入位置。
- ordered choice、公共前缀、nullable、零宽重复。
- ACT 局部成功调用、投机调用、立即异常、post-order。
- move-only、非默认构造、异常析构和 Context 重用。
- Build/Drop 依赖闭包、recognize 零 ACT、predicate 零 ACT。
- 连续/分页、full/single、quiet 和失败重算。
- 简单/复杂 LR、seed 恢复和最终值。
- skipper、recovery、文本所有权、document/closure 生命周期。

### 14.2 性能

- 每个原型先跑 quick；性能候选才跑正式固定核 AB/BA。
- generic：JSON、typed-arith、LR、memo revisit，以及列表和长标量定向负载。
- frontend：corpus、expr/stat/list/numeral/error 定向负载。
- 同轮自对照和指纹通过才接受收益；绝对时间不与历史轮次拼接。
- ACT 次数和事件数下降只作归因。

### 14.3 内存

分别采样：

- allocated bytes 与 allocation calls；
- 实时高水位；
- undo/事件各自峰值；
- 最终 AST/Token retained；
- 列表 size/capacity/waste；
- 进程 WS/Private；
- 失败和异常展开后的 live bytes 归零。

### 14.4 构建

只在 MSVC Release 验收。前端大翻译单元继续串行构建，记录：

- 编译时间与编译峰值内存；
- `/bigobj`、C1202 和模板深度风险；
- direct Build/Drop 双实例增长；
- 对象文件和最终二进制大小；
- 优化器内联造成的栈帧变化。

## 15. 风险与预先约定的应对

| 风险 | 早期信号 | 应对 |
|---|---|---|
| 直接值 ABI 抵消 fold 收益 | S1 栈槽、move 和小型时间退化 | 换 ABI；仍无效则停止 |
| 投机 ACT 做额外工作 | discarded values/actions 占比高 | 改善静态计划；不隐藏额外构造 |
| vector 扩容抵消事件删除 | list capacity 和分配 calls 上升 | 单独优化列表；必要时重新评估主路径 |
| undo 比事件更贵 | undo bytes/time 高于事件写入收益 | 比较紧凑 op 流；仍无效则停止 |
| Build/Drop 模板膨胀 | 编译峰值和对象规模明显上升 | 拆翻译单元、限制双实例，不引入 any |
| ACT 新语义不易使用 | 异常/副作用定向用例难以表达 | 在 API 替换前修订契约；不静默改变 |
| 复杂 LR 无法统一 | SeedLoan 不能覆盖相互环 | 保留明确的 capture LR 入口和内部 Record |
| bytecode 阻塞事件删除 | custom_fold 仍依赖游标 | 独立迁移 backend，或保留事件组件并如实记录 |

## 16. 与既有优化路线的关系

直接语义原型优先于进一步扩张非 LR 事件优化。若 S3/S4 成功，16 字节事件、ScalarSpanPlan 和非 LR GraphRef 将不再必要；若原型失败，它们仍是低风险备选。

以下工作不受直接语义成败影响：

- AST slab 分配快路径；
- 高重算负载的选择性 memo；
- 通用诊断 Context 的延迟分配；
- 静态计划稳定后的 AOT；
- 词法扫描占主导负载上的 SIMD。

这些方向继续依据独立测量推进，不混入第一次直接语义收益归因。

---

## 17. 实施记录与门槛结果（MSVC Release）

本节记录实际落地代码、与第 4–13 节设计稿的实现差异、各阶段实测结果和停止/保留决定。性能数字均为 MSVC `19.51.36260`、Core i5-1340P、进程固定逻辑处理器 0（High 优先级、防待机）的 Release 测量；通用 capture/direct 对比采用 `peglib_bench_none.exe` 同二进制 AB/BA。不同轮次的绝对时间不相减。

### 17.1 代码与文件映射

| 文件 | 本次落地内容 |
|---|---|
| `include/peglib/direct.h` | 直接语义内核：`DirectMatch`、`DirectResult<T>`（含 void 特化）、`DirectSlot<T>`、`DirectDemand`、`DirectStats`、`DirectContext`（第 4 模板参数 `TrackCut`，默认 false）、`DirectBranch`、`DirectOutputPlan`、内部静态计划执行与 `detail::run_direct_context` |
| `include/peglib/transaction.h`（新增） | 8 字节 `UndoOp`、`TextUndo`、`UndoJournal`、`SemanticMark` 与模板 `SemanticTransaction<Backend>`；回滚只调用 Backend 的析构/弹块/缩文本操作，不分配内存 |
| `include/peglib/grammar.h` | 声明实验入口 `parse_direct`（返回 `optional<rule_result>`，根结果非 void）与 `recognize_direct`（返回 `bool`），各含 `(rule, ctx)` 和 `(ctx)` 两种重载 |
| `include/peglib.h` | 包含 `direct.h` |
| `include/peglib/context.h` | 只新增只读查询 `consuming_fold_active()`（供入口显式拒绝 ConsumingFold） |
| `include/peglib/capture.h` | `CaptureRulePlan` 增加只读 `expression()`/`choice_plan()` 访问器；`capture_trie_run` 上下文参数泛化为只要求 `.input` 指针（capture 调用方行为不变） |
| `yueshi/include/lua/ast.h` | `ChunkedStore` 增加 `prepare_block_for_next`、`drop_last_empty_block`、`pop_last_value`、`release_last_block`；新增 `detail::AstUndoBackend`（全局逆序 `destroy_value`/`release_block`/`restore_text`） |
| `yueshi/include/lua/parser_grammar.h` | `make_ast` 和新的 `doc_add_text` 通过 `if constexpr (requires ...)` 在编译期选择 `c.direct_make_output` / `c.direct_add_text`（仅 tracked DirectContext 具备）；现有 capture 调用走原 `doc->make` / `doc->add_text`，无新增运行期分支 |
| `test/direct_test.cpp`（目标 `peglib_direct_test`） | S1–S3 契约与差分测试：局部 ACT/回溯析构、post-order 与左到右、move-only/非默认构造/const-ref ACT、整体失败但局部 ACT 已执行、立即异常与同 Context 重用、Abort 传播、零宽重复、Build/Drop 依赖闭包与 predicate Drop、prefix 只构造一次、列表/循环/trie/RegularScan/左右 chain、cut/commit/attempt（full/single/none）、分页 `FileSource`、谓词超集精确消费、能力编译期拒绝与 ConsumingFold 运行期拒绝、`DirectStats` |
| `test/transaction_test.cpp`（`peglib_transaction_test`） | 小型多类型块 arena 的全局逆序回滚、Mark 前地址稳定、文本回滚、构造抛异常 guard、自定义 `operator new` 计数验证 rewind 零分配 |
| `test/ast_undo_test.cpp`（`peglib_ast_undo_test`） | `AstDocument` slab 块释放、node_count/payload 字节复原、synthetic `"self"` 文本与 store 创建回滚、文档移动后句柄有效；direct 回溯 AST 与 capture 的 `node_count` 及 AST 哈希一致 |
| `test/yueshi_direct_test.cpp`（`peglib_yueshi_direct_test`） | 真实 `LuaParser`/`LuaLexer` 上 `parse_direct`、`recognize_direct`、tracked `AstUndoBackend` 与 capture 的 AST S 表达式、Token 字段、full/single 诊断和 `EscapeError` 即时异常契约对照 |
| `test/perf/direct_abi_bench.cpp`（`peglib_direct_abi_bench`） | S1 三种 ABI 探针（禁用增量链接并输出 MAP 代码尺寸） |
| `test/perf/transaction_bench.cpp`（`peglib_transaction_bench`、独立分配跟踪目标 `peglib_transaction_memory`） | S4 同进程轮转交错计时（消除分批调用漂移）与独立 `allocated_bytes`/`calls`/`live_peak`/`retained` 采样 |
| `test/perf/bench.cpp`、`generic_pinned.ps1`、`test/CMakeLists.txt` | 新增 `peglib_bench_none`（`PEGLIB_BENCH_DIAG_NONE`）、`--executor direct`（保留默认 full/single 输出键集合不变）、TSV 追加 `consumed`/`counters` 列；`generic_pinned.ps1` 支持 `Kind=direct`、`Policy=none`；增加 typed 纯识别、列表、长标量 direct/capture none 配对行与对应内存用例 |

### 17.2 与设计稿的实现差异

1. **物理 ABI 选择 `DirectResult<T>`（`std::optional<T>`）**：按第 4.1 节默认值实现并保留，依据见 17.3。序列内部不逐子项构造中间 `std::tuple`：`direct_seq_step` 用转发引用包把已构造的局部 optional 值沿调用栈传给末端 continuation，ACT 在末端一次性 `std::apply`/展开移动；普通非序列父项仍得到标准 `expr_result_t<Ctx, E>` 形状。
2. **`TrackCut` 编译期策略而非入口只限 cut-free**：入口 `AllowCut` 已开放内建 `cut`/`commit`/`attempt`。`TrackCut = !capture_cut_free_v<G, Tag>`：cut-free 文法完全编译掉 cut 作用域并使用轻量 `DiagnosticFrame`；含 cut 或未知作用域效应的文法使用与 `capture_simple_rule` 一致的 `LRFrame`/`cut_depth` 边界和 cut scope。测试覆盖 full/single/none 下 cut/attempt 与 capture/tree 的一致性。
3. **左递归判定独立于 capture 的未知叶子保守规则**：`capture_sparse_v` 对未登记自定义叶子保守判为可左递归。direct 已通过 `DirectSupport` 要求自定义叶子经 `peg::direct_custom_leaf<E>` 显式 opt-in，因此入口改用 `direct_left_reentry` 做左边缘重入分析（含可空序列头穿透与规则环 Seen 屏障），opt-in 自定义叶子不会因此被迫退回其他执行器。
4. **能力拒绝方式**：
   - 编译期 `static_assert`：可达左递归、文法带 `PEG_SKIPPER`、可达规则带 `PEG_RECOVER`、未 opt-in 的自定义表达式/叶子、跨文法规则引用。`parse_direct` 还要求根规则结果非 void。
   - 运行期显式 `throw std::logic_error`：进入入口时检测到活动的 `ConsumingFold` guard。
   - 没有任何能力不满足时静默回退到 capture 的路径。复杂 LR/skipper/recovery 继续使用原有具名入口（见 17.6）。
5. **自定义叶子支持**：未登记自定义表达式拒绝；特化 `direct_custom_leaf<E>` 的叶子直接调用 `e.parse`，传播 `aborted`，值用 `E::fold`（支持 `LeafSpan`/`EventLeaf` 或栈上临时 `TreeNode`，不额外建 arena 节点）构造。
6. **`DirectStats` 为归因工具**：公开 `parse_direct`/`recognize_direct` 使用空统计策略（`EmptyDirectStats`，编译期消除计数代码）；测试/归因可通过 `detail::run_parse_direct_stats` / `run_recognize_direct_stats` 获取 `rule_evaluations`、Build/Drop 规则数、`actions_called`、`action_exceptions`、`choice_*` 和列表 size/capacity 累计字节。

### 17.3 S1：三种结果传递 ABI 探针

探针在同一小型投机回溯表达式 DAG（含 `rule` ACT 回调、`alt`、`seq`、`plus`）上比较，带计数移动/析构的结构体 `ProbeVal` 输出三模式共同 `value=4012`、`ok=1`：

| ABI | 三次运行“组内最佳批次”的中位数（ms） | 5 组批次的移动构造次数 | 析构计数 | 入口包装 / 核心求值函数尺寸（非增量链接 MAP） |
|---|---:|---:|---:|---|
| `DirectResult<T>`（`optional`） | **0.00548 ms**（三次 0.00815 / 0.00548 / 0.00529） | **2,020,000** | 14,090,000 | 32 B / 752 B |
| `DirectSlot<T>` out 参数 | 0.00795 ms（慢约 45%，三次均慢于 optional 中位值） | 12,070,000（6 倍） | 24,140,000 | 112 B / 908 B |
| 栈上闭包 continuation（固定函数指针 + 闭包地址） | 0.00827 ms（慢约 51%） | 0（原地构造后按右值引用传递） | 12,080,000 | 48 B / 556 B |

结论：保留标准 `optional` 物理 ABI，符合第 4.1 节默认。一个重要的构建教训是：**直接编写嵌套泛型 lambda 的模板 continuation 探针**在 MSVC 上编译超过 6 分钟、单 `cl.exe` 内存约 4.5 GB 仍未完成（手动终止）；改为 defunctionalized 的非模板栈闭包 + 固定函数指针后约数秒编译完成。后续若再研究 continuation，只能使用固定闭包布局并严格限制跨规则展开，不能依赖跨调用点的泛型 lambda 嵌套。

### 17.4 S3：完整静态计划与第一次保留门槛

已复用的识别计划（与 capture 同一静态分析或同一计划对象，不另造 FIRST/文法绑定）：`StaticInfo` FIRST 预检、`CaptureChoicePlan`（direct/group/no-match/generic 与跳过项 `First::fail` 补记）、公共前缀事实分解（`prefix_probe` 对未知谓词/matcher/自定义/commit 抛 `CapturePrefixUnsupported` 后回退有序路径；prefix 只求值一次，候选 suffix 各自回滚，suffix 成功后才 move prefix 值）、`SeparatedListPlan`、`DirectRuleLoopOk`（复用缓存的 `CaptureRulePlan` body/choice 表）、literal trie（直接复用 `capture_trie_run` 走输入数组）、`RegularScanPlan`（仅 `!diagnostics_enabled` 且连续无 skipper 时扫描，之后直接调入口 ACT）、多层左右 operator chain（值直接归约，各级 ACT 的 span/参数形状与 fold 一致，rhs 普通失败回滚操作符消费且不补记额外 ops `First::fail`）、标量循环（`tok(single_leaf)` 先精确扫描计数再 `reserve(count)` 填值）、重复/optional 的非 nullable FIRST 预检（避免循环终止处多开子规则帧）。

#### 通用 benchmark 方案与可复现命令

`peglib_bench_none.exe` 编译 `Ctx = Context<..., diag_none>`：

- `--executor capture` 输出 capture 在 `diag_none` 下的既有行（`capture-recognize/diag_none`、`capture-ast/diag_none`），另含 `numeric-list`、`long-scalar-num` 和 `typed-arith-rec`（`TypedArith` 纯识别）的 capture none 对照行。
- `--executor direct` 输出 direct 行（`direct-recognize/diag_none`、`direct-ast/diag_none`），`mode` 字段同时含执行器与诊断策略。
- `pair` 相同的 capture none / direct none 行由 `verify_results` 检查 `semantic_digest`（根值或列表元素、成功/失败状态及消费/报告位置摘要）一致；`diagnostic_digest` 在同一策略内比较；TSV 另含 `consumed`（canonical 消费位置）和 `counters` 预留列。
- 正式配对脚本（固定核 0、High、防待机、8 轮 AB/BA × 20 内层迭代、前后括号校准与 5% settle 漂移重测、同轮自对照）：

```powershell
powershell -File test/perf/generic_pinned.ps1 `
  -New build-perf-msvc/test/Release -Kind direct -Policy none `
  -Modes json,ast,memo -Rounds 8 -Iterations 20 -Out <out-dir>
```

内存采样用独立目标 `peglib_bench_memory.exe`（全局 `operator new` 计数/字节/实时高水位，结束时要求被测对象释放后 `live_bytes == 0`）与未插桩的 `peglib_bench_rss.exe`（进程 PeakWorkingSet/PeakPagefile），经 `generic_memory.ps1` 每用例独立进程运行并 join。

#### 已观测到的结果与迭代（最终以第 17.7 节收尾轮汇总表为准）

- **首次完整 S3 门的真实反馈**：小值 `typed-arith` 有效输入约快 7%–11%，长标量与纯识别收益突出，但 `numeric-list` 一度慢 1.615x。归因到失去 repetition count 后 `+tok` 边扩容边推字符（capture 先计数再一次 reserve）和列表最终容量从精确 800 退化为几何 1024。修复后：`+tok` 先扫描计数再 reserve、无 count 成功列表在 `capacity != size` 时重排到精确容量（separated `rest` 额外 `+1` 以容纳 ACT 首部插入），列表 allocation calls 从 1,537 降到 **828**（capture 为 **830**），累计分配从 138,232 B 降到约 **56.6 KB**（约 -59%），列表实时高水位从 136,524 B 降到约 **38 KB**（约 -72%），retained 精确恢复为 **29,415 B**（与 capture 完全相同），列表时间收敛到约 1.18x–1.19x（仍略慢）。
- **最强收益区间是 typed 文法的纯识别 `Drop`**：`recognize_capture` 即便不 fold 也会为非 void 规则/值叶子写 SemanticEvent 并在回溯中截断；`recognize_direct` 在 `diag_none` 下完全不写事件、不建帧日志以外的输出。首轮正式测量（8 轮 AB/BA × 20）`typed-arith-rec` 时间比 **0.193x**（0.257 ms 对 1.327 ms，逐轮 0.176–0.197，自对照 -0.8%/-0.6%），失败输入 **0.181x**（0.170 ms 对 0.939 ms）。独立内存采样中 typed-arith 识别峰值实时内存从 **2,437,187 B 降到 22,976 B（-99.1%，即只剩 Context 自身固定基线）**，累计分配从 2,442,275 B（317 次）降到 **22,976 B（9 次）**，进程 PeakWorkingSet 7.19 MB → 4.50 MB、Private 4.00 MB → 1.17 MB。
- 投机代价如实可见：非前缀共享且局部 ACT 构造堆分配较多的失败输入（如 `typed-arith-failure` 的 AST Build）direct 比 capture none 慢约 23%–30%，因为 capture 在识别失败时从不执行 fold/ACT，而 direct 在局部成功时已构造了随后被丢弃的语义值。

### 17.5 S4：通用事务、`AstDocument` undo 与门槛决定

**正确性**：`SemanticTransaction<Backend>` 在小型多类型 slab arena 与真实 `AstDocument` 上均通过验证：

- 嵌套 Mark 严格 LIFO；同类型 `destroy_value` 总先于该类型的 `release_block` 执行（全局逆序保证同类型最后构造者最后被析构）；
- Mark 前 `AstNode` 指向的 slab 元素地址在后续块释放/新块分配后不变（块内 `vector` 预留固定 `block_capacity`，外层 `vector` 移动块头不移动元素缓冲）；文档 `unique_ptr` move 后句柄和 `AstText` 仍有效；
- 回滚后 `doc.node_count()` 和 `payload_bytes` 精确恢复，synthetic `TextStore` 新建和 `add_decoded` 扩展都能恢复（不新建时 `reset_store` 释放整个 auxiliary store；预先存在的 `TextStore` 的 `AstText` 通过 `TextRef` 偏移寻址，不受 vector 扩容影响）；
- 新块登记失败立即删空块；T 构造后日志登记失败立即析构并 `pop`；文本登记两步操作具备异常回滚；自定义 `operator new` 计数验证正常 rewind **0 次堆分配**；
- direct 回溯分支与 capture 的最终根 AST 哈希及 `node_count` 一致。

**S4 性能与内存门（故意去掉前缀共享以迫使 750 个投机 AST 节点真正被丢弃和重建）**：

同一 `AstDocument`、同一文法、内嵌 Win32 固定核 0/High 优先级、12 轮三模式轮转交错（每轮 20 次迭代）采样，结果稳定（相邻 capture 自对照比 1.008）：

| 指标 | capture（diag_none 事件 + fold） | direct 单调原型（无 undo 日志、不回滚） | direct + `AstUndoBackend` 真回滚 |
|---|---:|---:|---:|
| 每次解析时间中位 | **0.2207 ms** | 0.3342 ms | 0.3544 ms |
| 同轮 `b/a` 比值中位 | 1.0 | 1.512x（区间 1.362–1.663） | **1.607x**（区间 1.483–1.703） |
| 总分配字节（独立计数进程） | 419,539 B | 199,797 B | 263,865 B（比 capture 少 37%） |
| 分配调用次数 | 2,188 | 2,966 | 3,002 |
| 实时高水位 `live_peak_bytes` | 389,645 B | 146,150 B | **136,909 B**（比 capture 少 65%） |
| 结束时 retained（含 Context 基线） | 89,871 B | 118,335 B（残留 750 个不可达节点） | **89,871 B**（与 capture 完全一致） |
| 最终 arena 节点数 / 根 AST 哈希 | 2,101 / 一致 | 2,851 / 根哈希一致（含不可达残留） | 2,101 / 与 capture 完全一致 |

**按第 10 节门槛作出的决定：停止 Lua 全图 direct AST 默认适配（不推进 S5 默认 parser/lexer AST 替换）。** 理由非常明确：

1. 连**不写任何 undo 日志、不做任何回滚**的单调原型都比 capture 事件+fold 慢约 **51%**（同轮比值中位 1.512x）。因此 direct AST 慢的主因不是 `UndoOp` 日志写入（日志本身相对单调原型只增加约 4%–6% 时间，`mono/undo` 比值中位 0.948），而是**在知道最终接受路径之前执行局部 AST/vector 构造并分配 arena 对象**。把 8 字节 `UndoOp` 换成更紧凑的 op 流无法弥补单调原型本身的约 0.11 ms/parse 时间赤字。
2. 撤销日志在内存上确实有效（实时峰值 -65%、累计分配 -37%、retained 与 capture 精确一致），但它在单调原型上本来就有 -27% 的实时峰值优势，真回滚进一步回收不可达节点到精确 retained。时间大幅回退而内存改善，不满足第 10 节“日志成本低于所删工作”和替换 Lua 默认 AST 路径的条件。
3. 已落地的 `SemanticTransaction`、`AstUndoBackend` 和 tracked `DirectContext` 保留为**已测试的可选事务能力**，供局部或调用方自有低投机文法使用；`ParserMode` 默认路径和 capture AST 主路径保持原样。

### 17.6 S5–S7 与 LR/skipper/recovery 的门槛决策

按第 2.3、12、13 节的完成定义逐项核对：

| 项目 | 决定与证据 |
|---|---|
| S5 Lua parser/lexer 默认路径 | **不默认替换**。遵守 S4 停止规则；`ParserMode::tree/capture` 与 `LexerMode` 行为不变。实验入口 `LuaParser::parse_direct`、`LuaLexer::parse_direct`、`recognize_direct` 已接入并通过与 capture 的 AST S 表达式、Token、诊断和事务对照测试。 |
| yueshi 现有 `diag_none` 失败后的第二遍诊断重算 | **保留 `recognize_capture`，不改用 `recognize_direct`**。虽然自制对照程序中 `recognize_direct` 与 `recognize_capture` 在测试样例上的 full/single 位置、期望项和 `Diagnostic` 完全一致（`parity ok=1`），但 `diag_full` 下 LuaParser 大前缀晚期失败重算 direct 仍慢约 1.5–1.8 倍（预检补齐前约 7–8.8 ms vs 3.7–4.7 ms；补齐重复 FIRST 预检后约 5.6–6.7 ms vs 3.2–4.5 ms）。诊断帧密集负载上 capture 稀疏事件规则帧更便宜。 |
| S6 复杂 LR / 简单 LR / skipper / recovery / memo | 实验 direct 入口**显式拒绝**可达 LR、skipper 和 recovery（编译期静态错误），运行期拒绝活动 ConsumingFold。不实现 LR 内嵌 `SeedLoan` 隐式回退：复杂/简单 LR 继续使用具名的 `parse_ast_capture`（LR 链接 seed 图）或 tree `parse_ast`；其 ACT 契约（最终接受路径执行）与 direct 不同，不能在同一 `parse` 名下静默切换。Tree 全规则 memo 也保留给 tree 执行器。 |
| S7 公开 `parse`/`recognize` 改名与删除 Tree/Event/fold | **本次不做**。第 2.3 节完成定义和第 13 节删除门槛要求统一能力、默认语义等价与全量性能/内存收益；S4 全图 AST 时间门未过，LR/skipper/recovery 也未在 direct 下统一。因此保留 `parse_direct`/`recognize_direct` 为清晰命名的实验入口，不改名旧 `parse`。 |
| `TreeNode` / `SemanticEvent` / `capture_fold.h` / `CaptureRecord` | **全部保留**。公开 `parse_tree`、LR capture、recovery 诊断仍依赖它们；`yueshi` 的 `BytecodeBackend` 与 bytecode lowering 仍直接调用 `fold_semantic_rule` 和事件游标（第 13.3 节依赖未消除）。 |
| 后续若重启 direct AST 主路径 | 必须先消除投机 ACT 的**非接受路径堆/AST 构造**（例如只针对静态证明纯构造且不产生中间堆 vector 的规则、或局部前缀已证明不会回退的子图），在单调原型本身先稳定赢过 capture AST 后再加 undo；不能靠调小 `UndoOp` 重复投入。 |

### 17.7 收尾正式验收轮汇总（全部测试通过后，机器空闲时顺序执行）

**构建与测试口径**：MSVC `19.51.36260` Release。先在 `PEGLIB_BUILD_BENCHMARKS=OFF`、
`PEGLIB_BUILD_YUESHI=ON`、`PEGLIB_BUILD_TESTS=ON` 下串行构建 `ALL_BUILD`（`-- -m:1`）并运行完整 CTest
（`-C Release -j 1`）：`ALL_BUILD` 成功，**CTest 72/72（100%）通过**（含全部 compile-fail、warnings-as-errors、
configure/subproject 检查、peglib/yueshi 单元测试与 Lua 官方语料、VM 和 bytecode 套件；基准可执行文件按设计不注册为 CTest）。
随后打开 `PEGLIB_BUILD_BENCHMARKS=ON` 显式构建 direct 相关基准目标（不重复构建 `yueshi_frontend_bench` 的三份独立全前端副本），
机器无其他编译/基准负载时依次运行正式计时和内存采样。

- 主测试与新增测试可执行文件复核：`peglib_test` 300 用例 / **108,381** 断言通过；`peglib_direct_test` 15 用例 / **990** 断言；
  `peglib_transaction_test` 2 用例 / **33** 断言；`peglib_ast_undo_test` 2 用例 / **135** 断言；`peglib_yueshi_frontend_test`
  10 用例 / **173** 断言；`peglib_yueshi_direct_test` 5 用例 / **584** 断言（真实 Lua 文法实验入口、tracked `node_count` 与
  AST S 表达式对照、`EscapeError` 契约）；`peglib_yueshi_compat_test` 81 用例 / **1,884** 断言，全部 0 失败。
- full/single 既有基准二进制 `--mode ast` 下 `--executor capture` 对 `--executor direct` 的共享行（`typed-arith`、
  `typed-arith-failure`）：`peglib_bench.exe` 和 `peglib_bench_single.exe` 的 `semantic_digest`、`diagnostic_digest`、
  `consumed` 及计数全部相等。

#### 通用 direct 对 capture `diag_none` 正式同轮配对（`direct-final-gate`）

命令：`generic_pinned.ps1 -New build-perf-msvc/test/Release -Kind direct -Modes json,ast,memo -Policy none -Rounds 8 -Iterations 20`
（固定核 0、High、防待机、5% settle/括号漂移重测、两侧自对照、preflight 11 对 `semantic_digest` 全部相等）。
比值均为同轮 direct/capture（小于 1 表示 direct 更快）：

| pair | capture `diag_none` 中位 ms（范围） | direct 中位 ms（范围） | direct/capture 时间比 | 逐轮比值范围 | capture / direct 自对照变化 |
|---|---|---|---:|---|---|
| `json-wide-rec`（void 识别） | 0.445 (0.438–0.584) | 0.433 (0.421–0.518) | 0.974x | 0.745–1.177 | +0.8% / -0.9% |
| `json-deep-rec` | 0.087 (0.081–0.096) | 0.092 (0.090–0.101) | 1.053x | 0.957–1.214 | +3.4% / -3.0% |
| `json-unclosed-rec` | 0.424 (0.415–0.433) | 0.414 (0.395–0.505) | 0.978x | 0.925–1.197 | +1.4% / +1.0% |
| `json-mid-failure` | 0.215 (0.211–0.222) | 0.206 (0.201–0.210) | 0.959x | 0.932–0.989 | -2.1% / -1.8% |
| `typed-arith`（小值 AST Build） | 1.960 (1.918–1.986) | 1.751 (1.727–1.787) | **0.893x** | 0.874–0.926 | -0.2% / +0.3% |
| `typed-arith-failure`（失败 Build） | 0.955 (0.924–1.006) | 1.174 (1.141–1.207) | 1.229x（回退） | 1.184–1.274 | +0.4% / +1.0% |
| `typed-arith-rec`（typed 纯识别 Drop） | 1.331 (1.292–1.448) | 0.255 (0.244–0.411) | **0.192x** | 0.179–0.313 | +2.3% / +1.2% |
| `typed-arith-rec-failure` | 0.938 (0.916–0.982) | 0.173 (0.163–0.305) | **0.185x** | 0.175–0.323 | +0.8% / +0.7% |
| `numeric-list`（分隔列表） | 0.056 (0.054–0.067) | 0.067 (0.063–0.068) | 1.191x（略慢） | 0.995–1.253 | -0.5% / +2.4% |
| `long-scalar-num`（长标量 Build） | 0.193 (0.175–0.197) | 0.037 (0.036–0.046) | **0.191x** | 0.185–0.259 | -1.3% / -1.0% |
| `memo-revisit`（Drop） | 0.914 (0.905–0.930) | 0.757 (0.732–0.763) | **0.828x** | 0.800–0.842 | +1.5% / +0.3% |

注：`typed-arith-rec` 两项各有一轮 direct 离群高点使逐轮最大值到 0.31–0.32，其余轮全部在约 0.18–0.20，中位比值的自对照噪声在约 ±2%。`json-deep-rec` 的比值接近自对照噪声边界（±3%），不作为收益结论。

#### 同轮独立内存对照（每用例独立进程，`generic_memory.ps1`）

非 quick 输入；`retained` 在 `ctx` 存活作用域内采样（含 Context 固定基线 22,976 B），退出后驱动断言 `live_bytes == 0`。进程峰值为未插桩 RSS 目标：

| 配对 | 指标 | capture none | direct | 变化 |
|---|---|---:|---:|---|
| `json-wide-capture/direct-none` | 累计分配 / 次数 / 实时高水位 | 22,976 B / 9 / 22,976 B | 22,976 B / 9 / 22,976 B | 持平（void 事件本就不写事件） |
| `typed-arith-capture/direct-none`（AST） | 累计分配字节 | 2,582,548 B | 422,633 B | **-83.6%** |
| 同上 | 实时高水位 `live_peak` | 2,497,243 B | 169,358 B | **-93.2%** |
| 同上 | retained / 进程 Private 峰值 | 22,976 B / 4.17 MB | 22,976 B / 1.38 MB | retained 不变；Private **-66.8%** |
| `list-capture/direct-none` | 累计分配 / 分配次数 | 138,232 B / 830 | 56,627 B / **828** | 字节 **-59.1%**，次数持平略少 |
| 同上 | 实时高水位 / retained | 136,524 B / 29,415 B | 37,982 B / 29,415 B | 峰值 **-72.2%**，retained **精确相等** |
| `typed-arith-rec-capture/direct-none`（纯识别） | 累计分配 / 次数 | 2,442,275 B / 317 | 22,976 B / **9** | 字节 **-99.1%**，次数 **317 → 9** |
| 同上 | 实时高水位 | 2,437,187 B | **22,976 B** | **-99.1%**（只剩 Context 基线，零事件分配） |
| 同上 | 进程 WS 峰值 / Private 峰值 | 7.35 MB / 4.02 MB | 4.64 MB / 1.19 MB | **-36.9% / -70.4%** |

#### S2：Build/Drop 双实例编译规模与编译成本

同一文法（`test/perf/direct_compile_probe.cpp`，含 number/name/paren/neg/factor/op/term/expr/list/root 规则与 ACT）用 `cl /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8 /bigobj /c` 分别编译两种模式、各跑两次（15 ms 间隔采样编译进程 `WorkingSet64` 峰值）：

| 实例化模式 | 编译耗时（两次） | 编译进程峰值 WS | `.obj` 字节 |
|---|---|---:|---:|
| 仅 Build（`parse_direct`） | 3.543 / 3.545 s | 255.0 / 260.8 MB | **2,001,523 B** |
| 仅 Drop（`recognize_direct`） | 3.147 / 3.091 s | 251.8 / 254.6 MB | **1,489,341 B**（比 Build 少 25.6%） |
| Build + Drop 同时实例化 | 3.721 / 3.811 s | 258.3 / 261.4 MB | **2,717,564 B** |

双实例 `.obj` 比 Build 单独实例化大 **35.8%**，但比分别编译两份再相加（3,490,864 B）小 **22.1%**（同 TU 公共辅助实例合并）；
编译峰值内存仅增加约 **1%–2%**，时间增加约 **6%**，无 `/bigobj` 溢出、`C1202` 或模板深度问题。S2 构建门槛通过。

#### 最终保留与停止总结

- **保留为公共实验 API**：`parse_direct`（局部 ACT 契约的 `Build`）与 `recognize_direct`（全图 `Drop` 纯识别），以及
  `DirectContext`/`DirectBranch`/`DirectOutputPlan`/`DirectStats` 和可选输出事务（`SemanticTransaction<Backend>`、
  `AstDocument` tracked 构造）。默认推荐用于**纯识别 Drop**（typed 文法 5x 级时间与 -99% 事件峰值内存优势）及经同轮验证的轻量标量场景。
- **按门槛不做默认迁移或删除**：Lua 默认 parser/lexer AST 仍走 capture；`parse`/`parse_ast*`/`parse_tree` 不改名、不删除；
  `TreeNode`、`SemanticEvent`/`EventLog`、`capture_fold.h`/`fold.h`、`CaptureRecord` 与 tree memo 全部保留；复杂 LR/skipper/recovery 的契约边界保持具名入口显式区分。
