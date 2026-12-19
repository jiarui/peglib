#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "frontend_workloads.hpp"
#include "lua/lex_grammar.h"
#include "lua/parser_grammar.h"

namespace
{
using Clock = std::chrono::steady_clock;
using ys::lua::AstDocument;
using ys::lua::AstNode;
using ys::lua::ParserUser;
using ys::lua::StreamToken;
using ys::lua::TokenStream;
using ys::lua::TextStore;
using ys::lua::Token;
using ys::lua::TokenID;
using ys::lua::lexconv::LuaLexer;
using ys::lua::parserconv::LuaParser;
using peglib_bench::frontend::Workload;
using peglib_bench::frontend::require;

struct Phases
{
    double lex_capture{0};
    double lex_capture_destroy{0};
    double lex_tree{0};
    double lex_fold{0};
    double lex_tokens_destroy{0};
    double lex_tree_destroy{0};
    double parse_capture{0};
    double ast_fold{0};
    double ast_destroy{0};
    double parse_capture_destroy{0};
};

double elapsed(Clock::time_point start)
{
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

struct Prepared
{
    TokenStream tokens;
    std::size_t raw_tokens{0};
    std::size_t root{0};
};

std::size_t initial_position(std::string_view source)
{
    if (source.empty() || source.front() != '#') {
        return 0;
    }
    std::size_t position = 0;
    while (position < source.size() && source[position] != '\n' && source[position] != '\r') {
        ++position;
    }
    if (position < source.size()) {
        if (source[position] == '\r' && position + 1 < source.size() &&
            source[position + 1] == '\n') {
            return position + 2;
        }
        return position + 1;
    }
    return position;
}

Prepared prepare(const Workload& workload)
{
    ys::lua::Tokenizer tokenizer{workload.source};
    auto tokens = tokenizer.tokenize_stream();
    require(tokens.size() > 1 &&
                tokens.back().id == static_cast<StreamToken::TokenIDType>(TokenID::TK_EOS),
            workload.name + ": lexical preparation failed");
    for (std::size_t i = 0; i + 1 < tokens.size(); ++i) {
        require(tokens[i].id != -1, workload.name + ": lexical preparation failed");
    }
    AstDocument doc{tokens.shared_store()};
    peg::Context<StreamToken, ParserUser> context{
        tokens.tokens(), ParserUser{&tokens.store(), &doc}};
    auto ast = LuaParser::parse_ast_capture(context);
    require(ast && context.mark() + 1 == tokens.size(),
            workload.name + ": parser preparation failed");
    const auto raw_tokens = tokens.size() - 1;
    return {std::move(tokens), raw_tokens, ast->index()};
}

void lex_capture(const Workload& workload, Phases& phases)
{
    TextStore store;
    store.source = workload.source;
    using Input = peg::detail::CaptureRecognitionContext<peg::Context<char, TextStore*>>;
    auto start = Clock::now();
    std::optional<Input> input{std::in_place, store.source, &store};
    std::optional<peg::detail::CaptureContext<Input>> capture{std::in_place, *input};
    input->reset(initial_position(store.source));
    const auto result = peg::detail::run_capture<LuaLexer, LuaLexer::lexer_tag>(*capture);
    phases.lex_capture += elapsed(start);
    require(result.success && input->ended(), workload.name + ": capture lexing failed");
    start = Clock::now();
    capture.reset();
    input.reset();
    phases.lex_capture_destroy += elapsed(start);
}

void lex_tree(const Workload& workload, const Prepared& expected, Phases& phases)
{
    auto start = Clock::now();
    TextStore store;
    store.source = workload.source;
    std::optional<peg::Context<char, TextStore*>> input{std::in_place, store.source, &store};
    input->reset(initial_position(store.source));
    const auto result = peg::detail::run_rule<LuaLexer, LuaLexer::lexer_tag>(*input);
    phases.lex_tree += elapsed(start);
    require(result.success && input->ended(), workload.name + ": tree lexing failed");
    start = Clock::now();
    std::optional<std::vector<StreamToken>> tokens{std::in_place,
        peg::detail::fold_rule<LuaLexer, LuaLexer::lexer_tag>(*input, *result.node)};
    phases.lex_fold += elapsed(start);
    require(tokens->size() == expected.raw_tokens, workload.name + ": token fold changed output");
    start = Clock::now();
    tokens.reset();
    phases.lex_tokens_destroy += elapsed(start);
    start = Clock::now();
    input.reset();
    phases.lex_tree_destroy += elapsed(start);
}

void parse_capture(const Workload& workload,
                   const Prepared& expected,
                   Phases& phases
#if defined(PEGLIB_CAPTURE_STATS)
                   , peg::detail::CaptureStats* statistics = nullptr
#endif
)
{
    std::optional<AstDocument> doc;
    doc.emplace(expected.tokens.shared_store());
    using Input = peg::Context<StreamToken, ParserUser>;
    auto start = Clock::now();
    std::optional<Input> input{std::in_place, expected.tokens.tokens(),
                               ParserUser{&expected.tokens.store(), &*doc}};
#if defined(PEGLIB_CAPTURE_STATS)
    std::optional<peg::detail::CaptureContext<Input>> capture{std::in_place, *input, statistics};
#else
    std::optional<peg::detail::CaptureContext<Input>> capture{std::in_place, *input};
#endif
    const auto result = peg::detail::run_capture<LuaParser, LuaParser::chunk_tag>(*capture);
    phases.parse_capture += elapsed(start);
    require(result.success && input->mark() + 1 == expected.tokens.size(),
            workload.name + ": capture parsing failed");
#if defined(PEGLIB_CAPTURE_STATS)
    if (statistics != nullptr) {
        *statistics = capture->log.statistics(result.capture);
    }
#endif
    start = Clock::now();
    const AstNode ast = peg::detail::fold_rule<LuaParser, LuaParser::chunk_tag>(
        *input, capture->log.view(result.capture));
    phases.ast_fold += elapsed(start);
    require(ast.index() == expected.root, workload.name + ": AST fold changed the root");
    start = Clock::now();
    doc.reset();
    phases.ast_destroy += elapsed(start);
    start = Clock::now();
    capture.reset();
    input.reset();
    phases.parse_capture_destroy += elapsed(start);
}

Phases measure(const Workload& workload, int iterations)
{
    const auto expected = prepare(workload);
    Phases result;
    for (int i = 0; i <= iterations; ++i) {
        Phases current;
        lex_capture(workload, current);
        lex_tree(workload, expected, current);
        parse_capture(workload, expected, current);
        if (i != 0) {
            result.lex_capture += current.lex_capture / iterations;
            result.lex_capture_destroy += current.lex_capture_destroy / iterations;
            result.lex_tree += current.lex_tree / iterations;
            result.lex_fold += current.lex_fold / iterations;
            result.lex_tokens_destroy += current.lex_tokens_destroy / iterations;
            result.lex_tree_destroy += current.lex_tree_destroy / iterations;
            result.parse_capture += current.parse_capture / iterations;
            result.ast_fold += current.ast_fold / iterations;
            result.ast_destroy += current.ast_destroy / iterations;
            result.parse_capture_destroy += current.parse_capture_destroy / iterations;
        }
    }
    return result;
}

Phases& operator+=(Phases& into, const Phases& from)
{
    into.lex_capture += from.lex_capture;
    into.lex_capture_destroy += from.lex_capture_destroy;
    into.lex_tree += from.lex_tree;
    into.lex_fold += from.lex_fold;
    into.lex_tokens_destroy += from.lex_tokens_destroy;
    into.lex_tree_destroy += from.lex_tree_destroy;
    into.parse_capture += from.parse_capture;
    into.ast_fold += from.ast_fold;
    into.ast_destroy += from.ast_destroy;
    into.parse_capture_destroy += from.parse_capture_destroy;
    return into;
}

void print(std::string_view suite, std::string_view workload, std::size_t files,
           std::size_t bytes, int iterations, const Phases& phases)
{
    std::cout << suite << '\t' << workload << '\t' << files << '\t' << bytes << '\t' << iterations
              << std::fixed << std::setprecision(3) << '\t' << phases.lex_capture << '\t'
              << phases.lex_capture_destroy << '\t' << phases.lex_tree << '\t' << phases.lex_fold
              << '\t' << phases.lex_tokens_destroy << '\t' << phases.lex_tree_destroy << '\t'
              << phases.parse_capture << '\t' << phases.ast_fold << '\t' << phases.ast_destroy
              << '\t' << phases.parse_capture_destroy << "\t1\n";
}

#if defined(PEGLIB_CAPTURE_STATS)
void add_stats(peg::detail::CaptureStats& into, const peg::detail::CaptureStats& from)
{
    into.rule_evaluations += from.rule_evaluations;
    into.active_rule_visits += from.active_rule_visits;
    into.max_active_rule_depth =
        std::max(into.max_active_rule_depth, from.max_active_rule_depth);
    into.generic_rule_frames += from.generic_rule_frames;
    into.simple_rule_frames += from.simple_rule_frames;
    into.loop_rule_frames += from.loop_rule_frames;
    into.lr_head_frames += from.lr_head_frames;
    into.alternative_failures += from.alternative_failures;
    into.repetition_failures += from.repetition_failures;
    into.choice_direct += from.choice_direct;
    into.choice_groups += from.choice_groups;
    into.choice_no_match += from.choice_no_match;
    into.choice_generic += from.choice_generic;
    into.choice_skipped += from.choice_skipped;
    into.first_probes += from.first_probes;
    into.first_skipped_rules += from.first_skipped_rules;
    into.rewind_operations += from.rewind_operations;
    into.lr_attempts += from.lr_attempts;
    into.accepted_growth_rounds += from.accepted_growth_rounds;
    into.seed_hits += from.seed_hits;
    into.shared_roots += from.shared_roots;
    into.rewound_records += from.rewound_records;
    into.undo_count += from.undo_count;
    into.undo_reserved_bytes += from.undo_reserved_bytes;
    into.record_count += from.record_count;
    into.reserved_records += from.reserved_records;
    into.reserved_bytes += from.reserved_bytes;
    into.reachable_records += from.reachable_records;
    into.storage_allocations += from.storage_allocations;
    into.storage_allocated_bytes += from.storage_allocated_bytes;
    into.storage_peak_bytes = std::max(into.storage_peak_bytes, from.storage_peak_bytes);
    for (const auto& [name, from_rule] : from.rules) {
        auto& into_rule = into.rules[name];
        into_rule.evaluations += from_rule.evaluations;
        into_rule.failures += from_rule.failures;
        into_rule.choice_direct += from_rule.choice_direct;
        into_rule.choice_groups += from_rule.choice_groups;
        into_rule.choice_no_match += from_rule.choice_no_match;
        into_rule.choice_generic += from_rule.choice_generic;
        into_rule.choice_skipped += from_rule.choice_skipped;
    }
}

peg::detail::CaptureStats parser_stats(const Prepared& expected)
{
    peg::detail::CaptureStats stats;
    Phases ignored;
    Workload valid{"stats", {}, true};
    parse_capture(valid, expected, ignored, &stats);
    return stats;
}

peg::detail::CaptureStats lexer_stats(const Workload& workload)
{
    TextStore store;
    store.source = workload.source;
    using Input = peg::Context<char, TextStore*>;
    peg::detail::CaptureStats stats;
    Input input{store.source, &store};
    peg::detail::CaptureContext<Input> capture{input, &stats};
    input.reset(initial_position(store.source));
    const auto result = peg::detail::run_capture<LuaLexer, LuaLexer::lexer_tag>(capture);
    require(result.success && input.ended(), workload.name + ": capture lexing failed");
    return capture.log.statistics(result.capture);
}

void print_stats(std::string_view suite, std::string_view stage, std::size_t files,
                 const peg::detail::CaptureStats& stats)
{
    std::cout << suite << '\t' << stage << '\t' << files << '\t' << stats.rule_evaluations << '\t'
              << stats.active_rule_visits << '\t' << stats.max_active_rule_depth << '\t'
              << stats.generic_rule_frames << '\t' << stats.simple_rule_frames << '\t'
              << stats.loop_rule_frames << '\t'
              << stats.lr_head_frames << '\t' << stats.alternative_failures << '\t'
              << stats.repetition_failures << '\t' << stats.choice_direct << '\t'
              << stats.choice_groups << '\t' << stats.choice_no_match << '\t'
              << stats.choice_generic << '\t' << stats.choice_skipped << '\t'
              << stats.first_probes << '\t' << stats.first_skipped_rules << '\t'
              << stats.rewind_operations << '\t'
              << stats.lr_attempts << '\t' << stats.accepted_growth_rounds << '\t'
              << stats.seed_hits << '\t' << stats.record_count << '\t' << stats.reachable_records
              << '\t' << stats.rewound_records << '\t' << stats.undo_count << '\t'
              << stats.reserved_bytes << '\t' << stats.storage_allocations << '\t'
              << stats.storage_allocated_bytes << '\t' << stats.storage_peak_bytes << '\t'
              << stats.shared_roots << "\t1\n";
}

void print_rule_stats(std::string_view suite, std::string_view stage,
                      const peg::detail::CaptureStats& stats)
{
    for (const auto& [name, rule] : stats.rules) {
        std::cout << suite << '\t' << stage << '\t' << name << '\t' << rule.evaluations << '\t'
                  << rule.failures << '\t' << rule.choice_direct << '\t' << rule.choice_groups
                  << '\t' << rule.choice_no_match << '\t' << rule.choice_generic << '\t'
                  << rule.choice_skipped << "\t1\n";
    }
}
#endif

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
    std::cout << "usage: yueshi_frontend_phases [--quick] [--iterations N]\n"
                 "       yueshi_frontend_phases [--suite corpus|micro] [--workload NAME]\n"
                 "       yueshi_frontend_phases --sizes\n"
#if defined(PEGLIB_CAPTURE_STATS)
                 "       yueshi_frontend_stats --stats-only [--suite corpus|micro] [--workload NAME]\n"
                 "       yueshi_frontend_stats --rule-stats [--suite corpus|micro] [--workload NAME]\n"
#endif
        ;
}
} // namespace

int main(int argc, char** argv)
try {
    int iterations = 3;
    std::string suite = "corpus";
    std::string selected;
    bool stats_only = false;
    bool rule_stats = false;
    bool sizes = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--quick") {
            iterations = 1;
        } else if (arg == "--iterations" && i + 1 < argc) {
            iterations = positive(argv[++i], "--iterations");
        } else if (arg == "--suite" && i + 1 < argc) {
            suite = argv[++i];
        } else if (arg == "--workload" && i + 1 < argc) {
            selected = argv[++i];
        } else if (arg == "--stats-only") {
            stats_only = true;
        } else if (arg == "--rule-stats") {
            stats_only = true;
            rule_stats = true;
        } else if (arg == "--sizes") {
            sizes = true;
        } else if (arg == "--help") {
            usage();
            return 0;
        } else {
            std::cerr << "unknown or incomplete option: " << arg << '\n';
            usage();
            return 2;
        }
    }
    if (sizes) {
        std::cout << "token_bytes\tast_node_bytes\tbox_bytes\tcapture_record_bytes"
                     "\tstream_token_bytes\tast_text_bytes\n"
                  << sizeof(Token) << '\t' << sizeof(AstNode) << '\t' << sizeof(ys::lua::Box)
                  << '\t' << sizeof(peg::detail::CaptureRecord) << '\t'
                  << sizeof(StreamToken) << '\t' << sizeof(ys::lua::AstText) << '\n';
        return 0;
    }
    require(suite == "corpus" || suite == "micro", "unknown --suite: " + suite);
    auto workloads = suite == "micro" ? peglib_bench::frontend::micro()
                                      : peglib_bench::frontend::corpus(YUESHI_CORPUS_DIR);
    workloads = peglib_bench::frontend::select_workload(std::move(workloads), selected);
    std::erase_if(workloads, [](const Workload& workload) { return !workload.succeeds; });
    require(!workloads.empty(), "no successful workload selected");

    if (stats_only) {
#if defined(PEGLIB_CAPTURE_STATS)
        peg::detail::CaptureStats lex_total;
        peg::detail::CaptureStats parse_total;
        for (const auto& workload : workloads) {
            const auto expected = prepare(workload);
            add_stats(lex_total, lexer_stats(workload));
            add_stats(parse_total, parser_stats(expected));
        }
        if (rule_stats) {
            std::cout << "suite\tstage\trule\tevaluations\tfailures\tchoice_direct"
                         "\tchoice_groups\tchoice_no_match\tchoice_generic\tchoice_skipped\tok\n";
            print_rule_stats(suite, "lex", lex_total);
            print_rule_stats(suite, "parse", parse_total);
        } else {
            std::cout << "suite\tstage\tfiles\trule_evaluations\tactive_rule_visits"
                         "\tmax_active_rule_depth\tgeneric_rule_frames\tsimple_rule_frames"
                         "\tloop_rule_frames"
                         "\tlr_head_frames\talternative_failures\trepetition_failures"
                         "\tchoice_direct\tchoice_groups\tchoice_no_match\tchoice_generic"
                         "\tchoice_skipped\tfirst_probes\tfirst_skipped_rules"
                         "\trewind_operations\tlr_attempts\tgrowth_rounds"
                         "\tseed_hits\trecords\treachable\trewound\tundo\treserved_bytes"
                         "\tstorage_allocations\tstorage_allocated_bytes\tstorage_peak_bytes"
                         "\tshared_roots\tok\n";
            print_stats(suite, "lex", workloads.size(), lex_total);
            print_stats(suite, "parse", workloads.size(), parse_total);
        }
        return 0;
#else
        throw std::runtime_error{"--stats-only requires yueshi_frontend_stats"};
#endif
    }

    std::cout << "suite\tworkload\tfiles\tbytes\titerations\tlex_capture_ms"
                 "\tlex_capture_destroy_ms\tlex_tree_ms\tlex_fold_ms\tlex_tokens_destroy_ms"
                 "\tlex_tree_destroy_ms\tparse_capture_ms\tast_fold_ms\tast_destroy_ms"
                 "\tparse_capture_destroy_ms\tok\n";
    Phases total;
    std::size_t bytes = 0;
    for (const auto& workload : workloads) {
        const auto phases = measure(workload, iterations);
        total += phases;
        bytes += workload.source.size();
        print(suite, workload.name, 1, workload.source.size(), iterations, phases);
    }
    print(suite, suite, workloads.size(), bytes, iterations, total);
    return 0;
} catch (const std::exception& error) {
    std::cerr << "yueshi_frontend_phases: " << error.what() << '\n';
    return 1;
}
