#pragma once

// yueshi coroutine library: cooperative coroutines via native fibers (ucontext on POSIX, Win32 fibers on Windows).

namespace ys
{
    namespace lua
    {
        class Evaluator;

        // Create and install the coroutine library. Called once from
        // Evaluator::install_builtins().
        void install_coroutine_lib(Evaluator& ev);
    }
}
