#pragma once

// GC-owned Prototype and compile-time ProtoBuilder for yueshi's register ISA.
// Spec: yueshi/docs/BYTECODE_ISA.md. Prototype objects are immutable once published to
// a Closure; ProtoBuilder owns mutable C++ buffers until build() moves them into
// a Heap-managed Prototype.

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "lua/bytecode.h"
#include "lua/value.h"

namespace ys
{
    namespace lua
    {
        class Heap;

        struct Prototype : GCObject {
            String* source{nullptr};
            std::vector<Instruction> code;
            std::vector<LuaValue> constants;
            std::vector<Prototype*> children;
            std::vector<UpvalueDesc> upvalues;
            std::vector<LocalDebug> locals;
            std::vector<std::uint32_t> lines;
            std::uint8_t param_count{0};
            std::uint8_t max_stack{0};
            bool is_vararg{false};
            // 1-based source lines of `function` / `end` (0 for main chunk).
            std::uint32_t line_defined{0};
            std::uint32_t last_line_defined{0};
            Prototype() : GCObject{} {}
        };

        class ProtoBuilder {
        public:
            void set_source(std::string source_name);
            void set_param_count(std::uint32_t n);
            void set_vararg(bool v) noexcept { m_vararg = v; }
            void set_line_defined(std::uint32_t ld, std::uint32_t lld) noexcept
            { m_line_defined = ld; m_last_line_defined = lld; }
            void set_max_stack(std::uint32_t n);
            // Raise max_stack floor to cover register r (i.e. at least r + 1).
            void touch_register(std::uint32_t r);

            std::uint32_t max_stack() const noexcept { return m_max_stack; }
            std::uint32_t param_count() const noexcept { return m_param_count; }
            bool is_vararg() const noexcept { return m_vararg; }

            std::uint32_t emit(Instruction ins, std::uint32_t line = 0);
            std::uint32_t emit_abc(OpCode op, std::uint32_t a, std::uint32_t b,
                                   std::uint32_t c, bool k = false,
                                   std::uint32_t line = 0);
            std::uint32_t emit_abx(OpCode op, std::uint32_t a, std::uint32_t bx,
                                   std::uint32_t line = 0);
            std::uint32_t emit_asbx(OpCode op, std::uint32_t a, std::int32_t sbx,
                                    std::uint32_t line = 0);
            std::uint32_t emit_ax(OpCode op, std::uint32_t ax,
                                  std::uint32_t line = 0);
            std::uint32_t emit_j(OpCode op, std::int32_t sj,
                                 std::uint32_t line = 0);

            void patch_j(std::uint32_t at_pc, std::uint64_t target_pc);
            void patch_asbx(std::uint32_t at_pc, std::uint64_t target_pc);
            void set_line(std::uint32_t at_pc, std::uint32_t line);

            // Adds a constant (deduplicating equal scalars/strings by content)
            // and returns its pool index. Only Nil/Bool/Int/Flt/Str allowed.
            std::uint32_t add_constant(const LuaValue& v);
            std::uint32_t add_nil();
            std::uint32_t add_bool(bool b);
            std::uint32_t add_int(long long i);
            std::uint32_t add_flt(double f);
            std::uint32_t add_string(Heap& heap, std::string_view s);

            std::uint32_t add_child(Prototype* child);

            std::optional<std::uint32_t> find_upvalue(bool in_parent_stack,
                                                     std::uint32_t index) const;
            // Returns index of matching (in_parent_stack, index) entry or
            // appends a new one; ORs is_const and fills missing name on match.
            std::uint32_t add_upvalue(const UpvalueDesc& desc);

            void add_local(const LocalDebug& local);
            void add_local(std::uint32_t name, std::uint32_t reg,
                           std::uint32_t start_pc, std::uint32_t end_pc);

            std::vector<Instruction>& code() noexcept { return m_code; }
            const std::vector<Instruction>& code() const noexcept { return m_code; }
            std::vector<LuaValue>& constants() noexcept { return m_constants; }
            const std::vector<LuaValue>& constants() const noexcept { return m_constants; }
            std::vector<Prototype*>& children() noexcept { return m_children; }
            const std::vector<Prototype*>& children() const noexcept { return m_children; }
            std::vector<UpvalueDesc>& upvalues() noexcept { return m_upvalues; }
            const std::vector<UpvalueDesc>& upvalues() const noexcept { return m_upvalues; }
            std::vector<LocalDebug>& locals() noexcept { return m_locals; }
            std::vector<std::uint32_t>& lines() noexcept { return m_lines; }

            // Moves built fields into a fresh Heap Prototype. The builder is
            // left empty and may be reused. Until anchored on a Closure or a
            // rooted parent Prototype, do not run GC on intermediate objects.
            Prototype* build(Heap& heap);

        private:
            void track_instruction(Instruction ins);
            std::string m_source{"?"};
            std::vector<Instruction> m_code;
            std::vector<std::uint32_t> m_lines;
            bool m_has_line{false};
            std::vector<LuaValue> m_constants;
            std::vector<Prototype*> m_children;
            std::vector<UpvalueDesc> m_upvalues;
            std::vector<LocalDebug> m_locals;
            std::uint32_t m_param_count{0};
            std::uint32_t m_max_stack{0};
            bool m_vararg{false};
            std::uint32_t m_line_defined{0};
            std::uint32_t m_last_line_defined{0};
        };

        bool verify(const Prototype& proto, std::string& error);

        inline bool verify(const Prototype& proto)
        {
            std::string error;
            return verify(proto, error);
        }

        std::string disassemble(const Prototype& proto, std::string_view title = {});

    } // namespace lua
} // namespace ys
