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
