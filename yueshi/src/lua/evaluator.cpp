#include "lua/evaluator.h"

#include <cstdlib>
#include <cstdio>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <iterator>
#include <ostream>
#include <utility>
#include <variant>

#include "lua/ast.h"
#include "lua/bytecode_compiler.h"
#include "lua/compile.h"
#include "lua/dblib.h"
#include "lua/corolib.h"
#include "lua/goto_check.h"
#include "lua/iolib.h"
#include "lua/numops.h"
#include "lua/oslib.h"
#include "lua/platform.h"
#include "lua/strlib.h"
#include "lua/tablib.h"
#include "lua/mathlib.h"
#include "lua/utf8lib.h"
#include "lua/packagelib.h"
#include "lua/vm.h"

namespace ys
{
    namespace lua
    {
        static std::size_t line_of(std::size_t off, const std::string* src);

        Evaluator::Evaluator(Heap& heap, std::ostream& out)
            : m_heap(heap), m_out(&out)
        {
            m_G = m_heap.make_table();
            {
                LuaKey gk = str_key("_G");
                m_G->hash[gk] = LuaValue::table(m_G);
            }
            {
                LuaKey vk = str_key("_VERSION");
                m_G->hash[vk] = LuaValue::str(m_heap.make_string("Lua 5.4"));
            }
            // Main-thread singleton: a GC-owned Thread so coroutine.running()
            // returns a real "thread" value from main.
            // (stable identity, usable as a table key). Status Running so
            // coroutine.status reports "running". Allocated before
            // install_builtins so it's available during lib setup if needed.
            m_main_thread = m_heap.make_thread();
            m_main_thread->status = ThreadStatus::Running;
            m_main_thread->owner_ev = this;
            m_main_thread->fiber_key = fiber_backend::current_fiber_key();
            m_heap.set_thread_cleanup(this, &Evaluator::thread_cleanup_thunk);
            std::string exec_env;
            if (platform::get_env("YUESHI_EXECUTOR", exec_env)) {
                if (exec_env == "vm" || exec_env == "bytecode")
                    m_exec_backend = ExecBackend::Bytecode;
                else if (exec_env == "tree")
                    m_exec_backend = ExecBackend::Tree;
            }
            install_builtins();
            // Optional first-scene GC diagnostics (off by default; production
            // and benchmark runs leave these unset).
            std::string gc_q;
            if (platform::get_env("YUESHI_GC_QUARANTINE", gc_q) && gc_q != "0")
                m_heap.set_quarantine(true);
            std::string gc_s;
            if (platform::get_env("YUESHI_GC_STRESS", gc_s) && gc_s != "0") {
                m_heap.set_quarantine(true);
                std::size_t interval = static_cast<std::size_t>(std::strtoull(gc_s.c_str(), nullptr, 10));
                m_heap.set_stress_interval(interval ? interval : 1);
                m_heap.set_gc_stress(true);
            }
        }

        Evaluator::~Evaluator()
        {
            m_heap.set_gc_stress(false);
            m_heap.set_thread_cleanup(nullptr, nullptr);
        }

        void Evaluator::enter_c_call()
        {
            ++m_c_calls;
            const bool in_handler = m_error_handler_depth > 0;
            if ((!in_handler && m_c_calls >= 200) || (in_handler && m_c_calls >= 225)) {
                --m_c_calls;
                if (in_handler) {
                    LuaError e("error in error handling", 0);
                    e.err_err(true);
                    e.obj(LuaValue::str(m_heap.make_string("error in error handling")));
                    throw e;
                }
                throw LuaError("C stack overflow", 0);
            }
        }

        void Evaluator::throw_vm_stack_overflow(std::size_t off)
        {
            if (m_error_handler_depth > 0) {
                LuaError e("error in error handling", 0);
                e.err_err(true);
                e.obj(LuaValue::str(m_heap.make_string("error in error handling")));
                throw e;
            }
            throw LuaError("stack overflow", off);
        }

        void Evaluator::thread_cleanup_thunk(void* ctx, Thread* th) noexcept
        {
            if (ctx) static_cast<Evaluator*>(ctx)->release_thread_roots(th);
        }

        std::uint64_t Evaluator::alloc_frame_info_id() noexcept
        {
            return ++m_next_info_id;
        }

        void Evaluator::erase_frame_info_id(std::uint64_t iid) noexcept
        {
            if (iid == 0) return;
            for (auto it = m_frames.rbegin(); it != m_frames.rend(); ++it) {
                if (it->info_id == iid) {
                    m_frames.erase(std::next(it).base());
                    return;
                }
            }
        }

        const Evaluator::FrameInfo* Evaluator::find_frame_info_id(
            std::uint64_t iid) const noexcept
        {
            for (auto it = m_frames.rbegin(); it != m_frames.rend(); ++it)
                if (it->info_id == iid) return &*it;
            return nullptr;
        }

        void Evaluator::release_thread_roots(Thread* th) noexcept
        {
            if (!th) return;
            // Physical-stack ownership: every guard on th's native stack tagged
            // itself with GetCurrentFiber(), so cleanup matches exactly the
            // guards that would have run destructors on that stack — never
            // guards belonging to a live resumer or another coroutine.
            if (th->fiber_key) {
                for (std::size_t i = 0; i < m_root_slots.size(); ++i) {
                    if (m_root_slots[i].used &&
                        m_root_slots[i].fiber == th->fiber_key)
                        release_root(static_cast<std::uint32_t>(i),
                                     m_root_slots[i].gen);
                }
                auto& envs = m_env_stack;
                std::size_t w = 0;
                for (std::size_t r = 0; r < envs.size(); ++r) {
                    if (envs[r].fiber != th->fiber_key) envs[w++] = envs[r];
                }
                envs.resize(w);
            }

            std::size_t w = 0;
            for (std::size_t r = 0; r < m_frames.size(); ++r) {
                if (m_frames[r].owner_thread != th) m_frames[w++] = std::move(m_frames[r]);
            }
            m_frames.resize(w);

            m_suspended_frames.erase(th);
        }

        void Evaluator::coroutine_before_yield(Thread* th)
        {
            if (!th) return;
            auto& parked = m_suspended_frames[th];
            parked.clear();
            std::vector<FrameInfo> keep;
            keep.reserve(m_frames.size());
            for (auto& fr : m_frames) {
                if (fr.owner_thread == th) parked.push_back(std::move(fr));
                else keep.push_back(std::move(fr));
            }
            m_frames = std::move(keep);
        }

        void Evaluator::coroutine_before_resume(Thread* th)
        {
            if (!th) return;
            th->frame_stack_base = m_frames.size();
            auto it = m_suspended_frames.find(th);
            if (it != m_suspended_frames.end()) {
                m_frames.reserve(m_frames.size() + it->second.size());
                for (auto& fr : it->second) m_frames.push_back(std::move(fr));
                m_suspended_frames.erase(it);
            }
        }

        void Evaluator::coroutine_after_finish(Thread* th)
        {
            if (!th) return;
            std::size_t w = 0;
            for (std::size_t r = 0; r < m_frames.size(); ++r) {
                if (m_frames[r].owner_thread != th)
                    m_frames[w++] = std::move(m_frames[r]);
            }
            m_frames.resize(w);
            m_suspended_frames.erase(th);
        }

        Closure* Evaluator::try_compile_bytecode_closure(
            const std::string& source, const std::string& chunkname,
            std::optional<LuaValue> env, std::string& error_out)
        {
            error_out.clear();
            auto bc = compile_bytecode<peg::diag_full>(m_heap, source, chunkname);
            if (!bc) {
                for (std::size_t i = 0; i < bc.errors.size(); ++i) {
                    if (i) error_out += '\n';
                    error_out += bc.errors[i];
                }
                if (error_out.empty()) error_out = chunkname + ": syntax error";
                return nullptr;
            }
            Closure* clo = make_root_closure(*this, bc.proto, env);
            LuaValue anchor = LuaValue::closure(clo);
            RootGuard pin(*this, anchor);
            clo->chunk = nullptr;
            return clo;
        }

        ValueVec Evaluator::run(AstDocument doc)
        {
            auto owner = std::make_shared<ChunkOwner>(std::move(doc), m_source);
            AstNode root = owner->document.root();
            owner->free_variables = analyze_free_vars(owner->document);

            if (!holds<Chunk>(root))
                throw LuaError("expected a chunk at the AST root", root.start());

            Chunk& chunk = get<Chunk>(root);
            // Fresh per-run env so `local _ENV = {}` in one run doesn't leak.
            Environment* chunk_env = m_heap.make_env(nullptr);
            chunk_env->env_table = m_G;
            chunk_env->has_varargs = true;
            EnvGuard g{*this, chunk_env};
            FrameInfo frame{};
            frame.chunk = owner;
            frame.env = chunk_env;
            frame.func = LuaValue::nil();
            frame.name = "?";
            frame.namewhat = "main";
            frame.source = owner->name;
            frame.owner_thread = m_running;
            frame.source_text = &owner->document.text_store().source;
            const std::uint64_t chunk_info_id = alloc_frame_info_id();
            frame.info_id = chunk_info_id;
            m_frames.push_back(std::move(frame));
            FrameGuard frame_pop{*this, /*with_depth=*/false, chunk_info_id};
            Control c = eval_block_pinned(chunk.body, chunk_env);
            frame_pop.pop();
            if (c.flow == Flow::Return)
                return std::move(c.vals);
            if (c.flow == Flow::Goto)
                throw LuaError("no visible label '" + c.label +
                               "' for <goto> at chunk level", c.off);
            return {};
        }

        Closure* Evaluator::make_closure(const FuncBody* body, Environment* env,
                                         Table* env_table, bool is_vararg)
        {
            return m_heap.make_closure(body, env, env_table, is_vararg,
                                       m_frames.back().chunk);
        }

        // -------------------------------------------------------------------
        // Builtins. Each is a static function with the BuiltinFn signature;
        // install_builtins() registers them into globals(). The iterator family
        // (pairs/ipairs/next) drives the generic-for loop.
        // -------------------------------------------------------------------
        namespace builtins {

        ValueVec b_print(Evaluator& ev, ValueVec args)
        {
            std::string sep;
            for (const LuaValue& v : args) {
                ev.out() << sep << ev.stringify(v, 0).as_str()->data;
                sep = "\t";
            }
            ev.out() << "\n";
            return {};
        }

        ValueVec b_type(Evaluator& ev, ValueVec args)
        {
            // type requires exactly one argument (Lua 5.4: calling with zero
            if (args.empty())
                throw LuaError("bad argument #1 to 'type' (value expected)", 0);
            return {LuaValue::str(ev.heap().make_string(type_name(args[0])))};
        }

        ValueVec b_tostring(Evaluator& ev, ValueVec args)
        {
            if (args.empty())
                throw LuaError("bad argument #1 to 'tostring' "
                               "(value expected)", 0);
            return {ev.stringify(args[0], 0)};
        }

        // Parse a numeric string into a LuaValue number, following Lua 5.4
        // tonumber() rules: trim surrounding whitespace, accept an optional
        // sign, detect a 0x/0X hex prefix (hex integer first, then hex float),
        // else decimal integer then float. Returns nullopt if the string is
        // empty or not a valid number. Shared by tonumber() and the implicit
        // string-to-number coercion of arithmetic/ordering operators (§3.4.3).
        std::optional<LuaValue> parse_str_to_number(const std::string& raw)
        {
            // Skip leading whitespace.
            std::size_t start = raw.find_first_not_of(" \t\n\r\v\f");
            if (start == std::string::npos) return std::nullopt;
            std::string s = raw.substr(start);
            // Trim trailing whitespace.
            std::size_t end = s.find_last_not_of(" \t\n\r\v\f");
            if (end != std::string::npos) s = s.substr(0, end + 1);
            if (s.empty()) return std::nullopt;

            // Detect hex prefix (0x or 0X, possibly after a sign).
            std::size_t hex_start = 0;
            if (s[0] == '+' || s[0] == '-') ++hex_start;
            bool is_hex = (hex_start + 1 < s.size() &&
                           s[hex_start] == '0' &&
                           (s[hex_start + 1] == 'x' || s[hex_start + 1] == 'X'));

            if (is_hex) {
                // Try hex integer first (strtoll with base 16). Hex integers
                // wrap on overflow (matching Lua's behavior for large hex).
                // Use strtoull on the full string (NUL-safe: check that the
                // ENTIRE string was consumed, not just up to a NUL byte).
                const char* cs = s.c_str();
                char* e2 = nullptr;
                errno = 0;
                unsigned long long hu = std::strtoull(cs, &e2, 16);
                if (e2 != cs && static_cast<std::size_t>(e2 - cs) == s.size())
                    return LuaValue::integer(static_cast<long long>(hu));
                // Not a pure hex integer: try hex float (0x1p4, 0xA.8, etc).
                e2 = nullptr;
                double d = std::strtod(cs, &e2);
                if (e2 != cs && static_cast<std::size_t>(e2 - cs) == s.size())
                    return LuaValue::flt(d);
                return std::nullopt;
            }

            // Decimal: try integer, then float.
            const char* cs = s.c_str();
            char* endp = nullptr;
            long long li = std::strtoll(cs, &endp, 10);
            if (endp != cs && static_cast<std::size_t>(endp - cs) == s.size())
                return LuaValue::integer(li);
            endp = nullptr;
            double d = std::strtod(cs, &endp);
            if (endp != cs && static_cast<std::size_t>(endp - cs) == s.size())
                return LuaValue::flt(d);
            return std::nullopt;
        }

        ValueVec b_tonumber(Evaluator& ev, ValueVec args)
        {
            if (args.empty())
                throw LuaError("bad argument #1 to 'tonumber' (value expected)", 0);
            const LuaValue& v = args[0];
            if (v.is_number()) return {v};
            if (v.is_str()) {
                auto r = parse_str_to_number(v.as_str()->data);
                if (r) return {*r};
            }
            (void)ev;
            return {LuaValue::nil()};
        }

        ValueVec b_error(Evaluator& ev, ValueVec args)
        {
            // error(msg [, level]). msg may be any value; level controls
            // position prepending (Lua §2.3): level==0 -> none, level>=1 ->
            // prepend "chunk:line:" using the caller's source position.
            LuaValue v = args.empty() ? LuaValue::nil() : args[0];
            long long level = args.size() >= 2 && args[1].is_int()
                ? args[1].as_int() : 1;

            std::string msg = v.is_str() ? v.as_str()->data
                                         : value_to_string(v);

            // Position prepending: only for string messages at level >= 1.
            // Level 1 = the frame that called error() (frames.back(), since
            // builtins don't push frames); level 2 = its caller; etc. Clamp
            // to the root frame if level exceeds the stack depth. The line is
            // the caller's currently-executing statement (cur_off), i.e. the
            // line containing the error() call.
            bool prepended = false;
            if (v.is_str() && level >= 1) {
                const auto& frames = ev.frames();
                if (!frames.empty()) {
                    std::size_t idx;
                    if (static_cast<std::size_t>(level) <= frames.size())
                        idx = frames.size() - static_cast<std::size_t>(level);
                    else
                        idx = 0;   // clamp to root chunk
                    const auto& fr = frames[idx];
                    std::size_t line = fr.proto ? fr.cur_line :
                        (fr.source_text && !fr.source_text->empty())
                        ? line_of(fr.cur_off, fr.source_text)
                        : ev.offset_to_line(fr.cur_off);
                    if (line == 0) line = 1;
                    std::string src = fr.source.empty() ? "?" : fr.source;
                    msg = src + ":" + std::to_string(line) + ": " + msg;
                    prepended = true;
                }
            }

            LuaError err(msg, 0);
            // pcall returns the error object. When we prepended position info
            // to a string message, the prefixed string IS the object (matching
            // reference Lua). Otherwise preserve the original value.
            err.obj(prepended ? LuaValue::str(ev.heap().make_string(msg)) : v);
            err.from_error(true);   // mark: pcall returns nil when obj is nil
            throw err;
        }

        ValueVec b_assert(Evaluator&, ValueVec args)
        {
            if (!args.empty() && args[0].truthy()) return args;   // pass through
            std::string msg = args.size() >= 2 ? value_to_string(args[1])
                                               : "assertion failed!";
            LuaError err(msg, 0);
            // If a message value was given, pcall should return it.
            if (args.size() >= 2) err.obj(args[1]);
            throw err;
        }

        // pcall(f, ...): call f with ...; on success return true, ...results;
        // on error return false, error-value. The error value is the original
        // error() argument (any LuaValue) if error() attached one, else the
        // error message string rendered from what().
        ValueVec b_pcall(Evaluator& ev, ValueVec args)
        {
            if (args.empty())
                throw LuaError("bad argument #1 to 'pcall' (value expected)", 0);
            Evaluator::VecRootGuard args_pin{ev, args};
            LuaValue f = args[0];
            struct BoundaryScope {
                Evaluator& ev;
                const char* prev;
                explicit BoundaryScope(Evaluator& e, const char* nm) noexcept
                    : ev(e), prev(e.c_boundary_name_ref()) { e.c_boundary_name_ref() = nm; }
                ~BoundaryScope() { ev.c_boundary_name_ref() = prev; }
            } bscope(ev, "pcall");
            ValueVec call_args(args.begin() + 1, args.end());
            try {
                ValueVec results = ev.call_value(f, std::move(call_args), 0);
                ValueVec ret;
                ret.push_back(LuaValue::boolean(true));
                for (auto&& r : results) ret.push_back(std::move(r));
                return ret;
            }
            catch (const LuaError& e) {
                if (e.err_err()) throw;
                ValueVec ret;
                ret.push_back(LuaValue::boolean(false));
                // error() with nil/no args: return nil (not a string rendering).
                if (e.from_error() && e.obj().is_nil())
                    ret.push_back(LuaValue::nil());
                else
                    ret.push_back(!e.obj().is_nil()
                        ? e.obj()
                        : LuaValue::str(ev.heap().make_string(
                            ev.format_runtime_error(e))));
                return ret;
            }
        }

        // xpcall(f, handler, ...): like pcall, but on error invokes
        // handler(err) first. Returns false, handler-result. An ordinary error
        // thrown by the handler propagates (matching existing tree contract);
        // LUA_ERRERR ("error in error handling") during handler execution
        // returns (false, "error in error handling") instead of recursing.
        ValueVec b_xpcall(Evaluator& ev, ValueVec args)
        {
            if (args.size() < 2)
                throw LuaError("bad argument to 'xpcall' (expected 2 values)", 0);
            Evaluator::VecRootGuard args_pin{ev, args};
            LuaValue f = args[0];
            LuaValue handler = args[1];
            // Pin the handler across the protected call: if f() allocates and
            // triggers gc_step, the handler (held only here) could be freed.
            Evaluator::RootGuard handler_pin{ev, handler};
            struct BoundaryScope {
                Evaluator& ev;
                const char* prev;
                explicit BoundaryScope(Evaluator& e, const char* nm) noexcept
                    : ev(e), prev(e.c_boundary_name_ref()) { e.c_boundary_name_ref() = nm; }
                ~BoundaryScope() { ev.c_boundary_name_ref() = prev; }
            } bscope(ev, "xpcall");
            ValueVec call_args(args.begin() + 2, args.end());
            try {
                ValueVec results = ev.call_value(f, std::move(call_args), 0);
                ValueVec ret;
                ret.push_back(LuaValue::boolean(true));
                for (auto&& r : results) ret.push_back(std::move(r));
                return ret;
            }
            catch (const LuaError& e) {
                LuaValue err_val = (e.from_error() && e.obj().is_nil())
                    ? LuaValue::nil()
                    : (!e.obj().is_nil()
                        ? e.obj()
                        : LuaValue::str(ev.heap().make_string(
                            ev.format_runtime_error(e))));
                Evaluator::RootGuard err_val_pin{ev, err_val};
                auto make_err_err_ret = [&]() -> ValueVec {
                    return {LuaValue::boolean(false),
                            LuaValue::str(ev.heap().make_string("error in error handling"))};
                };
                if (e.err_err()) return make_err_err_ret();

                struct HandlerScope {
                    Evaluator& ev;
                    explicit HandlerScope(Evaluator& x) noexcept
                        : ev(x) { ++ev.error_handler_depth_ref(); }
                    ~HandlerScope() { --ev.error_handler_depth_ref(); }
                } hscope(ev);
                try {
                    ValueVec h_results = ev.call_value(
                        handler, {err_val}, 0);
                    ValueVec ret;
                    ret.push_back(LuaValue::boolean(false));
                    for (auto&& r : h_results) ret.push_back(std::move(r));
                    return ret;
                } catch (const LuaError& he) {
                    if (he.err_err()) return make_err_err_ret();
                    throw;
                }
            }
        }

        // ipairs(t) -> iterator, t, 0. The iterator is a builtin that, given
        // (t, i), returns t[i+1] or nil.
        ValueVec b_ipairs_iter(Evaluator&, ValueVec args)
        {
            LuaValue t = args.empty() ? LuaValue::nil() : args[0];
            long long i = args.size() >= 2 && args[1].is_int() ? args[1].as_int() : 0;
            // The index wraps around at the integer limits (nextvar.lua,
            // "overflow (must wrap-around)"): ++i would be signed overflow.
            i = static_cast<long long>(static_cast<unsigned long long>(i) + 1ULL);
            if (!t.is_table()) return {LuaValue::nil()};
            LuaKey k = int_key(i);
            auto it = t.as_table()->hash.find(k);
            if (it == t.as_table()->hash.end() || it->second.is_nil())
                return {LuaValue::nil()};
            return {LuaValue::integer(i), it->second};
        }

        ValueVec b_ipairs(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_table())
                throw LuaError("bad argument #1 to 'ipairs' (table expected)", 0);
            LuaValue t = args[0];
            // Reuse a single cached iterator so ipairs{} == ipairs{}.
            if (!ev.m_ipairs_iter)
                ev.m_ipairs_iter = ev.heap().make_builtin("ipairs_iter", b_ipairs_iter);
            return {LuaValue::builtin(ev.m_ipairs_iter), t, LuaValue::integer(0)};
        }

        // pairs(t) -> next, t, nil. next enumerates all keys (hash order).
        // next(t, k) returns the (key, value) pair following k, or nil if k was
        // the last. With k == nil, returns the first pair.
        ValueVec b_next(Evaluator& ev, ValueVec args)
        {
            LuaValue t = args.empty() ? LuaValue::nil() : args[0];
            LuaValue k = args.size() >= 2 ? args[1] : LuaValue::nil();
            if (!t.is_table()) return {LuaValue::nil()};
            const auto& hash = t.as_table()->hash;
            if (hash.empty()) return {LuaValue::nil()};

            // Materialize a map key back into a LuaValue. String keys need a
            // heap allocation; we use the evaluator's heap.
            auto keyval = [&](const LuaKey& kk) -> LuaValue {
                switch (kk.k) {
                case LuaKey::K::Int:  return LuaValue::integer(kk.i);
                case LuaKey::K::Flt:  return LuaValue::flt(kk.f);
                case LuaKey::K::Str:  return LuaValue::str(
                    ev.heap().make_string(kk.s));
                case LuaKey::K::Bool: return LuaValue::boolean(kk.b);
                case LuaKey::K::Ptr:  return LuaValue::from_gc(kk.ptr);
                }
                return LuaValue::nil();
            };

            auto emit_pair = [&](auto it) -> ValueVec {
                return {keyval(it->first), it->second};
            };

            if (k.is_nil()) return emit_pair(hash.begin());

            // Find the given key, return the following one. O(n) per step, but
            // iteration order is stable as long as the table isn't mutated
            // during the loop (Lua forbids that anyway).
            LuaKey cur;
            if (!to_key(k, cur)) return {LuaValue::nil()};
            auto it = hash.find(cur);
            if (it == hash.end()) {
                // The key was erased mid-traversal (t[k] = nil during pairs).
                // Lua 5.4 allows clearing the current field; resume from the
                // first remaining key.
                if (t.as_table()->last_removed &&
                    *t.as_table()->last_removed == cur)
                    return hash.empty() ? ValueVec{LuaValue::nil()}
                                        : emit_pair(hash.begin());
                throw LuaError("invalid key to 'next'", 0);
            }
            ++it;
            if (it == hash.end()) return {LuaValue::nil()};
            return emit_pair(it);
        }

        ValueVec b_pairs(Evaluator& ev, ValueVec args)
        {
            if (args.empty())
                throw LuaError("bad argument #1 to 'pairs' (table expected)", 0);
            LuaValue t = args[0];
            Table* mt = ev.metatable_of(t);
            if (mt) {
                LuaKey k = str_key("__pairs");
                auto it = mt->hash.find(k);
                if (it != mt->hash.end() && it->second.is_callable())
                    return ev.call_value(it->second, {t}, 0);
            }
            // Non-table without __pairs: bad argument.
            if (!t.is_table())
                throw LuaError("bad argument #1 to 'pairs' (table expected)", 0);
            // Return the global `next` (stable identity — pairs{} == pairs{}
            // because both return the same next function).
            LuaKey nk = str_key("next");
            auto nit = ev.globals().hash.find(nk);
            if (nit != ev.globals().hash.end() && nit->second.is_callable())
                return {nit->second, t, LuaValue::nil()};
            // Fallback: mint a next builtin (shouldn't happen — next is seeded).
            Builtin* n = ev.heap().make_builtin("next", b_next);
            return {LuaValue::builtin(n), t, LuaValue::nil()};
        }

        ValueVec b_select(Evaluator&, ValueVec args)
        {
            if (args.empty()) throw LuaError("bad argument #1 to 'select'", 0);
            const LuaValue& n = args[0];
            if (n.is_str() && n.as_str()->data == "#")
                return {LuaValue::integer(
                    static_cast<long long>(args.size() - 1))};
            if (!n.is_int()) throw LuaError("bad argument #1 to 'select'", 0);
            long long i = n.as_int();
            if (i < 0) i = static_cast<long long>(args.size()) + i;   // from end
            if (i < 1) throw LuaError("bad argument #1 to 'select' (index out of range)", 0);
            ValueVec out;
            for (std::size_t j = static_cast<std::size_t>(i); j < args.size(); ++j)
                out.push_back(args[j]);
            return out;
        }

        ValueVec b_rawget(Evaluator&, ValueVec args)
        {
            if (args.empty() || !args[0].is_table()) return {LuaValue::nil()};
            LuaValue t = args[0], k = args.size() >= 2 ? args[1] : LuaValue::nil();
            LuaKey kk;
            if (!to_key(k, kk)) return {LuaValue::nil()};
            auto it = t.as_table()->hash.find(kk);
            return {it == t.as_table()->hash.end() ? LuaValue::nil() : it->second};
        }

        ValueVec b_rawset(Evaluator&, ValueVec args)
        {
            if (args.empty() || !args[0].is_table())
                throw LuaError("bad argument #1 to 'rawset' (table expected)", 0);
            LuaValue t = args[0];
            LuaValue k = args.size() >= 2 ? args[1] : LuaValue::nil();
            LuaValue v = args.size() >= 3 ? args[2] : LuaValue::nil();
            LuaKey kk;
            if (!to_key(k, kk)) {
                if (k.is_nil()) return {t};
                throw LuaError("table index is NaN", 0);
            }
            if (v.is_nil()) {
                t.as_table()->last_removed = kk;
                t.as_table()->hash.erase(kk);
            } else {
                t.as_table()->last_removed.reset();
                t.as_table()->hash[kk] = v;
            }
            return {t};
        }

        ValueVec b_rawequal(Evaluator&, ValueVec args)
        {
            LuaValue a = args.size() >= 1 ? args[0] : LuaValue::nil();
            LuaValue b = args.size() >= 2 ? args[1] : LuaValue::nil();
            return {LuaValue::boolean(raw_equal(a, b))};
        }

        ValueVec b_rawlen(Evaluator&, ValueVec args)
        {
            LuaValue v = args.empty() ? LuaValue::nil() : args[0];
            if (v.is_str())
                return {LuaValue::integer(
                    static_cast<long long>(v.as_str()->data.size()))};
            if (v.is_table())
                return {LuaValue::integer(table_border(v.as_table()))};
            throw LuaError("table or string expected", 0);
        }

        // setmetatable(t, mt): attach a metatable to t. t must be a table; mt
        // must be a table or nil (nil clears it). Returns t. (Real Lua errors
        // if t has a __metatable field; that is deferred — we return raw.)
        ValueVec b_setmetatable(Evaluator&, ValueVec args)
        {
            LuaValue t = args.size() >= 1 ? args[0] : LuaValue::nil();
            if (!t.is_table())
                throw LuaError("bad argument #1 to 'setmetatable' "
                               "(table expected)", 0);
            LuaValue mt = args.size() >= 2 ? args[1] : LuaValue::nil();
            if (!(mt.is_table() || mt.is_nil()))
                throw LuaError("bad argument #2 to 'setmetatable' "
                               "(nil or table expected)", 0);
            t.as_table()->metatable = mt.is_nil() ? nullptr : mt.as_table();
            return {t};
        }

        // getmetatable(v): returns v's metatable, or nil if it has none.
        // Works on tables AND userdata (both carry per-object/per-value
        // metatables). Strings/closures have per-type metatables — getmetatable
        // on those returns the type's metatable if any (Lua allows this).
        ValueVec b_getmetatable(Evaluator& ev, ValueVec args)
        {
            LuaValue t = args.size() >= 1 ? args[0] : LuaValue::nil();
            Table* mt = ev.metatable_of(t);
            return {mt ? LuaValue::table(mt) : LuaValue::nil()};
        }

        // collectgarbage([opt [, arg]]) — Lua 5.4 §6.2.
        //   "collect": full collection; returns the pre-collect live count (KB).
        //   "step": one collection step (= a full cycle here, stop-the-world);
        //     returns true (gc.lua asserts the boolean).
        //   "count": returns {KB-in-use, remainder-bytes} (two values).
        //   "countb": returns remainder-bytes.
        //   "isrunning": whether the collector is in automatic mode.
        //   "stop"/"restart": disable/enable automatic collection (explicit
        //     collect/step still work when stopped).
        //   "setpause"/"setstepmul": set the pause/step multiplier; return the
        //     previous value (stored, informational in stop-the-world).
        //   "incremental"/"generational": switch mode label; return the previous
        //     mode string (both behave identically in stop-the-world).
        ValueVec b_collectgarbage(Evaluator& ev, ValueVec args)
        {
            std::string opt = (args.size() >= 1 && args[0].is_str())
                                  ? args[0].as_str()->data : "collect";
            Heap& h = ev.heap();
            if (opt == "count") {
                std::size_t bytes = h.live_bytes();
                return {LuaValue::integer(static_cast<long long>(bytes / 1024)),
                        LuaValue::integer(static_cast<long long>(bytes % 1024))};
            }
            if (opt == "countb")
                return {LuaValue::integer(
                    static_cast<long long>(h.live_bytes() % 1024))};
            if (opt == "isrunning")
                return {LuaValue::boolean(h.gc_running())};
            if (opt == "collect") {
                ev.trim_vm_roots_for_gc();
                ev.gc_force();
                return {LuaValue::integer(
                    static_cast<long long>(h.live_bytes() / 1024))};
            }
            if (opt == "step") {
                // arg is a data-size hint; ignored in stop-the-world (one full
                // cycle per step). Returns true (boolean).
                ev.trim_vm_roots_for_gc();
                ev.gc_force();
                return {LuaValue::boolean(true)};
            }
            if (opt == "stop") {
                bool was = h.gc_running();
                h.set_gc_running(false);
                return {LuaValue::boolean(was)};
            }
            if (opt == "restart") {
                bool was = h.gc_running();
                h.set_gc_running(true);
                return {LuaValue::boolean(was)};
            }
            if (opt == "setpause") {
                long long v = (args.size() >= 2 && args[1].is_int())
                    ? args[1].as_int() : 200;
                return {LuaValue::integer(h.set_pause(static_cast<int>(v)))};
            }
            if (opt == "setstepmul") {
                long long v = (args.size() >= 2 && args[1].is_int())
                    ? args[1].as_int() : 200;
                return {LuaValue::integer(h.set_stepmul(static_cast<int>(v)))};
            }
            if (opt == "incremental") {
                auto prev = h.set_mode(Heap::GcMode::Incremental);
                return {LuaValue::str(ev.heap().make_string(
                    prev == Heap::GcMode::Generational ? "generational"
                                                        : "incremental"))};
            }
            if (opt == "generational") {
                auto prev = h.set_mode(Heap::GcMode::Generational);
                return {LuaValue::str(ev.heap().make_string(
                    prev == Heap::GcMode::Generational ? "generational"
                                                        : "incremental"))};
            }
            // Unknown option: return current KB (matches reference Lua fallback).
            return {LuaValue::integer(
                static_cast<long long>(h.live_bytes() / 1024))};
        }

        // warn(msg, ...)
        // Lua 5.4 warn: messages prefixed with "@on"/"@off"/"@verbose" are
        // control messages (toggled silently). All other messages print to
        // stderr with a "Lua warning: " prefix. Multi-arg messages are
        // concatenated without separators.
        ValueVec b_warn(Evaluator&, ValueVec args)
        {
            if (args.empty()) return {};
            // Control messages start with "@".
            if (args[0].is_str()) {
                const std::string& s = args[0].as_str()->data;
                if (s == "@on" || s == "@off" || s == "@verbose")
                    return {};   // control: no-op (we always warn)
            }
            std::string msg;
            for (const LuaValue& v : args) {
                if (v.is_str()) msg += v.as_str()->data;
                else            msg += value_to_string(v);
            }
            std::cerr << "Lua warning: " << msg << std::endl;
            return {};
        }

        // load(chunk [, chunkname [, mode [, env]]])
        // Compiles a Lua source string (or reader function pieces) into a
        // callable closure. Returns (closure) on success, (nil, errmsg) on
        // compile error. `mode` accepts "t" (text), "b" (binary-only; binary
        // chunks land in M5.5), "bt" (both, default). `env` binds _ENV.
        ValueVec b_load(Evaluator& ev, ValueVec args)
        {
            LuaValue chunk = args.size() >= 1 ? args[0] : LuaValue::nil();
            std::string source;
            if (chunk.is_str()) {
                source = chunk.as_str()->data;
            } else if (chunk.is_callable()) {
                Evaluator::RootGuard reader_pin{ev, chunk};
                for (int iter = 0; iter < 1000000; ++iter) {
                    ValueVec piece = ev.call_value(chunk, {}, 0);
                    if (piece.empty() || piece[0].is_nil()) break;
                    if (!piece[0].is_str()) {
                        return {LuaValue::nil(),
                                LuaValue::str(ev.heap().make_string(
                                    "reader function must return a string"))};
                    }
                    if (piece[0].as_str()->data.empty()) break; // empty piece = EOF
                    source += piece[0].as_str()->data;
                    if (source.size() > (512u * 1024u * 1024u))
                        throw LuaError("chunk too big", 0);
                }
            } else {
                return {LuaValue::nil(),
                        LuaValue::str(ev.heap().make_string(
                            "bad argument #1 to 'load' (string expected, got " +
                            std::string(type_name(chunk)) + ")"))};
            }

            // mode: "b" (binary — unsupported), "t" (text), "bt" (both).
            std::string mode = (args.size() >= 3 && args[2].is_str())
                ? args[2].as_str()->data : "bt";
            if (mode.find('t') == std::string::npos) {
                return {LuaValue::nil(),
                        LuaValue::str(ev.heap().make_string(
                            "attempt to load a text chunk"))};
            }

            // env: the _ENV for the loaded chunk. Default: _G.
            Table* env_table = &ev.globals();
            if (args.size() >= 4 && args[3].is_table())
                env_table = args[3].as_table();

            // chunkname (for error messages): args[1], or a default.
            std::string name = (args.size() >= 2 && args[1].is_str())
                ? args[1].as_str()->data
                : (source.size() <= 40 ? source : source.substr(0, 40));

            if (ev.exec_backend() == ExecBackend::Bytecode) {
                std::optional<LuaValue> env_val = LuaValue::table(env_table);
                if (args.size() >= 4 && !args[3].is_nil()) env_val = args[3];
                std::string err;
                Closure* clo = ev.try_compile_bytecode_closure(source, name, env_val, err);
                if (!clo)
                    return {LuaValue::nil(),
                            LuaValue::str(ev.heap().make_string(std::move(err)))};
                return {LuaValue::closure(clo)};
            }

            ParseResult pr = compile_source(std::move(source), name);
            if (!pr) {
                std::string errmsg;
                for (auto& e : pr.errors) errmsg += e + "\n";
                if (!errmsg.empty() && errmsg.back() == '\n') errmsg.pop_back();
                return {LuaValue::nil(),
                        LuaValue::str(ev.heap().make_string(errmsg))};
            }

            // Static goto/label scope analysis (R1-R4) + const-attr checks.
            try {
                check_goto_scopes(*pr.ast, chunk.as_str()->data);
            } catch (const LuaError& e) {
                // Format as chunkname:line: msg (matching reference Lua).
                std::size_t line = 1;
                const std::string& src = chunk.as_str()->data;
                for (std::size_t i = 0; i < e.offset() && i < src.size(); ++i)
                    if (src[i] == '\n') ++line;
                std::string msg = name + ":" + std::to_string(line) + ": " + e.what();
                return {LuaValue::nil(),
                        LuaValue::str(ev.heap().make_string(msg))};
            }

            auto owner = ev.retain_chunk_ast(std::move(*pr.ast), name);
            Closure* clo = ev.heap().make_closure(owner->entry, nullptr, env_table,
                                                  true, owner);
            return {LuaValue::closure(clo)};
        }

        // dofile([filename])
        // Reads + compiles + executes a file. With no filename, reads from stdin.
        // Errors are raised as Lua errors.
        ValueVec b_dofile(Evaluator& ev, ValueVec args)
        {
            std::string path;
            if (args.size() >= 1 && args[0].is_str()) {
                path = args[0].as_str()->data;
            } else {
                throw LuaError("bad argument #1 to 'dofile' (string expected)", 0);
            }

            std::ifstream is(path, std::ios::binary);
            if (!is) {
                throw LuaError("cannot open " + path +
                               ": No such file or directory", 0);
            }
            std::string source{std::istreambuf_iterator<char>{is}, {}};

            if (ev.exec_backend() == ExecBackend::Bytecode) {
                std::string err;
                Closure* clo = ev.try_compile_bytecode_closure(source, "@" + path,
                                                              std::nullopt, err);
                if (!clo) {
                    LuaError le(err, 0);
                    le.position(err);
                    throw le;
                }
                LuaValue fv = LuaValue::closure(clo);
                Evaluator::RootGuard pin(ev, fv);
                return ev.call_value(fv, {}, 0);
            }

            ParseResult pr = compile_source(std::move(source), path);
            if (!pr) {
                std::string msg = pr.errors.empty() ? "syntax error" : pr.errors[0];
                throw LuaError(msg, 0);
            }

            check_goto_scopes(*pr.ast, pr.ast->text_store().source);

            auto owner = ev.retain_chunk_ast(std::move(*pr.ast));
            Closure* clo = ev.heap().make_closure(owner->entry, nullptr,
                                                  &ev.globals(), true, owner);
            return ev.call_value(LuaValue::closure(clo), {}, 0);
        }

        } // namespace builtins

        void Evaluator::install_builtins()
        {
            auto add = [&](const char* name, BuiltinFn fn) {
                m_heap.register_builtin(m_G, name, fn);
            };
            add("print",    builtins::b_print);
            add("type",     builtins::b_type);
            add("tostring", builtins::b_tostring);
            add("tonumber", builtins::b_tonumber);
            add("error",    builtins::b_error);
            add("assert",   builtins::b_assert);
            add("pcall",    builtins::b_pcall);
            add("xpcall",   builtins::b_xpcall);
            add("ipairs",   builtins::b_ipairs);
            add("pairs",    builtins::b_pairs);
            add("next",     builtins::b_next);
            add("select",   builtins::b_select);
            add("rawget",   builtins::b_rawget);
            add("rawset",   builtins::b_rawset);
            add("rawequal", builtins::b_rawequal);
            add("rawlen",   builtins::b_rawlen);
            add("setmetatable", builtins::b_setmetatable);
            add("getmetatable", builtins::b_getmetatable);
            add("collectgarbage", builtins::b_collectgarbage);
            add("warn",            builtins::b_warn);

            // Install order matters: package.loaded pre-seeds library identities,
            // and debug must be registered before package for require'debug'.
            install_string_lib(*this);
            install_table_lib(*this);
            install_math_lib(*this);
            install_io_lib(*this);
            install_os_lib(*this);
            install_utf8_lib(*this);
            install_debug_lib(*this);
            install_package_lib(*this);
            install_coroutine_lib(*this);

            add("load",      builtins::b_load);
            add("loadstring", builtins::b_load);   // alias
            add("dofile",    builtins::b_dofile);

            for (const char* yn : {"pcall", "xpcall"}) {
                auto it = m_G->hash.find(str_key(yn));
                if (it != m_G->hash.end() && it->second.is_builtin())
                    it->second.as_builtin()->yieldable = true;
            }
            for (const char* gs : {"pcall", "xpcall", "dofile"}) {
                auto it = m_G->hash.find(str_key(gs));
                if (it != m_G->hash.end() && it->second.is_builtin())
                    it->second.as_builtin()->gc_safe = true;
            }
        }

        std::shared_ptr<ChunkOwner>
        Evaluator::retain_chunk_ast(AstDocument chunk_doc, std::string source_name)
        {
            auto owner = std::make_shared<ChunkOwner>(std::move(chunk_doc),
                                                      std::move(source_name));
            AstNode root = owner->document.root();
            if (!holds<Chunk>(root))
                throw LuaError("expected a chunk AST", root.start());
            Chunk& chunk = get<Chunk>(root);
            // The outer chunk is vararg; nested closures share this owner.
            AstNode block_node = owner->document.make<Block>(std::move(chunk.body));
            FuncBody fb;
            fb.params.push_back({Param::Kind::Vararg, {}, 0, 0});
            fb.body = block_node;
            fb.start = chunk.start;
            fb.end = chunk.end;
            AstNode retained = owner->document.make<FuncBody>(std::move(fb));
            const FuncBody* fbp = &get<FuncBody>(retained);
            owner->free_variables = analyze_free_vars(retained);
            owner->free_variables.try_emplace(fbp);
            owner->entry = fbp;
            return owner;
        }

        // -------------------------------------------------------------------
        // Garbage collection: enumerate roots and run the Heap's mark-sweep.
        // Called only at statement boundaries (never mid-expression), so every
        // live local is bound in the current environment chain.
        // -------------------------------------------------------------------
        void Evaluator::gc_step()
        {
            if (m_gc_depth > 0) return;            // suppress re-entry
            if (!m_heap.gc_running()) return;      // stopped (collectgarbage"stop")
            if (m_depth > 0 || m_c_builtin_depth > 0) {
                return; // nested/builtin C++ locals not rooted
            }
            if (m_heap.gc_stress()) {
                if (m_heap.stress_tick()) gc_force();
                return;
            }
            // Only collect at the outermost (chunk-level) statement boundary.
            // Nested closure calls (m_depth > 0) may be running inside a C++
            // builtin (table.sort, string.gsub, pcall, ...) that holds LuaValues
            // in C++ locals not visible to the root walker; collecting there
            // could free them mid-use. The chunk loop is the one place where no
            // such intermediates exist.
            if (m_depth > 0) return;
            if (!m_heap.should_collect()) return;  // below threshold
            gc_force();
        }

        void Evaluator::gc_force()
        {
            if (m_gc_depth > 0) return;            // suppress re-entry
            ++m_gc_depth;
            // GC roots come ONLY from real execution state: globals, live
            // threads (each Thread traces its own VM stack, frames, upvalues
            // and resume/yield buffers), active lexical scopes, and self-owned
            // C++ root slots. Debug-only FrameInfo records are deliberately NOT
            // GC roots, so debug-frame bookkeeping bugs cannot cause UAF.
            m_heap.collect([this](Heap::MarkVisitor mv) {
                mv(static_cast<GCObject*>(m_G));          // _G
                if (m_main_thread) mv(static_cast<GCObject*>(m_main_thread));
                if (m_running) mv(static_cast<GCObject*>(m_running));
                if (m_string_mt) mv(static_cast<GCObject*>(m_string_mt));
                if (m_ipairs_iter) mv(static_cast<GCObject*>(m_ipairs_iter));
                for (const auto& e : m_env_stack)         // active scopes
                    mv(static_cast<GCObject*>(e.env));
                for (const auto& s : m_root_slots)        // self-owned C++ pins
                    if (s.used) mv(s.val);
                if (m_hook.func.is_callable()) mv(m_hook.func); // active hook
            });
            auto finz = m_heap.take_finalizers();
            for (auto& [obj, mm] : finz) {
                if (!mm.is_callable()) continue;
                LuaValue self = LuaValue::from_gc(obj);
                try {
                    YieldBlockScope yblock{*this};
                    RootGuard self_pin{*this, self};
                    RootGuard mm_pin{*this, mm};
                    (void)call_value(mm, {self}, 0);
                }
                catch (const LuaError&) {
                }
            }
            --m_gc_depth;
        }

        // -------------------------------------------------------------------
        // Debug hooks
        // -------------------------------------------------------------------
        void Evaluator::fire_hook(const char* event, int line)
        {
            if (m_hook_depth > 0) return;          // re-entrancy guard
            if (!m_hook.func.is_callable()) return; // no hook installed
            // Map the event string to its mask bit. "call"/"tail call" share
            // the CALL mask; "count" is its own bit (NOT call, despite 'c').
            int bit;
            if      (std::strcmp(event, "call") == 0)      bit = HOOK_CALL;
            else if (std::strcmp(event, "tail call") == 0) bit = HOOK_CALL;
            else if (std::strcmp(event, "return") == 0)    bit = HOOK_RETURN;
            else if (std::strcmp(event, "line") == 0)      bit = HOOK_LINE;
            else                                           bit = HOOK_COUNT;
            if (!(m_hook.mask & bit)) return;      // mask suppresses this event
            // Pin the hook closure across the callback (it allocates, which
            // may trigger gc_step — and the hook may even clear itself).
            RootGuard func_pin{*this, m_hook.func};
            ValueVec hargs;
            hargs.push_back(LuaValue::str(m_heap.make_string(event)));
            if (line >= 0)
                hargs.push_back(LuaValue::integer(line));
            // Mark the hook active so the call_value frame-push sets namewhat
            // = "hook" on the hook closure's own frame.
            ++m_hook_depth;
            m_hook_active = true;
            try {
                // Yielding inside a hook callback would freeze m_hook_depth and
                // m_hook_active on a suspended fiber and break hook suppression
                // on the resumer; hooks must complete on their own stack.
                YieldBlockScope hook_yblock{*this};
                (void)call_value(m_hook.func, std::move(hargs), 0);
            }
            catch (...) {
                m_hook_active = false;
                --m_hook_depth;
                throw;
            }
            m_hook_active = false;
            --m_hook_depth;
        }

        // -------------------------------------------------------------------
        // <close> scope-exit finalization
        // -------------------------------------------------------------------
        void Evaluator::call_close_handler(const LuaValue& mm, const LuaValue& v,
                                           const LuaValue& err, std::size_t off)
        {
            YieldBlockScope yblock{*this};
            RootGuard mm_pin{*this, mm};
            RootGuard v_pin{*this, v};
            RootGuard err_pin{*this, err};
            (void)call_value(mm, {v, err}, off);
        }

        void Evaluator::close_scope(Environment* env, std::size_t off)
        {
            if (env->close_vars.empty()) return;
            // Close in reverse declaration order (last-declared first), matching
            // Lua 5.4 §3.3.7. A value that is nil or false is not closed. If one
            // __close errors, keep closing the remaining slots and propagate the
            // last error (Lua 5.4 close semantics).
            bool failed = false;
            std::string last_msg;
            LuaValue last_obj = LuaValue::nil();
            bool last_from_error = false;
            std::string last_pos;
            RootGuard last_obj_pin{*this, last_obj};
            for (auto it = env->close_vars.rbegin();
                 it != env->close_vars.rend(); ++it) {
                const std::string& name = *it;
                auto vit = env->vars.find(name);
                if (vit == env->vars.end()) continue;
                const LuaValue& v = vit->second;
                if (v.is_nil() || (v.is_bool() && !v.as_bool())) continue;
                LuaValue mm = getmetamethod(v, "__close");
                try {
                    if (mm.is_nil()) {
                        throw LuaError("attempt to close a " +
                                       type_name_meta(v) +
                                       " value (no __close metamethod)", off);
                    }
                    // Tree close passes (value); keep 1-arg tree contract for
                    // normal exits unless an error object is being delivered.
                    if (!failed)
                        (void)call_value(mm, {v}, off);
                    else
                        (void)call_value(mm, {v, last_from_error || !last_obj.is_nil()
                                                       ? last_obj : LuaValue::str(
                                                            m_heap.make_string(last_msg))}, off);
                } catch (LuaError& ce) {
                    if (ce.err_err()) throw;
                    failed = true;
                    if (!ce.has_position() && !ce.from_error())
                        ce.position(format_runtime_error(ce));
                    last_msg = ce.has_position() ? ce.position() : ce.what();
                    last_from_error = ce.from_error();
                    last_pos = ce.has_position() ? ce.position() : std::string{};
                    if (!ce.obj().is_nil() || ce.from_error())
                        last_obj = ce.obj();
                    else
                        last_obj = LuaValue::str(m_heap.make_string(last_msg));
                    last_obj_pin.set(last_obj);
                }
            }
            if (failed) {
                LuaError err(last_msg, off);
                err.obj(last_obj);
                err.from_error(last_from_error);
                if (!last_pos.empty()) err.position(last_pos);
                throw err;
            }
        }

        // -------------------------------------------------------------------
        // debug helpers
        // -------------------------------------------------------------------
        std::size_t Evaluator::offset_to_line(std::size_t off) const noexcept
        {
            if (m_source_text.empty()) return 0;
            std::size_t line = 1;
            for (std::size_t i = 0; i < off && i < m_source_text.size(); ++i)
                if (m_source_text[i] == '\n') ++line;
            return line;
        }

        // -------------------------------------------------------------------
        // Block + statement evaluation
        // -------------------------------------------------------------------
        // Index-driven so goto can resume at a matching Label. The label cache
        // lives in the ChunkOwner, so a freed chunk cannot leave stale pointers
        // for a later allocation to reuse. Goto whose
        // label lives in THIS block resumes here; otherwise it propagates to an
        // enclosing block (which may catch it), or to call_value/run, which
        // report "no visible label".
        Control Evaluator::eval_block(const Block& blk, Environment* env)
        {
            LabelCache& labels = m_frames.back().chunk->labels[&blk];
            if (!labels.built) {
                for (std::size_t i = 0; i < blk.stmts.size(); ++i) {
                    const Box* s = &blk.stmts[i];
                    if (*s && holds<Label>(**s))
                        labels.m[get<Label>(**s).name.str()] = i;   // last-wins
                }
                labels.built = true;
            }
            try {
                for (std::size_t i = 0; i < blk.stmts.size(); ++i) {
                    if (!blk.stmts[i]) continue;
                    // Statement boundary: a safe point to collect. Roots cover the
                    // active environment chain + globals, so every live local is
                    // reachable; no expression is half-evaluated here.
                    gc_step();
                    tick_count_hook();
                    // Set cur_off BEFORE eval_stat so the line hook fires pre-statement.
                    m_frames.back().cur_off = blk.stmts[i]->start();
                    if (m_hook.mask & HOOK_LINE) {
                        int ln = static_cast<int>(offset_to_line(m_frames.back().cur_off));
                        if (ln != m_hook.last_line) {
                            m_hook.last_line = ln;
                            fire_hook("line", ln);
                        }
                    }
                    Control c = eval_stat(*blk.stmts[i], env);
                    if (c.flow == Flow::Normal) continue;
                    if (c.flow == Flow::Goto) {
                        auto it = labels.m.find(c.label);
                        if (it != labels.m.end()) {
                            i = it->second;        // land at the Label (a no-op);
                            continue;              // ++i moves past it
                        }
                        // Not in this block: the goto exits this scope — close.
                    }
                    // Non-normal exit (Break/Return/unresolved-Goto): close any
                    // <close> locals declared directly in this scope, then propagate.
                    close_scope(env, c.off);
                    return c;
                }
            } catch (const CoroutineCloseSignal&) {
                // coroutine.close unwinds through normal Lua scopes and runs
                // their <close> handlers before leaving the coroutine.
                close_scope(env, 0);
                throw;
            }
            // Normal end of block: close <close> locals in reverse order.
            close_scope(env, 0);
            return {};
        }

        Control Evaluator::eval_block_pinned(const Block& blk, Environment* env)
        {
            try {
                return eval_block(blk, env);
            } catch (LuaError& e) {
                if (!e.has_position()) e.position(format_runtime_error(e));
                throw;
            }
        }

        Control Evaluator::eval_stat(const AstNode& node, Environment* env)
        {
            // cur_off is now set by eval_block BEFORE calling eval_stat (so the
            // pre-statement line hook fires for the correct line). m_frames is
            // never empty here (a frame is always pushed by run() or call_value
            // before eval_block runs).
            return visit_ast(
                [&](const auto& x) -> Control {
                    using T = std::remove_cvref_t<decltype(x)>;
                    if constexpr (std::is_same_v<T, LocalDecl>) {
                        // local namelist [= explist]
                        // Evaluate the RHS as an explist (multires on the last
                        // expr); bind each name to the corresponding value,
                        // defaulting missing ones to nil.
                        ValueVec vals = x.values ? eval_explist(*x.values, env)
                                                 : ValueVec{};
                        for (std::size_t i = 0; i < x.names.size(); ++i) {
                            LuaValue v = i < vals.size() ? vals[i] : LuaValue::nil();
                            env->vars[x.names[i].str()] = v;
                            // Invalidate any stale upval_cache entry for
                            // this name. A `local x` re-executed via a goto loop
                            // (goto re-enters the SAME block Environment) must
                            // create a FRESH variable: closures built in later
                            // iterations must capture distinct cells.
                            // For the normal (non-goto) case this is a no-op:
                            // the cache is empty until the first closure captures
                            // the name, and that happens AFTER this declaration.
                            env->upval_cache.erase(x.names[i].str());
                            // Record declaration order for debug.getlocal.
                            env->var_order.push_back(x.names[i].str());
                            // Record <const> attribute for later enforcement.
                            if (i < x.attribs.size() &&
                                (x.attribs[i] == Attrib::Const ||
                                 x.attribs[i] == Attrib::Close)) {
                                env->consts.insert(x.names[i].str());
                            }
                            // Record <close> attribute for scope-exit finalization.
                            // The value is read from vars at close time; nil/false are skipped.
                            if (i < x.attribs.size() &&
                                x.attribs[i] == Attrib::Close) {
                                env->close_vars.push_back(x.names[i].str());
                            }
                            // _ENV rebind: `local _ENV = tbl` changes the
                            // scope's globals table to tbl.
                            if (x.names[i] == "_ENV" && v.is_table())
                                env->env_table = v.as_table();
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, Return>) {
                        Control c;
                        c.flow = Flow::Return;
                        if (x.values && x.values->size() == 1) {
                            // Tail-call detection: `return f(...)` or
                            // `return o:m(...)` with a SINGLE call expression is
                            // a tail call. Fire "tail call" and suppress the
                            // caller's return hook event.
                            const AstNode& v0 = *(*x.values)[0];
                            if (holds<Call>(v0)) {
                                const Call& call = get<Call>(v0);
                                LuaValue f = eval_scalar(*call.func, env);
                                ValueVec cargs = eval_explist(call.args, env);
                                NameDesc nd = describe_prefix(*call.func, env);
                                m_frames.back().suppress_return = true;
                                NameDescScope nd_scope{*this, nd};
                                c.vals = call_value(f, std::move(cargs),
                                                    v0.start(), /*tail=*/true);
                                return c;
                            }
                            if (holds<MethodCall>(v0)) {
                                m_frames.back().suppress_return = true;
                                c.vals = eval_method_call(
                                    get<MethodCall>(v0), env, v0, /*tail=*/true);
                                return c;
                            }
                        }
                        if (x.values)
                            c.vals = eval_explist(*x.values, env);
                        return c;
                    }
                    else if constexpr (std::is_same_v<T, Assign>) {
                        // varlist '=' explist. Targets are lvalues (Name/Index/
                        // Field). Evaluate all RHS values first (Lua semantics:
                        // all RHS evaluated before any assignment).
                        ValueVec vals = eval_explist(x.values, env);
                        for (std::size_t i = 0; i < x.targets.size(); ++i) {
                            LuaValue v = i < vals.size() ? vals[i] : LuaValue::nil();
                            assign_target(*x.targets[i], env, v, node.start());
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, Do>) {
                        // A block introduces a new scope.
                        Environment* scope = m_heap.make_env(env);
                        EnvGuard g{*this, scope};
                        return eval_block_box(x.body, scope);
                    }
                    else if constexpr (std::is_same_v<T, While>) {
                        while (eval_scalar(*x.cond, env).truthy()) {
                            tick_count_hook();
                            // Each iteration gets its own scope (a local
                            // declared in the body doesn't leak across
                            // iterations or shadow the enclosing scope's vars).
                            Environment* scope = m_heap.make_env(env);
                            EnvGuard g{*this, scope};
                            Control c = eval_block_box(x.body, scope);
                            if (c.flow == Flow::Break)    break;
                            if (c.flow == Flow::Return)   return c;
                            if (c.flow == Flow::Goto)     return c;  // target outside loop
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, Repeat>) {
                        // repeat ... until cond: the body sees the condition's
                        // scope (cond may name a local declared in the body).
                        while (true) {
                            tick_count_hook();
                            Environment* scope = m_heap.make_env(env);
                            EnvGuard g{*this, scope};
                            Control c = eval_block_box(x.body, scope);
                            if (c.flow == Flow::Break)    break;
                            if (c.flow == Flow::Return)   return c;
                            if (c.flow == Flow::Goto)     return c;  // target outside loop
                            // cond is evaluated in the scope that includes the
                            // body's locals (Lua §3.3.5).
                            if (eval_scalar(*x.cond, scope).truthy()) break;
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, If>) {
                        for (const auto& [cond, body] : x.branches) {
                            if (eval_scalar(*cond, env).truthy()) {
                                Environment* scope = m_heap.make_env(env);
                                EnvGuard g{*this, scope};
                                return eval_block_box(body, scope);
                            }
                        }
                        if (x.else_body) {
                            Environment* scope = m_heap.make_env(env);
                            EnvGuard g{*this, scope};
                            return eval_block_box(x.else_body, scope);
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, NumericFor>) {
                        // for v = init, limit [, step] do body end
                        LuaValue initv = eval_scalar(*x.init, env);
                        LuaValue limv  = eval_scalar(*x.limit, env);
                        LuaValue stepv = x.step ? eval_scalar(**x.step, env)
                                                : LuaValue::integer(1);
                        double init, lim, step;
                        if (!for_num(initv, init) || !for_num(limv, lim) ||
                            !for_num(stepv, step))
                            throw LuaError("'for' initial value must be a number",
                                           node.start());
                        if (step == 0.0)
                            throw LuaError("'for' step is zero", node.start());
                        // Keep int subtype when all three are ints (Lua 5.4).
                        bool int_loop = initv.is_int() && limv.is_int() &&
                                        stepv.is_int();
                        long long ii = static_cast<long long>(init);
                        long long il = static_cast<long long>(lim);
                        long long is = static_cast<long long>(step);
                        while (true) {
                            if (int_loop) {
                                if (is > 0 ? ii > il : ii < il) break;
                            } else {
                                if (step > 0 ? init > lim : init < lim) break;
                            }
                            tick_count_hook();
                            Environment* scope = m_heap.make_env(env);
                            scope->vars[x.var.str()] = int_loop
                                ? LuaValue::integer(ii)
                                : LuaValue::flt(init);
                            scope->var_order.push_back(x.var.str());
                            EnvGuard g{*this, scope};
                            Control c = eval_block_box(x.body, scope);
                            if (c.flow == Flow::Break)    break;
                            if (c.flow == Flow::Return)   return c;
                            if (c.flow == Flow::Goto)     return c;  // target outside loop
                            if (int_loop) ii += is;
                            else           init += step;
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, GenericFor>) {
                        // for v1,...,vN in explist do body end
                        // The explist yields 1..3 iterator-control values:
                        //   f, s, var  (invarient state + control variable)
                        ValueVec it = eval_explist(x.exprs, env);
                        while (it.size() < 3) it.push_back(LuaValue::nil());
                        LuaValue f = it[0], s = it[1], var = it[2];
                        // Pin the iterator control values across the loop: they
                        // are held only in these C++ locals, so a gc_step in the
                        // loop body (which runs at m_depth==0 after the iterator
                        // call returns) could free them mid-iteration.
                        RootGuard f_pin{*this, f}, s_pin{*this, s}, var_pin{*this, var};
                        if (!f.is_callable())
                            throw LuaError("attempt to call a " +
                                           type_name_meta(f) +
                                           " value (for iterator)", node.start());
                        while (true) {
                            ValueVec args{s, var};
                            ValueVec out = call_value(f, std::move(args), node.start());
                            LuaValue next = out.empty() ? LuaValue::nil() : out[0];
                            if (next.is_nil()) break;
                            var = next;
                            tick_count_hook();
                            Environment* scope = m_heap.make_env(env);
                            // Bind loop vars: first gets `next`, rest get the
                            // additional returns (multires on the iterator call).
                            for (std::size_t i = 0; i < x.names.size(); ++i) {
                                scope->vars[x.names[i].str()] =
                                    i < out.size() ? out[i] : LuaValue::nil();
                                scope->var_order.push_back(x.names[i].str());
                            }
                            EnvGuard g{*this, scope};
                            Control c = eval_block_box(x.body, scope);
                            if (c.flow == Flow::Break)    break;
                            if (c.flow == Flow::Return)   return c;
                            if (c.flow == Flow::Goto)     return c;  // target outside loop
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, Break>) {
                        Control c; c.flow = Flow::Break; return c;
                    }
                    else if constexpr (std::is_same_v<T, LocalFunction>) {
                        // local function Name funcbody. Lua desugars this to
                        //   local f; f = function() body end
                        // so the body can reference f recursively. We bind f
                        // first (to nil), then create the closure in the SAME
                        // scope so it captures the binding.
                        env->vars[x.name.str()] = LuaValue::nil();
                        bool va = false;
                        for (const auto& p : x.body.params)
                            if (p.kind == Param::Kind::Vararg) va = true;
                        LuaValue clo = LuaValue::closure(
                            make_closure(&x.body, env, env->env_table, va));
                        // Eagerly materialize upvalues NOW, while env->vars
                        // reflects only locals declared so far. A closure
                        // created before a shadowing `local x` in this block
                        // must capture the OUTER x (Lua §3.3.7: a local is in
                        // scope only after its declaration). Lazy materialization
                        // (at first debug access) would resolve the wrong x.
                        materialize_upvalues(clo.as_closure());
                        env->vars[x.name.str()] = clo;
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, FuncStat>) {
                        // function a.b.c:d () body end. Resolve the base (a),
                        // walk dotted fields to the parent, then assign the
                        // method/closure into the parent table.
                        const FuncName& nm = x.name;
                        if (nm.fields.empty())
                            throw LuaError("malformed function statement", node.start());
                        // Build the closure first.
                        bool va = false;
                        for (const auto& p : x.body.params)
                            if (p.kind == Param::Kind::Vararg) va = true;
                        LuaValue clo = LuaValue::closure(
                            make_closure(&x.body, env, env->env_table, va));
                        materialize_upvalues(clo.as_closure());  // eager (§3.3.7)
                        // Base name.
                        const std::string bkey{nm.fields[0].view()};
                        NameDesc cur_nd;
                        cur_nd.name = bkey;
                        for (Environment* e = env; e; e = e->parent) {
                            if (e->vars.count(bkey)) {
                                cur_nd.kind = NameKind::Local;
                                break;
                            }
                        }
                        if (cur_nd.kind == NameKind::None) {
                            cur_nd.kind = NameKind::Global;
                        }
                        LuaValue base = lookup(env, nm.fields[0].view());
                        // Intermediate table fields.
                        const std::size_t walk_end = nm.method
                            ? nm.fields.size() : nm.fields.size() - 1;
                        for (std::size_t i = 1; i < walk_end; ++i) {
                            base = index_get(base, nm.fields[i].view(),
                                             node.start(), cur_nd);
                            cur_nd.kind = NameKind::Field;
                            cur_nd.name = nm.fields[i].str();
                        }
                        if (nm.fields.size() == 1 && !nm.method) {
                            // function f() ... end  -> global/local f
                            assign(env, nm.fields[0].view(), clo, node.start());
                        }
                        else if (nm.method) {
                            // parent:m  ->  store 'm' (the method) into parent,
                            // with the method's implicit self = parent.
                            index_set(base,
                                      LuaValue::str(m_heap.make_string(nm.method->str())),
                                      clo, node.start(), cur_nd);
                        }
                        else {
                            // a.b = closure
                            index_set(base,
                                      LuaValue::str(m_heap.make_string(nm.fields.back().str())),
                                      clo, node.start(), cur_nd);
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, CallStat>) {
                        // A function call used as a statement: discard results.
                        if (holds<Call>(*x.call))
                            (void)eval_call(get<Call>(*x.call), env, *x.call);
                        else if (holds<MethodCall>(*x.call)) {
                            (void)eval_method_call(
                                get<MethodCall>(*x.call), env, *x.call);
                        }
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, Goto>) {
                        // Emit a Goto control signal; eval_block resolves it
                        // against the per-block label cache, or propagates it
                        // outward. A goto that escapes its function/chunk is
                        // reported as "no visible label" by call_value/run.
                        Control c;
                        c.flow = Flow::Goto;
                        c.label = x.label;
                        c.off = node.start();
                        return c;
                    }
                    else if constexpr (std::is_same_v<T, Label>) {
                        // ::name:: is a no-op as a statement; eval_block's label
                        // cache is what makes it a jump target.
                        return {};
                    }
                    else if constexpr (std::is_same_v<T, Nil> ||
                                       std::is_same_v<T, Skip>) {
                        return {};   // structural placeholders
                    }
                    else {
                        // An expression appearing in statement position is a
                        // (currently unsupported) call statement; the typed
                        // CallStat branch above handles it once implemented.
                        throw LuaError("unexpected node in statement position",
                                       node.start());
                    }
                },
                node);
        }

        // -------------------------------------------------------------------
        // Expression evaluation (multires-aware)
        // -------------------------------------------------------------------
        ValueVec Evaluator::eval_expr(const AstNode& node, Environment* env)
        {
            // Multires: a Call/MethodCall/Vararg in tail position yields all its
            // values; everything else yields exactly one. Paren ALWAYS truncates
            // to one (§3.4.12) — that's why the AST preserves it.
            if (holds<Call>(node)) {
                return eval_call(get<Call>(node), env, node);
            }
            if (holds<MethodCall>(node)) {
                return eval_method_call(get<MethodCall>(node), env, node);
            }
            if (holds<Vararg>(node)) {
                // '...' refers to the enclosing function's varargs. Block
                // scopes (if/while/for) create child environments that do NOT
                // own varargs, so walk up the parent chain to the nearest
                // has_varargs frame.
                Environment* e = env;
                while (e && !e->has_varargs) e = e->parent;
                return e ? e->varargs : ValueVec{};
            }
            return ValueVec{eval_scalar(node, env)};
        }

        LuaValue Evaluator::eval_scalar(const AstNode& node, Environment* env)
        {
            return visit_ast(
                [&](const auto& x) -> LuaValue {
                    using T = std::remove_cvref_t<decltype(x)>;
                    if constexpr (std::is_same_v<T, Nil>) {
                        return LuaValue::nil();
                    }
                    else if constexpr (std::is_same_v<T, Skip>) {
                        return LuaValue::nil();   // transparent
                    }
                    else if constexpr (std::is_same_v<T, True>) {
                        return LuaValue::boolean(true);
                    }
                    else if constexpr (std::is_same_v<T, False>) {
                        return LuaValue::boolean(false);
                    }
                    else if constexpr (std::is_same_v<T, IntLit>) {
                        return LuaValue::integer(x.value);
                    }
                    else if constexpr (std::is_same_v<T, FltLit>) {
                        return LuaValue::flt(x.value);
                    }
                    else if constexpr (std::is_same_v<T, StrLit>) {
                        return LuaValue::str(m_heap.make_string(x.value.str()));
                    }
                    else if constexpr (std::is_same_v<T, Name>) {
                        return lookup(env, x.name.view());
                    }
                    else if constexpr (std::is_same_v<T, BinOp>) {
                        LuaValue lhs = eval_scalar(*x.lhs, env);
                        // and/or short-circuit: evaluate rhs only if needed.
                        if (x.op == BinOpKind::And) {
                            if (!lhs.truthy()) return lhs;   // falsy -> return it
                            return eval_scalar(*x.rhs, env);
                        }
                        if (x.op == BinOpKind::Or) {
                            if (lhs.truthy()) return lhs;     // truthy -> return it
                            return eval_scalar(*x.rhs, env);
                        }
                        LuaValue rhs = eval_scalar(*x.rhs, env);
                        return rt_binop(x.op, lhs, rhs, x.start);
                    }
                    else if constexpr (std::is_same_v<T, UnOp>) {
                        LuaValue operand = eval_scalar(*x.operand, env);
                        return rt_unop(x.op, operand, x.start);
                    }
                    else if constexpr (std::is_same_v<T, Paren>) {
                        // Parenthesized expression. As a SCALAR it is just its
                        // inner value (the multires-truncation meaning of Paren
                        // only matters in an explist/arglist context).
                        return eval_scalar(*x.exp, env);
                    }
                    else if constexpr (std::is_same_v<T, Call>) {
                        // Update cur_off to the call site for sub-statement line
                        // granularity (debug.getinfo(1).currentline inside a
                        // multi-line statement should reflect the call's line,
                        // not the enclosing statement's start — literals.lua \z).
                        m_frames.back().cur_off = node.start();
                        ValueVec r = eval_call(x, env, node);
                        return r.empty() ? LuaValue::nil() : r.front();
                    }
                    else if constexpr (std::is_same_v<T, MethodCall>) {
                        m_frames.back().cur_off = node.start();
                        ValueVec r = eval_method_call(x, env, node);
                        return r.empty() ? LuaValue::nil() : r.front();
                    }
                    else if constexpr (std::is_same_v<T, FuncDef>) {
                        // function funcbody: a closure capturing the current env.
                        bool va = false;
                        for (const auto& p : x.body.params)
                            if (p.kind == Param::Kind::Vararg) va = true;
                        Closure* clp = make_closure(
                            &x.body, env, env->env_table, va);
                        materialize_upvalues(clp);  // eager (§3.3.7)
                        return LuaValue::closure(clp);
                    }
                    else if constexpr (std::is_same_v<T, Vararg>) {
                        // As a scalar, '...' is its first value (or nil).
                        // Walk up to the nearest vararg-owning frame.
                        Environment* e = env;
                        while (e && !e->has_varargs) e = e->parent;
                        if (!e || e->varargs.empty()) return LuaValue::nil();
                        return e->varargs.front();
                    }
                    else if constexpr (std::is_same_v<T, Index>) {
                        // prefixexp [ exp ]
                        LuaValue obj = eval_scalar(*x.obj, env);
                        LuaValue key = eval_scalar(*x.key, env);
                        NameDesc nd = describe_prefix(*x.obj, env);
                        return index_get(obj, key, node.start(), nd);
                    }
                    else if constexpr (std::is_same_v<T, Field>) {
                        // prefixexp . Name
                        LuaValue obj = eval_scalar(*x.obj, env);
                        NameDesc nd = describe_prefix(*x.obj, env);
                        return index_get(obj, x.name.view(), node.start(), nd);
                    }
                    else if constexpr (std::is_same_v<T, TableCtor>) {
                        // { fieldlist }. Positional fields get keys 1, 2, ...;
                        // named fields use their Name; bracketed use the
                        // computed key. The LAST positional field expands its
                        // multires into consecutive integer keys.
                        Table* t = m_heap.make_table();
                        LuaValue tv = LuaValue::table(t);
                        long long idx = 1;
                        for (std::size_t fi = 0; fi < x.fields.size(); ++fi) {
                            const FieldEntry& f = x.fields[fi];
                            if (f.kind == FieldEntry::Kind::Named) {
                                LuaValue v = eval_scalar(*f.value, env);
                                LuaKey k = str_key(f.name.view());
                                if (!v.is_nil()) t->hash[k] = v;
                            }
                            else if (f.kind == FieldEntry::Kind::Bracketed) {
                                LuaValue k0 = eval_scalar(*f.key, env);
                                LuaValue v  = eval_scalar(*f.value, env);
                                LuaKey k;
                                if (!to_key(k0, k))
                                    throw LuaError("table index is nil/NaN",
                                                   node.start());
                                if (!v.is_nil()) t->hash[k] = v;
                            }
                            else {   // Positional
                                bool is_last = (fi + 1 == x.fields.size());
                                if (is_last) {
                                    // Last positional: expand multires.
                                    ValueVec vs = eval_expr(*f.value, env);
                                    for (LuaValue& v : vs) {
                                        if (!v.is_nil()) {
                                            LuaKey k; k.k = LuaKey::K::Int;
                                            k.i = idx;
                                            t->hash[k] = std::move(v);
                                        }
                                        ++idx;
                                    }
                                }
                                else {
                                    LuaValue v = eval_scalar(*f.value, env);
                                    if (!v.is_nil()) {
                                        LuaKey k; k.k = LuaKey::K::Int;
                                        k.i = idx;
                                        t->hash[k] = v;
                                    }
                                    ++idx;
                                }
                            }
                        }
                        return tv;
                    }
                    else {
                        throw LuaError("unexpected node in expression position",
                                       node.start());
                    }
                },
                node);
        }

        // -------------------------------------------------------------------
        // explist evaluation (multires-aware)
        // -------------------------------------------------------------------
        LuaValue Evaluator::rt_binop(BinOpKind op, const LuaValue& a,
                                     const LuaValue& b, std::size_t off)
        {
            LuaValue lhs = a;
            LuaValue rhs = b;
            using K = BinOpKind;
            switch (op) {
            case K::And: return lhs.truthy() ? rhs : lhs;
            case K::Or:  return lhs.truthy() ? lhs : rhs;
            // --- arithmetic: raw when both numbers, else metamethod ---
            case K::Add: case K::Sub: case K::Mul:
            case K::Div: case K::FloorDiv:
            case K::Mod: case K::Pow: {
                const char* ev =
                    op==K::Add ? "__add" :
                    op==K::Sub ? "__sub" :
                    op==K::Mul ? "__mul" :
                    op==K::Div ? "__div" :
                    op==K::FloorDiv ? "__idiv" :
                    op==K::Mod  ? "__mod" : "__pow";
                if (auto c = coerce_str_number(lhs, ev)) lhs = *c;
                if (auto c = coerce_str_number(rhs, ev)) rhs = *c;
                if (both_numbers(lhs, rhs)) {
                    switch (op) {
                    case K::Add:     return arith_add(lhs, rhs, off);
                    case K::Sub:     return arith_sub(lhs, rhs, off);
                    case K::Mul:     return arith_mul(lhs, rhs, off);
                    case K::Div:     return arith_div(lhs, rhs, off);
                    case K::FloorDiv:return arith_idiv(lhs, rhs, off);
                    case K::Mod:     return arith_mod(lhs, rhs, off);
                    case K::Pow:     return arith_pow(lhs, rhs, off);
                    default: break;
                    }
                }
                LuaValue mm = getmetamethod_bin(lhs, rhs, ev);
                if (!mm.is_nil())
                    return call_metamethod(mm, {lhs, rhs}, off);
                throw LuaError("attempt to perform arithmetic on a " +
                               type_name_meta(lhs.is_number() ? rhs : lhs) +
                               " value", off);
            }
            case K::BAnd: case K::BOr: case K::BXor:
            case K::Shl: case K::Shr: {
                auto to_int = [](const LuaValue& v, long long* out) -> bool {
                    if (v.is_int()) { *out = v.as_int(); return true; }
                    if (v.is_flt()) {
                        double f = v.as_flt();
                        long long i = static_cast<long long>(f);
                        if (static_cast<double>(i) == f) {
                            *out = i;
                            return true;
                        }
                    }
                    return false;
                };
                long long li = 0, ri = 0;
                if (to_int(lhs, &li) && to_int(rhs, &ri)) {
                    LuaValue L = LuaValue::integer(li);
                    LuaValue R = LuaValue::integer(ri);
                    switch (op) {
                    case K::BAnd: return arith_band(L, R, off);
                    case K::BOr:  return arith_bor (L, R, off);
                    case K::BXor: return arith_bxor(L, R, off);
                    case K::Shl:  return arith_shl (L, R, off);
                    case K::Shr:  return arith_shr (L, R, off);
                    default: break;
                    }
                }
                const char* ev =
                    op==K::BAnd ? "__band" :
                    op==K::BOr  ? "__bor"  :
                    op==K::BXor ? "__bxor" :
                    op==K::Shl  ? "__shl"  : "__shr";
                LuaValue mm = getmetamethod_bin(lhs, rhs, ev);
                if (!mm.is_nil())
                    return call_metamethod(mm, {lhs, rhs}, off);
                throw LuaError("attempt to perform bitwise operation on a " +
                               type_name_meta(lhs.is_number() ? rhs : lhs) +
                               " value", off);
            }
            case K::Concat: {
                if (concat_ok(lhs) && concat_ok(rhs)) {
                    std::string s = concat_part(lhs) + concat_part(rhs);
                    return LuaValue::str(m_heap.make_string(std::move(s)));
                }
                LuaValue mm = getmetamethod_bin(lhs, rhs, "__concat");
                if (!mm.is_nil())
                    return call_metamethod(mm, {lhs, rhs}, off);
                const LuaValue& bad = !concat_ok(lhs) ? lhs : rhs;
                throw LuaError(std::string("attempt to concatenate a ") +
                               type_name_meta(bad) + " value", off);
            }
            case K::Eq: return LuaValue::boolean(eq_meta(lhs, rhs, off));
            case K::Ne: return LuaValue::boolean(!eq_meta(lhs, rhs, off));
            case K::Lt: return LuaValue::boolean(lt_meta(lhs, rhs, off));
            case K::Le: return LuaValue::boolean(le_meta(lhs, rhs, off));
            case K::Gt: return LuaValue::boolean(lt_meta(rhs, lhs, off));
            case K::Ge: return LuaValue::boolean(le_meta(rhs, lhs, off));
            }
            throw LuaError("unknown binary operator", off);
        }

        LuaValue Evaluator::rt_unop(UnOpKind op, const LuaValue& operand_in,
                                    std::size_t off)
        {
            LuaValue operand = operand_in;
            using U = UnOpKind;
            switch (op) {
            case U::Neg: {
                if (auto c = coerce_str_number(operand, "__unm")) operand = *c;
                if (operand.is_number()) return arith_unm(operand, off);
                LuaValue mm = getmetamethod(operand, "__unm");
                if (!mm.is_nil())
                    return call_metamethod(mm, {operand, operand}, off);
                throw LuaError("attempt to perform arithmetic on a " +
                               type_name_meta(operand) + " value", off);
            }
            case U::BNot: {
                if (operand.is_int()) return arith_bnot(operand, off);
                LuaValue mm = getmetamethod(operand, "__bnot");
                if (!mm.is_nil())
                    return call_metamethod(mm, {operand, operand}, off);
                throw LuaError("attempt to perform bitwise operation on a " +
                               type_name_meta(operand) + " value", off);
            }
            case U::Len: {
                if (operand.is_str()) return arith_len(operand, off);
                LuaValue mm = getmetamethod(operand, "__len");
                if (!mm.is_nil()) return call_metamethod(mm, {operand}, off);
                if (operand.is_table()) return arith_len(operand, off);
                throw LuaError("attempt to get length of a " +
                               type_name_meta(operand) + " value", off);
            }
            case U::Not: return arith_not(operand);
            }
            throw LuaError("unknown unary operator", off);
        }

        LuaValue Evaluator::rt_index_get(const LuaValue& obj,
                                         const LuaValue& key, std::size_t off)
        {
            return index_get(obj, key, off);
        }

        void Evaluator::rt_index_set(const LuaValue& obj, const LuaValue& key,
                                     LuaValue v, std::size_t off)
        {
            index_set(obj, key, std::move(v), off);
        }

        LuaValue Evaluator::rt_index_get(const LuaValue& obj,
                                         const LuaValue& key, std::size_t off,
                                         const NameDesc& nd)
        {
            return index_get(obj, key, off, nd);
        }

        void Evaluator::rt_index_set(const LuaValue& obj, const LuaValue& key,
                                     LuaValue v, std::size_t off,
                                     const NameDesc& nd)
        {
            index_set(obj, key, std::move(v), off, nd);
        }

        ValueVec Evaluator::eval_explist(const std::vector<Box>& exprs,
                                         Environment* env)
        {
            ValueVec out;
            if (exprs.empty()) return out;
            // All but the last contribute exactly one value (scalar).
            for (std::size_t i = 0; i + 1 < exprs.size(); ++i) {
                if (!exprs[i]) continue;
                out.push_back(eval_scalar(*exprs[i], env));
            }
            // The LAST element expands via multires (call/method/vararg) or
            // contributes one scalar otherwise.
            if (exprs.back())
                for (LuaValue& v : eval_expr(*exprs.back(), env))
                    out.push_back(std::move(v));
            return out;
        }

        // -------------------------------------------------------------------
        // Target assignment (Name / Index / Field)
        // -------------------------------------------------------------------
        void Evaluator::assign_target(const AstNode& target, Environment* env,
                                      LuaValue v, std::size_t off)
        {
            if (holds<Name>(target)) {
                assign(env, get<Name>(target).name.view(), v, off);
                return;
            }
            if (holds<Index>(target)) {
                // t[k] = v: evaluate t and k first, then store.
                const Index& idx = get<Index>(target);
                LuaValue obj = eval_scalar(*idx.obj, env);
                LuaValue key = eval_scalar(*idx.key, env);
                index_set(obj, key, v, off, describe_prefix(*idx.obj, env));
                return;
            }
            if (holds<Field>(target)) {
                // t.k = v
                const Field& fld = get<Field>(target);
                LuaValue obj = eval_scalar(*fld.obj, env);
                index_set(obj,
                          LuaValue::str(m_heap.make_string(fld.name.str())),
                          v, off, describe_prefix(*fld.obj, env));
                return;
            }
            throw LuaError("attempt to assign to a non-variable", off);
        }

        // -------------------------------------------------------------------
        // Calling functions (closures + builtins)
        // -------------------------------------------------------------------
        ValueVec Evaluator::call_value(const LuaValue& f, ValueVec args,
                                       std::size_t off)
        {
            return call_value(f, std::move(args), off, /*tail=*/false);
        }

        ValueVec Evaluator::call_value(const LuaValue& f, ValueVec args,
                                       std::size_t off, const NameDesc& nd)
        {
            // Named-tier form: set the active NameDesc so the
            // "attempt to call" throw site can name the variable. Scoped via
            // RAII so exceptions cannot leave m_call_nd dangling; nested calls
            // inside the callee do not inherit the outer name (cleared in
            // the 4-arg call_value below).
            NameDescScope nd_scope{*this, nd};
            return call_value(f, std::move(args), off, /*tail=*/false);
        }

        ValueVec Evaluator::call_value(const LuaValue& f, ValueVec args,
                                       std::size_t off, bool tail)
        {
            // Pin the callee as a temporary GC root: the call may allocate
            // (closure frame env, varargs, string results) and thus may trigger
            // gc_step, and `f` is held only in this C++ local. Without this,
            // an unreachable-from-Lua callee (e.g. a comparator held only by
            // table.sort, or a function held only by pcall's arg) could be
            // freed mid-call.
            RootGuard f_pin{*this, f};
            if (!f.is_callable()) {
                // __call chain: follow __call links iteratively (each link may
                // itself be a table with __call, up to MAXTAGLOOP bound).
                LuaValue cur = f;
                RootGuard cur_pin{*this, cur};
                ValueVec cur_args = std::move(args);
                for (int hops = 0; hops < 200; ++hops) {
                    LuaValue mm = getmetamethod(cur, "__call");
                    RootGuard mm_pin{*this, mm};
                    if (mm.is_nil()) {
                        if (hops == 0 && m_call_nd && m_call_nd->is_some())
                            throw LuaError("attempt to call " +
                                           index_err_msg(cur, *m_call_nd), off);
                        throw LuaError("attempt to call a " +
                                       type_name_meta(cur) + " value", off);
                    }
                    cur_args.insert(cur_args.begin(), cur);
                    if (mm.is_callable())
                        return call_value(mm, std::move(cur_args), off, tail);
                    cur = mm;
                    cur_pin.set(cur);
                }
                throw LuaError("'__call' chain too long; possible loop", off);
            }
            // Do not let an outer call-site NameDesc leak into nested calls
            // made by the callee (e.g. builtins calling callbacks).
            struct ActiveNdClear {
                Evaluator& ev;
                const NameDesc* prev;
                explicit ActiveNdClear(Evaluator& e) noexcept : ev(e), prev(e.m_call_nd)
                { e.m_call_nd = nullptr; }
                ~ActiveNdClear() { ev.m_call_nd = prev; }
            } active_nd_clear(*this);
            if (f.is_builtin()) {
                Builtin* b = f.as_builtin();
                fire_hook(tail ? "tail call" : "call");
                struct BuiltinScope {
                    Evaluator& ev;
                    Builtin* prev;
                    bool block_yield;
                    bool fn_gc_safe;
                    explicit BuiltinScope(Evaluator& e, Builtin* fn) noexcept
                        : ev(e), prev(e.m_current_builtin),
                          block_yield(!fn->yieldable), fn_gc_safe(fn->gc_safe)
                    {
                        ev.m_current_builtin = fn;
                        if (!fn_gc_safe) ++ev.m_c_builtin_depth;
                        if (block_yield) ++ev.m_yield_block_depth;
                    }
                    ~BuiltinScope()
                    {
                        if (block_yield) --ev.m_yield_block_depth;
                        if (!fn_gc_safe) --ev.m_c_builtin_depth;
                        ev.m_current_builtin = prev;
                    }
                } bscope(*this, b);
                ValueVec r = b->fn(*this, std::move(args));
                // Tail calls to C functions still produce a return event (only
                // the caller's return is suppressed; the C call's own return
                // fires normally).
                fire_hook("return");
                return r;
            }
            if (f.as_closure()->proto)
                return call_bytecode(f, std::move(args), off, tail);

            // Closure call. Depth guard prevents C-stack overflow on runaway
            // recursion (keeps ASan from segfaulting).
            CCallScope ccscope(*this);
            if (++m_depth > 200) {
                --m_depth;
                if (m_error_handler_depth > 0) {
                    LuaError e("error in error handling", 0);
                    e.err_err(true);
                    throw e;
                }
                throw LuaError("C stack overflow", off);
            }
            Closure* clo = f.as_closure();
            const FuncBody& fb = *clo->body;
            // New frame env, child of the closure's CAPTURED env (lexical scope).
            Environment* frame = m_heap.make_env(clo->env);
            // The frame inherits the closure's captured _ENV (the globals table
            // at closure-creation time), NOT clo->env->env_table (which may have
            // been rebound since).
            frame->env_table = clo->env_table;
            // Bind params: extras truncated, missing -> nil. A trailing '...'
            // collects the leftover arguments.
            std::size_t nparams = 0;
            for (std::size_t i = 0; i < fb.params.size(); ++i) {
                if (fb.params[i].kind == Param::Kind::Vararg) {
                    // Mark this env as a vararg-owning frame (even if 0 extras).
                    frame->has_varargs = true;
                    // Collect leftovers into the frame's varargs.
                    for (std::size_t j = i; j < args.size(); ++j)
                        frame->varargs.push_back(args[j]);
                    break;
                }
                std::string pname = fb.params[i].name.str();
                frame->vars[pname] = i < args.size() ? args[i] : LuaValue::nil();
                // Params come first in declaration order (debug.getlocal).
                frame->var_order.push_back(pname);
                ++nparams;
            }
            (void)nparams;
            EnvGuard frame_guard{*this, frame};
            // Push a debug frame for getinfo/traceback. name/namewhat are
            // derived at the call site (eval_call); here we set the basics.
            // When invoked as a hook callback, mark the frame namewhat="hook"
            // so debug.getinfo(1) inside the hook reports the hook context.
            FrameInfo df{};
            df.chunk = clo->chunk;
            df.func = f;
            df.env = frame;
            df.call_off = off;
            if (df.chunk) {
                df.source = df.chunk->name.empty() ? m_source : df.chunk->name;
                df.source_text = &df.chunk->document.text_store().source;
            } else {
                df.source = m_source;
                df.source_text = &m_source_text;
            }
            if (m_hook_active) df.namewhat = "hook";
            df.owner_thread = m_running;
            const std::uint64_t frame_info_id = alloc_frame_info_id();
            df.info_id = frame_info_id;
            m_frames.push_back(std::move(df));
            // Removes this exact frame (and the m_depth unit) even when the body,
            // a nested coroutine switch, or a hook throws.
            FrameGuard frame_pop{*this, /*with_depth=*/true, frame_info_id};
            // Fire the call hook (or "tail call"). This happens after the frame
            // is pushed so getinfo(2) inside the hook resolves to the callee.
            // Reset the per-line tracker so the first line fires a line hook.
            if (m_hook_depth == 0) m_hook.last_line = -1;
            fire_hook(tail ? "tail call" : "call");
            Control c = eval_block_pinned(get<Block>(*fb.body), frame);
            bool suppress = false;
            if (const FrameInfo* fpi = find_frame_info_id(frame_info_id))
                suppress = fpi->suppress_return;
            frame_pop.pop();
            if (!suppress)
                fire_hook("return");
            if (c.flow == Flow::Return)
                return std::move(c.vals);
            if (c.flow == Flow::Goto)
                throw LuaError("no visible label '" + c.label +
                               "' for <goto>", c.off);
            return {};   // fell off the end -> no values
        }

        // Evaluate a Call node: func expr + arg exprs -> result values.
        ValueVec Evaluator::eval_call(const Call& c, Environment* env,
                                      const AstNode& node)
        {
            LuaValue f = eval_scalar(*c.func, env);
            ValueVec args = eval_explist(c.args, env);
            NameDesc nd = describe_prefix(*c.func, env);
            return call_value(f, std::move(args), c.start, nd);
        }

        ValueVec Evaluator::eval_method_call(const MethodCall& mc,
                                             Environment* env,
                                             const AstNode& node, bool tail)
        {
            std::size_t off = node.start();
            LuaValue self = eval_scalar(*mc.obj, env);
            NameDesc nd = describe_prefix(node, env);
            LuaValue func = index_get(self, mc.method.view(), off, nd);
            ValueVec args;
            args.push_back(self);
            for (LuaValue& a : eval_explist(mc.args, env))
                args.push_back(std::move(a));
            NameDescScope nd_scope{*this, nd};
            return call_value(func, std::move(args), off, tail);
        }

        // -------------------------------------------------------------------
        // Metatable support
        // -------------------------------------------------------------------
        std::string Evaluator::type_name_meta(const LuaValue& v)
        {
            // Only tables/userdata can carry a __name metamethod.
            if (v.is_table() || v.is_userdata()) {
                Table* mt = metatable_of(v);
                if (mt) {
                    LuaKey k = str_key("__name");
                    auto it = mt->hash.find(k);
                    if (it != mt->hash.end() && it->second.is_str())
                        return it->second.as_str()->data;
                }
            }
            return type_name(v);
        }

        // Comparison error message: reference Lua collapses identical
        // type names to "two <type> values" and uses __name-aware names.
        //   {} < 1  → "attempt to compare two table values"
        //   {} < {} → "attempt to compare two table values"
        //   1 < "a" → "attempt to compare a number with a string"
        std::string Evaluator::compare_error(const LuaValue& a, const LuaValue& b)
        {
            std::string ta = type_name_meta(a);
            std::string tb = type_name_meta(b);
            if (ta == tb)
                return "attempt to compare two " + ta + " values";
            return "attempt to compare a " + ta + " with a " + tb;
        }

        // Compute line number from an offset against a given source text.
        static std::size_t line_of(std::size_t off, const std::string* src)
        {
            if (!src || src->empty()) return 0;
            std::size_t line = 1;
            for (std::size_t i = 0; i < off && i < src->size(); ++i)
                if ((*src)[i] == '\n') ++line;
            return line;
        }

        std::string Evaluator::format_runtime_error(const LuaError& e) const
        {
            if (e.err_err()) return e.what();
            if (e.has_position()) return e.position();
            // error()-generated errors are already prefixed (b_error does it).
            if (e.from_error()) return e.what();
            // No frames → can't resolve source. Return bare message.
            if (m_frames.empty()) return e.what();
            const auto& fr = m_frames.back();
            std::string srcname = fr.source.empty() ? "?" : fr.source;
            if (fr.proto) {
                if (fr.cur_line == 0) return e.what();
                return srcname + ":" + std::to_string(fr.cur_line) + ": " + e.what();
            }
            const std::string* src =
                (fr.source_text && !fr.source_text->empty())
                    ? fr.source_text : &m_source_text;
            std::size_t line = line_of(e.offset(), src);
            if (line == 0) return e.what();
            return srcname + ":" + std::to_string(line) + ": " + e.what();
        }

        // Classify a prefixexp base node for error messages.
        Evaluator::NameDesc Evaluator::describe_prefix(const AstNode& node,
                                                       Environment* env)
        {
            NameDesc nd;
            if (holds<Name>(node)) {
                const auto& nm = get<Name>(node);
                // Walk the scope chain: local vars, then upvalue cells, else
                // global. This mirrors lookup()'s tier logic.
                for (Environment* e = env; e; e = e->parent) {
                    if (e->vars.count(nm.name.str())) {
                        nd.kind = NameKind::Local;
                        nd.name = nm.name;
                        return nd;
                    }
                }
                // Check upvalue: if the current closure captures this name.
                if (!m_frames.empty()) {
                    const LuaValue& fv = m_frames.back().func;
                    if (fv.is_closure()) {
                        Closure* clo = fv.as_closure();
                        const UpvalueInfo* ui = upvalue_info(clo);
                        if (ui) {
                            for (const auto& un : ui->names) {
                                if (un == nm.name) {
                                    nd.kind = NameKind::Upvalue;
                                    nd.name = nm.name;
                                    return nd;
                                }
                            }
                        }
                    }
                }
                nd.kind = NameKind::Global;
                nd.name = nm.name;
                return nd;
            }
            if (holds<Field>(node)) {
                const auto& fl = get<Field>(node);
                nd.kind = NameKind::Field;
                nd.name = fl.name;
                return nd;
            }
            if (holds<MethodCall>(node)) {
                const auto& mc = get<MethodCall>(node);
                nd.kind = NameKind::Method;
                nd.name = mc.method;
                return nd;
            }
            return nd;  // None (parenthesized, literals, computed index)
        }

        // Build the named-tier prefix: "global 'x' (a nil value)" or the
        // degraded "a nil value" when nd is None.
        std::string Evaluator::index_err_msg(const LuaValue& obj,
                                             const NameDesc& nd)
        {
            std::string tname = type_name_meta(obj);
            std::string suffix = std::string("a ") + tname + " value";
            switch (nd.kind) {
            case NameKind::Global:
                return "global '" + nd.name + "' (" + suffix + ")";
            case NameKind::Local:
                return "local '" + nd.name + "' (" + suffix + ")";
            case NameKind::Upvalue:
                return "upvalue '" + nd.name + "' (" + suffix + ")";
            case NameKind::Field:
                return "field '" + nd.name + "' (" + suffix + ")";
            case NameKind::Method:
                return "method '" + nd.name + "' (" + suffix + ")";
            default:
                return suffix;
            }
        }

        Table* Evaluator::metatable_of(const LuaValue& v) noexcept
        {
            if (v.is_table())    return v.as_table()->metatable;
            if (v.is_closure())  return v.as_closure()->metatable;
            if (v.is_str())      return m_string_mt;
            if (v.is_userdata()) return v.as_userdata()->metatable;
            return nullptr;
        }

        LuaValue Evaluator::getmetamethod(const LuaValue& v, std::string_view ev)
        {
            Table* mt = metatable_of(v);
            if (!mt) return LuaValue::nil();
            // Build a temporary string-key LuaKey (no GC allocation). All
            // metamethod names are short, so SSO keeps this on the stack.
            LuaKey k = str_key(ev);
            auto it = mt->hash.find(k);
            return it == mt->hash.end() ? LuaValue::nil() : it->second;
        }

        LuaValue Evaluator::getmetamethod_bin(const LuaValue& a, const LuaValue& b,
                                              std::string_view ev)
        {
            // Lua's rule: the left operand's metamethod takes precedence; the
            // right's is consulted only if the left has none for this event.
            LuaValue mm = getmetamethod(a, ev);
            if (!mm.is_nil()) return mm;
            return getmetamethod(b, ev);
        }

        LuaValue Evaluator::call_metamethod(const LuaValue& mm, ValueVec args,
                                            std::size_t off)
        {
            ValueVec r = call_value(mm, std::move(args), off);
            return r.empty() ? LuaValue::nil() : r.front();
        }

        LuaValue Evaluator::stringify(const LuaValue& v, std::size_t off)
        {
            // __tostring metamethod: must return a string (Lua raises otherwise).
            LuaValue mm = getmetamethod(v, "__tostring");
            if (!mm.is_nil()) {
                LuaValue r = call_metamethod(mm, {v}, off);
                if (!r.is_str())
                    throw LuaError("'__tostring' must return a string", off);
                return r;
            }
            return LuaValue::str(m_heap.make_string(value_to_string(v)));
        }

        // Equality: raw equality covers numbers (cross-subtype), strings, nil,
        // bool, and identical objects. __eq fires only for distinct tables or
        // distinct closures that are not raw-equal (Lua §3.4.4).
        bool Evaluator::eq_meta(const LuaValue& a, const LuaValue& b,
                                std::size_t off)
        {
            if (raw_equal(a, b)) return true;
            const bool obj_pair =
                (a.is_table() && b.is_table()) ||
                (a.is_closure() && b.is_closure());
            if (!obj_pair) return false;
            LuaValue mm = getmetamethod_bin(a, b, "__eq");
            if (mm.is_nil()) return false;
            return call_metamethod(mm, {a, b}, off).truthy();
        }

        bool Evaluator::lt_meta(const LuaValue& a, const LuaValue& b,
                                std::size_t off)
        {
            // §3.4.3 ordering:
            //  - two strings compare by byte value (NO coercion);
            //  - a number and a numeric string coerce the string (unless the
            //    string has a __lt metamethod, which then wins);
            //  - two numbers use the int/float-exact num_lt.
            LuaValue aa = a, bb = b;
            if (aa.is_number() && bb.is_str())
                bb = coerce_str_number(bb, "__lt").value_or(bb);
            else if (bb.is_number() && aa.is_str())
                aa = coerce_str_number(aa, "__lt").value_or(aa);
            if (aa.is_number() && bb.is_number())
                return num_lt(aa, bb, off);   // handles NaN (→ false)
            if (aa.is_str() && bb.is_str())
                return raw_cmp(aa, bb, off) < 0;
            LuaValue mm = getmetamethod_bin(a, b, "__lt");
            if (!mm.is_nil())
                return call_metamethod(mm, {a, b}, off).truthy();
            throw LuaError(compare_error(a, b), off);
        }

        bool Evaluator::le_meta(const LuaValue& a, const LuaValue& b,
                                std::size_t off)
        {
            // §3.4.3 ordering (see lt_meta): two strings compare by byte value;
            // a number and a numeric string coerce the string.
            LuaValue aa = a, bb = b;
            if (aa.is_number() && bb.is_str())
                bb = coerce_str_number(bb, "__le").value_or(bb);
            else if (bb.is_number() && aa.is_str())
                aa = coerce_str_number(aa, "__le").value_or(aa);
            if (aa.is_number() && bb.is_number())
                return num_le(aa, bb, off);   // handles NaN (→ false)
            if (aa.is_str() && bb.is_str())
                return raw_cmp(aa, bb, off) <= 0;
            // __le; Lua falls back to `not (b < a)` via __lt when __le is absent.
            LuaValue mm = getmetamethod_bin(a, b, "__le");
            if (!mm.is_nil())
                return call_metamethod(mm, {a, b}, off).truthy();
            LuaValue mmlt = getmetamethod_bin(a, b, "__lt");
            if (!mmlt.is_nil())
                return !call_metamethod(mmlt, {b, a}, off).truthy();
            throw LuaError(compare_error(a, b), off);
        }

        std::optional<LuaValue>
        Evaluator::coerce_str_number(const LuaValue& v,
                                     std::string_view ev) noexcept
        {
            if (!v.is_str()) return std::nullopt;
            // A string metatable metamethod for this event suppresses coercion
            // (bwcoercion.lua relies on this: smt.__add routes "2"+x to the
            // metamethod instead of tonumber-ing the string).
            if (!getmetamethod(v, ev).is_nil()) return std::nullopt;
            return builtins::parse_str_to_number(v.as_str()->data);
        }

        // Indexing reads. Tables use LuaKey lookup; a read miss consults
        // __index. A Field access `t.k` is `t["k"]`.
        LuaValue Evaluator::index_get(const LuaValue& obj, const LuaValue& key,
                                      std::size_t off)
        {
            // Non-table obj: only a __index metamethod can make this succeed
            // (strings would use the string metatable in M3; for now they have
            // none, so indexing them raises).
            if (!obj.is_table()) {
                LuaValue ev = getmetamethod(obj, "__index");
                if (ev.is_nil())
                    throw LuaError("attempt to index a " +
                                   type_name_meta(obj) + " value", off);
                if (ev.is_table()) return index_get(ev, key, off);
                return call_metamethod(ev, {obj, key}, off);
            }
            // obj is a table: walk the __index chain iteratively so a cyclic
            // prototype chain can't overflow the C stack. Each step: try the
            // raw slot (a non-nil value wins); on a miss, follow __index.
            LuaValue cur = obj;
            for (int depth = 0; depth < 100; ++depth) {
                if (!cur.is_table()) break;   // defensive; __index table checked
                Table* t = cur.as_table();
                LuaKey k;
                if (to_key(key, k)) {
                    auto it = t->hash.find(k);
                    if (it != t->hash.end() && !it->second.is_nil())
                        return it->second;
                }
                // Miss: consult cur's __index.
                LuaValue ev = getmetamethod(cur, "__index");
                if (ev.is_nil()) return LuaValue::nil();
                if (ev.is_table()) { cur = ev; continue; }   // walk into table
                return call_metamethod(ev, {cur, key}, off);  // function(cur, key)
            }
            throw LuaError("'__index' chain too long; possible loop", off);
        }

        LuaValue Evaluator::index_get(const LuaValue& obj, std::string_view key,
                                      std::size_t off)
        {
            return index_get(obj,
                             LuaValue::str(m_heap.make_string(std::string{key})),
                             off);
        }

        // Named-tier index_get. Produces "attempt to index
        // global/local/upvalue/field/method 'x' (a <type> value)" when nd is
        // set, else the degraded form. Delegates to the base index_get for all
        // the metatable-chain logic.
        LuaValue Evaluator::index_get(const LuaValue& obj, const LuaValue& key,
                                      std::size_t off, const NameDesc& nd)
        {
            if (!obj.is_table()) {
                LuaValue ev = getmetamethod(obj, "__index");
                if (ev.is_nil())
                    throw LuaError("attempt to index " +
                                   index_err_msg(obj, nd), off);
                if (ev.is_table()) return index_get(ev, key, off);
                return call_metamethod(ev, {obj, key}, off);
            }
            return index_get(obj, key, off);
        }

        LuaValue Evaluator::index_get(const LuaValue& obj, std::string_view key,
                                      std::size_t off, const NameDesc& nd)
        {
            return index_get(obj,
                             LuaValue::str(m_heap.make_string(std::string{key})),
                             off, nd);
        }

        // Table store. A non-nil raw slot always wins (overwrite); a miss on a
        // nil-valued/absent slot consults __newindex. nil/NaN keys: nil is a
        // silent no-op, NaN errors. Iterative over the __newindex-table chain
        // to bound against cyclic metatables.
        void Evaluator::index_set(const LuaValue& obj, const LuaValue& key,
                                  LuaValue v, std::size_t off)
        {
            if (!obj.is_table()) {
                LuaValue ev = getmetamethod(obj, "__newindex");
                if (ev.is_nil())
                    throw LuaError("attempt to index a " +
                                   type_name_meta(obj) + " value", off);
                if (ev.is_table()) { index_set(ev, key, v, off); return; }
                call_metamethod(ev, {obj, key, v}, off);
                return;
            }
            LuaValue cur = obj;
            for (int depth = 0; depth < 100; ++depth) {
                if (!cur.is_table()) break;   // defensive
                Table* t = cur.as_table();
                LuaKey k;
                if (!to_key(key, k)) {
                    // nil key: silent no-op; NaN: error.
                    if (key.is_nil()) return;
                    throw LuaError("table index is NaN", off);
                }
                auto it = t->hash.find(k);
                if (it != t->hash.end() && !it->second.is_nil()) {
                    // Existing non-nil raw slot: raw write wins (Lua §2.4).
                    if (v.is_nil()) {
                        t->last_removed = k;
                        t->hash.erase(it);
                    } else {
                        t->last_removed.reset();
                        it->second = v;
                    }
                    return;
                }
                // Slot absent/nil: consult __newindex before inserting.
                LuaValue ev = getmetamethod(cur, "__newindex");
                if (ev.is_nil()) {
                    if (!v.is_nil()) {
                        t->last_removed.reset();
                        t->hash[k] = v;   // raw insert
                    }
                    return;
                }
                if (ev.is_table()) { cur = ev; continue; }   // walk into table
                call_metamethod(ev, {cur, key, v}, off);      // function(cur, key, v)
                return;
            }
            throw LuaError("'__newindex' chain too long; possible loop", off);
        }

        void Evaluator::index_set(const LuaValue& obj, std::string_view key,
                                   LuaValue v, std::size_t off)
        {
            index_set(obj, LuaValue::str(m_heap.make_string(std::string{key})),
                      v, off);
        }

        // Named-tier index_set (write side).
        void Evaluator::index_set(const LuaValue& obj, const LuaValue& key,
                                  LuaValue v, std::size_t off, const NameDesc& nd)
        {
            if (!obj.is_table()) {
                LuaValue ev = getmetamethod(obj, "__newindex");
                if (ev.is_nil())
                    throw LuaError("attempt to index " +
                                   index_err_msg(obj, nd), off);
                if (ev.is_table()) { index_set(ev, key, v, off); return; }
                call_metamethod(ev, {obj, key, v}, off);
                return;
            }
            index_set(obj, key, v, off);
        }

        void Evaluator::index_set(const LuaValue& obj, std::string_view key,
                                   LuaValue v, std::size_t off, const NameDesc& nd)
        {
            index_set(obj, LuaValue::str(m_heap.make_string(std::string{key})),
                      v, off, nd);
        }

        // -------------------------------------------------------------------
        // Name lookup + assignment
        // -------------------------------------------------------------------
        LuaValue Evaluator::lookup(Environment* env, std::string_view name)
        {
            std::string key{name};
            // If this name is an upvalue of the currently-executing
            // closure, read through the captured cell (open OR closed) instead
            // of the live vars chain. The cell was materialized at closure
            // BIRTH, when the Environment's vars reflected only locals declared
            // so far — so a closure created before a shadowing `local x`
            // captures the OUTER x (Lua §3.3.7). Reading the live chain would
            // see the later shadowing local and return the wrong value. This
            // is checked BEFORE the chain walk so the cell (the captured
            // truth) wins over any same-named local in an intermediate scope.
            if (!m_frames.empty()) {
                const LuaValue& f = m_frames.back().func;
                if (f.is_closure()) {
                    Closure* clo = f.as_closure();
                    const UpvalueInfo* ui = upvalue_info(clo);
                    if (ui) {
                        for (std::size_t i = 0; i < ui->names.size(); ++i) {
                            if (ui->names[i] != key) continue;
                            bool has_env = !ui || ui->references_global;
                            std::size_t cell_idx = (has_env ? 1 : 0) + i;
                            if (cell_idx < clo->upvalues.size()) {
                                UpValCell* uv = clo->upvalues[cell_idx];
                                if (uv) {
                                    if (uv->open_env) {
                                        // Open: read the live slot of the
                                        // CAPTURED scope (not the chain).
                                        auto vit = uv->open_env->vars.find(
                                            uv->open_name);
                                        return vit != uv->open_env->vars.end()
                                            ? vit->second : LuaValue::nil();
                                    }
                                    return uv->value;   // closed (e.g. joined)
                                }
                            }
                            break;
                        }
                    }
                }
            }
            // 1. Walk the local chain for an explicit binding.
            for (Environment* e = env; e; e = e->parent) {
                auto it = e->vars.find(key);
                if (it != e->vars.end()) {
                    return it->second;
                }
            }
            // 2. _ENV is a pseudo-name: the implicit upvalue is the scope's
            //    globals table. (A `local _ENV = ...` would be found in step 1.)
            if (name == "_ENV")
                return env->env_table ? LuaValue::table(env->env_table)
                                      : LuaValue::nil();
            // 3. Global access: read via the _ENV table (honors __index).
            LuaValue env_val = env->env_table
                ? LuaValue::table(env->env_table) : LuaValue::nil();
            return index_get(env_val, name, 0);
        }

        void Evaluator::assign(Environment* env, std::string_view name,
                               LuaValue v, std::size_t off)
        {
            // _ENV is special: rebinding it changes the scope's globals table.
            // Lua 5.4 treats _ENV as an upvalue; assigning _ENV = x updates it
            // for the current scope (and the declaring scope if `local _ENV`).
            if (name == "_ENV") {
                for (Environment* e = env; e; e = e->parent) {
                    auto it = e->vars.find("_ENV");
                    if (it != e->vars.end()) {
                        if (e->consts.count("_ENV"))
                            throw LuaError("attempt to assign to const variable "
                                           "'_ENV'", off);
                        it->second = v;
                        e->env_table = v.is_table() ? v.as_table() : nullptr;
                        break;
                    }
                }
                env->env_table = v.is_table() ? v.as_table() : nullptr;
                return;
            }

            // Walk the chain; assign to the existing local, or fall back to
            // the _ENV table (a global write, honoring __newindex).
            // If this name is an upvalue of the current closure, write
            // through the captured cell (open OR closed) so the write lands in
            // the CAPTURED scope, not a later shadowing local in the live chain
            // (mirrors lookup's §3.3.7 cell routing).
            std::string key{name};
            if (!m_frames.empty()) {
                const LuaValue& f = m_frames.back().func;
                if (f.is_closure()) {
                    Closure* clo = f.as_closure();
                    const UpvalueInfo* ui = upvalue_info(clo);
                    if (ui) {
                        for (std::size_t i = 0; i < ui->names.size(); ++i) {
                            if (ui->names[i] != key) continue;
                            bool has_env = !ui || ui->references_global;
                            std::size_t cell_idx = (has_env ? 1 : 0) + i;
                            if (cell_idx < clo->upvalues.size()) {
                                UpValCell* uv = clo->upvalues[cell_idx];
                                if (uv) {
                                    if (uv->open_env) {
                                        // const-check the captured scope too.
                                        if (uv->open_env->consts.count(
                                                uv->open_name))
                                            throw LuaError(
                                                "attempt to assign to const "
                                                "variable '" + key + "'", off);
                                        uv->open_env->vars[uv->open_name] = v;
                                    } else {
                                        uv->value = v;
                                    }
                                    return;
                                }
                            }
                            break;
                        }
                    }
                }
            }
            for (Environment* e = env; e; e = e->parent) {
                auto it = e->vars.find(key);
                if (it != e->vars.end()) {
                    if (e->consts.count(key))
                        throw LuaError("attempt to assign to const variable '" +
                                       key + "'", off);
                    it->second = v;
                    return;
                }
            }
            LuaValue env_val = env->env_table
                ? LuaValue::table(env->env_table) : LuaValue::nil();
            index_set(env_val, name, v, off);
        }

        // Find or create the shared UpValCell for `name` reachable from `env`.
        // Walks the Environment parent chain; the first scope that DECLARES
        // `name` (has it in `vars`) owns the cell. Sibling closures capturing
        // the same name in the same scope get the same cell (via upval_cache),
        // which is what makes debug.upvalueid return equal ids. Returns nullptr
        // for a global (name not declared anywhere — _ENV handles it).
        UpValCell* Evaluator::shared_upval(Environment* env,
                                           const std::string& name)
        {
            for (Environment* e = env; e; e = e->parent) {
                auto it = e->vars.find(name);
                if (it == e->vars.end()) continue;   // not declared here
                // Found the scope that declares `name`. Use its cache.
                auto cit = e->upval_cache.find(name);
                if (cit != e->upval_cache.end()) return cit->second;
                UpValCell* uv = m_heap.make_upval();
                uv->open_env = e;
                uv->open_name = name;
                e->upval_cache[name] = uv;
                return uv;
            }
            return nullptr;   // name not found (global, not an upvalue)
        }

        void Evaluator::materialize_upvalues(Closure* clo)
        {
            if (!clo || clo->proto) return;     // bytecode cells already built
            if (!clo->upvalues.empty()) return;   // idempotent
            const UpvalueInfo* ui = upvalue_info(clo);
            bool has_env = !ui || ui->references_global;
            if (has_env) {
                // _ENV: a closed cell holding the captured globals table.
                UpValCell* uv = m_heap.make_upval();
                uv->value = clo->env_table ? LuaValue::table(clo->env_table)
                                           : LuaValue::nil();
                clo->upvalues.push_back(uv);
            }
            if (ui) {
                for (const std::string& name : ui->names) {
                    UpValCell* uv = shared_upval(clo->env, name);
                    if (!uv) {
                        // Shouldn't happen (analysis says it's free), but be
                        // safe: create a closed nil cell.
                        uv = m_heap.make_upval();
                    }
                    clo->upvalues.push_back(uv);
                }
            }
        }

    } // namespace lua
} // namespace ys
