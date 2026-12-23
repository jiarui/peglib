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

            // Copy NameRefSem descriptors to locals before arena cleanup.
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
                lv.is_const = (at == Attrib::Const);
                lv.is_close = (at == Attrib::Close);
                lv.start_pc = start_pc;
                const std::uint32_t name_const = f.proto.add_string(*lc.heap, lv.name);
                lv.debug_index = static_cast<std::uint32_t>(f.proto.locals().size());
                f.proto.add_local(name_const, lv.reg, start_pc, start_pc);
                f.locals.push_back(lv);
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
                if (call.kind == ExprDesc::Kind::Call)
                    lc.patch_instr_c(call.a, 1); // 0 results
                else
                    (void)lc.exp2anyreg(call);
            }
            return SemValue{};
        }

        SemValue BytecodeBackend::fold_retstat(const SemValue* args, std::size_t n)
        {
            if (n > 0 && args[0].present &&
                std::holds_alternative<ExprListSem>(args[0].v)) {
                const ExprListSem& list = std::get<ExprListSem>(args[0].v);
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
            lc.emit_abc(OpCode::RETURN, 0, 1, 0, false);
            const std::uint32_t end_pc = static_cast<std::uint32_t>(f.proto.code().size());
            for (LocalVar& lv : f.locals)
                f.proto.locals()[lv.debug_index].end_pc = end_pc;
            f.locals.clear();
            f.next_reg = 0;

            const std::uint32_t ms = std::max(std::max(1u, f.proto.max_stack()), f.max_reg);
            f.proto.set_max_stack(ms);
            lc.built_root = f.proto.build(*lc.heap);
            return SemValue{};
        }

    } // namespace lua
} // namespace ys
