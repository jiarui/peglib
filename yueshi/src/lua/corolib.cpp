#include "lua/corolib.h"

#include <cstddef>
#include <string>
#include <utility>

#include "lua/evaluator.h"
#include "lua/fiber_backend.h"
#include "lua/value.h"
#include "lua/vm.h"

namespace ys
{
    namespace lua
    {
        // Cooperative coroutines on native fibers (ucontext on POSIX, Win32
        // fibers on Windows). Each coroutine Thread owns its own VMState (th->vm)
        // and its m_frames segment is parked in m_suspended_frames while
        // suspended, so nested resumes (A resumes B) restore the exact frame
        // chain and stack bases for every coroutine.

        namespace
        {
            void finish_common(Evaluator& ev, Thread* th) noexcept
            {
                th->hook = ev.m_hook;
                th->status = ThreadStatus::Dead;
                ev.coroutine_after_finish(th);
            }

            void coroutine_fiber_main(Thread* th) noexcept
            {
                Evaluator* ev = th->owner_ev;
                try {
                    ValueVec results = ev->call_value(
                        th->func, std::move(th->resume_args), 0);
                    th->return_vals = std::move(results);
                    th->error_has_pending = false;
                    th->errored = false;
                    finish_common(*ev, th);
                }
                catch (const CoroutineCloseSignal&) {
                    th->return_vals.clear();
                    th->errored = false;
                    th->error_has_pending = false;
                    th->closing = false;
                    finish_common(*ev, th);
                }
                catch (const LuaError& e) {
                    std::string full = e.has_position() ? e.position() : e.what();
                    if (th->closing) {
                        th->close_has_err = true;
                        th->close_err_from_error = e.from_error();
                        th->close_err_pos = full;
                        if (!e.obj().is_nil() || e.from_error()) {
                            th->close_err_obj = e.obj();
                        } else {
                            th->close_err_obj = LuaValue::str(
                                ev->heap().make_string(full));
                        }
                        th->return_vals.clear();
                        th->errored = false;
                        th->error_has_pending = false;
                        th->closing = false;
                        finish_common(*ev, th);
                    } else {
                        th->error_msg = std::move(full);
                        th->error_from_error = e.from_error();
                        if (e.from_error() && e.obj().is_nil()) {
                            th->error_obj = LuaValue::nil();
                        } else if (!e.obj().is_nil()) {
                            th->error_obj = e.obj();
                        } else {
                            th->error_obj = LuaValue::str(
                                ev->heap().make_string(th->error_msg));
                        }
                        th->error_has_pending = true;
                        th->errored = true;
                        th->return_vals.clear();
                        finish_common(*ev, th);
                    }
                }
                catch (...) {
                    th->error_msg = "unknown error in coroutine";
                    th->error_obj = LuaValue::str(
                        ev->heap().make_string(th->error_msg));
                    th->error_from_error = false;
                    th->error_has_pending = true;
                    th->errored = true;
                    finish_common(*ev, th);
                }
                fiber_backend::finish_to_resumer(*th);
            }

            // Switches into a validated coroutine and restores resumer-side
            // evaluator state before returning. Caller validates status.
            bool resume_into(Evaluator& ev, Thread* th)
            {
                const std::size_t resume_limit = 200;
                if (ev.resume_depth_ref() >= resume_limit)
                    throw LuaError("C stack overflow", 0);

                const bool first_resume = !th->fiber_ctx;
                if (first_resume) {
                    std::string err;
                    if (!fiber_backend::create(*th, coroutine_fiber_main, err))
                        throw LuaError(std::move(err), 0);
                }

                struct DepthSwap {
                    Evaluator& ev;
                    Thread::ExecContext saved_exec;
                    HookState saved_hook;
                    Thread* prev_running;
                    Thread* th;
                    explicit DepthSwap(Evaluator& e, Thread* t, bool first)
                        : ev(e), saved_exec(e.capture_exec()),
                          saved_hook(e.m_hook),
                          prev_running(e.m_running), th(t)
                    {
                        ++ev.resume_depth_ref();
                        ev.m_running = th;
                        ev.m_hook = th->hook;
                        ev.apply_exec(first ? Thread::ExecContext{} : th->saved_exec);
                        th->resumer_thread = prev_running;
                        ev.coroutine_before_resume(th);
                    }
                    ~DepthSwap()
                    {
                        ev.apply_exec(saved_exec);
                        ev.m_running = prev_running;
                        ev.m_hook = saved_hook;
                        if (th->status == ThreadStatus::Dead)
                            ev.coroutine_after_finish(th);
                        th->resumer_thread = nullptr;
                        --ev.resume_depth_ref();
                    }
                } swap(ev, th, first_resume);

                th->status = ThreadStatus::Running;
                return fiber_backend::switch_to(*th);
            }

            ValueVec take_values(ValueVec& src)
            {
                ValueVec out = std::move(src);
                src.clear();
                return out;
            }
        }

        namespace corolib {

        ValueVec b_create(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_callable())
                throw LuaError("bad argument #1 to 'create' (function expected)", 0);
            Evaluator::VecRootGuard args_pin(ev, args);
            Thread* th = ev.heap().make_thread();
            LuaValue th_hold = LuaValue::thread(th);
            Evaluator::RootGuard th_pin(ev, th_hold);
            th->owner_ev = &ev;
            th->func = args[0];
            return {th_hold};
        }

        ValueVec b_resume(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_thread())
                throw LuaError("bad argument #1 to 'resume' (coroutine expected)", 0);
            Thread* th = args[0].as_thread();
            LuaValue th_hold = LuaValue::thread(th);
            Evaluator::RootGuard th_pin(ev, th_hold);
            if (th == ev.m_main_thread)
                return {LuaValue::boolean(false),
                        LuaValue::str(ev.heap().make_string(
                            "cannot resume non-suspended coroutine"))};
            if (th->status == ThreadStatus::Running || th->status == ThreadStatus::Normal)
                return {LuaValue::boolean(false),
                        LuaValue::str(ev.heap().make_string(
                            "cannot resume non-suspended coroutine"))};
            if (th->status == ThreadStatus::Dead)
                return {LuaValue::boolean(false),
                        LuaValue::str(ev.heap().make_string(
                            "cannot resume dead coroutine"))};

            Evaluator::VecRootGuard args_pin(ev, args);
            th->resume_args.assign(args.begin() + 1, args.end());
            if (!resume_into(ev, th))
                throw LuaError("coroutine resume failed", 0);

            if (th->errored) {
                th->errored = false;
                return {LuaValue::boolean(false), th->error_obj};
            }
            ValueVec r;
            r.push_back(LuaValue::boolean(true));
            ValueVec vals = th->status == ThreadStatus::Dead
                ? take_values(th->return_vals) : take_values(th->yield_args);
            for (auto& v : vals) r.push_back(std::move(v));
            return r;
        }

        ValueVec b_yield(Evaluator& ev, ValueVec args)
        {
            if (!ev.m_running)
                throw LuaError("attempt to yield from outside a coroutine", 0);
            if (ev.yield_block_depth() != 0)
                throw LuaError("attempt to yield across a C-call boundary", 0);
            Thread* th = ev.m_running;
            th->yield_args = std::move(args);
            th->status = ThreadStatus::Suspended;
            th->hook = ev.m_hook;
            ev.coroutine_save_exec(th);
            ev.coroutine_before_yield(th);
            if (!fiber_backend::yield_to_resumer(*th))
                throw LuaError("coroutine yield failed", 0);
            // Control returns here when resumed. coroutine.close resumes with
            // th->closing set to unwind via C++ RAII from this exact yield point.
            if (th->closing)
                throw CoroutineCloseSignal{};
            return take_values(th->resume_args);
        }

        ValueVec b_close(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_thread())
                throw LuaError("bad argument #1 to 'close' (coroutine expected)", 0);
            Thread* th = args[0].as_thread();
            LuaValue th_hold = LuaValue::thread(th);
            Evaluator::RootGuard th_pin(ev, th_hold);

            if (th->status == ThreadStatus::Normal ||
                (th == ev.m_main_thread && ev.m_running != nullptr))
                throw LuaError("cannot close a normal coroutine", 0);
            if (th == ev.m_main_thread || th == ev.m_running ||
                th->status == ThreadStatus::Running)
                throw LuaError("cannot close a running coroutine", 0);

            if (th->status == ThreadStatus::Dead) {
                if (th->error_has_pending) {
                    th->error_has_pending = false;
                    return {LuaValue::boolean(false), th->error_obj};
                }
                return {LuaValue::boolean(true)};
            }

            // Suspended coroutine.
            if (!th->fiber_ctx) {
                th->status = ThreadStatus::Dead;
                th->error_has_pending = false;
                return {LuaValue::boolean(true)};
            }

            th->closing = true;
            th->close_has_err = false;
            th->close_err_obj = LuaValue::nil();
            th->resume_args.clear();
            if (!resume_into(ev, th)) {
                th->closing = false;
                throw LuaError("coroutine close failed", 0);
            }
            th->closing = false;
            th->status = ThreadStatus::Dead;
            close_vm_upvalues(th, 0);
            ev.coroutine_after_finish(th);

            if (th->close_has_err) {
                LuaValue err_v = th->close_err_obj;
                th->close_err_obj = LuaValue::nil();
                return {LuaValue::boolean(false), err_v};
            }
            return {LuaValue::boolean(true)};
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
            else if (th->status == ThreadStatus::Normal) s = "normal";
            return {LuaValue::str(ev.heap().make_string(s))};
        }

        ValueVec b_running(Evaluator& ev, ValueVec)
        {
            if (ev.m_running)
                return {LuaValue::thread(ev.m_running), LuaValue::boolean(false)};
            return {LuaValue::thread(ev.m_main_thread), LuaValue::boolean(true)};
        }

        ValueVec b_isyieldable(Evaluator& ev, ValueVec args)
        {
            if (!args.empty() && args[0].is_thread()) {
                Thread* th = args[0].as_thread();
                if (th == ev.m_main_thread) return {LuaValue::boolean(false)};
                return {LuaValue::boolean(th->status != ThreadStatus::Dead &&
                                         th->status != ThreadStatus::Normal)};
            }
            return {LuaValue::boolean(ev.m_running != nullptr &&
                                      ev.yield_block_depth() == 0)};
        }

        ValueVec b_wrap_call(Evaluator& ev, ValueVec args)
        {
            Thread* th = nullptr;
            if (ev.m_current_builtin && !ev.m_current_builtin->refs.empty())
                th = ev.m_current_builtin->refs[0].as_thread();
            if (!th)
                throw LuaError("coroutine.wrap: internal error (thread not found)", 0);
            LuaValue th_hold = LuaValue::thread(th);
            Evaluator::RootGuard th_pin(ev, th_hold);
            if (th->status == ThreadStatus::Dead)
                throw LuaError("cannot resume dead coroutine", 0);
            if (th->status == ThreadStatus::Running || th->status == ThreadStatus::Normal)
                throw LuaError("cannot resume non-suspended coroutine", 0);
            th->resume_args = std::move(args);
            if (!resume_into(ev, th))
                throw LuaError("coroutine resume failed", 0);
            if (th->errored) {
                th->errored = false;
                LuaError err(th->error_msg, 0);
                err.obj(th->error_obj);
                err.from_error(th->error_from_error);
                err.position(th->error_msg);
                throw err;
            }
            if (th->status == ThreadStatus::Dead)
                return take_values(th->return_vals);
            return take_values(th->yield_args);
        }

        ValueVec b_wrap(Evaluator& ev, ValueVec args)
        {
            if (args.empty() || !args[0].is_callable())
                throw LuaError("bad argument #1 to 'wrap' (function expected)", 0);
            Evaluator::VecRootGuard args_pin(ev, args);
            Thread* th = ev.heap().make_thread();
            LuaValue th_hold = LuaValue::thread(th);
            Evaluator::RootGuard th_pin(ev, th_hold);
            th->owner_ev = &ev;
            th->func = args[0];
            Builtin* fn = ev.heap().make_builtin("coroutine.wrap", b_wrap_call);
            LuaValue fn_hold = LuaValue::builtin(fn);
            Evaluator::RootGuard fn_pin(ev, fn_hold);
            fn->refs.push_back(th_hold);
            return {fn_hold};
        }

        } // namespace corolib

        void install_coroutine_lib(Evaluator& ev)
        {
            Table& G = ev.globals();
            Table* co = ev.heap().make_table();
            auto put = [&ev, co](const char* name, BuiltinFn fn, bool yieldable = false) {
                ev.heap().register_builtin(co, name, fn);
                LuaKey k = str_key(name);
                auto it = co->hash.find(k);
                if (it != co->hash.end() && it->second.is_builtin())
                    it->second.as_builtin()->yieldable = yieldable;
            };
            put("create",      corolib::b_create);
            put("resume",      corolib::b_resume);
            put("yield",       corolib::b_yield, true);
            {
                LuaKey yk = str_key("yield");
                co->hash[yk].as_builtin()->gc_safe = true;
            }
            put("close",       corolib::b_close);
            put("status",      corolib::b_status);
            put("running",     corolib::b_running);
            put("isyieldable", corolib::b_isyieldable, true);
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
