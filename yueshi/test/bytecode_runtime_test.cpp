// M5.4 production runtime integration tests for the bytecode VM:
// - Evaluator/State backend selection, load/loadstring/dofile/package loaders,
//   escaping closures, explicit Tree reference mode.
// - VM automatic GC safe points and GC pressure (weak tables, _G-stored and
//   run-returned closures, suspended and abandoned coroutines, upvaluejoin,
//   Proto/closure/table cycles, finalizers and weak tables, RootGuard rules).
// - NameDesc runtime error names, debug.getinfo/getlocal/setlocal/upvalue* and
//   hooks/traceback on bytecode frames.
// - Coroutines (Thread::VMState) across Lua calls, builtins, metamethods and
//   error paths, including coroutine.close and non-string error objects.
// - Official corpus execution in VM mode inside timeout-guarded child processes.

#include <climits>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "doctest.h"

#include "lua/bytecode_compiler.h"
#include "lua/compile.h"
#include "lua/evaluator.h"
#include "lua/goto_check.h"
#include "lua/heap.h"
#include "lua/prototype.h"
#include "lua/state.h"
#include "lua/value.h"
#include "lua/vm.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

using namespace ys::lua;

#ifndef YUESHI_CORPUS_DIR
#define YUESHI_CORPUS_DIR "."
#endif

namespace
{
    struct Rig {
        Heap heap;
        std::ostringstream out;
        Evaluator ev;
        explicit Rig(ExecBackend b = ExecBackend::Bytecode) : ev(heap, out)
        {
            ev.set_exec_backend(b);
        }
    };

    std::string join_errors(const std::vector<std::string>& errs)
    {
        std::string out;
        for (std::size_t i = 0; i < errs.size(); ++i) {
            if (i) out += "\n";
            out += errs[i];
        }
        return out;
    }

    ValueVec run_tree_src(Rig& r, const std::string& src, const std::string& name = "t")
    {
        auto pr = compile_source(src, name, ParserMode::tree);
        if (!pr.ast.has_value() || !pr.errors.empty())
            throw LuaError("tree compile error: " + join_errors(pr.errors), 0);
        check_goto_scopes(*pr.ast, src);
        return r.ev.run(std::move(*pr.ast));
    }

    LuaValue make_vm_closure(Rig& r, const std::string& src, const std::string& name = "t")
    {
        auto bc = compile_bytecode<peg::diag_full>(r.ev, src, name);
        if (!bc.closure) {
            std::fprintf(stderr, "[bytecode_runtime_test] compile failed for source:\n%s\n",
                         src.c_str());
            LuaError le(join_errors(bc.errors), 0);
            le.position(join_errors(bc.errors));
            throw le;
        }
        return LuaValue::closure(bc.closure);
    }

    ValueVec run_vm_src(Rig& r, const std::string& src, const std::string& name = "t")
    {
        LuaValue fv = make_vm_closure(r, src, name);
        Evaluator::RootGuard pin(r.ev, fv);
        try {
            return r.ev.call_value(fv, {}, 0);
        } catch (const LuaError& e) {
            std::string full = r.ev.format_runtime_error(e);
            LuaError out(full, e.offset());
            out.obj(e.obj());
            out.from_error(e.from_error());
            out.position(full);
            throw out;
        }
    }

    std::string val_tag_str(const LuaValue& v)
    {
        switch (v.tag) {
        case LuaValue::Tag::Nil: return "nil";
        case LuaValue::Tag::Bool: return v.as_bool() ? "true" : "false";
        case LuaValue::Tag::Int: return "i:" + std::to_string(v.as_int());
        case LuaValue::Tag::Flt: {
            std::ostringstream os;
            os.precision(17);
            os << v.as_flt();
            return "f:" + os.str();
        }
        case LuaValue::Tag::Str:
            return std::string("s:") + (v.as_str() ? v.as_str()->data : "");
        case LuaValue::Tag::Table: return "t:";
        case LuaValue::Tag::Closure: return "c:";
        case LuaValue::Tag::Builtin: return "b:";
        case LuaValue::Tag::Userdata: return "u:";
        case LuaValue::Tag::Thread: return "th:";
        }
        return "?";
    }

    std::vector<std::string> vals_sig(const ValueVec& vs)
    {
        std::vector<std::string> out;
        out.reserve(vs.size());
        for (const auto& v : vs) out.push_back(val_tag_str(v));
        return out;
    }

    std::string pcall_err(Rig& r, const std::string& body)
    {
        auto vals = run_vm_src(r, "local f, e = pcall(function() " + body + " end); return f, e");
        if (vals.size() < 2 || !vals[0].is_bool() || vals[0].as_bool()) return {};
        return vals[1].is_str() ? vals[1].as_str()->data : val_tag_str(vals[1]);
    }

    std::string slurp_file(const std::string& path)
    {
        std::ifstream is(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>{is}, {}};
    }

    std::filesystem::path temp_dir_make(const std::string& tag)
    {
        static int counter = 0;
        ++counter;
        auto base = std::filesystem::temp_directory_path() /
            ("ys_m54_" + tag + "_" + std::to_string(
                reinterpret_cast<std::uintptr_t>(&counter)) + "_" +
             std::to_string(counter));
        std::filesystem::create_directories(base);
        return base;
    }

    // --- Child process runner for official corpus files in VM mode ---

    struct ChildResult {
        std::string status{"not_run"};
        std::string out;
        std::string err;
        int exit_code{-1};
        bool timed_out{false};
    };

    std::string hex_encode(std::string_view s)
    {
        static constexpr char digits[] = "0123456789abcdef";
        std::string out;
        out.reserve(s.size() * 2);
        for (unsigned char c : s) {
            out.push_back(digits[c >> 4]);
            out.push_back(digits[c & 15]);
        }
        return out;
    }

    int hex_val(char c)
    {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    }

    bool hex_decode(std::string_view s, std::string& out)
    {
        if (s.size() % 2 != 0) return false;
        out.clear();
        for (std::size_t i = 0; i < s.size(); i += 2) {
            const int hi = hex_val(s[i]);
            const int lo = hex_val(s[i + 1]);
            if (hi < 0 || lo < 0) return false;
            out.push_back(static_cast<char>((hi << 4) | lo));
        }
        return true;
    }

    void child_entry(const char* file_env, const char* soft_env, const char* out_env)
    {
        ChildResult r;
        std::string src = slurp_file(file_env);
        Heap heap;
        std::ostringstream lua_out;
        Evaluator ev(heap, lua_out);
        ev.set_exec_backend(ExecBackend::Bytecode);
        if (soft_env && std::string_view(soft_env) == "1")
            ev.globals().hash[str_key("_soft")] = LuaValue::boolean(true);
        const std::string cdir = std::string(YUESHI_CORPUS_DIR) + "/lua-5.4.8-tests";
        LuaValue pkgv = ev.globals().hash[str_key("package")];
        if (pkgv.is_table()) {
            pkgv.as_table()->hash[str_key("path")] = LuaValue::str(
                heap.make_string(cdir + "/?.lua;" + cdir + "/../?.lua"));
        }
        Table* argt = heap.make_table();
        argt->hash[int_key(0)] = LuaValue::str(heap.make_string(file_env));
        ev.globals().hash[str_key("arg")] = LuaValue::table(argt);

        try {
            auto bc = compile_bytecode<peg::diag_full>(ev, src, "@" + std::string(file_env));
            if (!bc.closure) {
                r.status = "compile_err";
                r.err = join_errors(bc.errors);
            } else {
                LuaValue fv = LuaValue::closure(bc.closure);
                Evaluator::RootGuard pin(ev, fv);
                ev.call_value(fv, {}, 0);
                r.status = "ok";
            }
        } catch (const LuaError& e) {
            r.status = "err";
            r.err = ev.format_runtime_error(e);
        } catch (const std::exception& e) {
            r.status = "cpp_err";
            r.err = std::string(e.what());
        } catch (...) {
            r.status = "unknown_err";
        }
        r.out = lua_out.str();

        std::string report;
        report += "status=" + hex_encode(r.status) + "\n";
        report += "out=" + hex_encode(r.out) + "\n";
        report += "err=" + hex_encode(r.err) + "\n";
        report += "end=1\n";
        std::ofstream of(out_env, std::ios::binary | std::ios::trunc);
        of << report;
    }

#ifdef _WIN32
    LONG child_seh_filter(EXCEPTION_POINTERS* ep)
    {
        std::fprintf(stderr, "SEH exception 0x%lx at %p\n",
                     static_cast<unsigned long>(ep->ExceptionRecord->ExceptionCode),
                     ep->ExceptionRecord->ExceptionAddress);
        std::fflush(stderr);
        ExitProcess(99);
        return EXCEPTION_EXECUTE_HANDLER;
    }

    void child_guarded(const char* file_env, const char* soft_env, const char* out_env)
    {
        __try {
            child_entry(file_env, soft_env, out_env);
        } __except (child_seh_filter(GetExceptionInformation())) {
        }
    }

    std::wstring widen(const std::string& s)
    {
        if (s.empty()) return {};
        int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                    nullptr, 0);
        std::wstring w(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                            w.data(), n);
        return w;
    }
#endif

    ChildResult run_corpus_child(const std::string& fname, bool soft, DWORD timeout_ms)
    {
        ChildResult res;
        const std::string full_path =
            (std::filesystem::path(YUESHI_CORPUS_DIR) / "lua-5.4.8-tests" / fname).string();
#ifdef _WIN32
        static int seq = 0;
        ++seq;
        const std::string tag = std::to_string(GetCurrentProcessId()) + "_" + std::to_string(seq);
        const auto base = std::filesystem::temp_directory_path() / ("ys_r54_" + tag);
        const std::string rep_path = base.string() + ".rep";
        const std::string log_path = base.string() + ".log";

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE hlog = CreateFileW(widen(log_path).c_str(), GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hlog == INVALID_HANDLE_VALUE) {
            res.status = "spawn_error";
            return res;
        }
        _putenv_s("YS_R54_CORPUS_FILE", full_path.c_str());
        _putenv_s("YS_R54_CORPUS_SOFT", soft ? "1" : "0");
        _putenv_s("YS_R54_CORPUS_OUT", rep_path.c_str());

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = hlog;
        si.hStdError = hlog;
        PROCESS_INFORMATION pi{};

        wchar_t exe_buf[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe_buf, MAX_PATH);
        std::wstring cmdline = L"\"" + std::wstring(exe_buf) +
            L"\" --test-case=\"bytecode runtime corpus worker\" --no-skip";
        std::vector<wchar_t> cmd(cmdline.begin(), cmdline.end());
        cmd.push_back(L'\0');
        const BOOL ok = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                       CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        CloseHandle(hlog);
        if (!ok) {
            res.status = "spawn_error";
            return res;
        }
        const DWORD w = WaitForSingleObject(pi.hProcess, timeout_ms);
        if (w == WAIT_TIMEOUT) {
            res.timed_out = true;
            res.status = "timeout";
            TerminateProcess(pi.hProcess, 9);
            WaitForSingleObject(pi.hProcess, 10000);
        }
        DWORD code = 0;
        GetExitCodeProcess(pi.hProcess, &code);
        res.exit_code = static_cast<int>(code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        std::ifstream rin(rep_path, std::ios::binary);
        std::string line;
        bool end_ok = false;
        ChildResult parsed;
        parsed.exit_code = res.exit_code;
        parsed.timed_out = res.timed_out;
        while (std::getline(rin, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const auto eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = line.substr(0, eq);
            const std::string_view v(line.data() + eq + 1, line.size() - eq - 1);
            if (k == "status") hex_decode(v, parsed.status);
            else if (k == "out") hex_decode(v, parsed.out);
            else if (k == "err") hex_decode(v, parsed.err);
            else if (k == "end" && v == "1") end_ok = true;
        }
        std::error_code ec;
        std::filesystem::remove(rep_path, ec);
        std::filesystem::remove(log_path, ec);
        if (end_ok && !res.timed_out) return parsed;
        res.status = res.timed_out ? "timeout" : "crash";
        return res;
#else
        (void)timeout_ms;
        setenv("YS_R54_CORPUS_FILE", full_path.c_str(), 1);
        setenv("YS_R54_CORPUS_SOFT", soft ? "1" : "0", 1);
        child_entry(full_path.c_str(), soft ? "1" : "0", "/dev/null");
        res.status = "unsupported";
        return res;
#endif
    }
}

TEST_CASE("bytecode runtime corpus worker" * doctest::skip())
{
#ifdef _WIN32
    const char* f = std::getenv("YS_R54_CORPUS_FILE");
    const char* s = std::getenv("YS_R54_CORPUS_SOFT");
    const char* o = std::getenv("YS_R54_CORPUS_OUT");
    child_guarded(f, s, o);
#endif
}

TEST_CASE("M5.4 backend selection on Evaluator and State")
{
    Rig tree(ExecBackend::Tree);
    CHECK(tree.ev.exec_backend() == ExecBackend::Tree);

    Rig vm(ExecBackend::Bytecode);
    CHECK(vm.ev.exec_backend() == ExecBackend::Bytecode);

    auto tvals = run_tree_src(tree, "local x = 40; x = x + 2; return x, function() return x end");
    auto vvals = run_vm_src(vm, "local x = 40; x = x + 2; return x, function() return x end");
    REQUIRE(vvals.size() == 2);
    CHECK(vvals[0].is_int());
    CHECK(vvals[0].as_int() == 42);
    CHECK(vvals[1].is_closure());
    CHECK(vvals[1].as_closure()->proto != nullptr);
    CHECK(vvals[1].as_closure()->body == nullptr);

    {
        State st;
        CHECK(st.exec_backend() == ExecBackend::Tree);
        st.set_exec_backend(ExecBackend::Bytecode);
        CHECK(st.exec_backend() == ExecBackend::Bytecode);
        CHECK(st.evaluator().exec_backend() == ExecBackend::Bytecode);
        ValueVec r = st.run_string("local a, b = ...; return (a or 20) + 22");
        REQUIRE(r.size() == 1);
        CHECK(r[0].as_int() == 42);

        const auto dir = temp_dir_make("state_file");
        const auto file = dir / "chunk.lua";
        {
            std::ofstream f(file, std::ios::binary | std::ios::trunc);
            f << "local n = 0\n";
            f << "for i = 1, 10 do n = n + i end\n";
            f << "return function() return n end\n";
        }
        ValueVec r2 = st.run_string("return 1");
        CHECK(r2.size() == 1);

        // run_file on Bytecode state executes Prototype chunks.
        CHECK(st.run_file(file.string()));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    {
        State st_tree;
        st_tree.set_exec_backend(ExecBackend::Tree);
        ValueVec tv = st_tree.run_string("return function() return 7 end");
        REQUIRE(tv.size() == 1);
        CHECK(tv[0].as_closure()->proto == nullptr);
    }
}

TEST_CASE("M5.4 load loadstring dofile package loaders and env binding")
{
    Rig vm(ExecBackend::Bytecode);

    auto lvals = run_vm_src(vm,
        "local f, e = load('local x = 5; return function() return x * 3 end')\n"
        "assert(f and not e)\n"
        "local g = assert(loadstring('return 6 * 7'))\n"
        "local bad, msg = load('local = 1 syntax error', 'chunkname')\n"
        "local tb, tmsg = load('return 1', 'm', 'b')\n"
        "return f, g, bad, msg, tb, tmsg");
    REQUIRE(lvals.size() == 6);
    REQUIRE(lvals[0].is_closure());
    CHECK(lvals[0].as_closure()->proto != nullptr);
    CHECK(lvals[1].is_closure());
    CHECK(lvals[1].as_closure()->proto != nullptr);
    CHECK(lvals[2].is_nil());
    REQUIRE(lvals[3].is_str());
    CHECK(lvals[3].as_str()->data.find("chunkname") != std::string::npos);
    CHECK(lvals[4].is_nil());
    REQUIRE(lvals[5].is_str());
    CHECK(lvals[5].as_str()->data.find("attempt to load a text chunk") != std::string::npos);

    auto inner = vm.ev.call_value(lvals[0], {}, 0);
    REQUIRE(inner.size() == 1);
    LuaValue inner_fn = inner[0];
    auto inner_r = vm.ev.call_value(inner_fn, {}, 0);
    REQUIRE(inner_r.size() == 1);
    CHECK(inner_r[0].as_int() == 15);
    auto g_r = vm.ev.call_value(lvals[1], {}, 0);
    REQUIRE(g_r.size() == 1);
    CHECK(g_r[0].as_int() == 42);

    // Reader function pieces and reader returning non-string.
    auto rvals = run_vm_src(vm,
        "local i = 0\n"
        "local pieces = {'return ', '10 + ', '32'}\n"
        "local f = assert(load(function() i = i + 1; return pieces[i] end))\n"
        "local bad, m = load(function() return 123 end)\n"
        "return f(), bad, m, i");
    REQUIRE(rvals.size() == 4);
    CHECK(rvals[0].as_int() == 42);
    CHECK(rvals[1].is_nil());
    REQUIRE(rvals[2].is_str());
    CHECK(rvals[2].as_str()->data.find("reader function must return a string") != std::string::npos);
    CHECK(rvals[3].as_int() == 4);

    // env binding to _ENV (table env, non-table _ENV via upvalue).
    auto evals = run_vm_src(vm,
        "local env = {v = 100}\n"
        "local f = assert(load('v = v + 5; return v', 'envchunk', 't', env))\n"
        "local a = f(); local b = env.v\n"
        "local un, uv = debug.getupvalue(f, 1)\n"
        "return a, b, env.v, _G.v, un, uv == env");
    REQUIRE(evals.size() == 6);
    CHECK(evals[0].as_int() == 105);
    CHECK(evals[1].as_int() == 105);
    CHECK(evals[2].as_int() == 105);
    CHECK(evals[3].is_nil());
    REQUIRE(evals[4].is_str());
    CHECK(evals[4].as_str()->data == "_ENV");
    CHECK(evals[5].is_bool());
    CHECK(evals[5].as_bool());

    // dofile and require in VM mode use Prototype closures.
    const auto dir = temp_dir_make("pkg");
    const auto file = dir / "modtest.lua";
    {
        std::ofstream f(file, std::ios::binary | std::ios::trunc);
        f << "local M = {}\n";
        f << "M.value = 77\n";
        f << "function M.check() return 77 end\n";
        f << "return M\n";
    }
    std::string dir_lua = dir.string();
    for (char& c : dir_lua) if (c == '\\') c = '/';
    std::string lua_code =
        "package.path = '" + dir_lua + "/?.lua;' .. package.path\n"
        "local m = require'modtest'\n"
        "local fn_info = debug.getinfo(m.check)\n"
        "return m.value, m.check(), m.check, fn_info.what\n";
    // Escape backslashes for Lua string literal.
    std::string escaped;
    for (char c : lua_code) {
        if (c == '\\') escaped += "\\\\";
        else escaped += c;
    }
    auto pk = run_vm_src(vm, escaped);
    REQUIRE(pk.size() == 4);
    CHECK(pk[0].as_int() == 77);
    CHECK(pk[1].as_int() == 77);
    REQUIRE(pk[2].is_closure());
    CHECK(pk[2].as_closure()->proto != nullptr);
    CHECK(pk[3].is_str());
    CHECK(pk[3].as_str()->data == "Lua");

    auto df = run_vm_src(vm, "return dofile('" + dir_lua + "/modtest.lua')");
    REQUIRE(df.size() == 1);
    CHECK(df[0].is_table());
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST_CASE("M5.4 escaping closures survive GC in _G and C++ return values")
{
    Rig vm(ExecBackend::Bytecode);

    run_vm_src(vm,
        "_G.esc_counter = 0\n"
        "local base = 100\n"
        "_G.esc_fn = function(d) base = base + d; esc_counter = esc_counter + 1; return base, esc_counter end");

    for (int round = 0; round < 3; ++round) {
        run_vm_src(vm, "local junk = {}; for i = 1, 2000 do junk[i] = 'str' .. i end");
        vm.ev.gc_force();
        auto r = run_vm_src(vm, "return esc_fn(5)");
        REQUIRE(r.size() == 2);
        CHECK(r[0].as_int() == 105 + 5 * round);
        CHECK(r[1].as_int() == round + 1);
    }

    // Closure returned as run_string return value escapes via C++ ValueVec.
    State st;
    st.set_exec_backend(ExecBackend::Bytecode);
    ValueVec ret = st.run_string(
        "local x = 10\n"
        "return function(k) x = x + k; return x end\n");
    REQUIRE(ret.size() == 1);
    LuaValue fn = ret[0];
    Evaluator::RootGuard fn_pin(st.evaluator(), fn);
    st.evaluator().gc_force();
    st.evaluator().gc_force();
    auto r1 = st.evaluator().call_value(fn, {LuaValue::integer(7)}, 0);
    REQUIRE(r1.size() == 1);
    CHECK(r1[0].as_int() == 17);
    st.evaluator().gc_force();
    auto r2 = st.evaluator().call_value(fn, {LuaValue::integer(3)}, 0);
    REQUIRE(r2.size() == 1);
    CHECK(r2[0].as_int() == 20);
}

TEST_CASE("M5.4 automatic GC safe points and weak tables in loops and pcall")
{
    Rig vm(ExecBackend::Bytecode);
    auto r = run_vm_src(vm,
        "local function weak_loop() "
        "  local w = setmetatable({[1] = {}}, {__mode = 'kv'})\n"
        "  local n = 0\n"
        "  while w[1] and n < 200000 do\n"
        "    local junk = n .. ':' .. n .. ':' .. n\n"
        "    n = n + 1\n"
        "  end\n"
        "  return w[1] == nil, n\n"
        "end\n"
        "local a, na = weak_loop()\n"
        "local ok, b, nb = pcall(weak_loop)\n"
        "return a, na, ok, b, nb");
    REQUIRE(r.size() == 5);
    CHECK(r[0].is_bool());
    CHECK(r[0].as_bool());
    CHECK(r[1].is_int());
    CHECK(r[1].as_int() < 200000);
    CHECK(r[2].is_bool());
    CHECK(r[2].as_bool());
    CHECK(r[3].is_bool());
    CHECK(r[3].as_bool());
    CHECK(r[4].as_int() < 200000);

    // Live count stays bounded over repeated churn + collect cycles.
    run_vm_src(vm, "for i = 1, 500 do local t = {}; t.x = i end; collectgarbage()");
    const std::size_t base = vm.heap.live_count();
    run_vm_src(vm,
        "for i = 1, 20000 do "
        "  local t = {a = i, b = 'v' .. i}; t.self = t "
        "end");
    vm.ev.gc_force();
    const std::size_t after = vm.heap.live_count();
    CHECK(after < base + 5000);
}

TEST_CASE("M5.4 GC pressure upvaluejoin cycles finalizers and coroutine roots")
{
    Rig vm(ExecBackend::Bytecode);

    // upvaluejoin and upvalueid on bytecode closures + GC tracing joined cells.
    auto uv = run_vm_src(vm,
        "local function uidx(f, target)\n"
        "  for i = 1, (debug.getinfo(f, 'u').nups or 0) do\n"
        "    local n = debug.getupvalue(f, i)\n"
        "    if n == target then return i end\n"
        "  end\n"
        "  return nil\n"
        "end\n"
        "local function mk()\n"
        "  local x = 10\n"
        "  return function() return x end, function(v) x = v end\n"
        "end\n"
        "local a1, a2 = mk()\n"
        "local b1, b2 = mk()\n"
        "local ai = uidx(a1, 'x')\n"
        "local a2i = uidx(a2, 'x')\n"
        "local b1i = uidx(b1, 'x')\n"
        "assert(ai and a2i and b1i)\n"
        "assert(debug.upvalueid(a1, ai) == debug.upvalueid(a2, a2i))\n"
        "local n, v = debug.getupvalue(a1, ai)\n"
        "assert(n == 'x' and v == 10)\n"
        "debug.setupvalue(a1, ai, 33)\n"
        "assert(a1() == 33)\n"
        "a2(44)\n"
        "assert(a1() == 44)\n"
        "debug.upvaluejoin(b1, b1i, a1, ai)\n"
        "collectgarbage()\n"
        "local b2i = uidx(b2, 'x')\n"
        "debug.setupvalue(a1, ai, 99)\n"
        "collectgarbage()\n"
        "assert(a1() == 99 and b1() == 99)\n"
        "debug.setupvalue(b1, b1i, 111)\n"
        "assert(a1() == 111 and b1() == 111)\n"
        "assert(debug.upvalueid(b1, b1i) == debug.upvalueid(a1, ai))\n"
        "assert(b2i ~= nil)\n"
        "return true");
    REQUIRE(uv.size() == 1);
    CHECK(uv[0].truthy());

    // Cross-backend upvaluejoin: bytecode closure joined to a tree closure's cell.
    vm.ev.set_exec_backend(ExecBackend::Tree);
    ValueVec tree_pair = run_tree_src(vm,
        "local t = 5; return function() return t end, function(v) t = v end");
    vm.ev.set_exec_backend(ExecBackend::Bytecode);
    REQUIRE(tree_pair.size() == 2);
    ValueVec bc_pair = run_vm_src(vm,
        "local u = 100; return function() return u end, function(v) u = v end");
    REQUIRE(bc_pair.size() == 2);
    // Anchor all four closures in _G so GC roots are GC-traced table entries.
    Table& G = vm.ev.globals();
    G.hash[str_key("__tg")] = tree_pair[0];
    G.hash[str_key("__ts")] = tree_pair[1];
    G.hash[str_key("__bg")] = bc_pair[0];
    G.hash[str_key("__bs")] = bc_pair[1];
    auto joined = run_vm_src(vm, R"LUA(
local function uidx(f, target)
  for i = 1, (debug.getinfo(f, 'u').nups or 0) do
    local n = debug.getupvalue(f, i)
    if n == target then return i end
  end
end
local bi = uidx(__bg, 'u')
local ti = uidx(__tg, 't')
assert(bi and ti)
debug.upvaluejoin(__bg, bi, __tg, ti)
__ts(555)
return __bg(), __tg()
)LUA");
    G.hash[str_key("__tg")] = LuaValue::nil();
    G.hash[str_key("__ts")] = LuaValue::nil();
    G.hash[str_key("__bg")] = LuaValue::nil();
    G.hash[str_key("__bs")] = LuaValue::nil();
    REQUIRE(joined.size() == 2);
    CHECK(joined[0].as_int() == 555);
    CHECK(joined[1].as_int() == 555);

    // Cycles of tables and closures are collected once unreachable.
    const std::size_t before_cyc = vm.heap.live_count();
    run_vm_src(vm,
        "local roots = {}\n"
        "for i = 1, 500 do\n"
        "  local t = {}\n"
        "  local f = function() return t, f end\n"
        "  t.f = f; t.self = t; t.next = {owner = t}\n"
        "  roots[i] = t\n"
        "end\n"
        "_G.cyc_hold = roots\n"
        "collectgarbage()\n");
    const std::size_t rooted_cyc = vm.heap.live_count();
    CHECK(rooted_cyc > before_cyc + 1000);
    run_vm_src(vm, "_G.cyc_hold = nil; collectgarbage(); collectgarbage()");
    const std::size_t freed_cyc = vm.heap.live_count();
    CHECK(freed_cyc < rooted_cyc - 1000);

    // Finalizers (__gc) + weak tables interaction and finalizer error containment.
    auto fin = run_vm_src(vm,
        "local log = {}\n"
        "_G.fin_log = log\n"
        "local w = setmetatable({}, {__mode = 'kv'})\n"
        "do\n"
        "  local t1 = setmetatable({}, {__gc = function(o) log[#log + 1] = 'gc1' end})\n"
        "  w[1] = t1\n"
        "  local t2 = setmetatable({}, {__gc = function(o) error('in gc') end})\n"
        "  w[2] = t2\n"
        "end\n"
        "collectgarbage()\n"
        "collectgarbage()\n"
        "local gc1_seen = 0\n"
        "for _, v in ipairs(log) do if v == 'gc1' then gc1_seen = gc1_seen + 1 end end\n"
        "return gc1_seen, w[1] == nil");
    REQUIRE(fin.size() == 2);
    CHECK(fin[0].as_int() >= 1);
    CHECK(fin[1].truthy());

    // Abandoned suspended coroutines dropped and collected (gengc.lua SEGV regression).
    run_vm_src(vm,
        "for round = 1, 150 do\n"
        "  local co = coroutine.create(function(v)\n"
        "    local up = v\n"
        "    local fn = function() return up end\n"
        "    coroutine.yield(fn)\n"
        "    coroutine.yield()\n"
        "  end)\n"
        "  local ok, fn = coroutine.resume(co, round)\n"
        "  assert(ok and type(fn) == 'function')\n"
        "  if round % 3 ~= 0 then coroutine.resume(co) end\n"
        "  if round % 2 == 0 then co = nil end\n"
        "  collectgarbage('step')\n"
        "  if round % 5 == 0 then collectgarbage('collect') end\n"
        "end\n"
        "collectgarbage('collect')\n"
        "collectgarbage('collect')\n"
        "local caller_name = debug.getinfo(1).what\n"
        "assert(caller_name == 'main' or caller_name == 'Lua')\n");

    // C++ RootGuard held across coroutine resume/yield and gc_force.
    ValueVec held = run_vm_src(vm, "local t = {tag = 999}; return t, function() return t.tag end");
    REQUIRE(held.size() == 2);
    LuaValue tab = held[0];
    LuaValue getter = held[1];
    Evaluator::RootGuard tab_pin(vm.ev, tab);
    Evaluator::RootGuard getter_pin(vm.ev, getter);
    LuaValue coro_fn = run_vm_src(vm,
        "local inner = {x = 1}\n"
        "local co = coroutine.create(function()\n"
        "  local function helper() local y = inner.x; return coroutine.yield('paused') end\n"
        "  local r = xpcall(helper, function(e) return 'h:' .. tostring(e) end)\n"
        "  return r\n"
        "end)\n"
        "return function() return coroutine.resume(co) end")[0];
    Evaluator::RootGuard coro_pin(vm.ev, coro_fn);
    auto s1 = vm.ev.call_value(coro_fn, {}, 0);
    REQUIRE(s1.size() == 2);
    CHECK(s1[0].is_bool());
    CHECK(s1[0].as_bool());
    CHECK(s1[1].is_str());
    // Force full GC while coroutine suspended inside xpcall helper yield.
    for (int i = 0; i < 5; ++i) vm.ev.gc_force();
    auto s2 = vm.ev.call_value(coro_fn, {}, 0);
    REQUIRE(s2.size() == 2);
    CHECK(s2[0].is_bool());
    CHECK(s2[0].as_bool());
    vm.ev.gc_force();
    auto gv = vm.ev.call_value(getter, {}, 0);
    REQUIRE(gv.size() == 1);
    CHECK(gv[0].as_int() == 999);
}

TEST_CASE("M5.4 NameDesc runtime error messages")
{
    Rig vm(ExecBackend::Bytecode);
    CHECK(pcall_err(vm, "local a; return a.x").find("attempt to index local 'a' (a nil value)") != std::string::npos);
    CHECK(pcall_err(vm, "return g_xyz_undef.x").find("attempt to index global 'g_xyz_undef' (a nil value)") != std::string::npos);
    CHECK(pcall_err(vm, "local u; local f = function() return u.x end; return f()").find("upvalue 'u'") != std::string::npos);
    CHECK(pcall_err(vm, "local t = {f = 1}; return t.f.x").find("field 'f' (a number value)") != std::string::npos);
    CHECK(pcall_err(vm, "local a; a(13)").find("attempt to call local 'a' (a nil value)") != std::string::npos);
    CHECK(pcall_err(vm, "g_call_undef()").find("attempt to call global 'g_call_undef' (a nil value)") != std::string::npos);
    CHECK(pcall_err(vm, "local t = {}; t.f(3)").find("field 'f'") != std::string::npos);
    CHECK(pcall_err(vm, "local t = {}; t:m()").find("method 'm'") != std::string::npos);

    // Error position prefix is exact once per message.
    std::string msg = pcall_err(vm, "local a = nil\nlocal b = a.x\nreturn b");
    CHECK(msg.find("attempt to index local 'a'") != std::string::npos);
    CHECK(msg.find(":2: ") != std::string::npos);
}

TEST_CASE("M5.4 debug getinfo getlocal setlocal and upvalue APIs on VM")
{
    Rig vm(ExecBackend::Bytecode);
    auto r = run_vm_src(vm, R"LUA(
local function target_fn(a, b, ...)
  local x = 10
  do
    local inner_only = 20
    x = x + inner_only
  end
  local p1 = {debug.getlocal(1, 1)}
  local p2 = {debug.getlocal(1, 2)}
  local xloc
  for i = 1, 10 do
    local nm, val = debug.getlocal(1, i)
    if nm == 'x' then xloc = i; break end
  end
  local before = x
  debug.setlocal(1, xloc, 99)
  local after = x
  local vn, vv = debug.getlocal(1, -1)
  debug.setlocal(1, -1, 'changed_vararg')
  local va = select(1, ...)
  local info_t = debug.getinfo(1)
  return p1[1], p1[2], p2[1], p2[2], before, after, vn, vv, va,
         info_t.nparams, info_t.isvararg, info_t.what
end
local a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12 =
  target_fn('A', 'B', 'V1', 'V2')
local fparam1 = debug.getlocal(target_fn, 1)
local fparam4 = debug.getlocal(target_fn, 4)
local linfo = debug.getinfo(target_fn)
local cinfo = debug.getinfo(print)
local m = load('return 1', 'shorttest')
local sinfo = debug.getinfo(m)
return a1, a2, a3, a4, a5, a6, a7, a8, a9, a10, a11, a12,
       fparam1, fparam4, linfo.what, linfo.linedefined, linfo.lastlinedefined,
       cinfo.what, cinfo.short_src, cinfo.activelines, sinfo.short_src
)LUA");
    REQUIRE(r.size() == 21);
    CHECK(r[0].is_str()); CHECK(r[0].as_str()->data == "a");
    CHECK(r[1].as_str()->data == "A");
    CHECK(r[2].as_str()->data == "b");
    CHECK(r[3].as_str()->data == "B");
    CHECK(r[4].as_int() == 30);
    CHECK(r[5].as_int() == 99);
    CHECK(r[6].is_str()); CHECK(r[6].as_str()->data == "(vararg)");
    CHECK(r[7].as_str()->data == "V1");
    CHECK(r[8].as_str()->data == "changed_vararg");
    CHECK(r[9].as_int() == 2);
    CHECK(r[10].is_bool()); CHECK(r[10].as_bool());
    CHECK(r[11].as_str()->data == "Lua");
    CHECK(r[12].is_str()); CHECK(r[12].as_str()->data == "a");
    CHECK(r[13].is_nil());
    CHECK(r[14].as_str()->data == "Lua");
    CHECK(r[15].as_int() > 0);
    CHECK(r[16].as_int() > r[15].as_int());
    CHECK(r[17].as_str()->data == "C");
    CHECK(r[18].as_str()->data == "[C]");
    CHECK(r[19].is_nil());
    CHECK(r[20].is_str()); CHECK(r[20].as_str()->data.find("shorttest") != std::string::npos);

    auto names = run_vm_src(vm, R"LUA(
local function local_probe()
  local r = debug.getinfo(1, 'n')
  return r
end
local i1 = local_probe()

function named_global_fn() local r = debug.getinfo(1, 'n'); return r end
local ig2 = named_global_fn()

local obj = {}
function obj.method_x() local r = debug.getinfo(1, 'n'); return r end
function obj.field_y() local r = debug.getinfo(1, 'n'); return r end
local im = obj:method_x()
local ifield = obj.field_y()

local function tail_leaf() local r = debug.getinfo(1, 't'); return r end
local function tail_mid() return tail_leaf() end
local istail = tail_mid().istailcall
local plain_tail = tail_leaf().istailcall
return i1.name, i1.namewhat, ig2.name, ig2.namewhat, im.name, im.namewhat, ifield.name, ifield.namewhat, istail, plain_tail
)LUA");
    REQUIRE(names.size() == 10);
    CHECK(names[0].is_str());
    CHECK(names[0].as_str()->data == "local_probe");
    CHECK(names[1].as_str()->data == "local");
    CHECK(names[2].is_str());
    CHECK(names[2].as_str()->data == "named_global_fn");
    CHECK(names[3].as_str()->data == "global");
    CHECK(names[4].as_str()->data == "method_x");
    CHECK(names[5].as_str()->data == "method");
    CHECK(names[6].as_str()->data == "field_y");
    CHECK(names[7].as_str()->data == "field");
    CHECK(names[8].is_bool());
    CHECK(names[8].as_bool());
    CHECK(names[9].is_bool());
    CHECK(!names[9].as_bool());
}

TEST_CASE("M5.4 hooks and traceback on VM frames")
{
    Rig vm(ExecBackend::Bytecode);
    auto r = run_vm_src(vm, R"LUA(
local events = {}
local lines = {}
debug.sethook(function(ev, ln)
  events[#events + 1] = ev
  if ev == 'line' then lines[#lines + 1] = ln end
end, 'crl')
local function h_test(x)
  local y = x + 1
  return y * 2
end
local res = h_test(10)
debug.sethook()

local has_call, has_ret, has_line = false, false, false
for _, e in ipairs(events) do
  if e == 'call' then has_call = true end
  if e == 'return' then has_ret = true end
  if e == 'line' then has_line = true end
end

local counts = 0
debug.sethook(function(ev) if ev == 'count' then counts = counts + 1 end end, '', 20)
local s = 0
for i = 1, 2000 do s = s + i end
debug.sethook()

-- Coroutine-local hook trace matches reference exact sequence.
local co = coroutine.create(function ()
  coroutine.yield(10)
  return 20
end)
local ctr = {}
debug.sethook(co, function(event) ctr[#ctr + 1] = event end, 'clr')
repeat until not coroutine.resume(co)
local expected = {'call', 'line', 'call', 'return', 'line', 'return'}
local ctrace_ok = #ctr == #expected
if ctrace_ok then
  for k, v in ipairs(expected) do if ctr[k] ~= v then ctrace_ok = false end end
end
local main_hook_after = debug.gethook()

-- Traceback as xpcall handler.
local ok_tb, tb = xpcall(function() local function inner() error('boom_tb') end inner() end, debug.traceback)
local has_tb_header = type(tb) == 'string' and tb:find('stack traceback:', 1, true) ~= nil
local has_boom = type(tb) == 'string' and tb:find('boom_tb', 1, true) ~= nil
return has_call, has_ret, has_line, counts, res, ctrace_ok, main_hook_after == nil, ok_tb, has_tb_header, has_boom
)LUA");
    REQUIRE(r.size() == 10);
    CHECK(r[0].as_bool());
    CHECK(r[1].as_bool());
    CHECK(r[2].as_bool());
    CHECK(r[3].as_int() > 0);
    CHECK(r[4].as_int() == 22);
    CHECK(r[5].as_bool());
    CHECK(r[6].as_bool());
    CHECK(!r[7].as_bool());
    CHECK(r[8].as_bool());
    CHECK(r[9].as_bool());
}

TEST_CASE("M5.4 coroutines across builtins metamethods and error paths")
{
    Rig vm(ExecBackend::Bytecode);
    auto r = run_vm_src(vm, R"LUA(
-- Nested coroutine resume and m_frames restoration on main chunk.
local main_local = 'main_val'
local coA, coB
local order = {}
coA = coroutine.create(function()
  order[#order + 1] = 'A1'
  local ok, v = coroutine.resume(coB, 'fromA')
  order[#order + 1] = 'A2:' .. tostring(ok) .. ':' .. tostring(v)
  coroutine.yield('Ay')
  local ok2, v2 = coroutine.resume(coB, 'fromA2')
  order[#order + 1] = 'A3:' .. tostring(ok2) .. ':' .. tostring(v2)
  return 'Adone'
end)
coB = coroutine.create(function(arg)
  order[#order + 1] = 'B1:' .. arg
  assert(coroutine.status(coA) == 'normal')
  coroutine.yield('By')
  return 'Bdone'
end)
local s1, y1 = coroutine.resume(coA)
-- After resume returns to main chunk, main_local and globals must resolve in main scope.
main_local = main_local .. '_still_main'
local s2, y2 = coroutine.resume(coA, 'backA')
local s3, y3 = coroutine.resume(coA)

-- Metamethod yields.
local mt = {
  __index = function(t, k) local r = coroutine.yield('idx:' .. k); return r end,
  __add = function(a, b) local r = coroutine.yield('add'); return r end,
}
local co_m = coroutine.create(function()
  local t = setmetatable({}, mt)
  local a = t.foo
  local b = t + 1
  return a, b
end)
local _, m1 = coroutine.resume(co_m)
local _, m2 = coroutine.resume(co_m, 'idx_ret')
local _, ma, mb = coroutine.resume(co_m, 'add_ret')

-- Yield blocked in gsub/sort, isyieldable restored.
local co_c = coroutine.create(function()
  local g_repl_yieldable
  local s = string.gsub('a', '.', function() g_repl_yieldable = coroutine.isyieldable(); return 'b' end)
  local sort_yield_ok = pcall(table.sort, {1, 2, 3}, coroutine.yield)
  return g_repl_yieldable, s, sort_yield_ok, coroutine.isyieldable()
end)
local _, cy1, gs, csort, cy2 = coroutine.resume(co_c)

-- Non-string error objects across resume/wrap/close.
local co_e = coroutine.create(function() error({code = 42}) end)
local er1, eobj = coroutine.resume(co_e)
local w_err = coroutine.wrap(function() error(123) end)
local ok_w, wobj = pcall(w_err)
local co_cl = coroutine.create(error)
coroutine.resume(co_cl, 100)
local c1_ok, c1_m = coroutine.close(co_cl)
local c2_ok, c2_m = coroutine.close(co_cl)

return s1, y1, s2, y2, s3, y3, main_local, table.concat(order, '|'),
       m1, m2, ma, cy1, gs, csort, cy2,
       er1, type(eobj), eobj and eobj.code, ok_w, wobj, c1_ok, c1_m, c2_ok, c2_m
)LUA");
    REQUIRE(r.size() == 24);
    CHECK(r[0].as_bool()); CHECK(r[1].as_str()->data == "Ay");
    CHECK(r[2].as_bool()); CHECK(r[3].as_str()->data == "Adone");
    CHECK(!r[4].as_bool()); CHECK(r[5].is_str());
    CHECK(r[5].as_str()->data.find("dead") != std::string::npos);
    CHECK(r[6].is_str()); CHECK(r[6].as_str()->data == "main_val_still_main");
    CHECK(r[7].is_str()); CHECK(r[7].as_str()->data.find("A2:true:By") != std::string::npos);
    CHECK(r[7].as_str()->data.find("A3:true:Bdone") != std::string::npos);
    CHECK(r[8].as_str()->data == "idx:foo");
    CHECK(r[9].as_str()->data == "add");
    CHECK(r[10].as_str()->data == "idx_ret");
    CHECK(r[11].is_bool()); CHECK(!r[11].as_bool());
    CHECK(r[12].as_str()->data == "b");
    CHECK(r[13].is_bool()); CHECK(!r[13].as_bool());
    CHECK(r[14].is_bool()); CHECK(r[14].as_bool());
    CHECK(r[15].is_bool()); CHECK(!r[15].as_bool());
    CHECK(r[16].as_str()->data == "table");
    CHECK(r[17].as_int() == 42);
    CHECK(!r[18].as_bool());
    CHECK(r[19].as_int() == 123);
    CHECK(!r[20].as_bool());
    CHECK(r[21].as_int() == 100);
    CHECK(r[22].as_bool());
    CHECK(r[23].is_nil());
}

TEST_CASE("M5.4 VM differential parity with tree for RuntimeOps metamethods")
{
    const std::string src = R"LUA(
local log = {}
local mt = {
  __add = function(a, b) log[#log+1] = 'add'; return 11 end,
  __sub = function(a, b) log[#log+1] = 'sub'; return 12 end,
  __eq = function(a, b) log[#log+1] = 'eq'; return true end,
  __lt = function(a, b) log[#log+1] = 'lt'; return true end,
  __le = function(a, b) log[#log+1] = 'le'; return false end,
  __len = function(a) log[#log+1] = 'len'; return 9 end,
  __index = function(t, k) log[#log+1] = 'idx:' .. tostring(k); return 5 end,
  __newindex = function(t, k, v) log[#log+1] = 'new:' .. tostring(k) .. '=' .. tostring(v) end,
}
local a = setmetatable({}, mt)
local b = setmetatable({}, mt)
local r1 = a + b
local r2 = a - 1
local r3 = (a == b)
local r4 = (a < b)
local r5 = (a <= b)
local r6 = #a
local r7 = a.missing_key
a.new_field = 123
local s = '3' + '4'
local c = -7 % 3
local d = 2 ^ 10
local e = (3 & 5) | (1 << 2)
return r1, r2, r3, r4, r5, r6, r7, s, c, d, e, table.concat(log, ',')
)LUA";
    Rig tree(ExecBackend::Tree);
    Rig vm(ExecBackend::Bytecode);
    auto tv = run_tree_src(tree, src);
    auto vv = run_vm_src(vm, src);
    CHECK(vals_sig(tv) == vals_sig(vv));

    // Tail calls and __call chain tail recursion on VM.
    auto tc = run_vm_src(vm, R"LUA(
local function even(n)
  if n == 0 then return true end
  return odd(n - 1)
end
function odd(n)
  if n == 0 then return false end
  return even(n - 1)
end
local deep = even(50000)

local n = 3000
local head = function() if n == 0 then return 'done' end; n = n - 1; return head() end
local target = head
for i = 1, 40 do
  target = setmetatable({}, {__call = target})
end
-- chain of __call tables leading into a tail-recursive closure
local rec
rec = setmetatable({}, {__call = function(self) if n <= 0 then return 'chain_done' end; n = n - 1; return rec() end})
local cur = rec
for i = 1, 30 do cur = setmetatable({}, {__call = cur}) end
local res_chain = (function() return cur() end)()
return deep, res_chain
)LUA");
    REQUIRE(tc.size() == 2);
    CHECK(tc[0].is_bool());
    CHECK(tc[0].as_bool());
    CHECK(tc[1].is_str());
    CHECK(tc[1].as_str()->data == "chain_done");
}

TEST_CASE("M5.4 generic for fourth close value closes on exit and break")
{
    Rig vm(ExecBackend::Bytecode);
    auto r = run_vm_src(vm, R"LUA(
local closed = {}
local function closer(tag)
  return setmetatable({}, {__close = function(self, err)
    closed[#closed + 1] = tag .. ':' .. tostring(err)
  end})
end
local function make_it(items)
  return function(_, i)
    i = i + 1
    if i <= #items then return i, items[i] end
  end, items, 0, closer('iter_close')
end
for k, v in make_it({'a', 'b', 'c'}) do end
assert(#closed == 1 and closed[1] == 'iter_close:nil')
closed = {}
for k, v in make_it({'a', 'b', 'c'}) do if k == 2 then break end end
assert(#closed == 1 and closed[1] == 'iter_close:nil')
closed = {}
local ok, err = pcall(function()
  for k, v in make_it({'a', 'b', 'c'}) do error('body_err') end
end)
assert(not ok and closed[1] ~= nil and closed[1]:find('body_err') ~= nil)
return true
)LUA");
    REQUIRE(r.size() == 1);
    CHECK(r[0].truthy());
}

TEST_CASE("M5.4 C stack overflow and xpcall error in error handling")
{
    Rig vm(ExecBackend::Bytecode);
    auto r = run_vm_src(vm, R"LUA(
-- Pure C-recursion via pcall nests C->Lua activations and must fail cleanly.
local function c_loop() return pcall(c_loop) end
local ok_c, msg_c = pcall(function() c_loop() end)
-- Note: inner pcall catches inner overflow and returns false; outer loop still terminates.
local function deep_c() local a = pcall(deep_c); return a end
local ok_deep = pcall(deep_c)

-- xpcall handler that itself overflows C stack returns false + error-in-error-handling message.
local function loop() assert(pcall(loop)) end
local st, msg = xpcall(loop, loop)
local msg_str = tostring(msg)

-- Recursive gsub raises stack overflow caught by pcall.
local function foo() string.gsub("a", ".", foo) end
local ok_gsub, err_gsub = pcall(foo)
return type(msg) == "string" or type(msg) == "number", st, msg_str:find("error") ~= nil,
       ok_gsub == false and tostring(err_gsub):find("stack overflow") ~= nil
)LUA");
    REQUIRE(r.size() == 4);
    CHECK(r[0].is_bool());
    CHECK(r[0].as_bool());
    CHECK(r[1].is_bool());
    CHECK(!r[1].as_bool());
    CHECK(r[2].is_bool());
    CHECK(r[2].as_bool());
    CHECK(r[3].is_bool());
    CHECK(r[3].as_bool());
}

TEST_CASE("M5.4 official corpus files pass in VM mode")
{
#ifdef _WIN32
    struct Spec { const char* file; bool soft; const char* marker; };
    const Spec specs[] = {
        {"closure.lua", false, "OK"},
        {"gengc.lua", false, "OK"},
        {"constructs.lua", true, "OK"},
        {"coroutine.lua", true, "+"},
    };
    for (const auto& s : specs) {
        INFO("corpus file: " << s.file);
        ChildResult cr = run_corpus_child(s.file, s.soft, 45000);
        INFO("status=" << cr.status << " exit=" << cr.exit_code
                       << " timed_out=" << cr.timed_out << " err=" << cr.err);
        INFO("tail out size=" << cr.out.size());
        CHECK_FALSE(cr.timed_out);
        CHECK(cr.exit_code == 0);
        CHECK(cr.status == "ok");
        if (cr.status == "ok") {
            CHECK(cr.out.find(s.marker) != std::string::npos);
        }
    }
#else
    CHECK(true);
#endif
}
