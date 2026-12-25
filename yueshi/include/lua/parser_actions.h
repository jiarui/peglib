#pragma once

// Typed SemanticActions producing yueshi AST nodes from LuaParser's
// RecognitionTable reduction. Carries the 58 action lambdas over
// (Span, body values...) with typed transparent fallback for the 7 rules that
// have no action. CTAD: BasicLuaAstActions actions{m_context};

#include <cstddef>
#include <memory>
#include <optional>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "lua/parser_grammar.h"

namespace ys
{
namespace lua
{
namespace parserconv
{

template<class Tag>
inline constexpr bool kAstActionTag =
    std::is_same_v<Tag, typename LuaParser::nil_tag> ||
    std::is_same_v<Tag, typename LuaParser::true__tag> ||
    std::is_same_v<Tag, typename LuaParser::false__tag> ||
    std::is_same_v<Tag, typename LuaParser::dots_tag> ||
    std::is_same_v<Tag, typename LuaParser::number_tag> ||
    std::is_same_v<Tag, typename LuaParser::literal_string_tag> ||
    std::is_same_v<Tag, typename LuaParser::name_token_tag> ||
    std::is_same_v<Tag, typename LuaParser::explist_tag> ||
    std::is_same_v<Tag, typename LuaParser::namelist_tag> ||
    std::is_same_v<Tag, typename LuaParser::parlist_names_tag> ||
    std::is_same_v<Tag, typename LuaParser::parlist_dots_tag> ||
    std::is_same_v<Tag, typename LuaParser::field_named_tag> ||
    std::is_same_v<Tag, typename LuaParser::field_bracketed_tag> ||
    std::is_same_v<Tag, typename LuaParser::field_positional_tag> ||
    std::is_same_v<Tag, typename LuaParser::fieldlist_tag> ||
    std::is_same_v<Tag, typename LuaParser::tableconstructor_tag> ||
    std::is_same_v<Tag, typename LuaParser::args_paren_tag> ||
    std::is_same_v<Tag, typename LuaParser::primary_parens_tag> ||
    std::is_same_v<Tag, typename LuaParser::suffix_field_tag> ||
    std::is_same_v<Tag, typename LuaParser::suffix_index_tag> ||
    std::is_same_v<Tag, typename LuaParser::suffix_method_tag> ||
    std::is_same_v<Tag, typename LuaParser::prefixexp_tag> ||
    std::is_same_v<Tag, typename LuaParser::funcbody_tag> ||
    std::is_same_v<Tag, typename LuaParser::functiondef_tag> ||
    std::is_same_v<Tag, typename LuaParser::pow_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::unop_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::mul_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::add_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::concat_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::shift_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::band_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::bxor_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::bor_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::rel_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::and_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::or_exp_tag> ||
    std::is_same_v<Tag, typename LuaParser::block_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_break_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_goto_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_label_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_do_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_while_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_repeat_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_if_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_numfor_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_genfor_tag> ||
    std::is_same_v<Tag, typename LuaParser::attrib_tag> ||
    std::is_same_v<Tag, typename LuaParser::attnamelist_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_local_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_localfunc_tag> ||
    std::is_same_v<Tag, typename LuaParser::funcname_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_function_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_assign_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_assign1_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_call_tag> ||
    std::is_same_v<Tag, typename LuaParser::retstat_tag> ||
    std::is_same_v<Tag, typename LuaParser::stat_empty_tag> ||
    std::is_same_v<Tag, typename LuaParser::chunk_tag>;

template<class Tag>
constexpr auto ast_action()
{
    if constexpr (std::is_same_v<Tag, typename LuaParser::nil_tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            return make_ast(c, Nil{bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::true__tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            return make_ast(c, True{bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::false__tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            return make_ast(c, False{bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::dots_tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            return make_ast(c, Vararg{bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::number_tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            const StreamToken& t = c.at(sp.start);
            std::size_t s = bstart(c, sp), e = bend(c, sp);
            if (t.id == static_cast<LuaParser::IDType>(TokenID::TK_INT))
                return make_ast(c, IntLit{t.integer(), s, e});
            return make_ast(c, FltLit{t.floating(), s, e});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::literal_string_tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            return make_ast(c, StrLit{fold_text(c, sp.start), bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::name_token_tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            return make_ast(c, Name{fold_text(c, sp.start), bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::explist_tag>) {
        return [](auto&, peg::Span, std::vector<AstNode> values) -> std::vector<AstNode> {
            return values;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::namelist_tag>) {
        return [](auto&, peg::Span, std::vector<AstNode> names) -> std::vector<AstNode> {
            return names;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::parlist_names_tag>) {
        return [](auto&,
                  peg::Span,
                  std::vector<AstNode> names,
                  std::optional<AstNode> vararg) -> std::vector<AstNode> {
            if (vararg)
                names.push_back(*vararg);
            return names;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::parlist_dots_tag>) {
        return [](auto&, peg::Span, AstNode d) -> std::vector<AstNode> {
            return {d};
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::field_named_tag>) {
        return [](auto& c, peg::Span sp, AstNode nm, AstNode val) -> FieldEntry {
            FieldEntry f;
            f.kind = FieldEntry::Kind::Named;
            f.name = take_name(nm);
            f.value = val;
            f.start = bstart(c, sp);
            f.end = bend(c, sp);
            return f;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::field_bracketed_tag>) {
        return [](auto& c, peg::Span sp, AstNode key, AstNode val) -> FieldEntry {
            FieldEntry f;
            f.kind = FieldEntry::Kind::Bracketed;
            f.key = key;
            f.value = val;
            f.start = bstart(c, sp);
            f.end = bend(c, sp);
            return f;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::field_positional_tag>) {
        return [](auto& c, peg::Span sp, AstNode val) -> FieldEntry {
            FieldEntry f;
            f.kind = FieldEntry::Kind::Positional;
            f.value = val;
            f.start = bstart(c, sp);
            f.end = bend(c, sp);
            return f;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::fieldlist_tag>) {
        return [](auto&,
                  peg::Span,
                  FieldEntry first,
                  std::vector<FieldEntry> rest) -> std::vector<FieldEntry> {
            return list_of(first, std::move(rest));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::tableconstructor_tag>) {
        return [](auto& c, peg::Span sp, std::optional<std::vector<FieldEntry>> fields) -> AstNode {
            TableCtor t;
            if (fields)
                t.fields = std::move(*fields);
            t.start = bstart(c, sp);
            t.end = bend(c, sp);
            return make_ast(c, std::move(t));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::args_paren_tag>) {
        return [](auto& c, peg::Span sp, std::optional<std::vector<AstNode>> arglist) -> AstNode {
            Call node;
            if (arglist)
                node.args = std::move(*arglist);
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::primary_parens_tag>) {
        return [](auto& c, peg::Span sp, AstNode e) -> AstNode {
            Paren node;
            node.exp = e;
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::suffix_field_tag>) {
        return [](auto& c, peg::Span sp, AstNode nm) -> AstNode {
            Field node;
            node.name = take_name(nm); // no leading dot; printer adds it
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::suffix_index_tag>) {
        return [](auto& c, peg::Span sp, AstNode key) -> AstNode {
            Index node;
            node.key = key;
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::suffix_method_tag>) {
        return [](auto& c, peg::Span sp, AstNode nm, AstNode argsnode) -> AstNode {
            MethodCall node;
            node.method = take_name(nm); // no colon; printer adds it
            if (holds<Call>(argsnode)) {
                node.args = std::move(get<Call>(argsnode).args);
            } else {
                node.args.emplace_back(argsnode);
            }
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::prefixexp_tag>) {
        return [](auto& c, peg::Span sp, AstNode first, std::vector<AstNode> rest) -> AstNode {
            AstNode acc = std::move(first);
            for (auto& r : rest) {
                if (holds<Field>(r)) {
                    get<Field>(r).obj = acc;
                    acc = std::move(r);
                } else if (holds<Index>(r)) {
                    get<Index>(r).obj = acc;
                    acc = std::move(r);
                } else if (holds<MethodCall>(r)) {
                    get<MethodCall>(r).obj = acc;
                    acc = std::move(r);
                } else if (holds<Call>(r)) {
                    // args_paren -> a Call with func empty: fill it.
                    get<Call>(r).func = acc;
                    acc = std::move(r);
                } else {
                    // tableconstructor or literal_string (from args): the
                    // whole value is the single argument of a fresh Call
                    // whose function is the value so far.
                    Call node;
                    node.func = acc;
                    node.args.push_back(r);
                    node.start = bstart(c, sp);
                    node.end = bend(c, sp);
                    acc = make_ast(c, std::move(node));
                }
            }
            return acc;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::funcbody_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  std::optional<std::vector<AstNode>> parlist,
                  AstNode bodynode) -> FuncBody {
            FuncBody fb;
            if (parlist) {
                fb.params.reserve(parlist->size());
                for (auto& box : *parlist) {
                    Param p;
                    if (holds<Name>(box)) {
                        p.kind = Param::Kind::Name;
                        p.name = take_name(box);
                    } else {
                        p.kind = Param::Kind::Vararg;
                    }
                    p.start = box->start();
                    p.end = box->end();
                    fb.params.push_back(std::move(p));
                }
            }
            fb.body = bodynode;
            fb.start = bstart(c, sp);
            fb.end = bend(c, sp);
            return fb;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::functiondef_tag>) {
        return [](auto& c, peg::Span sp, FuncBody body) -> AstNode {
            FuncDef fd;
            fd.body = std::move(body);
            fd.start = bstart(c, sp);
            fd.end = bend(c, sp);
            return make_ast(c, std::move(fd));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::pow_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode lhs,
                  std::optional<std::tuple<StreamToken, AstNode>> rhs) -> AstNode {
            if (!rhs)
                return lhs;
            return binary(c, sp, BinOpKind::Pow, std::move(lhs), std::get<1>(std::move(*rhs)));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::unop_exp_tag>) {
        return [](auto& c, peg::Span sp, std::vector<StreamToken> ops, AstNode operand) -> AstNode {
            return unary_chain(c, sp, std::move(ops), std::move(operand));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::mul_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::mul_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::add_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::add_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::concat_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode lhs,
                  std::optional<std::tuple<StreamToken, AstNode>> rhs) -> AstNode {
            if (!rhs)
                return lhs;
            return binary(c, sp, BinOpKind::Concat, std::move(lhs), std::get<1>(std::move(*rhs)));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::shift_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::shift_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::band_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::band_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::bxor_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::bxor_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::bor_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::bor_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::rel_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::rel_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::and_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::and_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::or_exp_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<std::tuple<StreamToken, AstNode>> rest) -> AstNode {
            return left_assoc(c, sp, first, std::move(rest), LuaParser::or_kind);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::block_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  std::vector<AstNode> stats,
                  std::optional<AstNode> ret) -> AstNode {
            Block b;
            b.stmts = std::move(stats);
            const bool append_ret = ret && !holds<Skip>(*ret) && !holds<Nil>(*ret);
            if (append_ret)
                b.stmts.reserve(b.stmts.size() + 1);
            auto out = b.stmts.begin();
            for (auto in = b.stmts.begin(); in != b.stmts.end(); ++in) {
                if (holds<Skip>(*in) || holds<Nil>(*in))
                    continue;
                if (out != in)
                    *out = std::move(*in);
                ++out;
            }
            b.stmts.erase(out, b.stmts.end());
            if (append_ret)
                b.stmts.emplace_back(std::move(*ret));
            b.start = bstart(c, sp);
            b.end = bend(c, sp);
            return make_ast(c, std::move(b));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_break_tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            return make_ast(c, Break{bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_goto_tag>) {
        return [](auto& c, peg::Span sp, AstNode nm) -> AstNode {
            return make_ast(c, Goto{take_name(nm), bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_label_tag>) {
        return [](auto& c, peg::Span sp, AstNode nm) -> AstNode {
            return make_ast(c, Label{take_name(nm), bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_do_tag>) {
        return [](auto& c, peg::Span sp, AstNode body) -> AstNode {
            Do node;
            node.body = body;
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_while_tag>) {
        return [](auto& c, peg::Span sp, AstNode cond, AstNode body) -> AstNode {
            While node;
            node.cond = cond;
            node.body = body;
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_repeat_tag>) {
        return [](auto& c, peg::Span sp, AstNode body, AstNode cond) -> AstNode {
            Repeat node;
            node.body = body;
            node.cond = cond;
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_if_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode cond0,
                  AstNode body0,
                  std::vector<std::tuple<AstNode, AstNode>> elseifs,
                  std::optional<AstNode> else_block) -> AstNode {
            If node;
            node.branches.reserve(elseifs.size() + 1);
            node.branches.emplace_back(cond0, body0);
            for (auto& [cond, body] : elseifs)
                node.branches.emplace_back(cond, body);
            if (else_block)
                node.else_body = *else_block;
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_numfor_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode varnm,
                  AstNode init,
                  AstNode limit,
                  std::optional<AstNode> step,
                  AstNode body) -> AstNode {
            NumericFor node;
            node.var = take_name(varnm);
            node.init = init;
            node.limit = limit;
            if (step)
                node.step = *step;
            node.body = body;
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_genfor_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  std::vector<AstNode> names,
                  std::vector<AstNode> exprs,
                  AstNode body) -> AstNode {
            GenericFor node;
            node.names.reserve(names.size());
            for (auto& name : names)
                node.names.push_back(take_name(name));
            node.exprs = std::move(exprs);
            node.body = body;
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::attrib_tag>) {
        return [](auto&, peg::Span, AstNode nm) -> AstText {
            return take_name(nm);
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::attnamelist_tag>) {
        return [](auto&,
                  peg::Span,
                  AstNode first_nm,
                  std::optional<AstText> first_attr,
                  std::vector<std::tuple<AstNode, std::optional<AstText>>> rest) -> LocalDecl {
            LocalDecl carrier;
            carrier.names.reserve(rest.size() + 1);
            carrier.attribs.reserve(rest.size() + 1);
            carrier.names.push_back(take_name(first_nm));
            if (first_attr) {
                Attrib a = attrib_of(first_attr->view());
                carrier.attribs.push_back(a);
                if (a == Attrib::Invalid)
                    carrier.invalid_attr_names.push_back(*first_attr);
            } else {
                carrier.attribs.push_back(Attrib::None);
            }
            for (auto& [nm, attr] : rest) {
                carrier.names.push_back(take_name(nm));
                if (attr) {
                    Attrib a = attrib_of(attr->view());
                    carrier.attribs.push_back(a);
                    if (a == Attrib::Invalid)
                        carrier.invalid_attr_names.push_back(*attr);
                } else {
                    carrier.attribs.push_back(Attrib::None);
                }
            }
            return carrier;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_local_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  LocalDecl node,
                  std::optional<std::vector<AstNode>> values) -> AstNode {
            if (values)
                node.values = std::move(*values);
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_localfunc_tag>) {
        return [](auto& c, peg::Span sp, AstNode nm, FuncBody body) -> AstNode {
            LocalFunction node;
            node.name = take_name(nm);
            node.body = std::move(body);
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::funcname_tag>) {
        return [](auto&,
                  peg::Span,
                  AstNode base,
                  std::vector<AstNode> dotted,
                  std::optional<AstNode> method) -> FuncName {
            FuncName fn;
            fn.fields.reserve(dotted.size() + 1);
            fn.fields.push_back(take_name(base));
            for (auto& nm : dotted)
                fn.fields.push_back(take_name(nm));
            if (method)
                fn.method = take_name(*method);
            return fn;
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_function_tag>) {
        return [](auto& c, peg::Span sp, FuncName fnname, FuncBody body) -> AstNode {
            FuncStat node;
            node.name = std::move(fnname);
            node.body = std::move(body);
            // §3.4.11 sugar: `function a.b:c (...) body end` gets an
            // implicit `self` parameter (the receiver).
            if (node.name.method) {
                Param self;
                self.kind = Param::Kind::Name;
                self.name = doc_add_text(c, "self");
                node.body.params.insert(node.body.params.begin(), std::move(self));
            }
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_assign_tag>) {
        return [](auto& c,
                  peg::Span sp,
                  AstNode first,
                  std::vector<AstNode> more,
                  std::vector<AstNode> values) -> AstNode {
            Assign a;
            a.targets.reserve(more.size() + 1);
            a.targets.emplace_back(first);
            for (auto& v : more)
                a.targets.emplace_back(v);
            a.values = std::move(values);
            a.start = bstart(c, sp);
            a.end = bend(c, sp);
            return make_ast(c, std::move(a));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_assign1_tag>) {
        return [](auto& c, peg::Span sp, AstNode target, std::vector<AstNode> values) -> AstNode {
            Assign a;
            a.targets.emplace_back(target);
            a.values = std::move(values);
            a.start = bstart(c, sp);
            a.end = bend(c, sp);
            return make_ast(c, std::move(a));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_call_tag>) {
        return [](auto& c, peg::Span sp, AstNode call) -> AstNode {
            CallStat cs;
            cs.call = call;
            cs.start = bstart(c, sp);
            cs.end = bend(c, sp);
            return make_ast(c, std::move(cs));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::retstat_tag>) {
        return [](auto& c, peg::Span sp, std::optional<std::vector<AstNode>> values) -> AstNode {
            Return r;
            if (values)
                r.values = std::move(*values);
            r.start = bstart(c, sp);
            r.end = bend(c, sp);
            return make_ast(c, std::move(r));
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::stat_empty_tag>) {
        return [](auto& c, peg::Span sp) -> AstNode {
            return make_ast(c, Skip{bstart(c, sp), bend(c, sp)});
        };
    } else if constexpr (std::is_same_v<Tag, typename LuaParser::chunk_tag>) {
        return [](auto& c, peg::Span sp, AstNode bodynode) -> AstNode {
            Chunk node; // not `chunk`: that is this rule's own handle
            node.body = std::move(get<Block>(bodynode));
            node.start = bstart(c, sp);
            node.end = bend(c, sp);
            return make_ast(c, std::move(node));
        };
    } else {
        static_assert(kAstActionTag<Tag>, "peglib: ast_action called for non-ACT tag");
    }
}

} // namespace parserconv

namespace lua_ast_detail
{

template<class Ctx, class Tag, class... Args>
consteval bool ast_act_callable()
{
    if constexpr (!parserconv::kAstActionTag<Tag>) {
        return false;
    } else {
        using F = std::remove_cvref_t<decltype(parserconv::ast_action<Tag>())>;
        return std::is_invocable_v<const F&, Ctx&, peg::Span, Args&&...> ||
               std::is_invocable_v<const F&, peg::Span, Args&&...> ||
               std::is_invocable_v<const F&, Args&&...>;
    }
}

template<class Tag, class... Args>
consteval bool ast_rule_reduce_allowed()
{
    if constexpr (parserconv::kAstActionTag<Tag>) {
        return true;
    } else {
        return sizeof...(Args) == 1;
    }
}

} // namespace lua_ast_detail

template<class Ctx>
struct BasicLuaAstActions
{
    using grammar_type = parserconv::LuaParser;
    using input_context_type = Ctx;

    Ctx* input;

    std::size_t reduce_calls = 0;

    explicit BasicLuaAstActions(Ctx& c) noexcept : input{std::addressof(c)} {}

    // result_type supplies the static AstNode seed; RULE(name, T) declared
    // anchors on non-AstNode rules take precedence over this seed.
    template<class Tag>
    struct ActReducer
    {
        using result_type = AstNode;

        BasicLuaAstActions* owner;

        template<class... Args>
            requires(lua_ast_detail::ast_rule_reduce_allowed<Tag, Args...>() &&
                     (!parserconv::kAstActionTag<Tag> ||
                      lua_ast_detail::ast_act_callable<Ctx, Tag, Args...>()))
        auto operator()(peg::Span sp, Args&&... args) const
        {
            ++owner->reduce_calls;
            if constexpr (!parserconv::kAstActionTag<Tag>) {
                return (std::forward<Args>(args), ...);
            } else {
                auto act = parserconv::ast_action<Tag>();
                using F = std::remove_cvref_t<decltype(act)>;
                if constexpr (std::is_invocable_v<const F&, Ctx&, peg::Span, Args&&...>) {
                    return act(*owner->input, sp, std::forward<Args>(args)...);
                } else if constexpr (std::is_invocable_v<const F&, peg::Span, Args&&...>) {
                    return act(sp, std::forward<Args>(args)...);
                } else {
                    return act(std::forward<Args>(args)...);
                }
            }
        }
    };

    template<class Tag>
    ActReducer<Tag> reducer(Tag) noexcept
    {
        return ActReducer<Tag>{this};
    }
};

} // namespace lua
} // namespace ys
