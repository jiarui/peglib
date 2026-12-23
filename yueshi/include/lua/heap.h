#pragma once

// yueshi Heap: the single owner of all GC objects + a stop-the-world mark-sweep
// collector. This is the "GC considered at the beginning" layer: every object
// the evaluator allocates lives here, and reclamation is reachability-based
// from a root set the evaluator supplies — never refcounting, so cycles
// (t1.x=t2; t2.x=t1) and escaping closures collect correctly.
//
// Tracing is a single free function, not a vtable: trace(obj, emit) walks an
// object's children and calls emit(child_gc*) for each. The collector marks
// the transitive closure of the roots, then sweeps the intrusive list,
// unlinking/deleting anything still white.
//
// Trigger model: the Evaluator calls Heap::should_collect() at each statement
// boundary and, when true, runs collect(roots) with a root-enumerating
// callback. Collection never happens mid-expression (the Heap cannot self-
// collect — it has no access to the live environment chain — so maybe_collect()
// is a no-op). The threshold doubles after each collect, giving amortized
// O(1) per allocation.

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "lua/value.h"   // GCObject, object types, LuaValue, LuaKey

namespace ys
{
    namespace lua
    {
        class Evaluator;

        class Heap {
        public:
            Heap() = default;
            // Non-copyable: it owns raw object lifetimes.
            Heap(const Heap&) = delete;
            Heap& operator=(const Heap&) = delete;
            // Frees every object still on the intrusive list.
            ~Heap();

            // Typed allocators. Each links the new object into the live list,
            // stamps type/marked, bumps the count, and calls maybe_collect()
            // (which is a no-op until the Evaluator drives a real collection
            // at a statement boundary via collect(roots)).
            // make_string interns short strings (<= MAX_SHORT_LEN): equal short
            // content yields the SAME String* pointer (enables %p identity,
            // short-string ==, and bounds pattern-engine equality cost). Long
            // strings are always fresh allocations.
            String*      make_string(std::string s);
            Table*       make_table();
            Closure*     make_closure(const FuncBody* body, Environment* env,
                                      Table* env_table, bool is_vararg,
                                      std::shared_ptr<ChunkOwner> chunk);
            Closure*     make_bytecode_closure(Prototype* proto);
            Prototype*   make_prototype();
            Builtin*     make_builtin(std::string name, BuiltinFn fn);
            Environment* make_env(Environment* parent);
            // Full userdata: opaque payload + per-object metatable (set by the
            // caller after allocation). The Heap takes ownership of the GCObject
            // shell; the payload's lifetime is governed by its shared_ptr.
            Userdata*    make_userdata(std::shared_ptr<void> payload);
            // Upvalue cell: a shared mutable slot for a captured var.
            UpValCell*   make_upval();
            // Coroutine thread: a separate execution context.
            Thread*      make_thread();

            // Register a builtin function into a target table under `name`.
            void register_builtin(Table* target, const char* name, BuiltinFn fn);

            // Maximum length (in bytes) for a short (interned) string. Matches
            // reference Lua's LUAI_MAXSHORTLEN.
            static constexpr std::size_t MAX_SHORT_LEN = 40;

            // The number of live objects. For tests + diagnostics.
            std::size_t live_count() const noexcept { return m_count; }

            // Approximate bytes-in-use across all live objects. Used by
            // collectgarbage("count") which returns KB. Tracked in each
            // allocator (+sizeof(struct) + payload) and decremented in sweep.
            std::size_t live_bytes() const noexcept { return m_bytes; }

            // --- GC control state ---
            // stop/restart/isrunning: a stopped collector doesn't auto-trigger
            // (gc_step checks gc_running), but explicit collect/step still work.
            bool gc_running() const noexcept { return m_gc_running; }
            void set_gc_running(bool b) noexcept { m_gc_running = b; }
            // pause/stepmul: stored + returned by setpause/setstepmul. The
            // stop-the-world collector uses threshold-doubling, so these are
            // informational (the stop-the-world collector doesn't use them).
            // Defaults match reference Lua (200/200).
            int pause() const noexcept { return m_pause; }
            int set_pause(int v) noexcept { int old = m_pause; m_pause = v; return old; }
            int stepmul() const noexcept { return m_stepmul; }
            int set_stepmul(int v) noexcept { int old = m_stepmul; m_stepmul = v; return old; }
            // GC mode: incremental (default) or generational. Both behave
            // identically in stop-the-world; the label is needed so
            // collectgarbage mode-switching returns the previous-mode string.
            enum class GcMode : std::uint8_t { Incremental, Generational };
            GcMode mode() const noexcept { return m_mode; }
            GcMode set_mode(GcMode m) noexcept { GcMode old = m_mode; m_mode = m; return old; }

            // True when the live count has reached the threshold and a
            // collection is due. The Evaluator calls this at statement
            // boundaries and, if true, runs collect(roots). (The Heap cannot
            // self-collect: it has no access to the live environment chain, so
            // maybe_collect() is a no-op and the Evaluator drives collection.)
            bool should_collect() const noexcept
            { return !m_marking && m_threshold != 0 && m_count >= m_threshold; }

            // A read-only peek at the current threshold (for tests/diagnostics).
            std::size_t threshold() const noexcept { return m_threshold; }

            // The mark-phase visitor handed to a RootFn. Public so external
            // root enumerators (the Evaluator) can name the type.
            struct MarkVisitor {
                Heap& h;
                // Push a single GCObject* root (if non-null) onto the worklist.
                void operator()(GCObject* o) const { if (o) h.push_mark(o); }
                // Push the object (if any) referenced by a value root.
                void operator()(const LuaValue& v) const
                {
                    if (GCObject* o = v.as_gc()) h.push_mark(o);
                }
            };

            // Force a collection now, marking the transitive closure of `roots`.
            // `roots` is called with a visitor and must invoke it once per root
            // GCObject*/LuaValue (the collector's mark phase uses the same
            // visitor). Returns the number of objects swept. Objects with a
            // __gc metamethod that are unreachable are NOT swept this cycle:
            // they are resurrected (marked + traced) and queued on the
            // finalizer list; retrieve them via take_finalizers() and run their
            // __gc, then they die on the NEXT collection. (Lua 5.4 §2.5.)
            template <class RootFn>
            std::size_t collect(RootFn roots)
            {
                m_marking = true;   // suppress self-trigger mid-collect
                // Phase 1 — mark: grey each root, then trace to fixpoint via
                // a worklist. (A simple explicit stack avoids C recursion on
                // deep object graphs.)
                reset_marks();
                for (const auto& e : m_raw_roots) push_mark(e.obj);
                roots(MarkVisitor{*this});
                drain_worklist();
                // Phase 1b — finalizer scan: find unmarked objects whose
                // metatable has a __gc metamethod, resurrect them (mark +
                // trace so their __gc closure survives), and queue them. They
                // are NOT swept this cycle; they die next time if still
                // unreachable. Already-finalized objects are swept normally.
                scan_finalizers();
                // Phase 1c — weak tables: clear entries whose key/value is
                // unmarked. Must run before sweep (which resets marks + frees).
                clear_weak_entries();
                // Phase 2 — sweep: delete unmarked, unlink from list.
                std::size_t swept = sweep();
                (void)swept;
                m_marking = false;
                if (m_count > 0)
                    m_threshold = m_count * 2;   // grow headroom
                else
                    m_threshold = 1024;
                return swept;
            }

            // Take ownership of the finalizer queue populated by collect().
            // Each entry is a {object, __gc-closure} pair the caller must run
            // (the Heap cannot call Lua). The object's `finalized` bit is set
            // at queue time so it won't be re-finalized. Clears the queue.
            struct FinalizerEntry { GCObject* obj; LuaValue metamethod; };
            std::vector<FinalizerEntry> take_finalizers()
            { return std::move(m_finz); }

            // Optional pre-sweep hook run for each Thread right before its
            // native fiber stack and memory are freed. The runtime registers a
            // plain function pointer (no link dependency from heap.cpp to
            // evaluator.cpp); cleared by ~Evaluator() which always runs before
            // ~Heap() because Heap must be constructed first.
            using ThreadCleanupFn = void (*)(void*, Thread*) noexcept;
            void set_thread_cleanup(void* ctx, ThreadCleanupFn fn) noexcept
            { m_thread_cleanup_ctx = ctx; m_thread_cleanup = fn; }

            // --- Diagnostics: quarantine and stress GC (off by default) ---
            // Quarantine: swept objects stay allocated (marked quarantined) for
            // one extra collection instead of being freed immediately, and
            // push_mark aborts with a backtrace on first use-after-free or
            // foreign root pointer. Also tracks live GC pointers in m_live_set
            // so bad root pointers are never dereferenced by the checker.
            bool quarantine_enabled() const noexcept { return m_quarantine_on; }
            void set_quarantine(bool on) noexcept;
            // Stress GC: Evaluator safe points (VM instruction boundaries and
            // outermost tree statement boundaries, with gc_safe/m_gc_depth/
            // m_hook_depth preconditions satisfied) poll stress_tick() and
            // force a collection once every `interval` safe points. Never
            // fires mid-allocation or mid-non-gc-safe-builtin.
            bool gc_stress() const noexcept { return m_gc_stress; }
            void set_gc_stress(bool on) noexcept { m_gc_stress = on; m_stress_counter = 0; }
            void set_stress_interval(std::size_t n) noexcept
            { m_stress_interval = n ? n : 1; m_stress_counter = 0; }
            bool stress_tick() noexcept
            {
                if (!m_gc_stress) return false;
                if (++m_stress_counter < m_stress_interval) return false;
                m_stress_counter = 0;
                return true;
            }
            // Pointer-value membership check (never dereferences p).
            bool owns_object(const GCObject* p) const noexcept;

            // Compile-time GC suppression: Prototype/ProtoBuilder build trees
            // of raw Prototype* pointers that are only linked bottom-up at the
            // end. Compilers must hold GcSuppressGuard for the build window so
            // neither threshold collection nor stress GC collects half-built
            // prototypes/strings mid-fold (documented "no GC during compile").
            bool gc_suppressed() const noexcept { return m_gc_suppress > 0; }
            void suppress_gc() noexcept { ++m_gc_suppress; }
            void unsuppress_gc() noexcept { if (m_gc_suppress > 0) --m_gc_suppress; }
            struct GcSuppressGuard {
                Heap& h;
                explicit GcSuppressGuard(Heap& heap) noexcept : h(heap) { h.suppress_gc(); }
                ~GcSuppressGuard() { h.unsuppress_gc(); }
                GcSuppressGuard(const GcSuppressGuard&) = delete;
                GcSuppressGuard& operator=(const GcSuppressGuard&) = delete;
            };

            // Raw GCObject* pins for non-LuaValue GC objects (Prototype,
            // Environment, UpValCell) held in C++ locals across allocations.
            // Marked unconditionally by Heap::collect alongside caller roots.
            std::uint64_t pin_raw(GCObject* o)
            {
                const std::uint64_t id = ++m_next_raw_id;
                m_raw_roots.push_back(RawRootEntry{o, id});
                return id;
            }
            void unpin_raw(std::uint64_t id) noexcept
            {
                for (auto it = m_raw_roots.begin(); it != m_raw_roots.end(); ++it) {
                    if (it->id == id) { m_raw_roots.erase(it); return; }
                }
            }
            struct RawPinGuard {
                Heap& h;
                std::uint64_t id{0};
                RawPinGuard(Heap& heap, GCObject* o) : h(heap), id(h.pin_raw(o)) {}
                ~RawPinGuard() { h.unpin_raw(id); }
                RawPinGuard(const RawPinGuard&) = delete;
                RawPinGuard& operator=(const RawPinGuard&) = delete;
            };

        private:
            void* m_thread_cleanup_ctx{nullptr};
            ThreadCleanupFn m_thread_cleanup{nullptr};
            bool m_quarantine_on{false};
            bool m_gc_stress{false};
            bool m_stress_in_progress{false};
            std::size_t m_stress_interval{1};
            std::size_t m_stress_counter{0};
            std::vector<GCObject*> m_quarantine;
            std::unordered_set<GCObject*> m_live_set;
            int m_gc_suppress{0};
            struct RawRootEntry { GCObject* obj; std::uint64_t id; };
            std::vector<RawRootEntry> m_raw_roots;
            std::uint64_t m_next_raw_id{0};
            // Marking machinery.

            GCObject*   m_head{nullptr};   // intrusive list of ALL live objects
            std::size_t m_count{0};
            std::size_t m_bytes{0};        // approx bytes-in-use
            std::size_t m_threshold{1024};
            bool        m_marking{false};  // true during collect() to suppress triggers
            // GC control state.
            bool        m_gc_running{true};
            int         m_pause{200};
            int         m_stepmul{200};
            GcMode      m_mode{GcMode::Incremental};

            // The mark worklist (transitive closure frontier).
            std::vector<GCObject*> m_worklist;

            // The finalizer queue: populated by scan_finalizers() with objects
            // that have a __gc metamethod and were unreachable this cycle.
            // The Evaluator drains this via take_finalizers() and runs each
            // __gc(obj). Each entry's obj->finalized is already set.
            std::vector<FinalizerEntry> m_finz;

            // Short-string intern table: maps content -> the canonical String*.
            // The string_view keys borrow each String's data storage (stable:
            // GC objects are heap-allocated and never moved). NOT a GC root —
            // interned strings survive via normal reachability; sweep() prunes
            // entries pointing to about-to-be-freed objects before freeing them.
            std::unordered_map<std::string_view, String*> m_intern;

            void link(GCObject* o, ObjType type) noexcept;
            void free_one(GCObject* o) noexcept;   // cast on type, delete derived
            // Approximate bytes occupied by a live object.
            std::size_t size_of(GCObject* o) noexcept;
            void maybe_collect();
            // Erase intern-table entries whose String* is about to be freed.
            void prune_intern_entry(String* s) noexcept;

            void reset_marks() noexcept;
            void push_mark(GCObject* o) noexcept;   // white->black, enqueue
            void drain_worklist();
            // Walk the live list for unmarked Table/Userdata objects whose
            // metatable has a __gc entry. Resurrect each (mark + trace) and
            // queue it on m_finz with its __gc closure. Already-finalized
            // objects are skipped (they die in sweep this cycle).
            void scan_finalizers();
            // After mark (and finalizer resurrection), before sweep: walk weak
            // tables and remove entries whose key (weak-k) or value (weak-v)
            // is unmarked (about to be swept). Must run before sweep resets the
            // marked bits / frees dead objects.
            void clear_weak_entries();
            std::size_t sweep();
        };

        // trace: enumerate the child GCObject*s of `o`, calling emit(child) for
        // each. Scalars have none; tables yield their value slots' objects;
        // closures yield their env; environments yield parent + varargs +
        // each var's object. (Env.vars keys are strings-by-value, not objects.)
        template <class Emit>
        void trace(GCObject* o, Emit&& emit);

    } // namespace lua
} // namespace ys
