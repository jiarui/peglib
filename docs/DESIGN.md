# peglib 重设计方案（第 1 阶段：设计冻结）

状态：第 1 阶段（设计冻结）的产出，2026-12-01 定稿。附录 B 的六项决定对照 yueshi 的实际用法
逐条确认；书写面采用"没有名字列表"的方案（第 3 节，原型见附录 A）。本文只定义**做什么和为什么**，
不涉及实现进度。实现按第 9 节的阶段推进，每个阶段结束必须全绿，旧代码到最后一个阶段才删。

本文里的"已验证"指在 MSVC 14.51（`/Zc:preprocessor` 与默认传统预处理器各一遍）和 GCC 15.2 上
运行原型（见附录 A）。Clang 尚未运行，CI 有 Clang 17/22，从第 2 阶段起由 CI 覆盖。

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
| I3 | **一个表达式产生节点当且仅当它的结果类型非 void**；节点的 children 恰好是它产生的子节点，按顺序。parse 侧和 fold 侧读同一个常量 | 树的形状两份真相（review 的 #3、#4） |
| I4 | 节点发布到 memo 之后不可变。每条规则匹配都拥有自己的节点；alternation 在自己的节点上记录赢家 | 别名改写 memo 里的共享节点（#8）；`alt_winner` 盖在共享节点上 |
| I5 | Context 的每个栈（LR 帧、growing-head、cut）都用 ScopeGuard 展开；入口在异常离开前清空 memo——cut 的 `ParseError` 被吞掉并返回失败，其它异常（包括动作抛出的）清理后原样重抛。Context 可以重用 | 吞掉 ParseError 后 Context 损坏（#5）；动作抛异常后 Context 不可重用 |
| I6 | `0*e` 匹配空；`+e` 与 `e e*` 的 cut 语义一致；谓词内部的 cut 不泄漏到外层作用域 | #6、#7，以及 review 的谓词 cut 泄漏 |
| I7 | 编译期诊断带位置和规则名：拼错的名字由名字查找报错，类型检查的 `static_assert` 带 `name_tag` | 诊断只说"有规则引用了未定义的名字" |

---

## 3. 书写面

### 3.1 一个完整例子

```cpp
#include <peglib.h>

struct Expr { /* ... */ };

PEG_GRAMMAR(Calc, Expr)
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
PEG_GRAMMAR(Name, NodeType)       // 等价于 struct Name : peg::grammar<Name, NodeType>
{
    RULE(a) { return body; };
    ACT(a)  = lambda;
    RULE(b, T) { return body; };  // 声明结果类型
    PEG_START(a);
};
```

- `PEG_GRAMMAR` 只是 `struct Name : peg::grammar<Name, NodeType>` 的简写，直接写 struct 也行。
- **规则的书写顺序任意，规则数没有上限。** 每行 `RULE` 声明自己的句柄；规则体是成员函数体，
  C++ 规定成员函数体在类完整之后才做名字查找，所以前面的规则可以引用后面的规则，
  不需要任何列表或前置声明。为什么不是别的形式见附录 C。
- 同一条规则写两遍是重定义错误。
- **检查从 start 出发。** 使用语法时，start 规则以及沿引用可达的每条规则都被检查：规则体
  编译通过、动作签名与规则体匹配、透明规则的类型一致、alternation 各分支类型一致。
  不可达的规则在被引用之前不检查（4.3）。
- `ACT`、`PEG_START`、`PEG_LABEL`、`PEG_RECOVER` 按名字引用规则，写在对应 `RULE` 之后。
- 规则名的限制：不能是已有的宏名（`EOF`、`IN`、`OUT` 一类）；不能与库注入的叶子名重名
  （`digit`、`cut` 等，3.3）；不能以 `_tag`、`_body`、`_act`、`_label`、`_recover` 结尾
  （这些是生成名）。
- 语法类型与 CharT 无关：同一个 `Calc` 可以解析 `Context<char>` 和 `Context<char32_t>`，
  只有 `'+' >> term` 这类 char 叶子会约束元素类型。
- 语法外面的局部表达式照旧（`constexpr auto name_start = pred(is_name_start);`），
  规则体里直接用。
- 叶子（`digit`、`pred`、`rng`……）是基类 `peg::grammar` 注入的成员，规则体里靠非限定名找到。
  语法本身是类模板时（第 3 阶段测试里按分支顺序参数化的那个），基类是依赖基类，非限定名
  找不到它们，要写 `peg::pred(...)`、`peg::digit`。
- 格式化工具不认识 `PEG_GRAMMAR`：clang-format 把每行 `RULE` 排成四行，见第 5 节第 9 条。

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
| `cut` | 提交当前选择/重复作用域 | void |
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
- `ACT(name) = lambda;` 给规则挂动作，写在 `RULE` 的下一行。lambda 无捕获——类作用域的
  lambda 没有可捕获的外层函数，写了捕获编译器直接拒绝。参数按规则体的结果类型位置展开：
  `[](auto& ctx, peg::Span, /* 规则体的结果... */) -> 结果类型`。第一个参数写 `auto&`
  （推导为 Context 类型），它和 `peg::Span` 两个参数都可以省略。
- 没有动作的规则是透明的：规则体结果与规则结果类型相同则透传；规则体为 void 则返回默认
  构造的值；其余情况是编译错误。词法器靠后一条：`NodeType = Token` 时，空白和注释规则
  不需要动作（3.8）。
- 动作签名的检查在使用处进行：lambda 必须能转换为由规则体结果推导出的函数指针类型
  （这同时保证了无捕获）。
- 动作可以抛异常。异常原样离开 `parse_ast`；离开前入口清空 memo，Context 仍可重用（I5）。
- 入口用句柄指定规则（3.7）：`Calc::parse_ast(Calc::number, ctx)` 返回
  `std::optional<该规则的结果类型>`。没有名字列表，字符串无法对应到规则，所以入口不带字符串。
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
- 语义与 v1 相同：leading whitespace 在语法边界消费；`lexeme` 关闭内部跳过；cut 提交后的
  失败不恢复；恢复产生**标记节点**而不是空指针（I3），fold 遇到标记节点返回默认值、
  不调用动作。

### 3.7 入口与 Context

```cpp
peg::Context ctx{input};                 // CTAD；CharT 来自 input
peg::Context ctx{input, LexerState{}};   // 第三参数 UserData：动作通过 ctx.user() 访问
auto fctx = peg::from_file<char, 4096>(path);

Calc::parse(ctx);                        // bool，使用 PEG_START 声明的 start 规则
Calc::parse(Calc::factor, ctx);          // 从指定规则开始
Calc::parse_ast(Calc::factor, ctx);      // std::optional<该规则的结果类型>
Calc::parse_tree(Calc::factor, ctx);     // peg::TreeNode*，仅供内省
Calc::parse_string(Calc::factor, sv);    // 自行拷贝输入的便捷形式
```

- 规则用句柄指定（`Calc::factor` 的类型就是 `rule_ref<factor_tag>`）。句柄不存在是编译错误。
- cut 提交后的失败仍然抛 `peg::ParseError`，在入口被捕获并返回 `false` / `nullopt`；
  动作抛出的其它异常清理后重抛。之后 Context 都处于一致、可重用的状态（I5）。
- `ctx.take_error()` → `std::optional<Diagnostic>`；`ctx.diagnostics()` 是多诊断通道。
  与 v1 相同。
- `peg::Context{临时对象}` 仍然悬垂——**删除右值重载**，让它成为编译错误。

### 3.8 词法器：yueshi 的用法怎么迁

v1 的词法器（`test/lua_lex.cpp`）用带捕获的 lambda 注册 `on_match`，把匹配到的片段
塞进成员里的 `m_token_buf`。v2 里它变成一个结果类型为 `Token` 的语法：

```cpp
constexpr auto name_start = pred(is_name_start);     // 语法外面的局部表达式，照旧
constexpr auto name_cont  = pred(is_alnum_);

PEG_GRAMMAR(Lex, Token)
{
    RULE(lexer, std::vector<Token>) { return +token; };
    ACT(lexer) = [](auto&, peg::Span, std::vector<Token> v) -> std::vector<Token> {
        v.erase(std::remove_if(v.begin(), v.end(),
                               [](const Token& t) { return t.id == -1; }),
                v.end());
        return v;
    };
    RULE(token)          { return comment | ws | numeral | name | string_literal | ops | linebreak; };
    RULE(name)           { return name_start >> *name_cont >> cut; };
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
  `parse_ast` 触发。v2 里 memo 随输入增长，cut 驱逐沿用引擎现有机制，流式输入走同一条路径。
- **`NodeType = Token`**：`ws`、`comment`、`linebreak` 是 void 规则体且无动作，产出默认
  构造的 `Token{}`，id 是 −1，正是 yueshi 现有的"无 token"哨兵；`lexer` 的动作把它们滤掉。
- 规则引用的类型就是规则的类型，所以 `token` 的各分支不需要标注就一致。v1 里写在分支上的
  `(WS >> cut_)` 这类匿名序列必须升成规则，cut 挪进各条规则自己的规则体末尾。
- v1 的 `string_literal` 处理器靠 `m_token_buf.id == -1` 判断内层的 long bracket 是否已经
  产出；v2 把短字符串拆成带动作的 `string_short`，`string_literal` 透明。
- `m_token_buf` 随 `on_match` 一起消失；`m_escape_error` 等放到 `LexerState`（`ctx.user()`），
  转义越界从"记下来事后取"改成在动作里 `throw`。
- 关键字映射（`"if"` → `TK_IF`）是数据相关的，放在动作里。

### 3.9 诊断

- 运行期：furthest-failure 位置 + expected 集合 + `Diagnostic::format()`，与 v1 相同。
  规则名来自 `name_tag::name`，节点上不再有字符串拷贝。
- 编译期：
  - 引用拼错的规则名：名字查找错误，指向那一行（GCC 还会提示 did you mean）。
  - 同一条规则写两遍：重定义。
  - `ACT` 等指向不存在的规则：`static_assert`。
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
| 规则实体 | `detail::RuleEntity<Ctx>` | 每组 (语法, tag, Context) 一个函数局部 static |
| Context | memo / LR / cut / arena / 诊断 | 从 v1 移植 |
| 输入 | SpanSource / FileSource | 从 v1 移植，不改 |

- 规则的信息全部由 `name_tag` 提供，按类型静态派发，没有字符串键，没有运行期的名字表：
  `name`（字符串）、`declared`（声明的结果类型）、`body<G>()`（在常量表达式中调用
  `G::name_body()`，得到规则体对象）、`has_action<G>()` / `action<G>()` 等（用 `requires`
  探测对应成员是否存在）。

### 4.2 节点模型与"产生节点"契约（I3、I4）

```cpp
struct TreeNode {
    std::uint32_t tag;        // 规则编号：规则实体首次创建时顺序分配；组合子节点为一个保留值
    std::uint32_t flags;      // bit 0: recovered
    std::size_t start, end;
    std::vector<TreeNode*> children;
    std::size_t alt_winner;   // 仅 alternation 节点使用
};
```

- 每个表达式类型定义 `using result_type` 和
  `static constexpr bool produces_node = !std::is_void_v<result_type>`。
- **parse 侧**：顺序/重复只在子表达式的 `produces_node` 为真时把它的节点 push 进
  children；规则匹配总是新建自己的节点，children 是 `[body 节点]` 或空；alternation 在
  结果非 void 时新建节点，children 是 `[赢家]`，`alt_winner` 记在自己的节点上。
- **fold 侧**：游标按同一个 `produces_node` 前进。
- 规则引用的结果类型非 void，所以永远有节点——recovery 返回标记节点（`flags.recovered`），
  不会出现 v1 里"父序列少一个子节点"的情况。
- 两侧的一致性由单元测试守住：对每种表达式类型，解析一个样本输入，断言
  `(tree != nullptr) == produces_node<E>` 且 children 数量等于非 void 子表达式的数量。

**代价**：每条规则匹配多一个节点（v1 只在有动作的规则上包一层），每个 alternation
匹配多一个节点。节点本身从 72 字节降到 56 字节（没有 `std::string_view name`，没有
`producer` 指针，tag 和 flags 各 4 字节）。净效果由第 8 节的 benchmark 门槛来量，不预估。

**备用的优化**（只在 benchmark 超过门槛时启用）：alternation 的各分支是 tag 互不相同的
规则引用时，赢家可以由子节点的 tag 反推，不必为 alternation 新建节点。yueshi 的 `stat`、
`simple_exp`、`args`、`field` 都属于这种；匿名分支（`(a >> b) | c`）仍然需要节点。
启用它是对 I3 的一处例外，要同时改 I3 的表述和不变量测试。

### 4.3 fold 与检查的传递

- 全静态派发：`fold<G, Tag>(ctx, node)` 经 `Tag::action<G>()` 直接拿到动作对象
  （`static constexpr` 成员），经 `const Lambda*` 调用。没有 `std::function`，
  没有 `producer` 指针。
- **检查挂在代码的实例化上。** 一条规则的 parse/fold 代码调用它引用的规则的代码，
  所以从 start 出发可达的规则代码被递归实例化，其中的 `static_assert`（3.2 列出的四项检查）
  也随之执行。互相递归的规则在这里就是互相递归的函数模板，不需要单独的检查遍历，
  也不会在运行期执行任何遍历。
- 规则节点：children 为空 → 规则体结果为 void；否则从 `children[0]` 折叠规则体。
- 遇到 `recovered` 节点：返回结果类型的默认值，不调用动作。
- alternation：按 `alt_winner` 分支。

### 4.4 规则实体与 memo

- `template <class G, class Tag, class Ctx> const RuleEntity<Ctx>& rule_entity()`：
  函数局部 static，首次使用时用 `Tag::body<G>()` 的返回值构造 body holder 和 fold 指针。
- memo 仍按 `(位置 → RuleEntity*)` 两层 `unordered_map`，LR 栈仍按 `RuleEntity*`。
  **引擎的 memo/LR/cut 代码原样移植**，只是 `NonTerminal` 改名 `RuleEntity`、去掉
  `std::string` 成员、动作改为静态对象。
- body holder 是唯一的虚调用边界：
  `template <class E, class Ctx> struct Body final : IBody<Ctx>`，按值持有一个 `E`。

### 4.5 移植时修复的清单

每项对应 review 里复现过的问题，全部进回归测试。

| 问题 | 修法 |
|---|---|
| `0*e` 等于 `*e` | 计数上限检查移到循环顶部，条件改为 `max_rep >= 0` |
| `+e` 首轮 cut 失败被吞 | cut 抛出检查移到 `loopCount < min_rep` 返回之前 |
| 谓词内的 cut 泄漏 | `predicate_parse_impl` 推入自己的 cut 帧 |
| 吞掉 ParseError 后 Context 损坏 | ScopeGuard 展开 LR/growing-head；入口在异常离开前清空 memo |
| `!!e`、`& &e` 编不过 | 删除这两个重载 |
| `offset_of(line, 0)` 下溢 | 返回 `npos` |
| `set_skipper` 不校验归属 | `PEG_SKIPPER` 的 `static_assert` 取代 |
| C4819（CJK 代码页） | 头文件注释只用 ASCII（根治）；`/utf-8` 加在 peglib 自己的测试目标上（PRIVATE），不走 INTERFACE。第 2 阶段已做，CI 检查头文件只含 ASCII |
| C4702 | `parseSeq`、`parseAlt` 末尾的 `return` 移入 `else`（Debug 构建两处都报，review 只记了前者）。第 2 阶段已做 |
| 测试遗留 `.tmp` 文件 | 复用 `TmpFile` RAII |

移植中新发现的，同样已修并有回归测试（`test/v2/invariant_test.cpp`，除最后两项）：

| 问题 | 修法 |
|---|---|
| 左递归规则体里的 cut 截断增长：`E = (E '+' cut n) \| n` 只吃掉 `"1+2+3+4"` 的前 3 个字符。cut 作用域关闭时 `remove_cut` 把头部规则自己的 memo 项也驱逐了，增长循环下一轮 `update_rule_state` 找不到项就停 | `evict_before` 保留正在求值的规则在该位置的 memo 项（`lr_in_progress`）；LR 帧的位置自栈底向栈顶不递减，所以 `m_lr_floor` 以下的桶整桶跳过，不多扫 |
| `PEG_LABEL` 的文字悬垂：`name_tag::label()` 按值返回 `fixed_string`，转成 `string_view` 后指向已销毁的临时量，诊断里是乱码 | `label()` 返回 `const auto&`（附录 A 已更正） |
| `recover_predicate` 的元素类型只在运行期检查（抛 `logic_error`），与"编译期检查"的目标不符 | `recover_predicate` 返回带 `element_type` 的 `RecoverPredicateSpec<E>`，`PEG_RECOVER` 保留规格的精确类型，规则实体里 `static_assert`。运行期检查只留给被显式转成 `RecoverSpec` 的规格 |

### 4.6 移植时确认的语义

引擎按第 4.4 节原样移植，下面几条是 v1 就有的行为，测试把它们固定了下来。写语法时要知道：

- **无界重复里的 cut 是提交。** `*e`、`+e` 的某一轮在 cut 之后失败，就是提交失败，整个解析
  失败，外层 alternation 不再试后面的分支；`*(cut >> x)` 也一样（第一轮同样算）。有界重复
  （`-e`、`n * e`）则停在已经匹配的轮数上。所以 cut 要放在**这一轮里不会再失败**的部分之后，
  例如 `+(x >> cut)`；写在可能正常失败的叶子之前（`+(cut >> x)`，或左递归的
  `(E cut '+' n) | n`）时，最后一轮必然失败，这是语法写错了，引擎不特殊处理。
- 谓词有自己的 cut 作用域：`&(cut >> x)`、`!(cut >> x)` 里的 cut 出不了谓词；但谓词内部
  alternation 的提交失败照样向外抛。
- 恢复后的匹配是带 `recovered` 标记的规则节点，节点名是**规则名**；`PEG_LABEL` 的文字只进诊断。
- 树归 Context 所有：Context 析构后节点指针全部失效（v1 也是如此，但 v1 的测试里有把树
  从局部 Context 里带出来的辅助函数，移植时全部改成让 Context 和树活在一起）。
- 字面量叶子（`'a'`、`rng`、`lit`、`digit`……）的结果是 void，所以序列里只有 `tok`、带值的
  叶子和规则引用产生节点。

---

## 5. 已知代价与风险

1. **节点数增加**（I3、I4）。由 benchmark 门槛把关；超了先做 4.2 的 alternation 优化。
2. **语法在宏的参与下构造**：`RULE`、`ACT`、`PEG_*` 是宏，用户只调用、不写预处理器代码。
   宏只用 `#`、`##`、`__VA_ARGS__`，没有计数、递归或 `__VA_OPT__`；规则体是普通 C++，
   工具链完整。规则名有 3.2 列出的三条限制。
3. **constexpr 对象约束**：叶子和动作不能持有捕获和运行期分配；数据（字符、整数、定长
   字符串）可以按值携带。带 `std::string` 负载的 Token 不能按值匹配，用带 id 的谓词叶子。
4. **编译时间**：每条规则一个嵌套类（成员都是按需实例化的模板）、一个句柄、一个函数。
   现有 benchmark harness 同时记录编译时间。
5. **规则行多一对 `{ return ...; }`**，相对早期原型的 `= body;`。换来的是没有名字列表、
   没有规则数上限、规则顺序任意（附录 C 解释了为什么 `= body;` 做不到这三点）。
6. **不可达的规则不被检查**，`unreachable_rules()` 和整图 `to_dot()` 做不了；`to_dot()`
   画从 start 出发可达的部分。需要时可以加一个可选的列表宏，只服务于内省，
   不影响书写面。
7. **yueshi 的迁移量**。语法接近机械：`[bstart, bend]` 捕获改成直接调用函数名，
   6 个恒等动作删掉，4 个 token 辅助函数改成返回带值叶子的 constexpr 函数（约 99 处
   调用的文字不变），`bin_left` 改成一个辅助宏。词法器是重写：8 条规则改成 Token 类型，
   5 个 `on_match` 改成 `ACT`，逐 token 的循环改成一次解析。
8. MSVC 传统预处理器的怪癖：附录 A 的全部宏、带逗号的结果类型、变参的 `PEG_RECOVER`
   都在两种预处理器下验证过；库内其余宏保持同等简单。
9. **clang-format 不认识 `PEG_GRAMMAR`（第 3 阶段发现）。** 它把 `PEG_GRAMMAR(G, T)` 后面的
   `{ ... }` 当成普通复合语句，把里面的 `RULE(name) { return body; };` 当成类外的函数定义，
   按"函数体换行"排成四行：

   ```cpp
       RULE(number)
       {
           return +digit;
       };
   ```

   同一行写在真正的 `struct G { ... };` 里会保持原样（类内的短函数合并为一行），所以问题
   只在于宏把 `struct` 藏起来了。`.clang-format` 的 `TypenameMacros`、`StatementMacros`、
   `AttributeMacros` 都试过，都无效。本仓库测试里的规则行按四行排（CI 的格式检查要求）。
   yueshi 迁移之前要定一个：(a) 接受四行，或在语法体外围 `// clang-format off`；
   (b) 语法头改成 `struct PEG_GRAMMAR(G, T)`——`struct` 可见时规则行保持一行（已验证），
   IDE 和别的工具也因此知道这是一个类。这是书写面的改动，要重新确认后再做。

---

## 6. 仓库布局与 yueshi 的合并

```
include/peglib/
  peglib.h              伞头文件
  expr.h                表达式类型、result_type、produces_node、运算符
  leaves.h              叶子
  grammar.h             RULE / ACT / PEG_GRAMMAR / PEG_START / PEG_SKIPPER / PEG_RECOVER / PEG_LABEL / 入口
  fold.h                静态 fold
  context.h             引擎内核：memo、LR、cut、arena、诊断状态、UserData
  input.h               SpanSource / FileSource / from_file
  diagnostic.h          ExpectedItem、Diagnostic、ParseError
  sourcemap.h
test/                   移植后的库测试、test/perf、test/repro（本次 review 的复现）
yueshi/                 合并后：词法器、语法、AST、求值器、CLI、它自己的测试
docs/DESIGN.md          本文
```

- yueshi 作为子目录并入，带自己的 CMake 目标，测试注册进同一个 ctest。
- 合并时 yueshi 的 `.gitmodules` 和 `include/peglib` 子模块指针删除，它链接顶层的
  `peglib` 目标；它的 CI 矩阵并入本仓库的 CI。
- 合并时它仍然用 v1 的 API 构建；v1 头文件保留到第 5 阶段末尾。
- `/utf-8`：peglib 自己的测试目标 PRIVATE。yueshi 只在 POSIX 系统上构建（见下面的合并记录），
  MSVC 下没有它的目标，这个问题对它不成立。
- 合并后 README 的 "Application-specific work lives in consumer projects" 一段改写。

共存期的布局（第 3、4 阶段）：v2 的头文件和测试各在自己的子目录里，v1 的原样保留。

```
include/peglib/
  （v1 的 15 个头文件，不变；v1 的伞头文件是上一级的 include/peglib.h）
  v2/                   第 5 阶段末尾上移，替换 v1；现在用 #include "peglib/v2/peglib.h"
    peglib.h            伞头文件
    diagnostic.h        ExpectedItem、Diagnostic、ParseError、RecoverSpec
    input.h             Span、InputSourceBase、SpanSource、FileSource、from_file
    sourcemap.h
    context.h           引擎内核：memo、LR、cut、arena、诊断状态、UserData；RuleEntity
    leaves.h            叶子与运算数协议（PegExpr）
    expr.h              表达式类型、result_type、produces_node、运算符、规则绑定
    grammar.h           RULE / PEG_* 宏、叶子的注入、parse / parse_tree / parse_string 入口
test/
  （v1 的测试，不变）
  v2/                   引擎层测试（可执行文件 peglib_v2_test）和 tidy_check.cpp
```

- **命名空间仍是 `peg`**，所以一个翻译单元不能同时包含 v1 和 v2 的头文件：两者的
  `Context`、`TreeNode` 等同名。v2 的测试和 tidy 各有自己的目标；yueshi 在第 5 阶段之前只包含 v1。
- **v2 放在子目录里**是因为 Windows 的文件系统不分大小写：v1 的 `Context.h`、`Grammar.h` 和
  v2 的 `context.h`、`grammar.h` 在同一目录里会互相覆盖。
- v2 头文件只含 ASCII，CI 的检查递归覆盖 `include/peglib`；`clang-format` 检查覆盖 `test/v2`。

合并记录（第 2 阶段）：

- yueshi 的 `main`（`2fb8b36`）作为一个提交进入 `yueshi/`，树与原提交逐字节相同，历史不保留。
- 顶层开关 `PEGLIB_BUILD_YUESHI`（默认 ON）：通过 `add_subdirectory`/FetchContent 使用 peglib 的
  项目把它和 `PEGLIB_BUILD_TESTS` 关掉，就不会连带编译 yueshi 的程序和测试。
- sanitizer 只剩 `PEGLIB_ENABLE_SANITIZERS`：它是目录级的，`yueshi/` 在它之后加入，全部目标
  都被覆盖；yueshi 自己的 `YUESHI_ENABLE_SANITIZERS` 删除。
- yueshi 的 CI 文件删除，矩阵并入 `ci.yml`：GCC 15、Clang 17、Clang 22、MSVC v145 各跑 Debug 和
  Release（MSVC 下只有 peglib 的测试，见下）。`quality.yml` 里只在 push 时跑的 sanitizer job
  （GCC 15 Debug + ASan/UBSan）挪到 `ci.yml`，对 PR 也生效，现在覆盖整棵树。tidy 和 coverage
  只构建 peglib；format-check 增加头文件 ASCII 检查，暂不覆盖 `yueshi/`。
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
| `g.parse_ast("r", ctx)` → `optional<NodeType>` | `G::parse_ast(G::r, ctx)` → `optional<该规则的结果类型>` |
| `g.parse_tree("r", ctx)` / `g.parse_string(s)` | `G::parse_tree(G::r, ctx)` / `G::parse_string(G::r, s)` |
| `g.undefined_rules()` | 编译错误，不再需要 |
| `g.unreachable_rules()` | 不再有（3.2）；需要时用可选的列表宏 |
| `g.to_dot()` | `G::to_dot()`，画 start 可达的部分 |
| `Grammar<Token, Ast>` + `Context<Token, Ast>` | `PEG_GRAMMAR(G, Ast, …)`；元素类型来自 Context |
| `from_file<char, 4>(path)` | 不变 |

---

## 8. 验收标准

1. **移植后的库测试全绿**：GCC 15、Clang 17/22、MSVC。Debug 和 Release 都跑。
2. **回归测试**：review 里复现的 6 个问题（fold 游标错位、recovery + fold、`0*e`、
   吞异常后 Context、`+e` 的 cut、别名改名），加上第 4.5 节的每一项（含移植中新发现的三项）。
3. **不变量测试**：
   - I1 的"必须编译失败"用例：引用拼错的规则名、重复的 `RULE`、不存在的 start 规则、
     `ACT` 指向不存在的规则、被引用规则里的动作签名错误（不是 start 本身）。用 CMake 的
     `try_compile` 守住。附录 A 列出的反例是起点。
   - I3 的"产生节点"契约对每种表达式类型各一条；I4 一条（别名不改写共享节点）；
     I5 两条（cut 失败后、动作抛异常后，各重用 Context 得到正确结果）。
4. **yueshi 迁移完成**：它自己的测试全绿，CLI 能解析并求值 Lua 5.4 样例。
5. **性能**：`test/perf` 对比 `BASELINE.md`。任何超过 5% 的回退必须解释或消除。
6. **API 门槛**：公开 API 里没有 `std::string` 规则名；`Context` 的右值构造已删除。
7. **文档**：README 按 v2 重写；TODO.md 里指向已删除组件（GrammarCompiler、DynExpr、
   MetaGrammar、PEG_RULE 等 20 余处）的章节删除。
8. **头文件只含 ASCII**：CI 里加一条检查，不依赖 runner 的 locale。

---

## 9. 阶段计划

| 阶段 | 内容 | 结束条件 |
|---|---|---|
| 1 | 设计冻结：本文定稿 | 已完成（2026-12-01） |
| 2 | yueshi 并入仓库（仍用 v1 API）；头文件注释改 ASCII、peglib 测试目标加 `/utf-8`、C4702 修复、CI 加 Debug 配置 | monorepo 在 CI 上全绿。状态（2026-12-02）：本地已通过 MSVC 14.51 Debug/Release（只有 peglib，yueshi 仅 POSIX）和 GCC 15.2 Debug + ASan/UBSan、Release（整棵树，各 31/31）；Clang 和 CI 本身待推送后确认 |
| 3 | 引擎内核移植到新接口后面，修第 4.5 节；移植引擎层测试（context、parser、LR、streaming、file_source、sourcemap、error、recover）。边界按"结构 / 值"划：表达式类型的 parse 侧、结构宏（`PEG_GRAMMAR`、`RULE`、`PEG_START`、`PEG_SKIPPER`、`PEG_LABEL`、`PEG_RECOVER`）和结构入口（`parse`、`parse_tree`、`parse_string`）都在这一阶段 | 这些测试在 v2 接口下全绿；v1 头文件仍在。已完成（2026-12-03）：`peglib_v2_test` 97 个用例，本地 MSVC 14.51 Debug/Release、GCC 15.2 Debug + ASan/UBSan、Release（整棵树各 32/32，MSVC 5/5），传统预处理器下全部 v2 测试单元可编译，clang-format 22、clang-tidy 22 干净。Clang 17/22 和 CI 本身待推送后确认 |
| 4 | 前端的值的一半：`ACT`、动作签名检查、按 tag 类型静态派发的 fold、`parse_ast`、`to_dot`、"必须编译失败"的 `try_compile` 用例；移植 typed_action、alias_action、parse_tree、skipper、to_dot、matcher、token_char 和 json/lua 例子 | 全部库测试全绿 |
| 5 | yueshi 迁移到 v2；benchmark 对比；README/TODO 重写；删除 v1 头文件 | 第 8 节全部满足 |

每一步在新分支上做，旧实现直到第 5 阶段末尾才删。（实际做法：第 3 阶段直接做在 `peg-neon` 上，
没有另开分支。）

第 3 阶段留给后面的事：

- 第 5 节第 9 条：`RULE` 行在 clang-format 下的排法，yueshi 迁移前定。
- `recover_predicate` 元素类型不符的"必须编译失败"用例，随第 4 阶段的 `try_compile` 一起加
  （正例和"转成 `RecoverSpec` 后在首次使用时检查"的用例已在 `test/v2/recover_test.cpp`）。
- v1 头文件没有第 4.5 节的修复（包括左递归 + cut）；yueshi 在第 5 阶段迁到 v2 之前仍带着它们。
- `test/v2/tidy_check.cpp` 和目标 `peglib_v2_tidy_check` 在 v1 删除时并回 `test/tidy_check.cpp`。

---

## 附录 A：已验证的宏

来自原型 `sketch9`（MSVC 14.51 两套预处理器、GCC 15.2）。`PEG_GRAMMAR`、`RULE`、`PEG_START`、
`PEG_SKIPPER`、`PEG_LABEL`、`PEG_RECOVER` 已在第 3 阶段进头文件（`include/peglib/v2/grammar.h`），
下面的清单就是头文件里的原文；相对原型只改了两处（4.5：`label()` 返回引用，`PEG_RECOVER` 保留
精确类型），并且带着解析重新在 MSVC 14.51 的两套预处理器和 GCC 15.2 上验证过。`ACT` 还是原型
里的版本，第 4 阶段进头文件时同步这里。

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
        static constexpr ::std::string_view name = PEG_STR(PEG_HEAD(__VA_ARGS__));                 \
        template<class G>                                                                          \
        static constexpr auto body()                                                               \
        {                                                                                          \
            return G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)();                                     \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_action()                                                         \
        {                                                                                          \
            return requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _act); };                          \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_label()                                                          \
        {                                                                                          \
            return requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _label); };                        \
        }                                                                                          \
        template<class G>                                                                          \
        static constexpr bool has_recover()                                                        \
        {                                                                                          \
            return requires { G::PEG_CAT(PEG_HEAD(__VA_ARGS__), _recover); };                      \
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
    static constexpr ::peg::rule_ref<PEG_CAT(PEG_HEAD(__VA_ARGS__), _tag)> PEG_HEAD(               \
        __VA_ARGS__){};                                                                            \
    static constexpr auto PEG_CAT(PEG_HEAD(__VA_ARGS__), _body)()
```

宏展开到函数头为止，用户接着写的 `{ return ...; }` 是这个函数的体，最后的 `;` 是类里的
一个空声明。`RULE(sum, std::vector<Expr>) { return number >> number; };` 展开成：

```cpp
struct sum_tag {
    using declared = typename ::peg::decl<std::vector<Expr>>::type;
    static constexpr std::string_view name = "sum";
    template <class G> static constexpr auto body() { return G::sum_body(); }
    // has_action / action / has_label / label / has_recover / recover
};
static constexpr ::peg::rule_ref<sum_tag> sum{};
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
#define PEG_GRAMMAR(Name, NodeType) struct Name : ::peg::grammar<Name, NodeType>

// The per-rule extra lines name their rule, so they come after its RULE line.
#define PEG_IS_RULE(name)                                                                          \
    std::is_same_v<std::remove_cv_t<decltype(name)>, ::peg::rule_ref<PEG_CAT(name, _tag)>>
#define PEG_START(name)                                                                            \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_START(name): no RULE(name) before this line");   \
    static constexpr ::std::type_identity_t<decltype(name)> _peg_start {}
#define PEG_SKIPPER(name)                                                                          \
    static_assert(PEG_IS_RULE(name), "peglib: PEG_SKIPPER(name): no RULE(name) before this line"); \
    static constexpr ::std::type_identity_t<decltype(name)> _peg_skipper {}
#define PEG_LABEL(name, text)                                                                      \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_LABEL(name, ...): no RULE(name) before this line");                 \
    static constexpr ::peg::fixed_string PEG_CAT(name, _label){text};
// Variadic: the spec is an arbitrary expression; braces do not shield commas.
// The member keeps the spec's exact type (not just RecoverSpec): a predicate
// spec carries its element type, which the rule checks against the Context.
#define PEG_RECOVER(name, ...)                                                                     \
    static_assert(PEG_IS_RULE(name),                                                               \
                  "peglib: PEG_RECOVER(name, ...): no RULE(name) before this line");               \
    static inline const auto PEG_CAT(name, _recover) = (__VA_ARGS__);

// ACT: still the prototype's version, it enters the header in phase 4.
#define ACT(name)                                                                         \
    static_assert(PEG_IS_RULE(name), "peglib: ACT(name): no RULE(name) before this line");     \
    static constexpr auto PEG_CAT(name, _act)
```

五个附加行都一样：先确认这个名字确实是一条规则（它的类型是 `rule_ref<name_tag>`），
再声明对应的槽。`ACT(name) = lambda;` 展开到 `=` 之前，用户的 lambda 就是初始化器。
`PEG_LABEL` 里的 `fixed_string{text}` 靠实参推导得到长度。`PEG_RECOVER` 必须是变参：
`RecoverSpec{';', '}'}` 的花括号挡不住逗号。
成员的类型是 `const auto`，保留规格的精确类型（4.5）。

### A.4 验证过的行为

正例（三个编译器配置都通过，`-Wall -Wextra -Wpedantic` 下 GCC 无与本设计相关的警告）：

- 任意顺序、左递归、start 之后的左递归环；`RULE(name)` 与 `RULE(name, T)`（T 带逗号）；
  语法体内的 `ACT` / `PEG_START` / `PEG_SKIPPER` / `PEG_LABEL` / `PEG_RECOVER`；按句柄取得
  规则结果类型的入口（`parse_ast(G::r, ctx)` 的返回类型）；带值叶子（`'+'`、
  `tok_id(X)`，`tok_id` 是命名空间作用域的 constexpr 函数，规则体里直接非限定调用）；
  同类型不同值的叶子出现在同一个 alternation 里；用户侧辅助宏同时产出 `RULE` 和 `ACT`
  （`kind_fn` 以文本拼进动作体，动作仍然无捕获）。
- 被引用规则里的错误能被传递检查抓到（坏规则不是 start 本身）。

反例（各自编译失败，错误指向用户的那一行）：

| 反例 | 结果 |
|---|---|
| 引用拼错的规则名 | 名字查找错误（GCC：did you mean） |
| 同一条规则写两遍 | `name_tag`、句柄、`name_body` 三处重定义 |
| `ACT` / `PEG_START` / `PEG_LABEL` 指向不存在的规则，或写在 `RULE` 之前 | `static_assert` 或名字查找错误 |
| 动作参数不匹配；动作返回类型不是规则类型 | 使用处的 `static_assert`，实例化链带 `name_tag` |
| 无动作的规则，规则体类型与规则类型不同 | 同上 |
| 匿名分支类型不同的 alternation（`(b >> b) \| c`） | "alternation branches must share a result type" |
| 被引用规则里的动作签名错误 | 传递检查的 `static_assert` |
| 带捕获的动作 | 编译器直接拒绝（类作用域的 lambda 没有可捕获的外层函数） |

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
