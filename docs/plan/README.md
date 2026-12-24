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

当前状态（2026-12-24）：`perf/recognition-table` 分支 **R0 已实施并通过 MSVC 验收**（新头文件 `recognition_entry.h`、`recognition_memo.h`、`recognition_scope.h`、`recognition_table.h`、`semantic_actions.h`、`semantic_reduce_typed.h`、`parse.h`；`peg::recognition_grammar<G>` 无 ACT API 示例与三消费者复用示例编译通过；Entry/BodyItem/MemoBuckets/Mark/rewind 基础不变量单测通过；MSVC 编译时间/峰值内存/`.obj` 规模已记录在主文档第 12 节）。`G::parse`/`seal`/`reduce` 函数体按阶段留给 R1/R2 定义；旧 `PEG_GRAMMAR` 执行器未改动。

目标是以 RULE 识别、RecognitionEntry 表和独立 SemanticActions 替代多套执行器：RecognitionEntry 同时承载识别产物与 packrat 答案，MemoBuckets 只保存 EntryRef，rewind/cut/seal 都是 RecognitionTable 操作。最终公开 API 围绕 `G::parse` 族收敛，并评审取消 `ACT(name)` 和旧 `parse_*` 入口。

设计约定：

- 默认 packrat，无 memo/静态省略 memo 留待重构后的新基线决定；
- EntryRef 稳定，回溯恢复轻量 scratch/scope，不覆盖已发布 entry；
- `parse(ctx, actions)` 直接归约，`parse(ctx)` 通过 seal 只发布最终接受路径；
- typed Actions 与固定 `value_type` Actions 共用表，支持 AST/bytecode；
- 新头文件按职责拆分，避免形成新的大型单体头；
- 重构期不设逐阶段运行时间门，完整迁移后重新建立 benchmark 和性能目标。

本地 R0 门禁只构建受影响的 4 个目标并运行 R0 测试（R0–R2 新 API 通过 `<peglib/parse.h>` 显式 opt-in，不进旧伞头 `<peglib.h>`，旧目标与 compile-fail 用例均不依赖 R0 头）：

```powershell
cmake --build <build-dir> --config Release --target peglib_recognition_table_test peglib_recognition_r0_probe_1 peglib_recognition_r0_probe_2 peglib_recognition_r0_probe_3
ctest --test-dir <build-dir> -C Release -R '^peglib_recognition_table_test$' --output-on-failure
```

旧执行器全套测试交给 CI 全矩阵（或本地改动共享旧头文件 / 进入 R3 迁移删除旧入口时）执行。
