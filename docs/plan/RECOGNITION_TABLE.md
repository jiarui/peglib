# RecognitionTable：统一识别、packrat 与 SemanticActions

状态：分支 `perf/recognition-table`；**R0、R1、R2 与 R3 已实施**（R0–R2 记录见第 12–15 节历史快照，R3 接口定稿、LR/诊断能力与门禁实测见第 16 节及 §3–§10），R4–R5 未实施。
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

公开 API 已围绕 `G::parse` 与 `G::recognize` 收敛。R3 已删除 `ACT(name)`、旧 `parse_*` 公开入口及失去依赖的 Tree/capture/direct/fold/transaction 组件与 7 个旧头文件（清单见 §16.4）。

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

- 相对已删除的历史 capture 执行器，仍有识别记录和后置归约，收益主要来自更少的记录、分配和间接访问；
- 相对已删除的历史 direct 执行器，写表、memo 查询和归约是额外工作，确定性轻量语义可能回退；
- 默认 packrat 提供固定文法下的线性识别上界，但无重访输入仍需支付查询与存储成本。

旧 tree 在 `memo-revisit` 中把 matcher 调用从 34,017 降至 2,001，却仍比无 memo capture 慢约 4 倍。这证明旧 tree 的哈希、规则帧、诊断合并和 TreeNode 图常数高，不能用来否定新的轻量 memo。

因此重构阶段不设置“每一步必须快于 capture/direct”的硬性能门。先完成语义正确性、能力覆盖、内存安全、API 和代码规模迁移；随后重新建立 benchmark，以新基线决定后续优化。

## 3. 公开 API

### 3.1 一个 `parse` 族与两个 `recognize` 入口

文法用单参宏 `struct PEG_GRAMMAR(Name) { ... };`（等价于 `struct Name : ::peg::grammar<Name>`），或手写 `struct Name : peg::grammar<Name>`；**没有 `NodeType` 参数**。公开入口只有 4 个 `G::parse` 与 2 个 `G::recognize`（声明在 `grammar.h` 的 `peg::grammar<Derived>` 成员上，定义体在 `parse.h`；`<peglib.h>` 默认包含二者）：

```cpp
// 1) 识别并 seal 发布最终接受路径的 RecognitionTable，不执行 Actions。
auto parsed = G::parse(ctx);                  // ParseResult<G, StartTag, Ctx>
auto parsed_at_rule = G::parse(G::rule, ctx); // ParseResult<G, Tag, Ctx>

if (parsed) {
    auto ast = parsed.reduce(ast_actions);    // 直接返回 R（非 optional）
    auto ir  = parsed.reduce(ir_actions);     // 同一 sealed 表可复用
}

// 2) 捷径：识别 + 直接从工作表根归约（不 seal、不复制表）。
auto value = G::parse(ctx, actions);          // std::optional<R>（R=void 时为 bool）
auto value_at_rule = G::parse(G::rule, ctx, actions);

// 3) 只验证：Drop 语义 body（body_count/BodyStorage 恒 0），保留识别 memo。
bool ok = G::recognize(ctx);                  // Drop 表随调用结束释放
bool ok_at_rule = G::recognize(G::rule, ctx);
```

`ParseResult<G, Tag, Ctx = detail::default_rule_context_t<G>>`（`parse.h`）拥有 seal 后的 RecognitionTable 与根 EntryRef，并通过内部 `ActionContext` 保存输入上下文指针；第三模板参数默认 `SemanticInputContext<grammar_element_t<G>>` **仅供默认构造空结果对象（`ParseResult<G, Tag> empty;`）与纯类型查询占位**——`SemanticInputContext` 只有 `value_type`，没有 `mark()`/`input_size()`，不能通过三参构造绑定真实 `Context`，不同 `Ctx` 特化之间也没有隐式转换构造。`G::parse` 返回时总是推导为真实传入的 `Ctx`；手写接收可 `reduce` 的结果必须写 `auto`/`decltype` 或完整 `ParseResult<G, Tag, 真实Ctx>`，不能靠省略 `Ctx` 从 `G::parse` 赋值。它是 move-only 的，默认构造即失败态，公开接口为：

```cpp
using grammar_type = G;
using tag_type = Tag;
using input_context_type = Ctx;

ParseResult();                                                     // 空/失败态
ParseResult(RecognitionTable&& table, EntryRef root, Ctx& input) noexcept;
explicit operator bool() const noexcept;                          // 根有效且 status == match
EntryView root() const noexcept;
RecognitionView view() const noexcept;
const RecognitionTable& table() const noexcept;

template<class Actions>
auto reduce(Actions& actions);                                    // 返回 R（R=void 时返回 void）
```

- `reduce(actions)` 对失败或默认构造的结果抛 `std::logic_error("peglib: ParseResult::reduce on failed parse result")`；`R` 不要求默认构造。它**没有** `action_context()` 访问器；Actions 通过 hook 的 `ActionContext&` 参数取得输入上下文。
- 捷径 `G::parse(ctx, actions)` 在 `R` 非 void 时返回 `std::optional<std::remove_cvref_t<R>>`（失败 `std::nullopt`），`R` 为 void 时返回 `bool`（失败 `false`）。
- EntryRef 是稳定下标，`EntryView`/`EntryCursor`/`EntryRange` 是只读非 owning view。移动 `ParseResult` 不使 EntryRef 失效（`is_nothrow_move_constructible_v<ParseResult>` 成立）；view 的生命周期不超过 `ParseResult` 和输入 Context。
- `Context` 类型为 `peg::Context<CharT, UserData = void, Diag = diag_full>`，支持 `diag_full`/`diag_single`/`diag_none` 三种策略；连续内存、token 序列和分页 `FileSource` 均走同一识别器。Context 拥有输入、位置和诊断；语义输出由 Actions 或调用方拥有。识别失败返回空结果，Actions 一次也不运行。
- **约束由函数体固定文案 `static_assert` 承载**（而不是可 SFINAE 探测的 `requires`）：`TypedRuleFor<G, Tag, Actions, Ctx>` 只保留为类型查询 concept。`parse`/`recognize` 上的 `requires (!detail::is_rule_handle_v<std::remove_cvref_t<Ctx>>)` 仅用于区分 `(ctx, ...)` 与 `(G::rule, ctx, ...)` 重载。固定 `static_assert` 文案见 §16.1 表。
- 已删除的公开名称不再保留：`parse_table`、`parse_with`、`parse_ast_*`、`parse_tree`、`parse_direct`、`recognize_*_capture`、`parse_semantic_capture`、`parse_string`、`parse_recognition`、`recognition_grammar`、`recognition_leaves`。`<peglib/parse.h>` 可独立包含（自带 `Context` 与 `grammar`），`<peglib.h>` 也已完整包含全部新 API。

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
    struct NumberReducer {
        long long operator()(peg::Span, std::vector<char> digits);
    };
    struct ExprReducer {
        long long operator()(peg::Span, long long first, CalcRest rest);
    };

    NumberReducer reducer(Calc::number_tag) { return {}; }
    ExprReducer reducer(Calc::expr_tag) { return {}; }
};

CalcActions actions;
auto value = Calc::parse(ctx, actions);
```

规则 Tag 是 `reducer(Tag{})` 的编译期分派键，不在热路径使用 virtual。Actions 对象可以持有输出文档、诊断或代码生成状态；也可以写单个 `template<class Tag> auto reducer(Tag)` 配 `if constexpr` 返回显式 `-> R` 的 lambda（详见 §8.2 的 selector 与捕获契约）。

RULE 保留识别表达式。可选 rule-local `RULE(name, T)` 结果类型锚点与 Reducer 静态种子只用于异构 typed Actions 的递归类型推导和参数检查，不影响识别或 memo key。`PEG_GRAMMAR` 为单参宏 `PEG_GRAMMAR(Name)`，不设 grammar-wide NodeType；规则宏只有 `RULE(name)`/`RULE(name, T)`，动作全部外置到独立 Actions 对象。R0 用递归文法验证了大部分规则可省略显式局部类型标注，无种子的纯类型循环仍可用局部锚点或 Reducer 种子破环（§12.5.3）。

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

    RuleLookup lookup_or_open(RuleId, std::size_t position);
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
    EntryRef root_;
};
```

辅助数组成员不改变“单表核心”模型：

- EntryStorage 保存 RecognitionEntry；
- BodyStorage 保存每个 entry 已接受的连续 BodyItem；
- MemoBuckets 只保存 EntryRef；
- ScratchStack 只保存活动规则的直接子项，空间为 O(开放规则深度和参数)；
- ScopeStack 只保存 alternation/repetition/predicate/commit 状态，空间为 O(作用域深度)；
- LR 与失效控制冷数据（活动 LR head 起点 `m_lr_head_starts`、entry 轮次 `m_entry_round`、惰性失效阈值表 `m_invalidated_from` 等）单独保存；纯非 LR 识别不分配 `m_invalidated_from`。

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
    EntryFlags flags;          // 状态、memo_linked、lr_seed、lr_reentered 等
};
```

memo key 已包含在：

```text
(rule, source_begin)
```

memo answer 已包含在：

```text
(flags 中 status_mask 的状态, source_end, body range)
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

- 普通规则 miss 时追加 evaluating entry 并链接到 memo bucket；LR 生长候选走 `open_lr_candidate`（见 §7.3），**不提前入桶**；
- 每个版本 entry 本身只经历一次 `evaluating → match/fail/abort` 原地终态发布，已发布终态与 BodyItem 永不改写；
- LR seed/grow 不改写已发布 entry：每次有效生长产生新版本 entry，经 `MemoBuckets::replace` 把桶内原 best 槽位换成新 best（新 entry 接管链指针、`memo_linked` 与 `lr_seed`；`m_size` 不变；旧版本退为未链接普通 entry，其已发布终态与 body 保持完整，仍可由已持有它的父 body `child` 引用读取）；
- 桶内任意时刻同一 `(rule, source_begin)` 至多一个 memo-linked entry（当前 best 版本）；
- `invariants_hold()` 与 `MemoBuckets::invariants_hold()` 校验桶链无环与桶归属、`memo_linked` 计数和 `m_memo.size()` 一致、未链接 entry 的 `memo_next` 为 nil 且无 `lr_seed`、`m_entry_round`（若非空）与 `m_entries` 等长、非 `match` entry 的 `body_count == 0`、`match` body 切片不越界、`m_root` 为 `match`，并验证 **`evaluating` entry 总数与开放 scratch 帧数严格相等且每帧 `entry` 互不重复**（即每个 `evaluating` entry 恰有一个开放 scratch 帧，包含尚未入桶的 LR 候选——候选在正常 `break`/`return` 前必定先以严格增长 `succeed` 或 `fail` 发布终态并释放 `RuleFrameGuard`；异常展开时由 `RuleFrameGuard` 析构 `fail` 关帧 + 清 `lr_seed`/`lr_reentered` + `unlink_from_memo` 及 `LrBestFlagGuard` 清 `best` 标志兜底，局部 catch 后同样成立）；
- EntryRef 是 checked 32 位下标，跨 append 只保存 EntryRef，不保存 vector 元素引用或裸指针；
- RuleId 使用 grammar-local 下标（按文法内首次分配顺序，进程内同文法同号），不使用跨文法进程全局语义序号；
- 布局为 **`RecognitionEntry` 28 B、`BodyItem` 16 B**（均有 `static_assert(sizeof(...))` 与 `trivially_copyable` 断言）；位置/下标/偏移经 `detail::checked_u32` 检查，达到 32 位上限抛 `std::length_error`，绝不截断。

### 6.3 BodyItem

BodyItem 逻辑上承载：

```text
子规则 EntryRef
值叶 source span
choice winner / branch end
repetition / optional count 与范围
```

void 叶子、sequence、predicate 和透明结构不记录。Actions 看到的是 RULE entry，BodyItem 由静态归约计划解释。

**R1 落地的精确布局契约（Build 与 Drop）**：

- `BodyItemKind` 在末尾新增 `group`（原有枚举数值不变；`BodyItem` 仍为 16 B、`trivially_copyable`）。`BodyItem::group(begin, end)` 的 `first()` 为 0，区间由 `range_begin()`/`range_end()` 读取。
- `BodyItemShapeKind`（`rule_plan.h` 的 `body_item_shape_v<E>`）描述单个静态子表达式匹配一次向**所属规则 entry 的 body** 追加多少项：
  - `one`：子规则 `rule_ref`（无论子规则 body 是否 void）或值叶 `tok_t`/`tok_lit_t`/`matcher_t` —— 恰好 **1 项**（分别为 `child` 或 `leaf`）；
  - `zero`：void 标量叶、`lit_t`、`eol`/`eof`/`eps`、`cut`、谓词 `!e`/`&e` —— **0 项**；
  - `variable`：`seq`/`alt`/`star`/`plus`/`times`/`opt` 组合子；`commit`/`attempt` 对子项 shape 透明转发。
- 所有控制头**位于其区间之前**，区间下标（含 `branch_end`）一律相对**所属规则 entry 自身 body**（`seal` 移动 body 后无需改写内部下标）。设游标在 body 下标 `k` 处读取头项，下一兄弟项位置记为 `next`：
  - `child`/`leaf`：项本身即内容，消费 1 项，`next = k + 1`（`leaf` 区间即 `[source_begin, source_end)`）；
  - `choice` 在 `k`：`winner()` 为原分支下标，`branch_end()` 为胜者切片右端；胜者项为 `[k + 1, branch_end())`，`next = branch_end()`；
  - `optional` 在 `k`：`count()` 为 0 或 1，`range_begin() == k + 1`；内层项在 `[range_begin(), range_end())`，`next = range_end()`；
  - `repetition` 在 `k`：`count()` 为成功轮数，`range_begin() == k + 1`，`next = range_end()`。区间 `[range_begin(), range_end())` 内布局按子表达式 `BodyItemShape`：
    - `one`：恰好 `count()` 个 `child`/`leaf` 项（`range_end - range_begin == count`）；
    - `zero`：空区间（`range_begin == range_end`），无轮内项；
    - `variable`：紧密相邻平铺的 `count()` 个迭代组，每组形如 `[group 头][本轮内层项]`；`group.range_begin() == 组头下标 + 1`，本轮内层项在 `[group.range_begin(), group.range_end())`，下一组组头在 `group.range_end()`，最后一组 `group.range_end() == repetition.range_end()`。
- `seq` 子项、透明包装与谓词不额外包装。`alt` 只把胜者分支的项留在 `choice` 头之后（失败分支的 scratch 项全部 rewind 清除）；`opt` 未匹配时仍写 `optional(false, k+1, k+1)` 头；`repetition` 的轮数在零消费无进展终止前也会把本轮已匹配的一次计入 `count`（与 legacy `repeat_parse` 顺序一致）。
- **Build 与 Drop**：Build（`recognize_into_table<..., Build=true>`）按上表写 BodyItem，`succeed` 把当前规则帧切片移入 `BodyStorage`；子规则匹配成功后在其父帧只推 1 个 `child`（由 `recognize_rule` 统一在新算 `succeed` 后或 memo `match` 命中后各推一次，body 不复制，命中前已弹掉子规则自己的帧）。Drop（`Build=false`，含公开 `G::recognize`）**不推任何 BodyItem**，`body_count` 与 `BodyStorage` 保持 0，但 `RecognitionEntry` 照常缓存 `match`/`fail`/`abort` 状态与 `source_end` 供 packrat 命中。
- **R2 消费游标规则**：R2 静态归约计划按静态未绑定表达式类型沿 `EntryRange` 前进游标：遇 `rule_ref` 读 1 个 `child` 进入子 entry（R2 再按子规则归约类型决定是否映射为参数），遇值叶读 1 个 `leaf`（token/字符/`Span` 按叶类型解释），遇 `zero` 项不推进；遇 `choice`/`optional`/`repetition` 直接跳到对应 `branch_end()`/`range_end()`（其中 `variable` 重复逐组校验 `group` 区间）。R1 单测用这一游标的消费模拟器对所有 Build 成功样本断言“恰好消费到 body 末尾、零剩余项”并递归校验 `child`。

## 7. 表上的 packrat、回溯与 cut

### 7.1 规则识别与 memo 发布

`lookup_or_open` 返回 EntryRef、当前状态和本次调用是否负责求值：

```text
lookup_or_open(rule, pos)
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

诊断摘要与 memo 联动（`context.h` 的 `DiagnosticFrame`/`FailureSummary`）：非重入规则打开时挂接 `RuleDiagGuard` 与规则摘要帧，结束时把本次求值与重算摘要合并后 `rec_publish_summary` 存到 entry，并在每次 memo 命中（`match`/`fail`/`abort`）或 LR 重入返回时 `rec_replay_summary` 重放到当前调用方诊断栈；`peg::Context` 的 `FailureSummary` 含 `pos` 与 `FailureSet`（`diag_full` 为期望集合，`diag_single` 为单元素集合，`diag_none` 无诊断状态，`diagnostics_enabled` 为 false 时编译期消除）。

### 7.2 回溯

RecognitionTable::Mark 只含：

```text
input_position + scratch_size + scope_depth
```

rewind 恢复活动状态，不通过 `EntryStorage.resize()` 覆盖 memo 仍可能引用的 entry。entry 是否继续有效由 memo、活动 scratch、evaluating/LR 帧和最终根可达性决定。

### 7.3 cut 与 repetition floor

cut/commit 是 RecognitionTable 操作：

- 更新 ScopeStack 的 reach/floor 和 cut 标志；
- 删除不再可达的 memo bucket 链接，清除对应 entry 的 `memo_linked` 标志与 `memo_next`；
- 保护 evaluating entry、带 `lr_seed` 的 entry、活动 scratch frame 与其中 `child` 可达的 entry 以及接受根 `m_root`；
- repetition 接受一轮时推进 floor；
- 父 Actions 仍需的 body 不能因输入 floor 前移而删除；
- cut 不执行 Actions，也不意味着整个根解析不会失败。

不在每次 cut 全表扫描，也不维护逐 entry refcount。解除桶链接的 entry 仍可由父 body 的 `child` 正常引用，不可达投机 entry 在 seal 时统一丢弃。

若识别期峰值需要下降，后续采用摊销分块 mark/sweep：根来自活动 scratch、evaluating/LR 帧和有效 memo entry；只有整个块无存活对象时释放。容量上限如果驱逐仍可重访的答案，必须明确放弃严格 packrat 线性保证。

**R1 落地细则**：

- **scope cut/floor 即时更新，memo 桶链接摊销清除**：`cut()` 先执行 `ScopeStack::apply_cut` 并更新各 scope 的 `cut`/`floor`，随后做摊销检查；`iteration_matched(end)` 推进 rep scope 的 `start`/`floor` 后同样做摊销检查。摊销条件与 `Context` 相同（`m_memo.size() >= 2 * m_swept_memo_links + 64`），另有公开 `sweep_memo_below_floor()` 可随时显式调用并返回摘除的链接数。
- **为什么摊销挂在 cut/floor 推进点而不挂在 `lookup_or_open`**：真实识别器保证 `lookup_or_open` 的查询位置永远 `>= lowest_reach()`（不变量 I9），而原始 `RecognitionTable` API 允许测试/调用方在没有开放 scope 时手工在低位位置查询 memo（R0 单测即如此）。挂在 `cut()`/`iteration_matched()` 等真实 floor 推进事件上既让识别期链接数摊销有界，又完全不改变 R0 表级接口语义。
- **保护对象与无分配摘除**：`sweep_memo_below_floor()` 先收集、排序去重受保护的 `EntryRef`（`m_root`、所有开放 scratch frame 的 entry、当前 `m_scratch` 中所有 `child` 项引用的 entry——**分配在碰桶链之前完成，分配失败不改变任何链**），随后调用非分配、`noexcept` 的 `MemoBuckets::unlink_below(floor, entries, protected_sorted)` 单趟原地拼接摘除 `source_begin < floor` 的桶链接；`unlink_below` 内部还无条件跳过 `status == evaluating` 与带 `lr_seed` 标志的 entry。摘除只清 `memo_next` 与 `memo_linked`、扣减 `m_size`，**绝不修改 entry 的 status/span/body，也不缩小 `EntryStorage`/`BodyStorage`**；已有父 body `child` 仍能读到完整子 entry 与 body，不可达投机 entry 留待 `seal` 可达性复制时丢弃。`invariants_hold()` 与 `MemoBuckets::invariants_hold()` 在 sweep 后均成立。
- **分页 `release_before`（R3 已接入）**：`RecognizerContext::cut()` 在 `table->cut()` 后、以及 `iteration_matched(end)` 在摊销 sweep 实际摘除链接后，若 `input->rec_release_before(std::size_t{})` 可调用（`peg::Context` 提供，`FileSource` 后端实现分页释放）即调用 `input->rec_release_before(table->lowest_reach())`。`lowest_reach()` 取 `m_scopes.lowest_reach(m_position)` 与 `m_lr_head_starts` 最小值的较小者——`m_lr_head_starts` 由 `LrHeadStackGuard` 在每个 LR head 求值期间压入/弹出其 seed 起点（O(活动 head 深度) `uint32` 元素），保证分页释放 floor 绝不越过任何仍活动 LR head 的 seed 起始页。
- **非 LR `evaluating` 重入**：普通非 LR 规则（`rec_may_left_recurse<G, Tag>()` 为 false）遇到 `lookup_or_open` 的 `reentrant()`（`status == evaluating`）按**种子失败**处理，返回 `MatchStatus::fail`（不动开放帧、不改该 entry、不推 `child`、输入停在原位置）；外层开放规则继续跑其余分支并原地 `succeed`/`fail` 发布自己的终态，纯循环干净失败不爆栈。`rec_may_left_recurse<G, Tag>()` 为真的规则走 `recognize_lr_rule` 的版本化 Warth 协议（下述）。

**R3 版本化 Warth LR 协议**（实现于 `recognizer_rule.h` 的 `recognize_lr_rule` 与 `recognition_table.h`/`recognition_memo.h`）：

1. **anchor 开桶与种子求值**：顶层 miss（`lk.owns_evaluation()`）把 `anchor`（已入桶的 evaluating entry）标 `lr_seed` 并清 `lr_reentered`，压入 `LrHeadStackGuard(pos)`，整个 head 只持有一个 `RuleDiagGuard`（单一 `DiagnosticFrame` 摘要生命周期，`history` 跨轮累积工作摘要，候选轮重开前只清 `dframe.working`），随后求值规则体一次作为 seed：
   - 若 seed 期间该 head 被重入（左递归路径重入 `anchor`），重入方在 `lookup_or_open` 命中 `evaluating` 时调 `mark_lr_reentered`（置 `lr_reentered`）、重放当前 summary、位置复位为 `pos` 并返回 `fail`（这就是 seed 失败分支的来源）；
   - seed 成功则 `succeed(anchor, end1)`（**原地唯一一次终态发布**）作为初始 `best`；若 `lr_reentered` 为 true 且 `end1 > pos`（非零宽左递归）进入 grow 循环；若 `lr_reentered` 为 false 或零宽直接以 seed 为最终结果；
   - seed 失败/中止时，abort 先 `note_invalidation(pos)`，再 rewind 并 `fail(anchor, final_status)`，走 `finish_failure`（`end_lr_head` 清 `lr_seed`/`lr_reentered` 并盖章轮次、发布最终摘要并返回失败）；失败 anchor 仍留在 memo 桶中（作为已发布 `fail`/`abort` 答案），但若因 abort/阈值被判定过期则在下一次查找时惰性摘除。
2. **候选轮不入桶、独立切片**：每轮 grow 前 `rewind(body_mark)` 并复位 `pos`，调 `table->note_invalidation(pos)`（递增 `m_lr_round`，首次惰性分配 `m_entry_round` 与 `m_invalidated_from`，记录阈值 `m_invalidated_from[pos] = m_lr_round` 并更新 `m_min_invalidated_pos`），再 `open_lr_candidate(rule_id, pos)` 追加新 `evaluating` entry 并打开自己的 scratch 帧——**候选不链接进 `MemoBuckets`、也不复用 `best` 的 body/scratch 区间**（独立 `cand_mark` 与 `RuleFrameGuard`），因此候选期间对 `(rule, pos)` 的递归重入命中的仍是桶内当前 `best`（已 `succeed` 的上一轮 best 版本），而不是未完成的候选。
3. **候选终结与桶内 best 原子换入**：只有**被采纳为严格增长新 best** 的候选才先 `succeed(cand, end_pos)` 发布 `match` 终态并释放帧守卫；未增长与 `fail` 候选走 `rewind(cand_mark)` + `fail` 关帧，`abort` 候选在 `note_invalidation(pos)` 后 `fail(cand, abort)`：
   - 候选 `match` 且 `end_pos > last_pos`（严格增长）：先 `succeed(cand, end_pos)` 再释放 `RuleFrameGuard`，随后调 `table->replace_memo(best, cand)` → `MemoBuckets::replace` 在改链前完成全部校验与前驱查找，再非分配 `noexcept` 拼接，把桶内 `old_best` 位置原位换成已发布 `match` 的 `cand`，转移 `memo_linked`/`memo_next`/`lr_seed`，`m_size` 不变；随后 `refresh_entry_round(cand)` 把 `cand` 在旁路 `m_entry_round` 中盖章为当前 `m_lr_round`。更新 `best`/`last_pos`、发布新 best 摘要并继续下一轮；
   - 候选 `match` 但未增长（`end_pos <= last_pos`，含固定点与回退轮）：**不调用 `succeed`、不向 `m_body` 追加这份不会被任何父 `child` 引用的候选 body**，而是直接 `rctx.rewind(cand_mark)` + `table->fail(cand, MatchStatus::fail)` 关帧并 `guard.release()`，使该候选成为未入桶、`body_count == 0`、无 `lr_seed` 的孤儿 `fail` entry 后 `stop`（桶内保留更长的旧 `best`；seal 按可达性丢弃该孤儿 entry，`parse` 捷径工作表也不残留死 body 切片，`m_body` 严格等于所有 `match` entry 的 body 拼接）；
   - 候选 `fail`：rewind `cand_mark`、`fail(cand, fail)`、`stop`；
   - 候选 `abort`：`note_invalidation(pos)` 后 `fail(cand, abort)`，并 `replace_memo(best, cand)` 用 `abort` 版本替换桶内 best 槽位（`replace` 允许 `match` 或 `abort` 新 entry），走 `abort_head` 以 `abort` 结束整个 head。
4. **结束与根/父帧发布**：grow 正常结束时复位位置到 `last_pos`，调 `end_lr_head(best)` 清除 `lr_seed`/`lr_reentered` 并 `refresh_entry_round(best)` 重盖章最终 best 的轮次（保护它不受本 head 生长过程中记录的自身 `pos` 阈值影响），发布最终摘要并 `rec_replay_summary`；若当前无开放父规则（`open_rule_count() == 0`）`set_root_ref(best)`；Build 下若存在父开放规则只推 **1 个**最终 `best` 的 `child`（父 body 不引用中间生长版本，中间版本若被其他已缓存子 body 引用则自然保留在图中，seal 时按真实 `child` 引用去重共享）。**异常展开清理**：`RuleFrameGuard` 异常析构 `rewind` + `fail` + 清 `lr_seed`/`lr_reentered` + `unlink_from_memo`（覆盖 seed anchor、SCC 内层 LR 子 head 的 anchor 与生长候选——它们失败关帧时都会被摘掉桶链，若不同时清 `lr_seed` 会违反 `MemoBuckets::invariants_hold` 的“未链接且无 `lr_seed`”条件）；同时 head 级 `LrBestFlagGuard`（记录 `table` 与 `best` 局部变量地址，析构幂等清 `lr_seed`/`lr_reentered`）在正常路径 `end_lr_head` 后是空操作，在异常路径**只清标志而不调 `refresh_entry_round`**，使未完成生长的半成品 `best` 保持旧轮次（小于本轮开头 `note_invalidation(pos)` 刚写入的阈值），下次 `lookup_or_open` 命中时由 `stale_memo_entry` 懒惰摘除重算，绝不把半成品当完整答案返回，也不会因残留 `lr_seed` 永久豁免失效与 sweep。
5. **兄弟 memo 阈值懒惰失效与幸存者重盖章**：LR 生长期间在 `pos` 记录的阈值会使**在阈值之前生成、且位于 `pos` 之后位置开 entry 的非 `evaluating`、非 `lr_seed` 兄弟答案**过期——判断由 `stale_memo_entry` 在 `lookup_or_open` 命中时懒惰完成：仅当 `m_invalidated_from` 非空且查询 `position >= m_min_invalidated_pos` 时查找 `m_invalidated_from[e.source_begin]`，若 entry 的 `m_entry_round[ref] < threshold_round` 则在服务任何命中前 `unlink_from_memo(found)` 并作为 miss 重算；在当前轮次内新生成或经 `refresh_entry_round` 重盖章的幸存 entry 满足 `round == m_lr_round`（不小于该轮记录的阈值 `m_lr_round`），正常命中。`m_entry_round` 是表内与 `m_entries` 平行增长的 `vector<uint32_t>`（只在首次 `note_invalidation` 时物化；`m_invalidated_from` 是 `unique_ptr<unordered_map<uint32_t, uint32_t>>`，首次阈值才分配），因此**不增加 28 B entry 头字段，纯非 LR 规则不支付 LR 冷容器分配**。经 `recognize_into_table` 抛出异常时外层 `catch` 调 `table.clear()` 整表重置并调 `rec_reset_summaries()` 恢复输入摘要与报告位；在 `detail::rec::recognize_rule` 外层局部 catch 且表未清空时，帧与 `best` 的 `lr_seed`/`lr_reentered` 已由上述守卫清理，半成品 `best` 由阈值懒惰淘汰，故 `invariants_hold()` 亦成立（专测 `local catch without recognize_into_table`）。**R4/R5 优化记录（4b，暂不实施代码）**：`m_invalidated_from` 的 key 只会是 LR head 起点 `pos`（三处 `note_invalidation` 均传 head `pos`），键集合通常很小，但一旦有 head 生长过且 `m_min_invalidated_pos` 降到低位（例如 0），之后整个非 LR 尾部输入的所有 memo 命中（`position >= m_min_invalidated_pos`）都会多付一次 `unordered_map::find`。R4/R5 可用无分配的 64 位 Bloom mask 成员或小型有序 key 缓存先做预检（假阳性再回退 map 查找，假阴性必须为零），并以混合 LR/非 LR 配对基准验收（记入 `TODO.md` Open 6；`m_entry_round` 物化属当前代际设计固有部分）。

## 8. 表发布与语义归约

### 8.1 三种入口的不同物化成本

- `G::parse(ctx, actions)`：直接从根 EntryRef 归约，随后释放整个表，不复制最终表；
- `G::parse(ctx)`：`seal(root)` 生成只含最终接受路径的不可变 RecognitionTable；
- `G::recognize(ctx)`：Drop 语义 body，memo 只保留识别状态、终点和诊断摘要。

显式 `parse(ctx)` 始终保留一个根 entry，即使该规则在普通静态计划中本可透明省略。

seal 从根沿 BodyItem 做可达性遍历：

- 复制最终可达 entry/body；
- 释放 memo buckets、scratch、scopes 和不可达投机 entry；
- 处理共享子树（同一 entry 被多个引用位置共享时只复制一份 entry/body，多个 `child` 指向同一个新 `EntryRef`）；
- seal 后 ParseResult 不保留 packrat 工作区。

**R2 落地的精确契约与线性三段实现**：早期草稿曾照搬 GC 式 `visiting/done` 三态栈与环检测，评审后按契约前提精简——`push_child` 要求子 entry 已是 `match` 终态、`succeed` 之后 entry/body 不可变、`rewind` 不动 `m_entries`/`m_body`，故 body 引用图天然按规则完成时间构成 DAG，无需 `visiting` 状态或环检测（注意 entry 数字下标分配于 `lookup_or_open` 打开时而非 `succeed` 完成时，父下标可小于子下标，但 `invariants_hold` 与视图都不要求拓扑下标顺序）：

1. **标记可达**：`remap` 初始全 nil，非 nil 即“已入栈去重”标记；用 `todo` 栈（非递归，无 C 栈深度风险）从 `root` 线性扫描每个可达 entry 的连续 body 切片 `[body_begin, body_begin+body_count)`，把其中的 `child` `EntryRef` 入栈（保留一行 `child.value() < m_entries.size()` 边界检查以防御裸 `push_body` 手工构造表，正常识别走 `push_child` 已校验）。body 内 `choice`/`repetition`/`optional` 区间下标相对所属 entry body，原样拷贝即可，不碰其他 BodyItem。
2. **编号与精确分配**：平铺扫描 `i = 0 .. m_entries.size()-1`（新表 entry 顺序即老 entry 下标升序），给活 entry 依次赋新下标 `0..k-1`（`remap[i]` 原地从标记改为最终新 `EntryRef`），同时累加 `body_total`（各 entry body 切片互不重叠，`body_total <= m_body.size()` 不溢出）；随后 `out.m_entries.reserve(k)`、`out.m_body.reserve(body_total)` 各一次精确分配。
3. **顺序拷贝**：按同一老下标升序把活 entry 的 header（`source_begin`/`source_end`/`body_count`/`rule`/新 `body_begin`）与连续 body 切片追加进 `out`；`child` 项仅把 `EntryRef` 换成 `remap[old_child]`，其余 BodyItem 原样拷贝。新 entry 的 `flags` 只保留 `status_mask`（即 `status`），清除 `memo_linked`/`lr_seed`/`lr_reentered`，`memo_next = nil`；`out.m_root = remap[root]`，`out.m_position = root.source_end`，`m_memo`/`m_scratch`/`m_scopes` 保持新表默认空状态，`out.invariants_hold()` 成立。

`seal` 要求 `root` 非 nil、在范围内且状态为 `match`：越界/nil 抛 `std::out_of_range`（经 `check_ref`），非 `match` 根抛 `std::invalid_argument`。`seal` 支持把任意匹配 entry（不要求原下标 0）作为发布根。

### 8.2 typed Actions

typed Actions 按静态 expression type 构造异构参数：

- 固定参数不装箱为 variant；
- 不建立逐规则临时 vector；
- repetition 根据 count reserve；
- move-only 值只沿最终接受路径移动。

**R2 落地的精确契约**（实现于 `semantic_reduce_typed.h`，推导类型代数与不动点分别拆至 `semantic_node_types.h` 与 `semantic_type_deduce.h`）：

typed Actions 的调用契约已定稿为**单入口 `actions.reducer(Tag{})(peg::Span, body args...)`**（第 15 节记录定稿评审与迁移过程）。首轮 R2 曾使用的 `actions.reduce(Tag{}, Span, ...)` 调用形式与 `Actions::template result_type<Tag>` 提示（`ActionResultHint`/`action_result_hint_t`）**已从核心完全删除**，不保留双形态兼容层；固定 `value_type` Actions 的 `reduce<Tag>` 模板 hook 与 `G::parse`/`ParseResult::reduce` 公开入口完全不受影响（`parse.h` 代码零改动）。

- **共享 `Map` 纯查表**：一次顶层归约只实例化一份 `Map = InferenceData<G, RootTag, Ctx, Act>::map`（`RootTag` 即入口规则 `Tag`）；子规则结果类型一律用 `lookup_rule<ChildTag, Act, Map>()` 纯查表，优先级为**固定 `value_type` → `RULE(name, T)` `tag_declared_t` 锚点 → Reducer 静态结果种子（`reducer_seed_box`）→ 当前 `Map`（`find_binding`）**，**绝不**对子规则再实例化 `rule_semantic_value_t` 或展开其它规则 `body()`。`TypedValueReducer` 遍历**未绑定 AST 类型**（`rule_ref` 直接可见，不实例化 `bound_rule` 类体、不访问其成员）；`node_value`/`branch_args_of` 直接特化未绑定 `rule_ref`（`lexeme` 与 `bind_t` 已随 R3 删除）。规则体分支列表 `BodyBranches<Body>` 与 `relax_tag`/`rule_verified`/`TypedValueReducer` 同源（对 `commit<A>`/`attempt<A>` 透明转发）；规则根 `commit(alt)`/`attempt(alt)` 通过 `UnwrapRootControl`/`unwrap_root_control_t` 透明解出内部 `alt` 后切根分支，使静态推导的分支列表与运行时消费的根 `choice` 头完全一致。
- **selector 检测 `TagReducer` 与共享调用结果 `reducer_call_result_t`**（均定义在 `semantic_actions.h` 的 `peg::detail`）：
  - `tag_reducer_t<Actions, Tag>` = `std::remove_cvref_t<decltype(std::declval<std::remove_cvref_t<Actions>&>().reducer(std::declval<Tag>()))>`；selector 不存在或返回 `void` 时 `tag_reducer_t` 为 `void`（Reducer 对象本身不可能是 `void`，故 `void` 在此作为“无 Reducer”哨兵无歧义；`template<class Tag> auto reducer(Tag)` 的 `if constexpr` 链不写 `else` 落到末尾时返回 `void`，自然落入无 Reducer 分支）。`Actions` 统一按 `std::remove_cvref_t<Actions>&` 探测，与 `TypedRuleFor` 的 cvref 归一一致（`TypedRuleFor<..., const Act&>` 与非 cv 一致）。
  - 唯一共享调用结果别名 `reducer_call_result_t<Actions, Tag, Args...>` = `decltype(std::declval<std::remove_cvref_t<Actions>&>().reducer(std::declval<Tag>())(std::declval<Span>(), std::declval<Args>()...))`。**保留 selector 返回表达式的 cvref**（按值 `Red` 在 `declval` 下为右值、返回 `Red&` 为左值、返回 `const Red&` 为 const 左值），因此 `Red` 非 const `operator()` 配 `const Red&` 返回、或 `&` 限定 `operator()` 配按值返回，在静态探测与运行时调用中同样判为不可调用。`RuleReducerInvocable` 定义为 `requires { std::declval<reducer_call_result_t<Actions, Tag, Args...>>(); }`（兼容 `void` 返回与 `NoDef` 非默认构造返回类型）；普通分支 `normal_branch_reduce_box` 与 `separated_list` 的 `branch_outcome` 都用 `std::remove_cvref_t<reducer_call_result_t<...>>` 取 `box<R>`，不再分别手抄 `reduce`/`declval` 表达式。
- **静态 Reducer 结果种子 `reducer_seed_box<Actions, Tag>`**：返回 `box<R>`（`R` 为 `remove_cvref_t` 后的结果类型，**允许 `void`**）或 `no_value`（`box`/`no_value`/`boxed` 已从 `semantic_node_types.h` 下移到 `semantic_actions.h`，完全限定名不变）。提取顺序：
  1. `tag_reducer_t` 为 `void`（无 Reducer）→ `no_value`；
  2. `Red::result_type` 成员别名存在 → `box<std::remove_cvref_t<typename Red::result_type>>`（`result_type = void` 也支持；此分支命中即返回，**绝不实例化 `&Red::operator()` 也不实例化 `operator()` 体**）；
  3. 否则 `&Red::operator()` 存在、无歧义且类型匹配 `MemberFnResult` 的 12 种非 volatile 成员函数指针组合（`""`/`const`/`&`/`const &`/`&&`/`const &&` × 有无 `noexcept`，主模板故意不定义使不匹配形态在 `std::void_t` 内干净替换失败）→ `box<std::remove_cvref_t<R>>`；
  4. 否则（重载无 `result_type`、模板 `operator()` 无 `result_type` 等）→ `no_value`，作为晚期推导 Reducer 走松弛。
  种子与锚点一样**从不进入 `Map`**，`relax_tag` 跳过有非空种子的规则，`lookup_rule` 先查种子再查 `Map`——往 `Map` 添加绑定绝不改变已有锚点或种子的查询结果，格上单调性与最多 `N` 轮收敛证明与 R0 完全一致。用 `box<R>`/`no_value` 而不是 `void` 哨兵表示种子，使 `void` Reducer 可以直接播种 `box<void>`（父 `seq` 经 `value_args` 立即知道它贡献 0 个参数）。种子提取是纯 `consteval` 类型计算，**运行期不会为查类型执行 selector**。
- **`auto` 返回与晚期推导的硬契约**（标准 C++ 无法在取成员函数指针地址后区分显式返回与 `auto` 推导返回，必须按契约约束）：
  1. 有 `Reducer::result_type`：允许模板、重载和 `auto` 返回的 `operator()`，种子提取不碰 `operator()`；
  2. 无 `result_type`、唯一非模板 `operator()`：**必须写显式非 `auto` 返回类型**（lambda 写 `-> R`）。对 `auto` 返回取 `decltype(&Red::operator())` 会强制实例化函数体推导返回类型，可能提前成为种子、因函数体报错形成硬编译错误（不在 `requires` 立即上下文内）或触发递归实例化，**不能**假设它总能干净落入晚期推导；
  3. 无 `result_type`、模板或重载 `operator()`：不提取种子，走晚期松弛；
  4. 晚期 `auto` 函数体仍需对实际探测的 `Args...` 可实例化；若希望错误参数通过 SFINAE 得到“不可调用”，应给模板加 `requires` 约束。
  另外，`result_type` 只避免**种子提取阶段**实例化 `auto` 函数体；后续 `AllBranchesMatch` 和真实归约仍要取调用结果类型，函数体最终仍会被实例化。若 selector `reducer` 自身写成 `auto` 返回，`decltype(a.reducer(Tag{}))` 会实例化 selector 工厂体（不会实例化返回 lambda 的 `operator()` 体），因此 selector 体必须只是轻量构造/返回 Reducer，不得在 selector 体内发起归约。
- **普通透明规则、`ResultOnlyReducer<R>` 与分隔列表回退**：普通透明规则不需要任何 Reducer（不写对应 `reducer` 重载或让 selector 返回 `void` 即可）。无独立种子的**纯透明递归环**（例如 `cyc_a = cyc_b >> ch('x')`、`cyc_b = cyc_a`，两支都是 1 参透明分支，松弛永远诞生不了第一个类型）用 `RULE(name, T)` 或公开的 `peg::ResultOnlyReducer<R>`（`semantic_actions.h`，仅含 `using result_type = R;`）承接：它只给 `box<R>` 种子，`RuleReducerInvocable` 为 false，分支走 `transparent_one`/`transparent_zero`，由 `AllBranchesMatch` 验证透明结果等于种子（支持 `ResultOnlyReducer<void>` 播 `void`；`transparent_zero` 在非 void 种子 `R` 下静态 `branch_outcome` 与运行时均产出 `R{}`，在 void 种子/void 规则下产出 `void`，见 §16.3）；因为 `transparent_*` 模式不调用 Reducer，运行时 result-only selector **一次也不会执行**。反之，若某分支参数/cvref 不满足 Reducer `operator()` 但满足 1 参或 0 参透明回退，该分支按透明处理并通过（见下方验证边界）。
- **统一整图验证 `InferenceData::ok` 与 `rule_box`**（消除首轮的根短路漏洞）：对非固定 `value_type` Actions，`rule_box` 不再因根 `Tag` 自带 `RULE(name, T)` 锚点或种子就提前返回类型，而是统一实例化该顶层查询唯一的一份 `InferenceData<G, Tag, Ctx, Act>`：
  `ok = boxed<decltype(lookup_rule<Tag, Actions, map>())> && AllRulesVerified<G, tags, Ctx, Actions, map>::value`，`Data::ok` 为真时 `rule_box` 返回 `lookup_rule<Tag, Actions, map>()`，否则返回 `no_value`（`TypedRuleFor` 为 false、`rule_semantic_value_t` 无 `::type`；`TypedRuleFor` 仅作类型查询 concept，公开 `G::parse`/`ParseResult::reduce` 的可归约性约束改由函数体内固定文案 `static_assert` 承载，见下条与 §16.1）。`relax_tag` 跳过 `Map` 已绑定、`declared` 非 void、有 Reducer 种子的规则和固定 `value_type`；`rule_verified` 对 `RULE(name, T)` 锚点规则保持 R0 语义返回 `true`（锚点类型由父分支消费参数检查与运行时归约 `static_cast<R>` 检查），对带 Reducer 种子的规则按 `SeedR` 跑 `AllBranchesMatch`，对无种子规则要求 `find_binding` 命中 `Map` 并跑 `AllBranchesMatch`。`InferenceData` 每个 `(G, RootTag, Ctx, Act)` 由编译器特化缓存只实例化一份，运行时所有子规则共享其 `map` 纯查表（固定 `value_type` 在 `rule_box` 与 `lookup_rule` 顶层直接短路，不实例化 `InferenceData`）。
- **验证保证限定到“实际选中的调用模式”**：`AllBranchesMatch` 对每个分支用 `branch_call_mode` 判定该分支实际归类，只对选中模式保证类型一致：
  - 归为 `reduce` 或 `separated_list` 的分支（`RuleReducerInvocable` 为 true）：用 `branch_outcome` 从真实 `reducer_call_result_t` 提取的 `remove_cvref_t` 类型与种子/`Map` 绑定的 `box<R>` 做**严格 `std::is_same_v`** 核对（不玩跨分支 `int`→`long long` 隐式转换漂移）；
  - 归为透明分支（`transparent_one`/`transparent_zero`）的分支：核对该分支透传参数类型或 `void` 与种子/绑定一致。
  **不承诺检查一个从未被任何分支选中的 `operator()` 重载的返回类型**：例如 Reducer 写了 `result_type = long long` 与主分支 `operator()`，另有一个参数类型不被任何分支接受的 `operator() -> double` 重载，只要没有任何分支把它选进 `reduce` 模式，该 `double` 返回类型不会被核对、运行时也不会被调用；若某分支因不可调用而落入透明回退，同样不检查该 `operator()`。这与既有“按分支透明回退”语义一致，是刻意保留的便利而非漏洞（代价是漏写单参数专属 `operator()` 时单参分支会退化成恒等透传，需用户按分支语义自查；`Invalid` 模式在非锚点规则上使 `TypedRuleFor` 为 false）。
- **运行时 selector 执行时机、频率与闭包捕获规则**：运行时只在把某分支归入 `reduce` 或 `separated_list` 并执行到该分支终点调用时，求值一次 `actions.reducer(Tag{})(span, std::forward<Vals>(vals)...)`（`TypedReduceCall` 与 `separated_list` 的 `call_reduce` 共用这一调用点）。此时该分支的所有子规则值已经由 `TypedSeqFold` 从左到右归约完毕（selector 与 Reducer `operator()` 都在子归约之后、按后序发生；固定参数不建 tuple/vector、不装箱、move-only 以 xvalue 传递）；透明分支不执行 selector。要点：
  - selector 应当轻量；selector 若有副作用，会在**每次**相应分支归约时发生（同一密封表重复 `reduce` 会再次执行 selector，不缓存 selector 结果）；
  - 有持久状态的 Reducer 通常返回引用（`Red&` 或 `const Red&`，需与 `operator()` 的 cv 限定匹配），修改直接落在 `Actions` 成员上；按值返回适合无状态 functor，或持有 `this`/上下文指针的轻量 lambda；
  - 按值返回的临时 Reducer 生命周期覆盖 `TypedReduceCall` 内的完整调用表达式（含 `static_cast<R>` 返回值物化）；
  - Reducer 的 `operator()` 不要写 `&&` 限定（按值 selector 与左值引用 selector 下统一按上述 `declval` 表达式探测，不写 `&&` 即可两边一致）；
  - 闭包捕获的准确约束是：**返回的闭包不得引用 selector 的局部变量、形参或其他生命周期短于本次归约调用的对象**。`[&]` 捕获生命周期足够长的外部对象仍然安全，捕获 `this` 或按值捕获指针是推荐写法；
  - 值类别探测与运行时转发一致：静态 `Args...` 用 `std::declval<Args>()`（`Args` 为 `branch_args_of` 的非 cv 值类型，故 `declval<Args>()` 为 xvalue），运行时以 `std::move` 的局部右值参数转发（支持 move-only 按值、`T&&` 优先于 `const T&`；非 const 左值引用参数 `MoveBox&` 不被匹配，2 参以上分支不会退成透明而判 `invalid`）。
- **统一 `BranchCallMode` 分支决策（编译期与运行时同一判定源）**：`branch_outcome` 与运行时分支调用共用 `branch_call_mode<G, Tag, B, Ctx, Actions, Map>()`（枚举值 `reduce` 名称保留，语义为“调用 Tag 的 Reducer”），优先级为：
  1. `mode = reduce`：普通位置参数 `RuleReducerInvocable<Actions, Tag, Args...>` 为 true（`Args` 来自 `branch_args_of`）→ 调用 `actions.reducer(Tag{})(span, args...)` 并取 `remove_cvref_t<reducer_call_result_t<...>>` 作为分支产出；
  2. `mode = separated_list`：普通模式不可调用，且 `B`（无需 `lexeme` 解包）直接匹配 `SeparatedListShape`（`Sep` `node_value` 为 void、`Item` `node_value` 非 void），且 `RuleReducerInvocable<Actions, Tag, std::vector<ItemVal>>` 为 true → 构造一个 `std::vector<ItemVal>`（首 `Item` 加每轮 `Suffix` 的值，`reserve(count + 1)`，每轮 `group` 头与区间做一致性校验）作为**唯一**参数传给 `actions.reducer(Tag{})(span, std::move(values))`（对应旧 `direct_separated_list_action` 的单向量形式，且放在普通签名之后）；
  3. `transparent_one`：`Args` 恰 1 个 → 返回该参数本身（`static_cast<R>`，对未锚定规则 `R` 即该类型；运行时直接 `reduce_node<B>` 既得到同类型值又完整消费 BodyItem）；
  4. `transparent_zero`：`Args` 为空 → 运行时仍调 `reduce_node<B>` 消费控制头与内部子规则项后，`R` 为 void 直接返回、`R` 非 void（含非 void 种子 `Seed`）返回 `R{}`；
  5. `invalid`：`branch_outcome` 返回 `no_value`（非锚点规则 `TypedRuleFor` 干净为 false）；运行时若因锚点规则跳过 `rule_verified` 而实例化到 `invalid` 分支，由 `static_assert(mode != invalid)` 给出清晰编译错误。
  因 `separated_list` 只在 `B` 有 ≥2 个非 void 子值（`Item` 与 `star`）时可能命中，它严格介于普通多参 Reducer 调用与 1/0 参数透明分支之间，**只会把原先的 `no_value` 多参分支放宽为合法**。
- **参数左到右与值类别**：普通位置参数用 `TypedSeqFold` 左到右串行求值（每层先把子值放进局部变量再递归到下一子项，不依赖 C++ 函数实参求值顺序），累积值在栈帧引用中传递，终点回调以 `std::move` 把右值传给 `actions.reducer(Tag{})(span, std::forward<Vals>(vals)...)`——固定参数不建 tuple/vector、不装箱；与 `std::declval<Args>()` 探测的 xvalue 值类别完全一致。`TypedReduceCall` 对非 void `R` 保留 `static_cast<R>(...)`：非锚定规则已被 `AllBranchesMatch` 严格同类型校验（`static_cast` 为同类型恒等），锚点规则保留 R0 `RULE(anchor_long, long long)` 接受 `int` 返回转 `long long` 的兼容语义；`R` 为 `void` 时直接调用后 `return;`。
- **节点值与叶子构造**：`rule_ref` 消费 1 个 `child` 项并校验子 entry `rule()` 等于 `grammar_rule_id<G, ChildTag>()`，递归归约该子 entry（子规则返回 `void` 时照常执行归约但不向父序列贡献参数）；值叶（`tok_t`/`tok_lit_t`/`matcher_t`）消费 1 个 `leaf` 项取 `source_span()`，`tok_t` 直接从真实输入 `Ctx` 取 `at(sp.start)`（`tok_lit`/`matcher` 取该 `Span`）；void 叶/谓词/`cut` 消费 0 项（谓词内没有父 body 项，故谓词内投机匹配的规则绝不触发 Actions）。嵌套 `seq` 值折叠为 `collapse_t`（0→`void`、1→`T`、多→`tuple`），嵌套 `alt` 读 `choice` 头按 `winner` 二分分派并校验 `branch_end`，`star`/`plus`/`times` 按 `body_item_shape`（`one` 无组头、`variable` 逐轮 `group` 头并核对区间、`zero` 空区间）`reserve(count)` 后逐轮归约，`opt` 读 `optional` 头（`count<=1`）按 present 返回 `std::optional`/`nullopt`（`Kid` void 时返回 `void` 但仍消费并归约存在的内层项）。规则根若是 `alt`（含 `unwrap_root_control_t<Body>` 把根 `commit(alt)`/`attempt(alt)` 解出的 `alt`）则规则层自行消费一次根 `choice` 头并按 `BodyBranches` 顺序二分选支，避免重复消费 `choice` 头。每条规则归约末尾断言 `pos == body.size()`（及分支 `branch_end` 校验），不符抛 `std::logic_error`。
- **`ParseResult` 与 `parse`/`recognize` 族契约（R3 定稿）**：公开入口即 `peg::grammar<Derived>` 上的 4 个 `G::parse`（`(ctx)`、`(rule, ctx)`、`(ctx, actions)`、`(rule, ctx, actions)`）与 2 个 `G::recognize`（`(ctx)`、`(rule, ctx)`），成员体在 `parse.h` 中定义并委托 `detail::parse_table_entry`/`parse_shortcut_entry`/`recognize_table_entry`（不存在 `peg::parse_recognition`、`recognition_grammar` 或 `G::parse_string`）。`G::parse(ctx)`/`G::parse(rule, ctx)` 用 `Build=true` 识别到局部表，失败返回默认空 `ParseResult`（Actions 零执行），成功以 `std::move(table).seal(root)` 发布密封表，`m_root` 为 `sealed.root_ref()`；`ParseResult` 提供只读 `table()`/`root()`/`view()`、`explicit operator bool()` 与 `(RecognitionTable&&, EntryRef, Ctx&)` 构造函数，`reduce(actions)` 返回 `R`（不包 `optional`），对空结果抛 `std::logic_error`，没有 `action_context()`。捷径 `G::parse(ctx, actions)`/`G::parse(rule, ctx, actions)` 走 `Build=true` 识别后**不 seal、不复制表**，直接从工作表根 `EntryView` 归约后释放工作表；失败返回 `std::optional<R>{std::nullopt}`（`R` 非 void）或 `false`（`R` 为 void），成功返回 `std::optional<R>` 或 `true`；`parse_shortcut_entry` 直接以 `if constexpr (std::is_void_v<R>)` 分支返回 `std::optional<R>`/`bool`（无独立 `ShortcutResult` 模板），`detail::reduce_rule_root` 按 `FixedValueActions<Actions>` 分派到固定 V `ReductionArena` 归约或 typed `TypedValueReducer` 归约。三种诊断策略 `diag_full`/`diag_single`/`diag_none` 全部支持（不再有 `DiagNoneContext` 限制）；`G::recognize` 走 `Build=false` Drop 表，返回 `bool` 并保留 memo 识别答案直至调用结束。类型/能力约束用函数体内固定文案 `static_assert`（§16.1 表），`TypedRuleFor` 只作查询 concept。`<peglib.h>` 直接包含 `parse.h`/`grammar.h`/`context.h`/`file.h` 等完整新 API；`<peglib/parse.h>` 也可独立包含。

**LR 长链归约深度边界（R3）**：版本化 LR 生长循环本身是**非递归的迭代循环**（`recognize_lr_rule` 内 `while` 生长，`end_pos` 严格递增保证终止），但 `recognize`/`reduce` 的表达式遍历与子规则归约仍按递归下降走 C++ 栈：链式左递归 `lr = (lr op term) | term` 归约时，左子 `lr` 的 `child` entry 链深等于运算项个数，typed `reduce_node<rule_ref>` 与固定 V `reduce_rule` 都会沿左链递归（每层 C++ 栈帧含表达式 visitor 与临时值）。因此测试矩阵对 typed、固定 V 及同一密封表多消费者归约覆盖到 **150 / 200 项**长链（外加间接递归左结合 `10-2-3=5` / `1-2-3=-4` 等精确值断言）；**5000 项**长链只测 `G::recognize`、`G::parse`（`seal`）与非递归 `EntryCursor` 遍历（`check_cursors_consume_all`），不对 5000 层链做递归 `reduce` 以免在默认线程栈上溢出。极长链的显式栈后序归约列入后续可选优化（见 `TODO.md`），不在 R3 承诺范围内。

### 8.3 固定 value_type 的 ReductionArena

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

**R2 落地的精确契约**（`ReductionArena<V>` 在 `semantic_actions.h`，表达式/body 参数打包在 `semantic_value_items.h`，`FixedValueReducer` 与 chain/游标辅助在 `semantic_reduce_value.h`）：

- **arena 与异常回滚**：`ReductionArena<V>` 内部只有一个可复用 `std::vector<V>`（跨兄弟规则复用容量，无逐规则临时 vector；`value_type` 要求默认可构造、可移动构造/移动赋值）。每次使用 arena 参数段前建 `ArenaFrameGuard`（记录整数 `mark`，不保存跨扩容指针），正常路径在拿到 hook 返回的 `V` 局部结果后调用 `guard.release()`（先收回 arena 到 `mark` 再返回结果），异常路径析构函数自动 `pop_to(mark)`；`pop_to` 循环 `pop_back` 严格按构造逆序析构参数。`reduce` hook 拿不到归约器引用、不会在持有 `ArgRange` 期间增长 arena；`reduce_custom` 里继续归约子规则时子调用结束 arena 已恢复原高度，不影响外层 hook 本地 `V` 变量。
- **规则分派顺序（全静态 concept，无 virtual）**：校验 `view` 有效且 `match` → `has_value_enter_v` 时调 `enter<Tag>(actx, view)` → `has_value_reduce_custom_v<Actions, Tag>` 时走 `reduce_custom` → 规则满足 `rec_chain_v<G, Tag>` 且 `Tag` 有 chain 主 hook（`chain_begin` 或任一 `chain_step` 形式）时走 chain 归约 → 否则默认 body 参数打包并调 `reduce`。`FixedValueReducer` 持有成员 `EntryCursor m_cursor`（与 `m_arena` 同为一次顶层归约生命周期），`reduce_custom` 前以 `EntryCursor::Scope` RAII 在该共享帧向量上压入当前规则根帧并把私有逻辑基址 `m_base` 设为压入前长度，使当前 hook 看到的 `cursor` 定位于当前规则 body（逻辑 `depth()==1`）并挂接 `reducer_context`，返回后校验 `m_cursor.depth() == 1 && m_cursor.at_end()`，不符抛 `logic_error`（对应 `sem_expect_cursor` 契约）；`Scope` 析构（`noexcept`，含异常展开）以 `pop_back()` 循环弹回进入前大小（无分配路径、不抛异常）并恢复外层 `m_base` 与 `m_view_source`。因此嵌套 custom 子规则经 `reduce_cursor_child`/`reduce_entry_value` 重入 `reduce_rule` 时**复用同一 `std::vector<Frame>` 容量而非每次新建临时 vector 做堆分配**（实测 50 层嵌套/100 次 custom 调用在 hook 内仅发生 MSVC STL 1.5 倍几何扩容的 10 次分配共 4536 B；200 层/400 次调用仅 13 次扩容分配，分配次数随 `O(log 深度)` 而非 custom 节点数增长），同时每层 hook 内 `depth()`/`enter`/`leave` 边界与独立构造游标完全一致。
- **`fixed_produces_value_v<E>` 与 `reduce_value`**：定义未绑定表达式是否向父 `seq` 贡献一个值参数（`rule_ref` 与值叶为 true；void 叶/谓词/`cut` 为 false；`commit`/`attempt` 转发 `kid`；`seq` 取子项 `||`，`alt` 取分支 `&&`，重复/可选取 `Kid` 属性）。`reduce_value<E>` 恒返回 `V` 且**总是消费该表达式对应的 BodyItems**——即使节点 `fixed_produces` 为 false 也递归消费其控制头与其中可能的 `child` 子规则（纯 void 叶/谓词/`cut` 消费 0 项），只在当前层不调用 `make_list`/`make_optional` 并返回 `V{}`，从而既不漏子规则 Actions 也不漏游标推进。
- **默认 `ArgRange` 参数打包**（对齐旧 `sem_rule_body_values` 与 `sem_event_folder`）：
  - 规则 body 顶层（`FixedRuleBodyArgs<Body>`，直接以 `Body = rec_rule_body_t<G, Tag>` 实例化；`commit`/`attempt` 由 `fixed_produces_value_v`/`FixedExprOps` 透明转发）：`seq` 特化下若是分隔列表（`fixed_sep_list<E>()`）→ 把 `[first Item, 各轮 Suffix item...]` **平铺连续压入 arena** 直接作为 `ArgRange` 传给 `reduce`（不包 `make_list`）；是普通 `seq` → 每个 `fixed_produces` 直接子项各贡献 1 个 `V`（非产值子项归约消费但不入参）；非 `seq` → `fixed_produces` 时 1 个参数否则 0 个。在调 `reduce` **之前**先校验 `cur.expect_body_end()`。无 `reduce` hook 的规则回退为 `count==1` 移动透传 `args[0]`、否则 `V{}`。
  - 表达式内部的 `reduce_value`：`alt` 返回胜者分支 `reduce_value`（不包 list）；`star`/`plus`/`times` 每轮归约一个 `V` 入 arena 后调 `make_list`（无 hook 回退 `V{}`）；`opt` 调 `make_optional(actx, inner 或 V{}, present)`（无 `make_optional` hook 回退为 present 时透传 `inner`、absent 时 `V{}`；`leaf` 无 hook 回退 `V{}`）；普通 `seq` 在表达式位置把各产值子项值收在 arena 后按 **0 个 → `make_list`（无 hook 则 `V{}`）、1 个 → 直接移动该项（不调 `make_list`）、≥2 个 → `make_list`** 处理（分隔列表形态的嵌套 `seq` 在表达式位置调 `make_list` 装全部平铺项），因此嵌套列表与规则顶层平铺列表参数区分严格对齐旧 fold。
- **chain 归约（复刻旧 `sem_chain_level_run`/`sem_chain_sub` 的 hook 时序）**：chain 根规则先执行 `enter<Tag>`，随后跑 `chain_level_run<I>`，结束后若有 `reduce` hook 则以 1 元 `ArgRange`（局部 `chain_val` 地址）调用 `reduce<Tag>`（对应旧 `rule_fold(..., &chain_val, 1)`，桥接 `rule_fold` 对 chain 规则透传 `args[0]`），无 `reduce` 直接返回 `chain_finish` 值。`chain_level_run` 的 `LevelTag` 取 `RecChain<G, RootChainTag>::Levels` 的第 `I` 项（与旧 `capture_chain_level_tag` 同序同义）：首操作数位于 level body 第 0 个 `child` 项，其后是 `repetition`（左结合 `star`）或 `optional`（右结合 `opt`）头；首操作数子层索引用 `I+1`，循环内 `rhs` 子层索引用 `left ? I+1 : I`。子层索引 `< Levels::count` 时是中间 chain level，直接对子 `EntryView` 递归 `chain_level_run`（**不**额外调中间层的 `enter`/`reduce`，与旧 `sem_chain_sub` 一致，避免多余 `lc.cur_line`/`rule_fold` 副作用）；子层索引等于 `count` 时是 `Base` 规则，调完整 `reduce_rule<BaseTag>`。每轮内先归约 `Ops` 得 `V op`（`reduce_value` 经 `choice`/`leaf` 或单 `leaf` 产出），有 `chain_pre_rhs` 则调 `chain_pre_rhs<LevelTag>(actx, acc, op)`，再读 `rhs` `child` 项取 `rhs_view` 与 `rhs_tok = rhs_view.source_begin()`（右操作数子 entry 的起始输入位置），随后归约 `rhs`，最后调带 `rhs_tok` 的 `chain_step`（若提供 `has_chain_step_rhs_tok_v`）否则 3-V `chain_step`（若提供 `has_chain_step_v`，都无则 `acc` 透传）；循环校验各轮组区间/`range_end` 与 body 末尾后调 `chain_finish`（无则透传 `acc`）。`semantic_actions.h` 为此新增 `ValueChainPreRhsHook`/`has_chain_pre_rhs_v` 与 `ValueChainStepRhsTokHook`/`has_chain_step_rhs_tok_v`，保留原 `has_chain_step_v` 不变。

**`EntryCursor` 与 custom 游标辅助扩展（R2）**：

- `EntryCursor` 的 `Frame` 增加 `begin` 指针；新增 `index()`（当前项在最内层帧所属 entry body 内的下标，空帧返回 0，可直接与 `range_end()`/`branch_end()` 比较）、`advance_to(body_index)`（校验 `target` 在当前帧 `[index(), frame_body_size]` 内否则抛 `std::out_of_range`，用于跳过纯控制头区间）以及非 owning `reducer_context` 指针槽与 `reducer_context()`/`set_reducer_context()`（默认 `nullptr`，`enter`/`leave` 不改变它，生命周期不超过 `reduce_custom` 调用）。既有 `depth`/`at_end`/`enter`/`leave`/`next`/`advance`/`item`/`child` 行为不变（`Frame` 为内部类型，公开 `BodyItem` 16 B / `RecognitionEntry` 28 B 等布局 `static_assert` 不变）。
- 共享游标复用补充（R3 评审修正）：`EntryCursor` 私有新增 `m_base` 逻辑基址（默认 0，独立构造游标行为与之前完全一致）与公开嵌套 RAII `Scope(EntryCursor&, EntryView root)`：`Scope` 先压入根帧再设 `m_base = 进入前 size` 并更新 `m_view_source`（`push_back` 抛异常时 `m_base`/`m_view_source`/vector size 均不变），析构（`noexcept`）以 `pop_back()` 循环弹回保存的 size 并恢复 `m_base`/`m_view_source`；`depth()`/`at_end()`/`index()`/`leave()`/`advance_to()` 的空栈判断均以逻辑 `depth()` 为准，使 hook 内 `leave()` 在逻辑 `depth()==0` 时抛 `logic_error` 而绝不会弹到 `m_base` 以下的外层 hook 帧（`depth()==1` 时 `leave()` 仍按原契约弹出本层根帧；若 hook 弹掉自己的根帧后以 `depth()==0` 返回，再由归约器的 `depth()!=1` 检查按契约抛 `logic_error`）。`advance_to(target)` 末尾写 `f.begin != nullptr ? f.begin + target : nullptr`（空 body 的 `target==0` 不再做空指针加零算术）。
- 公开辅助 `peg::reduce_cursor_child<G, Tag, Ctx, Actions>(cursor) -> V`：要求当前项为 `child` 且子 entry `rule()` 等于 `grammar_rule_id<G, Tag>()`（否则抛 `logic_error`），通过 `cursor.reducer_context()` 取回 `FixedValueReducer<G, Ctx, Act>` 归约该子规则返回 `V`，随后 `cursor.next()` 跨过这 1 个 `child` 项（与旧 `fold_semantic_rule` 推进游标一致）；`reducer_context` 为空抛 `logic_error`。另有 `peg::reduce_entry_value<G, Tag, Ctx, Actions>(cursor, child_view) -> V`：归约指定子 `EntryView`（校验 tag 与上下文），**不移动**传入游标。
- `ActionContext` 的 `m_input` 改为 `void*`（构造仍要求非 const `Ctx`），新增非 const 重载 `input<Input>()` 返回 `Input&` 并保留原 const 重载返回 `const Input&`（原对象本为非 const，供 `BytecodeBackend` 的非 const `InputCtx&` 接口直接使用，既有 R0 断言不受影响）。

## 9. 静态计划与头文件边界

识别器只依赖新静态计划与表达式类型，不反向包含也不依赖任何已删 capture/direct/fold 执行器。共享静态分析包括：

- `static_info.h`：表达式概念与清理（`PegExpr`、`RecognizableExpr`、`rec_clean_t`）、nullability、FIRST 集合/字符表与 `RuleTagsOfExpr`/`reachable_tags_t`；
- `static_effects.h`：左递归与左边缘 effects（`rec_may_left_recurse`）、cut/abort 可达（`rec_cut_free`，入队去重 BFS，避免菱形 DAG 指数展开）；
- `choice_plan.h`：8 位字符表分派计划 `RecChoicePlan`（`choice_plan_detail::TableProbe<Key>` 放在命名空间级而非 `Probe` 嵌套类型，使“探针表 × AST 类型”不形成笛卡尔积实例化爆炸）；
- `rule_plan.h`：BodyItem 静态形状 `body_item_shape_v`、`RecPrefixPlan`（LR 规则前缀禁用）、`SeparatedListShape`、`RecChain`/`rec_chain_v<G, Tag>`、cut-free 与规则静态计划组合；
- `recognizer_choice.h`：纯顺序分支 `alt_branches`（`ForceGeneric || rec_has_diagnostics<Ctx>()` 时使用）与计划分派路径（`RecPrefixPlan`/`RecChoicePlan`/`use_first_skip=true` 仅用于 `diag_none` 非强制通用路径，见 §16.3）。

当前 `include/` 头文件职责分工：

```text
peglib.h                    伞头：包含 context.h、grammar.h、parse.h、file.h（传递覆盖全部核心头）
peglib/context.h            Context<CharT, UserData, Diag>（diag_full/diag_single/diag_none）、Memo 诊断摘要帧、take_error、rec_* 适配
peglib/grammar.h            4 个宏（单参 PEG_GRAMMAR、RULE、PEG_START、PEG_LABEL）、decl<T>、Tag 句柄、peg::grammar<Derived>（含 4 parse + 2 recognize 声明与 DotGraph）
peglib/parse.h              G::parse/G::recognize 成员体定义、detail 入口函数、ParseResult、reduce_rule_root
peglib/diagnostic.h         Diagnostic、ParseError、SourceMap 对接、diag_full/diag_single/diag_none 策略类型（无 RecoverSpec）
peglib/leaves.h / expr.h    纯叶与组合子表达式类型、工厂、PegExpr/RecFirst/cut_check 等表达式层分析（无 lexeme/skipper/ACT）
peglib/file.h / file_source.h / input_core.h / sourcemap.h   输入源、分页 FileSource、SourceMap
peglib/recognition_entry.h  RecognitionEntry(28B)、BodyItem(16B)、EntryRef/EntryView/EntryRange/EntryCursor、RecognitionView
peglib/recognition_table.h  RecognitionTable（Entry/Body storage、Scratch、Mark/rewind、cut/sweep/LR head 与轮次状态）、RecognizerContext
peglib/recognition_table_seal.h  RecognitionTable::seal 的线性三段定义（由 recognition_table.h 底部包含）
peglib/recognition_memo.h   MemoBuckets（链式桶头、link/unlink/replace/unlink_below/rehash/invariants_hold）
peglib/recognition_scope.h  ScopeStack、floor、cut/repetition 作用域记录
peglib/static_info.h        表达式概念、nullability、FIRST 与规则标签集
peglib/static_effects.h     左递归、左边缘 effects、cut/abort 可达
peglib/choice_plan.h        RecChoicePlan 与 8 位字符分派表
peglib/rule_plan.h          BodyItem 形状、RecPrefixPlan、SeparatedListShape、RecChain 等共享计划
peglib/recognizer_rule.h    规则执行、memo 发布/重放协议、版本化 Warth LR（recognize_rule/recognize_lr_rule）与顶层入口
peglib/recognizer_sequence.h sequence / predicate
peglib/recognizer_choice.h  alternation、顺序分支与 RecChoicePlan/RecPrefixPlan 分派
peglib/recognizer_repeat.h  repetition / optional / times / 零宽保护
peglib/recognizer_scan.h    标量叶、tok/matcher 匹配与叶失败记录
peglib/semantic_actions.h   FixedValueActions concept、TagReducer/reducer_call_result_t/种子 traits、ResultOnlyReducer<R>、box/no_value、ArgRange、ReductionArena<V>、ActionContext、SemBodyCursor
peglib/semantic_node_types.h typed 表达式/分支类型代数（lookup_rule 纯查表、node_value/branch_args_of、BranchCallMode/branch_outcome、UnwrapRootControl/BodyBranches）
peglib/semantic_type_deduce.h typed 不动点类型映射 InferenceData、rule_box、rule_semantic_value_t、TypedRuleFor
peglib/semantic_reduce_typed.h 异构 typed 运行时归约（共享 Map 纯查表、未绑定 AST 驱动游标）
peglib/semantic_value_items.h 固定 value_type 表达式值归约（FixedExprOps/fixed_produces_value_v）与规则参数打包（FixedRuleBodyArgs）
peglib/semantic_reduce_value.h FixedValueReducer（规则/chain/custom 分派）、入口与 reduce_custom 游标辅助
```

核心头行数硬约束为**不超过 800 行**（超限时把冷路径或独立算法拆到单独头，如 `seal` 拆为 `recognition_table_seal.h`）；新核心类型布局尽量非模板化（`RecognitionTable`/`MemoBuckets`/`EntryCursor` 为非模板类），识别模板只随文法/诊断/Build 实例化一次，多个 Actions 只各自实例化 reduction。

## 10. 实施顺序

1. **R0：API 与表骨架**（已实施，记录见第 12 节）
   编译无 ACT 的 typed/固定 V Actions、显式表复用示例；实现 Entry/BodyItem、RecognitionTable Mark 和 MemoBuckets 的基础不变量。只验接口与编译规模。

2. **R1：默认 packrat 识别核心**（已实施，记录与基线见第 13 节）
   非 LR、无 skipper/recovery、`diag_none`；验证成功/失败/Abort、memo 命中与重入、scratch rewind、cut/floor、move-only、列表、chain、消费位置和内存安全。

3. **R2：Actions 与表发布**（已实施，记录与基线见第 14 节）
   实现 typed/ReductionArena 归约和 seal；接入 yueshi AST/bytecode，同表多消费者；验证 enter/reduce/custom/chain、异常和输出指纹。

4. **R3：能力迁移与旧实现删除**（已实施，契约与门禁实测记录见第 16 节）
   去 `SkipMode`/`skip`/`lexeme`/skipper 与 `PEG_RECOVER`/recovery，能力边界定为三 `Diag`（`diag_full`/`diag_single`/`diag_none`）、`PEG_LABEL`/`take_error()`、版本化 Warth LR、显式 `ws`；单参 `PEG_GRAMMAR(Name)`、无 `NodeType`、4 `parse` + 2 `recognize`；删除 `ACT`、全部旧 `parse_*` 入口、7 个旧执行器/事务头、`transaction`/`AstUndo`、过渡桥 `recognition_grammar`/`parse_recognition`/`recognition_actions.h`；yueshi lexer/parser/bytecode 全部切到生产新 API；全量单测、`compile_fail`、CMake 与文档迁移。验收依据正确性，不设运行时间性能门（benchmark 留 R4 重建）。

5. **R4：重新建立 benchmark**
   以新公开 API 为对象，提供 quick/full；分解识别、memo hit/miss、entry/body 写入、seal、Actions、AST/bytecode；覆盖成功/失败、重访/病态回溯、实时与 retained 内存、编译规模。先记录新基线，再设目标。

6. **R5：依据新基线优化**
   评估 MemoBuckets 布局、静态省略 memo、无 memo 对照、Drop/Eager、Entry 压缩和摊销块回收，以及 `stale_memo_entry` 阈值查询的 Bloom/小表预检（见 §7.3 第 5 条与 `TODO.md` Open 6）；每项独立做配对验收。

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

> **历史快照档案**：本节记录当时阶段的接口、测试规模与门禁数据，包含 R3 已删除的过渡符号与旧边界，仅作历史对照；现行契约以 §1–§11 与第 16 节为准。

> 本节 §12.1–§12.7 的测量数字与“后续阶段补充”列均为 **R0 当时快照**。其中 `G::recognize` 两个重载、cut 期 memo 桶链接清除已在 **R1** 落地（见 §6.3、§7.3 与第 13 节）；`G::parse` 四个重载、`ParseResult::reduce` 和 `RecognitionTable::seal` 已在 **R2** 定义（见 §8 与第 14 节）。

### 12.1 范围与验收结论

R0 已按第 10 节第 1 项完成：无 `ACT` 的 typed Actions、固定 `value_type` Actions、显式表复用与多消费者示例均可编译；`Entry`/`BodyItem`、`RecognitionTable::Mark`、回溯和 `MemoBuckets` 基础不变量有真实运行实现与单测；MSVC 编译时间、峰值内存和对象文件规模已记录。**R0 不设运行时间门。**

严格遵守“只验接口与编译规模”的阶段边界：

- `RecognitionTable::lookup_or_open`、`succeed`、`fail`、`push_body`/`push_child`/`push_leaf`、`Mark`/`rewind`、`open_scope`/`close_scope`、scope 态 `cut()`/`cut_active()`/`cut_here()`/`iteration_matched()`、视图与 `invariants_hold()` 已实现并可直接运行。
- 下列目标入口**只有声明、没有函数体**（采用仓库既有的“声明后后续阶段定义”模式，与 `fold.h` 的 `action_mismatch` 同理），因此**故意不链接成可执行文件**，只用编译期类型检查与 OBJECT 探针验证：
  - `G::parse` 全部四个重载、`G::recognize` 两个重载（在 `peg::recognition_grammar` 上；**`G::recognize` 两个重载已于 R1 定义**，`parse` 留 R2）；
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

（R0 当时记录）R1 共享静态计划抽离目标（`static_info.h`、`choice_plan.h`、`rule_plan.h`）和各 `recognizer_*.h` 已于 R1 创建（并拆出 `static_effects.h`，见 §13.3）；R2 的 `semantic_reduce_value.h` 尚未创建，按计划留到 R2。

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
| `G::recognize(ctx)` / `G::recognize(G::rule, ctx)` | `bool` | Drop 语义 body，保留轻量识别 memo（**R1 已定义**） |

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

- typed Actions 采用单入口 `actions.reducer(Tag{})(peg::Span, body args...)`（首轮 R2 的 `actions.reduce(Tag{}, ...)` 已删除，定稿过程见第 15 节）。成员函数 `reducer` 是按 tag 的普通重载集（也可以写模板重载；模板重载对未匹配 tag 返回 `void` 或不在重载集中均视为该 tag 无 Reducer），不用宏，不用 virtual。
- 固定 `value_type` Actions 采用 `enter<Tag>(ActionContext&, EntryView)`、`reduce<Tag>(ActionContext&, EntryView, ArgRange<V>)`、可选 `reduce_custom<Tag>(ActionContext&, EntryCursor&, EntryView)`。可选 `leaf<E>(ActionContext&, Span)`、`make_list(ActionContext&, ArgRange<V>)`、`make_optional(ActionContext&, V, bool)` 与 chain 三个 hook 都有独立 concept，静态探测能力、热路径无 virtual。
- chain 的 R0 能力概念写为 `chain_begin<LevelTag>(ActionContext&)`、`chain_step<LevelTag>(ActionContext&, V acc, V op, V rhs) -> V`、`chain_finish<LevelTag>(ActionContext&, V acc) -> V`。对照现有 `BytecodeBackend` 与 `SemanticBackendBase` 后确认 R2 有两项明确适配工作：现有后端还有 `chain_pre_rhs(in, acc, op)` 与 `chain_step(in, rhs_tok, acc, op, rhs)` 的 `rhs_tok` 位置参数，R2 必须通过 BodyItem 的 operator/操作数区间与可选 pre_rhs hook 保留这些行为，不能简单丢掉 `chain_pre_rhs`。（**已于 R2 落地**：新增 `has_chain_pre_rhs_v` 与 `has_chain_step_rhs_tok_v`，归约器传 `rhs_view.source_begin()` 作 `rhs_tok` 并优先调用带 `rhs_tok` 的 `chain_step`，见 §8.3。）
- `ActionContext` 不绑定 RTTI，也不做规则热路径虚调用：保存输入 `Context*`（以 `const void*` 形式）、编译期类型标签地址和三个无捕获函数指针（读 `mark()`、`input_size()`、`slice(Span)`）。固定 V hook 通过 `input<具体 Ctx 类型>()` 无 RTTI 取回真实 `Context` 再读 `at()`/`current()` 等；`slice()` 对非字符串切片的 token 输入明确抛 `logic_error`。构造函数 `requires` 显式要求 `Ctx` 非 const、提供 `mark()` 与 `input_size()`，`slice` 用复合要求 `{ c.slice(s) } -> std::convertible_to<std::string>` 一次判定（`std::constructible_from<ActionContext, T>` 对外部类型干净返回 false，不会进 lambda 体报深层模板错误）。
- typed Reducer 调用的参数静态探测统一经 `reducer_call_result_t<Actions, Tag, Args...>`（`Actions` 归一为 `std::remove_cvref_t<Actions>&`，selector 返回对象保留原表达式 cvref，`Args` 用 `std::declval<Args>()` 即 xvalue/右值；`Span` 同样以右值探测）。右值探测是支持 move-only 按值参数（如 `AstNode lhs`）的必要条件——若改为 `declval<Args&>()` 左值探测，重载决议会尝试拷贝构造而直接漏掉 move-only 参数。值类别后果：`T&&` 与 `const T&` 重载同时存在时选中 `T&&`；只有非 const 左值引用参数（如 `MoveBox&`）的 `operator()` 不被匹配（单参数分支回退透明、多参数分支推导失败/`invalid`）；selector 返回 `const Red&` 时非 const `operator()` 不可调用，按值返回 `Red` 时 `&` 限定 `operator()` 不可调用（详见 §8.2）。**归约调用必须按相同值类别转发参数**（`TypedReduceCall` 对局部归约结果 `std::move` 后以 `std::forward<Vals>(vals)...` 传给 `reducer(Tag{})(span, ...)`），保证运行时选中的重载与静态推导一致。
- typed Reducer `operator()` 的结果类型取调用返回值的 `std::remove_cvref_t`：即使 `operator()` 声明返回 `T&` 或 `const T&`，推导出的规则类型仍是按值 `T`（`reducer_call_result_t` 与 `reducer_seed_box` 均做 `remove_cvref_t`；`parse` 捷径非 void 包成 `std::optional<T>`，void 为 `bool`；`parsed.reduce` 直接返回 `R`）。`FixedValueActions` 内部统一经 `remove_cvref_t` 取 `value_type` 并排除 `void`，`TypedRuleFor`、`ShortcutActionsFor`、`G::parse`/`ParseResult::reduce` 的 `requires` 以及所有 `has_value_*_v`/`value_*_fits_v` hook 检测都对 `Actions` 做同样的 cvref 归一，因此 `Actions`、`Actions&`、`const Actions&` 结果一致（固定 V Actions 始终 `FixedValueActions == true`、`TypedRuleFor == false`）。

#### 12.5.2 参数与透明规则的类型规则

1. 子规则引用在父规则 body 里贡献的语义值是**该子规则 Actions 的结果类型 `R_child`**（`declared` 锚点类型、Reducer 静态种子类型、固定 `Actions::value_type` 或不动点推导出的 `R`，均可含 `void`），不是子规则体参数的拼合。松弛期的纯查表 `lookup_rule<Tag, Actions, Map>` 按固定 `value_type` -> `declared` 锚点 -> Reducer 静态种子 -> `Map` 顺序解析，**绝不展开其它规则的 `body()`**。
2. 叶子值类型用**真实输入 `Ctx`** 查 `expr_result_t<Ctx, E>`（仅对叶子查 `result_type`，不碰组合子的旧 `result_type`）：`G::parse(ctx, ...)` 把 `ctx` 的模板类型 `Ctx` 传进推导，`ParseResult<G, Tag, Ctx>` 也把 `Ctx` 存在模板参数里供 `reduce` 使用，所以 `tok(...)` 总是得到真实的 `Ctx::value_type`，即使文法没声明 `element_type` 也不会把 token 错猜成 `char`；`tok_lit`/`matcher` 为 `Span`，void 叶（`ch`、谓词等）不产生参数。`using element_type = Token` 只用于**不显式给 `Ctx` 的无上下文查询回退默认值**：即 3 参数 `rule_semantic_value_t<G, Tag, Actions>`、`TypedRuleFor<G, Tag, Actions>` 或手写 `ParseResult<G, Tag>` 时的默认 `Ctx = SemanticInputContext<G::element_type>`（无 `element_type` 时为 `char`；该默认占位只用于默认构造空结果与类型查询，手写接收 `G::parse` 返回值并 `reduce` 时必须写真实 `Ctx` 或用 `auto`）。谓词 `not_`/`and_` 与 `cut` 值为 `void`（不实例化被包裹子表达式的值类型），`*`/`+`/`n*` 为 `vector<T>`、`-` 为 `optional<T>`（子值为 void 时整个为 void），`commit`/`attempt` 透明转发子值。`node_value` 在 `bind_t` 绑定后的 AST 上求值，`lexeme(e)` 已被 `bind_t` 展开为 `Skip=false` 的 `e`，因此推导里无需也不再有 `lexeme` 分支。
3. 分支传给 Tag Reducer `operator()` 的**位置参数列表 `Args...`** 直接从各子节点的值盒子（`box<V>`/`no_value`）构造：分支为 `seq`（或 `commit`/`attempt` 包裹的 `seq`——二者对参数列表透明转发子节点）时，每个非 void 子值各贡献**一个**位置参数，经 `ConcatLists` 拼接 `conditional_t<is_void_v<V>, typelist<>, typelist<V>>` 滤掉 void（避免旧 `filter_void` 逐元素 `append_t` 重建的 O(k²) 链）；非 `seq` 分支的单个非 void 值贡献一个参数、`void` 值贡献零个参数。这里**不再先 `collapse_t` 折成 tuple 再 `flat_args_t` 拆回**：`collapse_t` 只留给 `seq` 嵌套在 `star`/`opt`/`alt` 等需要单个值的位置时折叠用（0 -> `void`、1 -> `T`、多值 -> `tuple`），因此子规则若返回 `std::tuple<...>`，在父分支里作为**一个** tuple 参数传给 Reducer，不会被误拆成多个位置参数。
4. 对分支的位置参数包 `Args...` 计算该规则分支的产出类型（`branch_outcome`/`outcome_from_branch_args` 返回 `box<R>` 或 `no_value`）：
   - 若 `RuleReducerInvocable<Actions, Tag, Args...>` 为 true（`a.reducer(Tag{})(Span, Args...)` 可调用），则取 `std::remove_cvref_t<reducer_call_result_t<Actions, Tag, Args...>>`；
   - 否则若 `Args` 恰有一个元素，该分支按**透明单参数分支**返回该参数类型本身（同样取 `remove_cvref_t`）；
   - 否则若 `Args` 为空，透明产 `void`；
   - 多参数且无匹配 Reducer `operator()` 的分支不可推导（返回 `no_value`）——不能把多个子值静默当成合法结果（例如 `term = factor >> *('*' >> factor)` 有两个非 void 子值，必须给 `term` 的 Reducer 写可匹配的二元 `operator()`）。

**透明粒度说明（R2 复审结论：保留按分支透明回退并明确边界）**：采用“按分支”透明回退，因此一个定义了二元归约的递归规则可以省略基例一元 Reducer 分支，由基例分支透明透传 `long long`；代价是用户漏写某个单参数分支专属重载（或参数/cvref 写岔导致不可调用）时会退化成恒等透传（若该规则还有 Reducer 种子或 `Map` 绑定，则只要透传类型恰好等于种子/绑定类型，验证与运行都按透明分支放行，见 §8.2“验证保证限定到实际选中的调用模式”）。无 `operator()` 的 `ResultOnlyReducer<R>` 正是利用这一路径给透明规则显式播种。后续 R4 如需“规则已定义同名 tag Reducer 则要求所有分支显式命中”的严格模式选项，可在静态归约计划层叠加，不影响识别表结构。

#### 12.5.3 局部类型标注实验结论：可以删一部分，但不能全部删除

**实现方法演进（重要）**：最初写成“每求一个子规则的最终值就立即对它的所有分支做验证”，在链式互递归 `expr -> term -> factor -> expr` 上会卡死：为了算 `expr` 的种子分支 `term`，必须完整验证 `factor`，而 `factor` 的另一分支又需要尚未定型的 `expr` 参数类型，导致 `factor` 验证提前失败、`term` 种子拿不到。R0 最终采用两阶段**类型映射不动点**（`semantic_reduce_typed.h`）：

1. 纯类型遍历表达式 AST 收集从查询 Tag 出发的所有可达规则 Tag（遇到 `rule_ref` 即记录并停止，不展开 `body()`，因此递归规则在 AST 类型遍历里天然终止），去重得到有限集合 `U`，大小 `N = |U|`。
2. 做至多 `N` 轮单调松弛 `Map`（类型为 `typelist<RuleBinding<Tag, R>...>`，只新增绑定、不改写已有绑定）：`relax_tag` 只处理**尚未在 `Map` 中绑定、且没有非 void `declared` 锚点、且没有非 `no_value` Reducer 静态种子**的规则（锚点与种子规则根本不进入 `Map`，固定 `value_type` 也由查表直接短路）。求候选时只用**当前 `Map` + 局部 `declared` 锚点 + Reducer 静态种子 + 固定 `value_type`** 的纯查表 `lookup_rule`（未知子规则查表得到 `no_value`、绝不递归展开对方 `body()`），取第一个可计算分支产出作为候选 `R` 加入 `Map`（候选为 `void` 时以 `box<void>` 入 `Map`）。由于锚点与种子从不入表且 `lookup_rule` 先查 `declared` 再查种子再查 `Map`，**往 `Map` 添加任何绑定都不会改变已有锚点、种子或已绑定规则的查询结果**——每个 Tag 的查询结果严格单调地从“未绑定”变为唯一绑定后保持不变（真正的格上单调，而非仅映射集合不减；早期 R0 版本允许锚点入 `Map` 且先查 `Map` 后查 `declared`，曾导致透明候选 `long long` 遮蔽 `std::string` 锚点并破坏单调性，已修复并有顺序无关回归测试）。`fixed_point_map` 是零值参 `consteval` 函数模板，用 `if constexpr (std::is_same_v<NextMap, Map>)` 在本轮 `Map` 未变化时立即提前退出（不用 `std::conditional_t` 包递归，因为 `conditional_t` 不做惰性实例化），递归外壳深度是实际收敛轮数 `d` 而非固定 `N`。因为每轮若有变化至少新增一个 `U` 中元素且永不删除，最多 `N` 轮必达不动点，且跨越了“求值顺序在 `Tags` 列表里逆拓扑排列”的最坏链长。
3. 收敛后在完整 `Map` 环境下统一验证（`AllRulesVerified`/`AllBranchesMatch`，经 `InferenceData::ok`）：`U` 中每个无 `declared` 锚点的规则（非固定 `value_type`）都必须类型可解析——有 Reducer 种子的规则期望类型为种子 `SeedR`（可为 `void`），无种子规则必须已绑定到 `Map` 中的 `R`；两者都要求它**所有分支**的参数列表在该环境下可计算、且按各分支**实际选中的 `BranchCallMode`** 产出的 `box<Outcome>` 与期望的 `box` 严格同类型（`std::is_same_v` 匹配，不玩跨分支隐式转换漂移；验证边界的精确限定见 §8.2）。`declared` 锚点规则本身类型已知（`rule_verified` 对其返回 `true`，锚点 Reducer 返回值由运行时 `static_cast<R>` 与分支实例化检查），其父分支参数检查负责验证父规则能否消费这个锚点类型。任何一步不满足都干净地得到 `no_value`（公开别名 `rule_semantic_value_t` 无 `::type`，公开概念 `TypedRuleFor<G, Tag, Actions, Ctx>` 为 false）。**顶层 `rule_box` 统一走整图验证**：固定 `value_type` 直接返回 `box<value_type>`；其余情况实例化一次共享 `InferenceData<G, Tag, Ctx, Actions>`，仅在 `Data::ok` 为真时返回 `lookup_rule<Tag, Actions, map>()`（锚点/种子根查 `declared`/种子、松弛根查 `Map`，统一经 `boxed<...>` 检查），不再因根是锚点/种子而绕过 `AllRulesVerified`（首轮 R2 的 `rule_box` 根提前返回短路和 `inferred_rule_box` 辅助已合并删除；`InferenceData::ok` 的根类型条件由 `HasListBinding<Tag, map>` 改为 `boxed<lookup_rule<Tag,...>>`，使不进入 `Map` 的锚点/种子根同样能被验证通过后正确取出）。`lookup_rule` 与 `rule_box` 均为零值参 `consteval` 函数模板，优先级用顺序 `if constexpr` 表达，`find_binding` 是对 `RuleBinding` 列表线性递归的 `consteval` 函数（不再用逐层继承链）。

**实验结论**：

- **非递归规则通常可以完全省略 `RULE(name, T)` 和显式种子别名**：只要各分支按上述参数规则可调用到匹配的 Reducer `operator()`（或单参数/零参数透明）。`number`（`number` Reducer 的 `operator()(Span, vector<char>) -> long long` 自动提取 `long long` 作种子，或经松弛推导）、`factor`（两个分支都是单参数透明）均已实测省略 `RULE` 锚点成功。
- **有非递归种子分支的直接递归、多级间接递归与互递归，也能省略局部类型标注**（以下测试 Actions 均已迁移为 `reducer` 且全部通过）：
  - 直接自递归 `expr = (expr >> '+' >> number) | number`，`expr` Reducer 只写二元 `operator()(Span, long long, long long)`（另给 `number` Reducer，不写一元 `operator()`），从基例分支 seed 出 `long long` 并验证递归分支通过（`SelfGrammar`/`ChainCalc` 单测断言）。
  - 多级循环 `expr -> term -> factor -> expr` 在 `term`/`number` 有明确 Reducer、`factor` 透明时无需 `RULE` 局部锚点即可推出完整链（`ChainCalc` + `ChainTypedA`）。
  - 互递归 `a = b | number`、`b = a >> ch('x')` 没有任何 `RULE` 局部锚点时，`a` 的非递归分支先 seed 出类型，下一轮 `b` 借用 `a` 的类型入表，最后两规则所有分支在完整映射下验证一致（`MutualBase` 单测断言）。
- **不能无条件删除所有局部类型标注**，纯 C++20 元编程也无法改变信息论上的锚点需求：
  1. **无种子的纯类型循环**：如 `cycle = cycle >> 'x'`、互相只有引用的 `m1 -> m2 -> m1`（没有非递归叶/已锚定/已种子分支能给出第一个参数类型），映射表无法自然诞生第一个类型，`TypedRuleFor` 干净地为 false。此时给一个环节点提供类型种子即可破环：`RULE(name, T)` 局部锚点、Reducer 的 `result_type`、单显式返回 `operator()` 自动提取的结果类型；纯透明规则环还可用 `peg::ResultOnlyReducer<R>`；`void` 返回 Reducer 经 `box<void>` 也可直接播种 `void`；或使用固定 `Actions::value_type`（对所有规则直接给出 `V`，无需任何局部类型）。同理，像 `pow_exp`/`unop_exp` 那样分支参数包依赖对方 `R` 才能算出 `optional<tuple<Token, R>>` 的纯类型参数环，单个环节点的静态 Reducer 种子即可让 `Args...` 立即可算、松弛后全图验证（有测试实证）。这正是“局部类型只服务于异构 typed Actions 递归类型推导，不影响识别与 memo key”的具体边界。
  2. **分支返回类型不一致**不会被隐式强转掩盖：测试中 `expr` 基例 seed 为 `long long` 而二元重载返回 `int` 时，`TypedRuleFor` 为 false；多分支确实需要统一返回类型。
  3. **不能沿用旧 `expr_result_t` / `bound_rule::result_type` 给新识别做约束**：旧 `alt_result` 用 `all_same_v` 强制要求两个分支的**识别体表达式结果类型**相同（例如左递归分支 seq 为 `tuple<...>`、基例分支为 `T` 时直接 static_assert），但新语义里这两支只需要各自的位置参数包分别命中返回同一 `R` 的 Reducer `operator()` 重载（或合法透明分支），不必让识别 AST 的 `result_type` 相等。因此新推导完全绕过旧 `E::result_type`/`produces_node` 对组合子的计算（仅对最终非组合子叶子查叶 `result_type`），使 `RULE(expr) { return (expr >> '+' >> term) | term; }` 这种剥离 `ACT` 的表达式类型本身可以存在。R1 识别器也绝不能为了节点/body 控制项去实例化旧 `produces_node`/`result_type`。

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

## 13. R1 实施记录与基线（2026-12-24）

> **历史快照档案**：本节记录当时阶段的接口、测试规模与门禁数据，包含 R3 已删除的过渡符号与旧边界，仅作历史对照；现行契约以 §1–§11 与第 16 节为准。

### 13.1 范围与能力边界

R1 按第 10 节第 2 项落地**默认 packrat 识别核心**，公开入口只给 `recognition_grammar` 的 `G::recognize(ctx)` 与 `G::recognize(rule, ctx)` 两个重载补内联函数体（内部建局部 `RecognitionTable`，以 `Build=false` Drop 调用核心并返回 `bool`）。内部入口 `peg::detail::rec::recognize_into_table<G, Tag, Ctx, Build>`（以及默认取 `G::_peg_start` tag 的三参模板重载）供 R1 测试、探针与后续 R2 `G::parse` 复用；`G::parse` 四个重载、`ParseResult::reduce` 和 `RecognitionTable::seal` **保持仅声明**，留 R2 定义。`<peglib/parse.h>` 继续显式 opt-in，**没有**加进旧伞头 `<peglib.h>`。

- **支持范围**：非 LR、无 skipper、无 recovery、`diag_none`；执行器分派为纯编译期函数模板（无 `std::function`、无逐规则临时 `vector`、无逐 entry 虚调用），模板参数**不含 `Actions`**（`G, Tag, Skip, Build, Ctx`），识别只实例化一次，多个 Actions 在 R2 只实例化各自归约。
- **显式拒绝（不静默改道）**：
  - `G` 含 `_peg_skipper`：`recognize_into_table` `static_assert` 拒绝；可达规则 `Tag` 含 `has_recover<G>()`：`recognize_rule` 内 `static_assert` 拒绝（不株连未被引用的规则）。
  - `Ctx` 诊断非 `diag_none`：公开 `G::recognize` 两个重载以 `requires detail::rec::DiagNoneContext<Ctx>` 在重载约束层排除默认 `Context<char>`（`diag_full`/`diag_single`），内部 `recognize_into_table` 同时保留 `static_assert(DiagNoneContext<Ctx>)` 作直接内部调用的兜底，防止调用方误以为已产出完整诊断；R1 识别本身在 `diag_none` 下不记录叶诊断（也不调 `make_node()`）。R0 `test/recognition_table_test.cpp` 中 `recognize` 两行返回类型断言的探测上下文同步改为 `diag_none`（`RecCtx`），`parse` 相关断言与全部 16 例 / 279 断言计数不变（取舍经过见 §13.9 建议 A）。
  - 保留 `PegExpr` 与 `detail::cut_check<BodyExpr>` 编译期检查（`cut` 词法边界与 legacy 完全一致）。
  - 运行时 `input.has_skipper()` 为真（外部手动安装 skipper）或 `input.consuming_fold_active()` 为真（用 `requires` 检测成员是否存在）：抛 `std::logic_error`。
  - **非 LR 重入**：`evaluating` 重入按种子失败返回 `MatchStatus::fail`，不做 Warth seed/grow；这是本阶段明确的语义边界（§7.3），纯左递归或纯环文法可干净终止，左递归能力支持与否留 R3 决策。
- **位置与部分匹配约定**：`input->mark()` 与 `table.position()` 在所有组合子边界保持相等（`RecognizerContext` 的 `set_position`/`next`/`iteration_matched`/`rewind` 同步写两侧）。匹配成功为部分匹配（停在规则消费终点，`>> eof` 由文法表达全消耗）；任何规则返回 `fail`/`abort` 时回该规则起始位置，顶层失败时 `input` 与 `table` 位置回到进入时的 `start_pos` 且 `table.root_ref()` 为 nil（与 legacy `RuleEntity`/`grow` 的失败行为一致）。

### 13.2 C++20 模板结构与 MSVC 19.51 实例化边界

1. **纯 C++20 风格，无老式元编程类链**：全部新 R1 代码使用命名清晰的 `concept`（`RuleRefExpr`/`SeqExpr`/`AltExpr`/`RepeatExpr`/`ValueLeafExpr`/`VoidLeafExpr`/`RecognizableExpr`/`RecInputContext`/`DiagNoneContext` 等）与 `if constexpr (concept)` 分派；**不使用 `std::enable_if_t`、`std::void_t`、trait 继承链或递归 typelist 计算类**。编译期计算采用类模板作用域内的静态 `constexpr` 函数重载（参数为 `std::type_identity<...>` 与仅含规则 Tag 的空 `typelist<Tag...>`，靠 complete-class context 让同类所有重载在函数体内互相可见）与折叠表达式，公开查询包装为零值参 `consteval` 函数（`rec_nullable<G, E>()`、`rec_first<G, E>()`、`body_item_shape<E>()` 等）及 `inline constexpr` 变量模板（`body_item_shape_v`/`rec_cut_free_v` 等）。整个入口对 `E` 先做 `rec_clean_t`（`remove_cvref_t`）归一，使 `decltype(const auto expr)` 调用者也得到正确分派。
2. **为何避开 `bound_rule` 类体**：`G` 继承 `recognition_grammar<G>`（无 `G::node_type`）时，完整实例化 `bound_rule` 类体（或对绑定 AST 调 `map_children`/`is_container_v`/`bind_expr`）会触发 MSVC 19.51 对 `result_type` 中 `G::node_type` 的提前检查报错。R1 识别器**直接遍历未绑定 AST 值**（`Tag::body<G>()` 的缓存引用 `rec_rule_body<G, Tag>()`，子节点是 `rule_ref` 而非 `bound_rule`），以 `const E&` 引用传 AST 值，把上下文 `Skip` 作为模板参数下传（`lexeme` 传 `false`，其余容器子项沿用上下文 `Skip`——与 `bind_type` 用上下文 `Skip` 覆盖容器 `S` 完全一致），容器关节 skip 与谓词/重复/cut 语义直接对齐 `expr.h` 的 `repeat_parse`/`predicate_parse`/`commit`/`attempt`/`alt`/`RuleEntity`。
3. **MSVC 实测怪癖的规避（均有实测依据）**：
   - MSVC 19.51 对把非 `constexpr` 局部/形参左值按值传给 `consteval` 自由函数报 **C7595**（"reading a value that is unknown during constant evaluation"）。因此内部 `run`/`seq_run`/`rec_prepend` 等实现函数统一声明为 `constexpr`（在零参 `consteval` 包装内求值仍是编译期常量），公开零参包装保留 `consteval`。
   - 互递归链 `recognize_rule` ↔ `recognize_expr` ↔ 各族处理函数用 `rule_plan.h` 中统一前置声明（两阶段查找：族函数内显式 `<G, Skip, Build>` 调用前置声明的 `recognize_expr`），`recognizer_rule.h` 最后定义 `recognize_expr` 与 `recognize_rule`（与 `fold.h` 的 `fold_expr` 同一模式）。所有递归调用点前都有运行时短路条件（`lk.owns_evaluation()` 判断、循环退出分支、顺序执行的 `status != match` 守卫），不触发 **C4717**（recursive on all control paths）。
   - 恒返回的 `if constexpr` 分支一律配 `else` 块（或最终 `else` 内含 `return`），不跟裸语句，避免 Debug `/W4 /WX` 下的 **C4702**。
   - 命名避开 `peg` 全局叶对象名（如局部变量 `any` 会触发 `/W4` 下 **C4459** 隐藏全局 `peg::any`）。
4. **异常安全纪律**：
   - `ScopeDepthGuard`（`noexcept` 析构，只调非抛的 `close_scope_noexcept`）在组合子异常展开时把 scope 栈收回到打开前深度；对显式 `rewind(mark)` 已弹到同深度的情形幂等不重复弹栈。所有组合子（含 `recognize_repeat_loop`，评审修复后）都保证**先构造 guard 再 `open_scope`**，使 guard 记录的 `m_depth` 确为打开前深度。
   - 每个新算规则 `lookup_or_open` miss 后建 `RuleEvalGuard`（记录 `body_mark`）。正常 `succeed`/`fail` 后 `release()`。异常展开时 guard 先 `rewind(body_mark)`（收回本规则残留 scratch 与 scope、恢复位置）再 `fail(ref, fail)`（发布失败并关闭最内层帧），然后 `table->unlink_from_memo(ref)` **把这条因异常中断而合成发布的 `fail` 从 memo 桶链摘除**——这样复用同一 `RecognitionTable` 重新识别时不会命中“因异常而未算完”的伪失败答案；guard 的 `catch (...) { std::terminate(); }` 兜底保证析构不抛异常。LIFO 展开保证嵌套内层规则先各自收尾，`succeed`/`fail` 的 LIFO 检查全部成立。外层 `recognize_into_table` 的 `catch (...)` 在恢复输入/表位置到 `start_pos` 后原样 `throw;`。

### 13.3 头文件清单与实测行数

新增头全部位于 `include/peglib/`，ASCII-only、自包含、只依赖 `recognition_table.h`/`expr.h`（经 `leaves.h`→`context.h`）和标准库，**绝不包含 `capture.h`/`direct.h`/`semantic_fold.h`**；内部类型统一放 `namespace peg::detail::rec` 避免与 `peg::detail` 旧执行器名字冲突（与 `<peglib.h>` 同 TU 组合编译已实测通过）。

include DAG（无环）：

```text
expr.h (既有)
  -> static_info.h -> static_effects.h -> choice_plan.h
                   -> rule_plan.h (含 recognition_table.h)
                   -> recognizer_scan.h -> recognizer_sequence.h
                   -> recognizer_repeat.h -> recognizer_choice.h
                   -> recognizer_rule.h -> parse.h
```

| 文件 | 行数（clang-format 22.1.3 后） | R1 内容 |
|---|---:|---|
| `static_info.h`（新增） | 693 | 未绑定 AST 概念集、`DiagNoneContext`、`rec_rule_body` 缓存、谓词/matcher 分类（`requires`+`if constexpr`、`RecClassContains` 与 `rec_pred_class_known_for`/`rec_matcher_class_known_for` 校验 `contains` 可调用且返回可转 bool）、`rec_nullable`、`rec_first`/`rec_first_matches`、`RecKeyKind`/`RecEffect` |
| `static_effects.h`（新增） | 401 | `rec_may_left_recurse`（含直接/间接左递归）、`rec_left_effects`、`RecStaticInfo`（`dispatchable` = `first_known && !nullable && effects==none`）、`rec_reaches_cut`/`rec_cut_free`、`rec_may_abort` |
| `choice_plan.h`（新增） | 343 | `RecChoicePlan<G, Alt, Ctx>`（8 位字符 256 项 `std::array` 缓存表；其他键按 `classify` 现算；`no_match`/`direct`/`group`/`generic`）与 `RecPrefixPlan`（未绑定 `rule_ref` 共享前缀，`count>=2` 且 `PrefixTag` 非左递归） |
| `rule_plan.h`（新增） | 414 | `BodyItemShapeKind`/`body_item_shape_v`、透明转发与三 shape；`recognize_expr`/`recognize_rule` 前置声明与 `RuleMatch`；`RecSeparatedListInfo`/`rec_separated_list_v`；未绑定 chain 层形状/`RecChain`/`rec_chain_table`（64 槽 `RecChainTable`）/`rec_chain_v`/`rec_chain_level_of`（不依赖 `ACT`/`has_action`/`bound_rule`） |
| `recognizer_scan.h`（新增） | 469 | `ScopeDepthGuard`、`run_joint_skipper` 集中挂点（R3 接 skipper，R1 验证无 skipper 后为空操作）、标量叶/字面量叶/值叶/`matcher` 识别（非法 span 抛 `logic_error`）、`rec_regular_scan` 计划与纯指针 `RegularScanner` 工具 |
| `recognizer_sequence.h`（新增） | 119 | `seq`（关节 skip 挂点 + 逗号 fold + `status` 短路 + 失败 rewind）、`!`/`&`（`pred` scope，无论结果 rewind 清 scratch，子 `abort` 原样传播）、`lexeme`（`Skip=false` 下传）、`commit`（`commit` scope 上查 `cut_active` 把 `fail` 转 `abort`，成功不留 cut）、`attempt`（唯一把 `abort` 降级为 `fail`） |
| `recognizer_repeat.h`（新增） | 142 | `star`/`plus`/`times`/`opt` 精确复刻 `repeat_parse`（`rep`/`bounded` scope、`iteration_matched` 在 `++count` 后无进展判断前、最小次数不足返回普通 `fail`、子 `abort` 传播），写 `repetition`/`optional`/`group` 头并原地 `set_scratch_item` 补丁 |
| `recognizer_choice.h`（新增） | 243 | `alt_branches` 顺序循环、`RecChoicePlan` 8 位字符表分派与非表键单趟 FIRST 跳过、`alt_factored` 共享规则前缀路径（前缀 `child` 留在胜者切片内，尾部失败回 `tail_mark` 保留前缀项，尾部全失败清前缀项再试非共享分支）、`force_generic` 纯顺序对照入口 |
| `recognizer_rule.h`（新增） | 224 | `RuleEvalGuard`、`recognize_rule`（`SkipMode` 键、`lookup_or_open`/`succeed`/`fail`/memo 三态命中/重入种子失败/统一 `push_child`）、`recognize_expr` 总分派、`recognize_into_table` 两个入口 |
| `parse.h`（修改，237→248） | 248 | 包含 `recognizer_rule.h`；定义 `G::recognize` 两个重载（公开 `requires` 约束 `diag_none`）；`parse`/`reduce`/`seal` 继续仅声明 |

对 R0 头的小幅修改（R1 初版未改 `recognition_table_test.cpp`；后续契约澄清仅把其中 `recognize` 两行类型断言的探测上下文改为 `diag_none`，见 §13.9）：

- `recognition_entry.h`（631→650）：`BodyItemKind` 末尾加 `group`、`BodyItem::group` 工厂、`require_range` 放行 `group`、注释写入完整布局契约；保持 `BodyItem` 16 B。
- `recognition_memo.h`（283→333）：`MemoBuckets::unlink_below`（单趟原地链拼接、无分配 `noexcept`、返回摘除数、保护 `evaluating`/`lr_seed`/`protected_sorted`）。
- `recognition_scope.h`（188→196）：新增 `pop_noexcept`（既有 `pop()` 抛错行为不变）。
- `recognition_table.h`（490→626）：`ScratchStack::set_item`（body 相对下标，限当前最内层帧）；`RecognitionTable` 加 `open_scope(kind, pos)` 双参重载（原单参委托它）、`body_item_count()`、`set_scratch_item()`、`close_scope_noexcept()`、`lowest_reach()`、`sweep_memo_below_floor()`、`unlink_from_memo()` 与私有 `m_swept_memo_links`；`cut()`/`iteration_matched()` 接摊销 sweep（注释同步更新）；`RecognizerContext` 加 `position`/`set_position`/`reset`/`next`/`open_scope(kind)`/`close_scope`/`iteration_matched`/`lowest_reach` 同步辅助（原有 `mark`/`rewind`/`cut` 签名不变）。`invariants_hold()` 检查项保持 R0 原样。
- 另对 `test/perf/recognition_r0_probe.cpp` 做了一处集成适配：其 `ProbeContext`/`ctx` 参数类型从 `peg::Context<char>`（`diag_full`）改为 `peg::Context<char, void, peg::diag_none>`。原因是 R0 探针在 `recognize` 仅声明时就对 `diag_full` 实例化了调用点，而 R1 按边界给 `recognize` 加了 `diag_none` 静态断言；改为 `diag_none` 后全部 R0 API 类型 `static_assert` 原样保留并编译通过（§12.7 的 R0 快照数字仍是当时仅声明时的测量）。

所有新增/修改头均低于 800 行拆分硬上限。`recognizer_sequence.h`（119 行）与 `recognizer_repeat.h`（142 行）因各自单一职责族较小而低于 300 行目标带下沿，刻意不为凑行数拆散族内共享循环或填注释；其余新增头为 224–693 行（`static_info.h` 与 `static_effects.h` 即为把首版 1212 行单文件按职责拆开的结果；行数为评审修复后实测）。纯类型与值层面：`sizeof(RecognitionEntry)==28`、`sizeof(BodyItem)==16`、`sizeof(ScopeRecord)==12`、`sizeof(RecChoiceEntry)==8` 均有 `static_assert` 锁定。

### 13.4 BodyItem 契约与 R2 消费约定摘要

精确契约已写入 `recognition_entry.h` 注释和本文 §6.3，要点：

- Build 模式下匹配的 `rule_ref` 贡献 1 个 `child`，值叶贡献 1 个 `leaf`，`void` 叶/谓词/`cut`/`seq` 不额外贡献项；`choice`/`optional`/`repetition` 头项在区间前、区间下标相对所属 entry body；`variable` 形态的重复子项每轮套一个 `group` 头以消除变长轮内项数歧义（注意：`alt` 自身作为子表达式时虽只产 1 个 `choice` 头加胜者切片，整体 shape 是 `variable`；而纯 `tok_is` 叶自身是 `zero`）。
- Drop 模式零 BodyItem（`body_storage_size()==0`、entry `body_count==0`），memo 识别状态与终点照常缓存；R1 单测对每次差分比较验证 **Build 与 Drop 产生的 `entries()` 序列（`rule`/`source_begin`/`source_end`/`status`/`skip` flag）逐项完全一致**。
- R2 归约器按静态未绑定表达式类型驱动游标即可无歧义消费 body；`list`（`item >> *(sep >> item)` / `+`）与 `chain` 阶梯在 R1 都走普通 `seq`+重复/可选表达式识别（保留完整 `rep` scope、`iteration_matched`、cut/floor 与 memo 语义），产出的标准 BodyItem 供 R2 静态列表/chain hooks 解释。`RecSeparatedListInfo` 与 `RecChain`/`rec_chain_v`/`rec_chain_table`/`rec_chain_level_of` 是纯静态计划层（`Ops` 静态表按 capture 约定要求值 `tok(tok_is)` 或同 token 类型的 `tok(tok_is)` `alt`；void `tok_is` 算子的链阶梯识别本身完全支持并测试，只是静态 `rec_chain_v` 为 false）。`RegularScanner` 作为独立纯指针工具实现并与 `expr.parse` 差分等价验证，**不**放在会跳过 `iteration_matched` floor 推进的循环里偷换语义（R5 可在明确 cut-free/无 floor 依赖条件下研究启用）。

### 13.5 测试规模与差分方法

CTest 可执行测试共两个 R0/R1 目标（`test/recognition_table_test.cpp` 除 `recognize` 两行类型断言的探测上下文改为 `diag_none` 外原样）：

| 可执行目标 | 源文件 | test case | 断言数 | 说明 |
|---|---|---:|---:|---|
| `peglib_recognition_table_test` | `recognition_table_test.cpp` | 16 | 279 | R0 回归（`recognize` 探测上下文为 `diag_none`，16/279 不变），全部通过 |
| `peglib_recognition_core_test` | `recognition_plan_test.cpp`（8 例）+ `recognition_core_test.cpp`（23 例） | **31** | **2,460,924** | R1 新增（含评审修复新增 3 例），全部通过 |

`recognition_plan_test.cpp`（8 例 / 4,436 断言）覆盖：`BodyItemShape` 与概念映射、`rec_nullable`/`RecFirst`/`RecStaticInfo`（含 `classified`/`zero_width` matcher 与 `commit`/`attempt`/`any_t` 边界）、`rec_may_left_recurse`（直接与互递归左递归、右递归不误报）、`rec_cut_free`/`rec_reaches_cut`/`rec_may_abort`、**`dispatchable && !matches` 必不匹配的安全性性质测试**（对纯表达式 AST 在样本串所有起点调用未绑定 `e.parse` 验证跳过安全；评审补充覆盖缺 `contains`、错误参数 `contains`、返回非 bool 可转换类型 `contains` 的 `classified` `pred`/`matcher`，并断言 `pred` 回退精确 `p.f`、`matcher` 非 EOF 保守探为真而 EOF 仍排除）、`RecChoicePlan`（字符表 `direct`/`group`/`no_match`/`generic`、EOF `m_outside`、非 dispatchable 尾分支行为、token_id 大编号无表界现算、混合/unknown kind，以及无 `contains` matcher 不错产 `no_match`）、`RecPrefixPlan` 正负例（裸 `rule_ref` 与 `seq` 混排共享、左递归 `PrefixTag` 拒绝）、`RecSeparatedListInfo` 正负例、chain 层表 `Levels`/`Base`/`count`/`rec_chain_table`/`rec_chain_level_of` 与多类负例（跨层重复算子、void `tok_is` 算子、Base 可达 cut、>64 算子防越界）、`RegularScanner` 与未绑定 `expr.parse` 在纯标量正则 AST 上的位置/结果差分。

`recognition_core_test.cpp`（23 例 / 2,456,488 断言）覆盖：

1. **全部叶与位置**：所有叶类型在首/中/尾/EOF 与非零起点 `k`（`ctx.reset(k)` 后 `source_begin == k`、`span` 起点为 `k`）的 match/fail、消费长度；`lit` 部分匹配失败回起点；`eol` 的 `\r\n`/`\n`/`\r`；Build/Drop 一致性、Drop 下 `body_storage_size()==0` 而 entry `match` 状态与 `source_end` 保留。
2. **CommitCore 12 条规则移植差分**：`commit_test.cpp` 的 `CommitCore` 实际有 **12** 条 `RULE`（比计划文字“11 条”多 `exact_choice`/`a` 等全部列出），本测试把 **12 条全部**移植到 `recognition_grammar` 并与原样 `peg::grammar<CommitLegacy, void>` 在 `Context<char, void, diag_none>` 上差分：固定用例全起点 + 固定种子 **2,500** 条随机串，比对 `bool`、`ctx.mark()`、根发布状态（区分 `fail` 与 `abort`）以及 Build/Drop 一致。
3. **memo 命中与重入**：
   - `match` 命中（`&lc >> lc`）：谓词内算一次，第二次 memo 命中不重算谓词叶（计数 `calls == 1`）、不新增 entry、父 body 恰 1 个 `child` 且 `BodyStorage` 不重复复制 body；
   - `fail` 命中（含 `fail_hit_alt` 与 sweep 后重查验证）：`fail` entry 状态与 `source_end == source_begin` 正确、失败分支残留项零泄漏；
   - `abort` 命中 + `attempt`（`attempt(rr) | rr`、`attempt(rr) | attempt(rr)` 与外层 `attempt(rr)` 对照）：验证第一次发布 `abort`、第二次 memo 命中 `abort` 不重算（计数为 1），前者整体 `abort` 失败、后者被 `attempt` 降级为普通 `fail`，与 legacy 完全一致；
   - 重入与环：`a = (a >> 'x') | 'a'` 在 `"aaa"` 种子失败基例匹配 1 个字符、entry 仅 1 条且原地 `match`；纯循环 `c = c >> 'x'` 干净失败；互递归环 `m1/m2` 正常走非环分支；全程 `invariants_hold()`；
   - packrat 上界：7 条规则的重叠子问题文法在 40 字符上验证 `CountPred` 调用次数 `<= N + 1` 且 `entry_count() <= 规则数 × (N+1)`；
   - `SkipMode` 键：`&num >> lexeme(num)` 使 `num` 在同位置产生 `skip`/`no_skip` 两个独立 entry 与 `skipped()` flag，父 `child` 指向 `no_skip` entry。
4. **scratch/scope 与中间态不变量**：失败分支推了多个 `child` 后回滚、谓词 `&`/`!` 内子项零泄漏；在 `matcher` 回调内通过全局指针直接对**执行中间态**调用 `table.invariants_hold()` 与 `memo_buckets().invariants_hold()`，多次触发全部成立。
5. **cut/floor 与 memo 桶链接驱逐**：
   - `MemoBuckets::unlink_below` 专门构造哈希同桶 4 节点链，一次摘除头/中/尾混合节点，同时验证 `protected_sorted`、`evaluating` 状态、`lr_seed` 标志三类保护全部生效，`memo_next`/flags/`m_size` 与 `invariants_hold` 精确一致；
   - 显式 `sweep_memo_below_floor()`：根成功后 floor 提到末端，验证 3 个子 `sub` 链接被摘除（`find_memo` 为 nil、flag 清除）而 `m_root` 保留、`entry_count()` 与 `body_storage_size()` 不变、根 body 的 3 个 `child` 仍解析到完整子 entry 和子 body；
   - 中途（`matcher` 回调内）sweep：活跃 scratch 中的 `child` 引用保护使 `removed == 0`，根结束后再 sweep 正常清除；
   - **摊销自动 sweep**（无手动调用）：`*(!bad >> it)` 在 300 个 `'a'` 上让 `bad` 在每个位置产生 `fail` entry 而 rep floor 每轮推进，验证摊销机制自动摘除 floor 以下不可达链接（`bad` 链接数 `<` entry 总数、链接总数 `<` entry 总数），同时被父 body 引用的 `it`/`bad` 对应成功 body 完整（`verify_root_body` 全过）。
6. **move-only**：`Context<char, std::unique_ptr<int>, diag_none>` 识别并保留 user 数据；`RecognitionTable` 移动构造与移动赋值后 `EntryRef` 与 `root_ref` 不变、`invariants_hold` 成立，在新表对象上继续识别其他规则时命中移动前缓存的 memo（子规则同位置 entry 不增加）。
7. **列表与 chain**：
   - 分隔列表 `ls`/`ls_full`/`lp`/`rep_one_direct`/`rep_zero_direct`/`ws_list`（`lexeme` 关节）/`lex_list`（`lexeme` 包装规则）与 legacy 多起点差分，含悬空尾分隔符 `1,2,` 回卷到 `,` 前与 `+` 最小次数失败；`one`（无 `group` 直接 N 个 `child`）、`zero`（空区间 `count` 轮）、`variable`（平铺 `group`）三种重复区间逐一核对精确下标；
   - 移植 6 级优先级阶梯（含右结合 `-((op) >> next)`、括号回 `exp` 的非左递归互引用、多算子 `alt`）到无 ACT 的 `recognition_grammar`（分别实例化 void `tok_is` 算子与值 `tok(tok_is)` 算子两套文法）与 **6 级 ladder token 随机差分**（1,800 条随机 token 序列 + 13 组 curated 全部起点）；
   - 精确核对组内布局：void `tok_is` 算子组内为 `choice` 头 + `child` 项（或直接单层组内 1 项 `child` 的 `mul_e`），value `tok` 算子组内多一个 `leaf`，以及长链 300 项（599 token）在 `add_e` 上 body 精确为 `899` 项（void 算子 `alt` 组内 `[choice][child]` 共 2 项/组）与 `1,198` 项（value 算子 `alt` 组内 `[choice][leaf][child]` 共 3 项/组），`repetition.count() == 299` 且消费模拟器零剩余消费完。
8. **BodyItem 契约消费模拟器 + 19 入口大规模 legacy 差分**：
   - 测试内实现了按**静态未绑定表达式类型**走查 `EntryRange` 的消费模拟器（`consume_body_items`/`consume_rule_entry`），对 `child` 递归进入子 entry 并校验 `match` 状态与 span 包含关系，对 `choice`/`optional`/`repetition`/`group` 校验区间包含与下标衔接关系，并在每个规则体末尾断言**游标恰好等于 body 大小（零剩余项）**；
   - 差分文法通过 **X-macro `DIFF_BODIES(M)`** 把同一份表达式文本展开进 `DiffRec : recognition_grammar`（无 ACT）和 `DiffLegacy : peg::grammar<..., void>`。对 `DiffLegacy` 的值型体规则加空泛型 `ACT(name) = [](auto&&...) {};` 绕过 legacy `rule_entity` 的无 ACT 结果类型 `static_assert`（`action_matches` 对泛型 lambda 与 `Result=void` 恒真，而 legacy `parse` 只识别从不执行 ACT），使所有 `bound_rule` 结果类型统一为 `void`、避开 legacy `alt_result` 类型不一致限制；
   - **19 个非左递归规则入口**（编译期 `static_assert(!rec_may_left_recurse)` 全部锁定）覆盖全部叶、组合子、commit/cut/attempt、`lexeme`、谓词、`tok`/`tok_lit`/`matcher`、分隔列表、右嵌套括号递归、`choice` 计划分支与共享前缀 `rp`（`count==3` 触发 `alt_factored`）；对每个入口跑固定边界/curated 输入全起点 + 固定种子 **5,000 条随机短字符串**（部分随机串从非零起点 `k` 开始），合计 **超过 95,000 个随机差分规则案例**（实际计数器断言 `counter >= 19*5000`，另加全部 curated 案例）。每个案例比较 legacy `parse` 的 `bool` 与 `ctx.mark()`、Build 与 Drop 的 `bool`/`pos`/根发布状态/根 `root_ref()` 一致性以及 Build/Drop **全部 entry 元组逐项相等**；对全部 curated 与每第 4 条随机串做完整 memo/table `invariants_hold` 与 Build 成功根 body 的递归消费模拟器校验。
   - **计划加速 vs 强制通用顺序等价**：对 `fa`（`RecPrefixPlan` 启用）、`ch4`（`RecChoicePlan`）和含 `commit` 的 `cut_alt` 在固定 + 1,500 条随机串上分别调用 `recognize_alt_expr(..., force_generic=false/true)` 独立走规则发布，断言状态、位置、body 逐项内容（`child` 按所指 entry 的 `(rule, span)` 比较）完全一致且双方都能被消费模拟器零剩余消费完。
9. **异常安全、公开 API 与能力拒绝**：第 5 层嵌套规则内 `matcher` 抛 `std::runtime_error("boom-expected")`（同时现场有多个开放规则帧和 `alt` scope），捕获后消息原样不变、`open_rule_count()==0`、`scratch_size()==0`、`scope_depth()==0`、`invariants_hold()` 为真、位置回非零 `start_pos`、无遗留 `evaluating` entry；随后**复用同一 `RecognitionTable` 与同一 `Context`** 关闭抛出开关重新识别至 EOF 成功并过消费模拟器；非法 `matcher` span 两种抛 `logic_error` 路径同样清理完整且同表可复用。`G::recognize` 两个公开重载的返回类型与行为（另以概念静态断言锁定 `diag_none` 满足公开 `requires` 约束而 `diag_full`/`diag_single` 不满足）、R2 保留的 `G::parse` 精确 `decltype` 返回类型锁定；`has_skipper()` 运行时为真与 `ConsumingFold` 活跃期识别均抛 `logic_error` 且恢复后立即可识别。
10. **评审修复定向回归（3 个新增用例）**：(a) 缺 `contains`、错误参数 `contains`、返回非 bool 可转换类型 `contains` 的 `classified` 谓词与 matcher 文法与 legacy 在 curated 全起点与 1,500 条随机串上差分，覆盖 `Build`、Drop 内部入口、公开 `G::recognize` 三路的成败/位置/根状态一致、表不变量与 `verify_root_body`；(b) 无外层规则帧、`Build=false`、纯叶 `matcher` 在首轮迭代即抛错时直接调用 `recognize_star_expr`/`recognize_plus_expr`/`recognize_opt_expr`（此时场内没有任何 `RuleEvalGuard`，只能由循环自己的 `ScopeDepthGuard` 收栈），断言捕获异常后 `scope_depth()==0`、`open_rule_count()==0`、`scratch_size()==0` 且不变量成立（此测试在修复前会因 rep/bounded scope 残留而失败）；(c) `token_id` 非表模式 `alt`（纯 dispatchable 算子分支与含 `attempt` 非 dispatchable 混合分支）在 3,000 组随机 token 序列上按 4 个入口与 legacy 差分。

差分 oracle 的两处工程细节（只用于测试，不进库）：(a) 上文的空泛型 `ACT` 只为绕过旧执行器静态结果类型约束，识别期从不执行；(b) chain legacy oracle 把 `num` 与括号 token 写成纯 `tok_is` void 叶而非 `tok(tok_is)`——因为 `tok_t::parse` 只是包装 `inner.parse` 的结果节点而消费位置与成败完全由 `inner` 决定，识别完全等价，同时避免 legacy `expr.h` 的 `alt_result` 对分支表达式结果类型一致性的要求。新 `recognition_grammar` 侧两种 `tok`/`tok_is` 写法的文法各自都与同一 legacy oracle 差分通过，传递证明它们识别结果相同。

### 13.6 构建、ASan、静态分析、单头与零重编门禁结果

验证机环境：Windows x64，Visual Studio 18 Community，MSVC **19.51.36260**（toolset `14.51.36231`），CMake `4.4.5`，生成器 `Visual Studio 18 2026`。用户要求本轮**暂不研究 GCC 与 Clang 编译器构建矩阵**，故编译/测试/ASan 只跑 MSVC；VS 自带的 `clang-tidy`/`clang-format`（22.1.3）作为静态分析与格式工具运行，不修改 `direct.h` 既有问题。所有 CMake 构建均显式 `--target` 定向构建，**从不跑无 `--target` 的全量 `ALL_BUILD`**。

| 门禁 | 命令/方法要点 | 结果 |
|---|---|---|
| MSVC Release 定向构建 | `cmake -S . -B build-r0-msvc -G "Visual Studio 18 2026" -A x64 -DCMAKE_CONFIGURATION_TYPES=Release`；构建 `peglib_recognition_table_test`、`peglib_recognition_core_test`、`peglib_recognition_r0_probe_1/2/3`、`peglib_recognition_r1_probe_1/2/3`、`peglib_commit_test`、`peglib_direct_test`（继承 `/W4 /WX /utf-8 /bigobj`） | 全部 10 个目标通过、0 告警 |
| MSVC Release CTest | `ctest --test-dir build-r0-msvc -C Release -R '^(peglib_recognition_table_test\|peglib_recognition_core_test\|peglib_commit_test\|peglib_direct_test)$' --output-on-failure` | **4/4 通过**（评审修复后复跑约 1.1–2.3 s；R0 测试 16/279，R1 测试 31/2,460,924） |
| MSVC Debug 定向构建与 CTest（初版实测） | `cmake -S . -B build-r1-msvc -G "Visual Studio 18 2026" -A x64`；只构建上述 8 个 R0/R1 目标（`--config Debug`）后 `ctest --test-dir build-r1-msvc -C Debug -R '^(peglib_recognition_table_test\|peglib_recognition_core_test)$' --output-on-failure` | 8 目标全部 `/W4 /WX` 通过（无 C4702/C4717）；**CTest 2/2 通过**（单独无并行负载时总耗时约 6.81 s；最终格式化复跑与其他构建并行时约 13.83 s，均 0 失败；对应当时 28 例断言集） |
| MSVC ASan（Release，初版实测） | `build-r1-asan-msvc` 以 `-DCMAKE_CXX_FLAGS="/EHsc /Zi /fsanitize=address"`、`-DCMAKE_EXE_LINKER_FLAGS=/DEBUG`、`-DCMAKE_CONFIGURATION_TYPES=Release` 配置（保留 `/EHsc`，否则覆盖默认 flags 会丢 `/EHsc`；加 `/Zi` 消除 `/WX` 下的 C5072），构建两个测试目标，复制 `VC/Tools/MSVC/14.51.36231/bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll` 到测试 exe 同目录后跑 CTest | **CTest 2/2 通过，0 ASan 报告**（16/279 与 28/2,067,076 全过，为初版断言集）。核实有效性：`dumpbin /dependents` 确认测试 exe 导入 `clang_rt.asan_dynamic-x86_64.dll`；另编译运行故意 `malloc` 越界写的阳性对照程序，ASan 如期报 `AddressSanitizer` 并以非零码退出（阳性对照临时产物已删除） |

> 复测口径说明：上表中 Debug 与 ASan 两行保留 **R1 初版（提交 `a5b783d`）实测值**；评审修复后按用户要求只复跑了 Release 定向构建/CTest、clang-tidy、单头、零重编与编译规模测量，**未重跑 Debug 与 ASan**。修复均为局部 `constexpr` 判定与栈 guard 顺序调整，但不能据此声称新代码已跑过 ASan。
| VS 自带 clang-tidy 22.1.3 | 二进制 `C:\Program Files\Microsoft Visual Studio\18\Community\VC\Tools\Llvm\x64\bin\clang-tidy.exe`，在 `vcvars64.bat` 导出的 MSVC `INCLUDE` 环境下对 `test/perf/recognition_r1_probe.cpp` 加载仓库根 `.clang-tidy`（`WarningsAsErrors: '*'`）跑 `RECOGNITION_R1_PROBE_MODE=1/2/3` 三种实例化，不加任何 `NOLINT` | **R1 新头与探针自身 0 条告警**：按 `--header-filter` 限定 R1 核心头时三种模式退出码均为 **0**、诊断 **0**；不限 `--header-filter` 的全量输出诊断列表中除 **2 条既有旧头基线项**：`context.h:1039` 与 `expr.h:1585` 的 `bugprone-branch-clone` 外为空（这 2 条因 `.clang-tidy` 的 `WarningsAsErrors: '*'` 显示为 `error` 并使全量运行退出码非零，但诊断码仍归 `bugprone-branch-clone`，无源码前端编译错误；在未修改的 R0 探针 `recognition_r0_probe.cpp` 上同样复现这 2 条，归属确认为旧头基线而非 R1 代码，未改旧头或 `.clang-tidy`）。评审修复后按同一方法复跑结论不变（限定 R1 头 `--header-filter` 三种模式 exit 0 / 0 诊断；全量输出仍只有这 2 条旧头项，0 条其他告警）。`test/tidy_check.cpp` 未修改（它经 `<peglib.h>` 拉入 `direct.h` 的既有 Clang 解析问题，按计划不在 R1 顺手修） |
| 单头自包含 + `<peglib.h>` 共存（无 `/bigobj`） | 14 个头（9 个新增 R1 头 + `recognition_entry.h`/`recognition_memo.h`/`recognition_scope.h`/`recognition_table.h`/`parse.h`）各写“只含该头 + 该族最小触发实例化代码”的 TU，分别以**单独包含**和**先含 `<peglib.h>` 再含该头**两种顺序共 28 个 TU，用 `cl /nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8`（**不加 `/bigobj`**）编译为 `.obj` | **28/28 全部通过（0 失败、0 告警）**。两个 R1 测试 `.cpp` 另以 `/Od /D_DEBUG /MTd /W4 /WX` 编译通过（CMake 测试目标标准含 `/bigobj`；不带 `/bigobj` 时 `recognition_plan_test.cpp` 也能过，而体量很大的 `recognition_core_test.cpp` 触发 MSVC `C1128` 目标文件段数上限，与代码告警无关，仓库测试目标本就有 `/bigobj`）。评审修复后重跑 14 个相关头的“单含目标头”与“先含 `<peglib.h>` 再含目标头”共 **28 个 TU**（`/O2 /W4 /WX`、无 `/bigobj`）**28/28 通过**，`recognition_r1_probe_1/2/3` 模板实例化 TU 亦在 CMake 目标下通过 |
| 旧执行器零耦合/零重编实证 | 在 Release 先定向构建 `peglib_commit_test`、`peglib_direct_test`；记录两目标 `.obj` 与 `.exe` 的 `LastWriteTimeUtc.Ticks` 与 .NET SHA-256；对全部 9 个新增 R1 头与 5 个修改的 R0 识别头 `parse.h` **仅 touch mtime**（不改内容）；再 `--target` 构建这两个旧目标 | 两旧 `.cpp` **均未重编**（构建日志无对应源文件编译项），两 `.obj` 与 `.exe` 的 **mtime ticks 与 SHA-256 前后完全相等**。对照组随后构建 R0/R1 测试目标：`recognition_core_test.cpp` 确实重编、`recognition_core_test.obj` mtime 前进（证明 touch 对依赖图有效）。随后同 4 项 CTest 全过。评审修复后再次 touch 全部 14 个识别相关头（含本轮改动的全部 5 个头）定向构建两旧目标，`commit_test.obj`/`direct_test.obj` 与两个 `.exe` 的 mtime ticks 均保持不变、无源文件重编（产物字节与刚跑过 4/4 CTest 的版本完全一致） |
| 格式、ASCII、diff | VS 18 `clang-format.exe`（22.1.3）`--style=file` 对所有改动/新增 `include/`、`test/` `.h`/`.cpp` 执行 `-i` 后 `--dry-run -Werror`；`LC_ALL=C grep -rn '[^[:print:][:space:]]' include --include='*.h'`；`git diff --check` | 全部通过：格式 dry-run 0 违规，ASCII grep 无输出，`git diff --check` 无空白错误；源码统一 LF 换行，工作区 `git status` 仅含本阶段预期改动文件 |

### 13.7 MSVC 编译规模基线（无 `/bigobj`，3 样本）

脚本与探针：

- 新增 `test/perf/recognition_r1_probe.cpp`：**只包含 `<peglib/parse.h>` 与 `<peglib/context.h>`**（不含 `<peglib.h>`/`direct.h`/`capture.h`/doctest），已注册为默认 `ALL` 中的 OBJECT 目标 `peglib_recognition_r1_probe_1/2/3`，同时作为上面的 clang-tidy 分析 TU。其主文法 `ProbeGrammar`（约 20 条规则）覆盖全部叶/组合子、列表（含 `+` 尾列表与 `lexeme` 关节）、共享前缀 `factored`（`RecPrefixPlan` 启用）、`choice8`（含非 dispatchable 分支的 `group`/`generic`）、多层 `lit` `kw`、左递归之外的括号递归 `sum`/`term`、多层 `commit`/`cut`/`attempt`；另有两个 token 链文法 `TokenChain`（void `tok_is` 算子，4 层阶梯）与 `ValueChain`（值 `tok(tok_is)` 算子含 `alt` 多算子）。
  - mode 1（`drop`）：实例化 `ProbeGrammar::recognize(ctx)` 与 `G::recognize(rule, ctx)` 共 8 个入口（全部走 `Build=false` 核心）；
  - mode 2（`build`）：实例化 `detail::rec::recognize_into_table<..., Build=true>` 共 **15** 个入口（11 个 `ProbeGrammar` 规则入口 + `TokenChain` 3 个入口与 `ValueChain` 1 个入口，含 `token` 上下文实例化）；
  - mode 3（`both`）：实例化 `G::recognize` 2 个、`Build=true` 7 个、`Build=false` 内部入口 1 个、token Build 2 个，加 `ParseResult`/`G::parse` 声明类型 `static_assert`（不链接）。
- 新增 `test/perf/recognition_r1_scale.ps1`：沿用 R0 脚本方法（`vswhere` 找 VS、`vcvars64.bat` 导出一次环境后每次直接启动 `cl.exe` 进程、5 ms 轮询 `WorkingSet64` 与可读 `PeakWorkingSet64` 取大、stdout/stderr 异步读防死锁），flags 为 `/nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8`，**不加 `/bigobj`**，默认 `-Samples 3`，输出 JSON/CSV/summary 到 `build-recognition-r1-scale`。

实测数据（评审修复后于 2026-12-24 重测，`cl.exe` FileVersion `19.51.36260.0`，ProductVersion `14.51.36260.0`，无并行负载单独运行）：

| R1 模式 | 3 次编译耗时（ms，按样本顺序） | min–max（ms） | 峰值 WS 3 样本字节 | 峰值 WS（MiB） | `.obj` 字节 |
|---|---|---|---|---|---:|
| 1 `drop` | 6052 / 5687 / 5614 | 5614–6052 | 235,642,880 / 235,655,168 / 235,622,400 | 224.7 | **4,305,730** |
| 2 `build` | 6936 / 7110 / 7364 | 6936–7364 | 253,579,264 / 253,612,032 / 253,681,664 | 241.8–241.9 | **7,046,028** |
| 3 `both` | 7198 / 7347 / 7617 | 7198–7617 | 251,895,808 / 251,990,016 / 252,035,072 | 240.2–240.4 | **8,002,176** |

与 R1 初版快照对照：`.obj` 在 `drop` 基本不变（4,306,255→4,305,730 B），在 `build` 由 7,539,999 降到 **7,046,028 B**（约 −0.49 MB）、`both` 由 8,496,475 降到 **8,002,176 B**（约 −0.49 MB）——主要来自非表键 `alt` 不再实例化静态 `RecChoicePlan` 与 `classify` 二次扫描路径；峰值 WS 在 `build`/`both` 由约 249.8/245.1 MiB 降到约 241.9/240.4 MiB，`drop` 单次运行由约 220 到 224.7 MiB（3 样本墙钟仍含秒级环境噪声，故仍只记基线不设硬门）。

同机对照（R1 初版同机快照）：用同一脚本方法重跑**当前分支上的 R0 探针**（`test/perf/recognition_r0_scale.ps1`，输出目录 `build-recognition-r0-scale-after-r1`）：

| R0 探针在 R1 代码下模式 | 3 次编译耗时（ms） | min–max（ms） | 峰值 WS 范围（字节） | 峰值 WS（MiB，约） | `.obj` 字节 |
|---|---|---|---|---|---:|
| 1 `typed` | 4220 / 4253 / 4294 | 4220–4294 | 186,236,928–186,380,288 | 177.6–177.7 | **1,574,689** |
| 2 `value_type` | 4039 / 4190 / 4276 | 4039–4276 | 184,184,832–184,299,520 | 175.7–175.8 | **1,440,423** |
| 3 `all+reuse` | 4637 / 4446 / 3301 | 3301–4637 | 187,985,920–188,043,264 | 179.3 | **1,453,435** |

观察与口径说明（**仅作 R1 起点基线记录，不设编译时间/体积硬门**）：

1. **R1 测的是真实识别器函数体实例化规模**，与 §12.7 R0“`recognize`/`parse`/`reduce` 只有声明时的纯调用胶水”口径完全不同：R0 探针在 R1 定义 `recognize` 后重测，`.obj` 也从 §12.7 快照的约 35 KB 涨到 **1.44–1.57 MB**（仅 Drop `recognize` 被真正实例化后含识别代码体），耗时从约 1.2 s 涨到约 4 s、峰值 WS 从约 160 MiB 到约 176–179 MiB——这正是 R0 文档预告的“声明口径”与“识别器本体口径”的差异。
2. R1 探针本身也比 R0 `Calc`（5 规则、无 `ACT`）大得多（`ProbeGrammar` 约 20 条规则 + 两套 5 层 token chain 文法），且 mode 2/3 一次实例化 15 个 `Build=true` 或 Build+Drop 混合的多规则入口模板（`recognize_rule<G, Tag, Skip, Build, Ctx>` 按规则 Tag 各自实例化）。因此三种模式 `.obj` 为 4.31–8.00 MB，峰值内存约 224–242 MiB；3 样本耗时区间显示单进程墙钟有秒级噪声，故只记基线不设时间门。
3. **跨消费者零重复实例化结构已落实**：R1 识别模板只依赖 `(G, Tag, Skip, Build, Ctx)`，不含任何 `Actions` 类型；R2 接入 typed/FixedV 归约时多个 Actions 复用同一组已实例化的识别函数体，不会把识别器再实例化 N 份。后续若要压编译体积/内存，候选方向（留给 R4/R5 结合运行时 benchmark 评估，不在 R1 擅改语义）包括：非模板公共运行路径、减少单 TU 中重复入口模板或按规则族合并冷路径；R1 已保证**无需 `/bigobj`、无 C1202 模板深度问题**。

### 13.8 留给 R2 / R3 的边界与已知限制

- **R2（Actions 与表发布）**：**已完成（首轮记录见第 14 节，`reducer` 单入口定稿与复测见第 15 节）**。`seal(EntryRef)&&`、`ParseResult::reduce` 与 `G::parse` 四个重载已定义；按 §6.3/§13.4 契约消费全部 BodyItem；seal 丢弃不可达投机 entry 与孤儿 body 且不保留 memo 工作区；yueshi AST（typed）与 bytecode（固定 value_type）已接入并差分通过；typed 类型映射按顶层查询共享，typed Actions 契约最终定稿为单入口 `actions.reducer(Tag{})(Span, args...)`，用 Reducer 静态种子（`result_type` / 单显式返回 `operator()` / `ResultOnlyReducer<R>`）解决 `pow_exp`/`unop_exp` 参数类型环，并统一 `InferenceData::ok`/`rule_box` 整图验证。另为跨编译器兼容把 R1 `static_effects.h` 的 `RecReachesCut` 从路径级简单路径枚举改为入队去重 BFS 的线性图可达（签名与语义不变，消除 Clang 在 `LuaParser` 上的常量求值步数超限，见 §14.3）。
- **R3（能力与迁移）**：接入 `PEG_SKIPPER`（集中挂点 `run_joint_skipper` 与各关节 `Skip` 参数已就位，识别时需同时更新 `m_position`/位置一致性并明确 skipper 的 memo 策略与 `SkipMode` 键语义）、`PEG_RECOVER`（解除可达规则 `static_assert` 并写回 recovery 答案）、左递归能力边界决策（R1 目前对 `evaluating` 重入统一按种子失败，**对 `G::recognize` 调用方意味着左递归文法不会自动获得 legacy LR 匹配结果**——R3 决定迁移或显式拒绝 LR 入口，调用方迁移前不得把 LR 文法的 R1 `recognize` 结果当作 legacy LR 结果）；`diag_full`/`diag_single` 诊断摘要与失败摘要 memo 重放、分页输入 `release_before`（`InputContext` 非 const 释放接口）；R3 再决定把新入口合入 `PEG_GRAMMAR`/`<peglib.h>` 并同步 `test/tidy_check.cpp` 与全量 CI 编译矩阵。
- **本轮按用户约束未做的验证**：未运行 GCC 或 Clang 编译器的构建/测试矩阵；`direct.h:273` 在 Clang 下的既有解析错误与旧头 2 条 `bugprone-branch-clone` 基线未在本轮顺手修改（`tidy_check.cpp` 未动）。提交 CI 前如需全编译器矩阵结果，应在 CI 上跑现有 `ci.yml` 与 `quality.yml`。

### 13.9 评审修复与建议取舍（2026-12-24）

R1 初版提交 `a5b783d` 后做了一轮独立代码评审（通读新头并对照 `expr.h`/`context.h`/`capture.h` 复核语义，并用临时 MSVC 探针实测复现疑点；探针与临时产物已全部清理，未进库）。确认并处理如下：

1. **[已修] `classified = true` 但缺少可用 `contains` 时分支被错误跳过（可复现误报不匹配）**：
   - 根因：`rec_pred_classified`/`rec_matcher_classified` 只查 `F::classified`（后者另查 `zero_width`），而 `rec_pred_class_contains`/`rec_matcher_class_contains` 在 `F::contains` 不可用时静默返回 `false`。于是 `RecStaticInfo::dispatchable` 为真且 `rec_first_matches` 恒为假，FIRST/ChoicePlan 把本该匹配的分支当作“确定不匹配”跳过。实测 `(pred(P) >> 'x') | ('a' >> 'z')`（`P` 的 `operator()` 匹配 `'a'`、`classified=true` 但无 `contains`）在 `"ax"` 上 legacy 匹配、R1 返回失败；`matcher` 同类声明亦复现。
   - 修复（对齐 `capture.h` 中 `predicate_class`/`matcher_class` 的契约——`classified` 必须与可用 `contains` 同时提供，缺成员即类未知、走通用顺序路径）：
     - 新增 `concept RecClassContains`：`requires(const rec_clean_t<Elem>& e) { { F::contains(e) } -> std::convertible_to<bool>; }`，以及 `rec_pred_class_known_for<F, Elem>()` 与 `rec_matcher_class_known_for<F, Elem>()`（同时要求 `rec_*_classified` 与该 concept）。纯 C++20 `concept`/`requires`/`if constexpr`，无 `void_t`/`enable_if`，全程 `if constexpr` 分支不实例化非法的 `F::contains` 调用，无 `readability-else-after-return` 风险。
     - `pred`（`rec_pred_first_matches`）：`!rec_pred_class_known_for<F, Elem>()`（含 `classified=false`、无 `contains`、参数类型不可接收 `Elem`、返回类型不可转 bool）时直接回退 `static_cast<bool>(p.f(e))`——精确谓词，`!matches => 不能匹配` 无条件成立。`Elem` 由 `ctx.current()` 实参推导，对真实 `Ctx` 与字符 `RecKeyProbe`（`Key == Ctx::value_type`）得到同一 `Elem`，分类判定一致。
     - `matcher`（`rec_first_matches` 的 `matcher` 分支）：缺可用 `contains` 时**不能**用假值排除分支；该分支改为 `return !ctx.ended();`——非 EOF 一律保守返回 `true`（不跳过该分支，交由真实 `e.f` 判定成败），EOF 返回 `false`（与 `capture_first<matcher_t>::matches` 在 `ctx.ended()` 时返回 `false` 一致，也与 `matcher` 可 `dispatchable` 所要求的 `zero_width=false` 契约一致）。这样 `RecStaticInfo::dispatchable` 保持纯 `Ctx` 无关常量不变，`classify` 与 `alt_branches` 两处调用 `Info::matches` 的条件天然一致，无需改签名或维护两份判定条件。
   - 测试：plan 与 core 新增上述静态断言、性质测试和 legacy 三路差分（见 §13.5 第 10 项），初版复现样本在修复后全部与 legacy 一致。
2. **[已修] `recognize_repeat_loop` 的 `ScopeDepthGuard` 顺序**：原实现先 `open_scope` 再构造 guard，使 `m_depth` 比循环打开前多 1；公开入口下虽被外层规则 `RuleEvalGuard` 兜底掩盖，但在无外层规则帧直接调用循环且内部抛错时会残留一个 `rep`/`bounded` scope（实测残留 `scope_depth()==1`）。已改为先建 guard 再 `open_scope`，并补充无任何内层 `RuleEvalGuard` 参与的三种循环直接调用异常测试。
3. **评审建议逐项取舍**：
   - **建议 A（给公开 `G::recognize` 加 `requires DiagNoneContext<Ctx>`）：采纳（经用户确认后同步澄清 R0 测试探测上下文）**。初评时直接加 `requires` 触发 MSVC C2672，原因是 R0 测试 `test/recognition_table_test.cpp:976,991-994` 在测 `recognize` 返回类型 `bool` 时顺手复用了上方给 `parse` 定义的局部 `using Ctx = peg::Context<char>`（`diag_full`），使非求值 `decltype(ChainCalc::recognize(...))` 要求 `diag_full` 下签名也可选中；这不是 `RECOGNITION_TABLE.md` §3.1 规定的契约（§3.1 只要求返回 `bool`），且 `diag_none` 只是 R1 阶段边界、R3 才会按能力扩展诊断。把能力限制放在函数体 `static_assert` 虽能靠“非求值 `decltype` 不实例化函数体”同时满足两者，但会让公开 `requires` 探测在 `diag_full` 上假阳性（约束探测说可调、实调硬报错）。经用户确认按更清晰契约落地：公开 `G::recognize` 加 `requires detail::rec::DiagNoneContext<Ctx>`（内部 `static_assert` 保留兜底），R0 测试中 `recognize` 两行改用局部 `RecCtx = peg::Context<char, void, peg::diag_none>` 探测，`parse` 的 `Ctx` 与全部 `parse` 断言原样不动，仍为 16 例 / 279 断言；core 测试补概念正反向断言（`diag_none` 两个重载满足约束，`diag_full`/`diag_single` 均不满足）。
   - **建议 B（非表模式 `RecChoicePlan` 重复扫描与静态 AST 拷贝）：采纳**。`RecChoicePlan` 类本身及其 `choose`/`entry`/`classify` 行为完全保留（直接构造它的测试与调用方不受影响）。识别入口 `recognize_alt_expr` 改为只在 `if constexpr (Plan::table_mode)`（8 位字符且 key 为字符）下实例化 `static const Plan plan` 并走表查询；其余键类型（`token_id`、宽字符、混合/未知 kind）直接执行单趟 `alt_branches(..., 0, E::arity, use_first_skip=true, ...)`。原路径在非表模式下先 `classify` 全分支算候选数、再由 `alt_branches` 重扫一遍并重复 `matches` 探针，新路径一遍完成且无额外静态 AST 拷贝，复测 `build`/`both` 模式 `.obj` 各减小约 0.49 MB。已由 token_id 随机差分与全部既有 legacy 差分验证等价。
   - **建议 C（`sweep_memo_below_floor` 临时 vector 预留过大）：采纳**。`protected_refs.reserve` 由 `m_scratch.size() + open_rule_count() + 1`（把 `leaf`/`group`/`choice` 头都算进预留）改为 `m_scratch.open_rule_count() + 1`（只覆盖 `m_root` 与开放帧数）。其余 `child` 引用经 `push_back` 摊销增长，所有收集、`sort`、`unique` 与可能的重分配仍发生在调用无分配 `noexcept` 的 `unlink_below` 修改任何桶链之前，强异常保证不变；显式与摊销 sweep 测试全部通过。

## 14. R2 首轮实施记录与基线（2026-12-24，历史快照）

> **历史快照档案**：本节记录当时阶段的接口、测试规模与门禁数据，包含 R3 已删除的过渡符号与旧边界，仅作历史对照；现行契约以 §1–§11 与第 16 节为准。

> **历史快照说明**：本节（§14.1–§14.6）保留 R2 **首轮**落地的实施记录与实测数字——当时 typed Actions 调用形式为 `actions.reduce(Tag{}, Span, ...)`，规则结果类型提示为 `Actions::template result_type<Tag>`，且 `rule_box` 对锚点/提示根有提前返回短路。上述三项随后经评审定稿替换为 **`actions.reducer(Tag{})(Span, ...)` 单入口、Reducer 静态种子（`ResultOnlyReducer<R>` 承接透明环）、`rule_box` 统一整图验证**，现行规范契约以 **§8.2、§12.5** 为准，定稿后的数据结构、迁移、门禁结果与 6 模式编译规模基线见 **第 15 节**。本节中的旧行数、`result_type<Tag>` 提示、旧用例/断言数与旧编译数字均为当时真实测量值，保留作前后对照，不再作为现行接口说明。

### 14.1 范围与能力边界

R2 按第 10 节第 3 项完成“Actions 与表发布”：

- 定义 `RecognitionTable::seal(EntryRef)&&`（`recognition_table.h` 类外 `inline`）、`ParseResult::reduce` 与 `G::parse` 四个重载，并新增 `peg::parse_recognition<G, Tag>` 两个自由函数供非 `recognition_grammar` 文法（如 yueshi 既有 `LuaParser`）直接复用。
- 实现无 `ACT` 的异构 typed Actions 递归归约（`semantic_reduce_typed.h`）与固定 `value_type` Actions 的 `ReductionArena<V>` 归约（`FixedValueReducer`，支持 `enter`/`reduce`/`reduce_custom`/`leaf`/`make_list`/`make_optional`/`chain_begin`/`chain_pre_rhs`/`chain_step`/`chain_finish` 全部可选静态 hook）。
- 通过独立 header-only 桥接头 `yueshi/include/lua/recognition_actions.h` 接入 yueshi AST（`LuaAstActions`，typed）与 bytecode（`LuaBytecodeActions`，固定 `value_type = SemValue`），**未修改** `parser_grammar.h`、`bytecode_backend.h`、`semantic_fold.h`、`bytecode_*.cpp` 等任何既有 yueshi/旧执行器源码，也未把 `<peglib/parse.h>` 加入 `<peglib.h>`。
- 识别能力边界保持 R1 原样（非 LR seed 失败重入语义、无 `PEG_SKIPPER`/`PEG_RECOVER`、`diag_none` 输入上下文）：`G::parse` 四个重载的 `requires` 与返回类型声明保持 R0/R1 原样（不加 `DiagNoneContext` 到 `parse` 的 `requires` 上，以免破坏 R0 在 `diag_full` 上做的非求值 `decltype` 断言），函数体内部 `recognize_into_table` 的 `static_assert` 继续作兜底；左递归/LR、skipper、recovery、full/single 诊断与旧公开入口迁移删除全部留 R3 决策。`yueshi` 的 `LuaParser` 采用优先级阶梯（非左递归）、无 skipper/recover，在 `diag_none` 路径上与 R2 完全兼容。
- `parse(ctx, actions)` 捷径走 `Build=true` 识别后直接从工作表根 `EntryView` 归约并销毁工作表，不 `seal` 不复制表；`parse(ctx)` 走 `seal` 发布密封表；两者识别失败均不执行任何 Actions。底层 `parse_recognition`/`ParseResult::reduce` 对 Actions 异常**原样传播**；桥接编译器包装函数 `compile_bytecode_recognition` 对标旧 `compile_bytecode` 的编译器契约，额外捕获 `LuaError`/`invalid_argument`/`length_error`/`out_of_range` 写入 `result.errors`（或做全消耗失败报错），不改变底层 API 的异常透传。

### 14.2 文件、头文件拆分与实测行数

typed 推导原单体 `semantic_reduce_typed.h`（R1 后 723 行）若直接叠加运行时归约会超过 800 行拆分硬上限；按 R1 拆 `static_info.h`/`static_effects.h` 的先例拆分为类型代数、不动点推导与运行时归约三头，同时把固定 `value_type` 拆为 `ReductionArena`（与 `ArgRange` 同在 `semantic_actions.h`）、表达式/body 打包与规则/chain 归约三层，全部头文件低于 800 行硬上限（最大 711 行）。原 R0 公开符号（`rule_semantic_value_t`、`TypedRuleFor`、`detail::box`、`node_value`、`InferenceData` 等）命名空间与可见性完全不变：`<peglib/semantic_reduce_typed.h>` 与 `<peglib/parse.h>` 仍暴露全部原有类型与推导入口，既有包含者无需改代码。

R2 归约相关包含 DAG（无环，不反向包含 `capture.h`/`direct.h`/`semantic_fold.h`；`semantic_node_types.h` 与 `semantic_type_deduce.h` 经 `semantic_actions.h` 拉入 `grammar.h`/`expr.h`/`fold.h`，不拉 capture/direct）：

```text
semantic_actions.h (ArgRange, ReductionArena<V>, ActionContext, hooks concepts, SemBodyCursor)
  -> semantic_node_types.h -> semantic_type_deduce.h
       -> semantic_reduce_typed.h (typed 运行时归约)
rule_plan.h + semantic_actions.h
  -> semantic_value_items.h (固定 value_type FixedProduces / FixedExprOps / FixedRuleBodyArgs)
       -> semantic_reduce_value.h (FixedValueReducer, chain, 公开游标辅助, reduce_fixed_entry)
recognizer_rule.h + 上述两头 -> parse.h (ParseResult, parse_recognition, recognition_grammar::parse)
static_effects.h（R1 既有头，本轮仅把 RecReachesCut 实现换成线性 BFS，接口与下游 DAG 不变）
```

| 文件 | 行数（clang-format 22.1.3 后） | R2 内容 |
|---|---:|---|
| `recognition_entry.h`（修改，650→681） | 681 | `EntryCursor` 帧增 `begin`、新增 `index()`/`advance_to()` 与非 owning `reducer_context` 槽及读写器；保持 `BodyItem` 16 B 等布局断言 |
| `static_effects.h`（修改，401→514） | 514 | 仅替换 `RecReachesCut` 简单路径递归为 `RecLocalCut`（本地 cut/commit/attempt 检查）+ 入队去重 BFS `ReachableRuleTags` + `AnyRuleLocalCut`；`rec_reaches_cut`/`rec_cut_free` 等公开签名不变 |
| `recognition_table.h`（修改，626→711） | 711 | `seal(EntryRef)&&` 非递归线性三段实现（标记、密集编号与精确 reserve、顺序拷贝重映射）；更新类注释 |
| `semantic_actions.h`（修改，257→447） | 447 | `ReductionArena<V>`；`ActionContext` 非 const `input()` 重载；`SemBodyCursor` 共用边界检查游标；`chain_pre_rhs` 与带 `rhs_tok` 的 `chain_step` 两个 concept 与检测变量模板；`Actions::result_type<Tag>` 提示检测 `ActionResultHint`/`action_result_hint_t` |
| `semantic_node_types.h`（新增） | 707 | 从 R0 推导头拆出的 typelist/`box`/`lookup_rule`（优先级加 `result_type` 提示）/`node_value`/`branch_args_of` 与未绑定 `rule_ref`/`lexeme` 三个新偏特化、`BranchCallMode` 与 `branch_call_mode`、`branch_outcome`（含 `separated_list` 分支）、引用收集与 `BodyBranches` |
| `semantic_type_deduce.h`（新增） | 201 | 不动点 `relax_*`/`fixed_point_map`/`rule_verified`（含提示规则分支验证）/`InferenceData`/`rule_box`/`rule_semantic_value_t`/`TypedRuleFor`（文件本身低于 300 目标带下沿，职责单一，不为凑行数合并回大文件） |
| `semantic_reduce_typed.h`（重写，723→637） | 637 | typed 运行时归约：`TypedValueReducer`（共享 `Map` 纯查表）、左到右栈帧 continuation `TypedSeqFold`、二分 `TypedAltRange`、`TypedBranchRunner`/`TypedExprOps`、入口 `reduce_typed_entry`；继续包含推导头以透传全部 R0 推导符号 |
| `semantic_value_items.h`（新增） | 540 | `FixedProduces`/`fixed_produces_value_v`、`ArenaFrameGuard`（RAII 逆序回滚）、列表/可选/分隔列表参数压栈、`FixedExprOps` 与 `FixedRuleBodyArgs`（只对 `if constexpr` 命中分支实例化 `SeparatedListShape`） |
| `semantic_reduce_value.h`（新增） | 313 | `FixedChainBody`、`FixedValueReducer`（规则分派、chain 子层复刻与 `call_rule_reduce`）、`reduce_fixed_entry` 与公开 `peg::reduce_cursor_child`/`peg::reduce_entry_value` |
| `parse.h`（修改，248→337） | 337 | 定义 `ParseResult::reduce` 与 4 个 `G::parse`（委托 `peg::parse_recognition` 两个自由函数）、`detail::reduce_rule_root` 统一分派；`ParseResult` 增加 `table()` 与公开 `(RecognitionTable&&, EntryRef, Ctx&)` 构造；`G::recognize` 与顶部 R2 注释同步 |

yueshi 桥接位于 `yueshi/include/lua/recognition_actions.h`（header-only，不受 `include/` 的 ASCII/clang-format CI 门禁约束；已用 MSVC `/W4 /WX /utf-8` 与 clang-tidy 22.1.3 单独校验 0 诊断）。测试与探针新增：`test/recognition_reduce_test.cpp`、`test/recognition_value_test.cpp`（共同组成 `peglib_recognition_reduce_test`）、`test/perf/recognition_r2_probe.cpp`（3 个默认 `ALL` OBJECT 目标 `peglib_recognition_r2_probe_1/2/3`，兼任 clang-tidy TU）、`test/perf/recognition_r2_yueshi_probe.cpp`（模式 4 规模与 tidy 探针）、`test/perf/recognition_r2_scale.ps1` 与 `yueshi/test/recognition_test.cpp`（`yueshi_lua_recognition_test`，经 `yueshi_eval_test(... WITHOUT_STATE ...)` 注册并额外链接 `peglib_test_warnings` 继承 `/W4 /WX` 或 `-Wall -Wextra -Wpedantic -Werror`）。新增 CMake 目标全部复用既有 OBJECT 库依赖，未把 `parse.h` 或桥接头耦合进任何旧源文件。

### 14.3 关键实现取舍与跨编译器修复

1. **`seal` 精简为非递归三段线性算法（采纳评审讨论意见）**
   初版草稿把 GC 的 `visiting/done` 三态 + 环检测 + `DfsFrame` 显式 DFS 栈搬进了 `seal`。讨论确认此处契约远强于 GC：body 只由 `succeed` 追加且 `push_child` 要求子 entry 已 `match`、终态不可变、`rewind` 不动 entry/body，引用图天然是 DAG，不需要 `visiting` 状态与防环状态机；也没有指针所有权/free/sweep，只需可达标记 → 编号 → 顺序拷贝改下标。落地采用 `remap` 一个数组身兼“非 nil 入栈去重标记 → 密集新 `EntryRef` → 拷贝期重映射查表”，配 `todo` 非递归栈，全程平铺循环、精确 `reserve` 一次分配，比三态版少维护 `state`/`order`/`new_index`/`stack` 多套临时容器（只留 `remap`/`todo` 两个临时 vector）。父下标可小于子下标（打开时分配），按老下标升序拷贝不影响 `EntryRef` 解析与 `invariants_hold`。
2. **`RecReachesCut` 线性化（为 CI 的 Clang/GCC 兼容性必须修的 R1 头缺陷）**
   R1 的 `valid_chain`（`rec_chain_v`）调用 `rec_cut_free<G, rule_ref<Base>>()`，其底层 `RecReachesCut` 用路径级 `seen` 防环并做 `||` 折叠，在 `cut_free = true` 时 `||` 短路帮不上忙，会枚举图中**所有简单路径**（菱形汇聚子图上的路径数随层数指数增长）。`LuaParser` 的 `add_exp` 等 10 条 chain 规则的 `Base` 为 `unop_exp`，其可达表达式子图菱形极多，在 MSVC 默认步数上限内能算完（所以 R1 本地与 R2 首次 MSVC 编译未暴露），但在 **Clang 22.1.3 默认常量求值步数上限（1,048,576 步）** 下实测触发 `constexpr evaluation hit maximum step limit`，导致 `rec_chain_v` 不是常量表达式、进而使 `FixedValueReducer` 的 `if constexpr (rec_chain_v...)` 报错。若不修，CI 的 Clang/GCC 矩阵编译新 yueshi 测试必失败。
   - **精确等价性**：`RecReachesCut` 的语义是纯结构性布尔可达（对 `seq`/`alt` 所有分支取 `||`、沿容器/predicate/`lexeme`/`tok_t` 子项递归、遇 `cut`/`commit`/`attempt` 节点即为 true、遇 `rule_ref` 进入规则体），不含取反或运行时分支。在有向图中若存在一条到达目标（cut/commit/attempt）的 walk，删去重复规则环段后必存在一条简单 walk 到达同一目标。因此原递归（`seen` 仅用来截断环上重复展开）的结果严格等于：「`E` 自身在不跨 `rule_ref` 下本地含 `cut`/`commit`/`attempt`，**或** 从 `E` 沿 `rule_ref` 边可达的规则集合 `U` 中至少一个规则的本体在不跨 `rule_ref` 下本地含 `cut`/`commit`/`attempt`」。
   - **线性实现**：`RuleTagsOfExpr` 只在单条未绑定 AST 上收集直接 `rule_ref` tag（不跨规则，树深递归；`map_children` 只在无 `bound_rule` 的未绑定 AST 上用于 `decltype` 类型推导）；`FreshTagsImpl` 对每批直接引用相对全局 `Seen` 去重（队列中所有 tag 都保证在 `Seen` 内，故新发现的 tag 也不会已在剩余队列中，队列天然无重复）；`BfsTags` 每轮弹出一个 `Head`、展开其本体一次、把 `fresh` 同时并入 `Seen` 与队尾，终止时返回全部可达规则 tag 集合。BFS 递归层数严格不超过不同可达规则 tag 数（yueshi 上几十层），AST 本体扫描每个规则至多一次；`RecLocalCut` 在每个可达规则本体上至多跑一次（外层 `||` 支持短路）。原 `RecFirst`/`RecNullable`/`RecLeftEffects`/`RecLeftReentry` 一律未动。
   - **实测验证**：改后在 Clang 22.1.3 tidy/前端默认步数与默认 `-ferror-limit` 下编译完整 `LuaParser` yueshi 探针，`maximum step limit` note 从 10 条降为 **0**，`rec_chain_v` 错误全部消失；MSVC 上 R1 `peglib_recognition_core_test`（31 例，含 `rec_cut_free` 静态断言与 19 入口大规模差分）与全部 R2 测试原样全过。附带收益：`yueshi_ast` 模式 4 编译探针峰值工作集从修复前初测的 **约 2,103.5 MiB** 降到最终复测的 **约 1,066.6–1,066.7 MiB**，墙钟从修复前初测的约 25.7–26.9 s 降到最终复测的 **约 19.6–20.0 s**（证明原先大量内存花在了指数路径枚举的常量求值栈上），而生成 `.obj` 字节前后完全相同（19,277,380 B）。
3. **typed 类型映射共享与 `Actions::result_type<Tag>` 提示**
   子规则类型查表 `lookup_rule` 顺序为固定 `value_type` → `RULE(name,T)` `declared` → `Actions::result_type<Tag>` 非 void 提示 → 当前 `Map`。提示与 `declared` 一样不进入 `Map`，因此往 `Map` 添加绑定绝不改变已有锚点/提示的查询结果，格上单调性与收敛证明与 R0 完全一致（`relax_tag` 同样跳过提示规则）。没有提供 `result_type` 模板别名的 Actions 上 `action_result_hint_t` 为 `void`，所有分支条件与原 R0 完全相同（R0 16/279 断言、R0 全部正负 `static_assert` 与 R0 三个原封未动的探针 OBJECT 目标在真实定义后编译通过即为实证）。`InferenceData<G, Tag, Ctx, Act>` 在同一 TU 内对相同 `(G, RootTag, Ctx, Act)` 由编译器特化缓存只实例化一份，typed 归约器内所有子规则只按引用共享其 `map` 类型，不派生新的 `InferenceData` 计算。
4. **固定 value_type 与 yueshi `BytecodeBackend` 的逐行对齐要点**
   - `enter` 传 `Tag::has_action<Grammar>() ? optional<Span>{view.span()} : nullopt` 给 `rule_enter`（对齐旧 `sem_fold_rule` 对有/无 ACT 规则的 `span` 传参，确保 `lc.cur_line`/`lc.cur_byte_off` 更新时机一致）；`reduce` 把 `ArgRange` 连续段交给 `backend.rule_fold`（其内部对 chain 规则 `capture_chain_v` 透传 `args[0]`、对 `args`/`parlist`/`primary`/`stat` 等无 ACT 规则走原包装逻辑，其余调原 `fold_*` worker）。
   - `chain_step` 在桥接只实现带 `rhs_tok` 的 4 参数值版本（概念签名为 `(ActionContext&, size_t rhs_tok, V, V, V)`），因此命中 `has_chain_step_rhs_tok_v` 而不是 3-V `has_chain_step_v`，完整保留 `BytecodeBackend::chain_step(in, rhs_tok, ...)` 依赖的行号与比较跳转位置；`chain_pre_rhs` 在归约 `rhs` 子层之前调用（与旧 `sem_chain_level_run` 一致）。中间 chain level 不额外调 `enter`/`rule_fold`，避免了旧 `sem_chain_sub` 不会产生的 `lc.cur_line` 覆盖。
   - `reduce_custom` 用 `requires(BytecodeBackend::custom_rule<Tag>::value)` **只覆盖 10 个自定义规则 tag**，使其余约 55 条规则走默认 `reduce`（真实实例化并执行了两条路径）。自定义遍历通过 `peg::reduce_cursor_child` 归约子规则并推进游标、`cursor.enter`/`leave`/`index`/`advance_to` 处理 `choice`/`group`/`repetition`/`optional` 控制项与 `suffix_method` 子 body；`fieldsep`（纯 void `alt`）在 Build 下有 `choice` 头而区间为空，custom 中显式跳过其 `choice` 区间到 `branch_end()`（其中无 `child` 项，跳过不丢任何子规则归约）；`suffix_method` 的 `method` 调用分支严格按旧顺序在归约 `args` **之前**发射 `exp2anyreg` 与 `emit_self_pair`；`stat_numfor` 完整保留末尾 `f.proto.patch_asbx(forprep_pc, loop_pc + 1)` 补丁与 `CLOSE` 发射参数；`stat_if`/`stat_numfor` 的 `optional` 头替代旧事件流里的 `EventKind::repetition` 头并核对 `range_end`/`at_end`。
   - `BytecodeBackend` 的 `push_tracked_local` 位于 `bytecode_stmt.cpp` 匿名命名空间（非导出符号），桥接内用其完全相同的实现写了私有静态成员函数（只用 `lc`/`f.proto` 公开接口），避免改动旧 `.cpp` 或链接失败。`LoweringContext` 初始化与 `compile_bytecode` 的 `token_lines`/`push_function`/`_ENV` upvalue 参数逐行一致，并由 `Heap::GcSuppressGuard`（计数器嵌套安全）保护构建窗口。

### 14.4 测试规模与差分/指纹方法

R2 新增两个可执行 CTest 测试目标（R0/R1 既有测试目标与断言原样回归）：

| CTest 目标 | 源文件 | test case | 断言数 | 结果（MSVC Release） |
|---|---|---:|---:|---|
| `peglib_recognition_table_test`（R0 回归，未改源文件） | `recognition_table_test.cpp` | 16 | 279 | 全过（16/279 不变） |
| `peglib_recognition_core_test`（R1 回归） | `recognition_plan_test.cpp`、`recognition_core_test.cpp` | 31 | 2,460,924 | 全过 |
| `peglib_recognition_reduce_test`（R2 新增） | `recognition_reduce_test.cpp`、`recognition_value_test.cpp` | **20** | **14,298** | 全过 |
| `yueshi_lua_recognition_test`（R2 新增） | `yueshi/test/recognition_test.cpp` | **7** | **1,220** | 全过（单独运行约 1.6–2.3 s） |

`peglib_recognition_reduce_test`（20 例 / 14,298 断言）覆盖：

- **typed 与 legacy `parse_ast` 随机差分**：非左递归优先级计算文法（无 `ACT`、无 `RULE(name,T)`，含 `factor` 无 `reduce` 的单参透明分支、`term`/`expr` 位置参数重载、`list` 1-`vector` 分隔列表重载）与 `PEG_GRAMMAR` legacy `ACT` 文法对比；固定种子 `std::mt19937` 1,200 条字母表 `12+3*-,()` 随机串 × 3 个入口规则（`expr`/`term`/`factor`）× 随机非零起点 `k`，比对 `parse(ctx, actions)` 捷径 `optional` 值与 legacy `parse_ast` 完全相等、位置一致、seal 表 `.reduce` 与捷径一致（共 3,600 个差分用例组，断言约 1.1 万条，计入 14,298 总数）。
- **分隔列表优先级**：`BothSepActions` 同时提供普通 `(first, rest)` 与 1-`vector` 两个重载时普通签名胜出；`SepOnlyActions` 只有 1-`vector` 重载时未锚定规则也能经 `BranchCallMode::separated_list` 推导并命中 `TypedRuleFor`；识别失败时计数 Actions 零调用且捷径返回 `nullopt`。
- **typed 形状与叶子**：`RULE(name, T)` 元组返回子规则在父 `seq` 中保持 **1 个 tuple 参数**不被拆平；`commit(num >> ch(',') >> num)` 包在 `seq` 内作 1 个 tuple 参数而 `lexeme(seq)` 在分支根解包为 2 个位置参数；`tok_lit` 与 `matcher` 的 `Span` 值与范围校验；`RULE(anchor_long, long long)` 锚点把 `int` 返回值转为 `long long`；`Actions::result_type<Tag>` 提示优先级及 `RULE(name,T)` 锚点高于提示；void typed 规则（`reduce -> void`）在子 `seq` 中贡献 0 参数但执行副作用、其自身捷径返回 `bool`、`ParseResult::reduce` 返回 `void`；非默认构造 move-only `R`（`unique_ptr` 载荷）的捷径/表归约与空 `ParseResult::reduce` 抛 `logic_error`；token 输入 `Ctx` 下 `tok` 叶产出 `Ctx::value_type`（`TokenElem` 自定义 token 结构而非误猜 `char`）、部分匹配 `Span`/`ctx.mark()` 与非零起点。
- **seal 专项**：工作表 6 条 entry（含失败分支的 `bad` 与已成功的投机 `junk`、2 个 `sub`、1 个共享 `zero`）经 `seal` 后只剩 **4** 条（`root` + 2 `sub` + 1 个共享 `zero`），`bad`/`junk` entry 及孤儿 body 被丢弃，共享 `zero` 的两个 `child` 重映射后指向同一个新 `EntryRef`；`memo_buckets().size()==0`、scratch/scope/open frame 全 0、`invariants_hold()` 为真；`status`/`skip` 保留且 `memo_linked`/`memo_pinned` 清除；`zero` 的 `reduce` 对共享 entry 的两个引用位置各执行一次（`zero_calls == 2`）；把非根子 entry（旧下标非 0）直接传给 `seal` 发布为新表根；nil/越界/非 match 根抛对应异常；`ParseResult` 移动后旧 `EntryRef` 与移动前取得的 `EntryView` 仍有效、`invariants_hold` 成立。
- **memo 与 Actions 次数**：`&(dig >> dig) >> dig >> dig` 中前两个 `dig` entry 在谓词内创建并经 memo 命中被接受路径复用，断言 `dig` 的 `reduce` 恰好执行 **2** 次（每个接受引用位置一次，既不漏也不多）；`G::parse(ctx)` 本身不执行 Actions。
- **typed 异常**：第 4 层嵌套规则的 `reduce` 抛自定义 `BoomError` → 原类型与消息原样传播，存活计数回到 0、析构日志无重复 id；同一 `ParseResult` 换正常 Actions 重归约成功（除返回值外无残留存活对象）；`parse(ctx, actions)` 捷径异常同样清理全部已构造对象并透传原异常。
- **固定 value_type 专项**：直接测 `ReductionArena` 的 `pop_to`/`clear` LIFO 析构顺序；`enter`/`reduce`/`leaf`/`make_list`/`make_optional` 全 hook 与缺省回退（`leaf` 缺失、`make_list` 缺失、`make_optional` 缺失、`reduce` 缺失、完全无 hook 的 Actions）；规则顶层分隔列表平铺 `ArgRange`（无 `list(3)` 包装）与 `lexeme` 包裹的嵌套分隔列表在表达式层 `make_list(2)` 的对照；void `alt` 控制头消费与 void `star` 空区间；`ArgRange` 下标在深层嵌套导致 arena `vector` 多次扩容后仍指向正确值。
- **custom 游标与 chain**：带 `requires` 只覆盖特定 tag 的 `reduce_custom`（其余 tag 走默认 `reduce`），`peg::reduce_cursor_child` 与 `reduce_entry_value`（移动/不移动游标两种）及 `cursor.enter`/`leave`/`index`/`advance_to` 遍历；游标未消费完、错误子 tag、`choice`/`optional` 非 `child` 项、未挂接 `reducer_context` 的游离游标、`advance_to` 越界均抛预期异常。chain 覆盖多级左结合阶梯（含 `alt` 多算子 `Ops`）的精确 hook 事件序列断言（逐条核对 `E:`/`B:`/`P:`/`L:`/`R:`/`S:`/`F:` 完整列表，证明中间层无多余 `E:mul`/`R:mul`、`pre_rhs` 在 `rhs` 子层之前、`chain_step` 的 `rhs_tok` 等于 rhs 起始 token 下标与 `op` token 值正确、根 chain 末尾 1 参 `reduce`），独立 chain 规则入口（`mul_l`）、右结合 `opt` chain（验证右结合结果 33 区别于左结合 123）、3-V `chain_step`（无 `rhs_tok`）变体、完全无 chain hook 回退普通 body 归约、无 chain `reduce` 直接返回 chain 值；以及 move-only `MoveVal` 下 8 子规则 arena 扩容与异常逆序回滚后表复用。
- **自由函数入口**：`peg::parse_recognition<G, Tag>` 直接作用于旧 `PEG_GRAMMAR` 类型（`LegacyCalcR2`）验证表入口与捷径入口均可用，无需改动该文法继承关系。

`yueshi_lua_recognition_test`（7 例 / 1,220 断言）覆盖与指纹口径：

- **编译期全图 typed 推导**：`static_assert` 锁定 `LuaAstActions` 在 `LuaParser` `chunk_tag`（可达全部 **65** 条规则 tag）上的 `TypedRuleFor` 与 `LuaBytecodeActions` 的各 hook concept 组合（含 `chain_step` 只命中 `rhs_tok` 版本、custom 只命中 10 个 tag）。
- **AST S 表达式差分**：curated 45 条程序（覆盖 Lua 全部语句/表达式/属性/优先级/后缀链/字符串形式及少量非法输入对照）与 `YUESHI_CORPUS_DIR` 下**全部 33 个官方 Lua 5.4.8 `.lua` 测试文件**（词法生成 `TokenStream` 后比较）：oracle 为 legacy `LuaParser::parse_ast`（`diag_none` `Context`），R2 分别跑 `parse_ast_recognition_sealed`（密封表）与 `parse_ast_recognition_direct`（不 seal 捷径），断言 AST 返回值 `has_value` 与 legacy 完全一致、`ASTPrinter::to_sexp` 字符串逐字节相等、消费位置 `ctx.mark()` 与 legacy 完全一致。
- **bytecode 递归 `Prototype` 指纹差分**：curated 与可执行片段集对比 legacy `compile_bytecode`（稀疏 capture + `BytecodeBackend` fold）与 R2 `compile_bytecode_recognition`（`seal_table = true` 密封表路径与 `false` 直接捷径路径）：断言成功标志一致；成功时递归比较 `code`（`vector<uint32_t>`）、`lines`（行号表）、全部标量常量（Nil/Bool/Int/Flt 值与字符串内容）、`upvalues` 四字段、`locals` 四字段、`param_count`/`max_stack`/`is_vararg`/`line_defined`/`last_line_defined`，并递归比较全部 `children` 子原型，且对 R2 产出的整棵原型树递归跑 `verify()` 通过。官方 **33** 个语料文件中 legacy `compile_bytecode` 成功的样本（测试断言 `compared >= 20`，对每个选中样本均 `REQUIRE` 密封表与直接路径编译成功）逐一做两种路径的 `Prototype` 指纹相等比对。
- **VM 执行差分**：20 个可执行片段（含闭包/upvalue、`for`/`while`/`repeat`、变参、`pcall`、元表加法、协程 yield/resume、goto/标签、表遍历、`load`、`print` 输出）分别在两套独立 `Heap`/`Evaluator` 环境中编译 legacy `Prototype` 与 R2 `Prototype`，用 `make_root_closure` + `Evaluator::RootGuard` 调 `call_value` 执行，比对正常/错误状态、`ValueVec` 返回值逐项标量相等与标准输出字符串完全相等。
- **同表多消费者与失败零 Action**：同一 `ParseResult` 密封表先跑 typed `LuaAstActions` 再跑固定 `value_type` 的 `LuaBytecodeActions`（注入同一 `init_recognition_lowering` 初始化的 `LoweringContext`），AST S-expr 与 `Prototype` 指纹分别与各自 oracle 一致，且再跑第二个全新 AST Actions 结果与调用次数完全一致、表 `invariants_hold()` 始终成立。失败/部分块测试验证：(a) `number`/`explist`/`add_exp` 对非起始 token `";"` 真失败时 `parse_recognition` 返回 `nullopt` 且 `LuaBytecodeActions` 的 `enter_calls`/`reduce_calls`/`custom_calls` 计数**全为 0**、`lc.built_root` 为 nullptr；(b) typed `LuaAstActions` 在真失败规则上 `reduce_calls == 0`；(c) 5 个非法 chunk 输入（`LuaParser::chunk = block` 只匹配前缀/空块）经桥接全消耗预检后返回 nullptr，且调用方自有 `LuaBytecodeActions` 的三个计数器在两个路径（密封表与直接捷径）下**全保持 0**。

### 14.5 构建、ASan、clang-tidy、单头与零重编门禁结果

验证机环境：Windows x64，Visual Studio 18 Community，MSVC **19.51.36260**（toolset `14.51.36231`），VS 自带 `clang-tidy`/`clang-format` **22.1.3**，CMake 生成器 `Visual Studio 18 2026`。沿用用户约束：本地只跑 MSVC 构建/测试/ASan，不跑 GCC 或 Clang **编译器**构建矩阵（Clang 22.1.3 仅作为 `clang-tidy` 前端与格式工具使用，同时借助 Clang 前端的常量求值检查了跨编译器模板/constexpr 行为）；所有 CMake 构建均显式 `--target` 定向构建，从不跑无 `--target` 的全量 `ALL_BUILD`。yueshi 对象库（`yueshi_runtime_base`、`peglib_yueshi_frontend`）只在新增测试目标首次构建时增量编译一次，未改动其源文件。

| 门禁 | 命令/方法要点 | 结果 |
|---|---|---|
| MSVC Release 定向构建 | 在复用目录 `build-r0-msvc`（`CMAKE_CONFIGURATION_TYPES=Release`）`cmake --build ... --config Release --target` 构建 15 个目标：`peglib_recognition_table_test`、`peglib_recognition_core_test`、`peglib_recognition_reduce_test`、`yueshi_lua_recognition_test`、R0/R1/R2 各 3 个 probe OBJECT、`peglib_commit_test`、`peglib_direct_test`（继承 `/W4 /WX /utf-8 /bigobj`） | **全部 15 个目标 exit 0，0 错误 0 告警**；新增/修改 `include/` 头经 R0 原封未动的 `recognition_table_test.cpp` 与 R0 三个 probe（现真实实例化 `parse`/`seal`/`reduce` 函数体）编译通过 |
| MSVC Release CTest | `ctest --test-dir build-r0-msvc -C Release -R '^(peglib_recognition_table_test\|peglib_recognition_core_test\|peglib_recognition_reduce_test\|yueshi_lua_recognition_test\|peglib_commit_test\|peglib_direct_test)$' --output-on-failure`（零重编 touch 并触发 R2 测试重编后复跑） | **6/6 通过**（最终复跑总耗时约 2.95 s；用例/断言数见 §14.4） |
| MSVC Debug 定向构建与 CTest | `build-r1-msvc`（多配置 VS 生成器，`--config Debug`）构建 R0/R1/R2 三个测试目标与 9 个 R0/R1/R2 probe OBJECT 共 **12** 个目标；`ctest -C Debug -R '^(peglib_recognition_table_test\|peglib_recognition_core_test\|peglib_recognition_reduce_test)$'` | **12 目标全部 `/W4 /WX` 通过（exit 0，无 C4702/C4717）**，**CTest 3/3 通过**（最终复跑总耗时约 7.66 s；yueshi Debug 目标因该目录首次构建 yueshi 运行时要重编全部 Debug 对象未单独构建，yueshi R2 已在 Release 与 ASan 下验证） |
| MSVC ASan（Release） | `build-r1-asan-msvc`（既有配置 `CMAKE_CXX_FLAGS="/EHsc /Zi /fsanitize=address"`、`CMAKE_EXE_LINKER_FLAGS=/DEBUG`）构建上述三个 peglib 识别测试目标与 `yueshi_lua_recognition_test`（四个目标构建均 exit 0、0 编译告警），复制 `VC/Tools/MSVC/14.51.36231/bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll` 到 `test/Release/` 与 `yueshi/test/Release/` 测试 exe 目录后跑 CTest | **CTest 4/4 通过，0 ASan 报告**（16/279、31/2,460,924、20/14,298、7/1,220 断言集全过；yueshi ASan 用例完整跑了官方 33 个语料的 AST/字节码原型生成、指纹差分与 VM 执行；最终复跑总耗时约 64.91 s）。已用 `dumpbin /dependents` 核实 `peglib_recognition_reduce_test.exe` 与 `yueshi_lua_recognition_test.exe` 均导入 `clang_rt.asan_dynamic-x86_64.dll`，确认 ASan 真实生效 |
| VS 自带 clang-tidy 22.1.3 | 二进制 `VC/Tools/Llvm/x64/bin/clang-tidy.exe`，在 `vcvars64.bat` 导出的 MSVC `INCLUDE` 环境下按仓库 `.clang-tidy`（`WarningsAsErrors: '*'`）运行，编译参数 `-- -std=c++20 -I...`（GCC 风格 `-I/-D` 供 Clang 驱动识别），不加任何 `NOLINT` | `recognition_r2_probe.cpp` 三种 `RECOGNITION_R2_PROBE_MODE=1/2/3` 在 `--header-filter` 限定 R0–R2 识别与 semantic 核心头（含 `static_effects.h`、`parse.h`）时 **exit 0 / 0 诊断**；yueshi 桥接探针 `recognition_r2_yueshi_probe.cpp` 在 `--header-filter` 限定核心头 + `recognition_actions.h` 时 **exit 0 / 0 诊断**（默认 constexpr 步数与默认 `-ferror-limit` 下无 `maximum step limit`）；`mode 3` **不加** `--header-filter` 全量输出中除 **2 条既有旧头基线**（`context.h:1039`、`expr.h:1585` 的 `bugprone-branch-clone`，与 R1 探针基线完全相同）外**无任何其他诊断**。`test/tidy_check.cpp` 未修改（CI tidy 经它传递包含 `parse.h` 从而覆盖全部新增/修改的 R2 `include/` 头；其本地 MSVC `/O2 /W4 /WX` 无 `/bigobj` 直编 `.obj` 通过） |
| 单头自包含 + `<peglib.h>` 共存（无 `/bigobj`） | 9 个头（`semantic_actions.h`、`recognition_entry.h`、`recognition_table.h`、`semantic_node_types.h`、`semantic_type_deduce.h`、`semantic_value_items.h`、`semantic_reduce_value.h`、`semantic_reduce_typed.h`、`parse.h`）各写“只含该头”与“先含 `<peglib.h>` 再含该头”两种 TU，加 `test/tidy_check.cpp` 共 **19** 个 TU，用 `cl /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8 /c`（**不加 `/bigobj`**）编译为 `.obj`；另 R2 规模脚本 3 种模式（完整实例化识别+seal+归约函数体）本身也全部以无 `/bigobj` 的 `/O2 /W4 /WX` 编译通过 | **19/19 全部通过（0 失败、0 告警）**；R2 三个 probe CMake 目标与规模脚本也均无 `/bigobj` 通过、无 C1128/C1202 |
| 旧执行器零耦合/零重编实证 | 在 `build-r0-msvc` Release 先确保 `peglib_commit_test`、`peglib_direct_test` 最新，记录 `commit_test.obj`、`direct_test.obj` 与两个 `.exe` 的 `LastWriteTimeUtc.Ticks` 与 .NET `SHA256` 哈希；对全部 10 个 R2 新增/修改 `include/` 头仅改 mtime（不改内容）后 `--target` 构建这两个旧目标；再构建 `peglib_recognition_reduce_test` 作阳性对照 | 两个旧目标构建日志**不含** `commit_test.cpp`/`direct_test.cpp` 编译项，两个 `.obj` 与两个 `.exe` 的 **mtime ticks 与 SHA-256 前后完全相等**；阳性对照组 `recognition_reduce_test.cpp` **真实重编**、`.obj` mtime 前进；随后上述 6 项 Release CTest 全过。证明 `<peglib.h>` 与旧执行器零耦合未被破坏 |
| 格式、ASCII、diff/空白 | VS `clang-format.exe`（22.1.3）`--style=file -i` 后 `--dry-run -Werror` 检查全部改动/新增的 `include/`、`test/` `.h`/`.cpp`（yueshi 目录按 CI 约定不作格式门禁，桥接与测试亦保持整洁 LF）；`LC_ALL=C grep -rn '[^[:print:][:space:]]' include --include='*.h'`；`git diff --check` 及对未跟踪新文件做行尾空白检查；`FixedV` 独立简称正则检查 | 全部通过：格式 dry-run 0 违规，`include/` 无非 ASCII 字节，`git diff --check` 与未跟踪文件无行尾空白/空白错误，源码统一 LF；代码注释/标识符无独立 `FixedV` 简称（统一 `FixedValueActions`、`FixedValueReducer`、`ReductionArena<V>` 与文字“固定 value_type Actions”） |

### 14.6 MSVC 编译规模基线（R2 起点，无 `/bigobj`，3 样本）

脚本与探针：

- `test/perf/recognition_r2_probe.cpp`（只包含 `<peglib/parse.h>` 与 `<peglib/context.h>`，ASCII，注册为默认 `ALL` 中 3 个 OBJECT 目标 `peglib_recognition_r2_probe_1/2/3`）：
  - 主文法 `Calc`（`number`/`factor`/`term`/`expr`/`list`/`pair_c` 共 6 条规则，无 `ACT`、无 `RULE(name,T)`，含直接递归以外的括号互递归、分隔列表、多算子 `alt` 项），另有 token 链文法 `ChainG`（`base`/`mul_l`/`add_l` 3 层链规则，`tok_is` 算子，`Context<CToken, void, diag_none>`）。
  - 模式 1 `typed`：无局部类型标注的 `AstActions`（返回 move-only `AstNode`）+ `IrActions`（返回 `IrNode`）实例化 `Calc::parse` 捷径、`Calc::parse` 密封表 + `.reduce`（两个不同 typed 后端）与 `recognize`。
  - 模式 2 `value_type`：move-only `SemValue` 固定 `value_type` `ValueActions`（实现 `enter`/泛型 `reduce`/仅 `pair_c` 的 `reduce_custom`/全 `leaf`/`make_list`/`make_optional`）与 `ChainActions`（`chain_begin`/`pre_rhs`/`chain_step` 带 `rhs_tok`/`finish`）实例化 `Calc` 与 `ChainG` 的捷径与密封表 `.reduce`。
  - 模式 3 `reuse`：在**同一个** `Calc::parse(ctx)` 密封表上依次跑 `AstActions`、`IrActions`、`ValueActions`（**typed + typed + 固定 value_type 三种消费者**），再 `std::move(parsed)` 后再次取 `root().ref()` 与 `.reduce`，外加三个捷径调用、`ChainG` 密封表链归约与 `recognize`。
- `test/perf/recognition_r2_yueshi_probe.cpp`（模式 4 `yueshi_ast`）：包含 `lua/recognition_actions.h`，实例化完整 `LuaParser`（65 条规则 tag）的 `parse_recognition`（Build=true packrat 识别 + seal）与 `LuaAstActions` 全图 typed 归约（`LuaAstActions` 提示类型使不动点 `Map` 1 轮收敛）。
- `test/perf/recognition_r2_scale.ps1`：沿用 R1 脚本方法（`vswhere` 找 VS、`vcvars64.bat` 导出一次环境后每次直接启动 `cl.exe` 子进程、`UseShellExecute=false` 异步读 stdout/stderr 防死锁、5 ms 轮询 `WorkingSet64` 并与退出前 `PeakWorkingSet64` 取大，墙钟含进程创建但不含 `vcvars`/MSBuild/链接），flags `/nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8` **不加 `/bigobj`**。最终测量在 `RecReachesCut` 线性化、全部头文件格式化完成且无任何并发编译负载时单独运行 3 样本（2026-12-24，`cl.exe` FileVersion `19.51.36260.0`）：

| 模式 | 3 次编译耗时（ms，按样本顺序） | min–max（ms） | 峰值 WS 3 样本字节 | 峰值 WS（MiB） | `.obj` 字节 |
|---|---|---|---|---|---:|
| 1 `typed` | 3238 / 3377 / 3355 | 3238–3377 | 220,921,856 / 220,971,008 / 220,925,952 | 210.7–210.7 | **4,154,755** |
| 2 `value_type` | 3317 / 3352 / 3316 | 3316–3352 | 220,856,320 / 220,884,992 / 220,807,168 | 210.6–210.7 | **4,150,906** |
| 3 `reuse`（3 消费者同表） | 3384 / 3394 / 3313 | 3313–3394 | 220,917,760 / 220,913,664 / 220,864,512 | 210.6–210.7 | **4,150,893** |
| 4 `yueshi_ast`（65 规则 Build 识别 + seal + typed 归约） | 19993 / 19676 / 19622 | 19622–19993 | 1,118,519,296 / 1,118,543,872 / 1,118,371,840 | 1066.6–1066.7 | **19,277,380** |

观察与口径说明（仅作 R2 起点基线记录，不设运行时间或编译时间硬门）：

1. **跨消费者共享识别实例化已兑现且效果直观**：模式 1、2、3 的 `.obj` 分别为 4,154,755 / 4,150,906 / 4,150,893 B——三者差异在 **0.1%** 以内（模式 3 比模式 1 仅少 3,862 B，差异来自函数折叠与调用胶水布局），峰值工作集几乎完全一致（约 210.6–210.7 MiB）。模式 3 相比模式 1 额外增加了一个异构 typed 消费者 `IrActions`、在同一密封表上的 `ValueActions`（固定 value_type）归约、`std::move` 后的重复归约以及额外捷径调用，却**没有按消费者倍数重编识别器函数体**：识别模板仍只按 `(G, Tag, Skip, Build, Ctx)` 实例化一次（`parse` 表入口与 `parse` 捷径共享同一 `recognize_into_table<..., Build=true>` 函数模板实例，seal 为非模板 `inline` 函数在 TU 内合并），新增消费者只实例化各自的归约函数模板。与 R0 仅声明口径的三消费者 `.obj` 增长（+39%）相比，在真实识别+seal+归约代码体下三消费者增量已压缩到接近零。
2. **与 R1 规模口径的差异**：R1 的 mode 2 `build` `.obj` 为 7.05 MB（15 个 `Build=true` 入口模板，覆盖约 20 规则的 `ProbeGrammar` 与两套 5 层 token chain 文法），R2 探针入口数量与文法构成不同（`Calc` 6 规则多入口 + 3 层 `ChainG` + `seal` + 归约器），故 R2 mode 1–3 的 4.15 MB 不能与 R1 的 7.05 MB 直接相减当回归；两组数字各自记录为本阶段基线供 R4 benchmark/编译规模分解使用。四种模式均无需 `/bigobj`、无模板深度报错（无 C1202/C1128）。
3. **yueshi 大文法单 TU 实例化体量（留给 R4/R5 与后续编译规模优化的真实起点）**：模式 4 `yueshi_ast` 在单个 TU 内实例化了 65 条规则文法的 Build 识别器、seal 和 typed 归约，最终复测耗时约 19.62–19.99 s、峰值 WS 约 1,066.6 MiB（1066.6–1066.7 MiB，约 1.04 GiB）、`.obj` 约 19.28 MB。其中包含了 `recognition_actions.h` 经 `bytecode_backend.h` 拉入的完整 yueshi 后端头解析成本，以及大文法 `RuleEntity` 自由识别器大量 `RecChoicePlan`/规则体模板实例化与 typed 参数包探测（65 规则 × 多分支 `RuleReduceInvocable`）。`InferenceData` 共享与提示机制保证了 typed 类型不动点本身**没有**成为瓶颈（`Map` 第 1 轮即空表收敛，未触发模板深度或常量步数问题）；后续若要降低单 TU 大文法编译体量/内存，可在 R4/R5 评估把 `parse`/`seal`/归约冷路径与重模板分 TU 编译、非模板公共运行骨架、减少单 TU 重复入口实例化等方向，届时独立配对验收。实测同时表明线性化 `RecReachesCut` 不仅修了 Clang 正确性，还把该 TU 的常量求值内存峰值从约 2.05 GiB（约 2,103.5 MiB）压到了约 1.04 GiB（约 1,066.6 MiB）。

## 15. typed Actions 单入口 `reducer(Tag{})` 定稿与复测（2026-12-25）

> **历史快照档案**：本节记录当时阶段的接口、测试规模与门禁数据，包含 R3 已删除的过渡符号与旧边界，仅作历史对照；现行契约以 §1–§11 与第 16 节为准。

> 本节是 typed Actions 调用与类型种子契约的**最终定稿记录**。首轮 R2（第 14 节）落地后，评审发现 `actions.reduce(Tag{}, Span, Args...)` 的结果类型探测必须先知道完整分支参数包 `Args...`，无局部 `RULE(name, T)` 锚点时纯类型参数环（如 Lua `pow_exp = simple_exp >> -(op >> unop_exp)` 的 `optional<tuple<Token, R_unop>>` 与 `unop_exp = *unop_op() >> pow_exp` 互赖）无法靠松弛诞生第一个类型绑定；而临时补丁 `Actions::result_type<Tag>` 需要把“Tag → 类型”映射与 `reduce` 返回类型分开写两遍，又存在根规则带锚点/提示时 `rule_box` 提前返回导致其它规则 `AllBranchesMatch` 被绕过的短路漏洞。因此定稿把“按 Tag 选归约器”和“按 `Args...` 选分支重载”拆成两步：**typed Actions 只保留 `actions.reducer(Tag{})(Span, args...)` 一个调用入口**，结果类型种子直接来自同一个 Reducer 对象；同时从核心删除 `Actions::result_type<Tag>`、`ActionResultHint` 与 `action_result_hint_t`，不保留旧 `reduce(Tag{}, ...)` 兼容层。公开 `parsed.reduce(actions)`、`G::parse` 四重载与 `peg::parse_recognition<G, Tag>` 两个入口签名与 `requires` 完全不变（`parse.h` 代码零改动），固定 `value_type` Actions 契约完全不变。

### 15.1 定稿契约要点与 7 项评审修正的落实

1. **`auto` 返回分类收窄（修正 1）**：不把 `auto` Reducer 笼统归为“自动落入晚期推导”。契约明确四条（§8.2 已原文写入）：① 有 `Reducer::result_type` 时允许模板/重载/`auto` 返回 `operator()`，种子提取只看类型别名，不碰 `operator()`；② 无 `result_type`、唯一非模板 `operator()` 必须写显式非 `auto` 返回类型（硬约束：`decltype(&Red::operator())` 对 `auto` 会触发函数体实例化，可能提前取到种子、硬报错或递归实例化）；③ 无 `result_type`、模板或重载 `operator()` 不取种子，走晚期松弛；④ 晚期 `auto` 函数体仍需对实际 `Args...` 可实例化，要靠 SFINAE 排除错误参数就给模板加 `requires`。文档同时写明：`result_type` 只保证种子提取阶段不实例化 `auto` 体，后续 `AllBranchesMatch` 与归约仍会实例化它。测试矩阵中泛型 lambda（模板 `operator()`）验证晚期松弛、`result_type` + 模板 `auto operator()` 验证提前种子且两者均运行通过。
2. **仅提供类型的 result-only Reducer（修正 2）**：核心公开 `peg::ResultOnlyReducer<R>`（`semantic_actions.h`），承接纯透明环与显式类型透明规则。既有分类天然正确处理：`reducer_seed_box` 从 `result_type` 得到 `box<R>` 种子，`RuleReducerInvocable` 为 false，分支落入 `transparent_one`/`transparent_zero`，`AllBranchesMatch` 核对透明结果等于 `R`（含 `R = void`），运行时透明分支不执行 selector。普通透明规则不写 `reducer`（或 selector 返回 `void`）即可；无独立种子的纯透明环用 `RULE(name, T)` 或 `ResultOnlyReducer<R>`。新测试直接以 `cyc_a_tag` 和 `cyc_b_tag` **各自作为查询根**断言 `TypedRuleFor`/`rule_semantic_value_t`（补上首轮 `HintGrammar` 把 `cyc_a`/`cyc_b` 放在不可达位置从未直接查询的盲区），并测试无种子负例、含具体类型透明基例的错误类型种子负例、运行时 result-only selector 计数恒为 0，以及 `ResultOnlyReducer<void>` 纯透明环（仅编译期查询，不在无基例左递归文法上运行识别）。
3. **`box`/`no_value`/`boxed` 下移解决头依赖（修正 3）**：`semantic_node_types.h` 包含 `semantic_actions.h`（反向不成立），而 `reducer_seed_box` 要返回 `box<R>`/`no_value`。按推荐方案把三者原样下移到 `semantic_actions.h` 的 `peg::detail`（它们不依赖任何表达式 AST 类型），完全限定名 `peg::detail::box` 等不变，所有下游代码零限定名改动；`TagReducer`、`reducer_call_result_t`、`RuleReducerInvocable`、`MemberFnResult`/`ReducerResultType`/`ReducerOperatorSeed`/`reducer_seed_box` 全部集中在 `semantic_actions.h`，避免继续推高 `semantic_node_types.h`（该行数从 707 降到 **693** 行，`semantic_actions.h` 为 **598** 行，均远低于 800 行上限）。
4. **验证保证限定到实际选中的调用模式（修正 4）**：`rule_verified` 对种子规则用 `AllBranchesMatch`，而 `branch_outcome` 内部走统一 `branch_call_mode`。文档与测试只承诺：归类为 `reduce`/`separated_list` 的分支按真实 `reducer_call_result_t` 的 `remove_cvref_t` 与种子/绑定严格 `is_same_v` 核对；归为透明分支的核对透传参数类型或 `void`；**不承诺检查从未被任何分支选中的 `operator()` 重载**（专门测试了一个返回 `double` 的无关 `operator()` 重载配 `long long` 种子：两分支都不选它时验证通过且运行时从不调用）。所有值类别负例测试都用 **2 个以上非 void 参数**的分支（不会退成 `transparent_one`）或直接 `static_assert` `RuleReducerInvocable`/`reducer_call_result_t`/`reducer_seed_box`，防止被透明回退“放绿灯”。
5. **唯一调用结果表达式 `reducer_call_result_t`（修正 5）**：`RuleReducerInvocable`、`normal_branch_reduce_box`、`branch_outcome` 的 `separated_list` 分支全部复用同一个 `reducer_call_result_t<Actions, Tag, Args...>`（`std::declval<std::remove_cvref_t<Actions>&>().reducer(std::declval<Tag>())(std::declval<Span>(), std::declval<Args>()...)`，保留 selector 返回 cvref）；运行时 `TypedReduceCall` 执行字面同构的 `actions->reducer(Tag{})(span, std::forward<Vals>(vals)...)`。专门测试了 `const Red&` selector 配非 const `operator()`（不可调用、2 参分支 `TypedRuleFor` false）、`Red&` selector 配非 const `operator()`（可调用且状态落在 `Actions` 成员上）、按值 `Red` 配 `&` 限定 `operator()`（不可调用）与按值 `Red` 配 `const noexcept operator()`（可调用且 `&` 成员指针限定符 traits 覆盖 `const`/`&`/`noexcept` 组合）。
6. **运行时 selector 语义写清（修正 6）**：selector 在每次归入 `reduce`/`separated_list` 的分支归约到终点时真实执行一次（晚于该分支子值归约，呈后序 `L,l,L,l,T,t` 事件序列已被测试精确断言）；透明分支不执行 selector；selector 副作用在重复 `reduce` 时会重复发生，不缓存。有状态 Reducer 返回引用（测试验证跨两次归约累计成员计数），按值返回适合无状态 functor 或持 `this`/上下文指针的轻量 lambda（测试验证 lambda `[this]` 捕获修改原 `Actions` 计数器）。捕获规则准确写为“返回的闭包不得引用 selector 的局部变量、形参或其他生命周期短于本次归约调用的对象”（不笼统禁 `[&]`，寿命足够长的外部对象可 `[&]`，推荐 `[this]` 或按值捕获指针）。按值临时 Reducer 生命周期覆盖完整调用全表达式。
7. **表述收敛与锚点根规模对照基线（修正 7）**：文档统一表述为“统一了类型声明入口并消除单签名 Reducer 的类型重复”，如实说明多重载 `operator()` 用 `result_type` 播种时局部别名与各 `operator()` 返回类型仍分别声明。`rule_box` 统一整图验证确实会让原先廉价的锚点根类型查询也实例化整图 `InferenceData` 与 `AllRulesVerified`：为此在 `recognition_r2_probe.cpp` 增加同一 80 规则宽 DAG 子图上的**锚点根（模式 5 `anchored_dag`）vs 非锚点根（模式 6 `unanchored_dag`）对照基线**（§15.4）。

**“不写两遍类型”的准确范围**：对单签名 Reducer（写法 A）与显式 `-> R` lambda（写法 B）和带 `result_type` 的泛型桥接，种子类型只声明一次或与 `operator()` 签名同源自动提取；多重载 `operator()` 若希望提前播种（打破环）需要写局部 `using result_type = R;`，此时与各 `operator()` 显式返回类型并存，但入口仍统一在 Reducer 对象上，不再另写跨 tag 的 `Actions::result_type<Tag>` 映射表。**`with_result<R>(lambda)` 包装器**本轮不实现（泛型 lambda 可先靠 `if constexpr` 包一层显式 `operator()` 小 struct 或局部 `result_type` 解决），记录为后续可选便利工具，不是契约必要部分。

### 15.2 核心数据结构与最终实现

全部 Reducer 协议 trait 在 `include/peglib/semantic_actions.h` 的 `peg::detail`（公开类型在 `peg`），ASCII-only，零 `capture.h`/`direct.h`/`semantic_fold.h` 依赖，不实例化 `bound_rule` 类体：

| 符号（除注明外均在 `peg::detail`） | 定义与作用 |
|---|---|
| `box<T>` / `no_value` / `boxed<B>` | `box<T> = std::type_identity<T>`；`no_value` 空结构体；`boxed` 检查 `B::type` 存在。从 `semantic_node_types.h` 下移，`box<void>` 合法 |
| `peg::ResultOnlyReducer<R>`（公开） | 只含 `using result_type = R;` 的空结构体，给透明规则/透明环提供种子 |
| `TagReducer<Actions, Tag, Enable>` / `tag_reducer_t` | 偏特化用 `std::void_t` 匹配 `std::declval<std::remove_cvref_t<Actions>&>().reducer(std::declval<Tag>())`；`raw_type` 保留 selector 返回 cvref，`type` 为剥离 cvref 的 `Red`，selector 缺失或返回 `void` 时 `type = void`（无 Reducer 哨兵） |
| `reducer_call_result_t<Actions, Tag, Args...>` | 唯一共享 `decltype` 调用表达式别名（见 §8.2），保留 selector 结果 cvref 与 `Args` xvalue 值类别 |
| `RuleReducerInvocable` | `requires { std::declval<reducer_call_result_t<Actions, Tag, Args...>>(); }`，支持 `void` 与非默认构造返回类型 |
| `MemberFnResult<M>` | 主模板仅前向声明；12 个显式偏特化覆盖非 volatile 的 cv/`&`/`&&`/`noexcept` 组合，给出原始 `type = R`（不设宏） |
| `ReducerResultType<Red, Enable>` | `std::void_t<typename Red::result_type>` 偏特化置 `found = true`、`type = remove_cvref_t<result_type>`；否则 `found = false`（不用 `type = void` 哨兵，故 `result_type = void` 可识别） |
| `ReducerOperatorSeed<Red, Enable>` | 单个偏特化参数 `std::void_t<typename MemberFnResult<decltype(&Red::operator())>::type>` 给出 `box_type = box<remove_cvref_t<R>>`，其余情况主模板 `box_type = no_value`。把 `&Red::operator()` 与 `MemberFnResult` 放进同一个 `void_t` 内，使重载歧义、模板 `operator()`、非类类型或缺失限定符特化全部在替换期失败并干净回退 `no_value` |
| `reducer_seed_box<Actions, Tag>()` | `consteval`：依次判 `tag_reducer_t` 为 `void` → `no_value`；`ReducerResultType<Red>::found` → `box<...>`（不再实例化 `ReducerOperatorSeed`）；否则返回 `ReducerOperatorSeed<Red>::box_type{}` |

其余各头改动：

- `semantic_node_types.h`：`lookup_rule<Tag, Actions, Map>` 纯查表顺序改为固定 `value_type` → 非 void `tag_declared_t` → `boxed<decltype(reducer_seed_box<Actions, Tag>())>` 时直接返回该种子 `box`（含 `box<void>`）→ `find_binding<Tag>(Map{})`；删除本地 `RuleReduceInvocable` 与 `box`/`no_value`/`boxed` 定义；`BranchModeForArgs`、`outcome_from_branch_args` 改用 `RuleReducerInvocable`；`BranchCallMode` 枚举值名称不变（注释改为调用 Tag 的 Reducer）。
- `semantic_type_deduce.h`：`relax_tag` 跳过条件改为 `HasListBinding<T, Map> || !is_void_v<tag_declared_t<T>> || boxed<decltype(reducer_seed_box<Actions, T>())> || FixedValueActions<Actions>`；`rule_verified` 对种子规则取 `SeedR`（可为 `void`）跑 `AllBranchesMatch`；`InferenceData::ok = boxed<decltype(lookup_rule<Tag, Actions, map>())> && AllRulesVerified<G, tags, Ctx, Actions, map>::value`；`rule_box` 非固定 `value_type` 分支只在 `Data::ok` 时返回 `lookup_rule<Tag, Actions, typename Data::map>()`，删除首轮的 `inferred_rule_box` 与根提前返回分支。
- `semantic_reduce_typed.h`：`TypedReduceCall::operator()` 改调 `actions->reducer(Tag{})(span, std::forward<Vals>(vals)...)`（`void` 与非 void 分支，非 void 保留 `static_cast<R>` 供锚点转换兼容与恒等返回）；`separated_list` 已汇入 `call_reduce` → `TypedReduceCall`，自动走同一 Reducer 调用点；`static_assert` 消息与注释同步。`parse.h` 零代码改动。

最终改动头文件行数（clang-format 22.1.3 后实测，全部 <800、ASCII-only、LF）：

| 文件 | 定稿行数 | 相对首轮 R2 变化 |
|---|---:|---|
| `include/peglib/semantic_actions.h` | **598** | 447 → 598（加入 `box`/`no_value`/`boxed`、`ResultOnlyReducer`、`TagReducer`、调用与种子 traits；删除 `ActionResultHint`/`action_result_hint_t`） |
| `include/peglib/semantic_node_types.h` | **693** | 707 → 693（下移盒子类型与 `RuleReduceInvocable`，`lookup_rule` 改用 `reducer_seed_box`） |
| `include/peglib/semantic_type_deduce.h` | **197** | 201 → 197（种子跳过/验证、`InferenceData::ok` 与 `rule_box` 统一整图验证，删 `inferred_rule_box`） |
| `include/peglib/semantic_reduce_typed.h` | **641** | 637 → 641（`TypedReduceCall` 改调 `reducer(Tag{})(...)` 与注释） |
| `include/peglib/parse.h` | **337** | 未改（337） |

### 15.3 `LuaAstActions` 桥接迁移与测试迁移覆盖

- **yueshi `LuaAstActions`**（`yueshi/include/lua/recognition_actions.h`，桥接 `LuaBytecodeActions` 与其余 yueshi 源码零改动）：删除一行 `template<class Tag> using result_type = AstNode;` 与外层模板 `reduce`，改为嵌套模板 `LuaAstActions::ActReducer<Tag>`（含 `using result_type = AstNode;` 与 `LuaAstActions* owner`，`operator()` 为带原样 `requires` 的模板函数、返回类型 `auto`）和外层显式返回类型的 `template<class Tag> ActReducer<Tag> reducer(Tag) noexcept`（返回 `{this}`）。`result_type` 优先级第一使种子提取绝不触碰 `ActReducer::operator()`；`pow_exp`/`unop_exp` 等非锚点规则首轮即拿到 `AstNode` 种子，`LuaParser` 上 `RULE(name, T)` 锚点规则继续由 `tag_declared_t` 覆盖种子。`input`/`reduce_calls` 公开字段与 `parse_ast_recognition_sealed`/`parse_ast_recognition_direct` 不变，`yueshi/test/recognition_test.cpp` **一行未改**即通过全部编译期 `static_assert` 与运行时语料差分。
- **既有测试与探针迁移**：`test/recognition_table_test.cpp`（全部 R0 `TypedRuleFor`/`rule_semantic_value_t` 正负断言预期不变，含 `EmptyTypedActions` 锚点根、`ValueCatGrammar::lvalue_only` 负例、`const ChainTypedA&` cvref、锚点顺序无关与 `RULE(anchor_long, long long)` 的 `int`→`long long` 转换）、`test/recognition_reduce_test.cpp`（含 `BothSepActions` 普通优先与 `SepOnlyActions` 单向量 `separated_list`、`ShapeActions` 锚点覆盖、`VoidActions` `void` 种子与 `void` 归约、异常回滚、多消费者）、`test/perf/recognition_r0_probe.cpp`（`AstActions` 用具名 Reducer、`IrActions` 用 `if constexpr` lambda）与 `test/perf/recognition_r2_probe.cpp`（同样迁移，保留 `list_tag` 单向量参数签名以锁定 `separated_list` 模式）全部迁移到 `reducer`，固定 `value_type` 测试与 `recognition_value_test.cpp` 未动。原 `HintActions` 测试改写为 `SeedPrioActions`：`Reducer::result_type = short` 种子被 `RULE(anchored, int)` 锚点覆盖（静态与运行时均为 `int`），并且带种子的 `num`/`unanchored` 规则使 `InferenceData::map` **严格等于空 `typelist<>`**（直接证明种子不进 `Map` 且跳过松弛）；`VoidG` 全可达规则带种子（含 `void` 种子）同样断言 `map` 为空 `typelist<>` 且 `InferenceData::ok` 为 true。
- **新增 8 组定向测试**（加入 `test/recognition_reduce_test.cpp`）：
  1. `PowUnopG`（`pow_exp = simple >> -(tok('^') >> unop)`、`unop = *tok('-') >> pow`，分支参数 `optional<tuple<char, PNode>>` 与 `(vector<char>, PNode)` 同构复刻 Lua 纯类型环）：写法 A（`PowReducer` 单 `operator()` 自动提取 + `UnopReducer` 局部 `result_type`）与写法 B（单模板 `auto reducer` + `-> PNode` lambda、未匹配 `wrap` 落到 `void` 走透明）均破环且运行值正确；负对照把两环规则换成无 `result_type` 的模板 `operator()` 后 `TypedRuleFor` 干净为 false（同文法 `wrap` 仍为 true）。
  2. `PureTransCycleG` 直接查询 `cyc_a_tag`/`cyc_b_tag` 双根（分别测试种子只放在 `cyc_a` 上或只放在 `cyc_b` 上，两个方向的两个根 `TypedRuleFor` 与结果类型都为真）、无种子负例、含透明 `vector<char>` 基例的错误类型种子负例、`ResultOnlyReducer<void>` 纯 `void` 环（`box<void>` 静态断言），以及 `RoRunG` 运行时 `ResultOnlyReducer` 透明归约正确且 selector 调用计数为 0。
  3. `void` Reducer 种子（`VoidActions` 的 `SideReducer::operator() -> void` 提取为 `box<void>`、全种子 `Map` 空表、父 `seq` 0 参数贡献与副作用顺序保持、捷径返回 `bool`、表 `reduce` 返回 `void`）。
  4. 按选中模式验证与值类别：二元 `reduce` 模式 `int` vs `long long` 种子严格拒绝；未选中 `double` 返回 `operator()` 不检查不调用而 1 参透明分支通过（selector 与 `operator()` 计数都为 0）；2 参分支上 `const Red&`/非 const `operator()`、`Red&`/非 const、`Red` 值/`&` 限定、`const noexcept`、右值+const 引用参数与 `const Actions&` cvref 一致性全部经 `RuleReducerInvocable`/`reducer_call_result_t`/`reducer_seed_box`/`TypedRuleFor` 与运行时数值共同断言。
  5. 根短路回归 `ShortCircG`：根分别带 `RULE(root_anchor, long long)` 锚点与 Reducer 种子、可达子规则 `bad_child` 带 `result_type = long long` 种子但二元 `operator()` 返回 `int` 时，`root_anchor` 与 `seeded_root` 的 `TypedRuleFor` 都为 false，且 `ParseResult::reduce`、`G::parse(rule_ref, ctx, act)`、自由 `parse_recognition(ctx, act)` 在 `requires` 内全部干净不可调用（`CanTableReduceCall` 等 concept 断言，不触发函数体 `static_assert` 硬错误）；换成正常 `GoodChildActions` 后全部恢复 true 且运行通过。
  6. 晚期推导与 `auto`：泛型 lambda `[](Span, auto a, auto b) -> long long`（无种子，断言 `reducer_seed_box` 为 `no_value` 后靠基例松弛）与带 `result_type` 的模板 `auto operator()` Reducer（断言种子为 `box<long long>`）均推导和运行正确。
  7. selector 运行时次数与后序：`SelOrderActions` 同时记录 selector 事件 `'L'/'T'` 与 Reducer 事件 `'l'/'t'`，一次归约精确断言事件序列为 `{'L','l','L','l','T','t'}`、透明 `trans` 的副作用 selector 计数为 0，密封表再次 `reduce` 重新完整执行一遍；`MutRefSelActions` 断言 `Red&` 返回的成员 Reducer 跨两次归约累计 `hits`。
  8. 既有 R0/R1/yueshi 回归断言全部保留并通过（详见 §15.4 用例/断言计数）。

### 15.4 定稿后的测试规模与本地门禁结果（全部在最终格式化源码上实测）

验证环境与平台约束同 §14.5：Windows x64，Visual Studio 18 Community，MSVC **19.51.36260**（toolset `14.51.36231`），VS 自带 `clang-tidy`/`clang-format` **22.1.3**，CMake 生成器 `Visual Studio 18 2026`；本地只跑 MSVC 构建/测试/ASan（不跑 GCC/Clang **编译器**构建矩阵，Clang 22.1.3 仅作 clang-tidy 前端与格式工具）；所有 CMake 构建均显式 `--target` 定向构建，从不跑无 `--target` 的 `ALL_BUILD`；CMake 列表变更由 `--target` 构建自动触发对应目录的增量 configure。

定稿后的测试目标用例与断言（MSVC Release 实测，Debug/ASan 跑同样断言集）：

| CTest 目标 | 源文件 | test case | 断言数 | 相对首轮 R2 变化与说明 |
|---|---|---:|---:|---|
| `peglib_recognition_table_test` | `recognition_table_test.cpp`（typed Actions 已迁移为 `reducer`） | 16 | 279 | 用例与 doctest 断言数不变（迁移后全部正负 `TypedRuleFor` 等 `static_assert` 原预期通过；`static_assert` 本身不计入 doctest 断言数） |
| `peglib_recognition_core_test` | `recognition_plan_test.cpp`、`recognition_core_test.cpp` | 31 | 2,460,924 | 不变（识别核心零改动） |
| `peglib_recognition_reduce_test` | `recognition_reduce_test.cpp`、`recognition_value_test.cpp` | **27** | **14,352** | 首轮 20/14,298 → 新增 **7 个运行时 TEST_CASE**（+54 运行时 CHECK/REQUIRE），并新增大量编译期 `static_assert`（`pow_exp`/`unop_exp` 纯类型环破环与负对照、纯透明环双根 `ResultOnlyReducer`、结果类型种子 `map` 空表、`void` 种子 `box<void>` 与全种子空 `Map`、选中模式 `RuleReducerInvocable`/`reducer_call_result_t`、值类别概念、`ShortCircG` 根短路 concept 门控等） |
| `yueshi_lua_recognition_test` | `yueshi/test/recognition_test.cpp`（未修改） | **7** | **1,220** | 用例与断言数不变；在 `LuaAstActions` 改为 `ActReducer<Tag>` 后全部编译期断言、33 个官方语料与 curated 差分、字节码原型指纹与 VM 差分原样通过 |

| 门禁 | 命令/方法要点 | 定稿后实测结果 |
|---|---|---|
| MSVC Release 定向构建 | `build-r0-msvc`（`CMAKE_CONFIGURATION_TYPES=Release`）单条 `cmake --build ... --config Release --target` 构建 **17** 个目标：6 个测试目标（`peglib_recognition_table_test`、`peglib_recognition_core_test`、`peglib_recognition_reduce_test`、`yueshi_lua_recognition_test`、`peglib_commit_test`、`peglib_direct_test`）+ R0 probe 1–3、R1 probe 1–3、R2 probe **1/2/3/5/6** 共 11 个 OBJECT 目标（继承 `/W4 /WX /utf-8`，R2 probe 含完整归约函数体实例化） | **exit 0，0 告警，0 错误**（PowerShell `Select-String` 统计日志 `: warning ` 与 `: error ` 均为 0） |
| MSVC Release CTest 与 doctest 汇总 | `ctest --test-dir build-r0-msvc -C Release -R '^(peglib_recognition_table_test\|peglib_recognition_core_test\|peglib_recognition_reduce_test\|yueshi_lua_recognition_test\|peglib_commit_test\|peglib_direct_test)$' --output-on-failure`，并直接运行 4 个识别测试 exe 读取 doctest 汇总 | **6/6 全部通过**（CTest 总耗时 **4.47 s**：0.02/0.05/0.07/1.59/0.11/2.50 s），doctest 用例/断言数与上表完全一致（16/279、31/2,460,924、27/14,352、7/1,220） |
| 旧执行器零耦合/零重编实证 | `build-review/r2_zero_rebuild.ps1`：先确保 `peglib_commit_test`/`peglib_direct_test` 最新并记录两个 `.obj`、两个 `.exe` 的 `LastWriteTimeUtc.Ticks` 与 .NET `SHA256`；touch 10 个 R2 头（含本次全部改动的 4 个核心头与 `parse.h`）后 `--target` 构建两个旧目标；再以 `peglib_recognition_reduce_test` 作阳性对照 | **通过**：旧目标构建日志不含 `commit_test.cpp`/`direct_test.cpp` 编译项，`old artifacts mtime+sha unchanged: True`；阳性对照 `R2 test recompiled on touch (positive control): True`。touch 只改 mtime 不改字节，随后 Debug/ASan 构建在最终字节上全部重新编译并通过 |
| MSVC Debug `/W4 /WX` 定向构建与 CTest | `build-r1-msvc`（多配置 VS 生成器，`--config Debug`）单独构建 **14 个 peglib 目标**：3 个 peglib 识别测试（`table`/`core`/`reduce`）+ 11 个 R0/R1/R2 probe OBJECT（含 `r2_probe_5`/`_6`）；日志核对 3 个 `.exe` 与 **11 个 `.lib`** 产物行全部出现；随后 `ctest -C Debug -R '^(peglib_recognition_table_test\|peglib_recognition_core_test\|peglib_recognition_reduce_test)$' --output-on-failure` | **14 目标全部 exit 0、0 告警、0 错误，C4702/C4717 计数为 0**；**CTest 3/3 通过**（总耗时 **12.27 s**：0.07/11.70/0.45 s），doctest 汇总同为 16/279、31/2,460,924、27/14,352。注：实测验证 yueshi Debug 目标未纳入——本轮曾尝试额外把 `yueshi_lua_recognition_test` 加入 Debug，结果在未改动的既有 `yueshi/include/lua/bytecode_backend.h:907` 处触发 Debug `/Od` 特有的 `C4702: unreachable code`（被 `peglib_test_warnings` 的 `/WX` 升为 `C2220`，Release `/O2` 不报），且既有 `third_party/doctest.h:539` 在 `yueshi_test_main` 触发 `C5285`（`std::tuple` 特化告警）。`git status` 确认该旧头零改动，按“不改既有 yueshi 源码/第三方头、不加旧代码告警抑制”约束不强行适配；yueshi R2 桥接（含新 `ActReducer` 全图 typed 推导与全语料差分）已在 Release 与 ASan 下完整验证 |
| MSVC ASan（Release） | `build-r1-asan-msvc`（`CMAKE_CXX_FLAGS="/EHsc /Zi /fsanitize=address"`、`CMAKE_EXE_LINKER_FLAGS=/DEBUG`，`--config Release`）构建 `table`/`core`/`reduce`/`yueshi` 4 个测试目标，复制 MSVC `bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll` 到 `test/Release/` 与 `yueshi/test/Release/`，跑 CTest | 4 目标构建 **exit 0、0 告警**；`dumpbin /dependents` 确认 **4/4 个测试 exe 全部导入 `clang_rt.asan_dynamic-x86_64.dll`**（逐一检查，不只是抽查 2 个）；**CTest 4/4 全部通过、0 ASan 报告**（总耗时 **95.40 s**：0.20/37.31/1.08/56.70 s；yueshi 用例在 ASan 下完整执行全部 33 个官方语料的 AST、字节码原型指纹与 VM 差分） |
| VS 自带 clang-tidy 22.1.3 | `build-review/r2_tidy.ps1`：按仓库 `.clang-tidy`（`WarningsAsErrors: '*'`）运行 `VC/Tools/Llvm/x64/bin/clang-tidy.exe`，参数 `-- -std=c++20 -I...`；`--header-filter` 限定 `include/peglib` 的识别/semantic/`parse.h` 核心头；统计 `error:`/`warning:`（排除 Suppressed）以及 `step limit`/`constexpr` 步数消息；额外对 `mode 3` 跑一次**不加** `--header-filter` 的全量审计 | `recognition_r2_probe.cpp` 的 **`RECOGNITION_R2_PROBE_MODE` = 1、2、3、5、6 五个模式全部 `exit=0`、`diagnostics=0`、`step_limit_msgs=0`**（默认 constexpr 步数上限，零 `NOLINT`）；yueshi 桥接探针 `recognition_r2_yueshi_probe.cpp`（过滤核心头 + `recognition_actions.h`）同样 **`exit=0`、`diagnostics=0`、`step_limit_msgs=0`**；不加过滤的 mode 3 总诊断数为 **2**，仅为既有基线 `context.h:1039` 与 `expr.h:1585` 的 `bugprone-branch-clone`（与首轮/R1 基线完全相同），`tidy failures=0` |
| 单头自包含 + `<peglib.h>` 共存（无 `/bigobj`） | `build-review/r2_single_header.ps1`：9 个头（`semantic_actions.h`、`recognition_entry.h`、`recognition_table.h`、`semantic_node_types.h`、`semantic_type_deduce.h`、`semantic_value_items.h`、`semantic_reduce_value.h`、`semantic_reduce_typed.h`、`parse.h`）各写“只含该头”与“先含 `<peglib.h>` 再含该头”两种 TU，加 `test/tidy_check.cpp` 共 **19** 个 TU，用 `cl /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8 /c`（**不加 `/bigobj`**）编译；同时验证 9 个头单独编译（含 `<peglib/semantic_actions.h>` 独立编译新 trait）与 `<peglib.h>` 无环共存 | **19/19 全部通过（0 失败、0 告警）**；规模探针 1/2/3/5/6 本身也以无 `/bigobj` 的 `/O2 /W4 /WX` 直编通过 |
| 格式、ASCII、行数、依赖与公开签名边界 | `clang-format` 22.1.3 `--dry-run -Werror` 检查全部改动的 `.h`/`.cpp`（含 `yueshi/include/lua/recognition_actions.h`）；逐字节检查 `include/` 头无非 ASCII；统计行数；`git diff --check`；`git diff include/peglib/parse.h`；grep 核心头无 `capture.h`/`direct.h`/`semantic_fold.h`；核对独立简称 `FixedV` | 全部通过：clang-format dry-run **0 违规**，`include/` **0 非 ASCII 字节**，改动头最大 693 行（全部头最大仍为 `recognition_table.h` 的 711 行，均 <800），源码 LF，`git diff --check` 0 问题，`parse.h` 零 diff（代码与 `requires` 完全未动），`<peglib/parse.h>` 不进 `<peglib.h>`，核心头不含旧执行器头、不实例化 `bound_rule` 类体，新写文档与代码注释无独立 `FixedV` 简称 |

### 15.5 定稿后 MSVC 编译规模基线（6 模式，3 样本，无 `/bigobj`）

测量脚本 `test/perf/recognition_r2_scale.ps1` 方法不变：`vcvars64.bat` 导出一次环境后直接启动 `cl.exe` 子进程计时与轮询峰值工作集（不含 vcvars/MSBuild/链接），flags `/nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8` **不加 `/bigobj`**，默认每模式 3 样本。模式 1–4 的含义与首轮一致（模式 1/2/3 的 `AstActions`/`IrActions` 已迁移为 `reducer`，其余实例化入口不变），新增两个同子图对照模式：

- **模式 5 `anchored_dag` / 模式 6 `unanchored_dag` 的共用子图**：`BigDagG` 含基例 `number`（`+tok(digit)`，配 `NumReducer` 单 `operator()` 自动种子 `long long`）和 8 层 × 10 个共 80 个 `g{层}_{列}` 规则（无 `RULE` 类型锚点），每个 `g` 规则两个分支（分支 0 为 `(g_{t-1}_a >> ',' >> g_{t-1}_b)` 2 参，分支 1 为 `(number >> ',' >> g_{t-1}_c >> ',' >> number)` 3 参），配 `LayerReducer` 的两个重载 `operator()`（2 参返回 `a+b`、3 参返回 `a+b+c`，无 `result_type`，故 80 个层规则**全部不带静态种子**，必须经单调松弛进入 `Map` 并由 `AllBranchesMatch` 逐分支验证）。两个根 `root_anchored`（`RULE(root_anchored, long long)`，带局部锚点）与 `root_unanchored`（无锚点）的识别体**逐字相同**（均为 `g7_0 >> ch(',') >> g7_3 >> ch(',') >> g7_6`，配 `RootReducer` 3 参 `operator()`），二者以不同 `rule_ref` 入口各自做 `G::parse(rule, ctx, act)` 捷径与 `G::parse(rule, ctx)` 密封表 `.reduce`。
- **为什么文法形状必须是“宽而浅 DAG”而不是深链/左角扇出树**（构建合成探针时实测踩到的两个 R1 识别静态分析约束，与 typed 推导本身无关，记录下来供 R4/R5 构造大文法探针参考）：
  1. 若 80 层每层两个以规则引用开头的分支形成左角扇出链，`RecLeftReentry`（`static_effects.h` 左递归重入检查）按路径递归枚举，左角可达路径数指数膨胀，MSVC 默认 `/constexpr:steps`（1,048,576 步）直接报 C2131 步数超限；
  2. 若改成 80 层线性单链 `layer_k -> layer_{k-1}`，R1 `RecNullable`（`static_info.h`）递归时携带线性增长的 `Seen` 列表并逐层扫描，函数模板实例化栈深随链长平方增长，80 跳即超过 MSVC 默认模板实例化深度 1024 上限。
  改为 8 层 × 10 规则的浅引用深度 DAG（最长规则引用路径仅约 8 跳）并让每层只有分支 0 含一个左角规则引用、分支 1 以 `number`（其体为 `+tok(digit)`，左角检查立即终止）开头后，R1 的左角/可空分析开销极小，识别与 `InferenceData` 正常编译通过。实测模式 5/6 在 `InferenceData` 上对同一棵约 80+ 规则的松弛 `Map` 做不动点与全分支验证，`clang-tidy` 在 Clang 默认常量求值步数下也是 0 `step limit`。
- **探针函数必须按模式 `#if` 隔离（本轮实测发现并修正的测量污染）**：初版把 `probe_big_dag_anchored` 与 `probe_big_dag_unanchored` 两个**外部链接非 `inline` 函数**无条件定义在 `recognition_r2_probe.cpp` 末尾（仅在 `recognition_r2_probe_entry` 里用 `#if` 选择调用谁）。但 C++ 外部链接的非 `inline` 函数即使在本 TU 未被调用，MSVC 也会把其函数体完整代码生成进 `.obj`。首轮试测因此出现反常现象：模式 1（`Calc` typed）、模式 2（`Calc` 固定 `value_type`，根本不走 typed 归约）和模式 5 的 `.obj` 全都变成 **36,181,195 / 36,177,346 / 36,180,063 B**（首轮模式 1 只有 4,154,755 B）、单次 `cl` 墙钟都变成约 **76 s**（首轮约 3.3 s）——因为每个模式都被塞进了**两个** 80 规则根的全套识别+归约实例化，既污染了模式 1–3 与首轮基线的对照，又让模式 5 与 6 同时含两个根而失去对照意义。那次受污染的试测结果**作废不计入基线**。
  修正方式：把 `BigDagG`/`BigDagActions` 整体放在 `#if RECOGNITION_R2_PROBE_MODE == 5 || RECOGNITION_R2_PROBE_MODE == 6` 中，把 `probe_big_dag_anchored` 和 `probe_big_dag_unanchored` 分别只放在 `#if ... == 5` 与 `#if ... == 6` 中（两个共享的小型 `static_assert` 也只在 5/6 下实例化；`probe_typed`/`probe_value`/`probe_all_reuse` 保持首轮原样不加守卫，使模式 1–3 与首轮基线严格同口径）。修正后：模式 1/2/3 完全不包含 `BigDag`；模式 5 只实例化锚点根探针函数体，模式 6 只实例化非锚点根探针函数体；5 与 6 在代码层面的唯一差异就是根规则有无 `RULE(name, T)` 锚点（其余函数完全相同，对比差值干净）。修正后的探针已重新通过 CMake Release 与 Debug 的 `/W4 /WX` 定向构建（`peglib_recognition_r2_probe_1/2/3/5/6`）及 clang-tidy 全模式复验。

#### 15.5.1 脚本块序 6 模式基线（`recognition_r2_scale.ps1 -Samples 3`）

测量在 `cl.exe` FileVersion `19.51.36260.0` 上完成（2026-12-25 上午，输出与 JSON 存于 `build-recognition-r2-scale/`）。修正探针 `#if` 隔离后的干净块序数据（模式按 1、2、3、5、6、4 顺序各连跑 3 样本）：

| 模式 | 3 次编译耗时（ms，样本顺序） | min–max（ms） | 峰值 WS 3 样本字节 | 峰值 WS（MiB） | `.obj` 字节 | 首轮 R2（§14.6）ms / `.obj` B |
|---|---|---|---|---|---:|---|
| 1 `typed` | 5477 / 5321 / 5325 | 5321–5477 | 219,881,472 / 219,815,936 / 219,934,720 | 209.6–209.7 | **3,950,903** | 3238–3377 / 4,154,755 |
| 2 `value_type` | 5367 / 5350 / 5756 | 5350–5756 | 219,963,392 / 219,971,584 / 220,016,640 | 209.8 | **3,947,054** | 3316–3352 / 4,150,906 |
| 3 `reuse`（3 消费者同表） | 6619 / 6689 / 6477 | 6477–6689 | 219,942,912 / 219,942,912 / 219,889,664 | 209.7–209.8 | **3,947,041** | 3313–3394 / 4,150,893 |
| 5 `anchored_dag`（80 规则子图锚点根） | 87592 / 101125 / 78956 | 78956–101125 | 1,739,038,720 / 1,739,124,736 / 1,739,001,856 | 1658.4–1658.6 | **36,137,736** | 新增 |
| 6 `unanchored_dag`（同子图非锚点根） | 59778 / 66248 / 81942 | 59778–81942 | 1,739,071,488 / 1,739,157,504 / 1,739,116,544 | 1658.5–1658.6 | **36,137,996** | 新增 |
| 4 `yueshi_ast`（65 规则 Build 识别 + seal + typed 归约） | 27130 / 37818 / 33179 | 27130–37818 | 1,117,876,224 / 1,118,007,296 / 1,117,868,032 | 1066.1–1066.2 | **19,406,122** | 19622–19993 / 19,277,380 |

**为什么不能直接拿这张表跟首轮的 ms 比（跨时段环境漂移）**：这台验证机是移动处理器 `i5-1340P`，桌面常驻应用（钉钉、微信等）在无编译负载时系统负载就有约 36%。块序表里模式 5 三个样本落在 78.9–101.1 s、紧跟着跑的模式 6 落在 59.8–81.9 s，看似非锚点根快很多，但这只是“前 3 个样本时段”与“后 3 个样本时段”的背景负载差；同样地，首轮在 12 月 24 日晚安静机器上测得模式 1 为 3.24–3.38 s，而今天上午机器状态下基线 `0e0dd18` 的同一模式 1 实测也是 **4.58–4.72 s**。因此编译墙钟结论必须以**同一时段交错配对的 A/B 差值**为准，跨时段的确定性指标（峰值 WS、`.obj` 大小）则可直接比较（字节数逐样本完全一致，不受负载影响）。

#### 15.5.2 同时间窗交错配对 A/B 实测（消除背景漂移，判定真实代价）

用临时脚本 `build-review/paired_ab.ps1`（gitignored，原始数据 `build-review/ab_base/paired_ab.json`）在**同一连续时段**内按固定交错顺序编译 16 次 `cl.exe`（flags 与上表完全相同，`/O2 /W4 /WX` 无 `/bigobj`）：先从 `0e0dd18` 用 `git archive`/`git cat-file` 导出基线 `include/`、基线探针与基线 `recognition_actions.h` 到隔离目录（不改工作树），然后按 `B、C、B、C…` 紧挨交替：

- **模式 1（`m1_base` vs `m1_cur`）**：交替 `base, cur` 共 3 对；
- **模式 4（`m4_base` vs `m4_cur`）**：交替 `base, cur` 共 2 对（`m4_base` 为 `0e0dd18` 的 `result_type<Tag>` 提示且 `rule_box` 对提示根短路、未跑 `AllRulesVerified`；`m4_cur` 为 `ActReducer` 且 `rule_box` 统一整图验证）；
- **模式 5/6（`m5_cur` vs `m6_cur`）**：按 `5, 6, 5, 6, 5, 6` 紧挨交替共 3 对（专为用户第 7 点“锚点根 + 大子图”对照，避免块序把背景漂移压到单一模式上）。

| 对比项 | 样本（ms，按交错顺序） | 均值 ms | 相邻对差值 `第二个 − 第一个`（ms） | 差值均值 | 峰值 WS（MiB） | `.obj` 字节 |
|---|---|---:|---|---:|---|---:|
| 模式 1 旧（`0e0dd18`） | 4723 / 4583 / 4618 | 4641.3 | — | — | 210.6 | 4,154,751* |
| 模式 1 新（`reducer`） | 4639 / 4682 / 4444 | **4588.3** | -84 / +99 / -174 | **-53.0 ms（-1.1%）** | **209.7** | **3,950,899（-4.9%）** |
| 模式 4 旧（提示短路） | 28201 / 30239 | 29220.0 | — | — | 1066.7–1066.8 | 19,277,376* |
| 模式 4 新（`ActReducer` + 全图验证） | 28608 / 31612 | **30110.0** | +407 / +1373 | **+890.0 ms（+3.0%）** | **1066.1（略降）** | **19,406,118（+0.67%）** |
| 模式 5 锚点根 + 80 规则子图 | 84746 / 87663 / 67113 | **79840.7** | — | — | 1658.5–1658.6 | **36,137,732** |
| 模式 6 非锚点根 + 同子图 | 98234 / 61404 / 81776 | **80471.3** | m6−m5：+13488 / -26259 / +14663 | **+630.7 ms（+0.8%，反在噪声内偏慢）** | 1658.4–1658.6（相同） | **36,137,992（+260 B，+0.0007%）** |

\* `*.obj` 与块序表相差约 4 B 是 `.obj` 中源文件路径记录（`S_OBJNAME`）长度随临时目录路径变化的字节对齐差异，代码内容一致。

#### 15.5.3 规模结论

1. **`reducer` 单入口 + 静态种子没有增加编译时间，代码体积更小**：模式 1 在同一时段交错配对下，新旧墙钟均值只差 -1.1%（-53 ms，相邻对差值 -174～+99 ms，完全在噪声内，不宣称墙钟显著提速），但 `.obj` 稳定小了 **4.9%**（每次样本都相同地少约 20.4 万字节）、峰值 WS 略降 0.9 MiB。`.obj` 缩小的结构性原因清晰：迁移后 `AstActions` 的 4 条带 Reducer 规则直接以静态种子定类型（连 `result_type` 都不用写，靠 `operator()` 签名提取），松弛 `Map` 里只剩透明 `factor` 一条绑定而不是像首轮那样给多条规则建 `RuleBinding` 入 `Map` 再走多轮松弛候选，减少了相关类型查表与分支类型特化的组合实例化；同时 `AstActions` 原本挤在一个名字下的多规则 `reduce` 重载集拆成各自的小 Reducer `operator()`，单点重载决议集合也更小。
2. **`rule_box` 统一整图验证（修正根短路）在 65 规则真实文法上的代价约 3%，可接受**：在 `LuaParser` 上旧提示根短路完全不跑 `AllRulesVerified`，定稿后必须对 65 个可达规则跑全分支 `AllBranchesMatch`（含 ACT lambda `requires`/`is_invocable` 探测）。交错配对实测平均只增加 **+0.89 s（+3.0%）**，峰值内存 1066.1 MiB 比旧版 1066.7 MiB 还略低（未发生内存回退），`.obj` 仅 +0.67%。这是一次性换来“锚点/种子根不再让坏子规则漏过 `TypedRuleFor`”的正确性保证，成本值得。
3. **“锚点根 + 80 规则大子图”与非锚点根同子图的编译代价一致**：交错配对下模式 5 均值 **79.84 s**、模式 6 均值 **80.47 s**（差 0.63 s，即 0.8%，远小于单对之间 ±13～26 s 的桌面环境墙钟噪声），三对差值有正有负；峰值工作集完全相同（约 1658.5 MiB），`.obj` 仅差 260 B（0.0007%，非锚点根把根绑定多放一条 `RuleBinding` 进 `Map` 的微小差异）。两者相对旧版锚点根（首轮 `rule_box` 直接返回锚点类型）多出的工作只是为共享 `InferenceData` 计算一次 `map` 并做一次 `AllRulesVerified`——`map` 反正运行时 `reduce_typed_entry` 也必须实例化，因此**统一 `rule_box` 后锚点根在大子图上没有产生可观的额外编译负担**。
4. **绝对体量留给 R4/R5 优化参考**：80 规则 2 分支宽 DAG 的单根完整识别+松弛+归约单 TU 约 36.1 MB `.obj`、峰值 WS 约 1.66 GiB、单核安静条件下约 60～85 s（受背景负载影响可漂到 100 s）；模式 4 `LuaParser` 完整 typed 编译在上午环境中约 27–32 s、WS 约 1.06 GiB、`.obj` 19.41 MB。三消费者同表复用（模式 3 vs 模式 1）的 `.obj` 仍几乎不增长（3,950,903 / 3,947,054 / 3,947,041 B，差异 <0.1%），识别实例化跨 Actions 共享的结论在定稿 API 下继续成立。模式 1–6 全部以无 `/bigobj` 的 `/O2 /W4 /WX` 编译通过，无 C1128/C1202。


## 16. R3 实施记录与门禁实测（2026-12-25）

### 16.1 接口定稿与能力边界表

**四个宏**（`grammar.h`）：

| 宏 | 定稿形式与语义 |
|---|---|
| `PEG_GRAMMAR(Name)` | 单参，展开为 `Name : ::peg::grammar<Name>`（`Name` 须先出现在 `struct PEG_GRAMMAR(Name)` 中；无第二参 `NodeType`） |
| `RULE(name)` / `RULE(name, T)` | 声明 `name_tag`（`in_grammar<G>()`、`body<G>()`、`declared` 类型等）、句柄 `name` 与 `name_body()`；`T` 只是 typed 类型锚点，含逗号类型可直接写；无 `ACT` 体 |
| `PEG_START(name)` | 设置 `name` 为 `G::parse(ctx)`/`G::recognize(ctx)` 默认起点（`name` 必须是前文已声明的 `RULE`） |
| `PEG_LABEL(name, text)` | 设置 `name` 规则的失败显示标签（失败摘要与 `take_error()` 报告该标签） |

**六个入口与 `ParseResult`**：4 个 `G::parse`（`(ctx)`、`(rule, ctx)`、`(ctx, actions)`、`(rule, ctx, actions)`）、2 个 `G::recognize`（`(ctx)`、`(rule, ctx)`）与 `ParseResult`（`operator bool`、`root()`、`view()`、`table()`、`reduce(actions)` 直接返回 `R`、失败抛 `logic_error`）契约见 §3.1。`<peglib.h>` 包含 `context.h`、`grammar.h`、`parse.h`、`file.h` 等，直接提供全部新 API；`<peglib/parse.h>` 亦可独立包含。

**固定文案 `static_assert`（函数体内硬断言，非 `requires` SFINAE）**：

| 触发条件 | 固定诊断文本（前缀/全文） | 位置 |
|---|---|---|
| 规则体不是 PEG 表达式（如 `char`） | `peglib: RULE body must be a peg expression` | `recognizer_rule.h` `recognize_rule` |
| `cut` 不在 `commit(...)` 内或跨越 repetition/optional/谓词/`attempt`/规则引用 | `peglib: cut must be inside commit(...) without crossing repetition, optional, predicate, attempt, or a rule reference` | `recognizer_rule.h` `recognize_rule` |
| 表达式类型不被识别器支持（`RecognizableExpr` 不满足） | `peglib: unsupported expression type in recognition grammar` | `recognizer_rule.h` `recognize_expr` |
| 无 `PEG_START` 调用 `G::parse(ctx)` / `G::parse(ctx, actions)` | `peglib: parse(ctx) requires PEG_START in grammar` | `grammar.h` |
| 无 `PEG_START` 调用 `G::recognize(ctx)` | `peglib: recognize(ctx) requires PEG_START in grammar` | `grammar.h` |
| 规则句柄参数不属于 `G`（外来文法句柄/非规则句柄） | `peglib: rule handle is not a RULE of this grammar` | `grammar.h` |
| `Tag::body<G>()` 在 `Tag` 非 `G` 的 `RULE` 时 | `peglib: rule handle is not a RULE of this grammar` | `grammar.h` `Tag::body<G>()` |
| `G::parse` 带不可归约 Actions（typed 不满足 `TypedRuleFor` 且非 `FixedValueActions`） | `peglib: Actions cannot reduce this rule` | `parse.h` `parse_shortcut_entry` |
| `ParseResult::reduce` 传不可归约 Actions | `peglib: Actions cannot reduce this rule` | `parse.h` `ParseResult::reduce` |
| typed 规则某分支运行时无匹配 Reducer 调用或透明形态（如固定锚点下非法分支被实例化） | `peglib: typed rule branch has no matching Reducer call or transparent form` | `semantic_reduce_typed.h` `reduce_branch` |

保留的 `requires` 仅做编译期类型查询（如 `TypedRuleFor`、`FixedValueActions`、`tag_in_grammar_v`）与区分 `(ctx, ...)` / `(rule, ctx, ...)` 重载；`PEG_START(name)`、`PEG_LABEL(name, ...)`、`Tag::in_grammar<G>()` 这类声明位置检查仍按其职责在声明点检查（`PEG_START` 无对应 `RULE` 时固定文案 `peglib: PEG_START(name): no RULE(name) before this line`）。`compile_fail` 的 14 个负向用例（12 个保留迁移 + 新增 `typed_branch_args_mismatch.cpp`、`typed_branch_type_conflict.cpp`）全部以 `// expect:` 匹配上述固定文本并全部通过。

**能力支持/不支持/已删除边界表**：

| 能力 | R3 状态 |
|---|---|
| 默认 packrat（`MemoBuckets` 只存 `EntryRef` 链头，`RecognitionEntry` 28 B 自带 key/answer，`BodyItem` 16 B） | 支持 |
| 直接 / 间接 / 互递归左递归（版本化 Warth seed/grow，`MemoBuckets::replace` 原位换 best） | 支持 |
| `commit` / `attempt` / `cut`（`cut` 仅在 `commit` 内合法） | 支持 |
| `diag_full` / `diag_single` / `diag_none`（`peg::Context<CharT, UserData, Diag>`） | 支持 |
| `PEG_LABEL` 与 `Context::take_error()`（一次性取走 `Diagnostic`，含 `SourceMap`/`Diagnostic::format`） | 支持 |
| 连续内存、`std::vector` token 序列、`FileSource` 分页输入与 `release_before`（含跨页 LR） | 支持 |
| 显式空白规则 `ws`（普通 `RULE`，显式穿插在文法里） | 支持（替代原 skipper/`lexeme`） |
| typed `actions.reducer(Tag{})` 与固定 `value_type` Actions（`enter`/`reduce`/`reduce_custom`/`leaf`/`make_list`/`make_optional`/chain hooks） | 支持 |
| `ParseResult` 多消费者复用与 `seal` DAG 发布（共享子树只复制一次，每个引用位置独立归约） | 支持 |
| `to_dot()`（无 skipper 虚线）、`SourceMap`、`Diagnostic::format`、`FileSource`/`from_file` | 保留 |
| `PEG_SKIPPER` / `lexeme` 自动跳过 / `Skip` / `SkipMode` | **不支持，已删除**（文法显式写 `ws`） |
| `PEG_RECOVER` / 错误恢复 / `RecoverSpec` / `take_diagnostics` | **不支持，已删除** |
| `ACT` / `TreeNode` / `parse_tree` / `parse_ast*` / `parse_direct` / `recognize_*_capture` / `parse_string` | **已删除** |
| 过渡桥 `recognition_grammar` / `recognition_leaves` / `parse_recognition` / `ParseResult::action_context()` | **已删除** |
| 7 个旧头 `core.h`/`capture.h`/`capture_fold.h`/`direct.h`/`fold.h`/`semantic_fold.h`/`transaction.h` 与 `transaction`/`AstUndo`/`ConsumingFold`/`VerboseContext`/`Context::memo_limit`/`memo_count` | **已删除** |
| Benchmark 驱动（`PEGLIB_BUILD_BENCHMARKS` 目标块） | R3 删除旧驱动，保留 option 占位，R4 在新 API 上重建 |

### 16.2 LR 提议采纳与修订记录

R3 设计讨论中提出了“**LR 不覆盖已发布终态，改为不可变版本 entry + memo 始终指向当前 best + 候选不提前入桶 + 冷 head 数据外置**”的方向。代码评审确认该方向成立并**全部采纳**，实现中补齐了下列保证正确性与不变量的工程细节：

1. **方向全部采纳**：
   - `RecognitionEntry` 一旦 `succeed`/`fail` 发布终态即不可变，body 切片不可变；LR 每次有效生长创建新版本 entry；
   - 桶内只保留指向当前 best 的一个链位（`memo_linked`），通过 `MemoBuckets::replace(old_best, new_best, entries)` 原位替换槽位而非摘旧插新（避免瞬时桶空窗与 `m_size` 抖动，`m_size` 不变，桶计数、负载因子不变）；
   - 候选 entry 由 `open_lr_candidate` 创建，只开 scratch 帧、**不链接进桶**，自带独立 `cand_mark` body/scratch 区间，绝不共享或覆盖 `best` 的 body 切片；候选求值期间的递归重入通过桶内当前 `best` 拿到上一轮最长已发布匹配（标准 Warth seed-grow 语义）；
   - LR 冷数据全部放在 `RecognitionTable` 成员而非 `RecognitionEntry` 头内：`m_lr_head_starts`（`vector<uint32_t>`）、`m_entry_round`（`vector<uint32_t>`）、`m_invalidated_from`（`unique_ptr<unordered_map<uint32_t,uint32_t>>`）与 `m_min_invalidated_pos`/`m_lr_round`；纯非 LR 解析中 `m_invalidated_from` 恒不分配，`m_entry_round` 在首次 `note_invalidation` 前为空。
2. **计划评审补入的细节（均已实现并有专测）**：
   - **`MemoBuckets::replace` 参数与异常安全契约**：前置校验全部在改链之前完成（`old` 在范围内且 `memo_linked`、`new` 未链接且 `memo_next` 为 nil、两者 `(rule, source_begin)` 相同、`new` 状态为 `match` 或 `abort`、`old != new`），任何校验失败抛对应 `std::logic_error`/`std::invalid_argument`/`std::out_of_range` 且链表完全不变；拼接本体无分配、`noexcept`，同时把 `memo_next` 与 `memo_linked`（以及 `lr_seed` 标志转移）交给 `new`。
   - **`invariants_hold` 覆盖所有 `evaluating` entry**：校验桶链无环、`memo_linked` 计数与 `m_memo.size()` 一致、桶归属哈希正确、非 `match` entry 的 `body_count` 为 0，并要求表中 `evaluating` entry 计数与开放 scratch 帧数严格相等且 `live_frames` 标记无重复（双射，含尚未入桶的 LR 候选——正常路径候选在退出循环前先以严格增长 `succeed` 或 `fail` 发布终态并 `release` `RuleFrameGuard`；异常路径由 `RuleFrameGuard` 析构兜底 `rewind` + `fail` + 清 `lr_seed`/`lr_reentered` + `unlink_from_memo`，消除“未链接却残留 `lr_seed`”的非法组合）；`invariants_hold` 与 `memo_buckets().invariants_hold` 在候选正常结束、经 `recognize_into_table` catch 清空后、以及绕过外层入口直接在 `detail::rec::recognize_rule` 局部 catch 后均验证成立（专测 `LR R3: local catch without recognize_into_table keeps invariants and evicts partial best`）。
   - **`lr_seed` 标记真实活动头并在结束时清除**：anchor 在 seed 前 `mark_lr_anchor` 打 `lr_seed`，使 sweep/`unlink_below`/`stale_memo_entry` 绝不回收仍在求值/生长链上的种子；`end_lr_head(best)` 清除最终 best 的 `lr_seed`/`lr_reentered` 并 `refresh_entry_round(best)`，旧中间版本不残留 `lr_seed` 长期钉住 sweep（`recognition_lr_test.cpp` 专测活动头保护与结束后标志清零）。此外 `LrBestFlagGuard` 在 `recognize_lr_rule` 作用域结束时清当前 `best` 的 `lr_seed`/`lr_reentered` 而**不刷新轮次**：异常逃出 grow 循环时半成品 `best` 保持旧 `m_entry_round`（小于本轮 `note_invalidation` 阈值），下一次查找即被 `stale_memo_entry` 判 stale 摘除重算；若异常路径误用 `end_lr_head` 刷新轮次，反而会把未生长完的 `best` 盖成当前最新轮次而被误当成完整有效答案。
   - **`MemoBuckets::replace` 同步转移 `memo_linked` 并联动轮次**：`replace_memo` 除 `m_memo.replace` 外还调用 `refresh_entry_round(new_best)`，使新 best 的 `m_entry_round` 同步为当前 `m_lr_round`；`end_lr_head` 也对最终 best 做 `refresh_entry_round`（这就是“幸存者重盖章”的一部分）。
   - **持久阈值 + 懒惰 unlink + `m_entry_round` 轮次重盖章而不加 entry 字段**：兄弟规则子匹配若在 LR head 内早于阈值产生、晚于 `pos` 开 entry，会被 `note_invalidation(pos)` 记录的轮次判为过期；持久阈值 map 保留到表销毁/`clear()`（不随单次 head 结束立即清空，以免后续同位置访问拿到旧兄弟答案），但在 `lookup_or_open` 命中时先 `stale_memo_entry` 懒惰 `unlink_from_memo` 再按 miss 重算；当前轮次内生成或被重盖章的幸存 entry 的 `m_entry_round` 不小于阈值轮次，继续命中（专测 `lazy invalidation threshold and survivor re-stamping on table` 覆盖负向条件、未过期命中、`m_size` 不变与 `invariants_hold`）。
   - **head 级单一 `DiagnosticFrame` 摘要生命周期**：整个 `recognize_lr_rule` 只建一个 `RuleDiagGuard` 与一个跨轮累积的 `Summary history{}`；每轮 grow 只把 `dframe.working` 清零重算子表达式摘要，再 `rec_merge_working` 合入 `history`；最终无论 `match`、`fail` 还是 `abort`，都只做一次 `diag_guard.finish()` + `rec_publish_summary(input, best, history)` + `rec_replay_summary(input, best)`（`finish_failure` 与正常成功路径共用同一摘要归并出口），避免多轮候选各自弹压帧造成诊断重复或错配（`LR R3: cut/commit and Abort supersede provisional best` 与 `recognition_core_test` 三 `Diag` 交叉断言覆盖）。
   - **`m_lr_head_starts` 对 `lowest_reach` 的 floor 夹紧为 O(活动 head)**：`lowest_reach()` 取 `min(scopes_floor, min_element(m_lr_head_starts))`（无活动 head 时零开销直接返回 `m_scopes.lowest_reach`），`LrHeadStackGuard` RAII 保证 push/pop 配对（嵌套 head 按栈序结束，析构顺序与栈顶一致），分页 `release_before` 因此不会释放活动外层 LR head 尚可能回溯读取的页（`LR R3: FileSource paged input cross-page LR growth and cut release_before` 跨页验证）。

**正确性交叉验证**：`test/recognition_lr_test.cpp` 现共 13 个 `TEST_CASE`（对应计划 §7.1 要求并移植历史 `capture_test` 的 indirect/mutual/factored/fixed-point/cut/action-order/long-chain 场景，另含 R3 评审后新增的局部 catch 不变量与非增长孤儿候选专测），覆盖三 `Diag` 下异常展开后表与 `Context` 复用、老版本 `child` 引用可达与 `reduce_rule_root` 归约一致性、Build/Drop 逐 entry 元数据一致等。左结合由精确值断言锁定：`LrSub` 对 `"1-2-3"` 在 `SubActions` 下断言 `-4`（`(1-2)-3` 而非 `1-(2-3)`），在 `StrActions` 下断言精确字符串 `"((1-2)-3)"`。阶段 A 早期还用独立差分驱动（临时程序，未入库）对新识别器与旧 legacy `parse` 在随机文法/语料上做了 **8,144,463 次检查 0 差异**（`diag_full`/`diag_single`），以及 token 序列 LR 与 `FileSource` 分页跨页 LR/cut/异常尾差分 0 错误；阶段 D 删除 legacy 后，库内常驻差分改为 `G::recognize`（Build/Drop）与公开 `G::recognize` 跨三 `Diag` 交叉一致性、独立参考文法 `RefCalcR2` 与独立解释器交叉差分、yueshi AST 解释器 vs bytecode VM 执行差分。

### 16.3 诊断与 FIRST 关系、以及两项一致性修复

- **为什么 `diag_full`/`diag_single` 不走 FIRST 跳过分支**：`FIRST`/`RecChoicePlan`/`RecPrefixPlan` 的基于首字符表的分支裁剪或左因子化，会在有序选择 PEG 语义下跳过某些“首字符不在 FIRST 里、但旧顺序执行仍会记录其叶期望”的分支（或提前提交到某分支而不再尝试后续兄弟分支）。在 `diag_none` 下这只影响失败位置/期望，不影响成功路径与消费位置；但在 `diag_full`/`diag_single` 下会改变 `furthest_failure_pos` 的期望集合（尤其 `attempt`/`commit` 回退后的最远失败）。因此 `recognizer_choice.h` 的分派条件为 `if constexpr (ForceGeneric || rec_has_diagnostics<Ctx>())` 走纯顺序 `alt_branches`（与旧顺序求值的期望产生顺序严格一致）；只有 `diag_none`（`!rec_has_diagnostics<Ctx>()`）使用 `RecPrefixPlan`/`RecChoicePlan` 与 `use_first_skip = true` 加速路径。`diag_single` 仍在最远位置只保留一个期望项（`FailureSet` 策略差异，见 `context.h`），而三策略的成功/失败/abort 状态、消费终点与 memo 行为一致（`recognition_core_test` 的跨策略用例与 `yueshi_lua_recognition_test` 的 parser/bytecode 诊断一致性用例验证）。
- **非 void 种子 `transparent_zero` 静态/运行时一致性修复**（`semantic_node_types.h` `branch_outcome`）：原 `transparent_zero` 分支无条件返回 `box<void>`，而运行时 `TypedValueReducer` 对非 void `R` 返回 `R{}`。当 `ResultOnlyReducer<std::string>`（或带非 void `result_type` 的静态种子 Reducer）给零参数透明分支播 `std::string` 种子时，静态 `rule_verified` 因 `box<void> != box<std::string>` 误判失败，运行时却返回 `R{}`。现改为先取 `Seed = decltype(reducer_seed_box<Actions, Tag>())`：若 `boxed<Seed>` 且 `!is_void_v<typename Seed::type>` 返回 `Seed{}`，否则返回 `box<void>{}`（`RULE(name, T)` 非 void 锚点路径由外层 `R{}` 规则同样得到非 void 类型）。`tidy_check.cpp` 与 `action_test.cpp` 的种子测试覆盖该形态。
- **根 `commit(alt)`/`attempt(alt)` 分支切分一致性**：`BodyBranches` 对 `commit<A>`/`attempt<A>` 递归透明转发，但 `TypedValueReducer::reduce_rule` 若只对裸 `alt` 切根 `choice` 头，会在根为 `commit(alt)` 时先按单分支消费再进内层 `reduce_node` 重复读头。现增加 `UnwrapRootControl`/`unwrap_root_control_t`（递归剥外层 `commit`/`attempt`），`TypedValueReducer::reduce_rule` 用 `RootBody = unwrap_root_control_t<Body>` 判断 `AltExpr<RootBody>` 并按 `RootBody` 切根分支（非 `alt` 分支仍用原 `Body` 走 `BranchCallMode`），固定 V `FixedExprOps<commit/attempt>` 本就透明转发子值故无需改 `FixedRuleBodyArgs`。
- **不支持 `PEG_SKIPPER`/`lexeme`/`PEG_RECOVER` 的理由**：自动 skipper 在旧架构依赖 `Context::run_skipper` 隐式驱动与 `SkipMode` memo 分维，错误恢复依赖预测性恢复集、同步点宏与多诊断收集队列；二者会把隐式控制流和额外 memo key 维度重新塞回统一后的 28 B `RecognitionEntry` 与单一 packrat 表，违背 R3 收敛目标。用普通显式 `ws` 规则即可完全表达确定性空白跳过（yueshi lexer/parser 已全量示范），而单次最远失败 + `PEG_LABEL` + `take_error()` 已满足前端错误报告需求，故三项明确列入不支持并删除全链代码。

### 16.4 删除清单与迁移统计

**整头删除（7 个，`include/peglib/`）**：`capture.h`、`capture_fold.h`、`direct.h`、`fold.h`、`semantic_fold.h`、`transaction.h`、`core.h`（`input_core.h` 保留，是当前内存/分页输入基础头；`input.h` 仅留作含 `file.h` 的薄兼容包含头且库内无人引用）。

**公开符号与机制删除**：

- 宏：`ACT`、`PEG_SKIPPER`、`PEG_RECOVER`；`PEG_GRAMMAR` 去掉第二参 `NodeType`（现为单参）；`PEG_ERROR` 相关 `parse_*` 抛错入口删除（`peg::ParseError` 作为普通值异常类保留供调用方自行 throw/catch）。
- 入口与类型：`G::parse_string`、`G::parse_tree`、`G::parse_ast*`、`G::parse_direct`、`G::parse_semantic_capture`、`recognize_*_capture`、自由 `parse_*`/`recognize_*` 旧入口、过渡桥 `recognition_grammar`、`recognition_leaves`、`peg::parse_recognition`（2 个）、`ParseResult::action_context()`、`DiagNoneContext` 限制、`VerboseContext`、`ConsumingFold`。
- 表/Context 旧成员：`SkipMode` 枚举、`EntryFlags::skip`、`EntryView::skipped()`、`MemoBuckets` 的 `skip` 哈希与查找维度（key 收敛为 `(rule, source_begin)`，flags 的 `skip` 位删除，`seal` 只保留 `status_mask`）、`Context::run_skipper`/`set_skipper`/`has_skipper`/`m_skipper`/`skipper_of`、`Context::memo_limit`/`memo_count`、`Context::take_diagnostics`/`collect_diagnostics`/`append_recovery_diagnostics`/`m_diagnostics`/`register_recovery_label`/`registered_recovery_label`/`recovery_labels`、`RecoverSpec` 各派生类与 `recover_predicate`/`sync_set`/`recover_eol`、`Tag::has_recover`/`recover`、`type_key`（仅 recovery 使用部分）、`TreeNode` 及 `TreeNode::recovered`/`node_recovered`/`node_has_recovery`、DotGraph skipper 虚线（`m_dashed` 等）。
- 表达式与类型推导：`lexeme`/`lexeme_t` 与 `UnwrapOuterLexeme`/`unwrap_outer_lexeme_t`、`node_value`/`branch_args_of`/`TypedBranchRunner`/`TypedExprOps`/`FixedProduces`/`FixedExprOps`/`FixedRuleBodyArgs` 中全部 `lexeme` 特化与解包（typelist 工具函数统一收敛到 `expr.h` 的 `peg::detail`）；`rule_verified`/`relax_tag` 与 `TypedValueReducer` 改用同源 `BodyBranches`。
- 事务与实验组件：`transaction`、`AstUndo`（含 `yueshi/include/lua/ast.h` 的 `AstUndoBackend` 前向声明/friend/定义块与 `transaction.h` 包含；保留 `m_synthetic` 等 AST 自身字段）。

**yueshi 生产侧切换与删除**：

- 删除 `yueshi/include/lua/recognition_actions.h`（R2 桥接）、`yueshi/src/lua/parser_executor.h` 以及 `parser_tree_*.cpp`/`parser_capture_*.cpp` 共 4 个显式实例化翻译单元（根 `CMakeLists.txt` 的 `peglib_yueshi_frontend_sources` 收敛为 `compile.cpp`、`compile_single.cpp`、`lex.cpp`、`parser.cpp` 四个）。
- `parser_grammar.h` 变为纯文法：实测 **65 条 `RULE`** = **58 个原动作规则**（49 个直接 `ACT` 规则 + 9 个经 `YS_BIN_LEFT` 宏展开的动作规则）+ **7 个无动作规则**（`parlist`、`field`、`args`、`primary`、`simple_exp`、`exp`、`stat`）。
  - **数字更正说明**：早期计划稿写“66 条规则 / 59 动作 / 50 直接 ACT”，原因是用宏观扫描时把 `YS_BIN_LEFT` 宏**定义体内部**的那一行 `RULE` 多算了一次（宏定义里 1 行 `RULE` 加上 9 次调用展开被重复计数）。实际源码数 `RULE(` 出现次数（排除宏定义体内的那一次定义样板）与编译期 `Tag` 计数一致，均为 **65 / 58 / 49+9 / 7 无动作**。所有原 `*_kind`/`tok_id`/`op_tok_*`/`fieldsep`/`unop_op` 静态常量与 `bstart`/`bend`/`make_ast`/`doc_add_text`/`fold_text`/`take_name`/`binary`/`left_assoc`/`list_of`/`unary_chain`/`attrib_of` 辅助模板保留在纯文法结构内供 `parser_actions.h` 复用。
- 新增 `yueshi/include/lua/parser_actions.h`：`BasicLuaAstActions<Ctx>`（typed `reducer(Tag)`，对 58 个动作 Tag 返回 `parserconv::ast_action<Tag>()` 生成的 lambda，7 个透明规则自然走透明归约；`reduce_calls` 计数器供零动作验证）。`parser.h`/`parser.cpp` 删除 `ParserMode`/`parse_tree`/`parse_capture`，`BasicParser<Diag>`（`extern template` + `parser.cpp` 显式实例化 `diag_full`/`diag_single`）只保留无参 `parse()` 与 `take_errors()`（基于 `Context::take_error()` 并按最远位置过滤）。私有辅助 `State::parse_string` 更名为 `State::parse_source`（消除与已删 `G::parse_string` 的字面同名）。
- `lex_grammar.h` 变为纯文法 `PEG_GRAMMAR(LuaLexer)`（`ws`/`linebreak`/`comment_line` 显式加 `StreamToken` 锚点供 `leaf` 或归约消费，`lexer` 保留 `vector<StreamToken>` 锚点，删除 7 处 `ACT`）；新增 `yueshi/include/lua/lex_actions.h` `BasicLuaLexerActions<Ctx>` 只对 7 个有动作 Tag 返回显式 `result_type` 的 Reducer。`lex.h`/`lex.cpp` 删除 `LexerMode` 和 `m_mode`，`BasicTokenizer(std::string input)` 单参构造。
- `BytecodeBackend` 直接实现固定 `value_type` hooks（去继承适配层，删 `SemLog`/`SemCursor`/`custom_rule`/`custom_fold` 与 9 个 `fold_*_custom` 声明定义及 `bytecode_stmt.cpp` 中 5 个 `fold_stat_*_custom`），公开 `make_list`/`make_optional`/`leaf<E>`/`enter<Tag>`/`reduce<Tag>`/`reduce_custom<Tag>`（`requires kBytecodeCustomRule<Tag>`，10 个自定义 Tag 分支直接在类内实现）与 `chain_*` hooks。`compile_bytecode` 去掉 `bool capture` 参数与旧 capture 分支，失败诊断改为在 `Context<StreamToken, ParserUser, Diag>` 上跑 `LuaParser::recognize` 后用共享 `format_chunk_error` 生成（`bc.errors == pr.errors` 由测试验证）。`compile_source<Diag>(source, chunkname)` 去掉 mode 参数；`yueshi/test` 内全部 `ParserMode`/`LexerMode` 引用清除。

**测试、`compile_fail` 与 perf 迁移统计**：

- 整文件删除 9 个旧测试：`capture_test.cpp`、`capture_deterministic_test.cpp`、`capture_events_test.cpp`、`direct_test.cpp`、`yueshi_direct_test.cpp`、`transaction_test.cpp`、`ast_undo_test.cpp`、`recover_test.cpp`、`skipper_test.cpp`。
- `compile_fail`：删除 13 个依赖 `ACT`/`ACT` 返回类型/`recover`/`skipper`/`fold`/`transparent_rule` 的旧负例；保留的 12 个全部改为单参 `PEG_GRAMMAR` 并核对固定 `// expect:`；新增 `typed_branch_args_mismatch.cpp` 与 `typed_branch_type_conflict.cpp`，合计 **14 个 `compile_fail`**（CMake `compile_fail` 测试带 `RUN_SERIAL`）。
- 旧 perf 驱动删除：`bench.cpp`、`transaction_bench.cpp`、`direct_abi_bench.cpp`、`direct_compile_probe.cpp`、`frontend_bench.cpp`、`frontend_phases.cpp`、`official_lua_bench.cpp` 及 4 个旧 PowerShell 基准脚本（`generic_memory.ps1`、`generic_pinned.ps1`、`frontend_memory.ps1`、`frontend_pinned.ps1`）与孤儿辅助文件（`fixtures.hpp`、`frontend_workloads.hpp`、`paired.sh`、`frontend_paired.sh`）；`BASELINE.md`/`FRONTEND_BASELINE.md` 顶部加注历史快照档案说明。`test/perf/compile_time.cmake` 改为新目标列表；`PEGLIB_BUILD_BENCHMARKS` 在根与 `test/CMakeLists.txt` 仅保留 R4 重建占位注释。
- CMake 测试目标更新：`peglib_direct_test`/`peglib_transaction_test`/`peglib_ast_undo_test`/`peglib_yueshi_direct_test` 删除；`peglib_recognition_core_test` 收编 `recognition_plan_test.cpp`+`recognition_core_test.cpp`+`recognition_lr_test.cpp`；新增 `peglib_recognition_r2_yueshi_probe` OBJECT 目标（链 `peglib peglib_test_warnings`、include `yueshi/include`，无 `/bigobj` 依赖由 `peglib_test_warnings` 自带 `/bigobj` 仅作用于 MSVC——直编 `.ps1` 探针脚本不带 `/bigobj` 另测）；`peglib_recognition_r0_probe_*`/`r1`/`r2` 模式集合与 `subproject` 同步更新；`yueshi/test/CMakeLists.txt` 中 `yueshi_lua_recognition_test` 链接 `peglib_test_warnings` 包在 `if(TARGET peglib_test_warnings)` 内以兼容单独构建 yueshi。`ci.yml`/`quality.yml` 步骤矩阵未改（仅更新 `ci.yml` 关于 Clang 17/`lexeme` 的过时注释为当前矩阵说明）。

### 16.5 头文件规模与测试规模实测

#### 16.5.1 头文件行数（最终格式化源码实测）

所有 `include/` 下头文件均 **< 800 行**（最大 `recognition_table.h` 758 行、`static_info.h` 715 行）：

| 文件 | 行数 | 文件 | 行数 |
|---|---:|---|---:|
| `include/peglib.h` | 44 | `recognition_table.h` | 758 |
| `context.h` | 588 | `recognition_table_seal.h` | 92 |
| `grammar.h` | 433 | `recognizer_rule.h` | 527 |
| `parse.h` | 169 | `recognizer_sequence.h` | 130 |
| `leaves.h` | 465 | `recognizer_choice.h` | 222 |
| `expr.h` | 690 | `recognizer_repeat.h` | 130 |
| `diagnostic.h` | 526 | `recognizer_scan.h` | 252 |
| `recognition_entry.h` | 650 | `static_info.h` | 715 |
| `recognition_memo.h` | 366 | `static_effects.h` | 354 |
| `recognition_scope.h` | 198 | `choice_plan.h` / `rule_plan.h` | 282 / 303 |
| `semantic_actions.h` | 597 | `semantic_node_types.h` | 482 |
| `semantic_type_deduce.h` | 197 | `semantic_reduce_typed.h` | 613 |
| `semantic_value_items.h` | 495 | `semantic_reduce_value.h` | 288 |

（未标注目录的均在 `include/peglib/` 下。）yueshi 侧新拆/迁移文件实测：`parser_grammar.h` 525 行、`parser_actions.h` 728 行、`lex_grammar.h` 290 行、`lex_actions.h` 121 行、`bytecode_backend.h` 1268 行（固定 V hooks 集中头，不在 `include/` 行数约束内）；核心测试 `test/recognition_lr_test.cpp` 1016 行，`yueshi/test/recognition_test.cpp` 699 行。

#### 16.5.2 测试规模与断言计数（Release 实跑 44 个测试 exe）

CTest 注册总数 **61**：由 **44 个 doctest 可执行文件** + **14 个 `compile_fail` 负向编译测试** + **3 个 CMake 构建自检**（`peglib_warnings_are_errors`、`peglib_configure_is_clean`、`peglib_as_subproject`）组成。

在 Release 隔离全量构建目录上对 44 个测试可执行文件逐个直接实跑：**全部 `rc=0`**，合计 **912 个 test case、2,756,948 条运行时 doctest 断言全部通过、0 失败**（`bytecode_corpus_test` 与 `bytecode_runtime_test` 各有 1 个测试时跳过项，属源码原有跳过设置；另有大量编译期 `static_assert` 不计入运行时断言）。主要可执行文件：

| 可执行文件 | test cases | doctest assertions | 备注 |
|---|---:|---:|---|
| `peglib_test` | 143 | 44,566 | `action`/`context`/`matcher`/`error`/`invariant`/`negative_path`/`parser` 等主单测聚合 |
| `peglib_commit_test` | 8 | 35 | `commit`/`cut`/`attempt` |
| `peglib_json_test` | 11 | 109 | 显式 `ws` + typed DOM Actions |
| `peglib_lua_test` | 11 | 178 | 词法/玩具语法/LR 表达式 typed 断言 |
| `peglib_recognition_table_test` | 18 | 329 | 表/memo/scope/Entry 不变量、`MemoBuckets` 契约 |
| `peglib_recognition_core_test` | 41 | 2,661,653 | `recognition_plan_test` + `recognition_core_test` + `recognition_lr_test` 合计 |
| 其中 `recognition_lr_test.cpp`（按 `LR R3:*` 过滤实测） | 11 | 97,271 | §7.1 全部 10 项 LR 场景 + 移植 LR 边界用例 |
| `peglib_recognition_reduce_test` | 27 | 14,371 | typed/固定 V 归约、seal、多消费者、异常回滚 |
| `peglib_yueshi_frontend_test` | 10 | 170 | yueshi 前端集成（无 `ParserMode`/`LexerMode`） |
| `peglib_yueshi_compat_test` | 81 | 1,884 | 兼容/边界回归 |
| `yueshi_lua_recognition_test` | 9 | 1,656 | 同一 sealed 表 AST+bytecode 双消费者、固定 S-expr pin、33 官方语料 AST/字节码/VM 差分 |
| `yueshi_lua_parser_test` / `yueshi_lua_lex_test` | 56 / 24 | 1,544 / 338 | 解析器与词法器测试 |
| `yueshi_lua_evaluator_test` | 342 | 20,720 | 解释器主测试 |
| `yueshi_lua_bytecode_compiler_test` / `bytecode_stmt_test` | 16 / 15 | 1,389 / 1,188 | bytecode 编译与语句测试 |

#### 16.5.3 编译规模探针（无 `/bigobj`、`/W4 /WX`，`-Samples 1`）

三个脚本 `test/perf/recognition_r{0,1,2}_scale.ps1` 全部 **rc=0**（脚本总耗时分别为 11.0s / 15.0s / 263.6s，探针均直接调 `cl` 以 `/nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8` 编译，**不带 `/bigobj`**）：

- **R0 探针**（`recognition_r0_scale.ps1`）：
  - mode 1 typed：2,779 ms，峰值工作集 177.2 MB，`.obj` 2.47 MB；
  - mode 2 `value_type`：2,513 ms，174.5 MB，2.03 MB；
  - mode 3 all+reuse：2,820 ms，179.9 MB，2.61 MB。
- **R1 探针**（`recognition_r1_scale.ps1`）：
  - mode 1 Drop：3,632 ms，214.8 MB，3.97 MB；
  - mode 2 Build：4,575 ms，236.6 MB，6.62 MB；
  - mode 3 both：4,341 ms，233.7 MB，7.60 MB。
- **R2 探针**（`recognition_r2_scale.ps1`，含 yueshi 全 LuaParser 模式 4）：
  - mode 1 typed：3,342 ms，193.9 MB；
  - mode 2 `value_type`：3,654 ms，193.9 MB；
  - mode 3 reuse：3,728 ms，194.0 MB；
  - **mode 4 `yueshi_ast`（全 `LuaParser` typed `BasicLuaAstActions` + 固定 V `BytecodeBackend` 归约）**：**19,293 ms，峰值工作集 727.6 MB**，`.obj` 22.1 MB，**无 `/bigobj` 一次编译通过**（验证了 §阶段 A 中命名空间级 `TableProbe<Key>` 等模板结构修复后，全 LuaParser 无 `/bigobj` 编译成立）；
  - mode 5 `anchored_dag`：114,044 ms，峰值 2,912.3 MB；mode 6 `unanchored_dag`：117,440 ms，峰值 2,912.5 MB（R2 既有的 80 规则 8 层大菱形 DAG 探针，在无 `/bigobj` 下同样编译成功、无 C1128/C1202 失败）。

说明：R3 不设运行时间或编译时间性能门；以上 `-Samples 1` 数值仅为单次样本规模记录，不做配对性能结论，性能基准重建与配对测量留 R4。

### 16.6 本地门禁实测结果与 CI 兜底说明

以下门禁均在 Windows 11 / MSVC 19.51.36260（toolset 14.51.36231）、CMake 4.4.5、VS 18 2026 生成器上**实跑**完成。验证期间机器上曾另有并行会话（WorkBuddy）在共享目录运行并发构建造成早期 PDB/CPU 争抢；为避免互相污染，最终 Release/Debug 门禁均在**专属隔离构建目录**（`build-r3-gate-release-msvc`、`build-r3-gate-debug-msvc`）独立串行跑完，ASan 在独立 `build-r3-asan-msvc` 串行跑完（均带 `CL=/FS` 与 MSBuild `/nodeReuse:false`，构建并发 `--parallel 3`）。最终一轮三配置构建均 **0 编译 warning、0 编译 error**，终轮构建与 CTest 日志分别为 `build-r3-tools/release_final_round.log`、`debug_final_round.log`、`asan_final_round.log`（隔离全新冷构建日志为 `release_isolated.log`、`debug_isolated.log`）。

#### 16.6.1 MSVC Release 全量构建 + 全量 CTest：通过

- 命令：
  `cmake -S . -B <dir> -G "Visual Studio 18 2026" -A x64 -DCMAKE_CONFIGURATION_TYPES=Release -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON -DPEGLIB_BUILD_BENCHMARKS=OFF`
  `cmake --build <dir> --config Release`；`ctest --test-dir <dir> -C Release --output-on-failure`。
- **全新全量构建**：exit=0（331.0s），**0 `warning C`、0 `error`**（将 yueshi 测试的 `doctest_include_dir` 标为 `SYSTEM PRIVATE` 后，原先 7 条第三方 `doctest.h:539` C5285 也归零）。
- **全量 CTest**：**61/61（100%）通过**（全新隔离轮 59.18s；`bytecode_corpus_test.cpp` 看门狗最终调整后终轮复跑亦 **61/61 通过**，72.03s）。含全部迁移后单测、14 个 `compile_fail`（`RUN_SERIAL`）、`warnings_are_errors`/`configure_is_clean`/`as_subproject`、yueshi 全套测试与官方 Lua 5.4.8 语料。

#### 16.6.2 MSVC Debug 全量构建 + 全量 CTest：通过

- 目录 `build-r3-gate-debug-msvc`（不预设 `CMAKE_BUILD_TYPE`），`--config Debug`、`ctest -C Debug --output-on-failure`。
- **全新全量构建**：exit=0（230.4s），**0 `warning C`、0 `error`**，`/W4 /WX` 目标无 C4702/C4717；Debug 迭代器断言（`_ITERATOR_DEBUG_LEVEL=2`）全程开启且全过。
  - 本轮修通的两个 Debug 真实问题：(a) `bytecode_backend.h` `chain_step` 的 `rel_exp_tag` 分支在 `if constexpr` 内 `return` 后，分支链外的通用 `return` 在该特化下不可达，在 `/Od` 下触发 C4702（已改为外层 `if constexpr (rel) ... else ...` 各自 `return`，行为不变）；(b) `MemoBuckets::clear()` 原 `std::vector<EntryRef>{}.swap(m_buckets)` 在 Debug STL 下新建临时 `vector` 会分配 `_Container_proxy`，在异常展开 `fail_allocations=true` 测试里抛 `bad_alloc` 撞 `noexcept`（改为 `m_buckets.clear()` + `m_size=0`，既保持 `bucket_count()==0` 又零分配复用已有容器代理；同时把 `m_invalidated_from` 改为 `unique_ptr` 惰性分配顺带消除了 `RecognitionTable` `noexcept` 移动构造在 MSVC `unordered_map` 移动分配上的潜在抛异常路径）。
- **全量 CTest**：**61/61（100%）通过**（全新隔离轮 255.72s；终轮复跑 **61/61 通过**，282.51s）。`bytecode_corpus_test` 在 Debug 下用时 97.26s（非 NDEBUG 子进程看门狗 180s、MSVC CTest `TIMEOUT` 600s 内通过，断言未减），`yueshi_lua_recognition_test` 41.49s（其 `TIMEOUT 120` 内通过）。

#### 16.6.3 MSVC ASan：构建与核心/前端测试全过；3 个 yueshi 协程相关目标受 Win32 Fiber 栈误报影响

- 配置目录 `build-r3-asan-msvc`（全新）：`-DCMAKE_CONFIGURATION_TYPES=Release -DCMAKE_CXX_FLAGS="/EHsc /Zi /fsanitize=address" -DCMAKE_EXE_LINKER_FLAGS="/DEBUG"`（`PEGLIB_BUILD_TESTS=ON`、`PEGLIB_BUILD_YUESHI=ON`、`PEGLIB_BUILD_BENCHMARKS=OFF`）。
- **ASan 全量构建**：exit=0（293.1s，后续增量 11.9s），**0 `warning C`、0 `error`**。
- **ASan DLL 导入核实**：`clang_rt.asan_dynamic-x86_64.dll` 拷贝至所有 `.exe` 所在目录并将该 DLL 目录加入 `PATH`；对 `test/Release` 与 `yueshi/test/Release` 下全部 **44 个测试 `.exe`** 做二进制检查，**44/44 均含 `clang_rt.asan_dynamic-x86_64.dll` 导入字符串**（`missing=[]`），且实际运行均加载 ASan runtime 执行。
- **ASan CTest 总结果**：**58/61 通过**（用时约 518s）。
  - **41 个 doctest 测试 exe 全部 exit=0 通过**，加上 14 个 `compile_fail`、`warnings_are_errors`、`configure_is_clean`、`as_subproject` 共 17 个脚本测试全过 = **58 项通过**。
  - 通过项在 ASan 下 **0 条 ASan 报告**，包括全部 peglib 测试（26/26 项 `peglib_*` CTest 全过：`peglib_test` 2.71s、`peglib_recognition_core_test` 20.08s、`peglib_recognition_reduce_test` 0.57s、`peglib_recognition_table_test` 0.08s 等）以及 yueshi 前端主测试 `yueshi_lua_recognition_test`（68.35s，覆盖 33 个官方语料 AST/bytecode/VM 差分与多消费者复用）、`yueshi_lua_parser_test`（0.81s）、`parser_corpus`（19.10s）、`lex_test`（0.21s）、`bytecode_compiler_test`（5.31s）、`bytecode_stmt_test`（4.06s）等。
- **3 个未过目标的精确构成**（日志中全部 `ERROR: AddressSanitizer` 共 4 条进程级报告，**无一例外**都指向同一栈顶与调用链）：
  - `yueshi_lua_evaluator_test`（18.55s 失败）：1 条 `stack-buffer-overflow`，帧为 `vector<LuaValue>` 移动构造 ← `ys::lua::coroutine_fiber_main`（`yueshi/src/lua/corolib.cpp:35`）← `win_trampoline`（`yueshi/src/lua/fiber_backend.cpp:48`）← `KERNELBASE`/`ntdll` Fiber 入口；
  - `yueshi_lua_bytecode_runtime_test`（0.97s 失败）：同一 `corolib.cpp:35`/`fiber_backend.cpp:48` 处的 `stack-buffer-overflow`（随后 `AddressSanitizer: nested bug in the same thread, aborting`）；
  - `yueshi_lua_bytecode_corpus_test`（205.36s）：**242 条断言中 239 条通过，仅 3 条失败**，失败全部来自两个协程语料 **`coroutine.lua` 和 `cstack.lua`** 的子进程 `CHECK(v.status == "ok")`（子进程内同样报 `corolib.cpp:35`/`fiber_backend.cpp:48` 的 `stack-buffer-overflow` 与 `stack-use-after-scope`，`vm status=crash`）；包括 `constructs.lua` 在内的其余全部语料文件在 ASan 下子进程正常完成、执行差分一致（`constructs.lua` 单独 ASan VM 子进程实测 **47.47s** 完成，`status="ok"`、stderr 无任何 ASan 输出——早先它撞的是 `NDEBUG` 下 30s 硬编码子进程看门狗，已将 Debug 与 ASan 构建的该看门狗调为 180s，普通 Release 保持 30s，未改任何执行结果断言）。
  - **归因与基线对照证据**：`corolib.cpp`、`fiber_backend.cpp` 以及 `platform_test.cpp`/`evaluator_test.cpp` 相对 pre-R3 `f4145f5` 的 `git diff` **均为空**（R3 未改动协程与 Fiber 后端一行代码；`bytecode_runtime_test.cpp` 仅有 1 处 `ParserMode::tree` 参数清理）。Win32 Fiber 用 `CreateFiber`/`SwitchToFiber` 手工切栈，而 MSVC `clang_rt.asan_dynamic` 未接 `__asan_start_switch_fiber`/`__asan_finish_switch_fiber` 钩子时，切换后的手工栈帧会与 ASan 线程栈 redzone（shadow `f1`/`f2`/`f3`/`f8`）错配，产生栈布局敏感的误报（`yueshi_lua_platform_test` 首轮 ASan CTest 报同处 `stack-buffer-overflow`、终轮同目标却 1.42s **Passed**，即布局敏感性的直接表现）。CI 的 ASan+UBSan 门禁跑在 Ubuntu GCC 15 的 POSIX `ucontext` 后端与 libasan 上，不经过 Win32 Fiber，由 CI 兜底全量 ASan/UBSan。

**pre-R3 基线 ASan 对照实测（用纯 `f4145f5` 原样源码独立构建复现，证明属基线既有）**：

- 最初尝试在 `f4145f5` 的独立 `git worktree` 里按 CMake 构建完整目标 `yueshi_lua_platform_test`，但 pre-R3 的 `peglib_yueshi_frontend` 强制连带编译已被 R3 删除的 4 个 `parser_tree_*`/`parser_capture_*` 显式实例化翻译单元：ASan 下其中 `parser_capture_*.cpp` 单个 `cl.exe` 峰值工作集超过 6 GB、耗时数分钟（其中一个还因节数超限报 C1128），全目标构建过重而放弃，并已用 `git worktree remove --force` 将该临时 worktree 彻底移除。
- 随后直接从 git 对象库抽取**纯 `f4145f5` 原样源文件与头文件**（`git archive f4145f5 yueshi/include yueshi/src/lua include` 与 `git show f4145f5:yueshi/test/platform_test.cpp`）到本地忽略目录，用 `cl /std:c++20 /EHsc /O2 /DNDEBUG /Z7 /fsanitize=address /bigobj /utf-8` 编译并链接：**`platform_test.cpp`（与 HEAD 逐字节相同）+ 19 个运行时 `.cpp`（含 `corolib.cpp`、`fiber_backend.cpp`、`evaluator.cpp`、`vm.cpp`、`heap.cpp` 等）+ `parser.cpp`/`lex.cpp`/`parser_tree_full.cpp`/`parser_capture_full.cpp`（测试实际使用的 `<diag_full>` 解析器实例化）+ 原样 `doctest` main**。所有运行路径上的代码均由 `f4145f5` 源文件与 `f4145f5` 头文件直接编译（与 HEAD 零混用）；仅在链接时给完全未被 `platform_test` 调用的 `compile_source`/`compile_bytecode` 提供了返回空值的链接桩（只为不链接 `compile*.cpp`/`bytecode_entry.cpp`，后者才会引用重型文法符号）。
- **结果：链接成功，运行该 pre-R3 二进制（`ASAN_OPTIONS=halt_on_error=1`）以 `rc=1` 在 0.49s 内即报 `ERROR: AddressSanitizer: stack-buffer-overflow`，栈帧为 `vector<LuaValue>::vector(vector&&)`（`vector:762`）← `coroutine_fiber_main`（`corolib.cpp:35`）← `win_trampoline`（`fiber_backend.cpp:48`），与 R3 构建中的 ASan 报告位置、源码行号和 `SUMMARY` 完全一致**（完整输出存档于 `build-r3-tools/baseline_platform_asan_exact.log`）。
- 结论：在 Windows + MSVC `clang_rt.asan_dynamic` 组合下，这 3 个 yueshi 协程/Fiber 相关测试的 ASan 栈 redzone 报告**确凿是 pre-R3 基线已有的平台现象，与 R3 识别器/归约改动无关**（报告代码路径零改动，纯 pre-R3 二进制原样复现）。本机 MSVC ASan 下 peglib 全部测试与 yueshi 非协程前端测试全部通过且 0 ASan 报告；Linux GCC 15 ASan+UBSan（`ucontext` 后端与 libasan）全量测试由 CI sanitizer job 正式兜底。

#### 16.6.4 单头自包含、格式、静态与 clang-tidy 门禁

- **单头自包含与 `<peglib.h>` 共存（无 `/bigobj`）**：`include/` 下全部 **33 个头**，分别编译“只含该头”与“先 `<peglib.h>` 再含该头”两种 TU，命令 `cl /nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8 /c`（**无 `/bigobj`**、不依赖 doctest），**共 66 次编译 0 失败**；临时 `.cpp`/`.obj` 目录在通过后已清理。上述 R0/R1/R2 `.ps1` 探针直编同样在 `/W4 /WX` 且无 `/bigobj` 下全部通过。
- **clang-format 22.1.3 与静态检查**：CI 格式范围（`include`/`test` 下非 doctest `.h`/`.cpp`）共 **80 个文件**，最终源码 `clang-format.exe --style=file --dry-run -Werror` **rc=0（0 失败）**；`LC_ALL=C grep -rn '[^[:print:][:space:]]' include --include='*.h'` 无输出（ASCII-only 通过）；所有 `include/` 头 `<800` 行；所有 `.h`/`.cpp` 无 CRLF；`git diff --check` exit=0；已删符号/旧头残留 grep（`ACT(`、`PEG_SKIPPER`、`PEG_RECOVER`、`lexeme(`、`parse_ast`、`parse_direct`、`parse_tree`、`parse_string`、`recognition_grammar`、`parse_recognition` 及 7 个旧头名按非字母/下划线词边界匹配）在 `include/`、`yueshi/include`、`yueshi/src`、`test/` 的代码与注释中均 **0 输出**。`.github/workflows` 步骤矩阵未改：`git diff` 确认 `quality.yml` 零改动，`ci.yml` 仅将关于 `lexeme`/Clang 17 的过时注释替换为当前 Clang 22 矩阵说明。
- **clang-tidy 22.1.3**：
  - `peglib_tidy_check` 目标：用 `cmake -B build-r3-tidy -G Ninja -DCMAKE_BUILD_TYPE=Debug -DPEGLIB_BUILD_YUESHI=OFF -DPEGLIB_ENABLE_CLANG_TIDY=ON`（配 `tidy_check.cpp` 与 `.clang-tidy` 原配置）构建 **`peglib_tidy_check` exit=0，0 clang-tidy 告警、无 `maximum step limit`**。注：Windows MSVC CMake 默认给 clang-tidy 传 `--driver-mode=cl`、`-std:c++20`（冒号形式不被 Clang 识别而回退 C++17）与 `/RTC1`（干扰异常开启），产生与代码无关的伪编译错误；本地未改任何 CMake 文件，而是在 git 忽略的 `build-r3-tools/` 内用参数转换包装器把编译参数规范为原生 `-std=c++20` 后调用同一 `clang-tidy.exe`，CI 的 Linux `clang++-22` 原生驱动直接使用 `-std=c++20`、无 `/RTC1`，不存在该驱动模式差异。
  - 另以原生 `-std=c++20` 编译数据库直接运行同一 `clang-tidy.exe` 复核最终头文件上的 `test/tidy_check.cpp`：默认项目配置（CI 的 `.clang-tidy` 含 `HeaderFilterRegex`）与 `-header-filter=.*` 两组均 **rc=0、0 告警、0 步数超限**；`tidy_check.cpp` 亦通过 MSVC `cl /W4 /WX` 编译并链接实跑 **exit=0**。此过程中真实清零了两处库头 tidy 问题：`context.h` `merge_failure` 的 `bugprone-branch-clone`（等价重构）与 `recognition_table.h` `RecognitionTable` noexcept 移动的 `bugprone-exception-escape`（`m_invalidated_from` 改 `unique_ptr` 惰性分配）。
  - **覆盖全 `LuaParser`（优先级阶梯/大菱形 DAG）与 LR/三诊断实例化的探针 TU 默认配置无过滤检查**：对 `test/perf/recognition_r2_yueshi_probe.cpp`（实例化全 `LuaParser` typed AST + 固定 V `BytecodeBackend`）和 `test/recognition_lr_test.cpp`（版本化 LR + `diag_full`/`diag_single`/`diag_none` 实例化），用同一 `clang-tidy.exe` 在项目默认 `.clang-tidy` 配置（不禁用任何 check、不加 header-filter 覆盖）下完整跑完：**两者均 0 `maximum step limit`、0 `clang-diagnostic` 编译错误，且 `include/peglib` 头均为 0 tidy 告警**。两条命令 shell 返回码均为 1，原因是 `.clang-tidy` 的 `HeaderFilterRegex: 'include[\\/].*'` 同样匹配 `yueshi/include/...`，报出 yueshi 既有头的 tidy 建议（如 `value.h` `bugprone-branch-clone`、`parser_actions.h`/`bytecode_backend.h` `performance-move-const-arg` 等）和 `recognition_lr_test.cpp` 主文件内 `doctest` `CHECK` 宏的已知误报 `bugprone-unchecked-optional-access`——这正是 `CMakeLists.txt` 将 CI tidy 门限定在单一 `tidy_check.cpp` 的原因（该 TU 已验证在更严格的 `-header-filter=.*` 下也是 0 告警）。

#### 16.6.5 本机未覆盖项与 CI 兜底说明

- 本机 PATH 与 VS LLVM 目录仅有 `clang-format.exe` 与 `clang-tidy.exe`，**无独立 `clang++`/`clang-cl`/`g++` 编译器驱动**，因此本地未跑 GCC/Clang 的编译与链接矩阵。
- 以下项目由 `.github/workflows/ci.yml` 与 `quality.yml` 既有矩阵/job **兜底执行**（步骤矩阵未改）：
  1. **GCC 15 与 Clang 22 在 Ubuntu 上的 Debug / Release 全量构建与全量 CTest**（含 `-Wall -Wextra -Wpedantic -Werror`、GCC `-Wmaybe-uninitialized` 等后端告警、libstdc++ 头文件差异）；
  2. **GCC 15 Debug ASan+UBSan 全量测试**（Linux `ucontext` Fiber 后端上的协程测试与 `ASAN_OPTIONS=detect_leaks=1` 泄漏检查）；
  3. **`gcovr --filter 'include/' >= 80%` 行覆盖门禁**（GCC 15 `--coverage` Debug 全量 CTest 后统计）。
- 本机已通过 `clang-tidy.exe`（Clang **22.1.3** 前端）在原生 `-std=c++20` 下验证了 `tidy_check.cpp`、全 `LuaParser`+`BytecodeBackend` 探针以及 LR/三诊断测试 TU 的完整预处理、语法与语义分析，且均在默认常量求值步数上限内完成（0 `maximum step limit`）。R3 未做运行时间性能门或 GCC/Clang 运行时间测量。


### 16.7 R3 评审修正与复验记录（LR 异常不变量、custom 游标复用、候选 body 与接口清理）

说明：§16.5–§16.6 中的测试用例数、断言总数与耗时为**评审修正前**的 R3 阶段 D 门禁快照；本节记录外部代码评审意见逐条核实后的修正内容与**最终实测门禁数字**，最终状态以本节为准。

#### 16.7.1 评审意见核实与取舍

评审共提出 6 组问题。逐条对照提交 `845028f` 源码并用独立探针实测后确认其代码事实基本属实，同时修正了评审对调用契约/历史归属的若干偏差：

1. **LR 异常展开残留 `lr_seed`（属实且比评审所述更广）**：`RuleFrameGuard` 异常析构只 `fail` + `unlink_from_memo` 而保留 `lr_seed`，使 seed 抛错后留下“未链接且带 `lr_seed`”的 anchor（`MemoBuckets::invariants_hold` 为 false）；生长轮抛错时外层 `best` 的 `lr_seed` 不被清除而豁免 `stale_memo_entry` 与 sweep，且 SCC 内成员子规则（如 `tail`）在生长轮内以 LR 路径新开自己的 anchor 抛错也会留下未链接 `lr_seed` entry，因此**生长异常局部 catch 当场 `invariants_hold()` 即为 false**。公开 `G::parse`/`G::recognize` 经 `recognize_into_table` 外层 catch 全表清空兜底是既定 I5 设计（并非偶然安全），但 §16.2 对 `RuleFrameGuard` 维持不变量的承诺不成立，且内部/局部 catch 不安全。
2. **`ParseResult` 默认 `Ctx`（现象属实，设计意图有偏差）**：默认 `Ctx` 是 `SemanticInputContext`，仅支持默认构造空结果与纯类型查询；省略它无法从 `G::parse(ctx)` 赋值（C2440），三参构造也不可用。但双参 `ParseResult<G, Tag>` 可默认构造是 `recognition_table_test.cpp` 明确锁定的契约。跨 `Ctx` 特化加转换构造会因 `ActionContext` 类型标签不符在 `reduce` 时运行期必抛 `logic_error`，反而更差。故**不改模板签名、不加跨特化转换构造**，只修正文档与 `parse.h` 注释澄清（手写接收 `G::parse` 用 `auto`/`decltype` 或完整 `ParseResult<G, Tag, 真实Ctx>`）。
3. **`EntryCursor` 每次 custom 归约堆分配（属实）与 `advance_to` 空指针加零（属实）**：原 `reduce_rule` 每次进入 `reduce_custom` 都局部构造新 `EntryCursor`（内含 `std::vector<Frame>`），实测 100 次 `reduce_custom` 产生 **100 次 24 B 堆分配**（其中 99 次发生在嵌套 hook 内共 2376 B），违背“无逐规则临时 vector”目标。`advance_to` 对空 body（`begin == nullptr`）的 `target==0` 执行 `nullptr + 0`，与同文件 `EntryRange::end()`、`enter` 的空指针保护不一致。
4. **LR 冷数据效率（两处事实均属实）**：4a 非增长候选先 `succeed` 把整份候选 body 拷入 `m_body` 再丢弃，确实存在死拷贝（仅严格增长候选会写入 body，不增长候选直接 `rewind` + `fail` 收尾即可同时满足关帧与省 body 两个要求，不能直接跳过 `succeed` 不关帧）。4b `stale_memo_entry` 在任意 head 生长后对所有 `position >= m_min_invalidated_pos` 的 memo 命中做 `unordered_map::find` 的冷数据开销属实（map key 只会是 LR head 起点位置），但属 R4/R5 优化而非正确性问题，且 yueshi 当前 Lua 文法无 LR 规则不受影响——**按评审建议只记录不实施代码**（记入 `TODO.md` Open 6、§7.3 第 5 条与 §10 R5）。
5. **yueshi `BasicParser::parse()` 卫生（属实，R3 前即有）**：`user().doc` 指向栈局部 `AstDocument` 且返回后不清空、`m_consumed` 异常时不更新。`m_context` 私有且无内部解引用路径，故 `doc` 属潜在悬垂而非现行崩溃；`m_consumed` 残留与报告位残留叠加会干扰异常后 `take_errors()`。另实测发现**非异常**的语法失败输入（如 `")"`、`"a +"`、`"return )"`）也会因 `d->position() > m_consumed` 成功路径抑制过滤而返回空诊断列表——该过滤逻辑自 `f4145f5` 原样延续，本轮按取舍**不改其正常返回时的过滤行为**，留待后续单独评估。
6. **命名与死代码（全部属实）**：`clear_memo()` 实为全工作表重置，改名 `clear()`；删零引用的 `ShortcutResult` 与死字段 `RuleDiagGuard::quiet_call`、`DiagnosticFrame::quiet_call`；`rec_reset_summaries()` 补清 `m_has_error`/`m_furthest_failure_pos`/`m_expected`（`m_expected` 自持 `ExpectedItem` 字符串，无悬垂风险，属报告卫生问题）。

#### 16.7.2 实施要点（与初稿建议的两处关键修正）

- **#1 LR 展开清理**：`RuleFrameGuard::~RuleFrameGuard` 在 `rewind` + `fail` 关帧后清 `lr_seed`/`lr_reentered` 再 `unlink_from_memo`；新增 `LrBestFlagGuard`（析构幂等清当前 `best` 的 `lr_seed`/`lr_reentered`），**异常路径绝不可直接调 `end_lr_head`**——`end_lr_head` 会 `refresh_entry_round` 把未完成生长的半成品 `best` 盖章成当前最新轮次从而被误当完整答案返回。只清标志保留旧轮次时，因本轮开头已执行 `note_invalidation(pos)`，半成品 `best` 的 `m_entry_round` 严格小于阈值，下次 `lookup_or_open` 命中即被 `stale_memo_entry` 懒惰摘除重算（探针与回归测试均实测验证“局部 catch 后不做任何手动 memo 清理、直接用 `recognize_into_table` 重跑非空表即自愈”）。
- **#3 共享游标且严格保持 `depth()==1` 契约**：初稿直接把单个 `EntryCursor` 的栈深度基址当逻辑深度而不加偏移，导致嵌套 custom hook 内 `depth()` 变成 2/3（破坏 `RECOGNITION_TABLE.md` §8.2 与 hook 内 `enter` 后检查 2 的契约）。定稿在 `EntryCursor` 加私有 `m_base`（默认 0，独立构造游标行为不变）与公开嵌套 RAII `EntryCursor::Scope`：`Scope` 先压帧再设 `m_base`（压帧失败不改 `m_base`/`m_view_source`/size），析构（`noexcept`，用 `pop_back()` 循环而非 MSVC STL 非 `noexcept` 的 `resize`，消除 clang-tidy `bugprone-exception-escape`）弹回保存的 size 并恢复外层 `m_base`/`m_view_source`；`leave()` 在逻辑 `depth()==0` 抛 `logic_error` 不会弹入外层帧，`FixedValueReducer` 的 post-hook 检查保持原 `depth() != 1 || !at_end()` 不变。游标容量伸缩实测：`n=50`（100 次 custom 调用）hook 内仅 10 次 MSVC STL 1.5 倍扩容分配（48..1512 B 单调递增，对应容量 `2,3,4,6,9,13,19,28,42,63`），`n=200`（400 次调用）仅 13 次扩容分配——调用数 4 倍增长，分配仅多 3 次（`O(log 深度)`），替代原先的按节点 1 次分配。
- **#4a 非增长候选**：`end_pos <= last_pos` 时执行 `rctx.rewind(cand_mark)` + `table->fail(cand, MatchStatus::fail)` + `guard.release()` 后 `stop`（Build/Drop 一致，原有 Build/Drop 逐 entry 一致性测试不变）；更新 `recognition_lr_test.cpp` 版本计数测试以区分“真实 `match` 版本链”与“被丢弃的孤儿 `fail` 候选”（孤儿候选不链 memo、无 `lr_seed`、不被任何 `child` 引用、`body_count==0`，且 `m_body` 仍严格等于所有 `match` entry 的 body 之和）。
- **#5/#6 yueshi 与 Context**：`BasicParser::parse()` 入口置 `m_consumed = 0`，用 `DocGuard` 在所有出口清 `user().doc = nullptr`，并用函数级 `try/catch (...)` 覆盖**识别与捷径归约两段**（归约期 `bad_alloc` 发生在 `recognize_into_table` 返回之后，不会进其 catch），异常时清 `m_consumed` 并调 `m_context.rec_reset_summaries()` 后重抛。

#### 16.7.3 回归测试与最终门禁实测

**新增/更新回归测试（全部进入本轮 CTest 与 doctest 二进制）**：
- `test/recognition_lr_test.cpp` 新增 `LR R3: local catch without recognize_into_table keeps invariants and evicts partial best`（seed 与 grow 局部 catch、Build/Drop、`diag_full`/`diag_none` 共 16 组子组合，验证局部 catch 当场不变量、无 `lr` 标志残留、陈旧 `best` 被下次查询淘汰、不做手动清理直接复用非空表成功）与 `LR R3: non-growing candidate stays an unlinked body-less orphan`（`"1+2+3+4"` 上 `root` 在 pos 0 恰为 **4 个 `match` 版本 + 1 个被丢弃的 `fail` 孤儿候选**，无 `child` 引用且 `body_storage_size == sum(match body_count)`）。该文件 `TEST_CASE` 数由 11 增至 **13**。
- `test/recognition_table_test.cpp` 在原有 `EntryCursor` 测试内补 `Scope` 公开契约断言：内外层独立 `index()` 与 `m_base` 隔离、`leave()` 弹到逻辑 `depth()==0` 后再 `leave()` 抛 `logic_error` 不伤外层帧、`Scope` 析构对残留多压帧的回收恢复。
- `test/recognition_value_test.cpp` 新增 `recognition: nested reduce_custom reuses cursor stack and preserves outer frames`（`num` 与递归 `pair` 均为 custom，内层 hook 入口及每次子归约后断言 `depth()==1`、hook 内 `enter` 后断言 `2`，精确数值 `44`/`33`、调用计数与同一密封 `ParseResult` 多次 `reduce`、捷径重复调用，以及空 body `advance_to(0)`/`advance_to(1)` 正负断言）。
- `test/invariant_test.cpp` 新增 `I5: rec_reset_summaries also clears furthest-failure report fields`。

**最终门禁实测（MSVC，最终代码与测试树）**：

| 门禁 | 实测结果 |
|---|---|
| Release 全量构建 | 隔离目录 `build-verify-rel`，`cmake --build --config Release --parallel 2 -- /nodeReuse:false /p:MultiProcessorCompilation=false`（`CL=/FS`，本机另有约 10 GB 内存被其他进程占用故限并发）。全新全量构建 **exit=0、0 warning、0 error**（全量 404.01s）；修正测试断言后增量重链 2 个测试 TU 亦 0 warning/0 error |
| Release 全量 CTest | 最终二进制复跑 **61/61（100%）通过，exit=0**，CTest 计时 **95.57s** |
| Release 44 个 doctest 测试 exe 逐个实跑 | **44/44 rc=0**；合计 **916 用例通过 / 0 失败 / 2 原有跳过**（含跳过共 918 个注册用例）；**2,757,449 / 2,757,449 断言通过，0 失败** |
| Debug 全量构建 | 隔离目录 `build-verify-dbg`（不预设 `CMAKE_BUILD_TYPE`，`CMAKE_CONFIGURATION_TYPES=Debug`），全新全量构建 **exit=0、0 warning、0 error**（全量 301.46s，迭代器断言开启、无 C4702/C4717 等）；测试 TU 增量重链同样 0 warning/0 error |
| Debug 全量 CTest | 最终二进制复跑 **61/61（100%）通过，exit=0**，CTest 计时 **220.26s** |
| Debug 44 个 doctest 测试 exe 逐个实跑 | **44/44 rc=0**；合计 **916 用例通过 / 0 失败 / 2 原有跳过**；**2,757,449 / 2,757,449 断言通过，0 失败** |
| 关键测试 exe 明细（Release/Debug 相同） | `peglib_test` **144 / 44,573**；`peglib_recognition_table_test` **18 / 345**；`peglib_recognition_reduce_test` **28 / 14,463**；`peglib_recognition_core_test` **43 / 2,662,039**；`yueshi_lua_recognition_test` **9 / 1,656**；`LR R3:*` 过滤 **13 用例 / 97,657 断言，0 失败**（两配置 `rc=0`） |
| MSVC ASan 定向复验（本轮改动路径） | 直接以 `cl /std:c++20 /EHsc /O1 /MD /Zi /fsanitize=address` 编译并实跑：`recognition_lr_test.cpp` 组 **13 用例 / 97,657 断言全过、0 ASan 报告**；`recognition_reduce_test.cpp` + `recognition_value_test.cpp` 组 **28 用例 / 14,463 断言全过、0 ASan 报告**。全量 61 目标 ASan 未重跑（协程 Fiber 基线既有误报结论不变，见 §16.6.3） |
| 异常与游标外部探针 | LR 局部 catch 探针 seed/grow（`throw_on=1,2`）catch 后 `invariants_hold()` 与 `memo_buckets().invariants_hold()` 均为 1、下次查询淘汰陈旧 best（`owns_eval=1`），公共入口复用正常；yueshi `BasicParser` 注入 `bad_alloc` 扫 400 个预算点全捕获（`caught=400`），修复前 400 例残留旧 `m_consumed` 且 15 例残留 `has_error`（其中 `take_errors` 全丢），修复后 **400/400 满足 `user.doc == nullptr`、`m_consumed == 0`、`has_error() == false`**，正常 parse 后 `m_consumed` 不变、`doc` 亦清零 |
| 单头自包含（无 `/bigobj`） | 最终头文件上 `include/` 全部 **33 个头 × 2 种 TU = 66 次** `cl /O2 /DNDEBUG /W4 /WX /std:c++20`（无 `/bigobj`）单头编译 **66/66 通过**，临时 `.cpp`/`.obj` 已删除 |
| 格式与静态检查 | CI 范围 `include`/`test`（除 doctest）共 **80 个文件** `clang-format 22.1.3 --style=file --dry-run -Werror` **rc=0**；`include/` 头全部 ASCII、无 CR、`git diff --check` exit=0；所有头 **<800 行**（最大 `recognition_table.h` 758 行） |
| clang-tidy 22.1.3 | 同一 `clang-tidy.exe` + 项目原样 `.clang-tidy`（仅 `--extra-arg=-std=c++20` 等编译数据库修正参数）对 `test/tidy_check.cpp` 在默认配置与 `-header-filter=.*` 下均 **rc=0、0 告警、0 步数超限**（本轮修复过程中它确实抓出并验证了 `~Scope` 内 `resize` 的 `bugprone-exception-escape`，改为 `pop_back()` 循环后清零）；`tidy_check.cpp` 以 MSVC `/W4 /WX` 编译、链接并实跑 **exit=0** |

**本轮本地未重跑项（边界如实说明）**：全量 61 目标 MSVC ASan（已用上述定向 ASan + Release/Debug 全量 CTest 覆盖改动路径）；GCC 15 / Clang 22 Linux Debug/Release 全矩阵与 CTest、Linux `ucontext` 后端 ASan+UBSan 全量、`gcovr >= 80%` 行覆盖仍由 `.github` 既有 CI 矩阵兜底（`.github` 本轮零改动；`CMakeLists.txt` 与 `test/CMakeLists.txt` 本轮亦零改动）。
