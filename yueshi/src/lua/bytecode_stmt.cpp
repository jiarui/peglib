#include "lua/bytecode_backend.h"

#include <cstdint>
#include <string>
#include <vector>

#include "lua/heap.h"

namespace ys
{
    namespace lua
    {
        namespace
        {
            Attrib opt_attrib_of(const SemValue& v)
            {
                if (v.present && std::holds_alternative<NameRefSem>(v.v))
                    return std::get<NameRefSem>(v.v).attrib;
                if (v.present && std::holds_alternative<Attrib>(v.v))
                    return std::get<Attrib>(v.v);
                return Attrib::None;
            }

            std::string opt_attrib_spelling(const SemValue& v)
            {
                if (v.present && std::holds_alternative<NameRefSem>(v.v))
                    return std::string{std::get<NameRefSem>(v.v).text};
                return std::string{};
            }

            void assign_one(LoweringContext& lc, const ExprDesc& target,
                            const ExprDesc& val, std::size_t off)
            {
                switch (target.kind) {
                case ExprDesc::Kind::Local: {
                    if (target.parenthesized)
                        throw LuaError("attempt to assign to a non-variable", off);
                    if (auto li = lc.active_local_index_by_reg(target.a)) {
                        const LocalVar& lv = lc.fs().locals[*li];
                        if (lv.is_const) {
                            throw LuaError("attempt to assign to const variable '" +
                                           std::string(lv.name) + "'", off);
                        }
                    }
                    lc.exp2reg(val, target.a);
                    return;
                }
                case ExprDesc::Kind::Upvalue: {
                    auto& uvs = lc.fs().proto.upvalues();
                    if (target.a < uvs.size() && uvs[target.a].is_const) {
                        std::string nm;
                        const std::uint32_t ni = uvs[target.a].name;
                        if (ni != kNoDebugName && ni < lc.fs().proto.constants().size()) {
                            const LuaValue& cv = lc.fs().proto.constants()[ni];
                            if (cv.is_str() && cv.as_str()) nm = cv.as_str()->data;
                        }
                        throw LuaError("attempt to assign to const variable '" + nm + "'", off);
                    }
                    const std::uint32_t vr = lc.exp2anyreg(val);
                    lc.emit_abc(OpCode::SETUPVAL, vr, target.a, 0, false);
                    return;
                }
                case ExprDesc::Kind::Global: {
                    const std::uint32_t env_r = lc.alloc_reg();
                    lc.emit_abc(OpCode::GETUPVAL, env_r, target.a, 0, false);
                    lc.emit_set_const_key(env_r, target.b, val);
                    lc.note_reg(env_r);
                    return;
                }
                case ExprDesc::Kind::Indexed: {
                    if (target.key_is_const) {
                        lc.emit_set_const_key(target.a, target.b, val);
                    } else {
                        const std::uint32_t vr = lc.exp2anyreg(val);
                        lc.emit_abc(OpCode::SETTABLE, target.a, target.b, vr, false);
                    }
                    return;
                }
                default:
                    throw LuaError("attempt to assign to a non-variable", off);
                }
            }

            ExprDesc local_at(std::uint32_t r, std::size_t off)
            {
                ExprDesc e;
                e.kind = ExprDesc::Kind::Local;
                e.a = r;
                e.source_offset = off;
                return e;
            }

            void push_tracked_local(LoweringContext& lc, std::string_view name,
                                    bool is_const, bool is_hidden)
            {
                FunctionState& f = lc.fs();
                LocalVar lv;
                lv.name = name;
                lv.reg = static_cast<std::uint32_t>(f.locals.size());
                lv.is_const = is_const;
                lv.is_hidden = is_hidden;
                lv.start_pc = static_cast<std::uint32_t>(f.proto.code().size());
                lv.debug_index = static_cast<std::uint32_t>(f.proto.locals().size());
                const std::uint32_t name_const = f.proto.add_string(*lc.heap, name);
                f.proto.add_local(name_const, lv.reg, lv.start_pc, lv.start_pc);
                lc.note_reg(lv.reg);
                f.locals.push_back(lv);
                if (!is_hidden) ++f.nactvar;
                f.next_reg = static_cast<std::uint32_t>(f.locals.size());
            }

            std::string visible_local_name_at(const FunctionState& f, std::size_t nactvar)
            {
                std::size_t seen = 0;
                for (const LocalVar& lv : f.locals) {
                    if (lv.is_hidden) continue;
                    if (seen == nactvar) return std::string(lv.name);
                    ++seen;
                }
                return "?";
            }

            void check_goto_scope(const FunctionState& f, std::size_t gt_nactvar,
                                  const std::string& gt_name, std::uint32_t gt_line,
                                  std::size_t gt_off, const LabelInfo& lb)
            {
                if (gt_nactvar < lb.nactvar) {
                    const std::string varname = visible_local_name_at(f, gt_nactvar);
                    throw LuaError("<goto " + gt_name + "> at line " +
                                   std::to_string(gt_line) +
                                   " jumps into the scope of local '" + varname + "'",
                                   gt_off);
                }
            }
        } // namespace

        void BytecodeBackend::pop_stmt_mark_cleanup()
        {
            if (!lc.stmt_marks.empty()) {
                const std::size_t mark = lc.stmt_marks.back().arena_mark;
                lc.stmt_marks.pop_back();
                if (mark <= lc.arena.size()) lc.arena.resize(mark);
            }
            lc.release_to_local_watermark();
        }

        SemValue BytecodeBackend::fold_block(std::optional<peg::Span> span)
        {
            (void)span;
            FunctionState& f = lc.fs();
            if (f.repeat_defer_depth != 0 && f.blocks.size() == f.repeat_defer_depth)
                return SemValue{};
            lc.leave_block();
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_attrib(const SemValue* args, std::size_t n)
        {
            NameRefSem out;
            if (n > 0 && std::holds_alternative<NameRefSem>(args[0].v)) {
                const NameRefSem& nm = std::get<NameRefSem>(args[0].v);
                out.text = nm.text;
                out.start_byte = nm.start_byte;
                out.attrib = parserconv::attrib_of(nm.text);
            }
            return SemValue{out};
        }

        SemValue BytecodeBackend::fold_attnamelist(const SemValue* args, std::size_t n)
        {
            std::vector<NameRefSem> items;
            if (n >= 3) {
                NameRefSem first = std::get<NameRefSem>(args[0].v);
                const SemValue& first_attr = args[1];
                first.attrib = opt_attrib_of(first_attr);
                if (first.attrib == Attrib::Invalid)
                    throw LuaError("unknown attribute '" + opt_attrib_spelling(first_attr) + "'",
                                   first.start_byte);
                items.push_back(first);

                if (std::holds_alternative<SemListRef>(args[2].v)) {
                    const SemListRef rest = std::get<SemListRef>(args[2].v);
                    for (std::uint32_t i = 0; i < rest.count; ++i) {
                        const SemValue& pair_sv = lc.arena[rest.begin + i];
                        if (!std::holds_alternative<SemListRef>(pair_sv.v)) continue;
                        const SemListRef pair = std::get<SemListRef>(pair_sv.v);
                        if (pair.count < 2) continue;
                        NameRefSem nm = std::get<NameRefSem>(lc.arena[pair.begin].v);
                        const SemValue& attr_sv = lc.arena[pair.begin + 1];
                        nm.attrib = opt_attrib_of(attr_sv);
                        if (nm.attrib == Attrib::Invalid)
                            throw LuaError("unknown attribute '" + opt_attrib_spelling(attr_sv) + "'",
                                           nm.start_byte);
                        items.push_back(nm);
                    }
                }
            }
            const std::uint32_t begin = static_cast<std::uint32_t>(lc.arena.size());
            for (const auto& it : items) lc.arena.emplace_back(it);
            return SemValue{SemListRef{begin, static_cast<std::uint32_t>(items.size())}};
        }

        SemValue BytecodeBackend::fold_stat_local(const SemValue* args, std::size_t n)
        {
            FunctionState& f = lc.fs();
            if (n == 0) return SemValue{};
            const SemListRef names_ref = std::get<SemListRef>(args[0].v);
            const std::uint32_t nvars = names_ref.count;
            const std::uint32_t r_base = static_cast<std::uint32_t>(f.locals.size());

            std::vector<NameRefSem> names(nvars);
            for (std::uint32_t i = 0; i < nvars; ++i)
                names[i] = std::get<NameRefSem>(lc.arena[names_ref.begin + i].v);

            if (n >= 2 && args[1].present &&
                std::holds_alternative<ExprListSem>(args[1].v)) {
                const ExprListSem& list = std::get<ExprListSem>(args[1].v);
                lc.emit_list_fixed(list, r_base, nvars);
            } else {
                lc.emit_load_nil_range(r_base, nvars);
            }

            for (std::uint32_t i = 0; i < nvars; ++i) {
                lc.note_reg(r_base + i);
                if (names[i].attrib == Attrib::Close)
                    lc.emit_abc(OpCode::TBC, r_base + i, 0, 0, false);
            }
            const std::uint32_t start_pc = static_cast<std::uint32_t>(f.proto.code().size());
            for (std::uint32_t i = 0; i < nvars; ++i) {
                const Attrib at = names[i].attrib;
                LocalVar lv;
                lv.name = names[i].text;
                lv.reg = r_base + i;
                lv.is_const = (at == Attrib::Const || at == Attrib::Close);
                lv.is_close = (at == Attrib::Close);
                lv.start_pc = start_pc;
                const std::uint32_t name_const = f.proto.add_string(*lc.heap, lv.name);
                lv.debug_index = static_cast<std::uint32_t>(f.proto.locals().size());
                f.proto.add_local(name_const, lv.reg, start_pc, start_pc);
                f.locals.push_back(lv);
                ++f.nactvar;
                if (lv.is_close) lc.mark_block_captured(lv.reg);
            }
            f.next_reg = static_cast<std::uint32_t>(f.locals.size());
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_localfunc(const SemValue* args, std::size_t n)
        {
            if (n >= 2 && std::holds_alternative<NameRefSem>(args[0].v) &&
                std::holds_alternative<ExprDesc>(args[1].v)) {
                const NameRefSem& nm = std::get<NameRefSem>(args[0].v);
                const ExprDesc& closure = std::get<ExprDesc>(args[1].v);
                if (nm.decl_reg != kNoInstrPc) lc.exp2reg(closure, nm.decl_reg);
            }
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_funcname(const SemValue* args, std::size_t n)
        {
            FuncNameSem fn;
            std::vector<NameRefSem> fields;
            if (n >= 1 && std::holds_alternative<NameRefSem>(args[0].v))
                fields.push_back(std::get<NameRefSem>(args[0].v));
            if (n >= 2 && std::holds_alternative<SemListRef>(args[1].v)) {
                const SemListRef dotted = std::get<SemListRef>(args[1].v);
                for (std::uint32_t i = 0; i < dotted.count; ++i)
                    fields.push_back(std::get<NameRefSem>(lc.arena[dotted.begin + i].v));
            }
            const std::uint32_t begin = static_cast<std::uint32_t>(lc.arena.size());
            for (const auto& f : fields) lc.arena.emplace_back(f);
            fn.fields = SemListRef{begin, static_cast<std::uint32_t>(fields.size())};
            if (n >= 3 && args[2].present &&
                std::holds_alternative<NameRefSem>(args[2].v)) {
                fn.has_method = true;
                fn.method = std::get<NameRefSem>(args[2].v).text;
            }
            if (fn.has_method) lc.pending_method_self = true;
            return SemValue{fn};
        }

        SemValue BytecodeBackend::fold_stat_function(const SemValue* args, std::size_t n)
        {
            if (n < 2) return SemValue{};
            const FuncNameSem& fn = std::get<FuncNameSem>(args[0].v);
            const ExprDesc& closure = std::get<ExprDesc>(args[1].v);
            if (fn.fields.count == 0) return SemValue{};

            const NameRefSem& base_nm = std::get<NameRefSem>(lc.arena[fn.fields.begin].v);
            if (fn.fields.count == 1 && !fn.has_method) {
                ExprDesc target = lc.resolve_var(base_nm.text, base_nm.start_byte);
                assign_one(lc, target, closure, base_nm.start_byte);
                return SemValue{};
            }

            // Dotted/method target: evaluate base table path, then set final field.
            ExprDesc cur_table = lc.resolve_var(base_nm.text, base_nm.start_byte);
            std::size_t last_field_idx = fn.fields.count - 1; // index in fields array
            if (fn.has_method) last_field_idx = fn.fields.count; // virtual end key = method
            // Load intermediate tables for field indices 1 .. last_field_idx - 1:
            // Start with base variable table value (cur_table is value of base name).
            uint32_t table_r = lc.exp2anyreg(cur_table);
            ExprDesc table_desc = local_at(table_r, base_nm.start_byte);

            for (std::size_t fi = 1; fi < last_field_idx; ++fi) {
                const NameRefSem& fld = std::get<NameRefSem>(
                    lc.arena[fn.fields.begin + fi].v);
                const std::uint32_t kidx = lc.fs().proto.add_string(*lc.heap, fld.text);
                const std::uint32_t r = lc.emit_get_const_key(table_desc, kidx);
                table_desc = local_at(r, fld.start_byte);
            }
            std::string_view last_key;
            if (fn.has_method) last_key = fn.method;
            else last_key = std::get<NameRefSem>(lc.arena[fn.fields.begin + last_field_idx].v).text;
            const std::uint32_t kidx = lc.fs().proto.add_string(*lc.heap, last_key);
            lc.emit_set_const_key(table_desc.a, kidx, closure);
            return SemValue{};
        }

        void BytecodeBackend::do_assignment(const std::vector<ExprDesc>& targets,
                                            const ExprListSem& values, std::size_t src_off)
        {
            (void)src_off;
            if (targets.empty()) return;
            const std::uint32_t nv = static_cast<std::uint32_t>(targets.size());
            const std::uint32_t vbase = lc.alloc_contiguous(nv);
            lc.emit_list_fixed(values, vbase, nv);

            for (std::uint32_t i = 0; i < nv; ++i) {
                assign_one(lc, targets[i], local_at(vbase + i, targets[i].source_offset),
                           targets[i].source_offset);
            }
        }

        SemValue BytecodeBackend::fold_stat_call(const SemValue* args, std::size_t n)
        {
            if (n > 0 && std::holds_alternative<ExprDesc>(args[0].v)) {
                const ExprDesc& call = std::get<ExprDesc>(args[0].v);
                if (call.kind == ExprDesc::Kind::Call && call.a != kNoInstrPc)
                    lc.patch_instr_c(call.a, 1); // 0 results
            }
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_retstat(const SemValue* args, std::size_t n)
        {
            if (n > 0 && args[0].present &&
                std::holds_alternative<ExprListSem>(args[0].v)) {
                const ExprListSem& list = std::get<ExprListSem>(args[0].v);
                if (list.items.count == 1) {
                    const ExprDesc& e =
                        std::get<ExprDesc>(lc.arena[list.items.begin].v);
                    auto& code = lc.fs().proto.code();
                    bool has_tbc = false;
                    for (const LocalVar& lv : lc.fs().locals) {
                        if (lv.is_close) { has_tbc = true; break; }
                    }
                    if (!has_tbc && e.kind == ExprDesc::Kind::Call && !e.parenthesized &&
                        e.a != kNoInstrPc && e.a < code.size() &&
                        to_opcode(get_op(code[e.a])) == OpCode::CALL) {
                        Instruction tail = (code[e.a] & ~static_cast<Instruction>(0x7Fu)) |
                            static_cast<Instruction>(OpCode::TAILCALL);
                        code[e.a] = with_c_field(tail, 0);
                        lc.emit_abc(OpCode::RETURN, 0, 1, 0, false);
                        pop_stmt_mark_cleanup();
                        return SemValue{};
                    }
                }
                const std::uint32_t seq_start = lc.emit_list_open(list);
                lc.note_reg(seq_start);
                lc.emit_abc(OpCode::RETURN, seq_start, 0, 0, false); // B=0 uses frame.top
            } else {
                lc.note_reg(0);
                lc.emit_abc(OpCode::RETURN, 0, 1, 0, false); // B=1 zero results
            }
            pop_stmt_mark_cleanup();
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_chunk()
        {
            FunctionState& f = lc.fs();
            while (!f.blocks.empty()) lc.leave_block();
            lc.note_reg(0);
            const std::uint32_t epilogue_pc =
                static_cast<std::uint32_t>(f.proto.code().size());
            lc.emit_abc(OpCode::RETURN, 0, 1, 0, false);
            lc.resolve_function_gotos(f, epilogue_pc);
            lc.emit_abc(OpCode::RETURN, 0, 1, 0, false);
            const std::uint32_t end_pc = static_cast<std::uint32_t>(f.proto.code().size());
            for (LocalVar& lv : f.locals)
                f.proto.locals()[lv.debug_index].end_pc = end_pc;
            f.locals.clear();
            f.nactvar = 0;
            f.next_reg = 0;

            const std::uint32_t ms = std::max(std::max(1u, f.proto.max_stack()), f.max_reg);
            f.proto.set_max_stack(ms);
            lc.built_root = f.proto.build(*lc.heap);
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_break(peg::Span sp)
        {
            FunctionState& f = lc.fs();
            const std::size_t off = lc.byte_of_tok(sp.start);
            const std::uint32_t line = lc.line_for_tok(sp.start);
            lc.cur_line = line;
            lc.cur_byte_off = off;
            if (f.loop_stack.empty())
                throw LuaError("break outside loop at line " + std::to_string(line), off);
            const std::int32_t j = lc.emit_jump();
            lc.link_jump(f.loop_stack.back().break_jumps, j);
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_goto(const SemValue* args, std::size_t n,
                                                 peg::Span sp)
        {
            FunctionState& f = lc.fs();
            const std::size_t off = lc.byte_of_tok(sp.start);
            const std::uint32_t line = lc.line_for_tok(sp.start);
            lc.cur_line = line;
            lc.cur_byte_off = off;
            std::string name;
            if (n > 0 && std::holds_alternative<NameRefSem>(args[0].v))
                name = std::string(std::get<NameRefSem>(args[0].v).text);

            const std::int32_t j = lc.emit_jump();
            const std::uint32_t jmp_pc = static_cast<std::uint32_t>(j);

            for (const LabelInfo& lb : f.labels) {
                if (lb.name == name) {
                    check_goto_scope(f, f.nactvar, name, line, off, lb);
                    f.resolved_gotos.push_back(
                        ResolvedGoto{jmp_pc, lb.target_pc, lb.close_reg});
                    return SemValue{};
                }
            }

            PendingGoto pg;
            pg.name = std::move(name);
            pg.nactvar = f.nactvar;
            pg.byte_off = off;
            pg.line = line;
            pg.jmp_pc = jmp_pc;
            f.pending_gotos.push_back(std::move(pg));
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_label(InputCtx& in, const SemValue* args,
                                                  std::size_t n, peg::Span sp)
        {
            FunctionState& f = lc.fs();
            const std::size_t off = lc.byte_of_tok(sp.start);
            lc.cur_line = lc.line_for_tok(sp.start);
            lc.cur_byte_off = off;
            std::string_view name;
            if (n > 0 && std::holds_alternative<NameRefSem>(args[0].v))
                name = std::get<NameRefSem>(args[0].v).text;

            for (const LabelInfo& lb : f.labels) {
                if (lb.name == name)
                    throw LuaError("label '" + std::string(name) + "' already defined", off);
            }

            auto tok_id_at = [&](std::size_t idx) -> std::int32_t {
                return static_cast<std::int32_t>(in.at(idx).id);
            };
            constexpr auto kDbColon = static_cast<std::int32_t>(TokenID::TK_DBCOLON);
            constexpr auto kName = static_cast<std::int32_t>(TokenID::TK_NAME);
            const std::size_t tok_count = lc.token_lines.size();
            std::size_t t = sp.end;
            while (t < tok_count) {
                const std::int32_t id = tok_id_at(t);
                if (id == ';') {
                    ++t;
                    continue;
                }
                if (id == kDbColon && t + 2 < tok_count &&
                    tok_id_at(t + 1) == kName && tok_id_at(t + 2) == kDbColon) {
                    t += 3;
                    continue;
                }
                break;
            }
            bool at_end = false;
            if (t < tok_count) {
                const std::int32_t id = tok_id_at(t);
                at_end = (id == static_cast<std::int32_t>(TokenID::TK_END) ||
                          id == static_cast<std::int32_t>(TokenID::TK_ELSE) ||
                          id == static_cast<std::int32_t>(TokenID::TK_ELSEIF));
            }

            LabelInfo lb;
            lb.name = std::string(name);
            lb.byte_off = off;
            lb.target_pc = static_cast<std::uint32_t>(f.proto.code().size());
            if (at_end && !f.blocks.empty()) {
                const BlockState& b = f.blocks.back();
                lb.nactvar = b.base_nactvar;
                lb.close_reg = b.reg_base;
            } else {
                lb.nactvar = f.nactvar;
                lb.close_reg = static_cast<std::uint32_t>(f.locals.size());
            }

            f.labels.push_back(lb);
            const std::size_t firstgoto = f.blocks.empty() ? 0 : f.blocks.back().first_goto;
            for (std::size_t i = firstgoto; i < f.pending_gotos.size();) {
                if (f.pending_gotos[i].name == lb.name) {
                    PendingGoto pg = std::move(f.pending_gotos[i]);
                    f.pending_gotos.erase(
                        f.pending_gotos.begin() + static_cast<std::ptrdiff_t>(i));
                    check_goto_scope(f, pg.nactvar, pg.name, pg.line, pg.byte_off, lb);
                    f.resolved_gotos.push_back(
                        ResolvedGoto{pg.jmp_pc, lb.target_pc, lb.close_reg});
                } else {
                    ++i;
                }
            }
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_if_custom(InputCtx& in, const SemLog& log,
                                                      SemCursor& cursor, peg::Span span,
                                                      std::uint32_t)
        {
            using G = Grammar;
            FunctionState& f = lc.fs();
            const std::uint32_t line = lc.line_for_tok(span.start);
            std::int32_t end_jumps = kEmptyJumps;
            std::int32_t prev_false_j = kEmptyJumps;

            auto run_branch = [&]() {
                lc.cur_line = lc.line_for_tok((*cursor).source_start);
                SemValue csv = peg::fold_semantic_rule<G, typename G::exp_tag>(
                    *this, in, log, cursor);
                const ExprDesc cond = std::get<ExprDesc>(csv.v);
                const std::uint32_t cr = lc.exp2anyreg(cond);
                lc.cur_line = line;
                lc.emit_abc(OpCode::TEST, cr, 0, 0, false);
                const std::int32_t fj = lc.emit_jump();
                prev_false_j = fj;

                peg::fold_semantic_rule<G, typename G::block_tag>(*this, in, log, cursor);

                lc.cur_line = line;
                const std::int32_t ej = lc.emit_jump();
                lc.link_jump(end_jumps, ej);
            };

            run_branch();

            const auto& rev = *cursor;
            if (rev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::repetition))
                throw std::logic_error("stat_if missing elseif repetition event");
            const std::uint32_t ecount = rev.auxiliary;
            const std::uint32_t rep_end = rev.subtree_end;
            ++cursor;
            for (std::uint32_t i = 0; i < ecount; ++i) {
                const std::uint32_t next_pc = static_cast<std::uint32_t>(f.proto.code().size());
                lc.patch_jump_list(prev_false_j, next_pc);
                run_branch();
            }
            peg::detail::sem_expect_cursor(cursor.index(), rep_end);

            const auto& oev = *cursor;
            if (oev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::repetition))
                throw std::logic_error("stat_if missing else optional event");
            const bool has_else = oev.auxiliary != 0;
            const std::uint32_t opt_end = oev.subtree_end;
            ++cursor;
            if (has_else) {
                const std::uint32_t else_pc = static_cast<std::uint32_t>(f.proto.code().size());
                lc.patch_jump_list(prev_false_j, else_pc);
                prev_false_j = kEmptyJumps;
                peg::fold_semantic_rule<G, typename G::block_tag>(*this, in, log, cursor);
            }
            peg::detail::sem_expect_cursor(cursor.index(), opt_end);

            lc.cur_line = line;
            const std::uint32_t after_pc = static_cast<std::uint32_t>(f.proto.code().size());
            lc.emit_j(OpCode::JMP, 0);
            if (prev_false_j != kEmptyJumps)
                lc.patch_jump_list(prev_false_j, after_pc);
            lc.patch_jump_list(end_jumps, after_pc);
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_while_custom(InputCtx& in, const SemLog& log,
                                                         SemCursor& cursor, peg::Span span,
                                                         std::uint32_t)
        {
            using G = Grammar;
            FunctionState& f = lc.fs();
            const std::uint32_t line = lc.line_for_tok(span.start);
            const std::uint32_t loop_start = static_cast<std::uint32_t>(f.proto.code().size());

            LoopCtx lp;
            lp.outer_block_count = f.blocks.size();
            f.loop_stack.push_back(lp);

            lc.cur_line = lc.line_for_tok((*cursor).source_start);
            SemValue csv = peg::fold_semantic_rule<G, typename G::exp_tag>(*this, in, log, cursor);
            const ExprDesc cond = std::get<ExprDesc>(csv.v);
            const std::uint32_t cr = lc.exp2anyreg(cond);
            lc.cur_line = line;
            lc.emit_abc(OpCode::TEST, cr, 0, 0, false);
            const std::int32_t exit_j = lc.emit_jump();

            peg::fold_semantic_rule<G, typename G::block_tag>(*this, in, log, cursor);

            lc.cur_line = line;
            const std::int32_t back_j = lc.emit_jump();
            f.proto.patch_j(static_cast<std::uint32_t>(back_j), loop_start);

            std::int32_t exit_jumps = kEmptyJumps;
            lc.link_jump(exit_jumps, exit_j);
            lc.finish_loop_tail(exit_jumps, false);
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_repeat_custom(InputCtx& in, const SemLog& log,
                                                          SemCursor& cursor, peg::Span span,
                                                          std::uint32_t)
        {
            using G = Grammar;
            FunctionState& f = lc.fs();
            const std::uint32_t line = lc.line_for_tok(span.start);
            const std::uint32_t loop_start = static_cast<std::uint32_t>(f.proto.code().size());

            LoopCtx lp;
            lp.outer_block_count = f.blocks.size();
            f.loop_stack.push_back(lp);

            const std::size_t prev_depth = f.repeat_defer_depth;
            f.repeat_defer_depth = f.blocks.size() + 1;
            peg::fold_semantic_rule<G, typename G::block_tag>(*this, in, log, cursor);
            f.repeat_defer_depth = prev_depth;

            lc.cur_line = lc.line_for_tok((*cursor).source_start);
            SemValue csv = peg::fold_semantic_rule<G, typename G::exp_tag>(*this, in, log, cursor);
            const ExprDesc cond = std::get<ExprDesc>(csv.v);
            const std::uint32_t cr = lc.exp2anyreg(cond);

            lc.cur_line = line;
            lc.leave_block();

            lc.emit_abc(OpCode::TEST, cr, 0, 0, true);
            std::int32_t exit_jumps = kEmptyJumps;
            const std::int32_t exit_j = lc.emit_jump();
            lc.link_jump(exit_jumps, exit_j);

            const std::int32_t back_j = lc.emit_jump();
            f.proto.patch_j(static_cast<std::uint32_t>(back_j), loop_start);

            lc.finish_loop_tail(exit_jumps, false);
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_numfor_custom(InputCtx& in, const SemLog& log,
                                                          SemCursor& cursor, peg::Span span,
                                                          std::uint32_t)
        {
            using G = Grammar;
            FunctionState& f = lc.fs();
            const std::uint32_t line = lc.line_for_tok(span.start);

            lc.cur_line = line;
            SemValue nmsv = peg::fold_semantic_rule<G, typename G::name_token_tag>(
                *this, in, log, cursor);
            const NameRefSem varname = std::get<NameRefSem>(nmsv.v);

            lc.enter_block();
            const std::size_t loop_block_index = f.blocks.size() - 1;
            const std::uint32_t a_base = static_cast<std::uint32_t>(f.locals.size());

            static constexpr std::string_view hidden_names[3] = {
                "(for index)", "(for limit)", "(for step)"};
            for (std::uint32_t i = 0; i < 3; ++i)
                push_tracked_local(lc, hidden_names[i], false, true);
            lc.release_to_local_watermark();

            lc.cur_line = lc.line_for_tok((*cursor).source_start);
            SemValue isv = peg::fold_semantic_rule<G, typename G::exp_tag>(*this, in, log, cursor);
            lc.exp2reg(std::get<ExprDesc>(isv.v), a_base);

            SemValue lsv = peg::fold_semantic_rule<G, typename G::exp_tag>(*this, in, log, cursor);
            lc.exp2reg(std::get<ExprDesc>(lsv.v), a_base + 1);

            const auto& sev = *cursor;
            if (sev.kind != static_cast<std::uint32_t>(peg::detail::EventKind::repetition))
                throw std::logic_error("stat_numfor missing step optional event");
            const bool has_step = sev.auxiliary != 0;
            const std::uint32_t step_end = sev.subtree_end;
            ++cursor;
            if (has_step) {
                SemValue stsv = peg::fold_semantic_rule<G, typename G::exp_tag>(
                    *this, in, log, cursor);
                lc.exp2reg(std::get<ExprDesc>(stsv.v), a_base + 2);
            } else {
                ExprDesc one;
                one.kind = ExprDesc::Kind::Int;
                one.a = f.proto.add_int(1);
                lc.exp2reg(one, a_base + 2);
            }
            peg::detail::sem_expect_cursor(cursor.index(), step_end);

            lc.release_to_local_watermark();
            push_tracked_local(lc, varname.text, false, false);
            lc.release_to_local_watermark();

            lc.cur_line = line;
            const std::uint32_t forprep_pc = lc.emit_asbx(OpCode::FORPREP, a_base, 0);
            const std::uint32_t body_start =
                static_cast<std::uint32_t>(f.proto.code().size());

            LoopCtx lp;
            lp.outer_block_count = loop_block_index;
            f.loop_stack.push_back(lp);

            peg::fold_semantic_rule<G, typename G::block_tag>(*this, in, log, cursor);

            lc.cur_line = line;
            if (f.blocks[loop_block_index].needs_close)
                lc.emit_abc(OpCode::CLOSE, a_base, 0, 0, false);
            const std::uint32_t loop_pc = static_cast<std::uint32_t>(f.proto.code().size());
            const std::int32_t sbx_back = static_cast<std::int32_t>(
                static_cast<std::int64_t>(body_start) - static_cast<std::int64_t>(loop_pc) - 1);
            lc.emit_asbx(OpCode::FORLOOP, a_base, sbx_back);

            lc.leave_block();
            lc.finish_loop_tail(kEmptyJumps, true);
            f.proto.patch_asbx(forprep_pc, loop_pc + 1);
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_stat_genfor_custom(InputCtx& in, const SemLog& log,
                                                          SemCursor& cursor, peg::Span span,
                                                          std::uint32_t)
        {
            using G = Grammar;
            FunctionState& f = lc.fs();
            const std::uint32_t line = lc.line_for_tok(span.start);

            lc.enter_block();
            const std::size_t loop_block_index = f.blocks.size() - 1;
            const std::uint32_t a_base = static_cast<std::uint32_t>(f.locals.size());

            static constexpr std::string_view hidden_names[4] = {
                "(for iterator)", "(for state)", "(for control)", "(for closing)"};
            for (std::uint32_t i = 0; i < 4; ++i)
                push_tracked_local(lc, hidden_names[i], false, true);
            f.locals.back().is_close = true;
            lc.release_to_local_watermark();

            SemValue nlsv = peg::fold_semantic_rule<G, typename G::namelist_tag>(
                *this, in, log, cursor);
            const SemListRef names_ref = std::get<SemListRef>(nlsv.v);
            std::vector<NameRefSem> names(names_ref.count);
            for (std::uint32_t i = 0; i < names_ref.count; ++i)
                names[i] = std::get<NameRefSem>(lc.arena[names_ref.begin + i].v);

            SemValue exsv = peg::fold_semantic_rule<G, typename G::explist_tag>(
                *this, in, log, cursor);
            const ExprListSem exprs = std::get<ExprListSem>(exsv.v);

            lc.emit_list_fixed(exprs, a_base, 4);
            lc.emit_abc(OpCode::TBC, a_base + 3, 0, 0, false);
            lc.mark_block_captured(a_base + 3);
            lc.release_to_local_watermark();

            for (const NameRefSem& nm : names)
                push_tracked_local(lc, nm.text, false, false);
            lc.release_to_local_watermark();
            const std::uint32_t nvars = static_cast<std::uint32_t>(names.size());

            lc.cur_line = line;
            const std::int32_t init_j = static_cast<std::int32_t>(lc.emit_j(OpCode::JMP, 0));
            const std::uint32_t body_start =
                static_cast<std::uint32_t>(f.proto.code().size());

            LoopCtx lp;
            lp.outer_block_count = loop_block_index;
            f.loop_stack.push_back(lp);

            peg::fold_semantic_rule<G, typename G::block_tag>(*this, in, log, cursor);

            lc.cur_line = line;
            if (f.blocks[loop_block_index].needs_close)
                lc.emit_abc(OpCode::CLOSE, a_base + 4, 0, 0, false);
            const std::uint32_t tforcall_pc =
                static_cast<std::uint32_t>(f.proto.code().size());
            lc.emit_abc(OpCode::TFORCALL, a_base, 0, nvars, false);
            const std::uint32_t tforloop_pc =
                static_cast<std::uint32_t>(f.proto.code().size());
            const std::int32_t sbx_back = static_cast<std::int32_t>(
                static_cast<std::int64_t>(body_start) - static_cast<std::int64_t>(tforloop_pc) - 1);
            lc.emit_asbx(OpCode::TFORLOOP, a_base, sbx_back);
            f.proto.patch_j(static_cast<std::uint32_t>(init_j), tforcall_pc);

            lc.leave_block();
            lc.finish_loop_tail(kEmptyJumps, true);
            return SemValue{};
        }

    } // namespace lua
} // namespace ys
