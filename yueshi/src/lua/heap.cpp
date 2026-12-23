#include "lua/heap.h"

#include <cstdio>
#include <cstdlib>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include "lua/ast.h"   // FuncBody (Closure references it by pointer)
#include "lua/fiber_backend.h"
#include "lua/prototype.h"
#include "lua/vm.h"

namespace ys
{
    namespace lua
    {
        Thread::Thread() : GCObject{} {}

        Closure::Closure(Prototype* p)
            : GCObject{}, body(nullptr), chunk(nullptr), env(nullptr),
              env_table(nullptr), is_vararg(p && p->is_vararg),
              metatable(nullptr), proto(p) {}

        Thread::~Thread()
        {
            fiber_backend::destroy(*this);
        }

        // -------------------------------------------------------------------
        // Lifetime + intrusive list management
        // -------------------------------------------------------------------
        Heap::~Heap()
        {
            m_gc_stress = false;
            for (GCObject* q : m_quarantine) free_one(q);
            m_quarantine.clear();
            m_live_set.clear();
            GCObject* cur = m_head;
            while (cur) {
                GCObject* nxt = cur->next;
                if (cur->type == ObjType::Thread && m_thread_cleanup)
                    m_thread_cleanup(m_thread_cleanup_ctx, static_cast<Thread*>(cur));
                free_one(cur);
                cur = nxt;
            }
            m_head = nullptr;
            m_count = 0;
            m_bytes = 0;
        }

        void Heap::set_quarantine(bool on) noexcept
        {
            if (on == m_quarantine_on) return;
            if (!on) {
                for (GCObject* q : m_quarantine) free_one(q);
                m_quarantine.clear();
                m_live_set.clear();
            } else {
                m_live_set.clear();
                for (GCObject* o = m_head; o; o = o->next)
                    m_live_set.insert(o);
            }
            m_quarantine_on = on;
        }

        bool Heap::owns_object(const GCObject* p) const noexcept
        {
            if (!p) return false;
            if (m_quarantine_on)
                return m_live_set.find(const_cast<GCObject*>(p)) != m_live_set.end();
            for (GCObject* o = m_head; o; o = o->next)
                if (o == p) return true;
            return false;
        }

        // free_one is a non-template helper in the .cpp; it casts on `type` and
        // deletes the correct derived type. (No virtual destructor on GCObject,
        // matching reference Lua's GC-object choice and avoiding a vtable per
        // object. If you add an object type, add its case here.)
        void Heap::free_one(GCObject* o) noexcept
        {
            switch (o->type) {
            case ObjType::String:    delete static_cast<String*>(o);      break;
            case ObjType::Table:     delete static_cast<Table*>(o);       break;
            case ObjType::Closure:   delete static_cast<Closure*>(o);     break;
            case ObjType::Builtin:   delete static_cast<Builtin*>(o);     break;
            case ObjType::Env:       delete static_cast<Environment*>(o); break;
            case ObjType::Userdata:  delete static_cast<Userdata*>(o);    break;
            case ObjType::UpVal:     delete static_cast<UpValCell*>(o);   break;
            case ObjType::Thread:    delete static_cast<Thread*>(o);     break;
            case ObjType::Prototype: delete static_cast<Prototype*>(o);  break;
            }
        }

        void Heap::link(GCObject* o, ObjType type) noexcept
        {
            o->type   = type;
            o->marked = false;
            o->quarantined = false;
            o->next   = m_head;
            m_head    = o;
            ++m_count;
            m_bytes += size_of(o);
            if (m_quarantine_on) m_live_set.insert(o);
        }

        // Approximate the bytes occupied by a live object, by type. Used by
        // link() (add) and sweep() (subtract) to maintain m_bytes for
        // collectgarbage("count"). Payload-aware for String/Thread/Table.
        std::size_t Heap::size_of(GCObject* o) noexcept
        {
            switch (o->type) {
            case ObjType::String: {
                auto* s = static_cast<String*>(o);
                return sizeof(String) + s->data.size() + 1;
            }
            case ObjType::Table: {
                // Table has a hash map; approximate its bucket overhead. The
                // std::unordered_map itself manages separate heap nodes per
                // entry (not tracked here — this is a coarse estimate).
                return sizeof(Table);
            }
            case ObjType::Closure:   return sizeof(Closure);
            case ObjType::Builtin:   return sizeof(Builtin);
            case ObjType::Env:       return sizeof(Environment);
            case ObjType::Userdata:  return sizeof(Userdata);
            case ObjType::UpVal:     return sizeof(UpValCell);
            case ObjType::Prototype: {
                auto* p = static_cast<Prototype*>(o);
                return sizeof(Prototype) +
                       p->code.capacity() * sizeof(Instruction) +
                       p->constants.capacity() * sizeof(LuaValue) +
                       p->children.capacity() * sizeof(Prototype*) +
                       p->upvalues.capacity() * sizeof(UpvalueDesc) +
                       p->locals.capacity() * sizeof(LocalDebug) +
                       p->lines.capacity() * sizeof(std::uint32_t);
            }
            case ObjType::Thread: {
                auto* th = static_cast<Thread*>(o);
                std::size_t vm_bytes = 0;
                if (th->vm)
                    vm_bytes = th->vm->stack.capacity() * sizeof(LuaValue) +
                               th->vm->vararg_pool.capacity() * sizeof(LuaValue) +
                               th->vm->frames.capacity() * sizeof(VMFrame) +
                               th->vm->open_upvalues.capacity() * sizeof(UpValCell*);
                return sizeof(Thread) + th->fiber_stack_size + vm_bytes;
            }
            }
            return sizeof(GCObject);
        }

        // -------------------------------------------------------------------
        // Typed allocators
        // -------------------------------------------------------------------
        // Short strings are interned: equal content returns the SAME String*.
        // Long strings bypass interning (fresh allocation every time).
        String* Heap::make_string(std::string s)
        {
            if (s.size() <= MAX_SHORT_LEN) {
                std::string_view key{s};
                auto it = m_intern.find(key);
                if (it != m_intern.end()) {
                    return it->second;   // canonical short string
                }
                    // Allocate, then insert using the String's own data storage as
                // the key (stable for the object's lifetime).
                auto* o = new String(std::move(s));
                link(o, ObjType::String);
                m_intern.emplace(std::string_view{o->data}, o);
                maybe_collect();
                return o;
            }
            auto* o = new String(std::move(s));
            link(o, ObjType::String);
            maybe_collect();
            return o;
        }

        Table* Heap::make_table()
        {
            auto* o = new Table();
            link(o, ObjType::Table);
            maybe_collect();
            return o;
        }

        Closure* Heap::make_closure(const FuncBody* body, Environment* env,
                                    Table* env_table, bool is_vararg,
                                    std::shared_ptr<ChunkOwner> chunk)
        {
            auto* o = new Closure(body, env, env_table, is_vararg, std::move(chunk));
            link(o, ObjType::Closure);
            maybe_collect();
            return o;
        }

        Closure* Heap::make_bytecode_closure(Prototype* proto)
        {
            auto* o = new Closure(proto);
            link(o, ObjType::Closure);
            maybe_collect();
            return o;
        }

        Prototype* Heap::make_prototype()
        {
            auto* o = new Prototype();
            link(o, ObjType::Prototype);
            maybe_collect();
            return o;
        }

        Builtin* Heap::make_builtin(std::string name, BuiltinFn fn)
        {
            auto* o = new Builtin(std::move(name), fn);
            link(o, ObjType::Builtin);
            return o;
        }

        Environment* Heap::make_env(Environment* parent)
        {
            auto* o = new Environment(parent);
            link(o, ObjType::Env);
            maybe_collect();
            return o;
        }

        Userdata* Heap::make_userdata(std::shared_ptr<void> payload)
        {
            auto* o = new Userdata(std::move(payload));
            link(o, ObjType::Userdata);
            maybe_collect();
            return o;
        }

        UpValCell* Heap::make_upval()
        {
            auto* o = new UpValCell();
            link(o, ObjType::UpVal);
            maybe_collect();
            return o;
        }

        Thread* Heap::make_thread()
        {
            auto* o = new Thread();
            link(o, ObjType::Thread);
            maybe_collect();
            return o;
        }

        void Heap::register_builtin(Table* target, const char* name, BuiltinFn fn)
        {
            Builtin* b = make_builtin(name, fn);
            target->hash[str_key(name)] = LuaValue::builtin(b);
        }

        // -------------------------------------------------------------------
        // Trigger: the Heap cannot self-collect (it has no access to the live
        // environment chain), so maybe_collect() is intentionally a no-op.
        // The Evaluator drives collection at statement boundaries: it calls
        // should_collect() and, when true, runs collect(roots) with a real
        // root-enumerating callback.
        // -------------------------------------------------------------------
        void Heap::maybe_collect()
        {
            // Intentionally empty. Kept as a call site in the allocators so
            // that the allocation cost model (count++ then check) is explicit;
            // the actual decision lives in should_collect(), polled by the
            // evaluator between statements.
        }

        // Erase a short-string intern entry before its String is freed. Called
        // from sweep() for every unmarked String. The string_view key borrows
        // the String's data, which is still valid at this point (free_one
        // happens immediately after).
        void Heap::prune_intern_entry(String* s) noexcept
        {
            if (s->data.size() <= MAX_SHORT_LEN)
                m_intern.erase(std::string_view{s->data});
        }

        // -------------------------------------------------------------------
        // Mark phase
        // -------------------------------------------------------------------
        void Heap::reset_marks() noexcept
        {
            for (GCObject* o = m_head; o; o = o->next) o->marked = false;
        }

        namespace { thread_local GCObject* t_trace_parent = nullptr; }

        void Heap::push_mark(GCObject* o) noexcept
        {
            if (m_quarantine_on && o) {
                if (m_live_set.find(o) == m_live_set.end()) {
                    // Never dereference o unless it is a known quarantined object.
                    bool is_quarantined = false;
                    for (GCObject* q : m_quarantine) {
                        if (q == o) { is_quarantined = true; break; }
                    }
                    std::fprintf(stderr,
                        "[GC-UAF] push_mark on %s object %p (not a live Heap object)\n",
                        is_quarantined ? "QUARANTINED (reclaimed)" : "FOREIGN/dangling",
                        static_cast<void*>(o));
                    if (t_trace_parent && m_live_set.find(t_trace_parent) != m_live_set.end())
                        std::fprintf(stderr, "  referenced from live parent=%p type=%d\n",
                                     static_cast<void*>(t_trace_parent),
                                     static_cast<int>(t_trace_parent->type));
                    if (t_trace_parent && m_live_set.find(t_trace_parent) != m_live_set.end()) {
                        if (t_trace_parent->type == ObjType::Table) {
                            auto* t = static_cast<Table*>(t_trace_parent);
                            std::fprintf(stderr, "  parent Table hash=%zu mt=%p\n",
                                         t->hash.size(), static_cast<void*>(t->metatable));
                            int shown = 0;
                            for (const auto& kv : t->hash) {
                                bool mk = (kv.first.k == LuaKey::K::Ptr && kv.first.ptr == o);
                                bool mv_hit = (kv.second.as_gc() == o);
                                if (mk || mv_hit)
                                    std::fprintf(stderr, "  MATCH key_ptr=%d val=%d val_tag=%d\n",
                                                 (int)mk, (int)mv_hit, (int)kv.second.tag);
                            }
                            if (t->metatable == reinterpret_cast<Table*>(o))
                                std::fprintf(stderr, "  MATCH metatable\n");
                            std::fprintf(stderr, "  parent str keys:");
                            for (const auto& kv : t->hash) {
                                if (kv.first.k == LuaKey::K::Str && shown++ < 20)
                                    std::fprintf(stderr, " '%s'", kv.first.s.c_str());
                            }
                            std::fprintf(stderr, "\n");
                        } else if (t_trace_parent->type == ObjType::Thread) {
                            auto* th = static_cast<Thread*>(t_trace_parent);
                            auto in_vec = [&](const char* nm, const ValueVec& vv) {
                                for (std::size_t k = 0; k < vv.size(); ++k)
                                    if (vv[k].as_gc() == o)
                                        std::fprintf(stderr, "  Thread MATCH %s[%zu] tag=%d\n", nm, k, (int)vv[k].tag);
                            };
                            if (th->func.as_gc() == o) std::fprintf(stderr, "  Thread MATCH func\n");
                            if (th->error_obj.as_gc() == o) std::fprintf(stderr, "  Thread MATCH error_obj\n");
                            if (th->close_err_obj.as_gc() == o) std::fprintf(stderr, "  Thread MATCH close_err_obj\n");
                            in_vec("resume_args", th->resume_args);
                            in_vec("yield_args", th->yield_args);
                            in_vec("return_vals", th->return_vals);
                            if (th->vm) {
                                std::fprintf(stderr, "  th->vm top=%zu stack.size=%zu frames=%zu status=%d\n",
                                             th->vm->top, th->vm->stack.size(), th->vm->frames.size(),
                                             (int)th->status);
                                for (std::size_t k = 0; k < th->vm->stack.size(); ++k)
                                    if (th->vm->stack[k].as_gc() == o)
                                        std::fprintf(stderr, "  Thread MATCH vm.stack[%zu] (in_top=%d)\n",
                                                     k, (int)(k < th->vm->top));
                                for (std::size_t k = 0; k < th->vm->vararg_pool.size(); ++k)
                                    if (th->vm->vararg_pool[k].as_gc() == o)
                                        std::fprintf(stderr, "  Thread MATCH vararg_pool[%zu]\n", k);
                            }
                        }
                        std::fprintf(stderr, "  quarantine_len=%zu live=%zu\n",
                                     m_quarantine.size(), m_live_set.size());
                    }
                    if (is_quarantined) {
                        std::fprintf(stderr, "  reclaimed object type=%d\n",
                                     static_cast<int>(o->type));
                        if (o->type == ObjType::Table) {
                            auto* ot = static_cast<Table*>(o);
                            std::fprintf(stderr, "  reclaimed Table hash_size=%zu mt=%p keys:",
                                         ot->hash.size(), static_cast<void*>(ot->metatable));
                            int os = 0;
                            for (const auto& kv : ot->hash) {
                                if (kv.first.k == LuaKey::K::Str && os++ < 15)
                                    std::fprintf(stderr, " '%s'", kv.first.s.c_str());
                                else if (kv.first.k == LuaKey::K::Int && os++ < 15)
                                    std::fprintf(stderr, " [%lld]", kv.first.i);
                            }
                            std::fprintf(stderr, "\n");
                        }
                    }
                    if (t_trace_parent && t_trace_parent->type == ObjType::Thread) {
                        auto* th = static_cast<Thread*>(t_trace_parent);
                        if (th->vm) {
                            for (std::size_t k = 0; k < th->vm->frames.size(); ++k) {
                                const auto& f = th->vm->frames[k];
                                std::uint32_t last_ins = (f.pc > 0 && f.pc <= f.proto->code.size())
                                    ? static_cast<std::uint32_t>(f.proto->code[f.pc - 1]) : 0;
                                std::fprintf(stderr,
                                    "  frame[%zu] base=%u func_slot=%u f.top=%u max_stack=%u pc=%u last_ins=%08x\n",
                                    k, f.base, f.func_slot, f.top,
                                    f.proto ? f.proto->max_stack : 0, f.pc, last_ins);
                            }
                        }
                    }
#if defined(_WIN32)
                    std::fprintf(stderr, "BASE=%llu\n",
                        (unsigned long long)reinterpret_cast<uintptr_t>(GetModuleHandleA(nullptr)));
                    void* bt[32];
                    USHORT n = CaptureStackBackTrace(0, 32, bt, nullptr);
                    for (USHORT i = 0; i < n; ++i)
                        std::fprintf(stderr, "  frame[%u]=%p\n",
                                     static_cast<unsigned>(i), bt[i]);
                    std::fflush(stderr);
#endif
                    std::abort();
                }
            }
            if (o && !o->marked) {
                o->marked = true;
                // A freshly-marked object is reachable again. If it was
                // previously queued for finalization (finalized=true) but is
                // now reachable via normal roots, clear the flag so it can be
                // finalized again if it later becomes unreachable. (Matches
                // reference Lua: resurrection resets the finalize mark.)
                o->finalized = false;
                m_worklist.push_back(o);
            }
        }

        void Heap::drain_worklist()
        {
            while (!m_worklist.empty()) {
                GCObject* o = m_worklist.back();
                m_worklist.pop_back();
                GCObject* prev = t_trace_parent;
                t_trace_parent = o;
                trace(o, MarkVisitor{*this});
                t_trace_parent = prev;
            }
        }

        // Look up "__gc" on an object's metatable (raw, no __index chain).
        // Returns the closure/builtin if found, else nil. Only Table and
        // Userdata carry metatables in the current type set.
        static LuaValue find_gc(Table* mt) noexcept
        {
            if (!mt) return LuaValue::nil();
            LuaKey gck;
            gck.k = LuaKey::K::Str;
            gck.s = "__gc";
            auto it = mt->hash.find(gck);
            if (it == mt->hash.end()) return LuaValue::nil();
            return it->second;
        }

        // Read a table's __mode metamethod and report weak-k / weak-v.
        // __mode is a string: "k" = weak keys, "v" = weak values, "kv" = both.
        // Returns (false,false) when there is no metatable or no __mode.
        static void weak_mode(Table* t, bool& weak_k, bool& weak_v) noexcept
        {
            weak_k = weak_v = false;
            if (!t || !t->metatable) return;
            LuaKey mk = str_key("__mode");
            auto it = t->metatable->hash.find(mk);
            if (it == t->metatable->hash.end()) return;
            if (!it->second.is_str()) return;
            for (char c : it->second.as_str()->data) {
                if (c == 'k') weak_k = true;
                else if (c == 'v') weak_v = true;
            }
        }

        void Heap::scan_finalizers()
        {
            // Each collect cycle repopulates the queue. If a previous cycle's
            // finalizers were never drained (no Evaluator driving collect, e.g.
            // in unit tests), drop them — those objects are already resurrected
            // and marked; not running __gc is a missed finalization, not a leak.
            m_finz.clear();
            for (GCObject* o = m_head; o; o = o->next) {
                if (o->marked) continue;          // reachable, not a candidate
                if (o->finalized) continue;       // already had its __gc run
                Table* mt = nullptr;
                switch (o->type) {
                case ObjType::Table:
                    mt = static_cast<Table*>(o)->metatable; break;
                case ObjType::Userdata:
                    mt = static_cast<Userdata*>(o)->metatable; break;
                default: continue;                // no metatable → no __gc
                }
                LuaValue mm = find_gc(mt);
                if (mm.is_nil()) continue;        // no __gc → sweep normally
                // Resurrect: mark + trace so the object (and its metatable,
                // and the __gc closure) survive this sweep. They die next
                // cycle if still unreachable.
                push_mark(o);
                drain_worklist();
                o->finalized = true;
                m_finz.push_back(FinalizerEntry{o, mm});
            }
        }

        // Is this LuaKey a GC object that has been swept (unmarked)?
        static bool key_is_dead(const LuaKey& k) noexcept
        {
            return k.k == LuaKey::K::Ptr && k.ptr && !k.ptr->marked;
        }
        // Is this LuaValue a GC object that has been swept (unmarked)?
        static bool val_is_dead(const LuaValue& v) noexcept
        {
            GCObject* o = v.as_gc();
            return o && !o->marked;
        }

        void Heap::clear_weak_entries()
        {
            for (GCObject* o = m_head; o; o = o->next) {
                if (o->type != ObjType::Table) continue;
                auto* t = static_cast<Table*>(o);
                bool wk, wv;
                weak_mode(t, wk, wv);
                if (!wk && !wv) continue;     // strong table: nothing to clear
                // Erase entries whose key (weak-k) and/or value (weak-v) is
                // about to be swept. An entry survives if its key is alive
                // (for weak-k) AND its value is alive (for weak-v); per Lua,
                // a weak-kv table drops an entry if EITHER side is dead.
                for (auto it = t->hash.begin(); it != t->hash.end(); ) {
                    bool dead = false;
                    if (wk && key_is_dead(it->first))   dead = true;
                    if (wv && val_is_dead(it->second))  dead = true;
                    if (dead) it = t->hash.erase(it);
                    else      ++it;
                }
            }
        }

        // -------------------------------------------------------------------
        // Sweep phase: delete+unlink white objects, reset black->white.
        // -------------------------------------------------------------------
        std::size_t Heap::sweep()
        {
            // Release last cycle's quarantined objects now (their stack roots
            // were already released on entry to quarantine; free_one on Thread
            // also calls DeleteFiber via ~Thread).
            if (!m_quarantine.empty()) {
                for (GCObject* q : m_quarantine) free_one(q);
                m_quarantine.clear();
            }
            std::size_t swept = 0;
            GCObject** pp = &m_head;
            while (*pp) {
                GCObject* cur = *pp;
                if (!cur->marked) {
                    // Prune intern entry before freeing/quarantining (the key
                    // borrows data, which must stay valid for quarantine).
                    if (cur->type == ObjType::String)
                        prune_intern_entry(static_cast<String*>(cur));
                    if (cur->type == ObjType::Thread && m_thread_cleanup)
                        m_thread_cleanup(m_thread_cleanup_ctx, static_cast<Thread*>(cur));
                    std::size_t sz = size_of(cur);
                    *pp = cur->next;     // unlink from live list
                    --m_count;
                    if (m_bytes > sz) m_bytes -= sz; else m_bytes = 0;
                    if (m_quarantine_on) {
                        m_live_set.erase(cur);
                        cur->marked = false;
                        cur->quarantined = true;
                        m_quarantine.push_back(cur);
                    } else {
                        free_one(cur);
                    }
                    ++swept;
                } else {
                    cur->marked = false;  // reset for next cycle
                    pp = &cur->next;
                }
            }
            return swept;
        }

        // -------------------------------------------------------------------
        // trace: the object-graph walker (template defined here, where all
        // object struct layouts are complete).
        // -------------------------------------------------------------------
        template <class Emit>
        void trace(GCObject* o, Emit&& emit)
        {
            switch (o->type) {
            case ObjType::String:
                break;   // leaf — no outgoing edges
            case ObjType::Prototype: {
                auto* p = static_cast<Prototype*>(o);
                if (p->source) emit(static_cast<GCObject*>(p->source));
                for (const LuaValue& v : p->constants)
                    if (GCObject* c = v.as_gc()) emit(c);
                for (Prototype* ch : p->children)
                    if (ch) emit(static_cast<GCObject*>(ch));
                break;
            }
            case ObjType::Builtin:
                // A leaf unless it holds references (coroutine.wrap's thread).
                for (const LuaValue& r : static_cast<Builtin*>(o)->refs)
                    if (GCObject* c = r.as_gc()) emit(c);
                break;
            case ObjType::Table: {
                auto* t = static_cast<Table*>(o);
                bool wk, wv;
                weak_mode(t, wk, wv);
                for (const auto& [k, v] : t->hash) {
                    // Strong entries keep their key (if it's a GC object) and
                    // value alive; weak entries defer to the rest of the graph.
                    // String keys are stored by value (no GC edge); only Ptr
                    // keys (table/closure/builtin/userdata) are GC objects.
                    if (!wk && k.k == LuaKey::K::Ptr && k.ptr)
                        emit(k.ptr);
                    if (!wv)
                        if (GCObject* c = v.as_gc()) emit(c);
                }
                // last_removed holds a recently-erased key so next() can resume
                // iteration. Trace its Ptr (if any) to keep it alive until the
                // next next() call clears it.
                if (t->last_removed &&
                    t->last_removed->k == LuaKey::K::Ptr &&
                    t->last_removed->ptr)
                    emit(t->last_removed->ptr);
                if (t->metatable)
                    emit(static_cast<GCObject*>(t->metatable));
                break;
            }
            case ObjType::Closure: {
                auto* c = static_cast<Closure*>(o);
                if (c->env) emit(static_cast<GCObject*>(c->env));
                if (c->env_table) emit(static_cast<GCObject*>(c->env_table));
                if (c->metatable)
                    emit(static_cast<GCObject*>(c->metatable));
                for (UpValCell* uv : c->upvalues)
                    if (uv) emit(static_cast<GCObject*>(uv));
                if (c->proto) emit(static_cast<GCObject*>(c->proto));
                break;
            }
            case ObjType::Env: {
                auto* e = static_cast<Environment*>(o);
                if (e->parent) emit(static_cast<GCObject*>(e->parent));
                if (e->env_table) emit(static_cast<GCObject*>(e->env_table));
                for (const auto& [k, v] : e->vars)
                    if (GCObject* c = v.as_gc()) emit(c);
                for (const LuaValue& v : e->varargs)
                    if (GCObject* c = v.as_gc()) emit(c);
                for (const auto& [name, uv] : e->upval_cache)
                    if (uv) emit(static_cast<GCObject*>(uv));
                break;
            }
            case ObjType::Userdata: {
                auto* u = static_cast<Userdata*>(o);
                if (u->metatable) emit(static_cast<GCObject*>(u->metatable));
                break;
            }
            case ObjType::UpVal: {
                auto* uv = static_cast<UpValCell*>(o);
                if (uv->open_thread) emit(static_cast<GCObject*>(uv->open_thread));
                else if (uv->open_env) emit(static_cast<GCObject*>(uv->open_env));
                else if (GCObject* c = uv->value.as_gc()) emit(c);
                if (uv->id_wrap) emit(static_cast<GCObject*>(uv->id_wrap));
                break;
            }
            case ObjType::Thread: {
                auto* th = static_cast<Thread*>(o);
                if (th->resumer_thread) emit(static_cast<GCObject*>(th->resumer_thread));
                if (th->saved_exec.current_builtin)
                    emit(static_cast<GCObject*>(th->saved_exec.current_builtin));
                if (GCObject* c = th->func.as_gc()) emit(c);
                if (GCObject* c = th->error_obj.as_gc()) emit(c);
                if (GCObject* c = th->close_err_obj.as_gc()) emit(c);
                for (const LuaValue& v : th->resume_args)
                    if (GCObject* c = v.as_gc()) emit(c);
                for (const LuaValue& v : th->yield_args)
                    if (GCObject* c = v.as_gc()) emit(c);
                for (const LuaValue& v : th->return_vals)
                    if (GCObject* c = v.as_gc()) emit(c);
                if (GCObject* c = th->hook.func.as_gc()) emit(c);
                if (th->vm) {
                    const std::size_t n = th->vm->top < th->vm->stack.size()
                        ? th->vm->top : th->vm->stack.size();
                    for (std::size_t i = 0; i < n; ++i)
                        if (GCObject* c = th->vm->stack[i].as_gc()) emit(c);
                    for (const LuaValue& v : th->vm->vararg_pool)
                        if (GCObject* c = v.as_gc()) emit(c);
                    for (const VMFrame& f : th->vm->frames) {
                        if (f.closure) emit(static_cast<GCObject*>(f.closure));
                        if (f.proto) emit(static_cast<GCObject*>(f.proto));
                    }
                    for (UpValCell* uv : th->vm->open_upvalues)
                        if (uv) emit(static_cast<GCObject*>(uv));
                }
                break;
            }
            }
            (void)sizeof(Emit);  // silence unused-emit when a branch has none
        }

        // -------------------------------------------------------------------
        // Key normalization + equality (used by Table operations)
        // -------------------------------------------------------------------
        bool to_key(const LuaValue& v, LuaKey& out) noexcept
        {
            switch (v.tag) {
            case LuaValue::Tag::Nil:
                return false;                       // nil cannot be a key
            case LuaValue::Tag::Bool:
                out.k = LuaKey::K::Bool; out.b = v.d.b; return true;
            case LuaValue::Tag::Int:
                out.k = LuaKey::K::Int; out.i = v.d.i; return true;
            case LuaValue::Tag::Flt: {
                double f = v.d.f;
                if (f != f) return false;           // NaN: not a key
                // Integral floats collapse to an Int key: t[1] == t[1.0].
                long long as_i = static_cast<long long>(f);
                if (static_cast<double>(as_i) == f) {
                    out.k = LuaKey::K::Int; out.i = as_i; return true;
                }
                out.k = LuaKey::K::Flt; out.f = f; return true;
            }
            case LuaValue::Tag::Str:
                out.k = LuaKey::K::Str; out.s = v.d.s->data; return true;
            case LuaValue::Tag::Table:
                out.k = LuaKey::K::Ptr; out.ptr = static_cast<GCObject*>(v.d.t); return true;
            case LuaValue::Tag::Closure:
                out.k = LuaKey::K::Ptr; out.ptr = static_cast<GCObject*>(v.d.c); return true;
            case LuaValue::Tag::Builtin:
                out.k = LuaKey::K::Ptr; out.ptr = static_cast<GCObject*>(v.d.fn); return true;
            case LuaValue::Tag::Userdata:
                out.k = LuaKey::K::Ptr; out.ptr = static_cast<GCObject*>(v.d.u); return true;
            case LuaValue::Tag::Thread:
                out.k = LuaKey::K::Ptr; out.ptr = static_cast<GCObject*>(v.d.th); return true;
            }
            return false;
        }

        bool operator==(const LuaKey& a, const LuaKey& b) noexcept
        {
            if (a.k != b.k) return false;
            switch (a.k) {
            case LuaKey::K::Int:  return a.i == b.i;
            case LuaKey::K::Flt:  return a.f == b.f;
            case LuaKey::K::Str:  return a.s == b.s;
            case LuaKey::K::Bool: return a.b == b.b;
            case LuaKey::K::Ptr:  return a.ptr == b.ptr;
            }
            return false;
        }

    } // namespace lua
} // namespace ys
