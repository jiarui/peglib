#include "lua/corolib.h"

#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <ucontext.h>

#include "lua/evaluator.h"
#include "lua/value.h"

namespace ys
{
    namespace lua
    {
        // ucontext-based coroutine fibers. Statics are safe: yueshi is
        // single-threaded and only one coroutine runs at a time.
        static constexpr std::size_t kFiberStackSize = 256 * 1024;

        static Evaluator* g_fiber_ev = nullptr;
        static Thread*    g_fiber_th = nullptr;

        // Allocated on the resumer's stack; fiber_entry + b_yield swap back.
        static ucontext_t* g_resumer_ctx = nullptr;

        static void fiber_entry() noexcept
        {
            Evaluator* ev = g_fiber_ev;
            Thread* th = g_fiber_th;
            try {
                ValueVec results = ev->call_value(
                    th->func, std::move(th->resume_args), 0);
                th->return_vals = std::move(results);
            }
            catch (const LuaError& e) {
                th->error_msg = e.what();
                th->errored = true;
            }
            catch (...) {
                th->error_msg = "unknown error in coroutine";
                th->errored = true;
            }
            th->status = ThreadStatus::Dead;
            setcontext(g_resumer_ctx);  // swap back to resumer; unreachable
        }

        namespace corolib {

        ValueVec b_create(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_callable())
                throw LuaError("bad argument #1 to 'create' (function expected)", 0);
            Thread* th = ev.heap().make_thread();
            th->func = args[0];
            return {LuaValue::thread(th)};
        }

        // ===================================================================
        // coroutine.resume(co, ...) — returns (true, ...) or (false, err).
        // ===================================================================
        ValueVec b_resume(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_thread())
                throw LuaError("bad argument #1 to 'resume' (coroutine expected)", 0);
            Thread* th = args[0].as_thread();
            // The main thread cannot be resumed.
            if (th == ev.m_main_thread)
                return {LuaValue::boolean(false),
                        LuaValue::str(ev.heap().make_string(
                            "cannot resume non-suspended coroutine"))};
            // Status errors return {false, msg} — they must NOT throw, since a
            // throw propagates through fiber_entry's catch and kills the thread.
            if (th->status == ThreadStatus::Running || th->status == ThreadStatus::Normal)
                return {LuaValue::boolean(false),
                        LuaValue::str(ev.heap().make_string(
                            "cannot resume non-suspended coroutine"))};
            if (th->status == ThreadStatus::Dead)
                return {LuaValue::boolean(false),
                        LuaValue::str(ev.heap().make_string(
                            "cannot resume dead coroutine"))};

            th->resume_args.assign(args.begin() + 1, args.end());
            std::size_t saved_depth = ev.depth_ref();
            Thread* prev_running = ev.m_running;
            HookState saved_hook = ev.m_hook;
            bool first_resume = !th->fiber_ctx;

            th->status = ThreadStatus::Running;
            ev.m_running = th;
            ev.m_hook = th->hook;

            ucontext_t resumer_ctx;
            g_resumer_ctx = &resumer_ctx;

            if (first_resume) {
                th->fiber_ctx = std::calloc(1, sizeof(ucontext_t));
                th->fiber_stack = std::malloc(kFiberStackSize);
                th->fiber_stack_size = kFiberStackSize;
                ucontext_t* fiber = static_cast<ucontext_t*>(th->fiber_ctx);
                getcontext(fiber);
                fiber->uc_stack.ss_sp = th->fiber_stack;
                fiber->uc_stack.ss_size = kFiberStackSize;
                fiber->uc_link = &resumer_ctx;   // return to resumer on exit
                makecontext(fiber, fiber_entry, 0);
                g_fiber_ev = &ev;
                g_fiber_th = th;
                swapcontext(&resumer_ctx, fiber);
            } else {
                g_fiber_ev = &ev;
                g_fiber_th = th;
                swapcontext(&resumer_ctx, static_cast<ucontext_t*>(th->fiber_ctx));
            }
            // --- control returns here when the coroutine yields or finishes ---
            ev.depth_ref() = saved_depth;
            ev.m_running = prev_running;
            ev.m_hook = saved_hook;

            if (th->errored) {
                th->errored = false;
                return {LuaValue::boolean(false),
                        LuaValue::str(ev.heap().make_string(th->error_msg))};
            }
            ValueVec r;
            r.push_back(LuaValue::boolean(true));
            if (th->status == ThreadStatus::Dead)
                for (auto& v : th->return_vals) r.push_back(std::move(v));
            else
                for (auto& v : th->yield_args) r.push_back(std::move(v));
            return r;
        }

        ValueVec b_yield(Evaluator& ev, ValueVec args)
        {
            if (!ev.m_running)
                throw LuaError("attempt to yield from outside a coroutine", 0);
            Thread* th = ev.m_running;
            th->yield_args = std::move(args);
            th->status = ThreadStatus::Suspended;
            th->hook = ev.m_hook;
            swapcontext(static_cast<ucontext_t*>(th->fiber_ctx), g_resumer_ctx);
            // Control returns here when resumed; th->resume_args was filled by
            // the resuming b_resume call.
            ValueVec r;
            for (auto& v : th->resume_args) r.push_back(std::move(v));
            return r;
        }

        ValueVec b_status(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_thread())
                throw LuaError("bad argument #1 to 'status' (coroutine expected)", 0);
            Thread* th = args[0].as_thread();
            const char* s = "suspended";
            if (th->status == ThreadStatus::Dead) s = "dead";
            else if (th == ev.m_main_thread && ev.m_running == nullptr) s = "running";
            else if (th == ev.m_running) s = "running";
            else if (ev.m_running && th->status == ThreadStatus::Running) s = "normal";
            return {LuaValue::str(ev.heap().make_string(s))};
        }

        ValueVec b_running(Evaluator& ev, ValueVec)
        {
            if (ev.m_running)
                return {LuaValue::thread(ev.m_running), LuaValue::boolean(false)};
            return {LuaValue::thread(ev.m_main_thread), LuaValue::boolean(true)};
        }

        // isyieldable(): true iff inside a coroutine (m_running != nullptr).
        // isyieldable(co): true if co is suspended/normal (not dead/main).
        ValueVec b_isyieldable(Evaluator& ev, ValueVec args)
        {
            if (!args.empty() && args[0].is_thread()) {
                Thread* th = args[0].as_thread();
                if (th == ev.m_main_thread) return {LuaValue::boolean(false)};
                return {LuaValue::boolean(th->status != ThreadStatus::Dead)};
            }
            return {LuaValue::boolean(ev.m_running != nullptr)};
        }

        // coroutine.wrap(f): returns a Builtin that resumes the coroutine on
        // call. Errors propagate (raise) instead of returning false.
        static std::unordered_map<Builtin*, Thread*> g_wrap_threads;

        ValueVec b_wrap_call(Evaluator& ev, ValueVec args)
        {
            // Look up this wrap builtin's thread via m_current_builtin.
            Thread* th = nullptr;
            if (ev.m_current_builtin) {
                auto it = g_wrap_threads.find(ev.m_current_builtin);
                if (it != g_wrap_threads.end()) th = it->second;
            }
            if (!th)
                throw LuaError("coroutine.wrap: internal error (thread not found)", 0);
            if (th->status == ThreadStatus::Dead)
                throw LuaError("cannot resume dead coroutine", 0);
            th->resume_args = std::move(args);
            std::size_t saved_depth = ev.depth_ref();
            Thread* prev_running = ev.m_running;
            HookState saved_hook = ev.m_hook;
            bool first_resume = !th->fiber_ctx;
            th->status = ThreadStatus::Running;
            ev.m_running = th;
            ev.m_hook = th->hook;
            ucontext_t resumer_ctx;
            g_resumer_ctx = &resumer_ctx;
            if (first_resume) {
                th->fiber_ctx = std::calloc(1, sizeof(ucontext_t));
                th->fiber_stack = std::malloc(kFiberStackSize);
                th->fiber_stack_size = kFiberStackSize;
                ucontext_t* fiber = static_cast<ucontext_t*>(th->fiber_ctx);
                getcontext(fiber);
                fiber->uc_stack.ss_sp = th->fiber_stack;
                fiber->uc_stack.ss_size = kFiberStackSize;
                fiber->uc_link = &resumer_ctx;
                makecontext(fiber, fiber_entry, 0);
                g_fiber_ev = &ev;
                g_fiber_th = th;
                swapcontext(&resumer_ctx, fiber);
            } else {
                g_fiber_ev = &ev;
                g_fiber_th = th;
                swapcontext(&resumer_ctx, static_cast<ucontext_t*>(th->fiber_ctx));
            }
            ev.depth_ref() = saved_depth;
            ev.m_running = prev_running;
            ev.m_hook = saved_hook;
            if (th->errored) {
                th->errored = false;
                throw LuaError(th->error_msg, 0);
            }
            if (th->status == ThreadStatus::Dead)
                return std::move(th->return_vals);
            return std::move(th->yield_args);
        }

        ValueVec b_wrap(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_callable())
                throw LuaError("bad argument #1 to 'wrap' (function expected)", 0);
            Thread* th = ev.heap().make_thread();
            th->func = args[0];
            Builtin* fn = ev.heap().make_builtin("coroutine.wrap", b_wrap_call);
            g_wrap_threads[fn] = th;
            return {LuaValue::builtin(fn)};
        }

        } // namespace corolib

        void install_coroutine_lib(Evaluator& ev)
        {
            Table& G = ev.globals();
            Table* co = ev.heap().make_table();
            auto put = [&ev, co](const char* name, BuiltinFn fn) {
                ev.heap().register_builtin(co, name, fn);
            };
            put("create",      corolib::b_create);
            put("resume",      corolib::b_resume);
            put("yield",       corolib::b_yield);
            put("status",      corolib::b_status);
            put("running",     corolib::b_running);
            put("isyieldable", corolib::b_isyieldable);
            put("wrap",        corolib::b_wrap);
            LuaKey ck = str_key("coroutine");
            G.hash[ck] = LuaValue::table(co);

            // Register in package.loaded so global-clearing loops preserve it.
            LuaKey pk = str_key("package");
            auto pit = G.hash.find(pk);
            if (pit != G.hash.end() && pit->second.is_table()) {
                LuaKey lk = str_key("loaded");
                auto lit = pit->second.as_table()->hash.find(lk);
                if (lit != pit->second.as_table()->hash.end() &&
                    lit->second.is_table()) {
                    lit->second.as_table()->hash[ck] = LuaValue::table(co);
                }
            }
        }

    } // namespace lua
} // namespace ys
