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

当前状态（2026-12-24）：`perf/recognition-table` 分支 **R0 与 R1 已实施并通过 MSVC 验收**。R0 交付 `recognition_entry.h`、`recognition_memo.h`、`recognition_scope.h`、`recognition_table.h`、`semantic_actions.h`、`semantic_reduce_typed.h`、`parse.h` 骨架（见主文档第 12 节）。R1 落地默认 packrat 识别核心（无 ACT、非 LR、无 skipper/recovery、`diag_none`）：新增 `static_info.h`、`static_effects.h`、`choice_plan.h`、`rule_plan.h` 与五个 `recognizer_*.h` 头，直接遍历未绑定 AST（不实例化 `bound_rule`），定义 `G::recognize` 两个公开重载（Drop 语义 body 保留识别 memo）并提供内部 `detail::rec::recognize_into_table<..., Build>`（Build 按 §6.3 BodyItem 契约写 body）；实现 `choice`/`optional`/`repetition`/`group` 控制项、memo 三态命中与重入种子失败、`SkipMode` memo 键、摊销 cut/floor memo 链接清除、异常安全回滚与表复用、`ChoicePlan`/共享前缀加速及列表/chain 静态计划信息。R1 单测 31 用例 / 2,460,924 断言全过（含评审修复后的新增回归：无可用 `contains` 的 `classified` 谓词/matcher 安全回退、无外层规则帧下循环 `ScopeDepthGuard` 异常收栈、`token_id` 非表模式单趟 FIRST 分派差分），含 19 个非左递归规则入口在 5,000+ 随机串上与 legacy `diag_none` 执行器的差分；公开 `G::recognize` 以 `requires DiagNoneContext<Ctx>` 约束 `diag_none`（内部 `static_assert` 兜底），R0 测试仅把 `recognize` 两行类型断言的探测上下文改为 `diag_none`（`parse` 断言与 16/279 计数不变）。评审修复后复测范围为 MSVC Release 与静态/规模门禁（Debug/ASan 初版实测值保留在主文档 §13.6 并注明口径）。R1 边界内编译/测试只用 MSVC，并用 VS 自带 clang-tidy/clang-format 22.1.3 检查；全部数据见主文档第 13 节。`G::parse`/`seal`/`reduce` 函数体留 R2 定义；`<peglib/parse.h>` 仍显式 opt-in 不进 `<peglib.h>`；旧 `PEG_GRAMMAR` 执行器未改动。

目标是以 RULE 识别、RecognitionEntry 表和独立 SemanticActions 替代多套执行器：RecognitionEntry 同时承载识别产物与 packrat 答案，MemoBuckets 只保存 EntryRef，rewind/cut/seal 都是 RecognitionTable 操作。最终公开 API 围绕 `G::parse` 族收敛，并评审取消 `ACT(name)` 和旧 `parse_*` 入口。

设计约定：

- 默认 packrat，无 memo/静态省略 memo 留待重构后的新基线决定；
- EntryRef 稳定，回溯恢复轻量 scratch/scope，不覆盖已发布 entry；
- `parse(ctx, actions)` 直接归约，`parse(ctx)` 通过 seal 只发布最终接受路径；
- typed Actions 与固定 `value_type` Actions 共用表，支持 AST/bytecode；
- 新头文件按职责拆分，避免形成新的大型单体头；
- 重构期不设逐阶段运行时间门，完整迁移后重新建立 benchmark 和性能目标。

本地门禁只定向构建受影响目标并运行对应测试（新 API 通过 `<peglib/parse.h>` 显式 opt-in，不进旧伞头 `<peglib.h>`，旧目标与 compile-fail 用例均不依赖新头）。R1 本地门禁（MSVC，`--target` 定向构建，绝不跑全量 `ALL_BUILD`）：

```powershell
# Release（R0 + R1 单测、R0/R1 三个编译探针，以及零重编控制目标）
cmake -S . -B build-r0-msvc -G "Visual Studio 18 2026" -A x64 -DCMAKE_CONFIGURATION_TYPES=Release
cmake --build build-r0-msvc --config Release --target peglib_recognition_table_test peglib_recognition_core_test peglib_recognition_r0_probe_1 peglib_recognition_r0_probe_2 peglib_recognition_r0_probe_3 peglib_recognition_r1_probe_1 peglib_recognition_r1_probe_2 peglib_recognition_r1_probe_3 peglib_commit_test peglib_direct_test
ctest --test-dir build-r0-msvc -C Release -R '^(peglib_recognition_table_test|peglib_recognition_core_test|peglib_commit_test|peglib_direct_test)$' --output-on-failure

# Debug 定向构建与测试（多配置目录）
cmake -S . -B build-r1-msvc -G "Visual Studio 18 2026" -A x64
cmake --build build-r1-msvc --config Debug --target peglib_recognition_table_test peglib_recognition_core_test peglib_recognition_r0_probe_1 peglib_recognition_r0_probe_2 peglib_recognition_r0_probe_3 peglib_recognition_r1_probe_1 peglib_recognition_r1_probe_2 peglib_recognition_r1_probe_3
ctest --test-dir build-r1-msvc -C Debug -R '^(peglib_recognition_table_test|peglib_recognition_core_test)$' --output-on-failure

# 编译规模测量（cl 直编、无 /bigobj、默认 3 样本）
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/recognition_r1_scale.ps1 -Samples 3
```

MSVC ASan 配置需保留异常并开启调试信息（否则覆盖默认 `CMAKE_CXX_FLAGS` 会丢 `/EHsc` 并触发 C5072 警告即错误）：传 `-DCMAKE_CXX_FLAGS="/EHsc /Zi /fsanitize=address"` 与 `-DCMAKE_EXE_LINKER_FLAGS=/DEBUG`，构建两个测试目标后把 MSVC `bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll` 放到测试 exe 同目录再跑 CTest。clang-tidy 22.1.3 使用 `test/perf/recognition_r1_probe.cpp`（三种 `RECOGNITION_R1_PROBE_MODE`）而非含 `direct.h` 的 `test/tidy_check.cpp`；详细参数与结果见主文档 §13.6。

旧执行器全套测试交给 CI 全矩阵（或本地改动共享旧头文件 / 进入 R3 迁移删除旧入口时）执行。
