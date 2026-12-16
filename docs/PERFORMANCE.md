# 性能路线：保留 PEG 文法，重构通用执行模型

本文是 peglib 和 yueshi Lua 前端的性能工作计划。语义契约以 [DESIGN.md](DESIGN.md) 为准；
测量方法和本机数字见 [前端 baseline](../test/perf/FRONTEND_BASELINE.md) 与
[通用 baseline](../test/perf/BASELINE.md)。

## 1. 目标与约束

目标是在保留 PEG 文法表达能力的前提下，提高字符到 Token、Token 到 AST、纯识别和完整
`compile_source` 的吞吐，同时降低临时内存和返回对象的内存。以产生相同输出的手写实现为参照，
争取在适合确定性执行的文法上达到同一性能级别。

- 主线不要求修改现有 `RULE`、`ACT`、`PEG_START` 等文法定义；API 可以扩展。
- 不依赖手工左因子化、表达式优先级改写、分支重排或插入 cut 获得主线收益。这些可以作为
  对照实验，以估计自动变换的上限。
- 保持 PEG 有序选择、回溯、左递归、cut、skipper、恢复和动作语义。诊断分层必须显式说明；
  `diag_full` 保留当前完整集合，`diag_single` 只约定最远位置和一个期望。快速路径无法证明
  识别与输出等价时，保留通用回退。
- 实验性执行策略必须显式命名其能力边界；未覆盖的能力组合不悄悄改变语义。
- 性能数字必须伴随 Token/AST/诊断检查和完整测试。减少节点或 memo 数可以是优化目的，
  不能为了维持旧计数而保留无效工作。
- 后续优化和性能对照先在 MSVC Release 上进行。历史 GCC 数字不与新口径混用。

“与手写实现同一级别”需要分别测量纯识别、同 Token 词法、同 AST 语法解析和完整编译。
Lua 5.4.8 官方 `luaL_loadbuffer` 已作为完整前端的工程目标：它包含作用域处理与字节码生成，
本前端则返回 AST，所以两者比较完整入口的相对量级，不把时间比当作同 AST 的严格下界。
需要严格同输出结论时，仍应另建同 Token、同 AST 的手写参照。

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

若把“同一级别”暂定为不超过官方约 3x，完整前端需要进入约 26–30 ms；第一工程里程碑仍为
100 ms。AST 与 Proto 输出不同，严格同输出下界仍需另建参照，但上述账面对本前端自身的阶段优先级
有效。

内存也已从早期 capture full 的 934.9 MB 累计分配、3,804,078 次分配调用降至 D3 最终基线的
106.4 MB、131,176 次；full retained 为 5.246 MB（含自有源码），pre-lexed parse retained 为
4.790 MB（共享输入不计入新增输出）。独立 lex 累计分配为 40.8 MB。capture 日志与 AST 节点/
列表布局仍是主要对象。早期“词法占 full 分配约 90%”的结论不能沿用到当前表示。

### 2.2 需要单独核算的执行与输出成本

- **普通 capture 仍有完整规则协议。** 非 LR 规则已不扫描活动链，但仍建立含 working/history 的
  LRFrame，执行 quiet/cut/诊断协议；规则、sequence、alternation 和 repetition 仍按值与结构需要建立
  记录。`CaptureRecord` 当前为 40 字节，fold 沿兄弟链重新遍历。最新一次 corpus 插桩中 parser 最终
  保留 1,376,108 条、回滚 43,715 条记录，因此后续重点已从失败分支回滚转向成功路径的记录和 fold。
- **确定性计划已落地，但表达式循环尚未专用化。** Lua `stat` 的 FIRST 与多个赋值/调用分支的公共
  prefixexp 已进入 capture 计划，parser 规则求值由 2,394,933 降至 593,338，约 5.6 次/token。
  固定优先级链仍逐层执行 `operand >> *((ops) >> operand)`。下一步先做保持原 capture/fold 形状的
  循环入口 FIRST 与操作符循环，再评估跨层 precedence climbing；后者必须另行证明结合性、动作顺序
  和诊断等价。
- **无 cut 不等于所有 Context 状态都可删除。** alternation/predicate 的作用域只在子树静态不含 cut、
  也不含可能推进 floor 的无界 repetition 时省略，matcher 和无法分析的边界必须保守处理。这是因为外层
  选择/谓词自身还会回退位置，内部 repetition 的 `iteration_matched()` 不能越过该回退点释放输入/memo。
  repetition 自身的作用域也保留；capture 无完成规则 memo 不能推出分页输入不需要该协议。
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
`ExpectedSet`，single 模式只改变集合中的项数。实验期先保留 full 默认值，双模式测试和迁移说明
齐备后再决定是否切换 single 默认值。

但代码核对否定了“单期望就可以删除整套诊断传输”的推论：

- 诊断状态不参与识别控制流，但它是公开结果的一部分，而不只是调试日志。
  `test/error_test.cpp` 的 quiet + memo 用例先在 `!e` 中求值，再在非 quiet 环境命中同一 memo；
  后一次仍须得到期望。跨公开入口的 memo 重用也要求再次报告。
- 因而 single 模式仍要保存并回放**一个**摘要，`working/history`、quiet 屏障和 LR 发布协议
  不能仅凭集合大小为 1 就删除。只有另行显式选择、不承诺错误内容的 `diag_none` 才能移除
  `RuleState::summary` 及相关帧状态；它不能与 single 混为一谈。
- 当前 64 位布局中 `FailureSummary{size_t, ExpectSet*}` 为 16 字节，`RuleState` 为 48 字节，
  `LRFrame` 为 80 字节。直接内嵌 24 字节 `Expectation` 会把摘要变成 32 字节，估算 memo 项
  增至 64、LR 帧增至 112 字节。帧中再内嵌 `std::string` 更大，并引入移动和拷贝成本。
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

| 策略 | FailureSummary | RuleState | LRFrame | Context<char> |
|---|---:|---:|---:|---:|
| full | 16 | 48 | 80 | 536 |
| single | 32 | 64 | 112 | 464 |

因此它删除集合热路径、缩小 Context，却增大每条 memo 和每层规则帧，不能宣称同时缩小了所有内存。
通用 `peglib_bench` / `peglib_bench_single` 以两份编译期实例化比较相同负载，没有运行期策略分支；
`--sizes` 输出上表。静态 expectation ID 仍是可能恢复 16 字节摘要的后续实验，需要测量其注册/查找
成本。`diag_none` 若实现，只作为显式识别入口的另一项选择。恢复诊断仍来自最终结果，不属于
这套期望集合裁剪。

found 可在读取诊断时由该位置输入生成，当前 Lua 的 `near '<token>'` 已经这样处理。对非字符
Token 的显示仍可能调用用户的 `to_display`，分页输入还受页面生命周期约束，不能把这一层统称为
绝对零成本。未使用的 `failures_quiet()` 观察接口已清理；`m_quiet` 本身仍参与失败记录与 memo
回放，不能随该接口一起删除。此前只把集合改为链表或小数组的实验不再作为主线。

下一步优先实验**显式 `diag_none` 与 yueshi 失败重算**，目标是删除成功路径的整段诊断传输，而非仅把
集合缩成一项：

- `diag_none` 是单独的能力级别，不承诺 `expected()` / `take_error()` 内容。capture 的
  `record_failure`、FIRST 跳过后的 `First::fail`、摘要 merge/absorb/replay 和相应帧状态通过类型策略
  编译移除；cut、位置回溯和识别控制流保持原样。full/single 入口及默认行为不变。
- yueshi 的词法或语法识别失败、或语法结果未消费到 EOS 时，用 fresh Context 和 `diag_full` 做第二次
  纯识别，维持现有完整错误集合和错误指纹。第一次成功后才 fold AST，第二次不执行 ACT；EscapeError 等
  动作异常仍按原路径处理。
- 成功输入只支付一次无摘要识别。失败输入会增加一次识别，单独报告其时间和诊断；这是显式的吞吐/
  错误延迟取舍。普通库入口不自动重试，因为任意 matcher/predicate 可能有调用次数约束。yueshi 当前
  matcher 只读输入，可由前端自行声明可重试。
- 该实验若保留，成功 AST、Token 和消费位置不变，失败诊断也由 full 重算保持一致；它不改变 recovery
  诊断，capture 尚未支持的 skipper/recovery 边界不变。

### 4.5 自动利用确定性和优先级结构

对可证明等价的正规子集生成带 PEG 优先级的自动机，保留有序选择和重复语义；复杂 matcher、
cut 或恢复进入通用路径。数字、名字、空白、运算符和字符串是值得验证的通用词法模式。

对固定的 `operand >> *((op) >> operand)` 先生成保持原输出形状的单层操作符循环，再对完整优先级链
评估 precedence-climbing；对公共前缀只解析一次再选择后续分支。这些变换由现有文法类型获得，不要求
Lua 或其他用户重写文法。只有静态证明充分时才省略通用协议；动作仍按原最终路径执行。

输出布局的首个保留改动只改变存储，不改变逻辑 AST：超过 72 字节的少数 alternative 使用
`Boxed<T>`，其余保持内联，`index()` 与 `holds/get/visit_ast` 的逻辑类型不变。MSVC x64 的
`AstNode` 从 152 降至 80 字节，corpus retained 降低 42.6%； directed 时间大体持平，但
expr-dense 有 1.9% 成本。后续布局改动仍以 fold/析构 paired 时间及 retained/进程内存共同验收。

## 5. Benchmark、内存测量与正确性验收

### 5.1 当前标准 benchmark 协议

性能保留决定使用独立构建的旧/新 `yueshi_frontend_bench`，在相同 MSVC Release、相同机器和输入下做
AB/BA 平衡对照。`--quick` 只用于指纹与失败路径 smoke check，不用于判断小幅度收益。当前主对照为：

```sh
FRONTEND_BENCH_ARGS="--capture --full-only --suite corpus --iterations 20" \
    sh test/perf/frontend_paired.sh <old>/yueshi_frontend_bench.exe \
                                    <new>/yueshi_frontend_bench.exe 8
```

- corpus 是 Lua 5.4.8 的 33 个根级文件、446,121 字节；`full` 包括词法、Token、语法、AST、诊断和析构。
  修改词法或 parser 时另报 `lex` / `parse`，但不以独立阶段替代 full 验收。
- 每个定向负载 `lex-scan`、`expr-dense`、`stat-dispatch` 使用 `--suite micro --workload NAME
  --full-only --iterations 20`，同样运行 8 轮 AB/BA。需要逐文件数据时加 `--per-file`。
- 每轮每个文件先 warmup，再计时 20 次；每次使用新 Context，并检查成功、消费位置和输出计数。文件读取、
  指纹格式化和参考输出在计时区外。suite 时间是逐文件均值的和，不是拼接成一个大文件。
- 8 轮使两个二进制各有 4 次先手/后手。另跑同二进制 8 轮对照估计残余噪声；差异处于该范围时记为
  “未证实”，不按收益宣传。历史上的 7 轮/3 次 ABAB 数字保留为历史记录，不与新协议混成一次测量。
- 计时构建不启用 allocation/capture 插桩，测量期间不并行构建或运行其他 CPU 重负载。不同机器状态、
  编译器和编译选项的绝对时间不拼接；quick 与 paired 的绝对时间也不拼接。
- `yueshi_frontend_phases` 和 `yueshi_frontend_stats` 分别提供识别/fold/析构分解及规则、分支、rewind、
  capture 计数。计数用于解释成本，不能替代时间验收。

每次交付先通过 `ALL_BUILD`、完整 CTest，以及 tree、capture、capture+diag-single 的 corpus/micro/error/
recovery 指纹。正确性包括消费位置、full/single 期望、动作最终路径执行和预期失败，而不只比较 AST 根节点。
官方 Lua 对照使用 `FRONTEND_BENCH_REFERENCE=1` 和 full-only；它输出 Proto/字节码，本项目输出 AST，所以仅作
完整前端工程目标，不作为同输出下界。

### 5.2 独立内存采样

`yueshi_frontend_memory` 和未插桩的 `yueshi_frontend_rss` 分别统计分配请求与 Windows 进程峰值。
每个阶段/负载使用独立进程；AST S-expression 和指纹只在吞吐/正确性程序中生成，避免调试字符串
污染峰值。官方 Lua 对照另用 `lua_Alloc` 统计 C 核心分配，并在独立未插桩程序中查询同一 Windows
进程峰值；它的 retained 包含 Lua state/Proto，不与 AST retained 直接判等。方法见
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

A–C 已完成第一轮实验，D 是当前执行顺序，E 保留长期能力迁移。前面的 capture、LR 和诊断原型仍是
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
可能推进 floor，而外层选择/谓词仍需回退到自身起点，因此这种组合必须保留外层作用域。诊断 full/single、cut/Abort、matcher 调用次数、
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

### D. 下一阶段执行顺序

第一轮 Token/扫描实验给出了明确的成本边界：删除约 23 万次 lexer rewind 没有产生可见 full 收益；
消费 fold 只移除 965 次 AST 文本分配，新增的长文本 Token 对象分配又抵消了总调用次数的下降；parser
仍保留 1,376,108 条最终记录。与此同时，lexer 每次
corpus 仍有 657,570 次规则求值和 2,563,599 次 alternation 失败，约每 Token 6.2 次规则求值、24 次分支
失败。后续按以下顺序处理，不再扩大局部叶子预检或微调 Token 内联布局。

#### D1. 无诊断成功路径，失败时重算 full

先补 `record_failure`、摘要 merge/absorb/replay 的独立插桩，确认分支失败对应的实际诊断调用量；随后
实现 4.4 的 capture `diag_none`，先在独立入口验证，再由 yueshi 组合“成功快路径、失败 full 重算”。

验收要求：

- full/single 原入口、cut/Abort、LR、quiet 和 matcher 成功路径调用语义不变；
- 有效输入的 Token/AST/消费位置一致，错误输入的 full 诊断经第二次识别保持一致；
- ACT 至多执行一次，诊断重算不重复动作，动作异常和 EscapeError 不重复；
- 使用 5.1 的 8 轮 AB/BA、20 次迭代及同二进制噪声对照，同时报告错误输入的额外成本。

若无摘要路径仍没有稳定 full 收益，则不提升为 yueshi 默认，继续 D2；该结果将否定“诊断传输是当前
首要瓶颈”的假设，而不是用更多局部诊断微调延续实验。

#### D2. 稀疏语义 capture，减少最终图和 fold 遍历

把识别结构转换为静态计划驱动的语义事件：值叶子记录源范围，带 ACT 的规则保留必要边界，alternation
保存 winner，repetition 保存连续子范围和计数。void sequence、透明规则和纯控制包装不再默认形成完整
父子链节点；fold 使用前进游标读取连续事件。复杂 LR 继续使用现有共享 seed 图和回滚协议。

这一阶段的首要指标是最终事件数/Token、parser capture 识别时间和 AST fold 时间，其次才是单条记录字节数。
动作仍在最终接受路径执行，full/single 诊断、列表形状、move-only 值、cut 和异常清理必须对照。不能以
减少记录为名改变 AST 或重放回溯分支动作。

#### D3. 统一 TokenStream 与 AstDocument 的文本所有权

短期可清理 `parser_grammar.h` 中 `Name -> 字段/goto/函数名/局部变量` 的二次字符串复制。结构性方案为：

```text
TokenStream { source, tokens, decoded_text_arena }
Token      { id, source_span, integer/floating/text_id }
AstDocument{ text_owner, nodes, root }
TextRef    { offset, length } 或 StringId
```

名字和无转义文本直接引用源码，只有需要解码的内容进入连续 arena；AST 传递 TextRef/StringId，避免每个
名字和每次 AST 变换复制字符串。独立 `tokenize()` 返回拥有源码的 TokenStream，现有 vector<Token> 接口可
保留为物化适配层。返回 AstDocument 才能维持当前 AST 的所有权契约，裸 string_view 不得指向已销毁的
Tokenizer。验收覆盖空字节、长文本、转义、移动后的所有权和独立 tokenize 生命周期。

#### D4. 在简化后的计划上做 token 级分派

诊断快路径和稀疏输出明确后，再评估首元素 switch、literal/trie、关键字长度分派和正规 token 计划。任意
`pred(lambda)` 仍不能自动推导字符类别；可通过谓词类型的外部 trait/工厂标注提供分类，保持 RULE/ACT
不变，未标注谓词保守回退。AOT 与 SIMD 只展开这些已验证计划，暂不单独作为收益来源。

### E. 默认策略、完整能力、AOT 与 SIMD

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
  识别计数与 capture 记录数未变，100 ms 目标仍未达到，后续继续既定 D1/D2/D4。
