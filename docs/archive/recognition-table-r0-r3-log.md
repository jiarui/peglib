# RecognitionTable R0–R3 浓缩实施记录（历史归档）

> 状态：**历史非规范摘要**。本文浓缩原 `docs/plan/RECOGNITION_TABLE.md` 第 12–16 节（2026-12-24 至 2026-12-25）的阶段记录，并注明此后 R3 收尾清理对旧探针/测试目标/统计接口的调整。现行契约以 [../DESIGN.md](../DESIGN.md) 为准，用户使用说明见 [../../README.md](../../README.md)。文中列出的旧探针文件名、旧目标名与旧测试计数对应当时的 commit，不能据此在当前树上复现同名目标。尚未执行的 R4/R5 见保留在 `docs/plan/` 的总计划 [wolverine-lightray-big-barda.md](../plan/wolverine-lightray-big-barda.md)。

## 1. 分支与时间线

分支 `perf/recognition-table` 从 `main`（`a155efd`，含实验性 `direct.h` 与事务提交）切出。R0–R5 的路线图最初由总计划 [wolverine-lightray-big-barda.md](../plan/wolverine-lightray-big-barda.md) §9 确立，并在原始设计文档 `RECOGNITION_TABLE.md` 第 10 节展开（R0–R3 已完成，R4/R5 未实施）：

| 阶段 | 关键提交 | 阶段目标与结果摘要 |
|---|---|---|
| 设计稿 | `fcd88a1` | 确立 `RULE` 只识别 → `RecognitionTable` 保存 entry → packrat/cut 直接操作表 → 外部 `SemanticActions` 后置归约 → 单一 `parse` 族替代旧执行器的方向；R0–R5 总计划 `wolverine-lightray-big-barda.md` 同期加入（R4/R5 部分至今仍有效，原文保留于 `docs/plan/`）。 |
| R0：API 与表骨架 | `2b8cb68`，类型推导修正 `b088057` | 落地 `RecognitionEntry`/`BodyItem`/`EntryRef`/`EntryView`、`RecognitionTable` Mark/rewind 骨架、`MemoBuckets`（链式桶头只存 `EntryRef`）、`ScopeStack` 与无 `ACT` 的 typed/固定 `value_type` Actions 接口、结果类型种子与不动点推导模型。此阶段 parse/reduce/seal 仅有声明或骨架，探针只验证接口类型与编译规模。 |
| R1：默认 packrat 识别核心 | `a5b783d`，FIRST 修复 `30cf513` | 落地非 LR 默认 packrat 识别器与静态计划头（`static_info.h`、`static_effects.h`、`choice_plan.h`、`rule_plan.h`、五个 `recognizer_*.h`），直接遍历未绑定表达式类型（不经 `bound_rule` 包装类）。阶段边界为 `diag_none`、无 LR、无 skipper/recovery；支持 Build/Drop、Memo 命中/重入、cut/floor 摊销 sweep、列表与 chain。 |
| R2：Actions、seal 与 yueshi 桥接 | `0e0dd18` | 实现 `ReductionArena<V>` 固定 `value_type` 归约与 typed 归约、`RecognitionTable::seal`（非递归线性三段 DAG 发布）与 `ParseResult` 多消费者复用。早期曾用临时桥 `recognition_grammar`、`peg::parse_recognition` 和 yueshi 的 `recognition_actions.h`/`LuaAstActions` 包装层接入 yueshi（全部在 R3 删除）。 |
| typed Actions 单入口定稿 | `f4145f5` | 把 typed Actions 调用形式定稿为 `actions.reducer(Tag{})(peg::Span, args...)`，移除首轮 R2 的 `actions.reduce(Tag{}, ...)` 与 `Actions::result_type<Tag>` 提示；确立种子提取（`result_type` 优先于单一显式非 `auto` `operator()`）与 `InferenceData` 全可达图验证（消除根锚点短路隐藏坏子规则的问题）。 |
| R3：能力迁移与旧实现删除 | `845028f`，评审加固 `8dcc97f` | 单参 `PEG_GRAMMAR(Name)`、纯 `RULE` 体、4 个 `G::parse` + 2 个 `G::recognize` 落在 `peg::grammar` 上，删除全部过渡桥与 `ParseResult::action_context()`；版本化 Warth LR；`diag_full`/`diag_single`/`diag_none` 三种策略 + `PEG_LABEL` + `take_error()`；删除 `ACT`、`PEG_SKIPPER`/`lexeme`、`PEG_RECOVER`、7 个旧头与 `transaction`/`AstUndo`、旧 `parse_*`；yueshi 生产 lexer/parser/AST/bytecode 全部切到新 API（`parser_actions.h`/`lex_actions.h`/`BytecodeBackend` 固定 V hooks）；删除 9 个旧测试文件、13 个旧 `compile_fail` 及全部 pre-R3 benchmark 驱动与脚本。评审加固修复 LR 异常展开 `lr_seed` 残留与非增长候选死 body 拷贝、`EntryCursor` 跨 custom hook 共享游标帧向量（`Scope` + `m_base`）、yueshi `BasicParser` 退出卫生（`user().doc` guard、`m_consumed`/报告重置）并把 `clear_memo()` 改名 `clear()`。 |

## 2. R3 关键取舍与理由（结果已体现在现行 DESIGN 中）

1. **能力边界定为“去掉隐式 skipper 与内置 recovery”**：自动 skipper 在旧架构依赖 `Context::run_skipper` 隐式驱动和 `SkipMode` memo 分维；错误恢复依赖预测性恢复集、同步宏和额外多诊断队列。两者都会把隐式控制流和额外 memo 维度塞回统一的 28 B `RecognitionEntry`，因此 R3 明确删除，改由文法显式 `ws` 规则与单次最远失败 + `PEG_LABEL` + `take_error()` 承担。
2. **版本化 Warth LR（不可变终态 entry）**：早期草稿允许生长中改写 entry；R3 改为每个版本 entry 只做一次 `evaluating → match/fail/abort` 原地终态发布，候选 `open_lr_candidate` 不提前入桶，严格增长后用 `MemoBuckets::replace` 在桶内原位换入当前 best（`m_size` 不变、转移链指针/`memo_linked`/`lr_seed`）。被替换掉的旧版本保留 status/span/body 供已有 `child` 引用（图保持 DAG）。兄弟子匹配失效采用持久 per-position 轮次阈值 + 查找时懒惰摘链 + 最终 best 幸存者重盖章（`m_entry_round` 平行数组 + `m_invalidated_from` 懒 map），避免给 28 B entry 头加字段，纯非 LR 解析不分配阈值 map。评审后加固了异常路径：半成品 `best` 异常退出只清 `lr_seed`/`lr_reentered` 不刷新轮次，使旧轮次小于本轮阈值而被懒惰淘汰；非增长候选直接 `rewind` + `fail` 不再 `succeed` 写入死 body。
3. **FIRST 计划与诊断分离**：`FIRST`/`RecChoicePlan` 跳过分支和公共前缀分解会漏掉被跳过分支在顺序 PEG 下本应运算记录的叶期望。因此 `diag_full`/`diag_single` 的 alternation 走纯顺序求值，`diag_none` 才启用表分派、`RecPrefixPlan` 与 `use_first_skip = true`。全 LuaParser 编译曾因嵌套私有 `Probe` 类型造成 `Probe × AST` 实例化爆炸，后将 `TableProbe<Key>` 提为命名空间级模板使同 `Key` 共享探针类型。
4. **typed `Actions.reducer(Tag{})` 单入口与类型种子**：把“按 Tag 选 Reducer”与“按 `Args...` 选分支重载”分开，使结果类型种子提取只依赖 `Tag`。锚点（`RULE(name,T)`）优先于 Reducer 种子（`result_type` 或唯一非模板显式非 `auto` 返回 `operator()`），两者都不进不动点 `Map`，保证松弛单调；所有种子/锚点只作类型计算，不在编译期执行 selector。
   - R3 收尾进一步收紧了**锚点规则与透明回退的可归约性校验**：原先锚点规则在 `rule_verified` 中无条件短路返回 true、`transparent_one` 只看参数个数，导致 `TypedRuleFor` 对不可 `static_cast` 的锚点体给出假阳性、公开 `parse`/`reduce` 落进内部 `static_cast` C2440 而非文档承诺的 `"peglib: Actions cannot reduce this rule"`。收尾增加 `branch_reduces_to_r`/`AllBranchesReducibleToR`（锚点与 `void` 种子按运行时 `static_cast<R>`/`R{}`/丢弃结果合法性验证；非 void 种子与 Map 规则在原 `AllBranchesMatch` 精确类型匹配外叠加运行时合法性检查，并把 `reduce_branch` 的 `invalid` 分支单独隔离），同时把 R0 旧 `AnchorShadow` 纯类型假阳性夹具改为真实可转换归约，并补齐锚点 `parse`/`reduce` 不可归约与 `recognize` 缺 `PEG_START` 等固定文案 `compile_fail`（负例总数由 14 增至 18）。

## 3. 代表性历史规模与验证摘要（快照，非当前基线）

### 3.1 R3 当时的编译规模快照（无 `/bigobj` 直调 `cl`，`/W4 /WX /O2`，2026-12-25，`-Samples 1`）

以下数字记录的是 **R3 当时的阶段探针源文件**（`recognition_r0_probe.cpp`、`recognition_r1_probe.cpp`、`recognition_r2_probe.cpp`、`recognition_r2_yueshi_probe.cpp`）与对应 commit 头文件。本次收尾已删除 R0/R1 阶段探针及三个 `recognition_r{0,1,2}_scale.ps1`，并把 R2 探针改名重排模式号收编进 `test/perf/compile_scale.ps1`（测量当前源码，不再复现下表的历史阶段值）：

| 历史探针模式 | 单次编译墙钟（ms） | 峰值工作集（MB） | `.obj`（MB） |
|---|---:|---:|---:|
| R0 mode 1 typed（声明期/阶段 R0 源在 R3 复测） | 2,779 | 177.2 | 2.47 |
| R0 mode 2 `value_type` | 2,513 | 174.5 | 2.03 |
| R0 mode 3 all+reuse | 2,820 | 179.9 | 2.61 |
| R1 mode 1 Drop | 3,632 | 214.8 | 3.97 |
| R1 mode 2 Build | 4,575 | 236.6 | 6.62 |
| R1 mode 3 both | 4,341 | 233.7 | 7.60 |
| R2 mode 1 typed | 3,342 | 193.9 | 未单列 |
| R2 mode 2 `value_type` | 3,654 | 193.9 | 未单列 |
| R2 mode 3 reuse | 3,728 | 194.0 | 未单列 |
| R2 mode 4 全 `LuaParser` yueshi AST+bytecode 探针 | 19,293 | 727.6 | 22.1 |
| R2 mode 5 80 规则 8 层菱形 DAG 锚点根 | 114,044 | 2,912.3 | 约 37 MB（CMake `/bigobj` 实测） |
| R2 mode 6 同 DAG 非锚点根 | 117,440 | 2,912.5 | 约 37 MB（CMake `/bigobj` 实测） |

正是最后两行大 DAG 探针（单次约 114s、峰值约 2.9 GB）和 9 个重复实例化的探针目标被确认不应留在默认 `ALL` 构建中；R4 将按新公开 API 重新设计跨平台编译规模测量。

### 3.2 R3 当时的门禁与测试规模

- `845028f`（R3 主体完成）与 `8dcc97f`（评审加固）在本机 Windows 11 / MSVC 19.51（toolset 14.51.36231）上跑过全新或增量全量构建（0 warning / 0 error）与全量 CTest：**61/61 通过**（44 个 doctest 测试可执行文件 + 14 个 `compile_fail` + 3 个 CMake 自检）。当时 `compile_fail` 中只有 10 个用例匹配固定 peglib 文案，4 个匹配编译器原生标识符（旧文档一度误写为“14 个全部固定文案”，本次收尾已修正为准确的分类）。
- **MSVC ASan 边界**：在 Windows 上手工给 MSVC 编译加 `/fsanitize=address` 跑全量 61 项时，58/61 通过；3 个失败目标（`yueshi_lua_evaluator_test`、`yueshi_lua_bytecode_runtime_test`、`yueshi_lua_bytecode_corpus_test`）的进程级 ASan `stack-buffer-overflow` 报告都指向未改动的 Win32 Fiber 入口 `corolib.cpp` 的 `coroutine_fiber_main` 与 `fiber_backend.cpp` 的 `win_trampoline`。用纯 pre-R3 `f4145f5` 原样源码单独构建的基线二进制在相同 `ASAN_OPTIONS` 下复现了同一栈顶报告，确认属于 MSVC `clang_rt.asan_dynamic` 未接 Fiber 切栈钩子的既有平台现象，不是 R3 识别器改动引入。R3 定向改动的 LR、归约与 value 测试在 MSVC ASan 下单独重跑全部 0 报告。CI 的正式 ASan+UBSan 门禁在 Linux GCC 上跑 POSIX `ucontext` 与 libasan。
- **单头与静态检查历史记录**：当时对 `include/` 下 33 个头做了单独包含和先 `<peglib.h>` 后包含两种无 `/bigobj` `/W4 /WX` 编译（66/66 通过）；收尾删除无人引用的兼容薄头 `input.h` 后变为 32 个头（64 次）。当时 Windows MSVC 下 `PEGLIB_ENABLE_CLANG_TIDY` 因 CMake 默认给 cl 模式 clang-tidy 传 `-std:c++20` 与 `/RTC1` 需要未入库的参数转换 wrapper；本次收尾在 CMake 中明确限定 `PEGLIB_ENABLE_CLANG_TIDY` 仅支持 GNU/Clang 工具链并在 MSVC 配置阶段提前给出清晰报错。
- **R3 收尾改变的其他测试/CMake 口径**（后续验收以根 `README.md` 和 `DESIGN.md` 为准）：
  - 原默认 `ALL` 中的 12 个阶段探针 OBJECT 目标全部移出 CMake；
  - `peglib_yueshi_compat_test` 与 `peglib_yueshi_frontend_test` 从 peglib `test/` 移除（原 compat 目标把 5 个 yueshi 测试源文件的 **81 个用例**重复编译和运行了一遍；这 5 个 TU 保留在 yueshi 自己的 `yueshi_lua_lex_test`/`parser_test`/`parser_corpus` 中并继续链接 `peglib_test_warnings`）；前端测试清理自比用例后移到 `yueshi/test/frontend_test.cpp` 注册为 `yueshi_lua_frontend_test`；
  - 18 个 `compile_fail` 测试与 `peglib_warnings_are_errors`（共 19 个在同一构建目录调用 `cmake --build` 的测试）由 `RUN_SERIAL` 改为共享 `RESOURCE_LOCK peglib_build_tree`；
  - `compile_fail` 由 14 个增为 **18 个**（14 个匹配 6 种固定 peglib 文案 + 4 个匹配原生诊断标识符）；全量默认配置 CTest 由 61 项变为 **64 项**（43 个 doctest exe + 18 个 `compile_fail` + 3 个 CMake 自检）；
  - `yueshi` 旧拥有字符串 `Token`、`tokenize()`、`Parser(vector<Token>)`、`set_source` 与 `AstDocument::memory_usage()` 移除，测试直接走生产 `TokenStream`；yueshi 语法失败诊断修复了旧 `d->position() > consumed` 过滤把 `")"`/`"return )"` 等失败诊断清空的问题，并消除词法失败后的 `near ''` 级联误报。
