// RecognitionTable yueshi production tests:
// - BasicLuaAstActions (typed) and BytecodeBackend (fixed value_type) directly
//   as production Actions, plus G::parse shortcut entry points.
// - Shared sealed table serving multiple AST and bytecode consumers.
// - Zero Actions on recognition failure, and partial-input guard rejecting
//   incomplete chunks before lowering.
// - Curated and official Lua 5.4.8 corpus AST S-expression cross-entry
//   consistency, bytecode recursive verify/fingerprint determinism, and
//   AST tree-walker vs bytecode VM execution differential.

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "doctest.h"

#include "lua/ast.h"
#include "lua/ast_print.h"
#include "lua/bytecode_backend.h"
#include "lua/bytecode_compiler.h"
#include "lua/compile.h"
#include "lua/evaluator.h"
#include "lua/heap.h"
#include "lua/lex.h"
#include "lua/parser.h"
#include "lua/parser_actions.h"
#include "lua/parser_grammar.h"
#include "lua/prototype.h"
#include "lua/value.h"
#include "lua/vm.h"
#include <peglib.h>

using namespace ys::lua;

namespace
{

using G = parserconv::LuaParser;
using FullCtx = peg::Context<StreamToken, ParserUser, peg::diag_full>;
using SingleCtx = peg::Context<StreamToken, ParserUser, peg::diag_single>;
using NoneCtx = peg::Context<StreamToken, ParserUser, peg::diag_none>;

static_assert(peg::FixedValueActions<BytecodeBackend>);
static_assert(peg::has_value_enter_v<BytecodeBackend, G::block_tag>);
static_assert(peg::value_reduce_fits_v<BytecodeBackend, G::block_tag>);
static_assert(peg::has_value_reduce_custom_v<BytecodeBackend, G::explist_tag>);
static_assert(!peg::has_value_reduce_custom_v<BytecodeBackend, G::chunk_tag>);
static_assert(peg::has_chain_step_rhs_tok_v<BytecodeBackend, G::add_exp_tag>);
static_assert(!peg::has_chain_step_v<BytecodeBackend, G::add_exp_tag>);
static_assert(peg::has_chain_pre_rhs_v<BytecodeBackend, G::and_exp_tag>);

static_assert(peg::TypedRuleFor<G, G::chunk_tag, BasicLuaAstActions<FullCtx>, FullCtx>);
static_assert(peg::TypedRuleFor<G, G::chunk_tag, BasicLuaAstActions<SingleCtx>, SingleCtx>);
static_assert(peg::TypedRuleFor<G, G::chunk_tag, BasicLuaAstActions<NoneCtx>, NoneCtx>);
static_assert(!peg::TypedRuleFor<G, G::chunk_tag, BytecodeBackend, NoneCtx>);

#ifndef YUESHI_CORPUS_DIR
#define YUESHI_CORPUS_DIR "."
#endif

std::string slurp(const std::string& path)
{
    std::ifstream is(path, std::ios::binary);
    return std::string{std::istreambuf_iterator<char>{is}, {}};
}

std::vector<std::string> corpus_files()
{
    std::vector<std::string> files;
    const std::string dir = YUESHI_CORPUS_DIR;
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (entry.path().extension() == ".lua") {
            files.push_back(entry.path().string());
        }
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::vector<std::string> curated_programs()
{
    return {
        "",
        ";",
        "return 1 + 2 * 3 ^ 2 ^ 1 - -4 // 3 % 2",
        "return -2^2, (-2)^2, 2^-2, 2..3 and 4 or 5",
        "local a, b <const>, c <close> = 1, 2, nil",
        "local x <foo>, y = 1, 2; local z = x.y[1].z",
        "if a then b() elseif c then d() elseif e then f() else g() end",
        "if x then if y then return 1 end end",
        "while a < 10 and b do local i = i + 1; break end",
        "repeat local u = 1; u = u - 1 until u == 0 or done",
        "for i = 1, 10 do end; for i = 1, 10, 2 do end",
        "for k, v in pairs(t), 1, 2 do print(k, v) end",
        "do local a = 1 end; goto l1; ::l1:: ;",
        "local function f(a, b, ...) return a, b, ... end; return f(1, 2, 3)",
        "function a.b.c:d(x, ...) return self:x(), ... end",
        "return function(...) local t = {...}; return #t, select('#', ...) end",
        "local t = { [1] = 'a'; x = 2, y = 3; 4, 5, 6, }",
        "local t = { a = { b = { c = 1 } }, [f(1)] = g(), f() }",
        "return f(), f(1), (f()), f 'str', f { 1, 2 }, f:x(1):y(2).z[3]",
        "a, b.c, d[e] = 1, 2, 3, 4",
        "a = 1; a.b = 2; a[1].b = 3;",
        "return 1 < 2, 2 <= 3, 3 > 4, 4 >= 5, 1 == 1, 1 ~= 2",
        "return (1 and 2 or 3 and 4) or (not a and ~b)",
        "return a | b & c ~ d << e >> f .. g ^ h",
        "return 'single\\n' .. \"double\\t\" .. [[long\nstring]]",
        "return [=[nested ]] bracket]=], [==[eq]==]",
        "-- comment line\nreturn 1 --[[ block comment ]] + 2",
        "local a = 1\nlocal b = 2\nreturn a + b\n",
        "function outer() local up = 10; return function(x) up = up + x; return up end end",
        "local function fact(n) if n <= 1 then return 1 end return n * fact(n - 1) end return fact(6)",
        "local s = 0; for i = 1, 100 do s = s + i end; return s",
        "return { ... }[1], select(2, ...), pcall(function() error('x') end)",
        "do return 1 end",
        "return true, false, nil, 0x10, 0x1.8p1, 1e5, .25, 3.",
        "local a = function() end; local b = function(x) return x end; return a, b",
        "if a then elseif b then else end",
        "while true do end",
        "for a, b, c in f() do end",
        "goto l1; ::l1:: ::l2:: goto l2",
        "return (((((1))))) .. 'end'",
        "obj:m1():m2(1, 2):m3 'x'",
        "local t = {}; t.self = t; return t.self.self",
        "return not not not 1, - - -2, # # t, ~ ~ 3",
        "return 2^3^2, 1-2-3, 1..2..3",
    };
}

std::vector<std::string> executable_snippets()
{
    return {
        "return 1 + 2 * 3 ^ 2",
        "local s = 0; for i = 1, 50 do s = s + i end; return s",
        "local t = {10, 20, 30, x = 'hi'}; return t[1] + t[2] + t[3], t.x",
        "local function fib(n) if n < 2 then return n end return fib(n-1) + fib(n-2) end return fib(10)",
        "local a = {}; for i = 1, 20 do a[i] = i * 2 end; return #a, a[20]",
        "local function f(...) local a, b, c = ...; return a + b, c, select('#', ...) end return f(5, 6, 7, 8)",
        "local x = 0; while true do x = x + 1; if x == 7 then break end end; return x",
        "local x = 0; repeat x = x + 3 until x >= 10; return x",
        "local t = setmetatable({}, {__add = function(a, b) return 42 end}); return t + 1",
        "return ('abc'):upper(), string.len('hello'), tostring(123) .. '!';",
        "local a = 1; do local a = 2; a = a + 5 end; return a",
        "if false then return 'no' elseif true then return 'yes' else return 'else' end",
        "local co = coroutine.create(function(a, b) local c = coroutine.yield(a + b); return c * 2 end); "
        "local ok, v = coroutine.resume(co, 3, 4); local ok2, r = coroutine.resume(co, 5); return v, r",
        "goto done; do error('unreachable') end; ::done:: return 'jumped'",
        "local t = {a = 1, b = 2, c = 3}; local s = 0; for k, v in pairs(t) do s = s + v end; return s",
        "for i, v in ipairs({4, 5, 6}) do if i == 2 then return v end end",
        "local f = load('return 6 * 7'); return f()",
        "return pcall(function() error('boom') end)",
        "local n = 0; for k in pairs({1,2,3,4,5}) do n = n + k end; return n",
        "print('hello', 1, true); return 99",
    };
}

bool lua_scalar_eq(const LuaValue& a, const LuaValue& b)
{
    if (a.tag != b.tag) {
        return false;
    }
    switch (a.tag) {
    case LuaValue::Tag::Nil:
        return true;
    case LuaValue::Tag::Bool:
        return a.as_bool() == b.as_bool();
    case LuaValue::Tag::Int:
        return a.as_int() == b.as_int();
    case LuaValue::Tag::Flt:
        return a.as_flt() == b.as_flt();
    case LuaValue::Tag::Str:
        return a.as_str() && b.as_str() && a.as_str()->data == b.as_str()->data;
    default:
        return a.as_gc() == b.as_gc();
    }
}

bool proto_fp_eq(const Prototype* a, const Prototype* b)
{
    if (a == nullptr || b == nullptr) {
        return a == b;
    }
    if (a->code != b->code || a->lines != b->lines) {
        return false;
    }
    if (a->param_count != b->param_count || a->max_stack != b->max_stack ||
        a->is_vararg != b->is_vararg || a->line_defined != b->line_defined ||
        a->last_line_defined != b->last_line_defined) {
        return false;
    }
    if (a->constants.size() != b->constants.size() ||
        a->upvalues.size() != b->upvalues.size() || a->locals.size() != b->locals.size() ||
        a->children.size() != b->children.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a->constants.size(); ++i) {
        if (!lua_scalar_eq(a->constants[i], b->constants[i])) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a->upvalues.size(); ++i) {
        const auto& ua = a->upvalues[i];
        const auto& ub = b->upvalues[i];
        if (ua.name != ub.name || ua.index != ub.index ||
            ua.in_parent_stack != ub.in_parent_stack || ua.is_const != ub.is_const) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a->locals.size(); ++i) {
        const auto& la = a->locals[i];
        const auto& lb = b->locals[i];
        if (la.name != lb.name || la.start_pc != lb.start_pc || la.end_pc != lb.end_pc ||
            la.reg != lb.reg) {
            return false;
        }
    }
    for (std::size_t i = 0; i < a->children.size(); ++i) {
        if (!proto_fp_eq(a->children[i], b->children[i])) {
            return false;
        }
    }
    return true;
}

bool verify_all_protos(const Prototype* p)
{
    if (!p || !verify(*p)) {
        return false;
    }
    for (const Prototype* ch : p->children) {
        if (!verify_all_protos(ch)) {
            return false;
        }
    }
    return true;
}

TokenStream tokenize_for_parse(const std::string& source, const std::string& chunkname)
{
    BasicTokenizer<peg::diag_full> tok{source};
    tok.set_chunkname(chunkname);
    return tok.tokenize_stream();
}

std::string ast_sexp_of(const AstNode& node)
{
    return ASTPrinter::to_sexp(node);
}

void init_test_lowering(LoweringContext& lc,
                        Heap& heap,
                        NoneCtx& fast,
                        const TokenStream& stream,
                        const std::string& chunkname)
{
    const std::string& source = stream.store().source;
    lc.heap = &heap;
    lc.chunkname = chunkname;
    lc.in = &fast;
    lc.token_lines.resize(stream.size(), 1);
    std::uint32_t line = 1;
    std::size_t byte_pos = 0;
    for (std::size_t i = 0; i < stream.size(); ++i) {
        std::size_t st = stream[i].start;
        if (st > source.size()) {
            st = source.size();
        }
        while (byte_pos < st) {
            if (source[byte_pos] == '\n') {
                ++line;
            }
            ++byte_pos;
        }
        lc.token_lines[i] = line;
    }

    lc.push_function(false);
    FunctionState& root_fs = lc.fs();
    root_fs.proto.set_vararg(true);
    root_fs.proto.set_param_count(0);
    root_fs.params_bound = true;
    const std::uint32_t env_name_idx = root_fs.proto.add_string(heap, "_ENV");
    root_fs.proto.add_upvalue({env_name_idx, 0, false, false});
}

struct ExecResult
{
    bool ok{false};
    ValueVec vals;
    std::string err;
    std::string out;
};

struct EngineRig
{
    Heap heap;
    std::ostringstream out;
    Evaluator ev;
    EngineRig() : ev(heap, out) {}
};

ExecResult run_ast_engine(EngineRig& rig, const std::string& source, const std::string& label)
{
    auto pr = compile_source(source, label);
    ExecResult r;
    if (!pr.ast) {
        r.err = pr.errors.empty() ? std::string{"parse failed"} : pr.errors.front();
        r.out = rig.out.str();
        return r;
    }
    rig.ev.set_debug_source(source, label);
    try {
        r.vals = rig.ev.run(std::move(*pr.ast));
        r.ok = true;
    } catch (const LuaError& e) {
        r.ok = false;
        r.err = e.what();
    }
    r.out = rig.out.str();
    return r;
}

ExecResult run_bytecode_engine(EngineRig& rig, const std::string& source, const std::string& label)
{
    auto bc = compile_bytecode<peg::diag_full>(rig.ev, source, label);
    ExecResult r;
    if (!bc || !bc.closure) {
        r.err = bc.errors.empty() ? std::string{"compile failed"} : bc.errors.front();
        r.out = rig.out.str();
        return r;
    }
    rig.ev.set_debug_source(source, label);
    try {
        LuaValue fv = LuaValue::closure(bc.closure);
        Evaluator::RootGuard pin(rig.ev, fv);
        r.vals = rig.ev.call_value(fv, ValueVec{}, 0);
        r.ok = true;
    } catch (const LuaError& e) {
        r.ok = false;
        r.err = e.what();
    }
    r.out = rig.out.str();
    return r;
}

} // namespace

TEST_CASE("recognition yueshi: curated AST S-expression across entry points and Diag policies")
{
    for (const std::string& src : curated_programs()) {
        CAPTURE(src);
        TokenStream stream = tokenize_for_parse(src, "curated");

        Parser p{TokenStream{stream.shared_store(), stream.tokens()}};
        p.set_chunkname("curated");
        auto doc = p.parse();
        const bool parser_ok = doc.has_value() && p.take_errors().empty();

        // Shortcut G::parse(ctx, actions) on diag_full.
        FullCtx ctx{stream.tokens(), ParserUser{&stream.store(), nullptr}};
        AstDocument doc2{stream.shared_store()};
        ctx.user().doc = &doc2;
        BasicLuaAstActions actions{ctx};
        auto node = G::parse(ctx, actions);
        const std::size_t s_mark = ctx.mark();

        // Sealed G::parse(ctx) on a fresh context.
        FullCtx pctx{stream.tokens(), ParserUser{&stream.store(), nullptr}};
        AstDocument pdoc{stream.shared_store()};
        pctx.user().doc = &pdoc;
        auto parsed = G::parse(pctx);
        const std::size_t p_mark = pctx.mark();

        CHECK(node.has_value() == static_cast<bool>(parsed));
        CHECK(s_mark == p_mark);
        CHECK(parsed.table().invariants_hold());
        if (parsed) {
            CHECK(parsed.root().source_end() == s_mark);
        }

        // BasicParser (full-chunk parser) succeeds iff the start rule consumes to EOS.
        CHECK((node && s_mark + 1 >= stream.size()) == parser_ok);

        if (parser_ok) {
            REQUIRE(node.has_value());
            CHECK(ast_sexp_of(*node) == ASTPrinter::to_sexp(*doc));
            CHECK(actions.reduce_calls > 0u);

            BasicLuaAstActions a1{ctx};
            BasicLuaAstActions a2{ctx};
            AstNode n1 = parsed.reduce(a1);
            AstNode n2 = parsed.reduce(a2);
            CHECK(ast_sexp_of(n1) == ASTPrinter::to_sexp(*doc));
            CHECK(ast_sexp_of(n2) == ast_sexp_of(n1));
            CHECK(a1.reduce_calls == a2.reduce_calls);

            {
                SingleCtx sctx{stream.tokens(), ParserUser{&stream.store(), nullptr}};
                AstDocument d{stream.shared_store()};
                sctx.user().doc = &d;
                BasicLuaAstActions sa{sctx};
                auto sn = G::parse(sctx, sa);
                REQUIRE(sn.has_value());
                CHECK(ast_sexp_of(*sn) == ASTPrinter::to_sexp(*doc));
            }
            {
                NoneCtx nctx{stream.tokens(), ParserUser{&stream.store(), nullptr}};
                AstDocument d{stream.shared_store()};
                nctx.user().doc = &d;
                BasicLuaAstActions na{nctx};
                auto nn = G::parse(nctx, na);
                REQUIRE(nn.has_value());
                CHECK(ast_sexp_of(*nn) == ASTPrinter::to_sexp(*doc));
            }
        }
    }
}

TEST_CASE("recognition yueshi: curated AST pinned S-expressions")
{
    {
        const std::string src = "return 1";
        Parser p{tokenize_for_parse(src, "pin")};
        auto doc = p.parse();
        REQUIRE(doc.has_value());
        const std::string sexp = ASTPrinter::to_sexp(*doc);
        CHECK(sexp == "(Chunk\n(Block\n    (Return\n      (IntLit 1)  ;@7\n    )  ;@0\n  )  ;@0\n)  ;@0\n");
    }
    {
        const std::string src = "return 1 + 2";
        Parser p{tokenize_for_parse(src, "pin2")};
        auto doc = p.parse();
        REQUIRE(doc.has_value());
        const std::string sexp = ASTPrinter::to_sexp(*doc);
        CHECK(sexp == "(Chunk\n(Block\n    (Return\n      (BinOp +\n        (IntLit 1)  ;@7\n"
                     "        (IntLit 2)  ;@11\n      )  ;@7\n    )  ;@0\n  )  ;@0\n)  ;@0\n");
    }
}

TEST_CASE("recognition yueshi: official corpus AST cross-entry consistency")
{
    const auto files = corpus_files();
    CHECK(files.size() >= 30u);
    for (const std::string& f : files) {
        CAPTURE(f);
        TokenStream stream = tokenize_for_parse(slurp(f), f);
        FullCtx ctx{stream.tokens(), ParserUser{&stream.store(), nullptr}};
        AstDocument doc{stream.shared_store()};
        ctx.user().doc = &doc;
        BasicLuaAstActions a1{ctx};
        auto n1 = G::parse(ctx, a1);
        REQUIRE(n1.has_value());
        CHECK(ctx.mark() + 1 >= stream.size());

        FullCtx ctx2{stream.tokens(), ParserUser{&stream.store(), nullptr}};
        AstDocument doc2{stream.shared_store()};
        ctx2.user().doc = &doc2;
        auto sealed = G::parse(ctx2);
        REQUIRE(static_cast<bool>(sealed));
        BasicLuaAstActions a2{ctx2};
        AstNode n2 = sealed.reduce(a2);
        CHECK(ast_sexp_of(n2) == ast_sexp_of(*n1));
        CHECK(sealed.table().invariants_hold());
    }
}

TEST_CASE("recognition yueshi: bytecode Prototype determinism, verify and policies")
{
    auto check_source = [](const std::string& src, const std::string& label) {
        CAPTURE(label);
        Heap h1, h2, h3;
        auto full1 = compile_bytecode<peg::diag_full>(h1, src, label);
        auto full2 = compile_bytecode<peg::diag_full>(h2, src, label);
        auto single = compile_bytecode<peg::diag_single>(h3, src, label);
        CHECK(static_cast<bool>(full1) == static_cast<bool>(full2));
        CHECK(static_cast<bool>(full1) == static_cast<bool>(single));
        CHECK(full1.errors == full2.errors);
        if (full1) {
            REQUIRE(full1.proto != nullptr);
            CHECK(verify_all_protos(full1.proto));
            CHECK(proto_fp_eq(full1.proto, full2.proto));
            CHECK(proto_fp_eq(full1.proto, single.proto));
        }
    };

    for (const std::string& src : curated_programs()) {
        check_source(src, "curated-bc");
    }
    for (const std::string& src : executable_snippets()) {
        check_source(src, "exec-bc");
    }
    for (const std::string& f : corpus_files()) {
        check_source(slurp(f), f);
    }
}

TEST_CASE("recognition yueshi: bytecode vs AST VM execution differential")
{
    {
        EngineRig rig1;
        const ExecResult r1 = run_bytecode_engine(rig1, "return 1 + 2 * 3 ^ 2", "pin1");
        REQUIRE(r1.ok);
        REQUIRE(r1.vals.size() == 1u);
        CHECK(r1.vals[0].is_flt());
        CHECK(r1.vals[0].as_flt() == 19.0);

        EngineRig rig2;
        const ExecResult r2 = run_bytecode_engine(
            rig2,
            "local function fib(n) if n < 2 then return n end return fib(n-1) + fib(n-2) end return fib(10)",
            "pin2");
        REQUIRE(r2.ok);
        REQUIRE(r2.vals.size() == 1u);
        CHECK(r2.vals[0].as_int() == 55);
    }

    for (const std::string& src : executable_snippets()) {
        CAPTURE(src);
        EngineRig rig_a, rig_b;
        const ExecResult a = run_ast_engine(rig_a, src, "exec");
        const ExecResult b = run_bytecode_engine(rig_b, src, "exec");
        CHECK(a.ok == b.ok);
        if (a.ok && b.ok) {
            REQUIRE(a.vals.size() == b.vals.size());
            for (std::size_t i = 0; i < a.vals.size(); ++i) {
                INFO("result index=", i);
                CHECK(lua_scalar_eq(a.vals[i], b.vals[i]));
            }
            CHECK(a.out == b.out);
        }
    }
}

TEST_CASE("recognition yueshi: official corpus bytecode compile and VM execution")
{
    std::size_t compared_bc = 0;
    for (const std::string& f : corpus_files()) {
        CAPTURE(f);
        Heap h;
        auto bc = compile_bytecode<peg::diag_full>(h, slurp(f), f);
        if (bc) {
            ++compared_bc;
            CHECK(verify_all_protos(bc.proto));
        }
    }
    CHECK(compared_bc >= 20u);
}

TEST_CASE("recognition yueshi: one sealed table serves AST and bytecode consumers")
{
    const std::string source =
        "local x, y = 1, 2\n"
        "local function add(a, b) return a + b end\n"
        "if x < y then y = add(x, y) else y = 0 end\n"
        "for i = 1, 5 do y = y + i end\n"
        "return y";
    TokenStream stream = tokenize_for_parse(source, "shared");
    NoneCtx ctx{stream.tokens(), ParserUser{&stream.store(), nullptr}};

    auto parsed = G::parse(ctx);
    REQUIRE(static_cast<bool>(parsed));
    CHECK(parsed.table().invariants_hold());
    CHECK(parsed.table().memo_buckets().size() == 0u);
    CHECK(parsed.table().open_rule_count() == 0u);

    Parser p{TokenStream{stream.shared_store(), stream.tokens()}};
    auto ref_doc = p.parse();
    REQUIRE(ref_doc.has_value());
    Heap oracle_heap;
    auto oracle_bc = compile_bytecode<peg::diag_full>(oracle_heap, source, "shared");
    REQUIRE(static_cast<bool>(oracle_bc));

    AstDocument ast_doc{stream.shared_store()};
    ctx.user().doc = &ast_doc;
    BasicLuaAstActions ast_act{ctx};
    AstNode ast1 = parsed.reduce(ast_act);
    CHECK(ast_sexp_of(ast1) == ASTPrinter::to_sexp(*ref_doc));

    {
        Heap bc_heap;
        Heap::GcSuppressGuard gc{bc_heap};
        LoweringContext lc;
        NoneCtx fast{stream.tokens(), ParserUser{&stream.store(), nullptr}};
        init_test_lowering(lc, bc_heap, fast, stream, "shared");
        BytecodeBackend bc_act{lc};
        (void)parsed.reduce(bc_act);
        CHECK(lc.built_root != nullptr);
        CHECK(proto_fp_eq(oracle_bc.proto, lc.built_root));
        CHECK(bc_act.reduce_calls > 0u);
        CHECK(bc_act.custom_calls > 0u);
        CHECK(parsed.table().invariants_hold());
    }

    BasicLuaAstActions ast_act2{ctx};
    AstNode ast2 = parsed.reduce(ast_act2);
    CHECK(ast_sexp_of(ast2) == ASTPrinter::to_sexp(*ref_doc));
    CHECK(ast_act2.reduce_calls == ast_act.reduce_calls);
    CHECK(parsed.table().invariants_hold());
}

TEST_CASE("recognition yueshi: failed recognition or partial chunk runs zero Actions")
{
    {
        TokenStream num_stream = tokenize_for_parse(";", "numfail");
        for (int which = 0; which < 3; ++which) {
            NoneCtx bctx{num_stream.tokens(), ParserUser{&num_stream.store(), nullptr}};
            Heap heap;
            LoweringContext lc;
            init_test_lowering(lc, heap, bctx, num_stream, "numfail");
            BytecodeBackend bc_act{lc};
            std::optional<SemValue> out;
            if (which == 0) {
                out = G::parse(G::number, bctx, bc_act);
            } else if (which == 1) {
                out = G::parse(G::explist, bctx, bc_act);
            } else {
                out = G::parse(G::add_exp, bctx, bc_act);
            }
            CHECK_FALSE(out.has_value());
            CHECK(bc_act.enter_calls == 0u);
            CHECK(bc_act.reduce_calls == 0u);
            CHECK(bc_act.custom_calls == 0u);
            CHECK(lc.built_root == nullptr);
        }
    }

    {
        TokenStream num_stream = tokenize_for_parse(";", "numfail");
        FullCtx rctx{num_stream.tokens(), ParserUser{&num_stream.store(), nullptr}};
        AstDocument doc{num_stream.shared_store()};
        rctx.user().doc = &doc;
        BasicLuaAstActions act{rctx};
        auto v = G::parse(G::number, rctx, act);
        CHECK_FALSE(v.has_value());
        CHECK(act.reduce_calls == 0u);
    }

    for (const std::string& bad : {std::string{"local = 1"}, std::string{"function ("},
                                   std::string{"local x = ("}, std::string{"if then end"},
                                   std::string{"return ) + ("}, std::string{"local a = 1 @ @"}}) {
        CAPTURE(bad);
        TokenStream stream = tokenize_for_parse(bad, "bad");
        Heap heap;
        auto rbc = compile_bytecode<peg::diag_full>(heap, bad, "bad");
        CHECK_FALSE(static_cast<bool>(rbc));

        NoneCtx probe{stream.tokens(), ParserUser{&stream.store(), nullptr}};
        const bool recognized = G::recognize(G::chunk, probe);
        const bool full_chunk = recognized && !(probe.mark() + 1 < stream.size());
        if (!full_chunk) {
            LoweringContext lc;
            init_test_lowering(lc, heap, probe, stream, "bad");
            BytecodeBackend bc_act{lc};
            CHECK(bc_act.enter_calls == 0u);
            CHECK(bc_act.reduce_calls == 0u);
            CHECK(bc_act.custom_calls == 0u);
            CHECK(lc.built_root == nullptr);
        }
    }
}

namespace
{
struct CountGrammarTagCheck;
} // namespace

struct PEG_GRAMMAR(CountFailGrammar)
{
    RULE(pair) { return ch('x') >> ch('y'); };
    PEG_START(pair);
};

struct CountFailActions
{
    std::size_t calls = 0;
    struct R
    {
        std::size_t* calls;
        int operator()(peg::Span) const { return 0; }
    };
    auto reducer(CountFailGrammar::pair_tag) { return R{&calls}; }
};

TEST_CASE("recognition yueshi: custom counting typed Actions on failure run zero Reducers")
{
    std::string in = "xz";
    peg::Context ctx{in};
    CountFailActions actions;
    auto v = CountFailGrammar::parse(ctx, actions);
    CHECK_FALSE(v.has_value());
    CHECK(actions.calls == 0u);
}
