# peglib 设计：编译期 PEG 语法与单遍求值内核

本文以当前实现为准。第 1–5 节定义书写面、识别语义、memo 快照、左递归有效性和诊断契约；第 4.5
节及第 9 节保留移植和评审的历史记录，不再作为当前算法的规范。CHANGELOG 按时间记录变化。

命名：文中的 **v2** 指现在的 API——`struct PEG_GRAMMAR` / `RULE` / `ACT`。它就是库本身：头文件在
`include/peglib/`，伞头文件是 `include/peglib.h`。**v1** 指已经删除的运行期 `Grammar` 构建器 API；
第 7 节是两者的对照表。

当前内核有三条互相约束的主线：识别只执行一遍；memo 发布完整、不可变的求值快照；左递归的临时
种子及其依赖按代际失效。诊断是这个求值过程的摘要，不是重新执行用户代码得到的第二份答案。

---

## 1. 目标与非目标

### 目标

1. **用 C++ 写 PEG 语法**，语法是一个编译期类型。
2. **让编译器做必要的语法检查**：引用不存在的规则、同一条规则定义两次、不存在的 start 规则、
   与规则体不匹配的动作——全部是编译错误，位置是用户写错的那一行。
3. **尽量少 C++ 形式**：没有前置声明，没有名字列表，引用是裸标识符，规则体是普通 C++，
   规则的书写顺序任意，规则数没有上限。
4. **保留现有引擎的全部能力**：packrat memo、直接/间接/互左递归、cut 与 memo 驱逐、
   流式输入、错误恢复与多诊断、skipper、token 流语法。

### 非目标（对等之前不做）

- 按规则索引的平面 memo。
- 编译期 `to_dot` / 编译期可达性检查。
- 字节码 VM、捕获/反向引用、文本语法、C++26 反射路径。
- 运行时可变的语法对象。
- 任何形式的 v1 兼容层。
- 枚举语法的全部规则（3.2）：没有名字列表，库只看得到从 start 出发可达的规则。

---

## 2. 不变量

这些是设计的契约。每一条都对应一项测试（第 8 节）。

| # | 不变量 | 由它消灭的问题 |
|---|---|---|
| I1 | 规则身份是编译期类型（`RULE` 生成的 `name_tag`）。引用不存在的规则、同一条规则定义两次、start 规则不存在，是编译错误 | 拼错规则名静默建新规则；Release 下未定义规则是空指针解引用 |
| I2 | 表达式类型不含 Context；`parse` 是 Context 的模板；唯一的虚调用边界是规则实体持有的 body | `g.` 工厂；Context 泄漏进每个组合子 |
| I3 | 值节点仍由非 void 结果类型决定；恢复子树额外以 `node_has_recovery` 传播，void 路径上的根标成 `node_diagnostic_only`，fold 在序列里跳过这些节点 | 树的值形状两份真相；void 父规则里的恢复节点无法进入最终树 |
| I4 | 节点发布到 memo 之后不可变。每条规则匹配都拥有自己的节点；alternation 在自己的节点上记录赢家 | 别名改写 memo 里的共享节点（#8）；`alt_winner` 盖在共享节点上 |
| I5 | Context 的每个栈都用 ScopeGuard 展开；入口覆盖 leading skipper，异常离开前清空 memo 并重抛。`Abort` 是返回值，引擎不使用 `ParseError` 做控制流 | cut 异常逃出 leading skipper；动作或 matcher 异常后 Context 不可重用 |
| I6 | `ParseResult` 是 Match/Fail/Abort；只有普通 Fail 可回溯，`attempt` 是唯一显式降级点。cut 到 commit 的词法路径只能跨序列、选择、lexeme，不能跨重复、可选、谓词、attempt 或规则；commit 成功不给调用者留效果 | 动态 cut 跨规则污染环境；memo 命中丢失 cut；`commit(*(x cut y))` 机械迁移后悄悄改变重复语义 |
| I7 | 编译期诊断带位置和规则名：拼错的名字由名字查找报错，类型检查的 `static_assert` 带 `name_tag` | 诊断只说"有规则引用了未定义的名字" |
| I8 | 规则的匹配只取决于规则和位置：跳过模式在绑定后的表达式的类型里（`seq<Skip, A...>`、`rule_entity<G, Tag, Ctx, Skip>`，4.4），Context 不为它保存状态；skipper 自己的实体按不跳过绑定 | `lexeme()` 去拨 Context 上的开关，而 memo 只按 (位置, 实体) 键入：同一条规则在 `lexeme()` 内外的匹配互相带偏；skipper 要靠重入保护才不会调用自己 |
| I9 | memo 项只在还有东西能回溯到它的位置时保留。floor 是所有打开的作用域能回溯到的最低位置和最低的左递归头部的起点（4.5），打开的作用域没有了就是当前位置；floor 以下的项在下一次清扫时丢弃，规则不会在 floor 以下被求值 | 靠已提交的 cut 定 floor：`*stat` 的 cut 作用域是整个循环，循环内部 floor 从不上移，memo 随输入线性增长，有没有 cut 都一样；外层交替还能回溯到 cut 之前时，那里的项就被清掉，于是重新解析 |
| I10 | 每个 memo 项发布不可变快照：Match/Fail/Abort、节点、结束位置和诊断摘要一起更新。规则帧另有当前轮的 `working` 与已完成轮次的 `history`；memo 不引用 `working`。稳定条目和 LR 临时快照都可回放摘要 | 旧实现只存识别结果；单遍原型把活动摘要原地暴露给 memo，只能在 `in_progress` 命中时放弃回放 |
| I11 | 所有入口只做一遍识别。诊断是 furthest-wins 摘要的数据合并，matcher 不因报告重跑；quiet 是合并屏障，规则在 `!e` 或 skipper 中仍按策略计算局部摘要，但调用方不吸收。`take_error()` / `take_diagnostics()` 不清 memo | 第二遍使 matcher、节点和异常路径上的分配翻倍；quiet loud 重跑使缓存键隐含环境 |
| I12 | 恢复诊断从最终树的 recovered 节点生成；被回溯、谓词或 skipper 丢弃的节点不可达，失败解析没有恢复诊断。没有诊断撤销日志或 memo 命中补报 | 旧日志与最终树不一致、嵌套恢复命中后少报或重复报 |
| I13 | 规则 memo 只保存自己的 Match/Fail/Abort，不保存对调用者的效果。恢复只看本规则的普通 Fail；左递归增长遇 Abort 直接发布 Abort，最终恢复成功也使依赖临时失败 seed 的条目失效 | N1 的 cut 效果丢失、N4 的恢复环境污染、N3 的恢复成功绕过左递归失效 |
| I14 | LR 每轮先累计 `history` 再发布答案；所有最终出口统一发布。公开入口只要上一轮发生过 LR，下一轮开始前清掉旧 memo；普通无 LR 语法保留跨入口复用。相同入口的重复解析与全新 Context 一致 | seed 只是临时假设，不是永久答案；相互 LR 的进入顺序可能冻结在旧 memo 中，导致同次两遍互相矛盾和跨入口识别不同 |
| I15 | full 模式下，内建期望项在求值时不成词；摘要集合不可变并按 `(base, item)` intern。memo 清扫时从剩余条目、活动帧的 working/history 标记集合并重建扩展索引，自定义文本随集合回收 | 热路径反复构造字符串集合并分配；内建项跨位置复用，存储不随输入长度增长，但位置相关的自定义文本若不随 memo 回收，就会为每个位置留下集合和字符串 |
| I16 | 诊断详细度是 `Context<CharT, UserData, Diag>` 的编译期策略，不改变文法、识别或 AST。默认 `diag_full` 保留完整集合；`diag_single` 在同一最远位置只保留第一个被接受的期望。两者都遵守 memo/quiet/LR 摘要回放，自定义文本都有稳定所有权并随 memo 清扫回收 | 用运行期标志保留全部分支和状态；为了只报一项而删除 memo 摘要，破坏 quiet 后的 loud 命中与跨入口报告 |

诊断的保证按语法结构分级：无 LR 时，memo 命中和逐出不改变摘要；普通增长通过轮次历史保留探索记录；
复杂相互 LR 环只承诺固定公开入口下确定、可重复，不承诺与任意其他进入顺序或任意 `memo_limit`
产生完全相同的 expected 集合。识别结果不受这个诊断边界影响。若以后要求复杂环也具有顺序无关的
报告，必须把摘要纳入环级联合不动点，而不能靠局部回放或第二遍求值冒充这一保证。

---

## 3. 书写面

### 3.1 一个完整例子

```cpp
#include <peglib.h>

struct Expr { /* ... */ };

struct PEG_GRAMMAR(Calc, Expr)
{
    RULE(number) { return +digit; };
    ACT(number)  = [](auto& c, peg::Span sp) -> Expr {
        return Expr{std::stoi(c.slice(sp))};
    };
    RULE(expr)   { return term >> +('+' >> term); };
    ACT(expr)    = [](auto&, peg::Span, Expr first, std::vector<Expr> rest) -> Expr {
        /* ... */
    };
    RULE(term)   { return factor >> *('*' >> factor); };
    ACT(term)    = [](auto&, peg::Span, Expr first, std::vector<Expr> rest) -> Expr {
        /* ... */
    };
    RULE(factor) { return '(' >> expr >> ')' | number; };
    PEG_START(expr);
};

peg::Context ctx{input};
if (auto ast = Calc::parse_ast(ctx)) {      // std::optional<Expr>
    use(*ast);
}
```

对照 PEG 文本：

```
number ← [0-9]+
expr   ← term ('+' term)*
term   ← factor ('*' factor)*
factor ← '(' expr ')' / number
```

每条规则相对 PEG 文本多出来的只有 `RULE(name) { return ...; }` 代替 `name ←`。
（第 3 阶段的更正：`term` 原来写成 `+`，且没有 `ACT`。它的规则体是
`std::tuple<Expr, std::vector<Expr>>`，而透明规则要求规则体类型等于规则类型（3.5），
所以它必须像 `expr` 一样带动作。）

### 3.2 语法声明：没有名字列表

```cpp
struct PEG_GRAMMAR(Name, NodeType)   // 展开成 Name : ::peg::grammar<Name, NodeType>
{
    RULE(a) { return body; };
    ACT(a)  = lambda;
    RULE(b, T) { return body; };  // 声明结果类型
    PEG_START(a);
};
```

- 语法头写成 `struct PEG_GRAMMAR(Name, NodeType)`：宏展开成基类子句
  `Name : ::peg::grammar<Name, NodeType>`，`struct` 由用户写。这样 clang-format 知道这是一个类，
  `RULE` 行保持一行；`struct` 藏在宏里时它会把每行规则排成四行（第 5 节第 9 条）。直接写
  `struct Name : peg::grammar<Name, NodeType>` 也一样。
- **规则的书写顺序任意，规则数没有上限。** 每行 `RULE` 声明自己的句柄；规则体是成员函数体，
  C++ 规定成员函数体在类完整之后才做名字查找，所以前面的规则可以引用后面的规则，
  不需要任何列表或前置声明。为什么不是别的形式见附录 C。
- 同一条规则写两遍是重定义错误。
- **语法是命名空间作用域的类，或者是类模板**（比如按分支顺序参数化的那个）。不能是函数里的
  局部类：`RULE` 声明静态成员和嵌套类，局部类里都不合法。
- **检查从入口出发。** 调用 `parse` / `parse_tree` / `parse_ast` 时，入口规则（start，或按句柄
  指定的规则）以及沿引用可达的每条规则都被检查：规则体编译通过、动作签名与规则体匹配、
  透明规则的类型一致、alternation 各分支类型一致、恢复规格与 Context 的元素类型相配（3.6）。
  不可达的规则在被引用之前不检查（4.3）。
- `ACT`、`PEG_START`、`PEG_SKIPPER`、`PEG_LABEL`、`PEG_RECOVER` 按名字引用规则，写在对应
  `RULE` 之后。写在之前、或者指向别的语法的规则，是编译错误（附录 A.4）。
- 规则名的限制：不能是已有的宏名（`EOF`、`IN`、`OUT` 一类）；不能与库注入的叶子名重名
  （`digit`、`cut` 等，3.3）；不能是别的规则的生成名 `某规则名_tag`、`某规则名_body`。
  `某规则名_act`、`_label`、`_recover` 只在 `某规则名` 确实写了 `ACT` / `PEG_LABEL` / `PEG_RECOVER`
  时才是生成名，否则是普通的规则名：库按类型分得清同名的规则（规则是句柄，附录 A.2）。所以
  `stat` 和 `stat_label` 可以是两条规则——yueshi 的 Lua 语法里正是如此；`stat` 写了
  `PEG_LABEL` 之后，`stat_label` 就是重定义。
- 语法类型与 CharT 无关：同一个 `Calc` 可以解析 `Context<char>` 和 `Context<char32_t>`，
  只有 `'+' >> term` 这类 char 叶子会约束元素类型。
- 语法外面的局部表达式照旧（`constexpr auto name_start = pred(is_name_start);`），
  规则体里直接用。
- 叶子（`digit`、`pred`、`rng`……）是基类 `peg::grammar` 注入的成员，规则体里靠非限定名找到。
  语法本身是类模板时，基类是依赖基类，非限定名找不到它们，要写 `peg::pred(...)`、`peg::digit`。
- **`a | b | c ...` 和 `a >> b >> ...` 可以任意长。** 子表达式存在自己的列表里，追加一个
  只增加一次实例化，不随长度重新拼 tuple（4.1）。测试里有 64 分支的运算符表和 40 个子项的
  序列。

### 3.3 叶子

| 类别 | 叶子 | 结果类型 |
|---|---|---|
| 谓词 | `any` `eof` `eol` `digit` `xdigit` `alpha` `alnum` `upper` `lower` `space` `blank` `punct` | void |
| 字符 | `'a'`、`rng('a','z')`、`set("abc")`、`pred(fn)`、`tok_is{id}` | void |
| 字面量 | `lit("if")` | void |
| 值 | `tok('a')`、`tok(rng(...))`、`tok(pred)`、`tok(tok_is{id})` | `CharT` |
| 跨度 | `tok_lit("...")`、`matcher(fn)` | `Span` |

- 全部是 constexpr 对象，类型是字面类型。**数据按值携带**：字符、整数 id、定长字符串
  （`rng('a','z')`、`tok_is{id}`、`lit("if")`）。不能携带的是捕获、运行期分配、
  非字面类型的值。
- 谓词和匹配函数（`pred`、`tok(pred)`、`matcher` 的参数）必须无捕获：它们按类型存储。
  需要每次解析的状态用 `ctx.user()`（3.7）。
- 携带数据的辅助函数是普通的 constexpr 函数，定义在语法所在的命名空间，规则体里直接
  非限定调用。token 流语法里匹配一个 token：`tok_id(TokenID::TK_IF)`；库提供
  `tok_is<T, V>`，各项目按自己的 Token 类型包一层。
- `tok_is<T, V>{id}` 失败时报 `<token>`；`tok_is<T, V>{id, "名字"}` 报 `<名字>`，包装函数可以
  按 id 给名字。按值匹配的 token（`ch<Token>`）经 `to_display` 钩子显示，没有钩子是 `<token>`
  （3.9）。
- token 带 `std::string` 一类的负载时不是字面类型，不能按值匹配。
- 命名叶子是 ASCII 语义、与 locale 无关，不经 `std::isalpha`（它对负 char 是未定义行为）。
- **字符字面量只在运算符位置才是叶子。** `'a' >> expr`、`expr >> 'a'`、`expr | 'a'` 里的
  `'a'` 是叶子；此外它只是一个 `char`：`'x' >> 'y'` 是整数的移位，`-'b'`、`+'p'`、`&'a'` 是
  取负、求正、取地址，`RULE(x) { return 'x'; }` 过不了 `RULE` 的表达式检查（错误信息指向
  这种写法）。这些位置写成 `ch('x')`、`rng('x', 'x')` 或 `lit("x")`。
- `ch('x')` 和 `rng`、`lit`、`set`、`tok`、`matcher`、`lexeme` 一样，是语法基类上的工厂；
  类型 `peg::ch<V>` 按值携带字符，字符、`wchar_t`、`char8_t`……都可以。

### 3.4 运算符

通过 ADL 找到，只对 peg 类型生效，不需要 `using namespace peg`，也不会劫持别处的 `&`。

| 运算符 | 含义 | 结果类型 |
|---|---|---|
| `a >> b` | 顺序 | 过滤掉 void 后：0 个 → void，1 个 → T，多个 → `std::tuple` |
| `a \| b` | 有序选择 | 各分支必须相同（否则编译错误） |
| `*a`、`+a`、`-a` | 零或多、一或多、可选 | `std::vector<T>` / `std::optional<T>`；T 为 void 时为 void |
| `n * a` | 恰好 n 次 | `std::vector<T>`；T 为 void 时为 void |
| `!a`、`&a` | 否定、前瞻 | void，不消费 |
| `cut` | 提交当前词法 `commit` 区域 | void |
| `commit(a)` | 建立 cut 的词法区域；cut 后的失败返回 Abort | 同 a |
| `attempt(a)` | 把 Abort 降为普通 Fail 并回退输入 | 同 a |
| `lexeme(a)` | 内部关闭自动跳过 | 同 a |

后缀风格的 `e*` 做不到（后缀 `*` 是解引用，不能重载）。保持前缀写法。

- 运算符两侧至少一侧是 peg 表达式，另一侧可以是字符（3.3）。
- `& &e`（两层前瞻）要写成 `&(&e)`：`& &` 中间的空格保不住，clang-format 会把它并成 `&&`。
- `n * a` 的结果原设计写的是 `std::array<T, n>`。n 是运行期值（`n` 不必是常量表达式），
  类型里放不下它，所以是 `std::vector<T>`，长度恰为 n。

### 3.5 规则的结果类型与动作

- 每条规则的结果类型默认是语法的 `NodeType`。需要别的类型时在 `RULE` 上声明：
  `RULE(lexer, std::vector<Token>) { return +token; };`。类型可以带逗号。
- 不做类型推断：递归规则的类型如果从规则体推会成环，而 yueshi 的语法 67 条规则全是
  `NodeType`、词法器只有一条要声明，推断买不到东西。
- **规则引用的结果类型就是规则自己的类型**（声明的或默认的），与规则体无关。所以
  `comment | numeral | name` 这样的 alternation 不需要任何标注就类型一致。
- **不带值的辅助片段不要写成 `RULE`。** 上一条的另一面：`NodeType` 不是 `void` 的语法里，
  一条规则体为 void 的规则在运算数位置上产生一个默认构造的值，和别的分支放进同一个
  alternation 就是类型不一致。这类片段写成语法体里的成员函数，规则体里直接调用：

  ```cpp
  static constexpr auto integer() { return -ch('-') >> (ch('0') | (rng('1', '9') >> *digit)); }
  RULE(number) { return lexeme(integer() >> -(ch('.') >> +digit)); };
  ```

  成员函数体同样在类完整之后才做名字查找，所以它能引用任何规则句柄。需要一条规则而结果类型
  又不是 `NodeType` 时，在 `RULE` 上声明类型。
- **左递归的求和规则如果还和非左递归的备选并列，左递归的那一支要单独成一条规则**，
  两边的类型才一致：`sum = add | num; add = sum >> '+' >> num;`。匿名写成
  `(sum >> '+' >> num) | num` 时左边是 `std::tuple`。另外，左递归分支只有排在别的分支都
  匹配不上时才轮得到：`expr = prefixexp | (expr >> binop >> expr) | ...` 里，一个名字先被
  `prefixexp` 吃掉，`a+10` 就只匹配到 `a`（v1 的 Lua 例子原样如此，测试把它固定了下来）。
- `ACT(name) = lambda;` 给规则挂动作，写在 `RULE` 的下一行。lambda 无捕获——类作用域的
  lambda 没有可捕获的外层函数，写了捕获编译器直接拒绝。参数按规则体的结果类型位置展开：
  `[](auto& ctx, peg::Span, /* 规则体的结果... */) -> 结果类型`。第一个参数写 `auto&`
  （推导为 Context 类型），它和 `peg::Span` 两个参数都可以省略。对于
  `x >> *(sep >> x)` 或 `x >> +(sep >> x)`（sep 无值），也可以只接收一个
  `std::vector<x的结果>`，此时 fold 直接按完整列表构造，不再传入 first/rest。
- 没有动作的规则是透明的：规则体结果与规则结果类型相同则透传；规则体为 void 则返回默认
  构造的值（要求结果类型可默认构造）；其余情况是编译错误。词法器靠的是规则体为 void 的那一条：
  `NodeType = Token` 时，空白和注释规则不需要动作（3.8）。
- 动作签名的检查在使用处进行，查的是**可调用性**：动作要能以
  `结果类型(Context&, Span, 规则体的结果...)` 调用，并返回可转换到结果类型的东西；
  `Context&` 和 `Span` 两个参数可以省略，三种形式按这个顺序试。参数可以按值，也可以是
  `const T&`。分隔列表的单 vector 形式同样支持这三种省略形式；若一个泛型或重载动作同时能
  接收 first/rest 和单 vector，优先沿用 first/rest。（原型的检查是函数指针转换，会拒掉 `const T&`；v1 接受的写法都保留。）
- 动作只为最终树里的匹配运行：被回溯的匹配不运行动作。
- `parse_ast_consuming` / `parse_ast_capture_consuming` 是显式的消费式 fold 入口。识别和普通入口相同，
  成功后才在最终树/capture 上 fold；`tok(...)` 与动作里的 `ctx.fold_at(i)` 此时从可变的连续输入移动值，
  `ctx.fold_value_at(i, fn)` 则直接给回调普通 const 引用或消费时的右值引用，避免投影负载前复制整个元素。
  普通入口和 `ctx.at(i)` 仍只读。const 输入与分页输入不能消费，入口抛出 `std::invalid_argument`；识别失败
  不移动任何输入。消费后只能再依赖未移动的元素和仍有效的位置/id，不能假设原负载仍完整。
- 动作可以抛异常。异常原样离开 `parse_ast`；离开前入口清空 memo，Context 仍可重用（I5）。
- 入口用句柄指定规则（3.7）：`Calc::parse_ast(Calc::number, ctx)` 返回
  `std::optional<该规则的结果类型>`；`Calc::parse_ast(ctx)` 从 start 开始。两个都带
  `[[nodiscard]]`。规则不匹配（包括 cut 之后的提交失败）时返回 `std::nullopt`，提交失败的
  诊断在 `ctx.take_error()` 里。恢复出来的匹配是结果类型的默认值加一条诊断
  （`ctx.diagnostics()`），所以带 `PEG_RECOVER` 的规则要求结果类型可默认构造。诊断只在
  这个匹配没被撤销时留下，失败的解析一条也不留（I12）。
  没有名字列表，字符串无法对应到规则，所以入口不带字符串。
- `NodeType = void` 的语法用不了 `parse_ast`（没有 `std::optional<void>`）：只看结构时用
  `parse` / `parse_tree`。
- `Calc::to_dot()`、`Calc::to_dot(Calc::number)`：Graphviz 的 DOT 图，画从 start（或给定规则）
  出发可达的规则，start 带双框，skipper 挂一条虚线边。不可达的规则不在图里（第 5 节第 6 条）。
  格式与 v1 的 `Grammar::to_dot()` 相同。
- **不再有 `on_match`。** 它的两个用途都有替代：产生值 → 类型化动作；副作用/跟踪 →
  动作里用 `ctx.user()`。

### 3.6 skipper、恢复、标签

```cpp
PEG_SKIPPER(ws);                                 // ws 必须是本语法的规则
PEG_RECOVER(stmt, peg::sync_set({';', '}'}));   // 或 recover_eol() / recover_eof()
PEG_LABEL(stmt, "statement");                    // 诊断里显示的文字，可选
```

- 三个宏都写在语法体内、对应 `RULE` 之后，都带 `static_assert`，引用了不存在的规则直接报错。
- `PEG_RECOVER` 按变参定义：`spec` 是任意表达式，花括号不挡逗号（`peg::RecoverSpec{';', '}'}`
  会让非变参版本报"参数过多"）。恢复规格不是 constexpr 对象，用 `static inline const` 成员保存。
- leading whitespace 在语法边界消费；`lexeme` 关闭内部跳过。恢复只处理本规则的普通
  `Fail`，`Abort` 不恢复，外层 commit 不影响它。若要让内部 commit 的失败恢复，在外层可恢复
  规则里写 `attempt(inner)`，顺序就是 commit → attempt → recovery。恢复产生标记节点，
  fold 遇到标记节点返回默认值、不调用动作。
- **恢复只认一个结尾：Context 输入的结尾。** 规则在结尾失败不恢复，所以 `*stmt >> eof` 在
  末尾不多报。token 流同理：交给 Context 的 token 不带 EOF token，结尾写 `eof`。EOF token
  对恢复只是又一个元素，随垃圾一起被吞掉，后面指望它的规则（`*stmt >> eof_token`）在每个
  输入上都失败。不用恢复时，流里的 EOF token 是普通 token，照常可以匹配。
- **规格与 Context 的元素类型相配，在规则遇到 Context 的地方检查**（`rule_entity`，4.3、
  4.4）：`sync_set` 的元素是整数或枚举时直接比较，是 token 时比较它的 `.id`（与 `tok_is`
  同一个约定）；元素既不是整数、枚举，又没有 `.id` 的，`recover_eol` 用在非字符流上的，
  不编译。为此 `sync_set`、`recover_eol` 各返回自己的类型，`PEG_RECOVER` 保留它。转成
  `RecoverSpec` 再交给 `PEG_RECOVER` 仍然可以，只是没有这两项检查。
- `recover_predicate(f)` 接受 `pred(f)` 接受的东西：无捕获的可调用对象或函数指针，按值、
  按 `const&`、泛型（`[](const auto&)`）都可以，只要求能以 `bool(const E&)` 调用，E 是
  Context 的元素类型；隐式转换也算，和 `pred` 一样。规则实体为自己的 Context 生成这一次
  调用（4.4）。被转成 `RecoverSpec` 的规格只剩"为单一元素类型生成的那一次调用"和一个
  类型键，运行期检查；泛型 lambda 和函数指针的那一次离开 Context 生成不了，规则实体拒绝。
- skipper 的匹配不是一次规则应用：接缝处只跑它的规则体，不建节点，不建 memo 项（4.4）。
  规则体引用到的规则照常应用。每次 skipper 运行（包括 leading run）都有内建 `attempt`
  边界：内部或引用规则返回的 Abort 都降为“没有可跳内容”，不会提交主解析。代价与限制见
  第 5 节第 18 条（左递归的 skipper）。

### 3.7 入口与 Context

```cpp
peg::Context ctx{input};                 // CTAD；CharT 来自 input
peg::Context ctx{input, LexerState{}};   // user data：动作通过 ctx.user() 访问
auto fctx = peg::from_file<char, 4096>(path);
auto gctx = peg::from_file<char, 4096>(path, LexerState{});   // 同样可以带 UserData
peg::Context<char, void, peg::diag_single> single{input}; // 至多一个期望
peg::VerboseContext<char> verbose{input};                // 显式选择 diag_full

Calc::parse(ctx);                        // bool，使用 PEG_START 声明的 start 规则
Calc::parse(Calc::factor, ctx);          // 从指定规则开始
Calc::parse_ast(Calc::factor, ctx);      // std::optional<该规则的结果类型>；parse_ast(ctx) 从 start 开始
Calc::parse_tree(Calc::factor, ctx);     // peg::TreeNode*，仅供内省
Calc::parse_string(Calc::factor, sv);    // 自行拷贝输入的便捷形式
Calc::to_dot();                          // std::string：Graphviz DOT，start 可达的规则
Calc::to_dot(Calc::factor);              // 从给定规则画
```

- 规则用句柄指定（`Calc::factor` 的类型就是 `rule_ref<factor_tag>`）。句柄不存在是编译错误。
- `from_file(path, user)` 的 `user` 按值接收，与构造函数一致：左值被拷贝，传的是什么类型
  `user_type` 就是什么（`from_file(path, s)` 与 `Context{input, s}` 是同一个 Context 类型）。
- `FileSource` 在打开时拒绝不是普通文件的路径（目录、管道：`std::filesystem::file_size` 的
  异常），头两页读不出来时报错（`std::runtime_error`）。位置是 64 位偏移（Windows 上用
  `_fseeki64` / `_ftelli64`），64 位平台上多大的文件都读得出来。分页输入的代价见第 5 节第 23 条。
- `parse` / `parse_string` 是部分匹配（4.6）；`parse_tree` / `parse_ast` 的结果带 `[[nodiscard]]`。
- `Abort` 作为 `ParseResult` 的第三种状态返回，入口返回 `false` / `nullopt`；引擎不抛
  `ParseError`。动作或 matcher 抛出的异常清理后重抛。之后 Context 都处于一致、可重用的状态（I5）。
- `ctx.take_error()` → `std::optional<Diagnostic>`；`ctx.diagnostics()` 是多诊断通道。
  两者都不清空 memo。expected 来自同一遍求值的摘要快照，恢复诊断来自最终树（I10–I12）。
  成功解析也可以留下探索摘要；它不是一次错误，调用方按需要读取。
- 第三个模板参数选择诊断策略，默认 `diag_full`，CTAD 仍推导为 full（I16）。`diag_single`
  只改变 expected 的项数，不改变文法、公开入口、识别、AST、quiet 或恢复诊断。
- `ctx.memo_limit(n)` 给 memo 设条数上限（默认 `no_memo_limit`），`ctx.memo_count()` 是它
  当前的条数；full 的 `ctx.expectation_set_count()` 是诊断集合的当前保留数（含待回收垃圾），
  single 不建立集合，因此该计数为 0。
  floor 判不出死条目的语法靠上限兜底，代价见第 5 节第 17 条。
- `peg::Context{临时对象}` 仍然悬垂——**删除右值重载**，让它成为编译错误。

### 3.8 词法器：yueshi 的用法怎么迁

v1 的词法器（`test/lua_lex.cpp`）用带捕获的 lambda 注册 `on_match`，把匹配到的片段
塞进成员里的 `m_token_buf`。v2 里它变成一个结果类型为 `Token` 的语法：

```cpp
constexpr auto name_start = pred(is_name_start);     // 语法外面的局部表达式，照旧
constexpr auto name_cont  = pred(is_alnum_);

struct PEG_GRAMMAR(Lex, Token)
{
    RULE(lexer, std::vector<Token>) { return +token; };
    ACT(lexer) = [](auto&, peg::Span, std::vector<Token> v) -> std::vector<Token> {
        v.erase(std::remove_if(v.begin(), v.end(),
                               [](const Token& t) { return t.id == -1; }),
                v.end());
        return v;
    };
    RULE(token)          { return comment | ws | numeral | name | string_literal | ops | linebreak; };
    RULE(name)           { return lexeme(name_start >> *name_cont); };
    ACT(name) = [](auto& c, peg::Span sp) -> Token {
        auto s = c.slice(sp);
        return s == "if" ? Token{TK_IF} : Token{std::move(s)};
    };
    RULE(string_literal) { return string_short | long_bracket; };   // 两支都产 Token，透明
    // ...
    PEG_START(lexer);
};

peg::Context ctx{src, LexerState{}};
auto tokens = Lex::parse_ast(ctx);          // std::optional<std::vector<Token>>
```

- **一次解析整个输入。** v1 逐 token 调 `parse_ast("token")`，是因为 `on_match` 只能由
  `parse_ast` 触发。memo 和分页输入的生命周期由回溯 floor 管理，不依赖词法分支末尾的 cut。
- **`NodeType = Token`**：`ws`、`comment`、`linebreak` 是 void 规则体且无动作，产出默认
  构造的 `Token{}`，id 是 −1，正是 yueshi 现有的"无 token"哨兵；`lexer` 的动作把它们滤掉。
- 规则引用的类型就是规则的类型，所以 `token` 的各分支不需要标注就一致。当前四个旧尾部
  cut 后面都没有同一作用域内的后续失败点，已经删除；真正需要提交的错误应写词法 `commit`。
- token 内部不带值的片段（数字的整数部分、小数部分、转义）是语法体里的成员函数，不是规则
  （3.5）。运算符表是一条 32 分支的 alternation，长链不受限制（3.2）。
- v1 的 `string_literal` 处理器靠 `m_token_buf.id == -1` 判断内层的 long bracket 是否已经
  产出；v2 把短字符串拆成带动作的 `string_short`，`string_literal` 透明。
- `m_token_buf` 随 `on_match` 一起消失；`m_escape_error` 等放到 `LexerState`（`ctx.user()`），
  转义越界从"记下来事后取"改成在动作里 `throw`。
- 关键字映射（`"if"` → `TK_IF`）是数据相关的，放在动作里。
- 一个完整的 Lua 词法器（名字、数字、短字符串和转义、注释、运算符表）在 `test/lua_test.cpp`，
  JSON 的例子（带 skipper 的 DOM、`cut` 的放法）在 `test/json_test.cpp`。

**yueshi 的实际做法（第 5 阶段）**：`yueshi/include/lua/lex_grammar.h` 和 `parser_grammar.h`。

- 词法器 `PEG_GRAMMAR(LuaLexer, StreamToken)`，13 条规则，`lexer` 是 `+token`，一次解析整个输入。
  `ws`、`comment`、`linebreak` 不产出 token：void 的规则体没有动作，产出默认构造的 `StreamToken`
  （id 是 −1），长注释的 matcher 体带一个返回默认 `StreamToken` 的动作；`lexer` 的动作把它们滤掉。
  关键字表、数字的进制转换、转义解码是数据相关的，放在 `lex.cpp` 的几个函数里，动作只调用它们。
  `tokenize_stream()` 返回拥有源码与解码 arena 的 `TokenStream`；旧 `tokenize()` 保留为物化
  `std::vector<Token>` 的兼容适配层。关键字和长运算符是 `lex.h` 里的两个 `constexpr` 列表
  （`keywords`、`long_operators`），动作经 `keyword_id()` / `operator_id()` 查它们：先比长度再比
  拼写，没有树，也不建节点；`str2tkid` 由同一份列表填成 map，留给动作之外的查找
  （`lex_correctness.cpp` 的 H5c 断言两边一致）。数字的进制转换、转义解码是数据相关的，放在
  `lex.cpp` 的几个函数里，动作只调用它们。
- 长括号（`[==[ ... ]==]`）是 `matcher`：规则体产出一个跨度，动作多收一个参数（3.5）。
  给规则体用的无参辅助函数是 `static constexpr` 成员**对象**（`newline`），不是函数——函数在
  MSVC 上过不去（第 5 节第 14 条，C3779）。
- 转义越界：短字符串的动作 `throw`，`tokenize_stream()` / `tokenize()` 接住后放出哨兵，
  `take_error()` 照旧报告它。与 v1 的差别：越界之前已经读出的 token 不再返回。
- token 语法 `PEG_GRAMMAR(LuaParser, AstNode)`，65 条规则，与 v1 的规则一一对应，顺序不变。
  左结合的运算符用一个小宏 `YS_BIN_LEFT(name, operand, ops, kind)`：展开成
  `RULE(name) { return operand >> *((ops) >> operand); };` 和一个把 `(运算符, 右操作数)` 列表
  从左向右结合的动作。是重复，不是左递归。捕获 `[bstart, bend]` 换成 `c.at(sp.start).start`。
  `Parser::parse()` 返回拥有型 `AstDocument`，文档共享 TokenStream 的 `TextStore`，并持有按类型
  分块的稳定 payload。`AstNode` 是 16 字节 pointer variant，保留逻辑 alternative 顺序和索引；
  不再有逐子节点 Box 分配或独立 AstSlot。列表和函数辅助对象作为普通 fold 值移动，只有最终
  AST 节点进入 arena。`explist` / `namelist` 使用单 vector ACT，fold 直接形成最终列表；
  `block` 移入 stats 的缓冲区并原地过滤空语句，不再为 stmts 另建临时 vector。
  `memory_usage()` 分别报告列表元素、容量、未使用容量、列表/存储块数量和 arena 开销。
  `holds<T>` / `get<T>` / `visit_ast` 的逻辑类型不变。
- AST 文本字段是 `AstText`，直接引用源码或解码 arena；文档移动后仍有效。closure 与活动 frame
  共享包含文档、upvalue 分析、label cache 和源码名的 `ChunkOwner`，最后的 closure 被 GC 后
  释放整个 chunk；主 chunk 与 load/dofile/package 都遵守这一生命周期。
- 等价性：官方 Lua 5.4.8 测试集等 38 个文件的 token 流和 AST 与 v1 逐字节相同（238,832 行）；
  81 个出错或边界的片段，39 条诊断的位置和 `near '…'` 都相同。不同的只有 `expected …` 列表的
  措辞（`<terminal>` 变成 `<token>`，几个透明规则有了名字），以及上面那 8 个越界转义。
- `ACT` 的 lambda 是语法类的成员：yueshi 里两处与规则重名的局部变量和参数改了名
  （第 5 节第 13 条）。`stat` 和 `stat_label` 两条规则并存，是 3.2 放宽规则名限制的原因。

### 3.9 诊断

- 运行期是 furthest-failure 位置 + expected 集合 + `Diagnostic::format()`。full 在位置较大时替换，
  相同时取并集，较小时丢弃；合并幂等，所以同一快照重复回放不会重复添加项目。single 在较大时
  替换，相同时保留求值与合并顺序中的第一项，较小时丢弃；它不要求与 full 排序后的首项相同。
  两种模式都保留紧凑的 `detail::Expectation`，只在报告进入公开 `ExpectedSet` 时转义、格式化。
- 每条规则把自身探索的摘要作为答案的一部分。实际求值结束后向调用方合并，memo 命中时合并
  已发布摘要；两条路径都不运行 matcher。规则外的叶子调用和公开
  `record_failure(pos, ExpectedItem)` 仍直接写报告，自定义文本由 Context 实习并随 memo 回收。
- expected 集合里没有从 `!e` 操作数或 skipper 逸出的项目（I11）：quiet 只阻止调用方吸收，
  不改变规则自己的局部求值，也不形成另一份 memo。`&e` 不受影响，它失败时 `e` 的失败正是
  该报的。规则名参与同一策略：full 按原样加入集合，single 在同位置尚无期望时接受它。
- 成功入口保留最后一次探索的摘要，因此成功之后 `take_error()` 也可能有值；它表示“解析中
  最远试过什么”，不表示解析失败。复杂相互 LR 环的报告边界见第 2 节，不能拿
  `memo_limit(0)` 当作所有环的独立语义参考。恢复诊断跟着最终树走：被撤销的恢复不报，
  失败的解析不报恢复（I12）。
- token 叶子报 `<token>`，除非给了名字（3.3）：`tok_is<Token, int>{TK_NUM, "a number"}` 报
  `<a number>`。按值匹配的 token（`ch<Token>`）经 ADL 钩子 `std::string to_display(const
  Token&)` 显示成 `<...>`，没有钩子是 `<token>`。
- 编译期：
  - 引用拼错的规则名：名字查找错误，指向那一行（GCC 还会提示 did you mean）。
  - 同一条规则写两遍：重定义。
  - `ACT` 等指向不存在的规则、或写在 `RULE` 之前：名字查找错误（宏里 `static_assert`
    的文字要等名字找得到才轮得到，附录 A.4）。
  - 类型检查：`static_assert` 失败，紧随的实例化链里带 `name_tag`。
    有 P2741 的编译器上换成格式化消息。

---

## 4. 引擎内核

### 4.1 分层

| 层 | 形态 | 说明 |
|---|---|---|
| 表达式类型 | seq/alt/star/... 叶子 | 不含 Context，全是字面类型，可携带数据 |
| 规则引用 | `rule_ref<Tag>` | Tag 是语法类里 `RULE` 生成的 `name_tag`；结果类型 = 规则的结果类型 |
| 语法类型 | `struct Name : peg::grammar<Name, NodeType>` | 每条规则一个 `name_tag`、一个句柄、一个 `name_body()`，以及可选的 `name_act` / `name_label` / `name_recover` |
| 规则实体 | `detail::RuleEntity<Ctx>` | 每组 (语法, tag, Context, 跳过模式) 一个实体；常量无 recovery 规则用 `inline const`，其余用函数局部 static（4.4） |
| Context | memo / LR / cut / arena / 诊断 | 从 v1 移植 |
| 输入 | SpanSource / FileSource | 从 v1 移植。分页读取不变；`FileSource` 的定位改成了 64 位偏移（4.5） |

- 规则的信息全部由 `name_tag` 提供，按类型静态派发，没有字符串键，没有运行期的名字表：
  `name`（字符串）、`declared`（声明的结果类型）、`body<G>()`（在常量表达式中调用
  `G::name_body()`，得到规则体对象）、`has_action<G>()` / `action<G>()` 等（用 `requires`
  探测对应成员是否存在）。
- **子表达式的存储**（`detail::child_list<A...>`，expr.h）：`seq` / `alt` 的子项按值存在一个
  类里，每个子项是一个带下标的基类（`slot<a, 0>`、`slot<b, 1>`……）。读第 I 个子项是一次
  重载决议找到的那个基类，追加一个子项是把旧列表的基类原样拷过去，都不递归。
  `a >> b >> c`、`a | b | c` 每一步都是追加，所以 N 个子项就是 N 次实例化，不是
  `std::tuple_cat` 那样每一步把整个 tuple 重建一遍（4.5 的 C1202）。带括号的右操作数
  （`a >> (b >> c)`）和两段拼接才是整表重建，各一次。

### 4.2 节点模型与"产生节点"契约（I3、I4）

```cpp
struct TreeNode {
    std::uint32_t tag;        // 规则编号；组合子节点为保留值
    std::uint32_t flags;      // recovered / has_recovery / diagnostic_only
    std::size_t start, end;
    std::vector<TreeNode*> children;
    std::size_t alt_winner;   // 仅 alternation 节点使用
};
```

- 每个表达式类型仍定义 `result_type` 和 `produces_node`；它决定的是**值节点**，不再单独
  决定树中是否能有恢复信息。
- **parse 侧**：非 void 子项照常进入 children；若子树带 `node_has_recovery`，即使父表达式
  是 void，也为它保留一个 `node_diagnostic_only` 根。恢复节点同时带 `recovered` 和
  `has_recovery`，普通父节点只传播后者，不会被 fold 当成恢复值。
- **fold 侧**：按静态结果类型找值节点，并跳过 `diagnostic_only` 节点。值的位置和动作参数
  不变，恢复节点仍返回默认值、不调用动作。
- alternation 在结果非 void 时新建自己的节点并记录赢家；void alternation 直接透传获胜的
  诊断根。规则匹配总有自己的节点，body 节点按值或恢复信息接入。
- 恢复标签在规则实体构造时按规则编号注册，最终遍历树时生成 `Diagnostic`，节点本身不增加
  字符串或诊断所有权。

**代价**：每条规则匹配多一个节点（v1 只在有动作的规则上包一层），每个 alternation
匹配多一个节点。节点本身从 72 字节降到 56 字节（没有 `std::string_view name`，没有
`producer` 指针，tag 和 flags 各 4 字节）。净效果由第 8 节的 benchmark 门槛来量，不预估。

**备用的优化**（只在 benchmark 超过门槛时启用）：alternation 的各分支是 tag 互不相同的
规则引用时，赢家可以由子节点的 tag 反推，不必为 alternation 新建节点。yueshi 的 `stat`、
`simple_exp`、`args`、`field` 都属于这种；匿名分支（`(a >> b) | c`）仍然需要节点。
启用它是对 I3 的一处例外，要同时改 I3 的表述和不变量测试。

### 4.3 fold 与检查的传递

- 全静态派发：`fold_rule<G, Tag>(ctx, node)` 经 `Tag::action<G>()` 直接拿到动作对象
  （`static constexpr` 成员）并调用它。没有 `std::function`，没有 `producer` 指针，
  每个表达式类型读的是 parse 侧同一个 `produces_node` 常量（I3）。
- **检查挂在代码的实例化上。** 一条规则的 parse/fold 代码调用它引用的规则的代码，
  所以从 start 出发可达的规则代码被递归实例化，其中的 `static_assert`（3.2 列出的检查）
  也随之执行。互相递归的规则在这里就是互相递归的函数模板，不需要单独的检查遍历，
  也不会在运行期执行任何遍历。
- 动作只为最终树里的匹配运行（`parse_ast` 在解析之后走一遍最终的树），所以被回溯的匹配
  没有动作。
- 规则节点靠 tag 分成两种形状。节点带的是本规则的编号：它是规则节点，规则体的值从
  `children[0]` 折叠。带的是别的编号：它本身就是规则体节点——左递归规则增长时，对它的引用
  拿到的是上一轮的种子，也就是那一轮的规则体节点（4.2）。两种形状折出同一个值。
- 遇到 `recovered` 节点：返回结果类型的默认值，不调用动作。
- 序列只对产生值的子项调用 fold；游标跳过 `diagnostic_only` 节点，末尾也检查没有遗漏。
  值是局部量，向上移动进动作，move-only 的结果类型可用。
- alternation：按 `alt_winner` 取赢家分支的节点，下标对半折半地找，分支再多也不会走深。
- `fold_expr` 在文件开头前置声明：它的实参（Context、节点）的关联命名空间是 `peg`，
  实参依赖查找找不到 `peg::detail` 里的它，Clang 按两阶段查找报错（clang-tidy 的 TU 抓到的；
  MSVC 和 GCC 不报）。

### 4.3.1 实验入口：capture fold

`G::parse_ast_capture(G::r, ctx)` 与 `G::parse_ast_capture(ctx)` 复用同一套 `RULE` / `ACT` 和静态
fold，但识别结果写入调用期间的 `CaptureLog`，不建立公开 `TreeNode`，也不写规则 memo。
capture 用 `uint32_t` 索引保存首尾子节点和兄弟链接。MSVC x64 下每条记录为 40 字节；
alternation 的 winner 在识别期间占用记录 tag，并由内部标志区分，物化视图时恢复 combinator tag。
记录按 256 项分块分配，块内连续，块不搬移；checkpoint 同时保存记录数和兄弟链接 undo 深度。
失败的分支、谓词及尝试按 checkpoint 回滚，
不会付出连续 vector 扩容时新旧缓冲区同时存活的高峰。只有最终保留的记录会执行动作，动作顺序、
tuple/vector/optional 形状和 move-only 值与 `parse_ast` 一致。fold 的 `node_deref` 兼容 TreeNode
的指针子节点与 capture 的值子视图；已有自定义带值叶子的 `fold(Ctx&, const TreeNode*)` 签名不变。

这是显式的实验能力子集，不改变三个原有入口的语义：

- 支持内建带值叶子、规则引用、sequence、alternation、`*` / `+` / `n*` / `-e`、谓词和
  `commit` / `attempt`；自定义产生值的叶子需要专用 capture 适配。
- 类型级左边缘重入分析先区分普通规则：没有可能在不消费输入时回到自身的规则，单次执行 body，不进入
  活动 capture 规则链，也不运行 seed/grow。分析沿 alternation、重复、谓词及 sequence 的可空前缀
  传播；规则引用保守视为可空，未知自定义叶子保守回退。轻量路径仍建立 Context 诊断帧，保留
  working/history、quiet、cut 深度、规则失败和异常清理。可能左重入的规则继续走下面的通用路径。
- 普通规则没有 ACT、body 产生值且没有恢复标记时，规则 capture 不再包一层节点，直接转发 body capture；
  fold 复用左递归 seed 已有的“节点就是 body”分支，动作、值类型和源范围不变。
- alternation 对能精确判断首元素且不能空匹配的分支先做 FIRST 分派。首元素不匹配的分支不建立规则帧或
  capture，但按原求值顺序补记首位置的期望和规则名；首元素相同则仍按原顺序执行并回退。FIRST 穿过已知
  的 nullable 前缀；被穿过的 nullable 规则按零宽成功处理，只补记它内部的失败，不补记规则自身的失败。
  未知谓词、nullable 分支和无法分析的递归回退通用路径，full/single 的诊断形状保持一致。
- 分派的决定读自同一份静态信息：首元素、能否空匹配，以及到达首元素之前可能发生的 cut、`commit` /
  `attempt`、未分类 matcher、recovery 和左递归。左边缘上有这些效应的分支一律执行，不跳过也不查表。
- 谓词和 matcher 可以用 additive trait 声明符号类：functor 提供 `static constexpr bool classified`
  和 `contains(CharT)`，CharT 是 Context 的 value_type；matcher 另需 `zero_width`，说明它能否不消费
  输入就成功。类必须覆盖函数接受的全部元素，函数没有副作用；首元素不在类内的分支被跳过时不调用该
  函数。能匹配空的 matcher 视为 nullable，任何元素都不排除它。未声明的 lambda 始终走通用路径。
- 规则体是至少四分支、决定元素同为字符或同为有界 TokenID 的 alternation 时，编译一张选择表。每个元素
  得到四种结果之一：唯一候选、共享首元素的候选组、全部排除，或从某分支起无法静态决定。查表跳过候选
  之前的分支并补记它们的期望，其后仍走原顺序路径，所以 winner、回退和诊断与通用路径一致。文法表达式
  都是字面类型时，表在编译期生成，计划是常量初始化的对象；否则在首次使用时初始化。
- repetition 只对 `ops >> operand` 形式的二元 sequence 后缀启用 FIRST 入口预检，避免在 `*stat` 等
  大型递归规则上重复实例化全图分析。首部分已知且非 nullable、但当前输入不可能开始下一轮时，按原顺序
  补记期望并结束，不再建立随后必定回滚的一轮 sequence/alternation 记录；预检通过后仍执行原表达式，
  因此成功路径的 capture、ACT 参数和 fold 顺序不变。其他重复形状保留原协议。
- `*` / `+` 直接包裹不产生值的单元素叶子时，词法扫描计划用一个循环完成消费。字符、范围、集合、
  元素谓词、`tok_is` 和 `any` 复用 FIRST 叶子的匹配/失败记录；循环结束仍记录同一次终止期望。
  字面量、产生 capture 的 `tok(...)`、matcher、规则与复合表达式继续走通用路径，skipper 仍在 capture
  入口编译期拒绝。
- 类型级作用域需求分析分两层。tracked 路径覆盖内建叶子和容器，规则引用只展开当前一层，未知自定义
  叶子、matcher、嵌套与递归规则边界保守保留；静态无 cut、内部也没有无界 repetition 的
  alternation/predicate 不建立 Context cut 作用域。内部 repetition 的 `iteration_matched()` 会推进
  backtrack floor，不能越过外层选择/谓词自身的回退点释放分页输入或 memo。
- sparse 入口另做一次完整可达图的效应分析，识别 cut/commit/attempt、无界 repetition 和未知能力。
  递归回边不新增效应，只有未知自定义叶子、未分类 matcher 或 recovery 使结果未知。若整个入口不含
  cut 或未知能力，选择 `CaptureCutFree`：alternation、predicate 和 repetition 都不建立 Context cut
  作用域，也不调用 `iteration_matched()`。capture 没有完成规则 memo 和相应 sweep，识别期只有
  `Context::cut()` 会直接释放分页输入，因此此时 floor 不可观察。含 cut、Abort 能力未知或可达 LR 的
  入口继续使用 tracked 协议。
- 连续规则分支若共享同一个非左递归规则前缀，先保留一次 prefix capture，再从 `prefix_end` 按原顺序执行
  各分支后缀；失败只回滚后缀，胜出后把前缀接回该分支原有序列节点。共享期间实际遇到 matcher、非标准
  谓词、未知自定义叶子、commit 或 LR 时，在其副作用发生前退出专用计划并执行原路径。动作仍只在最终
  fold 执行，因而不会重复执行前缀 ACT。
- 一般直接、间接和互递归使用活动规则帧上的 capture seed/grow。重入返回当前 body seed，head 重复执行
  body 并保留最长结果；每轮只回滚该轮新增记录。seed 记录标记为共享后复用原索引，不复制根记录；
  对共享记录 `next_sibling` 的修改保存原值，checkpoint 回滚时恢复，成功路径保留新链接。frame 的
  `history` 重放已完成轮次的诊断，Abort 覆盖临时 seed，最终 body 再包规则 capture 并 fold。
- 对 `root = tail | base`、`tail = root suffix` 的两分支形状，静态计划还会检查 suffix 的完整规则
  引用图；suffix 能回到 root/tail 时继续走通用路径。专用路径以 base 建立 seed，增长轮直接执行
  tail/suffix，root 保留唯一递归头，尾规则不再建立自己的 LR 帧。初次空 seed 的 tail 失败按原顺序
  记录诊断；suffix 失败后仍执行 base 回退，保留最长结果、matcher 求值和 cut/Abort 语义。两种路径
  使用同一个规则包装函数，因此规则节点、alternation 赢家和 fold 输入形状一致。
- 不支持 skipper（编译期拒绝）和 recovery（运行期 `logic_error`）。
- 普通规则及已完成的 LR 规则都不写 memo；活动帧的 seed 只在其所属规则调用活动期间存活，不进入完成
  规则缓存，也不跨公开入口保留。无 memo 的 PEG 在病态回溯下可能重复甚至指数执行；matcher 及谓词的
  调用次数可与 `parse_ast` 不同。需要在同一规则/位置复用识别结果或这些调用次数时，应使用原入口。
- `CaptureLog` 不跨入口保留。动作异常按 I5 清理 Context；不支持的能力不会静默退回兼容执行器。
- `CaptureLog<false>` 是只识别不写记录的日志，`CaptureRecognitionContext<Ctx>` 选择它，prefix 探测和
  `yueshi_frontend_phases` 的 no-record 列使用它。
- `peglib_capture_stats --capture-stats` 是独立的插桩基准，统计规则求值、seed/grow、记录可达性、undo
  和日志分配高水位。`PEGLIB_CAPTURE_STATS` 不给普通计时构建增加计数器或分配器开销。统计构建还把可达
  记录按种类计数（值规则、值叶子、带 winner 的 alternation、repetition/sequence、仅诊断边界），并用
  `open_leaf` 标记值叶子的记录；非统计构建下 `open_leaf` 就是 `open`。

### 4.3.2 稀疏语义事件

`parse_ast_capture` 按 start 规则在两个 capture 执行器之间选择：从该规则出发、沿全部规则引用可达的
图里没有可能左递归的规则时，识别写语义事件（`EventLog`）；否则保持上面的链接图（`CaptureLog`）。
判定是类型级的 `capture_sparse_v<G, Tag>`：从 start 沿规则引用走一遍，路径上的规则不再展开，遇到
可能左递归的规则即返回“可达”。它随入口实例化一次，不逐规则运行。seed 图是链接日志的，稀疏日志
没有，两者之间也不做适配；skipper 与 recovery 的边界不变。

事件是 32 字节的 `SemanticEvent`：源范围（两个 `size_t`）、种类、flags、`subtree_end` 和
`auxiliary`（alternation 的 winner，或 repetition 的计数）。种类四种：

- 值叶子：一条完整事件，只记源范围。
- 带 ACT 的规则：先写自己的事件，body 的事件紧随其后，成功时回填范围和 `subtree_end`。
- 产生值的 alternation：先写事件，胜出分支的事件紧随其后，winner 回填。
- 产生值的 `*` / `+` / `n*` / `-e`：先写事件，各轮事件依次跟随，计数回填。

不写事件的：void 叶子、sequence、谓词、cut，以及没有 ACT 的规则——透明规则转发 body 的值，void
body 没有 ACT 的规则值是默认构造的，都无事可记。回溯是截断到 mark：事件之间没有链接，没有 undo。

执行器不是另一份。同一组 `capture_*` 函数按 `CaptureContext<Ctx, Sparse>` 的 `Sparse` 用
`if constexpr` 选择输出，FIRST 分派、选择表、cut 作用域、诊断帧、规则失败记录和前缀共用计划都是
同一份代码。前缀共用计划在稀疏日志下只有一个附加条件：规则事件必须先于共享前缀写入，而胜出分支
事先未知，所以被共用的各分支对“是否有 ACT”必须一致；一致时在共享前缀之前写一个规则事件给胜出的
那个，否则回到原顺序路径。

规则诊断帧与 LR 控制帧共享一个 `DiagnosticFrame` 基类。非 LR、cut-free 的 full/single 规则只把一份
`working` 摘要压入诊断栈，退出时恢复 quiet 并一次性 `absorb`，不再建立 LR 身份、cut 深度和
`working/history` 传输。LR/tracked 路径保留完整 `LRFrame`；full 的 GC 扫描诊断栈中的 working 和
LR 栈中的 history。显式 `diag_none` 进一步选择 bare rule 包装，不记录 expectation、不执行 lazy
producer，也不进入诊断帧或 quiet 协议。`recognize_capture` 提供相同的纯识别入口，不 fold、
不执行 ACT，供能够声明识别可重放的前端在失败时重算诊断。

fold 是 `fold_event<E>(ctx, cursor)`：游标只前进，按静态类型读。sequence 依次 fold 产生值的子项；
alternation 读 winner，只实例化对应的分支；repetition 读计数；`-e` 读 0 或 1；带 ACT 的规则先读
事件得到范围，fold body 后以该范围调用动作；透明规则和 `commit` / `attempt` 直接转发；值叶子以
`EventLeaf{start, end}` 复用叶子的 `fold`。每个带主体的事件 fold 之后断言游标停在该事件的
`subtree_end`（Debug 断言）：识别计划与 fold 计划不一致时，这是第一道信号。

带 ACT 的 capture rule 若 body 是 sequence 且结果为多个值，普通路径不先物化整个参数 tuple：类型递归
依次 fold 一个产生值子项，把它保存在当前栈帧的局部量中，再处理后续子项；全部完成后移动各参数并直接
调用 ACT。下游 continuation 只引用前面已经构造的局部量，不随递归重复移动它们，因此 move-only 值也只在
最终调用时移动。`SeparatedListFold` 的旧签名路径直接传递 first/rest，并为 rest 保留
`count + 1` 的容量；若 ACT 只接收一个 vector，tree 与 capture 都先 fold 首元素到局部量，再按
`count + 1` 一次分配最终 vector、移动首元素并逐项追加，省去 rest 容器和头部插入。其他 tuple
来源仍使用原 fold 加 `std::apply`。operator chain 的 `rule_event_plan`、单值/void body 和 tree
的普通 sequence 不受这个选择影响；chain 自身则直接用已有的 first/rest 局部量调用 ACT，不再构造
一个仅供 `std::apply` 展开的二元 tuple。所有 ACT 仍在游标到达 rule `subtree_end` 后调用；后续 fold
抛异常时不会执行 ACT，已构造值随当前调用栈析构。

Release 构建里 `fold_events` 以对规则 fold 的调用作为函数的最后一条语句。MSVC 在 `/O2` 下把只
throw 的动作内联之后，会把其后任何语句报成 C4702（`/WX` 下是错误），`fold_rule` 的调用点因此一直
是这种尾部形态。

性能计划及实测见 `docs/PERFORMANCE.md` 和 `test/perf/FRONTEND_BASELINE.md`。Lua 的
`Parser::parse(ParserMode::capture)`、`Tokenizer(..., LexerMode::capture)` 与
`compile_source(..., ParserMode::capture)` 使用该实验入口；完整 capture 编译同时覆盖词法与语法，
默认 `ParserMode::tree` / `LexerMode::tree` 保持原路径。诊断策略是这三个入口的类型参数：
`BasicTokenizer<Diag>`、`BasicParser<Diag>`、`compile_source<Diag>`，`Tokenizer`、`Parser` 和
`compile_source` 是默认 `diag_full` 的别名。capture 第一遍使用 `diag_none`；识别成功时按原时点 fold，
识别失败或未到 EOS 时用 fresh Context 和请求的 Diag 做第二遍纯识别，不重复 ACT。第二遍 full
重建完整期望集合，single 重建单项期望，错误位置和消费位置与一遍路径一致。词法的两种策略都在
`lex.cpp` 实例化；parser 的
tree/capture 入口在 `parser_{tree,capture}_{full,single}.cpp` 分四种组合显式实例化，
`compile_source` 的两种策略分别在 `compile.cpp` 和 `compile_single.cpp` 实例化。普通构建通过
`peglib_yueshi_frontend` OBJECT 库在所有可执行文件间共享这些对象。`ParserMode` 定义在 `parser.h`。

### 4.3.3 确定性计划：分派、正规扫描与静态循环

4.3.1 的分派对每个 alternation 逐分支探测，每条规则逐层求值。下面的计划由编译期的形状判定
启用，任何条件不成立就回到原路径；判定全是类型上的是非题，没有运行期开关，文法作者也不需要
标注。它们不引入新的输出种类：trie、FIRST 表和局部标量扫描在两种日志上都生效，操作符链、
分隔列表和规则循环在 cut-free sparse 日志上，整个规则体的正规扫描只用于 `diag_none`。

- **字面量 trie。** 规则体是全由 `lit("...")` 和单字符组成、且是常量表达式的 alternation 时
  （yueshi 的 `ops`、`linebreak`），编译期按拼写建一棵 trie。沿输入走到 trie 能走到的最深处，胜出者
  是路径上文法顺序最靠前的字面量，不做最长匹配。记录与有序选择相同：胜出者不记；全部失败时按顺序
  记每个字面量的期望；成功时对排在胜出者之前、但不是输入前缀的字面量补记，并且只在起始位置还保留
  期望时才继续（single 策略下即第一条）。为此 `Context` 公开 `keeps_failure_at(pos)`。
  trie 是每个节点一行 256 项的 next 表（元素 → 下一节点），走一步读一项，所以只对 8 位元素的输入
  启用，其余留在选择计划。补记按索引从规则体里取字面量，只走到胜出者为止，第一条不被保留就停：
  这两点是它的成本所在。把字面量逐个传参、每次遍历全部字面量的第一版，比它要替代的选择计划还慢
  （`test/perf/FRONTEND_BASELINE.md`，2026-12-20）。
- **FIRST 表。** 规则体是常量表达式、FIRST 已知、不能空匹配、由字符决定，并且链至少
  `capture_first_table_leasts`（12）个叶子时，把 FIRST 链对 256 个 8 位值各问一次，得到 256 位表
  （`token` 的链是 47 个叶子，`ops` 是 33 个）。表是同一份 FIRST 的另一个后端，不是第二份分析；
  短链、宽字符、TokenID、非常量 body 和未知 FIRST 都留在比较链。只给长链建表还有编译时间上的
  原因：MSVC 在常量求值里每次读到嵌套规则的 `constexpr` 表都重新算一遍，给每条规则都建表时
  `lex.cpp` 的编译时间明显变长。链长（`capture_first_leaves`）按形状保守计数：规则引用一律视为
  可能空匹配，序列因此会继续看后续元素；已在当前规则路径（`Seen`）上的规则引用计 0。计数用
  `if constexpr` 丢弃未选中分支，非空叶子之后的序列尾部不再实例化，保证规则环不会无限实例化。
- **正规扫描。** 连续输入上，单叶子的 `*` / `+`（`capture_scalar_repeat`）是数组上的指针循环，
  结束后 `reset` 到停下的位置：消费的元素相同，之后记录的是同一个终止期望（`Context` 为此公开
  `contiguous_data()`，分页输入返回空指针）。repetition 的 child 是 `*(A… | S)`、S 是已分类的单元素
  叶子、各 A 由首元素（字符）决定、alternation 不产生值、其中没有 cut / `commit` / `attempt` / 规则
  引用时（yueshi 短字符串的 body），先扫过一段“属于 S 且不会起任何 A”的元素，停下后再走有序路径。
  扫描省掉的是每个普通字符处对前面分支首元素的那次补记；它不会被报告：循环一定在更靠后的位置
  退出（S 每轮消费一个元素），退出时有序路径在同一停止位置再记这些首元素和 S 的失败，更早位置的
  记录在 full 和 single 下都被丢弃；被扫过的记录只留在当前规则的 working 里，S 是叶子，不会把它们
  发布出去。分页输入或装有 skipper 时不扫描。
- **操作符链。** 规则体是 `operand >> *((ops) >> operand)`（左结合）或 `operand >> -(ops >> self)`
  （右结合）、有 ACT、`ops` 全是同一 Token 类型的 `tok(tok_is)`、body 是常量表达式、没有 recovery
  时，它是一级；从入口规则起沿 operand 一路向上，各级的操作数就是最后剩下的那条规则（yueshi：
  `or_exp` 起十级，到 `mul_exp`，操作数 `unop_exp`）。各级操作符两两不相交（否则下一个 token 说不清
  属于哪级）、链上的操作符不超过 64 个、操作数子图里没有可达的 cut / `commit` / `attempt`（Abort
  会停在循环停不下的地方）时，入口规则的 body 作为一个循环运行：操作数照旧作为规则求值；操作符由
  一张编译期的（TokenID → 级）表判定，只写叶子事件；中间各级不开帧、不写事件。记录逐项重放原
  阶梯：操作数失败时本级记自己的规则名；因下一个 token 不是本级的操作符而结束的 repetition 记
  一次操作符期望；因操作符后的操作数失败而结束的不记，操作符也不消费；右结合的一级取到一个操作符
  后不再探测。fold（`fold_chain_level`）按同样的层级递归：先 fold 操作数，遇到本级的操作符就取它
  的叶子和后面的操作数，最后以（首操作数的起点，本级结束处）为 span 调用本级的 ACT，参数是
  `(first, rest)`，右结合是 `(first, optional)`。这和原阶梯对每条规则的调用逐个相同，顺序也相同。
  `capture_fold.h` 只留一个钩子：`rule_event_plan<G, Tag, Ctx>` 默认为空，capture.h 对链上的规则给出特化。
- **分隔列表。** `SeparatedListPlan` 识别 `x >> *(sep >> x)` 和 `x >> +(sep >> x)`：首元素与
  后缀元素的绑定类型相同，分隔符无值且 FIRST 已知、非空，整个入口是 cut-free sparse。FIRST 只
  排除不可能的分隔符；通过预检后仍由原分隔符表达式精确消费。后缀元素失败时，该轮连同分隔符一起
  回滚，但诊断保留。规则、元素和 repetition count 事件与通用路径完全相同，减少的是每层 suffix
  sequence 的调度。带其他尾项的序列不在首版形状内。`SeparatedListFold` 与识别共用
  `SeparatedListShape`。旧 ACT 签名接收 first/rest，rest 多预留一个元素，动作的 `list_of`
  可以复用这块缓冲区；单 vector ACT 签名则让 tree/capture fold 直接构造最终列表，容量恰好是
  元素数，不再执行头部插入。
- **规则循环。** `RuleLoopPlan` 用于 `*` / `+` 一个产生值、无 recovery、非 LR 的绑定规则，
  要求接缝模式一致、规则体是可建 `ChoicePlan` 的常量 alternation。`capture_rule_plan()` 在循环外
  取得同一份计划，每轮通过共享的 `capture_cut_free_rule_body()` 执行；普通规则也使用这两个辅助
  函数。`diag_none` 不建帧，full/single 仍保留轻量 `DiagnosticFrame`、规则期望和逐轮规则事件。
- **整个规则体的正规扫描。** `RegularScanPlan` 接受常量、void 的字符规则体，叶子限内建字符/
  范围/集合/字面量和有分类的谓词；matcher、规则引用、值叶子、cut 和未知表达式都回退。执行器只在
  一字节连续输入、无 skipper、cut-free sparse、`diag_none` 下运行。`RegularScanner<E>` 按原类型树
  执行：sequence 失败回退到起点，alternation 按文法顺序逐支尝试，repetition 保持贪婪和零宽停止，
  字面量部分匹配不消费；谓词由实际 functor 判定，FIRST 超集不参与消费。只有规则体结束后才写回
  Context，外层规则事件、span 和 ACT 时点不变。full/single 永远走通用诊断路径；分页输入和动态
  body 也回退。`numeral` 与其他满足相同子集的词法规则共用这一计划，没有 Lua 名称特判。

每个计划都有差分测试（`capture_deterministic_test.cpp`、`operator_chain_test.cpp`）：同一个文法
走 `parse_ast`（tree 执行器，不含任何计划）和 `parse_ast_capture`，比较结果、消费位置、full 与
single 的诊断，以及分页输入上的 capture；`diag_none` 另比较 AST 值和分页回退。静态断言确认
SeparatedListPlan、RuleLoopPlan、RegularScanPlan 及对应 fold 确实命中。FIRST 表对 256 个值逐一
与链比较；操作符链再比较每个动作的调用（规则名、span、`rest` 的长度），输入是 3000 组随机
token 序列，文法里还有只 throw 的动作，用来确认 `/O2 /WX` 下能编译。yueshi 的语义与诊断指纹是
corpus 和错误路径上的闸门；`list-dense` 与 `numeral-dense` 是两类新定向性能负载。

### 4.4 规则实体与 memo

- `template <class G, class Tag, class Ctx, bool Skip = true> const RuleEntity<Ctx>&
  rule_entity()`：常量表达式 body 且没有 recovery 的规则使用命名空间作用域的 `inline const`
  实体，避免每次规则应用都检查函数局部 static 的初始化守卫。动态 body 和带 recovery 的实体保留
  函数局部 static、首次使用时构造；recovery 的类型错误因此仍在 parse 时报告。两种路径都把
  `Tag::body<G>()` 绑定成 `bind_t<G, Expr, Skip>`（`bind_expr<G, Skip>`）并构造 body holder。
  capture 与普通实体通过同一个 `constexpr_rule_body_v` 探测常量 body。值不走指针：fold 是按表达式
  类型静态派发的（4.3），实体里没有 fold 指针。
- **跳过模式是绑定后的类型的参数，不是 Context 的状态。** 有接缝的容器（`seq`、`star`、
  `plus`、`opt`、`times`）带一个前导的 `bool Skip`，决定接缝处（序列的相邻子项之间、重复的
  各轮之间）是否调用 skipper。参数包之后不能再跟参数，所以它在最前面（`seq<true, A...>`）。
  `bind_expr<G, Skip>` 把 `lexeme(e)` 在绑定期展开成按 `Skip = false` 绑定的 `e`，把规则引用
  换成 `bound_rule<G, Tag, Skip>`。一条规则在 `lexeme()` 里被引用、又在别处被引用，是**两个
  实体**，规则体各绑定一份。memo 和 LR 栈都按 `RuleEntity*`，两种模式的条目互不相干：同一
  位置上同一条规则在 `lexeme()` 内外的匹配不会串，规则的匹配只取决于规则和位置。skipper
  自己的实体按 `Skip = false` 绑定（`skipper_of`），它的接缝不会再调用它，不需要重入保护；
  Context 没有跳过开关。代价（被 `lexeme()` 覆盖到的规则有两份解析代码）见第 5 节第 16 条。
- **skipper 的匹配不是规则应用。** `run_skipper` 调实体的 `skip()`，只跑规则体。它的结果没有
  人读：节点不进树，动作不运行；memo 命中只在两个接缝恰好落在同一位置时发生，省下的是一次
  空白匹配，而一次规则应用是外层节点、内层桶数组、内层节点三个堆块加一个节点。规则体引用
  到的规则照常应用，所以多规则的 skipper 里被引用的规则仍有自己的项和节点。限制见第 5 节
  第 18 条。
- 规则编号按规则发（`detail::rule_number<Tag>()`），一条规则的各实体共用；节点的形状与
  跳过模式无关，fold 按跳过打开的形状折叠，所以同一个节点由哪个模式的实体解析出来都一样。
- memo 仍按 `(位置 → RuleEntity*)` 两层 `unordered_map`，LR 栈仍按 `RuleEntity*`。
  `ParseResult` 增加 `aborted`，在同一对齐空间里表示 Match/Fail/Abort；不增加 tagged union，
  不保存调用方的 cut 效果。`cut_check` 在规则实体实例化时检查词法 commit 路径。
- **memo 的 floor 是还能回溯到的最低位置（I9）。** `m_cut` 现在是通用 backtrack scope 栈，
  不是动态 cut 目标栈。alt/rep 记录普通回溯范围；bounded/pred/attempt 总能回到起点；commit
  在 cut 后自身不可回溯，但其下的外层作用域仍决定最低 floor，commit 成功弹出后不为调用者
  提交任何东西。cut 只武装最近可见的 commit，attempt、谓词和规则入口深度是控制边界。
  每条记录再记它和它下面每条记录 reach 的最小值；最低左递归头部起点也压着 floor。
  **作用域事件不直接清 memo**：memo 翻倍时才扫，cut 时只按当前 floor 释放输入页，不能越过
  外层仍可回溯的位置。`rule_state` 断言规则不在 floor 以下被求值。
- **`memo_limit(n)` 是兜底**（5.17）。floor 是精确判据，嵌套容器的语法给不了它东西：外层的
  选择或可选在整个容器期间一直开着。设了上限，条数到了就从最低的位置丢到上限的一半；
  正在求值的规则的条目和最低头部起点之后的条目不丢。
- **memo 的位置节点来自 Context 的池**（`NodePool`、`PoolAllocator`，第 5 节第 19 条）。memo 里
  一个位置是外层表的一个节点：开的时候一次堆分配，清扫丢掉的时候一次堆释放，往前走的解析
  每几次规则应用就开一个。池按一种块大小发块，收回时挂回链表：分配和释放都只是一次链表
  操作，清扫丢掉的正是下一个位置要的。池保持它的峰值，随 memo 有界（I9、`memo_limit`），
  随 Context 还给堆。位置上的条目还是普通分配器：让它们也用池，得在池的分配器里存一个
  指针，每个位置节点因此大 8–16 字节，在一个 floor 帮不上忙的语法上多占 9% 的内存，又没量到
  好处。放不进块的（桶数组）照旧走堆。
- **expected 与识别在同一遍产生（I10、I11、I15、I16）。** `FailureSummary{pos, set}` 是规则答案的
  一部分，成功规则也保留被回溯分支的探索。full 的 set 是集合句柄，single 是一个原始
  `Expectation`；`record_failure` 扩展 full 集合，或接受 single 尚为空的第一项。子规则返回或
  memo 命中时把摘要有选择地并入调用方。只有根规则摘要或规则外的直接记录转成公开字符串集合。
  没有诊断第二遍、事件日志或 quiet 重跑。
- **quiet 是观察屏障，不是求值环境。** 进入规则时保存调用方的 quiet 深度并局部清零，规则体
  因而总按策略生成局部摘要；返回时恢复调用方状态，quiet 调用不吸收该摘要。之后 loud 命中直接
  回放同一条 memo 摘要。`!e` 的非规则叶子和 skipper 的失败不会污染报告，`&e` 正常保留。
  single 也保留 working/history 与回放协议，不能把单项报告误解为不需要摘要。
- **full 的集合用持久扩展表示。** 每个 `ExpectSet` 等于一个基集合加一项，开放寻址表按
  `(base pointer, Expectation)` 查找，而不是按内容哈希并构造临时 vector。并集从较大集合逐项
  扩展；相同扩展共享集合，重复合并幂等。集合带 base 链，memo 清扫后以剩余 memo、活动帧的
  working/history 为根标记，重建扩展表并回收不可达集合和自定义字符串。回收移动的是
  `unique_ptr` 和索引，不移动活的集合对象或 `std::string` 对象。
- **single 不含集合表。** 摘要以内部空 kind 区分“无期望”，不能检查 text 指针（字符和范围的
  text 可以为空）。`record_failure_lazy` 在 single 下还先检查该项是否会被保留，避免无用的动态
  字符串构造。自定义文本仍由 Context 的稳定 `std::string` 对象持有；memo 清扫从 memo 和活动帧
  的单项摘要标记 owned 指针，回收其余文本。公开的 `ExpectedSet` 形状不变，只至多含一项。
- **恢复规格在规则遇到 Context 的地方绑定。** `rule_entity` 按 `PEG_RECOVER` 保留的精确类型
  把规格交给 `RuleEntity`。谓词规格保存可调用对象，实体为自己的 Context 生成那一次调用
  （`m_call`，`RecoverPredicateSpec::call<E>`），扫描只经这一个函数指针；别的规格走规格自己的
  `is_sync`。规格与元素类型相配的检查在同一个地方（3.6）。转成 `RecoverSpec` 的谓词规格
  只剩一次调用和一个类型键，实体构造时按键拒绝，没有调用的（泛型 lambda、函数指针）也拒绝。
  代价只在恢复路径上：一次间接调用，与改动前相同。
- **恢复诊断来自最终树（I12）。** 恢复只在本规则返回普通 `Fail` 时运行；`Abort` 直接向上。
  若需要恢复内部 commit 的失败，外层可恢复规则显式 `attempt(inner)`。恢复产生带标签的
  标记节点，入口成功后遍历最终树生成诊断；被回溯、谓词或 skipper 丢弃的节点不可达。
  `RuleState::recovered`、命中补诊断、所有 undo 标记和 `take_diagnostics()` 清 memo 均已删除。
- **memo 项按引用定位，但按快照发布。** `rule_state()` 返回的引用只用于定位与 `publish()`；
  `publish()` 同时写 `cached / last_pos / summary`。摘要持有不可变集合句柄，不指向活动帧。
  再入读到的是上一轮已经发布的完整快照，不是当前轮 `working`，也不是“只写了一半的答案”。
- **条目自己说它的规则是否正在求值**（`RuleState::in_progress`，帧入栈时置位、出栈时清零）。
  左递归再入先据此维护 head，再回放该临时快照的答案与摘要；`in_progress` 不再禁止摘要回放。
  cut 驱逐和 `clear_siblings_at` 不动活动项。退出 guard 只恢复 quiet、清标志和弹 LR 帧，不分配。
- **左递归采用 working/history/published 协议（I10、I13、I14）。** 失败 seed 的摘要为空；每轮
  规则体从空 `working` 开始，结束后并入 `history`，再发布本轮答案和累计摘要。普通 Fail 或
  不增长保留最优 seed；`Abort` 停止增长、清同位置依赖并作为最终答案。最终恢复成功同样清掉
  按失败 seed 得到的依赖。规则名记录、节点包装和恢复完成后，所有普通出口再经同一个
  `publish()` 发布最终答案；异常不发布，入口清 memo 后重抛。
- **跨公开入口不信任上一轮 LR 历史。** `lr_head()` 留下 sticky 标记；下一公开 `begin_parse()`
  看到它先清 memo。这样普通语法继续跨入口复用，而任何直接、间接或相互 LR 都不把 seed
  进入顺序带入下一次解析。`take_error()` 与此无关，不再承担隐式修复缓存的职责。保守清理
  是当前的有意取舍；只有实测证明需要后，才引入带传播关系的细粒度 epoch/involved-set。
- body holder 是唯一的虚调用边界：
  `template <class E, class Ctx> struct Body final : IBody<Ctx>`，按值持有一个 `E`。

### 4.5 移植时修复的清单

每项对应 review 里复现过的问题，全部进回归测试。

| 问题 | 修法 |
|---|---|
| `0*e` 等于 `*e` | 计数上限检查移到循环顶部，条件改为 `max_rep >= 0` |
| `+e` 首轮 cut 失败被吞 | cut 抛出检查移到 `loopCount < min_rep` 返回之前 |
| 谓词内的 cut 泄漏 | `predicate_parse_impl` 推入自己的 cut 帧 |
| 吞掉 ParseError 后 Context 损坏 | ScopeGuard 展开 LR 帧和 cut 记录；入口在异常离开前清空 memo || `!!e`、`& &e` 编不过 | 删除这两个重载 |
| `offset_of(line, 0)` 下溢 | 返回 `npos` |
| `set_skipper` 不校验归属 | `PEG_SKIPPER` 的 `static_assert` 取代 |
| C4819（CJK 代码页） | 头文件注释只用 ASCII（根治）；`/utf-8` 加在 peglib 自己的测试目标上（PRIVATE），不走 INTERFACE。第 2 阶段已做，CI 检查头文件只含 ASCII |
| C4702 | `parseSeq`、`parseAlt` 末尾的 `return` 移入 `else`（Debug 构建两处都报，review 只记了前者）。第 2 阶段已做 |
| 测试遗留 `.tmp` 文件 | 复用 `TmpFile` RAII |

移植中新发现的，同样已修并有回归测试（`test/invariant_test.cpp`，除后面四项）：

| 问题 | 修法 |
|---|---|
| 左递归规则体里的 cut 截断增长：`E = (E '+' cut n) \| n` 只吃掉 `"1+2+3+4"` 的前 3 个字符。cut 作用域关闭时 `remove_cut` 把头部规则自己的 memo 项也驱逐了，增长循环下一轮找不到项就停 | 驱逐保留正在求值的规则的 memo 项（`RuleState::in_progress`）：头部规则从自己那一项读回种子，同一环里的规则读回活的种子。回归测试 `invariant_test.cpp`（`LR + cut: a cut in a left-recursive body…`） |
| 上一行的修法在第 3 阶段只对了一半，第 5 阶段量 benchmark 时发现。它靠 `m_lr_floor` 推断哪些位置还有正在求值的规则，而 cut 的交替在左递归体的**子规则**里时（`E = (E '+' C) \| n`，`C = (B cut) \| n`）这个推断是错的：头部自己的项照样被驱逐，增长停在第一步（同一个输入只吃掉 3 个字符）。深嵌套的输入里它还每个条目扫一遍 LR 栈，耗时随深度接近三次方（json deep nest：1500 层 30 ms，12000 层 8 s） | 去掉 `m_lr_floor`，驱逐只看条目上的标志。回归测试 `LR + cut: the cut's choice inside a sub-rule of the body…`（直接、互递归、嵌套三种形状，加一个 300 项的长输入） |
| **每个 cut 都把整个 memo 扫一遍。** 真实的语法每条语句都有 cut，深嵌套时每次扫描都撞上所有还在求值的条目，整个解析是嵌套深度的平方 | 清扫是摊销的：memo 自上次清扫后翻倍才扫一次（`sweep`），总代价与 memo 的流量成正比，memo 不超过活跃条目的两倍。输入页（FileSource）在每个 cut 立刻释放。同一输入 1500 层 1.2 ms，24000 层 29 ms，线性 |
| 每条规则都把规则体跑两遍。v1 的增长循环对普通规则也跑第二轮再确认"没有增长"；第二轮靠 memo 命中省下子规则，叶子还是要走一遍，cut 驱逐之后它变成整棵子树重新解析 | 规则体跑过一遍后没有规则再入它（`frame.is_head` 为假），这次匹配就是终局，循环直接结束。头部规则照旧每增长一步跑一轮。回归测试 `an ordinary rule runs its body once…` |
| `PEG_LABEL` 的文字悬垂：`name_tag::label()` 按值返回 `fixed_string`，转成 `string_view` 后指向已销毁的临时量，诊断里是乱码 | `label()` 返回 `const auto&`（附录 A 已更正） |
| `recover_predicate` 的元素类型只在运行期检查（抛 `logic_error`），与"编译期检查"的目标不符 | `recover_predicate` 返回带 `element_type` 的 `RecoverPredicateSpec<E>`，`PEG_RECOVER` 保留规格的精确类型，规则实体里 `static_assert`。运行期检查只留给被显式转成 `RecoverSpec` 的规格 |
| 上一行里的 `static_assert` 曾经是死的（第 4 阶段的反例测试抓到）：`recover()` 按引用返回规格，`remove_cv_t` 没去掉引用，`requires { typename Spec::element_type; }` 恒为假 | `remove_cvref_t`。回归测试 `test/compile_fail/recover_predicate_element_type.cpp` |
| 可恢复的规则在**输入末尾**失败时造出一个空的"已恢复"匹配并报诊断：带恢复的规则放进 `*` / `+` 里，每个输入的末尾都多报一个假错误。v1 也如此（用 v1 写了探针复现） | 输入已经走完（`start_pos == ctx.input_size()`）就不再恢复，按普通失败返回。回归测试 `action_test.cpp`（`RecList`） |
| MSVC `C1202`（"recursive type or function dependency context too complex"）：Lua 词法器的 32 分支运算符表编译不过。根因是子表达式存在 `std::tuple` 里、每一步 `>>` / `\|` 都 `std::tuple_cat`，而 MSVC 的 tuple 构造函数按元素递归。它按翻译单元累积：单独的 192 分支能过，同一个单元里再放一个 31 条规则的语法就炸（二分确认，与链的深浅无关） | 子表达式改存 `detail::child_list`（4.1），fold 不再经 `tuple_cat`（4.3）。同一个单元里放词法器加 16 份那个语法可编译。回归测试 `action_test.cpp`（64 分支的表、40 个子项的序列） |
| **重复内部的 memo 从不收缩。** floor 取已提交 cut 的最低位置，而 `*stat` 的 cut 作用域是整个重复：20 万条语句的输入解析完，memo 还是 20 万项；没有 cut 的语法更是一整份输入都在。README 的"长输入在有界内存里解析"只在每个 cut 上面都没有重复包着的形状下成立 | floor 改取"还能回溯到的最低位置"（I9、4.4）：作用域按种类带 reach，栈上的最小值就是 floor，左递归头部的起点也压着它。`*stat` 每成功一轮 floor 就前移一轮：同一输入 memo 的峰值从 20 万项降到 70 项以内，每条规则的求值次数与从不驱逐时相同。回归测试 `invariant_test.cpp`（`I9: …`） |
| `sync_set` 用在 token 流上永远不匹配：集合里的整数和整个 token 比较，扫描吞到输入末尾，坏语句后面的语句一起没了，而且没有任何提示。枚举元素（builder 收，`is_sync` 不认）和 token 流上的 `recover_eol` 一样 | `is_sync` 对 token 比较 `.id`（`tok_is` 的约定），对枚举按整数比较；不可能匹配的不编译：`sync_set`、`recover_eol` 各返回自己的类型，规则在遇到 Context 时检查（3.6）。回归测试 `recover_test.cpp`（`recover-sync-set-matches-a-token-by-its-id`、`recover-sync-set-matches-an-enum-element`），反例 `sync_set_without_id.cpp`、`recover_eol_tokens.cpp` |
| `recover_predicate` 从 lambda 的参数类型推元素类型，只去 cv 不去引用：`[](const Token&)`、`[](const auto&)`、带 `const&` 参数的仿函数、函数指针都编不过，而 `pred()` 接受指针 | 规格保存可调用对象，只要求能以 `bool(const E&)` 调用；规则实体为自己的 Context 生成调用（3.6、4.4）。回归测试 `recover_test.cpp`（`recover-predicate-takes-what-pred-takes` 五种写法、擦除后的规格两条） |
| token 叶子一律报 `<token>`，没有入口说自己是哪种 token；按值匹配的 token 在没有 `to_display` 钩子时报 `<<token>>` | `tok_is` 带可选的名字；占位符不再套两层括号（3.3、3.9）。回归测试 `token_test.cpp` |
| 流的最后一个元素是 EOF token 时，恢复把它当成垃圾吞掉，后面指望它的规则（`*stmt >> eof_token`）在每个输入上都失败；README 的 token 例子就是这样结尾的 | 恢复只认 Context 输入的结尾，token 流不把 EOF token 交给 Context：README 的例子改成以 `eof` 结尾，恢复一节写明（3.6）。引擎不动。回归测试 `recover_test.cpp`（token 流上的恢复在输入末尾不多报） |
| `from_file(path, 左值)` 编不过：第二个参数是转发引用，左值推出 `U = Data&`，建出来的 `Context<char, Data&>` 的用户数据是一个没人绑定的引用成员。`const` 左值和字符串字面量（数组引用）一样；右值能过，而唯一的用例只传了右值。构造函数是按值接收的，另外三种带用户数据建 Context 的写法都没问题 | 按值接收，与构造函数一致：左值被拷贝，`from_file(path, s)` 与 `Context{input, s}` 是同一个 Context 类型。回归测试 `context_test.cpp`（`context-from-file-takes-the-user-data-as-the-constructor-does`，在旧头文件上编不过） |
| 拷 `include/` 的用户在 MSVC `/W4 /WX` 下编不过：`std::fopen` 报 C4996，`/WX` 下是错误。只有 CMake 目标定义了 `_CRT_SECURE_NO_WARNINGS`，README 没提。默认告警级别下 MSVC 不报，`/W4` 下报一条警告；Windows 上的 Clang 把同一个调用报成 `-Wdeprecated-declarations`。测试从没按这种方式编过头文件：不带那个宏，5 个单元编不过 | 头文件里把这一处调用用 `#pragma warning` 包起来（`_MSC_VER` 下；clang-cl 定义 `_MSC_VER`，也认这个 pragma）。CMake 目标不再定义那个宏，peglib 自己的测试在 MSVC 下从此不带宏、在 `/W4 /WX` 下编，和拷头文件的用户一样。没有单独的用例：警告回来时，实例化 `FileSource` 的那几个单元会编不过 |
| `<filesystem>` 只为 `FileSource` 里的 `std::filesystem::file_size` 引入，是头文件里最贵的一个：MSVC 上它占单独包含 `peglib.h` 的 40%（钉在同一个 P 核上、两份头文件交错、带一份原样拷贝做对照：1.50 s → 0.89 s），实例化一个小语法的单元少 0.75–0.9 s。GCC 上测不出差别 | 去掉它的改法做过（大小改用 `fseek` / `ftell` 从打开的文件读），又撤回了：收益的来源说不清，可能只属于特定版本的编译器，而换法要多十几行手写代码，还改变三处边角行为（被拒绝时的异常类型、字符设备变成空输入）。按简洁和一致优先，大小仍取自 `std::filesystem::file_size`，`<filesystem>` 留在头文件里。数字记在这里，免得再做一遍 |
| Windows 上（`long` 是 32 位）2 GiB 以上的文件打得开，`std::filesystem::file_size` 报的是真实大小，而读到 2 GiB 之后的第一页时 `fseek` 溢出、越界读——Release 下是崩溃，带断言时断言失败；注释里写的"约 2 GiB"只对分页成立。头两页读出错被当成更短的文件 | 定位改成 64 位偏移（`seek_to` / `tell_pos`：Windows 上是 `_fseeki64` / `_ftelli64`，别处是 `fseek` / `ftell`，`long` 在 LP64 上就是 64 位），Windows 上多大的文件都读得出来；头两页的读错误报出来（`std::runtime_error`）。回归测试 `file_source_test.cpp`：一个 2 GiB 多的文件在 2 GiB 之后写了一段，前后都读对——在改动前的头文件上，Windows 里它崩溃；页边界两侧九种大小的文件对照 `std::filesystem::file_size`；目录被拒绝，POSIX 上管道被拒绝（这两条是固定行为的，改动前后都过）。写那一段要先在 Windows 上把文件标成稀疏，否则 NTFS 会把整个文件分配满；文件系统做不到、或把范围填满时，用例说明原因后停下。探针：3 GiB 的文件在 2.5 GiB + 37 处和末尾各写一段，Windows 和 Linux 上 9 项检查都过 |
| 动态 cut、恢复与左递归共享 `(rule, pos)` memo 时出现 N1–N4：命中丢失 cut、恢复读取调用环境、最终恢复绕过 seed 失效、leading skipper 漏出 ParseError | 采用不兼容的词法语义：Match/Fail/Abort、显式 commit/attempt、cut 路径编译检查；恢复只看本规则；LR 的 Abort 覆盖 seed、最终恢复也失效依赖；skipper 内建 attempt。测试 `commit_test.cpp`、`invariant_test.cpp` 和五个 cut 编译反例 |
| 两遍诊断使失败时 matcher 和节点翻倍，展开 guard 还会分配；成功路径构造临时字符串集合，失败路径清空 memo 重算，性能与“每次实际求值一次”的接口契约同时被破坏。单遍原型又暴露活动摘要、LR 环漏回放和跨入口陈旧 seed | 删除第二遍；结果与摘要统一不可变发布，LR 使用 working/history 并在下一公开入口使旧代际失效；期望项延迟成词，扩展集合随 memo 回收。`ParseResult` 字段打包为 16 字节，同时保留 `(success, node, aborted)` 构造顺序。重复不足最低次数只返回普通 Fail，子表达式自身 Abort 仍直接传播 |
| `PEG_LABEL` / `PEG_RECOVER` 的宏定义自己以 `;` 结尾，用户那一行也写 `;`：类里多出一个空声明。MSVC 和 GCC 不报，Clang 在 `-Wextra` 下报 `-Wextra-semi`（测试目标是 `-Werror`） | 两个宏不再以 `;` 结尾，用户写的那个 `;` 终止声明（附录 A.3） |
| 语法有内部链接时（匿名命名空间里，测试都是这样写的），没被读到的 `static constexpr` 成员被 Clang 在 `-Wall` 下报成未使用（`-Wunused-const-variable`）；MSVC 和 GCC 不报 | 库生成的数据成员一律带 `[[maybe_unused]]`（附录 A.2、A.3） |

最后两行没有单独的回归测试，是本机的 Clang 前端找出来的：这里没有 Clang 编译器，就拿 clang-tidy 22
关掉全部检查（只留一个便宜的）当前端用——它仍然做完整的语义分析，包括模板实例化——在
`-Wall -Wextra -Wpedantic -Werror` 下过全部测试单元（选项与 `peglib_test_warnings` 相同，CI 的
Clang 构建会在同样的单元上做同样的检查）。同一轮还抓到上面 `fold_expr` 先用后声明那一处。

### 4.6 移植时确认的语义

下面几条是 v1 就有的行为，测试把它们固定了下来。写语法时要知道：

- **只有普通 Fail 可以回溯。** 无界或有界重复都传播 `Abort`；可选 `-e` 也不会吞掉它。
  需要推测时写 `attempt(e)`。cut 必须有自己的词法 commit：逐轮提交写
  `*(commit(x >> cut >> y))` 或 `+(commit(cut >> x))`，`commit(*(x >> cut >> y))` 是编译错误。
  `+(commit(cut >> x))` 的最后一轮仍必然在 cut 后失败，和旧语义一样是语法写法问题。
- 谓词和 attempt 都隐藏外层 commit；谓词内部自己的 Abort 仍向外传播，需要吸收时写
  `&(attempt(commit(...)))`。commit 区域成功之后不给调用者留下提交效果。
- 恢复后的匹配是带 `recovered` 标记的规则节点，节点名是**规则名**；`PEG_LABEL` 的文字只进诊断。
- 树归 Context 所有：Context 析构后节点指针全部失效（v1 也是如此，但 v1 的测试里有把树
  从局部 Context 里带出来的辅助函数，移植时全部改成让 Context 和树活在一起）。
- 字面量叶子（`'a'`、`rng`、`lit`、`digit`……）的结果是 void，所以序列里只有 `tok`、带值的
  叶子和规则引用产生节点。
- **skipper 在序列的任意两个相邻子项之间运行，cut 也算子项。**
  `value = (number >> commit(cut))` 在 `"1 2"` 上匹配之后 mark 是 2：number 之后先跳过空白，
  才轮到 cut。commit 成功后没有后续控制效果。末尾的空白 skipper 不管，要整个输入就在 start
  规则里写 `>> eof`。
- `parse` / `parse_string` 是**部分匹配**：规则在 `ctx.mark()` 处匹配上就返回 true，不管后面
  还有没有输入。

第 5 阶段改掉的两条 v1 行为（4.5 的后三行），同样有回归测试：

- **普通规则的规则体每次实际求值只跑一次。** matcher 在每次实际求值时调用一次，memo 命中
  不调用；左递归头部每增长一步调用一次。诊断不产生额外求值。若 `memo_limit` 逐出条目，之后
  重新求值当然会再次调用，这是缓存容量的代价，不是隐藏的第二遍。
- **cut 之前的 memo 项留到外层交替也回溯不到那里为止。** 外层交替可以回溯到 cut 之前——
  它的分支在 cut 的作用域关闭**之后**才失败。floor 取所有打开的作用域能回溯到的最低位置
  （I9），所以只要那个交替还开着，cut 之前的项就还在，那里再匹配的规则直接命中；交替关了
  它们才是死条目。引擎外的情况例外：调用方 `ctx.reset()` 退回去重新解析是允许的，新的一次
  解析从当时的位置重新起 floor，那里之前留下的项可能已经被清扫，重新解析的结果相同。
  设了 `memo_limit`（5.17）时也一样。

---

## 5. 已知代价与风险

1. **节点数**（I3、I4）。担心的增加没有发生：裸表达式不再各占一个节点，五个工作负载每次
   解析分配的节点数是 v1 的 1/6 到 1/3，五个工作负载的耗时全部低于 v1（`test/perf/BASELINE.md`）。
   门槛继续由 benchmark 把关。
2. **语法在宏的参与下构造**：`RULE`、`ACT`、`PEG_*` 是宏，用户只调用、不写预处理器代码。
   宏只用 `#`、`##`、`__VA_ARGS__`，没有计数、递归或 `__VA_OPT__`；规则体是普通 C++，
   工具链完整。规则名有 3.2 列出的三条限制。
3. **constexpr 对象约束**：叶子和动作不能持有捕获和运行期分配；数据（字符、整数、定长
   字符串）可以按值携带。带 `std::string` 负载的 Token 不能按值匹配，用带 id 的谓词叶子。
4. **编译时间**：每条规则一个嵌套类（成员都是按需实例化的模板）、一个句柄、一个函数。
   `test/perf/compile_time.cmake` 量了，数字在 `test/perf/BASELINE.md`：空的翻译单元包含
   `peglib.h` 要 0.7 s（GCC 15.2）/ 1.4 s（MSVC 19.51）；从入口实例化一个语法是几秒，仓库里
   最贵的是 yueshi 的语法分析器单元（65 条规则的 token 语法，带动作），两个编译器上都要约 14 s。
   重新量时有两点要知道（2026-12-10 量的几遍都印证了，表没有换）：脚本减掉的"构建工具自身"是
   MSBuild 启动和载入工程的时间，这台机器上 2.3–3.1 s，样本之间浮动三分之一，所以最小的那一行
   （只含 `peglib.h`）最不可靠；WSL 里源码放在 Windows 盘上时，GCC 读头文件走慢速挂载，同一个
   空单元在 `/mnt/d` 上要 1.2 s，拷进 ext4 只要 0.5 s。
   长链是线性的（4.1）；MSVC 另有一个按翻译单元累积的实例化上限（4.5 的 C1202），把词法器
   语法和 token 语法放进同一个单元也编得过（两种预处理器都是），离它还很远；目标文件的节数
   上限见第 16 条。
5. **规则行多一对 `{ return ...; }`**，相对早期原型的 `= body;`。换来的是没有名字列表、
   没有规则数上限、规则顺序任意（附录 C 解释了为什么 `= body;` 做不到这三点）。
6. **不可达的规则不被检查**，`unreachable_rules()` 和整图 `to_dot()` 做不了；`to_dot()`
   画从 start 出发可达的部分。需要时可以加一个可选的列表宏，只服务于内省，
   不影响书写面。
7. **yueshi 的迁移（第 5 阶段已完成，结果见 3.8）。** 实际做法：`[bstart, bend]` 捕获改成
   直接调用函数名，恒等动作删掉，4 个 token 辅助函数改成返回带值叶子的 constexpr 函数
   （调用的文字不变），左结合运算符用一个辅助宏（`YS_BIN_LEFT`）。词法器是重写：规则改成
   `Token` 类型的语法，5 个 `on_match` 改成 `ACT`，逐 token 的循环改成一次解析。
8. MSVC 传统预处理器的怪癖：附录 A 的全部宏、带逗号的结果类型、变参的 `PEG_RECOVER`
   都在两种预处理器下验证过；库内其余宏保持同等简单。
9. **clang-format 与 `PEG_GRAMMAR`（已关闭，第 4 阶段）。** 第 3 阶段发现：宏把 `struct`
   藏起来时，clang-format 把 `PEG_GRAMMAR(G, T)` 后面的 `{ ... }` 当成普通复合语句，把里面的
   `RULE(name) { return body; };` 当成类外的函数定义，按"函数体换行"排成四行；
   `.clang-format` 的 `TypenameMacros`、`StatementMacros`、`AttributeMacros` 都试过，无效。
   两个候选里选了 (b)：语法头写成 `struct PEG_GRAMMAR(G, T)`，`struct` 可见时规则行保持
   一行（类内的短函数合并为一行），IDE 和别的工具也因此知道这是一个类。宏定义本身那一行
   还会被拆开——clang-format 把 `Name:` 当成访问说明符——所以宏定义包在
   `// clang-format off` / `on` 里。长过 100 列的规则行照常换行。
10. **`NodeType = void` 的语法用不了 `parse_ast`**（没有 `std::optional<void>`）。只看结构
    用 `parse` / `parse_tree`；要值就给语法一个类型。
11. **语法不能是函数里的局部类**（3.2）。
12. **自定义容器只能当不透明的带值叶子。** 协议对叶子开放（`is_peg`、`result_type`、
    `produces_node`、`parse`，带值时加静态 `fold`），对容器不开放：bind 和 fold 只认库自己的
    `seq` / `alt` / 一元容器（它们提供 `map_children`），库不会走进别的类型的子项。
13. **头文件里非模板函数的参数和局部变量带尾下划线（已关闭）。** MSVC `/W4` 下，用户在**全局**作用域
    有同名对象时，C4459（声明遮蔽全局声明）从头文件里报出来，`/WX` 下是错误。实测的规则
    （MSVC 19.51，两种预处理器；把头文件里每个小写标识符都声明成全局对象，再编全部 20 个
    测试单元）：**只有非模板函数**里的参数和局部变量会报，函数内的 static 也算；模板里的
    （`ctx`、`node`、`sp`……）实例化多少都不报。此前写的“参数名 `ctx`、`node`、`sp`”和
    “局部变量不受影响”都不对。会报的共 74 处，在 `sourcemap.h`、`diagnostic.h`、
    `grammar.h`、`context.h`、`leaves.h`，连同所在函数的其余参数和局部变量一起改成了
    `name_`（约定的注释在 `context.h` 的规则名注册表处）；成员是 `m_` 前缀，不会混。同样的
    复现方法现在一处都不报。以后在头文件里写非模板函数要守这条约定，没有工具把关。
    同一类问题出现在语法类自己身上：**`ACT` 的参数、`ACT` 和 `RULE` 体里的局部变量**不能与规则重名（MSVC C4458：声明
    隐藏了类成员；GCC 和 Clang 不报）。yueshi 里把 `chunk` 改成了 `Chunk node;`，参数
    `args` 改成了 `arglist`。
14. **MSVC C3779：成员函数模板调用一个返回 `auto` 的辅助函数，后者再调用一个。**
    "a function that returns 'auto' cannot be used before it is defined"。纯 C++ 就能复现
    （与 peglib 无关，MSVC 14.51，两种预处理器都报；GCC 15 和 Clang 接受），一层调用没事。
    规则体是模板（`body<G>()`），所以语法里给规则体用的辅助函数撞得上：**无参的辅助函数写成
    `static constexpr auto name = 表达式;`（成员对象），要接收 Context 的写成函数模板**。
    yueshi 的词法器语法里 `newline` 就是这么改的。
15. **深嵌套占 C++ 栈。** 递归下降：规则引用是一次 C++ 调用，输入嵌套多少层，栈上就有多少
    串帧（`value` → `array` → `value_list` → `value`）。每层多大取决于编译器内联了什么，是
    **二进制**的属性：GCC `-O2` 约 1.8 KB，`-O0` 3.2 KB，MSVC Release 3.3 KB，MSVC Debug
    8.4 KB，AddressSanitizer 下 13 KB。所以 8 MB 的栈在 GCC `-O2` 下约到 4750 层，MSVC
    Release 约 2500 层，ASan 下 600 层；MSVC 链接器默认的 1 MB 只有 350 层（未优化的 MSVC
    构建 175 层）。超过就是崩溃，不是诊断。现有的办法是加大栈、平的输入用重复而不是右递归
    （TODO.md 第 3 条）；堆上的帧是另一个引擎，不做。一个语法能读的深度计数器在 TODO.md 的
    "Ideas" 里。数字和量法（`peglib_bench --depth`）在 `test/perf/BASELINE.md`。
16. **`lexeme()` 覆盖到的规则有两份解析代码。** 跳过模式进了类型（4.4）：一条规则在 `lexeme()`
    里被引用、又在别处被引用时，是两个实体，规则体各绑定一份。不用 `lexeme()` 的语法不受
    影响。代价的上界是两倍，用生成的互相引用的压力语法量过（每条规则体都有序列、选择、
    重复、可选和谓词，入口是 `lexeme(r0) >> eof`，即全部规则都在两种模式下）：60 条规则时
    MSVC 1.75 倍、GCC 1.72 倍，150 条时 GCC 1.9–2.1 倍、MSVC 1.6 倍（带 `/bigobj`）；同一
    语法不带 `lexeme()` 时 0.99。仓库里的语法在 0.92–1.03 之间（少数编得更快；yueshi 不用
    `lexeme()`）。
    运行时间没有系统性变化：五个工作负载在两种编译器上都在 0.96–1.06 之间，符号随函数对齐
    改变。**MSVC 上先到的上限是目标文件的节数**（C1128，不带 `/bigobj` 时 32767 节）：这种
    压力语法在 60–150 条规则之间撞线（跳过模式还是 Context 开关时是 150–200 条）；加了
    `/bigobj` 到 300 条两种设计都能编，没有出现 C1202。真实的翻译单元离线还远：`action_test`
    66%，yueshi 的语法分析器单元 70%，`lua_test` 54%。
17. **`memo_limit` 拿时间换内存。** floor 是精确判据，也就判不了它证明不了的：嵌套容器的语法里
    外层的选择或可选在整个容器期间一直开着，每一项都还可达，memo 随输入增长（JSON 就是这样，
    cut 挪到 `[` 后面也一样）。`memo_limit(n)` 从最低的位置丢到上限的一半，这可能丢错：外层
    交替真回溯到那里时，规则重新解析一遍，识别结果和结束位置不变。回溯得比上限还远的语法
    不再有线性时间保证。无 LR 的报告由摘要回放保持；复杂相互 LR 环不承诺不同容量下报告逐项
    相同（第 2 节）。活动规则条目和最低头部起点之后的条目不丢，因此条数可暂时超过上限。
    期望集合和自定义文本在同一清扫路径回收，不随被逐出的历史无界积累。默认不设上限。
18. **skipper 只跑规则体**（3.6、4.4）。此前每个接缝上它都是一次完整的规则应用：20 万条语句的
    输入，加一个只有空白的 skipper，占用从 79 MB 变成 561 MB，解析连同释放从 0.25 s 变成
    2.1 s。现在有无 skipper 占用相同（12.7 MB，由 I9 决定），带 skipper 的解析连同释放是
    0.2 s；2.1 MB 的 JSON 上，带 skipper 的语法原来和手写 `ws` 规则的语法一样慢（2.3 s 对
    2.6 s），现在是 0.9 s，占用 242 MB（原来 566 MB）。要知道的两点：`node_count()` 不再计 skipper 的
    匹配；左递归的 skipper 规则不支持——再入靠规则自己的 memo 项识别，它现在没有这一项，写出来
    会终止但只吃掉一步。
19. **memo 的节点池保持它的峰值**（4.4）。池里的块只在 Context 析构时归还，所以解析期间的
    内存是 memo 峰值的，不是当前 memo 的；memo 有界时它也有界（清扫让 memo 不超过活跃位置
    的两倍加 64，池不超过那次的峰值）。块装得下一个位置节点：libstdc++ 里是 80 字节，
    MSVC 里 88（Debug 构建里 MSVC 的节点因迭代器调试更大，块是 104）；位置节点本身是
    72 和 88，在堆上连分配器的开销占 80 和 96，所以每个位置的内存没有变多。放不进块的
    分配照旧走堆。池由 Context 和每份分配器副本共同持有：Context 被移动之后
    （`from_file`），被移走的那一个还留着一张带着分配器的表，MSVC 的 Debug 构建里表里
    还有一个哨兵节点，析构时要把块还给池，池得活得比每一张从它那里拿过块的表久。
20. **诊断存储随 memo 付费，不再有失败后的第二次求值。** full 每个 memo 项多一个 16 字节摘要；
    内建期望项是紧凑 POD，集合只在出现新 `(base, item)` 扩展时分配。memo 命中只合并位置与
    集合句柄；根摘要进入公开报告时才格式化为字符串。内建项跨位置复用，集合数与输入长度无关；
    回收针对位置相关的自定义文本及其扩展集合。回收与 memo 清扫联动，活集合之外允许少量摊销垃圾，
    `expectation_set_count()` 用于观察和测试这个上界。
    single 删除集合扩展与并集，但摘要直接保存 24 字节的 `Expectation`。MSVC x64 下 full → single 的
    `FailureSummary` 为 16 → 32 字节、`RuleState` 为 48 → 64、`LRFrame` 为 80 → 112，而
    `Context<char>` 为 536 → 464（消费式 fold 的可变输入指针与状态使两种策略各增加 16 字节）。
    通用整套默认负载的进程峰值因此仍需实测，不能拿 Context 变小
    推断总内存变小。两种策略都保留 memo/quiet/LR 摘要，成功解析的 `take_error()` 仍返回探索摘要。
21. **LR 的保守跨入口失效是有意的成本。** 同一公开解析内继续按轮次清理同位置依赖；发生过
    LR 后，下一公开入口清整张旧表，避免相互环的入口历史污染识别答案。无 LR 语法不受影响。
    复杂环的诊断只保证固定入口可重复，不拿局部摘要回放冒充任意进入顺序下的联合不动点。
    `BASELINE.md` 的 `LR reused entry` 固定这个成本：50 个操作数、1500 次相同入口约 19.8 ms，
    普通 memo 命中约 0.03 ms；另一组独立复核的 1500 次重叠入口为 84 ms（`main`）对 452 ms
    （本设计），词法 commit 那一版（`90709e6`）为 104 ms。这是用重复入口的吞吐换固定点语义，不是无 LR 负载的回退。
22. **恢复诊断没有撤销日志。** 成功入口遍历最终树，按位置生成诊断；void 路径的仅诊断节点在
    有恢复时才增加，fold 跳过它们。旧的 `recoveries()` 分支、undo 标记和 memo 命中补报均删除。
23. **分页输入的每个元素多一次虚调用。** `FileSource` 的元素经 `InputSourceBase::at()` 读，
    连续输入走的是缓存的裸指针（`m_fast_data`）。单看读取，贵 4–6 倍（MSVC Release 0.45 ns 对
    2.0–2.5 ns；GCC 0.25–0.45 ns 对 1.4–1.7 ns），放进解析里只占一小部分：在每条语句一个 cut 的
    20 万条语句的输入上，分页比连续慢 5–8%（MSVC）、6–13%（GCC）。review 里记的"GCC 上慢 3 倍"是量错了：
    输入文件当时放在 WSL 的 Windows 盘挂载上，每缺一页就是一次很贵的 `fseek`+`fread`；同一个
    二进制读 Linux 文件系统上的文件，就只有上面那几个百分点。慢的文件系统上缺页才是大头
    （`/mnt/c` 上 4 KB 页慢 3–4 倍，64 KB 页 1.4 倍），页大小按文件系统选，README 写了。
    让 Context 缓存当前页能拿回的至多是那 5–13%，却要动每种输入都走的 `current()` / `at()`，
    还要处理页失效，没有做。
24. **元素访问不复制 Token，消费必须显式选择。** `Context::current()` / `at()` 与 InputSourceBase::at()
    返回 `const value_type&`；连续输入直接引用原 range，分页输入引用当前页。按值声明的调用方仍复制，
    只读谓词和动作可直接使用引用。`fold_at()` 在普通 fold 中复制，在两个 consuming 入口中从可变连续
    输入移动；识别阶段从不消费。引用不能越过输入所有者的生命周期；分页引用还会受页切换与
    `release_before` 失效约束，需要长期保留时显式复制。

---

## 6. 仓库布局与 yueshi 的合并

```
include/
  peglib.h              完整伞头文件：core + capture + file
  peglib/
    core.h              tree 执行器、文法接口与内存输入的轻量入口
    diagnostic.h        ExpectedItem、Diagnostic、ParseError、RecoverSpec
    diagnostic_format.h Diagnostic 的 SourceMap 格式化，按需包含
    input_core.h        Span、InputSourceBase、SpanSource
    input.h             兼容输入入口，包含文件输入与适配
    file.h              FileSource 的 Context/SourceMap 适配与 from_file
    file_source.h       分页 FileSource 与 InputSourceBase 适配
    sourcemap.h         字节偏移 ↔ (行, 列)
    context.h           引擎内核：memo、LR、cut、arena、诊断状态、UserData；RuleEntity
    leaves.h            叶子与运算数协议（PegExpr）
    expr.h              表达式类型、子表达式的存储（child_list）、result_type、produces_node、运算符、规则绑定
    capture.h           实验的可回滚 capture 识别与 parse_ast_capture 入口定义（4.3）
    capture_fold.h      稀疏语义事件的游标 fold
    fold.h              TreeNode / CaptureView 共用的静态 fold
    grammar.h           RULE / ACT / PEG_* 宏、叶子注入与入口声明；capture 入口定义在 capture.h
test/
  *_test.cpp            库测试，一个可执行文件 peglib_test；support.hpp
  json_test.cpp         例子：JSON（带 skipper 的 DOM），自己的可执行文件
  lua_test.cpp          例子：Lua 词法器和一小块语法，自己的可执行文件
  compile_fail/         "必须编译失败"的用例（8.3），每个文件一个 ctest 测试
  tidy_check.cpp        给 clang-tidy 的翻译单元，不是测试
  perf/                 bench.cpp、BASELINE.md、compile_time.cmake，不是测试
third_party/            doctest
yueshi/                 词法器、语法、AST、求值器、CLI、它自己的测试
docs/DESIGN.md          本文
```

- 第 5 阶段末尾（2026-12-04）删除了 v1：`include/peglib/` 里 15 个头文件、`include/peglib.h`、
  `test/` 下 v1 的 27 个测试文件。`include/peglib/v2/*` 上移到 `include/peglib/`，伞头文件回到
  `include/peglib.h`（`#include "peglib.h"` 与 v1 相同），`test/v2/*` 并进 `test/`：一个
  `peglib_test`、一个 `peglib_tidy_check`，目标名里的 `_v2` 去掉。命名空间始终是 `peg`。
- 共存期（第 3、4 阶段）v2 放在 `include/peglib/v2/`，原因是 Windows 的文件系统不分大小写：
  v1 的 `Context.h`、`Grammar.h` 和 v2 的 `context.h`、`grammar.h` 放在同一目录里会互相覆盖。
  上移前先删 v1，也是为了这个。
- yueshi 作为子目录并入，带自己的 CMake 目标，测试注册进同一个 ctest。它的两个语法是
  `yueshi/include/lua/lex_grammar.h` 和 `parser_grammar.h`（3.8）。
- 合并时 yueshi 的 `.gitmodules` 和 `include/peglib` 子模块指针删除，它链接顶层的
  `peglib` 目标；它的 CI 矩阵并入本仓库的 CI。
- `/utf-8`：peglib 自己的测试目标 PRIVATE。yueshi 只在 POSIX 系统上构建（见下面的合并记录），
  MSVC 下没有它的目标，这个问题对它不成立。
- 合并后 README 的 "Application-specific work lives in consumer projects" 一段改写。
- 头文件只含 ASCII，CI 的检查覆盖整个 `include/`（伞头文件在 `include/peglib/` 的上一级）；
  `clang-format` 检查覆盖 `include/` 和 `test/`。

合并记录（第 2 阶段）：

- yueshi 的 `main`（`2fb8b36`）作为一个提交进入 `yueshi/`，树与原提交逐字节相同，历史不保留。
- 顶层开关 `PEGLIB_BUILD_YUESHI`（默认 ON）：通过 `add_subdirectory`/FetchContent 使用 peglib 的
  项目把它和 `PEGLIB_BUILD_TESTS` 关掉，就不会连带编译 yueshi 的程序和测试。（2026-12-12 起这两个
  开关对添加本仓库的项目默认 OFF，它们链接 `peglib::peglib`，见 CHANGELOG。）
- sanitizer 只剩 `PEGLIB_ENABLE_SANITIZERS`：它是目录级的，`yueshi/` 在它之后加入，全部目标
  都被覆盖；yueshi 自己的 `YUESHI_ENABLE_SANITIZERS` 删除。
- yueshi 的 CI 文件删除，矩阵并入 `ci.yml`：GCC 15、Clang 22、MSVC v145 各跑 Debug 和
  Release（MSVC 下只有 peglib 的测试，见下）。Clang 17 起初也在矩阵里，2026-12-04 删掉：
  它拒绝语法基类里的 `lexeme(e)`，库不支持它。`quality.yml` 里只在 push 时跑的 sanitizer job
  （GCC 15 Debug + ASan/UBSan）挪到 `ci.yml`，对 PR 也生效，现在覆盖整棵树。tidy 和 coverage
  只构建 peglib；format-check 增加头文件 ASCII 检查，暂不覆盖 `yueshi/`。tidy job 用
  `CLANG_TIDY_EXE` 指名 `clang-tidy-22`：镜像自带不带版本号的 `clang-tidy`，是个旧版，不指名的话
  CMake 找到的是它（第 9 节）。失败的 job 会把最早的诊断作为注解附在运行上。
- **yueshi 需要 POSIX**（合并时才发现）：协程是 ucontext 换栈（`corolib.cpp`、`heap.cpp`），
  io 和 os 用 `unistd.h`、`sys/wait.h`，没有 Windows 移植。MSVC 下 `yueshi/CMakeLists.txt` 打印
  一条 STATUS 后 `return()`，不产生任何目标，CI 的 MSVC 作业因此只构建 peglib 的测试。yueshi
  原 CI 矩阵里的 MSVC 作业，自 2026-07-08 协程改用 ucontext 之后按代码推断不可能通过。
- 本地验证暴露了 yueshi 自身的 4 个旧 bug（都在求值器和 GC 里，与 peglib、与合并无关）：
  `pcall` 捕获异常后，失败闭包的调试帧留在栈上，其 upvalue 遮蔽调用方的同名局部变量；`ipairs`
  迭代器的有符号溢出；`RootGuard` 在协程 `yield` 两侧按 LIFO 弹出别人的登记项；
  `coroutine.wrap` 的线程存在全局表里，GC 看不见。都已修，细节在 CHANGELOG。yueshi 原 CI 的
  sanitizer 作业按代码推断也一直是红的。

---

## 7. 迁移对照表

v1 的 API 已经删除（第 6 节）。这张表留给还在用它写的代码：左边是它们现在的样子。

| v1 | v2 |
|---|---|
| `Grammar<> g; g["expr"] = body;` | `RULE(expr) { return body; };`（语法体内，任意顺序） |
| `g["r"]`（引用） | `r` |
| `g.terminal('a')` / `g.terminal('a','z')` / `g.terminal(pred)` | `'a'` / `rng('a','z')` / `pred(fn)` 或命名叶子 |
| `g.terminalSeq("if")` | `lit("if")` |
| `g.token('x')` | `tok('x')` |
| `g.cut()` / `g.lexeme(e)` / `g.matcher(fn)` / `g.empty()` | `cut` / `lexeme(e)` / `matcher(fn)` / `eps` |
| `auto h = (g["r"] = body); h.set_action(f);` | `RULE(r) { return body; };` + `ACT(r) = f;` |
| `g["r"].on_match(f)` | `ACT(r) = f;`，状态走 `ctx.user()`；产生值用类型化结果 |
| `g.set_skipper(g["ws"])` | `PEG_SKIPPER(ws);` |
| `g["r"].set_label("x")` / `.set_recovery(spec)` | `PEG_LABEL(r, "x");` / `PEG_RECOVER(r, spec);` |
| `g.set_start("expr")` | `PEG_START(expr);` |
| `g.parse(ctx)` / `g.parse("r", ctx)` | `G::parse(ctx)` / `G::parse(G::r, ctx)` |
| `g.parse_ast("r", ctx)` → `optional<NodeType>` | `G::parse_ast(G::r, ctx)` → `optional<该规则的结果类型>`；`G::parse_ast(ctx)` 从 start 开始 |
| `g.parse_tree("r", ctx)` / `g.parse_string(s)` | `G::parse_tree(G::r, ctx)` / `G::parse_string(G::r, s)` |
| `g.undefined_rules()` | 编译错误，不再需要 |
| `g.unreachable_rules()` | 不再有（3.2）；需要时用可选的列表宏 |
| `g.to_dot()` | `G::to_dot()`，画 start 可达的部分；`G::to_dot(G::r)` 从给定规则画 |
| `Grammar<Token, Ast>` + `Context<Token, Ast>` | `struct PEG_GRAMMAR(G, Ast)`；元素类型来自 Context |
| `from_file<char, 4>(path)` | 不变 |

---

## 8. 验收标准

1. **移植后的库测试全绿**：GCC 15、Clang 22、MSVC。Debug 和 Release 都跑。（原写 Clang 17/22；
   Clang 17 不支持，见下面的状态。）
2. **回归测试**：review 里复现的 6 个问题（fold 游标错位、recovery + fold、`0*e`、
   吞异常后 Context、`+e` 的 cut、别名改名），加上第 4.5 节的每一项（含移植中新发现的三项）。
3. **不变量测试**：
   - I1 的"必须编译失败"用例在 `test/compile_fail/`：引用拼错的规则名、重复的 `RULE`、没有
     start、`ACT` / `PEG_START` / `PEG_LABEL` 指向不存在的规则或写在 `RULE` 之前、被引用规则里的
     动作签名错误（不是 start 本身）、动作返回类型不对、无动作规则的类型不符、alternation 分支
     类型不同、带捕获的动作、恢复规格与 Context 的元素类型不相配（`recover_predicate` 的元素
     传不进去、`sync_set` 遇到没有 `.id` 的 token、`recover_eol` 用在 token 流上）、别的语法的
     规则句柄和 skipper、单个字符做规则体、带值的叶子没有 `fold`。每个文件是一个构建之外的
     OBJECT 目标，一个 ctest 测试去构建它并要求失败，而且要求输出里有文件首行 `// expect:`
     写的那段诊断——写错了也能失败，所以要的是**那样**失败。它们和测试用同一套编译选项。
     没有用 configure 时的 `try_compile`：每次 configure 都要编译十几个单元，而 `try_compile`
     在 script 模式下还得把生成器、编译器、平台一个个传进去（附录 C）。附录 A.4 是反例的清单。
   - I3 的"产生节点"契约对每种表达式类型各一条；I4 一条（别名不改写共享节点）；
     I5 两条（cut 失败后、动作抛异常后，各重用 Context 得到正确结果）。
   - I8 一条（`skipper_test.cpp`）：同一条规则在 `lexeme()` 里匹配过之后，它在 `lexeme()`
     外的匹配还是它自己的。同一文件里还有一条多规则的 skipper（体里有接缝、引用别的规则），
     它的接缝不调用它自己；一条 skipper 自己的匹配不建节点、不建 memo 项。
   - I9 四条（`invariant_test.cpp`）：重复把后面的 memo 丢掉（2 万条语句剩不到 200 项）；
     谓词解析过的在它后面直接命中；左递归规则在重复的每一轮里完整增长；外层交替还能回溯到
     已提交的 cut 之前时，那里的规则不重新解析。上限阀一条：floor 判不出死条目的嵌套语法在
     `memo_limit(64)` 下与不限时的树相同、条数不超过上限，左递归在上限 1 下运行的次数不变。
   - I10/I11：同一 Context 取走错误后的解析照前一次报告；先解析过的规则不遮住包含它的报告；
     quiet 后 loud 命中回放完整摘要；高回溯语法在不同 memo 上限下报告一致；失败入口 matcher
     只执行一次；matcher 抛出且之后所有分配失败时，展开路径不分配并保留原异常。
   - I12 七条（`recover_test.cpp`）：被放弃的分支里的恢复不报，留下来的那条分支报一条；失败的
     解析一条也不报；失败的迭代不报；恢复之后又失败的规则不报；谓词操作数里的不报、随后的
     memo 命中报一条；左递归的每个恢复只报一条；skipper 里的不报。另外两组各 300 个带恢复的
     随机语法（72,600 次解析）对改动前：解析结果相同，没有多报的诊断，少报的只有被撤销的；
     同一位置同一规则不报两遍，诊断按位置递增（改动前分别有 817 次和 1,286 次违反）。
   - I13 三组：显式 `commit` 的 Abort 在默认和各档 `memo_limit` 下结果一致；`attempt` 在可选和
     谓词中降级而不改变缓存的原始答案；左递归增长中的 Abort 覆盖旧 seed，最终恢复成功也使
     临时失败 seed 的依赖失效（`commit_test.cpp`、`invariant_test.cpp`）。无 commit、跨重复、
     可选、谓词、attempt 的五个编译反例各自按点名的诊断被拒绝。最低次数不足只产生普通 Fail，
     cut 之后才打开的选择、可选和星号仍按自己的作用域回溯。
   - I14：Fz732 形状的相互 LR 在同一 Context 多次换位置解析与全新 Context 一致；Fr299 形状的
     环在不同公开入口后报告与全新解析一致，不强制与 `memo_limit(0)` 相同。
   - I15：4096 个位置记录不同的自定义期望文本、`memo_limit(0)` 下实际越过集合回收阈值，峰值
     低于固定小上限且最后的文本仍正确；内建叶子的集合数不随输入位置增加。内建字符、范围、
     字面量、宽字符和 token 的报告保持原措辞。
   - I16：full 默认值和 CTAD 不变；single 的同位置首项、跨入口 memo、quiet 后 loud 命中、
     skipper、LR、cut、恢复、AST、动作异常、动态文本回收和 lazy 文本跳过各一条
     （`error_test.cpp` 的 `diag:` 用例）；capture 与 single 的组合也有 AST/失败报告对照。
   - token 流上的恢复与诊断六条（`recover_test.cpp`、`token_test.cpp`）：`sync_set` 在 token 流上
     按 `.id` 同步——坏语句之后的语句还在、列表在输入末尾不多报、截断的末条报一条；谓词按
     `const&`、泛型 `const auto&`、泛型按值、仿函数、函数指针五种写法过同一组输入；枚举元素
     按整数比较；泛型 lambda 和函数指针的规格转成 `RecoverSpec` 后规则拒绝；`tok_is` 带名字时
     报名字、不带时仍是 `<token>`；按值匹配的 token 有 `to_display` 钩子时报钩子的文字，没有时
     报 `<token>`。
   - 输入层五条（`context_test.cpp`、`file_source_test.cpp`）：`from_file` 的用户数据写成左值、
     `const` 左值、字面量，得到的是构造函数建的那个 Context 类型，左值被拷贝；页边界两侧九种
     大小的文件大小和内容都对，对照 `std::filesystem::file_size`；目录被拒绝；POSIX 上管道
     被拒绝；一个 2 GiB 多的文件（标成稀疏，新增的部分是空洞）在 2 GiB 之后写的一段读得出来，
     Windows 上也是。第一条在改动前的头文件上编不过，最后一条在改动前的头文件上 Windows 里
     崩溃（读到 2 GiB 之外时越界）；中间三条改动前后都过，是把行为固定下来的。另有一件没有
     用例：拷 `include/` 在 MSVC `/W4 /WX` 下不带 `_CRT_SECURE_NO_WARNINGS` 能编——peglib 的
     测试在 MSVC 下现在就是这样编的。
4. **yueshi 迁移完成**：它自己的测试全绿，CLI 能解析并求值 Lua 5.4 样例。
5. **性能**：`test/perf` 对比 `BASELINE.md`。任何超过 5% 的回退必须解释或消除。
6. **API 门槛**：公开 API 里没有 `std::string` 规则名；`Context` 的右值构造已删除。
7. **文档**：README 按 v2 重写；TODO.md 里指向已删除组件（GrammarCompiler、DynExpr、
   MetaGrammar、PEG_RULE 等 20 余处）的章节删除。
8. **头文件只含 ASCII**：CI 里加一条检查，不依赖 runner 的 locale。

**状态（2026-12-04，第 5 阶段结束）**，逐条：

1. 库测试：GCC 15.2 Release 和 Debug + ASan/UBSan，整棵树含 yueshi，各 48/48，零警告；
   MSVC 14.51 Release 和 Debug，各 21/21，零警告（本机的 Visual Studio 18 生成器和 Ninja
   各跑了一遍；yueshi 需要 POSIX，在 Windows 上不建）。传统预处理器下全部测试单元可编译。
   CI 上（2026-12-04，workflow 修正后）：GCC 15、Clang 22、MSVC v145 的 Debug 和 Release，
   以及 GCC 15 的 Debug + ASan/UBSan，全部通过。Clang 22 在本机也跑过前端（clang-tidy，
   严格开关）。Clang 17 不支持：它拒绝语法基类里的 `lexeme(e)`——类模板的实参靠带括号的
   聚合初始化推导（C++20）——已从矩阵里删掉。clang-tidy job 此前跑的不是装的那个二进制（第 9 节），
   已指名 `clang-tidy-22`：2026-12-05 推送后在 CI 上通过（Linux，libstdc++），本机的 clang-tidy 22.1.3
   （MSVC 的 STL）对头文件也干净。至此 CI 的十个 job 全部通过。
   2026-12-12 的补充（main `3e2ac8c`，单遍快照、子项目支持和 doctest_main 之后，都在本地）：
   GCC 15.2 经 CMake 4.2.3，Release 整棵树含 yueshi 59/59——25 个编译反例、peglib 的 4 个测试程序、
   3 个构建文件检查、yueshi 的 27 个；Debug + ASan/UBSan 下 peglib 的 4 个、yueshi 的 5 个测试程序
   和 3 个检查共 12/12，零报告。17 个语料程序带 `-g` 和 sanitizer 时放不进 WSL 的 3.9 GB `/tmp`，
   没有经 CMake 跑；同一天早些时候同一份头文件用 make 跑过整棵树，Release 和 Debug +
   ASan/UBSan 各 30/30，此后 `include/` 没有再改。MSVC 14.51 经 CMake（Visual Studio 18 生成器），
   Debug 和 Release 各 32/32；Debug 这次是直接跑 ctest 的，因为 `test/doctest_main.cpp` 让断言
   报告走 stderr 并终止。Clang 22 仍然只跑了前端。CI 上还没有跑过 2026-12-05 之后的提交。
2. 回归测试都在 `test/`：review 的六个问题和第 4.5 节的每一项随第 3、4 阶段移植；第 5 阶段
   在 4.5 里加的三项各有用例——左递归 + cut 的第二种形状、规则体只跑一次、回退越过已提交的
   cut 之后 memo 还在。
3. 当前单遍快照与 LR 契约加入后，`peglib_test` 215 个用例，`peglib_commit_test` 12 个，
   `peglib_json_test` 11 个，`peglib_lua_test` 10 个；`test/compile_fail/` 25 个反例。
   2026-12-12 本次修改在 Windows/MSVC 的 Debug 和 Release 各通过 29/29 个 ctest；原生
   clang-format 22 检查 `include/`、`test/` 全部通过，clang-tidy 22 检查头文件通过，修改过的测试和
   benchmark 也通过 Clang 22 前端的严格告警检查。2500 个随机语法的 431,000 次 Release 解析与
   词法 commit 那一版（`90709e6`，提交说明同日改写，改写前是 `71caab9`）对照，结果、结束位置和树
   零差异，Context 复用零不一致；只有 Fr299 的 107 行报告
   符合第 2 节已经声明的复杂环诊断边界。后续修改没有改动引擎语义。
   审查者用本提交采用的分配钩子验证了 GCC 15 Release 与 Debug + ASan/UBSan 全树各 30/30；
   这是独立复核结果，不是本机测试。本次接续修改没有运行 WSL，本机也没有 GCC/Clang 的真实构建。
   上面 2026-12-04 的工具链状态是历史基线，不代替本次修改后的验证记录。
   同日稍后 main（`3e2ac8c`）又加了三个构建文件检查，ctest 共 32 条；GCC 上对 main 的直接验证
   记在第 1 条的补充里。
   节点数在 benchmark 里量（`node_count()`），是 v1 的 1/6 到 1/3。
4. yueshi：27 个测试在 Debug + ASan/UBSan 下通过；与 v1 的逐字节比对见 3.8；`yueshi`
   解释器能解析并求值 Lua 样例。
5. 性能：五个负载在 GCC 和 MSVC 上都比 v1 快（每次解析的时间 GCC 少 32.5% 到 91.5%，
   MSVC 少 31.4% 到 84.9%），没有回退。编译时间和栈的数字在 `test/perf/BASELINE.md`。
   I9、裸 skipper 和节点池之后（2026-12-08）：五个负载对改动前头文件的中位数是 GCC 0.88–0.98、
   MSVC 0.75–0.94（按多种代码布局取中位数，单个构建的数字随代码摆放浮动 10–20%）；
   `BASELINE.md` 没有重新基线。
6. API 门槛：公开 API 里没有 `std::string` 规则名；`Context` 的右值构造已删除。
7. 文档：README 按 v2 重写（每个例子都编译并运行过），TODO.md 里指向已删除组件的章节已删。
8. ASCII：检查改成覆盖整个 `include/`。`include/` 的行覆盖 96.6%；CI 的 coverage job
   （gcovr，门槛 80%）在 2026-12-04 于 `main` 上通过了。

---

## 9. 阶段计划

| 阶段 | 内容 | 结束条件 |
|---|---|---|
| 1 | 设计冻结：本文定稿 | 已完成（2026-12-01） |
| 2 | yueshi 并入仓库（仍用 v1 API）；头文件注释改 ASCII、peglib 测试目标加 `/utf-8`、C4702 修复、CI 加 Debug 配置 | monorepo 在 CI 上全绿。状态（2026-12-02）：本地已通过 MSVC 14.51 Debug/Release（只有 peglib，yueshi 仅 POSIX）和 GCC 15.2 Debug + ASan/UBSan、Release（整棵树，各 31/31）；Clang 和 CI 本身待推送后确认 |
| 3 | 引擎内核移植到新接口后面，修第 4.5 节；移植引擎层测试（context、parser、LR、streaming、file_source、sourcemap、error、recover）。边界按"结构 / 值"划：表达式类型的 parse 侧、结构宏（`PEG_GRAMMAR`、`RULE`、`PEG_START`、`PEG_SKIPPER`、`PEG_LABEL`、`PEG_RECOVER`）和结构入口（`parse`、`parse_tree`、`parse_string`）都在这一阶段 | 这些测试在 v2 接口下全绿；v1 头文件仍在。已完成（2026-12-03）：`peglib_v2_test` 97 个用例，本地 MSVC 14.51 Debug/Release、GCC 15.2 Debug + ASan/UBSan、Release（整棵树各 32/32，MSVC 5/5），传统预处理器下全部 v2 测试单元可编译，clang-format 22 干净（这里原来还写着"clang-tidy 22 干净"，对头文件其实是空的：`.clang-tidy` 的头文件过滤在 Windows 上匹配不到路径，见第 9 节）。Clang 和 CI 本身：2026-12-04 推送后在 CI 上确认，Clang 22 通过；Clang 17 不支持（第 8 节） |
| 4 | 前端的值的一半：`ACT`、动作签名检查、按 tag 类型静态派发的 fold、`parse_ast`、`to_dot`、"必须编译失败"的用例（8.3）；移植 typed_action、alias_action、parse_tree、skipper、to_dot、matcher、token_char 和 json/lua 例子 | 全部库测试全绿。已完成（2026-12-03）：`peglib_v2_test` 169 个用例，json 11 个、lua 10 个，18 个"必须编译失败"的用例（每个都要求输出里有文件点名的那段诊断）；本地 MSVC 14.51 Debug/Release（整个解决方案，各 25/25，零警告）、GCC 15.2 Release 和 Debug + ASan/UBSan（整棵树，各 52/52，零警告）、传统预处理器下全部 20 个 v2 测试单元可编译、clang-format 22 干净（clang-tidy 同上，对头文件是空的）。Clang 22 只跑了前端（本机没有编译器，4.5）：严格开关下 20 个单元干净，18 个反例都按点名的诊断被拒绝。CI 的覆盖率门槛（`include/` 的行覆盖 ≥ 80%；本机没有 gcovr，用 `gcov -j` 逐行累加量的）：v2 头文件 96%，`include/` 合计 95%。Clang 和 CI 本身：2026-12-04 推送后在 CI 上确认，Clang 22 通过；Clang 17 不支持（第 8 节） |
| 5 | yueshi 迁移到 v2；benchmark 对比；README/TODO 重写；删除 v1 头文件 | 第 8 节全部满足。已完成（2026-12-04），逐条的状态在第 8 节末尾：GCC 15.2 Release 和 Debug + ASan/UBSan（整棵树含 yueshi，各 48/48）、MSVC 14.51 Release/Debug（各 21/21，Visual Studio 生成器和 Ninja 各一遍），零警告；传统预处理器、Clang 前端（19 个单元干净，18 个反例被拒绝）、clang-format、ASCII 检查都过（clang-tidy 当时同样是空的，2026-12-04 才真正对头文件跑了一遍，见第 9 节），`include/` 行覆盖 96.6%。五个负载在 GCC 上比 v1 快 32.5% 到 91.5%，MSVC 上 31.4% 到 84.9%。Clang 22 的真实构建和 CI 本身：2026-12-04 推送后在 CI 上确认；Clang 17 不支持（第 8 节） |

每一步在新分支上做，旧实现直到第 5 阶段末尾才删。（实际做法：第 3 阶段直接做在 `peg-neon` 上，
没有另开分支。）

第 3 阶段留给后面的事（第 4 阶段的处置）：

- 第 5 节第 9 条：`RULE` 行在 clang-format 下的排法——已定，`struct PEG_GRAMMAR(G, T)`。
- `recover_predicate` 元素类型不符的"必须编译失败"用例——已加（`test/compile_fail/`），
  顺手抓到那个 `static_assert` 是死的（4.5）。
- v1 头文件没有第 4.5 节的修复（包括左递归 + cut、输入末尾的恢复）——yueshi 随第 5 阶段迁到
  v2，不再带着它们。
- `test/v2/tidy_check.cpp` 和目标 `peglib_v2_tidy_check` 在 v1 删除时并回 `test/tidy_check.cpp`
  ——已做（第 6 节）。

第 4 阶段留给后面的事（第 5 阶段的处置）：

- yueshi 迁移时，整套语法和词法器放进同一个翻译单元编译一次，确认离 MSVC 的实例化上限还远
  （4.5）——已做：两个语法在一个单元里，MSVC `/W4 /WX /O2` 下几秒编过，两种预处理器都是
  （第 5 节第 4 条）。
- benchmark harness 记录编译时间（第 5 节第 4 条）——`test/perf/compile_time.cmake`，数字在
  `BASELINE.md`。
- 节点数的门槛（第 5 节第 1 条）在 benchmark 里量——量了：`Context::node_count()`，是 v1 的
  1/6 到 1/3。
- `test/compile_fail/` 的用例只在默认的预处理器下跑；传统预处理器下只验证正例。Clang 下
  只在本机用前端验证过（18 个都被拒绝，输出里有各自点名的那段诊断），Clang 的 ctest 要等 CI。

第 5 阶段留给后面的事：

- CI 第一次跑是 2026-12-04（PR #1，随后并入 `main`）：`clang-format` 和 `coverage`（gcovr
  门槛）通过，其余 job 都败在 workflow 自己身上，不在代码上——Windows 上设了 `CC=cl` 却没有
  开发者环境（Configure 就失败），`cmake --build -j` 不带数字让 Linux 的每个 job 在 Build 里
  同时编所有单元、把内存吃光、被 runner 终止。已改：`-j` 带数字，Windows 用 VS 生成器，
  coverage 在 PR 上也跑。改后的那一轮：GCC 15（Debug、Release、Debug + ASan/UBSan）、
  Clang 22、MSVC v145 全部通过。Clang 17 编不过 `lexeme(e)`，不支持，从矩阵里删掉
  （第 8 节）。clang-tidy job 也败了，原因（2026-12-04 从注解里读到）有两层。一是它跑的不是
  装的 `clang-tidy-22`：CMake 按不带版本号的 `clang-tidy` 找，找到的是 runner 镜像自带的旧版
  （它把 `Context` 里已删除的右值构造报成遮蔽移动构造；LLVM 19 起这个检查不再报已删除的
  构造函数）；workflow 现在用 `CLANG_TIDY_EXE` 指名二进制。二是 clang-tidy 22 本身在头文件里
  有五处：两个 `lock_guard` 改成 `scoped_lock`；`skipper_of` 去掉 `noexcept`（它第一次调用时
  构造规则实体，构造函数可能抛）；`to_dot` 的遍历循环和 `elem_eq` 的比较是误报，带 `NOLINT`
  保留。这五处本机此前看不到：`.clang-tidy` 的 `HeaderFilterRegex` 是 `include/.*`，而 Windows
  上头文件路径的第一个分隔符是反斜杠（`include\peglib/grammar.h`），一条都匹配不上，所以上面
  第 3、4、5 阶段写的"clang-tidy 22 干净"对头文件是空的；现在是 `include[\\/].*`。改完推送
  （2026-12-05）：十个 job 全部通过，clang-tidy 22 在 Linux 上没有再报别的。还开着的：Clang 下的
  benchmark 数字没有量（本机没有 Clang 编译器）；`peglib_bench` 的 `--depth` 在 Clang 下的行为
  同样没有跑过。
- 第 5 节第 13 条的头文件参数名——已关闭：实测只有非模板函数里的声明会报 C4459，74 处
  改成了 `name_`。
- `test/lua_syntax` 和 `meta/peg.peg` 是更早的文本语法（GrammarCompiler）留下的数据，没有
  任何代码引用它们——已删（2026-12-04）。

---

## 附录 A：已验证的宏

来自原型 `sketch9`（MSVC 14.51 两套预处理器、GCC 15.2）。`PEG_GRAMMAR`、`RULE`、`PEG_START`、
`PEG_SKIPPER`、`PEG_LABEL`、`PEG_RECOVER` 已在第 3 阶段进头文件（`include/peglib/grammar.h`），
`ACT` 在第 4 阶段，下面的清单就是头文件里的原文；相对原型改了五处（4.5：`label()` 返回引用，
`PEG_RECOVER` 保留精确类型；第 5 节第 9 条：`PEG_GRAMMAR` 不再带 `struct`；4.5 的最后两行：
宏不以 `;` 结尾、生成的成员带 `[[maybe_unused]]`），并且带着解析重新在 MSVC 14.51 的两套
预处理器、GCC 15.2 和 Clang 22 的前端上验证过。

### A.1 基础工具

```cpp
#define PEG_EXPAND(x) x
#define PEG_STR_(...) #__VA_ARGS__
#define PEG_STR(...) PEG_STR_(__VA_ARGS__)
#define PEG_CAT_(a, b) a##b
#define PEG_CAT(a, b) PEG_CAT_(a, b)
#define PEG_HEAD_I(x, ...) x
#define PEG_HEAD(...) PEG_EXPAND(PEG_HEAD_I(__VA_ARGS__))
#define PEG_TAIL_I(x, ...) __VA_ARGS__
#define PEG_TAIL(...) PEG_EXPAND(PEG_TAIL_I(__VA_ARGS__))
```

`PEG_STR`、`PEG_CAT` 是两层：外层先把参数里的宏展开完，内层再字符串化或粘贴。
`PEG_HEAD` 取第一个实参（规则名），`PEG_TAIL` 取其余的（可选的结果类型）；它们不数个数，
所以 `std::map<int, int>` 里的逗号无所谓。

### A.2 RULE

```cpp
#define RULE(...)                                                                                  \
    struct PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)                                                    \
    {                                                                                              \
        using declared = typename ::peg::decl<PEG_TAIL(__VA_ARGS__)>::type;                        \
        [[maybe_unused]] static constexpr ::std::string_view name =                                \
            PEG_STR(PEG_HEAD(__VA_ARGS__));                                                        \
        template<class G>                                                                          \
        static constexpr auto body()                                                               \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)();                                     \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_action()                                                         \
        {                                                                                          \
            if constexpr (requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _act); }) {                 \
                using M = decltype(G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _act));                       \
                return !::peg::detail::is_rule_handle_v<M>;                                        \
            } else {                                                                               \
                return false;                                                                      \
            }                                                                                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_label()                                                          \
        {                                                                                          \
            if constexpr (requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label); }) {               \
                using M = decltype(G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label));                     \
                return !::peg::detail::is_rule_handle_v<M>;                                        \
            } else {                                                                               \
                return false;                                                                      \
            }                                                                                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_recover()                                                        \
        {                                                                                          \
            if constexpr (requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _recover); }) {             \
                using M = decltype(G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _recover));                   \
                return !::peg::detail::is_rule_handle_v<M>;                                        \
            } else {                                                                               \
                return false;                                                                      \
            }                                                                                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr auto action()                                                             \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _act);                                        \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr const auto& label()                                                       \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label);                                      \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr const auto& recover()                                                     \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _recover);                                    \
        }                                                                                          \
    };                                                                                             \
    [[maybe_unused]] static constexpr ::peg::rule_ref<PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)>        \
        PEG_HEAD(__VA_ARGS__){};                                                                   \
    static constexpr auto PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)()
```

宏展开到函数头为止，用户接着写的 `{ return ...; }` 是这个函数的体，最后的 `;` 是类里的
一个空声明。`RULE(sum, std::vector<Expr>) { return number >> number; };` 展开成：

```cpp
struct sum_tag {
    using declared = typename ::peg::decl<std::vector<Expr>>::type;
    [[maybe_unused]] static constexpr std::string_view name = "sum";
    template <class G> static constexpr auto body() { return G::sum_body(); }
    // has_action / action / has_label / label / has_recover / recover
};
[[maybe_unused]] static constexpr ::peg::rule_ref<sum_tag> sum{};
static constexpr auto sum_body() { return number >> number; };
```

三样东西各管一件事：

- **`sum_tag`** 是规则的编译期身份，库靠它查名字、结果类型和各个槽。成员都带模板参数 `G`，
  查找推迟到语法类完整之后。
- **句柄 `sum`** 的类型是固定的 `rule_ref<sum_tag>`，和规则体无关，所以左递归不会在类型
  层面成环。
- **`sum_body()`** 是普通的成员函数，不是模板。它的函数体在类完整时才做名字查找，所以能
  引用任何一行声明的规则。

宏依赖的库内定义只有三样：`decl<T>`（`decl<void>::type` 是 `void`，表示用语法默认的
结果类型；`decl<T>::type` 是 `T`）、`rule_ref<Tag>`（`template <class Tag> struct rule_ref
{ using tag = Tag; };`）、`fixed_string<N>`（constexpr 定长字符串，用于标签）。

### A.3 语法头与附加行

```cpp
// clang-format off
#define PEG_GRAMMAR(...) PEG_HEAD(__VA_ARGS__) : ::peg::grammar<PEG_HEAD(__VA_ARGS__), PEG_TAIL(__VA_ARGS__)>
// clang-format on

// The per-rule extra lines name their rule, so they come after its RULE line.
// None of them ends in a semicolon: the one the user writes terminates the
// declaration. (A second one would be an empty declaration inside the class,
// which Clang's -Wextra reports, as -Wextra-semi.)
#define PEG_IS_RULE(name)                                                                          \
    std::is_same_v<std::remove_cv_t<decltype(name)>, ::peg::rule_ref<PEG_CAT(name, _tag)>>

// ACT(name) = lambda;
//
// The action turns the rule's body value into the rule's result:
//   [](auto& ctx, peg::Span, /* the body's results, positionally */) -> Result
// It runs once per match in the final tree (parse_ast), never for a
// backtracked match. The Context and Span parameters may be omitted; a body
// with a void result gives no argument after the Span. The signature is
// checked where the rule is used. A lambda at class scope has nothing to
// capture, and one that captures is rejected by the compiler; state that an
// action needs lives in ctx.user().
#define ACT(name)                                                                                  \
    static_assert(PEG_IS_RULE(name), "peglib: ACT(name): no RULE(name) before this line");         \
    [[maybe_unused]] static constexpr auto PEG_CAT(name, _act)

#define PEG_START(name)                                                                            \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_START(name): no RULE(name) before this line");   \
    [[maybe_unused]] static constexpr ::std::type_identity_t<decltype(name)> _peg_start {}
#define PEG_SKIPPER(name)                                                                          \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_SKIPPER(name): no RULE(name) before this line"); \
    [[maybe_unused]] static constexpr ::std::type_identity_t<decltype(name)> _peg_skipper {}
#define PEG_LABEL(name, text)                                                                      \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_LABEL(name, ...): no RULE(name) before this line");                 \
    [[maybe_unused]] static constexpr ::peg::fixed_string PEG_CAT(name, _label)                    \
    {                                                                                              \
        text                                                                                       \
    }
// Variadic: the spec is an arbitrary expression; braces do not shield commas.
// The member keeps the spec's exact type (not just RecoverSpec): where a rule
// meets the Context, the spec is checked against the Context's element type,
// and a predicate's call is bound to it.
#define PEG_RECOVER(name, ...)                                                                     \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_RECOVER(name, ...): no RULE(name) before this line");               \
    [[maybe_unused]] static inline const auto PEG_CAT(name, _recover) = (__VA_ARGS__)
```

语法头：`struct` 由用户写，`PEG_GRAMMAR(Name, NodeType)` 展开成基类子句。宏定义那一行包在
`// clang-format off` / `on` 里（第 5 节第 9 条）。

五个附加行都一样：先确认这个名字确实是一条规则（它的类型是 `rule_ref<name_tag>`），
再声明对应的槽。`ACT(name) = lambda;` 展开到 `=` 之前，用户的 lambda 就是初始化器。
`PEG_LABEL` 里的 `fixed_string{text}` 靠实参推导得到长度。`PEG_RECOVER` 必须是变参：
`RecoverSpec{';', '}'}` 的花括号挡不住逗号。
成员的类型是 `const auto`，保留规格的精确类型（4.5）。

两点是给 Clang 的（4.5）：

- **没有哪个宏以 `;` 结尾。** 用户写的那一个 `;` 终止声明。
- **库生成的数据成员都带 `[[maybe_unused]]`**（A.2 的 `name` 和句柄也是）。语法有内部链接时，
  没被读到的 `static constexpr` 成员（例如只看结构不报诊断时的一个标签）Clang 会报成未使用。

### A.4 验证过的行为

正例（MSVC 14.51 Debug/Release 和 GCC 15.2 Debug/Release 都通过，`-Wall -Wextra -Wpedantic` 下
GCC 无与本设计相关的警告；Clang 22 的前端在 `-Wall -Wextra -Wpedantic -Werror` 下对全部测试
单元干净——4.5 的最后两行是它找出来的。CI 的 Clang 22 在 2026-12-04 通过，含 18 个反例；
Clang 17 不支持，已从矩阵里删掉）：

- 任意顺序、左递归、start 之后的左递归环；`RULE(name)` 与 `RULE(name, T)`（T 带逗号）；
  语法体内的 `ACT` / `PEG_START` / `PEG_SKIPPER` / `PEG_LABEL` / `PEG_RECOVER`；按句柄取得
  规则结果类型的入口（`parse_ast(G::r, ctx)` 的返回类型）；带值叶子（`'+'`、
  `tok_id(X)`，`tok_id` 是命名空间作用域的 constexpr 函数，规则体里直接非限定调用）；
  同类型不同值的叶子出现在同一个 alternation 里；用户侧辅助宏同时产出 `RULE` 和 `ACT`
  （`kind_fn` 以文本拼进动作体，动作仍然无捕获）。
- 第 4 阶段：`struct PEG_GRAMMAR(G, T)` 头下 `RULE` 行保持一行（clang-format 22）；语法是
  类模板（依赖基类，叶子写 `peg::`）；带值叶子自带 `fold`；64 分支的 alternation 和 40 个
  子项的序列；`ACT` 的参数按值或 `const T&`，`Context&` / `Span` 省略与不省略的三种形式。
- 被引用规则里的错误能被传递检查抓到（坏规则不是 start 本身）。

反例（各自编译失败，错误指向用户的那一行）。第 4 阶段起每一行都是 `test/compile_fail/`
里的一个测试（8.3）：

| 反例 | 结果 |
|---|---|
| 引用拼错的规则名 | 名字查找错误（GCC：did you mean） |
| 同一条规则写两遍 | `name_tag`、句柄、`name_body` 三处重定义 |
| 没有 `PEG_START` 的语法调用 `parse(ctx)` | `_peg_start` 不是成员 |
| `ACT` / `PEG_START` / `PEG_LABEL` 指向不存在的规则，或写在 `RULE` 之前 | 名字查找错误先发生：宏里的 `static_assert` 还没来得及说，`decltype(name)` 里的 `name` 就找不到 |
| 动作参数不匹配；动作返回类型不是规则类型 | 使用处的 `static_assert`（"the action must be callable"），实例化链带 `name_tag` |
| 无动作的规则，规则体类型与规则类型不同 | 使用处的 `static_assert`（"rule without ACT"） |
| 匿名分支类型不同的 alternation（`(b >> b) \| c`） | "alternation branches must share a result type" |
| 被引用规则里的动作签名错误 | 传递检查的 `static_assert` |
| 带捕获的动作 | 编译器直接拒绝（类作用域的 lambda 没有可捕获的外层函数） |
| `recover_predicate` 的元素传不进谓词（谓词写给 token，Context 是字符） | `rule_entity` 的 `static_assert`（"not callable as bool(const Element&)"） |
| `sync_set` 用在既非整数、枚举又没有 `.id` 的元素上；`recover_eol` 用在 token 流上 | `rule_entity` 的 `static_assert` |
| 别的语法的规则句柄（`G::parse(H::r, ctx)`、`PEG_SKIPPER(H::ws)`） | 硬错误：`H::r` 的 body 函数不是 `G` 的成员 |
| 单个字符做规则体（`RULE(x) { return 'x'; }`） | `rule_entity` 的 `static_assert`，错误信息指向 `ch` / `lit` |
| 带值的叶子没有静态 `fold`，却调用了 `parse_ast` | fold 的 `static_assert` |

原型里为了单独演示传递检查，用"取函数地址"的方式实例化检查链（互相递归的函数模板，
只实例化不执行）。引擎里不需要这条链：一条规则的 parse/fold 代码本身就会实例化它引用的
规则的代码。

---

## 附录 B：已确认的决定

2026-12-01 对照 yueshi 的实际用法（`parser_conv.h`、`lex_conv.h`、`lex.cpp`）逐条确认。

| # | 决定 | 依据 | 代价 |
|---|---|---|---|
| B1 | 取消 `on_match`；动作是语法体内的 `ACT(name) = lambda;`；词法器是 Token 类型的语法、一次解析整个输入；动作可以抛异常（I5） | 语法 67 条规则里 66 条已走 `set_action`，`on_match` 0 处；词法器的 5 处 `on_match` 全是 `[this]` 捕获写 `m_token_buf`，其中一处靠 `id == -1` 判断触发顺序；`parse_ast` 是 v1 唯一触发 `on_match` 的入口，所以只能逐 token 循环 | 词法器是重写；语法接近机械 |
| B2 | 规则结果类型默认 `NodeType`，可按规则声明，不做推断 | 语法 67 条全是 `AstNode`，零声明；词法器只有 `lexer` 要声明 | 带类型的 `RULE` 行略长 |
| B3 | 每条规则匹配都新建节点（I3、I4）；备有 alternation 优化（4.2） | 语法几乎每条规则都有动作，v1 本来就每次匹配建节点；多出的是 alternation 和透明规则的节点 | 节点数增加，靠 benchmark 把关 |
| B4 | 保持前缀重复运算符 | yueshi 现在写的就是 `*name_cont`、`-g["parlist"]`、`2 * xdigit` | 没有 PEG 文本的 `e*` 那么像 |
| B5 | 叶子是 constexpr 对象：数据可以按值携带，谓词和动作无捕获 | 词法器谓词本来就无捕获；语法的 4 个 token 辅助函数捕获运行期 id，约 99 处调用——改成返回带值叶子的 constexpr 函数后调用处文字不变 | 带 `std::string` 负载的 Token 不能按值匹配 |
| B6 | 头文件只用 ASCII；`/utf-8` 加在 peglib 自己的测试目标上，不走 INTERFACE | peglib 的 CI 有 MSVC 作业，头文件一直被 MSVC 编译；C4819 只在 peglib 测试目标（`/W4 /WX`）和 CJK 代码页的机器上才成为错误，根因是 9 个头文件里的非 ASCII 注释；INTERFACE `/utf-8` 会改变使用方字符串字面量的执行字符集 | 无 |

yueshi 不在 MSVC 下构建（它需要 POSIX，见第 6 节），`/utf-8` 对它不是问题。

---

## 附录 C：试过并放弃的做法

名字列表的唯一作用是提前声明句柄（`static constexpr` 成员初始化器看不到后面声明的成员）。
为了既不要列表、又保留 `RULE(name) = body;` 的写法，试过以下做法，都实测过：

| 做法 | 结果 |
|---|---|
| 逗号列表 + 按个数预生成的展开表 | 可用，但规则数有上限：MSVC 传统预处理器一个宏最多 127 个参数（129 个报 C1112），单层计数到 125 封顶；yueshi 最大的语法 67 条 |
| 逗号列表 + X-macro（`#define G_RULES(X) X(a) X(b) ...`） | 可用，不限数量，零技巧；代价是列表要写成 `#define`，名字包在 `X()` 里 |
| 逗号列表 + 递归展开（不数个数，靠结束标记停） | 不通：宏不能在自己的展开里再次展开自己，MSVC 两套预处理器和 GCC 15 上都只展开第一项 |
| 规则体写成默认成员初始化器 + 成员类型推导 | 不通：它在 C++ 里和成员函数体一样能看到后面的成员，但 MSVC 和 GCC 都禁止在非静态数据成员上做类模板实参推导，而规则体的类型只有写完规则体才知道 |
| 规则体写成成员函数体（本设计） | 可用：自洽、不需要推导成员类型、顺序任意、不限数量。代价是 `= body;` 变成 `{ return body; }` |

第 3、4 阶段里试过、没有采用的做法（各对应正文的一节）：

| 做法 | 结果 |
|---|---|
| 子表达式存在 `std::tuple` 里，`>>` / `\|` 用 `std::tuple_cat` 拼接（第 3 阶段的引擎内核） | MSVC 上 C1202：它的 tuple 构造函数按元素递归，每个翻译单元能承受的次数有上限，Lua 词法器的 32 分支运算符表加上一个普通语法就到顶了。换成不递归的 `child_list`（4.1、4.5） |
| 语法头 `PEG_GRAMMAR(G, T)` 把 `struct` 藏在宏里（原型） | clang-format 把每行规则排成四行。改成用户写 `struct`（第 5 节第 9 条） |
| 动作签名用函数指针转换检查（原型） | 拒掉 `const T&` 参数，v1 接受的写法不都能过。换成可调用性检查（3.5） |
| 反例用 configure 时的 `try_compile` / `check_cxx_source_compiles` 守住 | 没有实测就放弃：每次 configure 都要编译十几个单元，script 模式下的 `try_compile` 还要把生成器、编译器、平台一个个传进去。用的是构建树里的 OBJECT 目标（8.3），编译选项和测试完全一样 |
| 语法写在函数里（第 4 阶段写测试时试的） | 不通：`RULE` 声明静态成员和嵌套类，局部类里都不合法（3.2） |
