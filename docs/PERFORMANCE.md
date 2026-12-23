# 性能路线：保留 PEG 文法，重构通用执行模型

本文是 peglib 和 yueshi Lua 前端的性能工作计划。语义契约以 [DESIGN.md](DESIGN.md) 为准；
测量方法和本机数字见 [前端 baseline](../test/perf/FRONTEND_BASELINE.md) 与
[通用 baseline](../test/perf/BASELINE.md)。

## 1. 目标与约束

目标是在保留 PEG 文法表达能力的前提下，提高字符到 Token、Token 到 AST、纯识别和完整
`compile_source` 的吞吐，同时降低临时内存和返回对象的内存。以产生相同输出的手写实现为参照，
争取在适合确定性执行的文法上达到同一性能级别。

- 主线不修改现有 `RULE`、`ACT`、`PEG_START` 等文法定义，API 可以扩展；收益来自执行引擎，不来自
  改写文法。
- 不依赖手工左因子化、表达式优先级改写、分支重排或插入 cut 获得主线收益。这些可以作为
  对照实验，以估计自动变换的上限。
- 保持 PEG 有序选择、回溯、左递归、cut、skipper、恢复和动作语义。诊断分层必须显式说明；
  `diag_full` 保留当前完整集合，`diag_single` 只约定最远位置和一个期望。快速路径无法证明
  识别与输出等价时，保留通用回退。
- 实验性执行策略必须显式命名其能力边界；未覆盖的能力组合不悄悄改变语义。
- 性能数字必须伴随 Token/AST/诊断检查和完整测试。减少节点或 memo 数可以是优化目的，
  不能为了维持旧计数而保留无效工作。
- 后续优化和性能对照先在 MSVC Release 上进行。历史 GCC 数字不与新口径混用。

“与手写实现同一级别”采用两层参照，并分别测量纯识别、同 Token 词法、同 AST 语法解析和完整编译：

1. **严格手写参照**：另建产生相同 Token、`AstDocument` 和消费结果的 handwritten Lua 前端，默认诊断
   同为“错误位置 + found + 一个期望”。只有这一层用于声称同输出下达到手写性能级别；它尚未实现。
2. **官方工程参照**：Lua 5.4.8 官方 `luaL_loadbuffer` 包含作用域处理与字节码生成，本前端返回 AST。
   两者用于观察完整前端的相对量级，不把时间比当作同 AST 的严格下界。

手写对照的主配置是 `capture + diag_single`。官方 Lua 也不构造完整 PEG 期望集合，因此手写参照不需要
为了“公平”额外实现 `diag_full`；但必须有正常的位置和错误信息，不能用无诊断解析器充当前端。
`diag_full` 保留为文法开发、兼容回归和独立成本测量。这里选择性能配置，不改变当前公开 API 的
full 默认；默认迁移另行验收。

## 2. 当前执行模型及问题

当前文法是编译期 C++ 类型，组合表达式大部分直接实例化为模板代码；每条规则通过
`RuleEntity` 执行。识别结果先进入通用 `TreeNode`，`parse_ast` 再 fold 最终树并执行 ACT。
通用兼容语义完整，但所有规则共享一套高成本协议：

1. **所有规则默认 packrat。** memo 项同时保存识别结果、节点、结束位置、诊断摘要和 LR 状态。
   没有实际命中的规则也支付哈希、分配和清扫成本。完整 packrat 以较大的线性内存换取回溯下的
   时间保证，不是所有规则都需要的唯一策略。
2. **成功规则总是建立 TreeNode。** 即使调用方只需要 `bool`，成功规则仍创建节点。失败分支的
   节点也留在 arena 中，因为 memo 和最终树可能引用其中的节点，不能简单随回溯清空。
3. **识别和输出耦合。** `bool`、公开树和用户 AST 共用接近完整的识别/树构造过程。对只识别或
   只要 AST 的调用方，永久通用树是过重的中间表示。
4. **诊断急切传播。** 正常选择失败、重复结束和不存在的后缀也会扩展、合并、保存并回放期望集合。
   成功编译时大部分集合从未被读取。
5. **静态文法信息未转化为执行计划。** 非 LR 规则仍经过 seed/grow；FIRST 互斥的选择仍线性试探；
   正规词法仍逐规则回溯；固定优先级链仍逐层包装节点和值。

baseline 已经显示其量级：33 个 Lua 文件的一次词法和语法识别合计产生约 282 万个节点；
优化前 corpus full 累计约 1197.8 MB、876 万次全局 `new`，而最大单文件实时分配高水位约
24.3 MB。通用 memo-heavy JSON 探针也出现过约 2.69 MB 输入、536 MiB 进程峰值。二者说明
问题属于通用模型，Lua 只是一个放大器。

### 2.1 官方 Lua 对照揭示的端到端上限

官方 Lua 目标建立后，局部 capture 收益与完整前端目标之间仍有明确差距。用于跨阶段账面的上一轮独立七轮 paired
corpus full 为 301.593 ms；另一组同轮对照中 capture 为 297.899 ms、官方 `luaL_loadbuffer`
为 8.931 ms（33.4x）。这两个绝对时间属于不同运行，不与下面的 quick 阶段数据拼接。

D3 最终一轮三次迭代分解为：无记录词法识别 121.231 ms、parser capture 识别 70.085 ms、AST fold
20.645 ms、AST 析构 0.676 ms、capture 状态析构 3.248 ms。它们说明：

- 即使 parser capture 识别成本完全消失，按 300 ms full 账面估算也仍远高于 100 ms；
- 词法识别若进入 25–35 ms 区间可释放约 100 ms，但仍需同时降低 Token fold、parser 和 AST fold；
- AST 析构不是主要时间项，arena AST 必须以 fold、分配和缓存收益证明价值；
- 100 ms 里程碑要求词法扫描、Token 表示、确定性 parser 和输出协议共同改进，不能靠单一规则帧或
  FIRST 微调达到。

官方参照保留两个刻度：第一工程里程碑 100 ms，冲刺区间 25–30 ms（约为官方的 3x）。按两层口径，
“不超过约 3x 即同一级别”的判据属于尚未建立的严格手写参照；官方 Lua 输出 Proto 而非 AST，这里的
时间比只用于观察量级和排定本前端自身的阶段优先级。

内存也已从早期 capture full 的 934.9 MB 累计分配、3,804,078 次分配调用降至 D3 最终基线的
106.4 MB、131,176 次；full retained 为 5.246 MB（含自有源码），pre-lexed parse retained 为
4.790 MB（共享输入不计入新增输出）。独立 lex 累计分配为 40.8 MB。capture 日志与 AST 节点/
列表布局仍是主要对象。早期“词法占 full 分配约 90%”的结论不能沿用到当前表示。

### 2.2 需要单独核算的执行与输出成本

- **非 LR 文法的 capture 已是稀疏语义事件，含左递归的文法仍是完整记录图。** 非 LR 规则仍建立含 working/history
  的 LRFrame，执行 quiet/cut/诊断协议，但输出是 4.6 的事件：带 ACT 的规则、带值 alternation、带值 repetition 各
  一条，sequence、透明规则和 void 体无 ACT 的规则不写。`SemanticEvent` 为 32 字节，fold 用只前进的游标（4.7）。
  最新一次 corpus 插桩中 parser 最终保留 958,143 条事件（8.98 条/Token，此前是 1,376,108 条记录），回滚
  78,199 条：453,793 条是带 ACT 的规则事件，396,465 条是带值 repetition 的计数事件，98,902 条是选择，叶子不到
  一万。可能左递归的规则继续用 40 字节的 `CaptureRecord` 链接图和沿兄弟链的 fold。
- **确定性计划已落地，优先级链是一个循环。** Lua `stat` 的 FIRST 与多个赋值/调用分支的公共
  prefixexp 进入 capture 计划（D4a）。D4b 之后，`or_exp` 起的十级阶梯由入口规则的一个循环运行：
  中间各级不开帧、不写事件，操作数 `unop_exp` 以下照旧逐规则求值。带 ACT 的规则事件从 453,793 条降到
  203,384 条（4.25 → 1.90 条/Token），语法事件从 958,143 条降到 428,649 条（8.98 → 4.02 条/Token）。
  词法一侧，`ops` 的 33 个字面量走 trie（每节点一行 256 项的 next 表），`token` 的 FIRST 查 256 位表，
  短字符串的 body 按类扫描，事件数不变。`explist`、
  `namelist` 这类 `x >> *(sep >> x)` 的分隔符不产生值，不是操作符链的形状，仍是通用 repetition；
  `+token` 每一轮的帧与循环协议也还在。四个计划的形状条件见 DESIGN 4.3.3。
- **cut 协议按入口能力分两层。** tracked 路径只在子树静态不含 cut、也不含可能推进 floor 的无界
  repetition 时省略 alternation/predicate 作用域，repetition 自身保留协议。sparse 入口另做完整可达图
  分析；若无 cut/commit/attempt 和未知能力，选择 `CaptureCutFree`，删除所有作用域与 floor 更新。
  capture 无完成规则 memo 和相应 sweep，识别期只有 `Context::cut()` 直接释放分页输入，所以此时
  floor 不可观察。未知 matcher、自定义叶子和可达 LR 保守回退。
- **输入引用与输出复制要分开。** 通用 `tok_is` 只检查 id，普通 fold 复制当前 Token；显式 consuming
  入口仍可移动输入值。当前 Lua 使用 24 字节 `StreamToken` 和 `Context<StreamToken, ParserUser>`，AST
  文本为 `AstText` 视图；返回的 `AstDocument` 持有共享 `TextStore`，因此源码引用的生命周期完整。
- **输出对象不是零成本。** 早期选择性间接存储使 AstNode 从 152 降至 80 字节、retained 从 12.2 降至
  7.0 MB；D3 最终改为 16 字节 pointer-variant 节点，无独立 Box 分配、无 AstSlot，列表和函数辅助
  carrier 直接作为 fold 值移动。最新分解中 AST fold 为 20.645 ms、析构为 0.676 ms。arena/index AST
  的收益来自减少 fold 临时对象、分配和缓存访问，不是单凭析构获得数量级提速。
- **Token 的首个紧凑表示保留 64 位源位置。** MSVC x64 对象从 64 降为 40 字节，数值与文本共用
  16 字节负载，15 字节以内文本内联，更长文本持有独立字符串。它没有采用“所有文本都改堆指针”的
  32 字节方案，因为那会为原本享受小字符串优化的每个名字增加分配。名字直接从源文本填充；已解码或
  长括号字符串则转移现有字符串所有权。
- **流式化不是零拷贝的同义词。** 通用 PEG 的回溯、LR 和 fold 都可能重新访问 Token，pull 输入仍需
  可回放缓冲区。先做紧凑 Token 与一次所有权转移，再依据真实缓冲成本评估流式接口。
- **诊断可以延迟，但语义边界要具体。** capture 的普通完成规则没有 memo，因而可研究更轻的摘要协议；
  LR、quiet、matcher 对诊断的中间观察仍须逐项证明。提前执行 ACT 或语义构造也不能作为默认替代：
  任意动作可能有副作用，当前契约要求回溯分支不执行 ACT。只有显式 pure-action 能力或延迟语义事件，
  才能在融合识别和输出时保持这一约束。

D3 最终同轮官方对照为 212.333 / 8.085 ms（26.3x）；2.1 的三次迭代分解给出当前阶段成本。
这些绝对时间来自不同测量区，不能拼成一次 full，但足以确定两条并行主线：词法扫描与 Token 表示，
以及 parser 的确定性循环与稀疏输出协议。100 ms 目标需要两条主线共同推进。
D2 之后，single 配置的 corpus full 为 73.8 ms（2026-12-19，固定核 8 轮 AB/BA 的中位数，空闲机器，见前端
baseline），首次低于 100 ms。

## 3. 目标架构：兼容执行器与 capture 快速执行器

保留现有实现作为完整兼容路径和正确性参照，增加 capture-based 执行路径：

```text
同一套静态 PEG 文法
  ├─ 兼容执行器：完整 memo、TreeNode、LR、cut、recovery、诊断
  └─ capture 执行器
       ├─ 规则/表达式执行计划
       ├─ 输入与选择回溯栈
       ├─ 可回滚 capture 记录
       ├─ 选择性 memo 与专用 LR 路径
       └─ 延迟诊断和按需输出
```

capture 是识别过程中的轻量记录，不是公开 TreeNode。一个记录只需保存规则/表达式身份、
源范围、选择分支、直接子记录链接等。父记录通过索引连接子记录；固定大小分块使索引稳定，
避免 vector 扩容时新旧缓冲区同时存活。分支失败时恢复 capture 数量和共享兄弟链接，临时记录
随之失效；成功路径才进入 fold。

不同入口按需使用结果：

- `parse()` 类纯识别只返回状态，不物化树。
- `parse_tree()` 从最终 capture 物化公开树；需要现有节点身份和 memo 行为时走兼容路径。
- `parse_ast()` 的快速策略直接 fold capture，按原顺序执行 ACT，保留“回溯分支不执行动作”的语义。

capture 路径首先通过显式 `parse_ast_capture` 入口实验。当前切片覆盖内建叶子、规则引用、
sequence、alternation、repetition、optional、谓词和直接/间接/互递归；skipper 与 recovery 仍有明确
能力边界。它不是默认执行器，也不允许在不支持的文法上静默退回成另一套可观察语义。

## 4. 通用算法，而不是 Lua 特判

### 4.1 可回滚 capture，替代永久中间树

初始执行器使用索引化 capture 记录和显式回滚标记。父记录保存首尾子记录及兄弟链接；fold 使用
与现有 TreeNode 相同的静态类型信息，因此动作签名、tuple/vector/optional 形状和动作顺序不变。

这一阶段验证最重要的假设：能否在通用 PEG 的 leaf/seq/alt/repetition 子集上，避免失败分支的永久
节点与 children 数组，并直接产生相同 AST。先验证这一小切片，再扩展高级能力，避免一次性重写所有
语义而无法定位问题。

左递归保留相同的 seed/grow 控制模型，但 seed 是 body capture 句柄而不是 TreeNode。活动规则帧保存
当前答案和结束位置，重入以 O(1) 复用 seed 原索引并共享子树；共享根的兄弟链接修改另存小型 undo 项。
checkpoint 同时记录 capture 数和 undo 深度，失败只回滚本轮，不能删除仍被 seed 引用的旧记录，也不能
留下指向已回滚记录的兄弟链接。诊断直接读取帧中已完成轮次的 `history`，因此不需要另建一份不受
expectation GC 跟踪的摘要。普通规则和完成的 LR 结果仍不写 memo；活动 seed 是终止与增长所需状态，
不是恢复全量 packrat。兼容路径在 growth 前清除 sibling memo 以重算合作规则，capture 的完成规则没有
缓存，因此在下一轮自然按新 seed 重算，不需要另写一套 involved-set 或条目清除协议。

对 `root = tail | base`、`tail = root suffix` 的两分支形状，类型级计划进一步检查 suffix 的完整
引用图。若 suffix 不回到 root/tail，base 建立初始 seed，增长轮直接执行 suffix，root 保留唯一递归头；
初次空调用和 suffix 失败后的 base 回退仍按原语义记录诊断。这一计划省去尾规则的 LR 帧和通用分支
协议，但保留规则/选择 capture 形状。含右递归、分支顺序不符或无法证明引用边界的文法继续使用通用
seed/grow。

### 4.2 规则能力分析与专用执行计划

从现有类型提取规则引用图，计算 nullable、left-edge、FIRST 和所需能力，为规则选择计划：

```text
RulePlan
├─ skipper / LR / cut / recovery / custom matcher 能力
├─ 普通 / FIRST 分派 / 正规自动机 / 后缀或优先级循环
├─ 完整 memo / 选择性 memo / 无 memo
├─ TreeNode / capture 输出
└─ 急切 / 延迟诊断
```

非 LR 规则不需要 seed/grow 和 head 检测。FIRST 互斥的分支可直接分派，不能证明时使用原顺序回溯。
FIRST 优化还必须产生一致的失败期望，不能只让成功路径变快而减少诊断。

capture 当前实现了保守的 FIRST 前缀计划：内建 Token/字符叶子可精确探测，nullable、未知谓词和递归
回退原路径；被跳过分支按原顺序补记首位置期望。连续分支共享同一规则引用前缀时，保留一次 prefix
capture 并分别执行原后缀，胜出后重建原分支的序列链接。共享期间实际遇到 matcher、非标准谓词、
未知叶子、commit 或 LR 时在副作用前回到通用路径，因而不靠展开整棵规则图证明纯度。
无 ACT 的普通规则直接转发 body capture；alternation winner 复用记录 tag 存储，MSVC x64 的通用记录
从 48 降至 40 字节。repetition 还对 `ops >> operand` 二元后缀启用 FIRST 预检，失败时保留期望但不建立
该轮 capture；静态无 cut、内部也没有无界 repetition 的 alternation/predicate 省略 Context cut 作用域。
后者只展开一层规则引用，嵌套规则与 matcher 保守保留，避免完整规则图在多个表达式入口重复实例化。
上述计划仍是实验入口的一部分，必须由 Token/AST/full/single 指纹和 paired 时间共同验收。

D4a 把分散的 FIRST、nullable 和能力判断收敛为共用的静态计划，供 D4 的分派和 D2 的输出共同使用：

```cpp
StaticInfo<E> {
    first;       // 精确符号、字符类别、EOF、未知
    nullable;    // true / false / unknown
    effects;     // cut、matcher、recovery、LR、未知叶子
}

OutputPlan<E, Ctx> {
    // None / Leaf / Rule / Choice / Repetition / SharedGraph
}
```

- 分析基于绑定后的表达式类型，继续复用 RULE 生成的静态 Tag。
- FIRST 能穿过已知的 nullable 前缀；递归或未知叶子使对应部分变成 unknown。被穿过的 nullable 规则在
  真实路径上是零宽成功，补记期望时不能把它当作失败规则记录规则名。
- 所有计划通过模板实例化缓存，不建立运行期文法对象。首版沿用当前的递归屏障，不在同一阶段引入
  全图不动点计算，控制 MSVC 实例化成本。
- OutputPlan 依赖 Ctx，因为是否产生值由 `expr_result_t<Ctx, E>` 决定。
- 现有 `plus`、`star`、`opt` 的 FIRST 结论只增不减：某类重复一旦变为 unknown，原来被跳过的分支会
  重新进入规则求值。

任意谓词通过 additive trait 提供分类：

```cpp
template<class F, class CharT, class = void>
struct predicate_class; // 默认 unknown
```

trait 提供 constexpr contains(symbol)，CharT 取自 Context 的 value_type。yueshi 可标注 name_start、
name_cont、not_linebreak 和 body_char<Q>；未标注 lambda 始终回退。

### 4.3 选择性 memo，而不是全局开关

先统计每个规则的首次求值、有效命中、重复工作、条目存活时间和输出引用，再决定 memo 策略。
LR 所需条目必须保留。纯识别、公开树和 AST 对节点身份与 matcher 调用次数的要求不同，策略不能
只依据命中率直接修改默认行为。

无 memo 的低内存路径要承认一般 PEG 回溯可能指数增长；完整 packrat 则保留时间与空间的可预测性。
库应提供按文法/规则选择及通用回退，不承诺任意 PEG 同时具有手写常数、严格线性和最低内存。

### 4.4 分层诊断与诊断传输

完整期望集合更像文法开发工具，日常错误通常只需要最远位置、found 和一个有名字的期望。
`PEG_LABEL` 和 quiet 屏障也说明“一个人写的名字”常比机器枚举的集合更有用。因此将诊断内容拆成
`diag_single`（至多一个期望）与 `diag_full`（当前完整集合）是合理的方向。Context 的策略模板
配合 `if constexpr` 才能同时删除热路径代码和状态，文法及 `parse` / `parse_ast` 入口不变；
`VerboseContext` 可以提供完整的开发期诊断。`expected()` / `take_error()` 的公开形状保持
`ExpectedSet`，single 模式只改变集合中的项数。手写前端主基准固定使用 single，full 只作显式开发和
专项测量；当前公开 API 仍保留 full 默认值，双模式测试、完整编译 benchmark 入口和迁移说明齐备后，
再单独决定是否切换 single 默认值。

但代码核对否定了“单期望就可以删除整套诊断传输”的推论：

- 诊断状态不参与识别控制流，但它是公开结果的一部分，而不只是调试日志。
  `test/error_test.cpp` 的 quiet + memo 用例先在 `!e` 中求值，再在非 quiet 环境命中同一 memo；
  后一次仍须得到期望。跨公开入口的 memo 重用也要求再次报告。
- 因而 single 模式在需要 memo/quiet/LR 回放的通用路径仍要保存并回放**一个**摘要，
  `working/history`、quiet 屏障和 LR 发布协议不能仅凭集合大小为 1 就删除。无 memo、无 LR 的
  capture 区域可以另行静态证明并简化帧。只有另行显式选择、不承诺错误内容的 `diag_none` 才能移除
  `RuleState::summary` 及相关帧状态；它不能与 single 混为一谈。
- 当前 64 位布局中 `FailureSummary{size_t, ExpectSet*}` 为 16 字节，`RuleState` 为 48 字节，
  `LRFrame` 为 88 字节。直接内嵌 24 字节 `Expectation` 会把摘要变成 32 字节，single 的 memo 项
  增至 64、LR 帧增至 120 字节。帧中再内嵌 `std::string` 更大，并引入移动和拷贝成本。
  所以“减少集合工作”和“缩小每条 memo/每帧”是两个目标，不能用同一份未经测量的字节表替代。
- 内建期望的文字通常有文法静态生命周期，自定义 `ExpectedItem` 则需要稳定的 Context 所有权，
  不能存指向摘要自身 string 的指针。后续可给内建期望分配静态 ID，使单值摘要保持
  `{size_t, uint32_t}` 的 16 字节布局；这是避免逐叶子哈希和 memo 膨胀的候选，不是已经成立的
  优化结果。

首个原型已落地为 `Context<CharT, UserData, Diag>`，默认仍是 `diag_full`，CTAD 不变；
`VerboseContext` 显式命名 full。single 在相同位置保留求值与合并顺序中的第一个期望，较远位置
替换，较早位置忽略。`expected()` / `take_error()` 的形状不变，但至多一项；首项不保证等于 full
排序集合的首项。`record_failure_lazy` 在 single 下会先判断是否保留，避免构造将被忽略的动态文本。
两种模式都保留 memo/quiet/LR 回放、cut 和 recovery 诊断，识别和 AST 动作不变。

single 的摘要直接保存一个原始 `Expectation`，用 `ExpectedKind` 之外的内部空标记，不以 text
指针是否为空判断（字符和范围本来就没有文本指针）。full 的集合表、扩展索引和集合 GC 只在 full
的 Context 中占有存储；single 的自定义文本仍有稳定所有权，memo 清扫时从摘要中的 owned 指针
回收。公开 `expectation_set_count()` 在 single 下为 0，它不是自定义文本计数。

当前 inline value 的实测大小（MSVC x64 Release）为：

| 策略 | FailureSummary | DiagnosticFrame | RuleState | LRFrame | Context<char> |
|---|---:|---:|---:|---:|---:|
| full | 16 | 32 | 48 | 88 | 544 |
| single | 32 | 48 | 64 | 120 | 472 |

轻量帧只用于已证明无 LR 的 capture 区域；`diag_none` 的普通 bare 规则不建立它。诊断栈有独立链接，
因此 Context 与完整 LRFrame 各比原布局多一个指针。

因此它删除集合热路径、缩小 Context，却增大每条 memo 和每层规则帧，不能宣称同时缩小了所有内存。
通用 `peglib_bench` / `peglib_bench_single` 以两份编译期实例化比较相同负载，没有运行期策略分支；
`--sizes` 输出上表。静态 expectation ID 仍是可能恢复 16 字节摘要的后续实验，需要测量其注册/查找
成本。`diag_none` 已作为显式识别策略落地。恢复诊断仍来自最终结果，不属于
这套期望集合裁剪。

found 可在读取诊断时由该位置输入生成，当前 Lua 的 `near '<token>'` 已经这样处理。对非字符
Token 的显示仍可能调用用户的 `to_display`，分页输入还受页面生命周期约束，不能把这一层统称为
绝对零成本。未使用的 `failures_quiet()` 观察接口已清理；`m_quiet` 本身仍参与失败记录与 memo
回放，不能随该接口一起删除。此前只把集合改为链表或小数组的实验不再作为主线。

**显式 `diag_none` 与 yueshi 失败重算**已在 D1 落地，目标是删除成功路径的整段诊断传输，而非仅把
集合缩成一项：

- `diag_none` 是单独的能力级别，不承诺 `expected()` / `take_error()` 内容。capture 的
  `record_failure`、FIRST 跳过后的 `First::fail`、摘要 merge/absorb/replay 和相应帧状态通过类型策略
  编译移除；cut、位置回溯和识别控制流保持原样。full/single 入口及默认行为不变。
- yueshi 的词法或语法识别失败、或语法结果未消费到 EOS 时，用 fresh Context 和请求的 Diag 做第二次
  纯识别。默认 full 重建完整期望集合，显式 single 重建单项期望；第一次成功后才 fold AST，第二次
  不执行 ACT，EscapeError 等动作异常仍按原路径处理。
- 成功输入只支付一次无摘要识别。失败输入会增加一次识别，单独报告其时间和诊断；这是显式的吞吐/
  错误延迟取舍。普通库入口不自动重试，因为任意 matcher/predicate 可能有调用次数约束。yueshi 当前
  matcher 只读输入，可由前端自行声明可重试。
- 成功 AST、Token 和消费位置不变，失败诊断由对应策略的重算保持一致；它不改变 recovery
  诊断，capture 尚未支持的 skipper/recovery 边界不变。

### 4.5 自动利用确定性和优先级结构

对可证明等价的正规子集生成带 PEG 优先级的自动机，保留有序选择和重复语义；复杂 matcher、
cut 或恢复进入通用路径。数字、名字、空白、运算符和字符串是值得验证的通用词法模式。

对固定的 `operand >> *((op) >> operand)` 先生成保持原输出形状的单层操作符循环，再对完整优先级链
评估 precedence-climbing；对公共前缀只解析一次再选择后续分支。这些变换由现有文法类型获得，不要求
Lua 或其他用户重写文法。只有静态证明充分时才省略通用协议；动作仍按原最终路径执行。

确定性分派统一编译为 ChoicePlan：每个 alternation 一次 lookahead，得到四种结果之一。

```text
Unique(branch)       只有一个分支可能匹配
Group(first, last)   多个分支共享首符号，保持原顺序执行
NoMatch              所有分支均被排除
Generic(index)       从第一个无法静态排除的分支进入通用路径
```

后端按输入类型选择：字符和有界整数 TokenID 用编译期 dense table；宽字符或稀疏 ID 用范围判断或
精确值决策树；无法建立紧凑表的类型退回现有 `First::matches()` 链。“首字符 switch”只是其中一种
后端，字符与 Token 共用的是决策计划本身。

语义约束：

- 跳过前面的分支时，按原顺序调用其 `First::fail()`，保留 full/single 诊断。
- Group 内仍允许前一分支消费后失败并尝试下一分支。
- 唯一候选后续失败时，继续处理原诊断尾部；不能直接把整个 alternation 判为失败。
- nullable、未知谓词或决定性终端之前的 cut/matcher 是回退屏障。
- literal trie 保留文法顺序；只有文法本身表达最长优先时才采用最长匹配。
- ACT 不在分派或试探期间执行。

首版仍调用现有 capture_alt_success，所以 CaptureRecord、winner 和 fold 形状完全不变，可以独立测量
识别收益。先做两个垂直切片：词法 token/ops（字符表、名称谓词 trait、重叠候选组和 literal 前缀）与
语法 stat（TokenID 表，以及 local、for、Name/( 三类有序候选组）。两者都接入现有 RULE，不改变
token 的分支顺序，也不把 trivia 移出 token。

D4b 落地的四个计划（形状条件与等价论证见 DESIGN 4.3.3）：全由字面量组成的 alternation 走编译期
trie，胜出者与记录同有序选择；规则 FIRST 的链足够长（至少 12 个叶子）且 body 是常量表达式时，把链
对 256 个 8 位值各问一次得到位表，它是同一份 FIRST 的另一个后端；连续输入上单叶子的 `*` / `+` 是
指针循环，`*(A… | S)` 先扫过只有 S 匹配的元素；优先级链 `operand >> *((ops) >> operand)` 与
`operand >> -(ops >> self)` 从入口规则起合成一个循环，操作符由编译期的（TokenID → 级）表判定，
fold 按原来的层级递归调用各级的 ACT，参数与顺序同原阶梯。

跨层 climbing 没有“另行证明”的单独文档：等价由三样东西支撑——逐项重放的构造（操作数失败记规则名、
探测退出记操作符期望、迭代失败不记且不消费操作符）、同一文法对 tree 执行器的差分（值、消费位置、
full/single 诊断、每个动作的调用与 span，3000 组随机 token 序列），以及 corpus 与错误路径的 351 个
指纹。它要求链上的操作符两两不相交、操作数子图里没有可达的 cut / `commit` / `attempt`；有一条不
满足，整条阶梯回到逐层求值。单层循环不是单独的一步：一级的链就是单层循环，yueshi 的 `mul_exp`
单独作为入口时正是这种情形。

没有做的：`numeral` 的多分支回溯扫描（每条失败路径在不同位置各记一笔，要逐状态复现）；
`+token` 层面的帧与循环协议融合（词法剩余的大头，设计未定型）；AOT 与 SIMD。

输出布局的首个保留改动只改变存储，不改变逻辑 AST：超过 72 字节的少数 alternative 使用
`Boxed<T>`，其余保持内联，`index()` 与 `holds/get/visit_ast` 的逻辑类型不变。MSVC x64 的
`AstNode` 从 152 降至 80 字节，corpus retained 降低 42.6%； directed 时间大体持平，但
expr-dense 有 1.9% 成本。后续布局改动仍以 fold/析构 paired 时间及 retained/进程内存共同验收。

### 4.6 范围式稀疏语义事件

4.1 的记录仍是“每个表达式一条”的父子链。capture 执行器为此有第二种日志：静态计划驱动的语义事件。
值叶子记录源范围，带 ACT 的规则保留必要边界，alternation 保存 winner，repetition 保存计数；void
sequence、透明规则和纯控制包装不再形成节点。

首个能力边界按 start 的可达规则图选择执行器，实现为类型级的 `capture_sparse_v<G, Tag>`：从 start
沿全部规则引用走一遍，路径上的规则不再展开；没有遇到可能左递归的规则才写事件，遇到则整个解析保持
4.1 的共享 seed 图和回滚协议。它随入口实例化一次，不逐规则运行。没有事件流与 LR 图之间的适配，
确认收益后再评估 GraphRef 事件。

```cpp
struct SemanticEvent {
    std::size_t source_start;
    std::size_t source_end;
    std::uint32_t kind;        // leaf / rule / choice / repetition
    std::uint32_t flags;       // 0
    std::uint32_t subtree_end; // 该事件统领的事件之后的下标
    std::uint32_t auxiliary;   // winner，或 repetition 的计数
};
```

MSVC x64 下 32 字节。位置仍使用 size_t，不做 32 位源位置压缩；存储与记录一样按 256 项分块。

| 表达式 | 保留内容 |
|---|---|
| void 叶子、sequence、predicate、cut | 无事件 |
| 值叶子、matcher | 源范围，一条完整事件 |
| 带 ACT 的规则 | 规则事件先于 body 的事件，成功时回填范围和 `subtree_end` |
| void body 的默认值规则 | 无事件：值是默认构造的，无事可记（原计划的最小规则事件省去） |
| 透明规则 | 直接转发 body 的事件 |
| alternation | 事件先于胜出分支的事件，winner 回填 |
| repetition / optional | 事件先于各轮的事件，计数回填 |

失败时恢复到 append mark，没有 sibling undo。现有公共前缀计划只加一个条件：规则事件必须先于共享
前缀写入，而被共用的各分支事先不知谁胜出，所以它们对“是否有 ACT”必须一致，一致时在共享前缀之前写
一个规则事件给胜出的那个；否则回到原顺序路径。

执行器不是另一份实现：同一组 `capture_*` 函数按 `CaptureContext<Ctx, Sparse>` 用 `if constexpr`
选择输出，FIRST、选择表、cut 作用域、诊断和前缀共用计划只有一份代码。

### 4.7 游标 fold

fold.h 在节点 fold 之外增加静态事件 fold：`fold_event<E>(ctx, cursor) -> expr_result_t<Ctx, E>`。
游标只前进，持有所在的存储块。

- sequence：按静态子类型依次 fold 非 void 子项，构造原来的值、tuple。
- alternation：读取 winner，按折半定位，只实例化对应分支的 fold。
- repetition：读取计数，循环 fold 子表达式并 reserve 原大小的 vector。
- optional：读取 0/1，构造 nullopt 或值。
- 透明规则：直接 fold body；void body 无 ACT 的规则默认构造，不读事件。
- ACT 规则：先读事件得到范围，fold body，再以该范围调用 ACT，保持 post-order。
- commit / attempt：透明转发。
- 值叶子：以 `EventLeaf{start, end}` 复用现有 `E::fold`。

每个带主体的事件 fold 之后断言游标停在 `subtree_end`（Debug 断言），用来捕获识别计划与 fold 计划
不一致。Release 构建里 `fold_events` 以规则 fold 的调用作为函数的最后一条语句：MSVC 在 `/O2` 下把只
throw 的动作内联之后，会把其后任何语句报成 C4702，`/WX` 下是错误。

ACT 仍只在最终接受路径执行；move-only 值、动作异常和消费式输入保持现有语义。fold 仍执行一次最终
语义遍历，但只访问紧凑、前向排列的有效事件，不再追逐完整父子图。

## 5. Benchmark、内存测量与正确性验收

### 5.1 手写前端导向的标准 benchmark 协议

先固定功能口径，再比较时间。主交付配置为 **capture + `diag_single`**：成功时产生完整 Token/AST，
失败时报告位置、found 和一个期望。`diag_full` 是另一项显式配置，不与普通手写 Lua 前端争夺主指标。
这不改变当前库和 yueshi 的 full 默认值。

#### 对照分层与通过条件

| 对照 | 相同内容 | 用途与目标 |
|---|---|---|
| 同 Token、同 `AstDocument` 的手写 Lua 前端 | 输入所有权、Token/AST、消费位置、single 级错误、返回对象销毁 | 严格性能判据；先进入 10x，再以不超过约 3x 作为“同一级别”目标 |
| 官方 Lua 5.4.8 `luaL_loadbuffer` | 相同源文件、成功/语法错误分类、state 与结果销毁 | 不同输出的完整前端工程参照；保留本机 100 ms 里程碑和 25–30 ms 冲刺目标 |
| 本库旧版/新版 | 同一诊断策略、文法、输入和输出指纹 | 每个优化的保留/回退决定 |
| `diag_full` 旧版/新版 | 完整期望集合及其现有语义 | 文法调试功能的兼容和专项成本，不与官方 Lua 计算“同一级别”比值 |

严格手写参照尚未建立，因此当前官方比值不能替代严格结论。建立后，手写参照必须复用本项目的
Token/AstDocument 定义和语义指纹，不做字节码生成或执行；source 所有权、fresh Context/state、结果销毁和
错误格式化的计时边界要与被测 `compile_source` 一致。任何省略诊断或返回更弱输出的版本单列，不进入主比值。

#### 指纹与模式元数据

输出检查拆成两份：

- **语义指纹**：Token id/负载/span、AST、成功或失败类别和消费位置。tree/capture、full/single 及严格手写
  参照必须一致。
- **诊断指纹**：full 对 full 精确比较完整集合；single 对 single 使用独立固定基线，不要求文本等于 full。
  官方 Lua 只要求选定错误用例的成功/失败类别、非空消息及明确约定的位置/found，不要求 PEG 期望集合文本。

每行结果带 `mode`（executor/diagnostic policy）以及 suite/workload 和输出类型，禁止把 full 与 single 当成同一指纹
配置。harness 自 2026-12-19 起按这一口径工作：`--diag-single` 覆盖 `lex`、`parse`、`full` 和两个错误负载
（`BasicTokenizer<Diag>`、`BasicParser<Diag>`、`compile_source<Diag>` 以类型参数选择策略，`Tokenizer`、`Parser`
和 `compile_source` 是默认策略的别名）；每行输出 `semantic_digest` 和 `diagnostic_digest` 两份指纹，错误负载的语义
指纹含 Token 流、失败所在行和 near 的 Token。`frontend_paired.sh` 要求两侧语义指纹一致；两侧诊断策略相同时还要求
诊断指纹一致，不同时只要求错误负载在两侧都报错。现有 `FRONTEND_BENCH_REFERENCE=1` 允许不同输出类型，但不能用来
掩盖同 AST 前端之间的语义差异。

#### 时间测量

性能保留决定使用独立构建的旧/新 `yueshi_frontend_bench`，在相同 MSVC Release、相同机器和输入下做
AB/BA 平衡对照。`--quick` 只用于指纹与失败路径 smoke check，不用于判断小幅度收益。主命令为：

```sh
FRONTEND_BENCH_ARGS="--capture --diag-single --full-only --suite corpus --iterations 20" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench.exe \
                                    <new>/yueshi_frontend_bench.exe 8
```

官方对照在相同轮次中让 A 使用上述 single 配置、B 使用官方可执行文件，并设置
`FRONTEND_BENCH_REFERENCE=1`。严格手写参照可用同一脚本，但必须关闭 reference 模式并直接比较语义指纹。
无 `--diag-single` 的同一命令是 full 策略的测量，不能冒充 single 主对照。

- corpus 是 Lua 5.4.8 的 33 个根级文件、446,121 字节；`full` 包括词法、Token、语法、AST、所选诊断和析构。
  修改词法或 parser 时另报同策略的 `lex` / `parse`，但不以独立阶段替代 full 验收。
- 每个定向负载 `lex-scan`、`expr-dense`、`stat-dispatch`、`list-dense`、`numeral-dense` 使用
  `--suite micro --workload NAME --full-only --iterations 20`，同样运行 8 轮 AB/BA。需要逐文件数据时加
  `--per-file`。后两者分别覆盖长参数/表达式/字段列表和密集十进制、十六进制数字。
- 错误路径不混入成功 corpus 的比值。`error-syntax`、`error-lex` 分别报告，并增加缺失 `end`、意外 Token、
  非法字符、未完成字符串/转义、未闭合长括号和经过回溯后的失败样例。现有 `error-lex` 只有未结束的短
  字符串，非法字符一类的词法诊断文本不在指纹里。微秒级输入使用固定内层 batch 或足够迭代，让每轮计时
  远离计时器分辨率；每次仍创建 fresh Context/state，不把一次调用重复复用为“fresh”。
- 每轮每个文件先 warmup，再计时 20 次；每次使用新 Context，并检查成功、消费位置和输出计数。文件读取、
  指纹格式化和参考输出在计时区外。suite 时间是逐文件均值的和，不是拼接成一个大文件。
- 8 轮使两个二进制各有 4 次先手/后手。另跑同二进制 8 轮对照估计残余噪声；差异处于该范围时记为
  “未证实”，不按收益宣传。历史上的 7 轮/3 次 ABAB 数字保留为历史记录，不与新协议混成一次测量。
- 计时构建不启用 allocation/capture 插桩，测量期间不并行构建或运行其他 CPU 重负载。不同机器状态、
  编译器和编译选项的绝对时间不拼接；quick 与 paired 的绝对时间也不拼接。
- 进程固定在同一逻辑处理器并以高优先级运行。本机是 P/E 混合架构，不固定核时同一二进制的 corpus full
  会在约 243–345 ms 之间漂移，中途的核迁移还会污染 AB/BA 中位数；`frontend_paired.sh` 本身不设置
  亲和性。绝对时间还随机器状态整体漂移，只比较同一轮内的相对值。
- `test/perf/frontend_pinned.ps1` 把固定核的整组对照做成一次运行：指纹门、A/B 与同二进制对照（single 与
  full）、phases、stats、内存，结果连同每个样本写进 `-Out` 的 `summary.md`。每段测量只在基线的两次校准运行
  相差不超过 5% 时开始，前后各再校准一次。这不是形式：2026-12-19 其他应用活跃时，同一基线二进制的 corpus
  full（single）在一小时内漂移于 106–168 ms，未改动的 tree 执行器在 392–567 ms；刚结束 25 分钟构建之后的
  那一组测量因此作废。校准值必须和表一起读。当晚在空闲机器上的完整运行里，校准全程保持在
  32.2–34.3 / 70.2–76.3 / 103.5–109.8 ms，同二进制对照在 ±1.4% 内。
- 同一脚本的 `-Chain <dir>,<dir>` 把多步对照做成一次运行：`-New` 对 `-Base`，链上的每个目录对它
  前一个，每一步都是完整对照（指纹门、A/B 与同二进制对照、phases、stats、内存），落在 `-Out` 下的
  `1-<name>`、`2-<name>` 里；校准始终跑 `-Base` 的 bench，各步的校准因此可以互相对读。
  `yueshi_frontend_phases` 多一列 `lex_events_fold_ms`（从事件 fold 出 Token 的时间，词法动作自身
  的成本），给静态 lexicon 单独归因。
- 对照双方都从记录了提交号的源码构建，复制保存的旧二进制不能充当基线。`build-perf-msvc/baseline-d4a`
  里的 bench 实际是 static-first 构建，曾让一次对照得出与相对 main 相反的结论。
- `yueshi_frontend_phases` 和 `yueshi_frontend_stats` 分别提供识别/fold/析构分解及规则、分支、rewind、
  capture 计数和记录种类。计数用于解释成本，不能替代时间验收。

#### 阶段指标与决策门槛

覆盖率和基线已固定（2026-12-19，`0d1236a` 的引擎，固定核 7 轮中位数，数据见前端 baseline）：

- `yueshi_frontend_stats` 报告分派计数、FIRST 探测、被跳过规则帧、记录种类和事件种类；
  `yueshi_frontend_phases` 在一次运行里给出两种日志各自的“输出有无 × full/single”识别时间和两个 fold。
- 记录与事件数/Token 基线（corpus 一遍）：链接图里词法 341,221 条记录、3.20 条/Token，语法 1,376,108 条、
  12.89 条/Token、16.05 条/AST 节点，59% 是 repetition/sequence 容器。D2 之后同一遍写的是事件：词法
  280,417 条、2.63 条/Token，语法 958,143 条、8.98 条/Token、11.17 条/AST 节点。语法的 417,965 条 sequence
  记录不再出现，396,465 条带值 repetition 各留一条计数事件（占语法事件的 41%），规则事件 453,793 条和
  选择事件 98,902 条不变。两个阶段都没有“仅诊断”的记录或事件。
- 诊断补记与输出各占多少（capture 识别，corpus）：链接图里词法 120.3 ms 中完整期望集合占 89.9 ms（74.7%），
  写记录占 5.8 ms（4.8%）；语法 76.5 ms 中诊断占 18.7 ms（24.4%），写记录占 25.3 ms（33.1%）；AST fold
  27.9 ms。两者可相加。换成事件之后（同一二进制，single）：写事件在词法占 2.1 ms、在语法占 8.3 ms，每条约
  9 ns，记录是 12–15 ns；语法识别 52.6 → 34.4 ms，AST fold 24.0 → 12.7 ms。
- `diag_none` 的上限（丢弃式探针，同一二进制内比较）：词法识别最多 -80.3%，语法最多 -32.3%。`diag_single`
  已拿到其中 -76.1% 和 -26.3%；剩余约 10 ms（词法 5.2、语法 5.0），约为 single 配置 corpus full 的 9%。
- single 主配置可以测 lex/full 了：同二进制 capture 下 full → single 为 corpus lex -69.8%、parse -13.7%、
  full 212.5 → 116.3 ms（-45.3%），micro full -42.8%；同二进制对照在 ±3% 内。lex 累计分配 -53.1%、
  分配调用 -92.6%，retained 不变。
- D2 的端到端（`frontend_pinned.ps1`，空闲机器）：相对 `6531089`，8 轮 AB/BA、20 次迭代，single 配置下
  corpus lex -10.8%、parse -39.2%、full 105.751 → 73.799 ms（-30.2%），micro full -30.2%；full 策略下
  lex -3.4%、parse -34.3%、full -17.3%，micro full -18.7%。同二进制对照在 ±1.4% 内，校准全程在
  104–110 ms。

- D4b 的三步（`frontend_pinned.ps1 -Chain`，空闲机器）：词法引擎一组（trie、FIRST 表、正规扫描）
  相对 `816ca63`：single 配置下 corpus lex -18.1%（28.714 → 23.508 ms）、full -7.6%，micro lex -16.3%，
  lex-scan -8.5%、expr-dense -2.3%、stat-dispatch -12.0%；full 策略下 lex +8.7%、corpus full +5.6%（第 1 步的
  full 策略段因机器退出待机作废，单独补跑）。静态 lexicon 再相对它：lex -4.9%（Token fold 5.30 → 4.26 ms）、
  full -1.8%，micro lex -4.9%。语法一组（操作符链）再相对它：parse -25.0%（42.889 → 32.149 ms）、
  full -16.3%，lex 0.0%，stat-dispatch -17.2%。累计 single 配置 corpus lex -22.0%、parse -25.1%、
  full 72.659 → 55.318 ms（-23.9%），micro full -21.5%，lex-scan -26.2%、expr-dense -14.2%、
  stat-dispatch -27.5%；full 策略下 lex +4.1%、parse -17.9%、full -4.1%。同二进制对照在 ±0.8% 内
  （0.28 ms 的 recovery 负载与一个微负载最大 2.0%），校准全程在 71–75 ms。D4b 同时报告 corpus lex/full 和
  stat-dispatch。内存独立采样分配调用、实时高水位、事件日志峰值、进程峰值和 AST retained。
- trie 的补记改直线展开（2026-12-21，`f083b3b` 的构建对改后的构建，同一对二进制跑两次
  `frontend_pinned.ps1`）：full 策略下 lex -9.7% / -8.9%（corpus，122.685 → 110.775、113.479 → 103.435 ms），
  micro lex -8.8% / -9.8%，corpus full -5.4% / -6.2%，对照在 1.3% 内；single 配置下 lex -4.0% / -4.2%，
  micro lex -5.0% / -4.4%，corpus full -1.3% / -2.3%，parse 不动。与 D4b 的链相乘，full 策略下 lex 由对
  `816ca63` 的 +4.1% 变为 -5.1% 至 -6.0%，full 由 -4.1% 变为 -9.3% 至 -10.0%；single 配置下 lex -25.1%，
  full -24.8% 至 -25.6%。

继续条件：

- D4 覆盖率提高但时间不变：检查诊断补记和表访问成本，不立即扩大表规模。D4a 已落在这一条上，转向 D2。
- D2 事件数下降且 full 同步下降：已满足（见上），D4b 也已满足（见上）。single 配置下 corpus full 的
  组成（phases 各列，相加 58.2 ms，bench 为 55.3 ms）：词法识别 19.0 ms（无存储 17.4、写 1.6）、
  Token fold 4.1、语法识别 23.1 ms（无存储 19.7、写 3.4）、AST fold 12.0。最大的三块是无存储的语法识别、
  无存储的词法识别和 AST fold；写事件合计 5.0 ms，不再是目标。D4b 留下三件事，补记改成直线展开后
  是两件：full 策略下 lex 的 +8.7% 已收回（见上）；full 策略下一个构建能让
  一个阶段移动约 3%，那一侧 3% 以内的差异不作结论；`diag_none` 的上限要在新引擎上重测，再决定 D1。
- 无存储识别的 37 ms 在 2026-12-21 拆开了（采样剖析，方法与数字见前端 baseline）：single 策略的失败
  记录 9.1 ms、cut 作用域 6.6 ms、规则帧 6.7 ms、`rule_entity` 的静态初始化守卫 3.4 ms，合计 25.8 ms
  （70%）；真正的分发是 alternation 4.9、repetition 2.6、操作符链 2.5、sequence 0.5、trie 0.15，共
  10.6 ms（29%）。其中三件是文法用不上的记账：yueshi 没有 cut/commit/attempt，每个 alternation、
  repetition 和谓词仍开一个 cut 作用域，`init_cut` 里的 `push_back` 占这一项的七成；每次规则求值都查一次
  `rule_entity` 的局部 static 守卫；single 策略下每个失败的叶子都问 `records_failure_at`，比规则里已有的
  更远的才构造并保存。12-19 的丢弃式探针把诊断估成词法 18%、语法 8%，剖析按实际执行的指令读到 32%
  和 18%。按大小，下一步依次是：文法到不了 cut 时不开 cut 作用域（上限 6.6 ms）；D1 在 single 侧的
  做法（上限 9.1 ms，探针要在新引擎上重测）；`rule_entity` 改成常量初始化或命名空间作用域的
  `inline const`（上限 3.4 ms）。
- 入口级 `CaptureCutFree` 已于 2026-12-22 落地。cut 效应与 `capture_reaches_lr` 共用一次可达图遍历，
  规则节点使用纯模板特化，避免第二次全图分析和递归 lambda 在 Lua 上造成 `C1202`/模板深度超限；
  `tok` 内若有规则引用则保守回退。以 `2dd7df3` 为基线的固定核 8 轮 AB/BA、20 次迭代中，single 的
  corpus lex -12.3%、parse -4.3%、full 56.991 → 52.677 ms（-7.6%），full 策略三者分别为 -1.9%、
  -2.8%、-2.0%；corpus 同二进制对照不超过 0.4%，351 行语义与诊断指纹一致。single micro full -9.6%，
  lex-scan/expr-dense/stat-dispatch 分别 -12.1%/-10.0%/-8.8%。full 累计分配仅 -0.3%、分配调用
  -0.7%、retained 不变，工作集峰值基本不变；本轮私有提交峰值 -7.0%。详细口径见前端 baseline。
  随后进入静态 Body/RuleEntity、轻量规则帧和 D1。
- 常量 Body/RuleEntity 的第一步已落地：常量且无 recovery 的实体改用命名空间 `inline const`，动态
  body/recovery 保留按需初始化，capture 的通用 Body 路径复用同一个常量探测。相对 `648e0b6` 的固定核
  8 轮 AB/BA、20 次迭代中，single corpus full 64.700 → 60.923 ms（-5.8%），parse -5.0%，lex 0.0%，
  同二进制 corpus 对照在 1.1% 内；full 策略 corpus full -0.6%，处于本轮噪声范围。定向负载并不一致：
  lex-scan +7.9%、expr-dense -2.3%、stat-dispatch -7.2%，micro full -0.2%，因此收益按 corpus 主负载
  记录，不把 full 策略或每个微负载都宣称为提速。351 行语义与诊断指纹一致，核心 289 个测试通过。
  原始数据在 `build-perf-msvc/static-pinned/summary.md`。
- 轻量 `DiagnosticFrame` 的第二步已完成。非 LR、cut-free 的 full/single 规则只保存一份工作摘要和 quiet
  状态，不再进入 LR 栈或合并 working/history；LR/tracked 保留原协议，诊断 GC 同时覆盖轻量工作帧与
  LR history。相对上述静态阶段的固定核 8 轮 AB/BA、20 次迭代中，single corpus lex/parse/full 分别
  -13.0%/-6.3%/-9.2%（full 62.406 → 56.640 ms），corpus 对照最大 2.5%；full 策略 full -2.5%
  （对照 -0.9%）。single micro full -8.6%，lex-scan/expr-dense/stat-dispatch 分别
  -11.0%/-11.1%/-7.3%。核心 289 个测试、351 行指纹一致。原始数据在
  `build-perf-msvc/light-pinned/summary.md`。
- D1 的 `diag_none` 与 yueshi 失败重算已落地。相对 `648e0b6` 的同协议对照中，single corpus
  lex/parse/full 分别 -57.0%/-9.3%/-43.2%（full 57.258 → 32.540 ms），full 策略三者分别
  -91.8%/-6.6%/-80.0%（full 161.465 → 32.363 ms）；corpus 同二进制对照不超过 1.0%。single
  micro full -47.4%，full 策略 -79.4%；三个定向负载在 single 下分别 -38.4%/-40.3%/-43.8%。
  库级无存储识别 single → none 在词法为 13.294 → 4.440 ms，语法为 16.447 → 7.799 ms。
  2000 次迭代的错误负载对照中，error-syntax 在 single/full 下分别 -16.5%/-63.6%，短小的
  error-lex 则分别 +58.3%/+8.6%（0.018 → 0.029、0.082 → 0.088 ms），第二次识别的边界清楚。
  single full 累计分配 +4.2%，full 策略累计分配 -38.7%，retained 均不变；single 的额外
  Context 固定成本为每文件 22,936 字节、8 次分配，是后续延迟初始化候选。ALL_BUILD、CTest 34/34、
  核心 292 个测试和 351 行指纹全部通过。完整数据在 `build-perf-msvc/d1-pinned/summary.md`
  及前端 baseline。Context 构造分配的延迟化仍作为独立候选，随后先完成下述静态循环计划。
- 静态循环扩展（2026-12-22）按 `SeparatedListPlan → RuleLoopPlan → RegularScanPlan` 落地，不改
  RULE/ACT。分隔列表与 fold 共用 `SeparatedListShape`，rest 预留首元素槽位并由 `list_of` 复用；
  规则循环复用共享 cut-free 规则体和 `CaptureRulePlan`；整体正规扫描只用于一字节连续输入、无
  skipper、常量 void 规则体的 cut-free sparse `diag_none`，full/single 保持通用诊断路径。设计边界
  见 DESIGN 4.3.3。核心 294 个测试、107,216 条断言，前端 10 个测试、兼容/corpus 81 个测试，
  ALL_BUILD 与 CTest 34/34 通过；新增 `list-dense`、`numeral-dense` 后，369 行语义与诊断指纹
  全部一致。原始数据在 `build-perf-msvc/static-loops-pinned/summary.md`。
- 上述静态循环的固定核 8 轮 AB/BA、20 次迭代结果（基线是 `3030f70` 加同一份负载定义）：

  | single 配置 | base → new ms | 变化 | 同二进制对照 |
  |---|---:|---:|---:|
  | corpus lex | 8.707 → 8.243 | -5.3% | +0.6% |
  | corpus parse | 30.035 → 29.637 | -1.3% | +0.1% |
  | corpus full | 30.684 → 29.885 | -2.6% | +1.3% |
  | `stat-dispatch` full | 4.076 → 3.829 | -6.1% | -0.9% |
  | `list-dense` full | 3.334 → 3.344 | +0.3% | -0.5% |
  | `numeral-dense` full | 1.159 → 1.057 | -8.8% | +2.2% |

  full 策略 corpus lex 同样 -5.3%（对照 -1.9%），full 30.856 → 29.782 ms（-3.5%）但同二进制
  对照为 -3.0%，所以 full 策略总时间收益记为未证实。`lex-scan`/`expr-dense` 分别为 -1.5%/-0.8%，
  也在各自噪声范围内。分隔列表没有可辨认的时间收益，保留它是因为下述确定的临时分配减少；
  不继续扩大其形状或压缩单条事件。新一轮 corpus phases 的 none 识别为词法 3.899 ms、语法
  7.263 ms，AST event fold 12.867 ms，后续时间优化仍以语法执行与 fold 为主。
- 静态循环的独立分配采样确认列表复用是内存优化：`list-dense` 累计分配 4,657,964 →
  4,593,452 字节（-64,512），调用 1,721 → 1,657（-64），恰好对应 32 组参数/表达式列表；
  实时高水位、retained 661,686 和 AST 列表容量 304,128 均不变。corpus single 累计分配
  37,265,348 → 37,172,692 字节、调用 72,188 → 68,479，full 策略也减少同样的 92,656 字节和
  3,709 次调用；两侧 retained 都是 5,246,033，实时高水位不变。`numeral-dense` 的分配指标
  不变，说明正规扫描是时间优化。进程峰值只作独立样本，不把波动归因于这些计划。
- 后续按上述成本分解评估 AST fold/AstList、热事件压缩及 LR 图的局部 sparse 适配，不沿用旧探针的
  9% 上限。热事件的当前候选是 checked 32 位位置加静态 kind/flags 移除后的 16 字节布局，见 E 节。
- 静态 ACT continuation 的 capture-only 实验已验证并保留。普通 sequence（含 `SeparatedListFold`）的
  多值 ACT 改为逐项 fold、值留在当前栈帧、最终直接调用 ACT，不再先物化参数 tuple；其他 tuple、chain、
  tree fold 和全部容器/AST 类型不变。相对独立构建的 `18984d4`，固定核 8 轮 AB/BA、20 次迭代中，
  single corpus full 30.637 → 30.627 ms（0.0%，对照 +0.7%），full 策略 28.811 → 28.631 ms（-0.6%，
  对照 -1.6%）。补充的 7 轮配对 phases 中，AST event fold 11.701 → 11.409 ms（-2.50%），同二进制对照
  为 11.412 → 11.488 ms（+0.67%）；`parse_events` 的变化分别为 +0.70% 与 +0.60%。累计分配、分配调用、
  实时高水位、retained 和列表容量均不变。该收益通过本阶段保留门槛，但不外推为端到端提速；tuple 物化只占
  fold 的小部分，后续 fold 优化应转向实际容器/值构造与 ACT 工作。369 行指纹一致，CTest 34/34、核心
  297 个测试及 107,488 条断言通过。详细口径见前端 baseline；原始结果在
  `build-perf-msvc/fold-continuation-pinned`、`fold-continuation-extra` 和 `fold-continuation-control`。
- 直接列表 fold 与语义容器复用已完成。`x >> *(sep >> x)` / `x >> +(sep >> x)` 的 ACT 现在可以
  接收单个 `std::vector<T>`；旧 first/rest 签名优先保留，tree/capture 都支持两种形式。直接路径先把
  首元素留在局部量，读到 repetition count 后一次 `reserve(count + 1)`，移动首元素并逐项追加，不再
  构造 rest vector 或做头部插入。yueshi 的 `explist` / `namelist` 使用新签名；`fieldlist` 因存在
  额外尾项仍走旧路径。FuncBody、if、for、局部声明、函数名和赋值动作按已知数量 reserve；`block`
  直接移入 stats 并原地过滤，operator chain 直接以已有 first/rest 局部量调用 ACT，删除临时二元 tuple。
  没有引入 `peg::List`、builder、事件预扫描或识别期 ACT。
- 本轮基线是上一节 continuation 工作区，二进制保存在 `build-perf-msvc/list-fold-base-bin`；8 轮
  AB/BA、20 次迭代结果：single corpus parse 28.382 → 27.027 ms（-4.8%，对照 +0.8%），full
  28.166 → 27.555 ms（-2.2%，对照 +0.7%）；micro parse/full 分别 -3.9%/-1.7%，对照
  +1.0%/+0.9%。full 策略 corpus parse -1.9%（对照 +0.8%），full -1.3%（对照 -1.0%），所以
  full 策略总时间改善不单独宣称。补充 16 轮、100 次迭代的定向复测中，`stat-dispatch` +2.18%
  而同二进制对照 -4.50%，不能归为稳定回退；`list-dense` -0.94%（对照 +1.01%）。
- 7 轮配对 phases（corpus 5 次迭代）显示 AST event fold 11.522 → 10.107 ms（-12.28%，对照
  -0.53%），parse_events +0.67%（对照 +3.02%）。收益来自 fold 和语义构造，事件数量与识别计划不变。
- 内存收益在 single 和 full 策略中逐项相同：corpus full 累计分配减少 576,285 字节（single
  37,172,692 → 36,596,407，-1.6%），分配调用减少 6,690（68,479 → 61,789，-9.8%），实时高水位
  减少 18,927 字节，retained 减少 20,235 字节。`list-dense` 累计分配 4,593,452 → 4,307,308
  （-6.2%）、调用 1,657 → 1,293（-22.0%）、retained 661,686 → 622,806（-5.9%）。
- 新增的列表所有权计数给出 corpus：元素 754,743 字节、容量 766,567、浪费 11,824、26,337 个列表、
  22,866 个非空存储块；原容量为 786,724。`list-dense` 的元素和容量均为 265,248，浪费为 0，
  共 290 个列表和 257 个非空块。可见精确预留已经消除了目标负载的容量浪费，corpus 剩余浪费只有
  容量的约 1.5%，不支持全面 AstList/arena 列表迁移。分配器块元数据仍由独立分配插桩观察，vector
  内嵌头没有重复计为列表块开销。原始结果在 `build-perf-msvc/list-fold-pinned`、`list-fold-extra`
  和 `list-fold-ownership`。核心 299 个测试、107,645 条断言，前端 10 个测试、173 条断言，
  兼容/corpus 81 个测试、1,884 条断言，ALL_BUILD、CTest 34/34 和 369 行指纹全部通过。
- fold 的下一阶段不再扩张 tuple 模板。识别与语义融合的候选是显式 pure BUILD、输出事务和
  分支延迟异常；普通 ACT 仍只服务最终接受路径，详细设计见
  [EAGER_SEMANTICS.md](EAGER_SEMANTICS.md)。当前已实现的直接生成限于最终事件与容器。操作符链
  Rest 若需精确预留，应先证明其成本超过新增计数或预扫描，不借用本轮列表结果外推。

每次交付先通过 `ALL_BUILD`、完整 CTest，以及 tree、capture、capture+diag-single 的 corpus/micro/error/
recovery 语义和各自诊断指纹。正确性包括消费位置、full/single 期望、动作最终路径执行和预期失败，而不只
比较 AST 根节点；测试覆盖重叠前缀、nullable、未知谓词、cut/Abort、matcher 回退、动作异常和 LR 回退。
full 的时间与内存仍单独记录；若某优化用 full 成本换取 single 收益，必须同时给出两组同轮数据，不能只
报告有利的一组。

### 5.2 独立内存采样

`yueshi_frontend_memory` 和未插桩的 `yueshi_frontend_rss` 分别统计分配请求与 Windows 进程峰值。
每个阶段/负载使用独立进程；AST S-expression 和指纹只在吞吐/正确性程序中生成，避免调试字符串
污染峰值。内存主对照同样使用 single，且词法、完整编译和错误路径都要应用该策略；full 另行采样。
严格手写同 AST 参照可以直接比较累计分配、分配调用、实时高水位、retained 和进程峰值。官方 Lua
对照另用 `lua_Alloc` 统计 C 核心分配，并在独立未插桩程序中查询同一 Windows 进程峰值；它的 retained
包含 Lua state/Proto，不与 AST retained 直接判等，分配器覆盖范围也与全局 `new` 不同。方法见
[前端 baseline](../test/perf/FRONTEND_BASELINE.md)。

通用 `peglib_bench` 需要加入同口径内存覆盖，至少包括 JSON、算术回溯、LR、memo 重用和诊断负载。
还应增加算法计数：规则求值、有效 memo 命中、摘要合并、capture 回滚、最终节点与丢弃节点。
计数和 allocation 插桩均不进入普通计时构建。

每个保留的改动必须满足：

- 现有及新增语义测试通过，覆盖 memo、LR、cut、异常、skipper、流式输入、诊断和恢复中已支持的部分；
- Token/AST/诊断指纹、消费位置和预期失败一致；
- 动作只在最终路径执行，move-only AST、异常和列表形状不变；
- 同一 MSVC、相同输入、交替测量，同时报告 full 与定向微基准；
- 报告累计分配、实时高水位、进程峰值和返回对象保留量；
- 时间或内存出现明显取舍时记录适用边界，不以单一微基准决定保留。

## 6. 分阶段实施

A–C 已完成第一轮实验，D 是已经完成的执行顺序，E 给出下一阶段候选，F 保留长期能力迁移。前面的 capture、LR 和诊断原型仍是
后续工作的基础；局部轻量帧、FIRST 和标量循环的结果由 full 时间及内存共同判断。

### A. 分解不可压缩成本与算法计数

在真实 Lua 前端分别测量：无 TreeNode/Token 的词法识别、现有 Token fold、无 AST fold 的 capture
识别、AST fold 和 AST 析构。另报规则求值、活动链访问/深度、失败分支、capture 回滚、最终记录和
丢弃记录。计时构建不启用计数或分配插桩；AST 指纹和 S-expression 仍在独立程序或计时区外生成。

这一阶段要回答词法、PEG 执行和 AST 各自能否进入最终时间预算。增加无输出识别入口时必须保持
原诊断、消费位置、cut/Abort 和 matcher 调用语义；不能只测一个更弱文法的快速成功路径。

### B. 统一静态计划、确定性循环与 cut 能力

将分散的 FIRST、left-edge、LR 和输出trait整理为可组合的 RulePlan 信息：nullable、FIRST、是否包含
cut/recover/matcher、是否产生值、regular/operator-loop 形状及所需 capture 形状。RulePlan 首先是共享的
编译期分析接口，不为了引入 IR 而增加运行期分派；它也是后续显式 IR/AOT 的能力描述来源。

第一步实现保持原 capture/fold 形状的循环入口计划：只对 `ops >> operand` 形式的二元 sequence
重复后缀计算 FIRST；首部分已知且非 nullable 时先做预检，不可能进入下一轮则补记同等期望并直接结束，
避免为预期失败的一轮建立再回滚 sequence/alternation 记录。大型递归规则不在每个重复入口展开全图
FIRST，留待可缓存的 RulePlan。随后识别 `operand >> *((ops) >> operand)`，让操作符循环只在当前 Token 可能属于
ops 时进入后缀。跨层 precedence climbing 是独立实验，不能因 Lua 的优先级表存在就跳过结合性、动作
顺序、失败位置和最长匹配证明。

无 cut 且内部没有无界 repetition 的 alternation/predicate 通过 `if constexpr` 删除作用域建立和清理；
matcher 默认视为能力未知，规则引用只展开当前一层，嵌套与递归边界保守保留。内部 repetition
可能推进 floor，而外层选择/谓词仍需回退到自身起点，因此这种组合必须保留外层作用域。
sparse 入口再做一次完整可达图分析：无 cut/commit/attempt 和未知能力时选择 `CaptureCutFree`，
连 repetition 作用域与 `iteration_matched()` 也编译移除。capture 没有完成规则 memo 和相应 sweep，
识别期只有 `Context::cut()` 会直接释放分页输入，因此该模式下 floor 不可观察；含未知能力或可达 LR
的入口保留 tracked 协议。诊断 full/single、cut/Abort、matcher 调用次数、
分页输入和成功后可观察错误状态都必须对照。

### C. Token 所有权、词法扫描与稀疏输出

Token 侧按三个可独立回退的步骤推进：消费式 fold 将字符串移动进 AST；用 id、span、数值联合体和
文本引用/缓冲区索引构成紧凑 Token；名字扫描后用长度和首字符分派关键字，运算符由通用 literal/trie
计划处理。源码借用必须由返回对象的所有权支持。全量 pull-streaming 排在紧凑 Token 之后，因为任意
PEG 回溯和 fold 仍要求可重读输入。

词法主线把 set/range/literal/可分析 pred/repetition 编译成紧凑标量循环，把可证明互斥的 token 分支
按首终结符或短前缀分派，成功 token 只形成 fold 所需的最小输出记录。ACT 只在最终接受路径执行；
复杂 matcher、无法证明的回溯组合继续使用兼容执行器。库提供通用扫描计划，Lua 的 TokenID 分类留在
词法转换函数中，不把某个语言的映射硬编码进引擎。

首个实现已覆盖消费式 fold、40 字节 Token 和单元素 void 叶子的 `*` / `+` 扫描循环。消费入口显式选择，
普通 `parse_ast` 保留输入；名字/字符串动作通过 `fold_value_at` 直接取得 const 或消费引用。lexer rewind
减少 15.9%，最终 capture 不变，但 AB/BA 平衡对照没有证明扫描循环的时间收益（lex -0.5%、full 0.0%）。
Token retained 降低 37.0%，full 累计分配/实时高水位降低 3.5%/5.2%，工作集/私有提交峰值降低 2.7%/3.1%；
相应 corpus full 时间为 +2.8%，属于内存与时间的取舍。早期 ABAB 测量的 ±10% 结论因顺序偏差撤回，
paired 脚本已改为 AB/BA，并增加同二进制噪声对照。详细口径见前端 baseline；后续词法重点仍是规则/
分支分派和诊断传输，不能仅凭标量循环或 rewind 计数推断已达到手写扫描器。

普通 capture 的下一阶段从缩小单条记录转向减少最终图与二次遍历：确定性规则使用扁平的值叶子、
winner、repetition 范围/计数和必要规则边界，fold 由静态计划驱动。sequence、透明规则和纯控制包装不再
默认拥有完整父子链节点，复杂 LR 保留共享子树图。不能假设 ACT 纯净而提前执行；若需要语义值随识别
构造，必须增加显式 pure-action 能力或继续使用可回滚的延迟事件。

AST arena/index 输出主要依据 fold、分配次数、retained 和缓存行为验收，不以析构单独决策。当前
`AstDocument` 持有 TextStore 和按类型分块的稳定 payload，`AstNode` 直接保存 pointer variant，不再需要
独立 AstSlot。AST 列表仍使用 `std::vector`；`memory_usage()` 按需分解文本、payload、列表容量与 arena
开销。选择性 memo 只保留给真实存在重复求值且需要渐进保证的规则。

每个阶段使用相同 Token/AST/诊断指纹验收。先把 corpus full 降到 100 ms 内，再冲击 25–30 ms；
严格同输出比较仍另建同 Token、同 AST 的手写参照。

### D. 已完成的执行顺序

第一轮 Token/扫描实验给出了明确的成本边界：删除约 23 万次 lexer rewind 没有产生可见 full 收益；
消费 fold 只移除 965 次 AST 文本分配，新增的长文本 Token 对象分配又抵消了总调用次数的下降；parser
仍保留 1,376,108 条最终记录。与此同时，lexer 每次
corpus 仍有 657,570 次规则求值和 2,563,599 次 alternation 失败，约每 Token 6.2 次规则求值、24 次分支
失败。后续按以下顺序处理，不再扩大局部叶子预检或微调 Token 内联布局。

本阶段定义为“确定性识别 + 稀疏语义输出”。D3 已落地（见第 7 节），D1 最初暂缓，执行顺序为：

```text
共用静态分析
  → D4a：字符/Token 分派垂直切片
  → D2：非 LR 区域的稀疏事件与游标 fold
  → D4b：literal/trie、正规扫描和静态 lexicon
```

上述顺序完成后，又依次落地 cut-free 入口、静态 Body/RuleEntity、轻量诊断帧和 D1。D1 的失败重算
只用于 yueshi 明确选择的 capture 路径，普通库入口不自动重试。

本阶段继续保持单遍识别和现有 full/single 诊断契约。Lua 的词法和语法 RULE、ACT 保持原样：trivia 规则、
`token` 的分支顺序和 `+token` 循环都不为性能改写，它们的成本由引擎的确定性分派和稀疏事件消除。手工
改写文法只作为对照实验，用来估计自动计划的上限。5.1 的度量已补齐（2026-12-19）：分派计数、FIRST 探测、
被跳过规则帧、记录种类、诊断与记录各占的时间、`diag_none` 的上限，以及覆盖 lex/full/错误路径的
full/single 语义与诊断指纹。D2 已在此之后落地：非 LR 文法的事件与游标 fold，见 D2 一节；D4b 也已落地，见 D4。

以下各节按编号排列，不代表执行顺序。

#### D1. 无诊断成功路径，失败时重算诊断（已落地）

静态初始化和轻量帧之后，D1 已按原能力边界落地。2026-12-19 的丢弃式探针只保留为历史依据：
当时 full → none 的词法/语法识别上限分别为 80.3%/32.3%，single 已取得其中 76.1%/26.3%；这些数字
不再用于估算新引擎的收益。新探针在 cut-free sparse、轻量帧下直接比较 single 与 none 的无存储识别，
并分别测量完整前端的 single/full 成功路径和失败重算路径。

实现分为三层：

- `diag_none` 是显式 Context 策略，不承诺 `expected()` / `take_error()` 内容。失败记录、lazy producer、
  quiet、摘要 merge/absorb 通过类型策略编译移除；cut、位置回溯、matcher 和识别控制流不变。
- 非 LR、cut-free 的普通规则在 none 下使用 bare 包装，不建立诊断帧或 LR 帧。full/single 使用上一步的轻量 `DiagnosticFrame`。tracked/LR 和专用回退保留各自能力边界。`recognize_capture` 提供
  不 fold、不执行 ACT 的纯识别入口，现有 `parse_ast_capture` 和 full/single 默认策略保持可用。
- yueshi 的 capture 词法与语法第一遍使用 `diag_none`，PEG 成功时按原时点 fold Token/AST，再检查 EOS。
  识别失败或未消费到 EOS 时，用 fresh Context 和请求的 Diag 做第二遍纯识别：默认 full 重建完整期望
  集合，显式 single 重建单项期望。库不对任意文法自动重试；yueshi 只在其 matcher/predicate 可重放的
  边界内采用该策略。Lua 的 RULE/ACT 未修改。

第一遍 fold 中的 `EscapeError` 和其他动作异常直接走原异常路径，不触发重算；第二遍不 fold，因此
不会重复 ACT、AST 分配或动作异常。有效输入的 Token/AST/消费位置一致，错误输入的 full/single 诊断由
对应策略的第二遍恢复，recovery 诊断不属于这条快路径。

验收要求：

- full/single 原入口、cut/Abort、LR、quiet、matcher 成功路径调用语义不变；
- none 在连续、分页和 tree/capture 识别中保持结果与消费位置，且不生成期望或执行 lazy producer；
- 纯识别与 tree 的 full/single 诊断一致、动作计数为零；yueshi 重算与 tree 一遍诊断逐字一致；
- 使用固定核 8 轮 AB/BA、20 次迭代及同二进制噪声对照，分别报告成功 corpus、micro、错误输入的
  额外成本、分配和进程内存。端到端结果见前端 baseline 的 D1 记录。独立 `lex` 基准经过
  `BasicTokenizer`，因此包含 D1；独立 `parse` 基准直接调用 `parse_ast_capture`，保留库级单遍
  full/single 作为对照。`compile_source` 的 `full` 经过 `BasicParser`，使用 none 成功路径与失败
  重算；phases 的 none 识别列提供同库入口的 parser 增量。`full` 与这些独立阶段不是同一调用路径，
  不把它们的绝对时间简单相加。

#### D2. 稀疏语义 capture，减少最终图和 fold 遍历（已落地）

把识别结构转换为 4.6 的静态计划驱动语义事件：值叶子记录源范围，带 ACT 的规则保留必要边界，
alternation 保存 winner，repetition 保存计数。void sequence、透明规则和纯控制包装不再默认形成完整父子
链节点；fold 换成 4.7 的前进游标读取连续事件。

首个能力边界按 start 的可达规则图选择执行器：不含左递归的区域使用稀疏事件，含左递归的规则继续使用现有
共享 seed 图和回滚协议；首版不做事件流与 LR 图的双向适配。先在小型非 LR 文法验证事件范围、空 repetition、
optional、透明规则和动作顺序（`capture_events_test.cpp`），再接入 yueshi lexer 与 parser 的现有 RULE。LR、
skipper、recovery 保持现有能力边界。

这一阶段的首要指标是最终事件数/Token、parser capture 识别时间和 AST fold 时间，其次才是单条记录字节数。
2026-12-19 落地，相对 `6531089`（数据见 5.1 与前端 baseline）：

- 事件数：语法 12.89 → 8.98 条/Token（11.17 条/AST 节点），词法 3.20 → 2.63 条/Token。语法的 sequence 记录
  全部消失，带值 repetition 各留一条计数事件（396,465 条，占语法事件的 41%）。
- 同一二进制内两种日志对照（single）：语法识别 52.6 → 34.4 ms（-34.6%），其中写输出 21.2 → 8.3 ms；
  AST fold 24.0 → 12.7 ms（-47.1%）；词法识别 27.4 → 24.3 ms（-11.4%）。
- 端到端（8 轮 AB/BA，空闲机器）：single 配置下 corpus full 105.8 → 73.8 ms（-30.2%），parse -39.2%，
  lex -10.8%；full 策略下 full -17.3%，parse -34.3%。corpus full 首次低于 100 ms。
- 内存（corpus，capture，single）：full 累计分配 82,100,288 → 52,884,091 字节（-35.6%），分配调用 -2.5%，
  实时高水位 -38.0%，retained 不变。
- 351 个指纹比较（117 行 × tree、capture、capture+single）的语义与诊断全部一致；ALL_BUILD 无警告，CTest 34/34，`peglib_test` 270 个用例、
  40,870 条断言；`parser.cpp` 的编译时间从 60 s 到 75 s。

与原计划的两处出入：void body 无 ACT 的规则不写“最小规则事件”，它的值是默认构造的，无事可记；执行器不是
另一份实现，同一组 `capture_*` 函数按 `CaptureContext<Ctx, Sparse>` 选择输出，FIRST、选择表、诊断和前缀
共用计划在两种日志下是同一份代码。数字来自 `frontend_pinned.ps1` 在空闲机器上的一次完整运行：校准
全程在 104–110 ms（full），同二进制对照在 ±1.4% 内。

#### D3. 统一 TokenStream 与 AstDocument 的文本所有权（已落地）

`Name -> 字段/goto/函数名/局部变量` 的二次字符串复制已消除：AST 文本是共享 `TextStore` 上的视图，
不再拥有 `std::string`。结构为：

```text
TokenStream { source, tokens, decoded_text_arena }
Token      { id, source_span, integer/floating/text_id }
AstDocument{ text_owner, nodes, root }
TextRef    { offset, length } 或 StringId
```

名字和无转义文本直接引用源码，只有需要解码的内容进入连续 arena；AST 传递 TextRef/StringId，避免每个
名字和每次 AST 变换复制字符串。`tokenize_stream()` 返回拥有源码的 TokenStream，旧 `tokenize()` 与
`Parser(vector<Token>)` 保留为物化兼容适配层。返回 AstDocument 才能维持当前 AST 的所有权契约，裸
string_view 不得指向已销毁的 Tokenizer。验收覆盖空字节、长文本、转义、移动后的所有权和独立 tokenize
生命周期。实测见第 7 节。

#### D4. 确定性分派

D4 分两步：D4a 在 D2 之前，D4b 在 D2 之后。

D4a 落实 4.2 的共用静态计划和 4.5 的 ChoicePlan：实现 StaticInfo、谓词分类 trait、四种决策结果与有界
表后端，接入现有 token、ops、stat RULE。首版保持现有 capture 输出，独立验收；corpus lex/full 与
stat-dispatch 同时报告，并带 tree 对 capture 的 full/single 诊断对照。D4a 已实现并合入 main，
实测见第 7 节。

D4b 落地的是四个确定性计划和一份静态 lexicon，没有改任何 RULE 或 ACT（形状与等价论证见 4.5 与
DESIGN 4.3.3）：

- literal trie：全由字面量组成的 alternation（yueshi 的 `ops`、`linebreak`）。每个节点一行 256 项的
  next 表，补记只走到胜出者、第一条不被保留就停，只对 8 位元素的输入启用。把字面量逐个传参、每次
  遍历全部字面量的第一版比它要替代的选择计划还慢，测量后重做（前端 baseline，2026-12-20）。补记是
  一段直线：每个字面量一处上限检查、一处失败判定和一处记录调用，按下标查记录调用的比较链在
  full 策略下让 lex 多 9%（前端 baseline，2026-12-21）。
- FIRST 表：只给 8 位字符的长链（`token` 47 个叶子、`ops` 33 个、`lexer`）；TokenID 的 alternation
  最多 6 个分支，留在比较链。
- 正规扫描：单叶子 `*` / `+` 的指针循环，以及 `*(A… | S)` 对只有尾分支匹配的元素的扫描（短字符串
  的 body）。初版不做整个 `numeral` 的扫描，后续 `RegularScanPlan` 扩展见 DESIGN 4.3.3。
- 操作符循环：单层与跨层是同一个计划，yueshi 的 `or_exp` 起十级合成一个循环。
- 静态 lexicon：`name_token()` / `operator_token()` 不再查 `std::map`；它是语义转换优化，在链式
  对照里单独占一步。

原计划里的“关键字长度分派”在 yueshi 里就是静态 lexicon 的长度优先比较：关键字不在识别期分类，
`name` 规则之后由动作查表。任意 `pred(lambda)` 仍不能自动推导字符类别；分类只来自谓词类型的
additive trait，未标注谓词保守回退。AOT 与 SIMD 只展开这些已验证计划，暂不单独作为收益来源。

D4b 已实现（2026-12-20），数据见 5.1 与前端 baseline。

### E. 下一阶段：紧凑事件与即时语义值（设计，未实施）

详细设计、正确性论证和停止门槛见 [即时语义值与延迟副作用](EAGER_SEMANTICS.md)。后续不再扩张
局部 FIRST 预检、tuple continuation 或列表类型，按以下顺序验证：

1. **严格参照与成本分解**：补同 StreamToken、同 AstDocument 的手写 Lua parser，区分事件遍历、
   ACT 实际工作和 arena 分配。最新 single corpus full 27.555 ms 已进入原 25–30 ms 工程区间，
   新结构必须由稳定配对收益证明，不能只用事件数或官方 Lua 的不同输出比值判断。
2. **16 字节热事件**：release fold 已由静态类型决定 kind，flags 当前恒零；研究 checked 32 位
   source span、移除热路径 kind/flags，保留 `subtree_end` 和 chain 所需位置。Debug/Stats 用
   sidecar 或独立布局，超过 32 位位置的输入选择 64 位日志。按现有最终事件量，有效载荷写入可
   减少 parser 3,429,192 字节、lexer 2,243,336 字节；容量、峰值和累计分配另行实测，不影响
   AST retained，也不预先承诺提速。
3. **即时语义值**：只给显式 pure BUILD 开放，配套输出事务和分支延迟异常。公共前缀 P 在
   suffix 试探期间保持不消费，胜出后才移动给 ACT；operator chain 携带各层 first/rest。首版
   限于非 LR、cut-free、只读连续输入、diag_none 和全图支持，full/single 沿用 capture 或失败
   重算。先小型差分，再 `ParserMode::eager`，没有 corpus 稳定收益就停止。
4. **AstArena 快路径**：把当前 `vector<vector<T>>` 的 block 选择与内层 emplace 和原始 slab
   指针推进做独立对照。该改动作用于 ACT 的真实工作，也可为即时值提供逆序撤销；与语义融合
   分开计时，避免收益归因混合。
5. **即时 lexer**：parser 路线成立后再让 `+token` 直接形成 Token vector，TextStore 纳入事务，
   EscapeError 走分支延迟异常，独立验收词法时间和内存。

即时值不引入 `std::any`、运行时 value arena 或第二套 FIRST/文法判定。首版不做 eager/event
混合边界，不把 LR、skipper、recovery、ConsumingFold 纳入实验。AOT/SIMD 仍只展开已验证的
静态计划。

### F. 默认策略、完整能力、AOT 与 SIMD

在语义覆盖和收益稳定后决定哪些场景可以默认使用快速计划，并逐项覆盖 recovery、skipper、流式输入
与公开树物化。未覆盖组合保留兼容入口，默认行为迁移与实验入口分开处理。AOT 推荐路线仍是：

```text
现有 C++ 文法 -> Clang 提取类型和表达式 -> 生成专用 C++
             -> 普通 C++ 编译器 -> 静态库或动态库
```

AOT 用于展开已经验证的规则计划，不直接实现机器码后端。当前文法已主要实例化为 C++ 模板，单纯
把模板改写为生成的 C++ 不会自动删除 capture、诊断、回溯和分配。SIMD 用于 profile 证明的标识符、
数字、空白、引号/转义和长括号扫描，保留标量回退并验证尾块和非 ASCII 边界。任意 pred(lambda)
的字符类别无法自动推导；需要 SIMD 时可增加可分析的 character-class API，未标注谓词仍走标量计划。
二者都服务于已经简化的执行模型，不是独立的数量级收益承诺。

## 7. 当前保留的实验结论

- 初版最小 capture 执行器已在 MSVC Release 通过 Lua 全语料 Token/AST/诊断指纹对照。相同二进制的
  7 轮固定处理器交替测量中，corpus parse 591.7 → 442.3 ms（-25.2%），micro parse 113.2 → 69.7 ms
  （-38.4%），corpus full -11.6%。parser 的 2,139,336 个 TreeNode 和 164,605 个最终 memo
  均降为 0；词法与 recovery 不经过 capture。
- 初版 capture 的活动帧 seed/grow 已覆盖直接、间接和互递归，并通过最长结果、零宽不动点、cut/Abort、
  full/single 诊断、动作顺序、长链和 growth 中异常的对照。当时 5000 项左递归链 full 提速 60.2%，
  但进程工作集/私有提交峰值增加 6.9%/18.6%，说明 TreeNode 为 0 不能代表内存收益。
- 后续插桩确认 vector 扩容重叠和被替换的 seed 根是主要日志成本。256 项分块、可回滚的共享兄弟链接，
  以及可证明形状的 base/suffix 循环已将最终 29,999 条记录全部保持可达，日志高水位从初版 3.277 MB
  降至 1.494 MB。最终七轮同机对照中，full 6.915 → 1.652 ms（-76.1%），single 7.075 → 1.640 ms
  （-76.8%）；独立进程采样中 full 工作集/私有提交峰值下降 18.2%/17.0%，single 下降
  16.5%/22.7%。`std::deque` 虽降低峰值却慢约 45–50%，未采用；各阶段数据和适用边界见通用
  baseline。
- 当前分段 capture 的七轮 Lua 对照为 corpus parse 469.4 → 366.5 ms（-21.9%）、micro parse
  90.2 → 57.7 ms（-36.1%），corpus/micro full 分别 -10.5%/-17.7%；所有 Token/AST/诊断指纹
  一致。corpus parse 累计分配 360.4 → 97.6 MB，分配次数 5,172,086 → 213,806，实时高水位
  20.20 → 7.56 MB，AST 保留量相同；未插桩进程工作集/私有提交分别下降 48.2%/56.0%。详细口径
  见前端 baseline，不能把这些收益外推到尚不支持的 recovery/skipper 或病态无 memo 回溯。
- Lua 5.4.8 官方 `luaL_loadbuffer` 目标基线已覆盖同一 33 文件 corpus 和四个适用 micro 输入，
  不执行 chunk，状态与结果销毁计入时间，字节码/错误指纹跨轮稳定。七轮 MSVC 对照中 capture full
  corpus 为 832.374 ms，官方为 8.525 ms（97.6x）；expr-dense 为 62.2x，stat-dispatch 为
  133.3x。capture/official 的 corpus 累计分配约 275x、实时高水位约 57x，未插桩进程工作集
  15.92/5.66 MB。官方输出是 Proto/字节码且还做作用域处理，故这些比值是完整前端的工程目标，
  不是同 AST 的严格下界；`lex-scan` 因官方 200 个局部变量上限单列，不进入官方 micro 总计。
  详见前端 baseline。下一阶段先分解词法识别、Token fold、capture 识别、AST fold/析构，并用真实
  Lua 计数量化活动帧扫描、失败分支和回滚。轻量帧与 FIRST 的投入由这些成本上限决定，词法和输出
  表示进入主线，不再默认按“轻量帧 → FIRST”的串行顺序推进。
- 诊断策略必须把“报告几项期望”与“是否保留跨规则诊断摘要”分开。single 保留一个摘要和
  quiet/memo/LR 语义；删除摘要属于另一个 diag_none 能力级别，不能混入其收益估算。
- inline single 原型已通过双模式语义测试。通用 7 轮 MSVC 对照中，Lua-like -25.2%、位置相关诊断
  -29.2%、LR -5.7%，但 JSON wide 仅 -2.0%。整套默认负载的进程采样峰值约增加 6%，说明集合节省
  未必抵消 memo 项增大；full 保持默认，详细数据见通用 baseline。
- 真实 Lua parser 的独立 parse 对照进一步验证了这一方向：tree 的 corpus -12.8%、micro +0.1%，
  capture 的 corpus -11.9%、micro -26.8%。旧 capture 布局的 corpus 实时高水位 11.16 → 11.08 MB，
  tree+single 则 20.20 → 21.32 MB。capture 消除了 single 的 memo 项膨胀，适合继续实验；前端的
  `Parser` / `compile_source` 仍保持 full 默认，基准通过直接实例化 Context 测量。
- 永久链式 ExpectSet 曾改善 Lua 词法时间，但在通用 memo 重用路径出现回归，已撤回。
- 缩小 `compile_source` 中 Tokenizer 的生命周期，使 lexer 与 parser 的中间 Context 不再重叠；
  该改动不改变文法或 API，按内存对照保留。
- 分阶段基准与真实 Lua 算法计数已落地。优化前一次 corpus parser 有 2,394,933 次规则求值、
  63,574,597 次活动链访问，平均约 26.5 次、最大深度 169；没有 seed 命中或增长。最终保留
  1,476,431 条记录，另有 3,265,433 条记录被回滚。三次迭代的一次阶段分解中，capture 识别
  391.134 ms、AST fold 62.305 ms，说明 AST 是重要成本但不是当时识别开销的主要来源。
- 左边缘重入计划、Token 引用访问和 capture 词法已在显式 capture 入口落地。保守静态计划覆盖上述
  全部 Lua 规则调用，活动链访问降为 0，capture 最终/回滚记录数不变。与独立构建的 c5a15a4
  七轮交替对照中，corpus lex -60.2%、parse -28.4%、full 815.947 → 435.809 ms（-46.6%）；
  micro full -46.5%，所有 Token/AST/诊断指纹一致。另一独立官方对照的同一轮比值为 corpus
  51.6x、expr-dense 32.9x、stat-dispatch 56.7x；不同运行的绝对时间不拼接，目标仍未达到。
  corpus full 累计分配 934.9 → 153.7 MB、分配调用 3,804,078 → 232,902，但 AST 保留量
  12,209,578 字节不变，实时高水位也未下降；进程工作集/私有提交峰值只下降 3.0%/8.5%。因此
  下一阶段的主要内存问题是输出与实时对象布局，而不是继续以累计分配下降推断进程峰值。
- 容器、arena、SIMD 和 AOT 仍可能有效，但必须服务于 capture、选择性 memo 和静态执行计划，
  而不是继续维持所有规则永久建树和全量 memo 的旧成本结构。
- FIRST、公共前缀和稀疏记录计划已在真实 Lua corpus 落地。一次插桩运行中 parser 规则求值
  2,394,933 → 593,338、rewind 5,814,235 → 789,645，最终记录 1,476,431 → 1,376,108；
  透明规则省略与 48 → 40 字节记录同时降低日志保留量。独立 `b0d0171` 的七轮 full-only
  对照为 493.026 → 301.593 ms（-38.8%），所有指纹不变。
- 大 AST alternative 的选择性间接存储使 MSVC x64 `AstNode` 152 → 80 字节。corpus full
  retained 12,209,578 → 7,011,218 字节（-42.6%），实时高水位 -22.3%，工作集/私有提交
  -11.8%/-18.8%；累计分配 -22.5%，分配次数基本持平。20 次迭代的 directed 对照中
  stat-dispatch -0.1%、expr-dense +1.9%。输出 fold 在该阶段的 quick 分解中仍为 44.949 ms，
  因而消费式 fold、列表/字符串存储和更紧凑 AST 仍是后续重点。同一轮官方 Lua 对照为
  corpus 33.4x、expr-dense 23.8x、stat-dispatch 43.8x；完整前端尚未进入 100 ms。
- 二元 repetition 后缀 FIRST 与有界 cut 作用域省略已通过完整/full/single 对照。parser rewind
  789,645 → 135,589（-82.8%），回滚记录 370,743 → 43,715（-88.2%），最终记录保持
  1,376,108。首次计时的绝对值异常低速，机器状态恢复后 quick corpus full 为 240.344 ms，
  七轮交替 corpus full paired 为 272.779 → 255.278 ms（-6.4%）；20 次迭代 expr-dense
  为 -10.3%、stat-dispatch 为 -1.1%。累计分配、实时高水位和
  AST retained 均不变，说明该改动是时间优化。100 ms 目标仍未达到。
- 消费式 fold、紧凑 Token 与标量扫描循环已实现并完成双模式语义验收。`Token` 64 → 40 字节，lex retained
  -37.0%，full 实时高水位 -5.2%；消费 API 只在成功识别后移动，普通入口保持输入。AB/BA 平衡测量未发现
  扫描循环的显著时间收益，最终 corpus full +2.8%，因此本阶段记为内存收益伴随时间成本，不记为端到端提速。
- D3 的第一步 TokenStream 文本所有权已落地：`Tokenizer::tokenize_stream()` 返回拥有源码与解码 arena 的
  `TokenStream`，24 字节可平凡拷贝的 `StreamToken` 只保存 span/数值/`TextRef`；名字、无转义短串和长括号
  字符串零拷贝引用源码，仅转义内容写入 arena。parser 通过 `Context<StreamToken, TokenText>` 解析文本，
  每个 AST 字符串只物化一次，瞬态 `Name` 负载移入字段/参数/局部变量等消费节点。旧 `tokenize()` 与
  `Parser(vector<Token>)` 保留为物化兼容适配层。8 轮 AB/BA、20 次迭代 corpus full 为 242.031 →
  236.507 ms（-2.3%），directed micro -3.1% 至 -4.9%，同二进制对照 -0.8%；lex 累计分配 -6.2%、
  retained -34.0%、full 累计分配 -2.8%、实时高水位 -3.7%。该步完成时 AST 仍拥有最终字符串；
  完整的 `AstDocument`/`TextRef` AST 与节点 arena 由下一阶段完成，随后按 D1/D2/D4 推进。
- D3 最终 AST 与运行时所有权已落地：`Parser::parse()` / `compile_source()` 返回拥有型 `AstDocument`，
  文档共享 `TextStore` 并拥有按类型分块的稳定 payload。16 字节 `AstNode`/`Box` 直接保存 pointer variant，
  不再有 AstSlot 或逐子节点 Box 分配；`AstText` 为 16 字节视图，AST 文本不再拥有 `std::string`。
  列表、`FuncBody`、`FuncName`、`LocalDecl` 辅助值和 `FieldEntry` 在 fold 中移动，不进入 AST arena；
  `Parser` 每次 parse 只创建一个文档。closure 与活动 frame 共享 `ChunkOwner`，其中包含文档、upvalue
  分析、label cache 和源码名；主 chunk、嵌套函数、load/dofile/package 使用同一协议，最后的 closure
  被 GC 后释放 owner。跨 run、run 返回值逃逸和 GC 弱引用测试已覆盖。
- 最终 8 轮 AB/BA、20 次迭代对照中，corpus full 相对 `7b1cefb` 为 242.728 → 219.506 ms（-9.6%），
  同二进制控制 +0.8%；carrier/slot 中间版到最终版为 220.375 → 214.564 ms（-2.6%）。directed
  lex-scan/expr-dense/stat-dispatch 相对基线分别为 -12.3%/-11.6%/-9.3%，对应同二进制控制为
  +0.8%/-0.4%/-3.3%。另一同轮官方 Lua 对照为 212.333 / 8.085 ms（26.3x），仍是不同输出的工程参照。
- 相对 `7b1cefb`，full 累计分配 114,912,221 → 106,435,350 字节（-7.4%），调用 232,416 →
  131,176（-43.6%），实时高水位 -7.5%，工作集/私有提交峰值 -5.2%/-7.1%。parse retained
  7,011,218 → 4,789,640 字节（-31.7%），full retained 7,011,586 → 5,246,033（-25.2%，含自有
  源码）。`memory_usage()` 的 corpus 分解为节点 payload 3,749,240、列表 786,724、arena 开销
  252,984、synthetic 323 字节，共 85,753 个节点；full 另有源码 446,351 和解码 6,541 字节。
  pre-lexed parse 的外部共享源码不计入新增 retained，容量分解不与全局 new 的总数逐项强行求和。
  识别计数与 capture 记录数未变，100 ms 目标仍未达到，后续按 D 的顺序推进：共用静态计划 → D4a → D2
  → D4b，D1 暂缓。
- `perf/static-first-sparse-wip`（2d877d5）未保留。它在引擎里加入 nullable 前缀 FIRST、谓词/matcher
  分类 trait 和连续指针标量扫描，同时用新 `discard` 组合子把 Lua 词法的 trivia 改写为内联循环，并迁移
  静态 lexicon。固定逻辑处理器 0 的 8 轮 AB/BA、20 次迭代 capture 对照（同二进制对照 lex -0.2%、
  parse +0.1%、full 0.0%）中，完整分支的 corpus full 为 -11.4%（lex -17.5%、parse -1.4%），micro
  合计 -8.9%。只保留引擎、还原词法 RULE 后，corpus lex +6.5%、parse -2.0%、full +3.1%，micro
  合计 +4.2%（expr-dense +4.6%、stat-dispatch +5.1%）：收益全部来自改写文法，而本阶段不改 RULE，
  所以整体不采纳。计数给出了原因：`capture_first<plus>` 被删后 `ws = +set(...)` 不再被 FIRST 跳过，
  词法规则求值 657,570 → 778,176、repetition 失败 241,444 → 478,697；parser 侧 alternation 失败
  604,250 → 339,371、rewind 135,589 → 25,797、规则求值 -4.1%，最终记录不变，时间只在单轮波动
  范围内，而名字/运算符密集的 micro 变慢，对应 full 诊断下被跳过分支的期望补记和集合合并。另有三个
  缺陷：被穿过的 nullable 规则在跳过路径被补记规则名，capture 的 full 期望集合比 tree 多一项；非法
  字符和未闭合长括号的词法错误文本因规则删除而改变，现有 `error-lex` 指纹没有覆盖；连续扫描、静态
  lexicon 与 nullable FIRST 混在一次改动里，没有各自的独立测量。可沿用 4.2 的两条约束：FIRST 结论
  只增不减，穿过 nullable 规则时不记录规则名。
- D4a（提交 823fe8b）不改 RULE，只给谓词和长括号 matcher 标注符号类。固定核 8 轮 AB/BA 对照相对
  bbfe93e（同二进制对照 lex -0.5%、parse -1.6%、
  full -0.2%）为 corpus full -12.5%（lex -20.3%、parse -2.4%），standalone parse 在 single 下 -5.8%，
  micro 合计 -10.4%（stat-dispatch -11.2%、expr-dense -10.3%、lex-scan -8.1%）。词法规则求值
  657,570 → 346,466（-47.3%）、rewind -93.0%，`token` 的决策 94.9% 为 direct；parser 规则求值 -1.0%、
  rewind -8.6%，两侧最终记录不变。full 累计分配 +1.3%、分配调用 +1.8%、实时高水位 +0.4%，retained
  不变。收益全部来自引擎：改写词法 RULE 的 static-first 是 -11.4%。
- D4a 过程中确认了三件事。ae75db1 把每个规则体放进一个非 constexpr 构造的 `static const
  CaptureRulePlan`，动态初始化的护栏落在每次规则求值上，这是它 parser 回退的来源；现在无表的规则
  保持 main 的原样，有表的规则在文法是常量表达式时编译期建表、常量初始化。它提交说明里的“回退 5.3%”
  来自以 static-first 构建充当基线。被穿过的 nullable 规则补记规则名的缺陷已修：ordered choice 只
  补记到首个 nullable 分支；左边缘上的 cut、commit/attempt、未分类 matcher、recovery 和左递归显式
  成为回退屏障。parser 仍只有 `stat` 和 `simple_exp` 建表，`stat` 的多数语句以 Name 或 `(` 开头、三个
  分支共享，查表只省掉之前 13 个分支的探测；parser 时间持平属于 5.1 的“覆盖率提高但时间不变”，按
  继续条件转向 D2。
- 2026-12-19 补齐度量后，`0d1236a` 的引擎有了直接的成本读数（固定核 7 轮中位数）。corpus 一遍 capture
  识别：词法 120.3 ms，其中完整期望集合 89.9 ms（74.7%）、写记录 5.8 ms（4.8%）；语法 76.5 ms，其中诊断
  18.7 ms（24.4%）、写记录 25.3 ms（33.1%）；AST fold 27.9 ms。记录数：词法 341,221 条（3.20/Token），
  语法 1,376,108 条（12.89/Token、16.05/AST 节点，59% 为 repetition/sequence 容器），两阶段都没有仅诊断
  记录。丢弃式探针在同一二进制内比较 full / single / none / bare：词法识别 123.6 → 29.5 → 26.8 → 24.3 ms，
  语法 83.3 → 61.4 → 58.4 → 56.4 ms，single 已取得 diag_none 上限的绝大部分。bench 的 `--diag-single`
  现在覆盖 lex/full/错误路径：同二进制 capture 下 corpus lex -69.8%、parse -13.7%、full 212.5 → 116.3 ms
  （-45.3%），对照在 ±3% 内；lex 累计分配 -53.1%、分配调用 -92.6%，retained 不变。由此三件事：词法在
  full 策略下的成本几乎全是期望集合记账，single 配置下它已不是瓶颈；语法的下一步是 D2 的记录与 fold，
  不是诊断；D1 相对 single 的增量上限约为 full 时间的 9%，保持暂缓。
- D2（2026-12-19）让 capture 对不含可达左递归的规则写语义事件，fold 改为只前进的游标；不改 RULE。同一
  二进制内两种日志对照（固定核 7 轮中位数，single）：语法识别 52.613 → 34.396 ms（-34.6%），写输出
  21.221 → 8.339 ms；AST fold 24.047 → 12.729 ms（-47.1%）；词法识别 27.397 → 24.265 ms（-11.4%）。事件数：
  语法 958,143 条（8.98/Token，11.17/AST 节点），词法 280,417 条（2.63/Token）。相对 `6531089` 的 8 轮
  AB/BA（`test/perf/frontend_pinned.ps1`，空闲机器，校准全程 104–110 ms，同二进制对照在 ±1.4% 内）：
  single 配置下 corpus lex -10.8%、parse -39.2%、full 105.751 → 73.799 ms（-30.2%），micro full -30.2%；
  full 策略下 lex -3.4%、parse -34.3%、full -17.3%，micro full -18.7%。内存（single）：full 累计分配
  -35.6%，分配调用 -2.5%，实时高水位 -38.0%，retained 不变。当天下午在带负载的机器上，同一基线二进制的
  corpus full 在 106–168 ms 间漂移，那一组作废，脚本因此按两次校准门控每段测量。语法剩余事件里 41% 是
  带值 repetition 的计数事件；无存储的语法识别 26.1 ms 是语法识别里最大的一块，下一步是 D4b。
- D4b（2026-12-20）给 capture 加了四个确定性计划和静态 lexicon，不改 RULE/ACT。相对 `816ca63` 的三步
  链式对照（`test/perf/frontend_pinned.ps1 -Chain`，空闲机器，校准 71–75 ms，同二进制对照在 ±0.8% 内）：
  single 配置下词法一组（trie、FIRST 表、正规扫描）corpus lex 28.714 → 23.508 ms（-18.1%）、full -7.6%，
  lex-scan -8.5%、expr-dense -2.3%、stat-dispatch -12.0%；静态 lexicon 再 lex -4.9%（Token fold
  5.30 → 4.26 ms）、full -1.8%；操作符链再 parse 42.889 → 32.149 ms（-25.0%）、full -16.3%。累计
  single 配置 corpus lex -22.0%、parse 42.933 → 32.149 ms（-25.1%）、full 72.659 → 55.318 ms（-23.9%），
  micro full -21.5%，lex-scan -26.2%、expr-dense -14.2%、stat-dispatch -27.5%。同一二进制的 phases：
  词法识别 24.265 → 19.329 ms（-20.3%），事件仍是 280,417 条；语法识别 33.662 → 23.103 ms（-31.4%），
  无存储部分 26.019 → 19.654 ms，事件 958,143 → 428,649 条（4.02/Token、5.00/AST 节点），语法事件存储
  30.9 → 13.9 MB；内存（single）parse 累计分配 -44.3%、full -32.2%，full 实时高水位 -43.3%，
  retained 不变。词法分发计数：alternative failures 1,893,483 → 626,168，FIRST 探测 662,561 → 293,963，
  记录与事件数不变。full 策略下是取舍：词法一组让 lex +8.7%（103.048 → 112.053 ms，corpus full +5.6%），
  操作符链 parse -18.6%，累计 lex +4.1%、parse -17.9%、full 160.268 → 153.636 ms（-4.1%）。+8.7% 在
  trie 的补记循环：full 策略下 winner 之前的每个字面量都要补记，而补记按下标线性查找（MSVC 把 fold 里的
  `index == I` 编成比较链）；旧 trie 的直线补记只有 +2.4%。改成直线展开后收回（2026-12-21，两次对照）：
  full 策略下 lex -9.7% 和 -8.9%，single 配置下 -4.0% 和 -4.2%；与这条链相乘，full 策略下 lex 对
  `816ca63` 为 -5.1% 至 -6.0%，full -9.3% 至 -10.0%，single 配置下 lex -25.1%、full -24.8% 至 -25.6%。
  trie 的第一次形态（33 个字面量逐个传参、不内联，补记遍历全部字面量）在 single 配置下 lex 只有 -5.0%、
  expr-dense +4.9%，改成走 next 表并按下标提前停止后重测，记录里的数字都是重测的。
- 入口级 `CaptureCutFree`（2026-12-22）复用 `capture_reaches_lr` 的可达图遍历计算 cut/floor/未知效应，
  非 LR 且无 cut/未知能力的入口删除全部 cut 作用域和 floor 更新，其他入口保留 tracked。相对 `2dd7df3`
  的固定核 8 轮 AB/BA、20 次迭代中，single corpus lex -12.3%、parse -4.3%、full 56.991 → 52.677 ms
  （-7.6%），full 策略 corpus full 150.466 → 147.437 ms（-2.0%）；同二进制 corpus 对照不超过 0.4%，
  351 行语义与诊断指纹一致。single micro full -9.6%，三个 directed 负载 -8.8% 至 -12.1%。内存方面，
  full 累计分配 -0.3%、分配调用 -0.7%、retained 不变，工作集峰值基本不变，本轮私有提交峰值 -7.0%。
  `ALL_BUILD` 与 CTest 34/34 通过。
