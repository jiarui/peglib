#pragma once

// Shared argument-checking helpers used by the stdlib libraries.

#include <cmath>
#include <limits>
#include <string>

#include "lua/evaluator.h"  // LuaError
#include "lua/numops.h"     // type_name
#include "lua/value.h"      // LuaValue, ValueVec

namespace ys
{
    namespace lua
    {
        // Try to extract an integer argument (accepting integral floats).
        // Returns false if absent or non-coercible (never throws).
        inline bool try_int_arg(const ValueVec& args, int idx, long long* out)
        {
            if (static_cast<std::size_t>(idx) >= args.size()) return false;
            const LuaValue& v = args[idx];
            if (v.is_int()) { *out = v.as_int(); return true; }
            if (v.is_flt()) {
                double f = v.as_flt();
                if (std::floor(f) == f &&
                    f >= static_cast<double>(std::numeric_limits<long long>::min()) &&
                    f <= static_cast<double>(std::numeric_limits<long long>::max())) {
                    *out = static_cast<long long>(f);
                    return true;
                }
            }
            return false;
        }

        // Throw a "bad argument #N to 'fn' (... expected)" error (no got-value).
        [[noreturn]] inline void bad_arg(const char* fn, int idx,
                                         const char* expected = "number")
        {
            throw LuaError(std::string("bad argument #") +
                           std::to_string(idx + 1) + " to '" + fn +
                           "' (" + expected + " expected)", 0);
        }

        // Throw a "bad argument #N to 'fn' (... expected, got <type>)" error.
        [[noreturn]] inline void bad_arg(const char* fn, int idx,
                                         const char* expected,
                                         const LuaValue& got)
        {
            throw LuaError(std::string("bad argument #") +
                           std::to_string(idx + 1) + " to '" + fn +
                           "' (" + expected + ", got " +
                           type_name(got) + ")", 0);
        }
    }
}
