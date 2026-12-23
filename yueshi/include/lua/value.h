#pragma once

// Value model: by-value scalars (nil/bool/int/float) + Heap-owned GC objects.
// GC references are non-owning aliases; closures separately share their AST owner.

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace ys
{
    namespace lua
    {
        class Evaluator;   // forward; builtins receive it by reference
        class Heap;        // forward (heap.h includes value.h)
        struct FuncBody;    // forward (ast.h); a Closure references it, non-owning
        struct ChunkOwner;  // shared owner of a closure's AST and metadata

        // -------------------------------------------------------------------
        // Intrusive GC header. Mirrors reference Lua's GCheader: every
        // collectable object starts with this so the Heap can (a) enumerate all
        // live objects via the intrusive `next` list, (b) dispatch the tracer
        // via `type`, and (c) run a stop-the-world mark-sweep via `marked`.
        // No virtual destructor on purpose: sweep() casts on `type` and deletes
        // the correct derived type, avoiding a vtable per object (matches
        // reference Lua's choice for GC'd objects).
        // -------------------------------------------------------------------
        enum class ObjType : std::uint8_t {
            String, Table, Closure, Builtin, Env, Userdata, UpVal, Thread,
            Prototype
        };

        struct GCObject {
            GCObject* next;     // Heap's intrusive list (the single owner)
            ObjType   type;
            bool      marked;   // black during mark phase; reset by collect/sweep
            // True once __gc has run for this object. Prevents re-
            // finalization: a finalized object that is still unreachable on
            // the NEXT collection is swept without another __gc call.
            bool      finalized{false};
            bool      quarantined{false}; // set when parked in Heap quarantine
        };

        // Forward: LuaValue holds pointers to these; they are defined below,
        // once LuaValue and LuaKey are complete (a pointer to an incomplete type
        // is fine, so the ordering works).
        struct String;
        struct Table;
        struct Closure;
        struct Builtin;
        struct Environment;
        struct Userdata;
        struct UpValCell;
        struct Thread;
        struct Prototype;
        struct VMState;

        inline constexpr std::uint32_t kClosedUpvalueIndex = 0xFFFFFFFFu;

        // -------------------------------------------------------------------
        // LuaValue: the by-value tagged union. Holds NO ownership — object
        // pointers are non-owning (the Heap owns the pointee). All alternatives
        // are scalars or pointers, so LuaValue is trivially copyable and a
        // std::vector<LuaValue> needs no custom move.
        // -------------------------------------------------------------------
        struct LuaValue {
            enum class Tag : std::uint8_t {
                Nil, Bool, Int, Flt, Str, Table, Closure, Builtin, Userdata, Thread
            };
            Tag tag{Tag::Nil};
            union Data {
                bool       b;
                long long  i;
                double     f;
                String*    s;
                Table*     t;
                Closure*   c;
                Builtin*   fn;
                Userdata*  u;
                Thread*    th;
            } d{};   // value-initialized -> zero bytes (well-defined for Nil)

            LuaValue() = default;

            // Factories set the tag and exactly one union member.
            static LuaValue nil()                    { LuaValue v; v.tag = Tag::Nil;                    return v; }
            static LuaValue boolean(bool x)          { LuaValue v; v.tag = Tag::Bool;   v.d.b = x;     return v; }
            static LuaValue integer(long long x)     { LuaValue v; v.tag = Tag::Int;    v.d.i = x;     return v; }
            static LuaValue flt(double x)            { LuaValue v; v.tag = Tag::Flt;    v.d.f = x;     return v; }
            static LuaValue str(String* x)           { LuaValue v; v.tag = Tag::Str;    v.d.s = x;     return v; }
            static LuaValue table(Table* x)          { LuaValue v; v.tag = Tag::Table;  v.d.t = x;     return v; }
            static LuaValue closure(Closure* x)      { LuaValue v; v.tag = Tag::Closure;v.d.c = x;     return v; }
            static LuaValue builtin(Builtin* x)      { LuaValue v; v.tag = Tag::Builtin;v.d.fn = x;    return v; }
            static LuaValue userdata(Userdata* x)    { LuaValue v; v.tag = Tag::Userdata; v.d.u = x;   return v; }
            static LuaValue thread(Thread* x)        { LuaValue v; v.tag = Tag::Thread;   v.d.th = x; return v; }
            // Reconstruct a value from a raw GCObject* (inverse of as_gc).
            // Defined out-of-line after the object structs are complete.
            static LuaValue from_gc(GCObject* o) noexcept;

            bool is_nil() const noexcept      { return tag == Tag::Nil; }
            bool is_bool() const noexcept     { return tag == Tag::Bool; }
            bool is_int() const noexcept      { return tag == Tag::Int; }
            bool is_flt() const noexcept      { return tag == Tag::Flt; }
            bool is_number() const noexcept   { return is_int() || is_flt(); }
            bool is_str() const noexcept      { return tag == Tag::Str; }
            bool is_table() const noexcept    { return tag == Tag::Table; }
            bool is_closure() const noexcept  { return tag == Tag::Closure; }
            bool is_builtin() const noexcept  { return tag == Tag::Builtin; }
            bool is_userdata() const noexcept { return tag == Tag::Userdata; }
            bool is_thread() const noexcept  { return tag == Tag::Thread; }
            bool is_callable() const noexcept { return is_closure() || is_builtin(); }

            bool       as_bool() const noexcept     { return d.b; }
            long long  as_int() const noexcept      { return d.i; }
            double     as_flt() const noexcept      { return d.f; }
            String*    as_str() const noexcept      { return d.s; }
            Table*     as_table() const noexcept    { return d.t; }
            Closure*   as_closure() const noexcept  { return d.c; }
            Builtin*   as_builtin() const noexcept  { return d.fn; }
            Userdata*  as_userdata() const noexcept { return d.u; }
            Thread*    as_thread() const noexcept   { return d.th; }

            // If this value holds a GC object, return its GCObject* (for the
            // tracer); otherwise nullptr. Scalars are never traced.
            GCObject* as_gc() const noexcept;

            // Lua truthiness: only nil and false are falsy. (0/"" are truthy.)
            bool truthy() const noexcept
            {
                return !(is_nil() || (is_bool() && !d.b));
            }
        };

        using ValueVec = std::vector<LuaValue>;

        // -------------------------------------------------------------------
        // LuaKey: the hashable subset of a LuaValue, normalized. Integral floats
        // collapse to Int (so t[1] and t[1.0] share a slot); NaN is rejected at
        // insertion. Object values (table/closure/builtin) hash by identity
        // (their GCObject* pointer) — reference Lua permits them as keys.
        // -------------------------------------------------------------------
        struct LuaKey {
            enum class K : std::uint8_t { Int, Flt, Str, Bool, Ptr };
            K k{K::Int};
            long long   i{0};
            double      f{0.0};
            std::string s;
            bool        b{false};
            GCObject*   ptr{nullptr};

            LuaKey() = default;
        };

        // Factory helpers for the common LuaKey construction idiom.
        inline LuaKey str_key(std::string_view s) {
            LuaKey k; k.k = LuaKey::K::Str; k.s = s; return k;
        }
        inline LuaKey int_key(long long i) {
            LuaKey k; k.k = LuaKey::K::Int; k.i = i; return k;
        }

        bool operator==(const LuaKey& a, const LuaKey& b) noexcept;
        inline bool operator!=(const LuaKey& a, const LuaKey& b) noexcept { return !(a == b); }

        // Normalize a value to a key. Returns false (and leaves `out` untouched)
        // for nil and NaN, which cannot be table keys. Defined in heap.cpp.
        bool to_key(const LuaValue& v, LuaKey& out) noexcept;

    } // namespace lua
} // namespace ys

// std::hash<LuaKey> specialization — MUST be complete BEFORE the Table struct
// is defined, because std::unordered_map<LuaKey,_> (a Table member) requires
// a complete hash type at instantiation. Declared in namespace std as the
// standard requires.
namespace std
{
    template <>
    struct hash<ys::lua::LuaKey> {
        std::size_t operator()(const ys::lua::LuaKey& key) const noexcept
        {
            using K = ys::lua::LuaKey::K;
            // A Tag integral + a member hash, folded boost-style. The tag is
            // mixed in so distinct kinds never collide.
            std::size_t h = std::hash<unsigned>{}(static_cast<unsigned>(key.k));
            auto fold = [&](std::size_t x) {
                h ^= x + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            };
            switch (key.k) {
            case K::Int:  fold(std::hash<long long>{}(key.i));    break;
            case K::Flt:  fold(std::hash<double>{}(key.f));       break;
            case K::Str:  fold(std::hash<std::string>{}(key.s));  break;
            case K::Bool: fold(std::hash<bool>{}(key.b));         break;
            case K::Ptr:  fold(std::hash<const void*>{}(key.ptr)); break;
            }
            return h;
        }
    };
} // namespace std

namespace ys
{
    namespace lua
    {

        // -------------------------------------------------------------------
        // Object types. All derive GCObject and are Heap-owned. Their ctors
        // value-initialize the base (GCObject{}) so members start zeroed; the
        // Heap's allocator then stamps next/type/marked.
        // -------------------------------------------------------------------
        using BuiltinFn = ValueVec (*)(Evaluator&, ValueVec);

        struct String : GCObject {
            std::string data;
            explicit String(std::string d) : GCObject{}, data(std::move(d)) {}
        };

        struct Table : GCObject {
            std::unordered_map<LuaKey, LuaValue> hash;
            // Per-table metatable (Lua 5.4 §2.4). Non-owning: the Heap owns it
            // like every other GC object. Traced in heap.cpp trace(). nil in
            // the common case; populated by setmetatable().
            Table* metatable{nullptr};
            // Last key removed via t[k] = nil. next() consults this to resume
            // iteration after the current key is erased mid-traversal (Lua 5.4
            // allows clearing existing fields during pairs).
            // Set by index_set on erase; cleared on the next successful next().
            std::optional<LuaKey> last_removed;
            Table() : GCObject{} {}
        };

        struct Closure : GCObject {
            const FuncBody* body;   // non-owning; null for bytecode closures
            std::shared_ptr<ChunkOwner> chunk;
            Environment*    env;    // non-owning; null for bytecode closures
            Table*          env_table;   // tree _ENV; bytecode uses _ENV upvalue
            bool            is_vararg;
            Table*          metatable{nullptr};
            // Upvalue cells: materialized at closure birth for bytecode
            // closures (and for tree closures on debug access). Index 0 = _ENV
            // when present.
            std::vector<UpValCell*> upvalues;
            Prototype*      proto{nullptr}; // non-null selects bytecode backend
            Closure(const FuncBody* b, Environment* e, Table* et, bool v,
                    std::shared_ptr<ChunkOwner> c)
                : GCObject{}, body(b), chunk(std::move(c)), env(e),
                  env_table(et), is_vararg(v) {}
            explicit Closure(Prototype* p);
        };

        struct Builtin : GCObject {
            std::string name;
            BuiltinFn   fn;
            // GC objects the builtin keeps alive (the thread of a
            // coroutine.wrap function). The collector traces this list; a
            // reference held only in C++ (a static map, say) is invisible to
            // it, and a collection while the coroutine is suspended would
            // free the thread and its stack under the wrap function.
            std::vector<LuaValue> refs;
            // True for C builtins that are transparent to coroutine.yield
            // across their nested Lua calls (coroutine.yield itself, pcall,
            // xpcall). Default false blocks yield inside callbacks driven by
            // C++ iterators/sorts (matching reference C-call boundaries).
            bool yieldable{false};
            // True for C builtins audited to keep their C++-local LuaValues
            // GC-rooted across nested Lua calls (pins their ValueVec args),
            // so VM automatic GC safe points may run inside them.
            bool gc_safe{false};
            Builtin(std::string n, BuiltinFn f) : GCObject{}, name(std::move(n)), fn(f) {}
        };

        // Full userdata: an opaque GC object with a type-erased payload + a
        // per-object metatable. The payload is a shared_ptr<void> so multiple
        // references (e.g. io.input() returning the current default handle)
        // alias the same underlying resource, and so the dtor (run by sweep)
        // cleans up the C++ resource deterministically from the GC's perspective.
        // Every userdata carries its own metatable pointer (like Table does).
        struct Userdata : GCObject {
            std::shared_ptr<void> payload;
            Table*                metatable{nullptr};
            explicit Userdata(std::shared_ptr<void> p) : GCObject{}, payload(std::move(p)) {}
        };

        // Upvalue cell: shared mutable slot for a captured var. Open = aliases
        // an env var; closed = holds its own value. GC traces the held value.
        struct UpValCell : GCObject {
            LuaValue value;                 // the current value (closed)
            Environment* open_env{nullptr}; // tree open: env holding the var
            std::string  open_name;         // tree open: the var's name
            Thread*      open_thread{nullptr}; // VM open: thread owning stack
            std::uint32_t open_index{kClosedUpvalueIndex}; // VM abs stack index
            // Cached identity wrapper for debug.upvalueid (a Userdata whose
            // payload is this cell's pointer). Created once on first id
            // request so equal cells yield equal ids. GC-traced via the cell.
            Userdata* id_wrap{nullptr};
            UpValCell() : GCObject{} {}
        };

        // Debug hook state: the hook function + a bitmask of which
        // events to fire (HOOK_CALL/RETURN/LINE/COUNT) + the count interval.
        // Stored per-thread (Thread::hook) so each coroutine has its own hook
        // (reference Lua stores the hook on lua_State). The Evaluator holds the
        // ACTIVE hook in m_hook, swapped on coroutine resume/yield.
        struct HookState {
            LuaValue func;            // nil = no hook installed
            int      mask{0};         // bitmask: HOOK_CALL|HOOK_RETURN|HOOK_LINE|HOOK_COUNT
            int      count{0};        // count-hook interval (0 = no count hook)
            int      counter{0};      // instructions since the last count fire
            int      last_line{-1};   // last line a hook fired on (-1 = none yet)
        };
        // Hook mask bits (match Lua's LUA_MASKCALL etc. ordering for clarity).
        inline constexpr int HOOK_CALL   = 1;  // 'c' — function call / tail call
        inline constexpr int HOOK_RETURN = 2;  // 'r' — function return
        inline constexpr int HOOK_LINE   = 4;  // 'l' — line execution
        inline constexpr int HOOK_COUNT  = 8;  // count — every N instructions

        // A coroutine thread: a separate native stack (ucontext or Win32 fiber)
        // running the evaluator. status: suspended/running/normal/dead.
        // resume_args/yield_args are the value handoff slots between resume
        // and yield. The GC traces the func + entry env + handoff values.
        enum class ThreadStatus : std::uint8_t {
            Suspended, Normal, Running, Dead
        };
        struct Thread : GCObject {
            LuaValue      func;            // the body closure
            ThreadStatus  status{ThreadStatus::Suspended};
            ValueVec      resume_args;     // args passed to the next resume
            ValueVec      yield_args;      // values passed to yield
            ValueVec      return_vals;     // the body's final return values
            std::string   error_msg;       // if the body errored
            bool          errored{false};
            // Error object from the death error (preserves non-string error()
            // values for resume and the first coroutine.close afterwards).
            LuaValue      error_obj{LuaValue::nil()};
            bool          error_from_error{false};
            bool          error_has_pending{false};
            // Active resume-chain parent while this thread is running nested
            // inside another coroutine (traced by GC so suspended ancestors on
            // the resume chain are never collected mid-chain).
            Thread*       resumer_thread{nullptr};
            // Base index in Evaluator::m_frames of this thread's frames for
            // the current resume segment; per-thread C-yield-block depth.
            std::size_t   frame_stack_base{0};
            // Per-thread execution scalar/pointer state (saved on yield and
            // restored on resume as one struct, never as parallel hand lists).
            struct ExecContext {
                std::size_t depth{0};
                int         yield_block{0};
                int         c_unsafe{0};
                int         c_calls{0};
                int         error_handler_depth{0};
                int         hook_depth{0};
                bool        hook_active{false};
                const char* c_boundary_name{"pcall"};
                const void* call_nd{nullptr};
                Builtin*    current_builtin{nullptr};
            };
            ExecContext   saved_exec;
            // Cooperative coroutine.close state (set before switching into a
            // suspended coroutine so its yield point unwinds via C++ RAII).
            bool          closing{false};
            bool          close_has_err{false};
            LuaValue      close_err_obj{LuaValue::nil()};
            std::string   close_err_msg;
            bool          close_err_from_error{false};
            std::string   close_err_pos;
            // Physical native fiber/stack identity for this thread (set on
            // first switch for coroutines, at construction for main thread).
            void*         fiber_key{nullptr};
            // Per-thread debug hook. On resume the Evaluator loads this
            // into m_hook; on yield it writes m_hook back. Independent of the
            // main thread's hook (db.lua asserts gethook() on main returns nil
            // while gethook(co) returns the coroutine's hook).
            HookState     hook;
            // Native fiber context + stack (allocated lazily on first resume).
            // Managed only through fiber_backend; opaque here so value.h stays
            // free of platform headers.
            void*         fiber_ctx{nullptr};   // fiber_backend control block
            void*         fiber_stack{nullptr}; // POSIX stack buffer (null on Windows)
            std::size_t   fiber_stack_size{0};  // allocated POSIX stack bytes (0 on Windows)
            // Context of the currently active resume call. Set by
            // fiber_backend::switch_to before entering this fiber and cleared
            // when switch_to returns on the resumer side. Per-thread so nested
            // coroutine resumes never clobber each other's resumer.
            void*         resumer_ctx{nullptr};
            bool          fiber_started{false};
            Evaluator*    owner_ev{nullptr};
            // Register VM state (stack/frames/varargs/open upvalues). Created
            // lazily on first bytecode call on this thread; complete type in
            // lua/vm.h, destroyed in Thread::~Thread() (heap.cpp).
            std::unique_ptr<VMState> vm;
            Thread();
            ~Thread();
        };

        // A scope is itself a GC object: a closure can escape its defining frame
        // (`return function() return x end`), so a scope's lifetime is not the
        // C stack frame. Making Environment traceable (vars + parent + varargs)
        // is what lets escaping AND cyclic env<->closure pairs be collected.
        struct Environment : GCObject {
            Environment* parent;                        // non-owning
            Table*       env_table;                     // _ENV for this scope
            std::unordered_map<std::string, LuaValue> vars;
            std::unordered_set<std::string> consts;     // <const> enforcement
            std::vector<LuaValue> varargs;              // '...' for this frame
            // Declaration order of locals: debug.getlocal/setlocal
            // index locals 1, 2, ... by declaration order. Params come first
            // (bound at call entry), then locals as they're declared. A name
            // re-declared in the same scope gets a new index (shadows).
            std::vector<std::string> var_order;
            // Upvalue cell cache: maps a var name to the shared UpValCell
            // for that var in this scope. Two sibling closures capturing the same
            // var share the cell (so debug.upvalueid returns equal ids). Lazily
            // populated by the debug library on first upvalue access.
            std::unordered_map<std::string, UpValCell*> upval_cache;
            // <close> locals in this scope, in declaration order. Closed in
            // REVERSE order at scope exit. A name appears here at most
            // once; the value bound at close time is read from vars.
            std::vector<std::string> close_vars;
            // True if this Environment is a function frame that OWNS varargs
            // (even if empty — a vararg function called with 0 extra args has
            // has_varargs=true but varargs.size()==0). Block scopes are NOT
            // frames; '...' in a nested block resolves via the parent chain
            // to the nearest frame. Without this flag we couldn't distinguish
            // "0 varargs at this frame" from "not a frame, inherit upstream".
            bool has_varargs{false};
            explicit Environment(Environment* p)
                : GCObject{}, parent(p),
                  env_table(p ? p->env_table : nullptr) {}
        };

        // as_gc: defined here, after all four object types are complete (the
        // static_casts need the derived types to confirm the base relationship).
        inline GCObject* LuaValue::as_gc() const noexcept
        {
            switch (tag) {
            case Tag::Str:      return static_cast<GCObject*>(d.s);
            case Tag::Table:    return static_cast<GCObject*>(d.t);
            case Tag::Closure:  return static_cast<GCObject*>(d.c);
            case Tag::Builtin:  return static_cast<GCObject*>(d.fn);
            case Tag::Userdata: return static_cast<GCObject*>(d.u);
            case Tag::Thread:   return static_cast<GCObject*>(d.th);
            default:            return nullptr;
            }
        }

        // from_gc: the inverse of as_gc — reconstruct a LuaValue from a raw
        // GCObject* by inspecting its type tag. Used by the finalizer runner
        // to rebuild the `obj` argument passed to __gc.
        inline LuaValue LuaValue::from_gc(GCObject* o) noexcept
        {
            switch (o->type) {
            case ObjType::String:    return LuaValue::str(static_cast<String*>(o));
            case ObjType::Table:     return LuaValue::table(static_cast<Table*>(o));
            case ObjType::Closure:   return LuaValue::closure(static_cast<Closure*>(o));
            case ObjType::Builtin:   return LuaValue::builtin(static_cast<Builtin*>(o));
            case ObjType::Userdata:  return LuaValue::userdata(static_cast<Userdata*>(o));
            case ObjType::Thread:    return LuaValue::thread(static_cast<Thread*>(o));
            case ObjType::Env:       return LuaValue::nil();  // not a first-class value
            case ObjType::UpVal:     return LuaValue::nil();  // not a first-class value
            case ObjType::Prototype: return LuaValue::nil();  // not a first-class value
            }
            return LuaValue::nil();
        }

    } // namespace lua
} // namespace ys
