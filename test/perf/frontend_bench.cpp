// Real Lua frontend throughput, with output checks outside the timed region.
// Not a CTest: use frontend_paired.sh for alternating before/after runs.
// --diag-single selects the single-expectation diagnostic policy for lex,
// parse, full and the error workloads alike; the recovery workload keeps the
// compatibility executor. Every row names its executor and policy in `mode`.
// The existing debug printer is not clean under these two GCC warnings.
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wswitch"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#endif
#include "lua/ast_print.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
#include <algorithm>
#include <bit>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "lua/compile.h"
#include "lua/lex.h"
#include "lua/parser_grammar.h"
#include "frontend_workloads.hpp"

#if defined(YUESHI_FRONTEND_MEMORY_DRIVER)
#include <limits>
#include <new>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <malloc.h>
#include <windows.h>
#include <psapi.h>
#endif
#endif

#if defined(YUESHI_FRONTEND_ALLOCATION_TRACKING)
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
#endif

namespace
{
using Clock = std::chrono::steady_clock;
using namespace peglib_bench::frontend;
using ys::lua::AstDocument;
using ys::lua::AstNode;
using ys::lua::ParserUser;
using ys::lua::StreamToken;
using ys::lua::TextStore;
using ys::lua::Token;
using ys::lua::TokenID;
using ys::lua::TokenStream;

class Fingerprint
{
public:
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
        std::ostringstream out;
        out << "0x" << std::hex << std::setfill('0') << std::setw(16) << m_hash;
        return out.str();
    }

private:
    void byte(unsigned char value)
    {
        m_hash ^= value;
        m_hash *= 1099511628211ULL;
    }

    std::uint64_t m_hash{14695981039346656037ULL};
};

std::string token_fingerprint(const TokenStream& tokens)
{
    Fingerprint hash;
    for (const auto& token : tokens) {
        hash.number(static_cast<std::uint64_t>(token.id));
        hash.number(token.start);
        hash.number(token.end);
        if (token.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_INT)) {
            hash.number(1);
            hash.number(static_cast<std::uint64_t>(token.integer()));
        } else if (token.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_FLT)) {
            static_assert(sizeof(double) == sizeof(std::uint64_t));
            hash.number(2);
            hash.number(std::bit_cast<std::uint64_t>(token.floating()));
        } else if (token.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_NAME) ||
                   token.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_STRING)) {
            hash.number(3);
            hash.text(tokens.text(token));
        } else {
            hash.number(1);
            hash.number(0);
        }
    }
    return hash.str();
}

std::string ast_fingerprint(const AstDocument& ast)
{
    Fingerprint hash;
    hash.text(ys::lua::ASTPrinter::to_sexp(ast));
    return hash.str();
}

struct Stats
{
    std::size_t nodes{0};
    std::size_t memo{0};
};

struct Observation
{
    bool ok{false};
    Stats stats;
    std::size_t auxiliary{0};
};

template<class Diag>
class BenchTokenizer : public ys::lua::BasicTokenizer<Diag>
{
    using Base = ys::lua::BasicTokenizer<Diag>;

public:
    using Base::Base;
    [[nodiscard]] Stats stats() const
    {
        return {this->m_context.node_count(), this->m_context.memo_count()};
    }
};

struct LexResult
{
    Observation observation;
    TokenStream tokens;
    std::string fingerprint;
};

template<class Diag>
LexResult lex_with(const Workload& workload, bool canonicalize, bool capture)
{
    BenchTokenizer<Diag> tokenizer{workload.source,
                                   capture ? ys::lua::LexerMode::capture
                                           : ys::lua::LexerMode::tree};
    auto tokens = tokenizer.tokenize_stream();
    const bool valid =
        !tokens.empty() &&
        tokens.back().id == static_cast<StreamToken::TokenIDType>(TokenID::TK_EOS) &&
        std::none_of(tokens.begin(), std::prev(tokens.end()), [](const StreamToken& token) {
            return token.id == -1;
        });
    LexResult result{{valid, tokenizer.stats(), tokens.size()}, std::move(tokens), {}};
    if (canonicalize)
        result.fingerprint = token_fingerprint(result.tokens);
    return result;
}

LexResult lex_once(const Workload& workload,
                   bool canonicalize,
                   bool capture = false,
                   bool diag_single = false)
{
    return diag_single ? lex_with<peg::diag_single>(workload, canonicalize, capture)
                       : lex_with<peg::diag_full>(workload, canonicalize, capture);
}

struct ParseResult
{
    Observation observation;
    std::string fingerprint;
};

ParseResult parse_once(const TokenStream& tokens,
                       bool canonicalize,
                       bool capture = false,
                       bool diag_single = false)
{
    AstDocument doc{tokens.shared_store()};
    ParserUser user{&tokens.store(), &doc};
    const auto run = [&](auto& context) {
        auto ast = capture ? ys::lua::parserconv::LuaParser::parse_ast_capture(context)
                           : ys::lua::parserconv::LuaParser::parse_ast(context);
        const bool valid = ast && context.mark() + 1 == tokens.size();
        if (ast)
            doc.set_root(*ast);
        ParseResult result{
            {valid, {context.node_count(), context.memo_count()}, ast ? ast->index() : 0}, {}};
        if (canonicalize && ast)
            result.fingerprint = ast_fingerprint(doc);
        return result;
    };
    if (diag_single) {
        peg::Context<StreamToken, ParserUser, peg::diag_single> context{
            tokens.tokens(), user};
        return run(context);
    }
    peg::Context<StreamToken, ParserUser> context{
        tokens.tokens(), user};
    return run(context);
}

// An error is "<chunk>:<line>: <message> near '<token>'". Where the failure
// is and what was found there are semantic; the message between them is the
// diagnostic. Either part is what the other is missing for.
void error_parts(std::string_view error, std::string_view chunk, Fingerprint& location)
{
    const auto prefix = std::string{chunk} + ":";
    std::string_view rest = error;
    if (error.substr(0, prefix.size()) == prefix) {
        const auto colon = error.find(':', prefix.size());
        if (colon != std::string_view::npos) {
            location.text(error.substr(0, colon + 1));
            rest = error.substr(colon + 1);
        }
    }
    // Not `near`: windows.h, which the memory driver includes, defines it.
    constexpr std::string_view near_mark = " near '";
    const auto at = rest.rfind(near_mark);
    if (at != std::string_view::npos && !rest.empty() && rest.back() == '\'') {
        location.text(rest.substr(at));
    } else {
        location.text("<without a near token>");
    }
}

// A failed workload has no AST: its semantic fingerprint is the hash of
// nothing. Where its errors are is the location and their wording the
// diagnostic fingerprint. A successful run has neither, which is "-".
struct FullResult
{
    Observation observation;
    std::string fingerprint;
    std::string diagnostic{"-"};
    std::string location{"-"};
    std::size_t errors{0};
};

ys::lua::ParseResult compile_once(const Workload& workload, bool capture, bool diag_single)
{
    const auto mode = capture ? ys::lua::ParserMode::capture : ys::lua::ParserMode::tree;
    return diag_single ? ys::lua::compile_source<peg::diag_single>(workload.source,
                                                                   workload.name, mode)
                       : ys::lua::compile_source(workload.source, workload.name, mode);
}

FullResult full_with(const Workload& workload, bool canonicalize, bool capture, bool diag_single)
{
    auto result = compile_once(workload, capture, diag_single);
    const bool valid = workload.succeeds ? result.ast && result.errors.empty()
                                         : !result.ast && !result.errors.empty();
    FullResult out{{valid, {}, result.ast ? result.ast->index() : result.errors.size()},
                   {},
                   "-",
                   "-",
                   result.errors.size()};
    if (canonicalize) {
        Fingerprint semantic;
        if (result.ast)
            semantic.text(ys::lua::ASTPrinter::to_sexp(*result.ast));
        out.fingerprint = semantic.str();
        if (!result.errors.empty()) {
            Fingerprint hash;
            Fingerprint location;
            for (const auto& error : result.errors) {
                hash.text(error);
                error_parts(error, workload.name, location);
            }
            out.diagnostic = hash.str();
            out.location = location.str();
        }
    }
    return out;
}

FullResult full_once(const Workload& workload,
                     bool canonicalize,
                     bool capture = false,
                     bool diag_single = false)
{
    return full_with(workload, canonicalize, capture, diag_single);
}

struct Reference
{
    Stats lex;
    Stats parse;
    std::size_t tokens{0};
    std::size_t auxiliary{0};
    // The semantic fingerprint of the workload: its Tokens, AST and, for an
    // error workload, where it failed. Every row of the workload carries it,
    // whatever stage it timed.
    std::string fingerprint;
    std::string diagnostic{"-"};
    TokenStream prepared;
};

// A row's mode: the executor and the diagnostic policy it ran with.
std::string mode_name(std::string_view executor, std::string_view policy)
{
    return std::string{executor} + '/' + std::string{policy};
}

Reference prepare(const Workload& workload, bool capture = false, bool diag_single = false)
{
    Reference reference;
    // The same output under another executor or policy: as many errors, at
    // the same places, found at the same tokens. The wording is compared only
    // within one policy.
    const auto same_output = [&](const FullResult& actual, const FullResult& expected) {
        return actual.observation.ok && actual.errors == expected.errors &&
               actual.fingerprint == expected.fingerprint && actual.location == expected.location &&
               (diag_single || actual.diagnostic == expected.diagnostic);
    };
    if (!workload.succeeds) {
        // What an error workload outputs is its token stream, with a lexical
        // error's sentinel in it, the absence of an AST, and where the compile
        // failed. The wording of the error belongs to the diagnostic
        // fingerprint, which the single policy is not expected to share. The
        // reference run is the row's own mode; the tree executor under the full
        // policy is what another mode is checked against.
        const auto lex = lex_once(workload, true, capture, diag_single);
        const auto full = full_once(workload, true, capture, diag_single);
        require(full.observation.ok,
                workload.name + ": expected a failed compile with a diagnostic");
        if (capture || diag_single) {
            const auto plain_lex = lex_once(workload, true);
            const auto plain = full_once(workload, true);
            require(plain.observation.ok && same_output(full, plain),
                    workload.name + ": the failed compile differs");
            require(lex.fingerprint == plain_lex.fingerprint,
                    workload.name + ": Tokens differ");
        }
        reference.auxiliary = full.errors;
        Fingerprint hash;
        hash.text("yueshi-frontend-error-v1");
        hash.text(workload.name);
        hash.text(lex.fingerprint);
        hash.text(full.location);
        reference.fingerprint = hash.str();
        reference.diagnostic = full.diagnostic;
        return reference;
    }

    auto lex = lex_once(workload, true);
    require(lex.observation.ok, workload.name + ": lexing failed");
    auto parse = parse_once(lex.tokens, true);
    require(parse.observation.ok, workload.name + ": parsing failed or did not reach EOS");
    const auto full = full_once(workload, true);
    require(full.observation.ok, workload.name + ": compile_source failed");
    require(parse.fingerprint == full.fingerprint,
            workload.name + ": pre-lexed and full ASTs differ");
    if (capture || diag_single) {
        const auto actual_lex = lex_once(workload, true, capture, diag_single);
        require(actual_lex.observation.ok && actual_lex.fingerprint == lex.fingerprint,
                workload.name + ": Tokens differ");
        const auto actual_parse = parse_once(lex.tokens, true, capture, diag_single);
        require(actual_parse.observation.ok && actual_parse.fingerprint == parse.fingerprint,
                workload.name + ": AST differs");
        const auto actual_full = full_once(workload, true, capture, diag_single);
        require(same_output(actual_full, full), workload.name + ": compile_source differs");
    }

    reference.lex = lex.observation.stats;
    reference.parse = parse.observation.stats;
    reference.tokens = lex.tokens.size();
    reference.auxiliary = parse.observation.auxiliary;
    Fingerprint hash;
    hash.text("yueshi-frontend-v1");
    hash.text(workload.name);
    hash.text(lex.fingerprint);
    hash.text(full.fingerprint);
    reference.fingerprint = hash.str();
    reference.prepared = std::move(lex.tokens);
    return reference;
}

template<typename Run, typename Validate>
double measure(std::string_view name, int iterations, Run&& run, Validate&& validate)
{
    const auto check = [&](const Observation& observed) {
        require(observed.ok && validate(observed), std::string{name} + ": output check failed");
    };
    check(run());
    const auto begin = Clock::now();
    for (int i = 0; i < iterations; ++i)
        check(run());
    const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    return seconds / static_cast<double>(iterations);
}

bool same_stats(const Observation& observed, Stats expected)
{
    return observed.stats.nodes == expected.nodes && observed.stats.memo == expected.memo;
}

struct Result
{
    std::string suite;
    std::string stage;
    std::string workload;
    std::size_t files{1};
    std::size_t bytes{0};
    int iterations{1};
    double milliseconds{0};
    std::optional<std::size_t> tokens;
    std::optional<std::size_t> nodes;
    std::optional<std::size_t> memo;
    std::string fingerprint;
    std::string diagnostic{"-"};
    std::string mode;
};

template<typename T>
std::string count(const std::optional<T>& value)
{
    return value ? std::to_string(*value) : "-";
}

void accumulate(std::optional<std::size_t>& total, const std::optional<std::size_t>& value)
{
    if (value)
        total = total.value_or(0) + *value;
}

void print(const Result& result)
{
    const double mib =
        static_cast<double>(result.bytes) / (1024.0 * 1024.0 * result.milliseconds / 1000.0);
    std::cout << result.suite << '\t' << result.stage << '\t' << result.workload << '\t'
              << result.files << '\t' << result.bytes << '\t' << result.iterations << '\t'
              << std::fixed << std::setprecision(3) << result.milliseconds << '\t' << mib << '\t'
              << count(result.tokens) << '\t' << count(result.nodes) << '\t' << count(result.memo)
              << '\t' << result.fingerprint << '\t' << result.diagnostic << '\t' << result.mode
              << "\t1\n";
}

std::string canonical_stage(std::string_view stage)
{
    if (stage == "parse") return "parse-ast";
    if (stage == "full") return "frontend-ast";
    return std::string{stage};
}

std::vector<Result> run_valid(const Workload& workload,
                              std::string suite,
                              int iterations,
                              bool capture,
                              bool diag_single,
                              bool full_only)
{
    const auto reference = prepare(workload, capture, diag_single);
    const auto mode = mode_name(capture ? "capture" : "tree",
                                diag_single ? "diag_single" : "diag_full");
    const auto valid_lex = [&](const Observation& observed) {
        return same_stats(observed, capture ? Stats{} : reference.lex) &&
               observed.auxiliary == reference.tokens;
    };
    const auto valid_parse = [&](const Observation& observed) {
        const auto expected = capture ? Stats{} : reference.parse;
        return same_stats(observed, expected) && observed.auxiliary == reference.auxiliary;
    };
    const auto valid_full = [&](const Observation& observed) {
        return observed.auxiliary == reference.auxiliary;
    };
    std::vector<Result> results;
    if (!full_only) {
        const double lex = measure(
            workload.name + "/lex",
            iterations,
            [&] { return lex_once(workload, false, capture, diag_single).observation; },
            valid_lex);
        const double parse = measure(
            workload.name + "/parse-ast",
            iterations,
            [&] { return parse_once(reference.prepared, false, capture, diag_single).observation; },
            valid_parse);
        const auto parse_stats = capture ? Stats{} : reference.parse;
        results.push_back({suite,
                           "lex",
                           workload.name,
                           1,
                           workload.source.size(),
                           iterations,
                           lex * 1000.0,
                           reference.tokens,
                           capture ? 0 : reference.lex.nodes,
                           capture ? 0 : reference.lex.memo,
                           reference.fingerprint,
                           reference.diagnostic,
                           mode});
        results.push_back({suite,
                           "parse-ast",
                           workload.name,
                           1,
                           workload.source.size(),
                           iterations,
                           parse * 1000.0,
                           reference.tokens,
                           parse_stats.nodes,
                           parse_stats.memo,
                           reference.fingerprint,
                           reference.diagnostic,
                           mode});
    }
    const double full = measure(
        workload.name + "/frontend-ast",
        iterations,
        [&] { return full_once(workload, false, capture, diag_single).observation; },
        valid_full);
    results.push_back({suite,
                       "frontend-ast",
                       workload.name,
                       1,
                       workload.source.size(),
                       iterations,
                       full * 1000.0,
                       reference.tokens,
                       std::nullopt,
                       std::nullopt,
                       reference.fingerprint,
                       reference.diagnostic,
                       mode});
    return results;
}

Result run_error(const Workload& workload,
                 std::string suite,
                 int iterations,
                 bool capture,
                 bool diag_single)
{
    const auto reference = prepare(workload, capture, diag_single);
    const double seconds = measure(
        workload.name + "/frontend-ast",
        iterations,
        [&] { return full_once(workload, false, capture, diag_single).observation; },
        [&](const Observation& observed) { return observed.auxiliary == reference.auxiliary; });
    return {std::move(suite),
            "frontend-ast",
            workload.name,
            1,
            workload.source.size(),
            iterations,
            seconds * 1000.0,
            std::nullopt,
            std::nullopt,
            std::nullopt,
            reference.fingerprint,
            reference.diagnostic,
            mode_name(capture ? "capture" : "tree", diag_single ? "diag_single" : "diag_full")};
}

void run_suite(const std::vector<Workload>& workloads,
               const std::string& suite,
               int iterations,
               bool per_file,
               bool capture,
               bool diag_single,
               bool full_only)
{
    require(!workloads.empty(), "an empty benchmark suite");
    std::map<std::string, Result> totals;
    Fingerprint semantic;
    Fingerprint diagnostic;
    bool any_diagnostic = false;
    for (const auto& workload : workloads) {
        auto results = workload.succeeds
                           ? run_valid(workload, suite, iterations, capture, diag_single, full_only)
                           : std::vector<Result>{run_error(workload, suite, iterations, capture,
                                                           diag_single)};
        semantic.text(workload.name);
        semantic.text(results.front().fingerprint);
        diagnostic.text(workload.name);
        diagnostic.text(results.front().diagnostic);
        // A suite's diagnostic fingerprint is "-" while no workload of it has one.
        any_diagnostic = any_diagnostic || results.front().diagnostic != "-";
        for (auto result : results) {
            auto it = totals.find(result.stage);
            if (it == totals.end()) {
                it = totals
                         .emplace(result.stage,
                                  Result{suite,
                                         result.stage,
                                         suite,
                                         0,
                                         0,
                                         iterations,
                                         0,
                                         std::nullopt,
                                         std::nullopt,
                                         std::nullopt,
                                         {}})
                         .first;
            }
            auto& total = it->second;
            total.diagnostic = result.diagnostic;
            total.mode = result.mode;
            ++total.files;
            total.bytes += result.bytes;
            total.milliseconds += result.milliseconds;
            accumulate(total.tokens, result.tokens);
            accumulate(total.nodes, result.nodes);
            accumulate(total.memo, result.memo);
            if (per_file) {
                result.workload = suite + "/" + result.workload;
                print(result);
            }
        }
    }
    const auto semantic_suite = semantic.str();
    const auto diagnostic_suite = diagnostic.str();
    for (const std::string_view stage : {"lex", "parse-ast", "frontend-ast"}) {
        if (auto it = totals.find(std::string{stage}); it != totals.end()) {
            it->second.fingerprint = semantic_suite;
            it->second.diagnostic = any_diagnostic ? diagnostic_suite : "-";
            print(it->second);
        }
    }
}

struct PEG_GRAMMAR(RecoveryBench, void)
{
    RULE(item) { return +digit >> ch(';'); };
    PEG_RECOVER(item, peg::sync_set({';'}));
    RULE(input) { return *item >> eof; };
    PEG_START(input);
};

void tree_fingerprint(Fingerprint& hash, const peg::TreeNode* node)
{
    hash.text(node->tag == peg::combinator_tag ? "#" : peg::rule_name(node->tag));
    hash.number(node->flags);
    hash.number(node->start);
    hash.number(node->end);
    hash.number(node->alt_winner);
    hash.number(node->children.size());
    for (const auto* child : node->children)
        tree_fingerprint(hash, child);
}

// The recovery workload's tree is its semantic fingerprint and its recovery
// diagnostics the diagnostic one.
FullResult recovery_once(std::string_view input, bool canonicalize)
{
    peg::Context<char> context{input};
    const auto* tree = RecoveryBench::parse_tree(context);
    auto diagnostics = context.take_diagnostics();
    FullResult result{
        {tree && context.ended(), {context.node_count(), context.memo_count()}, diagnostics.size()},
        {},
        "-",
        "-",
        0};
    if (canonicalize) {
        Fingerprint semantic;
        Fingerprint diagnostic;
        semantic.text("peglib-recovery-v1");
        semantic.number(context.mark());
        if (tree)
            tree_fingerprint(semantic, tree);
        for (const auto& diagnostic_item : diagnostics) {
            diagnostic.number(diagnostic_item.position());
            for (const auto& expected : diagnostic_item.expected()) {
                diagnostic.number(static_cast<unsigned>(expected.kind));
                diagnostic.text(expected.text);
            }
        }
        result.fingerprint = semantic.str();
        if (!diagnostics.empty())
            result.diagnostic = diagnostic.str();
    }
    return result;
}

std::string recovery_input()
{
    std::string source;
    for (int i = 0; i < 512; ++i) {
        source += std::to_string(i) + ";bad;";
    }
    return source;
}

void run_recovery(int iterations)
{
    const std::string input = recovery_input();
    const auto reference = recovery_once(input, true);
    require(reference.observation.ok && reference.errors == 0 &&
                reference.observation.auxiliary == 512,
            "core-recovery: incorrect baseline");
    const double seconds = measure(
        "core-recovery",
        iterations,
        [&] { return recovery_once(input, false).observation; },
        [&](const Observation& observed) {
            return same_stats(observed, reference.observation.stats) &&
                   observed.auxiliary == reference.observation.auxiliary;
        });
    print({"micro",
           "recover",
           "core-recovery",
           1,
           input.size(),
           iterations,
           seconds * 1000.0,
           std::nullopt,
           reference.observation.stats.nodes,
           reference.observation.stats.memo,
           reference.fingerprint,
           reference.diagnostic,
           mode_name("tree", "diag_full")});
}

#if defined(YUESHI_FRONTEND_MEMORY_DRIVER)
struct ProcessMemory
{
    std::size_t peak_working_set;
    std::size_t peak_private;
};

ProcessMemory process_memory()
{
#if defined(_WIN32)
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    require(GetProcessMemoryInfo(GetCurrentProcess(),
                                 reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                 sizeof(counters)) != 0,
            "GetProcessMemoryInfo failed");
    return {counters.PeakWorkingSetSize, counters.PeakPagefileUsage};
#else
    throw std::runtime_error{"process memory measurement currently requires Windows"};
#endif
}

struct AllocationSnapshot
{
    std::size_t allocated{0};
    std::size_t allocations{0};
    std::size_t live_peak{0};
};

void reset_allocations()
{
#if defined(YUESHI_FRONTEND_ALLOCATION_TRACKING)
    allocated_bytes = 0;
    allocation_count = 0;
    live_bytes = 0;
    live_peak_bytes = 0;
    track_allocations = true;
#endif
}

std::size_t current_live_bytes()
{
#if defined(YUESHI_FRONTEND_ALLOCATION_TRACKING)
    return live_bytes;
#else
    return 0;
#endif
}

AllocationSnapshot finish_allocations()
{
#if defined(YUESHI_FRONTEND_ALLOCATION_TRACKING)
    track_allocations = false;
    require(live_bytes == 0, "measured allocations escaped their ownership scope");
    return {allocated_bytes, allocation_count, live_peak_bytes};
#else
    return {};
#endif
}

struct OwnershipUsage
{
    std::size_t source_bytes{0};
    std::size_t decoded_bytes{0};
    std::size_t token_bytes{0};
    std::size_t synthetic_bytes{0};
    std::size_t payload_bytes{0};
    std::size_t list_size_bytes{0};
    std::size_t list_capacity_bytes{0};
    std::size_t list_waste_bytes{0};
    std::size_t list_count{0};
    std::size_t list_blocks{0};
    std::size_t overhead_bytes{0};
    std::size_t nodes{0};

    void add(const OwnershipUsage& other)
    {
        source_bytes += other.source_bytes;
        decoded_bytes += other.decoded_bytes;
        token_bytes += other.token_bytes;
        synthetic_bytes += other.synthetic_bytes;
        payload_bytes += other.payload_bytes;
        list_size_bytes += other.list_size_bytes;
        list_capacity_bytes += other.list_capacity_bytes;
        list_waste_bytes += other.list_waste_bytes;
        list_count += other.list_count;
        list_blocks += other.list_blocks;
        overhead_bytes += other.overhead_bytes;
        nodes += other.nodes;
    }
};

struct MemoryPass
{
    Observation first;
    std::size_t second;
    OwnershipUsage ownership{};
};

OwnershipUsage stream_ownership(const TokenStream& tokens)
{
    return {tokens.store().source.capacity(), tokens.store().decoded.capacity(),
            tokens.tokens().capacity() * sizeof(StreamToken)};
}

OwnershipUsage document_ownership(const AstDocument& document, bool include_shared_text)
{
    const auto usage = document.memory_usage();
    return {include_shared_text ? usage.source_bytes : 0,
            include_shared_text ? usage.decoded_bytes : 0,
            0,
            usage.synthetic_bytes,
            usage.payload_bytes,
            usage.list_size_bytes,
            usage.list_capacity_bytes,
            usage.list_waste_bytes,
            usage.list_count,
            usage.list_blocks,
            usage.overhead_bytes,
            usage.nodes};
}

MemoryPass memory_lex(const Workload& workload, bool capture, bool diag_single)
{
    auto result = lex_once(workload, false, capture, diag_single);
    return {result.observation, current_live_bytes(), stream_ownership(result.tokens)};
}

MemoryPass memory_parse(const TokenStream& tokens, bool capture, bool diag_single)
{
    AstDocument doc{tokens.shared_store()};
    ParserUser user{&tokens.store(), &doc};
    std::optional<AstNode> ast;
    Observation observation;
    const auto parse = [&](auto& context) {
        ast = capture ? ys::lua::parserconv::LuaParser::parse_ast_capture(context)
                      : ys::lua::parserconv::LuaParser::parse_ast(context);
        if (ast)
            doc.set_root(*ast);
        observation = {ast && context.mark() + 1 == tokens.size(),
                       {context.node_count(), context.memo_count()},
                       ast ? ast->index() : 0};
    };
    if (diag_single) {
        peg::Context<StreamToken, ParserUser, peg::diag_single> context{
            tokens.tokens(), user};
        parse(context);
    } else {
        peg::Context<StreamToken, ParserUser> context{
            tokens.tokens(), user};
        parse(context);
    }
    return {observation, current_live_bytes(), document_ownership(doc, false)};
}

MemoryPass memory_full(const Workload& workload, bool capture, bool diag_single)
{
    auto result = compile_once(workload, capture, diag_single);
    Observation observation{workload.succeeds ? result.ast && result.errors.empty()
                                              : !result.ast && !result.errors.empty(),
                            {},
                            result.ast ? result.ast->index() : result.errors.size()};
    return {observation, current_live_bytes(),
            result.ast ? document_ownership(*result.ast, true) : OwnershipUsage{}};
}

MemoryPass memory_recovery(std::string_view input)
{
    peg::Context<char> context{input};
    const auto* tree = RecoveryBench::parse_tree(context);
    auto diagnostics = context.take_diagnostics();
    Observation observation{tree && context.ended() && diagnostics.size() == 512,
                            {context.node_count(), context.memo_count()},
                            diagnostics.size()};
    return {observation, 0};
}

struct MemoryRow
{
    std::string suite;
    std::string stage;
    std::string workload;
    std::size_t files{0};
    std::size_t bytes{0};
    std::size_t allocated{0};
    std::size_t allocations{0};
    std::size_t live_peak{0};
    std::size_t retained{0};
    ProcessMemory process{};
    OwnershipUsage ownership{};
};

template<typename Prepare, typename Run>
void accumulate_memory(MemoryRow& row,
                       const Workload& workload,
                       Prepare&& prepare_input,
                       Run&& run)
{
    auto prepared = prepare_input(workload);
    {
        const auto warmup = run(prepared);
        require(warmup.first.ok, row.suite + "/" + row.stage + "/" + workload.name +
                                     ": output check failed during warmup");
    }
    reset_allocations();
    {
        const auto measured = run(prepared);
        require(measured.first.ok,
                row.suite + "/" + row.stage + "/" + workload.name + ": output check failed");
        ++row.files;
        row.bytes += workload.source.size();
        row.retained += measured.second;
        row.ownership.add(measured.ownership);
    }
    const auto allocation = finish_allocations();
    row.allocated += allocation.allocated;
    row.allocations += allocation.allocations;
    row.live_peak = std::max(row.live_peak, allocation.live_peak);
}

MemoryRow run_memory(const std::string& suite,
                     const std::string& stage,
                     const std::string& selected,
                     bool capture,
                     bool diag_single)
{
    require(suite == "corpus" || suite == "micro" || suite == "all", "unknown --suite: " + suite);
    require(stage == "lex" || stage == "parse-ast" || stage == "frontend-ast" ||
                stage == "recover",
            "unknown --stage: " + stage);
    MemoryRow row{suite, stage, selected.empty() ? suite : selected, 0, 0, 0, 0, 0, 0, {}};
    if (stage == "recover") {
        require(suite == "micro" && (selected.empty() || selected == "core-recovery"),
                "recovery belongs to --suite micro");
        row.workload = "core-recovery";
        Workload workload{"core-recovery", recovery_input()};
        accumulate_memory(
            row,
            workload,
            [](const Workload& item) -> std::string_view { return item.source; },
            [](std::string_view input) { return memory_recovery(input); });
    } else {
        auto workloads = suite == "micro" ? micro() : corpus(YUESHI_CORPUS_DIR);
        if (suite == "all") {
            auto directed = micro();
            workloads.insert(workloads.end(),
                             std::make_move_iterator(directed.begin()),
                             std::make_move_iterator(directed.end()));
        }
        for (const auto& workload : workloads) {
            if ((!selected.empty() && workload.name != selected) ||
                (stage != "frontend-ast" && !workload.succeeds)) {
                continue;
            }
            if (stage == "lex") {
                accumulate_memory(
                    row,
                    workload,
                    [](const Workload& item) -> const Workload& { return item; },
                    [capture, diag_single](const Workload& item) {
                        return memory_lex(item, capture, diag_single);
                    });
            } else if (stage == "parse-ast") {
                accumulate_memory(
                    row,
                    workload,
                    [](const Workload& item) { return lex_once(item, false); },
                    [capture, diag_single](const LexResult& input) {
                        return memory_parse(input.tokens, capture, diag_single);
                    });
            } else {
                accumulate_memory(
                    row,
                    workload,
                    [](const Workload& item) -> const Workload& { return item; },
                    [capture, diag_single](const Workload& item) {
                        return memory_full(item, capture, diag_single);
                    });
            }
        }
    }
    require(!selected.empty() ? row.files == 1 : row.files != 0,
            "no applicable workload named " + selected);
    row.process = process_memory();
    return row;
}

void print(const MemoryRow& row)
{
#if defined(YUESHI_FRONTEND_ALLOCATION_TRACKING)
    const std::optional<std::size_t> allocated = row.allocated;
    const std::optional<std::size_t> allocations = row.allocations;
    const std::optional<std::size_t> live_peak = row.live_peak;
    const std::optional<std::size_t> retained = row.retained;
#else
    const std::optional<std::size_t> allocated;
    const std::optional<std::size_t> allocations;
    const std::optional<std::size_t> live_peak;
    const std::optional<std::size_t> retained;
#endif
    std::cout << row.suite << '\t' << row.stage << '\t' << row.workload << '\t' << row.files << '\t'
              << row.bytes << '\t' << count(allocated) << '\t' << count(allocations) << '\t'
              << count(live_peak) << '\t' << count(retained) << '\t' << row.process.peak_working_set
              << '\t' << row.process.peak_private << "\t1\n";
}

void print_ownership(const MemoryRow& row)
{
    const auto& o = row.ownership;
    std::cout << "suite\tstage\tworkload\tfiles\tbytes\tsource_capacity_bytes"
                 "\tdecoded_capacity_bytes\ttoken_capacity_bytes\tsynthetic_capacity_bytes"
                 "\tast_payload_capacity_bytes\tast_list_size_bytes\tast_list_capacity_bytes"
                 "\tast_list_waste_bytes\tast_list_count\tast_list_blocks"
                 "\tast_overhead_bytes\tast_nodes\tretained_bytes\tok\n"
              << row.suite << '\t' << row.stage << '\t' << row.workload << '\t'
              << row.files << '\t' << row.bytes << '\t' << o.source_bytes << '\t'
              << o.decoded_bytes << '\t' << o.token_bytes << '\t' << o.synthetic_bytes << '\t'
              << o.payload_bytes << '\t' << o.list_size_bytes << '\t' << o.list_capacity_bytes
              << '\t' << o.list_waste_bytes << '\t' << o.list_count << '\t' << o.list_blocks
              << '\t' << o.overhead_bytes << '\t' << o.nodes << '\t' << row.retained << "\t1\n";
}

std::vector<Workload> memory_workloads(const std::string& suite)
{
    require(suite == "corpus" || suite == "micro" || suite == "all", "unknown --suite: " + suite);
    auto workloads = suite == "micro" ? micro() : corpus(YUESHI_CORPUS_DIR);
    if (suite == "all") {
        auto directed = micro();
        workloads.insert(workloads.end(),
                         std::make_move_iterator(directed.begin()),
                         std::make_move_iterator(directed.end()));
    }
    return workloads;
}

void list_memory(const std::string& suite)
{
    const auto workloads = memory_workloads(suite);
    std::cout << "suite\tstage\tworkload\tfiles\tbytes\n";
    for (const std::string_view stage : {"lex", "parse-ast", "frontend-ast"}) {
        std::size_t files = 0;
        std::size_t bytes = 0;
        for (const auto& workload : workloads) {
            if (stage != "frontend-ast" && !workload.succeeds) {
                continue;
            }
            ++files;
            bytes += workload.source.size();
            std::cout << suite << '\t' << stage << '\t' << workload.name << "\t1\t"
                      << workload.source.size() << '\n';
        }
        std::cout << suite << '\t' << stage << '\t' << suite << '\t' << files << '\t' << bytes
                  << '\n';
    }
    if (suite == "micro" || suite == "all") {
        const auto input = recovery_input();
        std::cout << "micro\trecover\tcore-recovery\t1\t" << input.size() << '\n';
    }
}

void memory_usage()
{
    std::cout << "usage: yueshi_frontend_memory --list [all|corpus|micro]\n"
                 "       yueshi_frontend_memory --stage lex|parse-ast|frontend-ast|recover\n"
                 "                                [--suite all|corpus|micro] [--workload NAME]\n"
                 "                                [--capture] [--diag-single] [--ownership]\n";
}
#endif

int memory_main(int argc, char** argv)
{
#if !defined(YUESHI_FRONTEND_MEMORY_DRIVER)
    (void)argc;
    (void)argv;
    std::cerr << "memory measurement uses the yueshi_frontend_memory/_rss executables\n";
    return 2;
#else
    std::string suite = "all";
    std::string stage;
    std::string workload;
    bool list = false;
    bool capture = false;
    bool diag_single = false;
    bool ownership = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--capture") {
            capture = true;
        } else if (arg == "--diag-single") {
            diag_single = true;
        } else if (arg == "--ownership") {
            ownership = true;
        } else if (arg == "--list") {
            list = true;
        } else if (arg == "--suite" && i + 1 < argc) {
            suite = argv[++i];
        } else if (arg == "--stage" && i + 1 < argc) {
            stage = canonical_stage(argv[++i]);
        } else if (arg == "--workload" && i + 1 < argc) {
            workload = argv[++i];
        } else if (arg == "--help") {
            memory_usage();
            return 0;
        } else {
            std::cerr << "unknown or incomplete option: " << arg << '\n';
            memory_usage();
            return 2;
        }
    }
#if !defined(YUESHI_FRONTEND_ALLOCATION_TRACKING)
    require(!ownership, "--ownership requires yueshi_frontend_memory");
#endif
    if (list) {
        require(stage.empty() && workload.empty() && !ownership,
                "--list cannot be combined with a measurement");
        list_memory(suite);
    } else {
        require(!stage.empty(), "--stage is required");
        auto row = run_memory(suite, stage, workload, capture, diag_single);
        if (ownership) {
            print_ownership(row);
        } else {
            std::cout << "suite\tstage\tworkload\tfiles\tbytes\tallocated_bytes\tallocations"
                         "\tlive_peak_bytes\tretained_bytes\tpeak_working_set_bytes"
                         "\tpeak_private_bytes\tok\n";
            print(row);
        }
    }
    return 0;
#endif
}

int positive(std::string_view text, std::string_view option)
{
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && value > 0,
            std::string{option} + " needs a positive integer");
    return value;
}

void usage()
{
    std::cout
        << "usage: yueshi_frontend_bench [--quick] [--iterations N] [--suite all|corpus|micro]\n"
           "                            [--capture] [--diag-single] [--full-only] [--per-file]\n"
           "                            [--frontend-ast-only] [--workload NAME] [file.lua ...]\n"
           "  --quick: smoke mode (1 warmup + 1 timed iteration, overrides --iterations);\n"
           "           covers corpus, micro, error inputs and recovery with full output checks.\n";
}

} // namespace

int main(int argc, char** argv)
try {
#if defined(YUESHI_FRONTEND_MEMORY_DRIVER)
    constexpr bool memory_driver = true;
#else
    constexpr bool memory_driver = false;
#endif
    if (memory_driver) {
        return memory_main(argc, argv);
    }
    int iterations = 3;
    std::string suite = "all";
    std::string selected_workload;
    bool per_file = false;
    bool capture = false;
    bool diag_single = false;
    bool full_only = false;
    bool quick = false;
    std::vector<std::filesystem::path> files;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--capture") {
            capture = true;
        } else if (arg == "--diag-single") {
            diag_single = true;
        } else if (arg == "--full-only" || arg == "--frontend-ast-only") {
            full_only = true;
        } else if (arg == "--quick") {
            quick = true;
        } else if (arg == "--iterations" && i + 1 < argc) {
            iterations = positive(argv[++i], "--iterations");
        } else if (arg == "--suite" && i + 1 < argc) {
            suite = argv[++i];
        } else if (arg == "--workload" && i + 1 < argc) {
            selected_workload = argv[++i];
        } else if (arg == "--per-file") {
            per_file = true;
        } else if (arg == "--help") {
            usage();
            return 0;
        } else if (!arg.empty() && arg.front() != '-') {
            files.emplace_back(arg);
        } else {
            std::cerr << "unknown or incomplete option: " << arg << '\n';
            usage();
            return 2;
        }
    }
    if (quick) {
        iterations = 1;
    }
    require(suite == "all" || suite == "corpus" || suite == "micro", "unknown --suite: " + suite);
    require(selected_workload.empty() || files.empty(), "--workload cannot select among custom files");

    std::cout << "suite\tstage\tworkload\tfiles\tbytes\titerations\tms\tmib_s\ttokens"
                 "\tnodes\tmemo\tsemantic_digest\tdiagnostic_digest\tmode\tok\n";
    if (!files.empty()) {
        std::vector<Workload> custom;
        for (const auto& path : files)
            custom.push_back({path.filename().string(), read_file(path)});
        run_suite(custom, "custom", iterations, per_file, capture, diag_single, full_only);
    } else {
        if (suite == "all" || suite == "corpus") {
            run_suite(select_workload(corpus(YUESHI_CORPUS_DIR), selected_workload),
                      "corpus", iterations, per_file, capture, diag_single, full_only);
        }
        if (suite == "all" || suite == "micro") {
            run_suite(select_workload(micro(), selected_workload),
                      "micro", iterations, per_file, capture, diag_single, full_only);
            if (!full_only) {
                run_recovery(iterations);
            }
        }
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "yueshi_frontend_bench: " << error.what() << '\n';
    return 1;
}
