#include "lua/fiber_backend.h"

#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <ucontext.h>
#endif

#include "lua/value.h"

namespace ys
{
    namespace lua
    {
        namespace
        {
            struct FiberControl {
#if defined(_WIN32)
                LPVOID handle{nullptr};
#else
                ucontext_t ctx{};
                ucontext_t* resumer{nullptr};
#endif
                Thread* th{nullptr};
                fiber_backend::EntryFn entry{nullptr};
            };

#if defined(_WIN32)
            constexpr std::size_t kWinStackReserve = 8 * 1024 * 1024;
            constexpr std::size_t kWinStackCommit = 64 * 1024;

            void WINAPI win_trampoline(LPVOID param)
            {
                auto* ctrl = static_cast<FiberControl*>(param);
                Thread* th = ctrl->th;
                th->fiber_key = GetCurrentFiber();
                ctrl->entry(th);
                fiber_backend::finish_to_resumer(*th);
            }

            LPVOID current_fiber_handle() noexcept
            {
                if (!IsThreadAFiber()) {
                    LPVOID h = ConvertThreadToFiber(nullptr);
                    if (h) return h;
                }
                if (!IsThreadAFiber()) return nullptr;
                return GetCurrentFiber();
            }
#else
            constexpr std::size_t kPosixStackSize = 256 * 1024;
            thread_local Thread* t_starting = nullptr;

            void posix_trampoline() noexcept
            {
                Thread* th = t_starting;
                t_starting = nullptr;
                if (th) {
                    auto* ctrl =
                        static_cast<FiberControl*>(th->fiber_ctx);
                    ctrl->entry(th);
                    fiber_backend::finish_to_resumer(*th);
                }
                std::abort();
            }
#endif
        }

        namespace fiber_backend
        {
            bool create(Thread& th, EntryFn entry, std::string& err)
            {
                if (th.fiber_ctx) return true;
                auto ctrl = std::unique_ptr<FiberControl>(
                    new (std::nothrow) FiberControl());
                if (!ctrl) {
                    err = "out of memory creating coroutine";
                    return false;
                }
                ctrl->th = &th;
                ctrl->entry = entry;
#if defined(_WIN32)
                LPVOID handle = CreateFiberEx(
                    kWinStackReserve, kWinStackCommit, 0, win_trampoline,
                    ctrl.get());
                if (!handle) {
                    err = "cannot create coroutine fiber (error " +
                          std::to_string(static_cast<unsigned long>(GetLastError())) + ")";
                    return false;
                }
                ctrl->handle = handle;
                th.fiber_ctx = ctrl.release();
                th.fiber_stack = nullptr;
                th.fiber_stack_size = 0;
                th.fiber_started = true;
                return true;
#else
                std::memset(&ctrl->ctx, 0, sizeof(ucontext_t));
                if (getcontext(&ctrl->ctx) != 0) {
                    err = "cannot initialize coroutine context";
                    return false;
                }
                void* stack = std::malloc(kPosixStackSize);
                if (!stack) {
                    err = "out of memory creating coroutine stack";
                    return false;
                }
                ctrl->ctx.uc_stack.ss_sp = stack;
                ctrl->ctx.uc_stack.ss_size = kPosixStackSize;
                ctrl->ctx.uc_link = nullptr;
                makecontext(&ctrl->ctx, posix_trampoline, 0);
                th.fiber_ctx = ctrl.release();
                th.fiber_stack = stack;
                th.fiber_stack_size = kPosixStackSize;
                th.fiber_started = false;
                return true;
#endif
            }

            void destroy(Thread& th) noexcept
            {
                auto* ctrl = static_cast<FiberControl*>(th.fiber_ctx);
#if defined(_WIN32)
                if (ctrl && ctrl->handle)
                    DeleteFiber(ctrl->handle);
#else
                std::free(th.fiber_stack);
#endif
                delete ctrl;
                th.fiber_ctx = nullptr;
                th.fiber_stack = nullptr;
                th.fiber_stack_size = 0;
                th.resumer_ctx = nullptr;
                th.fiber_started = false;
                th.fiber_key = nullptr;
            }

            void* current_fiber_key() noexcept
            {
#if defined(_WIN32)
                LPVOID h = current_fiber_handle();
                return h ? static_cast<void*>(h) : static_cast<void*>(GetCurrentThread());
#else
                thread_local int main_key_token = 0;
                if (t_starting) return static_cast<void*>(t_starting->fiber_ctx);
                return static_cast<void*>(&main_key_token);
#endif
            }

            bool switch_to(Thread& th) noexcept
            {
                auto* ctrl = static_cast<FiberControl*>(th.fiber_ctx);
                if (!ctrl) return false;
#if defined(_WIN32)
                LPVOID caller = current_fiber_handle();
                if (!caller) return false;
                th.resumer_ctx = caller;
                SwitchToFiber(ctrl->handle);
                th.resumer_ctx = nullptr;
                return true;
#else
                ucontext_t local_resumer{};
                ctrl->resumer = &local_resumer;
                th.resumer_ctx = &local_resumer;
                const bool was_started = th.fiber_started;
                if (!was_started) {
                    t_starting = &th;
                    th.fiber_started = true;
                }
                const int rc = swapcontext(&local_resumer, &ctrl->ctx);
                if (rc != 0) {
                    if (!was_started) {
                        t_starting = nullptr;
                        th.fiber_started = false;
                    }
                    th.resumer_ctx = nullptr;
                    ctrl->resumer = nullptr;
                    return false;
                }
                th.resumer_ctx = nullptr;
                ctrl->resumer = nullptr;
                return true;
#endif
            }

            bool yield_to_resumer(Thread& th) noexcept
            {
#if defined(_WIN32)
                LPVOID target = static_cast<LPVOID>(th.resumer_ctx);
                if (!target) return false;
                SwitchToFiber(target);
                return true;
#else
                auto* ctrl = static_cast<FiberControl*>(th.fiber_ctx);
                if (!ctrl || !th.resumer_ctx) return false;
                ucontext_t* target =
                    static_cast<ucontext_t*>(th.resumer_ctx);
                return swapcontext(&ctrl->ctx, target) == 0;
#endif
            }

            void finish_to_resumer(Thread& th) noexcept
            {
#if defined(_WIN32)
                LPVOID target = static_cast<LPVOID>(th.resumer_ctx);
                for (;;) {
                    if (target) SwitchToFiber(target);
                }
#else
                ucontext_t* target =
                    static_cast<ucontext_t*>(th.resumer_ctx);
                if (target)
                    setcontext(target);
                std::abort();
#endif
            }
        }
    }
}
