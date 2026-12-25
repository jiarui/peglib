# yueshi Bytecode ISA 与 VM 数据模型规范（v1）

本文档固化 M5 的指令编码、操作码、调用/multret/upvalue/close 不变量、反汇编文本格式和
benchmark 口径。`yueshi/include/lua/bytecode.h` 是本规范中纯编码部分的唯一代码来源。

yueshi 字节码是**自有格式**：不承诺与官方 Lua 5.4 `Proto` 字段或官方 binary dump 字节兼容。
官方 Lua 5.4.8 是指令语义和编译/执行性能的参照；`tree-walker` 永久保留为语义参照。

## 1. 指令字格式

`Instruction = std::uint32_t`，固定 32 位。字段位位置与 Lua 5.4 的 `A`/`k`/`B`/`C` 对齐：

```text
bit:   31              24 23            16 15 14             7 6           0
iABC:  [      C (8)      ][      B (8)     ][k][    A (8)     ][ op (7)     ]
iABx:  [           Bx (17 bits, unsigned)         ][    A (8)  ][ op (7)     ]
iAsBx: [     sBx + 65535 (17 bits biased)         ][    A (8)  ][ op (7)     ]
iAx:   [           Ax (25 bits, unsigned)                     ][ op (7)     ]
isJ:   [           sJ (25 bits two's complement)              ][ op (7)     ]
```

- `opcode`：7 位，范围 `0..61`（`OpCode::COUNT = 62`）。所有格式中 `opcode` 都在 bits `[6:0]`。
- `iABC`：`A` 在 bits `[14:7]`，`k` 在 bit `15`，`B` 在 bits `[23:16]`，`C` 在 bits `[31:24]`。
  `k` 的含义按每条指令单独规定（没有全局默认的“k 就翻转一切”规则）。
- `iABx`：`Bx` 无符号 17 位，`0..131071`（`kMaxBx`）。
- `iAsBx`：`Bx` 为偏置值，`sBx = Bx - 65535`，范围 `-65535..65535`（`kOffsetSBx = 65535`）。
- `iAx`：`Ax` 无符号 25 位，`0..33554431`（`kMaxAx`）。
- `isJ`：`sJ` 为 bits `[31:7]` 的 25 位二进制补码有符号数，范围 `-16777216..16777215`。
- **所有跳转偏移都相对于下一条指令**：`target = jump_pc + 1 + offset`。`target` 必须满足
  `0 <= target < code.size()`，且不得指向作为 `EXTRAARG` 载荷的那条指令本身。
- 编码入口同时提供 `try_encode_*`（越界或格式不匹配返回 `std::nullopt`）和 `encode_*`
  （越界抛 `std::invalid_argument`；在常量求值中抛异常会导致编译期失败）。
  `get_*` 只提取字段、不做合法性判断；合法性由编译器、verifier 和 VM 边界检查负责。

## 2. 版本与容量上限

- `kBytecodeFormatVersion = 1`（binary chunk 容器格式版本，M5.5 使用）。M5.5 的 Prototype 二进制
  序列化必须包含 `line_defined`/`last_line_defined` 与 `LocalDebug` 名称/区间（`string.dump` 与
  `load` 回来的闭包同样支持 `debug.getinfo` 的 `linedefined`/`lastlinedefined`/`activelines`）。
  另补充非 `LuaValue` GC 对象的跨分配根规则：裸 `Prototype*`/`Environment*`/`UpValCell*`（无法用
  `LuaValue` 表示的 GC 对象）跨 `make_*` 分配存活在 C++ 局部变量中时，必须放在 VM 栈/环境链可达槽、
  `Heap::RawPinGuard`（`pin_raw`/`unpin_raw`，`Heap::collect` 自动标记）或 `m_root_slots` 可达引用里；
  `make_root_closure` 入口即以 `RawPinGuard` 钉住 `proto`、以 `RootGuard` 钉住 `env` 值。
- `kBytecodeIsaVersion = 1`（指令集语义版本，与格式版本独立演进）。
- 寄存器编号 `R(0)..R(254)`，即 `kMaxRegister = 254`；`max_stack` 是寄存器数量，`0..255`。
  注意 `try_encode_*` 只校验 8 位字段的线路容量（`0..255`）；寄存器语义上限 `0..254` 及
  `< max_stack` 由编译器和 verifier 检查，避免把纯编码和 VM 容量策略耦合。
- `param_count` 是参数数量，`0..255`（`kMaxParams`），固定参数占据 `R(0)..R(param_count-1)`，
  且 verifier 要求 `param_count <= max_stack`。
- 每个 Prototype 的 upvalue 数量 `0..255`（`kMaxUpvalues`），下标 `0..254`。
- 常量表大小首版上限 `kMaxAx + 1`（`33,554,432`）。`LOADK` 直接编码 `Bx < 131072`；更大的常量
  下标用 `LOADKX` + `EXTRAARG`。超出常量上限时编译器报 `too many constants`。
- 寄存器分配超出 `max_stack` 或临时水位达到 `255` 时编译器报 `too many registers`，绝不截断。

## 3. Prototype 与 UpvalueDesc / LocalDebug 数据模型

Prototype 是 Heap 管理的 GC 对象（`ObjType::Prototype`），字段如下（实现于 M5.1）：

| 字段 | 类型 | 说明 |
|---|---|---|
| `source` | `String*` | chunk 源名（如 `"@file.lua"` 或 `"=stdin"`），非 null，受 GC trace |
| `code` | `std::vector<Instruction>` | 指令序列，非空 |
| `constants` | `std::vector<LuaValue>` | 常量池；首版只允许 `Nil`/`Bool`/`Int`/`Flt`/`Str`，其中 `Str` 被 GC trace |
| `children` | `std::vector<Prototype*>` | 直接嵌套子函数原型，受 GC trace |
| `upvalues` | `std::vector<UpvalueDesc>` | 本函数 upvalue 描述符，按闭包捕获顺序排列 |
| `locals` | `std::vector<LocalDebug>` | 调试局部变量区间，strip 后清空 |
| `lines` | `std::vector<std::uint32_t>` | 每指令一项行号；长度必须为 `0`（无行信息）或 `code.size()` |
| `param_count` | `std::uint8_t` | 固定参数个数 |
| `max_stack` | `std::uint8_t` | 该函数需要的最大寄存器数 |
| `is_vararg` | `bool` | 是否接收 `...`（主 chunk 为 `true`） |
| `line_defined` | `std::uint32_t` | `function` 起始行（1 起始）；主 chunk 为 `0` |
| `last_line_defined` | `std::uint32_t` | `end` 所在行（1 起始）；主 chunk 为 `0` |

`UpvalueDesc`：

- `name`：调试名称，取值为 `constants` 中字符串常量的下标，或 `kNoDebugName`（`0xFFFFFFFF`）。
  运行语义不依赖 `name`；strip 后设为 `kNoDebugName`。
- `index`：当 `in_parent_stack == true` 时是**父函数的寄存器下标**（`0..254`）；当
  `in_parent_stack == false` 时是**父闭包的 upvalue 下标**。
- `in_parent_stack`：`true` 表示捕获父帧栈寄存器，闭包创建时在父帧 `base + index` 上查找或创建
  open `UpValCell`；`false` 表示共享父闭包的第 `index` 个 `UpValCell*`（指针级共享，保证
  `debug.upvalueid`/`upvaluejoin` 语义一致）。
- `is_const`：被捕获变量声明为 `<const>`；编译器拒绝对该 upvalue 赋值，`SETUPVAL` 指向
  `is_const` upvalue 属于编译期禁止的代码（verifier 检查指令的 upvalue 下标范围；const 写入
  由编译器和 VM 的 `SETUPVAL` 防御检查共同保证）。

`LocalDebug`：`name`（同上常量下标或 `kNoDebugName`）、`start_pc`（含）、`end_pc`（不含，
满足 `start_pc <= end_pc <= code.size()`）、`reg`（`< max_stack`）。在 `pc` 处判断局部变量是否
活跃的条件是 `start_pc <= pc < end_pc`（`pc` 为下一条待执行指令下标时对应 `pc - 1` 已执行位置
的换算由 debug API 统一封装）。参数占据 `R(0)..R(param_count-1)`，其 LocalDebug 从函数入口开始。

不可变性：`Prototype` 只在编译期由 `ProtoBuilder` 填充；发布给 `Closure` 后所有字段只读。
编译期间 Heap 不自动 GC（由 `compile_bytecode(Heap&, ...)` 入口的 `Heap::GcSuppressGuard` 强制保证，
禁止阈值 GC 也禁止 stress GC 打断 `ProtoBuilder`/`LoweringContext` 裸 `Prototype*` 树的自底向上组装）；
编译产物返回后立即把 entry `Prototype*` 或闭包锚定到 VM 栈、`_G` 或
`RootGuard`。`Prototype` 不引用 `AstDocument`/`ChunkOwner`：行号直接存数字，源名与名称/字符串
常量都在 GC `String` 中，因此编译完成后 AST 和 `TokenStream` 可以立即释放。

## 4. 操作码总表与精确语义

记：`R(x) = stack[frame.base + x]`；`K(i) = proto->constants[i]`；`U(i)` 为当前闭包第 `i` 个
upvalue；`RK(C)` 表示 `k == true ? K(C) : R(C)`（仅在表中注明 `RK` 处使用）。
`pc` 在执行一条指令前指向该指令自身；未显式写 `pc` 的普通指令执行后 `pc += 1`。
`skip next` 表示 `pc += 2`（跳过紧邻的下一条指令，而不是跳过 `pc+1` 之后的一条）。

### 4.1 值、变量、表与闭包

| 值 | 名称 | 格式 | 精确语义 |
|---:|---|---|---|
| 0 | `MOVE` | ABC | `R(A) := R(B)`（`B` 为寄存器，`C=0, k=0`） |
| 1 | `LOADK` | ABx | `R(A) := K(Bx)` |
| 2 | `LOADKX` | ABC | `R(A) := K(EXTRAARG.Ax)`；下一条必须是 `EXTRAARG`；`B=C=0, k=0` |
| 3 | `LOADBOOL` | ABC | `R(A) := bool(B != 0)`；若 `C != 0` 则 `skip next` |
| 4 | `LOADNIL` | ABC | `R(A)..R(A+B)` 全部置 `nil`（共 `B+1` 个寄存器） |
| 5 | `GETUPVAL` | ABC | `R(A) := value_of(U(B))` |
| 6 | `SETUPVAL` | ABC | `value_of(U(B)) := R(A)`；若 `upvalues[B].is_const` 则报错 |
| 7 | `GETTABUP` | ABC | `R(A) := U(B)[RK(C)]`；索引走共享 `__index`/raw 规则 |
| 8 | `GETTABLE` | ABC | `R(A) := R(B)[RK(C)]` |
| 9 | `GETI` | ABC | `R(A) := R(B)[integer(C)]`（`C` 为无符号 `0..255` 整数键） |
| 10 | `GETFIELD` | ABC | `R(A) := R(B)[K(C)]`，要求 `K(C)` 为字符串 |
| 11 | `SETTABUP` | ABC | `U(A)[K(B)] := RK(C)`；`K(B)` 必须存在；`k` 只修饰 `C` |
| 12 | `SETTABLE` | ABC | `R(A)[R(B)] := RK(C)`；键总在寄存器 `R(B)`；`k` 只修饰 `C` |
| 13 | `SETI` | ABC | `R(A)[integer(B)] := RK(C)`；`B` 为无符号 `0..255` 整数键 |
| 14 | `SETFIELD` | ABC | `R(A)[K(B)] := RK(C)`；`K(B)` 必须是字符串键 |
| 15 | `NEWTABLE` | ABx | `R(A) := {}`，数组预分配提示为 `Bx`（提示不影响语义） |
| 16 | `SETLIST` | ABC | 见下方“SETLIST 批次规则” |
| 17 | `SELF` | ABC | `R(A+1) := R(B)`；`R(A) := R(B)[RK(C)]`（方法名查找在移动接收者后按值语义完成） |
| 23 | `CLOSURE` | ABx | `R(A) := new_closure(children[Bx], materialized_upvalues)`；见闭包创建规则 |

`SETLIST` 批次规则：

- `k = 0`（块模式）：令 `block = (C != 0) ? C : EXTRAARG.Ax`；当 `C == 0` 时下一条必须是 `EXTRAARG`，
  且 `block != 0`。令 `base_index = (block - 1) * kSetListBatchSize`（`kSetListBatchSize = 50`）。
- `k = 1`（显式起始键模式）：要求 `C == 0` 且下一条是 `EXTRAARG`，`EXTRAARG.Ax` 直接是 **1 起始的
  整数起始键** `start_key`（必须 `!= 0`），`base_index = start_key - 1`。用于最后多值数组字段在任意
  非 50 对齐位置的连续写入。
- 元素个数 `count`：`B != 0` 时 `count = B`，取 `R(A+1)..R(A+B)`；`B == 0` 时
  `count = frame.top - (base + A + 1)`（动态 multret 计数，`count` 必须 `>= 0`）。
- 第 `i` 个元素（`1 <= i <= count`）写入整数键 `base_index + i`，值为 `R(A+i)`；值为 `nil` 时不插入
  或删除已有键（与 Lua 表构造器一致）。
- 编译器通常把数组字段放在 `R(A+1)...`，表本身在 `R(A)`；写表不调用 `__newindex`（直接写原始槽位）。

闭包创建时按 `children[Bx]->upvalues` 的顺序物化 `c->upvalues`：

1. `u.in_parent_stack == true`：在父帧绝对栈位置 `frame.base + u.index` 查找已存在的 open cell
   或创建新 open cell（`open_thread = current_thread`，`open_index = base + u.index`）。
2. `u.in_parent_stack == false`：直接令 `c->upvalues[i] = current_closure->upvalues[u.index]`。
3. `c->body = nullptr`（bytecode backend 判别为 `c->proto != nullptr`），`c->is_vararg` 取自子
   Prototype，`c->env`/`c->env_table` 对 bytecode 闭包不再承担全局表语义（`_ENV` 就是普通
   upvalue），`c->chunk` 为空，避免把 AST 拉进生命周期。`c->proto` 必须被 GC trace。

`SELF` 边界：verifier 要求 `A + 1 < max_stack` 且 `B < max_stack`。

### 4.2 调用、vararg、返回与 multret

| 值 | 名称 | 格式 | 精确语义 |
|---:|---|---|---|
| 18 | `CALL` | ABC | 调 `R(A)`，参数 `B` 编码（见下），结果按 `C` 写回（见下）；`k=0` |
| 19 | `TAILCALL` | ABC | 尾调用 `R(A)`，参数 `B` 编码同 `CALL`；`C=0, k=0`（结果直接返回给调用者） |
| 20 | `RETURN` | ABC | 返回 `R(A)` 起的值，`B` 编码（见下）；`C=0, k=0` |
| 21 | `VARARG` | ABC | 把当前帧额外 vararg 按 `C` 编码写回 `R(A)` 起（编码同 `CALL` 的 `C`）；`B=0, k=0`；若函数非 vararg 且 `C != 1` 按 Lua 语义取空 vararg（即 `C>=2` 全补 nil、`C==0` 得 0 个值、`C==1` 0 个值），verifier 不拒绝非 vararg 原型中的 `VARARG`（编译器不生成） |
| 22 | `SETTOP` | ABx | `frame.top = base + Bx`（`Bx <= max_stack`）；要求 `A == 0` |

每个 Lua 帧在 `VMFrame` 中记录（见第 6 节）：

- `func_slot`：被调用闭包在 `stack` 中的绝对下标，`R(0)` 位于 `base = func_slot + 1`。
- `base`：寄存器窗口起点，`R(A) = stack[base + A]`。
- `top`（或 `VMFrame.multret_top`）：**当前帧的动态 multret 顶**，是绝对栈下标，表示当前有效
  动态值序列的末尾（不含）。同时 `VMState.top` 是所有活动帧活跃栈槽的全局上界（供 GC 扫描
  `[0, VMState.top)` 使用，任何调用、分配或 GC 前都必须不小于各帧寄存器窗口与 `frame.top`）。

`frame.top` 更新规则（不变量）：

1. 进入函数时 `frame.top = base + max_stack`。
2. 普通定长指令（MOVE/LOADK/算术/LOADNIL 等）**不修改** `frame.top`。
3. `CALL` 结果代码 `C`：
   - `C == 1`：期望 `0` 个结果；结果不写回寄存器；`frame.top = base + max_stack`。
   - `C >= 2`：期望 `C - 1` 个结果，放入 `R(A)..R(A+C-2)`，不足补 `nil`、多余丢弃；
     `frame.top = base + max_stack`。
   - `C == 0`：接收全部实际返回值，从 `R(A)` 连续写入（不够则扩展栈，但必须不超过调用前
     编译器为该表达式序列保留的安全上界——见下），并设 `frame.top = base + A + 实际结果数`。
4. `VARARG` 结果代码 `C` 与 `CALL` 相同：`C == 1` 零个结果；`C >= 2` 写 `C-1` 个到 `R(A)...`
   并复位 `frame.top`；`C == 0` 写全部 vararg 到 `R(A)...` 并设 `frame.top = base + A + n`。
5. `SETTOP`（`A = 0`）：`frame.top = base + Bx`，verifier 要求 `A == 0` 且 `Bx <= max_stack`。
   用于手写代码或编译器显式截断/设定动态结果窗口。
6. **编译器不变量**：任何 `B == 0` 的 `CALL`/`TAILCALL`/`SETLIST` 或 `B == 0` 的 `RETURN` 都以
   `frame.top` 为动态输入末尾。编译器在发射消费者前通过 `CALL C=0`、`VARARG C=0`、`MOVEOPEN`
   或 `SETTOP` 把序列摆到连续寄存器区间并设好 `frame.top`；消费者之前若需摆放前缀值/函数引用，
   只能使用不修改 `frame.top`、且不写入 `[R(seq_base), frame.top)` 序列区间的纯寄存器指令
   （如 `MOVE`），随后立即发射 `B == 0` 消费者。`MOVEOPEN` 的重叠安全复制使编译器能把早期发出的
   `CALL C=0` 结果先搬到独立序列末尾，再安全补齐前缀槽位。VM 在写 `C=0` 结果时若超出
   `base + max_stack`，会扩展 `stack` 容量并把超出部分纳入临时扩展区，直到消费后由
   `recompute_vm_top` 把 `VMState.top` 收回到正常窗口（详见第 6 节栈扩展规则）。

调用参数约定（`CALL` 和 `TAILCALL` 共用）：

- 被调函数位于 `R(A)`；参数位于 `R(A+1)` 起。
- `B >= 1`：参数个数为 `B - 1`（即 `R(A+1)..R(A+B-1)`）；`B == 0`：参数为
  `R(A+1)` 到 `frame.top`（不含），个数为 `frame.top - (base + A + 1)`（必须 `>= 0`）。
- `CALL` 支持 Lua 闭包、`Builtin` 以及带 `__call` 的值；`Builtin` 首版通过
  `BuiltinFn(Evaluator&, ValueVec)` 桥接（复制参数、调用后复制结果回寄存器；builtin 内重入
  Lua 调用通过 `Evaluator` 的 VM 入口递归进入同一个 `VMState` 循环）。
- `TAILCALL`：编译器在需要关闭当前块 upvalue/`<close>` 时已发射 `CLOSE`；VM 执行尾调用时
  还会关闭当前帧所有剩余 open upvalue（不重复执行已关闭的 `<close>`），随后在当前帧对象上
  复用栈区域：关闭 upvalue、保留/重建新函数的 vararg 区、把被调函数放到当前 `func_slot`、
  参数放到 `func_slot + 1` 起，更新 `closure/proto/pc/base/max_stack/top` 并重新初始化寄存器，
  最后把 `pc` 设为新 `proto->code[0]` 继续执行同一 VM 循环。**帧数保持常数，不压新帧**。
  TAILCALL 的 hook 语义由 VM 边界发 `"tail call"`，与 tree-walker 的 hook 对齐。

返回约定（`RETURN A B`）：

- `B == 0`：返回 `R(A)` 到 `frame.top`（不含）的全部值，数量 `frame.top - (base + A)`。
- `B == 1`：返回 `0` 个值。
- `B >= 2`：返回 `R(A)..R(A+B-2)` 共 `B - 1` 个值。
- 编译器在跨 `<close>`/捕获作用域 return 之前发射 `CLOSE`；VM 在弹出 Lua 帧时仍会执行兜底
  关闭：关闭该帧所有剩余 open upvalue（按栈下标从高到低），并关闭尚未关闭的 TBC 槽位。
- 返回值复制到调用帧的 `return_base`（调用指令的 `R(A)` 绝对位置）。若调用帧期望固定结果数，
  则补 `nil`/截断并写回；若 `C == 0` 则按实际数量写入并设置调用帧 `frame.top`。
  若弹出的是 VM 入口帧（entry frame），结果写入该次 VM 调用的结果缓冲区并结束本次 VM 循环。

`CLOSURE` 之后被捕获的寄存器：open upvalue 以“Thread + 绝对栈下标”寻址（见 6.3），因此寄存器
值原地读取/写入，闭包与栈局部变量看到的是同一个值；不需要编译器为捕获变量额外生成 MOVE。

### 4.3 跳转、条件与比较

| 值 | 名称 | 格式 | 精确语义（`cond == k` 中 `k` 取 `0` 或 `1`） |
|---:|---|---|---|
| 25 | `JMP` | J | 无条件跳转：`pc := pc + 1 + sJ`（若 frame 有 TBC/捕获，编译器负责先发射 `CLOSE`） |
| 26 | `TEST` | ABC | 若 `truthy(R(A)) != (k != 0)` 则 `skip next`，否则执行下一条（`B=0, C=0`） |
| 27 | `TESTSET` | ABC | 若 `truthy(R(B)) != (k != 0)` 则 `skip next`；否则 `R(A) := R(B)` 后执行下一条（`C=0`） |
| 28 | `EQ` | ABC | `cond = lua_eq(R(A), R(B))`；`cond != (k != 0)` 则 `skip next`（`C=0`） |
| 29 | `LT` | ABC | `cond = lua_lt(R(A), R(B))`（含 `__lt`/数值/字符串比较）；`cond != (k != 0)` 则 `skip next`（`C=0`） |
| 30 | `LE` | ABC | `cond = lua_le(R(A), R(B))`（含 `__le`，及 Lua 的 `__lt` 回退规则）；`cond != (k != 0)` 则 `skip next`（`C=0`） |
| 31 | `EQK` | ABC | `cond = lua_eq(R(A), K(B))`（`K(B)` 应为原始类型常量）；`cond != (k != 0)` 则 `skip next`（`C=0`） |
| 32 | `EQI` | ABC | `imm = int(B) - 127`（`-127..128`）；`cond = lua_eq(R(A), int_imm)`；`cond != (k != 0)` 则 `skip next`（`C=0`） |
| 33 | `LTI` | ABC | `cond = (R(A) < imm)`（数值/字符串规则按 Lua）；`cond != (k != 0)` 则 `skip next`（`C=0`） |
| 34 | `LEI` | ABC | `cond = (R(A) <= imm)`；`cond != (k != 0)` 则 `skip next`（`C=0`） |
| 35 | `GTI` | ABC | `cond = (R(A) > imm)`；`cond != (k != 0)` 则 `skip next`（`C=0`） |
| 36 | `GEI` | ABC | `cond = (R(A) >= imm)`；`cond != (k != 0)` 则 `skip next`（`C=0`） |

统一规则：所有 `TEST`/`TESTSET`/比较指令都在 **`cond != (k != 0)` 时跳过下一条指令**（`skip next`），
`cond == (k != 0)` 时顺序执行下一条。例如 `LT A B k=0` 表示 `A < B` 为假时跳过下一条 `JMP`（通常
用于跳过“假分支跳转”还是“真分支跳转”由编译器按 `k` 选择），与 `TEST` 和 Lua 5.4 的方向完全一致。
`EQI..GEI` 的立即数作为整数构造 `LuaValue::integer(imm)`，比较复用与 `lt_meta`/`le_meta`/`eq_meta`
相同的数值/字符串/元方法规则（整数立即数与浮点左值按 Lua 跨子类型精确比较）。

所有比较类指令的 `B`/`C` 约定如下：`EQ/LT/LE` 用 `A` 与 `B` 作左右操作数，`C` 字段必须写 `0`；
`EQK/EQI/LTI/LEI/GTI/GEI` 用 `A` 作左操作数，`B` 为常量下标或偏置立即数，`C` 字段必须写 `0`。
verifier 检查未使用字段严格为 `0`（`LOADBOOL` 的 `B` 允许任意 8 位值按 `B != 0` 取布尔，`C` 只允许
`0` 或 `1`；`TEST` 的 `B=0, C=0`，`TESTSET` 的 `C=0`；ABC 格式中未使用的 `k` 也必须为 `0`，
如 `MOVE`/`LOADNIL`/`GETUPVAL`/`SETUPVAL`/`GETI`/`GETFIELD`/`SETLIST`/`CLOSE`/`TBC`/`CALL`/
`TAILCALL`/`RETURN`/`VARARG`/`UNM`/`BNOT`/`NOT`/`LEN`/`CONCAT`/`TFORCALL`/`ADDI`；`TFORCALL` 另有
`B=0`）。`CLOSE` 的 `A` 是关闭边界，允许 `A <= max_stack`（空关闭区间合法），其余作为寄存器使用
的 `A` 均要求 `A < max_stack`；`CALL`/`TAILCALL` 在 `B > 1` 时要求 `A+B-1 < max_stack`，`RETURN`
在 `B > 1` 时要求 `A+B-2 < max_stack`，`CALL`/`VARARG` 在 `C >= 2` 时要求 `A+C-2 < max_stack`。

典型条件模板（if 条件跳到 else）：

```text
TEST  cond_reg, k=0     ; cond 为真 -> truthy != false -> skip next（跳过 JMP，进入 then）
JMP   else_label        ; cond 为假 -> 执行 JMP 去 else
<then body>
JMP   end_label
else_label:
<else body>
end_label:
```

布尔短路：`a and b` 在 `R(a)` 上用 `TEST Ra k=0` + `JMP false_end`（假则带着 `R(a)` 原值跳到末尾，
真则跳过 JMP 继续算 `b` 并把 `b` 放到目标寄存器）；`a or b` 用 `TEST Ra k=1` + `JMP true_end`。

### 4.4 算术、位运算与拼接

- `ADDI`（37）：`R(A) := R(B) + (int(C) - 127)`，`k` 必须为 `0`（数值快路径与 `__add` 回退）。
- 二元运算（38–49）：`ADD, SUB, MUL, DIV, IDIV, MOD, POW, BAND, BOR, BXOR, SHL, SHR` 全部为
  `R(A) := R(B) op RK(C)`（`k=1` 时右操作数是 `K(C)`，`B` 永远是寄存器）。
  `K(C)` 索引必须 `< constants.size()`；`C` 作为寄存器时必须 `< max_stack`；`ADDI` 的 `C` 是偏置立即数（`int(C) - 127`），不要求 `< max_stack`。
- 一元运算（50–53）：`UNM`（`-R(B)`）、`BNOT`（`~R(B)`）、`NOT`（`bool(!truthy(R(B)))`）、
  `LEN`（`#R(B)`，含 `__len`）均为 `R(A) := op(R(B))`，`C` 字段写 `0`。
- `CONCAT`（54）：`R(A) := R(B) .. R(B+1) .. ... .. R(C)`；verifier 要求 `B <= C` 且
  `C < max_stack`。`B == C` 合法，语义为单值转换：字符串原样保留、数字按 `concat_part` 转成字符串，
  其他类型报 `attempt to concatenate a <type> value`（单值转换不调用 `__concat`/`__tostring`）。
  `B > C` 非法（0 个操作数）。实现使用共享字符串/数字转换和 `__concat` 元方法规则，右结合顺序与
  Lua 一致（从右往左折叠：`acc = R(C)`，随后 `i = C-1` 递减到 `B` 执行
  `acc = concat(R(i), acc)`，每次折叠复用 `rt_binop(Concat, ...)`）。
- 算术/位运算/拼接/比较/取长度全部复用 `numops` 与共享 `RuntimeOps`/`Evaluator` 元方法辅助函数，
  保证整数除零、整除 floor 语义、位运算 float→int 转换、字符串拼接转换与 tree-walker 不漂移。

### 4.5 循环与关闭

Numeric for 的 4 个连续内部寄存器以 `R(A)` 起：

```text
R(A)   = 内部当前索引（internal index，Lua 5.4 语义中由 loop state 维护）
R(A+1) = limit
R(A+2) = step
R(A+3) = 用户可见循环变量（外部 local；body 内修改它不影响后续迭代）
```

| 值 | 名称 | 格式 | 精确语义 |
|---:|---|---|---|
| 55 | `FORPREP` | AsBx | 初始化并校验 `R(A)..R(A+2)`（数值转换、整数/浮点循环判定复用共享 numeric-for 语义）；若循环为空则 `pc := pc + 1 + sBx`（跳到 FORLOOP 之后），否则令 `R(A)` 与 `R(A+3)` 为首个索引并 `pc += 1` 顺序进入循环体。`A+3 < max_stack`，`sBx` 应指向 FORLOOP 之后 |
| 56 | `FORLOOP` | AsBx | 推进内部索引一个 `step`；若按 limit/step 符号规则仍有下一次迭代，则更新 `R(A)` 与 `R(A+3)` 并跳转 `pc := pc + 1 + sBx`（指回循环体首条指令）；否则 `pc += 1` 顺序走出循环。`sBx` 为负偏移 |
| 57 | `TFORCALL` | ABC | `R(A)`=iterator、`R(A+1)`=state、`R(A+2)`=control、`R(A+3)`=closing value（泛型 for 的 closing 槽位，非 `<close>` 或普通闭包值由编译器布局决定）；`R(A+4)..R(A+3+C) := R(A)(R(A+1), R(A+2))`，`C` 为循环变量个数且 `C >= 1`。verifier 要求 `A+3+C < max_stack` |
| 58 | `TFORLOOP` | AsBx | 若 `R(A+4) ~= nil`，则 `R(A+2) := R(A+4)` 并跳转 `pc := pc + 1 + sBx`（回循环体）；否则 `pc += 1`。注意这里 `A` 与 `TFORCALL` 同为**内部 4 槽起点**，用户第一个变量在 `R(A+4)` |
| 59 | `EXTRAARG` | Ax | 仅供前一条 `LOADKX` 或 `SETLIST(C=0)`（含 `k=1, C=0` 显式起始键模式）读取的 `Ax` 载荷；不能直接作为执行流入口或被跳入（verifier 拒绝指向它的跳转，也拒绝孤立的 `EXTRAARG`） |
| 60 | `TBC` | ABC | 把寄存器 `base + A` 登记为本帧活动的 `<close>` 槽位（追加到 `frame.tbc_slots` 并保持升序）；`B=C=0, k=0`，verifier 要求 `A < max_stack`。该槽位已登记时 VM 抛内部错误 `duplicate <close> register` |
| 61 | `MOVEOPEN` | ABC | 多值开放序列移动：`n = max(0, frame.top - (base + B))`，按 memmove 重叠语义把 `[base+B, base+B+n)` 复制到 `R(A)` 起，再令 `frame.top = base + A + n`；`C=0, k=0`，verifier 要求 `A, B < max_stack`。编译器用它把 `CALL C=0`/`VARARG C=0` 的多值结果搬到目标位置后立即接 `B=0` 消费者 |

Numeric for 与 generic for 的规范布局（编译器与 VM 共同遵守）：

```text
; numeric for：R(A)=init, R(A+1)=limit, R(A+2)=step
    FORPREP A sBx_end      ; sBx_end 指向 loop_pc 之后的下一条指令（pc + 1 + sBx_end = loop_pc + 1）
body_start:
    ...                    ; 使用 R(A+3) 用户变量；闭包捕获或 <close> 退出块时在回边前发射 CLOSE
loop_pc:
    FORLOOP A sBx_body     ; sBx_body 指向 body_start（负偏移）
after_loop:

; generic for：R(A..A+2) = iterator/state/control，R(A+3) = closing 槽位（可 TBC）
    JMP tforcall_pc        ; 首次进入先调迭代器
body_start_g:
    ...                    ; 使用 R(A+4) 起的循环变量；块关闭/回边 CLOSE 在此处完成
tforcall_pc:
    TFORCALL A C           ; 结果写入 R(A+4)..R(A+3+C)
    TFORLOOP A sBx_body_g  ; sBx_body_g 指向 body_start_g；R(A+4) == nil 时顺序落入 after_loop_g
after_loop_g:
```

`TBC` 与 `CLOSE` 配合实现 `<close>`：编译器在 `<close>` 局部变量赋值进入寄存器后立即发射 `TBC A`，
之后该局部变量按常量处理。`TBC` 本身不调用任何元方法；关闭统一由 `CLOSE` 或帧退出/异常展开执行。

`CLOSE`（24，`ABC` 格式，`B=C=0, k=0`）：

1. 关闭当前线程上所有 `open_index >= frame.base + A` 的 open `UpValCell`：把
   `thread.vm.stack[cell->open_index]` 复制进 `cell->value`，清空 `open_thread` 并把
   `open_index` 置为 sentinel（`UINT32_MAX`）（关闭顺序按绝对栈槽位降序进行，与 TBC 槽位交错）。
2. 对该帧在 `[frame.base + A, frame.base + max_stack)` 区间内仍处于活动状态的 `<close>` 槽位，
   按**寄存器下标从高到低**（即声明逆序）调用 `__close(value, nil)`。调用前先把该槽位从活动
   `tbc_slots` 列表移除（防止 `__close` 内抛错导致异常展开时重复关闭）；栈槽原值保留到帧退出或
   寄存器被重新初始化时清理，避免抹掉已准备好的返回寄存器值。open upvalue 与 TBC 槽位若位于同一
   绝对栈下标，按槽位从高到低交错关闭，同槽位先关 upvalue 再执行 `__close`。
3. 调用 `__close` 时参数为 `(value, err)` 两个值：正常关闭 `err = nil`；错误展开时 `err` 为当前错误
   对象（`LuaError::obj()` 非 nil 时用它，否则用错误消息字符串）。跳过 `nil`/`false` 值（不调用
   `__close`，与 tree-walker `close_scope` 一致）。帧异常展开时（`LuaError` 或非 `LuaError` 的 C++
   异常离开 VM 循环）按帧从高到低执行与 `CLOSE 0` 等价的清理，但错误展开中的 `__close` 若再次抛出
   异常，不覆盖正在传播的原异常（原始异常优先，清理异常在 catch 内吞掉），随后原样重抛原异常。
4. `VMEntryGuard` 记录进入 VM 时的 `vm.frames.size()`、`ev.m_frames.size()`、`VMState.top`、
   `vararg_pool.size()` 和 open upvalue 数量；任何异常离开最外层 VM 循环时，先对被弹出的每一帧在
   try/catch 中尽力执行剩余 TBC 关闭（错误对象作为第二参数），再关闭所有属于被弹帧栈区间的 open
   upvalue，弹出对应 `ev.m_frames` 项，最后把 `vararg_pool` resize 回入口大小、把帧和栈槽恢复（尾部
   置 `nil`）到入口 `top`（收缩 `stack` 不抛异常），保证 `pcall`/`xpcall`/外层 tree 调用拿到干净状态。

## 5. Verifier 规则汇总

`verify(Prototype&, std::string& error) -> bool` 至少检查：

1. 基本字段：`source != nullptr`；`code` 非空；`param_count <= max_stack`；`max_stack <= 255`；
   `upvalues.size() <= 255`；`lines.empty() || lines.size() == code.size()`；常量只含允许的
   标量/字符串类型（不允许 `Closure`/`Table`/`Prototype` 直接作常量）。
2. debug 引用：`locals` 每项 `name` 是 `kNoDebugName` 或指向字符串常量的合法下标，
   `start_pc <= end_pc <= code.size()`，`reg < max_stack`；`upvalues` 每项 `name` 同样合法。
3. 逐条指令：
   - `opcode` 有效（`< OpCode::COUNT`），并校验该 opcode 对应格式的未用字段与操作数类型。
   - 所有作为寄存器使用的 `A`/`B`/`C` 严格 `< max_stack`（不截断）；`SELF` 要求 `A+1 < max_stack`；
     `LOADNIL` 要求 `A+B < max_stack`；`CONCAT` 要求 `B <= C < max_stack`；`TFORCALL` 要求
     `C >= 1 && A+3+C < max_stack`；`SETTOP` 要求 `Bx <= max_stack`。
   - 常量索引 `K(...)`（含 `LOADK.Bx`、`GETTABUP`/`GETTABLE` 在 `k=1` 时的 `C`、`SET*` 的 `C`、
     `SETTABUP`/`SETFIELD` 的 `B`、`EQK` 的 `B`）`< constants.size()`。
   - `GETFIELD`/`SETFIELD` 的常量键和 `SETTABUP` 的 `K(B)` 键必须是 `Str`。
   - upvalue 索引 `B`（或 `SETUPVAL` 的 `B`、`GETUPVAL` 的 `B`、`GETTABUP` 的 `B`）及
     `SETTABUP` 的 `A` 满足 `< upvalues.size()`。
   - `CLOSURE` 的 `Bx < children.size()` 且 `children[Bx] != nullptr`，且子 Prototype 的每个
     `UpvalueDesc` 满足：若 `in_parent_stack` 则 `u.index < max_stack` 且 `u.index <= 254`，
     否则 `u.index < upvalues.size()`。
   - `SETLIST` 计算块号不溢出 `uint64_t`；`B != 0` 时 `A+B < max_stack`；`B == 0` 时 `A < max_stack`。
   - `FORPREP`/`FORLOOP` 要求 `A+3 < max_stack`；`TFORLOOP` 要求 `A+4 < max_stack`。
   - 所有跳转（`JMP` 的 `sJ`，`FORPREP`/`FORLOOP`/`TFORLOOP` 的 `sBx`）目标在 `[0, code.size())`
     内，且不落在 `EXTRAARG` 载荷槽位上。所有可能 `skip next` 的指令（`LOADBOOL` 且 `C != 0`、
     `TEST`、`TESTSET`、所有比较指令）必须满足 `pc + 2 < code.size()`，且 `code[pc + 2]` 不是
     `EXTRAARG` 载荷槽位（`pc + 1` 本身若是 `EXTRAARG` 也自然因跳过校验被拒绝）。
   - `LOADKX` 的下一条存在且 `opcode == EXTRAARG`；`SETLIST` 且 `C == 0` 时同理；每条
     `EXTRAARG` 都恰好是某条合法 `LOADKX` 或 `SETLIST(C=0)` 的下一条（即不被重复消费、不孤立出现）。
4. 终止性（防坠落）：对**所有**指令做静态结构校验（不只从 `pc=0` 可达的子集，保证死代码也不含非法
   编码）；并要求 `code.back()` 的 opcode 是 `RETURN`，结合上一条的跳转/skip 目标全部落在
   `[0, code.size())` 内且非 `EXTRAARG` 载荷，可保证任何执行路径都不会越过 `code.size()` 静默坠落。
   VM 主循环仍保留取指下标防御检查，异常时抛 `LuaError("instruction fetch out of range")`。

编译器产物在 Debug 构建必须验证；外部 binary chunk 在所有构建（含 Release）加载时必须先完整
读取到临时 `ProtoBuilder`、完成结构校验和 `verify()` 后，才一次性链接进 Heap 并发布不可变
`Prototype`。部分读取失败不得把半初始化的 Prototype 暴露给 Lua 代码或 `_G`。

## 6. VM 栈、帧与 UpValCell 不变量

### 6.1 VMState 与 VMFrame

每个主线程/协程（`Thread`）拥有独立的 `VMState`：

- `stack`：`std::vector<LuaValue>`，连续寄存器栈存储。
- `frames`：`std::vector<VMFrame>`，迭代式调用帧（Lua→Lua 的普通递归不消耗 C++ 栈帧）。
- `open_upvalues`：当前在该 `Thread` 栈上打开的 `UpValCell*`，按 `open_index` **严格降序**排列。
- `vararg_pool`：`std::vector<LuaValue>`，所有活动帧的额外可变参数紧凑存储区，按帧压栈顺序
  LIFO 排列（嵌套调用追加在末尾，弹帧时 `resize(frame.vararg_base)`）。
- `top`：全局栈高水位（`[0, min(top, stack.size()))` 是 `stack` 的 GC 根扫描区间）。热路径
  （`push_frame`/弹帧/结果写入）通过 `note_vm_top` 单调上调 `top` 保持 O(1)，它是所有活动帧
  窗口与动态结果上界的安全超集；精确收缩 `top` 并重置 `top` 只在 C→VM `call_bytecode` 入口、
  异常展开结束、激活正常结束、VM GC 安全点以及显式 `collectgarbage` 前的
  `trim_vm_roots_for_gc()` 执行。被弹帧留下的死高槽在精确收缩前可能被扫描但不影响正确性，
  在进入收集前会被清 `nil`（或在语句边界回边安全点按活跃 `LocalDebug` 区间提前清掉）。

`VMFrame` 字段：`closure`（当前 `Closure*`）、`proto`（`closure->proto` 缓存）、`pc`（下一条
待执行指令下标）、`base`（`R(0)` 的绝对栈下标，等于 `func_slot + 1`）、`func_slot`、
`return_base`（返回到调用帧的目标绝对栈下标）、`expected_results`（`C` 原值，含 multret 编码
`0`）、`vararg_base`（本帧额外参数在 `vararg_pool` 中的起点下标）、`vararg_count`（额外参数
个数）、`call_site_pc`（调用者发起调用的指令位置，供 traceback 行号）、`tbc_slots`（当前帧活跃
`<close>` 寄存器号列表，按升序保存、关闭时从高到低弹出）和 `frame_flags`（entry frame、
tail-call 标记等位掩码，`uint32_t`）。

帧布局（进入 Lua 函数时）：

- 调用者把被调函数放在 `func_slot`，参数依次放在 `func_slot + 1 ...`。
- 被调帧 `base = func_slot + 1`；参数就位前先处理额外参数：若实际参数个数 `nargs >
  param_count` 且 `proto->is_vararg`，把 `stack[func_slot + 1 + param_count .. func_slot + 1 + nargs)`
  **按原顺序复制追加**到 `vararg_pool`（先记录 `vararg_base = vararg_pool.size()`，复制期间不得
  resize `stack`），`vararg_count` 为追加个数；若非 vararg 函数或 `nargs <= param_count`，
  `vararg_count = 0`（`vararg_base = vararg_pool.size()`）。额外参数必须先拷入 `vararg_pool`
  再调整 `stack`，否则后续寄存器清理/嵌套帧压栈会覆盖它们；同时不能把它们放在 `base + max_stack`
  之后（嵌套子调用的 `func_slot` 会落在调用者 `base + max_stack` 附近，覆盖 vararg 区）。
- 随后把 `stack` 扩容到至少容纳 `base + max_stack` 与当前动态调用参数末尾，把固定参数
  `R(0)..R(param_count-1)` 就位（不足的补 `nil`），并把 `[base + param_count, base + max_stack)`
  全部显式置 `nil`（防止复用旧调用栈槽时残留 GC 指针）。`frame.top` 初值为 `base + max_stack`。
- GC trace 扫描 `stack[0, min(vm.top, stack.size()))` 与 `vararg_pool[0, vararg_pool.size())`。

### 6.2 栈扩容与临时 multret 区

`std::vector<LuaValue>` 扩容只会移动元素、不会改变元素相对下标；open upvalue 存的是
`open_index`（绝对下标），因此扩容不会使 upvalue 悬空。任何时候访问 `stack[i]` 前都必须保证
`i < stack.size()`：执行 `CALL`/`VARARG`/`RETURN` 等可能写超出 `base + max_stack` 的动态结果时，
先 `stack.resize(needed_end)`（新槽位默认 `nil`），再写入并更新 `frame.top` 与 `VMState.top`；
消费完动态区间后，下一条普通调用/语句边界把不再属于任何活动帧 `[base, base+max_stack)` 或
`[vararg_base, vararg_base+vararg_count)` 或 `frame.top` 的尾部槽位置 `nil` 并收缩 `VMState.top`，
防止陈旧对象延长 GC 生命周期。M5.4 起精确收缩统一由上述安全点与 `recompute_vm_top` 调用点执行；
热路径仅通过 `note_vm_top` 保证 `vm.top` 不小于所有活动帧窗口与最新动态结果末尾，同时保持
`vm.stack.size() >= vm.top`。

### 6.3 UpValCell 双模式与 Thread 根

`UpValCell` 同时兼容 tree-walker（`open_env`/`open_name`）和 VM（`open_thread`/`open_index`）：

- VM open：`open_thread != nullptr` 且 `open_index != kClosedUpvalueIndex`（`0xFFFFFFFFu`）。
  `upvalue_get` 返回 `open_thread->vm.stack[open_index]`；`upvalue_set` 写该栈槽。
- tree open：`open_thread == nullptr` 且 `open_env != nullptr`，沿用现有环境变量读写。
- closed：`open_thread == nullptr` 且 `open_env == nullptr`，值在 `cell->value`。
- 统一访问入口 `upvalue_get(UpValCell*)`、`upvalue_set(UpValCell*, LuaValue)`、
  `upvalue_close(UpValCell*)`（声明于 `lua/vm.h`）。M5.1 已将 `dblib` 的
  `upvalue_get`/`upvalue_set` 内部访问、`upvaluejoin` 源 cell 关闭和 bytecode upvalue 名称解析
  切到统一入口；M5.4 已完成 `debug.getlocal`/`setlocal` 的 `LocalDebug` 区间查找（含负下标 vararg、
  参数、隐藏循环变量）及 `getinfo`/`traceback` 对 bytecode 帧与 `Prototype` 元数据的支持。
- GC trace：VM open cell trace `open_thread`（`Thread`）；tree open cell trace `open_env`；
  closed cell（`open_thread == nullptr && open_env == nullptr`）trace `value`；`id_wrap` 始终
  trace。`open_upvalues` 列表里持有的也是这些 cell 指针，cell 自身 trace `open_thread` 形成
  cell → Thread → stack 的强边（只要 cell 或 Thread 任一可达，栈上被捕获的局部变量就存活）。
  `Thread` 的 GC trace 除现有的 `func`/handoff/hook 外，若 `th->vm != nullptr` 还必须 trace
  `vm->stack[0, min(vm->top, vm->stack.size()))`、`vm->vararg_pool` 的全部元素、`vm->frames` 中
  每个 `closure`（`Prototype` 由 `Closure::proto` trace）和 `vm->open_upvalues` 中每个 cell。
- **自持根槽位池（M5.4 结构不变量）**：临时 C++ 根不再保存指向外部变量或 `ValueVec` 元素的裸指针。
  `Evaluator::m_root_slots` 按值持有 `LuaValue`（带 `(gen, used, fiber)` 与空闲槽位 free-list），
  `RootGuard` 只持有 `(slot, gen)` 句柄，析构按 `(slot, gen)` O(1) 释放（重复释放与过期句柄由代数
  校验拒绝）。`VecRootGuard`（含 VM 的 `LocalVecPin` 别名）逐元素在槽位池建立自持快照，源
  `ValueVec` 之后移动、扩容或 `std::move` 进 `call_value` 都不会使 pin 失效。被 pin 变量重新赋值
  后必须调用 `RootGuard::set(new_value)` 同步槽位。
- `RootGuard`/`VecRootGuard` 槽位和 `EnvGuard` 的 `EnvStackEntry` 都记录创建时的**物理 fiber 标识**
  （`fiber_backend::current_fiber_key()`，Windows 为 `GetCurrentFiber()` 句柄，与逻辑 `m_running`
  解耦）及唯一 ID（`EnvGuard` 用单调 `id`）。guard 析构只按自身句柄/唯一 ID 删除自己的条目，绝不
  按栈地址、`Environment*` 值匹配或盲目 `pop_back()`，不假定跨协程 LIFO。
- Heap sweep 隔离/释放 `Thread`（或 `~Heap` 销毁）前，先通过 `Heap::set_thread_cleanup` 注册的回调
  调用 `Evaluator::release_thread_roots(th)`：按物理 `th->fiber_key` 释放其栈上 `m_root_slots` 槽位与
  `m_env_stack` 条目，按 `owner_thread == th` 移除 `m_frames` 与 `m_suspended_frames[th]`。这样即使
  挂起协程的 fiber 栈随后被 `~Thread`/`DeleteFiber` 不经析构直接释放，也不会留下任何失效根条目
  （`gengc.lua`/`coroutine.lua` 崩溃的结构根因修复）。
- `Thread` trace 还额外追踪 `resumer_thread`、`error_obj`、`close_err_obj`、`saved_exec.current_builtin`
  与 `hook.func`。`resumer_thread` 在每次 `resume_into` 进入 fiber 前设为直接恢复者线程（主线程为 null），
  离开 fiber 后清空：嵌套协程 A→B→C 运行期间 C 是 GC 根 `m_running`，沿 `resumer_thread` 链可保持
  祖先线程 A/B 存活。已挂起（yield）且非活跃恢复链上的协程不反向引用 resumer，因此当 Lua 侧不再
  可达时可以正常被 GC 回收。
- 当前正在运行的 `Thread`（`ev.m_running`，若非空）与 `ev.m_main_thread` 都是 GC 根。`gc_force`
  根集仅为：`_G`、`m_main_thread`、`m_running`、`m_string_mt`、`m_ipairs_iter`、`m_env_stack` 中的
  `Environment*`、`m_root_slots` 中 `used` 槽位的 `val`、以及 `m_hook.func`。**`m_frames` 与
  `m_suspended_frames` 只服务 `debug.*`，不作为 GC 根**：VM 帧闭包由 `th->vm->frames` 的 `closure`/`proto`
  trace 保活，树帧闭包由 `call_value` 的 `f_pin`（根槽位池）和 `m_env_stack` 中的 `frame` 环境链保活。
  `FrameInfo` 带全局唯一 `info_id`，清理统一按 `info_id`（或按 `owner_thread` 归属）进行，不使用盲
  `pop_back()`/`resize(frame_stack_base)`。

### 6.5 M5.4 VM 自动 GC、C 栈限制、`<close>` 与协程执行语义

- 诊断模式（默认全关，不影响生产/性能路径）：
  - `YUESHI_GC_QUARANTINE=1`：sweep 下来的对象不立即释放，先摘除 `m_head`/活对象集合、标记
    `quarantined=true` 留入隔离区一轮后再真正释放；期间任何 GC mark/trace 只要碰到隔离对象或非活链表
    外来指针（不先解引用外来指针，用 `m_live_set` 集合做成员判断），立即打印父对象/键槽位、回溯并 `abort`，
    把 use-after-free 拦在第一现场而不是几百次操作之后。
  - `YUESHI_GC_STRESS=N`（自动开启隔离区）：在**现有 GC 安全点**（VM 主循环指令边界 `while`/`for` 两处
    原有 `vm_gc_due()` 检查点，以及 tree 最外层 `m_depth == 0 && m_c_builtin_depth == 0` 语句边界）每 N 次
    安全点强制回收一次（N 默认 1）。严格复用正常 GC 的安全前置（`m_gc_depth == 0 && m_c_builtin_depth == 0 &&
    m_hook_depth == 0`），不在 `Heap::make_*` 分配中途触发，因此不会误报依赖非 `gc_safe` 内建保护的 C++ 临时值；
    也不会扫描编译期半组装 `Prototype` 图（`GcSuppressGuard` 保持 `m_gc_suppress > 0`）。非 `gc_safe` C 内建内部
    表临时值仍受 `m_c_builtin_depth > 0` 保护契约保护；若内建临时值需跨 GC 安全点存活，仍须放 VM 栈或
    `RootGuard` 槽位池。

- VM 自动 GC 安全点位于主循环普通指令边界及外层 `while` 重入点，前置条件由 `vm_gc_due()` 给出：
  `m_gc_depth == 0 && m_c_builtin_depth == 0 && m_hook_depth == 0 && m_heap.gc_running() &&
  m_heap.should_collect()`。`m_c_builtin_depth` 只统计 `gc_safe == false` 的内建函数活动层数；
  已审计并固定其 C++ 局部值的 `pcall`、`xpcall`、`dofile`、`coroutine.yield` 标记为 `gc_safe`。
  该深度按协程随 `Thread::ExecContext::c_unsafe` 保存/恢复，因此 resumer 的内建层不会阻止被恢复
  协程内的自动 GC。安全点执行非破坏性 GC：只做 `recompute_vm_top`（把 `vm.top` 收敛到所有活跃帧窗口与
  `frame.top` 上界，并清掉所有帧窗口之外的旧栈槽）后调用 `gc_force()`。**绝不根据 `LocalDebug` 区间在
  帧内清槽**——多指令表达式的临时值、参数/结果区以及 `start_pc` 之前的已计算初值都位于 `LocalDebug`
  区间之外，`LocalDebug` 是调试元数据而非寄存器活跃性证明（曾因此误清活局部导致 `closure.lua` 局部变 nil）。
- 显式 `collectgarbage("collect")`/`"step"` 先调用 `trim_vm_roots_for_gc()`：按内层 VM 帧挂起的
  `CALL`/`TAILCALL` 参数末尾与该帧活跃 `LocalDebug` 寄存器上界及全部 open upvalue 槽上界计算 `bound`，
  清掉 `[bound, old_top)`
  死槽并令 `vm.top = bound`（寄存器分配栈纪律保证外层帧存活局部/临时值都在 `bound` 以下），再
  `gc_force()`，使死作用域局部不会延长弱表值和 `__gc` 对象的生命。
- C 栈溢出与错误处理：`m_depth`/`m_c_calls`（C++→VM 闭包激活边界 `CCallScope` 计数）按协程随
  `ExecContext` 统一保存/恢复；
  正常限制为 200（`C stack overflow`），VM 槽位/帧预算耗尽报 `stack overflow`（均包含子串
  `stack overflow`）。`xpcall` 消息处理函数在 `m_error_handler_depth > 0` 下运行，C 调用余量上限
  225；处理函数内部再发生栈溢出时抛出带 `err_err` 标记的 `LuaError("error in error handling")`，
  内层 `pcall` 对 `err_err` 直接重抛不捕获，外层 `xpcall` 捕获后返回 `(false, "error in error
  handling")`。普通 `xpcall` 处理函数错误仍按现有 yueshi 契约向外抛（与 tree 单测一致）。
- `<close>` 与 `close_frame_range`：按绝对槽位从高到低交替关闭 open upvalue 和 TBC 槽（槽先移出
  `tbc_slots` 再调用 `__close`，防重入重复关闭）。`__close` 收到 `(value, cur_err)`（正常路径
  `cur_err = nil`，异常路径为当前错误对象）；某个 `__close` 抛错不会中止剩余 `<close>` 的关闭，
  后续槽收到最新错误对象，全部关闭完后抛出最后一个错误对象。`close_frame_range` 通过
  `Evaluator::call_close_handler` 禁止 `__close` 内 yield；错误展开 `unwind_activation` 在关闭每个
  帧前先移除其 `FrameInfo` 并在 `m_frames` 顶部维持一个 `is_c_frame`（`name` 为当前保护边界名
  `pcall`/`xpcall`）直到展开结束，因此 `__close` 内 `debug.getinfo(2)` 在错误路径看到 C 边界，
  正常 `RETURN`/`CLOSE` 路径看到仍活跃的宿主 Lua 帧。编译期 `is_const` 与 tree `env->consts` 都把
  `<close>` 视为只读；`<close>` 在作用域内时 `return f()` 不编译为 `TAILCALL` 而编译为普通
  `CALL`+`RETURN`，使 `<close>` 在被调用者返回之后再关闭。泛型 `for` explist 调整为 4 个值，
  第 4 个放 `A+3` 并发 `TBC`，随循环块退出或 `break` 的 `CLOSE` 统一关闭（nil/false 跳过）。
- `TAILCALL` 先解析 `__call` 链到可调用目标（最多 200 跳，每跳前置当前值参数，只做原始查表不触发
  GC）；目标为 bytecode 闭包时直接把目标和参数写入当前帧窗口并复用 `VMFrame`（更新
  `closure`/`proto`/`vararg`/`FrameInfo` 并发 `"tail call"` hook），目标为内建或 tree 闭包时先
  关闭当前帧 TBC/upvalue 再调用并以 `finish_top_frame` 交付。`call_value` 对非可调用值也以有界
  循环（200 跳）跟随 `__call` 链，支持多层 `__call` 表链。
- 协程：`m_frames` 中 `owner_thread == th` 的条目在 yield 时按序移入 `m_suspended_frames[th]`，
  resume 前追加回 `m_frames`（保持原相对顺序）；`m_depth`、`yield_block`、`c_unsafe`、`c_calls`、
  `error_handler_depth`、`hook_depth`、`hook_active`、`c_boundary_name`、`call_nd`、`current_builtin`
  统一收进 `Thread::ExecContext`，由唯一的 `capture_exec`/`apply_exec`/`coroutine_save_exec` 一处
  保存/恢复（`DepthSwap` 保存恢复者快照，`b_yield` 写回 `th->saved_exec`），`m_hook` 继续按 `Thread`
  保存/恢复；`m_root_slots` 中的自持根值保留在池内继续钉住挂起协程 C++ 栈上的值。
  `coroutine.yield` 检查 `yield_block_depth == 0`（非 yieldable 内建、`__close`、`__gc`
  内禁止 yield，`isyieldable` 同步反映该深度）。协程死亡错误对象保存在 `th->error_obj`（GC trace），
  `resume` 与 `wrap` 保持原始非字符串错误对象；`coroutine.close` 对挂起协程通过 `th->closing` 标志
  在 `b_yield` 恢复点抛出非 `LuaError` 的 `CoroutineCloseSignal` 让 C++ RAII 自然展开（穿过 `pcall`/
  `xpcall` 的 `LuaError` catch 而不触发错误处理函数），由 `unwind_activation` 关闭 TBC/upvalue 并把
  close 错误记入 `th->close_err_*` 供 `b_close` 返回 `(false, err)`；死亡且未报告过的错误由
  `error_has_pending` 保证第一次 `close` 返回该错误、后续 `close` 返回 `(true)`。

### 6.4 Closure 双后端

`Closure` 增加 `Prototype* proto{nullptr}`：

- `proto != nullptr`：bytecode 闭包，`upvalues` 在创建时完整物化，`body == nullptr`，
  `chunk == nullptr`；`is_vararg` 与 `proto->is_vararg` 一致。
- `proto == nullptr`：tree-walker 闭包，沿用 `body`/`chunk`/`env`/`env_table`。
- `Closure` 的 GC trace 在现有 `env`/`env_table`/`metatable`/`upvalues` 之外 trace `proto`。
- GC `size_of` 和 `Heap::make_prototype` 在 M5.1 实现；`Heap` 分配 `Prototype` 后由编译期根
  列表或立即挂到父 Proto/`RootGuard` 保证不被中途 GC 回收。

## 7. 反汇编文本格式（稳定接口）

`disassemble(const Prototype&, std::string_view /*可选标题*/ = {})` 输出确定性纯文本，字段之间
使用**单个 TAB（`\t`）**分隔，行尾为 `\n`，不依赖地址、指针值或 Hash 表迭代顺序。格式如下：

```text
.proto	<path>	<source_escaped>	<param_count>	<is_vararg 0|1>	<max_stack>	<code_size>	<constant_count>	<child_count>
.upvalue	<index>	<name_escaped_or_->	<in_parent_stack 0|1>	<desc_index>	<is_const 0|1>
.local	<index>	<name_escaped_or_->	<reg>	<start_pc>	<end_pc>
.const	<index>	<tag>	<value_escaped>
<pc_decimal>	<line_or_->	<OPCODE_NAME>	<operands_space_separated>	<annotation_or_->
```

（若调用方传了非空可选标题，第一行为 `# <title_escaped>\n`，否则没有标题行。）

- 先输出当前 Prototype 的 `.proto` 行，然后依次输出全部 `.upvalue`、`.local`、`.const` 行，
  再按 `pc` 从 `0` 到 `code.size()-1` 输出每条指令一行；随后按 `children` 下标升序深度优先
  递归输出每个子 Prototype（每个子树前也输出它自己的 `.proto` 行）。`path` 是点分子下标路径：
  根为 `0`，根的 `children[i]` 为 `0.i`，`0.i` 的 `children[j]` 为 `0.i.j`。
- `<name_escaped_or_->`：`name == kNoDebugName` 时输出 `-`，否则输出转义后的常量字符串（常量下标
  越界或非字符串也输出 `-`，供未 verify 的原型调试查看）；`<desc_index>` 是 `u.index`。
- `<line_or_->`：`lines` 为空或 `lines[pc] == 0`（无行信息）时输出 `-`，否则输出十进制行号。
- `<operands_space_separated>`：严格按格式给出规范操作数个数：
  - `ABC`：四个空格分隔的 token，固定为 `A B C k=<0|1>`；
  - `ABx`：`A Bx`；`AsBx`：`A sBx`（打印有符号十进制偏移）；`Ax`：`Ax`；`J`：`sJ`。
- `<annotation_or_->`：机器可忽略、便于阅读的确定性注释，按下列优先级/组合规则生成，多个片段
  用单个空格连接，没有任何片段时输出 `-`：
  1. 跳转指令（`JMP`/`FORPREP`/`FORLOOP`/`TFORLOOP`）：仅输出 `-> <target_pc>`（目标越界时输出
     `-> ?`），不附加其他片段。
  2. `CLOSURE`：仅输出 `proto <child_path>`（`child_path` 为子原型完整点分路径，如 `0.1`；
     `Bx` 越界时输出 `proto ?`）。
  3. 其余指令按固定顺序拼接以下两类片段（同类多个也按列出顺序）：
     - upvalue 片段：引用了 upvalue 的指令为 `GETUPVAL`/`SETUPVAL`/`GETTABUP`（下标取 `B`）与
       `SETTABUP`（下标取 `A`）。仅当该下标 `< upvalues.size()` 且对应 `upvalues[idx].name`
       是合法字符串常量下标时，加入 `upvalue:<name_escaped>`，否则不加入 upvalue 片段。
     - 常量片段 `K<idx>=<escaped_constant>`（仅当 `idx < constants.size()` 时加入，否则不加）：
       - `LOADK`：`Bx`；
       - `LOADKX`：下一条是 `EXTRAARG` 时取其 `Ax`，否则不加；
       - `GETFIELD`：`C`；`EQK`：`B`；`SETFIELD`/`SETTABUP`：先 `B`，若 `k == 1` 再 `C`；
       - `k == 1` 时的 `GETTABUP`、`GETTABLE`、`SETTABLE`、`SETI`、`SELF` 以及二元运算
         `ADD..SHR`（opcode 值在 `ADD` 到 `SHR` 闭区间）：`C`。
- 字符串转义（适用于 `source`、名称、字符串常量、`const` 值）：`\` → `\\`，换行 → `\n`，
  回车 → `\r`，TAB → `\t`，双引号 → `\"`，其余 `< 0x20` 或 `== 0x7F` 的字节 → `\xHH`
  （两位小写十六进制），可打印 ASCII 与 UTF-8 字节原样输出。
- 常量 `tag` 与 `value`（`<annotation>` 中 `K<idx>=<value>` 的 `<value>` 也用同一 value 格式，
  不带 `tag`）：`nil` → tag `nil` + value `-`；`bool` → `bool` + `0`/`1`；`int` → `int` + 十进制
  有符号整数；`flt` → `flt` + 标准 `std::hexfloat` 输出（位精确；具体尾数位数由运行库标准格式
  决定，如 MSVC 输出 `0x1.8000000000000p+0`；NaN/Inf 固定输出 `nan`/`inf`/`-inf`）；`str` → `str` + 转义后的字符串（无额外引号，靠 `\t` 分列）。

## 8. Benchmark 命名与边界（M5 统一口径）

> 当前状态注记（R3 后）：下表中的 `stage`/`measure` **命名规范仍然有效**，供 R4 在新公开 API 上重建基准时沿用。但本段下文提到的 `yueshi_frontend_bench`（含 `--full-only`）、`yueshi_frontend_memory`、`yueshi_official_bench` 二进制及其配套脚本已在 R3 随全部旧 benchmark 驱动一并删除，**当前仓库没有这些可执行文件**，相关 CLI 兼容段落仅为历史约定存档（历史基线表见 [docs/archive/FRONTEND_BASELINE-pre-R3.md](../../docs/archive/FRONTEND_BASELINE-pre-R3.md)）。

TSV 输出的 `stage` 列和 `measure` 名称使用下列规范名字，禁止再把 `source -> AstDocument` 和
`source -> Proto/Prototype` 都叫 `full`：

| stage 名称 | 输入 → 输出 | 计时边界 |
|---|---|---|
| `lex` | source → `TokenStream` | 仅词法，含 Token 构造/销毁 |
| `parse-ast` | 预词法化 `TokenStream` → `AstDocument` | 预词法已就绪，含 parse 与 AST 析构；曾名 `parse` |
| `frontend-ast` | source → `AstDocument` | 完整前端 `compile_source`（词法+语法+诊断+析构）；曾名 `full` |
| `official-full` | source → 官方 Lua `Proto`/bytecode | 官方 fresh state + `luaL_loadbuffer` + `lua_close`，不执行 chunk；TSV stage 曾名 `full` |
| `compile-bytecode` | source → yueshi `Prototype` | fresh compiler/Heap（或按规格新建的编译上下文），source → 直接 lowering 出的 Prototype，含作用域/寄存器/字节码/常量与中间状态销毁，**不执行 chunk** |
| `execute-bytecode` | 预加载同一 `Prototype` → 执行结果 | 每次迭代重新调用已加载闭包并销毁本次结果；load/parse 不计入；fresh Thread/VMState 或按基准规格复用 VM 栈但**不重复编译** |
| `load-and-run` | source → `Prototype` → 执行结果 → 销毁 | 完整 source 编译加执行端到端；单独报告，不与 `official-full` 混算比值 |
| `official-execute` | 预加载官方 closure → 执行结果 | 官方预加载 `luaL_loadbuffer` 后的闭包重复 `lua_call` 并 pop 结果，`lua_close` 在计时外 |

CLI 兼容：`yueshi_frontend_bench --full-only` 继续可用（表示只输出 `frontend-ast` 行），
`yueshi_frontend_memory --stage full|parse` 与 `yueshi_official_bench --stage full` 仍被接受，
分别规范化为 `frontend-ast`、`parse-ast`、`official-full` 后输出。对比脚本在读取旧基线二进制的
TSV 时把旧 stage `parse`/`full` 规范化为 `parse-ast`/`frontend-ast`（官方旧 `full` 规范化为
`official-full`），保证新旧 commit 仍能直接做 AB/BA 配对和指纹比对。

后续性能测量只在 MSVC Release 进行：固定逻辑核、8 轮 AB/BA、20 次迭代（微型 VM 负载增加迭代
稳定计时）及同二进制噪声对照。内存独立采样累计分配/调用、实时高水位、进程 WS/private、
Prototype retained、VM stack/frame 峰值和 AST retained；直接 lowering 路径的 AST retained
应为 0，且不能把“删掉 AST 带来的 retained 变化”冒充编译时间收益。
