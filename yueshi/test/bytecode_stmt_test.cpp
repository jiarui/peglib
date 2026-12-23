#include <algorithm>
#include <cctype>
#include <cmath>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "doctest.h"

#include "lua/bytecode.h"
#include "lua/bytecode_compiler.h"
#include "lua/compile.h"
#include "lua/evaluator.h"
#include "lua/goto_check.h"
#include "lua/heap.h"
#include "lua/prototype.h"
#include "lua/value.h"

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
        auto pr = compile_source(src, chunkname, ParserMode::tree);
        for (const auto& e : pr.errors) INFO("tree parse error: ", e);
        REQUIRE(pr.ast.has_value());

        bc = compile_bytecode<peg::diag_full>(vm.ev, src, chunkname);
        INFO("vm compile errors: " << (bc.errors.empty() ? std::string{} : bc.errors.front()));
        INFO("vm disassembly:\n" << (bc.proto ? disassemble(*bc.proto) : std::string{}));
        REQUIRE(bc);
        REQUIRE(bc.proto != nullptr);
        REQUIRE(bc.closure != nullptr);
        REQUIRE(verify(*bc.proto));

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
        run_both(src, chunkname, tree, vm, bc, tree_ok, vm_ok, tree_vals, vm_vals,
                 tree_err, vm_err);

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
            INFO("tree err=" << tree_err << " vm err=" << vm_err);
            CHECK(strip_pos_prefix(tree_err) == strip_pos_prefix(vm_err));
            CHECK(tree.out.str() == vm.out.str());
        }
    }

    void compare_pcall_exact(const std::string& body)
    {
        const std::string src = "return pcall(function()\n" + body + "\nend)";
        CAPTURE(src);
        Rig tree;
        Rig vm;
        BytecodeCompileResult bc;
        bool tree_ok = true, vm_ok = true;
        ValueVec tree_vals, vm_vals;
        std::string tree_err, vm_err;
        run_both(src, "input", tree, vm, bc, tree_ok, vm_ok, tree_vals, vm_vals,
                 tree_err, vm_err);
        REQUIRE(tree_ok);
        REQUIRE(vm_ok);
        REQUIRE(tree_vals.size() >= 2);
        REQUIRE(vm_vals.size() == tree_vals.size());
        REQUIRE(tree_vals[0].is_bool());
        REQUIRE(vm_vals[0].is_bool());
        CHECK(tree_vals[0].as_bool() == vm_vals[0].as_bool());
        if (tree_vals[0].is_bool() && vm_vals[0].is_bool() &&
            !tree_vals[0].as_bool() && !vm_vals[0].as_bool()) {
            CHECK(tree_vals[1].tag == vm_vals[1].tag);
            if (tree_vals[1].is_str() && vm_vals[1].is_str()) {
                CHECK(strip_pos_prefix(tree_vals[1].as_str()->data) ==
                      strip_pos_prefix(vm_vals[1].as_str()->data));
            }
        } else if (tree_vals[0].is_bool() && vm_vals[0].is_bool() &&
                   tree_vals[0].as_bool() && vm_vals[0].as_bool()) {
            for (std::size_t i = 1; i < tree_vals.size(); ++i)
                CHECK(deep_eq(tree_vals[i], vm_vals[i]));
        }
        CHECK(tree.out.str() == vm.out.str());
    }

    void compare_pcall_fails(const std::string& body)
    {
        const std::string src = "return pcall(function()\n" + body + "\nend)";
        CAPTURE(src);
        Rig vm;
        BytecodeCompileResult bc = compile_bytecode<peg::diag_full>(vm.ev, src, "input");
        REQUIRE(bc);
        LuaValue fv = LuaValue::closure(bc.closure);
        Evaluator::RootGuard pin(vm.ev, fv);
        ValueVec vals = vm.ev.call_value(fv, ValueVec{}, 0);
        REQUIRE(vals.size() >= 2);
        REQUIRE(vals[0].is_bool());
        CHECK_FALSE(vals[0].as_bool());
    }

    std::size_t line_of_offset(const std::string& src, std::size_t off)
    {
        std::size_t line = 1;
        for (std::size_t i = 0; i < off && i < src.size(); ++i)
            if (src[i] == '\n') ++line;
        return line;
    }

    void compare_static_error(const std::string& src)
    {
        CAPTURE(src);
        const std::string chunk = "badstmt";
        auto pr = compile_source(src, chunk, ParserMode::tree);
        for (const auto& e : pr.errors) INFO("tree parse error: ", e);
        REQUIRE(pr.ast.has_value());

        std::string expected;
        try {
            check_goto_scopes(*pr.ast, src);
        } catch (const LuaError& e) {
            expected = chunk + ":" + std::to_string(line_of_offset(src, e.offset())) +
                       ": " + e.what();
        }
        REQUIRE_FALSE(expected.empty());

        for (bool single : {false, true}) {
            Heap heap;
            BytecodeCompileResult bc = single
                ? compile_bytecode<peg::diag_single>(heap, src, chunk)
                : compile_bytecode<peg::diag_full>(heap, src, chunk);
            INFO("single=" << single << " bc errors: "
                           << (bc.errors.empty() ? std::string{} : bc.errors.front()));
            INFO("expected: " << expected);
            CHECK_FALSE(bc);
            CHECK(bc.proto == nullptr);
            CHECK(bc.closure == nullptr);
            REQUIRE(bc.errors.size() == 1);
            CHECK(bc.errors[0] == expected);
        }
    }

    void expect_compile_error(const std::string& src, std::string_view needle,
                              std::uint32_t line)
    {
        Heap heap;
        auto bc = compile_bytecode<peg::diag_full>(heap, src, "limchunk");
        INFO("errors: " << (bc.errors.empty() ? std::string{} : bc.errors.front()));
        CHECK_FALSE(bc);
        CHECK(bc.proto == nullptr);
        CHECK(bc.closure == nullptr);
        REQUIRE_FALSE(bc.errors.empty());
        const std::string prefix = "limchunk:" + std::to_string(line) + ": ";
        CHECK(bc.errors[0].rfind(prefix, 0) == 0);
        CHECK(bc.errors[0].find(needle) != std::string::npos);
    }

    struct DisLine {
        std::uint32_t pc{0};
        std::string op;
        std::string operands;
        std::string annot;
    };

    std::vector<DisLine> parse_dis(const std::string& text, const std::string& proto_path)
    {
        std::vector<DisLine> out;
        const std::string header = ".proto\t" + proto_path + "\t";
        std::istringstream in(text);
        std::string line;
        bool in_target = false;
        while (std::getline(in, line)) {
            if (line.rfind(".proto\t", 0) == 0) {
                in_target = (line.rfind(header, 0) == 0);
                continue;
            }
            if (!in_target || line.empty() || line[0] == '.') continue;
            std::vector<std::string> parts;
            std::size_t start = 0;
            while (true) {
                const std::size_t tab = line.find('\t', start);
                if (tab == std::string::npos) {
                    parts.push_back(line.substr(start));
                    break;
                }
                parts.push_back(line.substr(start, tab - start));
                start = tab + 1;
            }
            if (parts.size() < 5) continue;
            DisLine dl;
            dl.pc = static_cast<std::uint32_t>(std::stoul(parts[0]));
            dl.op = parts[2];
            dl.operands = parts[3];
            dl.annot = parts[4];
            out.push_back(std::move(dl));
        }
        return out;
    }

    std::uint64_t annot_target(const DisLine& dl)
    {
        REQUIRE(dl.annot.rfind("-> ", 0) == 0);
        return static_cast<std::uint64_t>(std::stoull(dl.annot.substr(3)));
    }

    BytecodeCompileResult must_compile(Heap& heap, const std::string& src)
    {
        auto bc = compile_bytecode<peg::diag_full>(heap, src, "golden");
        INFO("compile errors: " << (bc.errors.empty() ? std::string{} : bc.errors.front()));
        REQUIRE(bc);
        return bc;
    }
} // namespace

TEST_CASE("bytecode stmt: if elseif else branches and side effect order")
{
    compare_valid(R"(
        local out = {}
        local function log(x) out[#out + 1] = x; return x end
        local x = 0
        if log(false) then
            x = 1
        elseif log(true) then
            x = 2
        elseif log(true) then
            error("unreachable branch")
        else
            x = 3
        end
        local y = 0
        if false then y = 1 end
        if nil then y = 2 elseif 0 then y = 3 else y = 4 end
        local z = 10
        do local z = 99; z = z + 1 end
        if x == 2 and y == 3 then z = z + 5 end
        return table.concat(out, ","), x, y, z
    )");

    compare_valid(R"(
        local r = {}
        for i = 1, 8 do
            if i == 1 then r[i] = "one"
            elseif i == 2 or i == 3 then r[i] = "two-three"
            elseif i % 2 == 0 then
                if i == 4 then r[i] = "four" else r[i] = "even" end
            else r[i] = "odd" end
        end
        return table.concat(r, "|")
    )");

    compare_valid("if true then return 1 else return 2 end");
    compare_valid("if false then return 1 elseif true then return 3 else return 4 end");
    compare_valid("local a, b = 0, 0; if false then a = 1 end; return a, b");

    Heap heap;
    auto bc = must_compile(heap, "if a then b() elseif c then d() else e() end return 1");
    const auto lines = parse_dis(disassemble(*bc.proto), "0");
    int test_count = 0;
    for (const auto& dl : lines) if (dl.op == "TEST") ++test_count;
    CHECK(test_count == 2);
}

TEST_CASE("bytecode stmt: while loops nested breaks and captured locals")
{
    compare_valid(R"(
        local i, s = 0, 0
        while i < 10 do
            i = i + 1
            if i % 3 == 0 then
                do
                    if i == 6 then break end
                    s = s + i
                end
            else
                s = s + i * 10
            end
        end
        return i, s
    )");

    compare_valid(R"(
        local log = {}
        local outer = 0
        while outer < 3 do
            outer = outer + 1
            local inner = 0
            while true do
                inner = inner + 1
                log[#log + 1] = outer * 10 + inner
                if inner == 3 then break end
            end
            if outer == 2 then break end
        end
        return table.concat(log, ",")
    )");

    compare_valid(R"(
        local fs = {}
        local i = 1
        while i <= 5 do
            local x = i * 100
            fs[i] = function() return x end
            i = i + 1
        end
        return fs[1](), fs[2](), fs[3](), fs[4](), fs[5]()
    )");

    compare_valid(R"(
        local s = 0
        while true do
            s = s + 1
            break
            s = s + 1000
        end
        return s
    )");

    compare_valid("local x = 0 while false do x = 1 end return x");
    compare_valid(R"(
        local i, s = 0, 0
        while i < 5 do
            i = i + 1
            if i == 3 then goto continue end
            s = s + i
            ::continue::
        end
        return s
    )");

    Rig owner;
    Heap heap;
    auto bc = must_compile(heap, "local s = 0 while s < 3 do s = s + 1 end return s");
    const auto lines = parse_dis(disassemble(*bc.proto), "0");
    bool saw_neg_jmp = false;
    bool saw_test = false;
    for (const auto& dl : lines) {
        if (dl.op == "TEST") saw_test = true;
        if (dl.op == "JMP") {
            const auto target = annot_target(dl);
            if (target < dl.pc) saw_neg_jmp = true;
        }
    }
    CHECK(saw_test);
    CHECK(saw_neg_jmp);
}

TEST_CASE("bytecode stmt: repeat until body scope and close ordering")
{
    SUBCASE("r1")
    {
    compare_valid(R"(
        local x = 100
        local n = 0
        local log = {}
        repeat
            local x = n
            n = n + 1
            log[#log + 1] = x
        until x >= 3
        return x, n, table.concat(log, ",")
    )");

    }
    SUBCASE("r2")
    {
    compare_valid(R"(
        local n = 0
        repeat
            n = n + 1
            if n == 2 then break end
        until (function() error("cond must not run on break") end)()
        return n
    )");

    }
    SUBCASE("r3")
    {
    compare_valid(R"(
        local log = {}
        local outer = 0
        repeat
            outer = outer + 1
            local inner = 0
            repeat
                inner = inner + 1
                log[#log + 1] = outer * 100 + inner
                if inner == 2 then break end
            until inner > 50
            if outer == 3 then break end
        until outer > 50
        return table.concat(log, ",")
    )");

    }
    SUBCASE("r4")
    {
    compare_valid(R"(
        local order = {}
        local mt = {__close = function(self) order[#order + 1] = "close" .. self.id end}
        local i = 0
        repeat
            i = i + 1
            local a <close> = setmetatable({id = 1}, mt)
            local b <close> = setmetatable({id = 2}, mt)
            local done = (function() order[#order + 1] = "cond" .. i; return i >= 3 end)()
        until done
        return table.concat(order, ",")
    )");

    }
    SUBCASE("r5")
    {
    compare_valid(R"(
        local order = {}
        local mt = {__close = function(self) order[#order + 1] = "c" .. self.id end}
        local i = 0
        repeat
            i = i + 1
            local a <close> = setmetatable({id = i}, mt)
            if i == 2 then break end
        until false
        return table.concat(order, ",")
    )");

    }
    SUBCASE("r6")
    {
    compare_valid(R"(
        local s = 0
        repeat
            s = s + 1
            local y = 10
            if s == 1 then
                local f = function() return y end
            end
        until s >= 3
        return s
    )");

    }
    SUBCASE("r7")
    {
    compare_valid(R"(
        local out = {}
        local k = 0
        repeat
            k = k + 1
            if k == 1 then
                repeat
                    local z = k
                    out[#out + 1] = function() return z end
                    break
                until true
            end
        until k >= 2
        return out[1](), k
    )");

    }
}

TEST_CASE("bytecode stmt: numeric for integer float step and scoping")
{
    compare_valid("local s = 0 for i = 1, 10 do s = s + i end return s");
    compare_valid("local t = {} for i = 5, 1, -2 do t[#t + 1] = i end return table.concat(t, ',')");
    compare_valid("local t = {} for i = 1, 2.5, 0.5 do t[#t + 1] = i end return #t, t[1], t[#t]");
    compare_valid("local s = 0 for i = 1, 10, 3 do s = s + i end return s");
    compare_valid("local called = 0 for i = 5, 1 do called = called + 1 end for j = 1, 5, -1 do called = called + 10 end return called");
    compare_valid("local i = 0 for i = 1, 4 do i = 100 end return i");
    compare_valid("local i = 10 local s = 0 for i = i, i + 2 do s = s + i end return i, s");
    compare_valid("local s = 0 for i = 1, 3 do for j = 1, 4 do if j == 3 then break end if i == 2 then break end s = s + i * 10 + j end end return s");
    compare_valid("for i = 1, 5 do break end return 'after break'");

    compare_valid(R"(
        local fs = {}
        for i = 1, 4 do
            fs[i] = function() i = i + 10; return i end
        end
        return fs[1](), fs[1](), fs[2](), fs[3]()
    )");

    compare_valid(R"(
        local log = {}
        local function side(x) log[#log + 1] = x; return x end
        for i = side(1), side(3), side(1) do side(i + 100) end
        return table.concat(log, ",")
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(self) log[#log + 1] = "c" .. self.id end}
        for i = 1, 4 do
            local a <close> = setmetatable({id = i}, mt)
            if i == 3 then break end
        end
        return table.concat(log, ",")
    )");

    compare_pcall_exact("for i = 'bad', 3 do end");
    compare_pcall_exact("for i = 1, 3, 0 do end");
    compare_pcall_fails("for i = 1, 'bad' do end");
    compare_pcall_fails("for i = 1, 3, 'bad' do end");

    Heap heap;
    auto bc = must_compile(heap, "local s = 0 for i = 1, 10 do s = s + i end return s");
    const auto lines = parse_dis(disassemble(*bc.proto), "0");
    const DisLine* prep = nullptr;
    const DisLine* loop = nullptr;
    for (const auto& dl : lines) {
        if (dl.op == "FORPREP" && !prep) prep = &dl;
        if (dl.op == "FORLOOP" && !loop) loop = &dl;
    }
    REQUIRE(prep != nullptr);
    REQUIRE(loop != nullptr);
    CHECK(annot_target(*prep) == loop->pc + 1);
    CHECK(annot_target(*loop) == prep->pc + 1);
}

TEST_CASE("bytecode stmt: generic for iterators multret and breaks")
{
    compare_valid("local s = 0 for i, v in ipairs({10, 20, 30, 40}) do s = s + i * v end return s");

    compare_valid(R"(
        local t = {a = 3, b = 4, c = 5}
        local ks, vs, n = 0, 0, 0
        for k, v in pairs(t) do
            if k == "a" then ks = ks + 1 elseif k == "b" then ks = ks + 2 elseif k == "c" then ks = ks + 3 end
            vs = vs + v
            n = n + 1
        end
        return ks, vs, n
    )");

    compare_valid(R"(
        local function iter(s, c)
            if c >= s then return nil end
            return c + 1, (c + 1) * 10, "extra"
        end
        local out = {}
        for a, b, c, d in iter, 5, 0 do
            out[#out + 1] = a .. ":" .. b .. ":" .. c .. ":" .. tostring(d)
        end
        return table.concat(out, "|")
    )");

    compare_valid(R"(
        local calls = 0
        local function it(s, c)
            calls = calls + 1
            if c >= 10 then return nil end
            return c + 1
        end
        local sum = 0
        for k in it, nil, 0 do
            sum = sum + k
            if k == 3 then break end
        end
        return sum, calls
    )");

    compare_valid(R"(
        local function it(s, c) return nil end
        local n = 0
        for a, b in it do n = n + 1; if a == nil and b == nil then n = n + 1 end end
        return n
    )");

    compare_valid("local n = 0 for a in (function() return nil end) do n = n + 1 end return n");

    compare_valid(R"(
        local fs = {}
        for k, v in ipairs({"a", "b", "c"}) do
            fs[k] = function() return k, v end
        end
        local a1, b1 = fs[1]()
        local a2, b2 = fs[2]()
        local a3, b3 = fs[3]()
        return a1, b1, a2, b2, a3, b3
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(self) log[#log + 1] = self.id end}
        for i = 1, 3 do
            local c <close> = setmetatable({id = i}, mt)
            for k in ipairs({5, 6, 7}) do
                if k == 2 then break end
            end
            if i == 2 then break end
        end
        return table.concat(log, ",")
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(self) log[#log + 1] = "g" .. self.id end}
        local function gen(s, c)
            if c >= 5 then return nil end
            return c + 1
        end
        for v in gen, nil, 0 do
            local c <close> = setmetatable({id = v}, mt)
            if v == 2 then break end
        end
        return table.concat(log, ",")
    )");

    compare_pcall_fails("for k in 123 do end");

    Heap heap;
    auto bc = must_compile(heap, "local s = 0 for k, v in ipairs(t) do s = s + k end return s");
    const auto lines = parse_dis(disassemble(*bc.proto), "0");
    const DisLine* tc = nullptr;
    const DisLine* tl = nullptr;
    for (const auto& dl : lines) {
        if (dl.op == "TFORCALL" && !tc) tc = &dl;
        if (dl.op == "TFORLOOP" && !tl) tl = &dl;
    }
    REQUIRE(tc != nullptr);
    REQUIRE(tl != nullptr);
    CHECK(tl->pc == tc->pc + 1);
    CHECK(annot_target(*tl) < tc->pc);
    bool found_entry_jmp = false;
    for (const auto& dl : lines) {
        if (dl.op == "JMP" && dl.pc < tl->pc && annot_target(dl) == tc->pc)
            found_entry_jmp = true;
    }
    CHECK(found_entry_jmp);
}

TEST_CASE("bytecode stmt: list assignment surplus evaluation and multret")
{
    compare_valid(R"(
        local log = {}
        local function f() log[#log + 1] = "f"; return 1, 2, 3 end
        local function g() log[#log + 1] = "g"; return 10, 20 end
        local function h() log[#log + 1] = "h"; return 100 end
        local a = f(), g()
        local b, c = f(), g(), h()
        local d, e, f2, g2 = f(), g()
        local x, y, z = f()
        return a, b, c, d, e, f2, g2, x, y, z, table.concat(log, ",")
    )");

    compare_valid("local a, b, c, d = 1, 2, 3, 4, 5, 6 return a, b, c, d");
    compare_valid("local a, b, c = nil return a == nil, b == nil, c == nil");

    compare_valid(R"(
        local log = {}
        local function side(n) log[#log + 1] = n; return function() return nil end end
        for a in side(1), side(2), side(3), nil, side(4), side(5) do break end
        return table.concat(log, ",")
    )");

    compare_valid(R"(
        local t = {}
        local function f() return 1, 2, 3 end
        t[1], t[2], t[3] = f(), f()
        local a, b = t[1], t[2]
        a, b = b, a
        return t[1], t[2], t[3], a, b
    )");
}

TEST_CASE("bytecode stmt: local function recursion mutual and shadow")
{
    compare_valid(R"(
        local function fact(n)
            if n <= 1 then return 1 end
            return n * fact(n - 1)
        end
        local function outer()
            local function inner(n) return fact(n) + 1 end
            local function nest() local function deep() return inner(4) end return deep() end
            return nest()
        end
        return fact(6), outer()
    )");

    compare_valid(R"(
        local out = {}
        local function make(n)
            local function acc(k) if k == 0 then return n end return n + acc(k - 1) end
            return acc(n)
        end
        out[1] = make(3)
        do local function make(x) return x * 2 end out[2] = make(3) end
        out[3] = make(3)
        return out[1], out[2], out[3]
    )");

    compare_valid(R"(
        local even
        local function odd(n) if n == 0 then return false end return even(n - 1) end
        even = function(n) if n == 0 then return true end return odd(n - 1) end
        return even(20), odd(21)
    )");

    compare_valid("return (function() return 7 end)(), (function() return 8, 9 end)()");
}

TEST_CASE("bytecode stmt: close const and scope exit ordering")
{
    compare_valid(R"(
        local log = {}
        local mt = {__close = function(v, e) log[#log + 1] = v.id .. ":" .. tostring(e) end}
        do
            local a <close> = setmetatable({id = "a"}, mt)
            do
                local b <close> = setmetatable({id = "b"}, mt)
                log[#log + 1] = "body"
            end
            log[#log + 1] = "after inner"
        end
        return table.concat(log, ",")
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(v) log[#log + 1] = v.id end}
        local n1, n2 = nil, false
        do
            local a <close> = n1
            local b <close> = n2
            log[#log + 1] = "inside"
        end
        return table.concat(log, ","), 42
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(v) log[#log + 1] = v.id end}
        local function f()
            local a <close> = setmetatable({id = 1}, mt)
            local b <close> = setmetatable({id = 2}, mt)
            return 10, 20
        end
        local x, y = f()
        return x, y, table.concat(log, ",")
    )");

    compare_valid(R"(
        local closed = 0
        local mt = {__close = function(v) closed = closed + 1 end}
        local function f()
            local a <close> = setmetatable({}, mt)
            return 99
        end
        local r = f()
        return r, closed
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(v) log[#log + 1] = v.id end}
        local function target(x) log[#log + 1] = "fn" .. x; return x end
        local function caller()
            local a <close> = setmetatable({id = 5}, mt)
            return target(5)
        end
        local r = caller()
        return r, #log
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(v) log[#log + 1] = v.id end}
        do
            local x <close> = setmetatable({id = "outer"}, mt)
            local n = 0
            while n < 3 do
                n = n + 1
                local y <close> = setmetatable({id = "in" .. n}, mt)
                if n == 2 then
                    do
                        local z <close> = setmetatable({id = "z" .. n}, mt)
                        if n == 2 then goto out end
                    end
                end
            end
            ::out::
        end
        return table.concat(log, ",")
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(v) log[#log + 1] = v.id end}
        local function maker()
            local x <close> = setmetatable({id = "maker"}, mt)
            local v = 7
            return function() return v end
        end
        local f = maker()
        return f(), table.concat(log, ",")
    )");

    compare_pcall_exact("local x <close> = 123; local y = 1; y = 2");
    compare_pcall_exact("local x <close> = setmetatable({}, {__close = function() error('close boom') end}); return 1");
    compare_valid("local x <const> = 5 do local x = 10 x = 20 end return x");
    compare_valid("local x <const> = 5 local function f() return x * 2 end return f()");

    compare_static_error("local x <const> = 1\nx = 2");
    compare_static_error("local a <const>, b = 1, 2\na, b = 3, 4");
    compare_static_error("local x <bogus> = 1");

    expect_compile_error("local a <const> = 1\nlocal f = function() a = 2 end", "attempt to assign to const variable 'a'", 2);
    expect_compile_error("local a <const> = 1\na = 2\n", "attempt to assign to const variable 'a'", 2);
}

TEST_CASE("bytecode stmt: goto forward backward nested and loop continue")
{
    compare_valid(R"(
        local s = 0
        goto skip
        s = 1000
        ::skip::
        s = s + 5
        return s
    )");

    compare_valid(R"(
        local i, s = 0, 0
        ::again::
        i = i + 1
        if i % 2 == 1 then s = s + i end
        if i < 7 then goto again end
        return i, s
    )");

    compare_valid(R"(
        local log = {}
        for i = 1, 5 do
            if i % 2 == 0 then goto continue end
            log[#log + 1] = i
            ::continue::
        end
        for k = 1, 5 do
            if k == 3 then goto skip end
            log[#log + 1] = k * 10
            ::skip::
        end
        return table.concat(log, ",")
    )");

    compare_valid(R"(
        local log = {}
        local i = 0
        while i < 4 do
            i = i + 1
            if i == 2 then goto continue end
            log[#log + 1] = i
            ::continue::
        end
        local j = 0
        repeat
            j = j + 1
            if j == 2 then goto cont2 end
            log[#log + 1] = j * 100
            ::cont2::
        until j >= 4
        return table.concat(log, ",")
    )");

    compare_valid(R"(
        local out = {}
        local n = 0
        do
            ::again::
            local x = n + 1
            out[#out + 1] = x
            n = n + 1
            if n < 4 then goto again end
        end
        return out[1], out[2], out[3], out[4], n
    )");

    {
        // Standard lexical cells: each re-declared local x gets a distinct closed
        // upvalue (tree-walker's hash Environment aliases open_env slots by name).
        Rig vm;
        const std::string src = R"(
            local out = {}
            local n = 0
            do
                ::again::
                local x = n + 1
                out[#out + 1] = function() return x end
                n = n + 1
                if n < 4 then goto again end
            end
            return out[1](), out[2](), out[3](), out[4]()
        )";
        auto bc = compile_bytecode<peg::diag_full>(vm.ev, src, "goto_cells");
        REQUIRE(bc);
        LuaValue fv = LuaValue::closure(bc.closure);
        Evaluator::RootGuard pin(vm.ev, fv);
        ValueVec vals = vm.ev.call_value(fv, ValueVec{}, 0);
        REQUIRE(vals.size() == 4);
        for (int i = 0; i < 4; ++i) {
            REQUIRE(vals[i].is_int());
            CHECK(vals[i].as_int() == i + 1);
        }
    }

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(v) log[#log + 1] = "close" .. v.id end}
        local x = 0
        do
            local a <close> = setmetatable({id = "a"}, mt)
            do
                local b <close> = setmetatable({id = "b"}, mt)
                x = 42
                goto outside
            end
        end
        ::outside::
        return x, table.concat(log, ",")
    )");

    compare_valid(R"(
        local n = 0
        do
            ::L::
            n = n + 1
            if n < 3 then
                do
                    local y = n
                    if y < 10 then goto L end
                end
            end
        end
        return n
    )");

    compare_valid("local x = 1; goto L; ::L:: local y = 2; return x + y");
    compare_valid("goto L; ::L:: return 77");
    compare_valid("::L:: return 88");
}

TEST_CASE("bytecode stmt: goto static errors R1 to R4 match check_goto_scopes")
{
    compare_static_error("goto missing");
    compare_static_error("goto a\nlocal x = 1");
    compare_static_error("do ::a:: end\ngoto a");
    compare_static_error("goto a\ndo ::a:: end");
    compare_static_error("do ::a:: end\nlocal f = function() goto a end");
    compare_static_error("goto L\nlocal x = 1\n::L::\nreturn x");
    compare_static_error("local x = 0\ngoto L\nlocal x = 1\n::L::\nreturn x");
    compare_static_error("goto a\ngoto b");
    compare_static_error("::L::\n::L::\n");
    compare_static_error("::L::\ndo ::L:: end");
    compare_static_error("repeat\ngoto L\nlocal x = 1\n::L::\nuntil true");
    compare_static_error("break");
    compare_static_error("do\n  break\nend");
    compare_static_error("while true do\n  local f = function() break end\n  break\nend");
    compare_static_error("while true do\n  local g = function() goto nowhere end\n  break\nend");

    compare_valid("local r = 0 do goto L local x = 1 ::L:: end r = 5 return r");
    compare_static_error("goto L\nlocal x = 1\n::L::\nreturn 5");
    compare_valid("local x = 9\nlocal c = 0\n::L::\nlocal y = 1\nc = c + 1\nif c < 3 then goto L end\nreturn x + c");
}

TEST_CASE("bytecode stmt: tail calls and deep return chains")
{
    compare_valid(R"(
        local function f(a, b) return a + b, a * b end
        local function g(x) return f(x, 3) end
        return g(10)
    )");

    compare_valid("local function f(...) return ... end local a, b, c = f(1, 2, 3) return a, b, c");
    compare_valid("local function f() return 1, 2, 3 end return (f()), f(), 9");

    {
        Rig vm;
        const std::string src = R"(
            local function count(n, acc)
                if n == 0 then return acc end
                return count(n - 1, acc + n)
            end
            return count(5000, 0)
        )";
        auto bc = compile_bytecode<peg::diag_full>(vm.ev, src, "tail");
        INFO("errors: " << (bc.errors.empty() ? std::string{} : bc.errors.front()));
        REQUIRE(bc);
        LuaValue fv = LuaValue::closure(bc.closure);
        Evaluator::RootGuard pin(vm.ev, fv);
        ValueVec vals = vm.ev.call_value(fv, ValueVec{}, 0);
        REQUIRE(vals.size() == 1);
        CHECK(vals[0].is_int());
        CHECK(vals[0].as_int() == 5000LL * 5001LL / 2LL);

        const std::string dis = disassemble(*bc.proto);
        CHECK(dis.find("\tTAILCALL\t") != std::string::npos);

        compare_pcall_exact("local function even(n) if n == 0 then return true end return (function() return true end)() end return even(10)");
    }

    compare_valid(R"(
        local function odd(n) if n == 0 then return false end return even(n - 1) end
        function even(n) if n == 0 then return true end return odd(n - 1) end
        return even(30), odd(31)
    )");
}

TEST_CASE("bytecode stmt: golden bytecode loop and close layout invariants")
{
    Heap heap;
    {
        auto bc = must_compile(heap, "local x = 0 repeat x = x + 1 until x >= 3 return x");
        const auto lines = parse_dis(disassemble(*bc.proto), "0");
        bool neg_jmp = false;
        for (const auto& dl : lines) {
            if (dl.op == "JMP" && annot_target(dl) < dl.pc) neg_jmp = true;
        }
        CHECK(neg_jmp);
    }
    {
        auto bc = must_compile(heap, R"(
            local mt = {__close = function() end}
            for i = 1, 3 do
                local c <close> = setmetatable({}, mt)
                local f = function() return i end
                if i == 2 then break end
            end
        )");
        REQUIRE(verify(*bc.proto));
        const auto lines = parse_dis(disassemble(*bc.proto), "0");
        int tbc = 0, close = 0, forprep = 0, forloop = 0;
        for (const auto& dl : lines) {
            if (dl.op == "TBC") ++tbc;
            if (dl.op == "CLOSE") ++close;
            if (dl.op == "FORPREP") ++forprep;
            if (dl.op == "FORLOOP") ++forloop;
        }
        CHECK(tbc >= 1);
        CHECK(close >= 2);
        CHECK(forprep == 1);
        CHECK(forloop == 1);
    }
}

TEST_CASE("bytecode stmt: limits diagnostics and heap cleanup")
{
    {
        std::string names;
        for (int i = 1; i <= 300; ++i) {
            if (i > 1) names += ", ";
            names += "a" + std::to_string(i);
        }
        expect_compile_error("\n\nlocal " + names + " = 1", "too many values in list", 3);

        auto block_locals = [](char prefix, int lo, int hi) {
            std::string out = "local ";
            for (int i = lo; i <= hi; ++i) {
                if (i > lo) out += ", ";
                out += std::string(1, prefix) + std::to_string(i);
            }
            return out;
        };
        const std::string nested = "do\n  " + block_locals('a', 1, 100) + "\n  do\n    " +
            block_locals('b', 1, 100) + "\n    do\n      " +
            block_locals('c', 1, 100) + "\n    end\n  end\nend";
        expect_compile_error(nested, "too many registers", 6);
    }
    {
        std::string params;
        for (int i = 1; i <= 300; ++i) {
            if (i > 1) params += ", ";
            params += "p" + std::to_string(i);
        }
        expect_compile_error("\nfunction f(" + params + ") end", "too many parameters", 2);
    }
    {
        std::string gs, as, sum;
        std::vector<std::string> terms;
        for (int i = 1; i <= 45; ++i) {
            if (i > 1) gs += ", ";
            gs += "g" + std::to_string(i);
            terms.push_back("g" + std::to_string(i));
        }
        for (int i = 1; i <= 255; ++i) {
            if (i > 1) as += ", ";
            as += "a" + std::to_string(i);
            terms.push_back("a" + std::to_string(i));
        }
        for (const auto& t : terms) {
            if (!sum.empty()) sum += " + ";
            sum += t;
        }
        const std::string src = "local " + gs + "\nlocal function outer()\nlocal " + as +
            "\nreturn function() return " + sum + " end\nend";
        Heap heap;
        auto bc = compile_bytecode<peg::diag_full>(heap, src, "limchunk");
        INFO("upvalue limit errors: "
             << (bc.errors.empty() ? std::string{} : bc.errors.front()));
        CHECK_FALSE(bc);
        CHECK(bc.proto == nullptr);
        REQUIRE_FALSE(bc.errors.empty());
        CHECK(bc.errors[0].find("too many upvalues") != std::string::npos);
    }

    // Failed compilations must not poison Heap or subsequent compilations.
    Rig vm;
    for (int round = 0; round < 3; ++round) {
        auto bad = compile_bytecode<peg::diag_full>(
            vm.ev, "local a = 1 local t = {1, 2, 3} local x <const> = 5 x = 6", "badchunk");
        CHECK_FALSE(bad);
        vm.ev.gc_force();
        auto good = compile_bytecode<peg::diag_full>(
            vm.ev, "local s = 0 for i = 1, 10 do s = s + i end return function() return s end",
            "goodchunk");
        REQUIRE(good);
        LuaValue fv = LuaValue::closure(good.closure);
        Evaluator::RootGuard pin(vm.ev, fv);
        ValueVec vals = vm.ev.call_value(fv, ValueVec{}, 0);
        REQUIRE(vals.size() == 1);
        REQUIRE(vals[0].is_closure());
        Evaluator::RootGuard inner_root(vm.ev, vals[0]);
        vm.ev.gc_force();
        ValueVec inner = vm.ev.call_value(vals[0], ValueVec{}, 0);
        REQUIRE(inner.size() == 1);
        CHECK(inner[0].as_int() == 55);
        vm.ev.gc_force();
    }
}

TEST_CASE("bytecode stmt: GC pressure with bytecode closures and upvalues")
{
    compare_valid(R"(
        local saved = {}
        for i = 1, 20 do
            local x = i * 3
            saved[i] = function() return x end
            if i % 4 == 0 then collectgarbage("collect") end
        end
        local function outer()
            local y = 100
            local function inner()
                local z = 23
                collectgarbage("collect")
                return y + z
            end
            collectgarbage("collect")
            return inner
        end
        _G.gc_fn = outer()
        collectgarbage("collect")
        local a = _G.gc_fn()
        collectgarbage("collect")
        local s = 0
        for i = 1, 20 do s = s + saved[i]() end
        return a, s
    )");

    compare_valid(R"(
        local escaped
        do
            local x = 77
            escaped = function() collectgarbage("collect") return x end
        end
        for k = 1, 50 do
            local t = {k, k + 1, s = "str" .. k}
            collectgarbage("collect")
        end
        _G.esc = escaped
        escaped = nil
        collectgarbage("collect")
        return _G.esc()
    )");

    compare_valid(R"(
        local log = {}
        local mt = {__close = function(v) log[#log + 1] = v.id end}
        for i = 1, 4 do
            local x <close> = setmetatable({id = i}, mt)
            if i % 2 == 1 then goto continue end
            log[#log + 1] = "body" .. i
            ::continue::
        end
        return table.concat(log, ",")
    )");
}

TEST_CASE("bytecode stmt: nested const upvalue rejection and pin GC regression")
{
    {
        const std::string src =
            "local xx;\n"
            "local xxx <const> = 20;\n"
            "local yyy;\n"
            "local function foo ()\n"
            "  local abc = xx + yyy + xxx;\n"
            "  return function () return function () xxx = yyy end end\n"
            "end\n";
        Heap heap;
        auto bc = compile_bytecode<peg::diag_full>(heap, src, "upconst");
        INFO("errors: " << (bc.errors.empty() ? std::string{} : bc.errors.front()));
        CHECK_FALSE(bc);
        CHECK(bc.proto == nullptr);
        REQUIRE(bc.errors.size() == 1);
        CHECK(bc.errors[0].find("attempt to assign to const variable 'xxx'") !=
              std::string::npos);
    }

    // Exercises CALL/TAILCALL/TFORCALL builtin and iterator paths that move
    // argument vectors into call_value. Root slots must not retain dangling
    // element pointers across subsequent collectgarbage("collect") calls.
    compare_valid(R"(
        local function it(s, c)
            if c < 50 then return c + 1, c * 2 end
            return nil
        end
        local s = 0
        for k, v in it, nil, 0 do
            s = s + k + v + math.floor(0.5) + string.len("abcd")
            if k % 5 == 0 then collectgarbage("collect") end
        end
        local function leaf(x) return x + 1 end
        for i = 1, 200 do
            local a = math.abs(-i)
            local b = string.sub("hello world", 1, 5)
            local c, d = pcall(leaf, i)
            local r = math.max(a, i) + string.len(b)
            if i % 10 == 0 then collectgarbage("collect") end
            s = s + (c and 1 or 0) + d + r
        end
        return s
    )");

    compare_valid(R"(
        local function tailf(x) return x, x + 1 end
        local s = 0
        for i = 1, 100 do
            local a, b = tailf(i)
            local ok, v = pcall(function() return math.floor(a) + b end)
            s = s + (ok and v or 0)
            if i % 7 == 0 then collectgarbage("collect") end
        end
        return s
    )");
}
