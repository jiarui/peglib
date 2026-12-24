#include "doctest.h"
#include "peglib.h"
#include "lua/ast.h"
#include "lua/ast_print.h"
#include "lua/lex.h"
#include "lua/lex_grammar.h"
#include "lua/parser_grammar.h"

#include <algorithm>
#include <string>
#include <vector>

namespace
{
using ys::lua::AstDocument;
using ys::lua::LexerMode;
using ys::lua::ParserUser;
using ys::lua::StreamToken;
using ys::lua::TextStore;
using ys::lua::TokenID;
using ys::lua::Tokenizer;
using ys::lua::ASTPrinter;
using ys::lua::lexconv::LuaLexer;
using ys::lua::parserconv::LuaParser;
using ys::lua::detail::AstUndoBackend;

template<class CtxT>
std::string err_signature(CtxT& ctx)
{
    auto d = ctx.take_error();
    if (!d)
        return "<none>";
    std::vector<std::string> items;
    for (const auto& item : d->expected())
        items.emplace_back(item.text);
    std::sort(items.begin(), items.end());
    std::string out = std::to_string(d->position()) + ":";
    for (const auto& s : items) {
        out += s;
        out.push_back('|');
    }
    return out;
}

const std::vector<std::string>& lua_samples()
{
    static const std::vector<std::string> samples = {
        "local x = 1 + 2 * 3 - -4; return x",
        "local function f(a, b, ...) return a + b, ... end return f(1, 2)",
        "local t = {a = 1, [2] = 3, 'x', 4, nil}; for i, v in ipairs(t) do t[i] = v end",
        "obj:m('a\\n', \"\\u{41}\", [=[long]=]); local y <const> = 0x1p+2",
        "if a then b() elseif c then d() else while x do break end end ::lbl:: goto lbl",
        "return (function(self, a) return self.x + a end)(obj, 42)",
    };
    return samples;
}

} // namespace

TEST_CASE("yueshi direct: untracked parse_direct AST sexp matches parse_ast_capture on Lua samples")
{
    for (const auto& source : lua_samples()) {
        Tokenizer tokenizer{std::string{source}, LexerMode::capture};
        auto tokens = tokenizer.tokenize_stream();
        REQUIRE(tokens.size() > 1);

        AstDocument cap_doc{tokens.shared_store()};
        peg::Context<StreamToken, ParserUser, peg::diag_none> cctx{
            tokens.tokens(), ParserUser{&tokens.store(), &cap_doc}};
        auto cap = LuaParser::parse_ast_capture(LuaParser::chunk, cctx);
        REQUIRE(cap.has_value());

        AstDocument ddoc{tokens.shared_store()};
        peg::Context<StreamToken, ParserUser, peg::diag_none> dctx{
            tokens.tokens(), ParserUser{&tokens.store(), &ddoc}};
        auto dir = LuaParser::parse_direct(LuaParser::chunk, dctx);
        REQUIRE(dir.has_value());
        CHECK(dctx.mark() == cctx.mark());
        CHECK(ASTPrinter::to_sexp(*dir) == ASTPrinter::to_sexp(*cap));

        peg::Context<StreamToken, ParserUser, peg::diag_none> rctx{
            tokens.tokens(), ParserUser{&tokens.store(), nullptr}};
        CHECK(LuaParser::recognize_direct(rctx) == LuaParser::recognize_capture(cctx));
    }
}

TEST_CASE("yueshi direct: tracked AstDocument rollback leaves no unreachable speculative nodes")
{
    for (const auto& source : lua_samples()) {
        Tokenizer tokenizer{std::string{source}, LexerMode::capture};
        auto tokens = tokenizer.tokenize_stream();
        REQUIRE(tokens.size() > 1);

        AstDocument cap_doc{tokens.shared_store()};
        peg::Context<StreamToken, ParserUser, peg::diag_none> cctx{
            tokens.tokens(), ParserUser{&tokens.store(), &cap_doc}};
        auto cap = LuaParser::parse_ast_capture(LuaParser::chunk, cctx);
        REQUIRE(cap.has_value());

        AstDocument tdoc{tokens.shared_store()};
        peg::Context<StreamToken, ParserUser, peg::diag_none> tctx{
            tokens.tokens(), ParserUser{&tokens.store(), &tdoc}};
        peg::SemanticTransaction<AstUndoBackend> txn{AstUndoBackend{tdoc}};
        auto tr = peg::detail::run_direct_context<peg::DirectDemand::build, LuaParser,
                                                  LuaParser::chunk_tag>(
            tctx, std::move(txn), peg::EmptyDirectStats{});
        REQUIRE(tr.status == peg::DirectMatch::match);
        REQUIRE(tr.value.has_value());
        CHECK(tctx.mark() == cctx.mark());
        CHECK(ASTPrinter::to_sexp(*tr.value) == ASTPrinter::to_sexp(*cap));
        CHECK(tdoc.node_count() == cap_doc.node_count());
    }
}

TEST_CASE("yueshi direct: LuaLexer Build token fields match capture and Drop recognition diagnostics match")
{
    for (const auto& source : lua_samples()) {
        TextStore s1, s2;
        peg::Context<char, TextStore*, peg::diag_none> cctx{source, &s1};
        peg::Context<char, TextStore*, peg::diag_none> dctx{source, &s2};
        auto cap = LuaLexer::parse_ast_capture(cctx);
        auto dir = LuaLexer::parse_direct(dctx);
        REQUIRE(cap.has_value());
        REQUIRE(dir.has_value());
        CHECK(cctx.mark() == dctx.mark());
        CHECK(cap->size() == dir->size());
        for (std::size_t i = 0; i < std::min(cap->size(), dir->size()); ++i) {
            CHECK((*cap)[i].id == (*dir)[i].id);
            CHECK((*cap)[i].start == (*dir)[i].start);
            CHECK((*cap)[i].end == (*dir)[i].end);
        }
    }

    for (const std::string bad : {std::string{"@"}, std::string{"local x = 'unterminated"},
                                 std::string{"if x then"}, std::string{"x = 1 @ y"},
                                 std::string{"\"\\q\""}}) {
        using FullC = peg::Context<char, TextStore*, peg::diag_full>;
        FullC c1{bad}, c2{bad};
        CHECK(LuaLexer::recognize_capture(c1) == LuaLexer::recognize_direct(c2));
        CHECK(c1.mark() == c2.mark());
        CHECK(c1.furthest_failure_pos() == c2.furthest_failure_pos());
        CHECK(err_signature(c1) == err_signature(c2));

        using OneC = peg::Context<char, TextStore*, peg::diag_single>;
        OneC s1{bad}, s2{bad};
        CHECK(LuaLexer::recognize_capture(s1) == LuaLexer::recognize_direct(s2));
        CHECK(s1.mark() == s2.mark());
        CHECK(err_signature(s1) == err_signature(s2));
    }
}

TEST_CASE("yueshi direct: parser full/single diagnostic recognition matches capture")
{
    using Tok = StreamToken;
    auto id = [](TokenID k) { return static_cast<Tok::TokenIDType>(k); };
    auto tok = [](Tok::TokenIDType k) { Tok t; t.id = k; return t; };
    const std::vector<std::vector<Tok>> inputs = {
        {tok(id(TokenID::TK_LOCAL)), tok(id(TokenID::TK_NAME)), tok('='), tok(id(TokenID::TK_EOS))},
        {tok(id(TokenID::TK_IF)), tok(id(TokenID::TK_NAME)), tok('('), tok(id(TokenID::TK_EOS))},
        {tok(id(TokenID::TK_FOR)), tok(id(TokenID::TK_NAME)), tok(id(TokenID::TK_EOS))},
        {tok(id(TokenID::TK_RETURN)), tok(')'), tok(id(TokenID::TK_EOS))},
    };
    for (const auto& in : inputs) {
        peg::Context<Tok, ParserUser, peg::diag_full> c1{in, ParserUser{nullptr, nullptr}},
            c2{in, ParserUser{nullptr, nullptr}};
        CHECK(LuaParser::recognize_capture(c1) == LuaParser::recognize_direct(c2));
        CHECK(c1.mark() == c2.mark());
        CHECK(c1.furthest_failure_pos() == c2.furthest_failure_pos());
        CHECK(err_signature(c1) == err_signature(c2));

        peg::Context<Tok, ParserUser, peg::diag_single> s1{in, ParserUser{nullptr, nullptr}},
            s2{in, ParserUser{nullptr, nullptr}};
        CHECK(LuaParser::recognize_capture(s1) == LuaParser::recognize_direct(s2));
        CHECK(s1.mark() == s2.mark());
        CHECK(err_signature(s1) == err_signature(s2));
    }
}

TEST_CASE("yueshi direct: EscapeError is an immediate action exception under Build")
{
    std::string bad = "\"\\300\"";
    TextStore s1, s2;
    peg::Context<char, TextStore*, peg::diag_none> cctx{bad, &s1};
    peg::Context<char, TextStore*, peg::diag_none> dctx{bad, &s2};
    CHECK_THROWS_AS((void)LuaLexer::parse_ast_capture(cctx), std::exception);
    CHECK_THROWS_AS((void)LuaLexer::parse_direct(dctx), std::exception);
}
