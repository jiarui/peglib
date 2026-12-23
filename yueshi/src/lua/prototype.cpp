#include "lua/prototype.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>

#include "lua/heap.h"
#include "lua/numops.h"

namespace ys
{
    namespace lua
    {
        namespace
        {
            bool same_constant(const LuaValue& a, const LuaValue& b) noexcept
            {
                if (a.tag != b.tag) return false;
                switch (a.tag) {
                case LuaValue::Tag::Nil: return true;
                case LuaValue::Tag::Bool: return a.as_bool() == b.as_bool();
                case LuaValue::Tag::Int: return a.as_int() == b.as_int();
                case LuaValue::Tag::Flt:
                    return std::bit_cast<std::uint64_t>(a.as_flt()) ==
                           std::bit_cast<std::uint64_t>(b.as_flt());
                case LuaValue::Tag::Str:
                    if (a.as_str() == b.as_str()) return true;
                    if (!a.as_str() || !b.as_str()) return false;
                    return a.as_str()->data == b.as_str()->data;
                default: return false;
                }
            }

            bool is_rk_binary(OpCode op) noexcept
            {
                return op >= OpCode::ADD && op <= OpCode::SHR;
            }

            std::string escape_bytes(std::string_view s)
            {
                static constexpr char hex[] = "0123456789abcdef";
                std::string out;
                out.reserve(s.size() + 8);
                for (char ch : s) {
                    const auto c = static_cast<unsigned char>(ch);
                    switch (ch) {
                    case '\\': out += "\\\\"; break;
                    case '\n': out += "\\n"; break;
                    case '\r': out += "\\r"; break;
                    case '\t': out += "\\t"; break;
                    case '"': out += "\\\""; break;
                    default:
                        if (c < 0x20 || c == 0x7F) {
                            out += "\\x";
                            out.push_back(hex[(c >> 4) & 0xF]);
                            out.push_back(hex[c & 0xF]);
                        } else {
                            out.push_back(ch);
                        }
                        break;
                    }
                }
                return out;
            }

            std::string const_tag(const LuaValue& v)
            {
                switch (v.tag) {
                case LuaValue::Tag::Nil: return "nil";
                case LuaValue::Tag::Bool: return "bool";
                case LuaValue::Tag::Int: return "int";
                case LuaValue::Tag::Flt: return "flt";
                case LuaValue::Tag::Str: return "str";
                default: return "invalid";
                }
            }

            std::string const_value_text(const LuaValue& v)
            {
                switch (v.tag) {
                case LuaValue::Tag::Nil: return "-";
                case LuaValue::Tag::Bool: return v.as_bool() ? "1" : "0";
                case LuaValue::Tag::Int: return std::to_string(v.as_int());
                case LuaValue::Tag::Flt: {
                    const double d = v.as_flt();
                    if (std::isnan(d)) return "nan";
                    if (std::isinf(d)) return d < 0.0 ? "-inf" : "inf";
                    std::ostringstream oss;
                    oss << std::hexfloat << d;
                    return oss.str();
                }
                case LuaValue::Tag::Str:
                    return v.as_str() ? escape_bytes(v.as_str()->data) : "-";
                default: return "?";
                }
            }

            std::string debug_name_text(const Prototype& p, std::uint32_t idx)
            {
                if (idx == kNoDebugName || idx >= p.constants.size())
                    return "-";
                const LuaValue& v = p.constants[idx];
                if (!v.is_str() || !v.as_str()) return "-";
                return escape_bytes(v.as_str()->data);
            }

            void disassemble_into(const Prototype& p, const std::string& path,
                                  std::string& out)
            {
                out += ".proto\t" + path + "\t";
                out += p.source ? escape_bytes(p.source->data) : "-";
                out += "\t" + std::to_string(static_cast<unsigned>(p.param_count));
                out += "\t" + std::string(p.is_vararg ? "1" : "0");
                out += "\t" + std::to_string(static_cast<unsigned>(p.max_stack));
                out += "\t" + std::to_string(p.code.size());
                out += "\t" + std::to_string(p.constants.size());
                out += "\t" + std::to_string(p.children.size()) + "\n";

                for (std::size_t i = 0; i < p.upvalues.size(); ++i) {
                    const UpvalueDesc& u = p.upvalues[i];
                    out += ".upvalue\t" + std::to_string(i) + "\t" +
                           debug_name_text(p, u.name) + "\t" +
                           (u.in_parent_stack ? "1" : "0") + "\t" +
                           std::to_string(u.index) + "\t" +
                           (u.is_const ? "1" : "0") + "\n";
                }
                for (std::size_t i = 0; i < p.locals.size(); ++i) {
                    const LocalDebug& l = p.locals[i];
                    out += ".local\t" + std::to_string(i) + "\t" +
                           debug_name_text(p, l.name) + "\t" +
                           std::to_string(static_cast<unsigned>(l.reg)) + "\t" +
                           std::to_string(l.start_pc) + "\t" +
                           std::to_string(l.end_pc) + "\n";
                }
                for (std::size_t i = 0; i < p.constants.size(); ++i) {
                    out += ".const\t" + std::to_string(i) + "\t" +
                           const_tag(p.constants[i]) + "\t" +
                           const_value_text(p.constants[i]) + "\n";
                }

                for (std::size_t pc = 0; pc < p.code.size(); ++pc) {
                    const Instruction ins = p.code[pc];
                    const std::uint32_t raw_op = get_op(ins);
                    const bool valid = is_valid_opcode(raw_op);
                    const OpCode op = to_opcode(raw_op);
                    const InstructionFormat fmt = opcode_format(op);
                    const std::uint32_t a = get_a(ins);
                    const std::uint32_t b = get_b(ins);
                    const std::uint32_t c = get_c(ins);
                    const bool k = get_k(ins);

                    std::string operands;
                    switch (fmt) {
                    case InstructionFormat::ABC:
                        operands = std::to_string(a) + " " + std::to_string(b) +
                                   " " + std::to_string(c) + " k=" +
                                   (k ? "1" : "0");
                        break;
                    case InstructionFormat::ABx:
                        operands = std::to_string(a) + " " +
                                   std::to_string(get_bx(ins));
                        break;
                    case InstructionFormat::AsBx:
                        operands = std::to_string(a) + " " +
                                   std::to_string(get_sbx(ins));
                        break;
                    case InstructionFormat::Ax:
                        operands = std::to_string(get_ax(ins));
                        break;
                    case InstructionFormat::J:
                        operands = std::to_string(get_sj(ins));
                        break;
                    }

                    std::string annotation;
                    if (valid && op == OpCode::JMP) {
                        const auto t = jump_target(pc, get_sj(ins), p.code.size());
                        annotation = t ? "-> " + std::to_string(*t) : "-> ?";
                    } else if (valid && (op == OpCode::FORPREP ||
                                         op == OpCode::FORLOOP ||
                                         op == OpCode::TFORLOOP)) {
                        const auto t = jump_target(pc, get_sbx(ins), p.code.size());
                        annotation = t ? "-> " + std::to_string(*t) : "-> ?";
                    } else if (valid && op == OpCode::CLOSURE) {
                        const std::uint32_t bx = get_bx(ins);
                        annotation = (bx < p.children.size() && p.children[bx])
                            ? "proto " + path + "." + std::to_string(bx)
                            : "proto ?";
                    } else if (valid) {
                        std::vector<std::string> parts;
                        std::optional<std::uint32_t> uidx;
                        if (op == OpCode::GETUPVAL || op == OpCode::SETUPVAL ||
                            op == OpCode::GETTABUP)
                            uidx = b;
                        else if (op == OpCode::SETTABUP)
                            uidx = a;
                        if (uidx && *uidx < p.upvalues.size()) {
                            const std::uint32_t ni = p.upvalues[*uidx].name;
                            if (ni != kNoDebugName && ni < p.constants.size() &&
                                p.constants[ni].is_str())
                                parts.push_back("upvalue:" +
                                                debug_name_text(p, ni));
                        }

                        std::vector<std::uint32_t> kidx;
                        switch (op) {
                        case OpCode::LOADK:
                            kidx.push_back(get_bx(ins));
                            break;
                        case OpCode::LOADKX:
                            if (pc + 1 < p.code.size() &&
                                is_valid_opcode(get_op(p.code[pc + 1])) &&
                                to_opcode(get_op(p.code[pc + 1])) == OpCode::EXTRAARG)
                                kidx.push_back(get_ax(p.code[pc + 1]));
                            break;
                        case OpCode::GETFIELD:
                        case OpCode::EQK:
                            kidx.push_back(op == OpCode::EQK ? b : c);
                            break;
                        case OpCode::SETFIELD:
                        case OpCode::SETTABUP:
                            kidx.push_back(b);
                            if (k) kidx.push_back(c);
                            break;
                        default:
                            if (k && (op == OpCode::GETTABUP ||
                                      op == OpCode::GETTABLE ||
                                      op == OpCode::SETTABLE ||
                                      op == OpCode::SETI ||
                                      op == OpCode::SELF ||
                                      is_rk_binary(op)))
                                kidx.push_back(c);
                            break;
                        }
                        for (std::uint32_t ki : kidx) {
                            if (ki < p.constants.size())
                                parts.push_back("K" + std::to_string(ki) + "=" +
                                                const_value_text(p.constants[ki]));
                        }
                        for (std::size_t i = 0; i < parts.size(); ++i) {
                            if (i != 0) annotation.push_back(' ');
                            annotation += parts[i];
                        }
                    }
                    if (annotation.empty()) annotation = "-";

                    out += std::to_string(pc) + "\t";
                    out += (p.lines.size() == p.code.size() && p.lines[pc] != 0)
                        ? std::to_string(p.lines[pc]) : "-";
                    out += "\t" + std::string(opcode_name(op)) + "\t" +
                           operands + "\t" + annotation + "\n";
                }

                for (std::size_t i = 0; i < p.children.size(); ++i) {
                    if (!p.children[i]) continue;
                    disassemble_into(*p.children[i], path + "." + std::to_string(i),
                                     out);
                }
            }
        } // namespace

        void ProtoBuilder::set_source(std::string source_name)
        {
            m_source = std::move(source_name);
        }

        void ProtoBuilder::set_param_count(std::uint32_t n)
        {
            if (n > kMaxParams)
                throw std::invalid_argument("parameter count exceeds kMaxParams");
            m_param_count = n;
            if (m_max_stack < n) m_max_stack = n;
        }

        void ProtoBuilder::set_max_stack(std::uint32_t n)
        {
            if (n > kMaxStack)
                throw std::invalid_argument("max_stack exceeds kMaxStack");
            m_max_stack = n;
        }

        void ProtoBuilder::touch_register(std::uint32_t r)
        {
            if (r >= kMaxStack)
                throw std::invalid_argument("register index exceeds kMaxRegister");
            if (m_max_stack < r + 1) m_max_stack = r + 1;
        }

        std::uint32_t ProtoBuilder::emit(Instruction ins, std::uint32_t line)
        {
            if (m_code.size() >= 0x80000000ull)
                throw std::length_error("bytecode code array too large");
            const auto pc = static_cast<std::uint32_t>(m_code.size());
            m_code.push_back(ins);
            m_lines.push_back(line);
            if (line != 0) m_has_line = true;
            track_instruction(ins);
            return pc;
        }

        std::uint32_t ProtoBuilder::emit_abc(OpCode op, std::uint32_t a,
                                             std::uint32_t b, std::uint32_t c,
                                             bool k, std::uint32_t line)
        {
            return emit(encode_abc(op, a, b, c, k), line);
        }

        std::uint32_t ProtoBuilder::emit_abx(OpCode op, std::uint32_t a,
                                             std::uint32_t bx, std::uint32_t line)
        {
            return emit(encode_abx(op, a, bx), line);
        }

        std::uint32_t ProtoBuilder::emit_asbx(OpCode op, std::uint32_t a,
                                              std::int32_t sbx, std::uint32_t line)
        {
            return emit(encode_asbx(op, a, sbx), line);
        }

        std::uint32_t ProtoBuilder::emit_ax(OpCode op, std::uint32_t ax,
                                            std::uint32_t line)
        {
            return emit(encode_ax(op, ax), line);
        }

        std::uint32_t ProtoBuilder::emit_j(OpCode op, std::int32_t sj,
                                           std::uint32_t line)
        {
            return emit(encode_j(op, sj), line);
        }

        void ProtoBuilder::patch_j(std::uint32_t at_pc, std::uint64_t target_pc)
        {
            if (at_pc >= m_code.size())
                throw std::out_of_range("patch_j pc out of range");
            const Instruction old = m_code[at_pc];
            const auto op = to_opcode(get_op(old));
            const std::int64_t delta = static_cast<std::int64_t>(target_pc) -
                static_cast<std::int64_t>(at_pc) - 1;
            if (delta < kMinSJ || delta > kMaxSJ)
                throw std::invalid_argument("patch_j target out of range");
            m_code[at_pc] = encode_j(op, static_cast<std::int32_t>(delta));
        }

        void ProtoBuilder::patch_asbx(std::uint32_t at_pc, std::uint64_t target_pc)
        {
            if (at_pc >= m_code.size())
                throw std::out_of_range("patch_asbx pc out of range");
            const Instruction old = m_code[at_pc];
            const auto op = to_opcode(get_op(old));
            const std::int64_t delta = static_cast<std::int64_t>(target_pc) -
                static_cast<std::int64_t>(at_pc) - 1;
            if (delta < -kOffsetSBx || delta > kOffsetSBx)
                throw std::invalid_argument("patch_asbx target out of range");
            m_code[at_pc] = encode_asbx(op, get_a(old), static_cast<std::int32_t>(delta));
        }

        void ProtoBuilder::set_line(std::uint32_t at_pc, std::uint32_t line)
        {
            if (at_pc >= m_lines.size())
                throw std::out_of_range("set_line pc out of range");
            m_lines[at_pc] = line;
            if (line != 0) m_has_line = true;
        }

        std::uint32_t ProtoBuilder::add_constant(const LuaValue& v)
        {
            switch (v.tag) {
            case LuaValue::Tag::Nil: case LuaValue::Tag::Bool:
            case LuaValue::Tag::Int: case LuaValue::Tag::Flt:
                break;
            case LuaValue::Tag::Str:
                if (!v.as_str())
                    throw std::invalid_argument("string constant has null String*");
                break;
            default:
                throw std::invalid_argument("constant type not allowed in Prototype");
            }
            for (std::size_t i = 0; i < m_constants.size(); ++i)
                if (same_constant(m_constants[i], v))
                    return static_cast<std::uint32_t>(i);
            if (m_constants.size() >= static_cast<std::uint64_t>(kMaxAx) + 1ull)
                throw std::length_error("too many constants");
            m_constants.push_back(v);
            return static_cast<std::uint32_t>(m_constants.size() - 1);
        }

        std::uint32_t ProtoBuilder::add_nil()
        {
            return add_constant(LuaValue::nil());
        }

        std::uint32_t ProtoBuilder::add_bool(bool b)
        {
            return add_constant(LuaValue::boolean(b));
        }

        std::uint32_t ProtoBuilder::add_int(long long i)
        {
            return add_constant(LuaValue::integer(i));
        }

        std::uint32_t ProtoBuilder::add_flt(double f)
        {
            return add_constant(LuaValue::flt(f));
        }

        std::uint32_t ProtoBuilder::add_string(Heap& heap, std::string_view s)
        {
            String* str = heap.make_string(std::string(s));
            return add_constant(LuaValue::str(str));
        }

        std::uint32_t ProtoBuilder::add_child(Prototype* child)
        {
            if (!child) throw std::invalid_argument("child prototype is null");
            if (m_children.size() >= static_cast<std::uint64_t>(kMaxBx) + 1ull)
                throw std::length_error("too many child prototypes");
            m_children.push_back(child);
            return static_cast<std::uint32_t>(m_children.size() - 1);
        }

        std::optional<std::uint32_t> ProtoBuilder::find_upvalue(
            bool in_parent_stack, std::uint32_t index) const
        {
            for (std::size_t i = 0; i < m_upvalues.size(); ++i) {
                if (m_upvalues[i].in_parent_stack == in_parent_stack &&
                    m_upvalues[i].index == index)
                    return static_cast<std::uint32_t>(i);
            }
            return std::nullopt;
        }

        std::uint32_t ProtoBuilder::add_upvalue(const UpvalueDesc& desc)
        {
            if (const auto existing = find_upvalue(desc.in_parent_stack, desc.index)) {
                UpvalueDesc& cur = m_upvalues[*existing];
                cur.is_const = cur.is_const || desc.is_const;
                if (cur.name == kNoDebugName) cur.name = desc.name;
                return *existing;
            }
            if (m_upvalues.size() >= kMaxUpvalues)
                throw std::length_error("too many upvalues");
            m_upvalues.push_back(desc);
            return static_cast<std::uint32_t>(m_upvalues.size() - 1);
        }

        void ProtoBuilder::add_local(const LocalDebug& local)
        {
            m_locals.push_back(local);
        }

        void ProtoBuilder::add_local(std::uint32_t name, std::uint32_t reg,
                                     std::uint32_t start_pc, std::uint32_t end_pc)
        {
            if (reg > 255)
                throw std::invalid_argument("local register exceeds uint8_t");
            LocalDebug l;
            l.name = name;
            l.reg = static_cast<std::uint8_t>(reg);
            l.start_pc = start_pc;
            l.end_pc = end_pc;
            m_locals.push_back(l);
        }

        Prototype* ProtoBuilder::build(Heap& heap)
        {
            Prototype* p = heap.make_prototype();
            p->source = heap.make_string(m_source);
            p->code = std::move(m_code);
            p->constants = std::move(m_constants);
            p->children = std::move(m_children);
            p->upvalues = std::move(m_upvalues);
            p->locals = std::move(m_locals);
            p->lines = m_has_line ? std::move(m_lines)
                                  : std::vector<std::uint32_t>{};
            p->param_count = static_cast<std::uint8_t>(m_param_count);
            p->max_stack = static_cast<std::uint8_t>(m_max_stack);
            p->is_vararg = m_vararg;
            p->line_defined = m_line_defined;
            p->last_line_defined = m_last_line_defined;

            m_code.clear();
            m_lines.clear();
            m_constants.clear();
            m_children.clear();
            m_upvalues.clear();
            m_locals.clear();
            m_has_line = false;
            m_line_defined = 0;
            m_last_line_defined = 0;
            return p;
        }

        void ProtoBuilder::track_instruction(Instruction ins)
        {
            const std::uint32_t raw_op = get_op(ins);
            if (!is_valid_opcode(raw_op)) return;
            const auto op = static_cast<OpCode>(raw_op);
            const std::uint32_t a = get_a(ins);
            const std::uint32_t b = get_b(ins);
            const std::uint32_t c = get_c(ins);
            const bool k = get_k(ins);
            auto touch = [&](std::uint64_t r) {
                if (r < kMaxStack) touch_register(static_cast<std::uint32_t>(r));
            };

            switch (op) {
            case OpCode::MOVE: case OpCode::MOVEOPEN: touch(a); touch(b); break;
            case OpCode::LOADK: case OpCode::LOADKX: case OpCode::LOADBOOL:
            case OpCode::GETUPVAL: case OpCode::NEWTABLE: case OpCode::CLOSURE:
            case OpCode::CLOSE: case OpCode::TBC: case OpCode::TEST:
            case OpCode::EQK: case OpCode::EQI: case OpCode::LTI:
            case OpCode::LEI: case OpCode::GTI: case OpCode::GEI:
                touch(a);
                break;
            case OpCode::LOADNIL: touch(a); touch(static_cast<std::uint64_t>(a) + b); break;
            case OpCode::SETUPVAL: touch(a); break;
            case OpCode::GETTABUP: touch(a); if (!k) touch(c); break;
            case OpCode::GETTABLE: touch(a); touch(b); if (!k) touch(c); break;
            case OpCode::GETI: case OpCode::GETFIELD: touch(a); touch(b); break;
            case OpCode::SETTABUP: if (!k) touch(c); break;
            case OpCode::SETTABLE: touch(a); touch(b); if (!k) touch(c); break;
            case OpCode::SETI: case OpCode::SETFIELD:
                touch(a); if (!k) touch(c); break;
            case OpCode::SETLIST:
                touch(a); if (b != 0) touch(static_cast<std::uint64_t>(a) + b);
                break;
            case OpCode::SELF:
                touch(a); touch(static_cast<std::uint64_t>(a) + 1);
                touch(b); if (!k) touch(c);
                break;
            case OpCode::CALL:
                touch(a);
                if (b > 1) touch(static_cast<std::uint64_t>(a) + b - 1);
                if (c >= 2) touch(static_cast<std::uint64_t>(a) + c - 2);
                break;
            case OpCode::TAILCALL:
                touch(a); if (b > 1) touch(static_cast<std::uint64_t>(a) + b - 1);
                break;
            case OpCode::RETURN:
                touch(a); if (b > 1) touch(static_cast<std::uint64_t>(a) + b - 2);
                break;
            case OpCode::VARARG:
                touch(a); if (c >= 2) touch(static_cast<std::uint64_t>(a) + c - 2);
                break;
            case OpCode::TESTSET: case OpCode::EQ: case OpCode::LT: case OpCode::LE:
                touch(a); touch(b);
                break;
            case OpCode::ADDI: touch(a); touch(b); break;
            default:
                if (is_rk_binary(op)) {
                    touch(a); touch(b); if (!k) touch(c);
                } else {
                    switch (op) {
                    case OpCode::UNM: case OpCode::BNOT: case OpCode::NOT:
                    case OpCode::LEN:
                        touch(a); touch(b);
                        break;
                    case OpCode::CONCAT: touch(a); touch(b); touch(c); break;
                    case OpCode::FORPREP: case OpCode::FORLOOP:
                        touch(a); touch(static_cast<std::uint64_t>(a) + 3);
                        break;
                    case OpCode::TFORCALL:
                        touch(a); touch(static_cast<std::uint64_t>(a) + 3);
                        touch(static_cast<std::uint64_t>(a) + 3 + c);
                        break;
                    case OpCode::TFORLOOP:
                        touch(a); touch(static_cast<std::uint64_t>(a) + 4);
                        break;
                    default: break;
                    }
                }
                break;
            }
        }

        bool verify(const Prototype& p, std::string& error)
        {
            const std::uint32_t max_stack = p.max_stack;
            auto bad = [&](std::string msg) {
                error = std::move(msg);
                return false;
            };
            if (!p.source) return bad("prototype source is null");
            if (p.code.empty()) return bad("prototype code is empty");
            if (static_cast<unsigned>(p.param_count) > max_stack)
                return bad("param_count exceeds max_stack");
            if (p.upvalues.size() > kMaxUpvalues)
                return bad("too many upvalues");
            if (!p.lines.empty() && p.lines.size() != p.code.size())
                return bad("lines length must be 0 or code.size()");
            if (p.constants.size() > static_cast<std::uint64_t>(kMaxAx) + 1ull)
                return bad("too many constants");

            for (std::size_t i = 0; i < p.constants.size(); ++i) {
                const LuaValue& v = p.constants[i];
                switch (v.tag) {
                case LuaValue::Tag::Nil: case LuaValue::Tag::Bool:
                case LuaValue::Tag::Int: case LuaValue::Tag::Flt:
                    break;
                case LuaValue::Tag::Str:
                    if (!v.as_str())
                        return bad("string constant " + std::to_string(i) +
                                   " has null pointer");
                    break;
                default:
                    return bad("constant " + std::to_string(i) +
                               " has disallowed type");
                }
            }
            auto valid_name = [&](std::uint32_t name) {
                return name == kNoDebugName ||
                    (name < p.constants.size() && p.constants[name].is_str());
            };
            for (std::size_t i = 0; i < p.locals.size(); ++i) {
                const LocalDebug& l = p.locals[i];
                if (!valid_name(l.name))
                    return bad("local " + std::to_string(i) + " has invalid name constant");
                if (l.start_pc > l.end_pc || l.end_pc > p.code.size())
                    return bad("local " + std::to_string(i) + " has invalid pc range");
                if (static_cast<unsigned>(l.reg) >= max_stack)
                    return bad("local " + std::to_string(i) + " reg >= max_stack");
            }
            for (std::size_t i = 0; i < p.upvalues.size(); ++i) {
                if (!valid_name(p.upvalues[i].name))
                    return bad("upvalue " + std::to_string(i) + " has invalid name constant");
            }

            std::vector<bool> is_payload(p.code.size(), false);
            for (std::size_t pc = 0; pc < p.code.size(); ++pc) {
                const std::uint32_t raw_op = get_op(p.code[pc]);
                if (!is_valid_opcode(raw_op))
                    return bad("pc " + std::to_string(pc) + ": invalid opcode");
                if (static_cast<OpCode>(raw_op) == OpCode::EXTRAARG) {
                    if (pc == 0)
                        return bad("pc 0: orphan EXTRAARG");
                    const Instruction prev = p.code[pc - 1];
                    const std::uint32_t prev_raw = get_op(prev);
                    if (!is_valid_opcode(prev_raw))
                        return bad("pc " + std::to_string(pc) +
                                   ": EXTRAARG follows invalid opcode");
                    const auto prev_op = static_cast<OpCode>(prev_raw);
                    const bool prev_loadkx = prev_op == OpCode::LOADKX;
                    const bool prev_setlist = prev_op == OpCode::SETLIST &&
                                              get_c(prev) == 0;
                    if (!prev_loadkx && !prev_setlist)
                        return bad("pc " + std::to_string(pc) + ": orphan EXTRAARG");
                    is_payload[pc] = true;
                }
            }

            const auto fail_pc = [&](std::size_t pc, const std::string& msg) {
                error = "pc " + std::to_string(pc) + ": " + msg;
                return false;
            };
            const auto reg_ok = [&](std::uint32_t r) { return r < max_stack; };
            const auto const_ok = [&](std::uint32_t idx) {
                return idx < p.constants.size();
            };
            const auto str_const_ok = [&](std::uint32_t idx) {
                return const_ok(idx) && p.constants[idx].is_str();
            };
            const auto upval_ok = [&](std::uint32_t idx) {
                return idx < p.upvalues.size();
            };
            const auto target_ok = [&](std::optional<std::uint32_t> t) {
                return t.has_value() && !is_payload[*t];
            };

            for (std::size_t pc = 0; pc < p.code.size(); ++pc) {
                const Instruction ins = p.code[pc];
                const auto op = static_cast<OpCode>(get_op(ins));
                const std::uint32_t a = get_a(ins);
                const std::uint32_t b = get_b(ins);
                const std::uint32_t c = get_c(ins);
                const bool k = get_k(ins);
                const InstructionFormat fmt = opcode_format(op);

                auto check_skip = [&](std::string_view what) -> bool {
                    if (pc + 2 >= p.code.size())
                        return fail_pc(pc, std::string(what) + " skips past code end");
                    if (is_payload[pc + 1] || is_payload[pc + 2])
                        return fail_pc(pc, std::string(what) + " skips onto/over EXTRAARG payload");
                    return true;
                };
                auto next_is_extraarg = [&]() {
                    return pc + 1 < p.code.size() &&
                        get_op(p.code[pc + 1]) == static_cast<std::uint32_t>(OpCode::EXTRAARG);
                };
                auto jump_ok = [&](std::int64_t off) {
                    return target_ok(jump_target(pc, off, p.code.size()));
                };

                if (fmt == InstructionFormat::ABx) {
                    const std::uint32_t bx = get_bx(ins);
                    switch (op) {
                    case OpCode::LOADK:
                        if (!reg_ok(a)) return fail_pc(pc, "LOADK A out of range");
                        if (!const_ok(bx)) return fail_pc(pc, "LOADK constant index out of range");
                        break;
                    case OpCode::NEWTABLE:
                        if (!reg_ok(a)) return fail_pc(pc, "NEWTABLE A out of range");
                        break;
                    case OpCode::CLOSURE:
                        if (!reg_ok(a)) return fail_pc(pc, "CLOSURE A out of range");
                        if (bx >= p.children.size() || !p.children[bx])
                            return fail_pc(pc, "CLOSURE child index invalid");
                        for (const UpvalueDesc& u : p.children[bx]->upvalues) {
                            if (u.in_parent_stack) {
                                if (u.index >= max_stack || u.index > kMaxRegister)
                                    return fail_pc(pc, "child upvalue parent register out of range");
                            } else if (u.index >= p.upvalues.size()) {
                                return fail_pc(pc, "child upvalue parent upvalue index out of range");
                            }
                        }
                        break;
                    case OpCode::SETTOP:
                        if (a != 0) return fail_pc(pc, "SETTOP requires A == 0");
                        if (bx > max_stack) return fail_pc(pc, "SETTOP Bx exceeds max_stack");
                        break;
                    default:
                        return fail_pc(pc, "unexpected ABx opcode in verifier dispatch");
                    }
                    continue;
                }
                if (fmt == InstructionFormat::AsBx) {
                    const std::int32_t sbx = get_sbx(ins);
                    if (op == OpCode::FORPREP || op == OpCode::FORLOOP) {
                        if (static_cast<std::uint64_t>(a) + 3 >= max_stack)
                            return fail_pc(pc, "FORPREP/FORLOOP registers out of range");
                        if (!jump_ok(sbx))
                            return fail_pc(pc, "FORPREP/FORLOOP target out of range or EXTRAARG");
                        continue;
                    }
                    if (op == OpCode::TFORLOOP) {
                        if (static_cast<std::uint64_t>(a) + 4 >= max_stack)
                            return fail_pc(pc, "TFORLOOP registers out of range");
                        if (!jump_ok(sbx))
                            return fail_pc(pc, "TFORLOOP target out of range or EXTRAARG");
                        continue;
                    }
                    return fail_pc(pc, "unexpected AsBx opcode in verifier dispatch");
                }
                if (fmt == InstructionFormat::Ax) {
                    if (op != OpCode::EXTRAARG)
                        return fail_pc(pc, "unexpected Ax opcode in verifier dispatch");
                    continue;
                }
                if (fmt == InstructionFormat::J) {
                    if (op != OpCode::JMP)
                        return fail_pc(pc, "unexpected J opcode in verifier dispatch");
                    if (!jump_ok(get_sj(ins)))
                        return fail_pc(pc, "JMP target out of range or EXTRAARG");
                    continue;
                }

                switch (op) {
                case OpCode::MOVE:
                    if (!reg_ok(a) || !reg_ok(b) || c != 0 || k)
                        return fail_pc(pc, "bad MOVE operands");
                    break;
                case OpCode::LOADKX:
                    if (!reg_ok(a) || b != 0 || c != 0 || k || !next_is_extraarg())
                        return fail_pc(pc, "bad LOADKX operands or missing EXTRAARG");
                    break;
                case OpCode::LOADBOOL:
                    if (!reg_ok(a) || c > 1 || k)
                        return fail_pc(pc, "bad LOADBOOL operands");
                    if (c != 0 && !check_skip("LOADBOOL")) return false;
                    break;
                case OpCode::LOADNIL:
                    if (!reg_ok(a) || static_cast<std::uint64_t>(a) + b >= max_stack || c != 0 || k)
                        return fail_pc(pc, "bad LOADNIL operands");
                    break;
                case OpCode::GETUPVAL: case OpCode::SETUPVAL:
                    if (!reg_ok(a) || !upval_ok(b) || c != 0 || k)
                        return fail_pc(pc, "bad GETUPVAL/SETUPVAL operands");
                    break;
                case OpCode::GETTABUP:
                    if (!reg_ok(a) || !upval_ok(b) || (k ? !const_ok(c) : !reg_ok(c)))
                        return fail_pc(pc, "bad GETTABUP operands");
                    break;
                case OpCode::GETTABLE:
                    if (!reg_ok(a) || !reg_ok(b) || (k ? !const_ok(c) : !reg_ok(c)))
                        return fail_pc(pc, "bad GETTABLE operands");
                    break;
                case OpCode::GETI:
                    if (!reg_ok(a) || !reg_ok(b) || k)
                        return fail_pc(pc, "bad GETI operands");
                    break;
                case OpCode::GETFIELD:
                    if (!reg_ok(a) || !reg_ok(b) || !str_const_ok(c) || k)
                        return fail_pc(pc, "bad GETFIELD operands");
                    break;
                case OpCode::SETTABUP:
                    if (!upval_ok(a) || !str_const_ok(b) || (k ? !const_ok(c) : !reg_ok(c)))
                        return fail_pc(pc, "bad SETTABUP operands");
                    break;
                case OpCode::SETTABLE:
                    if (!reg_ok(a) || !reg_ok(b) || (k ? !const_ok(c) : !reg_ok(c)))
                        return fail_pc(pc, "bad SETTABLE operands");
                    break;
                case OpCode::SETI:
                    if (!reg_ok(a) || (k ? !const_ok(c) : !reg_ok(c)))
                        return fail_pc(pc, "bad SETI operands");
                    break;
                case OpCode::SETFIELD:
                    if (!reg_ok(a) || !str_const_ok(b) || (k ? !const_ok(c) : !reg_ok(c)))
                        return fail_pc(pc, "bad SETFIELD operands");
                    break;
                case OpCode::SETLIST:
                    if (!reg_ok(a)) return fail_pc(pc, "bad SETLIST A");
                    if (k && c != 0) return fail_pc(pc, "SETLIST k=1 requires C=0");
                    if (b != 0) {
                        if (static_cast<std::uint64_t>(a) + b >= max_stack)
                            return fail_pc(pc, "SETLIST registers out of range");
                    }
                    if (c == 0 || k) {
                        if (!next_is_extraarg())
                            return fail_pc(pc, "SETLIST C=0 or k=1 requires EXTRAARG");
                        if (get_ax(p.code[pc + 1]) == 0)
                            return fail_pc(pc, "SETLIST block/start key must be non-zero");
                    }
                    break;
                case OpCode::SELF:
                    if (static_cast<std::uint64_t>(a) + 1 >= max_stack || !reg_ok(b) ||
                        (k ? !const_ok(c) : !reg_ok(c)))
                        return fail_pc(pc, "bad SELF operands");
                    break;
                case OpCode::CALL: case OpCode::TAILCALL: {
                    const std::uint32_t cc = (op == OpCode::CALL) ? c : 0;
                    if (!reg_ok(a) || k) return fail_pc(pc, "bad CALL/TAILCALL A or k");
                    if (op == OpCode::TAILCALL && c != 0)
                        return fail_pc(pc, "TAILCALL requires C == 0");
                    if (b > 1 && static_cast<std::uint64_t>(a) + b - 1 >= max_stack)
                        return fail_pc(pc, "CALL/TAILCALL argument registers out of range");
                    if (cc >= 2 && static_cast<std::uint64_t>(a) + cc - 2 >= max_stack)
                        return fail_pc(pc, "CALL result registers out of range");
                    break;
                }
                case OpCode::RETURN:
                    if (!reg_ok(a) || c != 0 || k)
                        return fail_pc(pc, "bad RETURN operands");
                    if (b > 1 && static_cast<std::uint64_t>(a) + b - 2 >= max_stack)
                        return fail_pc(pc, "RETURN value registers out of range");
                    break;
                case OpCode::VARARG:
                    if (!reg_ok(a) || b != 0 || k)
                        return fail_pc(pc, "bad VARARG operands");
                    if (c >= 2 && static_cast<std::uint64_t>(a) + c - 2 >= max_stack)
                        return fail_pc(pc, "VARARG result registers out of range");
                    break;
                case OpCode::CLOSE:
                    if (a > max_stack || b != 0 || c != 0 || k)
                        return fail_pc(pc, "bad CLOSE operands");
                    break;
                case OpCode::TBC:
                    if (!reg_ok(a) || b != 0 || c != 0 || k)
                        return fail_pc(pc, "bad TBC operands");
                    break;
                case OpCode::MOVEOPEN:
                    if (!reg_ok(a) || !reg_ok(b) || c != 0 || k)
                        return fail_pc(pc, "bad MOVEOPEN operands");
                    break;
                case OpCode::TEST:
                    if (!reg_ok(a) || b != 0 || c != 0)
                        return fail_pc(pc, "bad TEST operands");
                    if (!check_skip("TEST")) return false;
                    break;
                case OpCode::TESTSET:
                    if (!reg_ok(a) || !reg_ok(b) || c != 0)
                        return fail_pc(pc, "bad TESTSET operands");
                    if (!check_skip("TESTSET")) return false;
                    break;
                case OpCode::EQ: case OpCode::LT: case OpCode::LE:
                    if (!reg_ok(a) || !reg_ok(b) || c != 0)
                        return fail_pc(pc, "bad comparison operands");
                    if (!check_skip("comparison")) return false;
                    break;
                case OpCode::EQK:
                    if (!reg_ok(a) || !const_ok(b) || c != 0)
                        return fail_pc(pc, "bad EQK operands");
                    if (!check_skip("EQK")) return false;
                    break;
                case OpCode::EQI: case OpCode::LTI: case OpCode::LEI:
                case OpCode::GTI: case OpCode::GEI:
                    if (!reg_ok(a) || c != 0)
                        return fail_pc(pc, "bad immediate comparison operands");
                    if (!check_skip("immediate comparison")) return false;
                    break;
                case OpCode::ADDI:
                    if (!reg_ok(a) || !reg_ok(b) || k)
                        return fail_pc(pc, "bad ADDI operands");
                    break;
                default:
                    if (is_rk_binary(op)) {
                        if (!reg_ok(a) || !reg_ok(b) || (k ? !const_ok(c) : !reg_ok(c)))
                            return fail_pc(pc, "bad binary arithmetic operands");
                    } else {
                        switch (op) {
                        case OpCode::UNM: case OpCode::BNOT:
                        case OpCode::NOT: case OpCode::LEN:
                            if (!reg_ok(a) || !reg_ok(b) || c != 0 || k)
                                return fail_pc(pc, "bad unary operands");
                            break;
                        case OpCode::CONCAT:
                            if (!reg_ok(a) || b > c || !reg_ok(c) || k)
                                return fail_pc(pc, "bad CONCAT operands");
                            break;
                        case OpCode::TFORCALL:
                            if (c < 1 || static_cast<std::uint64_t>(a) + 3 + c >= max_stack ||
                                b != 0 || k)
                                return fail_pc(pc, "bad TFORCALL operands");
                            break;
                        default:
                            return fail_pc(pc, "unhandled opcode in verifier");
                        }
                    }
                    break;
                }
            }

            if (to_opcode(get_op(p.code.back())) != OpCode::RETURN)
                return bad("last instruction must be RETURN");
            return true;
        }

        std::string disassemble(const Prototype& proto, std::string_view title)
        {
            std::string out;
            if (!title.empty()) {
                out += "# ";
                out += escape_bytes(title);
                out += "\n";
            }
            disassemble_into(proto, "0", out);
            return out;
        }

    } // namespace lua
} // namespace ys
