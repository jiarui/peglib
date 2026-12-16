#pragma once

// Free-variable (upvalue) analysis for the debug library.
//
// For each FuncBody in an AST, computes the ordered list of names it
// references from enclosing scopes (its upvalues), plus whether it
// references any global (which means _ENV is an implicit upvalue).
//
// Mirrors the scope-tracking structure of goto_check.cpp, but (unlike
// goto_check) does NOT clear the local scope at function boundaries —
// it needs the enclosing locals visible to classify a Name as free.

#include <string>
#include <unordered_map>
#include <vector>

#include "lua/ast.h"

namespace ys
{
    namespace lua
    {
        // The upvalue info for a single FuncBody.
        struct UpvalueInfo {
            // The free-variable names in order of first reference. These are
            // locals from enclosing function scopes that this body references.
            std::vector<std::string> names;
            // True if the body references at least one global name (a Name not
            // resolved to any local in this or any enclosing scope). When true,
            // _ENV is implicitly the first upvalue (Lua 5.4 convention).
            bool references_global{false};
        };

        // Analyze an AST root, computing upvalue info for every FuncBody within.
        // The returned map is keyed by stable FuncBody addresses and is retained
        // by the chunk's shared ChunkOwner.
        std::unordered_map<const FuncBody*, UpvalueInfo>
        analyze_free_vars(const AstNode& root);

        inline std::unordered_map<const FuncBody*, UpvalueInfo>
        analyze_free_vars(const AstDocument& doc)
        {
            return analyze_free_vars(doc.root());
        }
    }
}
