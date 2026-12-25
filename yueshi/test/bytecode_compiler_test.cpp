#include <cctype>
#include <cmath>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "doctest.h"

#include "lua/bytecode_compiler.h"
#include "lua/compile.h"
#include "lua/evaluator.h"
#include "lua/heap.h"
#include "lua/parser.h"
#include "lua/prototype.h"
#include "lua/value.h"
#include "lua/vm.h"

using namespace ys::lua;

namespace
{
    struct Rig {
        Heap heap;
        std::ostringstream out;
        Evaluator ev;
        Rig() : ev(heap, out) {}
    };

    bool deep_eq(const LuaValue& a, const LuaValue& b, int depth,
                 std::vector<std::pair<const Table*, const Table*>>& seen)
    {
        if (a.tag != b.tag) return false;
        switch (a.tag) {
        case LuaValue::Tag::Nil: return true;
        case LuaValue::Tag::Bool: return a.as_bool() == b.as_bool();
        case LuaValue::Tag::Int: return a.as_int() == b.as_int();
        case LuaValue::Tag::Flt:
            return (std::isnan(a.as_flt()) && std::isnan(b.as_flt())) ||
                   a.as_flt() == b.as_flt();
        case LuaValue::Tag::Str:
            return a.as_str() && b.as_str() && a.as_str()->data == b.as_str()->data;
        case LuaValue::Tag::Table: {
            if (a.as_table() == b.as_table()) return true;
            if (!a.as_table() || !b.as_table() || depth > 12) return false;
            for (const auto& pr : seen)
                if (pr.first == a.as_table() && pr.second == b.as_table()) return true;
            seen.emplace_back(a.as_table(), b.as_table());
            const auto& ha = a.as_table()->hash;
            const auto& hb = b.as_table()->hash;
            if (ha.size() != hb.size()) return false;
            for (const auto& kv : ha) {
                auto it = hb.find(kv.first);
                if (it == hb.end()) return false;
                if (!deep_eq(kv.second, it->second, depth + 1, seen)) return false;
            }
            return true;
        }
        default:
            return a.as_gc() == b.as_gc();
        }
    }

    bool deep_eq(const LuaValue& a, const LuaValue& b)
    {
        std::vector<std::pair<const Table*, const Table*>> seen;
        return deep_eq(a, b, 0, seen);
    }

    std::string val_str(const LuaValue& v)
    {
        switch (v.tag) {
        case LuaValue::Tag::Nil: return "nil";
        case LuaValue::Tag::Bool: return v.as_bool() ? "true" : "false";
        case LuaValue::Tag::Int: return "int:" + std::to_string(v.as_int());
        case LuaValue::Tag::Flt: return "flt:" + std::to_string(v.as_flt());
        case LuaValue::Tag::Str: return "str:" + (v.as_str() ? v.as_str()->data : "<null>");
        default: return "other:" + std::to_string(static_cast<int>(v.tag));
        }
    }

    std::string vals_str(const ValueVec& vs)
    {
        std::string s;
        for (const auto& v : vs) s += val_str(v) + ", ";
        return s;
    }

    std::string strip_pos_prefix(const std::string& s)
    {
        const std::size_t c1 = s.find(':');
        if (c1 == std::string::npos || c1 == 0) return s;
        std::size_t p = c1 + 1;
        if (p >= s.size() || !std::isdigit(static_cast<unsigned char>(s[p]))) return s;
        while (p < s.size() && std::isdigit(static_cast<unsigned char>(s[p]))) ++p;
        if (p + 1 < s.size() && s[p] == ':' && s[p + 1] == ' ') return s.substr(p + 2);
        return s;
    }

    void run_both(const std::string& src, const std::string& chunkname,
                  Rig& tree, Rig& vm, BytecodeCompileResult& bc,
                  bool& tree_ok, bool& vm_ok, ValueVec& tree_vals,
                  ValueVec& vm_vals, std::string& tree_err, std::string& vm_err)
    {
        auto pr = compile_source(src, chunkname);
        for (const auto& e : pr.errors) INFO("tree parse error: ", e);
        REQUIRE(pr.ast.has_value());

        bc = compile_bytecode(vm.ev, src, chunkname);
        INFO("vm compile errors: " << (bc.errors.empty() ? std::string{} : bc.errors.front()));
        REQUIRE(bc);
        REQUIRE(bc.proto != nullptr);
        REQUIRE(bc.closure != nullptr);

        tree_ok = true;
        vm_ok = true;
        try {
            tree_vals = tree.ev.run(std::move(*pr.ast));
        } catch (const LuaError& e) {
            tree_ok = false;
            tree_err = e.what();
        }
        try {
            LuaValue fv = LuaValue::closure(bc.closure);
            Evaluator::RootGuard pin(vm.ev, fv);
            vm_vals = vm.ev.call_value(fv, ValueVec{}, 0);
        } catch (const LuaError& e) {
            vm_ok = false;
            vm_err = e.what();
        }
    }

    void compare_valid(const std::string& src, const std::string& chunkname = "input")
    {
        CAPTURE(src);
        Rig tree;
        Rig vm;
        BytecodeCompileResult bc;
        bool tree_ok = true, vm_ok = true;
        ValueVec tree_vals, vm_vals;
        std::string tree_err, vm_err;
        run_both(src, chunkname, tree, vm, bc, tree_ok, vm_ok, tree_vals, vm_vals, tree_err, vm_err);

        INFO("tree ok=" << tree_ok << " err=" << tree_err);
        INFO("vm   ok=" << vm_ok << " err=" << vm_err);
        INFO("tree out=[" << tree.out.str() << "]");
        INFO("vm   out=[" << vm.out.str() << "]");
        INFO("tree vals: " << vals_str(tree_vals));
        INFO("vm   vals: " << vals_str(vm_vals));
        CHECK(tree_ok == vm_ok);
        if (tree_ok && vm_ok) {
            CHECK(tree_vals.size() == vm_vals.size());
            const std::size_t n = std::min(tree_vals.size(), vm_vals.size());
            for (std::size_t i = 0; i < n; ++i) {
                INFO("return index " << i);
                CHECK(deep_eq(tree_vals[i], vm_vals[i]));
            }
            CHECK(tree.out.str() == vm.out.str());
        } else if (!tree_ok && !vm_ok) {
            CHECK(strip_pos_prefix(tree_err) == strip_pos_prefix(vm_err));
        }
    }

    void compare_pcall(const std::string& body)
    {
        const std::string src = "return pcall(function()\n" + body + "\nend)";
        CAPTURE(src);
        Rig tree;
        Rig vm;
        BytecodeCompileResult bc;
        bool tree_ok = true, vm_ok = true;
        ValueVec tree_vals, vm_vals;
        std::string tree_err, vm_err;
        run_both(src, "input", tree, vm, bc, tree_ok, vm_ok, tree_vals, vm_vals, tree_err, vm_err);
        REQUIRE(tree_ok);
        REQUIRE(vm_ok);
        REQUIRE(tree_vals.size() == vm_vals.size());
        REQUIRE(tree_vals.size() >= 2);
        CHECK(tree_vals[0].is_bool());
        CHECK(vm_vals[0].is_bool());
        if (tree_vals[0].is_bool() && vm_vals[0].is_bool()) {
            CHECK(tree_vals[0].as_bool() == vm_vals[0].as_bool());
        }
        CHECK(tree_vals[1].tag == vm_vals[1].tag);
        if (tree_vals[1].is_str() && vm_vals[1].is_str()) {
            const std::string a = strip_pos_prefix(tree_vals[1].as_str()->data);
            const std::string b = strip_pos_prefix(vm_vals[1].as_str()->data);
            const bool arith = a.find("attempt to perform arithmetic on a ") != std::string::npos;
            if (arith) CHECK(a == b);
            else CHECK_FALSE(a.empty());
            if (!b.empty()) CHECK(!a.empty());
        }
    }

    void compare_syntax_error(const std::string& src)
    {
        CAPTURE(src);
        const std::string chunk = "badchunk";
        {
            Heap heap;
            auto bc = compile_bytecode<peg::diag_full>(heap, src, chunk);
            auto pr = compile_source<peg::diag_full>(src, chunk);
            std::string btxt, ptxt;
            for (const auto& e : bc.errors) btxt += "[" + e + "]";
            for (const auto& e : pr.errors) ptxt += "[" + e + "]";
            INFO("bc errors=" << btxt << " pr errors=" << ptxt);
            CHECK_FALSE(pr.ast.has_value());
            CHECK_FALSE(bc);
            CHECK(bc.proto == nullptr);
            CHECK(bc.errors == pr.errors);
        }
        {
            Heap heap;
            auto bc = compile_bytecode<peg::diag_single>(heap, src, chunk);
            auto pr = compile_source<peg::diag_single>(src, chunk);
            std::string btxt, ptxt;
            for (const auto& e : bc.errors) btxt += "[" + e + "]";
            for (const auto& e : pr.errors) ptxt += "[" + e + "]";
            INFO("single bc errors=" << btxt << " pr errors=" << ptxt);
            CHECK_FALSE(pr.ast.has_value());
            CHECK_FALSE(bc);
            CHECK(bc.errors == pr.errors);
        }
    }
} // namespace

TEST_CASE("bytecode compiler: arithmetic, bitwise, unary, concat, comparisons")
{
    const char* exprs[] = {
        "1 + 2 * 3 - 4",
        "2 ^ 3 ^ 2",
        "-2 ^ 2",
        "2 ^ -3",
        "(-3) ^ 2",
        "7 // 2, -7 // 2, 7 % -3, -7 % 3, -7 % -3",
        "10 / 4, 10.0 / 4, 3 % 2",
        "0x10 + 0xFF, 1 << 5, 256 >> 3, 6 & 3, 6 | 3, 6 ~ 3, ~0",
        "1 << 62 >> 60",
        "'a' .. 'b' .. 3",
        "1 < 2, 2 <= 2, 3 > 4, 4 >= 4, 'a' < 'b', 'abc' == 'abc', 1 ~= 2",
        "nil == nil, nil == false, true ~= false, not nil, not 0, not ''",
        "#'hello', #{1, 2, 3}, - - 5, ~~5",
        "1 + 2 < 4 and 'yes' or 'no'",
        "(1 == 1) == true, ('a' < 'b') == (2 < 3)",
        "0x7fffffffffffffff + 1",
        "math.maxinteger // -1, math.mininteger % -1",
    };
    for (const char* e : exprs) compare_valid(std::string("return ") + e);

    compare_valid("local a, b = 12, 5; return a+b, a-b, a*b, a/b, a//b, a%b, a^b, "
                  "a&b, a|b, a~b, a<<b, a>>b");
}

TEST_CASE("bytecode compiler: boolean short circuit and evaluation order")
{
    compare_valid(
        "local log = {} "
        "local function L(name, v) log[#log+1] = name; return v end "
        "local r1 = L('a1', false) and L('b1', 2) "
        "local r2 = L('a2', true) or L('b2', 3) "
        "local r3 = L('a3', nil) or L('b3', false) or L('c3', 4) or L('d3', 5) "
        "local r4 = L('a4', true) and L('b4', 1) and L('c4', 'ok') and L('d4', nil) "
        "local r5 = (L('x', 1) < L('y', 2)) and (L('z', 3) >= L('w', 3)) or L('q', false) "
        "return r1, r2, r3, r4, r5, table.concat(log, ',')");

    compare_valid(
        "local function t(v) return v end "
        "return t(nil) or t(false) or 'fallback', "
        "       t(0) and t('') and t(42), "
        "       not (t(1) and t(nil)), "
        "       (t(1) == t(2)) or (t(3) ~= t(4)) and t(5)");

    compare_valid(
        "local a, b, c = false, true, false "
        "return a and b or c, a or b and c, (a or b) and c, a or b or c, a and b and c");

    // Multiple jumps in one and/or chain with side effects and nested logic.
    compare_valid(
        "local log = {} "
        "local function p(k, v) log[#log+1] = k; return v end "
        "local x = p('1', false) or p('2', false) or p('3', nil) or p('4', 'end') "
        "local y = p('5', true) and p('6', false) and p('7', 99) or p('8', 'mixed') "
        "local z = p('a', 1) and (p('b', nil) or p('c', true)) and p('d', 'z') "
        "return x, y, z, table.concat(log, ',')");
}

TEST_CASE("bytecode compiler: comparisons, metamethods and relational chains")
{
    compare_valid(
        "local mt = { "
        "__add = function(a, b) print('add'); return 111 end, "
        "__lt = function(a, b) print('lt'); return true end, "
        "__le = function(a, b) print('le'); return false end, "
        "__eq = function(a, b) print('eq'); return true end, "
        "__concat = function(a, b) print('concat'); return 'CC' end, "
        "__unm = function(a) print('unm'); return -99 end, "
        "__len = function(a) print('len'); return 7 end, "
        "__index = function(t, k) print('idx', k); return k .. '!' end, "
        "__newindex = function(t, k, v) print('newidx', k, v); rawset(t, k, v * 2) end, "
        "__call = function(t, ...) print('call'); return select('#', ...) end "
        "} "
        "local a, b = setmetatable({}, mt), setmetatable({}, mt) "
        "local s = {} "
        "a.newf = 21 "
        "return a + b, a < b, a > b, a <= b, a >= b, a == b, a ~= b, "
        "a .. b, -a, #a, a.foo, s.bar, a(1, 2, 3), rawget(a, 'newf')");
}

TEST_CASE("bytecode compiler: locals, shadowing, const, _ENV and globals")
{
    compare_valid("local x = 1; do local x = 2; print(x); end; return x");
    compare_valid("local x = 5; local x = x + 1; local x = x * 2; return x");
    compare_valid("local a, b = 1, 2; local a, b = b, a; return a, b");
    compare_valid("g1, g2 = 10, 20; local t = _G; return g1, g2, _G.g1, g1 + g2");
    compare_valid(
        "local _ENV = setmetatable({}, { "
        "__index = function(t, k) print('env_idx', k); return 77 end, "
        "__newindex = function(t, k, v) print('env_new', k, v); rawset(t, k, v + 1) end "
        "}); "
        "abc = 5; return abc");
    compare_valid("local x <const> = 41; local y = x + 1; return x, y");
    compare_valid("local x <close> = nil; local y <close> = false; return x, y");

    {
        Heap heap;
        auto r = compile_bytecode(heap, "local x <const> = 1; x = 2", "c");
        REQUIRE_FALSE(r);
        REQUIRE_FALSE(r.errors.empty());
        CHECK(r.errors[0].find("attempt to assign to const variable 'x'") != std::string::npos);
    }
    {
        Heap heap;
        auto r = compile_bytecode(heap,
            "local x <const> = 1; return function() x = 2 end", "c");
        REQUIRE_FALSE(r);
        REQUIRE_FALSE(r.errors.empty());
        CHECK(r.errors[0].find("const") != std::string::npos);
    }
    {
        Heap heap;
        auto r = compile_bytecode(heap, "local x <bogus> = 1", "c");
        REQUIRE_FALSE(r);
        REQUIRE_FALSE(r.errors.empty());
        CHECK(r.errors[0].find("unknown attribute 'bogus'") != std::string::npos);
    }
    {
        Heap heap;
        auto r = compile_bytecode(heap, "local function f() end; f() = 1", "c");
        REQUIRE_FALSE(r);
        REQUIRE_FALSE(r.errors.empty());
        CHECK(r.errors[0].find("non-variable") != std::string::npos);
    }
    {
        Heap heap;
        auto r = compile_bytecode(heap, "local a = 1; (a) = 2", "c");
        REQUIRE_FALSE(r);
        REQUIRE_FALSE(r.errors.empty());
        CHECK(r.errors[0].find("non-variable") != std::string::npos);
    }
}

TEST_CASE("bytecode compiler: closures, upvalues, recursion and lifetime")
{
    compare_valid(
        "local function fact(n) return n <= 1 and 1 or n * fact(n - 1) end "
        "return fact(10)");
    compare_valid(
        "local function fib(n) return n < 2 and n or fib(n - 1) + fib(n - 2) end "
        "return fib(15)");
    compare_valid(
        "local x = 0 "
        "local function inc(d) x = x + d; return x end "
        "local function get() return x end "
        "inc(5); inc(3); return get(), x");
    compare_valid(
        "local f "
        "do "
        "  local x = 100 "
        "  local y = 20 "
        "  f = function(a) x = x + a; return x + y end "
        "end "
        "return f(1), f(2)");
    compare_valid(
        "local function make() "
        "  local c = 0 "
        "  return function() c = c + 1; return c end, function() return c end "
        "end "
        "local inc, get = make() "
        "return inc(), inc(), inc(), get()");
    compare_valid(
        "local x <const> = 9; local function f() return x end; return f()");
    compare_valid(
        "local function f() return f end; return f() == f");
    compare_valid(
        "function counter:add(n) self.n = self.n + n; return self.n end "
        "local t = setmetatable({n = 10}, {__index = counter}) "
        "return t:add(5), t:add(2)");

    // Method definition with method name, dotted function names and self parameter.
    compare_valid(
        "local a = {b = {v = 3}} "
        "function a.b.f(x, y) return x + y end "
        "function a.b:m(x) return self.v + x end "
        "return a.b.f(4, 5), a.b:m(10), type(a.b.f)");
}

TEST_CASE("bytecode compiler: multret, vararg and call semantics")
{
    const char* bodies[] = {
        "local function f() return 1, 2, 3 end return f()",
        "local function f() return 1, 2, 3 end return (f())",
        "local function f() return 1, 2, 3 end return f(), 9",
        "local function f() return 1, 2, 3 end return 0, f()",
        "local function f() return 1, 2, 3 end return (f()), f()",
        "local function f() return 1, 2, 3 end local a,b = f() return a,b",
        "local function f() return 1, 2, 3 end local a,b,c,d,e = f() return a,b,c,d,e",
        "local function f() return 1, 2, 3 end local a,b = f(), 10 return a,b",
        "local function f() return 1, 2, 3 end local a,b = 10, f() return a,b",
        "local function f() return 1, 2, 3 end return select('#', f()), select('#', (f()))",
        "local function f() return 1, 2, 3 end local function g(...) return ... end return g(f())",
        "local function f() return 1, 2, 3 end local function g(...) return ... end return g(f(), 99)",
        "local function f() return 1, 2, 3 end local function g(...) return ... end return g(99, f())",
        "local function f() return 1, 2, 3 end local function g(a,b) return a,b end return g(f())",
        "local function f() return 1, 2, 3 end return f(f())",
        "local function f() return 1, 2, 3 end return f((f()))",
        "local function v(...) return ... end return v(1, nil, 3)",
        "local function v(a, ...) return a, select('#', ...), ... end return v(10, 20, nil, 40)",
        "local function v(...) return ... end return v()",
        "local function v(...) return ... end return v(nil)",
        "local function z() return end return z()",
        "local function z() return end local a,b = z() return a,b",
        "local function z() return end return 1, z()",
        "local function z() return end return select('#', z())",
        "local function v(...) return ... end return (v(1, 2, 3))",
        "local function f() return function(x) return x * 2 end end return f()(21)",
        "local function f() return 1, 2 end local t = {f()} return table.unpack(t, 1, 5), #t",
        "local function f() return 1, 2 end local t = {10, f()} return table.unpack(t, 1, 4), #t",
        "local function f() return 1, 2 end local t = {f(), 10} return table.unpack(t, 1, 4), #t",
        "local function f() return 1, 2 end local t = {(f())} return table.unpack(t, 1, 4), #t",
        "local function f() return end local t = {7, f()} return next(t) == nil and #t == 0, table.unpack(t, 1, 3)",
        "local function v(...) local t = {...} return #t, table.unpack(t, 1, 4) end return v(5, 6, 7)",
        "local function v(...) local t = {..., 99} return #t, table.unpack(t, 1, 5) end return v(5, 6)",
        "local function v(...) local t = {0, ...} return #t, table.unpack(t, 1, 5) end return v(5, 6)",
        "local function f() return 8, 9 end return f { a = 1 } and 1 or 2",
    };
    for (const char* b : bodies) compare_valid(b);

    compare_valid("local function f(a, b, ...) return a, b, select('#', ...), ... end "
                  "return f(1, 2, 3, 4)");
}

TEST_CASE("bytecode compiler: vararg chunk arguments and multiple assignment")
{
    Rig vm;
    auto bc = compile_bytecode(vm.ev, "return ...", "input");
    REQUIRE(bc);
    ValueVec res = vm.ev.call_value(LuaValue::closure(bc.closure),
                                    {LuaValue::integer(11), LuaValue::integer(22)}, 0);
    REQUIRE(res.size() == 2);
    CHECK(res[0].as_int() == 11);
    CHECK(res[1].as_int() == 22);

    compare_valid("a, b, c = 1, 2; return a, b, c");
    compare_valid("a, b = 1, 2, 3, 4; return a, b");
    compare_valid(
        "local a, b = 1, 2; a, b = b, a; return a, b");
    compare_valid(
        "local t = {10, 20, 30}; local i = 1; t[i], i = t[i+1], i+1; return t[1], t[2], i");
    compare_valid(
        "local t = {}; local function f() t.x = 99; return 'k' end "
        "t[f()] = 5; return t.x, t.k");
    compare_valid(
        "local t, u = {1}, {2}; t.a, u.b, t.c = 10, 20, 30; return t.a, u.b, t.c, t[1], u[1]");
    compare_valid(
        "local up = 1; local function f() up, g_up = 2, 3 end f(); return up, g_up");
}

TEST_CASE("bytecode compiler: table constructors and field evaluation order")
{
    compare_valid("local t = {10, 20, a = 30, [10] = 40, 50}; return t[1], t[2], t[3], t.a, t[10]");
    compare_valid(
        "local log = {} "
        "local function f(k, v) log[#log+1] = k; return v end "
        "local t = { f('p1', 1), k1 = f('n1', 2), [f('k3', 3)] = f('v3', 4), "
        "            f('p4', 5), [10] = f('k10', 10) } "
        "return t[1], t[2], t[3], t.k1, t[10], table.concat(log, ',')");
    compare_valid("local t = {} return t");
    compare_valid("local t = {} local function f() return 1, 2, 3 end return #{1, f()}, #{f(), 1}, #{f()}");
    compare_valid("local function f() return 1, nil, 3 end local t = {f()} return t[1], t[2], t[3], t[4]");

    // Last call returns many values crossing 50-item batch boundaries and key > 255.
    {
        std::string fbody = "local function f() return ";
        std::string sum_expr;
        for (int i = 1; i <= 120; ++i) {
            if (i > 1) fbody += ", ";
            fbody += std::to_string(i * 2);
            sum_expr += " + (t[" + std::to_string(i + 1) + "] or 0)";
        }
        fbody += " end\n";
        std::string src = fbody +
            "local t = {1000, f()}\n"
            "local s = t[1]" + sum_expr + "\n"
            "return t[1], t[2], t[121], t[122], s\n";
        compare_valid(src);
    }
}

TEST_CASE("bytecode compiler: suffix loops, method chains and evaluation order")
{
    compare_valid(
        "local log = {} "
        "local function rec(name) log[#log+1] = name; return {v = name} end "
        "local t = {a = {b = {c = 5}}} "
        "local s = t.a.b.c "
        "local u = {x = {y = {v = 9}}} "
        "return u.x.y.v, s, table.concat(log, ',')");
    compare_valid(
        "local log = {} "
        "local function L(s, v) log[#log+1] = s; return v end "
        "local t = setmetatable({}, {__index = function(t, k) log[#log+1] = 'idx:'..k; return rawget(t, k) end}) "
        "rawset(t, 'f', function(a, b) log[#log+1] = 'callf'; return {g = function(self, x) log[#log+1] = 'callg'; return x end} end) "
        "local r = t.f(L('arg1', 1))(L('arg2', 2)) "
        "return r.g and 'hasg' or 'nog', table.concat(log, ',')");
    compare_valid(
        "local log = {} "
        "local o = setmetatable({n = 2}, {__index = function(t, k) "
        "  log[#log+1] = 'idx:' .. k "
        "  return function(self, x) log[#log+1] = 'meth:' .. self.n; return self.n + x end "
        "end}) "
        "local r = o:m(function() log[#log+1] = 'arg'; o.n = 5; return 10 end) "
        "return r, o.n, table.concat(log, ',')");
    compare_valid(
        "local function f() return 'abc' end return f():sub(2, 3), ('xyz'):len(), #('hi' .. '!!')");
    compare_valid("local f = function(x) return {v = x} end return f(42).v");
    compare_valid("local t = {f = function(x) return x + 1 end} return t.f(10), t['f'](20)");

    // Large constant pool (> 255 constants) exercises LOADK / register-key paths
    // without declaring 300 live locals (Lua caps active locals at 255).
    {
        std::string src = "local t = {}\n";
        for (int i = 0; i < 300; ++i)
            src += "t['key_" + std::to_string(i) + "'] = " + std::to_string(i) + "\n";
        for (int i = 0; i < 300; ++i)
            src += "g" + std::to_string(i) + " = t['key_" + std::to_string(i) + "']\n";
        src += "return g0, g128, g255, g299, t.key_299, #t\n";
        compare_valid(src);
    }
    {
        // Large string constant key in field/index access (> 255 constants in function).
        std::string src = "local t = {}\n";
        for (int i = 0; i < 300; ++i)
            src += "t['key_" + std::to_string(i) + "'] = " + std::to_string(i * 3) + "\n";
        src += "return t.key_299, t.key_0, t['key_255']\n";
        compare_valid(src);
    }
}

TEST_CASE("bytecode compiler: do blocks, local function, close and to-be-closed scopes")
{
    compare_valid("do local a = 1; do local b = 2; print(a + b); end end return 3");
    compare_valid("do return 7 end; return 8");
    compare_valid(
        "local log = {} "
        "local mt = {__close = function(self, err) log[#log+1] = self.tag; assert(err == nil) end} "
        "do "
        "  local a <close> = setmetatable({tag = 'a'}, mt) "
        "  do local b <close> = setmetatable({tag = 'b'}, mt); log[#log+1] = 'inner' end "
        "  log[#log+1] = 'mid' "
        "end "
        "log[#log+1] = 'out' "
        "return table.concat(log, ',')");
    compare_valid(
        "local log = {} "
        "local mt = {__close = function(self, err) log[#log+1] = self.tag end} "
        "local function f() local a <close> = setmetatable({tag = 'fn'}, mt); return 42 end "
        "return f(), table.concat(log, ',')");
    compare_valid(
        "local closed = false "
        "local mt = {__close = function() closed = true end} "
        "local f "
        "do "
        "  local c <close> = setmetatable({}, mt) "
        "  local x = 10 "
        "  f = function() return x + (closed and 100 or 0) end "
        "end "
        "return f()");
}

TEST_CASE("bytecode compiler: runtime errors, pcall and deep recursion")
{
    compare_pcall("return nil + 1");
    compare_pcall("local a = nil; return a.x");
    compare_pcall("local a = nil; a.x = 1");
    compare_pcall("local f = nil; return f()");
    compare_pcall("error('custom error', 0)");
    compare_pcall("error({code = 7})");
    compare_pcall("local x = 'abc' + 1; return x");
    compare_pcall("local t = {}; return t.missing.deep");
    compare_pcall("local x <close> = setmetatable({}, {__close = function() error('in close') end}); error('body', 0)");

    compare_valid("local ok, err = pcall(function() error('outer') end); return ok, type(err)");
    compare_valid(
        "local function f(n) return n == 0 and 0 or 1 + f(n - 1) end "
        "local ok, res = pcall(f, 50); return ok, res");
}

TEST_CASE("bytecode compiler: multi-level upvalues, sibling slot reuse and debug API")
{
    // Grandparent local captured through middle function that never names x.
    compare_valid(
        "local function outer() "
        "  local x = 41 "
        "  local function middle() "
        "    local function inner(a) return x + a end "
        "    return inner "
        "  end "
        "  return middle() "
        "end "
        "local f = outer() "
        "return f(1), f(2)");

    // Sibling blocks reuse the same stack slot: captures must NOT alias.
    compare_valid(
        "local f, g "
        "do local x = 10; f = function() return x end end "
        "do local y = 20; g = function() return y end end "
        "return f(), g()");

    // Return from function with open captured local closes it.
    compare_valid(
        "local function make() local x = 7; return function(d) x = x + d; return x end end "
        "local c = make() "
        "return c(1), c(5)");

    // Multiple closures sharing one upvalue and debug.getupvalue/setupvalue/upvaluejoin.
    compare_valid(
        "local function pair() "
        "  local n = 3 "
        "  return function() n = n + 1; return n end, function() return n end "
        "end "
        "local a, b = pair() "
        "local an, av = debug.getupvalue(a, 1) "
        "local bn, bv = debug.getupvalue(b, 1) "
        "debug.setupvalue(a, 1, 100) "
        "local id1 = debug.upvalueid(a, 1) "
        "debug.upvaluejoin(a, 1, b, 1) "
        "local id2 = debug.upvalueid(a, 1) "
        "return an, av, bn, bv, a(), b(), id1 == id2, id1 == id2 and true or false");
    // Note id1 is captured before upvaluejoin and a() increments AFTER upvaluejoin:
    // compare directly via tree differential (both run same calls).

    compare_valid(
        "local a, b = (function() local n = 0; return function() return n end end)(), "
        "                  (function() local n = 0; return function() return n end end)() "
        "debug.upvaluejoin(a, 1, b, 1) "
        "local function inc() local m = 5; return m end "
        "return a == b, debug.getupvalue(a, 1)");
}

TEST_CASE("bytecode compiler: vararg adjustment and logic result truncation")
{
    compare_valid("local function v(...) local a, b = ...; return a, b end return v(7, 8, 9)");
    compare_valid("local function v(...) local a, b, c, d = ...; return a, b, c, d end return v(7, 8)");
    compare_valid("local function v(...) return 1, ... end return v(7, 8, 9)");
    compare_valid("local function v(...) return ..., 1 end return v(7, 8, 9)");
    compare_valid("local function v(...) return (...), ... end return v(7, 8, 9)");
    compare_valid("local function v(...) return select('#', ...), ... end return v(nil, nil)");
    compare_valid("local function f() return 1, 2 end return true and f()");
    compare_valid("local function f() return 1, 2 end return false or f()");
    compare_valid("local function f() return 1, 2 end return false and f()");

    compare_valid(
        "G_t = {sub = {}} "
        "function G_t.sub.fn(a) return a * 3 end "
        "function G_t:m(b) return self == G_t, b end "
        "return G_t.sub.fn(7), G_t:m(9)");
}

TEST_CASE("bytecode compiler: syntax diagnostics match parser for full and single")
{
    compare_valid("");
    compare_valid("  -- comment only\n  ");
    compare_syntax_error("local");
    compare_syntax_error("local = 1");
    compare_syntax_error("return 1 2");
    compare_syntax_error("local x = (1");
    compare_syntax_error("local x = 'unterminated");
    compare_syntax_error("function f(a, b return a end");
    compare_syntax_error("if true then local x = 1");
    compare_syntax_error("local t = {1, 2");
    compare_syntax_error("return 1;\nlocal = ");
    compare_syntax_error("local a = 1 @@");

    // Lowering semantic errors must NOT fire when recognition fails: a bogus
    // attribute inside a syntactically invalid chunk reports only syntax errors.
    {
        const std::string src = "local x <bogus> = 1 local = ";
        Heap heap;
        auto bc = compile_bytecode(heap, src, "badchunk");
        auto pr = compile_source(src, "badchunk");
        REQUIRE_FALSE(bc);
        CHECK(bc.errors == pr.errors);
        for (const auto& e : bc.errors)
            CHECK(e.find("attribute") == std::string::npos);
    }
}

TEST_CASE("bytecode compiler: syntax failures pin line and near token and never return empty errors")
{
    struct Pin
    {
        std::string_view src;
        std::string_view prefix;
        std::string_view suffix;
    };
    const Pin pins[] = {
        {")", "badchunk:1: ", " near ')'"},
        {"return )", "badchunk:1: ", " near ')'"},
        {"42", "badchunk:1: ", " near '42'"},
        {"return 1 2", "badchunk:1: ", " near '2'"},
        {"if true return 1 end", "badchunk:1: ", " near 'return'"},
        {"local x = 1\nreturn )", "badchunk:2: ", " near ')'"},
        {"local x = 1\nif true return 2 end", "badchunk:2: ", " near 'return'"},
    };
    for (const auto& p : pins) {
        INFO("input: " << std::string{p.src});
        Heap h1, h2;
        auto pr_full = compile_source<peg::diag_full>(std::string{p.src}, "badchunk");
        auto bc_full = compile_bytecode<peg::diag_full>(h1, std::string{p.src}, "badchunk");
        CHECK_FALSE(pr_full.ast.has_value());
        CHECK_FALSE(bc_full);
        REQUIRE(pr_full.errors.size() == 1);
        CHECK(bc_full.errors == pr_full.errors);
        CHECK(std::string_view{pr_full.errors[0]}.starts_with(p.prefix));
        CHECK(std::string_view{pr_full.errors[0]}.ends_with(p.suffix));
        CHECK(pr_full.errors[0].find("expected") != std::string::npos);

        auto pr_single = compile_source<peg::diag_single>(std::string{p.src}, "badchunk");
        auto bc_single = compile_bytecode<peg::diag_single>(h2, std::string{p.src}, "badchunk");
        CHECK_FALSE(pr_single.ast.has_value());
        CHECK_FALSE(bc_single);
        REQUIRE(pr_single.errors.size() == 1);
        CHECK(bc_single.errors == pr_single.errors);
        CHECK(std::string_view{pr_single.errors[0]}.starts_with(p.prefix));
        CHECK(std::string_view{pr_single.errors[0]}.ends_with(p.suffix));
    }
}

TEST_CASE("bytecode compiler: lexical failure reports lex error once without parser cascade")
{
    for (const std::string& src : {std::string{"\"unterminated"}, std::string{"local a = 1 @@"}}) {
        INFO("input: " << src);
        Heap h;
        auto pr = compile_source(src, "lexerr");
        auto bc = compile_bytecode(h, src, "lexerr");
        REQUIRE_FALSE(pr.ast.has_value());
        REQUIRE_FALSE(bc);
        REQUIRE(pr.errors.size() == 1);
        CHECK(bc.errors == pr.errors);
        CHECK(pr.errors[0].find(": error:") != std::string::npos);
        CHECK(pr.errors[0].find("near ''") == std::string::npos);
    }
}

TEST_CASE("parser: repeated failed parse drains diagnostics cleanly and fresh parser succeeds")
{
    Tokenizer tok{"if true return 1 end"};
    Parser p{tok.tokenize_stream()};
    REQUIRE_FALSE(p.parse().has_value());
    const auto first = p.take_errors();
    REQUIRE(first.size() == 1);
    REQUIRE_FALSE(p.parse().has_value());
    const auto second = p.take_errors();
    CHECK(second == first);

    Parser clean{Tokenizer{"return 7"}.tokenize_stream()};
    REQUIRE(clean.parse().has_value());
    CHECK(clean.take_errors().empty());
}

TEST_CASE("bytecode compiler: heap overload with manual _ENV binding and AST path untouched")
{
    Heap heap;
    auto r = compile_bytecode(heap, "return 40 + 2");
    REQUIRE(r);
    CHECK(r.closure == nullptr);
    CHECK(r.proto != nullptr);

    std::ostringstream ev_out;
    Evaluator ev(heap, ev_out);
    Closure* c = make_root_closure(ev, r.proto);
    ValueVec vals = ev.call_value(LuaValue::closure(c), {}, 0);
    REQUIRE(vals.size() == 1);
    CHECK(vals[0].as_int() == 42);

    // Same source compiled through compile_source still produces working AST fold.
    auto pr = compile_source("return 40 + 2", "input");
    REQUIRE(pr.ast.has_value());
    ValueVec tv = ev.run(std::move(*pr.ast));
    REQUIRE(tv.size() == 1);
    CHECK(tv[0].as_int() == 42);
}

TEST_CASE("bytecode compiler: VM deep non-tail recursion without C stack growth")
{
    Rig vm;
    const std::string src =
        "local function f(n) return n == 0 and 0 or 1 + f(n - 1) end "
        "return f(5000)";
    auto bc = compile_bytecode(vm.ev, src, "deep");
    INFO("compile errors: " << (bc.errors.empty() ? std::string{} : bc.errors[0]));
    REQUIRE(bc);
    ValueVec vals = vm.ev.call_value(LuaValue::closure(bc.closure), {}, 0);
    REQUIRE(vals.size() == 1);
    CHECK(vals[0].as_int() == 5000);
}
