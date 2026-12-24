// S4 gate: monotonic arena vs real AST undo journal vs capture-none events+fold.
#if defined(PEGLIB_TXN_ALLOC_TRACKING)
#include <algorithm>
#include <cstdint>
#include <limits>
#include <new>
#include <malloc.h>

namespace
{
std::size_t g_alloc_bytes = 0, g_alloc_calls = 0, g_live_bytes = 0, g_live_peak = 0;
bool g_track = false;
void* alloc_tracked(std::size_t size, std::size_t align)
{
    const std::size_t a = (std::max)(align, static_cast<std::size_t>(__STDCPP_DEFAULT_NEW_ALIGNMENT__));
    const std::size_t payload = (std::max)(size, std::size_t{1});
    void* base = _aligned_malloc(payload + a - 1 + sizeof(void*) * 2, a);
    if (!base) throw std::bad_alloc{};
    const auto addr = reinterpret_cast<std::uintptr_t>(base);
    const auto aligned = (addr + sizeof(void*) * 2 + a - 1) & ~(a - 1);
    auto* hdr = reinterpret_cast<std::size_t*>(aligned) - 2;
    hdr[0] = payload; hdr[1] = reinterpret_cast<std::size_t>(base);
    if (g_track) {
        g_alloc_bytes += payload; ++g_alloc_calls; g_live_bytes += payload;
        if (g_live_bytes > g_live_peak) g_live_peak = g_live_bytes;
    }
    return reinterpret_cast<void*>(aligned);
}
void free_tracked(void* ptr) noexcept
{
    if (!ptr) return;
    auto* hdr = reinterpret_cast<std::size_t*>(ptr) - 2;
    const std::size_t payload = hdr[0];
    if (g_track) g_live_bytes -= payload;
    _aligned_free(reinterpret_cast<void*>(hdr[1]));
}
}
void* operator new(std::size_t n) { return alloc_tracked(n, __STDCPP_DEFAULT_NEW_ALIGNMENT__); }
void* operator new[](std::size_t n) { return alloc_tracked(n, __STDCPP_DEFAULT_NEW_ALIGNMENT__); }
void* operator new(std::size_t n, std::align_val_t a) { return alloc_tracked(n, static_cast<std::size_t>(a)); }
void* operator new[](std::size_t n, std::align_val_t a) { return alloc_tracked(n, static_cast<std::size_t>(a)); }
void operator delete(void* p) noexcept { free_tracked(p); }
void operator delete[](void* p) noexcept { free_tracked(p); }
void operator delete(void* p, std::size_t) noexcept { free_tracked(p); }
void operator delete[](void* p, std::size_t) noexcept { free_tracked(p); }
void operator delete(void* p, std::align_val_t) noexcept { free_tracked(p); }
void operator delete[](void* p, std::align_val_t) noexcept { free_tracked(p); }
#endif

#include "peglib.h"
#include "lua/ast.h"
#include "lua/parser_grammar.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
using ys::lua::AstDocument;
using ys::lua::AstNode;
using ys::lua::BinOp;
using ys::lua::BinOpKind;
using ys::lua::Block;
using ys::lua::IntLit;
using ys::lua::get;
using ys::lua::holds;
using ys::lua::parserconv::make_ast;

struct User
{
    AstDocument* doc = nullptr;
};

struct PEG_GRAMMAR(BenchAst, AstNode)
{
    RULE(num, AstNode) { return +tok(digit); };
    ACT(num) = [](auto& c, peg::Span sp, std::vector<char> ds) -> AstNode {
        long long v = 0;
        for (char ch : ds)
            v = v * 10 + (ch - '0');
        return make_ast(c, IntLit{v, sp.start, sp.end});
    };
    RULE(term, AstNode) { return num >> *((peg::tok('*') | peg::tok('/')) >> num); };
    ACT(term) = [](auto& c, peg::Span sp, AstNode first,
                   std::vector<std::tuple<char, AstNode>> rest) -> AstNode {
        AstNode acc = first;
        for (const auto& [op, rhs] : rest) {
            BinOp node;
            node.op = op == '*' ? BinOpKind::Mul : BinOpKind::Div;
            node.lhs = acc;
            node.rhs = rhs;
            node.start = sp.start;
            node.end = sp.end;
            acc = make_ast(c, node);
        }
        return acc;
    };
    RULE(sum, AstNode) { return term >> *((peg::tok('+') | peg::tok('-')) >> term); };
    ACT(sum) = [](auto& c, peg::Span sp, AstNode first,
                  std::vector<std::tuple<char, AstNode>> rest) -> AstNode {
        AstNode acc = first;
        for (const auto& [op, rhs] : rest) {
            BinOp node;
            node.op = op == '+' ? BinOpKind::Add : BinOpKind::Sub;
            node.lhs = acc;
            node.rhs = rhs;
            node.start = sp.start;
            node.end = sp.end;
            acc = make_ast(c, node);
        }
        return acc;
    };
    RULE(assign, AstNode) { return sum >> ch('=') >> sum; };
    ACT(assign) = [](auto& c, peg::Span sp, AstNode lhs, AstNode rhs) -> AstNode {
        BinOp node;
        node.op = BinOpKind::Eq;
        node.lhs = lhs;
        node.rhs = rhs;
        node.start = sp.start;
        node.end = sp.end;
        return make_ast(c, node);
    };
    RULE(plain, AstNode) { return eps >> sum; };
    RULE(stmt, AstNode) { return (assign | plain) >> ch(';'); };
    RULE(root, AstNode) { return *stmt >> eof; };
    ACT(root) = [](auto& c, peg::Span sp, std::vector<AstNode> stmts) -> AstNode {
        Block block;
        block.stmts = std::move(stmts);
        block.start = sp.start;
        block.end = sp.end;
        return make_ast(c, block);
    };
    PEG_START(root);
};

std::uint64_t hash_node(const AstNode& n)
{
    if (holds<IntLit>(n))
        return 0x100000001b3ULL ^ static_cast<std::uint64_t>(get<IntLit>(n).value);
    if (holds<BinOp>(n)) {
        const auto& b = get<BinOp>(n);
        return (hash_node(b.lhs) * 1315423911ULL) ^ (hash_node(b.rhs) + static_cast<unsigned>(b.op));
    }
    std::uint64_t h = get<Block>(n).stmts.size() + 0x9e3779b97f4a7c15ULL;
    for (const auto& c : get<Block>(n).stmts)
        h = h * 1099511628211ULL + hash_node(c);
    return h;
}

struct MonotonicAstBackend
{
    AstDocument* doc = nullptr;
    explicit MonotonicAstBackend(AstDocument& d) noexcept : doc{&d} {}

    template<class T, class Txn, class... A>
    AstNode make_tracked(Txn&, A&&... args)
    {
        return doc->make<T>(std::forward<A>(args)...);
    }

    template<class Txn>
    ys::lua::AstText add_text_tracked(Txn&, std::string_view text)
    {
        return doc->add_text(text);
    }

    void destroy_value(std::uint8_t) noexcept {}
    void release_block(std::uint8_t) noexcept {}
    void restore_text(std::uint8_t, const peg::TextUndo&) noexcept {}
};

struct MonotonicTransaction
{
    using Mark = std::monostate;
    MonotonicAstBackend m_backend;
    explicit MonotonicTransaction(AstDocument& d) noexcept : m_backend{d} {}
    Mark mark() const noexcept { return {}; }
    void rewind(Mark) noexcept {}
    MonotonicAstBackend& backend() noexcept { return m_backend; }
};

enum class Mode { capture, mono, undo };

struct Outcome
{
    bool ok = false;
    std::size_t nodes = 0;
    std::uint64_t hash = 0;
    std::size_t mark = 0;
};

Outcome run_once(Mode mode, const std::string& input)
{
    AstDocument doc;
    if (mode == Mode::capture) {
        peg::Context<char, User, peg::diag_none> ctx{input, User{&doc}};
        auto r = BenchAst::parse_ast_capture(ctx);
        if (!r || ctx.mark() != input.size())
            return {false, doc.node_count(), 0, ctx.mark()};
        return {true, doc.node_count(), hash_node(*r), ctx.mark()};
    }
    peg::Context<char, User, peg::diag_none> ctx{input, User{&doc}};
    if (mode == Mode::undo) {
        peg::SemanticTransaction<ys::lua::detail::AstUndoBackend> txn{
            ys::lua::detail::AstUndoBackend{doc}};
        auto r = peg::detail::run_direct_context<peg::DirectDemand::build, BenchAst, BenchAst::root_tag>(
            ctx, std::move(txn), peg::EmptyDirectStats{});
        if (r.status != peg::DirectMatch::match || !r.value || ctx.mark() != input.size())
            return {false, doc.node_count(), 0, ctx.mark()};
        return {true, doc.node_count(), hash_node(*r.value), ctx.mark()};
    }
    MonotonicTransaction txn{doc};
    auto r = peg::detail::run_direct_context<peg::DirectDemand::build, BenchAst, BenchAst::root_tag>(
        ctx, std::move(txn), peg::EmptyDirectStats{});
    if (r.status != peg::DirectMatch::match || !r.value || ctx.mark() != input.size())
        return {false, doc.node_count(), 0, ctx.mark()};
    return {true, doc.node_count(), hash_node(*r.value), ctx.mark()};
}

double time_batch(Mode mode, const std::string& input, int iterations)
{
    volatile std::size_t sink = 0;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < iterations; ++i) {
        AstDocument doc;
        if (mode == Mode::capture) {
            peg::Context<char, User, peg::diag_none> ctx{input, User{&doc}};
            auto r = BenchAst::parse_ast_capture(ctx);
            sink = sink + ctx.mark() + (r ? 1u : 0u);
        } else {
            peg::Context<char, User, peg::diag_none> ctx{input, User{&doc}};
            if (mode == Mode::undo) {
                peg::SemanticTransaction<ys::lua::detail::AstUndoBackend> txn{
                    ys::lua::detail::AstUndoBackend{doc}};
                auto r = peg::detail::run_direct_context<peg::DirectDemand::build, BenchAst,
                                                         BenchAst::root_tag>(
                    ctx, std::move(txn), peg::EmptyDirectStats{});
                sink = sink + ctx.mark() + static_cast<std::size_t>(r.status);
            } else {
                MonotonicTransaction txn{doc};
                auto r = peg::detail::run_direct_context<peg::DirectDemand::build, BenchAst,
                                                         BenchAst::root_tag>(
                    ctx, std::move(txn), peg::EmptyDirectStats{});
                sink = sink + ctx.mark() + static_cast<std::size_t>(r.status);
            }
        }
    }
    const auto t1 = std::chrono::steady_clock::now();
    (void)sink;
    return std::chrono::duration<double, std::milli>(t1 - t0).count() / iterations;
}

double median(std::vector<double> v)
{
    std::sort(v.begin(), v.end());
    const auto n = v.size();
    return n % 2 ? v[n / 2] : (v[n / 2 - 1] + v[n / 2]) / 2.0;
}

void compare_round_robin(const std::string& input, int rounds, int iters)
{
    for (int i = 0; i < 5; ++i) {
        time_batch(Mode::capture, input, iters / 2 + 1);
        time_batch(Mode::mono, input, iters / 2 + 1);
        time_batch(Mode::undo, input, iters / 2 + 1);
    }
    const Mode all[3] = {Mode::capture, Mode::mono, Mode::undo};
    std::vector<double> t[3];
    std::vector<double> u_over_c, m_over_c, m_over_u, self_pairs;
    for (int r = 0; r < rounds; ++r) {
        double times[3]{};
        for (int k = 0; k < 3; ++k) {
            const int idx = (r % 2 == 0) ? (k + r) % 3 : (2 - (k + r) % 3 + 3) % 3;
            times[idx] = time_batch(all[idx], input, iters);
        }
        for (int j = 0; j < 3; ++j) t[j].push_back(times[j]);
        u_over_c.push_back(times[2] / times[0]);
        m_over_c.push_back(times[1] / times[0]);
        m_over_u.push_back(times[1] / times[2]);
    }
    for (int r = 1; r < rounds; r += 2)
        self_pairs.push_back(t[0][r] / t[0][r - 1]);

    const double c = median(t[0]), m = median(t[1]), u = median(t[2]);
    std::printf("mode_ms median: capture=%.4f mono=%.4f undo=%.4f\n", c, m, u);
    std::printf("undo/capture median_ratio=%.3f round_range=%.3f..%.3f\n",
                median(u_over_c), *std::min_element(u_over_c.begin(), u_over_c.end()),
                *std::max_element(u_over_c.begin(), u_over_c.end()));
    std::printf("mono/capture median_ratio=%.3f round_range=%.3f..%.3f\n",
                median(m_over_c), *std::min_element(m_over_c.begin(), m_over_c.end()),
                *std::max_element(m_over_c.begin(), m_over_c.end()));
    std::printf("mono/undo median_ratio=%.3f round_range=%.3f..%.3f\n",
                median(m_over_u), *std::min_element(m_over_u.begin(), m_over_u.end()),
                *std::max_element(m_over_u.begin(), m_over_u.end()));
    std::printf("capture adjacent self check=%.3f\n", median(self_pairs));
    std::printf("medians_ratio: mono/capture=%.3f undo/capture=%.3f mono/undo=%.3f\n",
                m / c, u / c, m / u);
}

#if defined(PEGLIB_TXN_MEMORY_DRIVER)
Outcome run_mode_sample_retained(Mode mode, const std::string& input)
{
    AstDocument doc;
    Outcome out;
    g_alloc_bytes = g_alloc_calls = g_live_bytes = g_live_peak = 0;
    g_track = true;
    if (mode == Mode::capture) {
        peg::Context<char, User, peg::diag_none> ctx{input, User{&doc}};
        auto r = BenchAst::parse_ast_capture(ctx);
        out = {r.has_value() && ctx.mark() == input.size(), doc.node_count(),
               r ? hash_node(*r) : 0, ctx.mark()};
    } else if (mode == Mode::undo) {
        peg::Context<char, User, peg::diag_none> ctx{input, User{&doc}};
        peg::SemanticTransaction<ys::lua::detail::AstUndoBackend> txn{
            ys::lua::detail::AstUndoBackend{doc}};
        auto r = peg::detail::run_direct_context<peg::DirectDemand::build, BenchAst, BenchAst::root_tag>(
            ctx, std::move(txn), peg::EmptyDirectStats{});
        out = {r.status == peg::DirectMatch::match && r.value.has_value() && ctx.mark() == input.size(),
               doc.node_count(), r.value ? hash_node(*r.value) : 0, ctx.mark()};
    } else {
        peg::Context<char, User, peg::diag_none> ctx{input, User{&doc}};
        MonotonicTransaction txn{doc};
        auto r = peg::detail::run_direct_context<peg::DirectDemand::build, BenchAst, BenchAst::root_tag>(
            ctx, std::move(txn), peg::EmptyDirectStats{});
        out = {r.status == peg::DirectMatch::match && r.value.has_value() && ctx.mark() == input.size(),
               doc.node_count(), r.value ? hash_node(*r.value) : 0, ctx.mark()};
    }
    const std::size_t retained = g_live_bytes;
    g_track = false;
    std::printf("%s\t%zu\t%zu\t%zu\t%zu\t%zu\t%d\n",
                mode == Mode::capture ? "capture" : (mode == Mode::mono ? "mono" : "undo"),
                g_alloc_bytes, g_alloc_calls, g_live_peak, retained, out.nodes, out.ok ? 1 : 0);
    return out;
}
#endif

} // namespace

int main(int argc, char** argv)
{
    (void)argc;
    (void)argv;
    SetProcessAffinityMask(GetCurrentProcess(), 1);
    SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS);

    std::string input;
    for (int i = 0; i < 300; ++i) {
        input += (i % 2 == 0) ? "1+2*3;" : "12+3=4*5+6;";
    }

#if defined(PEGLIB_TXN_MEMORY_DRIVER)
    for (int mode = 0; mode < 3; ++mode)
        (void)run_once(static_cast<Mode>(mode), input);
    std::printf("mode\tallocated\tcalls\tlive_peak\tretained\tnodes\tok\n");
    for (int mode = 0; mode < 3; ++mode)
        (void)run_mode_sample_retained(static_cast<Mode>(mode), input);
    return 0;
#else
    const Outcome cap = run_once(Mode::capture, input);
    const Outcome mono = run_once(Mode::mono, input);
    const Outcome undo = run_once(Mode::undo, input);
    const bool consistent = cap.ok && mono.ok && undo.ok && cap.hash == mono.hash &&
                            cap.hash == undo.hash && undo.nodes == cap.nodes && mono.nodes >= cap.nodes;
    std::printf("capture_nodes=%zu mono_nodes=%zu undo_nodes=%zu consistent=%d discarded=%zu\n",
                cap.nodes, mono.nodes, undo.nodes, consistent ? 1 : 0, mono.nodes - cap.nodes);
    if (!consistent) return 1;
    compare_round_robin(input, 12, 20);
    return 0;
#endif
}
