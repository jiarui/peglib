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
// API (peglib R3): pure grammar rules (`RULE`), handles, PEG_START.
// Semantic values are produced by BasicLuaAstActions (lua/parser_actions.h)
// through LuaParser::parse / LuaParser::parse(ctx, actions).
// `peg::Span` holds TOKEN indices; source bytes come from bstart()/bend().

#include "peglib/parse.h"

#include <cstddef>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "lua/ast.h"
#include "lua/lex.h"

namespace ys
{
namespace lua
{
namespace parserconv
{

// Forward decl (defined after the grammar); used by attnamelist.
inline Attrib attrib_of(std::string_view s);

// Source byte span of a match (Span carries token indices).
template<class Ctx>
std::size_t bstart(const Ctx& c, peg::Span sp)
{
    return c.at(sp.start).start;
}

template<class Ctx>
std::size_t bend(const Ctx& c, peg::Span sp)
{
    std::size_t last = sp.end > 0 ? sp.end - 1 : 0;
    return c.at(last).end;
}

template<class Ctx, class T>
AstNode make_ast(Ctx& c, T&& node)
{
    return c.user().doc->make<std::remove_cvref_t<T>>(std::forward<T>(node));
}

template<class Ctx>
AstText doc_add_text(Ctx& c, std::string_view text)
{
    return c.user().doc->add_text(text);
}

// A token's text remains a zero-copy AstText view into the shared
// TextStore (source slice or decoded arena).
template<class Ctx>
AstText fold_text(Ctx& c, std::size_t pos)
{
    const StreamToken& token = c.at(pos);
    return AstText{c.user().store, token.info.text};
}

// Names are immutable views; "taking" simply copies the two-word
// AstText handle into the consuming node.
inline AstText take_name(const AstNode& node)
{
    return get<Name>(node).name;
}

// Binary operator node: `lhs op rhs`, spanning the match.
template<class Ctx>
AstNode binary(Ctx& c, peg::Span sp, BinOpKind op, AstNode lhs, AstNode rhs)
{
    BinOp b;
    b.op = op;
    b.lhs = lhs;
    b.rhs = rhs;
    b.start = bstart(c, sp);
    b.end = bend(c, sp);
    return make_ast(c, std::move(b));
}

// A left-associative binary chain: `first`, then one node per
// (operator, operand) pair from left to right.
template<class Ctx, class KindFn>
AstNode left_assoc(Ctx& c,
                   peg::Span sp,
                   AstNode first,
                   std::vector<std::tuple<StreamToken, AstNode>> rest,
                   KindFn kind)
{
    AstNode acc = first;
    for (auto& [opt, rhs] : rest)
        acc = binary(c, sp, kind(opt), acc, rhs);
    return acc;
}

template<class T>
std::vector<T> list_of(T first, std::vector<T> rest)
{
    if (rest.capacity() < rest.size() + 1)
        rest.reserve(rest.size() + 1);
    rest.insert(rest.begin(), std::move(first));
    return rest;
}

// One or more unary operators applied to an operand: one UnOp node
// per operator, folded right to left so that `--x` is Neg(Neg(x)).
template<class Ctx>
AstNode unary_chain(Ctx& c, peg::Span sp, std::vector<StreamToken> ops, AstNode operand)
{
    AstNode acc = operand;
    for (auto it = ops.rbegin(); it != ops.rend(); ++it) {
        UnOp u;
        const StreamToken& op = *it;
        if (op.id == '-')
            u.op = UnOpKind::Neg;
        else if (op.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_NOT))
            u.op = UnOpKind::Not;
        else if (op.id == '#')
            u.op = UnOpKind::Len;
        else
            u.op = UnOpKind::BNot; // '~'
        u.operand = acc;
        u.start = bstart(c, sp);
        u.end = bend(c, sp);
        acc = make_ast(c, std::move(u));
    }
    return acc;
}

struct PEG_GRAMMAR(LuaParser)
{
    using IDType = StreamToken::TokenIDType;

    // -----------------------------------------------------------------
    // Terminal helpers.
    //   tok_id/tok_char   -> a token the action never inspects (void):
    //                        keywords, () [] {} , ; EOS.
    //   op_tok_id/char    -> the matched StreamToken survives into the action:
    //                        operators the action discriminates.
    // -----------------------------------------------------------------
    static constexpr auto tok_id(TokenID id)
    {
        return peg::tok_is<StreamToken, IDType>{static_cast<IDType>(id)};
    }
    static constexpr auto tok_char(int ch)
    {
        return peg::tok_is<StreamToken, IDType>{static_cast<IDType>(ch)};
    }
    static constexpr auto op_tok_id(TokenID id) { return tok(tok_id(id)); }
    static constexpr auto op_tok_char(int ch) { return tok(tok_char(ch)); }

    // =================================================================
    // LITERALS. The Reducer reads the token at the start of its span.
    // =================================================================
    RULE(nil) { return tok_id(TokenID::TK_NIL); };

    RULE(true_) { return tok_id(TokenID::TK_TRUE); };

    RULE(false_) { return tok_id(TokenID::TK_FALSE); };

    RULE(dots) { return tok_id(TokenID::TK_DOTS); };

    RULE(number) { return tok_id(TokenID::TK_INT) | tok_id(TokenID::TK_FLT); };

    RULE(literal_string) { return tok_id(TokenID::TK_STRING); };

    RULE(name_token) { return tok_id(TokenID::TK_NAME); };

    // =================================================================
    // explist / namelist / parlist (§9): lists remain fold values and
    // become fields of their final consumer without an AST carrier node.
    // =================================================================
    RULE(explist, std::vector<AstNode>) { return exp >> *(tok_char(',') >> exp); };

    RULE(namelist, std::vector<AstNode>) { return name_token >> *(tok_char(',') >> name_token); };

    RULE(parlist_names, std::vector<AstNode>) { return namelist >> -(tok_char(',') >> dots); };

    RULE(parlist_dots, std::vector<AstNode>) { return dots; };

    RULE(parlist, std::vector<AstNode>) { return parlist_names | parlist_dots; };

    // =================================================================
    // tableconstructor + fields (defined before args, which can be a table).
    // =================================================================
    RULE(field_named, FieldEntry) { return name_token >> tok_char('=') >> exp; };

    RULE(field_bracketed, FieldEntry)
    {
        return tok_char('[') >> exp >> tok_char(']') >> tok_char('=') >> exp;
    };

    RULE(field_positional, FieldEntry) { return exp; };

    // Ordered: bracketed/named before positional so `x = 1` and `[k]=v`
    // are not misread as positional exps.
    RULE(field, FieldEntry) { return field_bracketed | field_named | field_positional; };

    static constexpr auto fieldsep() { return tok_char(',') | tok_char(';'); }
    RULE(fieldlist, std::vector<FieldEntry>)
    {
        return field >> *(fieldsep() >> field) >> -fieldsep();
    };

    RULE(tableconstructor) { return tok_char('{') >> -fieldlist >> tok_char('}'); };

    // args (§9).
    RULE(args_paren) { return tok_char('(') >> -explist >> tok_char(')'); };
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
    // Reducer fills it from the running value, which gives the
    // left-associative nesting: a.b.c -> Field(c, Field(b, Name(a))).
    // =================================================================
    RULE(primary_parens) { return tok_char('(') >> exp >> tok_char(')'); };
    // primary ::= Name | '(' exp ')'. Both yield an AstNode.
    RULE(primary) { return name_token | primary_parens; };

    RULE(suffix_field) { return tok_char('.') >> name_token; };

    RULE(suffix_index) { return tok_char('[') >> exp >> tok_char(']'); };

    RULE(suffix_method) { return tok_char(':') >> name_token >> args; };

    RULE(prefixexp) { return primary >> *(suffix_field | suffix_index | args | suffix_method); };

    // =================================================================
    // functiondef / funcbody (§9)
    //   functiondef ::= function funcbody
    //   funcbody    ::= '(' [parlist] ')' block end
    // =================================================================
    RULE(funcbody, FuncBody)
    {
        return tok_char('(') >> -parlist >> tok_char(')') >> block >> tok_id(TokenID::TK_END);
    };

    RULE(functiondef) { return tok_id(TokenID::TK_FUNCTION) >> funcbody; };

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

    // unop (level 11, prefix): *unop_alt pow_exp. Each operator wraps
    // the operand that follows, right to left.
    static constexpr auto unop_op()
    {
        return op_tok_char('-') | op_tok_id(TokenID::TK_NOT) | op_tok_char('#') | op_tok_char('~');
    }
    RULE(unop_exp) { return *unop_op() >> pow_exp; };

    // The kind of each operator of a level, by its token.
    static BinOpKind mul_kind(const StreamToken& o)
    {
        if (o.id == '*')
            return BinOpKind::Mul;
        if (o.id == '/')
            return BinOpKind::Div;
        if (o.id == static_cast<IDType>(TokenID::TK_IDIV))
            return BinOpKind::FloorDiv;
        return BinOpKind::Mod;
    }
    static BinOpKind add_kind(const StreamToken& o)
    {
        return o.id == '+' ? BinOpKind::Add : BinOpKind::Sub;
    }
    static BinOpKind shift_kind(const StreamToken& o)
    {
        return o.id == static_cast<IDType>(TokenID::TK_SHL) ? BinOpKind::Shl : BinOpKind::Shr;
    }
    static BinOpKind band_kind(const StreamToken&) { return BinOpKind::BAnd; }
    static BinOpKind bxor_kind(const StreamToken&) { return BinOpKind::BXor; }
    static BinOpKind bor_kind(const StreamToken&) { return BinOpKind::BOr; }
    static BinOpKind rel_kind(const StreamToken& o)
    {
        if (o.id == '<')
            return BinOpKind::Lt;
        if (o.id == '>')
            return BinOpKind::Gt;
        if (o.id == static_cast<IDType>(TokenID::TK_LE))
            return BinOpKind::Le;
        if (o.id == static_cast<IDType>(TokenID::TK_GE))
            return BinOpKind::Ge;
        if (o.id == static_cast<IDType>(TokenID::TK_NE))
            return BinOpKind::Ne;
        return BinOpKind::Eq;
    }
    static BinOpKind and_kind(const StreamToken&) { return BinOpKind::And; }
    static BinOpKind or_kind(const StreamToken&) { return BinOpKind::Or; }

    static constexpr auto mul_op()
    {
        return op_tok_char('*') | op_tok_char('/') | op_tok_id(TokenID::TK_IDIV) | op_tok_char('%');
    }
    static constexpr auto add_op() { return op_tok_char('+') | op_tok_char('-'); }
    static constexpr auto concat_op() { return op_tok_id(TokenID::TK_CONCAT); }
    static constexpr auto shift_op()
    {
        return op_tok_id(TokenID::TK_SHL) | op_tok_id(TokenID::TK_SHR);
    }
    static constexpr auto rel_op()
    {
        return op_tok_char('<') | op_tok_char('>') | op_tok_id(TokenID::TK_LE) |
               op_tok_id(TokenID::TK_GE) | op_tok_id(TokenID::TK_NE) | op_tok_id(TokenID::TK_EQ);
    }
    static constexpr auto and_op() { return op_tok_id(TokenID::TK_AND); }
    static constexpr auto or_op() { return op_tok_id(TokenID::TK_OR); }

    // mul/div/floor-div/mod (level 10), add/sub (9).
    RULE(mul_exp) { return unop_exp >> *((mul_op()) >> unop_exp); };
    RULE(add_exp) { return mul_exp >> *((add_op()) >> mul_exp); };
    // concat (level 8, right-assoc): add ('..' concat)?.
    RULE(concat_exp) { return add_exp >> -(concat_op() >> concat_exp); };
    // shifts (7), band (6) / bxor (5) / bor (4), relational (3), and (2) / or (1).
    RULE(shift_exp) { return concat_exp >> *((shift_op()) >> concat_exp); };
    RULE(band_exp) { return shift_exp >> *((op_tok_char('&')) >> shift_exp); };
    RULE(bxor_exp) { return band_exp >> *((op_tok_char('~')) >> band_exp); };
    RULE(bor_exp) { return bxor_exp >> *((op_tok_char('|')) >> bxor_exp); };
    RULE(rel_exp) { return bor_exp >> *((rel_op()) >> bor_exp); };
    RULE(and_exp) { return rel_exp >> *((and_op()) >> rel_exp); };
    RULE(or_exp) { return and_exp >> *((or_op()) >> and_exp); };

    // exp is the top of the ladder: the same value as or_exp.
    RULE(exp) { return or_exp; };

    // =================================================================
    // STATEMENTS (§9)
    // =================================================================
    // block ::= {stat} [retstat]. Skip and Nil results (the empty
    // statement ';') are filtered out here.
    RULE(block) { return *stat >> -retstat; };

    RULE(stat_break) { return tok_id(TokenID::TK_BREAK); };

    RULE(stat_goto) { return tok_id(TokenID::TK_GOTO) >> name_token; };

    RULE(stat_label)
    {
        return tok_id(TokenID::TK_DBCOLON) >> name_token >> tok_id(TokenID::TK_DBCOLON);
    };

    RULE(stat_do) { return tok_id(TokenID::TK_DO) >> block >> tok_id(TokenID::TK_END); };

    RULE(stat_while)
    {
        return tok_id(TokenID::TK_WHILE) >> exp >> tok_id(TokenID::TK_DO) >> block >>
               tok_id(TokenID::TK_END);
    };

    RULE(stat_repeat)
    {
        return tok_id(TokenID::TK_REPEAT) >> block >> tok_id(TokenID::TK_UNTIL) >> exp;
    };

    // if exp then block {elseif exp then block} [else block] end.
    // The keywords produce no value, so the Reducer sees the condition, the
    // body, the (condition, body) pairs and the optional else body.
    RULE(stat_if)
    {
        return (tok_id(TokenID::TK_IF) >> exp >> tok_id(TokenID::TK_THEN) >> block) >>
               *(tok_id(TokenID::TK_ELSEIF) >> exp >> tok_id(TokenID::TK_THEN) >> block) >>
               -(tok_id(TokenID::TK_ELSE) >> block) >> tok_id(TokenID::TK_END);
    };

    // numeric for: for Name '=' exp ',' exp [',' exp] do block end.
    RULE(stat_numfor)
    {
        return tok_id(TokenID::TK_FOR) >> name_token >> tok_char('=') >> exp >> tok_char(',') >>
               exp >> -(tok_char(',') >> exp) >> tok_id(TokenID::TK_DO) >> block >>
               tok_id(TokenID::TK_END);
    };

    // generic for: for namelist in explist do block end.
    RULE(stat_genfor)
    {
        return tok_id(TokenID::TK_FOR) >> namelist >> tok_id(TokenID::TK_IN) >> explist >>
               tok_id(TokenID::TK_DO) >> block >> tok_id(TokenID::TK_END);
    };

    // attrib / attnamelist (§9). attrib ::= '<' Name '>'; the
    // attribute travels as a Name so attnamelist can map it.
    RULE(attrib, AstText) { return tok_char('<') >> name_token >> tok_char('>'); };

    // attnamelist ::= Name attrib {',' Name attrib}. Each Name with
    // its optional attribute is a (AstNode, optional<AstNode>) pair;
    // the whole list is packed into a LocalDecl carrier.
    RULE(attnamelist, LocalDecl)
    {
        return name_token >> -attrib >> *(tok_char(',') >> name_token >> -attrib);
    };

    // local attnamelist ['=' explist]. '=' void -> optional<AstNode>.
    RULE(stat_local)
    {
        return tok_id(TokenID::TK_LOCAL) >> attnamelist >> -(tok_char('=') >> explist);
    };

    // local function Name funcbody. Not desugared here: the parser
    // emits LocalFunction and the lowering pass does the two steps.
    RULE(stat_localfunc)
    {
        return tok_id(TokenID::TK_LOCAL) >> tok_id(TokenID::TK_FUNCTION) >> name_token >> funcbody;
    };

    // function funcname funcbody (§9). funcname ::= Name {'.' Name} [':' Name].
    RULE(funcname, FuncName)
    {
        return name_token >> *(tok_char('.') >> name_token) >> -(tok_char(':') >> name_token);
    };

    RULE(stat_function) { return tok_id(TokenID::TK_FUNCTION) >> funcname >> funcbody; };

    // Assignment versus function-call statement (§9).
    //   stat ::= varlist '=' explist | functioncall
    // varlist = var {',' var}: two or more targets.
    RULE(stat_assign)
    {
        return prefixexp >> +(tok_char(',') >> prefixexp) >> tok_char('=') >> explist;
    };

    // One target: prefixexp '=' explist.
    RULE(stat_assign1) { return prefixexp >> tok_char('=') >> explist; };

    // A function call used as a statement (§9: stat ::= functioncall).
    // The assignment rules above come first and consume any '='. A
    // real Lua compiler would reject a non-call here (a bare `a.b`
    // statement); that lvalue check is a later pass: the prefixexp is
    // wrapped in CallStat whatever it is.
    RULE(stat_call) { return prefixexp; };

    // retstat ::= return [explist] [';']. ';' void -> no trailing param.
    RULE(retstat) { return tok_id(TokenID::TK_RETURN) >> -explist >> -tok_char(';'); };

    // ';' empty statement -> Skip, which block drops.
    RULE(stat_empty) { return tok_char(';'); };

    // stat dispatch (ordered alternation). stat_localfunc before
    // stat_local so `local function` is not read as `local attnamelist`;
    // stat_assign (multi) before stat_assign1 (single) before
    // stat_call so the longest match commits first. All branches yield
    // an AstNode: the rule is transparent.
    RULE(stat)
    {
        return stat_empty | stat_localfunc | stat_local | stat_function | stat_if | stat_while |
               stat_do | stat_repeat | stat_numfor | stat_genfor | stat_break | stat_goto |
               stat_label | stat_assign | stat_assign1 | stat_call;
    };

    // chunk ::= block (§9, verbatim; no explicit EOS in the grammar:
    // full consumption is checked by Parser::parse()).
    RULE(chunk) { return block; };

    PEG_START(chunk);
};

// Map an attribute spelling to the Attrib enum. Attrib::Invalid for an
// unknown one: rejected later by a compile-time check, since an
// unknown attribute is not a parse error.
inline Attrib attrib_of(std::string_view s)
{
    if (s == "const")
        return Attrib::Const;
    if (s == "close")
        return Attrib::Close;
    return Attrib::Invalid;
}

} // namespace parserconv
} // namespace lua
} // namespace ys
