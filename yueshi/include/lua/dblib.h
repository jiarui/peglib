#pragma once

// yueshi debug library: introspection of the running program — the call
// stack (getinfo/traceback/getlocal/setlocal), function upvalues
// (getupvalue/setupvalue/upvalueid/upvaluejoin), and value-level access
// (getmetatable/setmetatable/getregistry/setuservalue/getuservalue).
//
// Mirrors the other stdlib installers: install_debug_lib() creates the `debug`
// table in globals and populates it.

namespace ys
{
    namespace lua
    {
        class Evaluator;

        // Create and install the debug library. Called once from
        // Evaluator::install_builtins().
        void install_debug_lib(Evaluator& ev);
    }
}
