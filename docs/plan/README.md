# 执行计划

本目录保存分阶段验收的设计及其最新实施/门槛状态。当前项目实现以 [DESIGN.md](../DESIGN.md) 为准，性能基线与测量协议以 [PERFORMANCE.md](../PERFORMANCE.md) 和 `test/perf/` 为准。

## 直接语义归约

[直接语义归约：执行计划与核心数据结构设计](DIRECT_SEMANTICS.md)

目标是以“识别 + 类型化 ACT 局部归约”取代非 LR 的“识别 → 事件 → fold”，通过静态 `Build/Drop` 选择性生成产物，并在验证后简化 `parse/recognize` API。

当前状态（2026-12-24）：S0–S4 已实施并测试（`parse_direct` / `recognize_direct` 为新增实验入口，`peglib` 与 `AstDocument` 可选 undo 事务均已落地）。S3 通用门显示纯识别 Drop、长标量和部分轻量值场景有显著时间/内存收益；S4 在含投机 AST 丢弃的负载上证明单调原型已慢于 capture，因此按门槛**停止 Lua 全图 direct AST 默认适配**，不执行 S7 的 `parse` 改名或 Tree/Event/CaptureRecord 删除。完整数据与复现命令见主文档第 17 节。

文档包含：

- 可替换的 ACT、异常和 Tree 语义；
- `DirectResult`、`DirectOutputPlan`、`DirectContext` 和分支 Mark；
- 输出事务、AST undo journal、列表和 LR seed 所有权；
- S0–S7 各阶段的改动范围、测试、性能门槛和停止条件；
- Tree、Event、CaptureRecord 与 bytecode backend 的独立删除依赖。

## RecognitionTable 与统一 SemanticActions

[RecognitionTable：统一识别、packrat 与 SemanticActions](RECOGNITION_TABLE.md)
[评审与实施背景：wolverine-lightray-big-barda.md](wolverine-lightray-big-barda.md)

当前状态（2026-12-25）：`perf/recognition-table` 分支 **R0、R1 与 R2 已实施并通过 MSVC 验收**（R0 见主文档第 12 节，R1 见第 13 节，R2 首轮见第 14 节历史快照，typed Actions `reducer` 单入口定稿见 §8.2 与第 15 节），R3–R5 未实施。

- **R0**：交付 `recognition_entry.h`、`recognition_memo.h`、`recognition_scope.h`、`recognition_table.h`、`semantic_actions.h`、`parse.h` 骨架与 typed 类型推导，建立无 `ACT` 的 typed / 固定 value_type SemanticActions 契约。
- **R1**：落地默认 packrat 识别核心（非 LR seed 失败重入语义、无 skipper/recovery、`diag_none`），新增 `static_info.h`、`static_effects.h`、`choice_plan.h`、`rule_plan.h` 与五个 `recognizer_*.h` 头，直接遍历未绑定 AST（不实例化 `bound_rule`），定义 `G::recognize` 两个公开重载（Drop 语义 body 保留识别 memo）与内部 `detail::rec::recognize_into_table<..., Build>`（Build 按 §6.3 BodyItem 契约写 body），实现 `choice`/`optional`/`repetition`/`group` 控制项、memo 三态命中与重入、摊销 cut/floor memo 链接清除与表异常复用。公开 `G::recognize` 以 `requires DiagNoneContext<Ctx>` 约束。
- **R2**：定义 `RecognitionTable::seal(EntryRef)&&`（线性三段非递归可达标记、密集重编号、精确 reserve 拷贝，仅保留 `status`/`skip`，丢弃 memo/scratch/scope 与不可达投机 entry，处理共享子树）、`ParseResult::reduce`、`G::parse` 四个重载，并新增 `peg::parse_recognition<G, Tag>` 两个自由函数（既供 `recognition_grammar` 委托，也供未改继承关系的既有 `PEG_GRAMMAR` 类型直接调用）；`parse(ctx, actions)` 捷径从工作表直接归约不 seal 不复制表，识别失败不执行任何 Actions。typed 运行时归约拆为 `semantic_node_types.h`/`semantic_type_deduce.h`（类型代数与不动点）与 `semantic_reduce_typed.h`（归约）：共享单个顶层 `InferenceData::map` 纯查表、未绑定 AST 驱动游标、左到右栈帧 continuation 以 xvalue 传给 `actions.reducer(Tag{})(span, ...)`（move-only、无逐规则临时 vector）、统一 `BranchCallMode`（含分隔列表 1-`vector` 回退与 1/0 参数透明分支）。typed Actions 定稿为**单入口 `actions.reducer(Tag{})`**，首轮的 `actions.reduce(Tag{}, ...)` 与 `Actions::result_type<Tag>` 提示均已删除：规则结果类型静态种子取自 `Reducer::result_type`、唯一显式返回 `operator()` 返回类型或 `peg::ResultOnlyReducer<R>`（`void` 规则经 `box<void>` 也可播种），优先级在 `RULE(name,T)` 锚点之后、`Map` 之前且不入 `Map`；`InferenceData::ok` 与 `rule_box` 对非固定 `value_type` 统一做整图验证（根类型经 `lookup_rule` 解析且 `AllRulesVerified` 通过），消除锚点/种子根的验证短路，验证范围严格限定到各分支实际选中的调用模式。固定 value_type 归约提供 `ReductionArena<V>`（逆序回滚析构、跨兄弟复用容量）、`FixedValueReducer`（`enter → reduce_custom → chain → reduce` 静态分派、`chain_pre_rhs` 与带 `rhs_tok` 的 `chain_step` 可选 hook 保留旧 `BytecodeBackend` chain 行为）、`peg::reduce_cursor_child`/`reduce_entry_value` custom 游标辅助以及 `EntryCursor::index`/`advance_to`/`reducer_context` 与 `ActionContext` 非 const `input()` 重载。yueshi 通过 header-only 桥接头 `yueshi/include/lua/recognition_actions.h` 接入 AST（typed）与 bytecode（固定 value_type），不改既有 yueshi 文法/后端源码。
- **跨编译器常量求值修复（R2 连带修复 R1 头）**：R1 `static_effects.h` 的 `RecReachesCut` 原实现按路径 `seen` 枚举简单路径，在大菱形 DAG（如 yueshi `LuaParser` 的 `unop_exp`）上指数展开并超过 Clang 默认 1,048,576 常量求值步数上限；R2 改为入队去重 BFS 的精确等价线性图可达（公开函数签名与布尔结果不变），Clang 默认步数下 `maximum step limit` 降为 0，`yueshi_ast` 编译探针峰值工作集随之从约 2.1 GB 降到约 1.07 GB。
- **测试与门禁**：`peglib_recognition_reduce_test` 现为 **27 用例 / 14,352 doctest 断言**（另加大量编译期 `static_assert`；含与 legacy `parse_ast` 的 3,600 组随机差分及 `reducer` 种子/透明环/值类别/短路回归新测试）与 `yueshi_lua_recognition_test`（7 用例 / 1,220 断言：curated 与官方全部 33 个 `.lua` 语料 AST `ASTPrinter::to_sexp` 差分、递归 `Prototype` 全字段字节码指纹与 `verify` 差分、VM 执行结果/输出差分、同一密封表 AST+bytecode 多消费者复用、失败与部分块零 Action 计数断言，源文件未改原样通过）。R0 `peglib_recognition_table_test`（16/279，typed Actions 已迁移到 `reducer`）与 R1 `peglib_recognition_core_test`（31/2,460,924）回归全过；MSVC Release（17 个定向目标 0 告警，6/6 CTest）、Debug `/W4 /WX`（14 个 peglib 测试与探针目标含 r2 probe 5/6 共 14 个，0 告警、0 C4702/C4717，3/3 CTest；yueshi Debug 目标因未改动的既有 `bytecode_backend.h:907` 在 `/Od` 下有 C4702 不纳入，yueshi 在 Release 与 ASan 验证）、MSVC ASan **4/4 CTest 0 报告**（4 个 exe 均核实导入 ASan DLL，含 yueshi 全语料用例）均已通过，VS 自带 clang-tidy 22.1.3（模式 1/2/3/5/6 与 yueshi 桥接在过滤头下 0 诊断、0 步数超限；无过滤 mode 3 仅 2 条既有基线）、clang-format 22.1.3 dry-run、ASCII/<800 行、无 `/bigobj` 单头与 `tidy_check.cpp`（19/19）、旧目标 touch 零重编实证全部通过（本地未跑 GCC/Clang 编译器构建矩阵，CI 矩阵兜底；Clang 22.1.3 前端经 clang-tidy 验证了默认常量步数下全 LuaParser 实例化 0 `maximum step limit`）。定稿实测汇总见主文档 §15.4，首轮数字保留在 §14。

目标是以 RULE 识别、RecognitionEntry 表和独立 SemanticActions 替代多套执行器：RecognitionEntry 同时承载识别产物与 packrat 答案，MemoBuckets 只保存 EntryRef，rewind/cut/seal 都是 RecognitionTable 操作。最终公开 API 围绕 `G::parse` 族收敛，并评审取消 `ACT(name)` 和旧 `parse_*` 入口。

目标是以 RULE 识别、RecognitionEntry 表和独立 SemanticActions 替代多套执行器：RecognitionEntry 同时承载识别产物与 packrat 答案，MemoBuckets 只保存 EntryRef，rewind/cut/seal 都是 RecognitionTable 操作。最终公开 API 围绕 `G::parse` 族收敛，并评审取消 `ACT(name)` 和旧 `parse_*` 入口。

设计约定：

- 默认 packrat，无 memo/静态省略 memo 留待重构后的新基线决定；
- EntryRef 稳定，回溯恢复轻量 scratch/scope，不覆盖已发布 entry；
- `parse(ctx, actions)` 直接归约，`parse(ctx)` 通过 seal 只发布最终接受路径；
- typed Actions 与固定 `value_type` Actions 共用表，支持 AST/bytecode；
- 新头文件按职责拆分，避免形成新的大型单体头；
- 重构期不设逐阶段运行时间门，完整迁移后重新建立 benchmark 和性能目标。

本地门禁只定向构建受影响目标并运行对应测试（新 API 通过 `<peglib/parse.h>` 显式 opt-in，不进旧伞头 `<peglib.h>`，旧目标与 compile-fail 用例均不依赖新头）。R2 本地门禁（MSVC，`--target` 定向构建，绝不跑全量 `ALL_BUILD`）：

```powershell
# Release（R0/R1/R2 单测、R0/R1/R2 编译探针、yueshi R2 桥接差分测试，以及零重编控制目标）
cmake -S . -B build-r0-msvc -G "Visual Studio 18 2026" -A x64 -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build build-r0-msvc --config Release --target peglib_recognition_table_test peglib_recognition_core_test peglib_recognition_reduce_test yueshi_lua_recognition_test peglib_recognition_r0_probe_1 peglib_recognition_r0_probe_2 peglib_recognition_r0_probe_3 peglib_recognition_r1_probe_1 peglib_recognition_r1_probe_2 peglib_recognition_r1_probe_3 peglib_recognition_r2_probe_1 peglib_recognition_r2_probe_2 peglib_recognition_r2_probe_3 peglib_recognition_r2_probe_5 peglib_recognition_r2_probe_6 peglib_commit_test peglib_direct_test
ctest --test-dir build-r0-msvc -C Release -R '^(peglib_recognition_table_test|peglib_recognition_core_test|peglib_recognition_reduce_test|yueshi_lua_recognition_test|peglib_commit_test|peglib_direct_test)$' --output-on-failure

# Debug 定向构建与测试（多配置目录，3 个 peglib 识别测试 + 11 个 R0/R1/R2 探针共 14 个目标）
cmake -S . -B build-r1-msvc -G "Visual Studio 18 2026" -A x64
cmake --build build-r1-msvc --config Debug --target peglib_recognition_table_test peglib_recognition_core_test peglib_recognition_reduce_test peglib_recognition_r0_probe_1 peglib_recognition_r0_probe_2 peglib_recognition_r0_probe_3 peglib_recognition_r1_probe_1 peglib_recognition_r1_probe_2 peglib_recognition_r1_probe_3 peglib_recognition_r2_probe_1 peglib_recognition_r2_probe_2 peglib_recognition_r2_probe_3 peglib_recognition_r2_probe_5 peglib_recognition_r2_probe_6
ctest --test-dir build-r1-msvc -C Debug -R '^(peglib_recognition_table_test|peglib_recognition_core_test|peglib_recognition_reduce_test)$' --output-on-failure

# 编译规模测量（cl 直编、无 /bigobj、默认 3 样本，模式 1/2/3/5/6 + yueshi AST typed 模式 4；加 -SkipYueshiAst 可跳过模式 4）
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/recognition_r2_scale.ps1 -Samples 3
```

MSVC ASan 配置需保留异常并开启调试信息（否则覆盖默认 `CMAKE_CXX_FLAGS` 会丢 `/EHsc` 并触发 C5072 警告即错误）：传 `-DCMAKE_CXX_FLAGS="/EHsc /Zi /fsanitize=address"` 与 `-DCMAKE_EXE_LINKER_FLAGS=/DEBUG`，构建测试目标后把 MSVC `bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll` 放到测试 exe 同目录再跑 CTest。clang-tidy 22.1.3 使用 `test/perf/recognition_r2_probe.cpp`（`RECOGNITION_R2_PROBE_MODE` 1/2/3/5/6）与 `test/perf/recognition_r2_yueshi_probe.cpp`（用 `--header-filter` 限定 R0–R2 新核心头与 `recognition_actions.h`），避免在未改的旧头上混入手工参数基线告警；定稿门禁与规模数据见主文档 §15.4–§15.5（含同时间窗交错配对 A/B 消除环境漂移后的对照结论；首轮数据保留在 §14.5/§14.6 作历史对照），R1 门禁数据保留在主文档 §13.6。

旧执行器全套测试交给 CI 全矩阵（或本地改动共享旧头文件 / 进入 R3 迁移删除旧入口时）执行。
