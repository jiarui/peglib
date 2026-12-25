// R2 RecognitionTable yueshi integration tests: AST S-expression differential,
// recursive bytecode Prototype fingerprint differential, VM execution checks,
// shared sealed table multi-consumer reuse, and zero-Actions-on-failure checks.

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "doctest.h"

#include "lua/ast.h"
#include "lua/ast_print.h"
#include "lua/bytecode_compiler.h"
#include "lua/evaluator.h"
#include "lua/heap.h"
#include "lua/prototype.h"
#include "lua/recognition_actions.h"
#include "lua/value.h"
#include "lua/vm.h"

using namespace ys::lua;

static_assert(peg::FixedValueActions<LuaBytecodeActions>);
static_assert(peg::has_value_enter_v<LuaBytecodeActions, parserconv::LuaParser::block_tag>);
static_assert(peg::value_reduce_fits_v<LuaBytecodeActions, parserconv::LuaParser::block_tag>);
static_assert(peg::has_value_reduce_custom_v<LuaBytecodeActions,
                                             parserconv::LuaParser::explist_tag>);
static_assert(!peg::has_value_reduce_custom_v<LuaBytecodeActions,
                                              parserconv::LuaParser::chunk_tag>);
static_assert(peg::has_chain_step_rhs_tok_v<LuaBytecodeActions,
                                            parserconv::LuaParser::add_exp_tag>);
static_assert(!peg::has_chain_step_v<LuaBytecodeActions,
                                     parserconv::LuaParser::add_exp_tag>);
static_assert(peg::has_chain_pre_rhs_v<LuaBytecodeActions,
                                       parserconv::LuaParser::and_exp_tag>);

// Full-grammar typed deduction over LuaParser (~65 rules) with shared type map.
static_assert(peg::TypedRuleFor<parserconv::LuaParser, parserconv::LuaParser::chunk_tag,
                                LuaAstActions, RecognitionInputCtx>);

#ifndef YUESHI_CORPUS_DIR
#define YUESHI_CORPUS_DIR "."
#endif

namespace
{

using G = parserconv::LuaParser;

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
        "local <const> bad_keyword_test",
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

TokenStream tokenize_capture(const std::string& source, const std::string& chunkname)
{
    BasicTokenizer<peg::diag_full> tok{source, LexerMode::capture};
    tok.set_chunkname(chunkname);
    return tok.tokenize_stream();
}

std::string ast_sexp_of(const AstNode& node)
{
    return ASTPrinter::to_sexp(node);
}

void check_ast_matches_legacy(const std::string& source, const std::string& label)
{
    CAPTURE(label);
    TokenStream stream = tokenize_capture(source, label);
    AstDocument legacy_doc{stream.shared_store()};
    RecognitionInputCtx lctx{stream.tokens(), ParserUser{&stream.store(), &legacy_doc}};
    auto legacy_ast = G::parse_ast(G::chunk, lctx);
    const std::size_t lpos = lctx.mark();

    {
        AstDocument rdoc{stream.shared_store()};
        RecognitionInputCtx rctx{stream.tokens(), ParserUser{&stream.store(), nullptr}};
        std::size_t calls = 0;
        auto rast = parse_ast_recognition_sealed(rctx, rdoc, &calls);
        CHECK(static_cast<bool>(rast) == static_cast<bool>(legacy_ast));
        if (legacy_ast && rast) {
            CHECK(ast_sexp_of(*rast) == ast_sexp_of(*legacy_ast));
            CHECK(calls > 0u);
        }
        CHECK(rctx.mark() == lpos);
    }
    {
        AstDocument rdoc{stream.shared_store()};
        RecognitionInputCtx rctx{stream.tokens(), ParserUser{&stream.store(), nullptr}};
        auto rast = parse_ast_recognition_direct(rctx, rdoc);
        CHECK(static_cast<bool>(rast) == static_cast<bool>(legacy_ast));
        if (legacy_ast && rast) {
            CHECK(ast_sexp_of(*rast) == ast_sexp_of(*legacy_ast));
        }
        CHECK(rctx.mark() == lpos);
    }
}

void check_bc_matches_legacy(const std::string& source, const std::string& label, bool also_direct)
{
    auto run_stage = [&](const char* stage, auto&& fn) {
        try {
            return fn();
        } catch (const std::exception& e) {
            throw std::runtime_error(std::string(stage) + " failed on [" + source + "]: " + e.what());
        }
    };
    Heap legacy_heap;
    auto legacy_bc = run_stage("legacy compile", [&] {
        return compile_bytecode<peg::diag_full>(legacy_heap, source, label, true);
    });

    {
        Heap rheap;
        auto rbc = run_stage("r2 sealed compile", [&] {
            return compile_bytecode_recognition(rheap, source, label, true);
        });
        INFO("r2 errors: ", rbc.errors.empty() ? std::string{} : rbc.errors.front());
        CHECK(static_cast<bool>(rbc) == static_cast<bool>(legacy_bc));
        if (rbc && legacy_bc) {
            CHECK(proto_fp_eq(legacy_bc.proto, rbc.proto));
            CHECK(verify_all_protos(rbc.proto));
        }
    }

    if (also_direct && legacy_bc) {
        Heap rheap;
        auto rbc = run_stage("r2 direct compile", [&] {
            return compile_bytecode_recognition(rheap, source, label, false);
        });
        REQUIRE(static_cast<bool>(rbc));
        CHECK(proto_fp_eq(legacy_bc.proto, rbc.proto));
    }
}

} // namespace

TEST_CASE("recognition R2 yueshi: curated AST S-expression differential")
{
    for (const std::string& src : curated_programs()) {
        check_ast_matches_legacy(src, "curated");
    }
}

TEST_CASE("recognition R2 yueshi: official corpus AST S-expression differential")
{
    const auto files = corpus_files();
    CHECK(files.size() >= 20u);
    for (const std::string& f : files) {
        check_ast_matches_legacy(slurp(f), f);
    }
}

TEST_CASE("recognition R2 yueshi: curated bytecode Prototype fingerprint differential")
{
    for (const std::string& src : curated_programs()) {
        check_bc_matches_legacy(src, "curated-bc", true);
    }
    for (const std::string& src : executable_snippets()) {
        check_bc_matches_legacy(src, "exec-bc", true);
    }
}

TEST_CASE("recognition R2 yueshi: official corpus bytecode Prototype fingerprint differential")
{
    std::size_t compared = 0;
    for (const std::string& f : corpus_files()) {
        CAPTURE(f);
        Heap legacy_heap;
        const std::string src = slurp(f);
        auto legacy_bc = compile_bytecode<peg::diag_full>(legacy_heap, src, f, true);
        if (!legacy_bc) {
            continue; // only clean-compiled corpus files compared here
        }
        ++compared;
        Heap rheap_sealed;
        auto rbc_s = compile_bytecode_recognition(rheap_sealed, src, f, true);
        REQUIRE(static_cast<bool>(rbc_s));
        CHECK(proto_fp_eq(legacy_bc.proto, rbc_s.proto));
        CHECK(verify_all_protos(rbc_s.proto));

        Heap rheap_direct;
        auto rbc_d = compile_bytecode_recognition(rheap_direct, src, f, false);
        REQUIRE(static_cast<bool>(rbc_d));
        CHECK(proto_fp_eq(legacy_bc.proto, rbc_d.proto));
    }
    CHECK(compared >= 20u);
}

TEST_CASE("recognition R2 yueshi: bytecode execution differential on VM")
{
    for (const std::string& src : executable_snippets()) {
        CAPTURE(src);
        struct Rig
        {
            Heap heap;
            std::ostringstream out;
            Evaluator ev;
            Rig() : ev(heap, out) {}
        } legacy_rig, r2_rig;

        auto legacy_bc = compile_bytecode<peg::diag_full>(legacy_rig.heap, src, "exec", true);
        REQUIRE(static_cast<bool>(legacy_bc));
        auto r2_bc = compile_bytecode_recognition(r2_rig.heap, src, "exec", true);
        REQUIRE(static_cast<bool>(r2_bc));

        bool l_ok = true;
        bool r_ok = true;
        std::string l_err, r_err;
        ValueVec l_vals, r_vals;
        try {
            Closure* c = make_root_closure(legacy_rig.ev, legacy_bc.proto);
            LuaValue fv = LuaValue::closure(c);
            Evaluator::RootGuard pin(legacy_rig.ev, fv);
            l_vals = legacy_rig.ev.call_value(fv, ValueVec{}, 0);
        } catch (const LuaError& e) {
            l_ok = false;
            l_err = e.what();
        }
        try {
            Closure* c = make_root_closure(r2_rig.ev, r2_bc.proto);
            LuaValue fv = LuaValue::closure(c);
            Evaluator::RootGuard pin(r2_rig.ev, fv);
            r_vals = r2_rig.ev.call_value(fv, ValueVec{}, 0);
        } catch (const LuaError& e) {
            r_ok = false;
            r_err = e.what();
        }

        CHECK(l_ok == r_ok);
        if (l_ok && r_ok) {
            REQUIRE(l_vals.size() == r_vals.size());
            for (std::size_t i = 0; i < l_vals.size(); ++i) {
                CHECK(lua_scalar_eq(l_vals[i], r_vals[i]));
            }
            CHECK(legacy_rig.out.str() == r2_rig.out.str());
        } else if (!l_ok && !r_ok) {
            CHECK(l_err == r_err);
        }
    }
}

TEST_CASE("recognition R2 yueshi: one sealed table serves AST and bytecode consumers")
{
    const std::string source =
        "local x, y = 1, 2\n"
        "local function add(a, b) return a + b end\n"
        "if x < y then y = add(x, y) else y = 0 end\n"
        "for i = 1, 5 do y = y + i end\n"
        "return y";
    TokenStream stream = tokenize_capture(source, "shared");
    AstDocument doc{stream.shared_store()};
    RecognitionInputCtx ctx{stream.tokens(), ParserUser{&stream.store(), &doc}};

    auto parsed = peg::parse_recognition<G, typename G::chunk_tag>(ctx);
    REQUIRE(static_cast<bool>(parsed));
    CHECK(parsed.table().invariants_hold());
    CHECK(parsed.table().memo_buckets().size() == 0u);
    CHECK(parsed.table().open_rule_count() == 0u);

    // Oracle AST and oracle bytecode.
    AstDocument legacy_doc{stream.shared_store()};
    RecognitionInputCtx legacy_ctx{stream.tokens(),
                                   ParserUser{&stream.store(), &legacy_doc}};
    auto legacy_ast = G::parse_ast(G::chunk, legacy_ctx);
    REQUIRE(legacy_ast.has_value());

    Heap oracle_heap;
    auto oracle_bc = compile_bytecode<peg::diag_full>(oracle_heap, source, "shared", true);
    REQUIRE(static_cast<bool>(oracle_bc));

    // Consumer 1: typed AST actions on the sealed table.
    LuaAstActions ast_act{ctx};
    AstNode ast1 = parsed.reduce(ast_act);
    CHECK(ast_sexp_of(ast1) == ast_sexp_of(*legacy_ast));

    // Consumer 2: fixed value_type bytecode actions on the SAME sealed table.
    Heap bc_heap;
    LoweringContext lc;
    init_recognition_lowering(lc, bc_heap, ctx, stream, "shared", source);
    LuaBytecodeActions bc_act{lc};
    (void)parsed.reduce(bc_act);
    CHECK(lc.built_root != nullptr);
    CHECK(proto_fp_eq(oracle_bc.proto, lc.built_root));
    CHECK(parsed.table().invariants_hold());

    // Consumer 3: a second AST pass with fresh Actions state on the same table.
    LuaAstActions ast_act2{ctx};
    AstNode ast2 = parsed.reduce(ast_act2);
    CHECK(ast_sexp_of(ast2) == ast_sexp_of(*legacy_ast));
    CHECK(ast_act2.reduce_calls == ast_act.reduce_calls);
}

TEST_CASE("recognition R2 yueshi: failed recognition or partial chunk runs zero Actions")
{
    // 1. Rules that fail recognition outright (number, explist, add_exp): shortcut
    //    returns nullopt and NO LuaBytecodeActions hooks fire (including chain).
    {
        TokenStream num_stream = tokenize_capture(";", "numfail"); // ';' starts none of these rules
        for (int which = 0; which < 3; ++which) {
            RecognitionInputCtx bctx{num_stream.tokens(),
                                     ParserUser{&num_stream.store(), nullptr}};
            Heap heap;
            LoweringContext lc;
            init_recognition_lowering(lc, heap, bctx, num_stream, "numfail", ";");
            LuaBytecodeActions bc_act{lc};
            std::optional<SemValue> out;
            if (which == 0) {
                out = peg::parse_recognition<G, typename G::number_tag>(bctx, bc_act);
            } else if (which == 1) {
                out = peg::parse_recognition<G, typename G::explist_tag>(bctx, bc_act);
            } else {
                out = peg::parse_recognition<G, typename G::add_exp_tag>(bctx, bc_act);
            }
            CHECK_FALSE(out.has_value());
            CHECK(bc_act.enter_calls == 0u);
            CHECK(bc_act.reduce_calls == 0u);
            CHECK(bc_act.custom_calls == 0u);
            CHECK(lc.built_root == nullptr);
        }
    }

    // 2. AST typed shortcut on genuinely failing rule entry: nullopt, zero reduce calls.
    {
        TokenStream num_stream = tokenize_capture(";", "numfail");
        RecognitionInputCtx rctx{num_stream.tokens(), ParserUser{&num_stream.store(), nullptr}};
        LuaAstActions act{rctx};
        auto v = peg::parse_recognition<G, typename G::number_tag>(rctx, act);
        CHECK_FALSE(v.has_value());
        CHECK(act.reduce_calls == 0u);
    }

    // 3. Invalid chunk text: LuaParser chunk = block matches a partial prefix (possibly
    //    empty). Full-parse bytecode bridge must reject BEFORE lowering and fire
    //    zero LuaBytecodeActions hooks on caller-owned actions (both paths).
    for (const std::string& bad : {std::string{"local = 1"}, std::string{"function ("},
                                   std::string{"local x = ("}, std::string{"if then end"},
                                   std::string{"return ) + ("}}) {
        CAPTURE(bad);
        TokenStream stream = tokenize_capture(bad, "bad");
        for (bool seal : {true, false}) {
            Heap heap;
            LoweringContext lc;
            LuaBytecodeActions bc_act{lc};
            Prototype* p = lower_stream_recognition_into(heap, stream, "bad", seal, bc_act);
            CHECK(p == nullptr);
            CHECK(bc_act.enter_calls == 0u);
            CHECK(bc_act.reduce_calls == 0u);
            CHECK(bc_act.custom_calls == 0u);
        }
        Heap heap2;
        auto rbc = compile_bytecode_recognition(heap2, bad, "bad", true);
        CHECK_FALSE(static_cast<bool>(rbc));
    }
}
