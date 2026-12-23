#include "lua/vm.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "lua/evaluator.h"
#include "lua/heap.h"
#include "lua/numops.h"

namespace ys
{
    namespace lua
    {
        namespace
        {
            constexpr std::size_t kMaxVMStackSlots = 1u << 20; // 1,048,576 slots
            constexpr std::size_t kMaxVMFrames = 200000;

            Thread* current_vm_thread(Evaluator& ev) noexcept
            {
                return ev.m_running ? ev.m_running : ev.m_main_thread;
            }

            VMState& ensure_vm_state(Thread* th)
            {
                if (!th->vm) th->vm = std::make_unique<VMState>();
                return *th->vm;
            }

            void ensure_stack(VMState& vm, std::size_t count)
            {
                if (vm.stack.size() < count) vm.stack.resize(count, LuaValue::nil());
            }

            std::uint32_t line_at(const Prototype* p, std::uint32_t pc) noexcept
            {
                if (!p || p->lines.size() != p->code.size() || pc >= p->lines.size())
                    return 0;
                return p->lines[pc];
            }

            void recompute_vm_top(VMState& vm)
            {
                std::size_t new_top = 0;
                for (const VMFrame& f : vm.frames) {
                    std::size_t end = static_cast<std::size_t>(f.base) +
                                      (f.proto ? f.proto->max_stack : 0);
                    if (f.top > end) end = f.top;
                    if (end > new_top) new_top = end;
                }
                if (vm.top > new_top) {
                    const std::size_t lim = std::min(vm.top, vm.stack.size());
                    for (std::size_t i = new_top; i < lim; ++i)
                        vm.stack[i] = LuaValue::nil();
                }
                if (vm.stack.size() < new_top)
                    vm.stack.resize(new_top, LuaValue::nil());
                vm.top = new_top;
            }

            void note_vm_top(VMState& vm, std::size_t end_idx)
            {
                if (end_idx > vm.top) {
                    vm.top = end_idx;
                    if (vm.stack.size() < vm.top) vm.stack.resize(vm.top, LuaValue::nil());
                }
            }

            std::string const_str_at(const Prototype* p, std::uint32_t idx)
            {
                if (!p || idx >= p->constants.size()) return {};
                const LuaValue& v = p->constants[idx];
                return (v.is_str() && v.as_str()) ? v.as_str()->data : std::string{};
            }

            std::string upvalue_debug_name(const Prototype* p, std::uint32_t idx)
            {
                if (!p || idx >= p->upvalues.size()) return {};
                return const_str_at(p, p->upvalues[idx].name);
            }

            const char* namewhat_for_kind(Evaluator::NameKind k) noexcept
            {
                switch (k) {
                case Evaluator::NameKind::Global:  return "global";
                case Evaluator::NameKind::Local:   return "local";
                case Evaluator::NameKind::Upvalue: return "upvalue";
                case Evaluator::NameKind::Field:   return "field";
                case Evaluator::NameKind::Method:  return "method";
                default: return "";
                }
            }

            Evaluator::NameDesc vm_name_desc_for_reg(const Prototype* p,
                                                     std::uint32_t pc,
                                                     std::uint32_t target_reg,
                                                     int depth = 0)
            {
                Evaluator::NameDesc nd;
                if (!p || target_reg >= p->max_stack || depth > 16) return nd;
                for (const LocalDebug& ld : p->locals) {
                    if (ld.reg == target_reg && ld.start_pc <= pc && pc < ld.end_pc) {
                        std::string nm = const_str_at(p, ld.name);
                        if (!nm.empty()) {
                            nd.kind = Evaluator::NameKind::Local;
                            nd.name = std::move(nm);
                            return nd;
                        }
                    }
                }
                const std::uint32_t lo = pc > 96 ? pc - 96 : 0;
                for (std::uint32_t i = pc; i-- > lo;) {
                    const Instruction ins = p->code[i];
                    const auto op = to_opcode(get_op(ins));
                    if (op == OpCode::JMP || op == OpCode::TAILCALL ||
                        op == OpCode::RETURN || op == OpCode::FORPREP ||
                        op == OpCode::FORLOOP || op == OpCode::TFORLOOP)
                        break;
                    const std::uint32_t a = get_a(ins);
                    const std::uint32_t b = get_b(ins);
                    const std::uint32_t c = get_c(ins);
                    const bool k = get_k(ins);
                    switch (op) {
                    case OpCode::MOVE:
                        if (a == target_reg)
                            return vm_name_desc_for_reg(p, i, b, depth + 1);
                        break;
                    case OpCode::LOADNIL:
                        if (target_reg >= a && target_reg <= a + b) return nd;
                        break;
                    case OpCode::LOADK: case OpCode::LOADKX: case OpCode::LOADBOOL:
                    case OpCode::NEWTABLE: case OpCode::CLOSURE: case OpCode::VARARG:
                    case OpCode::ADDI: case OpCode::UNM: case OpCode::BNOT:
                    case OpCode::NOT: case OpCode::LEN: case OpCode::CONCAT:
                    case OpCode::CALL:
                        if (a == target_reg) return nd;
                        break;
                    case OpCode::GETUPVAL:
                        if (a == target_reg) {
                            nd.kind = Evaluator::NameKind::Upvalue;
                            nd.name = upvalue_debug_name(p, b);
                            if (nd.name.empty()) nd.kind = Evaluator::NameKind::None;
                        }
                        return nd;
                    case OpCode::GETTABUP:
                        if (a == target_reg) {
                            if (!k) return nd;
                            std::string key = const_str_at(p, c);
                            if (key.empty()) return nd;
                            const std::string uvname = upvalue_debug_name(p, b);
                            nd.kind = uvname == "_ENV"
                                ? Evaluator::NameKind::Global
                                : Evaluator::NameKind::Field;
                            nd.name = std::move(key);
                        }
                        return nd;
                    case OpCode::GETTABLE:
                        if (a == target_reg) {
                            if (!k) return nd;
                            std::string key = const_str_at(p, c);
                            if (key.empty()) return nd;
                            nd.kind = Evaluator::NameKind::Field;
                            nd.name = std::move(key);
                        }
                        return nd;
                    case OpCode::GETFIELD:
                        if (a == target_reg) {
                            std::string key = const_str_at(p, c);
                            if (key.empty()) return nd;
                            nd.kind = Evaluator::NameKind::Field;
                            nd.name = std::move(key);
                        }
                        return nd;
                    case OpCode::GETI:
                        if (a == target_reg) return nd;
                        break;
                    case OpCode::SELF:
                        if (a == target_reg) {
                            if (!k) return nd;
                            std::string key = const_str_at(p, c);
                            if (key.empty()) return nd;
                            nd.kind = Evaluator::NameKind::Method;
                            nd.name = std::move(key);
                            return nd;
                        }
                        if (a + 1 == target_reg) return nd;
                        break;
                    default:
                        if (op >= OpCode::ADD && op <= OpCode::SHR && a == target_reg)
                            return nd;
                        break;
                    }
                }
                return nd;
            }

            struct CallNdScope {
                Evaluator& ev;
                const Evaluator::NameDesc* prev;
                CallNdScope(Evaluator& e, const Evaluator::NameDesc& nd) noexcept
                    : ev(e), prev(e.m_call_nd) { e.m_call_nd = &nd; }
                ~CallNdScope() { ev.m_call_nd = prev; }
            };

            void compact_thread_open_cells(Thread* th, VMState& vm)
            {
                std::size_t w = 0;
                for (std::size_t r = 0; r < vm.open_upvalues.size(); ++r) {
                    UpValCell* c = vm.open_upvalues[r];
                    if (c && c->open_thread == th)
                        vm.open_upvalues[w++] = c;
                }
                vm.open_upvalues.resize(w);
            }

            // Closes every TBC slot with register index >= min_reg and every
            // open upvalue with absolute stack index >= base + min_reg, in
            // descending absolute slot order. TBC slots are removed from
            // tbc_slots before invoking __close (so an error in __close cannot
            // re-close them). Stack values are left intact so return registers
            // computed before RETURN stay valid; frame/window teardown handles
            // stale-slot clearing. Must be called on the top VM frame.
            // Errors thrown by a __close are accumulated: remaining slots keep
            // closing (receiving the latest error object as their 2nd argument)
            // and the final error is thrown once all slots are closed.
            void close_frame_range(Evaluator& ev, Thread* th, VMState& vm,
                                   std::uint32_t fi, std::uint32_t min_reg,
                                   const LuaValue* err_obj, std::size_t off)
            {
                if (fi >= vm.frames.size()) return;
                LuaValue cur_err = err_obj ? *err_obj : LuaValue::nil();
                LuaValue last_obj = LuaValue::nil();
                Evaluator::RootGuard cur_err_pin(ev, cur_err);
                Evaluator::RootGuard last_obj_pin(ev, last_obj);
                bool close_failed = false;
                std::string last_msg;
                std::string last_pos;
                bool last_from_error = false;

                for (;;) {
                    compact_thread_open_cells(th, vm);
                    if (fi >= vm.frames.size()) break;
                    const std::uint32_t base = vm.frames[fi].base;
                    const std::uint64_t abs_min64 =
                        static_cast<std::uint64_t>(base) + min_reg;
                    const std::uint32_t abs_min = abs_min64 > 0xFFFFFFFFull
                        ? 0xFFFFFFFFu : static_cast<std::uint32_t>(abs_min64);

                    std::size_t cell_pos = vm.open_upvalues.size();
                    UpValCell* best_cell = nullptr;
                    for (std::size_t i = 0; i < vm.open_upvalues.size(); ++i) {
                        UpValCell* c = vm.open_upvalues[i];
                        if (c->open_index >= abs_min) {
                            best_cell = c;
                            cell_pos = i;
                            break;
                        }
                    }

                    bool has_tbc = false;
                    std::uint32_t best_tbc = 0;
                    const auto& tbcs = vm.frames[fi].tbc_slots;
                    for (std::size_t i = tbcs.size(); i-- > 0;) {
                        if (tbcs[i] >= min_reg) {
                            has_tbc = true;
                            best_tbc = tbcs[i];
                            break;
                        }
                    }

                    if (!best_cell && !has_tbc) break;
                    const std::uint64_t tbc_abs =
                        static_cast<std::uint64_t>(base) + best_tbc;
                    if (best_cell &&
                        (!has_tbc || static_cast<std::uint64_t>(best_cell->open_index) >= tbc_abs)) {
                        upvalue_close(best_cell);
                        if (cell_pos < vm.open_upvalues.size())
                            vm.open_upvalues.erase(vm.open_upvalues.begin() +
                                                   static_cast<std::ptrdiff_t>(cell_pos));
                        continue;
                    }

                    // Close one TBC slot (remove from list first).
                    auto& slots = vm.frames[fi].tbc_slots;
                    for (auto it = slots.begin(); it != slots.end(); ++it) {
                        if (*it == best_tbc) {
                            slots.erase(it);
                            break;
                        }
                    }
                    LuaValue v = vm.stack[static_cast<std::size_t>(base) + best_tbc];
                    if (v.is_nil() || (v.is_bool() && !v.as_bool())) continue;
                    LuaValue mm = ev.rt_getmetamethod(v, "__close");
                    Evaluator::RootGuard v_pin(ev, v);
                    Evaluator::RootGuard mm_pin(ev, mm);
                    try {
                        if (mm.is_nil()) {
                            throw LuaError("attempt to close a " + ev.rt_type_name(v) +
                                           " value (no __close metamethod)", off);
                        }
                        ev.call_close_handler(mm, v, cur_err, off);
                    } catch (const LuaError& ce) {
                        if (ce.err_err()) throw;
                        close_failed = true;
                        std::string full = (ce.has_position())
                            ? ce.position()
                            : (ce.from_error() ? std::string(ce.what())
                                               : ev.format_runtime_error(ce));
                        last_msg = full;
                        last_pos = ce.has_position() ? ce.position() : full;
                        last_from_error = ce.from_error();
                        if (!ce.obj().is_nil() || ce.from_error()) {
                            last_obj = ce.obj();
                            cur_err = ce.obj();
                        } else {
                            LuaValue s = LuaValue::str(ev.heap().make_string(full));
                            last_obj = s;
                            cur_err = s;
                        }
                        last_obj_pin.set(last_obj);
                        cur_err_pin.set(cur_err);
                    }
                    recompute_vm_top(vm);
                }

                if (close_failed) {
                    LuaError e(last_msg, off);
                    e.obj(last_obj);
                    e.from_error(last_from_error);
                    if (!last_pos.empty()) e.position(last_pos);
                    throw e;
                }
            }

            BinOpKind binop_kind_for_opcode(OpCode op) noexcept
            {
                switch (op) {
                case OpCode::ADD:  return BinOpKind::Add;
                case OpCode::SUB:  return BinOpKind::Sub;
                case OpCode::MUL:  return BinOpKind::Mul;
                case OpCode::DIV:  return BinOpKind::Div;
                case OpCode::IDIV: return BinOpKind::FloorDiv;
                case OpCode::MOD:  return BinOpKind::Mod;
                case OpCode::POW:  return BinOpKind::Pow;
                case OpCode::BAND: return BinOpKind::BAnd;
                case OpCode::BOR:  return BinOpKind::BOr;
                case OpCode::BXOR: return BinOpKind::BXor;
                case OpCode::SHL:  return BinOpKind::Shl;
                default:           return BinOpKind::Shr;
                }
            }

        } // namespace

        // -------------------------------------------------------------------
        // Unified dual-mode UpValCell access (declared in vm.h)
        // -------------------------------------------------------------------
        LuaValue upvalue_get(const UpValCell* uv) noexcept
        {
            if (!uv) return LuaValue::nil();
            if (uv->open_thread) {
                if (uv->open_thread->vm &&
                    uv->open_index < uv->open_thread->vm->stack.size())
                    return uv->open_thread->vm->stack[uv->open_index];
                return LuaValue::nil();
            }
            if (uv->open_env) {
                auto it = uv->open_env->vars.find(uv->open_name);
                return it != uv->open_env->vars.end() ? it->second : LuaValue::nil();
            }
            return uv->value;
        }

        void upvalue_set(UpValCell* uv, LuaValue v)
        {
            if (!uv) return;
            if (uv->open_thread) {
                if (uv->open_thread->vm &&
                    uv->open_index < uv->open_thread->vm->stack.size())
                    uv->open_thread->vm->stack[uv->open_index] = std::move(v);
                return;
            }
            if (uv->open_env) {
                uv->open_env->vars[uv->open_name] = std::move(v);
                return;
            }
            uv->value = std::move(v);
        }

        void upvalue_close(UpValCell* uv) noexcept
        {
            if (!uv) return;
            if (uv->open_thread) {
                if (uv->open_thread->vm &&
                    uv->open_index < uv->open_thread->vm->stack.size())
                    uv->value = uv->open_thread->vm->stack[uv->open_index];
                uv->open_thread = nullptr;
                uv->open_index = kClosedUpvalueIndex;
            } else if (uv->open_env) {
                auto it = uv->open_env->vars.find(uv->open_name);
                uv->value = it != uv->open_env->vars.end() ? it->second
                                                         : LuaValue::nil();
                uv->open_env = nullptr;
            }
        }

        void close_vm_upvalues(Thread* th, std::uint32_t abs_level) noexcept
        {
            if (!th || !th->vm) return;
            auto& vec = th->vm->open_upvalues;
            std::size_t w = 0;
            for (std::size_t r = 0; r < vec.size(); ++r) {
                UpValCell* c = vec[r];
                if (!c || c->open_thread != th) continue;
                if (c->open_index >= abs_level) {
                    upvalue_close(c);
                    continue;
                }
                vec[w++] = c;
            }
            vec.resize(w);
        }

        UpValCell* find_or_create_open_upvalue(Evaluator& ev, Thread* th,
                                              std::uint32_t abs_index)
        {
            VMState& vm = ensure_vm_state(th);
            compact_thread_open_cells(th, vm);
            // open_upvalues is sorted strictly descending by open_index.
            std::size_t lo = 0, hi = vm.open_upvalues.size();
            while (lo < hi) {
                const std::size_t mid = lo + (hi - lo) / 2;
                if (vm.open_upvalues[mid]->open_index > abs_index) lo = mid + 1;
                else hi = mid;
            }
            if (lo < vm.open_upvalues.size() &&
                vm.open_upvalues[lo]->open_index == abs_index)
                return vm.open_upvalues[lo];

            UpValCell* cell = ev.heap().make_upval();
            cell->open_thread = th;
            cell->open_index = abs_index;
            vm.open_upvalues.insert(vm.open_upvalues.begin() +
                                        static_cast<std::ptrdiff_t>(lo),
                                    cell);
            return cell;
        }

        Closure* make_root_closure(Evaluator& ev, Prototype* proto,
                                   std::optional<LuaValue> env)
        {
            // Pin bare Prototype* (not representable as LuaValue) before the
            // very first allocation; once c is linked and pinned, trace(c)
            // keeps proto alive for the rest of this scope.
            Heap::RawPinGuard proto_pin(ev.heap(), static_cast<GCObject*>(proto));
            LuaValue env_val = env ? *env : LuaValue::table(&ev.globals());
            Evaluator::RootGuard env_val_pin(ev, env_val);
            Closure* c = ev.heap().make_bytecode_closure(proto);
            LuaValue anchor = LuaValue::closure(c);
            Evaluator::RootGuard anchor_pin(ev, anchor);
            const std::size_t n = proto->upvalues.size();
            c->upvalues.reserve(n);
            for (std::size_t i = 0; i < n; ++i) {
                UpValCell* uv = ev.heap().make_upval();
                if (i == 0)
                    uv->value = env_val;
                else
                    uv->value = LuaValue::nil();
                c->upvalues.push_back(uv);
            }
            return c;
        }

        // -------------------------------------------------------------------
        // Iterative bytecode VM loop
        // -------------------------------------------------------------------
        ValueVec Evaluator::call_bytecode(const LuaValue& f, ValueVec args,
                                          std::size_t off, bool tail)
        {
            Thread* th = current_vm_thread(*this);
            VMState& vm = ensure_vm_state(th);

            struct DepthScope {
                std::size_t& d;
                explicit DepthScope(std::size_t& ref) : d(ref) { ++d; }
                ~DepthScope() { --d; }
                DepthScope(const DepthScope&) = delete;
                DepthScope& operator=(const DepthScope&) = delete;
            };

            CCallScope cscope(*this);
            if (m_depth >= 200) throw_vm_stack_overflow(off);
            DepthScope depth_scope(m_depth);

            using LocalVecPin = VecRootGuard;

            recompute_vm_top(vm);
            const std::size_t entry_frames = vm.frames.size();
            const std::size_t entry_varargs = vm.vararg_pool.size();
            const std::uint32_t activation_stack_floor = static_cast<std::uint32_t>(vm.top);
            ValueVec entry_results;

            auto erase_frame_info = [&](std::uint64_t fid) {
                for (auto it = m_frames.rbegin(); it != m_frames.rend(); ++it) {
                    if (it->vm_frame_id == fid && it->owner_thread == m_running) {
                        m_frames.erase(std::next(it).base());
                        return;
                    }
                }
            };

            auto find_frame_info = [&](std::uint64_t fid) -> FrameInfo* {
                for (auto it = m_frames.rbegin(); it != m_frames.rend(); ++it) {
                    if (it->vm_frame_id == fid && it->owner_thread == m_running) return &*it;
                }
                return nullptr;
            };

            // Unwind helper used on exceptions leaving this VM activation.
            // Never throws: cleanup failures are contained. close_err (when
            // non-null) receives the last error thrown by a __close so an
            // error-in-unwind replaces the original Lua error (Lua 5.4). While
            // closing a coroutine, close errors are also recorded on th for
            // coroutine.close to return.
            auto unwind_activation = [&](const LuaValue* err_obj,
                                         std::optional<LuaError>* close_err) noexcept {
                try {
                    const std::uint64_t ucp_iid = alloc_frame_info_id();
                    {
                        FrameInfo cf{};
                        cf.info_id = ucp_iid;
                        cf.is_c_frame = true;
                        cf.func = LuaValue::nil();
                        cf.source = "=[C]";
                        cf.name = m_c_boundary_name ? m_c_boundary_name : "";
                        cf.owner_thread = m_running;
                        m_frames.push_back(std::move(cf));
                    }
                    struct UnwindCFramePop {
                        Evaluator& ev;
                        std::uint64_t iid;
                        ~UnwindCFramePop() { ev.erase_frame_info_id(iid); }
                    } ucp{*this, ucp_iid};
                    LuaValue cur_err = err_obj ? *err_obj : LuaValue::nil();
                    Evaluator::RootGuard cur_err_pin(*this, cur_err);
                    while (vm.frames.size() > entry_frames) {
                        const std::size_t fi = vm.frames.size() - 1;
                        const std::uint64_t fid = vm.frames[fi].id;
                        const std::uint32_t fbase = vm.frames[fi].base;
                        const std::uint32_t vbase = vm.frames[fi].vararg_base;
                        erase_frame_info(fid);
                        try {
                            close_frame_range(*this, th, vm,
                                              static_cast<std::uint32_t>(fi),
                                              0, &cur_err, off);
                        } catch (const LuaError& ce) {
                            std::string full = ce.has_position() ? ce.position()
                                : (ce.from_error() ? std::string(ce.what())
                                                   : format_runtime_error(ce));
                            if (!ce.obj().is_nil() || ce.from_error())
                                cur_err = ce.obj();
                            else
                                cur_err = LuaValue::str(m_heap.make_string(full));
                            cur_err_pin.set(cur_err);
                            if (th->closing) {
                                th->close_has_err = true;
                                th->close_err_from_error = ce.from_error();
                                th->close_err_pos = full;
                                th->close_err_obj = cur_err;
                            }
                            if (close_err) {
                                try {
                                    LuaError copy(full, off);
                                    copy.obj(ce.obj());
                                    copy.from_error(ce.from_error());
                                    copy.err_err(ce.err_err());
                                    copy.position(full);
                                    *close_err = std::move(copy);
                                } catch (...) {
                                }
                            }
                        } catch (...) {
                        }
                        close_vm_upvalues(th, fbase);
                        if (vbase <= vm.vararg_pool.size())
                            vm.vararg_pool.resize(vbase);
                        else
                            vm.vararg_pool.clear();
                        vm.frames.pop_back();
                    }
                    close_vm_upvalues(th, activation_stack_floor);
                    if (vm.vararg_pool.size() > entry_varargs)
                        vm.vararg_pool.resize(entry_varargs);
                    recompute_vm_top(vm);
                } catch (...) {
                    // Swallow cleanup allocation failures; original wins.
                }
            };

            // Push a Lua bytecode frame for closure clo whose closure value and
            // nargs arguments already sit at stack[func_slot .. func_slot+nargs].
            auto push_frame = [&](Closure* clo, std::uint32_t func_slot,
                                  std::uint32_t nargs, std::uint32_t return_base,
                                  std::uint32_t expected, std::uint32_t call_site_pc,
                                  std::uint32_t flags,
                                  const Evaluator::NameDesc* call_nd = nullptr) {
                Prototype* p = clo->proto;
                const std::uint32_t fbase = func_slot + 1;
                const std::size_t span_regs = std::max<std::size_t>(
                    p->max_stack, nargs);
                const std::size_t window_end = static_cast<std::size_t>(fbase) +
                                               span_regs;
                if (window_end > kMaxVMStackSlots || vm.frames.size() >= kMaxVMFrames)
                    throw_vm_stack_overflow(off);
                ensure_stack(vm, window_end);

                const std::uint32_t vararg_base =
                    static_cast<std::uint32_t>(vm.vararg_pool.size());
                std::uint32_t vararg_count = 0;
                if (p->is_vararg && nargs > p->param_count) {
                    const std::uint32_t extra = nargs - p->param_count;
                    if (vm.vararg_pool.size() + extra > kMaxVMStackSlots)
                        throw LuaError("stack overflow", off);
                    vm.vararg_pool.reserve(vm.vararg_pool.size() + extra);
                    for (std::uint32_t k = 0; k < extra; ++k)
                        vm.vararg_pool.push_back(
                            vm.stack[static_cast<std::size_t>(fbase) + p->param_count + k]);
                    vararg_count = extra;
                }

                const std::uint32_t fixed = std::min<std::uint32_t>(nargs, p->param_count);
                for (std::uint32_t i = fixed; i < span_regs; ++i)
                    vm.stack[static_cast<std::size_t>(fbase) + i] = LuaValue::nil();

                VMFrame fr;
                fr.closure = clo;
                fr.proto = p;
                fr.pc = 0;
                fr.base = fbase;
                fr.func_slot = func_slot;
                fr.return_base = return_base;
                fr.expected_results = expected;
                fr.vararg_base = vararg_base;
                fr.vararg_count = vararg_count;
                fr.call_site_pc = call_site_pc;
                fr.top = fbase + p->max_stack;
                fr.id = vm.next_frame_id++;
                fr.frame_flags = flags;
                const std::uint64_t fid = fr.id;
                vm.frames.push_back(std::move(fr));

                FrameInfo df{};
                df.proto = p;
                df.func = LuaValue::closure(clo);
                df.env = nullptr;
                df.cur_off = 0;
                df.cur_line = line_at(p, 0);
                df.call_off = 0;
                df.source = p->source ? p->source->data : m_source;
                df.source_text = nullptr;
                if (m_hook_active) df.namewhat = "hook";
                if (p->line_defined == 0 && (flags & kVMFrameEntry) != 0) {
                    df.namewhat = "main";
                    df.name.clear();
                }
                if ((flags & kVMFrameTailCall) != 0) df.suppress_return = true;
                if (call_nd && call_nd->is_some()) {
                    df.name = call_nd->name;
                    df.namewhat = namewhat_for_kind(call_nd->kind);
                }
                df.vm_frame_id = fid;
                df.info_id = alloc_frame_info_id();
                df.owner_thread = m_running;
                m_frames.push_back(std::move(df));

                note_vm_top(vm, window_end);
                if (m_hook_depth == 0) m_hook.last_line = -1;
                fire_hook((flags & kVMFrameTailCall) ? "tail call" : "call");
            };

            // Deliver values popped from a Lua frame either to the C++ entry
            // result buffer (entry frame) or back into the caller's window.
            auto finish_top_frame = [&](const ValueVec& vals,
                                        bool fire_ret_hook) -> bool {
                const std::size_t fi = vm.frames.size() - 1;
                const bool is_entry =
                    (vm.frames[fi].frame_flags & kVMFrameEntry) != 0;
                const std::uint32_t ret_base = vm.frames[fi].return_base;
                const std::uint32_t expected = vm.frames[fi].expected_results;
                const std::uint32_t vbase = vm.frames[fi].vararg_base;
                const std::uint32_t fbase = vm.frames[fi].base;
                const std::uint64_t fid = vm.frames[fi].id;

                close_vm_upvalues(th, fbase);
                erase_frame_info(fid);
                if (vbase <= vm.vararg_pool.size()) vm.vararg_pool.resize(vbase);
                else vm.vararg_pool.clear();
                vm.frames.pop_back();

                if (is_entry) {
                    LocalVecPin pin(*this, vals);
                    entry_results = vals;
                    if (fire_ret_hook) fire_hook("return");
                    return true;
                }

                const std::uint32_t cb = vm.frames.back().base;
                const std::uint32_t cms = vm.frames.back().proto->max_stack;
                if (expected == 0) {
                    ensure_stack(vm, static_cast<std::size_t>(ret_base) + vals.size());
                    for (std::size_t i = 0; i < vals.size(); ++i)
                        vm.stack[static_cast<std::size_t>(ret_base) + i] = vals[i];
                    vm.frames.back().top =
                        static_cast<std::uint32_t>(ret_base + vals.size());
                } else {
                    const std::uint32_t want = expected - 1; // expected >= 1
                    if (want > 0) ensure_stack(vm, static_cast<std::size_t>(ret_base) + want);
                    for (std::uint32_t i = 0; i < want; ++i) {
                        vm.stack[static_cast<std::size_t>(ret_base) + i] =
                            i < vals.size() ? vals[i] : LuaValue::nil();
                    }
                    vm.frames.back().top = cb + cms;
                }
                note_vm_top(vm, static_cast<std::size_t>(vm.frames.back().top));
                if (fire_ret_hook) fire_hook("return");
                return false;
            };

            // Write fixed/multret results into a still-active frame window.
            auto write_results_in_frame = [&](std::size_t fi, std::uint32_t a,
                                              std::uint32_t c_code,
                                              const ValueVec& res) {
                const std::uint32_t fb = vm.frames[fi].base;
                const std::uint32_t ms = vm.frames[fi].proto->max_stack;
                if (c_code == 0) {
                    ensure_stack(vm, static_cast<std::size_t>(fb) + a + res.size());
                    for (std::size_t i = 0; i < res.size(); ++i)
                        vm.stack[static_cast<std::size_t>(fb) + a + i] = res[i];
                    vm.frames[fi].top =
                        static_cast<std::uint32_t>(static_cast<std::size_t>(fb) + a + res.size());
                } else {
                    const std::uint32_t want = c_code - 1; // 0 when C == 1
                    if (want > 0) ensure_stack(vm, static_cast<std::size_t>(fb) + a + want);
                    for (std::uint32_t i = 0; i < want; ++i) {
                        vm.stack[static_cast<std::size_t>(fb) + a + i] =
                            i < res.size() ? res[i] : LuaValue::nil();
                    }
                    vm.frames[fi].top = fb + ms;
                }
                note_vm_top(vm, static_cast<std::size_t>(vm.frames[fi].top));
            };

            // Entry frame stack placement: above all active frames' windows.
            if (vm.top > kMaxVMStackSlots || args.size() > kMaxVMStackSlots ||
                static_cast<std::size_t>(activation_stack_floor) + 1 + args.size() >
                    kMaxVMStackSlots)
                throw_vm_stack_overflow(off);
            const std::uint32_t entry_func_slot = activation_stack_floor;
            ensure_stack(vm, static_cast<std::size_t>(entry_func_slot) + 1 + args.size());
            vm.stack[entry_func_slot] = f;
            for (std::size_t i = 0; i < args.size(); ++i)
                vm.stack[static_cast<std::size_t>(entry_func_slot) + 1 + i] = args[i];

            try {
                push_frame(f.as_closure(), entry_func_slot,
                           static_cast<std::uint32_t>(args.size()),
                           entry_func_slot, kVMMultret, 0,
                           kVMFrameEntry | (tail ? kVMFrameTailCall : 0u));

                while (vm.frames.size() > entry_frames) {
                    const bool sg_entry = stress_gc_due();
                    if (vm_gc_due() || sg_entry) vm_gc_safe_point(th, vm, false, sg_entry);
                    const std::size_t fi = vm.frames.size() - 1;
                    std::uint32_t pc = vm.frames[fi].pc;
                    Prototype* const proto = vm.frames[fi].proto;
                    Closure* const clo = vm.frames[fi].closure;
                    const std::uint32_t base = vm.frames[fi].base;
                    const std::uint64_t fid = vm.frames[fi].id;
                    std::uint32_t synced_line = line_at(proto, pc);

                    for (;;) {
                        if (pc >= proto->code.size())
                            throw LuaError("instruction fetch out of range", off);
                        vm.frames[fi].pc = pc;
                        const std::uint32_t cur_ln = line_at(proto, pc);
                        synced_line = cur_ln;
                        if (FrameInfo* dfi = find_frame_info(fid))
                            dfi->cur_line = cur_ln;

                        const Instruction ins = proto->code[pc];
                        const std::uint32_t raw_op = get_op(ins);
                        if (!is_valid_opcode(raw_op))
                            throw LuaError("invalid bytecode opcode", off);
                        const auto op = static_cast<OpCode>(raw_op);
                        const std::uint32_t a = get_a(ins);
                        const std::uint32_t b = get_b(ins);
                        const std::uint32_t c = get_c(ins);
                        const bool k = get_k(ins);
                        const std::uint32_t next_pc = pc + 1;
                        std::uint32_t following_pc = next_pc;
                        bool break_outer = false;
                        bool return_from_call = false;
                        bool back_edge = false;

                        auto reg = [&](std::uint32_t r) -> LuaValue& {
                            return vm.stack[static_cast<std::size_t>(base) + r];
                        };
                        auto kconst = [&](std::uint32_t idx) -> const LuaValue& {
                            if (idx >= proto->constants.size())
                                throw LuaError("constant index out of range", off);
                            return proto->constants[idx];
                        };
                        auto upcell = [&](std::uint32_t idx) -> UpValCell* {
                            if (idx >= clo->upvalues.size() || !clo->upvalues[idx])
                                throw LuaError("upvalue index out of range", off);
                            return clo->upvalues[idx];
                        };

                        switch (op) {
                        case OpCode::MOVE:
                            reg(a) = reg(b);
                            break;
                        case OpCode::MOVEOPEN: {
                            const std::size_t bslot = static_cast<std::size_t>(base) + b;
                            const std::size_t ftop = vm.frames[fi].top;
                            const std::size_t count = ftop > bslot ? ftop - bslot : 0u;
                            const std::size_t dst_abs = static_cast<std::size_t>(base) + a;
                            if (count > 0) {
                                ensure_stack(vm, dst_abs + count);
                                if (dst_abs > bslot && dst_abs < bslot + count) {
                                    for (std::size_t i = count; i-- > 0;)
                                        vm.stack[dst_abs + i] = vm.stack[bslot + i];
                                } else {
                                    for (std::size_t i = 0; i < count; ++i)
                                        vm.stack[dst_abs + i] = vm.stack[bslot + i];
                                }
                            }
                            vm.frames[fi].top = static_cast<std::uint32_t>(dst_abs + count);
                            note_vm_top(vm, vm.frames[fi].top);
                            break;
                        }
                        case OpCode::LOADK:
                            reg(a) = kconst(get_bx(ins));
                            break;
                        case OpCode::LOADKX: {
                            if (pc + 1 >= proto->code.size() ||
                                to_opcode(get_op(proto->code[pc + 1])) != OpCode::EXTRAARG)
                                throw LuaError("LOADKX without EXTRAARG", off);
                            reg(a) = kconst(get_ax(proto->code[pc + 1]));
                            following_pc = pc + 2;
                            break;
                        }
                        case OpCode::LOADBOOL:
                            reg(a) = LuaValue::boolean(b != 0);
                            if (c != 0) following_pc = pc + 2;
                            break;
                        case OpCode::LOADNIL:
                            for (std::uint32_t i = 0; i <= b; ++i) reg(a + i) = LuaValue::nil();
                            break;
                        case OpCode::GETUPVAL:
                            reg(a) = upvalue_get(upcell(b));
                            break;
                        case OpCode::SETUPVAL: {
                            if (b < proto->upvalues.size() && proto->upvalues[b].is_const) {
                                std::string msg = "attempt to assign to const variable";
                                const std::uint32_t ni = proto->upvalues[b].name;
                                if (ni != kNoDebugName && ni < proto->constants.size() &&
                                    proto->constants[ni].is_str() && proto->constants[ni].as_str())
                                    msg += " '" + proto->constants[ni].as_str()->data + "'";
                                throw LuaError(msg, off);
                            }
                            upvalue_set(upcell(b), reg(a));
                            break;
                        }
                        case OpCode::GETTABUP: {
                            LuaValue obj = upvalue_get(upcell(b));
                            Evaluator::RootGuard obj_pin(*this, obj);
                            LuaValue key = k ? kconst(c) : reg(c);
                            LuaValue res = rt_index_get(obj, key, off);
                            reg(a) = std::move(res);
                            break;
                        }
                        case OpCode::GETTABLE: {
                            LuaValue obj = reg(b);
                            LuaValue key = k ? kconst(c) : reg(c);
                            const Evaluator::NameDesc nd = vm_name_desc_for_reg(proto, pc, b);
                            reg(a) = rt_index_get(obj, key, off, nd);
                            break;
                        }
                        case OpCode::GETI:
                            reg(a) = rt_index_get(reg(b), LuaValue::integer(c), off,
                                                  vm_name_desc_for_reg(proto, pc, b));
                            break;
                        case OpCode::GETFIELD: {
                            const LuaValue key = kconst(c);
                            reg(a) = rt_index_get(reg(b), key, off,
                                                  vm_name_desc_for_reg(proto, pc, b));
                            break;
                        }
                        case OpCode::SETTABUP: {
                            LuaValue tab = upvalue_get(upcell(a));
                            Evaluator::RootGuard tab_pin(*this, tab);
                            LuaValue key = kconst(b);
                            LuaValue val = k ? kconst(c) : reg(c);
                            rt_index_set(tab, key, std::move(val), off);
                            break;
                        }
                        case OpCode::SETTABLE: {
                            LuaValue tab = reg(a);
                            LuaValue key = reg(b);
                            LuaValue val = k ? kconst(c) : reg(c);
                            rt_index_set(tab, key, std::move(val), off,
                                         vm_name_desc_for_reg(proto, pc, a));
                            break;
                        }
                        case OpCode::SETI: {
                            LuaValue tab = reg(a);
                            LuaValue val = k ? kconst(c) : reg(c);
                            rt_index_set(tab, LuaValue::integer(b), std::move(val), off,
                                         vm_name_desc_for_reg(proto, pc, a));
                            break;
                        }
                        case OpCode::SETFIELD: {
                            LuaValue tab = reg(a);
                            LuaValue key = kconst(b);
                            LuaValue val = k ? kconst(c) : reg(c);
                            rt_index_set(tab, key, std::move(val), off,
                                         vm_name_desc_for_reg(proto, pc, a));
                            break;
                        }
                        case OpCode::NEWTABLE: {
                            Table* t = m_heap.make_table();
                            reg(a) = LuaValue::table(t);
                            break;
                        }
                        case OpCode::SETLIST: {
                            std::uint32_t block = c;
                            std::uint32_t next_after = next_pc;
                            const bool explicit_start = k;
                            if (c == 0 || explicit_start) {
                                if (pc + 1 >= proto->code.size() ||
                                    to_opcode(get_op(proto->code[pc + 1])) != OpCode::EXTRAARG)
                                    throw LuaError("SETLIST without EXTRAARG", off);
                                block = get_ax(proto->code[pc + 1]);
                                next_after = pc + 2;
                            }
                            if (block == 0) throw LuaError("SETLIST block/start is zero", off);
                            const LuaValue tv = reg(a);
                            if (!tv.is_table())
                                throw LuaError("SETLIST target is not a table", off);
                            Table* t = tv.as_table();
                            std::uint64_t count = 0;
                            if (b != 0) {
                                count = b;
                            } else {
                                const std::int64_t n =
                                    static_cast<std::int64_t>(vm.frames[fi].top) -
                                    static_cast<std::int64_t>(static_cast<std::uint64_t>(base) + a + 1);
                                count = n > 0 ? static_cast<std::uint64_t>(n) : 0;
                            }
                            const std::uint64_t base_index = explicit_start
                                ? (static_cast<std::uint64_t>(block) - 1)
                                : ((static_cast<std::uint64_t>(block) - 1) *
                                   static_cast<std::uint64_t>(kSetListBatchSize));
                            for (std::uint64_t i = 1; i <= count; ++i) {
                                const std::uint64_t key_idx = base_index + i;
                                const long long lk = key_idx > 0x7FFFFFFFFFFFFFFFll
                                    ? 0x7FFFFFFFFFFFFFFFll
                                    : static_cast<long long>(key_idx);
                                const LuaKey mk = int_key(lk);
                                const LuaValue& val = vm.stack[static_cast<std::size_t>(base) + a + i];
                                if (val.is_nil()) {
                                    auto it = t->hash.find(mk);
                                    if (it != t->hash.end()) {
                                        t->last_removed = it->first;
                                        t->hash.erase(it);
                                    }
                                } else {
                                    t->hash[mk] = val;
                                }
                            }
                            if (b == 0) {
                                vm.frames[fi].top = base + proto->max_stack;
                                note_vm_top(vm, vm.frames[fi].top);
                            }
                            following_pc = next_after;
                            break;
                        }
                        case OpCode::SELF: {
                            const LuaValue obj = reg(b);
                            reg(a + 1) = obj;
                            LuaValue key = k ? kconst(c) : reg(c);
                            reg(a) = rt_index_get(obj, key, off,
                                                  vm_name_desc_for_reg(proto, pc, b));
                            break;
                        }
                        case OpCode::CALL: {
                            const std::uint32_t func_slot = base + a;
                            std::int64_t nargs64 = static_cast<std::int64_t>(b) - 1;
                            if (b == 0) {
                                nargs64 = static_cast<std::int64_t>(vm.frames[fi].top) -
                                          static_cast<std::int64_t>(func_slot) - 1;
                            }
                            const std::uint32_t nargs = nargs64 > 0
                                ? static_cast<std::uint32_t>(nargs64) : 0;
                            ensure_stack(vm, static_cast<std::size_t>(func_slot) + 1 + nargs);
                            vm.frames[fi].pc = next_pc;
                            note_vm_top(vm, static_cast<std::size_t>(func_slot) + 1 + nargs);
                            note_vm_top(vm, static_cast<std::size_t>(base) + proto->max_stack);

                            const LuaValue callee = vm.stack[func_slot];
                            const Evaluator::NameDesc nd = vm_name_desc_for_reg(proto, pc, a);
                            if (callee.is_closure() && callee.as_closure()->proto) {
                                push_frame(callee.as_closure(), func_slot, nargs,
                                           func_slot, c, pc, 0, &nd);
                                break_outer = true;
                            } else {
                                ValueVec bargs;
                                bargs.reserve(nargs);
                                for (std::uint32_t i = 0; i < nargs; ++i)
                                    bargs.push_back(vm.stack[static_cast<std::size_t>(func_slot) + 1 + i]);
                                LocalVecPin bargs_pin(*this, bargs);
                                CallNdScope nd_scope(*this, nd);
                                ValueVec res = call_value(callee, std::move(bargs), off, false);
                                LocalVecPin res_pin(*this, res);
                                write_results_in_frame(fi, a, c, res);
                                break_outer = true;
                            }
                            break;
                        }
                        case OpCode::TAILCALL: {
                            const std::uint32_t func_slot = base + a;
                            std::int64_t nargs64 = static_cast<std::int64_t>(b) - 1;
                            if (b == 0) {
                                nargs64 = static_cast<std::int64_t>(vm.frames[fi].top) -
                                          static_cast<std::int64_t>(func_slot) - 1;
                            }
                            const std::uint32_t nargs = nargs64 > 0
                                ? static_cast<std::uint32_t>(nargs64) : 0;
                            ensure_stack(vm, static_cast<std::size_t>(func_slot) + 1 + nargs);
                            vm.frames[fi].pc = next_pc;
                            note_vm_top(vm, static_cast<std::size_t>(func_slot) + 1 + nargs);
                            note_vm_top(vm, static_cast<std::size_t>(base) + proto->max_stack);

                            LuaValue target = vm.stack[func_slot];
                            Evaluator::RootGuard target_pin(*this, target);
                            ValueVec bargs;
                            bargs.reserve(nargs + 4);
                            for (std::uint32_t i = 0; i < nargs; ++i)
                                bargs.push_back(vm.stack[static_cast<std::size_t>(func_slot) + 1 + i]);

                            // Resolve __call chain to a callable target before
                            // deciding frame reuse (Lua tail calls through
                            // __call tables reuse the frame just like direct
                            // Lua tail calls). Only raw table lookups happen
                            // in this loop, so no GC can run before bargs pin.
                            for (int hops = 0; !target.is_callable() && hops < 200; ++hops) {
                                LuaValue mm = rt_getmetamethod(target, "__call");
                                if (mm.is_nil()) break;
                                bargs.insert(bargs.begin(), target);
                                target = mm;
                            }
                            if (!target.is_callable()) {
                                const Evaluator::NameDesc nd0 = vm_name_desc_for_reg(proto, pc, a);
                                if (nd0.is_some())
                                    throw LuaError("attempt to call " +
                                                   index_err_msg(target, nd0), off);
                                throw LuaError("attempt to call a " +
                                               rt_type_name(target) + " value", off);
                            }
                            LocalVecPin bargs_pin(*this, bargs);
                            const Evaluator::NameDesc nd = vm_name_desc_for_reg(proto, pc, a);

                            // Close current frame's TBC and open upvalues before
                            // reusing its frame and stack region.
                            close_frame_range(*this, th, vm, static_cast<std::uint32_t>(fi),
                                              0, nullptr, off);
                            close_vm_upvalues(th, base);

                            if (target.is_closure() && target.as_closure()->proto) {
                                Closure* new_clo = target.as_closure();
                                Prototype* np = new_clo->proto;
                                const std::uint32_t dst_func = vm.frames[fi].func_slot;
                                const std::uint32_t dst_base = vm.frames[fi].base;
                                const std::uint32_t old_max = vm.frames[fi].proto->max_stack;
                                const std::size_t bcount = bargs.size();

                                const std::size_t span_regs = std::max<std::size_t>(
                                    {np->max_stack, bcount, old_max});
                                if (static_cast<std::size_t>(dst_base) + span_regs > kMaxVMStackSlots)
                                    throw_vm_stack_overflow(off);
                                ensure_stack(vm, static_cast<std::size_t>(dst_base) + span_regs);

                                vm.stack[static_cast<std::size_t>(dst_func)] = target;
                                for (std::size_t i = 0; i < bcount; ++i)
                                    vm.stack[static_cast<std::size_t>(dst_base) + i] = bargs[i];

                                const std::uint32_t old_vararg_base = vm.frames[fi].vararg_base;
                                if (old_vararg_base <= vm.vararg_pool.size())
                                    vm.vararg_pool.resize(old_vararg_base);
                                else
                                    vm.vararg_pool.clear();

                                const std::uint32_t new_vararg_base =
                                    static_cast<std::uint32_t>(vm.vararg_pool.size());
                                std::uint32_t new_vararg_count = 0;
                                if (np->is_vararg && bcount > np->param_count) {
                                    const std::size_t extra = bcount - np->param_count;
                                    for (std::size_t kk = 0; kk < extra; ++kk)
                                        vm.vararg_pool.push_back(bargs[np->param_count + kk]);
                                    new_vararg_count = static_cast<std::uint32_t>(extra);
                                }

                                const std::uint32_t fixed = static_cast<std::uint32_t>(
                                    std::min<std::size_t>(bcount, np->param_count));
                                for (std::uint32_t i = fixed; i < span_regs; ++i)
                                    vm.stack[static_cast<std::size_t>(dst_base) + i] = LuaValue::nil();

                                vm.frames[fi].closure = new_clo;
                                vm.frames[fi].proto = np;
                                vm.frames[fi].pc = 0;
                                vm.frames[fi].vararg_base = new_vararg_base;
                                vm.frames[fi].vararg_count = new_vararg_count;
                                vm.frames[fi].top = dst_base + np->max_stack;
                                vm.frames[fi].tbc_slots.clear();
                                vm.frames[fi].frame_flags |= kVMFrameTailCall;

                                if (FrameInfo* dfi = find_frame_info(fid)) {
                                    dfi->func = target;
                                    dfi->proto = np;
                                    dfi->source = np->source ? np->source->data : m_source;
                                    dfi->cur_line = line_at(np, 0);
                                    dfi->suppress_return = true;
                                    dfi->namewhat = np->line_defined == 0 ? "main" : dfi->namewhat;
                                    if (nd.is_some()) {
                                        dfi->name = nd.name;
                                        dfi->namewhat = namewhat_for_kind(nd.kind);
                                    }
                                }
                                note_vm_top(vm, static_cast<std::size_t>(vm.frames[fi].top));
                                if (m_hook_depth == 0) m_hook.last_line = -1;
                                fire_hook("tail call");
                            } else {
                                CallNdScope nd_scope(*this, nd);
                                ValueVec res = call_value(target, bargs, off, true);
                                LocalVecPin res_pin(*this, res);
                                return_from_call = finish_top_frame(res, false);
                            }
                            break_outer = true;
                            break;
                        }
                        case OpCode::RETURN: {
                            std::uint64_t nres = 0;
                            if (b == 0) {
                                const std::int64_t n =
                                    static_cast<std::int64_t>(vm.frames[fi].top) -
                                    static_cast<std::int64_t>(static_cast<std::uint64_t>(base) + a);
                                nres = n > 0 ? static_cast<std::uint64_t>(n) : 0;
                            } else if (b >= 2) {
                                nres = b - 1;
                            }
                            if (static_cast<std::uint64_t>(base) + a + nres > vm.stack.size())
                                ensure_stack(vm, static_cast<std::size_t>(base) + a + nres);
                            ValueVec rets;
                            rets.reserve(static_cast<std::size_t>(nres));
                            for (std::uint64_t i = 0; i < nres; ++i)
                                rets.push_back(reg(static_cast<std::uint32_t>(a + i)));

                            close_frame_range(*this, th, vm, static_cast<std::uint32_t>(fi),
                                              0, nullptr, off);
                            const bool done_entry = finish_top_frame(rets, true);
                            if (done_entry) {
                                return_from_call = true;
                            }
                            break_outer = true;
                            break;
                        }
                        case OpCode::VARARG: {
                            const std::uint32_t vbase = vm.frames[fi].vararg_base;
                            const std::uint32_t vcount = vm.frames[fi].vararg_count;
                            if (c == 1) {
                                vm.frames[fi].top = base + proto->max_stack;
                            } else if (c >= 2) {
                                const std::uint32_t want = c - 1;
                                ensure_stack(vm, static_cast<std::size_t>(base) + a + want);
                                for (std::uint32_t i = 0; i < want; ++i) {
                                    reg(a + i) = (i < vcount &&
                                                  static_cast<std::size_t>(vbase) + i < vm.vararg_pool.size())
                                        ? vm.vararg_pool[static_cast<std::size_t>(vbase) + i]
                                        : LuaValue::nil();
                                }
                                vm.frames[fi].top = base + proto->max_stack;
                            } else {
                                ensure_stack(vm, static_cast<std::size_t>(base) + a + vcount);
                                for (std::uint32_t i = 0; i < vcount; ++i) {
                                    reg(a + i) = (static_cast<std::size_t>(vbase) + i < vm.vararg_pool.size())
                                        ? vm.vararg_pool[static_cast<std::size_t>(vbase) + i]
                                        : LuaValue::nil();
                                }
                                vm.frames[fi].top = base + a + vcount;
                            }
                            note_vm_top(vm, vm.frames[fi].top);
                            break;
                        }
                        case OpCode::SETTOP:
                            vm.frames[fi].top = base + get_bx(ins);
                            note_vm_top(vm, vm.frames[fi].top);
                            break;
                        case OpCode::CLOSURE: {
                            const std::uint32_t bx = get_bx(ins);
                            if (bx >= proto->children.size() || !proto->children[bx])
                                throw LuaError("CLOSURE child index out of range", off);
                            Prototype* cp = proto->children[bx];
                            Closure* nc = m_heap.make_bytecode_closure(cp);
                            reg(a) = LuaValue::closure(nc); // root nc on stack immediately
                            nc->upvalues.reserve(cp->upvalues.size());
                            for (const UpvalueDesc& u : cp->upvalues) {
                                UpValCell* uv = nullptr;
                                if (u.in_parent_stack) {
                                    uv = find_or_create_open_upvalue(
                                        *this, th, base + u.index);
                                } else {
                                    uv = upcell(u.index);
                                }
                                nc->upvalues.push_back(uv);
                            }
                            break;
                        }
                        case OpCode::CLOSE:
                            close_frame_range(*this, th, vm, static_cast<std::uint32_t>(fi),
                                              a, nullptr, off);
                            note_vm_top(vm, static_cast<std::size_t>(base) + proto->max_stack);
                            break;
                        case OpCode::TBC: {
                            auto& slots = vm.frames[fi].tbc_slots;
                            for (std::uint32_t r : slots) {
                                if (r == a) throw LuaError("duplicate <close> register", off);
                            }
                            auto it = std::upper_bound(slots.begin(), slots.end(), a);
                            slots.insert(it, a);
                            break;
                        }
                        case OpCode::JMP: {
                            const std::int32_t sj = get_sj(ins);
                            const auto target = jump_target(pc, sj, proto->code.size());
                            if (!target)
                                throw LuaError("jump target out of range", off);
                            following_pc = *target;
                            if (sj < 0) {
                                tick_count_hook();
                                back_edge = true;
                            }
                            break;
                        }
                        case OpCode::TEST:
                            if (reg(a).truthy() != k) following_pc = pc + 2;
                            break;
                        case OpCode::TESTSET:
                            if (reg(b).truthy() != k) {
                                following_pc = pc + 2;
                            } else {
                                reg(a) = reg(b);
                                following_pc = next_pc;
                            }
                            break;
                        case OpCode::EQ:
                            if (rt_binop(BinOpKind::Eq, reg(a), reg(b), off).as_bool() != k)
                                following_pc = pc + 2;
                            break;
                        case OpCode::LT:
                            if (rt_binop(BinOpKind::Lt, reg(a), reg(b), off).as_bool() != k)
                                following_pc = pc + 2;
                            break;
                        case OpCode::LE:
                            if (rt_binop(BinOpKind::Le, reg(a), reg(b), off).as_bool() != k)
                                following_pc = pc + 2;
                            break;
                        case OpCode::EQK:
                            if (rt_binop(BinOpKind::Eq, reg(a), kconst(b), off).as_bool() != k)
                                following_pc = pc + 2;
                            break;
                        case OpCode::EQI: case OpCode::LTI: case OpCode::LEI:
                        case OpCode::GTI: case OpCode::GEI: {
                            const long long imm = static_cast<long long>(b) - kImmOffset;
                            BinOpKind bk = BinOpKind::Eq;
                            switch (op) {
                            case OpCode::EQI: bk = BinOpKind::Eq; break;
                            case OpCode::LTI: bk = BinOpKind::Lt; break;
                            case OpCode::LEI: bk = BinOpKind::Le; break;
                            case OpCode::GTI: bk = BinOpKind::Gt; break;
                            default:          bk = BinOpKind::Ge; break;
                            }
                            const LuaValue rimm = LuaValue::integer(imm);
                            const bool cond = rt_binop(bk, reg(a), rimm, off).as_bool();
                            if (cond != k) following_pc = pc + 2;
                            break;
                        }
                        case OpCode::ADDI:
                            reg(a) = rt_binop(BinOpKind::Add, reg(b),
                                              LuaValue::integer(static_cast<long long>(c) - kImmOffset), off);
                            break;
                        case OpCode::UNM: case OpCode::BNOT:
                        case OpCode::NOT: case OpCode::LEN: {
                            UnOpKind uk = UnOpKind::Neg;
                            switch (op) {
                            case OpCode::UNM:  uk = UnOpKind::Neg; break;
                            case OpCode::BNOT: uk = UnOpKind::BNot; break;
                            case OpCode::NOT:  uk = UnOpKind::Not; break;
                            default:           uk = UnOpKind::Len; break;
                            }
                            reg(a) = rt_unop(uk, reg(b), off);
                            break;
                        }
                        case OpCode::CONCAT: {
                            if (b == c) {
                                const LuaValue v = reg(b);
                                if (v.is_str()) {
                                    reg(a) = v;
                                } else if (v.is_number()) {
                                    reg(a) = LuaValue::str(m_heap.make_string(concat_part(v)));
                                } else {
                                    throw LuaError("attempt to concatenate a " +
                                                   rt_type_name(v) + " value", off);
                                }
                            } else {
                                LuaValue acc = reg(c);
                                Evaluator::RootGuard acc_pin(*this, acc);
                                for (std::int64_t i = static_cast<std::int64_t>(c) - 1;
                                     i >= static_cast<std::int64_t>(b); --i) {
                                    const LuaValue lv = vm.stack[static_cast<std::size_t>(base) +
                                                                 static_cast<std::size_t>(i)];
                                    acc = rt_binop(BinOpKind::Concat, lv, acc, off);
                                }
                                reg(a) = acc;
                            }
                            break;
                        }
                        case OpCode::FORPREP: {
                            const LuaValue initv = reg(a);
                            const LuaValue limv = reg(a + 1);
                            const LuaValue stepv = reg(a + 2);
                            double init = 0.0, lim = 0.0, step = 0.0;
                            if (!for_num(initv, init))
                                throw LuaError("'for' initial value must be a number", off);
                            if (!for_num(limv, lim))
                                throw LuaError("'for' limit must be a number", off);
                            if (!for_num(stepv, step))
                                throw LuaError("'for' step must be a number", off);
                            if (step == 0.0)
                                throw LuaError("'for' step is zero", off);
                            const bool int_loop = initv.is_int() && limv.is_int() && stepv.is_int();
                            bool empty = false;
                            if (int_loop) {
                                const long long ii = static_cast<long long>(init);
                                const long long il = static_cast<long long>(lim);
                                const long long is = static_cast<long long>(step);
                                empty = is > 0 ? ii > il : ii < il;
                                reg(a) = LuaValue::integer(ii);
                                reg(a + 3) = LuaValue::integer(ii);
                            } else {
                                empty = step > 0.0 ? init > lim : init < lim;
                                reg(a) = LuaValue::flt(init);
                                reg(a + 1) = LuaValue::flt(lim);
                                reg(a + 2) = LuaValue::flt(step);
                                reg(a + 3) = LuaValue::flt(init);
                            }
                            if (empty) {
                                const auto target = jump_target(pc, get_sbx(ins), proto->code.size());
                                if (!target) throw LuaError("FORPREP target out of range", off);
                                following_pc = *target;
                            }
                            break;
                        }
                        case OpCode::FORLOOP: {
                            bool again = false;
                            if (reg(a).is_int() && reg(a + 2).is_int()) {
                                const long long step_i = reg(a + 2).as_int();
                                const long long lim_i = reg(a + 1).is_int()
                                    ? reg(a + 1).as_int()
                                    : static_cast<long long>(to_double(reg(a + 1)));
                                const long long next_i = static_cast<long long>(
                                    static_cast<unsigned long long>(reg(a).as_int()) +
                                    static_cast<unsigned long long>(step_i));
                                again = step_i > 0 ? next_i <= lim_i : next_i >= lim_i;
                                if (again) {
                                    reg(a) = LuaValue::integer(next_i);
                                    reg(a + 3) = LuaValue::integer(next_i);
                                }
                            } else {
                                const double step_f = to_double(reg(a + 2));
                                const double lim_f = to_double(reg(a + 1));
                                const double next_f = to_double(reg(a)) + step_f;
                                again = step_f > 0.0 ? next_f <= lim_f : next_f >= lim_f;
                                if (again) {
                                    reg(a) = LuaValue::flt(next_f);
                                    reg(a + 3) = LuaValue::flt(next_f);
                                }
                            }
                            if (again) {
                                const auto target = jump_target(pc, get_sbx(ins), proto->code.size());
                                if (!target) throw LuaError("FORLOOP target out of range", off);
                                following_pc = *target;
                                tick_count_hook();
                                back_edge = true;
                            }
                            break;
                        }
                        case OpCode::TFORCALL: {
                            LuaValue iter = reg(a);
                            Evaluator::RootGuard iter_pin(*this, iter);
                            ValueVec args2{reg(a + 1), reg(a + 2)};
                            LocalVecPin args_pin(*this, args2);
                            ValueVec res = call_value(iter, std::move(args2), off, false);
                            LocalVecPin res_pin(*this, res);
                            ensure_stack(vm, static_cast<std::size_t>(base) + a + 4 + c);
                            for (std::uint32_t i = 0; i < c; ++i)
                                reg(a + 4 + i) = i < res.size() ? res[i] : LuaValue::nil();
                            note_vm_top(vm, static_cast<std::size_t>(base) + a + 4 + c);
                            break;
                        }
                        case OpCode::TFORLOOP: {
                            if (!reg(a + 4).is_nil()) {
                                reg(a + 2) = reg(a + 4);
                                const auto target = jump_target(pc, get_sbx(ins), proto->code.size());
                                if (!target) throw LuaError("TFORLOOP target out of range", off);
                                following_pc = *target;
                                tick_count_hook();
                                back_edge = true;
                            }
                            break;
                        }
                        case OpCode::EXTRAARG:
                            throw LuaError("orphan EXTRAARG executed", off);
                        default:
                            if (op >= OpCode::ADD && op <= OpCode::SHR) {
                                const BinOpKind bk = binop_kind_for_opcode(op);
                                const LuaValue lv = reg(b);
                                const LuaValue rv = k ? kconst(c) : reg(c);
                                reg(a) = rt_binop(bk, lv, rv, off);
                            } else {
                                throw LuaError("unimplemented bytecode opcode", off);
                            }
                            break;
                        }

                        if (return_from_call) {
                            recompute_vm_top(vm);
                            return entry_results;
                        }
                        if (break_outer) {
                            // pc was already synced to resume target before
                            // pushing/popping frames.
                            break;
                        }
                        pc = following_pc;
                        vm.frames[fi].pc = pc;

                        // Line hook on line change (only when hook installed).
                        if ((m_hook.mask & HOOK_LINE) && m_hook_depth == 0 &&
                            m_hook.func.is_callable()) {
                            const int ln = static_cast<int>(line_at(proto, pc));
                            if (ln > 0 && ln != m_hook.last_line) {
                                m_hook.last_line = ln;
                                fire_hook("line", ln);
                            }
                        }
                        // Automatic GC safe point at instruction boundaries:
                        // non-destructive mark-sweep after normalizing vm.top.
                        const bool sg_instr = stress_gc_due();
                        if (vm_gc_due() || sg_instr) vm_gc_safe_point(th, vm, back_edge, sg_instr);
                    }
                }

                recompute_vm_top(vm);
                return entry_results;
            } catch (LuaError& le) {
                if (!le.has_position() && !le.from_error())
                    le.position(format_runtime_error(le));
                LuaValue err_obj = (!le.obj().is_nil() || le.from_error())
                    ? le.obj()
                    : LuaValue::str(m_heap.make_string(format_runtime_error(le)));
                Evaluator::RootGuard err_pin(*this, err_obj);
                std::optional<LuaError> close_err;
                unwind_activation(&err_obj, &close_err);
                if (close_err) throw std::move(*close_err);
                throw;
            } catch (...) {
                unwind_activation(nullptr, nullptr);
                throw;
            }
        }

        void Evaluator::trim_vm_roots_for_gc()
        {
            Thread* threads[2] = { m_main_thread, m_running };
            for (Thread* th : threads) {
                if (!th || !th->vm || th->vm->frames.empty()) continue;
                VMState& vm = *th->vm;
                std::size_t bound = vm.top;
                const VMFrame& f = vm.frames.back();
                if (!f.proto) continue;
                if (f.pc >= 1 && f.pc <= f.proto->code.size()) {
                    const Instruction ins = f.proto->code[f.pc - 1];
                    const auto op = to_opcode(get_op(ins));
                    if (op == OpCode::CALL || op == OpCode::TAILCALL) {
                        const std::uint32_t a = get_a(ins);
                        const std::uint32_t b = get_b(ins);
                        std::size_t nargs = 0;
                        const std::size_t fslot = static_cast<std::size_t>(f.base) + a;
                        if (b != 0) {
                            nargs = b - 1;
                        } else {
                            const std::size_t ftop = f.top;
                            nargs = ftop > fslot + 1 ? ftop - fslot - 1 : 0;
                        }
                        const std::size_t call_end = fslot + 1 + nargs;
                        if (call_end < bound) bound = call_end;
                    }
                }
                const std::uint32_t pc = f.pc < f.proto->code.size()
                    ? f.pc : (f.proto->code.empty() ? 0 : f.proto->code.size() - 1);
                for (const LocalDebug& ld : f.proto->locals) {
                    if (ld.reg < f.proto->max_stack &&
                        ld.start_pc <= pc && pc < ld.end_pc) {
                        const std::size_t lend = static_cast<std::size_t>(f.base) + ld.reg + 1;
                        if (lend > bound) bound = lend;
                    }
                }
                for (UpValCell* uv : vm.open_upvalues) {
                    if (uv && uv->open_thread == th) {
                        const std::size_t uend = static_cast<std::size_t>(uv->open_index) + 1;
                        if (uend > bound) bound = uend;
                    }
                }
                const std::size_t lim = std::min(vm.top, vm.stack.size());
                for (std::size_t i = bound; i < lim; ++i)
                    vm.stack[i] = LuaValue::nil();
                vm.top = bound;
                if (vm.stack.size() < vm.top)
                    vm.stack.resize(vm.top, LuaValue::nil());
            }
        }

        void Evaluator::vm_gc_safe_point(Thread* /*th*/, VMState& vm,
                                         bool /*clear_dead_temps*/, bool force)
        {
            if (!force && !vm_gc_due()) return;
            // Non-destructive between-instruction GC: never clear VM registers
            // using LocalDebug intervals (expression temporaries, arguments and
            // pre-start_pc values live in registers above/outside LocalDebug
            // slots). Only normalize vm.top to active frame windows and run GC.
            recompute_vm_top(vm);
            gc_force();
        }

    } // namespace lua
} // namespace ys
