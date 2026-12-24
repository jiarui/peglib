// S1 ABI probe: compares DirectResult<T>, DirectSlot<T> out-parameter and a
// stack continuation on the same small speculative-backtracking expression DAG.
#include "peglib.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <string>
#include <vector>

namespace
{

struct ProbeVal
{
    static inline std::size_t moves = 0;
    static inline std::size_t copies = 0;
    static inline std::size_t dtors = 0;

    long long v = 0;
    ProbeVal() = default;
    explicit ProbeVal(long long x) : v{x} {}
    ProbeVal(const ProbeVal& o) : v{o.v} { ++copies; }
    ProbeVal(ProbeVal&& o) noexcept : v{o.v} { ++moves; }
    ProbeVal& operator=(ProbeVal&& o) noexcept
    {
        v = o.v;
        ++moves;
        return *this;
    }
    ~ProbeVal() { ++dtors; }
};

struct Node
{
    enum Kind : int { digit_run, ch_lit, seq, alt, plus, rule } kind;
    const Node* a = nullptr;
    const Node* b = nullptr;
    long long param = 0;
    long long (*act)(long long, long long) = nullptr;
};

long long pass_act(long long v, long long) { return v; }
long long bump_act(long long v, long long delta) { return v + delta; }

struct PInput
{
    const char* data;
    std::size_t size;
    std::size_t pos = 0;
};

long long parse_digit_run(PInput& in)
{
    const std::size_t start = in.pos;
    while (in.pos < in.size && in.data[in.pos] >= '0' && in.data[in.pos] <= '9')
        ++in.pos;
    if (in.pos == start)
        return -1;
    long long value = 0;
    for (std::size_t i = start; i < in.pos; ++i)
        value = value * 10 + (in.data[i] - '0');
    return value;
}

// ABI 1: DirectResult<T> (std::optional physical payload).
peg::DirectResult<ProbeVal> eval_opt(PInput& in, const Node& node)
{
    using R = peg::DirectResult<ProbeVal>;
    const std::size_t start = in.pos;
    switch (node.kind) {
    case Node::digit_run: {
        const long long v = parse_digit_run(in);
        if (v < 0) {
            in.pos = start;
            return R{};
        }
        return {peg::DirectMatch::match, std::optional<ProbeVal>{std::in_place, v}};
    }
    case Node::ch_lit:
        if (in.pos < in.size && in.data[in.pos] == static_cast<char>(node.param)) {
            ++in.pos;
            return {peg::DirectMatch::match, std::optional<ProbeVal>{std::in_place, 1}};
        }
        return R{};
    case Node::seq: {
        auto a = eval_opt(in, *node.a);
        if (!a.value)
            return R{};
        auto b = eval_opt(in, *node.b);
        if (!b.value) {
            in.pos = start;
            return R{};
        }
        return {peg::DirectMatch::match,
                std::optional<ProbeVal>{std::in_place, std::move(*a.value).v + std::move(*b.value).v}};
    }
    case Node::alt: {
        auto a = eval_opt(in, *node.a);
        if (a.value)
            return a;
        in.pos = start;
        auto b = eval_opt(in, *node.b);
        if (!b.value)
            in.pos = start;
        return b;
    }
    case Node::plus: {
        long long sum = 0;
        std::size_t count = 0;
        while (true) {
            const std::size_t before = in.pos;
            auto child = eval_opt(in, *node.a);
            if (!child.value) {
                in.pos = before;
                break;
            }
            sum += child.value->v;
            ++count;
            if (in.pos == before)
                break;
        }
        if (count == 0)
            return R{};
        return {peg::DirectMatch::match, std::optional<ProbeVal>{std::in_place, sum}};
    }
    case Node::rule: {
        auto body = eval_opt(in, *node.a);
        if (!body.value) {
            in.pos = start;
            return R{};
        }
        const long long result = node.act ? node.act(body.value->v, node.param) : body.value->v;
        return {peg::DirectMatch::match, std::optional<ProbeVal>{std::in_place, result}};
    }
    }
    return R{};
}

// ABI 2: DirectMatch + DirectSlot<T>& out parameter.
peg::DirectMatch eval_slot(PInput& in, const Node& node, peg::DirectSlot<ProbeVal>& out)
{
    const std::size_t start = in.pos;
    out.reset();
    switch (node.kind) {
    case Node::digit_run: {
        const long long v = parse_digit_run(in);
        if (v < 0) {
            in.pos = start;
            return peg::DirectMatch::fail;
        }
        out.emplace(v);
        return peg::DirectMatch::match;
    }
    case Node::ch_lit:
        if (in.pos < in.size && in.data[in.pos] == static_cast<char>(node.param)) {
            ++in.pos;
            out.emplace(1);
            return peg::DirectMatch::match;
        }
        return peg::DirectMatch::fail;
    case Node::seq: {
        peg::DirectSlot<ProbeVal> a, b;
        if (eval_slot(in, *node.a, a) != peg::DirectMatch::match)
            return peg::DirectMatch::fail;
        if (eval_slot(in, *node.b, b) != peg::DirectMatch::match) {
            in.pos = start;
            return peg::DirectMatch::fail;
        }
        out.emplace(a.move_out().v + b.move_out().v);
        return peg::DirectMatch::match;
    }
    case Node::alt: {
        if (eval_slot(in, *node.a, out) == peg::DirectMatch::match)
            return peg::DirectMatch::match;
        out.reset();
        in.pos = start;
        if (eval_slot(in, *node.b, out) == peg::DirectMatch::match)
            return peg::DirectMatch::match;
        out.reset();
        in.pos = start;
        return peg::DirectMatch::fail;
    }
    case Node::plus: {
        long long sum = 0;
        std::size_t count = 0;
        while (true) {
            const std::size_t before = in.pos;
            peg::DirectSlot<ProbeVal> child;
            if (eval_slot(in, *node.a, child) != peg::DirectMatch::match) {
                in.pos = before;
                break;
            }
            sum += child.move_out().v;
            ++count;
            if (in.pos == before)
                break;
        }
        if (count == 0) {
            in.pos = start;
            return peg::DirectMatch::fail;
        }
        out.emplace(sum);
        return peg::DirectMatch::match;
    }
    case Node::rule: {
        peg::DirectSlot<ProbeVal> body;
        if (eval_slot(in, *node.a, body) != peg::DirectMatch::match) {
            in.pos = start;
            return peg::DirectMatch::fail;
        }
        const long long value = body.move_out().v;
        const long long result = node.act ? node.act(value, node.param) : value;
        out.emplace(result);
        return peg::DirectMatch::match;
    }
    }
    return peg::DirectMatch::fail;
}

// ABI 3: defunctionalized stack continuation (fixed function pointer + closure
// address). Synchronous child calls keep closure storage alive on the C++ stack
// and avoid cross-rule template instantiation growth.
struct Cont
{
    peg::DirectMatch (*fn)(void*, ProbeVal&&);
    void* env;
};

peg::DirectMatch eval_cont(PInput& in, const Node& node, Cont k);

struct CallOuterEnv
{
    Cont outer;
    const Node* node;
};

peg::DirectMatch rule_cont_fn(void* env, ProbeVal&& value)
{
    auto* self = static_cast<CallOuterEnv*>(env);
    const long long result = self->node->act ? self->node->act(value.v, self->node->param) : value.v;
    return self->outer.fn(self->outer.env, ProbeVal{result});
}

struct SeqContEnv
{
    PInput* in;
    const Node* rhs_node;
    Cont outer;
};

peg::DirectMatch seq_cont_fn(void* env, ProbeVal&& first)
{
    auto* self = static_cast<SeqContEnv*>(env);
    struct Finish
    {
        long long first;
        Cont outer;
        static peg::DirectMatch run(void* address, ProbeVal&& second)
        {
            auto* f = static_cast<Finish*>(address);
            return f->outer.fn(f->outer.env, ProbeVal{f->first + second.v});
        }
    } finish{first.v, self->outer};
    return eval_cont(*self->in, *self->rhs_node, Cont{Finish::run, &finish});
}

peg::DirectMatch eval_cont(PInput& in, const Node& node, Cont k)
{
    const std::size_t start = in.pos;
    switch (node.kind) {
    case Node::digit_run: {
        const long long v = parse_digit_run(in);
        if (v < 0) {
            in.pos = start;
            return peg::DirectMatch::fail;
        }
        return k.fn(k.env, ProbeVal{v});
    }
    case Node::ch_lit:
        if (in.pos < in.size && in.data[in.pos] == static_cast<char>(node.param)) {
            ++in.pos;
            return k.fn(k.env, ProbeVal{1});
        }
        return peg::DirectMatch::fail;
    case Node::seq: {
        SeqContEnv env{&in, node.b, k};
        const peg::DirectMatch st = eval_cont(in, *node.a, Cont{seq_cont_fn, &env});
        if (st != peg::DirectMatch::match)
            in.pos = start;
        return st;
    }
    case Node::alt: {
        const peg::DirectMatch first = eval_cont(in, *node.a, k);
        if (first == peg::DirectMatch::match)
            return first;
        in.pos = start;
        const peg::DirectMatch second = eval_cont(in, *node.b, k);
        if (second != peg::DirectMatch::match)
            in.pos = start;
        return second;
    }
    case Node::plus: {
        long long sum = 0;
        std::size_t count = 0;
        struct AddOne
        {
            long long* sum;
            static peg::DirectMatch run(void* address, ProbeVal&& value)
            {
                *static_cast<AddOne*>(address)->sum += value.v;
                return peg::DirectMatch::match;
            }
        } add{&sum};
        while (true) {
            const std::size_t before = in.pos;
            const peg::DirectMatch st = eval_cont(in, *node.a, Cont{AddOne::run, &add});
            if (st != peg::DirectMatch::match) {
                in.pos = before;
                break;
            }
            ++count;
            if (in.pos == before)
                break;
        }
        if (count == 0) {
            in.pos = start;
            return peg::DirectMatch::fail;
        }
        return k.fn(k.env, ProbeVal{sum});
    }
    case Node::rule: {
        CallOuterEnv env{k, &node};
        const peg::DirectMatch st = eval_cont(in, *node.a, Cont{rule_cont_fn, &env});
        if (st != peg::DirectMatch::match)
            in.pos = start;
        return st;
    }
    }
    return peg::DirectMatch::fail;
}

__declspec(noinline) peg::DirectResult<ProbeVal> entry_opt(PInput& in, const Node& root)
{
    return eval_opt(in, root);
}

__declspec(noinline) peg::DirectMatch entry_slot(PInput& in, const Node& root, ProbeVal& value)
{
    peg::DirectSlot<ProbeVal> slot;
    const peg::DirectMatch st = eval_slot(in, root, slot);
    if (st == peg::DirectMatch::match)
        value = slot.move_out();
    return st;
}

__declspec(noinline) peg::DirectMatch entry_cont(PInput& in, const Node& root, ProbeVal& value)
{
    struct Final
{
    ProbeVal* out;
    static peg::DirectMatch run(void* env, ProbeVal&& v)
    {
        static_cast<Final*>(env)->out->v = v.v;
        return peg::DirectMatch::match;
    }
} final{&value};
    return eval_cont(in, root, Cont{Final::run, &final});
}

} // namespace

int main(int argc, char** argv)
{
    bool quick = argc > 1 && std::strcmp(argv[1], "--quick") == 0;
    // Grammar: root = plus(rule alt(rule b >> 'x' ACT bump 1, rule b)) with rule b = digit_run ACT identity.
    Node digit{Node::digit_run, nullptr, nullptr, 0, nullptr};
    Node num_rule{Node::rule, &digit, nullptr, 0, pass_act};
    Node plus_lit{Node::ch_lit, nullptr, nullptr, 'x', nullptr};
    Node branch1_seq{Node::seq, &num_rule, &plus_lit, 0, nullptr};
    Node branch1{Node::rule, &branch1_seq, nullptr, 7, bump_act};
    Node branch2{Node::rule, &num_rule, nullptr, 0, pass_act};
    Node choice{Node::alt, &branch1, &branch2, 0, nullptr};
    Node item{Node::rule, &choice, nullptr, 0, pass_act};
    Node items{Node::plus, &item, nullptr, 0, nullptr};

    std::string input;
    for (int i = 0; i < (quick ? 40 : 200); ++i)
        input += "12x";
    input += "12";

    const int iters = quick ? 20 : 2000;
    std::printf("abi\tms\tmoves\tcopies\tctor_from_default\tdtors\tvalue\tok\n");
    for (int mode = 0; mode < 3; ++mode) {
        ProbeVal::moves = ProbeVal::copies = ProbeVal::dtors = 0;
        double best_ms = 1e100;
        long long last_value = 0;
        bool ok = true;
        for (int trial = 0; trial < 5; ++trial) {
            long long checksum = 0;
            const auto t0 = std::chrono::steady_clock::now();
            for (int i = 0; i < iters; ++i) {
                PInput pin{input.data(), input.size(), 0};
                ProbeVal result;
                peg::DirectMatch st = peg::DirectMatch::fail;
                if (mode == 0) {
                    auto r = entry_opt(pin, items);
                    st = r.value ? peg::DirectMatch::match : peg::DirectMatch::fail;
                    if (r.value)
                        result = std::move(*r.value);
                } else if (mode == 1) {
                    st = entry_slot(pin, items, result);
                } else {
                    st = entry_cont(pin, items, result);
                }
                if (st == peg::DirectMatch::match)
                    checksum += result.v;
            }
            const auto t1 = std::chrono::steady_clock::now();
            (void)0;
            const double ms =
                std::chrono::duration<double, std::milli>(t1 - t0).count() / iters;
            best_ms = std::min(best_ms, ms);
            last_value = checksum / iters;
            ok = last_value > 0 && checksum != 0;
        }
        const char* name = mode == 0 ? "optional" : (mode == 1 ? "out_slot" : "continuation");
        std::printf("%s\t%.6f\t%zu\t%zu\t%zu\t%zu\t%lld\t%d\n", name, best_ms, ProbeVal::moves,
                    ProbeVal::copies, std::size_t{0}, ProbeVal::dtors, last_value, ok ? 1 : 0);
    }
    return 0;
}
