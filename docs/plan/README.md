# 执行计划

本目录保存分阶段验收的设计及其最新实施/门槛状态。当前项目的公开 API 与架构以 [DESIGN.md](../DESIGN.md)、根 [README.md](../../README.md) 和 [RECOGNITION_TABLE.md](RECOGNITION_TABLE.md) 为准。

## 直接语义归约（历史档案）

[直接语义归约：执行计划与核心数据结构设计](DIRECT_SEMANTICS.md)

**当前状态：历史方案档案，相关代码已在 R3 全部删除。** S0–S4 曾实施 `parse_direct`/`recognize_direct`、可选 `peglib`/`AstDocument` undo 事务（`transaction`/`AstUndo`）与 `direct.h` 等实验执行器；R3 已将这些代码、公开入口、头文件与对应测试/benchmark 驱动全部移除，不再有任何可编译的 `parse_direct` 实现。本文原文保留作方案演进与 S4 停止条件的历史记录，请勿按其中入口编写代码。

文档原文包含（均为历史描述）：

- 当时的 `ACT`、异常和 Tree 语义假设；
- `DirectResult`、`DirectOutputPlan`、`DirectContext` 和分支 Mark；
- 输出事务、AST undo journal、列表和早期 LR seed 所有权设想；
- S0–S7 各阶段的改动范围、测试、性能门槛和停止条件；
- Tree、Event、CaptureRecord 与 bytecode backend 的当时删除依赖评估。

## RecognitionTable 与统一 SemanticActions

[RecognitionTable：统一识别、packrat 与 SemanticActions](RECOGNITION_TABLE.md)
[评审与实施背景：wolverine-lightray-big-barda.md](wolverine-lightray-big-barda.md)（历史评审背景稿）

当前状态（2026-12-25）：`perf/recognition-table` 分支 **R0、R1、R2 与 R3 已实施**（R0–R2 过程记录见主文档第 12–15 节历史快照，其中引用的旧执行器、`parse_recognition`、`recognition_grammar`、`recognition_actions.h` 等已在 R3 删除；R3 定稿契约与实测门禁见主文档第 16 节及 §3–§10），R4–R5 未实施。

- **R3 最终形态（现行）**：识别器是唯一的 packrat + 回溯 + cut 引擎，产物为 `RecognitionTable`；公开入口为 `peg::grammar` 上的 4 个 `G::parse` 与 2 个 `G::recognize`（`ParseResult` 拥有 seal 后只读表并可被多个 Actions 顺序复用），无 `ACT`、无 `NodeType`、单参 `PEG_GRAMMAR(Name)`。支持版本化 Warth 左递归（不可变版本 entry + `MemoBuckets::replace` 原位换当前 best + 候选不提前入桶）、`diag_full`/`diag_single`/`diag_none` 三种诊断、`PEG_LABEL` 与 `take_error()`；不支持 `PEG_SKIPPER`/`lexeme`（文法写显式 `ws`）与 `PEG_RECOVER`。typed Actions 走 `actions.reducer(Tag{})`，固定 `value_type` Actions 走静态 hooks（`enter`/`reduce`/`reduce_custom`/`leaf`/`make_list`/`make_optional`/chain）。yueshi 生产 lexer、parser、AST 与 bytecode 编译全部直接运行在这套新 API 上（`parser_actions.h`/`lex_actions.h`/`BytecodeBackend`），旧的 tree/capture/direct/fold/transaction 执行器、7 个旧头与实验桥均已删除。
- **R0–R2（阶段历史要点，部分符号已在 R3 移除）**：
  - **R0**：交付 `RecognitionEntry`/`BodyItem`/`EntryRef`/`EntryView`、`RecognitionTable` Mark/rewind 骨架、`MemoBuckets`、`ScopeStack`、`semantic_actions.h` 与无 `ACT` 的 typed/固定 `value_type` SemanticActions 契约。
  - **R1**：落地非 LR 默认 packrat 识别核心与 `static_info.h`/`static_effects.h`/`choice_plan.h`/`rule_plan.h`/五个 `recognizer_*.h`，直接遍历未绑定 AST 类型而不实例化 `bound_rule` 类体；BodyItem 契约见主文档 §6.3。当时的 `DiagNoneContext` 限制已在 R3 解除。
  - **R2**：落地 `RecognitionTable::seal`（非递归线性三段可达标记、密集重编号、精确 reserve 拷贝，只保留 `status_mask`）、`ParseResult` 与 4 个 `G::parse` 重载、typed `actions.reducer(Tag{})` 单入口定稿与整图验证 `InferenceData::ok`、固定 `value_type` `ReductionArena<V>` 与 `chain_pre_rhs`/带 `rhs_tok` 的 `chain_step`/`reduce_custom` 游标契约。R2 的临时桥（`peg::parse_recognition`、`recognition_grammar`、`yueshi` 的 `recognition_actions.h` 与 `LuaAstActions`/`LuaBytecodeActions` 包装层）以及 `lexeme`/`SkipMode`/`skip` flag 均已随 R3 删除。
  - **跨编译器常量求值修复（R2 引入、R3 保留）**：`RecReachesCut` 改为入队去重 BFS 的精确等价图可达，消除大菱形 DAG 上的指数枚举，Clang 默认常量求值步数下 `maximum step limit` 为 0。R3 另将 `choice_plan.h` 探针类型改为命名空间级 `TableProbe<Key>`，消除 `Probe` 嵌套类型导致的 `Probe × AST` 实例化爆炸。
  - **测试规模演进**：R0–R2 的定向测试规模与当时门禁数字保留在主文档 §12–§15（历史快照，含当时仍存在的 `parse_ast` 差分等）；R3 删除旧执行器后改为全量 `ALL` 构建与全量 CTest（含全部单测、yueshi 全套测试与官方 Lua 5.4.8 语料、14 个 `compile_fail`、warnings/subproject/configure 自检），最新实测数字见主文档 §16.5–§16.6。

设计约定（现行）：

- 默认 packrat（MemoBuckets 链式桶头指向 `RecognitionEntry`，entry 自身携带 key/answer），memo 布局与静态省略 memo 留待 R4 新基线后在 R5 评估；
- EntryRef 是稳定下标，回溯恢复轻量 scratch/scope，不覆盖已发布终态 entry（LR 通过新版本 entry + 桶内原位替换增长）；
- `G::parse(ctx, actions)` 从工作表直接归约不 seal，`G::parse(ctx)` 通过 seal 只发布最终接受路径，`G::recognize` 用 Drop body；
- typed Actions 与固定 `value_type` Actions 共用同一 sealed 表，支持 AST 与 bytecode 多消费者；
- 新头文件按职责拆分，单个头不超过 800 行；`<peglib.h>` 包含全部新 API，`<peglib/parse.h>` 也可独立包含；
- R3 不设运行时间性能门，benchmark 在 R4 以新公开 API 重建后再设目标。

R3 本地全量门禁命令（Windows MSVC；Linux 由 CI 矩阵以 GCC 15 / Clang 22 Debug/Release、ASan+UBSan 与 gcovr 覆盖执行）：

```powershell
# MSVC Release 全量构建与全量 CTest
cmake -S . -B build-r3-msvc -G "Visual Studio 18 2026" -A x64 -DCMAKE_CONFIGURATION_TYPES=Release -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON -DPEGLIB_BUILD_BENCHMARKS=OFF
cmake --build build-r3-msvc --config Release --parallel 6
ctest --test-dir build-r3-msvc -C Release --output-on-failure

# MSVC Debug 全量构建与全量 CTest（不预设 CMAKE_BUILD_TYPE）
cmake -S . -B build-r3-debug-msvc -G "Visual Studio 18 2026" -A x64 -DCMAKE_CONFIGURATION_TYPES=Debug -DPEGLIB_BUILD_TESTS=ON -DPEGLIB_BUILD_YUESHI=ON -DPEGLIB_BUILD_BENCHMARKS=OFF
cmake --build build-r3-debug-msvc --config Debug --parallel 4
ctest --test-dir build-r3-debug-msvc -C Debug --output-on-failure

# 编译规模与无 /bigobj 探针脚本（直接调 cl）
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/recognition_r0_scale.ps1 -Samples 1
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/recognition_r1_scale.ps1 -Samples 1
powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/recognition_r2_scale.ps1 -Samples 1
```

MSVC ASan 配置需保留异常并开启调试信息：传 `-DCMAKE_CONFIGURATION_TYPES=Release -DCMAKE_CXX_FLAGS="/EHsc /Zi /fsanitize=address" -DCMAKE_EXE_LINKER_FLAGS="/DEBUG"`；构建后把 MSVC `VC/Tools/MSVC/*/bin/Hostx64/x64/clang_rt.asan_dynamic-x86_64.dll` 拷到所有测试 `.exe` 所在目录再运行 CTest。clang-tidy 22.1.3 的 CI 目标为 `peglib_tidy_check`（`test/tidy_check.cpp` 仅含 `<peglib.h>` 与 `<peglib/file.h>`，Linux `clang++-22` 原生驱动下 0 告警）；在 Windows MSVC 本地若直接构建该 Ninja 目标，需注意 CMake 会把 `/RTC1` 与 `-std:c++20` 传给 `--driver-mode=cl` 的 clang-tidy（Clang cl 模式不接受 `-std:c++20` 冒号形式且 `/RTC1` 干扰异常设置），本地应用原生 `-std=c++20` 编译参数或经参数转换后运行 clang-tidy 验证。
