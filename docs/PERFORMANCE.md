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
| full | 16 | 48 | 80 | 520 |
| single | 32 | 64 | 112 | 448 |

因此它删除集合热路径、缩小 Context，却增大每条 memo 和每层规则帧，不能宣称同时缩小了所有内存。
通用 `peglib_bench` / `peglib_bench_single` 以两份编译期实例化比较相同负载，没有运行期策略分支；
`--sizes` 输出上表。静态 expectation ID 仍是可能恢复 16 字节摘要的后续实验，需要测量其注册/查找
成本。`diag_none` 若实现，只作为显式识别入口的另一项选择。恢复诊断仍来自最终结果，不属于
这套期望集合裁剪。

found 可在读取诊断时由该位置输入生成，当前 Lua 的 `near '<token>'` 已经这样处理。对非字符
Token 的显示仍可能调用用户的 `to_display`，分页输入还受页面生命周期约束，不能把这一层统称为
绝对零成本。未使用的 `failures_quiet()` 观察接口已清理；`m_quiet` 本身仍参与失败记录与 memo
回放，不能随该接口一起删除。此前只把集合改为链表或小数组的实验不再作为主线。

### 4.5 自动利用确定性和优先级结构

对可证明等价的正规子集生成带 PEG 优先级的自动机，保留有序选择和重复语义；复杂 matcher、
cut 或恢复进入通用路径。数字、名字、空白、运算符和字符串是值得验证的通用词法模式。

对固定的 `operand >> *((op) >> operand)` 链生成 precedence-climbing，对公共前缀只解析一次再选择
后续分支。这些变换由现有文法类型获得，不要求 Lua 或其他用户重写文法。只有静态证明充分时才
省略通用协议；动作仍按原最终路径执行。

## 5. 内存测量与正确性验收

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

### A. 测量与最小 capture 原型

完善内存基准；实现 capture 记录、回滚、规则调用和直接 fold；通过显式 API 接入测试与真实前端。
验证普通子集正确性和内存收益，确定是否值得继续扩展。

### B. 分层诊断、完整语义与选择性 memo

先实现保持 memo/quiet/LR 传播语义的 `diag_single` 原型，与 `diag_full` 双跑，并比较单值表示的
时间和内存；默认值的迁移是独立的兼容性决定。专用 LR 已采用活动帧 capture seed/grow。后续按实测
加入选择性 memo，并逐项覆盖 recovery、skipper、流式输入与公开树物化。每一能力先建立对照测试，
再接入快速路径；未覆盖组合保留兼容入口。

### C. 静态分派和专用识别算法

实现 FIRST、公共前缀、正规自动机、suffix/precedence 计划，减少重复识别和规则调用。官方 Lua
完整前端参照已经建立；此阶段评估哪些文法能够接近手写解析器，需要严格同输出比值时再建立同
Token、同 AST 的手写参照。

### D. 默认策略、AOT 与 SIMD

在语义覆盖和收益稳定后决定哪些场景可以默认使用 capture。AOT 推荐路线仍是：

```text
现有 C++ 文法 -> Clang 提取类型和表达式 -> 生成专用 C++
             -> 普通 C++ 编译器 -> 静态库或动态库
```

AOT 用于展开已经验证的规则计划，不直接实现机器码后端。SIMD 用于 profile 证明的标识符、数字、
空白、引号/转义和长括号扫描，保留标量回退并验证尾块和非 ASCII 边界。二者都不再是独立于执行
模型的起点。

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
  详见前端 baseline。下一阶段先量化普通 capture 的活动帧扫描与规则包装，再决定轻量规则帧和
  FIRST 分派，不用这一总入口差距直接推断某个局部机制的获利。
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
- 容器、arena、SIMD 和 AOT 仍可能有效，但必须服务于 capture、选择性 memo 和静态执行计划，
  而不是继续维持所有规则永久建树和全量 memo 的旧成本结构。
