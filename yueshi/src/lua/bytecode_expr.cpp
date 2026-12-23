#include "lua/bytecode_backend.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include "lua/heap.h"

namespace ys
{
    namespace lua
    {
        namespace
        {
            ExprDesc local_reg_desc(std::uint32_t r, std::size_t off)
            {
                ExprDesc e;
                e.kind = ExprDesc::Kind::Local;
                e.a = r;
                e.source_offset = off;
                return e;
            }
        }

        SemValue BytecodeBackend::make_simple_kind(ExprDesc::Kind kind, long long imm,
                                                   std::size_t start_tok)
        {
            ExprDesc e;
            e.kind = kind;
            if (kind == ExprDesc::Kind::Bool) e.a = imm != 0 ? 1u : 0u;
            e.source_offset = lc.byte_of_tok(start_tok);
            return SemValue{e};
        }

        SemValue BytecodeBackend::fold_dots(std::size_t tok)
        {
            ExprDesc e;
            e.kind = ExprDesc::Kind::Vararg;
            e.a = kNoInstrPc;
            e.source_offset = lc.byte_of_tok(tok);
            return SemValue{e};
        }

        SemValue BytecodeBackend::fold_number(InputCtx& in, std::size_t tok)
        {
            const StreamToken& t = in.at(tok);
            ExprDesc e;
            e.kind = ExprDesc::Kind::Constant;
            if (t.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_INT)) {
                e.a = lc.fs().proto.add_int(t.integer());
            } else {
                e.a = lc.fs().proto.add_flt(t.floating());
            }
            e.source_offset = t.start;
            return SemValue{e};
        }

        SemValue BytecodeBackend::fold_string(InputCtx& in, std::size_t tok)
        {
            const StreamToken& t = in.at(tok);
            const std::string_view text = t.text(*in.user().store);
            const std::uint32_t idx = lc.fs().proto.add_string(*lc.heap, text);
            ExprDesc e;
            e.kind = ExprDesc::Kind::Constant;
            e.a = idx;
            e.source_offset = t.start;
            return SemValue{e};
        }

        SemValue BytecodeBackend::fold_name_token(InputCtx& in, std::size_t tok)
        {
            const StreamToken& t = in.at(tok);
            NameRefSem nr;
            nr.text = t.text(*in.user().store);
            nr.start_byte = t.start;

            if (lc.pending_localfunc_decl) {
                lc.pending_localfunc_decl = false;
                FunctionState& f = lc.fs();
                const std::uint32_t slot = static_cast<std::uint32_t>(f.locals.size());
                // Declare local f before funcbody so body captures local f.
                const std::uint32_t name_const = f.proto.add_string(*lc.heap, nr.text);
                const std::uint32_t dbg_idx = static_cast<std::uint32_t>(f.proto.locals().size());
                f.proto.add_local(name_const, slot, 0, 0);
                LocalVar lv;
                lv.name = nr.text;
                lv.reg = slot;
                lv.debug_index = dbg_idx;
                lc.emit_abc(OpCode::LOADNIL, slot, 0, 0, false);
                lv.start_pc = static_cast<std::uint32_t>(f.proto.code().size());
                f.proto.locals()[dbg_idx].start_pc = lv.start_pc;
                f.locals.push_back(lv);
                ++f.nactvar;
                lc.note_reg(slot);
                f.next_reg = slot + 1;
                nr.decl_reg = slot;
            }
            return SemValue{nr};
        }

        SemValue BytecodeBackend::fold_namelist(const SemValue* args, std::size_t n)
        {
            // Walker passes flat NameRefSem items for SeparatedListFold body.
            const std::uint32_t begin = static_cast<std::uint32_t>(lc.arena.size());
            for (std::size_t i = 0; i < n; ++i) lc.arena.push_back(args[i]);
            return SemValue{SemListRef{begin, static_cast<std::uint32_t>(n)}};
        }

        SemValue BytecodeBackend::fold_parlist_names(const SemValue* args, std::size_t n)
        {
            ParamListSem out;
            if (n >= 1 && std::holds_alternative<SemListRef>(args[0].v))
                out.names = std::get<SemListRef>(args[0].v);
            if (n >= 2) out.is_vararg = args[1].present;
            return SemValue{out};
        }

        SemValue BytecodeBackend::fold_parlist_dots()
        {
            ParamListSem out;
            out.names = SemListRef{0, 0};
            out.is_vararg = true;
            return SemValue{out};
        }

        SemValue BytecodeBackend::fold_parlist_bind(const SemValue* args, std::size_t n)
        {
            ParamListSem pl;
            if (n > 0 && std::holds_alternative<ParamListSem>(args[0].v))
                pl = std::get<ParamListSem>(args[0].v);
            lc.bind_function_params(pl, lc.fs().method_self);
            return SemValue{pl};
        }

        SemValue BytecodeBackend::fold_field_named(const SemValue* args, std::size_t n,
                                                   peg::Span sp)
        {
            FieldSem f;
            f.kind = FieldSem::Kind::Named;
            if (n >= 2) {
                const auto& nm = std::get<NameRefSem>(args[0].v);
                f.name = nm.text;
                const ExprDesc& val = std::get<ExprDesc>(args[1].v);
                const std::uint32_t vr = lc.exp2anyreg(val);
                f.value = local_reg_desc(vr, val.source_offset);
            }
            f.start_byte = lc.byte_of_tok(sp.start);
            return SemValue{f};
        }

        SemValue BytecodeBackend::fold_field_bracketed(const SemValue* args, std::size_t n,
                                                       peg::Span sp)
        {
            FieldSem f;
            f.kind = FieldSem::Kind::Bracketed;
            if (n >= 2) {
                const ExprDesc& key = std::get<ExprDesc>(args[0].v);
                const ExprDesc& val = std::get<ExprDesc>(args[1].v);
                const std::uint32_t kr = lc.exp2anyreg(key);
                const std::uint32_t vr = lc.exp2anyreg(val);
                f.key = local_reg_desc(kr, key.source_offset);
                f.value = local_reg_desc(vr, val.source_offset);
            }
            f.start_byte = lc.byte_of_tok(sp.start);
            return SemValue{f};
        }

        SemValue BytecodeBackend::fold_field_positional(const SemValue* args, std::size_t n,
                                                        peg::Span sp)
        {
            FieldSem f;
            f.kind = FieldSem::Kind::Positional;
            if (n >= 1) f.value = std::get<ExprDesc>(args[0].v);
            f.start_byte = lc.byte_of_tok(sp.start);
            return SemValue{f};
        }

        void BytecodeBackend::emit_table_field_write(const FieldSem& f, bool is_last)
        {
            if (lc.table_stack.empty()) return;
            TableBuildCtx& tc = lc.table_stack.back();
            const std::uint32_t t_reg = tc.table_reg;

            if (f.kind == FieldSem::Kind::Named) {
                const std::uint32_t kidx = lc.fs().proto.add_string(*lc.heap, f.name);
                lc.emit_set_const_key(t_reg, kidx, f.value);
                return;
            }
            if (f.kind == FieldSem::Kind::Bracketed) {
                const std::uint32_t kr = lc.exp2anyreg(f.key);
                const std::uint32_t vr = lc.exp2anyreg(f.value);
                lc.emit_abc(OpCode::SETTABLE, t_reg, kr, vr, false);
                return;
            }

            const ExprDesc& v = f.value;
            const bool ml = is_last && !v.parenthesized &&
                (v.kind == ExprDesc::Kind::Call || v.kind == ExprDesc::Kind::Vararg);
            if (!ml) {
                lc.emit_set_int_key(t_reg, static_cast<long long>(tc.next_array_index), v);
                tc.next_array_index += 1;
                return;
            }

            // Last positional multret field: relocate open values to t_copy+1 first,
            // then write table ref into t_copy (below values, does not touch top).
            const std::uint32_t t_copy = lc.alloc_reg();
            lc.note_reg(t_copy + 1);
            if (v.kind == ExprDesc::Kind::Vararg && v.a == kNoInstrPc) {
                lc.emit_abc(OpCode::VARARG, t_copy + 1, 0, 0, false);
            } else {
                lc.patch_instr_c(v.a, 0);
                const std::uint32_t src_a = get_a(lc.fs().proto.code()[v.a]);
                lc.emit_move_open(t_copy + 1, src_a);
            }
            lc.emit_abc(OpCode::MOVE, t_copy, t_reg, 0, false);
            if (tc.next_array_index == 0 || tc.next_array_index > kMaxAx)
                throw LuaError("too many elements in table constructor", v.source_offset);
            lc.emit_abc(OpCode::SETLIST, t_copy, 0, 0, true); // k=1: EXTRAARG = start key
            lc.emit_ax(OpCode::EXTRAARG, tc.next_array_index);
        }

        SemValue BytecodeBackend::fold_tableconstructor(const SemValue* args, std::size_t n)
        {
            (void)args; (void)n;
            const std::uint32_t t_reg = lc.table_stack.back().table_reg;
            lc.table_stack.pop_back();
            ExprDesc e = local_reg_desc(t_reg, 0);
            return SemValue{e};
        }

        SemValue BytecodeBackend::fold_args_paren(const SemValue* args, std::size_t n,
                                                 std::size_t start_tok)
        {
            SuffixSem suf;
            suf.kind = SuffixSem::Kind::Args;
            suf.start_byte = lc.byte_of_tok(start_tok);
            if (n > 0 && args[0].present &&
                std::holds_alternative<ExprListSem>(args[0].v)) {
                suf.list = std::get<ExprListSem>(args[0].v);
            } else {
                suf.list.items = SemListRef{0, 0};
            }
            return SemValue{suf};
        }

        SemValue BytecodeBackend::fold_args_wrap(const SemValue* args, std::size_t n,
                                                std::size_t start_tok)
        {
            const std::size_t sb = lc.byte_of_tok(start_tok);
            if (n == 0) {
                SuffixSem empty_args;
                empty_args.kind = SuffixSem::Kind::Args;
                empty_args.start_byte = sb;
                return SemValue{empty_args};
            }
            if (std::holds_alternative<SuffixSem>(args[0].v)) {
                SemValue out = args[0];
                std::get<SuffixSem>(out.v).start_byte = sb;
                return out;
            }
            // tableconstructor or literal_string as single argument:
            SuffixSem suf;
            suf.kind = SuffixSem::Kind::Args;
            suf.start_byte = sb;
            const ExprDesc& val = std::get<ExprDesc>(args[0].v);
            const std::uint32_t idx = static_cast<std::uint32_t>(lc.arena.size());
            lc.arena.emplace_back(val);
            ExprListSem list;
            list.items = SemListRef{idx, 1};
            suf.list = list;
            return SemValue{suf};
        }

        SemValue BytecodeBackend::fold_primary_parens(const SemValue* args, std::size_t n)
        {
            if (n == 0) return SemValue{ExprDesc{}};
            const ExprDesc& e = std::get<ExprDesc>(args[0].v);
            ExprDesc one = lc.exp2freshreg(e);
            one.parenthesized = true;
            return SemValue{one};
        }

        SemValue BytecodeBackend::fold_primary_wrap(const SemValue* args, std::size_t n)
        {
            if (n == 0) return SemValue{ExprDesc{}};
            if (std::holds_alternative<ExprDesc>(args[0].v)) return args[0];
            const NameRefSem& nr = std::get<NameRefSem>(args[0].v);
            const ExprDesc var = lc.resolve_var(nr.text, nr.start_byte);
            if (lc.in_lvalue_here()) return SemValue{var};
            const std::uint32_t r = lc.alloc_reg();
            lc.cur_line = lc.line_for_byte(nr.start_byte);
            lc.exp2reg(var, r);
            return SemValue{local_reg_desc(r, nr.start_byte)};
        }

        SemValue BytecodeBackend::fold_suffix_field(const SemValue* args, std::size_t n,
                                                    peg::Span sp)
        {
            SuffixSem s;
            s.kind = SuffixSem::Kind::Field;
            if (n > 0) {
                const NameRefSem& nm = std::get<NameRefSem>(args[0].v);
                s.name = nm.text;
                s.start_byte = nm.start_byte;
            } else {
                s.start_byte = lc.byte_of_tok(sp.start);
            }
            s.end_byte = s.start_byte;
            return SemValue{s};
        }

        SemValue BytecodeBackend::fold_suffix_index(const SemValue* args, std::size_t n,
                                                    peg::Span sp)
        {
            SuffixSem s;
            s.kind = SuffixSem::Kind::Index;
            if (n > 0) {
                const ExprDesc& key = std::get<ExprDesc>(args[0].v);
                const std::uint32_t kr = lc.exp2anyreg(key);
                s.key = local_reg_desc(kr, key.source_offset);
            }
            s.start_byte = lc.byte_of_tok(sp.start);
            s.end_byte = s.start_byte;
            return SemValue{s};
        }

        ExprDesc BytecodeBackend::prefix_field_value(const ExprDesc& obj,
                                                     std::string_view name,
                                                     std::size_t start_byte)
        {
            lc.cur_line = lc.line_for_byte(start_byte);
            const std::uint32_t kidx = lc.fs().proto.add_string(*lc.heap, name);
            const std::uint32_t dst = lc.emit_get_const_key(obj, kidx);
            return local_reg_desc(dst, start_byte);
        }

        ExprDesc BytecodeBackend::prefix_field_lvalue(const ExprDesc& obj,
                                                      std::string_view name,
                                                      std::size_t start_byte)
        {
            lc.cur_line = lc.line_for_byte(start_byte);
            const std::uint32_t tr = lc.exp2anyreg(obj);
            ExprDesc e;
            e.kind = ExprDesc::Kind::Indexed;
            e.a = tr;
            e.b = lc.fs().proto.add_string(*lc.heap, name);
            e.key_is_const = true;
            e.source_offset = start_byte;
            return e;
        }

        ExprDesc BytecodeBackend::prefix_index_value(const ExprDesc& obj,
                                                    const ExprDesc& key,
                                                    std::size_t start_byte)
        {
            lc.cur_line = lc.line_for_byte(start_byte);
            const std::uint32_t tr = lc.exp2anyreg(obj);
            const std::uint32_t kr = lc.exp2anyreg(key);
            const std::uint32_t dst = lc.alloc_reg();
            lc.emit_abc(OpCode::GETTABLE, dst, tr, kr, false);
            return local_reg_desc(dst, start_byte);
        }

        ExprDesc BytecodeBackend::prefix_index_lvalue(const ExprDesc& obj,
                                                     const ExprDesc& key,
                                                     std::size_t start_byte)
        {
            lc.cur_line = lc.line_for_byte(start_byte);
            const std::uint32_t tr = lc.exp2anyreg(obj);
            const std::uint32_t kr = lc.exp2anyreg(key);
            ExprDesc e;
            e.kind = ExprDesc::Kind::Indexed;
            e.a = tr;
            e.b = kr;
            e.key_is_const = false;
            e.source_offset = start_byte;
            return e;
        }

        SemValue BytecodeBackend::fold_funcbody(std::optional<peg::Span> span,
                                                const SemValue* args, std::size_t n)
        {
            (void)args; (void)n;
            FunctionState& child = lc.fs();
            if (!child.params_bound)
                lc.bind_function_params(ParamListSem{}, child.method_self);
            while (!child.blocks.empty()) lc.leave_block();

            lc.cur_line = (span && span->end > span->start)
                ? lc.line_for_tok(span->end - 1)
                : (span ? lc.line_for_tok(span->start) : lc.cur_line);
            lc.note_reg(0);
            const std::uint32_t epilogue_pc =
                static_cast<std::uint32_t>(child.proto.code().size());
            lc.emit_abc(OpCode::RETURN, 0, 1, 0, false);
            lc.resolve_function_gotos(child, epilogue_pc);
            lc.emit_abc(OpCode::RETURN, 0, 1, 0, false);
            const std::uint32_t end_pc = static_cast<std::uint32_t>(child.proto.code().size());
            for (LocalVar& lv : child.locals)
                child.proto.locals()[lv.debug_index].end_pc = end_pc;
            child.locals.clear();
            if (span && span->end > span->start) {
                const std::uint32_t ld = lc.line_for_tok(span->start);
                const std::uint32_t lld = lc.line_for_tok(span->end - 1);
                child.proto.set_line_defined(ld, lld);
            }

            const std::uint32_t ms = std::max(std::max(1u, child.proto.max_stack()),
                                              child.max_reg);
            child.proto.set_max_stack(ms);
            Prototype* cp = child.proto.build(*lc.heap);
            lc.func_stack.pop_back();

            FunctionState& parent = lc.fs();
            const std::uint32_t bx = parent.proto.add_child(cp);
            const std::uint32_t r = lc.alloc_reg();
            lc.emit_abx(OpCode::CLOSURE, r, bx);
            ExprDesc out = local_reg_desc(r, span ? lc.byte_of_tok(span->start) : 0);
            return SemValue{out};
        }

        SemValue BytecodeBackend::fold_pow_exp(const SemValue* args, std::size_t n)
        {
            if (n == 0) return SemValue{ExprDesc{}};
            const ExprDesc& lhs = std::get<ExprDesc>(args[0].v);
            if (n < 2 || !args[1].present ||
                !std::holds_alternative<SemListRef>(args[1].v))
                return args[0];
            const SemListRef pair = std::get<SemListRef>(args[1].v);
            const StreamToken& optok = std::get<StreamToken>(lc.arena[pair.begin].v);
            const ExprDesc& rhs = std::get<ExprDesc>(lc.arena[pair.begin + 1].v);
            return SemValue{lc.emit_binop_expr(BinOpKind::Pow, lhs, rhs, optok.start)};
        }

        SemValue BytecodeBackend::fold_unop_exp(const SemValue* args, std::size_t n)
        {
            if (n == 0) return SemValue{ExprDesc{}};
            ExprDesc acc = std::get<ExprDesc>(args[n - 1].v);
            if (n < 2 || !std::holds_alternative<SemListRef>(args[0].v)) return SemValue{acc};
            const SemListRef ops = std::get<SemListRef>(args[0].v);
            for (std::uint32_t i = ops.count; i-- > 0;) {
                const StreamToken& t = std::get<StreamToken>(lc.arena[ops.begin + i].v);
                UnOpKind uk = UnOpKind::BNot;
                if (t.id == static_cast<StreamToken::TokenIDType>('-')) uk = UnOpKind::Neg;
                else if (t.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_NOT))
                    uk = UnOpKind::Not;
                else if (t.id == static_cast<StreamToken::TokenIDType>('#')) uk = UnOpKind::Len;
                else uk = UnOpKind::BNot;
                acc = lc.emit_unop_expr(uk, acc, t.start);
            }
            return SemValue{acc};
        }

        SemValue BytecodeBackend::fold_concat_exp(const SemValue* args, std::size_t n)
        {
            if (n == 0) return SemValue{ExprDesc{}};
            const ExprDesc& lhs = std::get<ExprDesc>(args[0].v);
            if (n < 2 || !args[1].present ||
                !std::holds_alternative<SemListRef>(args[1].v))
                return args[0];
            const SemListRef pair = std::get<SemListRef>(args[1].v);
            const StreamToken& optok = std::get<StreamToken>(lc.arena[pair.begin].v);
            const ExprDesc& rhs = std::get<ExprDesc>(lc.arena[pair.begin + 1].v);
            return SemValue{lc.emit_binop_expr(BinOpKind::Concat, lhs, rhs, optok.start)};
        }

        // Logic chain helpers (and_exp / or_exp).
        SemValue BytecodeBackend::logic_chain_pre(bool is_and, SemValue acc)
        {
            FunctionState& f = lc.fs();
            if (f.logic_stack.empty()) return acc;
            LogicChainCtx& lctx = f.logic_stack.back();
            const ExprDesc& acc_e = std::get<ExprDesc>(acc.v);
            if (lctx.acc_reg == kNoInstrPc) {
                lctx.acc_reg = lc.alloc_reg();
                lc.exp2reg(acc_e, lctx.acc_reg);
            }
            // TEST k=0: skip next JMP when truthy (truthy != false).
            // For and: truthy -> fall into rhs; falsy -> JMP end (keep acc).
            // For or: want falsy -> fall into rhs -> use k=1 (skip next on falsy).
            lc.emit_abc(OpCode::TEST, lctx.acc_reg, 0, 0, !is_and);
            const std::int32_t j = lc.emit_jump();
            lc.link_jump(lctx.end_jumps, j);
            ExprDesc in_reg = local_reg_desc(lctx.acc_reg, acc_e.source_offset);
            return SemValue{in_reg};
        }

        SemValue BytecodeBackend::logic_chain_step(bool is_and, SemValue rhs)
        {
            (void)is_and;
            FunctionState& f = lc.fs();
            if (f.logic_stack.empty()) return rhs;
            LogicChainCtx& lctx = f.logic_stack.back();
            const ExprDesc& rhs_e = std::get<ExprDesc>(rhs.v);
            if (lctx.acc_reg != kNoInstrPc)
                lc.exp2reg(rhs_e, lctx.acc_reg);
            ExprDesc out = local_reg_desc(lctx.acc_reg, rhs_e.source_offset);
            return SemValue{out};
        }

        SemValue BytecodeBackend::logic_chain_finish(SemValue acc)
        {
            FunctionState& f = lc.fs();
            if (f.logic_stack.empty()) return acc;
            const LogicChainCtx lctx = f.logic_stack.back();
            f.logic_stack.pop_back();
            if (lctx.acc_reg == kNoInstrPc) return acc; // no operator ran at this level
            lc.patch_jump_list(lctx.end_jumps, f.proto.code().size());
            ExprDesc out = local_reg_desc(lctx.acc_reg, 0);
            out.source_offset = std::get<ExprDesc>(acc.v).source_offset;
            return SemValue{out};
        }

        SemValue BytecodeBackend::arith_chain_step(BinOpKind kind, SemValue acc, SemValue rhs)
        {
            const ExprDesc a = std::get<ExprDesc>(acc.v);
            const ExprDesc b = std::get<ExprDesc>(rhs.v);
            return SemValue{lc.emit_binop_expr(kind, a, b, b.source_offset)};
        }

    } // namespace lua
} // namespace ys
