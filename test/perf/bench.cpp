// ---------------------------------------------------------------------------
// peglib generic PEG benchmark harness.
//
// Output is tab-separated with a header line (never registered with ctest):
//
//   pair  workload  suite  bytes  iters  ms  mib_s  nodes  memo  matcher_calls
//   mode  semantic_digest  diagnostic_digest  ok  consumed  counters
//   `mode` carries executor/policy (e.g. direct-ast/diag_none on peglib_bench_none).
//
// Modes:
//   --mode all|legacy,json,ast,lr,memo   comma-separated suite selection
//                                       (default: all)
//   --executor all|tree|capture|direct executor filter (default: all; direct opt-in outside diag_none build)
//   --iterations N --warmup N           override inner timed/warmup counts
//                                       (default keeps historical sizes/counts)
//   --quick                             smoke mode: reduced input sizes,
//                                       1 warmup + 1 timed iteration. Not a
//                                       performance measurement.
//   --capture-lr / --lr-tree / --lr-capture
//                                       legacy LR-only selection
//   --depth N [N ...]                   deep-nest depth ceiling probe
//   --sizes                             Context state struct sizes
//
// Contracts:
//   - Legacy (legacy suite) inputs, iteration counts and timed bodies match
//     the historical baseline; semantic/AST fingerprints and diagnostic text
//     formatting run only in an untimed canonical pass per row.
//   - semantic_digest covers parse success, folded value (for AST rows) and
//     consumed position (or furthest failure position for failed rows).
//     Cross-executor pairs (same `pair` id) must agree on semantic_digest.
//   - diagnostic_digest covers furthest failure position and expected items;
//     compare full against full and single against single (the binary's
//     policy is in `mode`, never across policies).
//   - matcher_calls counts match-time `matcher(...)` invocations in one parse.
//
// MSVC memory instrumentation is compiled into separate targets
// (PEGLIB_GENERIC_MEMORY_DRIVER), never into the timing executables.
// ---------------------------------------------------------------------------
#include "peglib.h"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <tuple>
#include <utility>
#include <vector>

#include "fixtures.hpp"

#if defined(PEGLIB_GENERIC_ALLOCATION_TRACKING)
#include <limits>
#include <new>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <malloc.h>

namespace
{
struct AllocationHeader
{
    void* base;
    std::size_t size;
    bool tracked;
};

std::size_t allocated_bytes = 0;
std::size_t allocation_count = 0;
std::size_t live_bytes = 0;
std::size_t live_peak_bytes = 0;
bool track_allocations = false;

void* tracked_allocate(std::size_t size, std::size_t alignment)
{
    alignment = std::max(alignment, static_cast<std::size_t>(__STDCPP_DEFAULT_NEW_ALIGNMENT__));
    const std::size_t payload = std::max<std::size_t>(size, 1);
    if (payload > std::numeric_limits<std::size_t>::max() - alignment - sizeof(AllocationHeader)) {
        throw std::bad_array_new_length{};
    }
    void* base = _aligned_malloc(payload + alignment - 1 + sizeof(AllocationHeader), alignment);
    if (base == nullptr) {
        throw std::bad_alloc{};
    }
    const auto address = reinterpret_cast<std::uintptr_t>(base);
    const auto aligned = (address + sizeof(AllocationHeader) + alignment - 1) & ~(alignment - 1);
    auto* header = reinterpret_cast<AllocationHeader*>(aligned) - 1;
    *header = AllocationHeader{base, payload, track_allocations};
    if (track_allocations) {
        allocated_bytes += payload;
        ++allocation_count;
        live_bytes += payload;
        live_peak_bytes = std::max(live_peak_bytes, live_bytes);
    }
    return header + 1;
}

void tracked_deallocate(void* pointer) noexcept
{
    if (pointer == nullptr) {
        return;
    }
    auto* header = static_cast<AllocationHeader*>(pointer) - 1;
    if (header->tracked) {
        live_bytes -= header->size;
    }
    _aligned_free(header->base);
}
} // namespace

void* operator new(std::size_t size) { return tracked_allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__); }
void* operator new[](std::size_t size)
{
    return tracked_allocate(size, __STDCPP_DEFAULT_NEW_ALIGNMENT__);
}
void* operator new(std::size_t size, std::align_val_t alignment)
{
    return tracked_allocate(size, static_cast<std::size_t>(alignment));
}
void* operator new[](std::size_t size, std::align_val_t alignment)
{
    return tracked_allocate(size, static_cast<std::size_t>(alignment));
}
void operator delete(void* pointer) noexcept { tracked_deallocate(pointer); }
void operator delete[](void* pointer) noexcept { tracked_deallocate(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { tracked_deallocate(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { tracked_deallocate(pointer); }
void operator delete(void* pointer, std::align_val_t) noexcept { tracked_deallocate(pointer); }
void operator delete[](void* pointer, std::align_val_t) noexcept { tracked_deallocate(pointer); }
void operator delete(void* pointer, std::size_t, std::align_val_t) noexcept
{
    tracked_deallocate(pointer);
}
void operator delete[](void* pointer, std::size_t, std::align_val_t) noexcept
{
    tracked_deallocate(pointer);
}
#endif // PEGLIB_GENERIC_ALLOCATION_TRACKING

#if defined(PEGLIB_GENERIC_MEMORY_DRIVER)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace
{

#if defined(PEGLIB_BENCH_DIAG_SINGLE)
using DiagPolicy = peg::diag_single;
inline constexpr const char* diag_policy_name = "diag_single";
#elif defined(PEGLIB_BENCH_DIAG_NONE)
using DiagPolicy = peg::diag_none;
inline constexpr const char* diag_policy_name = "diag_none";
#else
using DiagPolicy = peg::diag_full;
inline constexpr const char* diag_policy_name = "diag_full";
#endif

using Ctx = peg::Context<char, void, DiagPolicy>;

struct Fingerprint
{
    void number(std::uint64_t value)
    {
        for (unsigned i = 0; i < 8; ++i) {
            byte(static_cast<unsigned char>(value));
            value >>= 8;
        }
    }

    void text(std::string_view value)
    {
        number(value.size());
        for (const unsigned char c : value)
            byte(c);
    }

    [[nodiscard]] std::string str() const
    {
        char buffer[20];
        std::snprintf(buffer, sizeof(buffer), "0x%016llx", static_cast<unsigned long long>(hash));
        return std::string{buffer};
    }

private:
    void byte(unsigned char value)
    {
        hash ^= value;
        hash *= 1099511628211ULL;
    }

    std::uint64_t hash{14695981039346656037ULL};
};

template<class CtxT>
std::string rec_semantic_digest(const CtxT& ctx, bool parse_ok)
{
    Fingerprint h;
    h.text("peglib-bench-rec-v1");
    h.number(parse_ok ? 1 : 0);
    h.number(parse_ok ? ctx.mark() : ctx.furthest_failure_pos());
    return h.str();
}

template<class CtxT>
std::string value_semantic_digest(const CtxT& ctx, const std::optional<long long>& value)
{
    Fingerprint h;
    h.text("peglib-bench-val-v1");
    h.number(value.has_value() ? 1 : 0);
    h.number(value ? static_cast<std::uint64_t>(*value) : 0ULL);
    h.number(value ? ctx.mark() : ctx.furthest_failure_pos());
    return h.str();
}

template<class CtxT>
std::string value_semantic_digest(const CtxT& ctx, const std::optional<peg::Span>& value)
{
    Fingerprint h;
    h.text("peglib-bench-span-v1");
    h.number(value.has_value() ? 1 : 0);
    if (value) {
        h.number(value->start);
        h.number(value->end);
    }
    h.number(value ? ctx.mark() : ctx.furthest_failure_pos());
    return h.str();
}

template<class CtxT, class T>
std::string list_semantic_digest(const CtxT& ctx, const std::optional<std::vector<T>>& value)
{
    Fingerprint h;
    h.text("peglib-bench-list-v1");
    h.number(value.has_value() ? 1 : 0);
    if (value) {
        h.number(value->size());
        for (const auto& item : *value) {
            if constexpr (std::is_same_v<T, char>) {
                h.number(static_cast<unsigned char>(item));
            } else {
                h.number(static_cast<std::uint64_t>(item));
            }
        }
    }
    h.number(value ? ctx.mark() : ctx.furthest_failure_pos());
    return h.str();
}

template<class CtxT>
std::string diagnostic_digest_of(const CtxT& ctx)
{
    if (!ctx.has_error())
        return "-";
    Fingerprint h;
    h.text("peglib-bench-diag-v1");
    h.number(ctx.furthest_failure_pos());
    for (const auto& item : ctx.expected()) {
        h.number(static_cast<std::uint64_t>(item.kind));
        h.text(item.text);
    }
    return h.str();
}

// -------------------------------------------------------------------------
// The grammars. Each is a type: `G::parse(ctx)` matches from its PEG_START.
// -------------------------------------------------------------------------

// The JSON grammar of test/json_test.cpp, the manual ws threading variant: it
// exercises the core parse path without the skipper.
struct PEG_GRAMMAR(Json, void)
{
    RULE(ws)
    {
        return *pred([](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; });
    };
    static constexpr auto escape_seq()
    {
        return ch('\\') >> pred([](char c) {
                   return c == '"' || c == '\\' || c == '/' || c == 'b' || c == 'f' || c == 'n' ||
                          c == 'r' || c == 't' || c == 'u';
               });
    }
    static constexpr auto string_char()
    {
        return pred(
            [](char c) { return c != '"' && c != '\\' && static_cast<unsigned char>(c) >= 0x20; });
    }
    RULE(string) { return ch('"') >> *(escape_seq() | string_char()) >> ch('"'); };
    static constexpr auto integer() { return -ch('-') >> (ch('0') | (rng('1', '9') >> *digit)); }
    static constexpr auto frac() { return ch('.') >> +digit; }
    static constexpr auto exp() { return (ch('e') | ch('E')) >> -(ch('-') | ch('+')) >> +digit; }
    RULE(number) { return integer() >> -frac() >> -exp(); };
    RULE(keyword) { return lit("true") | lit("false") | lit("null"); };
    static constexpr auto comma_sep() { return ws >> ch(',') >> ws; }
    RULE(value_list) { return value >> *(comma_sep() >> value); };
    RULE(array) { return ch('[') >> ws >> -value_list >> ws >> ch(']'); };
    RULE(key_value) { return string >> ws >> ch(':') >> ws >> value; };
    RULE(member_list) { return key_value >> *(comma_sep() >> key_value); };
    RULE(object) { return ch('{') >> ws >> -member_list >> ws >> ch('}'); };
    RULE(value) { return keyword | number | object | array | string; };
    RULE(json) { return ws >> value >> ws; };
    PEG_START(json);
};

// Compact left-recursive expression grammar (`expr = expr "+" num / num`).
struct PEG_GRAMMAR(ExprLR, void)
{
    RULE(num) { return +digit; };
    RULE(expr) { return (expr >> ch('+') >> num) | num; };
    PEG_START(expr);
};

struct PEG_GRAMMAR(CaptureExprLR, peg::Span)
{
    RULE(num, peg::Span) { return lexeme(+tok(digit)); };
    ACT(num) = [](peg::Span sp, std::vector<char>) -> peg::Span {
        return sp;
    };
    RULE(tail, peg::Span) { return expr >> ch('+') >> num; };
    ACT(tail) = [](peg::Span sp, peg::Span, peg::Span) -> peg::Span {
        return sp;
    };
    RULE(expr, peg::Span) { return tail | num; };
    PEG_START(expr);
};

// Direct LR value grammar (LrDirect shape of action_test.cpp) whose root
// demands eof, so both success and failure are grammar results.
struct PEG_GRAMMAR(LrArith, long long)
{
    RULE(num, long long) { return lexeme(+tok(digit)); };
    ACT(num) = [](auto&, peg::Span, std::vector<char> digits) -> long long {
        long long value = 0;
        for (const char c : digits)
            value = value * 10 + (c - '0');
        return value;
    };
    RULE(tail, long long) { return expr >> ch('+') >> num; };
    ACT(tail) = [](auto&, peg::Span, long long l, long long r) -> long long {
        return l + r;
    };
    RULE(expr, long long) { return tail | num; };
    RULE(s, long long) { return expr >> eof; };
    PEG_START(s);
};

// Non-LR typed value grammar with disjoint FIRST sets at factor:
// factor = number | paren | neg, precedence via term/expr, ACT and fold.
struct PEG_GRAMMAR(TypedArith, long long)
{
    RULE(number, long long) { return lexeme(+tok(digit)); };
    ACT(number) = [](auto&, peg::Span, std::vector<char> digits) -> long long {
        long long value = 0;
        for (const char c : digits)
            value = value * 10 + (c - '0');
        return value;
    };
    RULE(paren, long long) { return ch('(') >> expr >> ch(')'); };
    RULE(neg, long long) { return tok('-') >> factor; };
    ACT(neg) = [](auto&, peg::Span, char, long long value) -> long long {
        return -value;
    };
    RULE(factor, long long) { return number | paren | neg; };
    RULE(addop, char) { return tok('+') | tok('-'); };
    RULE(mulop, char) { return tok('*'); };
    RULE(term, long long) { return factor >> *(mulop >> factor); };
    ACT(term) = [](auto&, peg::Span, long long first,
                   std::vector<std::tuple<char, long long>> rest) -> long long {
        long long acc = first;
        for (const auto& item : rest)
            acc *= std::get<1>(item);
        return acc;
    };
    RULE(expr, long long) { return term >> *(addop >> term); };
    ACT(expr) = [](auto&, peg::Span, long long first,
                   std::vector<std::tuple<char, long long>> rest) -> long long {
        long long acc = first;
        for (const auto& item : rest) {
            if (std::get<0>(item) == '+')
                acc += std::get<1>(item);
            else
                acc -= std::get<1>(item);
        }
        return acc;
    };
    RULE(root, long long) { return expr >> eof; };
    PEG_START(root);
};

struct PEG_GRAMMAR(NumericList, std::vector<long long>)
{
    RULE(num, long long) { return lexeme(+tok(digit)); };
    ACT(num) = [](peg::Span, std::vector<char> digits) -> long long {
        long long value = 0;
        for (const char c : digits)
            value = value * 10 + (c - '0');
        return value;
    };
    RULE(list, std::vector<long long>) { return num >> *(ch(',') >> num); };
    ACT(list) = [](long long first, std::vector<long long> rest) -> std::vector<long long> {
        rest.insert(rest.begin(), first);
        return rest;
    };
    RULE(root, std::vector<long long>) { return list >> eof; };
    PEG_START(root);
};

struct PEG_GRAMMAR(LongScalar, std::vector<char>)
{
    RULE(chars, std::vector<char>) { return lexeme(+tok(digit)); };
    PEG_START(chars);
};

// Non-LR void arithmetic grammar for legacy backtracking.
struct PEG_GRAMMAR(Arith, void)
{
    RULE(factor)
    {
        return pred([](char c) { return c >= 'a' && c <= 'z'; }) | (ch('(') >> expr >> ch(')'));
    };
    RULE(term) { return factor >> *((ch('*') | ch('/')) >> factor); };
    RULE(expr) { return term >> *((ch('+') | ch('-')) >> term); };
    PEG_START(expr);
};

struct PEG_GRAMMAR(Lua, void)
{
    RULE(Name) { return ch('a'); };
    RULE(LiteralString) { return lit("\"hello\""); };
    RULE(Numeral) { return lit("10"); };
    RULE(unop) { return ch('-') | lit("not") | ch('#') | ch('~'); };
    RULE(binop) { return lit("//") | ch('+'); };
    RULE(fieldsep) { return ch(',') | ch(';'); };
    RULE(field)
    {
        return (ch('[') >> expr >> ch(']') >> ch('=') >> expr) | (Name >> ch('=') >> expr) | expr;
    };
    RULE(fieldlist) { return field >> *(fieldsep >> field) >> -fieldsep; };
    RULE(tableconstructor) { return ch('{') >> -fieldlist >> ch('}'); };
    RULE(parlist) { return namelist >> (-(ch(',') >> lit("...")) | lit("...")); };
    RULE(retstat) { return lit("return") >> -explist >> ch(';'); };
    RULE(block) { return *stat_rule >> -retstat; };
    RULE(funcbody) { return ch('(') >> -parlist >> ch(')') >> block >> lit("end"); };
    RULE(functiondef) { return lit("function") >> funcbody; };
    RULE(args) { return (ch('(') >> -explist >> ch(')')) | tableconstructor | LiteralString; };
    RULE(functioncall) { return (prefixexp >> args) | (prefixexp >> ch(':') >> Name >> args); };
    RULE(var)
    {
        return Name | (prefixexp >> ch('[') >> expr >> ch(']')) | (prefixexp >> ch('.') >> Name);
    };
    RULE(prefixexp) { return var | functioncall | (ch('(') >> expr >> ch(')')); };
    RULE(varlist) { return var >> *(ch(',') >> var); };
    RULE(funcname) { return Name >> *(ch('.') >> Name) >> -(ch(':') >> Name); };
    RULE(label) { return lit("::") >> Name >> lit("::"); };
    RULE(attrib) { return -(ch('<') >> Name >> ch('.')); };
    RULE(attnamlist) { return Name >> attrib >> *(ch(',') >> Name >> attrib); };
    RULE(stat_rule)
    {
        return ch(';') | (varlist >> ch('=') >> explist) | functioncall | label | lit("break") |
               (lit("goto") >> Name) | (lit("do") >> block >> lit("end")) |
               (lit("while") >> expr >> lit("do") >> block >> lit("end")) |
               (lit("repeat") >> block >> lit("until") >> expr) |
               (lit("if") >> expr >> lit("then") >> block >>
                *(lit("elseif") >> expr >> lit("then") >> block) >> -(lit("else") >> block) >>
                lit("end")) |
               (lit("for") >> Name >> ch('=') >> expr >> ch(',') >> expr >> -(ch(',') >> expr) >>
                lit("do") >> block >> lit("end")) |
               (lit("for") >> namelist >> lit("in") >> explist >> lit("do") >> block >>
                lit("end")) |
               (lit("function") >> funcname >> funcbody) |
               (lit("local") >> lit("function") >> Name >> funcbody) |
               (lit("local") >> attnamlist >> -(ch('-') >> explist));
    };
    RULE(chunk) { return block; };
    RULE(expr)
    {
        return lit("nil") | lit("false") | lit("true") | lit("...") | functiondef | prefixexp |
               tableconstructor | (expr >> binop >> expr) | (unop >> expr) | Numeral |
               LiteralString;
    };
    RULE(explist) { return expr >> *(ch(',') >> expr); };
    RULE(namelist) { return Name >> *(ch(',') >> Name); };
    PEG_START(chunk);
};

// A custom expectation owns text that varies by position.
struct PositionalFailure
{
    using is_peg = void;
    template<class CtxT>
    using result_type = void;
    template<class CtxT>
    static constexpr bool produces_node = false;

    template<class CtxT>
    peg::detail::ParseResult parse(CtxT& ctx) const
    {
        ctx.record_failure(ctx.mark(),
                           peg::ExpectedItem{peg::ExpectedKind::Literal,
                                             "'at " + std::to_string(ctx.mark()) + "'"});
        return {false, nullptr};
    }
};
inline constexpr PositionalFailure positional_failure{};

struct PEG_GRAMMAR(Diagnostics, void)
{
    RULE(item) { return positional_failure | ch('x'); };
    RULE(s) { return *item >> eof; };
    PEG_START(s);
};

// Memo-revisit: `seg` tries 16 letter branches after `item`, all of which fail
// on `,` after consuming the 8 digits, and then a bare `item` matches. The same
// `item` rule at the same position is requested 17 times per segment: tree
// memoizes it once per position, capture re-evaluates it every time.
struct MemoUser
{
    std::size_t matcher_calls = 0;
};

struct CountedDigitsFn
{
    template<class CtxT>
    std::optional<peg::Span> operator()(CtxT& ctx, peg::Span) const
    {
        ++ctx.user().matcher_calls;
        const std::size_t start = ctx.mark();
        std::size_t end = start;
        while (end < ctx.input_size()) {
            const char c = ctx.at(end);
            if (c < '0' || c > '9')
                break;
            ++end;
        }
        if (end == start) {
            peg::detail::record_name(ctx, "digits");
            return std::nullopt;
        }
        return peg::Span{start, end};
    }
};

struct PEG_GRAMMAR(MemoRevisit, std::vector<peg::Span>)
{
    RULE(item, peg::Span) { return matcher(CountedDigitsFn{}); };
    RULE(seg, peg::Span)
    {
        return ((item >> ch('a')) | (item >> ch('b')) | (item >> ch('c')) | (item >> ch('d')) |
                (item >> ch('e')) | (item >> ch('f')) | (item >> ch('g')) | (item >> ch('h')) |
                (item >> ch('i')) | (item >> ch('j')) | (item >> ch('k')) | (item >> ch('l')) |
                (item >> ch('m')) | (item >> ch('n')) | (item >> ch('o')) | (item >> ch('p')) |
                item) >>
               ch(',');
    };
    RULE(root) { return *seg >> eof; };
    PEG_START(root);
};

using MemoCtx = peg::Context<char, MemoUser, DiagPolicy>;

template<class CtxT>
std::size_t matcher_calls_of(CtxT& ctx)
{
    if constexpr (requires { ctx.user().matcher_calls; })
        return ctx.user().matcher_calls;
    else
        return 0;
}

struct Obs
{
    bool ok{false};
    std::size_t nodes{0};
    std::size_t memo{0};
    std::size_t matcher_calls{0};
};

template<class CtxT>
Obs obs_of(CtxT& ctx, bool ok)
{
    return {ok, ctx.node_count(), ctx.memo_count(), matcher_calls_of(ctx)};
}

struct RowResult
{
    const char* pair{""};
    const char* workload{""};
    const char* suite{""};
    std::size_t bytes{0};
    int iters{0};
    double ms{0};
    double mib_s{0};
    Obs last{};
    std::string mode;
    std::string semantic_digest;
    std::string diagnostic_digest;
    bool ok{true};
    std::size_t consumed{0};
    std::string counters{"-"};
};

[[maybe_unused]] void print_header()
{
    std::printf("pair\tworkload\tsuite\tbytes\titers\tms\tmib_s\tnodes\tmemo\tmatcher_calls"
                "\tmode\tsemantic_digest\tdiagnostic_digest\tok\tconsumed\tcounters\n");
}

[[maybe_unused]] void print_result(const RowResult& r)
{
    const double ms = r.ms;
    const double mib_s = ms > 0 ? (static_cast<double>(r.bytes) / (1024.0 * 1024.0)) / (ms / 1000.0)
                                : 0.0;
    std::printf("%s\t%s\t%s\t%zu\t%d\t%.6f\t%.3f\t%zu\t%zu\t%zu\t%s\t%s\t%s\t%d\t%zu\t%s\n",
                r.pair,
                r.workload,
                r.suite,
                r.bytes,
                r.iters,
                ms,
                mib_s,
                r.last.nodes,
                r.last.memo,
                r.last.matcher_calls,
                r.mode.c_str(),
                r.semantic_digest.c_str(),
                r.diagnostic_digest.c_str(),
                r.ok ? 1 : 0,
                r.consumed,
                r.counters.c_str());
}

// Fresh-context timed row. `fn(ctx, canonical, sem, diag)` must only touch
// `sem`/`diag` when `canonical` is true so the timed loop allocates nothing.
template<class CtxT, class MakeCtx, class Fn>
RowResult run_fresh(const char* pair,
                    const char* name,
                    const char* suite,
                    std::string_view input,
                    int warmup,
                    int iters,
                    std::string mode,
                    std::size_t memo_limit,
                    MakeCtx make_ctx,
                    Fn&& fn)
{
    std::string sem;
    std::string diag;
    std::string scratch1;
    std::string scratch2;
    bool ok = true;
    std::size_t consumed = 0;
    std::string counters = "-";
    {
        auto ctx = make_ctx(input);
        ctx.memo_limit(memo_limit);
        const Obs obs = fn(ctx, true, sem, diag);
        consumed = ctx.mark();
        ok = obs.ok && !sem.empty();
    }
    for (int i = 0; i < warmup; ++i) {
        auto ctx = make_ctx(input);
        ctx.memo_limit(memo_limit);
        if (!fn(ctx, false, scratch1, scratch2).ok)
            ok = false;
    }
    Obs last{};
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < iters; ++i) {
        auto ctx = make_ctx(input);
        ctx.memo_limit(memo_limit);
        const Obs obs = fn(ctx, false, scratch1, scratch2);
        if (!obs.ok)
            ok = false;
        last = obs;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(t1 - t0).count();
    const double mean_ms = (secs / static_cast<double>(iters)) * 1000.0;
    return {pair, name, suite, input.size(), iters, mean_ms, 0, last, std::move(mode),
            std::move(sem), std::move(diag), ok, consumed, counters};
}

template<class CtxT, class MakeCtx, class Fn>
RowResult run_reused_row(const char* pair,
                         const char* name,
                         const char* suite,
                         std::string_view input,
                         int warmup,
                         int iters,
                         std::string mode,
                         MakeCtx make_ctx,
                         Fn&& fn)
{
    auto ctx = make_ctx(input);
    std::string sem;
    std::string diag;
    std::string scratch1;
    std::string scratch2;
    bool ok = true;
    ctx.reset(0);
    if (!fn(ctx, true, sem, diag).ok || sem.empty())
        ok = false;
    for (int i = 0; i < warmup; ++i) {
        ctx.reset(0);
        if (!fn(ctx, false, scratch1, scratch2).ok)
            ok = false;
    }
    Obs last{};
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < iters; ++i) {
        const std::size_t before = ctx.node_count();
        ctx.reset(0);
        Obs obs = fn(ctx, false, scratch1, scratch2);
        if (!obs.ok)
            ok = false;
        obs.nodes = ctx.node_count() - before;
        last = obs;
    }
    const auto t1 = std::chrono::steady_clock::now();
    const double secs = std::chrono::duration<double>(t1 - t0).count();
    const double mean_ms = (secs / static_cast<double>(iters)) * 1000.0;
    return {pair, name, suite, input.size(), iters, mean_ms, 0, last, std::move(mode),
            std::move(sem), std::move(diag), ok};
}

// Body helpers (legacy bodies preserved verbatim in timed mode).
template<class G>
bool whole(Ctx& ctx)
{
    return G::parse(ctx) && ctx.ended();
}

template<class G>
bool end_failure(Ctx& ctx)
{
    return !G::parse(ctx) && ctx.furthest_failure_pos() == ctx.input_size() &&
           ctx.take_error().has_value();
}

[[maybe_unused]] std::string tree_mode_name()
{
    return std::string{"tree/"} + diag_policy_name;
}

[[maybe_unused]] std::string capture_rec_mode_name()
{
    return std::string{"capture-recognize/"} + diag_policy_name;
}

[[maybe_unused]] std::string direct_ast_mode_name()
{
    return std::string{"direct-ast/"} + diag_policy_name;
}

[[maybe_unused]] std::string direct_rec_mode_name()
{
    return std::string{"direct-recognize/"} + diag_policy_name;
}

[[maybe_unused]] std::string capture_ast_mode_name()
{
    return std::string{"capture-ast/"} + diag_policy_name;
}

int depth_arg(const char* text)
{
    int depth = 0;
    const char* last = text + std::strlen(text);
    const auto r = std::from_chars(text, last, depth);
    if (r.ec != std::errc{} || r.ptr != last || depth < 1)
        return -1;
    return depth;
}


#if defined(__SANITIZE_ADDRESS__)
#define PEGLIB_BENCH_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PEGLIB_BENCH_ASAN 1
#endif
#endif

constexpr int deep_nest_depth()
{
#if defined(PEGLIB_BENCH_ASAN) || (defined(_MSC_VER) && !defined(NDEBUG))
    return 500;
#else
    return 1500;
#endif
}

[[maybe_unused]] int depth_run(int count, char** depths)
{
    if (count < 1) {
        std::fprintf(stderr, "--depth needs at least one depth\n");
        return 2;
    }
    for (int i = 0; i < count; ++i) {
        if (depth_arg(depths[i]) < 1) {
            std::fprintf(stderr, "not a depth: %s\n", depths[i]);
            return 2;
        }
    }
    std::printf("%8s %8s %6s %11s %9s %4s\n", "depth", "size(B)", "iters", "ns/parse", "ns/level", "ok");
    bool all_ok = true;
    for (int i = 0; i < count; ++i) {
        const int depth = depth_arg(depths[i]);
        const auto input = peglib_bench::fixtures::deeply_nested_json(static_cast<std::size_t>(depth));
        int iters = 0;
        double total_ms = 0;
        bool ok = true;
        for (int w = 0; w < 1; ++w) {
            Ctx ctx{input};
            ok = whole<Json>(ctx) && ok;
        }
        const auto t0 = std::chrono::steady_clock::now();
        for (int it = 0; it < 7; ++it) {
            Ctx ctx{input};
            if (!whole<Json>(ctx))
                ok = false;
            ++iters;
        }
        total_ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        all_ok = all_ok && ok;
        const double ns_per_parse = (total_ms / static_cast<double>(iters)) * 1e6;
        std::printf("%8d %8zu %6d %11.0f %9.0f %4d\n",
                    depth,
                    input.size(),
                    iters,
                    ns_per_parse,
                    ns_per_parse / static_cast<double>(depth),
                    ok ? 1 : 0);
    }
    return all_ok ? 0 : 1;
}

struct RunShape
{
    bool quick{false};
    int iters_small{100};
    int iters_large{300};
    int iters_reused{1500};
    int warmup{3};
};

struct SuiteSelection
{
    bool legacy{true};
    bool json{true};
    bool ast{true};
    bool lr{true};
    bool memo{true};
};

[[maybe_unused]] bool parse_mode_list(std::string_view text, SuiteSelection& sel)
{
    sel = {false, false, false, false, false};
    std::size_t begin = 0;
    while (begin <= text.size()) {
        const std::size_t comma = text.find(',', begin);
        const std::size_t end = comma == std::string_view::npos ? text.size() : comma;
        const std::string_view token = text.substr(begin, end - begin);
        if (token == "all") {
            sel = {true, true, true, true, true};
        } else if (token == "legacy") {
            sel.legacy = true;
        } else if (token == "json") {
            sel.json = true;
        } else if (token == "ast") {
            sel.ast = true;
        } else if (token == "lr") {
            sel.lr = true;
        } else if (token == "memo") {
            sel.memo = true;
        } else if (!token.empty()) {
            std::fprintf(stderr, "unknown --mode token: %.*s\n", static_cast<int>(token.size()), token.data());
            return false;
        }
        if (comma == std::string_view::npos)
            break;
        begin = comma + 1;
    }
    return true;
}

[[maybe_unused]] void run_json_suite(std::vector<RowResult>& out, const RunShape& shape, bool do_tree, bool do_capture,
                  bool do_direct)
{
    const bool quick = shape.quick;
    const int json_wide_n = quick ? 400 : 4000;
    const int rec_deep_n = quick ? 200 : 1000;
    const int warmup = shape.warmup;
    const int iters = shape.iters_small;

    const auto wide = peglib_bench::fixtures::wide_json_array(static_cast<std::size_t>(json_wide_n));
    const auto deep = peglib_bench::fixtures::deeply_nested_json(static_cast<std::size_t>(rec_deep_n));
    auto unclosed = wide;
    unclosed.pop_back();
    const auto corrupt = peglib_bench::fixtures::json_corrupt_array(static_cast<std::size_t>(json_wide_n));

    auto make_ctx = [](std::string_view in) { return Ctx{in}; };
    auto tree_fn = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
        const bool p = Json::parse(ctx);
        const bool ok = p ? ctx.ended() : (Ctx::diagnostics_enabled ? ctx.has_error() : true);
        if (canonical) {
            sem = rec_semantic_digest(ctx, p);
            diag = diagnostic_digest_of(ctx);
        }
        return obs_of(ctx, ok);
    };
    auto cap_fn = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
        const bool p = Json::recognize_capture(ctx);
        const bool ok = p ? ctx.ended() : (Ctx::diagnostics_enabled ? ctx.has_error() : true);
        if (canonical) {
            sem = rec_semantic_digest(ctx, p);
            diag = diagnostic_digest_of(ctx);
        }
        return obs_of(ctx, ok);
    };

    if (do_tree) {
        out.push_back(run_fresh<Ctx>("json-wide-rec", "json wide rec tree", "json", wide, warmup, iters,
                                     tree_mode_name(), Ctx::no_memo_limit, make_ctx, tree_fn));
        out.push_back(run_fresh<Ctx>("json-deep-rec", "json deep rec tree", "json", deep, warmup, iters,
                                     tree_mode_name(), Ctx::no_memo_limit, make_ctx, tree_fn));
        out.push_back(run_fresh<Ctx>("json-unclosed-rec", "json unclosed tree", "json", unclosed, warmup, iters,
                                     tree_mode_name(), Ctx::no_memo_limit, make_ctx, tree_fn));
        out.push_back(run_fresh<Ctx>("json-mid-failure", "json mid failure tree", "json", corrupt, warmup, iters,
                                     tree_mode_name(), Ctx::no_memo_limit, make_ctx, tree_fn));
    }
    if (do_capture) {
        out.push_back(run_fresh<Ctx>("json-wide-rec", "json wide rec capture", "json", wide, warmup, iters,
                                     capture_rec_mode_name(), Ctx::no_memo_limit, make_ctx, cap_fn));
        out.push_back(run_fresh<Ctx>("json-deep-rec", "json deep rec capture", "json", deep, warmup, iters,
                                     capture_rec_mode_name(), Ctx::no_memo_limit, make_ctx, cap_fn));
        out.push_back(run_fresh<Ctx>("json-unclosed-rec", "json unclosed capture", "json", unclosed, warmup,
                                     iters, capture_rec_mode_name(), Ctx::no_memo_limit, make_ctx, cap_fn));
        out.push_back(run_fresh<Ctx>("json-mid-failure", "json mid failure capture", "json", corrupt, warmup,
                                     iters, capture_rec_mode_name(), Ctx::no_memo_limit, make_ctx, cap_fn));
    }
    if (do_direct) {
        auto dir_fn = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const bool p = Json::recognize_direct(ctx);
            const bool ok = p ? ctx.ended() : (Ctx::diagnostics_enabled ? ctx.has_error() : true);
            if (canonical) {
                sem = rec_semantic_digest(ctx, p);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        out.push_back(run_fresh<Ctx>("json-wide-rec", "json wide rec direct", "json", wide, warmup, iters,
                                     direct_rec_mode_name(), Ctx::no_memo_limit, make_ctx, dir_fn));
        out.push_back(run_fresh<Ctx>("json-deep-rec", "json deep rec direct", "json", deep, warmup, iters,
                                     direct_rec_mode_name(), Ctx::no_memo_limit, make_ctx, dir_fn));
        out.push_back(run_fresh<Ctx>("json-unclosed-rec", "json unclosed direct", "json", unclosed, warmup, iters,
                                     direct_rec_mode_name(), Ctx::no_memo_limit, make_ctx, dir_fn));
        out.push_back(run_fresh<Ctx>("json-mid-failure", "json mid failure direct", "json", corrupt, warmup,
                                     iters, direct_rec_mode_name(), Ctx::no_memo_limit, make_ctx, dir_fn));
    }
}

[[maybe_unused]] void run_ast_suite(std::vector<RowResult>& out, const RunShape& shape, bool do_tree, bool do_capture,
                 bool do_direct)
{
    const bool quick = shape.quick;
    const int warmup = shape.warmup;
    const int iters = shape.iters_small;
    const auto valid = peglib_bench::fixtures::numeric_arithmetic(quick ? 300 : 3000);
    auto failure = peglib_bench::fixtures::numeric_arithmetic(quick ? 200 : 2000);
    failure += '+';

    auto make_ctx = [](std::string_view in) { return Ctx{in}; };
    auto tree_valid = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
        const auto r = TypedArith::parse_ast(ctx);
        const bool ok = r.has_value() && ctx.ended();
        if (canonical) {
            sem = value_semantic_digest(ctx, r);
            diag = diagnostic_digest_of(ctx);
        }
        return obs_of(ctx, ok);
    };
    auto cap_valid = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
        const auto r = TypedArith::parse_ast_capture(ctx);
        const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 && ctx.memo_count() == 0;
        if (canonical) {
            sem = value_semantic_digest(ctx, r);
            diag = diagnostic_digest_of(ctx);
        }
        return obs_of(ctx, ok);
    };
    auto tree_fail = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
        const auto r = TypedArith::parse_ast(ctx);
        const bool ok = !r.has_value() && (Ctx::diagnostics_enabled ? ctx.has_error() : true);
        if (canonical) {
            sem = value_semantic_digest(ctx, r);
            diag = diagnostic_digest_of(ctx);
        }
        return obs_of(ctx, ok);
    };
    auto cap_fail = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
        const auto r = TypedArith::parse_ast_capture(ctx);
        const bool ok = !r.has_value() && (Ctx::diagnostics_enabled ? ctx.has_error() : true) && ctx.node_count() == 0 && ctx.memo_count() == 0;
        if (canonical) {
            sem = value_semantic_digest(ctx, r);
            diag = diagnostic_digest_of(ctx);
        }
        return obs_of(ctx, ok);
    };

    if (do_tree) {
        out.push_back(run_fresh<Ctx>("typed-arith", "typed arith tree", "ast", valid, warmup, iters,
                                     tree_mode_name(), Ctx::no_memo_limit, make_ctx, tree_valid));
        out.push_back(run_fresh<Ctx>("typed-arith-failure", "typed arith failure tree", "ast", failure,
                                     warmup, iters, tree_mode_name(), Ctx::no_memo_limit, make_ctx, tree_fail));
    }
    if (do_capture) {
        out.push_back(run_fresh<Ctx>("typed-arith", "typed arith capture", "ast", valid, warmup, iters,
                                     capture_ast_mode_name(), Ctx::no_memo_limit, make_ctx, cap_valid));
        out.push_back(run_fresh<Ctx>("typed-arith-failure", "typed arith failure capture", "ast", failure,
                                     warmup, iters, capture_ast_mode_name(), Ctx::no_memo_limit, make_ctx,
                                     cap_fail));
    }
    if (do_capture && (do_direct || !Ctx::diagnostics_enabled)) {
        auto rec_cap_ok = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const bool r = TypedArith::recognize_capture(ctx);
            const bool ok = r && ctx.ended() && ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = rec_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        auto rec_cap_fail = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const bool r = TypedArith::recognize_capture(ctx);
            const bool ok = !r && (Ctx::diagnostics_enabled ? ctx.has_error() : true) &&
                            ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = rec_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        out.push_back(run_fresh<Ctx>("typed-arith-rec", "typed arith rec capture", "ast", valid,
                                     warmup, iters, capture_rec_mode_name(),
                                     Ctx::no_memo_limit, make_ctx, rec_cap_ok));
        out.push_back(run_fresh<Ctx>("typed-arith-rec-failure", "typed arith rec fail capture", "ast",
                                     failure, warmup, iters, capture_rec_mode_name(),
                                     Ctx::no_memo_limit, make_ctx, rec_cap_fail));
    }
    if (do_direct) {
        auto rec_dir_ok = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const bool r = TypedArith::recognize_direct(ctx);
            const bool ok = r && ctx.ended() && ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = rec_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        auto rec_dir_fail = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const bool r = TypedArith::recognize_direct(ctx);
            const bool ok = !r && (Ctx::diagnostics_enabled ? ctx.has_error() : true) &&
                            ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = rec_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        out.push_back(run_fresh<Ctx>("typed-arith-rec", "typed arith rec direct", "ast", valid,
                                     warmup, iters, direct_rec_mode_name(),
                                     Ctx::no_memo_limit, make_ctx, rec_dir_ok));
        out.push_back(run_fresh<Ctx>("typed-arith-rec-failure", "typed arith rec fail direct", "ast",
                                     failure, warmup, iters, direct_rec_mode_name(),
                                     Ctx::no_memo_limit, make_ctx, rec_dir_fail));
    }
    if (do_direct) {
        auto dir_valid = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const auto r = TypedArith::parse_direct(ctx);
            const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = value_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        auto dir_fail = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const auto r = TypedArith::parse_direct(ctx);
            const bool ok = !r.has_value() && (Ctx::diagnostics_enabled ? ctx.has_error() : true) &&
                            ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = value_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        out.push_back(run_fresh<Ctx>("typed-arith", "typed arith direct", "ast", valid, warmup, iters,
                                     direct_ast_mode_name(), Ctx::no_memo_limit, make_ctx, dir_valid));
        out.push_back(run_fresh<Ctx>("typed-arith-failure", "typed arith failure direct", "ast", failure,
                                     warmup, iters, direct_ast_mode_name(), Ctx::no_memo_limit, make_ctx, dir_fail));
    }
    if (do_capture && (do_direct || !Ctx::diagnostics_enabled)) {
        const auto list_input = [&] {
            std::string text;
            for (int i = 0; i < (quick ? 80 : 800); ++i) {
                if (i) text.push_back(',');
                text += std::to_string(i % 97);
            }
            return text;
        }();
        auto list_cap = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const auto r = NumericList::parse_ast_capture(ctx);
            const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = list_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        out.push_back(run_fresh<Ctx>("numeric-list", "numeric list capture", "ast", list_input, warmup, iters,
                                     capture_ast_mode_name(), Ctx::no_memo_limit, make_ctx, list_cap));
        const std::string scalar_input(quick ? 400 : 16000, '9');
        auto scalar_cap = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const auto r = LongScalar::parse_ast_capture(ctx);
            const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = list_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        out.push_back(run_fresh<Ctx>("long-scalar-num", "long scalar capture", "ast", scalar_input,
                                     warmup, iters, capture_ast_mode_name(), Ctx::no_memo_limit, make_ctx,
                                     scalar_cap));
    }
    if (do_direct) {
        const auto list_input = [&] {
            std::string text;
            for (int i = 0; i < (quick ? 80 : 800); ++i) {
                if (i) text.push_back(',');
                text += std::to_string(i % 97);
            }
            return text;
        }();
        auto list_dir = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const auto r = NumericList::parse_direct(ctx);
            const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = list_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        out.push_back(run_fresh<Ctx>("numeric-list", "numeric list direct", "ast", list_input, warmup, iters,
                                     direct_ast_mode_name(), Ctx::no_memo_limit, make_ctx, list_dir));
        const std::string scalar_input(quick ? 400 : 16000, '9');
        auto scalar_dir = [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const auto r = LongScalar::parse_direct(ctx);
            const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 && ctx.memo_count() == 0;
            if (canonical) {
                sem = list_semantic_digest(ctx, r);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        };
        out.push_back(run_fresh<Ctx>("long-scalar-num", "long scalar direct", "ast", scalar_input,
                                     warmup, iters, direct_ast_mode_name(), Ctx::no_memo_limit, make_ctx,
                                     scalar_dir));
    }
}

[[maybe_unused]] void run_lr_suite(std::vector<RowResult>& out, const RunShape& shape, bool do_tree, bool do_capture,
                  bool include_span)
{
    const bool quick = shape.quick;
    const int lr_n = quick ? 500 : 5000;
    const int warmup = shape.warmup;
    const int iters = shape.iters_large;
    const auto input = peglib_bench::fixtures::left_recursive_chain(static_cast<std::size_t>(lr_n));
    auto make_ctx = [](std::string_view in) { return Ctx{in}; };

    if (include_span) {
        if (do_tree) {
            out.push_back(run_fresh<Ctx>(
                "lr-span", "LR tree AST", "lr", input, warmup, iters, tree_mode_name(),
                Ctx::no_memo_limit, make_ctx,
                [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
                    const auto r = CaptureExprLR::parse_ast(ctx);
                    const bool ok = r.has_value() && r->end == ctx.input_size();
                    if (canonical) {
                        sem = value_semantic_digest(ctx, r);
                        diag = diagnostic_digest_of(ctx);
                    }
                    return obs_of(ctx, ok);
                }));
        }
        if (do_capture) {
            out.push_back(run_fresh<Ctx>(
                "lr-span", "LR capture AST", "lr", input, warmup, iters, capture_ast_mode_name(),
                Ctx::no_memo_limit, make_ctx,
                [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
                    const auto r = CaptureExprLR::parse_ast_capture(ctx);
                    const bool ok = r.has_value() && r->end == ctx.input_size() &&
                                    ctx.node_count() == 0 && ctx.memo_count() == 0;
                    if (canonical) {
                        sem = value_semantic_digest(ctx, r);
                        diag = diagnostic_digest_of(ctx);
                    }
                    return obs_of(ctx, ok);
                }));
        }
    }

    if (do_tree) {
        out.push_back(run_fresh<Ctx>(
            "lr-sum", "lr sum tree", "lr", input, warmup, iters, tree_mode_name(), Ctx::no_memo_limit,
            make_ctx,
            [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
                const auto r = LrArith::parse_ast(ctx);
                const bool ok = r.has_value() && ctx.ended();
                if (canonical) {
                    sem = value_semantic_digest(ctx, r);
                    diag = diagnostic_digest_of(ctx);
                }
                return obs_of(ctx, ok);
            }));
    }
    if (do_capture) {
        out.push_back(run_fresh<Ctx>(
            "lr-sum", "lr sum capture", "lr", input, warmup, iters, capture_ast_mode_name(),
            Ctx::no_memo_limit, make_ctx,
            [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
                const auto r = LrArith::parse_ast_capture(ctx);
                const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 &&
                                ctx.memo_count() == 0;
                if (canonical) {
                    sem = value_semantic_digest(ctx, r);
                    diag = diagnostic_digest_of(ctx);
                }
                return obs_of(ctx, ok);
            }));
    }
}

[[maybe_unused]] void run_memo_suite(std::vector<RowResult>& out, const RunShape& shape, bool do_tree, bool do_capture,
                   bool do_direct)
{
    const bool quick = shape.quick;
    const int segments = quick ? 200 : 2000;
    const int warmup = shape.warmup;
    const int iters = shape.iters_small;
    const auto input = peglib_bench::fixtures::memo_revisit_input(static_cast<std::size_t>(segments));
    auto make_ctx = [](std::string_view in) { return MemoCtx{in, MemoUser{}}; };

    if (do_tree) {
        out.push_back(run_fresh<MemoCtx>(
            "memo-revisit", "memo revisit tree", "memo", input, warmup, iters, tree_mode_name(),
            Ctx::no_memo_limit, make_ctx,
            [](MemoCtx& ctx, bool canonical, std::string& sem, std::string& diag) {
                const bool p = MemoRevisit::parse(ctx);
                const bool ok = p && ctx.ended();
                if (canonical) {
                    sem = rec_semantic_digest(ctx, p);
                    diag = diagnostic_digest_of(ctx);
                }
                return obs_of(ctx, ok);
            }));
    }
    if (do_capture) {
        out.push_back(run_fresh<MemoCtx>(
            "memo-revisit", "memo revisit capture", "memo", input, warmup, iters,
            capture_rec_mode_name(), Ctx::no_memo_limit, make_ctx,
            [](MemoCtx& ctx, bool canonical, std::string& sem, std::string& diag) {
                const bool p = MemoRevisit::recognize_capture(ctx);
                const bool ok = p && ctx.ended() && ctx.memo_count() == 0;
                if (canonical) {
                    sem = rec_semantic_digest(ctx, p);
                    diag = diagnostic_digest_of(ctx);
                }
                return obs_of(ctx, ok);
            }));
    }
    if (do_direct) {
        out.push_back(run_fresh<MemoCtx>(
            "memo-revisit", "memo revisit direct", "memo", input, warmup, iters,
            direct_rec_mode_name(), Ctx::no_memo_limit, make_ctx,
            [](MemoCtx& ctx, bool canonical, std::string& sem, std::string& diag) {
                const bool p = MemoRevisit::recognize_direct(ctx);
                const bool ok = p && ctx.ended() && ctx.memo_count() == 0;
                if (canonical) {
                    sem = rec_semantic_digest(ctx, p);
                    diag = diagnostic_digest_of(ctx);
                }
                return obs_of(ctx, ok);
            }));
    }
}

[[maybe_unused]] void run_legacy_suite(std::vector<RowResult>& out, const RunShape& shape)
{
    const bool quick = shape.quick;
    const int json_wide_n = quick ? 400 : 4000;
    const int json_deep_n = quick ? 300 : deep_nest_depth();
    const int arith_n = quick ? 500 : 5000;
    const int lr_n = quick ? 500 : 5000;
    const int lua_n = quick ? 200 : 2000;
    const int diagnostic_n = quick ? 1024 : 8192;

    const int iters_small = shape.iters_small;
    const int iters_large = shape.iters_large;
    const int iters_reused = shape.iters_reused;
    const int warmup = shape.warmup;

    auto make_ctx = [](std::string_view in) { return Ctx{in}; };

    // Each legacy row keeps its exact timed body; canonical digests are taken
    // from a separate non-mutating observation of the same outcome.
    auto legacy_row = [&](const char* name, std::string_view input, int iters, auto body,
                          auto canon_body) {
        out.push_back(run_fresh<Ctx>(
            name, name, "legacy", input, warmup, iters, tree_mode_name(), Ctx::no_memo_limit, make_ctx,
            [body, canon_body](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
                if (canonical)
                    return canon_body(ctx, sem, diag);
                return obs_of(ctx, body(ctx));
            }));
    };

    const auto wide = peglib_bench::fixtures::wide_json_array(static_cast<std::size_t>(json_wide_n));
    const auto deep = peglib_bench::fixtures::deeply_nested_json(static_cast<std::size_t>(json_deep_n));
    const auto arith = peglib_bench::fixtures::dense_arithmetic(static_cast<std::size_t>(arith_n));
    const auto lr = peglib_bench::fixtures::left_recursive_chain(static_cast<std::size_t>(lr_n));
    const auto lua = peglib_bench::fixtures::lua_like_chunk(static_cast<std::size_t>(lua_n));

    legacy_row("json wide array", wide, iters_small, [](Ctx& ctx) { return whole<Json>(ctx); },
               [](Ctx& ctx, std::string& sem, std::string& diag) {
                   const bool p = Json::parse(ctx);
                   const bool ok = p && ctx.ended();
                   sem = rec_semantic_digest(ctx, p);
                   diag = diagnostic_digest_of(ctx);
                   return obs_of(ctx, ok);
               });
    legacy_row("json deep nest", deep, iters_small, [](Ctx& ctx) { return whole<Json>(ctx); },
               [](Ctx& ctx, std::string& sem, std::string& diag) {
                   const bool p = Json::parse(ctx);
                   const bool ok = p && ctx.ended();
                   sem = rec_semantic_digest(ctx, p);
                   diag = diagnostic_digest_of(ctx);
                   return obs_of(ctx, ok);
               });
    legacy_row("arith dense (backtrack)", arith, iters_large,
               [](Ctx& ctx) { return whole<Arith>(ctx); },
               [](Ctx& ctx, std::string& sem, std::string& diag) {
                   const bool p = Arith::parse(ctx);
                   const bool ok = p && ctx.ended();
                   sem = rec_semantic_digest(ctx, p);
                   diag = diagnostic_digest_of(ctx);
                   return obs_of(ctx, ok);
               });
    legacy_row("expr left-recursive", lr, iters_large,
               [](Ctx& ctx) { return whole<ExprLR>(ctx); },
               [](Ctx& ctx, std::string& sem, std::string& diag) {
                   const bool p = ExprLR::parse(ctx);
                   const bool ok = p && ctx.ended();
                   sem = rec_semantic_digest(ctx, p);
                   diag = diagnostic_digest_of(ctx);
                   return obs_of(ctx, ok);
               });
    legacy_row("lua chunk", lua, iters_small, [](Ctx& ctx) { return whole<Lua>(ctx); },
               [](Ctx& ctx, std::string& sem, std::string& diag) {
                   const bool p = Lua::parse(ctx);
                   const bool ok = p && ctx.ended();
                   sem = rec_semantic_digest(ctx, p);
                   diag = diagnostic_digest_of(ctx);
                   return obs_of(ctx, ok);
               });

    auto unclosed = wide;
    unclosed.pop_back();
    legacy_row("json end failure", unclosed, iters_small,
               [](Ctx& ctx) { return end_failure<Json>(ctx); },
               [](Ctx& ctx, std::string& sem, std::string& diag) {
                   const bool p = Json::parse(ctx);
                   const bool ok = !p && ctx.furthest_failure_pos() == ctx.input_size() &&
                                   ctx.has_error();
                   sem = rec_semantic_digest(ctx, p);
                   diag = diagnostic_digest_of(ctx);
                   return obs_of(ctx, ok);
               });

    const auto small_arith = peglib_bench::fixtures::dense_arithmetic(50);
    out.push_back(run_reused_row<Ctx>(
        "arith reused entry", "arith reused entry", "legacy", small_arith, warmup, iters_reused,
        tree_mode_name(), make_ctx,
        [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const bool p = Arith::parse(ctx);
            const bool ok = p && ctx.ended();
            if (canonical) {
                sem = rec_semantic_digest(ctx, p);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        }));
    const auto small_lr = peglib_bench::fixtures::left_recursive_chain(50);
    out.push_back(run_reused_row<Ctx>(
        "LR reused entry", "LR reused entry", "legacy", small_lr, warmup, iters_reused,
        tree_mode_name(), make_ctx,
        [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            const bool p = ExprLR::parse(ctx);
            const bool ok = p && ctx.ended();
            if (canonical) {
                sem = rec_semantic_digest(ctx, p);
                diag = diagnostic_digest_of(ctx);
            }
            return obs_of(ctx, ok);
        }));

    const std::string diag_input(static_cast<std::size_t>(diagnostic_n), 'x');
    out.push_back(run_fresh<Ctx>(
        "diag positional text", "diag positional text", "legacy", diag_input, warmup, iters_small,
        tree_mode_name(), 0, make_ctx,
        [](Ctx& ctx, bool canonical, std::string& sem, std::string& diag) {
            if (canonical) {
                const bool p = Diagnostics::parse(ctx);
                const bool ok = p && ctx.ended();
                sem = rec_semantic_digest(ctx, p);
                diag = diagnostic_digest_of(ctx);
                return obs_of(ctx, ok);
            }
            const bool ok = whole<Diagnostics>(ctx);
            return obs_of(ctx, ok);
        }));
}

[[maybe_unused]] bool verify_results(const std::vector<RowResult>& rows)
{
    bool ok = true;
    std::map<std::string, std::vector<const RowResult*>> by_pair;
    for (const auto& r : rows) {
        by_pair[r.pair].push_back(&r);
        if (!r.ok) {
            std::fprintf(stderr, "output check failed: %s (%s)\n", r.workload, r.mode.c_str());
            ok = false;
        }
    }
    for (const auto& entry : by_pair) {
        const auto& group = entry.second;
        if (group.size() < 2)
            continue;
        const std::string& expected_sem = group.front()->semantic_digest;
        for (const auto* r : group) {
            if (r->semantic_digest != expected_sem) {
                std::fprintf(stderr,
                             "semantic digest mismatch for pair '%s': %s (%s) has %s, expected %s\n",
                             entry.first.c_str(),
                             r->workload,
                             r->mode.c_str(),
                             r->semantic_digest.c_str(),
                             expected_sem.c_str());
                ok = false;
            }
        }
    }
    return ok;
}

#if defined(PEGLIB_CAPTURE_STATS)
void print_stats_row(const char* name, const peg::detail::CaptureStats& s, std::size_t bytes, bool ok)
{
    const std::size_t unreachable = s.record_count > s.reachable_records
                                        ? s.record_count - s.reachable_records
                                        : 0;
    std::cout << name << '\t' << bytes << '\t' << sizeof(peg::detail::CaptureRecord) << '\t'
              << sizeof(peg::detail::SemanticEvent) << '\t' << s.rule_evaluations << '\t'
              << s.generic_rule_frames << '\t' << s.simple_rule_frames << '\t'
              << s.loop_rule_frames << '\t' << s.lr_head_frames << '\t' << s.choice_direct << '\t'
              << s.choice_groups << '\t' << s.choice_no_match << '\t' << s.choice_generic << '\t'
              << s.lr_attempts << '\t' << s.accepted_growth_rounds << '\t' << s.seed_hits << '\t'
              << s.shared_roots << '\t' << s.undo_count << '\t' << s.undo_reserved_bytes << '\t'
              << s.rewound_records << '\t' << s.record_count << '\t' << s.events << '\t'
              << s.events_written << '\t' << s.events_rewound << '\t' << s.events_rule << '\t'
              << s.events_leaf << '\t' << s.events_choice << '\t' << s.events_repetition << '\t'
              << s.reserved_records << '\t' << s.reserved_bytes << '\t' << s.reachable_records << '\t'
              << unreachable << '\t' << s.storage_allocations << '\t' << s.storage_allocated_bytes
              << '\t' << s.storage_live_bytes << '\t' << s.storage_peak_bytes << '\t' << (ok ? 1 : 0)
              << '\n';
}

int capture_stats_main(bool quick)
{
    std::printf("workload\tbytes\trecord_bytes\tevent_bytes\trules\tgeneric_frames\tsimple_frames"
                "\tloop_frames\tlr_head_frames\tchoice_direct\tchoice_groups\tchoice_no_match"
                "\tchoice_generic\tlr_attempts\tgrowth\tseed_hits\tshared_roots\tundo\tundo_bytes"
                "\trewound\trecords\tevents\tevents_written\tevents_rewound\tevents_rule"
                "\tevents_leaf\tevents_choice\tevents_rep\treserved\treserved_bytes\treachable"
                "\tunreachable\tstorage_allocs\tstorage_allocated\tstorage_live\tstorage_peak\tok\n");
    bool all_ok = true;
    {
        const auto input = peglib_bench::fixtures::numeric_arithmetic(quick ? 300 : 3000);
        Ctx ctx{input};
        peg::detail::CaptureStats stats;
        const auto ast = TypedArith::parse_ast_capture(TypedArith::root, ctx, &stats);
        const bool ok = ast.has_value() && ctx.ended() && ctx.node_count() == 0 &&
                        ctx.memo_count() == 0;
        print_stats_row("typed-arith-sparse", stats, input.size(), ok);
        all_ok = all_ok && ok;
    }
    {
        const auto input = peglib_bench::fixtures::left_recursive_chain(quick ? 500 : 5000);
        {
            Ctx ctx{input};
            peg::detail::CaptureStats stats;
            const auto ast = LrArith::parse_ast_capture(LrArith::s, ctx, &stats);
            const bool ok = ast.has_value() && ctx.ended() && ctx.node_count() == 0 &&
                            ctx.memo_count() == 0;
            print_stats_row("lr-sum-lr", stats, input.size(), ok);
            all_ok = all_ok && ok;
        }
        {
            Ctx ctx{input};
            peg::detail::CaptureStats stats;
            const auto ast = CaptureExprLR::parse_ast_capture(CaptureExprLR::expr, ctx, &stats);
            const bool ok = ast.has_value() && ast->end == input.size() &&
                            ctx.node_count() == 0 && ctx.memo_count() == 0;
            print_stats_row("lr-span-lr", stats, input.size(), ok);
            all_ok = all_ok && ok;
        }
    }
    return all_ok ? 0 : 1;
}
#endif

} // namespace
#include <stdexcept>

#if defined(PEGLIB_GENERIC_MEMORY_DRIVER)

namespace
{

void mem_require(bool condition, const char* message)
{
    if (!condition)
        throw std::runtime_error{message};
}

struct ProcessMemory
{
    std::size_t peak_working_set;
    std::size_t peak_private;
};

ProcessMemory process_memory()
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    mem_require(GetProcessMemoryInfo(GetCurrentProcess(),
                                     reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                     sizeof(counters)) != 0,
                "GetProcessMemoryInfo failed");
    return {counters.PeakWorkingSetSize, counters.PeakPagefileUsage};
}

void reset_allocations()
{
#if defined(PEGLIB_GENERIC_ALLOCATION_TRACKING)
    allocated_bytes = 0;
    allocation_count = 0;
    live_bytes = 0;
    live_peak_bytes = 0;
    track_allocations = true;
#endif
}

std::size_t current_live_bytes()
{
#if defined(PEGLIB_GENERIC_ALLOCATION_TRACKING)
    return live_bytes;
#else
    return 0;
#endif
}

struct AllocationSnapshot
{
    std::size_t allocated{0};
    std::size_t allocations{0};
    std::size_t live_peak{0};
};

AllocationSnapshot finish_allocations()
{
#if defined(PEGLIB_GENERIC_ALLOCATION_TRACKING)
    track_allocations = false;
    mem_require(live_bytes == 0, "measured allocations escaped their ownership scope");
    return {allocated_bytes, allocation_count, live_peak_bytes};
#else
    return {};
#endif
}

enum class MemKind
{
    json_wide_tree,
    json_wide_capture,
    ast_tree,
    ast_capture,
    lr_tree,
    lr_capture,
    memo_tree,
    memo_capture,
    json_capture_none,
    json_direct_none,
    ast_capture_none,
    ast_direct_none,
    list_capture_none,
    list_direct_none,
    typed_rec_capture_none,
    typed_rec_direct_none,
};

struct MemCase
{
    const char* suite;
    const char* workload;
    MemKind kind;
    std::string input;
};

std::vector<MemCase> mem_cases(bool quick)
{
    std::vector<MemCase> cases;
    const auto wide = peglib_bench::fixtures::wide_json_array(quick ? 400 : 4000);
    cases.push_back({"json", "json-wide-tree", MemKind::json_wide_tree, wide});
    cases.push_back({"json", "json-wide-capture", MemKind::json_wide_capture, wide});
    const auto arith = peglib_bench::fixtures::numeric_arithmetic(quick ? 300 : 3000);
    cases.push_back({"ast", "typed-arith-tree", MemKind::ast_tree, arith});
    cases.push_back({"ast", "typed-arith-capture", MemKind::ast_capture, arith});
    const auto lr = peglib_bench::fixtures::left_recursive_chain(quick ? 500 : 5000);
    cases.push_back({"lr", "lr-sum-tree", MemKind::lr_tree, lr});
    cases.push_back({"lr", "lr-sum-capture", MemKind::lr_capture, lr});
    const auto memo = peglib_bench::fixtures::memo_revisit_input(quick ? 200 : 2000);
    cases.push_back({"memo", "memo-revisit-tree", MemKind::memo_tree, memo});
    cases.push_back({"memo", "memo-revisit-capture", MemKind::memo_capture, memo});
    cases.push_back({"json", "json-wide-capture-none", MemKind::json_capture_none, wide});
    cases.push_back({"json", "json-wide-direct-none", MemKind::json_direct_none, wide});
    cases.push_back({"ast", "typed-arith-capture-none", MemKind::ast_capture_none, arith});
    cases.push_back({"ast", "typed-arith-direct-none", MemKind::ast_direct_none, arith});
    std::string list_input;
    for (int i = 0; i < (quick ? 80 : 800); ++i) {
        if (i) list_input.push_back(',');
        list_input += std::to_string(i % 97);
    }
    cases.push_back({"ast", "list-capture-none", MemKind::list_capture_none, list_input});
    cases.push_back({"ast", "list-direct-none", MemKind::list_direct_none, list_input});
    cases.push_back({"ast", "typed-arith-rec-capture-none", MemKind::typed_rec_capture_none, arith});
    cases.push_back({"ast", "typed-arith-rec-direct-none", MemKind::typed_rec_direct_none, arith});
    return cases;
}

struct MemOutcome
{
    Obs obs;
    std::size_t retained_at_end{0};
};

// Locals (Context, optional result) die when this returns; retained_at_end is
// sampled just before that while the parse's Context and result are alive.
MemOutcome run_mem_case(MemKind kind, const std::string& input)
{
    switch (kind) {
    case MemKind::json_wide_tree: {
        Ctx ctx{input};
        const bool ok = Json::parse(ctx) && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::json_wide_capture: {
        Ctx ctx{input};
        const bool ok = Json::recognize_capture(ctx) && ctx.ended() && ctx.node_count() == 0;
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::ast_tree: {
        Ctx ctx{input};
        const auto r = TypedArith::parse_ast(ctx);
        const bool ok = r.has_value() && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::ast_capture: {
        Ctx ctx{input};
        const auto r = TypedArith::parse_ast_capture(ctx);
        const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 &&
                        ctx.memo_count() == 0;
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::lr_tree: {
        Ctx ctx{input};
        const auto r = LrArith::parse_ast(ctx);
        const bool ok = r.has_value() && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::lr_capture: {
        Ctx ctx{input};
        const auto r = LrArith::parse_ast_capture(ctx);
        const bool ok = r.has_value() && ctx.ended() && ctx.node_count() == 0 &&
                        ctx.memo_count() == 0;
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::memo_tree: {
        MemoCtx ctx{input, MemoUser{}};
        const bool ok = MemoRevisit::parse(ctx) && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::memo_capture: {
        MemoCtx ctx{input, MemoUser{}};
        const bool ok = MemoRevisit::recognize_capture(ctx) && ctx.ended() &&
                        ctx.memo_count() == 0;
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::json_capture_none: {
        peg::Context<char, void, peg::diag_none> ctx{input};
        const bool ok = Json::recognize_capture(ctx) && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::json_direct_none: {
        peg::Context<char, void, peg::diag_none> ctx{input};
        const bool ok = Json::recognize_direct(ctx) && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::ast_capture_none: {
        peg::Context<char, void, peg::diag_none> ctx{input};
        const auto r = TypedArith::parse_ast_capture(ctx);
        const bool ok = r.has_value() && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::ast_direct_none: {
        peg::Context<char, void, peg::diag_none> ctx{input};
        const auto r = TypedArith::parse_direct(ctx);
        const bool ok = r.has_value() && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::list_capture_none: {
        peg::Context<char, void, peg::diag_none> ctx{input};
        const auto r = NumericList::parse_ast_capture(ctx);
        const bool ok = r.has_value() && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::list_direct_none: {
        peg::Context<char, void, peg::diag_none> ctx{input};
        const auto r = NumericList::parse_direct(ctx);
        const bool ok = r.has_value() && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::typed_rec_capture_none: {
        peg::Context<char, void, peg::diag_none> ctx{input};
        const bool ok = TypedArith::recognize_capture(ctx) && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    case MemKind::typed_rec_direct_none: {
        peg::Context<char, void, peg::diag_none> ctx{input};
        const bool ok = TypedArith::recognize_direct(ctx) && ctx.ended();
        return {obs_of(ctx, ok), current_live_bytes()};
    }
    }
    return {};
}

int memory_main(int argc, char** argv)
{
    bool list = false;
    bool quick = false;
    std::string suite = "all";
    std::string selected;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--list") {
            list = true;
        } else if (arg == "--quick") {
            quick = true;
        } else if (arg == "--suite" && i + 1 < argc) {
            suite = argv[++i];
        } else if (arg == "--workload" && i + 1 < argc) {
            selected = argv[++i];
        } else if (arg == "--help") {
            std::printf("usage: peglib_bench_memory [--list] [--suite all|json|ast|lr|memo] "
                        "[--workload NAME] [--quick]\n");
            return 0;
        } else {
            std::fprintf(stderr, "unknown or incomplete option: %s\n", argv[i]);
            return 2;
        }
    }
    mem_require(suite == "all" || suite == "json" || suite == "ast" || suite == "lr" ||
                    suite == "memo",
                "unknown --suite for generic memory driver");

    const auto cases = mem_cases(quick);
    if (list) {
        std::printf("suite\tworkload\tbytes\n");
        for (const auto& c : cases) {
            if (suite != "all" && suite != c.suite)
                continue;
            if (!selected.empty() && selected != c.workload)
                continue;
            std::printf("%s\t%s\t%zu\n", c.suite, c.workload, c.input.size());
        }
        return 0;
    }

    std::size_t matched = 0;
    for (const auto& c : cases) {
        if (suite != "all" && suite != c.suite)
            continue;
        if (!selected.empty() && selected != c.workload)
            continue;
        ++matched;
        const MemOutcome warmup = run_mem_case(c.kind, c.input);
        mem_require(warmup.obs.ok, "memory warmup output check failed");
        reset_allocations();
        const MemOutcome measured = run_mem_case(c.kind, c.input);
        const AllocationSnapshot alloc = finish_allocations();
        mem_require(measured.obs.ok, "memory measured output check failed");

        const auto pm = process_memory();
#if defined(PEGLIB_GENERIC_ALLOCATION_TRACKING)
        const std::string allocated = std::to_string(alloc.allocated);
        const std::string allocations = std::to_string(alloc.allocations);
        const std::string live_peak = std::to_string(alloc.live_peak);
        const std::string retained = std::to_string(measured.retained_at_end);
#else
        const std::string allocated = "-";
        const std::string allocations = "-";
        const std::string live_peak = "-";
        const std::string retained = "-";
#endif
        std::cout << c.suite << '\t' << c.workload << '\t' << c.input.size() << '\t' << allocated
                  << '\t' << allocations << '\t' << live_peak << '\t' << retained << '\t'
                  << measured.obs.nodes << '\t' << measured.obs.memo << '\t'
                  << measured.obs.matcher_calls << '\t' << pm.peak_working_set << '\t'
                  << pm.peak_private << "\t1\n";
    }
    mem_require(!selected.empty() ? matched == 1 : matched != 0, "no applicable workload selected");
    return 0;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        return memory_main(argc, argv);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "generic memory benchmark failed: %s\n", error.what());
        return 1;
    }
}

#else

namespace
{

int timing_main(int argc, char** argv)
{
    bool quick = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--quick") == 0)
            quick = true;
    }

    bool mode_given = false;
    bool legacy_lr = false;
    bool lr_tree_only = false;
    bool lr_capture_only = false;
    SuiteSelection sel{};
    std::string executor = "all";
    int iters_override = 0;
    int warmup_override = -1;

    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--quick") {
            quick = true;
        } else if (arg == "--mode" && i + 1 < argc) {
            mode_given = true;
            if (!parse_mode_list(argv[++i], sel))
                return 2;
        } else if (arg == "--iterations" && i + 1 < argc) {
            const std::string_view text{argv[++i]};
            const auto r = std::from_chars(text.data(), text.data() + text.size(), iters_override);
            if (r.ec != std::errc{} || r.ptr != text.data() + text.size() || iters_override < 1) {
                std::fprintf(stderr, "--iterations needs a positive integer\n");
                return 2;
            }
        } else if (arg == "--warmup" && i + 1 < argc) {
            const std::string_view text{argv[++i]};
            const auto r = std::from_chars(text.data(), text.data() + text.size(), warmup_override);
            if (r.ec != std::errc{} || r.ptr != text.data() + text.size() || warmup_override < 0) {
                std::fprintf(stderr, "--warmup needs a non-negative integer\n");
                return 2;
            }
        } else if (arg == "--executor" && i + 1 < argc) {
            executor = argv[++i];
            if (executor != "all" && executor != "tree" && executor != "capture" && executor != "direct") {
                std::fprintf(stderr, "--executor must be all, tree, capture or direct\n");
                return 2;
            }
        } else if (arg == "--capture-lr") {
            legacy_lr = true;
        } else if (arg == "--lr-tree") {
            legacy_lr = true;
            lr_tree_only = true;
        } else if (arg == "--lr-capture") {
            legacy_lr = true;
            lr_capture_only = true;
        } else if (arg == "--sizes") {
            using Full = peg::Context<char, void, peg::diag_full>;
            using Single = peg::Context<char, void, peg::diag_single>;
            std::printf("%-12s %12s %12s %12s %12s\n",
                        "policy", "summary", "rule_state", "lr_frame", "context");
            std::printf("%-12s %12zu %12zu %12zu %12zu\n",
                        "full", sizeof(Full::FailureSummary), sizeof(Full::RuleState),
                        sizeof(Full::LRFrame), sizeof(Full));
            std::printf("%-12s %12zu %12zu %12zu %12zu\n",
                        "single", sizeof(Single::FailureSummary), sizeof(Single::RuleState),
                        sizeof(Single::LRFrame), sizeof(Single));
            return 0;
        } else if (arg == "--depth") {
            return depth_run(argc - i - 1, argv + i + 1);
        }
#if defined(PEGLIB_CAPTURE_STATS)
        else if (arg == "--capture-stats") {
            return capture_stats_main(quick);
        }
#endif
        else {
            std::fprintf(stderr, "unknown or incomplete option: %s\n", argv[i]);
            return 2;
        }
    }

    if (legacy_lr && !mode_given) {
        sel = {false, false, false, true, false};
    }

    constexpr bool none_build = !Ctx::diagnostics_enabled;
    const bool do_tree = executor != "capture" && executor != "direct" && !lr_capture_only;
    const bool do_capture = executor != "tree" && executor != "direct" && !lr_tree_only;
    const bool do_direct = executor == "direct" || (none_build && executor == "all");

    RunShape shape;
    shape.quick = quick;
    shape.warmup = quick ? 1 : (warmup_override >= 0 ? warmup_override : 3);
    if (quick) {
        shape.iters_small = 1;
        shape.iters_large = 1;
        shape.iters_reused = 1;
    } else if (iters_override > 0) {
        shape.iters_small = iters_override;
        shape.iters_large = iters_override;
        shape.iters_reused = iters_override;
    }

    std::vector<RowResult> rows;
    if constexpr (Ctx::diagnostics_enabled) {
        if (sel.legacy && executor != "capture" && executor != "direct")
            run_legacy_suite(rows, shape);
    }
    if (sel.json)
        run_json_suite(rows, shape, do_tree, do_capture, do_direct);
    if (sel.ast)
        run_ast_suite(rows, shape, do_tree, do_capture, do_direct);
    if (sel.lr && (do_tree || do_capture)) {
        run_lr_suite(rows, shape, do_tree, do_capture, true);
        if (legacy_lr && !mode_given) {
            rows.erase(std::remove_if(rows.begin(),
                                      rows.end(),
                                      [](const RowResult& r) {
                                          return std::strcmp(r.pair, "lr-sum") != 0;
                                      }),
                       rows.end());
        }
    }
    if (sel.memo)
        run_memo_suite(rows, shape, do_tree, do_capture, do_direct);

    const bool ok = verify_results(rows);
    print_header();
    for (const auto& r : rows)
        print_result(r);
    return ok ? 0 : 1;
}

} // namespace

int main(int argc, char** argv)
{
    return timing_main(argc, argv);
}

#endif // PEGLIB_GENERIC_MEMORY_DRIVER
