#pragma once

// Native cooperative-fiber abstraction for coroutines.
// POSIX uses ucontext_t + malloc'd stacks; Windows uses native Fibers.
// All switching state belongs to the Thread being resumed and the current
// resume call, never to process-wide globals, so nested coroutine resumes
// (coroutine A resuming coroutine B) switch back to the right stack.

#include <string>

namespace ys
{
    namespace lua
    {
        struct Thread;

        namespace fiber_backend
        {
            using EntryFn = void (*)(Thread*) noexcept;

            // Allocates the native context/stack for th. `entry` runs on the
            // new fiber on first switch and must end via finish_to_resumer
            // (or switch away permanently); it must never return normally.
            bool create(Thread& th, EntryFn entry, std::string& err);

            // Releases a non-executing fiber's context/stack. Never call on
            // a fiber currently running on its own stack.
            void destroy(Thread& th) noexcept;

            // Opaque identity of the physical native stack executing right now
            // (Win32 fiber handle, or a per-stack token on POSIX). Never null.
            // Used so C++ RAII root entries record their real stack, independent
            // of the logical coroutine pointer.
            void* current_fiber_key() noexcept;

            // Resumer side: switches into th; returns when th yields or exits.
            // Returns false only if the native switch itself failed.
            bool switch_to(Thread& th) noexcept;

            // Fiber side: suspends th and returns to its current resumer.
            // Returns true when th is later resumed again.
            bool yield_to_resumer(Thread& th) noexcept;

            // Fiber side: returns permanently to th's current resumer.
            // Never returns on th's fiber stack.
            [[noreturn]] void finish_to_resumer(Thread& th) noexcept;
        }
    }
}
