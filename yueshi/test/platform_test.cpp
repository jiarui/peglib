#include <cstdio>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>

#include "doctest.h"

#include "lua/evaluator.h"
#include "lua/lex.h"
#include "lua/parser.h"
#include "lua/platform.h"
#include "lua/value.h"

using namespace ys::lua;

namespace
{
    struct PlatformRig {
        Heap heap;
        std::ostringstream out;
        std::unique_ptr<Evaluator> ev;

        PlatformRig() : ev(std::make_unique<Evaluator>(heap, out)) {}

        ValueVec run(std::string_view src)
        {
            auto toks = Tokenizer{std::string{src}}.tokenize_stream();
            Parser p{std::move(toks)};
            auto ast = p.parse();
            REQUIRE_MESSAGE(ast.has_value(), "parse failed");
            REQUIRE(p.take_errors().empty());
            ev->set_debug_source(std::string{src}, "platform_test");
            return ev->run(std::move(*ast));
        }

        LuaValue run1(std::string_view src)
        {
            auto r = run(src);
            REQUIRE_FALSE(r.empty());
            return r[0];
        }
    };

    std::string as_s(const LuaValue& v)
    {
        REQUIRE(v.is_str());
        return v.as_str()->data;
    }
}

TEST_CASE("platform: three-level nested coroutine resume/yield unwinds to correct stacks")
{
    PlatformRig rig;
    auto r = rig.run(R"lua(
        local trace = {}
        local C = coroutine.create(function()
            local x = coroutine.yield('yield-C1')
            table.insert(trace, 'C got ' .. tostring(x))
            return 'ret-C'
        end)
        local B = coroutine.create(function()
            local ok, v = coroutine.resume(C)
            table.insert(trace, 'B saw ' .. tostring(v))
            local y = coroutine.yield('yield-B1:' .. tostring(v))
            table.insert(trace, 'B got ' .. tostring(y))
            local ok2, v2 = coroutine.resume(C, 'arg-to-C')
            table.insert(trace, 'B saw2 ' .. tostring(v2))
            return 'ret-B'
        end)
        local A = coroutine.create(function()
            local ok, v = coroutine.resume(B)
            table.insert(trace, 'A saw ' .. tostring(v))
            local z = coroutine.yield('yield-A1')
            table.insert(trace, 'A got ' .. tostring(z))
            local ok2, v2 = coroutine.resume(B, 'arg-to-B')
            table.insert(trace, 'A saw2 ' .. tostring(v2))
            return 'ret-A'
        end)
        local r1 = {coroutine.resume(A)}
        local sB1 = coroutine.status(B)
        local sC1 = coroutine.status(C)
        local r2 = {coroutine.resume(A, 'hello-A')}
        local summary = tostring(r1[1]) .. ',' .. tostring(r1[2]) .. ' | '
            .. tostring(r2[1]) .. ',' .. tostring(r2[2])
            .. ' | ' .. sB1 .. '/' .. sC1 .. '/'
            .. coroutine.status(B) .. '/' .. coroutine.status(C)
        return summary, table.concat(trace, ';')
    )lua");
    REQUIRE(r.size() == 2);
    CHECK(as_s(r[0]) ==
          "true,yield-A1 | true,ret-A | suspended/suspended/dead/dead");
    CHECK(as_s(r[1]) ==
          "B saw yield-C1;A saw yield-B1:yield-C1;A got hello-A;"
          "B got arg-to-B;C got arg-to-C;B saw2 ret-C;A saw2 ret-B");
}

TEST_CASE("platform: coroutine.wrap values, errors and dead resume")
{
    PlatformRig rig;
    auto r = rig.run(R"lua(
        local w = coroutine.wrap(function(a)
            local b = coroutine.yield(a + 1)
            return b * 2, 'end'
        end)
        local first = w(10)
        local out = {pcall(w, 3)}
        local dead_ok, dead_err = pcall(w, 1)
        return first, out[1], out[2], out[3], dead_ok, tostring(dead_err)
    )lua");
    REQUIRE(r.size() == 6);
    CHECK(r[0].is_int());
    CHECK(r[0].as_int() == 11);
    CHECK(r[1].is_bool());
    CHECK(r[1].as_bool());
    CHECK(r[2].is_int());
    CHECK(r[2].as_int() == 6);
    CHECK(as_s(r[3]) == "end");
    CHECK(r[4].is_bool());
    CHECK_FALSE(r[4].as_bool());
    CHECK(as_s(r[5]).find("dead") != std::string::npos);
}

TEST_CASE("platform: running and suspended coroutines survive GC")
{
    PlatformRig rig;
    auto r = rig.run(R"lua(
        local co = coroutine.create(function()
            local t = {}
            for i = 1, 100 do t[i] = {v = i * 3} end
            coroutine.yield('pause')
            collectgarbage('collect')
            local s = 0
            for i = 1, 100 do s = s + t[i].v end
            return s
        end)
        local ok1, p = coroutine.resume(co)
        collectgarbage('collect')
        local ok2, v = coroutine.resume(co)
        return p, ok1, ok2, v
    )lua");
    REQUIRE(r.size() == 4);
    CHECK(as_s(r[0]) == "pause");
    CHECK(r[1].truthy());
    CHECK(r[2].truthy());
    REQUIRE(r[3].is_int());
    CHECK(r[3].as_int() == 15150);
}

TEST_CASE("platform: os.tmpname, io.tmpfile, rename and remove")
{
    PlatformRig rig;
    auto r = rig.run(R"lua(
        local p = os.tmpname()
        local f = assert(io.open(p, 'w'))
        f:write('temp-body')
        f:close()
        local p2 = p .. '_renamed'
        os.remove(p2)
        assert(os.rename(p, p2))
        local r = assert(io.open(p2, 'r'))
        local body = r:read('*a')
        r:close()
        assert(os.remove(p2))
        local gone, msg = os.remove(p2)
        return body, gone == nil, type(msg), io.type(f)
    )lua");
    REQUIRE(r.size() == 4);
    CHECK(as_s(r[0]) == "temp-body");
    CHECK(r[1].truthy());
    CHECK(as_s(r[2]) == "string");
    CHECK(as_s(r[3]) == "closed file");

    auto t = rig.run1(R"lua(
        local t = io.tmpfile()
        assert(io.type(t) == 'file')
        t:write('abc')
        t:seek('set', 0)
        local s = t:read('*a')
        t:close()
        assert(io.type(t) == 'closed file')
        return s
    )lua");
    CHECK(as_s(t) == "abc");
}

TEST_CASE("platform: os.date, os.getenv and execute status decoding")
{
    PlatformRig rig;
    auto r = rig.run(R"lua(
        local t = os.date('!*t', 0)
        local d = os.date('!%Y-%m-%d', 0)
        local p = os.getenv('PATH')
        local missing = os.getenv('YUESHI_DEFINITELY_MISSING_ENV_98765')
        local ok0 = os.execute('exit 0')
        local ok7, kind7, code7 = os.execute('exit 7')
        return t.year, t.month, t.day, d, type(p), missing == nil, ok0, ok7, kind7, code7
    )lua");
    REQUIRE(r.size() == 10);
    CHECK(r[0].as_int() == 1970);
    CHECK(r[1].as_int() == 1);
    CHECK(r[2].as_int() == 1);
    CHECK(as_s(r[3]) == "1970-01-01");
    CHECK(as_s(r[4]) == "string");
    CHECK(r[5].truthy());
    CHECK(r[6].truthy());
    CHECK(r[7].is_nil());
    CHECK(as_s(r[8]) == "exit");
    CHECK(r[9].as_int() == 7);
}

TEST_CASE("platform: io.popen reads and writes through platform layer")
{
    PlatformRig rig;
    auto marker = rig.run1(R"lua(
        local f = assert(io.popen('echo yueshi_popen_marker_123', 'r'))
        local s = f:read('*a')
        f:close()
        return s
    )lua");
    CHECK(as_s(marker).find("yueshi_popen_marker_123") != std::string::npos);

    const std::string path =
        platform::temp_dir() + "/yueshi_popen_platform_test.txt";
    std::remove(path.c_str());
    const std::string cmd = platform::kIsWindows
        ? "powershell -NoProfile -Command \"[Console]::Out.Write([Console]::In.ReadToEnd())\""
        : "cat";
    const std::string prog =
        "local f = assert(io.popen('" + cmd + " > \"" + path + "\"', 'w')); "
        "f:write('pipe-payload-456'); "
        "f:close(); "
        "local r = assert(io.open('" + path + "', 'r')); "
        "local s = r:read('*a'); "
        "r:close(); "
        "return s";
    CHECK(as_s(rig.run1(prog)) == "pipe-payload-456");
    std::remove(path.c_str());
}
