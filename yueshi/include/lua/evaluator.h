#pragma once

// yueshi tree-walking evaluator: AstNode -> LuaValue.
//
// The evaluator bridges the arena AST and the GC'd runtime value model. Every
// Lua closure shares a ChunkOwner containing its AstDocument, free-variable
// analysis, label caches and source name. Active frames share the same owner;
// sweeping the last closure releases the complete chunk.

#include <cstddef>
#include <iosfwd>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "lua/ast.h"
#include "lua/fiber_backend.h"
#include "lua/free_vars.h"
#include "lua/heap.h"
#include "lua/value.h"

namespace peg
{
class SourceMap;
}

namespace ys
{
    namespace lua
    {
        // A runtime error: type errors, bad index, arity, non-function call,
        // depth limit, etc. Carries a source byte offset for position rendering.
        // Also carries an optional error OBJECT: when error() is called with a
        // non-string value, pcall/xpcall must return that exact object, not its
        // string rendering. For all other error sites, the object is nil.
        class LuaError : public std::runtime_error {
        public:
            LuaError(std::string what, std::size_t src_off)
                : std::runtime_error(std::move(what)), m_off(src_off) {}
            std::size_t offset() const noexcept { return m_off; }
            // The error object: non-nil only for error() with a non-string
            // value. pcall/xpcall return this; falls back to what() as a string.
            const LuaValue& obj() const noexcept { return m_obj; }
            void obj(LuaValue v) noexcept { m_obj = v; }
            // True if this error was thrown by the error() builtin (vs. a
            // runtime error like a type check). When error() is called with
            // nil/no args, pcall must return nil (not a string); the flag
            // distinguishes "error(nil)" from "runtime type error".
            bool from_error() const noexcept { return m_from_error; }
            void from_error(bool b) noexcept { m_from_error = b; }
            // Position prefix pinned while the throwing frame is still on
            // m_frames (before unwinding pops it and pcall catches).
            bool has_position() const noexcept { return !m_position.empty(); }
            const std::string& position() const noexcept { return m_position; }
            void position(std::string p) { m_position = std::move(p); }
            // LUA_ERRERR equivalent: unrecoverable error while handling a stack
            // overflow inside an error handler. pcall must not convert it into
            // a normal (false, err) result; it unwinds to the enclosing xpcall.
            bool err_err() const noexcept { return m_err_err; }
            void err_err(bool b) noexcept { m_err_err = b; }
        private:
            std::size_t m_off;
            LuaValue    m_obj{LuaValue::nil()};
            bool        m_from_error{false};
            bool        m_err_err{false};
            std::string m_position;
        };

        // Non-local control flow carried out of statement evaluation. Normal
        // completion is Flow::Normal; loops catch Break; call frames catch
        // Return and extract its values; eval_block catches Goto and resumes at
        // the matching Label (or propagates it outward to be caught by an
        // enclosing block, or reported as "no visible label" at a frame/chunk
        // boundary in call_value/run).
        enum class Flow : std::uint8_t { Normal, Break, Return, Goto };
        struct Control {
            Flow flow{Flow::Normal};
            ValueVec vals;          // populated only for Return
            std::string label;      // populated only for Goto
            std::size_t off{0};     // Goto's source offset (for diagnostics)
        };

        struct LabelCache {
            std::unordered_map<std::string, std::size_t> m;
            bool built{false};
        };

        struct ChunkOwner {
            ChunkOwner(AstDocument d, std::string chunk_name)
                : document(std::move(d)), name(std::move(chunk_name)) {}

            AstDocument document;
            std::string name;
            const FuncBody* entry{nullptr};
            std::unordered_map<const FuncBody*, UpvalueInfo> free_variables;
            std::unordered_map<const Block*, LabelCache> labels;
        };

        // Execution backend selected per Evaluator (and per State). Default
        // stays Tree until M5.6; Bytecode runs compile_bytecode Prototypes.
        enum class ExecBackend : std::uint8_t { Tree, Bytecode };

        // Non-LuaError signal thrown at the exact yield point of a suspended
        // coroutine being closed via coroutine.close. Passes through pcall/xpcall
        // (which only catch LuaError) so normal C++ RAII unwinds the coroutine's
        // native fiber stack up to coroutine_fiber_main.
        struct CoroutineCloseSignal {};

        class Evaluator {
        public:
            struct NameDesc; // forward for runtime op overloads below
            // Borrows the Heap (allocations) and the output stream (for print).
            // The Heap must outlive the Evaluator.
            explicit Evaluator(Heap& heap, std::ostream& out);
            ~Evaluator();
            Evaluator(const Evaluator&) = delete;
            Evaluator& operator=(const Evaluator&) = delete;

            ExecBackend exec_backend() const noexcept { return m_exec_backend; }
            void set_exec_backend(ExecBackend b) noexcept { m_exec_backend = b; }

            // Compiles source with the bytecode compiler and wraps it in a root
            // bytecode closure whose _ENV cell (upvalue 0) is bound to `env`
            // (or globals when nullopt). Returns nullptr and fills error_out
            // (newline-joined "chunk:line: msg" strings) on compile failure.
            // Caller should anchor the returned Closure* in a LuaValue on a VM
            // stack slot, table, or RootGuard before triggering GC.
            Closure* try_compile_bytecode_closure(
                const std::string& source, const std::string& chunkname,
                std::optional<LuaValue> env, std::string& error_out);

            // Release all C++ root bookkeeping owned by a coroutine thread
            // before its native fiber stack is freed (sweep / Heap teardown).
            // Only compares pointer values; never dereferences pointees.
            void release_thread_roots(Thread* th) noexcept;

            // Per-coroutine m_frames stack bookkeeping across native fiber
            // switches: suspended threads' frames are parked in
            // m_suspended_frames so m_frames.back() on the resumer is always
            // the resumer's own frame (and vice versa on resume).
            void coroutine_before_yield(Thread* th);
            void coroutine_before_resume(Thread* th);
            void coroutine_after_finish(Thread* th);

            // Yield barrier for C++ scopes that cannot be suspended across
            // (C builtins not marked yieldable, __close and __gc callbacks).
            struct YieldBlockScope {
                Evaluator& ev;
                explicit YieldBlockScope(Evaluator& e) noexcept : ev(e) { ++ev.m_yield_block_depth; }
                ~YieldBlockScope() { --ev.m_yield_block_depth; }
                YieldBlockScope(const YieldBlockScope&) = delete;
                YieldBlockScope& operator=(const YieldBlockScope&) = delete;
            };
            int yield_block_depth() const noexcept { return m_yield_block_depth; }
            int& yield_block_ref() noexcept { return m_yield_block_depth; }

            // Invoke a __close metamethod from C++ with a synthetic C frame on
            // m_frames (so debug.getinfo(2) inside __close reports what="C"),
            // yield blocking, and (value, err) arguments. Used by VM close and
            // coroutine close paths.
            void call_close_handler(const LuaValue& mm, const LuaValue& v,
                                    const LuaValue& err, std::size_t off);

            // Self-owned temporary GC root slots: each slot stores a LuaValue
            // BY VALUE inside Evaluator (never a pointer to a C++ stack slot or
            // vector element), so source vectors can move/reallocate/be moved
            // from and guards can suspend across fibers without dangling.
            struct RootSlot {
                LuaValue val{LuaValue::nil()};
                std::uint32_t gen{0};
                void* fiber{nullptr}; // physical fiber of the owning guard
                bool used{false};
            };
            std::pair<std::uint32_t, std::uint32_t> acquire_root(const LuaValue& v)
            {
                std::uint32_t idx = 0;
                bool got = false;
                while (!m_root_free.empty()) {
                    idx = m_root_free.back();
                    m_root_free.pop_back();
                    if (idx < m_root_slots.size() && !m_root_slots[idx].used) {
                        got = true;
                        break;
                    }
                }
                if (!got) {
                    for (std::size_t i = 0; i < m_root_slots.size(); ++i) {
                        if (!m_root_slots[i].used) {
                            idx = static_cast<std::uint32_t>(i);
                            got = true;
                            break;
                        }
                    }
                }
                if (!got) {
                    idx = static_cast<std::uint32_t>(m_root_slots.size());
                    m_root_slots.push_back(RootSlot{});
                }
                RootSlot& s = m_root_slots[idx];
                s.val = v;
                s.used = true;
                s.fiber = fiber_backend::current_fiber_key();
                ++s.gen;
                if (s.gen == 0) s.gen = 1;
                return {idx, s.gen};
            }
            void release_root(std::uint32_t idx, std::uint32_t gen) noexcept
            {
                if (idx >= m_root_slots.size()) return;
                RootSlot& s = m_root_slots[idx];
                if (!s.used || s.gen != gen) return;
                s.used = false;
                s.val = LuaValue::nil();
                s.fiber = nullptr;
                try { m_root_free.push_back(idx); } catch (...) {}
            }
            void set_root(std::uint32_t idx, std::uint32_t gen,
                          const LuaValue& v) noexcept
            {
                if (idx < m_root_slots.size() && m_root_slots[idx].used &&
                    m_root_slots[idx].gen == gen)
                    m_root_slots[idx].val = v;
            }

            struct VecRootGuard {
                Evaluator& ev;
                std::vector<std::pair<std::uint32_t, std::uint32_t>> slots;
                explicit VecRootGuard(Evaluator& e, const ValueVec& v) : ev(e)
                {
                    slots.reserve(v.size());
                    try {
                        for (const LuaValue& item : v)
                            slots.push_back(ev.acquire_root(item));
                    } catch (...) {
                        for (const auto& h : slots)
                            ev.release_root(h.first, h.second);
                        throw;
                    }
                }
                ~VecRootGuard()
                {
                    for (const auto& h : slots)
                        ev.release_root(h.first, h.second);
                }
                VecRootGuard(const VecRootGuard&) = delete;
                VecRootGuard& operator=(const VecRootGuard&) = delete;
            };

            int& c_unsafe_depth_ref() noexcept { return m_c_builtin_depth; }

            // Inline check used by the VM loop before calling its out-of-line
            // collection safe point. m_c_builtin_depth counts active non-gc-safe
            // C builtins on the current thread's call chain; all Lua values of
            // active VM frames live in VM stack/vararg/upvalue slots and pinned
            // roots when this is true.
            bool vm_gc_due() const noexcept
            {
                return m_gc_depth == 0 && m_c_builtin_depth == 0 &&
                       m_hook_depth == 0 &&
                       m_heap.gc_running() && m_heap.should_collect();
            }

            // Saved-resume-chain counter (limits recursive coroutine.wrap/resume
            // C-stack/fiber nesting so runaway recursion raises LuaError instead
            // of exhausting process commit).
            std::size_t& resume_depth_ref() noexcept { return m_resume_depth; }

            // C-call depth guard (reference nCcalls on global_State, shared
            // across coroutines). Normal C calls error at 200 ("C stack
            // overflow"); while an xpcall error handler runs, the reserved
            // margin up to 225 allows reporting the error, after which a
            // LUA_ERRERR ("error in error handling") is thrown that bypasses
            // inner pcall handlers up to the enclosing xpcall.
            void enter_c_call();
            struct CCallScope {
                Evaluator& ev;
                explicit CCallScope(Evaluator& e) : ev(e) { e.enter_c_call(); }
                ~CCallScope() { --ev.m_c_calls; }
                CCallScope(const CCallScope&) = delete;
                CCallScope& operator=(const CCallScope&) = delete;
            };
            int& error_handler_depth_ref() noexcept { return m_error_handler_depth; }
            int& c_calls_ref() noexcept { return m_c_calls; }
            const char*& c_boundary_name_ref() noexcept { return m_c_boundary_name; }
            [[noreturn]] void throw_vm_stack_overflow(std::size_t off);

            // Execute a chunk (the AST root). The main chunk is a vararg
            // function whose `...` is empty. Returns the chunk's
            // return values (empty if it fell off the end).
            ValueVec run(AstDocument doc);

            // Output sink accessors (for tests that inject a stringstream).
            std::ostream& out() noexcept { return *m_out; }

            Heap& heap() noexcept { return m_heap; }

            // The global table (_G / the root _ENV). All builtins and stdlib
            // tables are registered here. Per-scope _ENV tables are derived
            // from this root (see Environment::env_table).
            Table& globals() noexcept { return *m_G; }

            // Register builtins into globals(). Called once at
            // construction; idempotent.
            void install_builtins();

            // Convert a value to a string value, consulting __tostring if the
            // value has one (used by the tostring/print builtins). Allocates the
            // result String on the heap. `off` is attached to any error raised.
            LuaValue stringify(const LuaValue& v, std::size_t off);

            // Call a callable value (closure/builtin, or anything with __call)
            // with args. Public so builtins like pcall/xpcall/table.sort can
            // drive function calls.
            ValueVec call_value(const LuaValue& f, ValueVec args, std::size_t off);
            // Tail-call form: `tail=true` fires the hook as "tail call" (not
            // "call") and marks the caller's frame suppress_return so the
            // matching "return" event is suppressed. Used by the Return
            // handler for `return f(...)` / `return o:m(...)`.
            ValueVec call_value(const LuaValue& f, ValueVec args, std::size_t off,
                                bool tail);
            // Named-tier form declared after NameDesc below.

            // RAII guard that pins a LuaValue as a temporary GC root. Use when
            // C++ code holds a value (closure, table, ...) across an operation
            // that may allocate (and thus may trigger gc_step): without this,
            // the value is invisible to the collector and may be freed. Stores
            // its own copy in a root slot and releases by (slot, generation),
            // never by stack address. Call set() after reassigning a pinned
            // variable so the slot tracks the new value.
            struct RootGuard {
                Evaluator& ev;
                std::uint32_t slot{0};
                std::uint32_t gen{0};
                explicit RootGuard(Evaluator& e, const LuaValue& val) : ev(e)
                {
                    auto h = ev.acquire_root(val);
                    slot = h.first;
                    gen = h.second;
                }
                void set(const LuaValue& v) noexcept { ev.set_root(slot, gen, v); }
                ~RootGuard() { ev.release_root(slot, gen); }
                RootGuard(const RootGuard&) = delete;
                RootGuard& operator=(const RootGuard&) = delete;
            };

            using ExecContext = Thread::ExecContext;
            ExecContext capture_exec() const noexcept
            {
                ExecContext c;
                c.depth = m_depth;
                c.yield_block = m_yield_block_depth;
                c.c_unsafe = m_c_builtin_depth;
                c.c_calls = m_c_calls;
                c.error_handler_depth = m_error_handler_depth;
                c.hook_depth = m_hook_depth;
                c.hook_active = m_hook_active;
                c.c_boundary_name = m_c_boundary_name;
                c.call_nd = m_call_nd;
                c.current_builtin = m_current_builtin;
                return c;
            }
            void apply_exec(const ExecContext& c) noexcept
            {
                m_depth = c.depth;
                m_yield_block_depth = c.yield_block;
                m_c_builtin_depth = c.c_unsafe;
                m_c_calls = c.c_calls;
                m_error_handler_depth = c.error_handler_depth;
                m_hook_depth = c.hook_depth;
                m_hook_active = c.hook_active;
                m_c_boundary_name = c.c_boundary_name;
                m_call_nd = static_cast<const NameDesc*>(c.call_nd);
                m_current_builtin = c.current_builtin;
            }
            void coroutine_save_exec(Thread* th) noexcept
            {
                if (th) th->saved_exec = capture_exec();
            }

            struct FrameInfo;
            std::uint64_t alloc_frame_info_id() noexcept;
            void erase_frame_info_id(std::uint64_t iid) noexcept;
            const FrameInfo* find_frame_info_id(std::uint64_t iid) const noexcept;

            // Drive a garbage collection now: enumerate roots (the active
            // environment chain + globals + the string metatable) and run the
            // Heap's mark-sweep. Safe to call at statement boundaries; calling
            // it mid-expression is forbidden (locals may be half-bound). The
            // optional `run_finalizers` path is wired in; for now this
            // is a plain collect() with no finalization.
            void gc_step();
            // Force a collection unconditionally (ignores the threshold and the
            // m_depth "outermost-chunk-only" guard). Used by collectgarbage().
            // Still safe because the root walker covers m_env_stack (all active
            // scopes) + m_root_slots (self-owned C++-held pinned values).
            void gc_force();
            // Before explicit collectgarbage() from VM, narrows each thread's
            // traced VM stack window to live call arguments plus active local
            // registers so dead scratch slots from earlier statements do not
            // artificially keep weak/finalizable objects alive.
            void trim_vm_roots_for_gc();

            // Metamethod-aware ordering: a < b (honors __lt). Public so
            // table.sort can use it for its default comparator.
            bool lt_meta(const LuaValue& a, const LuaValue& b, std::size_t off);

            // Shared runtime operations used by both tree-walker and VM so
            // arithmetic, metamethod, indexing and type semantics never drift.
            LuaValue rt_binop(BinOpKind op, const LuaValue& a, const LuaValue& b,
                              std::size_t off);
            LuaValue rt_unop(UnOpKind op, const LuaValue& operand,
                             std::size_t off);
            LuaValue rt_index_get(const LuaValue& obj, const LuaValue& key,
                                  std::size_t off);
            void rt_index_set(const LuaValue& obj, const LuaValue& key,
                              LuaValue v, std::size_t off);
            LuaValue rt_index_get(const LuaValue& obj, const LuaValue& key,
                                  std::size_t off, const NameDesc& nd);
            void rt_index_set(const LuaValue& obj, const LuaValue& key,
                              LuaValue v, std::size_t off, const NameDesc& nd);
            std::string rt_type_name(const LuaValue& v) { return type_name_meta(v); }
            LuaValue rt_getmetamethod(const LuaValue& v, std::string_view name)
            { return getmetamethod(v, name); }

            // Per-type string metatable accessor. strlib installs
            // __index = string-lib-table so ("hi"):upper() works.
            Table*& string_metatable() noexcept { return m_string_mt; }

            // Create the shared owner for a load()/dofile()/package chunk.
            // entry points to its synthesized, vararg FuncBody.
            std::shared_ptr<ChunkOwner>
            retain_chunk_ast(AstDocument chunk_doc, std::string source_name = "");

            // --- coroutine support ---
            // The currently-running coroutine (nullptr = main thread). Set by
            // coroutine.resume, read by coroutine.yield/status/running.
            Thread* m_running{nullptr};
            // Main-thread singleton: returned by b_running when m_running == nullptr.
            Thread* m_main_thread{nullptr};
            // m_depth save/restore for coroutine swaps (public so corolib
            // can access it).
            std::size_t& depth_ref() noexcept { return m_depth; }
        // Expose private m_depth reference to corolib swaps via public method.
            // The builtin currently being executed (nullptr for Lua closures).
            // Set by call_value before invoking a builtin, so the builtin can
            // discover its own identity (used by coroutine.wrap's resume fn).
            Builtin* m_current_builtin{nullptr};
            // Cached ipairs iterator (created once so ipairs{} == ipairs{} —
            // reference Lua's ipairs returns the same iterator function each
            // call; nextvar.lua asserts this identity). Lazily allocated.
            Builtin* m_ipairs_iter{nullptr};

            // --- debug library support ---
            // A call-frame record: one per Lua closure call + the main chunk.
            // Builtins are NOT pushed (they run in C++); level 1 from a debug
            // builtin = the Lua function that called it.
            struct FrameInfo {
                std::shared_ptr<ChunkOwner> chunk; // keeps the executing AST alive
                LuaValue     func;        // the closure (or nil for the main chunk)
                Environment* env;         // the frame's local scope
                std::size_t  cur_off{0};  // source offset of the current statement
                std::size_t  call_off{0}; // source offset of the call site
                std::string  name;        // call-site name (e.g. "f"), or ""
                std::string  namewhat;    // "local"/"field"/"global"/"method"/"hook"/""
                std::string  source;      // chunk source name (e.g. "filename" or "?")
                const std::string* source_text{nullptr}; // chunk source text
                bool         suppress_return{false}; // tail-call: no return hook
                Prototype*   proto{nullptr}; // non-null for VM bytecode frames
                std::size_t  cur_line{0};    // VM current line (proto->lines)
                std::uint64_t vm_frame_id{0}; // matches VMFrame::id for VM frames
                std::uint64_t info_id{0};     // globally unique debug entry id
                Thread*      owner_thread{nullptr}; // coroutine owning this frame
                bool         is_c_frame{false}; // synthetic C boundary frame (e.g. __close)
            };
            // Set the current chunk's source text + name (for currentline and
            // source/short_src in debug.getinfo). Called by State before run()
            // and by load()/dofile().
            void set_debug_source(std::string text, std::string name)
            { m_source_text = std::move(text); m_source = std::move(name); }
            // The call-frame stack (read-only view for debug.getinfo/getlocal/
            // traceback). Level 0 = the debug builtin itself is NOT in here
            // (builtins don't push frames); level 1 from a debug builtin =
            // m_frames.back() (the Lua function that called it).
            const std::vector<FrameInfo>& frames() const noexcept { return m_frames; }
            // Parked frames of a suspended coroutine (nullptr if none parked).
            const std::vector<FrameInfo>* suspended_frames_for(const Thread* th) const noexcept
            {
                auto it = m_suspended_frames.find(const_cast<Thread*>(th));
                return it == m_suspended_frames.end() ? nullptr : &it->second;
            }
            // Convert a byte offset to a 1-based line number via the retained
            // source text. Returns 0 if no source text was set.
            std::size_t offset_to_line(std::size_t off) const noexcept;
            // Upvalue info for a FuncBody: the ordered list of free-
            // variable names + whether globals are referenced. Returns nullptr
            // if the FuncBody has no recorded info (shouldn't happen for any
            // closure actually in flight).
            const UpvalueInfo* upvalue_info(const Closure* closure) const noexcept
            {
                if (!closure || !closure->chunk) return nullptr;
                const auto& values = closure->chunk->free_variables;
                auto it = values.find(closure->body);
                return it == values.end() ? nullptr : &it->second;
            }
            // Eagerly build a closure's upvalue cell vector. Called at closure
            // BIRTH (not lazily on first debug access) so each cell resolves
            // against the Environment's vars map AS IT IS at birth: a closure
            // created before a shadowing `local x` in the same block captures
            // the OUTER x (Lua §3.3.7 — a local is in scope only after its
            // declaration). Idempotent (no-op if already built); the debug
            // library delegates here.
            void materialize_upvalues(Closure* clo);
            // Find/create the shared UpValCell for `name` reachable from `env`.
            // The first scope in the parent chain that DECLARES `name` owns the
            // cell; sibling closures get the same cell via upval_cache. Returns
            // nullptr for a global (name not declared anywhere).
            UpValCell* shared_upval(Environment* env, const std::string& name);

            // --- debug hooks ---
            // The ACTIVE hook (main thread's, or the running coroutine's).
            // debug.sethook/gethook read/write this; corolib swaps it on
            // resume/yield so each coroutine carries its own hook.
            HookState m_hook;
            // Re-entrancy guard: >0 means we're inside a hook callback, so
            // suppress further hook firing (model on m_gc_depth).
            int       m_hook_depth{0};
            // True while the hook closure is being invoked. call_value checks
            // this to set namewhat="hook" on the hook closure's own frame
            // (so debug.getinfo(1).namewhat == "hook" inside a hook).
            bool      m_hook_active{false};
            // Fire a hook event ("call"/"return"/"tail call"/"line"/"count").
            // line >= 0 attaches a line number (line events only). No-op when
            // no hook is installed, the mask bit is clear, or re-entering.
            void fire_hook(const char* event, int line = -1);

            // Format a runtime error with position prefix: renders
            // "source:line: msg" from the error's offset using the current
            // frame's source text. For error()-generated errors (already
            // prefixed), returns the message unchanged. Public so the pcall/
            // xpcall builtins can call it.
            std::string format_runtime_error(const LuaError& e) const;

            // --- Variable-name descriptor for error messages ---
            // Reference Lua produces "attempt to index global 'x' (a nil value)"
            // by reconstructing the variable name from bytecode debug info. The
            // tree-walker reconstructs it from the AST node at the error site.
            enum class NameKind : std::uint8_t {
                None, Global, Local, Upvalue, Field, Method, Metamethod
            };
            struct NameDesc {
                NameKind   kind{NameKind::None};
                std::string name;
                bool is_some() const noexcept { return kind != NameKind::None; }
            };
            // Classify a prefixexp base node for error messages. A Name is
            // resolved to Global/Local/Upvalue via the scope chain; a Field is
            // {Field, name}; a MethodCall is {Method, name}; else None.
            NameDesc describe_prefix(const AstNode& node, Environment* env);
            // Build the named-tier error suffix for an index/call error.
            std::string index_err_msg(const LuaValue& obj, const NameDesc& nd);
            // Named-tier call form: when the call-site's AST node
            // is available, pass a NameDesc so the "attempt to call" error can
            // name the variable ("global 'x'", "field 'y'", etc.).
            ValueVec call_value(const LuaValue& f, ValueVec args, std::size_t off,
                                const NameDesc& nd);
            // Active call-site NameDesc for named-tier call errors.
            // Set by the NameDesc call_value overload before dispatching into
            // the 4-arg form, cleared on return. nullptr = degrade to type-only.
            const NameDesc* m_call_nd{nullptr};
            // Exception-safe scope for m_call_nd: guarantees restoration even
            // when call_value throws and is caught by an outer pcall (manual
            // save/restore left m_call_nd dangling into an unwound stack frame).
            struct NameDescScope {
                Evaluator& ev;
                const NameDesc* prev;
                NameDescScope(Evaluator& e, const NameDesc& nd) noexcept
                    : ev(e), prev(e.m_call_nd) { e.m_call_nd = &nd; }
                ~NameDescScope() { ev.m_call_nd = prev; }
                NameDescScope(const NameDescScope&) = delete;
                NameDescScope& operator=(const NameDescScope&) = delete;
            };

            // The metatable of a table/closure/userdata value, or nullptr.
            Table* metatable_of(const LuaValue& v) noexcept;

        private:
            Heap&          m_heap;
            std::ostream*  m_out;
            Table*         m_G;             // _G: the root _ENV table
            Table*         m_string_mt{nullptr};  // per-type string metatable
            std::size_t    m_depth{0};
            const peg::SourceMap* m_map{nullptr};  // optional, for error locations

            // GC roots: a stack of every active Environment (chunk frame,
            // closure call frames, and block/loop/if scopes). At a statement
            // boundary — the only place gc_step() runs — every live local is
            // bound in some Environment on this stack, so walking each entry's
            // parent chain yields the complete root set. Maintained by EnvGuard
            // (RAII) at every scope entry. A single m_current_env pointer would
            // miss suspended caller frames: when f() calls g(), g's frame
            // parent is g's closure-capture env, NOT f's frame, so f's locals
            // would be invisible without the full stack.
            struct EnvStackEntry {
                Environment* env;
                void* fiber{nullptr};      // physical fiber owning the EnvGuard
                std::uint64_t id{0};       // unique guard id (never by pointer)
            };
            std::vector<EnvStackEntry> m_env_stack;
            std::uint64_t m_next_env_guard_id{0};
            // Self-owned temporary GC root pool (indexed slots with generation
            // counters + free list). Never stores pointers to C++ locals.
            std::vector<RootSlot> m_root_slots;
            std::vector<std::uint32_t> m_root_free;
            std::uint64_t m_next_info_id{0};
            // Re-entrancy guard: >0 means we're inside gc_step() (or running a
            // finalizer), so suppress further triggers.
            int            m_gc_depth{0};

            // The call-frame stack: one entry per Lua closure call +
            // the main chunk. Used by debug.getinfo/getlocal/setlocal/traceback.
            // Builtins are NOT pushed (they run in C++); level 1 from a debug
            // builtin = the Lua function that called it. cur_off is updated as
            // eval_stat walks each statement, for currentline.
            std::vector<FrameInfo> m_frames;
            // Frames belonging to suspended coroutines (keyed by Thread*).
            // Traced in gc_force and pruned by release_thread_roots.
            std::unordered_map<Thread*, std::vector<FrameInfo>> m_suspended_frames;
            ExecBackend    m_exec_backend{ExecBackend::Tree};
            int            m_yield_block_depth{0};
            int            m_c_builtin_depth{0};
            std::size_t    m_resume_depth{0};
            int            m_c_calls{0};
            int            m_error_handler_depth{0};
            const char*    m_c_boundary_name{"pcall"};
            void vm_gc_safe_point(Thread* th, VMState& vm, bool clear_dead_temps, bool force = false);
            bool stress_gc_due() noexcept
            {
                if (m_gc_depth != 0 || m_c_builtin_depth != 0 || m_hook_depth != 0)
                    return false;
                return m_heap.stress_tick();
            }
            static void thread_cleanup_thunk(void* ctx, Thread* th) noexcept;
            // Default source name for the next main run. Each ChunkOwner keeps
            // its own name so closures from earlier runs retain their origin.
            std::string m_source{"?"};
            // The current chunk's source text (for debug.getinfo currentline —
            // byte offsets are mapped to line numbers by counting newlines).
            // Retained for the Evaluator's lifetime so debug can resolve lines
            // at any point. Set by State before run(); load()/dofile() update it.
            std::string m_source_text;
            // Statement/expression evaluation (defined in evaluator.cpp).
            Control  eval_block(const Block&, Environment*);
            // Wraps eval_block so a LuaError carries its position prefix from
            // the throwing frame before that frame's guard pops it, without
            // adding a try/catch scope to call_value's hot recursive frame.
            Control  eval_block_pinned(const Block&, Environment*);
            // Evaluate a Box that holds a Block (the common body-shape: the
            // parser wraps statement blocks in an AstNode variant).
            Control  eval_block_box(const Box& body, Environment* env)
            { return body ? eval_block(get<Block>(*body), env) : Control{}; }
            Control  eval_block_box(const std::optional<Box>& body, Environment* env)
            { return body ? eval_block_box(*body, env) : Control{}; }
            Closure* make_closure(const FuncBody* body, Environment* env,
                                  Table* env_table, bool is_vararg);
            Control  eval_stat(const AstNode&, Environment*);
            ValueVec eval_expr(const AstNode&, Environment*);          // multires
            LuaValue eval_scalar(const AstNode&, Environment*);        // one value
            // VM entry loop (implemented in lua/vm.cpp); runs iteratively on
            // current thread's VMState until its entry frame pops.
            ValueVec call_bytecode(const LuaValue& f, ValueVec args,
                                   std::size_t off, bool tail);

            // Evaluate an explist/arglist: all-but-last produce one value each;
            // the LAST expands via multires if it is a call/method/vararg.
            ValueVec eval_explist(const std::vector<Box>& exprs, Environment* env);

            // Bind/resolve helpers.
            LuaValue lookup(Environment* env, std::string_view name);
            void     assign(Environment* env, std::string_view name,
                            LuaValue v, std::size_t off);

            // Close all <close> locals declared in `env`, in reverse
            // declaration order. Each non-nil/non-false value with a
            // __close metamethod is closed via call_value. Errors propagate
            // (a <close> that errors inside a pcall surfaces to the pcall).
            void close_scope(Environment* env, std::size_t off);

            // Tick the count hook. Called at each statement boundary
            // AND at each loop-iteration top so tight loops still progress.
            inline void tick_count_hook() {
                if ((m_hook.mask & HOOK_COUNT) && ++m_hook.counter >= m_hook.count) {
                    m_hook.counter = 0;
                    fire_hook("count");
                }
            }

            // Assign to an lvalue (Name / Index / Field). Implemented in Step 6
            // for Index/Field; Name goes through assign().
            void assign_target(const AstNode& target, Environment* env,
                               LuaValue v, std::size_t off);

            // Evaluate a Call node: func + args -> result values. `node` is
            // the enclosing Call AST node (for describe_prefix error naming).
            ValueVec eval_call(const Call& c, Environment* env,
                               const AstNode& node);
            // Core MethodCall dispatch: obj:method(args) → obj.method(obj, args).
            // Returns the full result vector. Sets m_call_nd for named-tier
            // errors. Callers handle cur_off and return shaping. Pass tail=true
            // for `return o:m(...)` tail calls.
            ValueVec eval_method_call(const MethodCall& mc, Environment* env,
                                      const AstNode& node, bool tail = false);
            // Table/string indexing by a string key (for Field access and
            // method lookup). Step 6 handles the table store; reads are here.
            LuaValue index_get(const LuaValue& obj, std::string_view key,
                               std::size_t off);
            LuaValue index_get(const LuaValue& obj, const LuaValue& key,
                               std::size_t off);
            // Overloads that accept a NameDesc (from describe_prefix)
            // to produce named-tier error messages ("global 'x' (a nil value)").
            LuaValue index_get(const LuaValue& obj, const LuaValue& key,
                               std::size_t off, const NameDesc& nd);
            LuaValue index_get(const LuaValue& obj, std::string_view key,
                               std::size_t off, const NameDesc& nd);
            // Table store: t[key] = v. Computes the border cache invalidation
            // lazily (# recomputes when needed).
            void index_set(const LuaValue& obj, const LuaValue& key,
                           LuaValue v, std::size_t off);
            void index_set(const LuaValue& obj, std::string_view key,
                           LuaValue v, std::size_t off);
            void index_set(const LuaValue& obj, const LuaValue& key,
                           LuaValue v, std::size_t off, const NameDesc& nd);
            void index_set(const LuaValue& obj, std::string_view key,
                           LuaValue v, std::size_t off, const NameDesc& nd);

            // --- Metatable support ---
            // Metatable-aware type name. For tables/userdata with a
            // string __name in their metatable, returns __name (e.g. "FILE*",
            // "My Type"). For everything else, delegates to the free type_name.
            std::string type_name_meta(const LuaValue& v);
            // Comparison error message: collapses identical types to
            // "two X values", else "X with Y". Uses __name-aware type names.
            std::string compare_error(const LuaValue& a, const LuaValue& b);
            // Look up a metamethod `ev` (e.g. "__add") on v's metatable. Raw
            // lookup (no recursion), returns nil if absent. Allocation-free:
            // builds a temporary LuaKey, not a String object.
            LuaValue getmetamethod(const LuaValue& v, std::string_view ev);
            // For binary ops: Lua checks the left operand's metamethod first,
            // then the right's. Returns the first present, else nil.
            LuaValue getmetamethod_bin(const LuaValue& a, const LuaValue& b,
                                       std::string_view ev);
            // Call a metamethod value and return its first result (nil if it
            // returns nothing). The caller has already verified `mm` is present.
            LuaValue call_metamethod(const LuaValue& mm, ValueVec args,
                                     std::size_t off);
            // Equality/ordering WITH metamethods. raw paths for
            // numbers/strings/nil/bool; __eq (table/closure pairs not raw-equal),
            // __lt, and __le (with the `not (b<a)` fallback via __lt).
            bool eq_meta(const LuaValue& a, const LuaValue& b, std::size_t off);
            bool le_meta(const LuaValue& a, const LuaValue& b, std::size_t off);
            // Lua 5.4 §3.4.3 implicit string-to-number coercion for arithmetic
            // and ordering operators: if `v` is a numeric string AND has no
            // metamethod for `ev` (a string metatable override suppresses
            // coercion — see bwcoercion.lua), return the parsed number. Returns
            // nullopt for non-strings, non-numeric strings, or strings that
            // carry the metamethod. Bitwise operators do NOT call this.
            std::optional<LuaValue>
            coerce_str_number(const LuaValue& v, std::string_view ev) noexcept;

            // RAII guard that pushes a scope onto m_env_stack on construction
            // and pops it on destruction. Install one at every scope entry so
            // the GC root walker can reach the active environment chain at any
            // suspension point.
            struct EnvGuard {
                Evaluator& ev;
                std::uint64_t id{0};
                explicit EnvGuard(Evaluator& e, Environment* next) : ev(e)
                {
                    const std::uint64_t my_id = ++ev.m_next_env_guard_id;
                    ev.m_env_stack.push_back(EnvStackEntry{
                        next, fiber_backend::current_fiber_key(), my_id});
                    id = my_id;
                }
                ~EnvGuard()
                {
                    auto& st = ev.m_env_stack;
                    for (std::size_t i = st.size(); i-- > 0;) {
                        if (st[i].id == id) {
                            st.erase(st.begin() + static_cast<std::ptrdiff_t>(i));
                            break;
                        }
                    }
                }
                EnvGuard(const EnvGuard&) = delete;
                EnvGuard& operator=(const EnvGuard&) = delete;
            };

            // RAII guard for a debug frame (and its m_depth unit when
            // with_depth): removes its own entry by unique info_id on every
            // exit path (never a blind pop_back across coroutine switches).
            struct FrameGuard {
                Evaluator& ev;
                std::uint64_t info_id{0};
                bool with_depth;
                bool armed{true};
                FrameGuard(Evaluator& e, bool depth, std::uint64_t iid) noexcept
                    : ev(e), info_id(iid), with_depth(depth) {}
                void pop() noexcept
                {
                    if (!armed) return;
                    armed = false;
                    ev.erase_frame_info_id(info_id);
                    if (with_depth) --ev.m_depth;
                }
                ~FrameGuard() { pop(); }
                FrameGuard(const FrameGuard&) = delete;
                FrameGuard& operator=(const FrameGuard&) = delete;
            };
        };

    } // namespace lua
} // namespace ys
