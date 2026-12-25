// M5.3 parser-corpus acceptance for the bytecode compiler and register VM:
// 1. Every clean-parsed official Lua 5.4.8 corpus file compiles through
//    compile_bytecode (diag_full and diag_single), passes recursive verify(),
//    and produces non-empty disassembly.
// 2. Execution differential on the corpus files that are runnable in the
//    current runtime and harness (tree vs VM return values and print output,
//    or identical runtime errors and identical output on shared limitations).
// 3. An explicit, disjoint and exhaustive classification of every corpus file
//    so a file can never silently drop out of the gates; files outside direct
//    execution differential carry an explicit reason (M5.4-M5.6 runtime or
//    external harness requirement) and remain covered by gate 1.

#include <algorithm>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdint>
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

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include "doctest.h"

#include "lua/bytecode_compiler.h"
#include "lua/compile.h"
#include "lua/evaluator.h"
#include "lua/goto_check.h"
#include "lua/heap.h"
#include "lua/prototype.h"
#include "lua/value.h"

using namespace ys::lua;

#ifndef YUESHI_CORPUS_DIR
#define YUESHI_CORPUS_DIR "."
#endif

namespace
{
    std::string slurp(const std::string& path)
    {
        std::ifstream is(path, std::ios::binary);
        return std::string{std::istreambuf_iterator<char>{is}, {}};
    }

    bool verify_tree_all(const Prototype* p)
    {
        if (!p || !verify(*p)) return false;
        for (const Prototype* ch : p->children)
            if (!verify_tree_all(ch)) return false;
        return true;
    }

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
        out.reserve(s.size() / 2);
        for (std::size_t i = 0; i < s.size(); i += 2) {
            const int hi = hex_val(s[i]);
            const int lo = hex_val(s[i + 1]);
            if (hi < 0 || lo < 0) return false;
            out.push_back(static_cast<char>((hi << 4) | lo));
        }
        return true;
    }

    std::string ser_key(const LuaKey& k)
    {
        switch (k.k) {
        case LuaKey::K::Int: return "I" + std::to_string(k.i) + ";";
        case LuaKey::K::Flt: {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", k.f);
            return std::string("F") + buf + ";";
        }
        case LuaKey::K::Str:
            return "S" + std::to_string(k.s.size()) + ":" + k.s;
        case LuaKey::K::Bool: return k.b ? "B1;" : "B0;";
        case LuaKey::K::Ptr: return "P;";
        }
        return "?";
    }

    std::string ser_val(const LuaValue& v, int depth, std::set<const Table*>& stack)
    {
        switch (v.tag) {
        case LuaValue::Tag::Nil: return "nil;";
        case LuaValue::Tag::Bool: return v.as_bool() ? "true;" : "false;";
        case LuaValue::Tag::Int: return "int(" + std::to_string(v.as_int()) + ");";
        case LuaValue::Tag::Flt: {
            const double d = v.as_flt();
            if (std::isnan(d)) return "flt(nan);";
            if (std::isinf(d)) return d > 0 ? "flt(inf);" : "flt(-inf);";
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.17g", d);
            return std::string("flt(") + buf + ");";
        }
        case LuaValue::Tag::Str: {
            const std::string data = v.as_str() ? v.as_str()->data : std::string{};
            return "str" + std::to_string(data.size()) + ":" + data + ";";
        }
        case LuaValue::Tag::Table: {
            const Table* t = v.as_table();
            if (!t || depth >= 6) return "table(shallow);";
            if (stack.count(t)) return "table(cycle);";
            stack.insert(t);
            std::vector<std::string> entries;
            entries.reserve(t->hash.size());
            for (const auto& kv : t->hash) {
                std::string e = ser_key(kv.first) + "=" +
                                ser_val(kv.second, depth + 1, stack);
                entries.push_back(std::to_string(e.size()) + ":" + e);
            }
            std::sort(entries.begin(), entries.end());
            stack.erase(t);
            std::string out = "table{";
            for (const auto& e : entries) out += e;
            out += "}";
            return out;
        }
        case LuaValue::Tag::Closure: return "closure;";
        case LuaValue::Tag::Builtin: return "builtin;";
        case LuaValue::Tag::Userdata: return "userdata;";
        case LuaValue::Tag::Thread: return "thread;";
        }
        return "unknown;";
    }

    std::string normalize_hex(std::string_view s)
    {
        std::string out;
        for (std::size_t i = 0; i < s.size();) {
            if (s[i] == '0' && i + 1 < s.size() && s[i + 1] == 'x' &&
                i + 2 < s.size() && hex_val(s[i + 2]) >= 0) {
                std::size_t j = i + 2;
                while (j < s.size() && hex_val(s[j]) >= 0) ++j;
                out += "0xADDR";
                i = j;
            } else {
                out.push_back(s[i++]);
            }
        }
        return out;
    }

    std::string normalize_err(std::string_view s)
    {
        std::string_view body = s;
        for (std::size_t i = 0; i + 3 < s.size(); ++i) {
            if (s[i] == ':' && std::isdigit(static_cast<unsigned char>(s[i + 1]))) {
                std::size_t j = i + 1;
                while (j < s.size() && std::isdigit(static_cast<unsigned char>(s[j]))) ++j;
                if (j + 1 < s.size() && s[j] == ':' && s[j + 1] == ' ') {
                    body = s.substr(j + 2);
                    break;
                }
            }
        }
        return normalize_hex(body);
    }

    std::string normalize_timing(std::string_view s)
    {
        std::string out(s);
        const std::string needle = " msec";
        std::size_t pos = 0;
        while ((pos = out.find(needle, pos)) != std::string::npos) {
            std::size_t start = pos;
            while (start > 0) {
                const char c = out[start - 1];
                if ((c >= '0' && c <= '9') || c == '.') --start;
                else break;
            }
            if (start < pos) {
                out.replace(start, pos - start, "<T>");
                pos = start + 3;
            } else {
                pos += needle.size();
            }
        }
        return out;
    }

    struct ExecOutcome {
        std::string status{"crash"};
        std::vector<std::string> vals;
        std::string out;
        std::string err;
        std::string log;
        int exit_code{-1};
        bool timed_out{false};
    };

    ExecOutcome run_in_process(const std::string& mode, const std::string& src,
                               const std::string& full_path,
                               const std::string& name,
                               const std::string& corpus_dir)
    {
        ExecOutcome oc;
        Heap heap;
        std::ostringstream lua_out;
        Evaluator ev(heap, lua_out);
        ev.set_exec_backend(mode == "vm" ? ExecBackend::Bytecode : ExecBackend::Tree);

        ev.globals().hash[str_key("_soft")] = LuaValue::boolean(true);
        Table* argt = heap.make_table();
        argt->hash[int_key(0)] = LuaValue::str(heap.make_string(full_path));
        ev.globals().hash[str_key("arg")] = LuaValue::table(argt);
        LuaValue pkgv = ev.globals().hash[str_key("package")];
        if (pkgv.is_table()) {
            pkgv.as_table()->hash[str_key("path")] = LuaValue::str(heap.make_string(
                corpus_dir + "/?.lua;" + corpus_dir + "/../?.lua"));
        }

        ValueVec vals;
        try {
            if (mode == "tree") {
                auto pr = compile_source(src, name);
                if (!pr.ast.has_value()) {
                    oc.status = "compile_err";
                    for (const auto& e : pr.errors) oc.err += e + "\n";
                } else {
                    check_goto_scopes(*pr.ast, src);
                    vals = ev.run(std::move(*pr.ast));
                    oc.status = "ok";
                }
            } else {
                auto bc = compile_bytecode<peg::diag_full>(ev, src, name);
                if (!bc || !bc.closure) {
                    oc.status = "compile_err";
                    for (const auto& e : bc.errors) oc.err += e + "\n";
                } else {
                    LuaValue fv = LuaValue::closure(bc.closure);
                    Evaluator::RootGuard pin(ev, fv);
                    vals = ev.call_value(fv, ValueVec{}, 0);
                    oc.status = "ok";
                }
            }
        } catch (const LuaError& e) {
            oc.status = "err";
            oc.err = e.what();
        } catch (const std::exception& e) {
            oc.status = "err";
            oc.err = std::string("cpp_exception: ") + e.what();
        }

        std::set<const Table*> stack;
        for (const auto& v : vals) oc.vals.push_back(ser_val(v, 0, stack));
        oc.out = lua_out.str();
        return oc;
    }

    bool serialize_report(const ExecOutcome& oc, std::string& text)
    {
        std::ostringstream os;
        os << "status=" << hex_encode(oc.status) << "\n";
        os << "out=" << hex_encode(oc.out) << "\n";
        os << "err=" << hex_encode(oc.err) << "\n";
        os << "nvals=" << oc.vals.size() << "\n";
        for (const auto& v : oc.vals) os << "val=" << hex_encode(v) << "\n";
        os << "end=1\n";
        text = os.str();
        return true;
    }

    bool parse_report(const std::string& text, ExecOutcome& oc)
    {
        std::istringstream in(text);
        std::string line;
        bool end_seen = false;
        std::vector<std::pair<std::size_t, std::string>> indexed_vals;
        while (std::getline(in, line)) {
            if (!line.empty() && line.back() == '\r') line.pop_back();
            const std::size_t eq = line.find('=');
            if (eq == std::string::npos) continue;
            const std::string k = line.substr(0, eq);
            const std::string_view val(line.data() + eq + 1, line.size() - eq - 1);
            if (k == "status") {
                if (!hex_decode(val, oc.status)) return false;
            } else if (k == "out") {
                if (!hex_decode(val, oc.out)) return false;
            } else if (k == "err") {
                if (!hex_decode(val, oc.err)) return false;
            } else if (k == "val") {
                std::string sv;
                if (!hex_decode(val, sv)) return false;
                indexed_vals.emplace_back(indexed_vals.size(), std::move(sv));
            } else if (k == "end") {
                if (val != "1") return false;
                end_seen = true;
            }
        }
        if (!end_seen) return false;
        for (auto& kv : indexed_vals) oc.vals.push_back(std::move(kv.second));
        return !oc.status.empty();
    }

#ifdef _WIN32
    std::wstring widen(std::string_view s)
    {
        if (s.empty()) return {};
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                          nullptr, 0);
        std::wstring w(static_cast<std::size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                            w.data(), n);
        return w;
    }

    LONG bc_worker_seh_filter(EXCEPTION_POINTERS* ep)
    {
        std::ostringstream os;
        os << "SEH exception code=0x" << std::hex << ep->ExceptionRecord->ExceptionCode
           << std::dec << " at " << ep->ExceptionRecord->ExceptionAddress << "\n";
        const std::string s = os.str();
        std::fwrite(s.data(), 1, s.size(), stderr);
        std::fflush(stderr);
        ExitProcess(99);
    }
#endif

    ExecOutcome run_child(const std::wstring& exe_w, const std::string& mode,
                          const std::string& full_path, const std::string& src,
                          const std::string& name, DWORD timeout_ms)
    {
#ifndef _WIN32
        (void)exe_w;
        (void)timeout_ms;
        return run_in_process(mode, src, full_path, name, YUESHI_CORPUS_DIR);
#else
        ExecOutcome oc;
        static int counter = 0;
        const std::string tag = std::to_string(GetCurrentProcessId()) + "_" +
                                std::to_string(counter++);
        const auto base = std::filesystem::temp_directory_path() / ("ys_bc_" + tag);
        const std::string report_path = base.string() + ".rep";
        const std::string log_path = base.string() + ".log";

        SECURITY_ATTRIBUTES sa{};
        sa.nLength = sizeof(sa);
        sa.bInheritHandle = TRUE;
        HANDLE hlog = CreateFileW(widen(log_path).c_str(), GENERIC_WRITE,
                                  FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hlog == INVALID_HANDLE_VALUE) {
            oc.status = "spawn_error";
            oc.log = "failed to create log file";
            return oc;
        }

        _putenv_s("YS_BC_CORPUS_FILE", full_path.c_str());
        _putenv_s("YS_BC_CORPUS_MODE", mode.c_str());
        _putenv_s("YS_BC_CORPUS_OUT", report_path.c_str());

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
        si.hStdOutput = hlog;
        si.hStdError = hlog;
        PROCESS_INFORMATION pi{};

        std::wstring cmdline = L"\"" + exe_w +
            L"\" --test-case=\"bytecode corpus worker\" --no-skip";
        std::vector<wchar_t> cmd_buf(cmdline.begin(), cmdline.end());
        cmd_buf.push_back(L'\0');

        const BOOL created = CreateProcessW(
            nullptr, cmd_buf.data(), nullptr, nullptr, TRUE,
            CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
        CloseHandle(hlog);
        if (!created) {
            oc.status = "spawn_error";
            oc.log = "CreateProcessW failed err=" + std::to_string(GetLastError());
            return oc;
        }

        const DWORD w = WaitForSingleObject(pi.hProcess, timeout_ms);
        if (w == WAIT_TIMEOUT) {
            oc.timed_out = true;
            oc.status = "timeout";
            TerminateProcess(pi.hProcess, 9);
            WaitForSingleObject(pi.hProcess, 10000);
        }
        DWORD exit_code = 0;
        GetExitCodeProcess(pi.hProcess, &exit_code);
        oc.exit_code = static_cast<int>(exit_code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);

        const std::string report_text = slurp(report_path);
        oc.log = slurp(log_path);
        std::error_code ec;
        std::filesystem::remove(report_path, ec);
        std::filesystem::remove(log_path, ec);

        if (!oc.timed_out) {
            ExecOutcome parsed;
            if (parse_report(report_text, parsed)) {
                parsed.log = oc.log;
                parsed.exit_code = oc.exit_code;
                return parsed;
            }
            oc.status = "crash";
        }
        return oc;
#endif
    }
}

TEST_CASE("bytecode corpus: clean parse compiles verifies and disassembles")
{
    namespace fs = std::filesystem;
    const fs::path dir{YUESHI_CORPUS_DIR};
    std::vector<std::string> files;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path().extension() == ".lua") files.push_back(e.path().string());
    }
    std::sort(files.begin(), files.end());
    REQUIRE_FALSE(files.empty());

    std::vector<std::string> clean_files;
    std::vector<std::string> tree_parse_failures;
    for (const auto& f : files) {
        const std::string src = slurp(f);
        auto pr = compile_source(src, fs::path(f).filename().string());
        if (pr.ast.has_value() && pr.errors.empty())
            clean_files.push_back(f);
        else
            tree_parse_failures.push_back(fs::path(f).filename().string());
    }

    CHECK(tree_parse_failures.empty());
    CHECK(clean_files.size() == files.size());

    std::vector<std::string> full_failures;
    std::vector<std::string> single_failures;
    for (const auto& f : clean_files) {
        const std::string name = fs::path(f).filename().string();
        const std::string src = slurp(f);
        {
            Heap heap;
            auto bc = compile_bytecode<peg::diag_full>(heap, src, name);
            if (!bc || !bc.proto || !verify_tree_all(bc.proto) ||
                disassemble(*bc.proto).empty()) {
                std::string msg = name + ": ";
                if (!bc.errors.empty()) msg += bc.errors.front();
                else msg += "missing proto or failed verify";
                full_failures.push_back(msg);
            }
        }
        {
            Heap heap;
            auto bc = compile_bytecode<peg::diag_single>(heap, src, name);
            if (!bc || !bc.proto || !verify_tree_all(bc.proto)) {
                std::string msg = name + ": ";
                if (!bc.errors.empty()) msg += bc.errors.front();
                else msg += "missing proto or failed verify (single)";
                single_failures.push_back(msg);
            }
        }
    }

    std::ostringstream full_msg, single_msg;
    for (const auto& s : full_failures) full_msg << "  " << s << "\n";
    for (const auto& s : single_failures) single_msg << "  " << s << "\n";
    INFO("full compile/verify failures:\n" << full_msg.str());
    INFO("single compile/verify failures:\n" << single_msg.str());
    CHECK(full_failures.empty());
    CHECK(single_failures.empty());
}

TEST_CASE("bytecode corpus: execution differential and capability partition")
{
    namespace fs = std::filesystem;
    const fs::path dir{YUESHI_CORPUS_DIR};
    std::vector<std::string> names;
    for (const auto& e : fs::directory_iterator(dir)) {
        if (e.path().extension() == ".lua") names.push_back(e.path().filename().string());
    }
    std::sort(names.begin(), names.end());

    const std::set<std::string> exact_ok = {
        "api.lua", "big.lua", "bitwise.lua", "bwcoercion.lua", "closure.lua",
        "code.lua", "gengc.lua", "goto.lua", "pm.lua", "tpack.lua",
        "tracegc.lua", "utf8.lua", "vararg.lua", "verybig.lua"
    };
    const std::set<std::string> timing_only = {"sort.lua"};
    const std::set<std::string> exact_err = {
        "all.lua", "attrib.lua", "db.lua", "errors.lua",
        "events.lua", "files.lua", "gc.lua", "literals.lua",
        "math.lua", "nextvar.lua", "strings.lua"
    };
    // Files where the tree-walker errors much earlier while the VM runs
    // substantially further before hitting a later M5.5/M5.6 limitation or
    // shared stdlib check (verified explicitly by stdout progress below).
    const std::set<std::string> vm_progress_gated = {
        "calls.lua", "locals.lua"
    };
    // M5.4 corpus files that pass completely in VM mode but fail on the
    // tree-walker itself (tree has no coroutine.close, limited TBC tail calls
    // and C-stack handling, or no VM auto-GC semantics at those points). VM
    // completion is asserted directly below; tree status is reported only.
    const std::set<std::string> vm_only_ok = {
        "constructs.lua", "coroutine.lua", "cstack.lua"
    };
    // Remaining files still pass full compile+recursive verify+disassemble
    // above; direct execution differential is gated on the documented
    // milestone or external harness:
    // - heavy.lua: intentional OOM loops (`for i=1, math.huge` allocating until
    //   failure, multi-GB runtime and memory usage) unsuitable for CTest runs.
    // - main.lua: shell/os.execute tests driving an external interpreter binary
    //   via arg/progname; requires external Lua process harness.
    const std::set<std::string> m5_or_harness_gated = {
        "heavy.lua", "main.lua"
    };

    std::set<std::string> all_sets_union = exact_ok;
    all_sets_union.insert(timing_only.begin(), timing_only.end());
    all_sets_union.insert(exact_err.begin(), exact_err.end());
    all_sets_union.insert(vm_only_ok.begin(), vm_only_ok.end());
    all_sets_union.insert(vm_progress_gated.begin(), vm_progress_gated.end());
    all_sets_union.insert(m5_or_harness_gated.begin(), m5_or_harness_gated.end());
    const std::size_t sum_sizes = exact_ok.size() + timing_only.size() +
        exact_err.size() + vm_only_ok.size() + vm_progress_gated.size() +
        m5_or_harness_gated.size();
    CHECK(sum_sizes == all_sets_union.size());
    CHECK(std::set<std::string>(names.begin(), names.end()) == all_sets_union);

#ifdef _WIN32
    wchar_t exe_buf[MAX_PATH]{};
    REQUIRE(GetModuleFileNameW(nullptr, exe_buf, MAX_PATH) > 0);
    const std::wstring exe_w{exe_buf};
#else
    const std::wstring exe_w;
#endif

    int ran_ok = 0;
    int ran_err = 0;
    int ran_vm_only_ok = 0;
    int ran_vm_progress = 0;
#if !defined(NDEBUG) || defined(__SANITIZE_ADDRESS__)
    constexpr unsigned long kChildTimeoutMs = 180000ul;
#else
    constexpr unsigned long kChildTimeoutMs = 30000ul;
#endif

    for (const auto& name : names) {
        if (m5_or_harness_gated.count(name)) continue;
        const std::string full_path = (dir / name).string();
        const std::string src = slurp(full_path);

        CAPTURE(name);
        ExecOutcome v = run_child(exe_w, "vm", full_path, src, name, kChildTimeoutMs);

        INFO("vm status=" << v.status << " timed_out=" << v.timed_out
                          << " exit=" << v.exit_code << "\nlog:\n" << v.log);

        REQUIRE_FALSE(v.timed_out);
        REQUIRE(v.status != "spawn_error");

        if (vm_progress_gated.count(name)) {
            ExecOutcome t = run_child(exe_w, "tree", full_path, src, name, kChildTimeoutMs);
            INFO("tree status=" << t.status << " tree out size=" << t.out.size()
                                << " vm out size=" << v.out.size() << " vm err=" << v.err);
            CHECK(t.status == "err");
            CHECK((v.status == "err" || v.status == "ok"));
            CHECK(v.out.size() > t.out.size());
            ++ran_vm_progress;
            continue;
        }

        if (vm_only_ok.count(name)) {
            INFO("vm err=" << v.err);
            CHECK(v.status == "ok");
            if (v.status != "ok") continue;
            CHECK(!v.out.empty());
            ++ran_vm_only_ok;
            continue;
        }

        ExecOutcome t = run_child(exe_w, "tree", full_path, src, name, kChildTimeoutMs);
        INFO("tree status=" << t.status << " timed_out=" << t.timed_out
                            << " exit=" << t.exit_code << "\nlog:\n" << t.log);
        REQUIRE_FALSE(t.timed_out);
        REQUIRE(t.status != "spawn_error");

        if (exact_ok.count(name) || timing_only.count(name)) {
            INFO("tree err=" << t.err << " vm err=" << v.err);
            CHECK(t.status == "ok");
            CHECK(v.status == "ok");
            if (t.status != "ok" || v.status != "ok") continue;
            CHECK(t.vals == v.vals);
            if (timing_only.count(name)) {
                CHECK(normalize_timing(t.out) == normalize_timing(v.out));
                CHECK(t.out.find("OK\n") != std::string::npos);
                CHECK(v.out.find("OK\n") != std::string::npos);
            } else {
                CHECK(normalize_hex(t.out) == normalize_hex(v.out));
            }
            ++ran_ok;
        } else if (exact_err.count(name)) {
            CHECK(t.status == "err");
            CHECK(v.status == "err");
            if (t.status != "err" || v.status != "err") continue;
            CHECK(normalize_err(t.err) == normalize_err(v.err));
            CHECK(t.out == v.out);
            ++ran_err;
        }
    }

    CHECK(ran_ok == static_cast<int>(exact_ok.size() + timing_only.size()));
    CHECK(ran_err == static_cast<int>(exact_err.size()));
    CHECK(ran_vm_only_ok == static_cast<int>(vm_only_ok.size()));
    CHECK(ran_vm_progress == static_cast<int>(vm_progress_gated.size()));
}

namespace
{
    void worker_entry_c(const char* file_env, const char* mode_env,
                        const char* out_env)
    {
        if (!file_env || !mode_env || !out_env) return;
        const std::string path{file_env};
        const std::string src = slurp(path);
        const std::string name = std::filesystem::path(path).filename().string();
        ExecOutcome oc = run_in_process(mode_env, src, path, name, YUESHI_CORPUS_DIR);
        std::string text;
        serialize_report(oc, text);
        std::ofstream of(out_env, std::ios::binary | std::ios::trunc);
        of << text;
    }

#ifdef _WIN32
    void worker_guarded_c(const char* file_env, const char* mode_env,
                          const char* out_env)
    {
        __try {
            worker_entry_c(file_env, mode_env, out_env);
        } __except (bc_worker_seh_filter(GetExceptionInformation())) {
        }
    }
#endif
}

TEST_CASE("bytecode corpus worker" * doctest::skip())
{
    const char* file_env = std::getenv("YS_BC_CORPUS_FILE");
    const char* mode_env = std::getenv("YS_BC_CORPUS_MODE");
    const char* out_env = std::getenv("YS_BC_CORPUS_OUT");
#ifdef _WIN32
    worker_guarded_c(file_env, mode_env, out_env);
#else
    worker_entry_c(file_env, mode_env, out_env);
#endif
}
