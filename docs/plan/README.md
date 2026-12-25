# 实施计划目录

本目录索引当前总计划与尚未实施的阶段计划。规范、用户用法与迁移说明不在此重复：

- 内核与 SemanticActions 现行硬契约规范：[`docs/DESIGN.md`](../DESIGN.md)
- 用户 API、CMake 选项与构建/测试命令：[根 `README.md`](../../README.md)（构建与 CTest 命令只在根 README 维护一份）
- 相对 pre-R3 的净变更与迁移对照表：[`CHANGELOG.md`](../../CHANGELOG.md)
- 当前未完成事项清单（含 R4/R5 候选项）：[`TODO.md`](../../TODO.md)

## 总计划（R0–R5）

- [`wolverine-lightray-big-barda.md`](wolverine-lightray-big-barda.md)：**RecognitionTable R0–R5 总计划原文**（顶部附状态补注，正文未删改）。
  - **R0–R3 已实施完成**：识别核心、typed/固定 `value_type` Actions 与 `seal`、左递归/诊断/能力迁移与旧执行器删除均已完成。
  - **R4 未实施（总计划 §9 第 5 项）**：在新公开 API 上重建 quick/full benchmark 与新基线，分解识别、memo hit/miss、entry/body 写入、`seal`、Actions、AST/bytecode，覆盖成功/失败、重访与病态回溯、实时与 retained 内存、编译规模；**先记录新基线，再设目标**。R4 启动时可依据 §9.5 在本目录新建专项细化计划（如 `R4_BENCHMARKS.md`），并决定是否保留官方 Lua 5.4.8 参照基准（`third_party/lua-5.4.8`）。
  - **R5 未实施（总计划 §9 第 6 项及 §1/§5/§6/§7 的 deferred 项）**：依据 R4 新基线逐项独立配对评估 memo 布局/静态省略 memo/无 memo 对照、Entry 物理压缩（如 24 B header）、Drop/Eager、摊销分块 mark/sweep（及容量驱逐对严格线性保证的影响）、`stale_memo_entry` 查找预检、极长 LR 链迭代归约等。候选清单汇总在根 [`TODO.md`](../../TODO.md) 的 Open 列表。

## 历史设计文档与归档索引

- 原合并设计文档 `docs/plan/RECOGNITION_TABLE.md` 在 R3 收尾退休：现行规范部分由 [`docs/DESIGN.md`](../DESIGN.md) 吸收并更新到 R3 后状态，R0–R3 过程浓缩为 [`recognition-table-r0-r3-log.md`](../archive/recognition-table-r0-r3-log.md)；原文保存在 git 提交 `8dcc97f` 中。
- 其余历史方案、pre-R3 性能记录与基线表的归档位置和 git 检索 commit 统一见 [`docs/archive/README.md`](../archive/README.md)。
