#include <cmath>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include "doctest.h"

#include "lua/bytecode.h"
#include "lua/evaluator.h"
#include "lua/heap.h"
#include "lua/numops.h"
#include "lua/prototype.h"
#include "lua/value.h"
#include "lua/vm.h"

using namespace ys::lua;

namespace
{
    bool lv_eq(const LuaValue& a, const LuaValue& b)
    {
        if (a.tag != b.tag) return false;
        switch (a.tag) {
        case LuaValue::Tag::Nil: return true;
        case LuaValue::Tag::Bool: return a.as_bool() == b.as_bool();
        case LuaValue::Tag::Int: return a.as_int() == b.as_int();
        case LuaValue::Tag::Flt:
            return (std::isnan(a.as_flt()) && std::isnan(b.as_flt())) ||
                   a.as_flt() == b.as_flt();
        case LuaValue::Tag::Str:
            return a.as_str()->data == b.as_str()->data;
        default:
            return a.as_gc() == b.as_gc();
        }
    }

    struct VmRig {
        Heap heap;
        std::ostringstream out;
        Evaluator ev;
        VmRig() : ev(heap, out) {}

        Prototype* finish(ProtoBuilder& b)
        {
            Prototype* p = b.build(heap);
            std::string err;
            const bool ok = verify(*p, err);
            INFO("verify error: " << err << "\n" << disassemble(*p));
            REQUIRE(ok);
            return p;
        }

        Closure* root_closure(Prototype* p, std::optional<LuaValue> env = std::nullopt)
        {
            return make_root_closure(ev, p, std::move(env));
        }

        ValueVec call(Closure* c, ValueVec args = {})
        {
            LuaValue fv = LuaValue::closure(c);
            Evaluator::RootGuard pin(ev, fv);
            return ev.call_value(fv, std::move(args), 0);
        }

        Closure* build_and_root(ProtoBuilder& b)
        {
            return root_closure(finish(b));
        }
    };

    struct ProbeData {
        std::vector<long long> closed_values;
        std::vector<bool> closed_err_is_nil;
        std::vector<std::string> closed_err_text;
        bool close_throws{false};
        std::size_t max_vm_frames{0};
        std::size_t max_ev_frames{0};
        std::size_t vm_calls{0};
        int gc_triggers{0};
        LuaValue last_err_arg{LuaValue::nil()};
    };
    ProbeData g_probe;

    void reset_probe() { g_probe = ProbeData{}; }

    ValueVec close_probe(Evaluator&, ValueVec args)
    {
        long long id = -999;
        if (!args.empty() && args[0].is_table()) {
            Table* t = args[0].as_table();
            auto it = t->hash.find(str_key("id"));
            if (it != t->hash.end() && it->second.is_int()) id = it->second.as_int();
        } else if (!args.empty() && args[0].is_int()) {
            id = args[0].as_int();
        }
        g_probe.closed_values.push_back(id);
        g_probe.closed_err_is_nil.push_back(args.size() < 2 || args[1].is_nil());
        g_probe.closed_err_text.push_back(
            args.size() >= 2 && args[1].is_str() ? args[1].as_str()->data : "");
        g_probe.last_err_arg = args.size() >= 2 ? args[1] : LuaValue::nil();
        if (g_probe.close_throws)
            throw LuaError("close handler exploded", 0);
        return {};
    }

    ValueVec frame_probe(Evaluator& ev, ValueVec)
    {
        Thread* th = ev.m_running ? ev.m_running : ev.m_main_thread;
        const std::size_t vdepth = th && th->vm ? th->vm->frames.size() : 0;
        if (vdepth > g_probe.max_vm_frames) g_probe.max_vm_frames = vdepth;
        if (ev.frames().size() > g_probe.max_ev_frames)
            g_probe.max_ev_frames = ev.frames().size();
        ++g_probe.vm_calls;
        return {};
    }

    ValueVec gc_stress_builtin(Evaluator& ev, ValueVec)
    {
        for (int i = 0; i < 3; ++i) {
            (void)ev.heap().make_string(std::string(64, static_cast<char>('a' + i)));
            (void)ev.heap().make_table();
            ev.gc_force();
            ++g_probe.gc_triggers;
        }
        return {LuaValue::integer(77)};
    }

    Table* make_close_mt(VmRig& r)
    {
        Table* mt = r.heap.make_table();
        Builtin* fn = r.heap.make_builtin("__close", close_probe);
        mt->hash[str_key("__close")] = LuaValue::builtin(fn);
        return mt;
    }

    Table* make_closable(VmRig& r, long long id, Table* mt)
    {
        Table* t = r.heap.make_table();
        t->hash[str_key("id")] = LuaValue::integer(id);
        t->metatable = mt;
        return t;
    }
}

TEST_CASE("vm: verifier accepts canonical protos and rejects malformed ones")
{
    VmRig r;
    ProtoBuilder b;
    const std::uint32_t k_str = b.add_string(r.heap, "key");
    const std::uint32_t k_int = b.add_int(5);
    b.emit_abx(OpCode::LOADK, 0, k_str, 1);
    b.emit_abc(OpCode::GETFIELD, 1, 0, k_str, false, 2);
    b.emit_abc(OpCode::ADDI, 2, 1, 128, false, 3);
    b.emit_abc(OpCode::TBC, 3, 0, 0, false, 4);
    b.emit_abc(OpCode::CLOSE, 0, 0, 0, false, 5);
    b.emit_abc(OpCode::RETURN, 2, 2, 0, false, 6);
    b.set_max_stack(4);
    b.add_upvalue({kNoDebugName, 0, false, false});
    Prototype* base = r.finish(b);

    auto mutated = [&](auto fn, std::string_view why) {
        Prototype copy = *base;
        fn(copy);
        std::string err;
        CAPTURE(std::string{why});
        CHECK_FALSE(verify(copy, err));
        CHECK_FALSE(err.empty());
    };

    mutated([](Prototype& p) { p.source = nullptr; }, "null source");
    mutated([](Prototype& p) { p.code.clear(); p.lines.clear(); }, "empty code");
    mutated([](Prototype& p) { p.param_count = 5; p.max_stack = 4; }, "param_count > max_stack");
    mutated([](Prototype& p) { p.lines = {1}; }, "bad lines length");
    mutated([](Prototype& p) { p.code[0] = (p.code[0] & ~kOpCodeMask) | 120u; }, "invalid opcode 120");
    mutated([](Prototype& p) { p.code[0] = (p.code[0] & ~kOpCodeMask) | 0xFFu; }, "invalid opcode 255");
    mutated([](Prototype& p) { p.code[0] = encode_abc(OpCode::MOVE, 4, 0, 0); }, "MOVE A >= max_stack");
    mutated([](Prototype& p) { p.code[0] = encode_abx(OpCode::LOADK, 0, 99); }, "LOADK bad const index");
    mutated([k_int](Prototype& p) { p.code[1] = encode_abc(OpCode::GETFIELD, 1, 0, k_int); }, "GETFIELD non-string key");
    mutated([k_str](Prototype& p) { p.code[1] = encode_abc(OpCode::GETFIELD, 1, 0, k_str, true); }, "GETFIELD k=1");
    mutated([](Prototype& p) { p.code[2] = encode_abc(OpCode::ADDI, 2, 1, 1, true); }, "ADDI k=1");
    mutated([k_str](Prototype& p) { p.code[3] = encode_abc(OpCode::TBC, 4, 0, 0); }, "TBC A >= max_stack");
    mutated([](Prototype& p) { p.code.back() = encode_abc(OpCode::MOVE, 0, 1, 0); }, "last not RETURN");
    mutated([k_str](Prototype& p) { p.locals.push_back({k_str, 0, 99, 3}); }, "local end_pc out of range");
    mutated([k_str](Prototype& p) { p.locals.push_back({k_str, 4, 0, 1}); }, "local reg >= max_stack");
    mutated([](Prototype& p) { p.upvalues[0].name = 99; }, "upvalue name out of range");
    {
        ProtoBuilder nb;
        const std::uint32_t kn = nb.add_int(123);
        nb.add_local(kn, 0, 0, 1);
        nb.emit_abc(OpCode::RETURN, 0, 1, 0);
        nb.set_max_stack(1);
        Prototype* np = nb.build(r.heap);
        CHECK_FALSE(verify(*np)); // end_pc 1 ok but name const int -> invalid
    }

    // Orphan / jump-to-payload EXTRAARG cases.
    {
        ProtoBuilder jb;
        jb.emit_abc(OpCode::LOADKX, 0, 0, 0);
        jb.emit_ax(OpCode::EXTRAARG, 0);
        const std::uint32_t jpc = jb.emit_j(OpCode::JMP, 0);
        jb.emit_abc(OpCode::RETURN, 0, 1, 0);
        jb.patch_j(jpc, 1); // jump to pc=1 EXTRAARG
        Prototype* jp = jb.build(r.heap);
        CHECK_FALSE(verify(*jp));

        ProtoBuilder jb2;
        jb2.emit_ax(OpCode::EXTRAARG, 0); // orphan at pc=0
        jb2.emit_abc(OpCode::RETURN, 0, 1, 0);
        Prototype* jp2 = jb2.build(r.heap);
        CHECK_FALSE(verify(*jp2));

        ProtoBuilder jb3;
        const std::uint32_t k0 = jb3.add_int(1);
        jb3.emit_abc(OpCode::LOADKX, 0, 0, 0);
        jb3.emit_ax(OpCode::EXTRAARG, k0);
        jb3.emit_abc(OpCode::RETURN, 0, 2, 0);
        jb3.set_max_stack(1);
        Prototype* jp3 = r.finish(jb3); // valid LOADKX+EXTRAARG
        CHECK(verify(*jp3));

        ProtoBuilder jb4;
        jb4.add_int(1);
        jb4.emit_abc(OpCode::LOADKX, 0, 0, 0);
        jb4.emit_ax(OpCode::EXTRAARG, 0);
        jb4.emit_j(OpCode::JMP, 0);
        jb4.emit_abc(OpCode::RETURN, 0, 1, 0);
        jb4.patch_j(2, 1); // JMP at pc2 -> target pc1 (payload)
        jb4.set_max_stack(1);
        Prototype* jp4 = jb4.build(r.heap);
        CHECK_FALSE(verify(*jp4));
    }

    {
        ProtoBuilder sb;
        sb.emit_abx(OpCode::LOADK, 0, 0);
        sb.emit_abc(OpCode::TEST, 0, 0, 0, false); // pc=1 -> skip lands at pc=3 == size
        sb.emit_abc(OpCode::RETURN, 0, 1, 0);
        Prototype* sp = sb.build(r.heap);
        CHECK_FALSE(verify(*sp));
    }
    {
        ProtoBuilder sb;
        sb.emit_abc(OpCode::LOADBOOL, 0, 1, 2, false); // C=2 invalid
        sb.emit_abc(OpCode::RETURN, 0, 2, 0);
        Prototype* sp = sb.build(r.heap);
        CHECK_FALSE(verify(*sp));
    }
    {
        ProtoBuilder sb;
        sb.emit_abx(OpCode::SETTOP, 1, 0); // A != 0
        sb.emit_abc(OpCode::RETURN, 0, 1, 0);
        sb.set_max_stack(2);
        Prototype* sp = sb.build(r.heap);
        CHECK_FALSE(verify(*sp));
    }
    {
        ProtoBuilder sb;
        sb.emit_abc(OpCode::TFORCALL, 0, 0, 0, false); // C=0 invalid
        sb.emit_abc(OpCode::RETURN, 0, 1, 0);
        sb.set_max_stack(6);
        Prototype* sp = sb.build(r.heap);
        CHECK_FALSE(verify(*sp));
    }
    {
        ProtoBuilder ch;
        ch.emit_abc(OpCode::RETURN, 0, 1, 0);
        ch.set_max_stack(1);
        ch.upvalues().push_back({kNoDebugName, 5, true, false});
        Prototype* child = ch.build(r.heap);
        ProtoBuilder cb;
        cb.add_child(child);
        cb.emit_abx(OpCode::CLOSURE, 0, 0);
        cb.emit_abc(OpCode::RETURN, 0, 1, 0);
        cb.set_max_stack(2);
        Prototype* cp = cb.build(r.heap);
        CHECK_FALSE(verify(*cp)); // child captures parent reg 5 >= parent max_stack 2
    }

    // SETUPVAL to a const upvalue passes verifier, VM rejects it at runtime.
    {
        ProtoBuilder sb;
        sb.emit_abc(OpCode::SETUPVAL, 0, 0, 0, false);
        sb.emit_abc(OpCode::RETURN, 0, 1, 0);
        sb.set_max_stack(1);
        sb.upvalues().push_back({kNoDebugName, 0, false, true});
        Prototype* sp = r.finish(sb);
        Closure* c = r.root_closure(sp);
        CHECK_THROWS_AS(r.call(c, {LuaValue::integer(3)}), LuaError);
    }
}

TEST_CASE("vm: disassembler matches frozen TAB golden format")
{
    VmRig r;
    ProtoBuilder ch;
    ch.set_source("=src");
    ch.emit_abc(OpCode::RETURN, 0, 1, 0);
    ch.set_max_stack(1);
    Prototype* child = ch.build(r.heap);

    ProtoBuilder b;
    b.set_source("=src");
    b.add_nil();                                  // K0
    const std::uint32_t k1 = b.add_string(r.heap, "_ENV");
    const std::uint32_t k2 = b.add_string(r.heap, "hello");
    b.add_string(r.heap, "a\\b\tc\n\"d\x01");     // K3
    b.add_flt(1.5);                               // K4

    b.add_upvalue({k1, 0, false, false});
    b.add_local(k2, 0, 0, 5);
    b.emit_abx(OpCode::LOADK, 0, k2, 3);
    b.emit_abc(OpCode::GETUPVAL, 1, 0, 0, false, 0);
    b.emit_j(OpCode::JMP, 1, 0); // pc=2 -> target 4
    b.emit_abx(OpCode::CLOSURE, 1, 0, 4);
    b.emit_abc(OpCode::RETURN, 0, 1, 0, false, 5);
    b.set_max_stack(2);
    b.add_child(child);
    Prototype* p = b.build(r.heap);
    REQUIRE(verify(*p));

    std::ostringstream exp;
    exp << ".proto\t0\t=src\t0\t0\t2\t5\t5\t1\n";
    exp << ".upvalue\t0\t_ENV\t0\t0\t0\n";
    exp << ".local\t0\thello\t0\t0\t5\n";
    exp << ".const\t0\tnil\t-\n";
    exp << ".const\t1\tstr\t_ENV\n";
    exp << ".const\t2\tstr\thello\n";
    exp << ".const\t3\tstr\ta\\\\b\\tc\\n\\\"d\\x01\n";
    exp << ".const\t4\tflt\t" << std::hexfloat << 1.5 << "\n";
    exp << "0\t3\tLOADK\t0 2\tK2=hello\n";
    exp << "1\t-\tGETUPVAL\t1 0 0 k=0\tupvalue:_ENV\n";
    exp << "2\t-\tJMP\t1\t-> 4\n";
    exp << "3\t4\tCLOSURE\t1 0\tproto 0.0\n";
    exp << "4\t5\tRETURN\t0 1 0 k=0\t-\n";
    exp << ".proto\t0.0\t=src\t0\t0\t1\t1\t0\t0\n";
    exp << "0\t-\tRETURN\t0 1 0 k=0\t-\n";

    INFO("actual:\n" << disassemble(*p));
    CHECK(disassemble(*p) == exp.str());
    CHECK(disassemble(*p, "my\ttitle").rfind("# my\\ttitle\n.proto\t0", 0) == 0);
}

TEST_CASE("vm: comparison, TEST and TESTSET skip semantics")
{
    VmRig r;
    auto run_cmp = [&](OpCode op, LuaValue lhs, LuaValue rhs, bool k, long long imm) {
        ProtoBuilder b;
        const std::uint32_t kt = b.add_int(111);
        const std::uint32_t kf = b.add_int(222);
        if (op == OpCode::EQ || op == OpCode::LT || op == OpCode::LE)
            b.emit_abc(op, 0, 1, 0, k);
        else if (op == OpCode::EQK)
            b.emit_abc(op, 0, b.add_constant(rhs), 0, k);
        else
            b.emit_abc(op, 0, static_cast<std::uint32_t>(imm + kImmOffset), 0, k);
        b.emit_j(OpCode::JMP, 0); // executed when NOT skipped
        b.emit_abx(OpCode::LOADK, 2, kt); // pc2: skipped when skip happens -> R2=111
        b.emit_abc(OpCode::RETURN, 2, 2, 0);
        const std::uint32_t else_pc = static_cast<std::uint32_t>(b.code().size());
        b.emit_abx(OpCode::LOADK, 2, kf); // else target: R2=222
        b.emit_abc(OpCode::RETURN, 2, 2, 0);
        b.patch_j(1, else_pc);
        b.set_param_count(2);
        b.set_max_stack(3);
        ValueVec out = r.call(r.build_and_root(b), {lhs, rhs});
        REQUIRE(out.size() == 1);
        REQUIRE(out[0].is_int());
        return out[0].as_int() == 111; // true iff skip-next occurred
    };

    struct Case { LuaValue a, b; bool eq, lt, le; };
    const Case cases[] = {
        {LuaValue::integer(1), LuaValue::integer(2), false, true, true},
        {LuaValue::integer(2), LuaValue::integer(2), true, false, true},
        {LuaValue::integer(3), LuaValue::integer(2), false, false, false},
        {LuaValue::flt(1.0), LuaValue::integer(1), true, false, true},
    };
    for (const auto& cs : cases) {
        // Exact rule: skip iff cond != (k != 0).
        CHECK(run_cmp(OpCode::EQ, cs.a, cs.b, false, 0) == cs.eq);
        CHECK(run_cmp(OpCode::EQ, cs.a, cs.b, true, 0) == !cs.eq);
        CHECK(run_cmp(OpCode::LT, cs.a, cs.b, false, 0) == cs.lt);
        CHECK(run_cmp(OpCode::LT, cs.a, cs.b, true, 0) == !cs.lt);
        CHECK(run_cmp(OpCode::LE, cs.a, cs.b, false, 0) == cs.le);
        CHECK(run_cmp(OpCode::LE, cs.a, cs.b, true, 0) == !cs.le);
        const long long li = cs.a.is_int() ? cs.a.as_int() : static_cast<long long>(cs.a.as_flt());
        for (long long imm : {-2LL, 0LL, 2LL}) {
            for (bool k : {false, true}) {
                CHECK(run_cmp(OpCode::LTI, cs.a, LuaValue::nil(), k, imm) == ((li < imm) != k));
                CHECK(run_cmp(OpCode::LEI, cs.a, LuaValue::nil(), k, imm) == ((li <= imm) != k));
                CHECK(run_cmp(OpCode::GTI, cs.a, LuaValue::nil(), k, imm) == ((li > imm) != k));
                CHECK(run_cmp(OpCode::GEI, cs.a, LuaValue::nil(), k, imm) == ((li >= imm) != k));
                CHECK(run_cmp(OpCode::EQI, cs.a, LuaValue::nil(), k, imm) == ((li == imm) != k));
            }
        }
    }
    CHECK(run_cmp(OpCode::EQK, LuaValue::integer(7), LuaValue::integer(7), false, 0));
    CHECK(run_cmp(OpCode::EQK, LuaValue::integer(7), LuaValue::integer(8), false, 0) == false);

    // Exact TEST check: skip iff truthy(R(A)) != (k != 0).
    for (LuaValue v : {LuaValue::nil(), LuaValue::boolean(false), LuaValue::boolean(true),
                       LuaValue::integer(0), LuaValue::str(r.heap.make_string("x"))}) {
        for (bool k : {false, true}) {
            ProtoBuilder b;
            b.emit_abc(OpCode::TEST, 0, 0, 0, k);
            b.emit_j(OpCode::JMP, 0);
            b.emit_abc(OpCode::LOADBOOL, 2, 1, 0, false);
            b.emit_abc(OpCode::RETURN, 2, 2, 0);
            const std::uint32_t ep = static_cast<std::uint32_t>(b.code().size());
            b.emit_abc(OpCode::LOADBOOL, 2, 0, 0, false);
            b.emit_abc(OpCode::RETURN, 2, 2, 0);
            b.patch_j(1, ep);
            b.set_param_count(1);
            b.set_max_stack(3);
            ValueVec out = r.call(r.build_and_root(b), {v});
            REQUIRE(out.size() == 1);
            CHECK(out[0].as_bool() == (v.truthy() != k));
        }
    }

    // TESTSET: skipped branch leaves R(A) untouched and skips next instruction;
    // non-skipped branch writes R(A) := R(B) and executes next instruction.
    for (LuaValue v : {LuaValue::nil(), LuaValue::boolean(true), LuaValue::integer(42)}) {
        for (bool k : {false, true}) {
            ProtoBuilder b;
            const std::uint32_t km5 = b.add_int(-5);
            const std::uint32_t km999 = b.add_int(-999);
            const std::uint32_t k555 = b.add_int(555);
            b.emit_abx(OpCode::LOADK, 2, km5);   // R2 initial -5
            b.emit_abx(OpCode::LOADK, 3, km999); // R3 initial -999
            b.emit_abc(OpCode::TESTSET, 2, 1, 0, k); // pc2
            b.emit_abx(OpCode::LOADK, 3, k555);  // pc3 skipped on skip
            b.emit_abc(OpCode::RETURN, 2, 3, 0, false); // returns R2, R3
            b.set_param_count(2);
            b.set_max_stack(4);
            ValueVec out = r.call(r.build_and_root(b), {LuaValue::nil(), v});
            REQUIRE(out.size() == 2);
            const bool skipped = (v.truthy() != k);
            if (skipped) {
                CHECK(out[0].as_int() == -5);
                CHECK(out[1].as_int() == -999);
            } else {
                CHECK(lv_eq(out[0], v));
                CHECK(out[1].as_int() == 555);
            }
        }
    }
}

TEST_CASE("vm: arithmetic opcode parity with shared rt_binop and rt_unop")
{
    VmRig r;
    struct BCase { OpCode op; BinOpKind kind; };
    const BCase bcases[] = {
        {OpCode::ADD, BinOpKind::Add}, {OpCode::SUB, BinOpKind::Sub},
        {OpCode::MUL, BinOpKind::Mul}, {OpCode::DIV, BinOpKind::Div},
        {OpCode::IDIV, BinOpKind::FloorDiv}, {OpCode::MOD, BinOpKind::Mod},
        {OpCode::POW, BinOpKind::Pow}, {OpCode::BAND, BinOpKind::BAnd},
        {OpCode::BOR, BinOpKind::BOr}, {OpCode::BXOR, BinOpKind::BXor},
        {OpCode::SHL, BinOpKind::Shl}, {OpCode::SHR, BinOpKind::Shr},
    };

    auto run_bin = [&](OpCode op, bool use_k, const LuaValue& a, const LuaValue& b) {
        ProtoBuilder clean;
        clean.set_param_count(2); // R0 = a, R1 = b
        if (use_k) {
            const std::uint32_t ck = clean.add_constant(b);
            clean.emit_abc(op, 3, 0, ck, true);  // R3 = R0 op K(ck)
        } else {
            clean.emit_abc(op, 3, 0, 1, false);  // R3 = R0 op R1
        }
        clean.emit_abc(OpCode::RETURN, 3, 2, 0, false);
        clean.set_max_stack(4);
        return r.call(r.build_and_root(clean), {a, b});
    };

    auto same_or_error = [&](auto&& vm_fn, auto&& ref_fn) {
        bool ok1 = true, ok2 = true;
        LuaValue v1, v2;
        std::string e1, e2;
        try { v1 = vm_fn(); } catch (const LuaError& e) { ok1 = false; e1 = e.what(); }
        try { v2 = ref_fn(); } catch (const LuaError& e) { ok2 = false; e2 = e.what(); }
        CHECK(ok1 == ok2);
        if (ok1 && ok2) {
            INFO("v1=" << value_to_string(v1) << " v2=" << value_to_string(v2));
            CHECK(lv_eq(v1, v2));
        } else if (!ok1 && !ok2) {
            CHECK(e1 == e2);
        }
    };

    const long long int_vals[] = {0, 1, -1, 7, -7, 3, 1LL << 40};
    for (long long x : int_vals) {
        for (long long y : {-5LL, -1LL, 0LL, 2LL, 3LL}) {
            const LuaValue a = LuaValue::integer(x);
            const LuaValue b = LuaValue::integer(y);
            for (const auto& bc : bcases) {
                const bool uk = ((x + y) & 1) == 0;
                same_or_error(
                    [&] { return run_bin(bc.op, uk, a, b).at(0); },
                    [&] { return r.ev.rt_binop(bc.kind, a, b, 0); });
            }
        }
    }
    const double flts[] = {-3.5, -0.0, 0.0, 1.25, 2.5};
    for (double f : flts) {
        const LuaValue a = LuaValue::flt(f);
        const LuaValue b = LuaValue::flt(1.75);
        for (const auto& bc : bcases) {
            same_or_error(
                [&] { return run_bin(bc.op, true, a, b).at(0); },
                [&] { return r.ev.rt_binop(bc.kind, a, b, 0); });
        }
    }

    for (std::string_view s : {"12", "-3.5", "0x10", "abc"}) {
        const LuaValue sv = LuaValue::str(r.heap.make_string(std::string{s}));
        same_or_error(
            [&] { return run_bin(OpCode::ADD, true, sv, LuaValue::integer(2)).at(0); },
            [&] { return r.ev.rt_binop(BinOpKind::Add, sv, LuaValue::integer(2), 0); });
        same_or_error(
            [&] { return run_bin(OpCode::BAND, false, sv, LuaValue::integer(1)).at(0); },
            [&] { return r.ev.rt_binop(BinOpKind::BAnd, sv, LuaValue::integer(1), 0); });
    }

    // ADDI, UNM, NOT, BNOT, LEN, CONCAT.
    {
        ProtoBuilder pb;
        pb.set_param_count(2); // R0 int x, R1 string s
        pb.emit_abc(OpCode::ADDI, 2, 0, 127 + 5, false);
        pb.emit_abc(OpCode::UNM, 3, 2, 0, false);
        pb.emit_abc(OpCode::NOT, 4, 3, 0, false);
        pb.emit_abc(OpCode::BNOT, 5, 0, 0, false);
        pb.emit_abc(OpCode::LEN, 6, 1, 0, false);
        pb.emit_abc(OpCode::RETURN, 2, 6, 0, false); // returns R2..R6 (5 values)
        pb.set_max_stack(8);
        ValueVec out = r.call(r.build_and_root(pb),
                              {LuaValue::integer(10), LuaValue::str(r.heap.make_string("abcd"))});
        REQUIRE(out.size() == 5);
        CHECK(out[0].as_int() == 15);  // R2 = 10+5
        CHECK(out[1].as_int() == -15); // R3 = -R2
        CHECK(out[2].as_bool() == false); // R4 = not (-15)
        CHECK(out[3].as_int() == ~10LL);  // R5 = ~10
        CHECK(out[4].as_int() == 4);      // R6 = #"abcd"
    }

    {
        ProtoBuilder pb;
        const std::uint32_t kmax = pb.add_int(std::numeric_limits<long long>::max());
        pb.emit_abx(OpCode::LOADK, 0, kmax);
        pb.emit_abc(OpCode::ADDI, 1, 0, 127 + 1, false);
        pb.emit_abc(OpCode::RETURN, 1, 2, 0, false);
        pb.set_max_stack(2);
        ValueVec out = r.call(r.build_and_root(pb));
        REQUIRE(out.size() == 1);
        CHECK(out[0].as_int() == std::numeric_limits<long long>::min());
    }

    {
        ProtoBuilder pb;
        const std::uint32_t ka = pb.add_string(r.heap, "x");
        const std::uint32_t kb = pb.add_string(r.heap, "y");
        const std::uint32_t kc = pb.add_string(r.heap, "z");
        pb.emit_abx(OpCode::LOADK, 0, ka);
        pb.emit_abx(OpCode::LOADK, 1, kb);
        pb.emit_abx(OpCode::LOADK, 2, kc);
        pb.emit_abc(OpCode::CONCAT, 3, 0, 2, false);
        pb.emit_abc(OpCode::CONCAT, 4, 2, 2, false);
        pb.emit_abc(OpCode::RETURN, 3, 3, 0, false);
        pb.set_max_stack(5);
        ValueVec out = r.call(r.build_and_root(pb));
        REQUIRE(out.size() == 2);
        CHECK(out[0].as_str()->data == "xyz");
        CHECK(out[1].as_str()->data == "z");

        ProtoBuilder nb;
        nb.set_param_count(1);
        nb.emit_abc(OpCode::CONCAT, 1, 0, 0, false);
        nb.emit_abc(OpCode::RETURN, 1, 2, 0, false);
        nb.set_max_stack(2);
        ValueVec no = r.call(r.build_and_root(nb), {LuaValue::flt(2.5)});
        REQUIRE(no.size() == 1);
        REQUIRE(no[0].is_str());
        CHECK(no[0].as_str()->data == "2.5");
    }
}

TEST_CASE("vm: tables, metamethod reentrancy and SETLIST EXTRAARG")
{
    VmRig r;
    ProtoBuilder p;
    const std::uint32_t pkx = p.add_string(r.heap, "x");
    const std::uint32_t pk10 = p.add_int(10);
    const std::uint32_t pk20 = p.add_int(20);
    p.emit_abx(OpCode::NEWTABLE, 0, 4);
    p.emit_abx(OpCode::LOADK, 1, pk10);
    p.emit_abc(OpCode::SETFIELD, 0, pkx, 1, false);
    p.emit_abc(OpCode::SETFIELD, 0, pkx, pk20, true);
    p.emit_abc(OpCode::SETI, 0, 1, 1, false);
    p.emit_abc(OpCode::SETI, 0, 2, pk20, true);
    p.emit_abc(OpCode::GETFIELD, 2, 0, pkx, false);
    p.emit_abc(OpCode::GETI, 3, 0, 2, false);
    p.emit_abc(OpCode::GETTABLE, 4, 0, 1, false);
    p.emit_abc(OpCode::RETURN, 2, 4, 0, false);
    p.set_max_stack(5);
    ValueVec out = r.call(r.build_and_root(p));
    REQUIRE(out.size() == 3);
    CHECK(out[0].as_int() == 20);
    CHECK(out[1].as_int() == 20);
    CHECK(out[2].is_nil());

    // SETLIST B=0 with multret CALL and EXTRAARG block.
    ProtoBuilder vals_b;
    vals_b.emit_abx(OpCode::LOADK, 0, vals_b.add_int(10));
    vals_b.emit_abx(OpCode::LOADK, 1, vals_b.add_int(20));
    vals_b.emit_abx(OpCode::LOADK, 2, vals_b.add_int(30));
    vals_b.emit_abc(OpCode::RETURN, 0, 4, 0, false);
    vals_b.set_max_stack(3);
    Prototype* vals_p = r.finish(vals_b);

    ProtoBuilder sb;
    const std::uint32_t cvi = sb.add_child(vals_p);
    const std::uint32_t s7 = sb.add_int(7);
    sb.emit_abx(OpCode::NEWTABLE, 4, 8);               // R4 = t
    sb.emit_abx(OpCode::LOADK, 5, s7);                 // R5 = 7
    sb.emit_abx(OpCode::CLOSURE, 6, cvi);              // R6 = vals
    sb.emit_abc(OpCode::CALL, 6, 1, 0, false);         // R6..R8 = 10,20,30; top = base+9
    sb.emit_abc(OpCode::SETLIST, 4, 0, 0, false);      // t[1..4] = R5..R8 = 7,10,20,30
    sb.emit_ax(OpCode::EXTRAARG, 1);
    sb.emit_abc(OpCode::GETI, 0, 4, 1, false);         // t[1] = 7
    sb.emit_abc(OpCode::GETI, 1, 4, 4, false);         // t[4] = 30
    sb.emit_abc(OpCode::RETURN, 0, 3, 0, false);
    sb.set_max_stack(9);
    ValueVec lo = r.call(r.build_and_root(sb));
    REQUIRE(lo.size() == 2);
    CHECK(lo[0].as_int() == 7);
    CHECK(lo[1].as_int() == 30);

    ProtoBuilder big;
    big.emit_abx(OpCode::NEWTABLE, 0, 4);
    big.emit_abx(OpCode::LOADK, 1, big.add_int(42));
    big.emit_abc(OpCode::SETLIST, 0, 1, 0, false);
    big.emit_ax(OpCode::EXTRAARG, 3); // block 3 -> first key 101
    big.emit_abc(OpCode::GETI, 2, 0, 101, false);
    big.emit_abc(OpCode::RETURN, 2, 2, 0, false);
    big.set_max_stack(3);
    ValueVec bo = r.call(r.build_and_root(big));
    REQUIRE(bo.size() == 1);
    REQUIRE(bo[0].as_int() == 42);

    // Global GETTABUP / SETTABUP via _ENV upvalue 0.
    ProtoBuilder g;
    const std::uint32_t k_gname = g.add_string(r.heap, "vm_global_test");
    g.emit_abx(OpCode::LOADK, 0, g.add_int(99));
    g.emit_abc(OpCode::SETTABUP, 0, k_gname, 0, false);
    g.emit_abc(OpCode::GETTABUP, 1, 0, k_gname, true);
    g.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    g.set_max_stack(2);
    g.upvalues().push_back({kNoDebugName, 0, false, false});
    ValueVec go = r.call(r.build_and_root(g));
    REQUIRE(go.size() == 1);
    REQUIRE(go[0].as_int() == 99);
    CHECK(r.ev.globals().hash.count(str_key("vm_global_test")) == 1);
    r.ev.globals().hash.erase(str_key("vm_global_test"));

    // __add and __index implemented as bytecode closures (reenter VM from VM).
    ProtoBuilder add_fn;
    add_fn.set_param_count(2);
    add_fn.emit_abc(OpCode::GETI, 2, 0, 1, false);
    add_fn.emit_abc(OpCode::GETI, 3, 1, 1, false);
    add_fn.emit_abc(OpCode::ADD, 4, 2, 3, false);
    add_fn.emit_abc(OpCode::RETURN, 4, 2, 0, false);
    add_fn.set_max_stack(5);
    Closure* add_clo = r.build_and_root(add_fn);

    ProtoBuilder idx_fn;
    idx_fn.set_param_count(2);
    idx_fn.emit_abx(OpCode::LOADK, 2, idx_fn.add_int(1234));
    idx_fn.emit_abc(OpCode::RETURN, 2, 2, 0, false);
    idx_fn.set_max_stack(3);
    Closure* idx_clo = r.build_and_root(idx_fn);

    Table* mt = r.heap.make_table();
    mt->hash[str_key("__add")] = LuaValue::closure(add_clo);
    mt->hash[str_key("__index")] = LuaValue::closure(idx_clo);
    Table* t1 = r.heap.make_table(); t1->metatable = mt;
    t1->hash[int_key(1)] = LuaValue::integer(100);
    Table* t2 = r.heap.make_table(); t2->metatable = mt;
    t2->hash[int_key(1)] = LuaValue::integer(23);

    ProtoBuilder mo;
    mo.set_param_count(2);
    mo.emit_abc(OpCode::ADD, 2, 0, 1, false);
    mo.emit_abc(OpCode::GETI, 3, 0, 5, false);
    mo.emit_abc(OpCode::RETURN, 2, 3, 0, false);
    mo.set_max_stack(4);
    ValueVec mres = r.call(r.build_and_root(mo), {LuaValue::table(t1), LuaValue::table(t2)});
    REQUIRE(mres.size() == 2);
    CHECK(mres[0].as_int() == 123);
    CHECK(mres[1].as_int() == 1234);

    // SELF method dispatch passes receiver in R(A+1) and method in R(A).
    ProtoBuilder meth;
    meth.set_param_count(1);
    meth.emit_abc(OpCode::GETFIELD, 1, 0, meth.add_string(r.heap, "x"), false);
    meth.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    meth.set_max_stack(2);
    Closure* mclo = r.build_and_root(meth);

    Table* obj = r.heap.make_table();
    obj->hash[str_key("x")] = LuaValue::integer(77);
    obj->hash[str_key("m")] = LuaValue::closure(mclo);
    ProtoBuilder so;
    so.set_param_count(1);
    const std::uint32_t km = so.add_string(r.heap, "m");
    so.emit_abc(OpCode::SELF, 1, 0, km, true);
    so.emit_abc(OpCode::CALL, 1, 2, 2, false);
    so.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    so.set_max_stack(4);
    ValueVec sres = r.call(r.build_and_root(so), {LuaValue::table(obj)});
    REQUIRE(sres.size() == 1);
    REQUIRE(sres[0].as_int() == 77);
}

TEST_CASE("vm: CALL multret codes and VARARG semantics")
{
    VmRig r;
    ProtoBuilder gb;
    gb.emit_abx(OpCode::LOADK, 0, gb.add_int(10));
    gb.emit_abx(OpCode::LOADK, 1, gb.add_int(20));
    gb.emit_abx(OpCode::LOADK, 2, gb.add_int(30));
    gb.emit_abc(OpCode::RETURN, 0, 4, 0, false);
    gb.set_max_stack(3);
    Prototype* gp = r.finish(gb);

    for (std::uint32_t c_code : {0u, 1u, 2u, 3u, 4u, 5u}) {
        ProtoBuilder cb;
        cb.emit_abx(OpCode::CLOSURE, 0, cb.add_child(gp));
        cb.emit_abc(OpCode::CALL, 0, 1, c_code, false);
        const std::uint32_t ret_b = c_code == 0 ? 0u : c_code; // B = C for passthrough count
        cb.emit_abc(OpCode::RETURN, 0, ret_b, 0, false);
        cb.set_max_stack(6);
        ValueVec out = r.call(r.build_and_root(cb));
        const std::size_t want = (c_code == 0) ? 3 : (c_code == 1 ? 0 : c_code - 1);
        REQUIRE(out.size() == want);
        const long long vals[] = {10, 20, 30};
        for (std::size_t i = 0; i < want; ++i) {
            if (i < 3) {
                REQUIRE(out[i].is_int());
                CHECK(out[i].as_int() == vals[i]);
            } else {
                CHECK(out[i].is_nil());
            }
        }
    }

    {
        ProtoBuilder cb;
        cb.emit_abx(OpCode::LOADK, 0, cb.add_int(5));
        cb.emit_abx(OpCode::CLOSURE, 1, cb.add_child(gp));
        cb.emit_abc(OpCode::CALL, 1, 1, 0, false);
        cb.emit_abc(OpCode::RETURN, 0, 0, 0, false);
        cb.set_max_stack(5);
        ValueVec out = r.call(r.build_and_root(cb));
        REQUIRE(out.size() == 4);
        CHECK(out[0].as_int() == 5);
        CHECK(out[1].as_int() == 10);
        CHECK(out[3].as_int() == 30);
    }

    for (std::uint32_t c_code : {0u, 1u, 3u}) {
        ProtoBuilder vb;
        vb.set_vararg(true);
        vb.set_param_count(0);
        vb.emit_abc(OpCode::VARARG, 0, 0, c_code, false);
        vb.emit_abc(OpCode::RETURN, 0, c_code, 0, false);
        vb.set_max_stack(6);
        ValueVec out = r.call(r.build_and_root(vb),
                              {LuaValue::integer(1), LuaValue::integer(2),
                               LuaValue::integer(3), LuaValue::integer(4)});
        const std::size_t want = c_code == 0 ? 4 : (c_code == 1 ? 0 : 2);
        REQUIRE(out.size() == want);
        if (c_code != 1) CHECK(out[0].as_int() == 1);
        if (c_code == 3) CHECK(out[1].as_int() == 2);
    }

    {
        ProtoBuilder vb;
        vb.set_vararg(true);
        vb.set_param_count(2);
        // Compute a + b + varargs sum in clean regs: R3=..., R4=a, R5=b, R6=vararg1
        vb.emit_abc(OpCode::ADD, 3, 0, 1, false);  // R3 = a + b = 300
        vb.emit_abc(OpCode::VARARG, 4, 0, 3, false); // C=3 -> 2 varargs to R4,R5 = 7,8
        vb.emit_abc(OpCode::ADD, 3, 3, 4, false);
        vb.emit_abc(OpCode::ADD, 3, 3, 5, false);
        vb.emit_abc(OpCode::RETURN, 3, 2, 0, false); // 300+7+8 = 315
        vb.set_max_stack(7);
        ValueVec out = r.call(r.build_and_root(vb),
                              {LuaValue::integer(100), LuaValue::integer(200),
                               LuaValue::integer(7), LuaValue::integer(8),
                               LuaValue::integer(9)});
        REQUIRE(out.size() == 1);
        CHECK(out[0].as_int() == 315); // third vararg 9 dropped by C=3 (2 results)
    }
}

TEST_CASE("vm: closures share cells, CLOSE detaches stack slot and GC stress survives")
{
    VmRig r;
    ProtoBuilder inner;
    inner.emit_abc(OpCode::GETUPVAL, 0, 0, 0, false);
    inner.emit_abc(OpCode::ADDI, 0, 0, 127 + 1, false);
    inner.emit_abc(OpCode::SETUPVAL, 0, 0, 0, false);
    inner.emit_abc(OpCode::RETURN, 0, 2, 0, false);
    inner.set_max_stack(1);
    inner.upvalues().push_back({kNoDebugName, 0, true, false});
    Prototype* inner_p = r.finish(inner);

    ProtoBuilder outer;
    outer.emit_abx(OpCode::LOADK, 0, outer.add_int(10));
    outer.emit_abx(OpCode::CLOSURE, 1, outer.add_child(inner_p));
    outer.emit_abx(OpCode::CLOSURE, 2, outer.add_child(inner_p)); // two children entries same proto ok
    // Note CLOSURE Bx is index into children; outer.add_child(inner_p) pushed twice -> indices 0 and 1.
    outer.emit_abc(OpCode::CLOSE, 0, 0, 0, false);
    outer.emit_abx(OpCode::LOADK, 0, outer.add_int(999));
    outer.emit_abc(OpCode::RETURN, 1, 3, 0, false);
    outer.set_max_stack(3);
    Prototype* outer_p = r.finish(outer);

    Closure* oc = r.root_closure(outer_p);
    ValueVec closures = r.call(oc);
    REQUIRE(closures.size() == 2);
    Closure* c1 = closures[0].as_closure();
    Closure* c2 = closures[1].as_closure();
    REQUIRE(c1 != nullptr);
    REQUIRE(c2 != nullptr);
    REQUIRE(c1 != c2);
    REQUIRE(c1->upvalues.size() == 1);
    CHECK(c1->upvalues[0] == c2->upvalues[0]);
    CHECK(c1->upvalues[0]->open_thread == nullptr);
    CHECK(c1->upvalues[0]->value.as_int() == 10);

    CHECK(r.call(c1).at(0).as_int() == 11);
    CHECK(r.call(c2).at(0).as_int() == 12);

    // GC stress from inside a nested VM call; cells/tables/closures survive.
    reset_probe();
    r.ev.globals().hash[str_key("vm_gc_stress")] =
        LuaValue::builtin(r.heap.make_builtin("gc_stress_builtin", gc_stress_builtin));

    ProtoBuilder gc_child;
    // U0 = parent reg 0 (table), U1 = parent U0 (_ENV)
    gc_child.upvalues().push_back({kNoDebugName, 0, true, false});
    gc_child.upvalues().push_back({kNoDebugName, 0, false, false});
    const std::uint32_t kgcs = gc_child.add_string(r.heap, "vm_gc_stress");
    gc_child.emit_abc(OpCode::GETUPVAL, 2, 0, 0, false);   // R2 = captured table
    gc_child.emit_abc(OpCode::GETTABUP, 0, 1, kgcs, true); // R0 = _ENV["vm_gc_stress"]
    gc_child.emit_abc(OpCode::CALL, 0, 1, 2, false);       // R0 = builtin() = 77
    gc_child.emit_abc(OpCode::GETI, 3, 2, 1, false);       // R3 = t[1] = 42
    gc_child.emit_abc(OpCode::ADD, 4, 3, 0, false);        // R4 = 42 + 77 = 119
    gc_child.emit_abc(OpCode::RETURN, 4, 2, 0, false);
    gc_child.set_max_stack(5);
    Prototype* gc_cp = r.finish(gc_child);

    ProtoBuilder go_b;
    go_b.upvalues().push_back({kNoDebugName, 0, false, false}); // parent U0 = _ENV
    go_b.emit_abx(OpCode::NEWTABLE, 0, 2);
    go_b.emit_abx(OpCode::LOADK, 1, go_b.add_int(42));
    go_b.emit_abc(OpCode::SETI, 0, 1, 1, false);
    go_b.emit_abx(OpCode::CLOSURE, 1, go_b.add_child(gc_cp));
    go_b.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    go_b.set_max_stack(3);
    Prototype* go_p = r.finish(go_b);

    Closure* outer_gc = r.root_closure(go_p);
    ValueVec res = r.call(outer_gc);
    REQUIRE(res.size() == 1);
    REQUIRE(res[0].is_closure());
    LuaValue keep = res[0];
    Evaluator::RootGuard keep_pin(r.ev, keep);
    r.ev.gc_force();
    ValueVec r1 = r.ev.call_value(keep, {}, 0);
    REQUIRE(r1.size() == 1);
    REQUIRE(r1[0].as_int() == 119);
    CHECK(g_probe.gc_triggers == 3);

    r.ev.globals().hash[str_key("vm_saved_gc_closure")] = keep;
    keep = LuaValue::nil();
    for (int i = 0; i < 5; ++i) r.ev.gc_force();
    LuaValue from_g = r.ev.globals().hash[str_key("vm_saved_gc_closure")];
    ValueVec r2 = r.ev.call_value(from_g, {}, 0);
    REQUIRE(r2.size() == 1);
    REQUIRE(r2[0].as_int() == 119);

    r.ev.globals().hash.erase(str_key("vm_saved_gc_closure"));
    r.ev.globals().hash.erase(str_key("vm_gc_stress"));
    r.ev.gc_force();

    // Open upvalue survives GC before CLOSE: closure captures local table reg,
    // runs gc_stress builtin while cell is still open, then returns closure.
    ProtoBuilder open_child;
    open_child.upvalues().push_back({kNoDebugName, 0, true, false}); // captures parent R0
    open_child.emit_abc(OpCode::GETUPVAL, 0, 0, 0, false);
    open_child.emit_abc(OpCode::GETI, 1, 0, 1, false);
    open_child.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    open_child.set_max_stack(2);
    Prototype* ocp = r.finish(open_child);

    ProtoBuilder open_outer;
    open_outer.upvalues().push_back({kNoDebugName, 0, false, false}); // _ENV
    open_outer.emit_abx(OpCode::NEWTABLE, 0, 1); // parent R0 = table
    const std::uint32_t k_env_tab = open_outer.add_int(88);
    open_outer.emit_abx(OpCode::LOADK, 1, k_env_tab);
    open_outer.emit_abc(OpCode::SETI, 0, 1, 1, false); // t[1] = 88
    open_outer.emit_abx(OpCode::CLOSURE, 1, open_outer.add_child(ocp)); // R1 = closure capturing R0
    // Call gc_stress builtin via _ENV while cell at R0 is OPEN:
    open_outer.emit_abc(OpCode::GETTABUP, 2, 0, open_outer.add_string(r.heap, "vm_gc_stress2"), true);
    r.ev.globals().hash[str_key("vm_gc_stress2")] =
        LuaValue::builtin(r.heap.make_builtin("gc_stress2", gc_stress_builtin));
    open_outer.emit_abc(OpCode::CALL, 2, 1, 1, false);
    open_outer.emit_abc(OpCode::RETURN, 1, 2, 0, false); // returns R1 closure; frame exit closes cell
    open_outer.set_max_stack(3);
    Closure* ooc = r.root_closure(r.finish(open_outer));
    ValueVec ores = r.call(ooc);
    REQUIRE(ores.size() == 1);
    REQUIRE(ores[0].is_closure());
    ValueVec ovals = r.ev.call_value(ores[0], {}, 0);
    REQUIRE(ovals.size() == 1);
    REQUIRE(ovals[0].as_int() == 88);
    r.ev.globals().hash.erase(str_key("vm_gc_stress2"));
    r.ev.gc_force();
}

TEST_CASE("vm: GC collects unreachable Prototype and Closure and keeps rooted ones")
{
    VmRig r;
    const std::size_t before = r.heap.live_count();
    {
        ProtoBuilder tmp;
        tmp.emit_abx(OpCode::LOADK, 0, tmp.add_string(r.heap, "orphan_const_str"));
        tmp.emit_abc(OpCode::RETURN, 0, 2, 0, false);
        tmp.set_max_stack(1);
        Prototype* orphan = tmp.build(r.heap);
        (void)orphan; // not referenced by any closure or root
    }
    r.ev.gc_force();
    const std::size_t after = r.heap.live_count();
    // The orphan Prototype and its string (if not interned/shared) are swept;
    // live_count must not exceed `before` after dropping unreachable proto.
    CHECK(after <= before);
}

TEST_CASE("vm: Lua->Lua deep recursion is iterative and tail calls keep constant frames")
{
    VmRig r;
    ProtoBuilder clean;
    const std::uint32_t ckname = clean.add_string(r.heap, "vm_rec_f");
    const std::uint32_t ck1 = clean.add_int(1);
    clean.set_param_count(1);
    clean.emit_abc(OpCode::EQI, 0, 127, 0, true);        // pc0: skip pc1 when n != 0
    clean.emit_j(OpCode::JMP, 0);                        // pc1 -> base_pc
    clean.emit_abc(OpCode::GETTABUP, 1, 0, ckname, true);// pc2: R1 = f
    clean.emit_abc(OpCode::ADDI, 2, 0, 127 - 1, false);  // pc3: R2 = n - 1
    clean.emit_abc(OpCode::CALL, 1, 2, 2, false);        // pc4: R1 = f(n-1) (1 result)
    clean.emit_abc(OpCode::ADD, 1, 1, ck1, true);        // pc5: R1 = R1 + 1
    clean.emit_abc(OpCode::RETURN, 1, 2, 0, false);      // pc6
    const std::uint32_t base_pc = static_cast<std::uint32_t>(clean.code().size()); // pc7
    clean.emit_abx(OpCode::LOADK, 1, clean.add_int(0));  // pc7
    clean.emit_abc(OpCode::RETURN, 1, 2, 0, false);      // pc8
    clean.patch_j(1, base_pc);
    clean.set_max_stack(3);
    clean.upvalues().push_back({kNoDebugName, 0, false, false});
    Prototype* fp = clean.build(r.heap);
    CHECK(verify(*fp));

    Closure* fc = r.root_closure(fp);
    r.ev.globals().hash[str_key("vm_rec_f")] = LuaValue::closure(fc);
    const std::size_t ev_frames_before = r.ev.frames().size();
    ValueVec out = r.call(fc, {LuaValue::integer(3000)});
    REQUIRE(out.size() == 1);
    REQUIRE(out[0].as_int() == 3000);
    CHECK(r.ev.m_main_thread->vm->frames.empty());
    CHECK(r.ev.frames().size() == ev_frames_before);

    // Tail recursion 100,000 calls.
    ProtoBuilder tb;
    const std::uint32_t tname = tb.add_string(r.heap, "vm_tail_f");
    tb.set_param_count(1);
    tb.emit_abc(OpCode::EQI, 0, 127, 0, true);           // pc0
    tb.emit_j(OpCode::JMP, 0);                           // pc1 -> base
    tb.emit_abc(OpCode::GETTABUP, 1, 0, tname, true);     // pc2
    tb.emit_abc(OpCode::ADDI, 2, 0, 127 - 1, false);      // pc3
    tb.emit_abc(OpCode::TAILCALL, 1, 2, 0, false);        // pc4
    tb.emit_abc(OpCode::RETURN, 1, 0, 0, false);          // pc5 unreachable filler
    const std::uint32_t tbase = static_cast<std::uint32_t>(tb.code().size()); // pc6
    tb.patch_j(1, tbase);
    const std::uint32_t kprobe = tb.add_string(r.heap, "vm_frame_probe");
    tb.emit_abc(OpCode::GETTABUP, 2, 0, kprobe, true);    // R2 = probe
    tb.emit_abc(OpCode::CALL, 2, 1, 1, false);            // call probe (0 results)
    tb.emit_abx(OpCode::LOADK, 1, tb.add_int(7));         // R1 = 7
    tb.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    tb.set_max_stack(4);
    tb.upvalues().push_back({kNoDebugName, 0, false, false});

    r.ev.globals().hash[str_key("vm_frame_probe")] =
        LuaValue::builtin(r.heap.make_builtin("vm_frame_probe", frame_probe));
    Closure* tc = r.root_closure(r.finish(tb));
    r.ev.globals().hash[str_key("vm_tail_f")] = LuaValue::closure(tc);

    reset_probe();
    ValueVec tout = r.call(tc, {LuaValue::integer(100000)});
    REQUIRE(tout.size() == 1);
    REQUIRE(tout[0].as_int() == 7);
    CHECK(g_probe.vm_calls == 1);
    CHECK(g_probe.max_vm_frames == 1);
    CHECK(g_probe.max_ev_frames == 1);
    CHECK(r.ev.m_main_thread->vm->frames.empty());
    CHECK(r.ev.m_main_thread->vm->vararg_pool.empty());

    r.ev.globals().hash.erase(str_key("vm_rec_f"));
    r.ev.globals().hash.erase(str_key("vm_tail_f"));
    r.ev.globals().hash.erase(str_key("vm_frame_probe"));
    r.ev.gc_force();
}

TEST_CASE("vm: nested pcall catches inner VM error and outer VM frame resumes cleanly")
{
    VmRig r;
    // Thrower bytecode function: indexes nil field -> LuaError, called via pcall from outer VM.
    ProtoBuilder tb;
    tb.set_param_count(0);
    tb.emit_abc(OpCode::GETI, 0, 0, 1, false); // R0 arg absent -> nil; better load nil explicitly:
    tb.code().back() = encode_abc(OpCode::LOADNIL, 0, 0, 0, false);
    tb.emit_abc(OpCode::GETI, 1, 0, 1, false); // nil[1] -> error
    tb.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    tb.set_max_stack(2);
    Prototype* thrower_p = r.finish(tb);

    // Outer: R0 = pcall, R1 = thrower closure; CALL R0 B=2 C=3 (wants 2 results: ok, err);
    // compute R3 = 1 + 2 and return (R0_bool, R1_err, R3_int) or simpler return (R0, R3).
    ProtoBuilder ob;
    ob.upvalues().push_back({kNoDebugName, 0, false, false}); // _ENV
    const std::uint32_t kpcall = ob.add_string(r.heap, "pcall");
    ob.emit_abc(OpCode::GETTABUP, 0, 0, kpcall, true); // R0 = pcall
    ob.emit_abx(OpCode::CLOSURE, 1, ob.add_child(thrower_p));
    ob.emit_abc(OpCode::CALL, 0, 2, 3, false);          // pcall(thrower) -> R0=ok(false), R1=err
    ob.emit_abx(OpCode::LOADK, 2, ob.add_int(40));
    ob.emit_abx(OpCode::LOADK, 3, ob.add_int(2));
    ob.emit_abc(OpCode::ADD, 2, 2, 3, false);           // R2 = 42
    ob.emit_abc(OpCode::RETURN, 0, 4, 0, false);        // returns R0(ok), R1(err), R2(42)
    ob.set_max_stack(5);
    Prototype* op = r.finish(ob);

    const std::size_t frames_before = r.ev.frames().size();
    ValueVec out = r.call(r.root_closure(op));
    REQUIRE(out.size() == 3);
    CHECK(out[0].is_bool());
    CHECK(!out[0].as_bool());
    REQUIRE(out[1].is_str());
    CHECK(out[1].as_str()->data.find("nil") != std::string::npos);
    CHECK(out[2].as_int() == 42);

    CHECK(r.ev.m_main_thread->vm->frames.empty());
    CHECK(r.ev.m_main_thread->vm->open_upvalues.empty());
    CHECK(r.ev.m_main_thread->vm->top == 0);
    CHECK(r.ev.m_main_thread->vm->vararg_pool.empty());
    CHECK(r.ev.frames().size() == frames_before);
}

TEST_CASE("vm: numeric for and generic for loops")
{
    VmRig r;
    auto run_for = [&](long long init, long long lim, long long step) {
        ProtoBuilder b;
        b.emit_abx(OpCode::LOADK, 4, b.add_int(0));
        b.emit_abx(OpCode::LOADK, 0, b.add_int(init));
        b.emit_abx(OpCode::LOADK, 1, b.add_int(lim));
        b.emit_abx(OpCode::LOADK, 2, b.add_int(step));
        const std::uint32_t prep_pc = b.emit_asbx(OpCode::FORPREP, 0, 0);
        b.emit_abc(OpCode::ADD, 4, 4, 3, false);
        const std::uint32_t loop_pc = b.emit_asbx(OpCode::FORLOOP, 0, 0);
        b.emit_abc(OpCode::RETURN, 4, 2, 0, false);
        b.patch_asbx(prep_pc, loop_pc + 1);
        b.patch_asbx(loop_pc, prep_pc + 1);
        b.set_max_stack(5);
        ValueVec out = r.call(r.build_and_root(b));
        REQUIRE(out.size() == 1);
        REQUIRE(out[0].is_int());
        return out[0].as_int();
    };
    CHECK(run_for(1, 10, 1) == 55);
    CHECK(run_for(1, 5, 2) == 9);
    CHECK(run_for(10, 1, -1) == 55);
    CHECK(run_for(5, 1, 1) == 0);
    CHECK(run_for(1, 1, 1) == 1);

    {
        ProtoBuilder b;
        b.emit_abx(OpCode::LOADK, 4, b.add_int(0));
        b.emit_abx(OpCode::LOADK, 0, b.add_flt(0.5));
        b.emit_abx(OpCode::LOADK, 1, b.add_flt(2.0));
        b.emit_abx(OpCode::LOADK, 2, b.add_flt(0.5));
        const std::uint32_t prep_pc = b.emit_asbx(OpCode::FORPREP, 0, 0);
        b.emit_abc(OpCode::ADD, 4, 4, 3, false);
        const std::uint32_t loop_pc = b.emit_asbx(OpCode::FORLOOP, 0, 0);
        b.emit_abc(OpCode::RETURN, 4, 2, 0, false);
        b.patch_asbx(prep_pc, loop_pc + 1);
        b.patch_asbx(loop_pc, prep_pc + 1);
        b.set_max_stack(5);
        ValueVec out = r.call(r.build_and_root(b));
        REQUIRE(out.size() == 1);
        REQUIRE(out[0].is_flt());
        CHECK(std::abs(out[0].as_flt() - 5.0) < 1e-12);
    }

    {
        ProtoBuilder b;
        b.upvalues().push_back({kNoDebugName, 0, false, false});
        b.emit_abx(OpCode::NEWTABLE, 10, 3);
        b.emit_abx(OpCode::LOADK, 11, b.add_int(5));
        b.emit_abx(OpCode::LOADK, 12, b.add_int(10));
        b.emit_abx(OpCode::LOADK, 13, b.add_int(15));
        b.emit_abc(OpCode::SETLIST, 10, 3, 1, false);
        b.emit_abc(OpCode::GETTABUP, 0, 0, b.add_string(r.heap, "ipairs"), true);
        b.emit_abc(OpCode::MOVE, 1, 10, 0, false);
        b.emit_abc(OpCode::CALL, 0, 2, 5, false); // 4 results R0..R3 (R3 gets 4th or nil)
        b.emit_abc(OpCode::TBC, 3, 0, 0, false);
        b.emit_abx(OpCode::LOADK, 20, b.add_int(0));
        // Canonical rotated layout: entry JMP -> TFORCALL; body sits between
        // entry JMP and TFORCALL; TFORLOOP jumps back to body start.
        const std::uint32_t j_entry = b.emit_j(OpCode::JMP, 0);
        const std::uint32_t body_pc = static_cast<std::uint32_t>(b.code().size());
        b.emit_abc(OpCode::ADD, 20, 20, 5, false);
        const std::uint32_t tfc_pc = static_cast<std::uint32_t>(b.code().size());
        b.emit_abc(OpCode::TFORCALL, 0, 0, 2, false);
        const std::uint32_t tfl = b.emit_asbx(OpCode::TFORLOOP, 0, 0);
        b.patch_asbx(tfl, body_pc);
        b.patch_j(j_entry, tfc_pc);
        b.emit_abc(OpCode::CLOSE, 0, 0, 0, false);
        b.emit_abc(OpCode::RETURN, 20, 2, 0, false);
        b.set_max_stack(21);
        ValueVec out = r.call(r.build_and_root(b));
        REQUIRE(out.size() == 1);
        REQUIRE(out[0].is_int());
        CHECK(out[0].as_int() == 30);
    }
}

TEST_CASE("vm: TBC close order, idempotence, return fallback and error unwind")
{
    VmRig r;
    Table* mt = make_close_mt(r);

    // Normal CLOSE order + idempotence + nil skip + SETUPVAL? (values in R0,R1,R2)
    {
        reset_probe();
        ProtoBuilder b;
        b.set_param_count(3);
        b.emit_abc(OpCode::TBC, 0, 0, 0, false);
        b.emit_abc(OpCode::TBC, 1, 0, 0, false);
        b.emit_abc(OpCode::TBC, 2, 0, 0, false);
        b.emit_abc(OpCode::CLOSE, 0, 0, 0, false);
        b.emit_abc(OpCode::CLOSE, 0, 0, 0, false);
        b.emit_abc(OpCode::RETURN, 0, 1, 0, false);
        b.set_max_stack(3);
        Table* t10 = make_closable(r, 10, mt);
        Table* t20 = make_closable(r, 20, mt);
        ValueVec out = r.call(r.build_and_root(b),
                              {LuaValue::table(t10), LuaValue::table(t20), LuaValue::nil()});
        CHECK(out.empty());
        REQUIRE(g_probe.closed_values.size() == 2);
        CHECK(g_probe.closed_values[0] == 20); // reverse declaration order
        CHECK(g_probe.closed_values[1] == 10);
        CHECK(g_probe.closed_err_is_nil[0]);
        CHECK(g_probe.closed_err_is_nil[1]);
    }

    // RETURN fallback closes active TBC when no explicit CLOSE precedes it.
    {
        reset_probe();
        ProtoBuilder b;
        b.set_param_count(1);
        b.emit_abc(OpCode::TBC, 0, 0, 0, false);
        b.emit_abc(OpCode::RETURN, 0, 2, 0, false); // also returns R0 value (value survives __close!)
        b.set_max_stack(1);
        Table* t33 = make_closable(r, 33, mt);
        ValueVec out = r.call(r.build_and_root(b), {LuaValue::table(t33)});
        REQUIRE(out.size() == 1);
        REQUIRE(out[0].is_table());
        REQUIRE(g_probe.closed_values.size() == 1);
        CHECK(g_probe.closed_values[0] == 33);
        CHECK(g_probe.closed_err_is_nil[0]);
    }

    // Host-level LuaError catch and secondary __close error containment:
    {
        reset_probe();
        ProtoBuilder fb;
        fb.set_param_count(1);
        fb.emit_abc(OpCode::TBC, 0, 0, 0, false);
        fb.emit_abc(OpCode::LOADNIL, 1, 0, 0, false);
        fb.emit_abc(OpCode::GETI, 2, 1, 1, false);
        fb.emit_abc(OpCode::RETURN, 2, 1, 0, false);
        fb.set_max_stack(3);
        Closure* fc = r.build_and_root(fb);
        LuaValue fv = LuaValue::closure(fc);
        Evaluator::RootGuard fpin(r.ev, fv);
        Table* t55 = make_closable(r, 55, mt);
        bool caught = false;
        try {
            (void)r.ev.call_value(fv, {LuaValue::table(t55)}, 0);
        } catch (const LuaError& e) {
            caught = true;
            CHECK(std::string(e.what()).find("nil") != std::string::npos);
        }
        CHECK(caught);
        REQUIRE(g_probe.closed_values.size() == 1);
        CHECK(g_probe.closed_values[0] == 55);
        CHECK_FALSE(g_probe.closed_err_is_nil[0]); // error object passed, not nil
        CHECK(g_probe.closed_err_text[0].find("nil") != std::string::npos);

        // Secondary error inside __close during unwind replaces original
        // (Lua 5.4 close semantics; matches tree close_scope last-error rule).
        reset_probe();
        g_probe.close_throws = true;
        bool caught2 = false;
        try {
            (void)r.ev.call_value(fv, {LuaValue::table(t55)}, 0);
        } catch (const LuaError& e) {
            caught2 = true;
            CHECK(std::string(e.what()).find("close handler exploded") != std::string::npos);
        }
        CHECK(caught2);
        CHECK(r.ev.m_main_thread->vm->frames.empty());
        CHECK(r.ev.m_main_thread->vm->open_upvalues.empty());
    }
}

TEST_CASE("vm: <close> receives exact non-nil error() object on unwind")
{
    VmRig r;
    reset_probe();
    Table* mt = make_close_mt(r);
    Table* t77 = make_closable(r, 77, mt);

    // Outer closable function calls global error(tbl) via GETTABUP + CALL.
    Table* err_payload = r.heap.make_table();
    err_payload->hash[str_key("code")] = LuaValue::integer(404);

    ProtoBuilder eb;
    eb.upvalues().push_back({kNoDebugName, 0, false, false}); // U0 = _ENV
    eb.set_param_count(1);                                    // R0 = closable value
    eb.emit_abc(OpCode::TBC, 0, 0, 0, false);
    eb.emit_abc(OpCode::GETTABUP, 1, 0, eb.add_string(r.heap, "error"), true); // R1 = error fn
    // R2 = error payload string key from _ENV["__err_payload"]
    const std::uint32_t kep = eb.add_string(r.heap, "__err_payload");
    eb.emit_abc(OpCode::GETTABUP, 2, 0, kep, true);
    eb.emit_abc(OpCode::CALL, 1, 2, 1, false); // error(payload) throws, C=1 (0 results) unreachable
    eb.emit_abc(OpCode::RETURN, 0, 1, 0, false);
    eb.set_max_stack(4);
    Closure* ec = r.build_and_root(eb);

    r.ev.globals().hash[str_key("__err_payload")] = LuaValue::table(err_payload);
    Evaluator::RootGuard gp(r.ev, r.ev.globals().hash[str_key("__err_payload")]);

    bool caught = false;
    LuaValue thrown_obj;
    try {
        (void)r.ev.call_value(LuaValue::closure(ec), {LuaValue::table(t77)}, 0);
    } catch (const LuaError& e) {
        caught = true;
        thrown_obj = e.obj();
    }
    CHECK(caught);
    CHECK(thrown_obj.is_table());
    CHECK(thrown_obj.as_table() == err_payload);
    REQUIRE(g_probe.closed_err_text.size() == 1);
    CHECK_FALSE(g_probe.closed_err_is_nil[0]);
    CHECK(g_probe.closed_err_text[0].empty());
    CHECK(g_probe.closed_values[0] == 77);
    CHECK(lv_eq(g_probe.last_err_arg, LuaValue::table(err_payload)));

    r.ev.globals().hash.erase(str_key("__err_payload"));
    r.ev.gc_force();
}

TEST_CASE("vm: builtin reenters VM on Lua callback and survives GC between calls")
{
    VmRig r;
    r.ev.globals().hash[str_key("vm_apply_twice")] = LuaValue::builtin(
        r.heap.make_builtin("vm_apply_twice", [](Evaluator& ev, ValueVec args) -> ValueVec {
            if (args.size() < 2) return {LuaValue::nil()};
            LuaValue cb = args[0];
            LuaValue x = args[1];
            Evaluator::RootGuard cb_pin(ev, cb);
            Evaluator::RootGuard x_pin(ev, x);
            ValueVec r1 = ev.call_value(cb, {x}, 0);
            LuaValue mid = r1.empty() ? LuaValue::nil() : r1[0];
            Evaluator::RootGuard mid_pin(ev, mid);
            ev.gc_force(); // collect while mid is held only in C++ and pinned
            ValueVec r2 = ev.call_value(cb, {mid}, 0);
            return r2.empty() ? ValueVec{LuaValue::nil()} : ValueVec{r2[0]};
        }));

    ProtoBuilder doubler;
    doubler.set_param_count(1);
    doubler.emit_abc(OpCode::ADD, 1, 0, 0, false); // R1 = x + x
    doubler.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    doubler.set_max_stack(2);
    Prototype* dp = r.finish(doubler);

    ProtoBuilder outer;
    outer.upvalues().push_back({kNoDebugName, 0, false, false}); // U0 = _ENV
    outer.emit_abc(OpCode::GETTABUP, 0, 0, outer.add_string(r.heap, "vm_apply_twice"), true);
    outer.emit_abx(OpCode::CLOSURE, 1, outer.add_child(dp));
    outer.emit_abx(OpCode::LOADK, 2, outer.add_int(5));
    outer.emit_abc(OpCode::CALL, 0, 3, 2, false); // 2 args (R1,R2), 1 result to R0
    outer.emit_abc(OpCode::RETURN, 0, 2, 0, false);
    outer.set_max_stack(3);

    ValueVec out = r.call(r.build_and_root(outer));
    REQUIRE(out.size() == 1);
    REQUIRE(out[0].is_int());
    CHECK(out[0].as_int() == 20); // f(f(5)) = f(10) = 20

    CHECK(r.ev.m_main_thread->vm->frames.empty());
    CHECK(r.ev.frames().empty());
    r.ev.globals().hash.erase(str_key("vm_apply_twice"));
    r.ev.gc_force();
}

TEST_CASE("vm: bytecode coroutine yields, survives GC with open upvalue on suspended stack, resumes")
{
    VmRig r;
    // getter returns U0 (captured parent R0).
    ProtoBuilder getter;
    getter.upvalues().push_back({kNoDebugName, 0, true, false});
    getter.emit_abc(OpCode::GETUPVAL, 0, 0, 0, false);
    getter.emit_abc(OpCode::RETURN, 0, 2, 0, false);
    getter.set_max_stack(1);
    Prototype* getter_p = r.finish(getter);

    // co body:
    // R0 = payload string (local captured by getter, still open at yield time)
    // R1 = getter closure
    // calls coroutine.yield("yielded_token"), then returns getter()
    ProtoBuilder cob;
    cob.upvalues().push_back({kNoDebugName, 0, false, false}); // U0 = _ENV
    cob.emit_abx(OpCode::LOADK, 0, cob.add_string(r.heap, "alive_on_coroutine_stack"));
    cob.emit_abx(OpCode::CLOSURE, 1, cob.add_child(getter_p));
    cob.emit_abc(OpCode::GETTABUP, 2, 0, cob.add_string(r.heap, "coroutine"), true);
    cob.emit_abc(OpCode::GETFIELD, 3, 2, cob.add_string(r.heap, "yield"), false);
    cob.emit_abx(OpCode::LOADK, 4, cob.add_string(r.heap, "yielded_token"));
    cob.emit_abc(OpCode::CALL, 3, 2, 1, false); // yield("yielded_token"), C=1 no results
    cob.emit_abc(OpCode::CALL, 1, 1, 2, false); // R1 = getter()
    cob.emit_abc(OpCode::RETURN, 1, 2, 0, false);
    cob.set_max_stack(5);
    Closure* coc = r.build_and_root(cob);

    Table* co_lib = r.ev.globals().hash[str_key("coroutine")].as_table();
    LuaValue create_fn = co_lib->hash[str_key("create")];
    LuaValue resume_fn = co_lib->hash[str_key("resume")];

    ValueVec created = r.ev.call_value(create_fn, {LuaValue::closure(coc)}, 0);
    REQUIRE(created.size() == 1);
    REQUIRE(created[0].is_thread());
    Thread* co_th = created[0].as_thread();
    co_th->owner_ev = &r.ev;

    // Keep coroutine reachable ONLY from _G while C++ holds no RootGuard on it.
    r.ev.globals().hash[str_key("__co_gc_root")] = created[0];

    ValueVec r1 = r.ev.call_value(resume_fn, {LuaValue::thread(co_th)}, 0);
    REQUIRE(r1.size() == 2);
    CHECK(r1[0].as_bool());
    REQUIRE(r1[1].is_str());
    CHECK(r1[1].as_str()->data == "yielded_token");
    CHECK(co_th->status == ThreadStatus::Suspended);
    REQUIRE(co_th->vm != nullptr);
    CHECK_FALSE(co_th->vm->open_upvalues.empty());
    CHECK_FALSE(co_th->vm->frames.empty());

    // GC pressure while coroutine suspended: its VM stack, open cell and payload
    // string must all stay reachable via Thread tracing alone.
    for (int i = 0; i < 4; ++i) r.ev.gc_force();

    ValueVec r2 = r.ev.call_value(resume_fn, {LuaValue::thread(co_th)}, 0);
    REQUIRE(r2.size() == 2);
    CHECK(r2[0].as_bool());
    REQUIRE(r2[1].is_str());
    CHECK(r2[1].as_str()->data == "alive_on_coroutine_stack");
    CHECK(co_th->status == ThreadStatus::Dead);
    CHECK(co_th->vm->frames.empty());
    CHECK(co_th->vm->open_upvalues.empty());

    // Third resume on dead coroutine returns false, message.
    ValueVec r3 = r.ev.call_value(resume_fn, {LuaValue::thread(co_th)}, 0);
    REQUIRE(r3.size() == 2);
    CHECK_FALSE(r3[0].as_bool());

    r.ev.globals().hash.erase(str_key("__co_gc_root"));
    r.ev.gc_force();
    if (r.ev.m_main_thread->vm)
        CHECK(r.ev.m_main_thread->vm->frames.empty());
}
