# 性能路线：保留 PEG 文法，重构通用执行模型

> **禁止直接执行正文中的旧构建命令**：下文所有 `Build and reproduce` / `How to reproduce` / CMake target 和脚本命令都对应已在 R3 删除的旧 benchmark 二进制与脚本，仅作历史数据与协议档案保留。旧 `DESIGN.md` 章节号引用均指 `main`（`a155efd`）版本。


> **历史档案注记（R3 后）**：本文记录 R3 之前围绕 tree/capture/`ACT`/`parse_direct`、skipper 与错误恢复旧执行模型的性能分析、实验与历史测量口径；这些旧执行器、`ACT`/`parse_direct` 入口、skipper/recovery 及旧 benchmark 驱动均已在 R3 删除（benchmark 在 R4 于新 API 上重建）。现行公开 API 与架构契约见 DESIGN.md 与 [plan/RECOGNITION_TABLE.md](recognition-table-r0-r3-log.md) 第 16 节；下文原文保留作历史数据与优化思路参照。

本文说明 peglib 与 yueshi Lua 前端的性能目标、当前执行模型的成本结构、已落地的通用优化原理、
测量验收口径和后续候选方向。语义契约与计划形状条件以 DESIGN.md（尤其 4.3 节）为准；
即时语义值设计见 EAGER_SEMANTICS.md（`eb2dade` 历史稿）。可复现命令、完整基线表和历史逐文件数据见
[前端 baseline](FRONTEND_BASELINE-pre-R3.md) 与 [通用 PEG baseline](BASELINE-pre-R3.md)。

## 1. 目标、约束与参照体系

目标是在保留 PEG 文法表达能力的前提下，提高字符到 Token、Token 到 AST、纯识别和完整
`compile_source` 的吞吐，同时降低临时内存和返回对象内存，使适合确定性执行的文法接近手写实现的速度级别。

约束：

- **不改写文法求收益**：主线不修改现有 `RULE`、`ACT`、`PEG_START` 等文法定义，不要求手工左因子化、
  优先级改写、分支重排、插入 cut 或改变 trivia 结构。公开 API 可以扩展。改写文法的实验只能作对照，
  用来估计自动计划的上限。
- **语义等价有回退**：默认执行路径保持 PEG 有序选择、回溯、左递归、cut、skipper、恢复与动作语义（ACT 只在最终
  接受路径执行）。新增的实验入口 `parse_direct` 采用显式选择加入（opt-in）的局部 ACT 契约（见 3.7），不改变任何既有入口的契约。`diag_full` 保留完整期望集合，`diag_single` 约定最远位置和一个期望，`diag_none`
  不承诺诊断内容。快速路径无法静态证明等价时，按既有契约回退到通用路径，或在不支持的能力上显式拒绝。
- **收益必须有测试与测量支撑**：性能数字必须伴随 Token/AST/诊断指纹检查和完整测试。减少节点、记录或
  memo 数可以是优化手段，但不能以计数下降代替时间验收，也不能为了维持旧计数保留无效工作。
- **验证平台**：后续优化和性能对照只在 MSVC Release 上验收（当前为 MSVC `19.51.36260`、Core i5-1340P）。
  历史 GCC/WSL 数字仅作历史参考，不与新口径拼接。

“与手写实现同一级别”的参照体系分三层，当前**不自建另一套手写 Lua Parser**，也不把 yueshi 的
bytecode 编译或 VM 执行纳入解析速率比较：

| 参照层 | 比较对象与相同条件 | 用途与限制 |
|---|---|---|
| **自身同输出 A/B（严格保留判据）** | 本库新旧版本在相同 `mode`、文法和输入下产生相同 Token/AST/值、消费位置和同一策略下的期望；8 轮固定核 AB/BA、每行 20 次迭代，配同二进制自对照 | 唯一决定优化保留或回退的判据。差异落在自对照噪声内记为“未证实”。 |
| **官方手写 Lua 前端工程参照** | 未修改的 Lua 5.4.8 `luaL_loadbuffer`（`official-full`：fresh `lua_State` → Proto/bytecode + `lua_close`，含作用域/codegen、不执行 VM）对 yueshi `frontend-ast`（source → `AstDocument`） | 同轮时间比 `yueshi / official` 表示相对量级。两侧输出不同，不是严格同 AST 的纯 Parser 比值；不修改官方源码、不估算扣减 codegen。只有 `frontend-ast` 能与 `official-full` 算比值，`parse-ast`（预词法 Token → AST）只作内部分解。 |
| **`diag_full` 专项对照** | 完整期望集合的新旧同策略 A/B | 衡量文法开发/调试体验的兼容成本，不与 single 或官方算“同配置”比值。 |

Lua 前端性能主配置是 **`capture + diag_single`**：在 yueshi 的 `lex` 和 `frontend-ast` 入口中，它由
D1 落地为“第一遍 `diag_none` 识别 + 成功 fold；失败或未到 EOS 时用 fresh Context 按 `diag_single`
重算诊断”，而 `parse-ast` 基准直接调用库级 `parse_ast_capture`（单遍 `diag_single`）。公开 API 默认
仍是 `tree` / `diag_full`；是否迁移默认值是独立验收事项，不在性能优化中顺手改变。

### 当前状态摘要（2026-12-23 正式测量）

环境为 MSVC Release `19.51.36260`、Core i5-1340P 交流供电、进程固定逻辑处理器 0（High 优先级）并防待机。
源码为 HEAD `f2dd83a` 加本轮 benchmark 协议与 `capture_first_leaves` 修复改动（提交前基线如实标注，不伪造
commit 号）。完整表格见两份 baseline 文档：

- **Lua 官方工程参照（8 轮 AB/BA × 20 次迭代，同轮配对）**：yueshi `frontend-ast`（capture + single）
  中位 **30.932 ms**（13.75 MiB/s），官方 `official-full` 中位 **9.025 ms**（47.14 MiB/s），同轮时间比
  **3.427x**（逐轮 3.20x–3.54x，自对照 -0.9% / +0.1%）。33 个文件逐文件比值中位 3.39x（范围
  2.07x–4.03x，9/33 ≤ 3x）。适用 micro 中 expr-dense 3.42x、list-dense 4.22x、numeral-dense 4.52x、
  stat-dispatch 4.54x（不合成官方 micro 总分）。此前的 100 ms 里程碑早已跨过；27.555 ms 是前一轮内部
  A/B 的自身基线中位数，不能与本轮官方时间跨轮拼接。
- **通用 PEG tree 对 capture（进程级交替 8 轮 AB/BA × 20 次迭代）**：非 LR 的 JSON 识别（含失败）和非 LR
  `typed-arith`（sparse 事件 + ACT fold）上 `capture/tree` 时间比为 **0.05x–0.12x**，LR 两对为
  **0.27x–0.32x**。`memo-revisit` 中 tree 靠 memo 只调用 matcher **2,001** 次，capture 无 memo 重算
  **34,017** 次（17 倍），tree 仍慢约 4 倍——说明 tree 的 memo 命中、规则帧/摘要合并和节点图常数成本极高。

## 2. 成本结构：原执行模型为什么贵，现在还剩什么

### 2.1 原 tree 执行模型的结构性开销

文法在编译期是 C++ 类型，表达式大部分直接实例化为模板代码；但通用 `tree` 路径让所有规则共享一套重协议：

1. **全规则默认 packrat**：每条规则求值都要做哈希查询、memo 项分配与失效清扫，即使该规则从不被回溯重试。
   memo 项还同时携带识别结果、节点、结束位置、诊断摘要和 LR 状态。
2. **成功与失败试探都建 `TreeNode`**：调用方只要 `bool` 也会建树；失败分支的节点因可能被 memo 或最终树
   引用而留在 arena 中，不能随回溯直接回收。
3. **识别与输出物化耦合**：`bool`、公开树和用户 AST 都要经过完整树构造，再由 `parse_ast` 二次遍历 fold。
4. **诊断急切传播**：普通选择失败、重复正常结束和不存在的前缀都会扩展、合并、保存并回放期望集合；
   成功编译时这些集合几乎从不被读取。
5. **静态结构没有转化为执行计划**：非左递归规则也过活动链/帧协议，FIRST 互斥选择线性试探，固定优先级链
   逐层包装规则和值。

量级证据（早期基线与当前通用对照）：yueshi parser 一次 corpus 曾分配 2,139,336 个 TreeNode 和 164,605 个
memo 项，并有 2,394,933 次规则求值和 63,574,597 次活动链访问（平均每条规则访问活动链约 26.5 次、最大深度
169，而真实 LR seed 命中/增长为 0）。通用 32 KB wide JSON 上，tree 单次解析累计分配 16.55 MB / 164,254 次，
capture 仅 38.0 KB / 79 次。问题属于通用执行模型，Lua 只是放大器。

### 2.2 当前两条执行路径与剩余热点

当前库主路径保留两个执行器，另有一个显式 opt-in 的实验性第三执行器（`parse_direct`/`recognize_direct`，见 3.7，未默认启用）：

- **tree 兼容执行器**：完整 memo、`TreeNode`、LR、cut、skipper、recovery 与 `diag_full`/`diag_single`
  语义，是公开默认和正确性差分参照。
- **capture 快速执行器**：显式入口为 `parse_ast_capture`（fold 并执行 ACT）和 `recognize_capture`
  （纯识别返回 `bool`，不 fold、不执行 ACT），yueshi 侧对应 `ParserMode::capture` / `LexerMode::capture`。
  入口级选择输出日志：
  - 从入口沿规则引用图**不可达任何左递归**时（类型级 `capture_sparse_v<G, Tag>` 判定），走**稀疏语义事件**
    日志与游标 fold（3.4）；若进一步证明无 cut/commit/attempt 和未知能力，走 `CaptureCutFree`（3.2）。
  - 可达左递归时，整条入口走**链接记录图 + seed/grow**（3.1），不在一次解析中混用事件流和 LR 图。
  - 能力边界是**显式拒绝而非静默改变语义**：`parse_ast_capture` 对带 skipper 的文法在编译期 `static_assert`
    拒绝，对 recovery 在运行期抛 `std::logic_error`；这些场景继续使用兼容执行器。

`yueshi_frontend_phases --sizes` 实测的当前 MSVC x64 对象尺寸（2026-12-23 复核）：

| 类型 | 大小 | 类型 | 大小 |
|---|---:|---|---:|
| `StreamToken`（parser/lexer 快速路径 Token） | 24 B | `Token`（物化兼容 Token） | 40 B |
| `CaptureRecord`（LR 链接记录） | 40 B | `SemanticEvent`（稀疏事件） | 32 B |
| `AstNode` / `Box`（pointer variant） | 16 B | `AstText`（文本视图） | 16 B |

`peglib_bench --sizes` 实测的诊断结构尺寸（含独立诊断栈链接指针后的布局）：

| 策略 | `FailureSummary` | `RuleState` | `LRFrame` | `Context<char>` |
|---|---:|---:|---:|---:|
| `full` | 16 B | 48 B | 88 B | 544 B |
| `single` | 32 B | 64 B | 120 B | 472 B |

`diag_single` 把 24 字节的 `Expectation` 内联进摘要（32 B），删掉了 Context 内的期望集合表、缩小了 Context，
却增大了 memo 项和 `RuleState`/`LRFrame`。因此“减少集合工作”和“缩小每帧/每条 memo”是两个不同目标，
不能笼统说 single 更省内存（tree memo 负载上 single 的进程峰值反而约 +6%，见 `BASELINE.md`）。

D1/D2/D4/cut-free/静态循环/列表复用落地后，剩余成本结构（phases 各列口径不同，**不能简单相加**当成 bench
端到端时间）：

- 成功路径的大头已经从“写记录/写事件”转向**识别控制本身与语义值构造**：静态循环之后，无存储 `diag_none`
  识别约为词法 ~3.9 ms、语法 ~7.3 ms，写事件本身在更早一轮已降到合计 ~5 ms；AST 事件 fold 在列表直构前约
  12.9 ms、直构后 `ast_event_fold` 中位约 **10.1 ms**。AST 析构早已不是主项（arena 文档统一释放，约 1 ms 以下）。
- 错误输入要付第二遍诊断重算和一个新 Context 的固定开销（single 下每个新 Context 约 22,936 B、8 次分配），
  短小的 `error-lex` 因此比单遍路径慢（~0.018 → ~0.029 ms 量级），而 `error-syntax` 反而更快。
- 通用语义约束限定了优化边界：
  - **ACT 不能默认视为 pure**：回溯分支执行过动作就不能收回副作用或异常（如 `EscapeError`）。要把语义构造
    提前到识别期，必须有显式 pure-action 契约（见 5.1 与 `EAGER_SEMANTICS.md`）。
  - **LR 的 seed/grow 状态不可删除**：活动 seed 是终止与增长所必需的，不是全量 packrat；能消除的是普通规则
    的 memo 和无谓的父帧/兄弟链接维护，而不是不动点本身。
  - **无 memo 回溯有最坏指数上界**：capture 在 `memo-revisit` 这类高重算负载上靠极轻量叶子重算赢了 tree 的
    昂贵 memo 命中，但面对病态指数回溯文法时，选择性 memo 仍有存在价值（见 5.2）。
  - **回溯、LR 与 fold 需要可重读输入**：流式/pull 输入不等于零拷贝或免缓冲；当前先保证连续输入上的紧凑
    Token 与共享文本所有权，分页输入在 cut/floor 处的释放语义不能破坏。

## 3. 通用执行算法与已落地的计划

以下机制全部从文法静态类型推导，**不修改用户的 RULE/ACT 形状**（唯一的增量 API 是分隔列表可选的单
`std::vector<T>` ACT 重载，旧签名优先，见 3.6）。具体形状判定和等价条件见 `DESIGN.md` 4.3.3。

### 3.1 可回滚 capture 与左递归 seed/grow

capture 不构造公开 `TreeNode`，而用可回滚的索引日志记录识别结构；fold 复用与 `TreeNode` 路径相同的静态类型
信息，因此 ACT 签名、参数形状、值/tuple/optional 结果和 post-order 顺序保持一致。

- **分段存储与回滚**：日志按固定块（256 条记录/事件）分配，块内索引稳定，避免 `vector` 扩容时新旧缓冲区
  同时存活；`std::deque` 因指针跳转开销大（慢约 45%–50%）被否决。普通回溯只需恢复到 append mark 并撤销
  受影响的兄弟链（sibling undo 项），被回滚的记录自然失效。只有仍被活动 seed 引用的共享根需要保留旧记录，
  因此 undo 记录的是链接修改而非删除子树。
- **LR 的 seed 复用**：活动规则帧保存当前 seed 的 body capture 索引和结束位置；重入以 O(1) 复用原索引并
  共享子树，不再克隆 seed 根记录（消除了全部被替换但仍部分共享的旧根）。诊断直接读取帧中已完成轮次的
  `history`，不另建不受期望 GC 跟踪的摘要副本。
- **不写完成规则 memo**：完成的普通规则和完成的 LR 结果都不写规则 memo；capture 在 growth 下一轮自然按
  新 seed 重算合作规则，不需要兼容路径的 sibling memo 清除或 involved-set 协议。
- **简单两分支 LR 专用循环**：对 `root = tail | base`、`tail = root suffix` 且 suffix 的完整引用图不回
  到 `root`/`tail` 的形状，base 只用于建立初始 seed 和 suffix 失败后的原语义回退，增长轮执行专用 suffix
  计划，root 保留唯一递归头。初次空调用诊断与最终较短 base 回退仍按原语义记录，保留最长匹配与诊断；
  含右递归、分支顺序不符或无法证明引用边界的复杂 LR 回到通用 seed/grow。

### 3.2 静态能力分析、FIRST 契约与 cut 消除

编译期分析从绑定后的表达式类型和 `RULE` 生成的静态 Tag 提取能力，全部通过模板实例化缓存，不建立运行期文法
对象：

```cpp
StaticInfo<E> { first, nullable, effects, ... };  // first: 符号/字符类/EOF/未知；effects: cut/matcher/recovery/LR/未知叶子
OutputPlan<E, Ctx> { produces_node, kind, minimal }; // kind: none / leaf / rule / choice / repetition / shared_graph（取决于 expr_result_t<Ctx, E>）
```

`OutputPlan` 描述单条稀疏日志上的记录形态；识别与 fold 真正的共同契约是一组共享静态形状/能力判定
（`SeparatedListShape`、`RuleLoopPlan`、`SeparatedListPlan`、chain 形状、是否 `produces_node`/`has_action` 等）。
工程上必须保证：**fold 不能假设某种事件或 span 一定存在，除非识别侧据同一判定保证写入它**（3.4 的无事件规则
与 chain 起点教训即来源于此）。

**任意谓词的分类 trait**（additive，默认 `unknown`）：

```cpp
template<class F, class CharT, class = void>
struct predicate_class; // 特化提供 static constexpr bool contains(CharT)
```

`contains` 的契约是**原谓词接受集合的超集**：用于 FIRST/分派排除不可能分支是安全的，但**真正消费字符时必须
调用原谓词**（或提供独立的精确判定），不能拿超集 `contains` 直接当消费条件（否则超集接受 `'b'` 而谓词只接受
`'a'` 时，`+pred` 会错误吞掉 `'b'`）。yueshi 标注了 `name_start`、`name_cont`、`not_linebreak`、`body_char<Q>`；
未标注 lambda 一律回退 `unknown`。

**cut 作用域分两层消除**：

1. **tracked 路径的局部保守省略**：只展开有限层规则引用，当子树不含 cut/commit/attempt/未知 matcher，且不会
   通过无界 repetition 推进输入 floor 时，用 `if constexpr` 删除 alternation/predicate 的 cut 作用域建立与
   清理；repetition 自身及内部含无界循环的组合保留作用域，避免外层选择回退时 floor 已被推进。
2. **入口级 `CaptureCutFree`**（仅 sparse 入口）：复用与 `capture_reaches_lr` 相同的一次完整可达规则图遍历
   计算传递效应（纯模板特化实现，避免递归 lambda 在 Lua 规模文法上触发 `C1202`/模板深度超限），把递归回边
   视为不新增效应。证明无 cut/commit/attempt、无 recovery、无未知 matcher/叶子且非 LR 后，选择
   `CaptureCutFree`，连 repetition 作用域与 `iteration_matched()` floor 更新也一并编译移除。依据是 capture
   没有完成规则 memo 及相应 sweep，识别期只有 `Context::cut()` 会直接释放分页输入，因此 floor 不可观察。
   `tok` 内若含规则引用则保守回退；LR/tracked/未知能力入口保留 tracked 协议。

**FIRST 的三条硬规则**（均来自实际缺陷回归）：

- `plus`/`star`/`opt` 的 FIRST 结论对跳过分支**只增不减**：某类重复一旦变成 unknown，原本被跳过的分支重新
  进入规则求值（`static-first` 曾因此删掉 `+set` 的预检导致词法规则求值反增 18%）。
- 被穿过的 nullable 规则在真实路径上是零宽成功，补记期望时**不能把它当作失败规则记录规则名**；ordered
  choice 只补记到首个 nullable 分支为止。
- `capture_first_leaves` 这类计算链长的模板元函数必须用 `if constexpr` 立即调用 lambda（或等价手段）丢弃
  未选中分支，不能用普通 `?:`——`?:` 会实例化两个分支，使 `Seen` 环屏障和“非 nullable 序列头短路”失效，
  在带 `ws` 规则的递归文法（如 void JSON）进入 `recognize_capture` 时触发 MSVC `C2999` 实例化深度超限。
  相关编译期 `static_assert` 与 full/single、连续/分页差分测试在 `test/capture_deterministic_test.cpp`。

### 3.3 确定性分派、正规扫描与循环计划

所有分派由静态计划驱动，统一的选择结果是 `CaptureChoiceResult`（`CaptureChoicePlan` 编译期构建）：

| 枚举值 | 含义 | 执行行为 |
|---|---|---|
| `direct`（概念 Unique） | 只有一个分支可能匹配当前首符号 | 直接进入该分支；若该分支后续失败，仍继续处理原诊断尾部，不能直接把整个 alternation 判死。 |
| `group`（概念 Group） | 多个分支共享首符号 | 记录候选范围 `[first, last)`，保持文法原顺序执行，前一分支消费后失败仍尝试下一分支。 |
| `no_match` | 所有分支均被首符号排除 | 按原顺序对候选分支补记首位置期望（调用 `First::fail()`）后判该 alternation 失败。 |
| `generic`（概念 Generic） | 从第 `first` 个分支起无法静态判定 | 从该分支进入通用顺序试探路径。 |

后端按输入元素类型与分支形状选择：8 位字符长 FIRST 链（≥ `capture_first_table_leasts` = 12 个叶子，如
`token` 47 个、`ops` 33 个）构建 256 位位表；全字面量 alternation 走 literal trie；短链（如 ≤6 分支的
TokenID `stat`）留在比较链——比较链更短时常数更小，不为了“用了表”扩大表规模。宽字符或无法建紧凑表的类型
退回 `First::matches()` 链。共同语义约束：

- nullable、未知谓词、决定性终端之前的 cut/matcher、recovery 与左递归都是回退屏障；
- literal trie 每个节点是一行 256 项 `next` 表，走一步读一项；胜出者是路径上**文法顺序最靠前**的前缀匹配
  字面量，不做最长匹配（只有文法本身表达最长优先时才最长匹配）；
- trie 失败补记是一段直线代码：只走到胜出者下标、第一条不被保留的期望即停（避免按运行时 `index == I` 比较链
  查找字面量）；trie 命中的规则不计 `choice_*`；
- 在 D4a 通用 `ChoicePlan` 路径上仍调用 `capture_alt_success`，使记录、winner 和 fold 形状不变；
- ACT 绝不在分派、预检或试探期间执行。

在分派之外，已落地的结构化循环/扫描计划（形状条件见 `DESIGN.md` 4.3.3）：

1. **标量与类扫描循环**：连续输入上单叶子 void 的 `*`/`+` 编译为指针循环；`*(A… | S)` 当只有尾分支 `S`
   匹配循环体元素时（如短字符串 body），先扫过只有 `S` 匹配的元素段。它们消除单轮规则/序列开销，保留诊断。
2. **操作符优先级链循环**：单层 `operand >> *((ops) >> operand)` 与多层右/左优先级阶梯
   `operand >> -(ops >> self)` 从入口规则合成一个循环（yueshi 从 `or_exp` 起的十级阶梯只把 `or_exp` 作为规则
   求值一次，下面各级不开帧、不写中间规则/repetition 事件，由编译期 TokenID → 级别表判定操作符）。fold 按原
   层级递归调用各级 ACT，参数和顺序与原阶梯相同。跨层等价要求链上操作符两两不相交、操作数子图内无可达
   cut/`commit`/`attempt`；除构造重放证明外，由 3000 组随机 Token 序列对 tree 的差分（值、消费位置、
   full/single 诊断、每次 ACT 调用/span/参数个数）与全 corpus 指纹共同验证。一级链（如单独入口的 `mul_exp`）
   只是同一计划的单层特例。
3. **`SeparatedListPlan`（分隔列表循环）**：形状为 `x >> *(sep >> x)` 或 `x >> +(sep >> x)` 且 `sep` 为 void
   （不产生值）时，用 `SeparatedListShape` 驱动专用循环，识别与 fold 共用同一形状判定；只保留元素与次数，
   分隔符不写值。满足能力条件时在 cut-free sparse 路径上启用，否则回退通用 repetition。
4. **`RuleLoopPlan`（规则重复循环，`+token` 融合）**：`star`/`plus` 的循环体是单个 `bound_rule`（经
   `RuleLoopPlanFor` 判定）时，`capture_rule_loop` 直接复用共享的 cut-free 规则体与 `CaptureRulePlan`
   执行每一轮，省去每轮外层包装帧与重复计划查找，同时保留每个元素的语义事件与当前策略要求的诊断。
5. **`RegularScanPlan`（整体正规扫描）**：把多分支数字类规则体（如 `numeral`）编译成状态循环。多分支回溯
   在不同失败位置会产生不同的期望记录，full/single 若做整体状态扫描必须逐状态复现补记，因此首版**只在
   `diag_none`**、一字节连续输入、无 skipper、常量 void 规则体且 cut-free sparse 的边界启用；full/single
   保持通用诊断路径（`diag_none` 失败后会由前端第二遍重算恢复诊断）。
6. **静态 lexicon（语义转换优化）**：`name_token()` / `operator_token()` 的关键字与操作符映射从运行期
   `std::map` 查找改为长度优先的编译期比较表。它在 `name` 规则识别完成后的 fold/ACT 阶段做转换，不改变识别期
   分支与 token 顺序，单独归因测量（曾使 Token fold 5.30 → 4.26 ms）。

### 3.4 稀疏语义事件与游标 fold（D2）

稀疏事件日志替代“每个非 void 表达式一条记录”的父子图，只保留 fold 真正需要的事件，fold 用只前进游标顺序读取。

`SemanticEvent` 当前为 32 字节（MSVC x64），按 256 条分块分配：

```cpp
struct SemanticEvent {
    std::size_t source_start;
    std::size_t source_end;
    std::uint32_t kind;        // leaf / rule / choice / repetition
    std::uint32_t flags;       // 当前恒 0
    std::uint32_t subtree_end; // 该事件子树之后的下标（成功时补丁回填）
    std::uint32_t auxiliary;   // alternation 的 winner，或 repetition 的计数
};
```

各表达式的记录规则：

| 表达式 | 写入内容 |
|---|---|
| void 叶子、sequence、predicate、cut | 无事件 |
| 值叶子、matcher | 一条带源范围的事件 |
| 带 ACT 的规则 | 主体事件之前先写规则事件（header），成功时回填范围和 `subtree_end` |
| void body 且无 ACT 的默认值规则 | **无事件**（结果默认构造，无事可记；这是相对最初设计“最小规则事件”的有意简化） |
| 透明规则 | 直接转发主体的行为/事件，不包一层规则事件 |
| alternation | 胜出分支事件之前写 header，成功时回填 winner 与 `subtree_end` |
| repetition / optional | 各轮事件之前写 header，成功时回填计数（0 轮也有一条计数事件）与 `subtree_end` |

关键不变量与实现方式：

- **失败回滚**只需把日志大小退回 append mark，没有 sibling undo。普通回溯与 LR 的“种子子树共享”因此被隔离在
  两个执行路径中（sparse 不含可达 LR）。`recognize_capture` 复用同一 `run_capture` 只取 `.success`（不 fold、
  不执行 ACT），临时 capture 日志随函数返回释放；若要完全不写日志的“无存储识别”对照，`CaptureRecognitionContext`
  以 `store_captures = false` 在编译期关闭事件/记录写入（`yueshi_frontend_phases` 的 `*_norecord_*` 列即此机制），
  `parse_ast_capture` 则保留日志并 fold。
- **不是第二份执行器**：同一组 `capture_*` 模板函数按 `CaptureContext<Ctx, Sparse, Cut>` 用 `if constexpr`
  选择写链接记录还是写事件；FIRST、选择表、cut 作用域、诊断和公共前缀计划是同一份代码。
- **公共前缀计划与 header 顺序**：被多个分支共享的前缀只识别一次，而各分支事先不知道谁胜出，因此只有当共享
  前缀涉及的分支对“是否产生规则事件（是否有 ACT）”一致时，才在共享前缀之前写一条规则事件供胜出分支使用；
  不一致时回退到原顺序路径。前缀事件保留在日志中、失败只回滚后缀，胜出后前缀与后缀自然连续，不需要
  `prepend_child`。
- **`fold_event<E>` 游标 fold**：游标只前进并持有所在块。sequence 按静态子类型依次 fold 非 void 子项并构造
  原值/tuple；alternation 读 winner 直接实例化对应分支 fold；repetition 读 count、循环 fold 并一次
  `reserve(count)`（分隔列表直构路径另见 3.6）；optional 读 0/1 构造 `nullopt` 或值；透明规则直接 fold
  body；void 默认规则直接默认构造（不读事件）；ACT 规则先读规则事件 span、fold body、再以该 span 调用 ACT
  （post-order）；commit/attempt 透明转发；值叶子以 `EventLeaf{start, end}` 复用 `E::fold`。每个带主体事件
  fold 后断言游标到达 `subtree_end`（Debug 断言）。Release 下 `fold_events` 把规则 fold 调用放在函数最后
  一句，避免 MSVC `/O2` 内联只抛异常动作后报 C4702（`/WX` 下为错误）。

**三条容易踩坑的识别–fold 一致性约束**（均已修复并纳入回归测试）：

1. **无事件规则与 span**：void body 默认规则不写事件，fold（尤其 chain fold 的操作数）不能从
   `(*cursor).source_start` 推断其起点——游标可能指向后面的操作符甚至已到 `end`（越界），span 也会错位。
   chain fold 必须由父级/规则事件显式传入本层输入起点，右操作数传递操作符之后的位置，从而允许 base 是
   无事件默认值规则。
2. **`Abort` 不能被降级成普通失败**：自定义 void 叶子可返回 `aborted = true`。chain 或专用循环在两个
   操作数失败点都必须显式传播 `aborted`，且能力分析必须把未知自定义表达式视为可能 Abort 的屏障
   （未知能力的默认结果不能当成“保证不 Abort”）。
3. **计划契约一致性**：是否产生值、是否写事件、是否携带可靠 span、是否可能 Abort、是否允许无事件默认值
   操作数，必须由识别与 fold 共享的同一组编译期谓词决定；不能只靠 Debug 的 `subtree_end` 断言——游标下标
   合法但 span 取错事件时它发现不了。

### 3.5 分层诊断、轻量规则帧与 `diag_none` 重算（D1）

诊断分成三个显式能力级别，通过 `Context<CharT, UserData, Diag>` 模板参数在编译期分支，文法和公开
`parse`/`parse_ast` 入口签名不变：

- **`diag_full`**（当前库默认）：保留完整期望集合、集合表与集合 GC；`expected()`/`take_error()` 返回完整
  `ExpectedSet`。`VerboseContext` 显式对应完整诊断。
- **`diag_single`**：最远位置只保留求值与合并顺序中的第一个期望（较远替换、较早忽略），`expected()` 形状
  不变但至多一项，首项不保证等于 full 排序集合首项。`record_failure_lazy` 先判断是否会保留再决定是否构造
  动态文本；自定义文本仍由 Context 稳定持有并在 memo 清扫时回收（`expectation_set_count()` 在 single 下为 0）。
  **但 single 不能删除通用 tree 路径的诊断摘要传输**：`error_test.cpp` 的 quiet+memo 用例先在 `!e` 中静默
  求值、再在非 quiet 环境命中同一 memo 时仍须得到期望，跨公开入口 memo 重用也要求重报；因此只要存在 memo /
  quiet / LR 回放，`working`/`history`、quiet 屏障和 LR 发布协议就必须保留一个摘要。想在捕获路径进一步减负，
  必须走显式 `diag_none`。
- **`diag_none`**：不承诺 `expected()`/`take_error()` 内容的独立能力级别（不能与 single 混为一谈）。
  capture 的 `record_failure`、FIRST 跳过后的 `First::fail`、lazy producer、quiet 切换和摘要
  merge/absorb/replay 全部通过类型策略编译移除；cut、位置回溯、matcher 和识别控制流完全不变。

**规则帧与实体初始化**与诊断级别配套：

- 非 LR、cut-free 的 full/single capture 规则使用轻量 `DiagnosticFrame`（只保存一份 working 摘要和 quiet
  状态，走独立诊断链接，不压 LR 栈、不合并 working/history）；诊断 GC 同时覆盖轻量帧和 LR history。
  `diag_none` 下的普通 bare 规则连 `DiagnosticFrame` 也不建；tracked/LR 规则保留完整 `LRFrame`。
- 常量且无 recovery 的规则体、`RuleEntity` 与规则计划放在命名空间作用域 `inline const` 实体中（共用
  `constexpr_rule_body_v` 常量探测），消除每次规则求值时的局部 `static` 动态初始化守卫；动态 body 和带
  recovery 参数的实体保留函数局部按需初始化及其 parse-time 异常语义。capture 的通用、循环、因式分解与回退
  路径统一走 `capture_body()`。

**yueshi 的失败重算契约**（用于 yueshi 的 capture `lex` 与 `frontend-ast`）：

1. 第一遍用 `diag_none` 识别：识别失败立即停止进入第二遍；识别成功则按原时点 fold Token/AST 并检查是否
   消费到 EOS。
2. 若识别失败或未消费到 EOS，用 **fresh Context 和请求的 Diag**（`diag_full` 或 `diag_single`）做第二遍
   **纯识别**恢复诊断。第二遍不 fold、不执行 ACT。
3. 第一遍 fold 中抛出的 `EscapeError` 或其他动作异常直接走正常异常路径，不触发重算；因此动作副作用和动作
   异常始终最多执行一次。重算得到的错误位置与消费位置和一遍路径一致，full 恢复完整期望集合、single 恢复
   单项期望；recovery 诊断不经过这条路径。

普通库入口**不自动重试**，因为用户 matcher/predicate 可能有调用次数或副作用约束；yueshi 显式采用它是因为
其词法/语法 matcher 与谓词只读可重放。`recognize_capture` 作为公开库级纯识别入口单独提供，不隐式做第二遍。

### 3.6 文本所有权、Token/AST 布局与语义构造

**D3：统一 TokenStream 与 AstDocument 的文本所有权**，消除了 `Name → 字段/参数/局部变量` 的二次 `std::string`
复制，同时保证源码视图生命周期完整：

```text
TokenStream { source, tokens, decoded_text_arena }      // 拥有源码与解码 arena
StreamToken { id, source_span, 数值/TextRef }            // 24 B，可平凡拷贝
AstDocument { text_owner (共享 TextStore), 按类型分块 arena payload, root }
AstText / TextRef                                       // 16 B 视图 (offset, length) / StringId
```

- 名字、无转义字符串和长括号字符串直接零拷贝引用源码；只有需要解码转义的内容写入连续 arena。AST 的文本字段
  是视图，不再各自持有 `std::string`；瞬态 `Name` 等负载在 fold 中移动消费进字段、参数或局部变量。
- `tokenize_stream()` 返回拥有源码的 `TokenStream`；旧 `tokenize()` 与 `Parser(vector<Token>)` 保留为物化
  兼容适配层（物化 `Token` 为 40 B，15 字节内文本内联以避免短名字堆分配）。`parse`/`compile_source` 返回拥有
  型 `AstDocument`，共享持有 `TextStore`；yueshi 运行时 closure 与活动 frame 通过共享 `ChunkOwner` 持有文档
  所有权，最后一个 closure 被 GC 后释放（生命周期细节见 `DESIGN.md`）。
- `AstNode` 直接保存 pointer variant（16 B），大 alternative 负载进入按类型分块的 arena 存储，不再有独立
  `AstSlot` 或逐节点 `Box` 堆分配。列表和 `FuncBody`/`FuncName`/`LocalDecl`/`FieldEntry` 等辅助 carrier 作为
  fold 值直接移动。早期 `Boxed<T>` 只用于 >72 B alternative 的 80 B `AstNode` 方案已被 16 B arena `AstNode`
  取代。
- 为什么不强行推 pull-streaming Token：PEG 回溯、LR 和 fold 都会重读输入，pull 流仍需可回放缓冲区；先把
  一次扫描产出的 Token 做紧凑并与源码共享所有权，比先改流式接口更直接。

**列表与 fold 构造（已落地的部分与证据边界）**：

- **直接分隔列表 fold（`x >> *(sep >> x)` / `+(sep >> x)`）**：ACT 支持两种签名——旧 `(first, rest)` 或单个
  `std::vector<T>` 包含全部元素。**两种都可调用时旧签名优先**，因此已有用户动作完全不受影响。单容器直构路径
  先把首元素放局部变量，读到 repetition count 后一次 `reserve(count + 1)`，移动首元素并依次追加，不创建
  rest vector、不做头部插入。yueshi 的 `explist`、`namelist` 使用该形式（`fieldlist` 因额外尾分隔符保留旧
  形式）。tree 与 capture fold 均支持两种签名。
- **复用语义容器形成最终字段**：fold 得到 `std::vector` 后，动作可直接把它 move 进 AST 字段或原地过滤——
  yueshi 的 `block` 直接移入 `stats` 并原地 compact；函数参数、if 分支、for 名称、局部声明、函数名与赋值目标
  按已知数量 `reserve`；operator chain fold 直接以局部 `first`/`rest` 调用 ACT，省掉传给 `std::apply` 的
  临时二元 tuple。
- **窄域静态 ACT continuation（capture 专用）**：普通 sequence（含 `SeparatedListFold`）的多值 ACT 逐项
  fold、把值留在当前栈帧、从左到右求值后直接调用 ACT，不先物化参数 tuple；move-only 值只移动一次，保持
  post-order 与异常析构顺序。其他 tuple、tree fold 和 chain 未铺开——实测它只让 `ast_event_fold` 降约 2.5%，
  端到端 corpus 为 0.0%，说明 tuple 物化只占 fold 的小部分。
- **明确不做/暂缓的列表方案**（由实测数据否决）：corpus 列表元素为 754,743 B、容量 766,567 B，未用容量仅
  11,824 B（约 1.5%），`list-dense` 未用容量已为 0；因此不引入 `peg::List`/`AstList`/builder/arena-list
  迁移，也不扩张全类型 tuple continuation 模板。operator chain 的 `Rest` 预留也暂缓，直到有证据表明 vector
  扩容成本高于新增层级计数或预扫描的成本。

### 3.7 直接语义归约实验入口（direct S0–S4 实施与门槛结论）

执行计划和逐阶段数据见 [DIRECT_SEMANTICS.md](DIRECT_SEMANTICS.md) 第 17 节。直接路径不建 `TreeNode`、
`CaptureRecord` 或 `SemanticEvent`：识别过程中子规则局部成功即执行 ACT，把类型化值沿 C++ 调用栈交给父 ACT，
根成功时产物已生成。公开入口为 `grammar::parse_direct`（`optional<R>`）和 `grammar::recognize_direct`（`bool`，
全图 `Drop`，从不调用 ACT），文法仍写原有 `RULE`/`ACT`/`PEG_START`。

- **静态 `Build/Drop` 需求与共享计划**：`parse_direct` 从根 `Build` 构造值，`recognize_direct` 从根 `Drop` 只识别；
  sequence 对产生非 void 参数的子项 `Build`、其余 `Drop`，predicate 内部强制 `Drop`。复用 `StaticInfo`、
  `CaptureChoicePlan`、`CaptureRulePlan` 的 body/choice 表、literal trie、`SeparatedList`/`RuleLoop`/`RegularScan`
  形状、公共前缀 `prefix_probe` 和多层 operator chain。`TrackCut` 按 `capture_cut_free_v` 选择零 cut 作用域或
  `LRFrame` 跟踪协议；支持连续/分页输入和 full/single 诊断。
- **与 capture 不同的显式 ACT 契约**：局部成功的 ACT 在随后被回溯的分支上已经执行过，其局部返回值由 RAII 析构；
  ACT 异常立即终止解析并展开（不做延迟异常日志）；外部副作用需自行构造器化，或放在 `parse_direct` 返回成功之后。
  能力边界显式拒绝（非 LR、无 skipper、无 recovery、无未 opt-in 自定义叶子，入口检查拒绝活动 `ConsumingFold`），
  不会静默回退到另一种 ACT 契约。自定义叶子可用 `direct_custom_leaf<E>` trait 显式 opt-in。
- **S1 物理 ABI 结论**：`DirectResult<T>`（`optional<T>`）在 MSVC 探针上快于 out-slot（三次中位比后者快约 31%，out-slot 慢约 45%）和栈闭包函数指针
  continuation（慢约 51%）；嵌套泛型 lambda continuation 原型触发 MSVC 模板/内联爆炸（>6 分钟、4.5 GB 编译内存），
  不采用。
- **S3 通用门结论（`capture diag_none` 对 `direct` 同二进制 8 轮 AB/BA × 20）**：
  - 最强场景是**有值文法的纯识别 Drop**：`TypedArith` 的 `recognize_direct` 相对 `recognize_capture`（后者仍写稀疏
    事件但不 fold）在成功识别为 **0.192x**、尾部失败为 **0.185x**（约 5.2x/5.4x），实时识别内存峰值从 2.44 MB 降到
    22,976 B（Context 自身基线，-99.1%）。
  - 长标量 Build（`+tok` 字符列表）时间约 **0.19x**，`memo-revisit` Drop 约 **0.83x**；小值 `typed-arith` AST Build
    **0.893x**（1.751 ms 对 1.960 ms）且 AST/事件实时高水位大幅降低（-93.2%，2.50 MB → 169 KB，累计分配 -83.6%）。
  - 无 count 自然扩容曾让列表 `vector` 产生额外分配与 retained 容量浪费；`+tok` 改为先精确计数再 reserve、成功列表
    重排到精确容量（separated `rest` 预留 `size+1` 给首部插入）后，列表 allocation calls 与 capture 持平（828 对 830），
    累计分配约 -59%，实时峰值约 -72%，retained 与 capture 完全一致；列表时间仍略慢（约 1.18x–1.19x）。
- **S4 AST undo 门槛决定（停止 Lua 全图 direct AST 默认化）**：通用 `SemanticTransaction<Backend>`、8 字节 `UndoOp`
  全局逆序日志和 `AstDocument` 的 `AstUndoBackend`（块级分配/析构分离、文本 offset 回滚、编译期 `make_ast` tracked 分支）
  已实现并通过回滚/地址稳定/异常安全/零分配 rewind 测试。但在含 750 个投机节点被丢弃的 AST 负载上，真回滚节点数与
  retained 虽与 capture 完全一致、实时峰值内存还低约 65%，direct undo 时间却是 capture 事件+fold 的约 **1.61x**；
  关键是**不写日志也不回滚的单调原型本身就已约 1.51x**。这说明慢因是最终路径确定前的投机 AST/vector 构造，不是 undo
  日志字节，压缩日志无法挽救。因此按门槛停止推进 Lua 默认 parser/lexer direct AST 替换，也不执行 `parse` 改名或
  Tree/Event/CaptureRecord/fold 删除（bytecode backend 仍依赖 `fold_semantic_rule` 事件游标）。
- **诊断重算对照决定**：LuaParser 的 full/single 诊断在测试样例上 `recognize_direct` 与 `recognize_capture` 完全一致，
  但 `diag_full` 大前缀失败重算上 direct 仍慢约 1.5x（重复 FIRST 预检补齐后），所以 yueshi 现有失败诊断回退保留
  `recognize_capture`，不为统一而切换变慢的路径。

## 4. Benchmark、内存与正确性验收

详细命令、参数和 TSV 列定义分别维护在 [FRONTEND_BASELINE.md](FRONTEND_BASELINE-pre-R3.md) 与
[BASELINE.md](BASELINE-pre-R3.md)，本节只规定不可违背的协议原则，避免三份文档重复维护同一细节。

### 4.1 测量协议摘要

- **quick 与正式严格分离**：`--quick`（两个前端 bench、`peglib_bench`/`peglib_bench_single`）一律强制
  **1 次 warmup（计时外）+ 1 次计时迭代**，覆盖 `--iterations` 的任何参数顺序；计时外的指纹/prepare 检查
  照跑。`frontend_pinned.ps1 -Quick` 与 `generic_pinned.ps1 -Quick` 为 1 轮 1 迭代，保留固定核、High 优先级
  和全部指纹/输出门，跳过 settle 等待、phases、stats、memory 和漂移重测。quick 只证明能跑且输出对，**绝不
  用来判断收益或回退**。
- **正式自对照 A/B**：固定核 0、High 优先级、交流供电、防待机；8 轮平衡 AB/BA × 每行 20 次计时迭代，同时跑
  同二进制（或同 executor）自对照；burst 前后括号校准连续两次在 5% 内才开始，括号漂移超 5% 自动重测（最多
  3 次仍超则失败退出）。差异处于自对照范围内记“未证实”。新旧二进制必须来自独立构建且源码状态有明确记录
  （commit 或显式标注未提交改动）；正式计时期间不编译、不跑其他重负载，基线二进制提前复制到独立目录。
- **跨轮纪律**：不同轮次、机器、编译器、编译选项或电源状态的绝对时间不拼接；比值只在同一轮交替内计算。
  尤其禁止把内部 A/B 的 yueshi 中位时间除以另一轮的官方时间得出“官方比值”。官方 micro 只逐负载报告 6 个适用
  负载，绝不合成官方 micro 总分。微秒级负载（如 `error-lex` 官方 ~7 µs）只报量级或加大内层 batch 再比。
- **直接语义对照（`peglib_bench_none`）**：`peglib_bench_none.exe` 固定 `Context<..., diag_none>`，提供
  capture none 行与 `direct` 行；`--executor capture` 与 `--executor direct` 分别选择单侧，`--executor all` 同时输出。
  配对方使用相同 `pair` 名并检查 `semantic_digest` 一致（`mode` 以 `capture-.../diag_none` 与 `direct-.../diag_none` 区分），
  TSV 在原有列后追加 `consumed` 和 `counters`。正式配对用 `generic_pinned.ps1 -Kind direct -Policy none`，比较器自动
  使用 `--executor capture` 对 `--executor direct` 做同二进制 AB/BA 和两侧自对照。默认 full/single 的 `peglib_bench`
  仅在显式 `--executor direct` 时输出 direct 行，避免改变历史提交间 A/B 的行键集合。
- **通用 PEG 的四个观察面**：`peglib_bench`（`diag_full`）与 `peglib_bench_single`（`diag_single`）包含
  保持旧名与旧计时体的 `legacy` 9 行（含 `json end failure` 计时体内 `take_error()` 和 `memo_limit(0)` 的
  `diag positional text`），以及四个 tree/capture 配对套件：
  - `json`：void JSON 的 wide、deep、unclosed（缺末尾 `]`）、mid-failure（中段 `{"k":tru}`）识别，验证
    tree `parse` 与 capture `recognize_capture` 的 `semantic_digest` 一致；
  - `ast`：非 LR `TypedArith`（`long long` 值、ACT、`lexeme`、choice、repetition、优先级）的 tree
    `parse_ast` 对 sparse `parse_ast_capture`（含尾部 `+` 失败行），验证 fold 值与位置一致、capture
    `node_count()==0`；
  - `lr`：`CaptureExprLR`（`lr-span`）和 `LrArith` 求和（`lr-sum`）两条左递归对，覆盖 `Span` 链接图 fold 与
    数值 fold；
  - `memo`：`memo-revisit` 专门放大同位置重复请求 `item`（16 个失败后缀分支 + 1 个 bare `item`），用
    `matcher_calls` 暴露 tree memo 命中与 capture 重算的真实工作量，同时看时间与分配（不能只看存活 `memo` 列）。
  通用 `semantic_digest` 在计时外 canonical pass 计算；每次运行内建同 `pair` 指纹一致和 `ok=1` 校验，失败退出码非零。
  `generic_pinned.ps1 -Iterations 0` 表示不传 `--iterations`、保留行内置的 100/300/1500 次内层迭代（测 legacy
  `reused entry` 时必须用它）。

### 4.2 独立内存与计数测量

计时目标绝不定义 `PEGLIB_CAPTURE_STATS` 或分配插桩宏。所有内存数字在独立进程中采集，且区分四种不同口径：

| 口径 | 含义与陷阱 |
|---|---|
| `allocated_bytes` / `allocations` | 单次解析期间累计请求字节与 `new` 调用次数（含临时对象；重分配重复计入）。累计分配大幅下降**不代表**峰值或 retained 同比例下降。 |
| `live_peak_bytes` | 解析期间同时存活的最大请求字节（实时高水位）。capture 日志/事件峰值发生在这里，函数返回后内部日志即释放。套件汇总时取各文件最大值之和的替代口径是“最大单文件高水位”，不把所有文件 AST 同时驻留。 |
| `retained_bytes` | 解析返回后结果仍持有的字节，采样时点必须写明：通用 capture 驱动在 `ctx` 仍在作用域时采样，故包含 Context 保留的诊断/期望缓冲、不含已释放的 capture 日志，且标量 AST（`long long`/`Span`）本身无堆负载；前端 `AstDocument` 包含自有源码与共享文本；官方是 `lua_close` 前 live 的 `lua_State`+Proto。三者所有权不同，**不判等、不算比值**。作用域退出后驱动断言 `live_bytes == 0`，验证无泄漏/逃逸。 |
| 进程峰值 WS / Private | 只从未插桩（未替换 `operator new`、无统计宏）的 `rss` 进程用 `GetProcessMemoryInfo` 读取，包含启动、源码加载与 warmup，避免分配头插桩污染进程峰值。通用驱动会交叉核对插桩与未插桩两边的 `bytes/nodes/memo/matcher_calls/ok` 一致。 |

工具分工：`peglib_bench_memory`/`peglib_bench_rss` + `generic_memory.ps1`（通用基础 case 及新增 direct none 对照、
  列表与 typed 纯识别 case，每 case 独立进程，用 `--list` 枚举）、
`yueshi_frontend_memory`/`yueshi_frontend_rss` + `frontend_memory.ps1`（前端每文件独立进程，支持 `-Capture`
`-DiagSingle` 和直接 `--ownership` 容量分解）、官方 `yueshi_official_memory`/`_rss`（自定义 `lua_Alloc`）、
`peglib_capture_stats --capture-stats`（非 LR sparse 与 LR 各入口的帧、事件/记录分类、LR 尝试/增长/seed 命中与
日志存储计数）、`yueshi_frontend_phases` 与 `yueshi_frontend_stats`（阶段分解与规则/事件计数）。S1/S4 专用原型：
`peglib_direct_abi_bench`（三种结果 ABI 时间与移动/析构/MAP 函数尺寸）、`peglib_transaction_bench`（AST 单调原型/undo/capture
同轮轮转交错计时）和 `peglib_transaction_memory`（AST 三模式的分配、实时峰值与 retained）。
`memory_usage()` 已拆分列表元素大小、容量、未用容量、列表数和块数，避免把 `vector` 内嵌头重复算作分配块开销。

### 4.3 正确性与保留门槛

每个保留改动必须同时满足：

- MSVC Release `ALL_BUILD`（前端相关编译单元串行 `-m:1`，避免 16 GB 内存不足）与完整 CTest 通过；无新增警告
  （`/WX`）。
- tree、capture、capture+`diag_single` 的 Token/AST 语义指纹与消费位置一致；同策略的诊断指纹一致，跨策略只要求
  错误负载都报错且位置一致。覆盖重叠前缀、nullable、未知谓词（含超集分类 trait）、cut/Abort（含自定义叶子
  Abort）、matcher 回退、动作异常与 `EscapeError`、move-only 值、LR 回退与跨入口诊断、连续/分页输入、环状 FIRST
  模板深度回归。
- 默认路径与 capture 的动作只在最终接受路径执行（或按显式 pure 契约执行）；`diag_none` 重算路径下动作与动作异常
  最多一次；完整诊断的既有 memo/quiet/LR 回放不被破坏。实验 `parse_direct` 单独按其 opt-in 契约测试局部成功执行、
  回溯分支局部值析构和立即异常，不与“动作只跑一次”断言混测。
- 时间和内存同时报告：若某改动用 full 成本换 single 收益、或用错误路径/内存换成功吞吐，必须同时给出两组同轮
  数据并写明适用边界，不只挑有利的一组。计数下降本身不构成保留理由。

## 5. 后续优化方向

按“先做有通用证据支撑的收益，再投入高模板/ABI 成本改动”的顺序排列。除 5.1 已写明设计来源的候选外，每项
都需先用本文第 4 节的同轮协议证明超过自对照的收益。

### 5.1 紧凑事件与即时语义值（设计候选，未实施；详见 `EAGER_SEMANTICS.md`）

benchmark 前置条件（官方同轮工程参照 + 同指纹自身 AB/BA + 通用四套件 + phases/stats）已建立，后续按以下顺序
小步验证；每一步若 corpus 收益不超同二进制自对照即停止，不继续叠加复杂度：

1. **把剩余 fold 成本拆清楚**：用 phases 和独立分配采样把当前 ~10 ms 的 `ast_event_fold` 拆成事件游标遍历、
   值移动构造、ACT 本体逻辑与 arena 分配四部分，避免再凭 tuple 大小猜测 fold 瓶颈。
2. **16 字节热事件**：Release fold 中事件的 `kind` 由静态表达式类型决定、`flags` 当前恒为 0；研究把两个
   `size_t` 源位置压为 checked `uint32_t` 偏移，并在热日志中省掉 `kind`/`flags`，保留 `subtree_end` 与
   `auxiliary`/chain 所需字段。Debug 与 `CaptureStats` 用 sidecar 或独立插桩布局；输入达到/超过 4 GiB（偏移
   超出 `uint32_t`）时回退 64 位事件布局。按当前保留事件量，仅有效载荷写入估算可减少约 5.7 MB（parser 约
   3.43 MB、lexer 约 2.24 MB）的累计写入；容量、实时高水位和累计分配须独立实测，**不影响 AST retained，
   也不预先承诺端到端提速**。若仅是内存收益且时间无损，按内存优化单独验收。
3. **即时语义值（仅对显式 pure BUILD 开放）**：只有文法作者显式标记为纯构造的语义动作才在识别期构造值，
   配套**输出事务**（分支回滚时逆序撤销已构造的对象/arena 分配）与**分支延迟异常**（试探分支的异常不立即
   抛出到外层，仅在成为胜出路径时按 post-order 交付）。公共前缀 P 在 suffix 试探期间保持不消费给 ACT，
   胜出后才 move 给 ACT；operator chain 携带各层 first/rest。
   - 首版能力边界：非 LR、cut-free、只读连续输入、`diag_none`、入口全图规则都满足 pure/形状要求；full/single
     沿用现有 capture 或失败重算，普通 ACT 的“回溯分支不执行”契约保持不变。
   - 明确不做：`std::any`、运行时动态 value arena、第二套 FIRST/文法判定、eager/event 混合边界、LR/skipper/
     recovery/ConsumingFold。
   - 验收路径：小型文法差分（回溯分支 0 次外部可见副作用、异常延迟与 post-order 顺序、move-only 单次移动、
     事务回滚后无泄漏 `live_bytes` 归零）→ 显式 `ParserMode::eager` 实验入口 → 同轮固定核 A/B 看 corpus
     端到端是否有超噪声收益；没有就停。
4. **`AstArena` 分配快路径独立对照**：把当前类型化 arena 的 `vector<vector<T>>` 块选择与内层 `emplace`
   改为原始 slab 指针推进（或双缓冲块索引）做独立 A/B。它作用于真实 ACT 分配工作，也可为即时语义值提供
   逆序撤销支持；必须与即时值融合**分开计时**，避免把 arena 收益误记到语义融合头上。
5. **即时 lexer**：仅当 parser 即时值路线被证明有效后，把 `+token` 在 `RuleLoopPlan` 基础上直接形成 Token
   vector（不经中间事件再 fold），`TextStore` 分配纳入输出事务，`EscapeError` 走分支延迟异常，独立验收词法
   时间与内存。

### 5.2 通用 PEG 执行与能力边界候选

本轮通用基准表明：非 LR 识别和 AST 路径上 capture 已是 tree 的 1/20～1/8 时间，而 LR 链接图（0.27x–0.32x）和
高重算负载的 memo 权衡仍有结构性空间。以下方向优先服务**通用 PEG 用户**，不做 Lua 特判：

- **降低 tree memo 命中的常数成本，并研究 capture 的选择性 memo**：`memo-revisit` 说明 tree 一次 memo 命中的
  成本（哈希查找 + `RuleEntity` 帧/摘要合并 + 节点处理）比 capture 重算十几次轻量 matcher 还高。两条独立路线：
  (a) tree 侧精简 memo 项与命中路径上的规则帧/摘要合并（保持快照发布和 quiet/LR 契约）；(b) capture 侧只对
  **静态或计数证明存在高代价重复重算**的规则启用选择性 memo——先统计每规则首次求值、有效命中、重算子树大小、
  条目存活时间，再按收益阈值开启，而不是回到全规则 packrat。任何无 memo 回退都必须承认一般 PEG 的指数最坏
  情况，文档和 benchmark 同时报告 `matcher_calls`、时间与 `live_peak_bytes`。
- **LR 入口的局部稀疏输出（`GraphRef` 或混合边界）**：当前一旦入口可达左递归，整条解析退回完整链接记录图
  （`lr-sum` 约 3 万条 `CaptureRecord`、非 sparse 帧；`lr-span` 相近），而非 LR 部分其实根本不需要链接图。
  可研究让 LR 头保留最小 seed/attempt 状态图，非 LR 子树以事件段引用（`GraphRef`）挂在 LR 记录上，fold 在
  LR 边界与事件游标间按静态类型衔接。前置条件是先做清晰的内存所有权与回滚契约（活动 seed 引用的子树不能被
  外层 append-mark 回滚释放），并用通用 `lr` 套件验证时间、分配次数和 `live_peak_bytes` 同时改善；若适配层
  开销吃掉收益即停。
- **捕获能力边界的按需扩展**：capture 目前不支持 skipper（编译期拒绝）与 recovery（运行期抛错），复杂自定义
  matcher/消费式输入也有各自回退。是否支持其中某项由通用 benchmark 上的需求与收益驱动：扩展时必须逐项验证
  skipper 与 `lexeme` 双实体、恢复诊断树、cut/floor 分页释放和错误期望回放，不能为跑通 benchmark 静默绕过。
  公开 `parse_tree()` 仍走 tree 路径；若未来提供从 capture 物化公开树的入口，也应作为独立显式 API。
- **诊断重算 Context 的延迟分配**：D1 第二遍 fresh Context 固定带来约 22,936 B、8 次分配（single 下测得），
  对开头就失败的短输入占比高。研究把 Context 内期望集合/arena/诊断栈缓冲改为首次需要时再分配，在不增加成功
  路径热循环分支的前提下降低短错误负载重算成本；单独验收 `error-syntax`、`error-lex` 和内存。
- **默认值迁移（长期独立决策）**：`diag_full` 和 tree 当前是公开默认，保证既有用户对诊断与节点树的预期。
  只有当 capture 的 skipper/recovery/公开树物化/诊断契约覆盖充分、且在通用套件与真实文法上稳定占优后，才单独
  评估把新代码的推荐默认改为 capture 或 single；默认切换必须附带完整迁移说明和双模式回归。

### 5.3 文法编译（AOT）与 SIMD 的位置

这两个思路（把文法编译成二进制/专用代码、SIMD 扫描）不是当前阶段的独立银弹，但可以在执行模型与静态计划稳定后
作为**已验证计划的展开后端**引入：

- **AOT / 文法专用代码生成**：当前文法本身就是 C++ 模板类型，“把模板换成生成的普通 C++”若只是复刻同样的递归
  下降与回退分支，并不会自动消除 capture、诊断、回溯或分配，反而可能增加代码体积。有价值的 AOT 路径是：
  ```text
  现有 C++ 文法类型
    → Clang 工具提取绑定后的表达式树与静态计划（FIRST/ChoicePlan、trie、各循环/扫描计划、OutputPlan/fold 计划）
    → 生成直接展开这些专用计划的 C++（扁平控制流、静态表、无每规则模板递归与通用回退分支、跨规则内联）
    → 普通 C++ 编译器编译为静态库/动态库（二进制交付形态）
  ```
  它能同时针对两个已观测痛点：(1) 前端大语法单元的 MSVC 模板实例化开销（编译峰值 ~8.9 GB、单 TU 十几秒、
  16 GB 机器必须 `-m:1`，以及 `C1202`/深度上限）；(2) 通用递归下降与未完全消除的规则调用包装成本。
  前置条件：先用现有静态计划在编译期已展开的切片证明其时间收益，再对比“生成专用 C++”相对模板版本的增量收益；
  同时把生成代码与解释式模板执行跑同一套 tree/capture/full/single 指纹与随机差分。生成字节码交给解释器执行
  的“文法虚拟机”只在编译成本成为硬约束时再评估——解释循环的间接分派开销通常会吃掉解析收益。
- **SIMD**：只适用于 profile 证明占据显著时间的**字符类扫描循环**（标识符字符类、数字、空白、字符串引号/转义、
  长括号扫描），通过位掩码定位下一个不匹配字节并保留标量回退；必须验证尾块、跨页/缓冲区末端安全和非 ASCII
  字节分类（例如 Lua 标识符的 ASCII 快速路径与非 ASCII 回退）。任意 `pred(lambda)` 的字符类无法自动推导，需经
  `predicate_class` 扩展或专门的 SIMD 字符类标注提供分类位集，未标注谓词保持标量。
  **当前优先级判断**：yueshi 在 `diag_none` 下的整个词法识别已只有 ~3.9 ms（corpus 总计，占 `frontend-ast`
  30.9 ms 的一成多），SIMD 即便再砍掉一半扫描也只省约 2 ms；因此在当前 corpus 上，SIMD 的预期收益小于 parser
  执行与 AST fold（合计二十多 ms）主线。它更适合在标量扫描循环已确认占大头的更大语料或通用密集词法基准上先做
  垂直切片验证，而不是现在直接投入。

### 5.4 当前明确不做的方向

- 不通过改写 `RULE`/`ACT` 文法（内联 trivia、手工左因子化、改优先级结构、加 `discard`/cut 等）获取主线收益；
- 不自建第二套“同 AST 手写 Lua Parser”作为基线，也不把 bytecode codegen/VM 时间混入解析速率比值；
- 不在普通 ACT 上默认假定 pure 而提前执行动作；
- 不在缺乏容量浪费证据时引入新的列表容器类型或 builder 层；
- 不为提高 FIRST 分派覆盖率而扩大短比较链的表规模或破坏诊断补记顺序。

## 6. 保留的实验结论与教训

各阶段完整逐轮数据已归档在 git 历史（2026-12-12 至 12-22 的前端逐实验记录）与 `CHANGELOG.md` 中，当前正式
基线表在 `FRONTEND_BASELINE.md` 和 `BASELINE.md`。下表只保留演进主线（**每行来自各自的对照轮次，不能相乘**）：

| 阶段（各自轮次口径） | 关键变化 | 观测到的核心效果 |
|---|---|---|
| 初版 capture（2026-12-14） | parser 改走 capture 记录与 fold | corpus parse 591.7 → 442.3 ms，TreeNode 2.14M → 0；但当时 corpus `full` 对官方仍约 97.6x（832 ms vs 8.5 ms），日志累计分配高达 934.9 MB。 |
| 左边缘计划 + capture 词法（12-15） | 非左递归规则跳过活动链与 seed/grow，lexer 进入 capture | 活动链访问 63.57M → 0；独立基线对照 `full` 815.9 → 435.8 ms（-46.6%）。累计分配降到 153.7 MB，但 AST retained 12.2 MB 与进程峰值几乎没动。 |
| FIRST/公共前缀 + AST 布局（12-15） | FIRST 跳过与共享前缀、选择性间接存储后过渡到 arena | parser 规则求值 2.39M → 593k，rewinds 再经后缀 FIRST 降 82.8%；`full` 先后降至 ~302 ms、~255 ms；AST retained 降到 ~7 MB。 |
| D3 统一文本所有权与 arena AST（12-16） | `TokenStream`/`StreamToken`、`AstDocument`/`TextStore`/16 B `AstNode` | 相对 `7b1cefb` `full` 242.7 → 219.5 ms；full 分配调用 -43.6%（232,416 → 131,176），full retained 7.01 → 5.25 MB（-25.2%）；同期官方比值约 26.3x。 |
| D4a 共用静态分派（12-20） | `StaticInfo`、谓词分类 trait、`ChoicePlan` 接入 token/ops/stat | 纯引擎改动使 corpus `full` -12.5%（lex -20.3%），词法规则求值 -47.3%、rewind -93%；parser `stat` 因多分支共享首符号持平，按预定门槛转向 D2。 |
| `diag_single` 全阶段测量（12-19） | single 覆盖 lex/full/错误路径并加校准门控 | 同二进制 full→single corpus lex -69.8%、`full` 212.5 → 116.3 ms；揭示当时词法 capture 时间的 74.7% 是完整期望集合成本。 |
| D2 稀疏事件（12-19） | 非 LR 可达规则写 `SemanticEvent`，游标 fold | parser 输出 12.89 → 8.98 条/Token；同二进制 parse 识别 -34.6%、AST fold -47.1%；8 轮 single `full` 105.8 → 73.8 ms（首次破 100 ms），full 累计分配 -35.6%、实时高水位 -38.0%。 |
| D4b 确定性循环/扫描与静态 lexicon（12-20..21） | literal trie、FIRST 位表、标量扫描、十级操作符链循环、关键字/操作符静态表；后续补直线补记 | 三步链累计 single corpus lex -22.0%、parse -25.1%、`full` 72.7 → 55.3 ms（-23.9%）；parser 事件 958,143 → 428,649（4.02/Token），parse 分配 -44.3%。 |
| cut-free + 常量实体 + 轻量帧（12-22） | `CaptureCutFree`、命名空间 `inline const` body/entity、`DiagnosticFrame` | 三步各自相对前驱使 single corpus `full` 分别 -7.6%（56.99 → 52.68 ms）、-5.8%（64.70 → 60.92 ms）、-9.2%（62.41 → 56.64 ms），指纹与单测全过。 |
| D1 `diag_none` + 失败重算（12-22） | 成功无诊断单遍、失败 fresh Context 纯识别重算 | single corpus `full` 57.26 → 32.54 ms（-43.2%），full 策略 161.5 → 32.36 ms（-80.0%）；短小 `error-lex` 因重算变慢（时间/延迟取舍）。 |
| 静态循环扩展（12-22） | `SeparatedListPlan` → `RuleLoopPlan` → `RegularScanPlan`（none 限定） | single corpus lex -5.3%、`full` 30.68 → 29.89 ms（-2.6%），`numeral-dense` -8.8%；分隔列表时间持平但消除了确定的临时列表分配。 |
| 列表直构与容器复用（12-22 末） | 单 `std::vector<T>` ACT 重载（旧签名优先）、已知数预留、`block` 原地 compact | 内部轮 single `frontend-ast` 28.17 → 27.555 ms（-2.2%）、`ast_event_fold` -12.28%、分配调用 -9.8%；corpus 列表未用容量降至约 1.5%。 |
| 当前官方同轮参照（12-23） | 固定上述引擎，按统一官方协议测量 | yueshi `frontend-ast` 30.932 ms 对官方 9.025 ms = **3.427x**（工程参照，含官方 codegen、输出 AST 对 Proto）。 |
| 直接语义 direct S0–S4（12-24） | `parse_direct`/`recognize_direct`、Build/Drop、完整静态计划与 `AstUndoBackend` | 实验入口保留：typed 纯识别 Drop **0.192x**、长标量 Build **0.191x**、typed 识别实时峰值 **-99.1%**；全图 AST 单调原型即慢于 capture（undo/capture 1.61x），按 S4 门槛不默认替换、不改名或删旧执行器。 |

跨阶段保留的通用教训（前端具体历史数字见 `FRONTEND_BASELINE.md` 末节）：

- **引擎收益与文法改写收益必须隔离**：`perf/static-first-sparse-wip` 整体 -11.4% 的 full 收益在还原文法后变成
  +3.1% 回退（词法 `+set` 预检被破坏、规则求值反升）。这也验证了“FIRST 只增不减、穿过 nullable 不记规则名”
  两条规则，以及错误样例指纹必须覆盖词法错误文本本身（当时 `error-lex` 只测未闭合短串，漏掉了改文法引起的
  非法字符/未闭合长括号错误文本变化）。
- **FIRST/能力分析的三类语义陷阱已固化为测试**：超集 `predicate_class` 不能替代真实消费谓词；未知自定义叶子
  可 Abort，失败路径必须显式传 `aborted`、能力分析对未知保守；`capture_first_leaves` 等模板分支用 `?:` 会
  实例化死分支导致递归文法 `C2999`，必须用 `if constexpr`。
- **识别与 fold 共享形状契约，不靠游标位置猜 span**：无事件默认值规则与 chain fold 组合时，从 `*cursor` 取
  起点既可能越界又会把后续操作符位置当 base 起点；显式传递层级起点才正确。同样，Debug 的 `subtree_end`
  游标断言只能抓数量错位，抓不到“位置合法但 span 属于别的事件”。
- **静态初始化守卫和“看起来是常量”的 `static const` 有真实成本**：非 constexpr 的函数局部 `static const
  CaptureRulePlan` 曾让每条规则求值都过守卫导致 parser 回退；常量实体必须做到命名空间 `inline const` 或
  经确认无守卫的编译期初始化。基线二进制来源也必须核实（曾把 static-first 构建误当 baseline-d4a，得出与
  main 相反的结论）。
- **full 诊断下的补记代码形态能吃掉分派收益**：literal trie 第一版逐个传字面量、全量扫描补记，比原选择计划
  还慢（2026-12-20）；改成 256 项 next 行后，又因按 `index == I` 比较链查字面量让 full 策略 lex 回退 +8.7%，
  改直线展开才收回（2026-12-21）。教训：分派只省了“探测”，若补记成本随分支数线性且常数大，full 下就会净亏；
  因此 D4 系列改动必须同时看 full 与 single。
- **存储容器和记录数量要一起算账**：`std::deque` 峰值低一点却慢 45%–50%；256 条分段 + seed 索引复用把通用
  5,000 项 LR 日志高水位从 3.28 MB 降到 1.49 MB、所有最终记录可达，时间再降约 6.5% 并对 tree 快约 76%。
  反过来，早期 capture LR 虽然 `TreeNode == 0`，进程私有提交峰值却高 18.6%。`nodes == 0` 从来不是内存证据。
- **累计分配下降、计数下降、析构便宜都不自动等于端到端提速**：消费 fold/标量循环让 rewind -15.9%、Token
  retained -37%，但平衡 AB/BA 没证明扫描循环时间收益；左边缘计划把累计分配砍掉 84%，进程工作集只降 3%；
  通用 tuple continuation 只让 fold 快 2.5%、端到端 0%。真正有效的 fold 优化（直构列表 + 容器复用）消除了
  真实 vector 分配和头部搬移，才同时拿到 fold -12.28% 和分配调用 -9.8%。
- **无 memo 重算与 memo 命中的相对优劣取决于常数而非调用次数**：`memo-revisit` 中 capture 做 17 倍 matcher
  调用却比 tree 快约 4 倍；但 `memo-revisit` 只是固定 17 分支的小扇出，不能据此宣称无 memo 对任意 PEG 都最优。
  后续做选择性 memo 或精简 memo 命中，都必须用专门的 revisit 套件和内存高水位共同裁决。
- **测量环境门控不是形式主义**：本机混合核不固定核时同一二进制 corpus `full` 可在 243–345 ms 间漂移；机器
  带负载时基线可在一小时内漂在 106–168 ms；电池 S0 待机唤醒后五分钟内读数偏慢 12%–15%。固定核 0 + High +
  交流防待机 + 5% settle/括号漂移重测 + 同二进制自对照 + 记录 commit 来源，是当前所有结论可信的前提。
