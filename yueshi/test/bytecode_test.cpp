#include <cstdint>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "doctest.h"

#include "lua/bytecode.h"

using namespace ys::lua;

TEST_CASE("bytecode: opcode table names and formats are complete and unique")
{
    std::set<std::string_view> names;
    for (std::uint32_t i = 0; i < static_cast<std::uint32_t>(OpCode::COUNT); ++i) {
        REQUIRE(is_valid_opcode(i));
        const auto op = to_opcode(i);
        const auto name = opcode_name(op);
        CHECK(name != "?");
        CHECK_FALSE(name.empty());
        CHECK(names.insert(name).second);
        switch (op) {
        case OpCode::LOADK:
        case OpCode::NEWTABLE:
        case OpCode::CLOSURE:
        case OpCode::SETTOP:
            CHECK(opcode_format(op) == InstructionFormat::ABx);
            break;
        case OpCode::FORPREP:
        case OpCode::FORLOOP:
        case OpCode::TFORLOOP:
            CHECK(opcode_format(op) == InstructionFormat::AsBx);
            break;
        case OpCode::EXTRAARG:
            CHECK(opcode_format(op) == InstructionFormat::Ax);
            break;
        case OpCode::JMP:
            CHECK(opcode_format(op) == InstructionFormat::J);
            break;
        default:
            CHECK(opcode_format(op) == InstructionFormat::ABC);
            break;
        }
    }
    CHECK_FALSE(is_valid_opcode(static_cast<std::uint32_t>(OpCode::COUNT)));
    CHECK_FALSE(is_valid_opcode(127));
    CHECK_FALSE(is_valid_opcode(128));
}

TEST_CASE("bytecode: iABC field positions and roundtrip")
{
    // Frozen layout: op[6:0], A[14:7], k[15], B[23:16], C[31:24].
    const Instruction ins = encode_abc(OpCode::MOVE, 0x12, 0x34, 0x56, true);
    CHECK(ins == 0x56348900u);
    CHECK(get_op(ins) == static_cast<std::uint32_t>(OpCode::MOVE));
    CHECK(get_a(ins) == 0x12u);
    CHECK(get_b(ins) == 0x34u);
    CHECK(get_c(ins) == 0x56u);
    CHECK(get_k(ins));

    for (std::uint32_t a : {0u, 1u, 127u, 254u, 255u}) {
        for (std::uint32_t b : {0u, 1u, 128u, 255u}) {
            for (std::uint32_t c : {0u, 42u, 255u}) {
                for (bool k : {false, true}) {
                    const auto e = try_encode_abc(OpCode::GETTABLE, a, b, c, k);
                    REQUIRE(e.has_value());
                    CHECK(get_a(*e) == a);
                    CHECK(get_b(*e) == b);
                    CHECK(get_c(*e) == c);
                    CHECK(get_k(*e) == k);
                }
            }
        }
    }

    CHECK_FALSE(try_encode_abc(OpCode::MOVE, 256, 0, 0).has_value());
    CHECK_FALSE(try_encode_abc(OpCode::MOVE, 0, 256, 0).has_value());
    CHECK_FALSE(try_encode_abc(OpCode::MOVE, 0, 0, 256).has_value());
    CHECK_FALSE(try_encode_abc(OpCode::LOADK, 0, 0, 0).has_value());
    CHECK_THROWS_AS(encode_abc(OpCode::MOVE, 256, 0, 0), std::invalid_argument);
}

TEST_CASE("bytecode: iABx and iAsBx boundaries and roundtrip")
{
    const auto abx = encode_abx(OpCode::LOADK, 254, kMaxBx);
    CHECK(get_op(abx) == static_cast<std::uint32_t>(OpCode::LOADK));
    CHECK(get_a(abx) == 254u);
    CHECK(get_bx(abx) == kMaxBx);
    CHECK_FALSE(try_encode_abx(OpCode::LOADK, 0, kMaxBx + 1).has_value());
    CHECK(try_encode_abx(OpCode::LOADK, 255, 0).has_value());
    CHECK_FALSE(try_encode_abx(OpCode::LOADK, 256, 0).has_value());
    CHECK_FALSE(try_encode_abx(OpCode::MOVE, 0, 0).has_value());

    for (std::int32_t v : {-kOffsetSBx, -1, 0, 1, kOffsetSBx}) {
        const auto asbx = encode_asbx(OpCode::FORLOOP, 3, v);
        CHECK(get_a(asbx) == 3u);
        CHECK(get_sbx(asbx) == v);
    }
    CHECK_FALSE(try_encode_asbx(OpCode::FORLOOP, 0, -kOffsetSBx - 1).has_value());
    CHECK_FALSE(try_encode_asbx(OpCode::FORLOOP, 0, kOffsetSBx + 1).has_value());
}

TEST_CASE("bytecode: iAx and isJ boundaries and signed jump targets")
{
    const auto ax = encode_ax(OpCode::EXTRAARG, kMaxAx);
    CHECK(get_op(ax) == static_cast<std::uint32_t>(OpCode::EXTRAARG));
    CHECK(get_ax(ax) == kMaxAx);
    CHECK_FALSE(try_encode_ax(OpCode::EXTRAARG, kMaxAx + 1).has_value());

    for (std::int32_t v : {kMinSJ, kMinSJ + 1, -1, 0, 1, kMaxSJ}) {
        const auto j = encode_j(OpCode::JMP, v);
        CHECK(get_sj(j) == v);
        CHECK(get_op(j) == static_cast<std::uint32_t>(OpCode::JMP));
    }
    CHECK_FALSE(try_encode_j(OpCode::JMP, kMinSJ - 1).has_value());
    CHECK_FALSE(try_encode_j(OpCode::JMP, kMaxSJ + 1).has_value());

    CHECK(jump_target(5, -6, 10) == 0u);
    CHECK(jump_target(5, 0, 10) == 6u);
    CHECK(jump_target(5, 3, 10) == 9u);
    CHECK_FALSE(jump_target(5, -7, 10).has_value());
    CHECK_FALSE(jump_target(5, 4, 10).has_value());
    CHECK(jump_target(5, 4, 11) == 10u);
}

TEST_CASE("bytecode: debug metadata defaults and constants")
{
    const UpvalueDesc uv;
    CHECK(uv.name == kNoDebugName);
    CHECK(uv.index == 0u);
    CHECK_FALSE(uv.in_parent_stack);
    CHECK_FALSE(uv.is_const);

    const LocalDebug loc;
    CHECK(loc.name == kNoDebugName);
    CHECK(loc.start_pc == 0u);
    CHECK(loc.end_pc == 0u);
    CHECK(loc.reg == 0u);

    CHECK(kMaxRegister == 254u);
    CHECK(kMaxStack == 255u);
    CHECK(kMaxParams == 255u);
    CHECK(kMaxUpvalues == 255u);
    CHECK(kSetListBatchSize == 50u);
    CHECK(kBytecodeFormatVersion == 1u);
    CHECK(kBytecodeIsaVersion == 1u);
}
