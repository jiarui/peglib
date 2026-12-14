// ---------------------------------------------------------------------------
// peglib benchmark harness.
//
// Measures end-to-end parse time on representative workloads, reported as
// ns/parse, MB/s and the nodes one parse allocated. NOT a pass/fail test:
// never registered with ctest. Gated behind -DPEGLIB_BUILD_BENCHMARKS=ON so it
// never perturbs the normal test build. Uses std::chrono::steady_clock (no
// external dependency).
//
// Each workload:
//   1. names a grammar: a type, so there is nothing to build,
//   2. warms up a few iterations (stabilize caches / branch predictor),
//   3. times a batch of parses, each over a FRESH Context (so memo state and
//      node allocation are measured per-parse, which is the hot path under
//      optimization), or over a reused Context for the public-entry workloads,
//   4. checks that the whole input parsed (a failed parse would silently
//      lower the number: guard against it),
//   5. reports the mean ns/parse, MB/s and ctx.node_count() of the batch.
//
// Output is plain columns for easy before/after diffing:
//
//   workload                            size(B)  iters   ns/parse    MB/s   nodes   ok
//   json wide array                        32001    100   13023490     2.3  164015   1
//   ...
//
// Pass --quick for a fast smoke run (fewer iters). Default is a measurement
// run sized to keep total wall time under ~30s on a modern laptop.
//
// Pass --depth N [N ...] for the json deep nest workload alone, at those
// depths.
//
// What the compile of these grammars costs is measured by compile_time.cmake
// next to this file; both go into BASELINE.md.
// ---------------------------------------------------------------------------
#include "peglib.h"

#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "fixtures.hpp"

namespace
{

// The Context instantiation used by every workload here: char input. The two
// executables differ only in their compile-time diagnostic policy.
#if defined(PEGLIB_BENCH_DIAG_SINGLE)
using Ctx = peg::Context<char, void, peg::diag_single>;
#else
using Ctx = peg::Context<char, void, peg::diag_full>;
#endif

// -------------------------------------------------------------------------
// Result reporting.
// -------------------------------------------------------------------------
struct BenchResult
{
    const char* name;
    std::size_t bytes;
    int iters;
    double ns_per_parse;
    double mb_per_s;
    bool ok;
    std::size_t nodes; // allocated in the Context's node arena by one parse
};

void print_header()
{
    std::printf("%-36s %8s %6s %11s %9s %10s %4s\n",
                "workload",
                "size(B)",
                "iters",
                "ns/parse",
                "MB/s",
                "nodes",
                "ok");
    std::printf("%-36s %8s %6s %11s %9s %10s %4s\n",
                "------------------------------------",
                "--------",
                "------",
                "-----------",
                "---------",
                "----------",
                "----");
}

void print_result(const BenchResult& r)
{
    std::printf("%-36s %8zu %6d %11.0f %9.1f %10zu %4d\n",
                r.name,
                r.bytes,
                r.iters,
                r.ns_per_parse,
                r.mb_per_s,
                r.nodes,
                r.ok ? 1 : 0);
}

// Run `body(ctx)` `iters` times, each on a fresh Context over `input`, timing
// the total. Returns the per-parse ns (mean over the batch). A memo limit is
// part of the workload for diagnostic-storage collection.
template<typename ParseFn>
BenchResult run(const char* name,
                std::string_view input,
                int warmup,
                int iters,
                ParseFn body,
                std::size_t memo_limit = Ctx::no_memo_limit)
{
    // Warmup on a throwaway context.
    for (int i = 0; i < warmup; ++i) {
        Ctx ctx{input};
        ctx.memo_limit(memo_limit);
        body(ctx);
    }

    bool all_ok = true;
    std::size_t nodes = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < iters; ++i) {
        Ctx ctx{input};
        ctx.memo_limit(memo_limit);
        if (!body(ctx))
            all_ok = false;
        nodes = ctx.node_count();
    }
    auto t1 = std::chrono::steady_clock::now();

    double secs = std::chrono::duration<double>(t1 - t0).count();
    double ns_per_parse = (secs / static_cast<double>(iters)) * 1e9;
    double mb_per_s = (static_cast<double>(input.size()) / (1024.0 * 1024.0)) /
                      (secs / static_cast<double>(iters));
    return {name, input.size(), iters, ns_per_parse, mb_per_s, all_ok, nodes};
}

// A repeated public entry on the same input measures cache reuse, including
// LR's deliberate invalidation of the preceding entry's memo generation.
template<typename ParseFn>
BenchResult
run_reused(const char* name, std::string_view input, int warmup, int iters, ParseFn body)
{
    Ctx ctx{input};
    for (int i = 0; i < warmup; ++i) {
        ctx.reset(0);
        body(ctx);
    }

    bool all_ok = true;
    std::size_t nodes = 0;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < iters; ++i) {
        const std::size_t before = ctx.node_count();
        ctx.reset(0);
        if (!body(ctx))
            all_ok = false;
        nodes = ctx.node_count() - before;
    }
    auto t1 = std::chrono::steady_clock::now();

    double secs = std::chrono::duration<double>(t1 - t0).count();
    double ns_per_parse = (secs / static_cast<double>(iters)) * 1e9;
    double mb_per_s = (static_cast<double>(input.size()) / (1024.0 * 1024.0)) /
                      (secs / static_cast<double>(iters));
    return {name, input.size(), iters, ns_per_parse, mb_per_s, all_ok, nodes};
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

// A compact left-recursive expression grammar for the LR workloads:
//   expr   = expr "+" num / num
//   num    = [0-9]+
// `expr` is direct-left-recursive, exercising the Warth seed-grow loop and
// the lr_in_progress stack scan.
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

// An arithmetic grammar in the more typical non-left-recursive (PEG) form:
//   expr   = term (("+"|"-") term)*
//   term   = factor (("*"|"/") factor)*
//   factor = [a-z] | "(" expr ")"
// Backtracking here is what stresses the ordered-choice failure path.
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

// The Lua 5.4 subset grammar of test/lua.cpp and test/lua_test.cpp (the latter
// adds a skipper; this one threads no spaces, as the fixture has none).
// `stat` is a function of the Windows CRT, so the rule is stat_rule.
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

// A custom expectation owns text that varies by position. Unlike the built-in
// leaves, its interned sets and strings need the memo-linked collector.
struct PositionalFailure
{
    using is_peg = void;
    template<class Ctx>
    using result_type = void;
    template<class Ctx>
    static constexpr bool produces_node = false;

    template<class Ctx>
    peg::detail::ParseResult parse(Ctx& ctx) const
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

// Parses all of `input` with G::parse: false when the match stops early.
template<class G>
bool whole(Ctx& ctx)
{
    return G::parse(ctx) && ctx.ended();
}

// A rejected final token exercises summary storage through the full input,
// then pays for formatting the report without evaluating the grammar again.
template<class G>
bool end_failure(Ctx& ctx)
{
    return !G::parse(ctx) && ctx.furthest_failure_pos() == ctx.input_size() &&
           ctx.take_error().has_value();
}

// A depth as given on the command line: a whole positive number, or -1.
int depth_arg(const char* text)
{
    int depth = 0;
    const char* last = text + std::strlen(text);
    const auto r = std::from_chars(text, last, depth);
    if (r.ec != std::errc{} || r.ptr != last || depth < 1) {
        return -1;
    }
    return depth;
}

// --depth N [N ...]: the json deep nest workload alone, at the given depths
// instead of its default, the mean of 7 parses at each. Time per level should
// stay flat as the depth grows. Where the process dies is the ceiling of the
// C++ stack (BASELINE.md): one C++ frame chain per nesting level, so look for
// that ceiling with one depth per call. Exits with 1 when a depth did not
// parse whole.
int depth_run(int count, char** depths)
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
    std::printf(
        "%8s %8s %6s %11s %9s %4s\n", "depth", "size(B)", "iters", "ns/parse", "ns/level", "ok");
    bool all_ok = true;
    for (int i = 0; i < count; ++i) {
        const int depth = depth_arg(depths[i]);
        auto input = peglib_bench::fixtures::deeply_nested_json(static_cast<std::size_t>(depth));
        auto r = run("json deep nest", input, 1, 7, whole<Json>);
        all_ok = all_ok && r.ok;
        std::printf("%8d %8zu %6d %11.0f %9.0f %4d\n",
                    depth,
                    r.bytes,
                    r.iters,
                    r.ns_per_parse,
                    r.ns_per_parse / static_cast<double>(depth),
                    r.ok ? 1 : 0);
    }
    return all_ok ? 0 : 1;
}

#if defined(PEGLIB_CAPTURE_STATS)
int capture_stats(std::string_view input)
{
    Ctx ctx{input};
    peg::detail::CaptureStats stats;
    const auto ast = CaptureExprLR::parse_ast_capture(CaptureExprLR::expr, ctx, &stats);
    const bool ok = ast.has_value() && ast->end == input.size() && ctx.node_count() == 0 &&
                    ctx.memo_count() == 0;
    std::printf("bytes\trecord_bytes\trules\tlr_attempts\tgrowth\tseed_hits\tshared_roots\t"
                "undo\tundo_bytes\trewound\trecords\treserved\treserved_bytes\treachable\t"
                "unreachable\t"
                "storage_allocs\tstorage_allocated\tstorage_live\tstorage_peak\tok\n");
    std::printf("%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t%zu\t"
                "%zu\t%zu\t%zu\t%zu\t%d\n",
                input.size(),
                sizeof(peg::detail::CaptureRecord),
                stats.rule_evaluations,
                stats.lr_attempts,
                stats.accepted_growth_rounds,
                stats.seed_hits,
                stats.shared_roots,
                stats.undo_count,
                stats.undo_reserved_bytes,
                stats.rewound_records,
                stats.record_count,
                stats.reserved_records,
                stats.reserved_bytes,
                stats.reachable_records,
                stats.record_count - stats.reachable_records,
                stats.storage_allocations,
                stats.storage_allocated_bytes,
                stats.storage_live_bytes,
                stats.storage_peak_bytes,
                ok ? 1 : 0);
    return ok ? 0 : 1;
}
#endif

// A build with AddressSanitizer. GCC says so by a macro; Clang only through
// __has_feature, which is asked in a group of its own: MSVC's preprocessor
// (it has no __has_feature) cannot parse the call next to `defined(...)`.
#if defined(__SANITIZE_ADDRESS__)
#define PEGLIB_BENCH_ASAN 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define PEGLIB_BENCH_ASAN 1
#endif
#endif

// The json deep nest workload's default depth. One nesting level is one C++
// frame chain, so how deep a build can go depends on how large its frames
// are. With an 8 MB stack an optimized build takes 1500 levels with room to
// spare; an unoptimized MSVC build does not (about 1000), and neither does
// a build with AddressSanitizer (about 600): BASELINE.md has the numbers.
// Those builds take a shallower nest, which costs nothing: their times are
// not comparable with a baseline anyway.
constexpr int deep_nest_depth()
{
#if defined(PEGLIB_BENCH_ASAN) || (defined(_MSC_VER) && !defined(NDEBUG))
    return 500;
#else
    return 1500;
#endif
}

} // namespace

// -------------------------------------------------------------------------
// main.
// -------------------------------------------------------------------------
int main(int argc, char** argv)
{
    bool quick = false;
    bool capture_lr = false;
    bool lr_tree_only = false;
    bool lr_capture_only = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--capture-lr") == 0) {
            capture_lr = true;
        }
        if (std::strcmp(argv[i], "--lr-tree") == 0) {
            capture_lr = true;
            lr_tree_only = true;
        }
        if (std::strcmp(argv[i], "--lr-capture") == 0) {
            capture_lr = true;
            lr_capture_only = true;
        }
        if (std::strcmp(argv[i], "--sizes") == 0) {
            using Full = peg::Context<char, void, peg::diag_full>;
            using Single = peg::Context<char, void, peg::diag_single>;
            std::printf("%-12s %12s %12s %12s %12s\n",
                        "policy",
                        "summary",
                        "rule_state",
                        "lr_frame",
                        "context");
            std::printf("%-12s %12zu %12zu %12zu %12zu\n",
                        "full",
                        sizeof(Full::FailureSummary),
                        sizeof(Full::RuleState),
                        sizeof(Full::LRFrame),
                        sizeof(Full));
            std::printf("%-12s %12zu %12zu %12zu %12zu\n",
                        "single",
                        sizeof(Single::FailureSummary),
                        sizeof(Single::RuleState),
                        sizeof(Single::LRFrame),
                        sizeof(Single));
            return 0;
        }
#if defined(PEGLIB_CAPTURE_STATS)
        if (std::strcmp(argv[i], "--capture-stats") == 0) {
            const auto input = peglib_bench::fixtures::left_recursive_chain(quick ? 500 : 5000);
            return capture_stats(input);
        }
#endif
        if (std::strcmp(argv[i], "--quick") == 0)
            quick = true;
        if (std::strcmp(argv[i], "--depth") == 0) {
            return depth_run(argc - i - 1, argv + i + 1);
        }
    }

    // Iteration counts. Sized so a default run stays around a few seconds:
    // parse time per iteration dominates the steady_clock granularity, and the
    // total batch keeps the process short. --quick divides by 10 for a smoke
    // check that everything links and parses.
    //
    // json_deep_n is kept below the recursion ceiling: peglib is a
    // recursive-descent engine and deeply nested input drives one C++ frame
    // chain per nesting level (array -> value -> array -> ...), each level
    // spanning several frames (the rule's match, its body holder, the
    // sequence's parse, the next rule's match, ...). How many levels fit is a
    // property of the binary and of the stack (deep_nest_depth).
    const int json_wide_n = quick ? 400 : 4000;
    const int json_deep_n = quick ? 300 : deep_nest_depth();
    const int arith_n = quick ? 500 : 5000;
    const int lr_n = quick ? 500 : 5000;
    const int lua_n = quick ? 200 : 2000;

    const int iters_small = quick ? 10 : 100; // for the larger-input workloads
    const int iters_large = quick ? 30 : 300; // for the smaller-input workloads
    const int iters_reused = quick ? 150 : 1500;
    const int diagnostic_n = quick ? 1024 : 8192;
    const int warmup = 3;

    print_header();

    if (capture_lr) {
        const auto input = peglib_bench::fixtures::left_recursive_chain(lr_n);
        if (!lr_capture_only) {
            const auto tree = run("LR tree AST", input, warmup, iters_large, [](Ctx& ctx) {
                const auto result = CaptureExprLR::parse_ast(ctx);
                return result.has_value() && result->end == ctx.input_size();
            });
            print_result(tree);
        }
        if (!lr_tree_only) {
            const auto capture = run("LR capture AST", input, warmup, iters_large, [](Ctx& ctx) {
                const auto result = CaptureExprLR::parse_ast_capture(ctx);
                return result.has_value() && result->end == ctx.input_size() &&
                       ctx.node_count() == 0 && ctx.memo_count() == 0;
            });
            print_result(capture);
        }
        return 0;
    }

    // --- JSON: wide array (allocation + memo pressure) ---
    {
        auto input = peglib_bench::fixtures::wide_json_array(json_wide_n);
        auto r = run("json wide array", input, warmup, iters_small, whole<Json>);
        print_result(r);
    }

    // --- JSON: deep nesting (recursion + per-level node) ---
    {
        auto input = peglib_bench::fixtures::deeply_nested_json(json_deep_n);
        auto r = run("json deep nest", input, warmup, iters_small, whole<Json>);
        print_result(r);
    }

    // --- Arithmetic (ordered-choice backtracking / failure churn) ---
    {
        auto input = peglib_bench::fixtures::dense_arithmetic(arith_n);
        auto r = run("arith dense (backtrack)", input, warmup, iters_large, whole<Arith>);
        print_result(r);
    }

    // --- Left-recursive (seed-grow loop + LR scan) ---
    {
        auto input = peglib_bench::fixtures::left_recursive_chain(lr_n);
        auto r = run("expr left-recursive", input, warmup, iters_large, whole<ExprLR>);
        print_result(r);
    }

    // --- Lua-like chunk (real-world grammar breadth) ---
    {
        auto input = peglib_bench::fixtures::lua_like_chunk(lua_n);
        auto r = run("lua chunk", input, warmup, iters_small, whole<Lua>);
        print_result(r);
    }

    // --- Failure at end of input (diagnostic summaries, not a second pass) ---
    {
        auto input = peglib_bench::fixtures::wide_json_array(json_wide_n);
        input.pop_back();
        auto r = run("json end failure", input, warmup, iters_small, end_failure<Json>);
        print_result(r);
    }

    // --- Repeated public entries (ordinary reuse versus LR invalidation) ---
    {
        auto input = peglib_bench::fixtures::dense_arithmetic(50);
        auto r = run_reused("arith reused entry", input, warmup, iters_reused, whole<Arith>);
        print_result(r);
    }
    {
        auto input = peglib_bench::fixtures::left_recursive_chain(50);
        auto r = run_reused("LR reused entry", input, warmup, iters_reused, whole<ExprLR>);
        print_result(r);
    }

    // --- Position-dependent owned text (memo-linked expectation collection) ---
    {
        const std::string input(diagnostic_n, 'x');
        auto r = run("diag positional text", input, warmup, iters_small, whole<Diagnostics>, 0);
        print_result(r);
    }

    return 0;
}
