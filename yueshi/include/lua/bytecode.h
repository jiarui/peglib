#pragma once

// Pure bytecode encoding for yueshi's 32-bit register ISA (version 1).
// No GC or AST dependency: this header is shared by the compiler, verifier,
// disassembler, binary-chunk codec and VM. The normative specification is
// yueshi/docs/BYTECODE_ISA.md.

#include <cstdint>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace ys
{
    namespace lua
    {
        using Instruction = std::uint32_t;

        inline constexpr std::uint32_t kBytecodeFormatVersion = 1;
        inline constexpr std::uint32_t kBytecodeIsaVersion = 1;

        enum class InstructionFormat : std::uint8_t {
            ABC,    // op[6:0], A[14:7], k[15], B[23:16], C[31:24]
            ABx,    // op[6:0], A[14:7], Bx[31:15]
            AsBx,   // op[6:0], A[14:7], sBx = Bx - OFFSET_SBX
            Ax,     // op[6:0], Ax[31:7]
            J       // op[6:0], sJ two's complement [31:7], target = pc + 1 + sJ
        };

        enum class OpCode : std::uint8_t {
            MOVE = 0,
            LOADK,
            LOADKX,
            LOADBOOL,
            LOADNIL,
            GETUPVAL,
            SETUPVAL,
            GETTABUP,
            GETTABLE,
            GETI,
            GETFIELD,
            SETTABUP,
            SETTABLE,
            SETI,
            SETFIELD,
            NEWTABLE,
            SETLIST,
            SELF,
            CALL,
            TAILCALL,
            RETURN,
            VARARG,
            SETTOP,
            CLOSURE,
            CLOSE,
            JMP,
            TEST,
            TESTSET,
            EQ,
            LT,
            LE,
            EQK,
            EQI,
            LTI,
            LEI,
            GTI,
            GEI,
            ADDI,
            ADD,
            SUB,
            MUL,
            DIV,
            IDIV,
            MOD,
            POW,
            BAND,
            BOR,
            BXOR,
            SHL,
            SHR,
            UNM,
            BNOT,
            NOT,
            LEN,
            CONCAT,
            FORPREP,
            FORLOOP,
            TFORCALL,
            TFORLOOP,
            EXTRAARG,
            TBC,
            MOVEOPEN,
            COUNT
        };

        inline constexpr std::uint32_t kOpCodeBits = 7;
        inline constexpr std::uint32_t kOpCodeMask = (1u << kOpCodeBits) - 1u;
        inline constexpr std::uint32_t kAShift = 7;
        inline constexpr std::uint32_t kKShift = 15;
        inline constexpr std::uint32_t kBShift = 16;
        inline constexpr std::uint32_t kCShift = 24;
        inline constexpr std::uint32_t kBxShift = 15;
        inline constexpr std::uint32_t kAxShift = 7;

        inline constexpr std::uint32_t kField8Mask = 0xFFu;
        inline constexpr std::uint32_t kBxBits = 17;
        inline constexpr std::uint32_t kMaxBx = (1u << kBxBits) - 1u;   // 131071
        inline constexpr std::int32_t kOffsetSBx = 65535;               // [-65535, 65535]
        inline constexpr std::uint32_t kAxBits = 25;
        inline constexpr std::uint32_t kMaxAx = (1u << kAxBits) - 1u;   // 33554431
        inline constexpr std::uint32_t kSJBits = 25;
        inline constexpr std::int32_t kMinSJ = -(1 << 24);              // -16777216
        inline constexpr std::int32_t kMaxSJ = (1 << 24) - 1;           //  16777215
        inline constexpr std::uint32_t kSJMask = 0x1FFFFFFu;

        // Registers R(0)..R(254); max_stack and param_count are counts <= 255.
        inline constexpr std::uint32_t kMaxRegister = 254;
        inline constexpr std::uint32_t kMaxStack = 255;
        inline constexpr std::uint32_t kMaxParams = 255;
        inline constexpr std::uint32_t kMaxUpvalues = 255;

        // SETLIST flushes batches of LFIELDS_PER_FLUSH array elements.
        inline constexpr std::uint32_t kSetListBatchSize = 50;

        // Signed-immediate offset for EQI/LTI/LEI/GTI/GEI/ADDI (imm = field - 127).
        inline constexpr std::int32_t kImmOffset = 127;
        inline constexpr std::int32_t kMinImm = -127;
        inline constexpr std::int32_t kMaxImm = 128;

        inline constexpr std::uint32_t kNoDebugName =
            std::numeric_limits<std::uint32_t>::max();

        struct UpvalueDesc {
            std::uint32_t name{kNoDebugName};  // string constant index or kNoDebugName
            std::uint32_t index{0};            // parent register or parent upvalue index
            bool in_parent_stack{false};
            bool is_const{false};
        };

        struct LocalDebug {
            std::uint32_t name{kNoDebugName};  // string constant index or kNoDebugName
            std::uint32_t start_pc{0};         // inclusive
            std::uint32_t end_pc{0};           // exclusive
            std::uint8_t reg{0};
        };

        constexpr bool is_valid_opcode(std::uint32_t raw) noexcept
        {
            return raw < static_cast<std::uint32_t>(OpCode::COUNT);
        }

        constexpr OpCode to_opcode(std::uint32_t raw) noexcept
        {
            return static_cast<OpCode>(raw & kOpCodeMask);
        }

        constexpr std::string_view opcode_name(OpCode op) noexcept
        {
            switch (op) {
            case OpCode::MOVE:      return "MOVE";
            case OpCode::LOADK:     return "LOADK";
            case OpCode::LOADKX:    return "LOADKX";
            case OpCode::LOADBOOL:  return "LOADBOOL";
            case OpCode::LOADNIL:   return "LOADNIL";
            case OpCode::GETUPVAL:  return "GETUPVAL";
            case OpCode::SETUPVAL:  return "SETUPVAL";
            case OpCode::GETTABUP:  return "GETTABUP";
            case OpCode::GETTABLE:  return "GETTABLE";
            case OpCode::GETI:      return "GETI";
            case OpCode::GETFIELD:  return "GETFIELD";
            case OpCode::SETTABUP:  return "SETTABUP";
            case OpCode::SETTABLE:  return "SETTABLE";
            case OpCode::SETI:      return "SETI";
            case OpCode::SETFIELD:  return "SETFIELD";
            case OpCode::NEWTABLE:  return "NEWTABLE";
            case OpCode::SETLIST:   return "SETLIST";
            case OpCode::SELF:      return "SELF";
            case OpCode::CALL:      return "CALL";
            case OpCode::TAILCALL:  return "TAILCALL";
            case OpCode::RETURN:    return "RETURN";
            case OpCode::VARARG:    return "VARARG";
            case OpCode::SETTOP:    return "SETTOP";
            case OpCode::CLOSURE:   return "CLOSURE";
            case OpCode::CLOSE:     return "CLOSE";
            case OpCode::JMP:       return "JMP";
            case OpCode::TEST:      return "TEST";
            case OpCode::TESTSET:   return "TESTSET";
            case OpCode::EQ:        return "EQ";
            case OpCode::LT:        return "LT";
            case OpCode::LE:        return "LE";
            case OpCode::EQK:       return "EQK";
            case OpCode::EQI:       return "EQI";
            case OpCode::LTI:       return "LTI";
            case OpCode::LEI:       return "LEI";
            case OpCode::GTI:       return "GTI";
            case OpCode::GEI:       return "GEI";
            case OpCode::ADDI:      return "ADDI";
            case OpCode::ADD:       return "ADD";
            case OpCode::SUB:       return "SUB";
            case OpCode::MUL:       return "MUL";
            case OpCode::DIV:       return "DIV";
            case OpCode::IDIV:      return "IDIV";
            case OpCode::MOD:       return "MOD";
            case OpCode::POW:       return "POW";
            case OpCode::BAND:      return "BAND";
            case OpCode::BOR:       return "BOR";
            case OpCode::BXOR:      return "BXOR";
            case OpCode::SHL:       return "SHL";
            case OpCode::SHR:       return "SHR";
            case OpCode::UNM:       return "UNM";
            case OpCode::BNOT:      return "BNOT";
            case OpCode::NOT:       return "NOT";
            case OpCode::LEN:       return "LEN";
            case OpCode::CONCAT:    return "CONCAT";
            case OpCode::FORPREP:   return "FORPREP";
            case OpCode::FORLOOP:   return "FORLOOP";
            case OpCode::TFORCALL:  return "TFORCALL";
            case OpCode::TFORLOOP:  return "TFORLOOP";
            case OpCode::EXTRAARG:  return "EXTRAARG";
            case OpCode::TBC:       return "TBC";
            case OpCode::MOVEOPEN:  return "MOVEOPEN";
            case OpCode::COUNT:     break;
            }
            return "?";
        }

        constexpr InstructionFormat opcode_format(OpCode op) noexcept
        {
            switch (op) {
            case OpCode::LOADK:
            case OpCode::NEWTABLE:
            case OpCode::CLOSURE:
            case OpCode::SETTOP:
                return InstructionFormat::ABx;
            case OpCode::FORPREP:
            case OpCode::FORLOOP:
            case OpCode::TFORLOOP:
                return InstructionFormat::AsBx;
            case OpCode::EXTRAARG:
                return InstructionFormat::Ax;
            case OpCode::JMP:
                return InstructionFormat::J;
            default:
                return InstructionFormat::ABC;
            }
        }

        constexpr std::uint32_t get_op(Instruction ins) noexcept
        {
            return ins & kOpCodeMask;
        }

        constexpr std::uint32_t get_a(Instruction ins) noexcept
        {
            return (ins >> kAShift) & kField8Mask;
        }

        constexpr bool get_k(Instruction ins) noexcept
        {
            return ((ins >> kKShift) & 1u) != 0;
        }

        constexpr std::uint32_t get_b(Instruction ins) noexcept
        {
            return (ins >> kBShift) & kField8Mask;
        }

        constexpr std::uint32_t get_c(Instruction ins) noexcept
        {
            return (ins >> kCShift) & kField8Mask;
        }

        constexpr std::uint32_t get_bx(Instruction ins) noexcept
        {
            return (ins >> kBxShift) & kMaxBx;
        }

        constexpr std::int32_t get_sbx(Instruction ins) noexcept
        {
            return static_cast<std::int32_t>(get_bx(ins)) - kOffsetSBx;
        }

        constexpr std::uint32_t get_ax(Instruction ins) noexcept
        {
            return (ins >> kAxShift) & kMaxAx;
        }

        constexpr std::int32_t get_sj(Instruction ins) noexcept
        {
            const std::uint32_t raw = (ins >> kAxShift) & kSJMask;
            if ((raw & (1u << 24)) != 0)
                return static_cast<std::int32_t>(raw) - (1 << 25);
            return static_cast<std::int32_t>(raw);
        }

        constexpr std::optional<Instruction> try_encode_abc(
            OpCode op, std::uint32_t a, std::uint32_t b, std::uint32_t c,
            bool k = false) noexcept
        {
            if (opcode_format(op) != InstructionFormat::ABC ||
                a > kField8Mask || b > kField8Mask || c > kField8Mask)
                return std::nullopt;
            return static_cast<Instruction>(
                static_cast<std::uint32_t>(op) |
                (a << kAShift) | (static_cast<std::uint32_t>(k) << kKShift) |
                (b << kBShift) | (c << kCShift));
        }

        constexpr std::optional<Instruction> try_encode_abx(
            OpCode op, std::uint32_t a, std::uint32_t bx) noexcept
        {
            if (opcode_format(op) != InstructionFormat::ABx ||
                a > kField8Mask || bx > kMaxBx)
                return std::nullopt;
            return static_cast<Instruction>(
                static_cast<std::uint32_t>(op) | (a << kAShift) | (bx << kBxShift));
        }

        constexpr std::optional<Instruction> try_encode_asbx(
            OpCode op, std::uint32_t a, std::int32_t sbx) noexcept
        {
            if (opcode_format(op) != InstructionFormat::AsBx ||
                a > kField8Mask || sbx < -kOffsetSBx || sbx > kOffsetSBx)
                return std::nullopt;
            const auto biased = static_cast<std::uint32_t>(sbx + kOffsetSBx);
            return static_cast<Instruction>(
                static_cast<std::uint32_t>(op) | (a << kAShift) | (biased << kBxShift));
        }

        constexpr std::optional<Instruction> try_encode_ax(
            OpCode op, std::uint32_t ax) noexcept
        {
            if (opcode_format(op) != InstructionFormat::Ax || ax > kMaxAx)
                return std::nullopt;
            return static_cast<Instruction>(
                static_cast<std::uint32_t>(op) | (ax << kAxShift));
        }

        constexpr std::optional<Instruction> try_encode_j(
            OpCode op, std::int32_t sj) noexcept
        {
            if (opcode_format(op) != InstructionFormat::J ||
                sj < kMinSJ || sj > kMaxSJ)
                return std::nullopt;
            const auto raw = static_cast<std::uint32_t>(sj) & kSJMask;
            return static_cast<Instruction>(
                static_cast<std::uint32_t>(op) | (raw << kAxShift));
        }

        constexpr Instruction encode_abc(
            OpCode op, std::uint32_t a, std::uint32_t b, std::uint32_t c,
            bool k = false)
        {
            const auto ins = try_encode_abc(op, a, b, c, k);
            if (!ins)
                throw std::invalid_argument("bytecode ABC operand out of range");
            return *ins;
        }

        constexpr Instruction encode_abx(
            OpCode op, std::uint32_t a, std::uint32_t bx)
        {
            const auto ins = try_encode_abx(op, a, bx);
            if (!ins)
                throw std::invalid_argument("bytecode ABx operand out of range");
            return *ins;
        }

        constexpr Instruction encode_asbx(
            OpCode op, std::uint32_t a, std::int32_t sbx)
        {
            const auto ins = try_encode_asbx(op, a, sbx);
            if (!ins)
                throw std::invalid_argument("bytecode AsBx operand out of range");
            return *ins;
        }

        constexpr Instruction encode_ax(OpCode op, std::uint32_t ax)
        {
            const auto ins = try_encode_ax(op, ax);
            if (!ins)
                throw std::invalid_argument("bytecode Ax operand out of range");
            return *ins;
        }

        constexpr Instruction encode_j(OpCode op, std::int32_t sj)
        {
            const auto ins = try_encode_j(op, sj);
            if (!ins)
                throw std::invalid_argument("bytecode J operand out of range");
            return *ins;
        }

        // Jump target is relative to the instruction AFTER the jump (pc + 1).
        constexpr std::optional<std::uint32_t> jump_target(
            std::uint32_t pc, std::int64_t offset, std::uint64_t code_size) noexcept
        {
            const std::int64_t next = static_cast<std::int64_t>(pc) + 1;
            const std::int64_t target = next + offset;
            if (target < 0 || static_cast<std::uint64_t>(target) >= code_size)
                return std::nullopt;
            return static_cast<std::uint32_t>(target);
        }
    }
}
