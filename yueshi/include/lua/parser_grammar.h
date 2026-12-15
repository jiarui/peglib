#pragma once

// yueshi Lua 5.4 parser grammar (token level), as a peglib grammar.
//
// Built by Parser (parser.h): the grammar is a type, and each Parser owns its
// own Context over a token stream.
//
// DESIGN (transcribes the official Lua 5.4 EBNF from §9, with two concessions
// to the PEG model):
//
//   1. BINARY OPERATORS use a PRECEDENCE LADDER, NOT left recursion. peglib's
//      left recursion is precedence-unaware: `exp = exp '+' exp` parses but
//      yields a wrong-associativity AST. So §3.4.8's 14 levels are encoded as
//      `opd >> *((op) >> opd)` (left-assoc) or `opd >> -((op) >> same_rule)`
//      (right-assoc).
//
//   2. prefixexp / var / functioncall are a SUFFIX LOOP, not the §9 left
//      recursion; see the comment at `prefixexp`.
//
// API (peglib):
//   - A rule is `RULE(name) { return body; };`, its action `ACT(name) = lambda;`.
//     The action's positional args are the body's non-void results, in order:
//     the tok_id()/tok_char() leaves are void and filtered out, the op_tok_*()
//     leaves survive as a Token.
//   - `Span` holds TOKEN indices; source bytes come from bstart()/bend().
//   - `*(op >> opd)` -> vector<tuple<Token, AstNode>>; `*x`/`+x` -> vector<T>;
//     `-x` -> optional<T> (void if x is void); `A | B` -> common type T.
//   - A rule without ACT is transparent (its value is its body's): v1 needed
//     an identity action on six of them.

#include <cstddef>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "peglib.h"
#include "lua/ast.h"
#include "lua/lex.h"

namespace ys
{
    namespace lua
    {
        namespace parserconv
        {

        // Forward decl (defined after the grammar); used by the attnamelist action.
        inline Attrib attrib_of(const std::string& s);

        // Source byte span of a match (Span carries token indices).
        template<class Ctx>
        std::size_t bstart(const Ctx& c, peg::Span sp) { return c.at(sp.start).start; }

        template<class Ctx>
        std::size_t bend(const Ctx& c, peg::Span sp) {
            std::size_t last = sp.end > 0 ? sp.end - 1 : 0;
            return c.at(last).end;
        }

        template<class Ctx>
        std::string fold_text(Ctx& c, std::size_t pos)
        {
            return c.fold_value_at(pos, [](auto&& token) -> std::string {
                using T = std::remove_reference_t<decltype(token)>;
                if constexpr (std::is_const_v<T>) {
                    return std::string{token.text()};
                } else {
                    return token.take_text();
                }
            });
        }

        // Binary operator node: `lhs op rhs`, spanning the match.
        template<class Ctx>
        AstNode binary(const Ctx& c, peg::Span sp, BinOpKind op, AstNode lhs, AstNode rhs)
        {
            BinOp b;
            b.op = op;
            b.lhs = Box{std::move(lhs)};
            b.rhs = Box{std::move(rhs)};
            b.start = bstart(c, sp);
            b.end = bend(c, sp);
            return b;
        }

        // A left-associative binary chain: `first`, then one node per
        // (operator, operand) pair from left to right, so a + b + c is
        // (a + b) + c.
        template<class Ctx, class KindFn>
        AstNode left_assoc(const Ctx& c,
                           peg::Span sp,
                           AstNode first,
                           std::vector<std::tuple<Token, AstNode>> rest,
                           KindFn kind)
        {
            AstNode acc = std::move(first);
            for (auto& [opt, rhs] : rest)
                acc = binary(c, sp, kind(opt), std::move(acc), std::move(rhs));
            return acc;
        }

        // One left-associative binary level of the expression ladder:
        //   name = operand (ops operand)*
        // `ops` is an expression over the op_tok_*() leaves; `kind` names the
        // function that maps the operator token to its BinOpKind.
#define YS_BIN_LEFT(name, operand, ops, kind)                                                        \
    RULE(name) { return operand >> *((ops) >> operand); };                                          \
    ACT(name) = [](auto& c, peg::Span sp, AstNode first, std::vector<std::tuple<Token, AstNode>> rest) \
                    -> AstNode {                                                                    \
        return left_assoc(c, sp, std::move(first), std::move(rest), kind);                          \
    }

        // A Block holding `first` and the elements of `rest` as its
        // statements: the carrier of every list (explist, namelist, fieldlist).
        inline AstNode list_of(AstNode first, std::vector<AstNode> rest)
        {
            Block list;
            list.stmts.emplace_back(Box{std::move(first)});
            for (auto& r : rest) list.stmts.emplace_back(Box{std::move(r)});
            return list;
        }

        // One or more unary operators applied to an operand: one UnOp node
        // per operator, folded right to left so that `--x` is Neg(Neg(x)).
        template<class Ctx>
        AstNode unary_chain(const Ctx& c, peg::Span sp, std::vector<Token> ops, AstNode operand)
        {
            AstNode acc = std::move(operand);
            for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
                UnOp u;
                const Token& op = *it;
                if (op.id == '-') u.op = UnOpKind::Neg;
                else if (op.id == static_cast<Token::TokenIDType>(TokenID::TK_NOT)) u.op = UnOpKind::Not;
                else if (op.id == '#') u.op = UnOpKind::Len;
                else u.op = UnOpKind::BNot;  // '~'
                u.operand = Box{std::move(acc)};
                u.start = bstart(c, sp);
                u.end = bend(c, sp);
                acc = std::move(u);
            }
            return acc;
        }

        struct PEG_GRAMMAR(LuaParser, AstNode)
        {
            using IDType = Token::TokenIDType;

            // -----------------------------------------------------------------
            // Terminal helpers.
            //   tok_id/tok_char   -> a token the action never inspects (void):
            //                        keywords, () [] {} , ; EOS.
            //   op_tok_id/char    -> the matched Token survives into the action:
            //                        operators the action discriminates.
            // -----------------------------------------------------------------
            static constexpr auto tok_id(TokenID id)
            {
                return peg::tok_is<Token, IDType>{static_cast<IDType>(id)};
            }
            static constexpr auto tok_char(int ch)
            {
                return peg::tok_is<Token, IDType>{static_cast<IDType>(ch)};
            }
            static constexpr auto op_tok_id(TokenID id) { return tok(tok_id(id)); }
            static constexpr auto op_tok_char(int ch) { return tok(tok_char(ch)); }

            // =================================================================
            // LITERALS. The action reads the token at the start of its span.
            // =================================================================
            RULE(nil) { return tok_id(TokenID::TK_NIL); };
            ACT(nil) = [](auto& c, peg::Span sp) -> AstNode {
                return Nil{bstart(c, sp), bend(c, sp)};
            };

            RULE(true_) { return tok_id(TokenID::TK_TRUE); };
            ACT(true_) = [](auto& c, peg::Span sp) -> AstNode {
                return True{bstart(c, sp), bend(c, sp)};
            };

            RULE(false_) { return tok_id(TokenID::TK_FALSE); };
            ACT(false_) = [](auto& c, peg::Span sp) -> AstNode {
                return False{bstart(c, sp), bend(c, sp)};
            };

            RULE(dots) { return tok_id(TokenID::TK_DOTS); };
            ACT(dots) = [](auto& c, peg::Span sp) -> AstNode {
                return Vararg{bstart(c, sp), bend(c, sp)};
            };

            RULE(number) { return tok_id(TokenID::TK_INT) | tok_id(TokenID::TK_FLT); };
            ACT(number) = [](auto& c, peg::Span sp) -> AstNode {
                const Token& t = c.at(sp.start);
                std::size_t s = bstart(c, sp), e = bend(c, sp);
                if (t.id == static_cast<IDType>(TokenID::TK_INT))
                    return IntLit{t.integer(), s, e};
                return FltLit{t.floating(), s, e};
            };

            RULE(literal_string) { return tok_id(TokenID::TK_STRING); };
            ACT(literal_string) = [](auto& c, peg::Span sp) -> AstNode {
                return StrLit{fold_text(c, sp.start), bstart(c, sp), bend(c, sp)};
            };

            RULE(name_token) { return tok_id(TokenID::TK_NAME); };
            ACT(name_token) = [](auto& c, peg::Span sp) -> AstNode {
                return Name{fold_text(c, sp.start), bstart(c, sp), bend(c, sp)};
            };

            // =================================================================
            // explist / namelist / parlist (§9)
            // Each is `head {',' tail}` with a void ','. The list travels in a
            // Block node (reused as a generic vector of Box), the convention
            // every list below follows.
            // =================================================================
            RULE(explist) { return exp >> *(tok_char(',') >> exp); };
            ACT(explist) = [](auto&, peg::Span, AstNode first, std::vector<AstNode> rest) -> AstNode {
                return list_of(std::move(first), std::move(rest));
            };

            RULE(namelist) { return name_token >> *(tok_char(',') >> name_token); };
            ACT(namelist) = [](auto&, peg::Span, AstNode first, std::vector<AstNode> rest) -> AstNode {
                return list_of(std::move(first), std::move(rest));
            };

            // parlist_names = namelist [',' '...']. ',' void -> optional<AstNode>.
            RULE(parlist_names) { return namelist >> -(tok_char(',') >> dots); };
            ACT(parlist_names) = [](auto&, peg::Span, AstNode names, std::optional<AstNode> vararg) -> AstNode {
                Block list = std::move(get<Block>(names));
                if (vararg) list.stmts.emplace_back(Box{std::move(*vararg)});
                return list;
            };

            RULE(parlist_dots) { return dots; };
            ACT(parlist_dots) = [](auto&, peg::Span, AstNode d) -> AstNode {
                Block list;
                list.stmts.emplace_back(Box{std::move(d)});
                return list;
            };

            RULE(parlist) { return parlist_names | parlist_dots; };

            // =================================================================
            // tableconstructor + fields (defined before args, which can be a table).
            // =================================================================
            RULE(field_named) { return name_token >> tok_char('=') >> exp; };
            ACT(field_named) = [](auto& c, peg::Span sp, AstNode nm, AstNode val) -> AstNode {
                FieldEntry f;
                f.kind = FieldEntry::Kind::Named;
                f.name = get<Name>(nm).name;
                f.value = Box{std::move(val)};
                f.start = bstart(c, sp);
                f.end = bend(c, sp);
                return f;
            };

            RULE(field_bracketed)
            {
                return tok_char('[') >> exp >> tok_char(']') >> tok_char('=') >> exp;
            };
            ACT(field_bracketed) = [](auto& c, peg::Span sp, AstNode key, AstNode val) -> AstNode {
                FieldEntry f;
                f.kind = FieldEntry::Kind::Bracketed;
                f.key = Box{std::move(key)};
                f.value = Box{std::move(val)};
                f.start = bstart(c, sp);
                f.end = bend(c, sp);
                return f;
            };

            RULE(field_positional) { return exp; };
            ACT(field_positional) = [](auto& c, peg::Span sp, AstNode val) -> AstNode {
                FieldEntry f;
                f.kind = FieldEntry::Kind::Positional;
                f.value = Box{std::move(val)};
                f.start = bstart(c, sp);
                f.end = bend(c, sp);
                return f;
            };

            // Ordered: bracketed/named before positional so `x = 1` and `[k]=v`
            // are not misread as positional exps.
            RULE(field) { return field_bracketed | field_named | field_positional; };

            static constexpr auto fieldsep() { return tok_char(',') | tok_char(';'); }
            // field {fieldsep field} [fieldsep]. The trailing optional
            // fieldsep is void, so the action sees (first, rest).
            RULE(fieldlist) { return field >> *(fieldsep() >> field) >> -fieldsep(); };
            ACT(fieldlist) = [](auto&, peg::Span, AstNode first, std::vector<AstNode> rest) -> AstNode {
                return list_of(std::move(first), std::move(rest));
            };

            RULE(tableconstructor) { return tok_char('{') >> -fieldlist >> tok_char('}'); };
            ACT(tableconstructor) = [](auto& c, peg::Span sp, std::optional<AstNode> listnode) -> AstNode {
                TableCtor t;
                if (listnode) {
                    for (auto& box : get<Block>(*listnode).stmts)
                        t.fields.push_back(std::move(get<FieldEntry>(*box)));
                }
                t.start = bstart(c, sp);
                t.end = bend(c, sp);
                return t;
            };

            // args (§9).
            RULE(args_paren) { return tok_char('(') >> -explist >> tok_char(')'); };
            // The parameter is not called `args`: that is the handle of the
            // rule below, and a class-scope action must not hide it (MSVC C4458).
            ACT(args_paren) = [](auto& c, peg::Span sp, std::optional<AstNode> arglist) -> AstNode {
                Call node;
                if (arglist)
                    for (auto& box : get<Block>(*arglist).stmts)
                        node.args.emplace_back(std::move(box));
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };
            // args = paren | table | string. All three yield an AstNode
            // (Call / TableCtor / StrLit): the rule is transparent.
            RULE(args) { return args_paren | tableconstructor | literal_string; };

            // =================================================================
            // prefixexp / var / functioncall: a SUFFIX LOOP.
            //
            // §9 (left-recursive, not executable as PEG):
            //   prefixexp    ::= var | functioncall | '(' exp ')'
            //   var          ::= Name | prefixexp '[' exp ']' | prefixexp '.' Name
            //   functioncall ::= prefixexp args | prefixexp ':' Name args
            //
            // `var` and `functioncall` share the prefixexp prefix, and PEG's
            // ordered choice commits to the first alternative that succeeds at
            // that prefix, before the distinguishing suffix is visible. So no
            // branch order serves both the expression site (which needs
            // prefixexp to absorb a trailing call) and the call site (which
            // needs it to stop before one): every deterministic parser writes
            // this as a suffix loop (the reference C parser's `suffixedexp`).
            //
            //   primary       ::= Name | '(' exp ')'
            //   suffix        ::= '.' Name | '[' exp ']' | args | ':' Name args
            //   prefixexp     ::= primary { suffix }
            //
            // Each suffix rule builds its node with the base slot (Field.obj,
            // Index.obj, Call.func, MethodCall.obj) left empty; the prefixexp
            // action fills it from the running value, which gives the
            // left-associative nesting: a.b.c -> Field(c, Field(b, Name(a))).
            // =================================================================
            RULE(primary_parens) { return tok_char('(') >> exp >> tok_char(')'); };
            ACT(primary_parens) = [](auto& c, peg::Span sp, AstNode e) -> AstNode {
                Paren node;
                node.exp = Box{std::move(e)};
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };
            // primary ::= Name | '(' exp ')'. Both yield an AstNode.
            RULE(primary) { return name_token | primary_parens; };

            RULE(suffix_field) { return tok_char('.') >> name_token; };
            ACT(suffix_field) = [](auto& c, peg::Span sp, AstNode nm) -> AstNode {
                Field node;
                node.name = get<Name>(nm).name;  // no leading dot; printer adds it
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            RULE(suffix_index) { return tok_char('[') >> exp >> tok_char(']'); };
            ACT(suffix_index) = [](auto& c, peg::Span sp, AstNode key) -> AstNode {
                Index node;
                node.key = Box{std::move(key)};
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            RULE(suffix_method) { return tok_char(':') >> name_token >> args; };
            ACT(suffix_method) = [](auto& c, peg::Span sp, AstNode nm, AstNode argsnode) -> AstNode {
                MethodCall node;
                node.method = get<Name>(nm).name;  // no colon; printer adds it
                if (holds<Call>(argsnode)) {
                    node.args = std::move(get<Call>(argsnode).args);
                } else {
                    node.args.emplace_back(Box{std::move(argsnode)});
                }
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            RULE(prefixexp)
            {
                return primary >> *(suffix_field | suffix_index | args | suffix_method);
            };
            ACT(prefixexp) = [](auto& c, peg::Span sp, AstNode first, std::vector<AstNode> rest) -> AstNode {
                AstNode acc = std::move(first);
                for (auto& r : rest) {
                    if (holds<Field>(r)) {
                        get<Field>(r).obj = Box{std::move(acc)};
                        acc = std::move(r);
                    } else if (holds<Index>(r)) {
                        get<Index>(r).obj = Box{std::move(acc)};
                        acc = std::move(r);
                    } else if (holds<MethodCall>(r)) {
                        get<MethodCall>(r).obj = Box{std::move(acc)};
                        acc = std::move(r);
                    } else if (holds<Call>(r)) {
                        // args_paren -> a Call with func empty: fill it.
                        get<Call>(r).func = Box{std::move(acc)};
                        acc = std::move(r);
                    } else {
                        // tableconstructor or literal_string (from args): the
                        // whole value is the single argument of a fresh Call
                        // whose function is the value so far.
                        Call node;
                        node.func = Box{std::move(acc)};
                        node.args.emplace_back(Box{std::move(r)});
                        node.start = bstart(c, sp);
                        node.end = bend(c, sp);
                        acc = std::move(node);
                    }
                }
                return acc;
            };

            // =================================================================
            // functiondef / funcbody (§9)
            //   functiondef ::= function funcbody
            //   funcbody    ::= '(' [parlist] ')' block end
            // =================================================================
            RULE(funcbody)
            {
                return tok_char('(') >> -parlist >> tok_char(')') >> block >> tok_id(TokenID::TK_END);
            };
            ACT(funcbody) = [](auto& c, peg::Span sp, std::optional<AstNode> parlistnode, AstNode bodynode) -> AstNode {
                FuncBody fb;
                if (parlistnode) {
                    for (auto& box : get<Block>(*parlistnode).stmts) {
                        Param p;
                        if (holds<Name>(*box)) {
                            p.kind = Param::Kind::Name;
                            p.name = get<Name>(*box).name;
                        } else {
                            p.kind = Param::Kind::Vararg;
                        }
                        p.start = box->start();
                        p.end = box->end();
                        fb.params.push_back(std::move(p));
                    }
                }
                fb.body = Box{std::move(bodynode)};
                fb.start = bstart(c, sp);
                fb.end = bend(c, sp);
                return fb;
            };

            RULE(functiondef) { return tok_id(TokenID::TK_FUNCTION) >> funcbody; };
            ACT(functiondef) = [](auto& c, peg::Span sp, AstNode bodynode) -> AstNode {
                FuncDef fd;
                fd.body = std::move(get<FuncBody>(bodynode));
                fd.start = bstart(c, sp);
                fd.end = bend(c, sp);
                return fd;
            };

            // =================================================================
            // EXPRESSIONS: the precedence ladder (§3.4.8).
            // =================================================================
            // simple_exp ::= nil | false | true | number | string | '...' |
            //                functiondef | tableconstructor | prefixexp
            RULE(simple_exp)
            {
                return nil | false_ | true_ | number | literal_string | dots | functiondef |
                       tableconstructor | prefixexp;
            };

            // pow (level 12, right-assoc): simple_exp ('^' unop_exp)?.
            // unop (level 11) sits between mul (10) and pow (12): -2^2 == -4, 2^-2 == .25.
            RULE(pow_exp) { return simple_exp >> -(op_tok_char('^') >> unop_exp); };
            ACT(pow_exp) = [](auto& c, peg::Span sp, AstNode lhs,
                              std::optional<std::tuple<Token, AstNode>> rhs) -> AstNode {
                if (!rhs) return lhs;
                return binary(c, sp, BinOpKind::Pow, std::move(lhs), std::get<1>(std::move(*rhs)));
            };

            // unop (level 11, prefix): *unop_alt pow_exp. Each operator wraps
            // the operand that follows, right to left.
            static constexpr auto unop_op()
            {
                return op_tok_char('-') | op_tok_id(TokenID::TK_NOT) | op_tok_char('#') |
                       op_tok_char('~');
            }
            RULE(unop_exp) { return *unop_op() >> pow_exp; };
            ACT(unop_exp) = [](auto& c, peg::Span sp, std::vector<Token> ops, AstNode operand) -> AstNode {
                return unary_chain(c, sp, std::move(ops), std::move(operand));
            };

            // The kind of each operator of a level, by its token.
            static BinOpKind mul_kind(const Token& o)
            {
                if (o.id == '*') return BinOpKind::Mul;
                if (o.id == '/') return BinOpKind::Div;
                if (o.id == static_cast<IDType>(TokenID::TK_IDIV)) return BinOpKind::FloorDiv;
                return BinOpKind::Mod;
            }
            static BinOpKind add_kind(const Token& o) { return o.id == '+' ? BinOpKind::Add : BinOpKind::Sub; }
            static BinOpKind shift_kind(const Token& o)
            {
                return o.id == static_cast<IDType>(TokenID::TK_SHL) ? BinOpKind::Shl : BinOpKind::Shr;
            }
            static BinOpKind band_kind(const Token&) { return BinOpKind::BAnd; }
            static BinOpKind bxor_kind(const Token&) { return BinOpKind::BXor; }
            static BinOpKind bor_kind(const Token&) { return BinOpKind::BOr; }
            static BinOpKind rel_kind(const Token& o)
            {
                if (o.id == '<') return BinOpKind::Lt;
                if (o.id == '>') return BinOpKind::Gt;
                if (o.id == static_cast<IDType>(TokenID::TK_LE)) return BinOpKind::Le;
                if (o.id == static_cast<IDType>(TokenID::TK_GE)) return BinOpKind::Ge;
                if (o.id == static_cast<IDType>(TokenID::TK_NE)) return BinOpKind::Ne;
                return BinOpKind::Eq;
            }
            static BinOpKind and_kind(const Token&) { return BinOpKind::And; }
            static BinOpKind or_kind(const Token&) { return BinOpKind::Or; }

            static constexpr auto mul_op()
            {
                return op_tok_char('*') | op_tok_char('/') | op_tok_id(TokenID::TK_IDIV) |
                       op_tok_char('%');
            }
            static constexpr auto add_op() { return op_tok_char('+') | op_tok_char('-'); }
            static constexpr auto concat_op() { return op_tok_id(TokenID::TK_CONCAT); }
            static constexpr auto shift_op() { return op_tok_id(TokenID::TK_SHL) | op_tok_id(TokenID::TK_SHR); }
            static constexpr auto rel_op()
            {
                return op_tok_char('<') | op_tok_char('>') | op_tok_id(TokenID::TK_LE) |
                       op_tok_id(TokenID::TK_GE) | op_tok_id(TokenID::TK_NE) | op_tok_id(TokenID::TK_EQ);
            }
            static constexpr auto and_op() { return op_tok_id(TokenID::TK_AND); }
            static constexpr auto or_op() { return op_tok_id(TokenID::TK_OR); }

            // mul/div/floor-div/mod (level 10), add/sub (9).
            YS_BIN_LEFT(mul_exp, unop_exp, mul_op(), mul_kind);
            YS_BIN_LEFT(add_exp, mul_exp, add_op(), add_kind);
            // concat (level 8, right-assoc): add ('..' concat)?.
            RULE(concat_exp) { return add_exp >> -(concat_op() >> concat_exp); };
            ACT(concat_exp) = [](auto& c, peg::Span sp, AstNode lhs,
                                 std::optional<std::tuple<Token, AstNode>> rhs) -> AstNode {
                if (!rhs) return lhs;
                return binary(c, sp, BinOpKind::Concat, std::move(lhs), std::get<1>(std::move(*rhs)));
            };
            // shifts (7), band (6) / bxor (5) / bor (4), relational (3), and (2) / or (1).
            YS_BIN_LEFT(shift_exp, concat_exp, shift_op(), shift_kind);
            YS_BIN_LEFT(band_exp, shift_exp, op_tok_char('&'), band_kind);
            YS_BIN_LEFT(bxor_exp, band_exp, op_tok_char('~'), bxor_kind);
            YS_BIN_LEFT(bor_exp, bxor_exp, op_tok_char('|'), bor_kind);
            YS_BIN_LEFT(rel_exp, bor_exp, rel_op(), rel_kind);
            YS_BIN_LEFT(and_exp, rel_exp, and_op(), and_kind);
            YS_BIN_LEFT(or_exp, and_exp, or_op(), or_kind);

            // exp is the top of the ladder: the same value as or_exp.
            RULE(exp) { return or_exp; };

            // =================================================================
            // STATEMENTS (§9)
            // =================================================================
            // block ::= {stat} [retstat]. Skip and Nil results (the empty
            // statement ';') are filtered out here.
            RULE(block) { return *stat >> -retstat; };
            ACT(block) = [](auto& c, peg::Span sp, std::vector<AstNode> stats, std::optional<AstNode> ret) -> AstNode {
                Block b;
                for (auto& s : stats) {
                    if (holds<Skip>(s) || holds<Nil>(s)) continue;
                    b.stmts.emplace_back(Box{std::move(s)});
                }
                if (ret && !holds<Skip>(*ret) && !holds<Nil>(*ret))
                    b.stmts.emplace_back(Box{std::move(*ret)});
                b.start = bstart(c, sp);
                b.end = bend(c, sp);
                return b;
            };

            RULE(stat_break) { return tok_id(TokenID::TK_BREAK); };
            ACT(stat_break) = [](auto& c, peg::Span sp) -> AstNode {
                return Break{bstart(c, sp), bend(c, sp)};
            };

            RULE(stat_goto) { return tok_id(TokenID::TK_GOTO) >> name_token; };
            ACT(stat_goto) = [](auto& c, peg::Span sp, AstNode nm) -> AstNode {
                return Goto{get<Name>(nm).name, bstart(c, sp), bend(c, sp)};
            };

            RULE(stat_label)
            {
                return tok_id(TokenID::TK_DBCOLON) >> name_token >> tok_id(TokenID::TK_DBCOLON);
            };
            ACT(stat_label) = [](auto& c, peg::Span sp, AstNode nm) -> AstNode {
                return Label{get<Name>(nm).name, bstart(c, sp), bend(c, sp)};
            };

            RULE(stat_do) { return tok_id(TokenID::TK_DO) >> block >> tok_id(TokenID::TK_END); };
            ACT(stat_do) = [](auto& c, peg::Span sp, AstNode body) -> AstNode {
                Do node;
                node.body = Box{std::move(body)};
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            RULE(stat_while)
            {
                return tok_id(TokenID::TK_WHILE) >> exp >> tok_id(TokenID::TK_DO) >> block >>
                       tok_id(TokenID::TK_END);
            };
            ACT(stat_while) = [](auto& c, peg::Span sp, AstNode cond, AstNode body) -> AstNode {
                While node;
                node.cond = Box{std::move(cond)};
                node.body = Box{std::move(body)};
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            RULE(stat_repeat)
            {
                return tok_id(TokenID::TK_REPEAT) >> block >> tok_id(TokenID::TK_UNTIL) >> exp;
            };
            ACT(stat_repeat) = [](auto& c, peg::Span sp, AstNode body, AstNode cond) -> AstNode {
                Repeat node;
                node.body = Box{std::move(body)};
                node.cond = Box{std::move(cond)};
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            // if exp then block {elseif exp then block} [else block] end.
            // The keywords are void, so the action sees the condition, the
            // body, the (condition, body) pairs and the optional else body.
            RULE(stat_if)
            {
                return (tok_id(TokenID::TK_IF) >> exp >> tok_id(TokenID::TK_THEN) >> block) >>
                       *(tok_id(TokenID::TK_ELSEIF) >> exp >> tok_id(TokenID::TK_THEN) >> block) >>
                       -(tok_id(TokenID::TK_ELSE) >> block) >>
                       tok_id(TokenID::TK_END);
            };
            ACT(stat_if) = [](auto& c, peg::Span sp, AstNode cond0, AstNode body0,
                              std::vector<std::tuple<AstNode, AstNode>> elseifs,
                              std::optional<AstNode> else_block) -> AstNode {
                If node;
                node.branches.emplace_back(Box{std::move(cond0)}, Box{std::move(body0)});
                for (auto& [cond, body] : elseifs)
                    node.branches.emplace_back(Box{std::move(cond)}, Box{std::move(body)});
                if (else_block) node.else_body = Box{std::move(*else_block)};
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            // numeric for: for Name '=' exp ',' exp [',' exp] do block end.
            RULE(stat_numfor)
            {
                return tok_id(TokenID::TK_FOR) >> name_token >> tok_char('=') >> exp >>
                       tok_char(',') >> exp >> -(tok_char(',') >> exp) >>
                       tok_id(TokenID::TK_DO) >> block >> tok_id(TokenID::TK_END);
            };
            ACT(stat_numfor) = [](auto& c, peg::Span sp, AstNode varnm, AstNode init, AstNode limit,
                                 std::optional<AstNode> step, AstNode body) -> AstNode {
                NumericFor node;
                node.var = get<Name>(varnm).name;
                node.init = Box{std::move(init)};
                node.limit = Box{std::move(limit)};
                if (step) node.step = Box{std::move(*step)};
                node.body = Box{std::move(body)};
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            // generic for: for namelist in explist do block end.
            RULE(stat_genfor)
            {
                return tok_id(TokenID::TK_FOR) >> namelist >> tok_id(TokenID::TK_IN) >> explist >>
                       tok_id(TokenID::TK_DO) >> block >> tok_id(TokenID::TK_END);
            };
            ACT(stat_genfor) = [](auto& c, peg::Span sp, AstNode namesnode, AstNode exprsnode, AstNode body) -> AstNode {
                GenericFor node;
                for (auto& box : get<Block>(namesnode).stmts)
                    node.names.push_back(get<Name>(*box).name);
                for (auto& box : get<Block>(exprsnode).stmts)
                    node.exprs.emplace_back(std::move(box));
                node.body = Box{std::move(body)};
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            // attrib / attnamelist (§9). attrib ::= '<' Name '>'; the
            // attribute travels as a Name so attnamelist can map it.
            RULE(attrib) { return tok_char('<') >> name_token >> tok_char('>'); };
            ACT(attrib) = [](auto& c, peg::Span sp, AstNode nm) -> AstNode {
                return Name{get<Name>(nm).name, bstart(c, sp), bend(c, sp)};
            };

            // attnamelist ::= Name attrib {',' Name attrib}. Each Name with
            // its optional attribute is a (AstNode, optional<AstNode>) pair;
            // the whole list is packed into a LocalDecl carrier.
            RULE(attnamelist)
            {
                return name_token >> -attrib >> *(tok_char(',') >> name_token >> -attrib);
            };
            ACT(attnamelist) = [](auto&, peg::Span, AstNode first_nm, std::optional<AstNode> first_attr,
                                 std::vector<std::tuple<AstNode, std::optional<AstNode>>> rest) -> AstNode {
                LocalDecl carrier;
                carrier.names.push_back(get<Name>(first_nm).name);
                if (first_attr) {
                    std::string attr = get<Name>(*first_attr).name;
                    Attrib a = attrib_of(attr);
                    carrier.attribs.push_back(a);
                    if (a == Attrib::Invalid) carrier.invalid_attr_names.push_back(attr);
                } else {
                    carrier.attribs.push_back(Attrib::None);
                }
                for (auto& [nm, attr] : rest) {
                    carrier.names.push_back(get<Name>(nm).name);
                    if (attr) {
                        std::string attr_name = get<Name>(*attr).name;
                        Attrib a = attrib_of(attr_name);
                        carrier.attribs.push_back(a);
                        if (a == Attrib::Invalid) carrier.invalid_attr_names.push_back(attr_name);
                    } else {
                        carrier.attribs.push_back(Attrib::None);
                    }
                }
                return carrier;
            };

            // local attnamelist ['=' explist]. '=' void -> optional<AstNode>.
            RULE(stat_local)
            {
                return tok_id(TokenID::TK_LOCAL) >> attnamelist >> -(tok_char('=') >> explist);
            };
            ACT(stat_local) = [](auto& c, peg::Span sp, AstNode carrier, std::optional<AstNode> values) -> AstNode {
                LocalDecl node = std::move(get<LocalDecl>(carrier));
                if (values) {
                    std::vector<Box> vals;
                    for (auto& box : get<Block>(*values).stmts) vals.emplace_back(std::move(box));
                    node.values = std::move(vals);
                }
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            // local function Name funcbody. Not desugared here: the parser
            // emits LocalFunction and the lowering pass does the two steps.
            RULE(stat_localfunc)
            {
                return tok_id(TokenID::TK_LOCAL) >> tok_id(TokenID::TK_FUNCTION) >> name_token >>
                       funcbody;
            };
            ACT(stat_localfunc) = [](auto& c, peg::Span sp, AstNode nm, AstNode bodynode) -> AstNode {
                LocalFunction node;
                node.name = get<Name>(nm).name;
                node.body = std::move(get<FuncBody>(bodynode));
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            // function funcname funcbody (§9). funcname ::= Name {'.' Name} [':' Name].
            RULE(funcname)
            {
                return name_token >> *(tok_char('.') >> name_token) >> -(tok_char(':') >> name_token);
            };
            ACT(funcname) = [](auto&, peg::Span, AstNode base, std::vector<AstNode> dotted,
                               std::optional<AstNode> method) -> AstNode {
                FuncName fn;
                fn.fields.push_back(get<Name>(base).name);
                for (auto& nm : dotted) fn.fields.push_back(get<Name>(nm).name);
                if (method) fn.method = get<Name>(*method).name;
                return fn;
            };

            RULE(stat_function) { return tok_id(TokenID::TK_FUNCTION) >> funcname >> funcbody; };
            ACT(stat_function) = [](auto& c, peg::Span sp, AstNode fnname, AstNode bodynode) -> AstNode {
                FuncStat node;
                node.name = std::move(get<FuncName>(fnname));
                node.body = std::move(get<FuncBody>(bodynode));
                // §3.4.11 sugar: `function a.b:c (...) body end` is equivalent
                // to `a.b.c = function(self, ...) body end`. A method name
                // gets the implicit `self` parameter (the receiver).
                if (node.name.method) {
                    Param self;
                    self.kind = Param::Kind::Name;
                    self.name = "self";
                    node.body.params.insert(node.body.params.begin(), std::move(self));
                }
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            // Assignment versus function-call statement (§9).
            //   stat ::= varlist '=' explist | functioncall
            // varlist = var {',' var}: two or more targets.
            RULE(stat_assign)
            {
                return prefixexp >> +(tok_char(',') >> prefixexp) >> tok_char('=') >> explist;
            };
            ACT(stat_assign) = [](auto& c, peg::Span sp, AstNode first, std::vector<AstNode> more, AstNode values) -> AstNode {
                Assign a;
                a.targets.emplace_back(Box{std::move(first)});
                for (auto& v : more) a.targets.emplace_back(Box{std::move(v)});
                for (auto& box : get<Block>(values).stmts) a.values.emplace_back(std::move(box));
                a.start = bstart(c, sp);
                a.end = bend(c, sp);
                return a;
            };

            // One target: prefixexp '=' explist.
            RULE(stat_assign1) { return prefixexp >> tok_char('=') >> explist; };
            ACT(stat_assign1) = [](auto& c, peg::Span sp, AstNode target, AstNode values) -> AstNode {
                Assign a;
                a.targets.emplace_back(Box{std::move(target)});
                for (auto& box : get<Block>(values).stmts) a.values.emplace_back(std::move(box));
                a.start = bstart(c, sp);
                a.end = bend(c, sp);
                return a;
            };

            // A function call used as a statement (§9: stat ::= functioncall).
            // The assignment rules above come first and consume any '='. A
            // real Lua compiler would reject a non-call here (a bare `a.b`
            // statement); that lvalue check is a later pass: the prefixexp is
            // wrapped in CallStat whatever it is.
            RULE(stat_call) { return prefixexp; };
            ACT(stat_call) = [](auto& c, peg::Span sp, AstNode call) -> AstNode {
                CallStat cs;
                cs.call = Box{std::move(call)};
                cs.start = bstart(c, sp);
                cs.end = bend(c, sp);
                return cs;
            };

            // retstat ::= return [explist] [';']. ';' void -> no trailing param.
            RULE(retstat) { return tok_id(TokenID::TK_RETURN) >> -explist >> -tok_char(';'); };
            ACT(retstat) = [](auto& c, peg::Span sp, std::optional<AstNode> values) -> AstNode {
                Return r;
                if (values) {
                    std::vector<Box> vals;
                    for (auto& box : get<Block>(*values).stmts) vals.emplace_back(std::move(box));
                    r.values = std::move(vals);
                }
                r.start = bstart(c, sp);
                r.end = bend(c, sp);
                return r;
            };

            // ';' empty statement -> Skip, which block drops.
            RULE(stat_empty) { return tok_char(';'); };
            ACT(stat_empty) = [](auto& c, peg::Span sp) -> AstNode {
                return Skip{bstart(c, sp), bend(c, sp)};
            };

            // stat dispatch (ordered alternation). stat_localfunc before
            // stat_local so `local function` is not read as `local attnamelist`;
            // stat_assign (multi) before stat_assign1 (single) before
            // stat_call so the longest match commits first. All branches yield
            // an AstNode: the rule is transparent.
            RULE(stat)
            {
                return stat_empty |
                       stat_localfunc |
                       stat_local |
                       stat_function |
                       stat_if |
                       stat_while |
                       stat_do |
                       stat_repeat |
                       stat_numfor |
                       stat_genfor |
                       stat_break |
                       stat_goto |
                       stat_label |
                       stat_assign |
                       stat_assign1 |
                       stat_call;
            };

            // chunk ::= block (§9, verbatim; no explicit EOS in the grammar:
            // full consumption is checked by Parser::parse()).
            RULE(chunk) { return block; };
            ACT(chunk) = [](auto& c, peg::Span sp, AstNode bodynode) -> AstNode {
                Chunk node; // not `chunk`: that is this rule's own handle
                node.body = std::move(get<Block>(bodynode));
                node.start = bstart(c, sp);
                node.end = bend(c, sp);
                return node;
            };

            PEG_START(chunk);
        };

#undef YS_BIN_LEFT

        // Map an attribute spelling to the Attrib enum. Attrib::Invalid for an
        // unknown one: rejected later by a compile-time check, since an
        // unknown attribute is not a parse error.
        inline Attrib attrib_of(const std::string& s)
        {
            if (s == "const") return Attrib::Const;
            if (s == "close") return Attrib::Close;
            return Attrib::Invalid;
        }

        } // namespace parserconv
    } // namespace lua
} // namespace ys
