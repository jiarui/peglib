#include "lua/free_vars.h"

#include <string>
#include <unordered_set>
#include <variant>
#include <vector>

#include "lua/ast.h"

namespace ys
{
    namespace lua
    {
        namespace {

        // -------------------------------------------------------------------
        // FreeVarState: tracks the active scope stack. Unlike goto_check's
        // single-function model, this keeps a per-function boundary marker so
        // we can tell which locals belong to the *current* function (locals/
        // params) vs enclosing functions (potential upvalues).
        // -------------------------------------------------------------------
        struct FreeVarState {
            // A flat list of all active local names across all nested scopes.
            // Each entry also records which "function generation" it belongs to
            // (0 = the function currently being analyzed; higher = enclosing).
            struct Slot { std::string name; unsigned gen; };
            std::vector<Slot> locals;
            // The current function generation (incremented at each FuncBody).
            unsigned cur_gen{0};

            // The output: upvalue info per FuncBody.
            std::unordered_map<const FuncBody*, UpvalueInfo> result;

            // Push a local in the current scope/generation.
            void push_local(std::string_view name)
            { locals.push_back({std::string{name}, cur_gen}); }

            // Is `name` bound as a local in the CURRENT function (gen == cur_gen)?
            bool is_local_here(std::string_view name) const noexcept
            {
                for (const auto& s : locals)
                    if (s.gen == cur_gen && s.name == name) return true;
                return false;
            }

            // Is `name` bound as a local in ANY active scope (any generation)?
            // Used to classify a Name as a free var (enclosing local) vs global.
            bool is_local_anywhere(std::string_view name) const noexcept
            {
                for (const auto& s : locals)
                    if (s.name == name) return true;
                return false;
            }
        };

        // Forward declarations.
        void analyze_block(const Block& blk, FreeVarState& st,
                           std::size_t scope_base);
        void analyze_function(const FuncBody& fb, FreeVarState& st);
        void walk_expr(const AstNode& expr, FreeVarState& st);

        // Record a Name reference in the context of the current FuncBody's
        // analysis (the topmost pending one). We need to know which FuncBody
        // we're currently analyzing to attribute the upvalue to it.
        // We track the "current function being analyzed" via a stack.
        struct PendingFunc {
            const FuncBody* body;
            std::unordered_set<std::string> seen;  // de-dup
            bool references_global{false};
        };
        std::vector<PendingFunc> g_funcs;  // the analysis's function stack

        // Record a free-variable reference for the innermost function.
        static void note_reference(std::string_view name, FreeVarState& st)
        {
            if (g_funcs.empty()) return;  // not inside a function (main chunk)
            PendingFunc& pf = g_funcs.back();
            if (st.is_local_here(name)) return;     // a local/param of this fn
            if (st.is_local_anywhere(name)) {
                // A free var from an enclosing scope.
                std::string s{name};
                if (pf.seen.insert(s).second) {
                    st.result[pf.body].names.push_back(s);
                }
            } else {
                // A global reference — _ENV is an implicit upvalue.
                pf.references_global = true;
            }
        }

        // -------------------------------------------------------------------
        // analyze_block: walk statements, tracking scopes (cloned from
        // goto_check.cpp but simplified — no goto/label machinery).
        // -------------------------------------------------------------------
        void analyze_block(const Block& blk, FreeVarState& st,
                           std::size_t scope_base)
        {
            for (std::size_t i = 0; i < blk.stmts.size(); ++i) {
                if (!blk.stmts[i]) continue;
                const AstNode& stmt = *blk.stmts[i];

                auto visit = [&](const auto& x) {
                    using T = std::remove_cvref_t<decltype(x)>;
                    if constexpr (std::is_same_v<T, LocalDecl>) {
                        // Init expressions are evaluated BEFORE the new locals
                        // are in scope.
                        if (x.values)
                            for (const auto& v : *x.values)
                                if (v) walk_expr(*v, st);
                        for (const auto& name : x.names)
                            st.push_local(name);
                    }
                    else if constexpr (std::is_same_v<T, LocalFunction>) {
                        // f is in scope for its own body (recursive).
                        st.push_local(x.name);
                        analyze_function(x.body, st);
                    }
                    else if constexpr (std::is_same_v<T, FuncStat>) {
                        // function a.b.c:d() — the dotted path fields are NOT
                        // locals; only the body matters. The base name (a) is a
                        // reference if it's not local.
                        walk_expr(stmt, st);  // walk the FuncName as references
                        analyze_function(x.body, st);
                    }
                    else if constexpr (std::is_same_v<T, Do>) {
                        std::size_t b = st.locals.size();
                        if (x.body)
                            analyze_block(get<Block>(*x.body), st, b);
                        st.locals.resize(b);
                    }
                    else if constexpr (std::is_same_v<T, While>) {
                        if (x.cond) walk_expr(*x.cond, st);
                        std::size_t b = st.locals.size();
                        if (x.body)
                            analyze_block(get<Block>(*x.body), st, b);
                        st.locals.resize(b);
                    }
                    else if constexpr (std::is_same_v<T, Repeat>) {
                        // Body locals are visible at the condition.
                        std::size_t b = st.locals.size();
                        if (x.body)
                            analyze_block(get<Block>(*x.body), st, b);
                        if (x.cond) walk_expr(*x.cond, st);
                        st.locals.resize(b);
                    }
                    else if constexpr (std::is_same_v<T, NumericFor>) {
                        if (x.init)  walk_expr(*x.init, st);
                        if (x.limit) walk_expr(*x.limit, st);
                        if (x.step && *x.step) walk_expr(**x.step, st);
                        st.push_local(x.var);
                        std::size_t b = st.locals.size();
                        if (x.body)
                            analyze_block(get<Block>(*x.body), st, b);
                        st.locals.resize(b);
                    }
                    else if constexpr (std::is_same_v<T, GenericFor>) {
                        for (const auto& e : x.exprs)
                            if (e) walk_expr(*e, st);
                        for (const auto& name : x.names)
                            st.push_local(name);
                        std::size_t b = st.locals.size();
                        if (x.body)
                            analyze_block(get<Block>(*x.body), st, b);
                        st.locals.resize(b);
                    }
                    else if constexpr (std::is_same_v<T, If>) {
                        for (const auto& [cond, body] : x.branches) {
                            if (cond) walk_expr(*cond, st);
                            std::size_t b = st.locals.size();
                            if (body)
                                analyze_block(get<Block>(*body), st, b);
                            st.locals.resize(b);
                        }
                        if (x.else_body && *x.else_body) {
                            std::size_t b = st.locals.size();
                            analyze_block(get<Block>(**x.else_body), st, b);
                            st.locals.resize(b);
                        }
                    }
                    else if constexpr (std::is_same_v<T, Return>) {
                        if (x.values)
                            for (const auto& v : *x.values)
                                if (v) walk_expr(*v, st);
                    }
                    else if constexpr (std::is_same_v<T, Assign>) {
                        for (const auto& t : x.targets)
                            if (t) walk_expr(*t, st);
                        for (const auto& v : x.values)
                            if (v) walk_expr(*v, st);
                    }
                    else if constexpr (std::is_same_v<T, CallStat>) {
                        if (x.call) walk_expr(*x.call, st);
                    }
                    else {
                        // Goto, Label, Break, Skip, etc. — no references.
                    }
                };
                visit_ast(visit, stmt);
            }
        }

        // -------------------------------------------------------------------
        // analyze_function: walk a FuncBody's body, classifying Name references.
        // -------------------------------------------------------------------
        void analyze_function(const FuncBody& fb, FreeVarState& st)
        {
            // Enter a new function generation: locals declared in this body are
            // generation cur_gen+1, so is_local_here() distinguishes them from
            // enclosing-function locals.
            ++st.cur_gen;
            std::size_t base = st.locals.size();  // save to pop params+locals

            // Push parameters as locals of this generation.
            for (const auto& p : fb.params) {
                if (p.kind == Param::Kind::Name) st.push_local(p.name);
            }

            // Begin tracking this function's upvalues.
            g_funcs.push_back(PendingFunc{&fb, {}, false});

            if (fb.body)
                analyze_block(get<Block>(*fb.body), st, base);

            // Record the result.
            PendingFunc pf = std::move(g_funcs.back());
            g_funcs.pop_back();
            UpvalueInfo info;
            info.names = std::move(st.result[&fb].names);
            info.references_global = pf.references_global;
            st.result[&fb] = std::move(info);

            // Pop this function's locals (params + body locals).
            st.locals.resize(base);
            --st.cur_gen;
        }

        // -------------------------------------------------------------------
        // walk_expr: collect Name references + recurse into nested functions.
        // -------------------------------------------------------------------
        void walk_expr(const AstNode& expr, FreeVarState& st)
        {
            visit_ast([&](const auto& x) {
                using T = std::remove_cvref_t<decltype(x)>;
                if constexpr (std::is_same_v<T, Name>) {
                    note_reference(x.name, st);
                }
                else if constexpr (std::is_same_v<T, FuncDef>) {
                    analyze_function(x.body, st);
                }
                else if constexpr (std::is_same_v<T, BinOp>) {
                    if (x.lhs) walk_expr(*x.lhs, st);
                    if (x.rhs) walk_expr(*x.rhs, st);
                }
                else if constexpr (std::is_same_v<T, UnOp>) {
                    if (x.operand) walk_expr(*x.operand, st);
                }
                else if constexpr (std::is_same_v<T, Paren>) {
                    if (x.exp) walk_expr(*x.exp, st);
                }
                else if constexpr (std::is_same_v<T, Index>) {
                    if (x.obj) walk_expr(*x.obj, st);
                    if (x.key) walk_expr(*x.key, st);
                }
                else if constexpr (std::is_same_v<T, Field>) {
                    // e.name — walk e; the field name is NOT a reference.
                    if (x.obj) walk_expr(*x.obj, st);
                }
                else if constexpr (std::is_same_v<T, Call>) {
                    if (x.func) walk_expr(*x.func, st);
                    for (const auto& a : x.args)
                        if (a) walk_expr(*a, st);
                }
                else if constexpr (std::is_same_v<T, MethodCall>) {
                    if (x.obj) walk_expr(*x.obj, st);
                    for (const auto& a : x.args)
                        if (a) walk_expr(*a, st);
                }
                else if constexpr (std::is_same_v<T, TableCtor>) {
                    for (const auto& fe : x.fields) {
                        if (fe.key) walk_expr(*fe.key, st);
                        if (fe.value) walk_expr(*fe.value, st);
                    }
                }
                else if constexpr (std::is_same_v<T, FuncName>) {
                    // A FuncName's base field is a reference; dotted fields are
                    // table accesses (not bare references here). Walk fields[0]
                    // as a Name reference.
                    if (!x.fields.empty())
                        note_reference(x.fields[0], st);
                }
                else {
                    // Leaves: literals, FieldEntry, etc.
                }
            }, expr);
        }

        } // anonymous namespace

        // -------------------------------------------------------------------
        // Public entry point.
        // -------------------------------------------------------------------
        std::unordered_map<const FuncBody*, UpvalueInfo>
        analyze_free_vars(const AstNode& root)
        {
            FreeVarState st;
            g_funcs.clear();
            // The main chunk: analyze it at generation 0. Its locals are gen 0,
            // and any nested FuncBody gets gen 1+. We do NOT push a PendingFunc
            // for the chunk itself (the chunk has no upvalues).
            if (holds<Chunk>(root)) {
                const Chunk& chunk = get<Chunk>(root);
                analyze_block(chunk.body, st, 0);
            }
            else if (holds<FuncBody>(root)) {
                // A loaded chunk (retained by retain_chunk_ast): its body is a
                // top-level block. Analyze it at generation 0, like a chunk.
                const FuncBody& fb = get<FuncBody>(root);
                if (fb.body)
                    analyze_block(get<Block>(*fb.body), st, 0);
            }
            return std::move(st.result);
        }

    } // namespace lua
} // namespace ys
