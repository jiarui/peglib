# 历史档案索引（非规范文档）

> **非规范声明**：本目录保存 R3 之前的方案/性能研究与 R0–R3 迁移过程快照，**只用于追溯历史决策、实验结论和基线数据**。文中出现的 `ACT`、`parse_direct`、`parse_ast*`、tree/capture 执行器、skipper/recovery、`recognition_grammar`、`parse_recognition`、旧 `Token`/`ParserMode` 接口以及 `peglib_bench*`/`yueshi_frontend_bench` 等 benchmark 目标和脚本**均已删除，不能在本分支上编译或运行**。
>
> 现行规范与使用说明只有：
>
> - 用户指南与构建测试命令：[../../README.md](../../README.md)
> - 内核与 SemanticActions 契约：[../DESIGN.md](../DESIGN.md)
> - 当前变更与 pre-R3 迁移指南：[../../CHANGELOG.md](../../CHANGELOG.md)
> - 待办事项：[../../TODO.md](../../TODO.md)

## 文件清单

| 文件 | 内容 | 对应历史基线 |
|---|---|---|
| [PERFORMANCE-pre-R3.md](PERFORMANCE-pre-R3.md) | pre-R3 围绕 tree/capture/`ACT`/direct/skipper/recovery 的性能分析与优化实验记录 | `main` 即 `a155efd` 之前的分支历史 |
| [BASELINE-pre-R3.md](BASELINE-pre-R3.md) | pre-R3 通用 PEG benchmark 协议与基线表（对应已删除的 `bench.cpp` 等驱动） | `main` = `a155efd` |
| [FRONTEND_BASELINE-pre-R3.md](FRONTEND_BASELINE-pre-R3.md) | pre-R3 Lua 前端基准协议、内存测量与逐实验记录摘要（官方 Lua 5.4.8 参照 tarball SHA-256 亦记于此） | `main` = `a155efd` 及更早测量 |
| [DIRECT_SEMANTICS.md](DIRECT_SEMANTICS.md) | 已删除的直接语义归约（`direct.h`）与回滚事务（`transaction.h`/`AstUndo`）S0–S7 方案与停止条件记录 | `a155efd` |
| [recognition-table-r0-r3-log.md](recognition-table-r0-r3-log.md) | RecognitionTable R0–R3 浓缩实施记录、关键取舍理由与代表性历史规模/验证摘要 | R0 `2b8cb68`、R1 `a5b783d`、R2 `0e0dd18` / `f4145f5`、R3 `845028f` / `8dcc97f` |
| [CHANGELOG-history.md](CHANGELOG-history.md) | 原 `CHANGELOG.md` 在单一 `[Unreleased]` 下累积的历史条目（含 pre-R3 及已被 R3 取代的 R0/R1/R2 实验条目） | 各条目对应历史 commit |
| [yueshi-todo-history.md](yueshi-todo-history.md) | yueshi 旧 `TODO.md` 原文快照（M1–M5 里程碑过程、旧 corpus 矩阵与 M4 时期的 deferral 清单） | 归档时原文 |

## R4/R5 未执行计划与未保留副本的草稿

- `docs/plan/wolverine-lightray-big-barda.md`：**未归档、保留在 `docs/plan/` 原路径**（见 [../plan/wolverine-lightray-big-barda.md](../plan/wolverine-lightray-big-barda.md)）。它是 RecognitionTable 的 R0–R5 总计划，R0–R3 已完成，但 §9 第 5、6 项的 R4（重建 benchmark）与 R5（依据新基线优化）**尚未执行**，因此不作为历史草稿退休；顶部已补注状态说明，正文保持原文（正文内“本轮只落设计文档”等仅为最初规划回合约束，引用 `RECOGNITION_TABLE.md` 处按现行 `docs/DESIGN.md` 理解）。
- 以下文件没有另建副本，直接由 git 历史保存：
  - `docs/EAGER_SEMANTICS.md`：从未实施的“即时语义值与延迟副作用”提案（基线 `eb2dade`），前提为保留 `ACT`、事件流与 capture 执行器，已在 R3 失去适用对象。
  - `docs/plan/RECOGNITION_TABLE.md`：R0–R3 的主设计+阶段日志合并文档。其现行规范部分已由 [../DESIGN.md](../DESIGN.md) 吸收并更新到 R3 后状态，过程日志浓缩为 [recognition-table-r0-r3-log.md](recognition-table-r0-r3-log.md)，原文见 git 提交 `8dcc97f`。

此外，pre-R3 的 `DESIGN.md`（包含旧 `I1–I14` 编号、`4.3` 计划形状、`4.5` 模板深度、`8.3` 负例清单与附录 A 等章节）完整保存在提交 `a155efd` 中；本目录归档文档里提到的旧 `DESIGN.md` 章节号均指那一版，而非现行 [../DESIGN.md](../DESIGN.md)。
