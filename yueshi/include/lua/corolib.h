#pragma once

// yueshi coroutine library: cooperative coroutines via POSIX ucontext fibers.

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
