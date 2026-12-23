#include "lua/heap.h"

#include <vector>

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
            GCObject* cur = m_head;
            while (cur) {
                GCObject* nxt = cur->next;
                free_one(cur);
                cur = nxt;
            }
            m_head = nullptr;
            m_count = 0;
            m_bytes = 0;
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
            o->next   = m_head;
            m_head    = o;
            ++m_count;
            m_bytes += size_of(o);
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
            // Builtins are roots-ish; no auto-collect here (they are allocated
            // once at State setup, outside any expression scope).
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

        void Heap::push_mark(GCObject* o) noexcept
        {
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
                trace(o, MarkVisitor{*this});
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
            std::size_t swept = 0;
            GCObject** pp = &m_head;
            while (*pp) {
                GCObject* cur = *pp;
                if (!cur->marked) {
                    // Prune intern entry before freeing (the key borrows data).
                    if (cur->type == ObjType::String)
                        prune_intern_entry(static_cast<String*>(cur));
                    std::size_t sz = size_of(cur);   // before free invalidates it
                    *pp = cur->next;     // unlink
                    free_one(cur);
                    --m_count;
                    if (m_bytes > sz) m_bytes -= sz; else m_bytes = 0;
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
                if (GCObject* c = th->func.as_gc()) emit(c);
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
