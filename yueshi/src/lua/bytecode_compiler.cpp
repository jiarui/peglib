#include "lua/bytecode_backend.h"
#include "lua/bytecode_compiler.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "lua/heap.h"
#include "lua/vm.h"
#include "peglib/context.h"

namespace ys
{
    namespace lua
    {
        // -------------------------------------------------------------------
        // LoweringContext basics
        // -------------------------------------------------------------------
        std::uint32_t LoweringContext::line_for_tok(std::size_t tok) const noexcept
        {
            if (token_lines.empty()) return 1;
            if (tok >= token_lines.size()) return token_lines.back();
            return token_lines[tok];
        }

        std::uint32_t LoweringContext::line_for_byte(std::size_t byte) const noexcept
        {
            if (!in || token_lines.empty()) return cur_line ? cur_line : 1;
            const std::size_t count = token_lines.size();
            std::size_t lo = 0, hi = count;
            // Find last token index with start <= byte.
            while (lo < hi) {
                const std::size_t mid = lo + (hi - lo) / 2;
                if (in->at(mid).start <= byte) lo = mid + 1;
                else hi = mid;
            }
            const std::size_t idx = (lo == 0) ? 0 : (lo - 1);
            return token_lines[idx];
        }

        std::size_t LoweringContext::byte_of_tok(std::size_t tok) const noexcept
        {
            if (!in) return 0;
            if (tok < token_lines.size()) return in->at(tok).start;
            return 0;
        }

        std::size_t LoweringContext::end_byte_of_span(peg::Span sp) const noexcept
        {
            if (!in || sp.end == 0) return byte_of_tok(sp.start);
            return in->at(sp.end - 1).end;
        }

        std::uint32_t LoweringContext::emit_abc(OpCode op, std::uint32_t a,
                                                std::uint32_t b, std::uint32_t c, bool k)
        {
            return fs().proto.emit_abc(op, a, b, c, k, cur_line);
        }

        std::uint32_t LoweringContext::emit_abx(OpCode op, std::uint32_t a, std::uint32_t bx)
        {
            return fs().proto.emit_abx(op, a, bx, cur_line);
        }

        std::uint32_t LoweringContext::emit_asbx(OpCode op, std::uint32_t a, std::int32_t sbx)
        {
            return fs().proto.emit_asbx(op, a, sbx, cur_line);
        }

        std::uint32_t LoweringContext::emit_j(OpCode op, std::int32_t sj)
        {
            return fs().proto.emit_j(op, sj, cur_line);
        }

        std::uint32_t LoweringContext::emit_ax(OpCode op, std::uint32_t ax)
        {
            return fs().proto.emit_ax(op, ax, cur_line);
        }

        void LoweringContext::note_reg(std::uint32_t r)
        {
            if (r >= kMaxStack)
                throw LuaError("too many registers", cur_byte_off);
            fs().proto.touch_register(r);
            if (fs().max_reg < r + 1) fs().max_reg = r + 1;
        }

        std::uint32_t LoweringContext::alloc_reg()
        {
            const std::uint32_t r = fs().next_reg;
            note_reg(r);
            fs().next_reg = r + 1;
            return r;
        }

        void LoweringContext::release_to_local_watermark()
        {
            fs().next_reg = static_cast<std::uint32_t>(fs().locals.size());
        }

        std::uint32_t LoweringContext::alloc_contiguous(std::uint32_t n)
        {
            const std::uint32_t base = fs().next_reg;
            if (n == 0) return base;
            if (static_cast<std::uint64_t>(base) + n > kMaxStack)
                throw LuaError("too many registers", cur_byte_off);
            for (std::uint32_t i = 0; i < n; ++i) note_reg(base + i);
            fs().next_reg = base + n;
            return base;
        }

        void LoweringContext::push_function(bool method_self)
        {
            FunctionState* parent_fs = func_stack.empty() ? nullptr : &func_stack.back();
            FunctionState child;
            child.parent = parent_fs;
            child.method_self = method_self;
            child.proto.set_source(chunkname);
            func_stack.push_back(std::move(child));
        }

        void LoweringContext::bind_function_params(const ParamListSem& pl, bool implicit_self)
        {
            FunctionState& f = fs();
            if (f.params_bound) return;
            const std::uint32_t offset = implicit_self ? 1u : 0u;
            const std::uint32_t fixed = pl.names.count + offset;
            if (fixed > kMaxParams) throw LuaError("too many parameters", cur_byte_off);

            for (std::uint32_t i = 0; i < fixed; ++i) {
                std::string_view pname{"self"};
                if (i >= offset) {
                    const auto& nr = std::get<NameRefSem>(
                        arena[pl.names.begin + (i - offset)].v);
                    pname = nr.text;
                }
                LocalVar lv;
                lv.name = pname;
                lv.reg = i;
                lv.start_pc = 0;
                lv.debug_index = static_cast<std::uint32_t>(f.proto.locals().size());
                const std::uint32_t name_const = f.proto.add_string(*heap, pname);
                f.proto.add_local(name_const, i, 0, 0);
                f.locals.push_back(lv);
            }
            f.next_reg = fixed;
            f.nactvar = fixed;
            if (f.max_reg < fixed) f.max_reg = fixed;
            f.proto.set_param_count(fixed);
            f.proto.set_vararg(pl.is_vararg);
            f.params_bound = true;
        }

        void LoweringContext::enter_block()
        {
            FunctionState& f = fs();
            if (!f.params_bound)
                bind_function_params(ParamListSem{}, f.method_self);
            release_to_local_watermark();
            BlockState b;
            b.first_local = f.locals.size();
            b.reg_base = f.next_reg;
            b.base_nactvar = f.nactvar;
            b.first_label = f.labels.size();
            b.first_goto = f.pending_gotos.size();
            b.needs_close = false;
            f.blocks.push_back(b);
        }

        void LoweringContext::leave_block()
        {
            FunctionState& f = fs();
            if (f.blocks.empty()) return;
            const BlockState b = f.blocks.back();
            if (b.needs_close) {
                emit_abc(OpCode::CLOSE, b.reg_base, 0, 0, false);
                const std::size_t leaving_idx = f.blocks.size() - 1;
                for (LoopCtx& lp : f.loop_stack) {
                    if (lp.outer_block_count <= leaving_idx) {
                        lp.needs_close = true;
                        lp.close_min_reg = std::min(lp.close_min_reg, b.reg_base);
                    }
                }
            }
            if (b.first_label <= f.labels.size())
                f.labels.resize(b.first_label);
            for (std::size_t i = b.first_goto; i < f.pending_gotos.size(); ++i) {
                if (f.pending_gotos[i].nactvar > b.base_nactvar)
                    f.pending_gotos[i].nactvar = b.base_nactvar;
            }
            const std::uint32_t end_pc = static_cast<std::uint32_t>(f.proto.code().size());
            for (std::size_t i = b.first_local; i < f.locals.size(); ++i)
                f.proto.locals()[f.locals[i].debug_index].end_pc = end_pc;
            f.locals.resize(b.first_local);
            f.nactvar = b.base_nactvar;
            f.next_reg = static_cast<std::uint32_t>(b.first_local);
            f.blocks.pop_back();
        }

        void LoweringContext::mark_block_captured(std::uint32_t local_reg)
        {
            FunctionState& f = fs();
            for (auto it = f.blocks.rbegin(); it != f.blocks.rend(); ++it) {
                if (it->reg_base <= local_reg) {
                    it->needs_close = true;
                    break;
                }
            }
        }

        void LoweringContext::enter_table()
        {
            const std::uint32_t t_reg = alloc_reg();
            emit_abx(OpCode::NEWTABLE, t_reg, 0);
            TableBuildCtx ctx;
            ctx.table_reg = t_reg;
            ctx.next_array_index = 1;
            table_stack.push_back(ctx);
        }

        // -------------------------------------------------------------------
        // Name and upvalue resolution
        // -------------------------------------------------------------------
        ExprDesc LoweringContext::resolve_var_in(FunctionState& fn,
                                                std::string_view name,
                                                bool& out_const)
        {
            for (auto it = fn.locals.rbegin(); it != fn.locals.rend(); ++it) {
                if (it->name == name) {
                    out_const = it->is_const;
                    ExprDesc e;
                    e.kind = ExprDesc::Kind::Local;
                    e.a = it->reg;
                    return e;
                }
            }

            if (fn.parent) {
                bool p_const = false;
                ExprDesc pdesc = resolve_var_in(*fn.parent, name, p_const);
                if (pdesc.kind == ExprDesc::Kind::Local) {
                    for (auto it = fn.parent->locals.rbegin();
                         it != fn.parent->locals.rend(); ++it) {
                        if (it->reg == pdesc.a) {
                            it->captured = true;
                            for (auto bit = fn.parent->blocks.rbegin();
                                 bit != fn.parent->blocks.rend(); ++bit) {
                                if (bit->reg_base <= it->reg) {
                                    bit->needs_close = true;
                                    break;
                                }
                            }
                            break;
                        }
                    }
                    const std::uint32_t nc = fn.proto.add_string(*heap, name);
                    const std::uint32_t uidx = fn.proto.add_upvalue({nc, pdesc.a, true, p_const});
                    out_const = p_const;
                    ExprDesc e;
                    e.kind = ExprDesc::Kind::Upvalue;
                    e.a = uidx;
                    return e;
                }
                if (pdesc.kind == ExprDesc::Kind::Upvalue) {
                    const std::uint32_t nc = fn.proto.add_string(*heap, name);
                    const std::uint32_t uidx = fn.proto.add_upvalue({nc, pdesc.a, false, p_const});
                    out_const = p_const;
                    ExprDesc e;
                    e.kind = ExprDesc::Kind::Upvalue;
                    e.a = uidx;
                    return e;
                }
            } else {
                // Root frame's own closed upvalues (e.g. _ENV bound by make_root_closure).
                const auto& uvs = fn.proto.upvalues();
                const auto& consts = fn.proto.constants();
                for (std::size_t i = 0; i < uvs.size(); ++i) {
                    const auto ni = uvs[i].name;
                    if (ni == kNoDebugName || ni >= consts.size()) continue;
                    const LuaValue& cv = consts[ni];
                    if (cv.is_str() && cv.as_str() && cv.as_str()->data == name) {
                        out_const = uvs[i].is_const;
                        ExprDesc e;
                        e.kind = ExprDesc::Kind::Upvalue;
                        e.a = static_cast<std::uint32_t>(i);
                        return e;
                    }
                }
            }

            ExprDesc none;
            none.kind = ExprDesc::Kind::Global; // sentinel: not a local/upvalue
            return none;
        }

        std::optional<ExprDesc> LoweringContext::lookup_local_or_upvalue(
            std::string_view name)
        {
            bool is_const = false;
            ExprDesc e = resolve_var_in(fs(), name, is_const);
            if (e.kind == ExprDesc::Kind::Global) return std::nullopt;
            return e;
        }

        ExprDesc LoweringContext::resolve_var(std::string_view name, std::size_t byte_off)
        {
            if (auto local = lookup_local_or_upvalue(name)) {
                local->source_offset = byte_off;
                return *local;
            }
            const auto env_loc = lookup_local_or_upvalue("_ENV");
            const std::uint32_t key_idx = fs().proto.add_string(*heap, name);
            ExprDesc e;
            e.source_offset = byte_off;
            e.key_is_const = true;
            e.b = key_idx;
            if (env_loc && env_loc->kind == ExprDesc::Kind::Local) {
                e.kind = ExprDesc::Kind::Indexed;
                e.a = env_loc->a; // local _ENV table register
                return e;
            }
            e.kind = ExprDesc::Kind::Global;
            e.a = env_loc ? env_loc->a : 0; // _ENV upvalue index (0 at root)
            return e;
        }

        std::optional<std::size_t> LoweringContext::active_local_index_by_reg(
            std::uint32_t reg) const
        {
            const FunctionState& f = fs();
            for (std::size_t i = f.locals.size(); i-- > 0;) {
                if (f.locals[i].reg == reg) return i;
            }
            return std::nullopt;
        }

        // -------------------------------------------------------------------
        // Expression materialization and register moves
        // -------------------------------------------------------------------
        void LoweringContext::reserve_through(std::uint32_t end_reg)
        {
            if (end_reg == 0) return;
            for (std::uint32_t r = fs().next_reg; r < end_reg; ++r) note_reg(r);
            if (fs().next_reg < end_reg) fs().next_reg = end_reg;
        }

        ExprDesc LoweringContext::exp2freshreg(const ExprDesc& e)
        {
            const std::uint32_t r = alloc_reg();
            exp2reg(e, r);
            ExprDesc out;
            out.kind = ExprDesc::Kind::Local;
            out.a = r;
            out.source_offset = e.source_offset;
            return out;
        }

        void LoweringContext::emit_move_open(std::uint32_t dst, std::uint32_t src)
        {
            note_reg(dst);
            note_reg(src);
            emit_abc(OpCode::MOVEOPEN, dst, src, 0, false);
        }

        void LoweringContext::patch_instr_c(std::uint32_t pc, std::uint32_t c_code)
        {
            auto& code = fs().proto.code();
            if (pc >= code.size()) throw std::logic_error("patch_instr_c bad pc");
            code[pc] = with_c_field(code[pc], c_code);
        }

        void LoweringContext::emit_load_nil_range(std::uint32_t first_reg,
                                                  std::uint32_t count)
        {
            if (count == 0) return;
            note_reg(first_reg);
            note_reg(first_reg + count - 1);
            emit_abc(OpCode::LOADNIL, first_reg, count - 1, 0, false);
        }

        void LoweringContext::exp2reg(const ExprDesc& e, std::uint32_t dst)
        {
            note_reg(dst);
            switch (e.kind) {
            case ExprDesc::Kind::Nil:
            case ExprDesc::Kind::Void:
                emit_abc(OpCode::LOADNIL, dst, 0, 0, false);
                return;
            case ExprDesc::Kind::Bool:
                emit_abc(OpCode::LOADBOOL, dst, e.a ? 1u : 0u, 0, false);
                return;
            case ExprDesc::Kind::Constant:
            case ExprDesc::Kind::Int:
            case ExprDesc::Kind::Flt:
                if (e.a <= kMaxBx) {
                    emit_abx(OpCode::LOADK, dst, e.a);
                } else {
                    emit_abc(OpCode::LOADKX, dst, 0, 0, false);
                    emit_ax(OpCode::EXTRAARG, e.a);
                }
                return;
            case ExprDesc::Kind::Local:
                if (e.a != dst) emit_abc(OpCode::MOVE, dst, e.a, 0, false);
                return;
            case ExprDesc::Kind::Upvalue:
                emit_abc(OpCode::GETUPVAL, dst, e.a, 0, false);
                return;
            case ExprDesc::Kind::Global: {
                if (e.b < 256) {
                    emit_abc(OpCode::GETTABUP, dst, e.a, e.b, true);
                } else {
                    const std::uint32_t kreg = alloc_reg();
                    if (e.b <= kMaxBx) emit_abx(OpCode::LOADK, kreg, e.b);
                    else {
                        emit_abc(OpCode::LOADKX, kreg, 0, 0, false);
                        emit_ax(OpCode::EXTRAARG, e.b);
                    }
                    emit_abc(OpCode::GETUPVAL, dst, e.a, 0, false);
                    emit_abc(OpCode::GETTABLE, dst, dst, kreg, false);
                }
                return;
            }
            case ExprDesc::Kind::Indexed: {
                if (!e.key_is_const) {
                    emit_abc(OpCode::GETTABLE, dst, e.a, e.b, false);
                } else if (e.b < 256) {
                    emit_abc(OpCode::GETTABLE, dst, e.a, e.b, true);
                } else {
                    const std::uint32_t kreg = alloc_reg();
                    if (e.b <= kMaxBx) emit_abx(OpCode::LOADK, kreg, e.b);
                    else {
                        emit_abc(OpCode::LOADKX, kreg, 0, 0, false);
                        emit_ax(OpCode::EXTRAARG, e.b);
                    }
                    emit_abc(OpCode::GETTABLE, dst, e.a, kreg, false);
                }
                return;
            }
            case ExprDesc::Kind::Relocatable: {
                auto& code = fs().proto.code();
                if (e.a >= code.size()) throw std::logic_error("Relocatable bad pc");
                code[e.a] = with_a_field(code[e.a], dst);
                return;
            }
            case ExprDesc::Kind::Call: {
                auto& code = fs().proto.code();
                if (e.a >= code.size()) throw std::logic_error("Call bad pc");
                patch_instr_c(e.a, 2); // 1 result
                const std::uint32_t src_reg = get_a(code[e.a]);
                if (src_reg != dst) emit_abc(OpCode::MOVE, dst, src_reg, 0, false);
                return;
            }
            case ExprDesc::Kind::Vararg: {
                if (e.a == kNoInstrPc) {
                    emit_abc(OpCode::VARARG, dst, 0, 2, false);
                    return;
                }
                auto& code = fs().proto.code();
                if (e.a >= code.size()) throw std::logic_error("Vararg bad pc");
                patch_instr_c(e.a, 2);
                const std::uint32_t src_reg = get_a(code[e.a]);
                if (src_reg != dst) emit_abc(OpCode::MOVE, dst, src_reg, 0, false);
                return;
            }
            case ExprDesc::Kind::Jump: {
                const std::uint32_t t_pc = static_cast<std::uint32_t>(fs().proto.code().size());
                emit_abc(OpCode::LOADBOOL, dst, 1, 1, false); // true then skip next
                emit_abc(OpCode::LOADBOOL, dst, 0, 0, false); // false
                patch_jump_list(e.true_jumps, t_pc);
                patch_jump_list(e.false_jumps, t_pc + 1);
                return;
            }
            }
        }

        std::uint32_t LoweringContext::exp2anyreg(const ExprDesc& e)
        {
            if (e.kind == ExprDesc::Kind::Local) return e.a;
            return exp2freshreg(e).a;
        }

        void LoweringContext::emit_parallel_move(
            const std::vector<std::uint32_t>& srcs,
            const std::vector<std::uint32_t>& dsts,
            std::uint32_t scratch_reg)
        {
            const std::size_t n = std::min(srcs.size(), dsts.size());
            if (n == 0) return;
            struct Item {
                std::uint32_t cur_src;
                std::uint32_t dst;
                bool done{false};
            };
            std::vector<Item> items(n);
            std::uint32_t hi = 0;
            for (std::size_t i = 0; i < n; ++i) {
                note_reg(srcs[i]);
                note_reg(dsts[i]);
                items[i] = Item{srcs[i], dsts[i], false};
                hi = std::max(hi, std::max(srcs[i], dsts[i]) + 1);
            }
            std::size_t remaining = n;
            uint32_t scratch = scratch_reg;
            if (scratch == kNoInstrPc) {
                reserve_through(hi);
                scratch = alloc_reg();
            }
            while (remaining > 0) {
                bool progressed = false;
                for (std::size_t i = 0; i < n; ++i) {
                    if (items[i].done) continue;
                    bool needed_by_other = false;
                    for (std::size_t j = 0; j < n; ++j) {
                        if (j != i && !items[j].done && items[j].cur_src == items[i].dst) {
                            needed_by_other = true;
                            break;
                        }
                    }
                    if (!needed_by_other) {
                        if (items[i].cur_src != items[i].dst)
                            emit_abc(OpCode::MOVE, items[i].dst, items[i].cur_src, 0, false);
                        items[i].done = true;
                        --remaining;
                        progressed = true;
                        break;
                    }
                }
                if (!progressed) {
                    std::size_t k = 0;
                    while (k < n && items[k].done) ++k;
                    const std::uint32_t saved = items[k].cur_src;
                    if (saved != scratch)
                        emit_abc(OpCode::MOVE, scratch, saved, 0, false);
                    for (std::size_t j = 0; j < n; ++j) {
                        if (!items[j].done && items[j].cur_src == saved)
                            items[j].cur_src = scratch;
                    }
                }
            }
        }

        // -------------------------------------------------------------------
        // Jump lists
        // -------------------------------------------------------------------
        void LoweringContext::set_jmp_sj(std::uint32_t pc, std::int32_t sj)
        {
            auto& code = fs().proto.code();
            if (pc >= code.size()) throw std::logic_error("set_jmp_sj bad pc");
            const auto enc = try_encode_j(to_opcode(get_op(code[pc])), sj);
            if (!enc) throw std::invalid_argument("jump link offset out of range");
            code[pc] = *enc;
        }

        std::int32_t LoweringContext::emit_jump()
        {
            const std::uint32_t pc = emit_j(OpCode::JMP, 0);
            return static_cast<std::int32_t>(pc);
        }

        void LoweringContext::link_jump(std::int32_t& head, std::int32_t pc)
        {
            const std::int64_t next_off = (head == kEmptyJumps)
                ? 0 : static_cast<std::int64_t>(head) - static_cast<std::int64_t>(pc) - 1;
            if (next_off < kMinSJ || next_off > kMaxSJ)
                throw std::invalid_argument("jump link chain too long");
            set_jmp_sj(static_cast<std::uint32_t>(pc), static_cast<std::int32_t>(next_off));
            head = pc;
        }

        void LoweringContext::patch_jump_list(std::int32_t head, std::uint64_t target_pc)
        {
            std::int32_t pc = head;
            std::size_t steps = 0;
            const std::size_t max_steps = fs().proto.code().size() + 1;
            while (pc >= 0) {
                if (++steps > max_steps)
                    throw std::logic_error("cyclic jump list detected");
                const std::uint32_t upc = static_cast<std::uint32_t>(pc);
                const auto& code = fs().proto.code();
                if (upc >= code.size()) throw std::logic_error("jump list pc out of range");
                const std::int32_t link_off = get_sj(code[upc]);
                std::int64_t next_pc = -1;
                if (link_off != 0)
                    next_pc = static_cast<std::int64_t>(pc) + 1 + link_off;
                const std::int64_t target_off = static_cast<std::int64_t>(target_pc) -
                    static_cast<std::int64_t>(pc) - 1;
                if (target_off < kMinSJ || target_off > kMaxSJ)
                    throw std::invalid_argument("patched jump target out of range");
                set_jmp_sj(upc, static_cast<std::int32_t>(target_off));
                pc = next_pc < 0 ? -1 : static_cast<std::int32_t>(next_pc);
            }
        }

        std::uint32_t LoweringContext::finish_loop_tail(std::int32_t exit_jumps,
                                                        bool needs_fallthrough_skip)
        {
            FunctionState& f = fs();
            LoopCtx lp = f.loop_stack.back();
            f.loop_stack.pop_back();

            const bool has_breaks = (lp.break_jumps != kEmptyJumps);
            const bool need_break_close = has_breaks && lp.needs_close;
            std::int32_t all_end_jumps = exit_jumps;

            if (need_break_close && needs_fallthrough_skip) {
                const std::int32_t sj = emit_jump();
                link_jump(all_end_jumps, sj);
            }

            std::uint32_t break_stub_pc = 0;
            if (need_break_close) {
                break_stub_pc = static_cast<std::uint32_t>(f.proto.code().size());
                emit_abc(OpCode::CLOSE, lp.close_min_reg, 0, 0, false);
                const std::int32_t b_end = emit_jump();
                link_jump(all_end_jumps, b_end);
            }

            const std::uint32_t after_landing = static_cast<std::uint32_t>(f.proto.code().size());
            emit_j(OpCode::JMP, 0);
            patch_jump_list(all_end_jumps, after_landing);
            if (has_breaks) {
                patch_jump_list(lp.break_jumps,
                                need_break_close ? break_stub_pc : after_landing);
            }
            return after_landing;
        }

        void LoweringContext::resolve_function_gotos(FunctionState& f,
                                                     std::uint32_t epilogue_return_pc)
        {
            if (!f.pending_gotos.empty()) {
                const PendingGoto& gd = f.pending_gotos.back();
                throw LuaError("no visible label '" + gd.name +
                               "' for <goto> at line " + std::to_string(gd.line),
                               gd.byte_off);
            }

            const std::uint32_t body_end_pc = static_cast<std::uint32_t>(f.proto.code().size());
            if (epilogue_return_pc >= body_end_pc)
                throw std::logic_error("epilogue return must precede goto stubs");

            for (const ResolvedGoto& rg : f.resolved_gotos) {
                const std::uint32_t target =
                    (rg.target_pc >= body_end_pc) ? epilogue_return_pc : rg.target_pc;
                const std::uint32_t stub_pc = static_cast<std::uint32_t>(f.proto.code().size());
                const std::uint32_t close_a = std::min(rg.close_reg, kMaxStack);
                emit_abc(OpCode::CLOSE, close_a, 0, 0, false);
                const std::uint32_t jmp_back = emit_j(OpCode::JMP, 0);
                f.proto.patch_j(jmp_back, target);
                f.proto.patch_j(rg.jmp_pc, stub_pc);
            }
        }

        // -------------------------------------------------------------------
        // Arithmetic / unary / comparison expressions
        // -------------------------------------------------------------------
        ExprDesc LoweringContext::emit_unop_expr(UnOpKind kind, const ExprDesc& operand,
                                                std::size_t src_off)
        {
            cur_line = line_for_byte(src_off);
            const std::uint32_t rin = exp2anyreg(operand);
            const std::uint32_t rout = (rin >= fs().locals.size()) ? rin : alloc_reg();
            OpCode op = OpCode::UNM;
            switch (kind) {
            case UnOpKind::Neg:  op = OpCode::UNM; break;
            case UnOpKind::BNot: op = OpCode::BNOT; break;
            case UnOpKind::Not:  op = OpCode::NOT; break;
            case UnOpKind::Len:  op = OpCode::LEN; break;
            }
            emit_abc(op, rout, rin, 0, false);
            if (fs().next_reg <= rout) fs().next_reg = rout + 1;
            ExprDesc out;
            out.kind = ExprDesc::Kind::Local;
            out.a = rout;
            out.source_offset = src_off;
            return out;
        }

        ExprDesc LoweringContext::emit_binop_expr(BinOpKind kind, const ExprDesc& lhs,
                                                 const ExprDesc& rhs, std::size_t src_off)
        {
            switch (kind) {
            case BinOpKind::Eq: case BinOpKind::Ne: case BinOpKind::Lt:
            case BinOpKind::Le: case BinOpKind::Gt: case BinOpKind::Ge:
                return emit_cmp_jump_expr(kind, lhs, rhs, src_off);
            default: break;
            }
            cur_line = line_for_byte(src_off);
            if (kind == BinOpKind::Concat) {
                const std::uint32_t t0 = alloc_contiguous(2);
                exp2reg(lhs, t0);
                exp2reg(rhs, t0 + 1);
                emit_abc(OpCode::CONCAT, t0, t0, t0 + 1, false);
                ExprDesc out;
                out.kind = ExprDesc::Kind::Local;
                out.a = t0;
                out.source_offset = src_off;
                return out;
            }
            OpCode op = OpCode::ADD;
            switch (kind) {
            case BinOpKind::Add:      op = OpCode::ADD; break;
            case BinOpKind::Sub:      op = OpCode::SUB; break;
            case BinOpKind::Mul:      op = OpCode::MUL; break;
            case BinOpKind::Div:      op = OpCode::DIV; break;
            case BinOpKind::FloorDiv: op = OpCode::IDIV; break;
            case BinOpKind::Mod:      op = OpCode::MOD; break;
            case BinOpKind::Pow:      op = OpCode::POW; break;
            case BinOpKind::BAnd:     op = OpCode::BAND; break;
            case BinOpKind::BOr:      op = OpCode::BOR; break;
            case BinOpKind::BXor:     op = OpCode::BXOR; break;
            case BinOpKind::Shl:      op = OpCode::SHL; break;
            case BinOpKind::Shr:      op = OpCode::SHR; break;
            default:                  op = OpCode::ADD; break;
            }
            const std::uint32_t rlhs = exp2anyreg(lhs);
            const std::uint32_t rrhs = exp2anyreg(rhs);
            const std::uint32_t rout = (rlhs >= fs().locals.size()) ? rlhs : alloc_reg();
            emit_abc(op, rout, rlhs, rrhs, false);
            if (fs().next_reg <= rout) fs().next_reg = rout + 1;
            ExprDesc out;
            out.kind = ExprDesc::Kind::Local;
            out.a = rout;
            out.source_offset = src_off;
            return out;
        }

        ExprDesc LoweringContext::emit_cmp_jump_expr(BinOpKind kind,
                                                    const ExprDesc& lhs,
                                                    const ExprDesc& rhs,
                                                    std::size_t src_off)
        {
            cur_line = line_for_byte(src_off);
            const std::uint32_t rlhs = exp2anyreg(lhs);
            const std::uint32_t rrhs = exp2anyreg(rhs);
            OpCode op = OpCode::EQ;
            bool k = false;
            std::uint32_t left = rlhs, right = rrhs;
            switch (kind) {
            case BinOpKind::Eq: left = rlhs; right = rrhs; op = OpCode::EQ; k = false; break;
            case BinOpKind::Ne: left = rlhs; right = rrhs; op = OpCode::EQ; k = true; break;
            case BinOpKind::Lt: left = rlhs; right = rrhs; op = OpCode::LT; k = false; break;
            case BinOpKind::Le: left = rlhs; right = rrhs; op = OpCode::LE; k = false; break;
            case BinOpKind::Gt: left = rrhs; right = rlhs; op = OpCode::LT; k = false; break;
            case BinOpKind::Ge: left = rrhs; right = rlhs; op = OpCode::LE; k = false; break;
            default: break;
            }
            const std::uint32_t dst = alloc_reg();
            // CMP skips JMP when predicate holds; JMP (sj=1) jumps to false LOADBOOL.
            // True LOADBOOL skips false LOADBOOL. Both land after the pair.
            emit_abc(op, left, right, 0, k);
            emit_j(OpCode::JMP, 1);
            emit_abc(OpCode::LOADBOOL, dst, 1, 1, false);
            emit_abc(OpCode::LOADBOOL, dst, 0, 0, false);
            ExprDesc out;
            out.kind = ExprDesc::Kind::Local;
            out.a = dst;
            out.source_offset = src_off;
            return out;
        }

        void LoweringContext::emit_set_int_key(std::uint32_t table_reg, long long key,
                                              const ExprDesc& val)
        {
            const std::uint32_t vr = exp2anyreg(val);
            note_reg(table_reg);
            if (key >= 0 && key <= 255) {
                emit_abc(OpCode::SETI, table_reg, static_cast<std::uint32_t>(key), vr, false);
            } else {
                const std::uint32_t kreg = alloc_reg();
                const std::uint32_t kidx = fs().proto.add_int(key);
                if (kidx <= kMaxBx) emit_abx(OpCode::LOADK, kreg, kidx);
                else {
                    emit_abc(OpCode::LOADKX, kreg, 0, 0, false);
                    emit_ax(OpCode::EXTRAARG, kidx);
                }
                emit_abc(OpCode::SETTABLE, table_reg, kreg, vr, false);
            }
        }

        void LoweringContext::emit_set_const_key(std::uint32_t table_reg,
                                                std::uint32_t key_const,
                                                const ExprDesc& val)
        {
            const std::uint32_t vr = exp2anyreg(val);
            note_reg(table_reg);
            if (key_const < 256) {
                emit_abc(OpCode::SETFIELD, table_reg, key_const, vr, false);
            } else {
                const std::uint32_t kreg = alloc_reg();
                if (key_const <= kMaxBx) emit_abx(OpCode::LOADK, kreg, key_const);
                else {
                    emit_abc(OpCode::LOADKX, kreg, 0, 0, false);
                    emit_ax(OpCode::EXTRAARG, key_const);
                }
                emit_abc(OpCode::SETTABLE, table_reg, kreg, vr, false);
            }
        }

        std::uint32_t LoweringContext::emit_get_const_key(const ExprDesc& table_obj,
                                                         std::uint32_t key_const)
        {
            const std::uint32_t tr = exp2anyreg(table_obj);
            const std::uint32_t dst = alloc_reg();
            if (key_const < 256) {
                emit_abc(OpCode::GETTABLE, dst, tr, key_const, true);
            } else {
                const std::uint32_t kreg = alloc_reg();
                if (key_const <= kMaxBx) emit_abx(OpCode::LOADK, kreg, key_const);
                else {
                    emit_abc(OpCode::LOADKX, kreg, 0, 0, false);
                    emit_ax(OpCode::EXTRAARG, key_const);
                }
                emit_abc(OpCode::GETTABLE, dst, tr, kreg, false);
            }
            return dst;
        }

        namespace
        {
            bool is_ml_tail_expr(const ExprDesc& e)
            {
                return !e.parenthesized &&
                    (e.kind == ExprDesc::Kind::Call || e.kind == ExprDesc::Kind::Vararg);
            }
        } // namespace

        void LoweringContext::emit_list_fixed(const ExprListSem& list,
                                             std::uint32_t target_base,
                                             std::uint32_t want)
        {
            const std::uint32_t n = list.items.count;
            if (n == 0) {
                if (want > 0) {
                    reserve_through(target_base + want);
                    emit_load_nil_range(target_base, want);
                }
                return;
            }
            if (want == 0) {
                for (std::uint32_t i = 0; i < n; ++i) {
                    const ExprDesc& e = std::get<ExprDesc>(arena[list.items.begin + i].v);
                    exp2reg(e, alloc_reg());
                }
                return;
            }
            if (want > 254) throw LuaError("too many values in list", cur_byte_off);

            reserve_through(target_base + want);
            const std::uint32_t tmp = alloc_contiguous(want);

            const std::uint32_t nonlast_keep = std::min(n - 1, want);
            for (std::uint32_t i = 0; i < nonlast_keep; ++i)
                exp2reg(std::get<ExprDesc>(arena[list.items.begin + i].v), tmp + i);

            if (n > want) {
                for (std::uint32_t i = nonlast_keep; i < n; ++i)
                    exp2reg(std::get<ExprDesc>(arena[list.items.begin + i].v), alloc_reg());
            } else {
                const ExprDesc& last = std::get<ExprDesc>(arena[list.items.begin + n - 1].v);
                const std::uint32_t dst_last = tmp + (n - 1);
                const std::uint32_t rem = want - (n - 1);
                if (is_ml_tail_expr(last)) {
                    if (last.kind == ExprDesc::Kind::Call || last.a != kNoInstrPc) {
                        patch_instr_c(last.a, rem + 1);
                        const std::uint32_t src_a = get_a(fs().proto.code()[last.a]);
                        std::vector<std::uint32_t> srcs(rem), dsts(rem);
                        for (std::uint32_t j = 0; j < rem; ++j) {
                            srcs[j] = src_a + j;
                            dsts[j] = dst_last + j;
                        }
                        emit_parallel_move(srcs, dsts);
                    } else {
                        for (std::uint32_t j = 0; j < rem; ++j) note_reg(dst_last + j);
                        emit_abc(OpCode::VARARG, dst_last, 0, rem + 1, false);
                    }
                } else {
                    exp2reg(last, dst_last);
                    if (rem > 1) emit_load_nil_range(dst_last + 1, rem - 1);
                }
            }

            for (std::uint32_t k = 0; k < want; ++k) {
                if (target_base + k != tmp + k)
                    emit_abc(OpCode::MOVE, target_base + k, tmp + k, 0, false);
            }
        }

        std::uint32_t LoweringContext::emit_list_open(const ExprListSem& list, bool* out_ml)
        {
            const std::uint32_t n = list.items.count;
            const bool ml = (n > 0) &&
                is_ml_tail_expr(std::get<ExprDesc>(arena[list.items.begin + n - 1].v));
            if (out_ml) *out_ml = ml;

            const std::uint32_t blk = alloc_contiguous(n + 5);
            const std::uint32_t seq_base = blk + 3; // seq_base-3..seq_base-1 free guards

            if (ml) {
                const ExprDesc& last = std::get<ExprDesc>(arena[list.items.begin + n - 1].v);
                const std::uint32_t dst_ml = seq_base + (n - 1);
                if (last.kind == ExprDesc::Kind::Vararg && last.a == kNoInstrPc) {
                    note_reg(dst_ml);
                    emit_abc(OpCode::VARARG, dst_ml, 0, 0, false);
                } else {
                    patch_instr_c(last.a, 0);
                    const std::uint32_t src_a = get_a(fs().proto.code()[last.a]);
                    emit_move_open(dst_ml, src_a);
                }
                // Pure MOVEs below dst_ml: never touch frame.top or open results.
                for (std::uint32_t i = 0; i + 1 < n; ++i) {
                    const ExprDesc& e = std::get<ExprDesc>(arena[list.items.begin + i].v);
                    if (e.kind == ExprDesc::Kind::Local) {
                        if (e.a != seq_base + i)
                            emit_abc(OpCode::MOVE, seq_base + i, e.a, 0, false);
                    }
                }
                return seq_base;
            }

            for (std::uint32_t i = 0; i < n; ++i)
                exp2reg(std::get<ExprDesc>(arena[list.items.begin + i].v), seq_base + i);
            note_reg(seq_base + (n > 0 ? n - 1 : 0));
            if (n == 0) note_reg(seq_base - 1);
            emit_abx(OpCode::SETTOP, 0, seq_base + n);
            return seq_base;
        }

        std::uint32_t LoweringContext::emit_self_pair(std::uint32_t obj_r,
                                                     std::string_view method,
                                                     std::size_t src_off)
        {
            const std::uint32_t s_func = alloc_reg();
            (void)alloc_reg(); // s_func + 1 holds receiver
            note_reg(obj_r);
            const std::uint32_t key_idx = fs().proto.add_string(*heap, method);
            cur_line = line_for_byte(src_off);
            if (key_idx < 256) {
                emit_abc(OpCode::SELF, s_func, obj_r, key_idx, true);
            } else {
                const std::uint32_t kr = alloc_reg();
                if (key_idx <= kMaxBx) emit_abx(OpCode::LOADK, kr, key_idx);
                else {
                    emit_abc(OpCode::LOADKX, kr, 0, 0, false);
                    emit_ax(OpCode::EXTRAARG, key_idx);
                }
                emit_abc(OpCode::SELF, s_func, obj_r, kr, false);
            }
            return s_func;
        }

        ExprDesc LoweringContext::emit_method_call_after_self(std::uint32_t s_func,
                                                             const ExprListSem& list,
                                                             std::size_t src_off)
        {
            const std::uint32_t n = list.items.count;
            if (n > 249) throw LuaError("too many arguments", src_off);
            bool ml_tail = false;
            const std::uint32_t seq_base = emit_list_open(list, &ml_tail);
            const std::uint32_t a_slot = seq_base - 2;
            emit_parallel_move({s_func, s_func + 1}, {a_slot, a_slot + 1}, seq_base - 3);
            cur_line = line_for_byte(src_off);
            const std::uint32_t b_code = ml_tail ? 0u : (n + 2u);
            const std::uint32_t pc = emit_abc(OpCode::CALL, a_slot, b_code, 2, false);
            ExprDesc out;
            out.kind = ExprDesc::Kind::Call;
            out.a = pc;
            out.b = a_slot;
            out.source_offset = src_off;
            return out;
        }

        ExprDesc LoweringContext::emit_call_after_args(const ExprDesc& fn,
                                                      const ExprListSem& args,
                                                      std::size_t src_off)
        {
            const std::uint32_t n = args.items.count;
            if (n > 250) throw LuaError("too many arguments", src_off);
            const bool ml_tail = (n > 0) &&
                is_ml_tail_expr(std::get<ExprDesc>(arena[args.items.begin + n - 1].v));

            const std::uint32_t fn_slot = alloc_contiguous(n + 4);
            const std::uint32_t arg_base = fn_slot + 1;

            if (ml_tail) {
                const ExprDesc& last = std::get<ExprDesc>(arena[args.items.begin + n - 1].v);
                const std::uint32_t dst_last = arg_base + (n - 1);
                if (last.kind == ExprDesc::Kind::Vararg && last.a == kNoInstrPc) {
                    note_reg(dst_last);
                    emit_abc(OpCode::VARARG, dst_last, 0, 0, false);
                } else {
                    patch_instr_c(last.a, 0);
                    const std::uint32_t src_a = get_a(fs().proto.code()[last.a]);
                    emit_move_open(dst_last, src_a);
                }
                for (std::uint32_t i = 0; i + 1 < n; ++i) {
                    const ExprDesc& e = std::get<ExprDesc>(arena[args.items.begin + i].v);
                    if (e.kind == ExprDesc::Kind::Local && e.a != arg_base + i)
                        emit_abc(OpCode::MOVE, arg_base + i, e.a, 0, false);
                }
            } else {
                for (std::uint32_t i = 0; i < n; ++i) {
                    const ExprDesc& e = std::get<ExprDesc>(arena[args.items.begin + i].v);
                    exp2reg(e, arg_base + i);
                }
            }

            cur_line = line_for_byte(src_off);
            exp2reg(fn, fn_slot);
            note_reg(fn_slot);

            const std::uint32_t b_code = ml_tail ? 0u : (n + 1u);
            const std::uint32_t pc = emit_abc(OpCode::CALL, fn_slot, b_code, 2, false);
            ExprDesc out;
            out.kind = ExprDesc::Kind::Call;
            out.a = pc;
            out.b = fn_slot;
            out.source_offset = src_off;
            return out;
        }

    } // namespace lua
} // namespace ys
