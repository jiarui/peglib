#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "frontend_workloads.hpp"
#include "lua/lex_grammar.h"
#include "lua/parser_grammar.h"

#if !defined(PEGLIB_CAPTURE_STATS)
// Without the statistics build only the pointer is named.
namespace peg::detail
{
struct CaptureStats;
} // namespace peg::detail
#endif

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

// One workload's phases, in the order they are printed. Recognition with the
// capture executor is timed with and without storage, under each diagnostic
// policy, for both of its logs: `lex_capture` and `parse_capture` are the
// linked graph, `lex_events` and `parse_events` the semantic events it keeps
// for a rule that reaches no left recursion, which the frontend's rules do,
// so those are what LexerMode::capture and ParserMode::capture run. The
// no-record columns are the same control flow keeping nothing, and the
// difference is what writing the output costs. The event columns come after
// the graph's, so the first sixteen keep their meaning. `lex_events_fold` is
// the Token fold from the events, what the lexer's actions cost on their own.
// The last two columns repeat sparse no-record recognition with diag_none,
// making the remaining diagnostic and rule-frame cost comparable with single.
enum Phase
{
    lex_norecord,
    lex_norecord_single,
    lex_capture,
    lex_capture_single,
    lex_capture_destroy,
    lex_tree,
    lex_fold,
    lex_tokens_destroy,
    lex_tree_destroy,
    parse_norecord,
    parse_norecord_single,
    parse_capture,
    parse_capture_single,
    ast_fold,
    ast_destroy,
    parse_capture_destroy,
    lex_events_norecord_single,
    lex_events,
    lex_events_single,
    lex_events_destroy,
    parse_events_norecord_single,
    parse_events,
    parse_events_single,
    ast_event_fold,
    parse_events_destroy,
    lex_events_fold,
    lex_events_norecord_none,
    parse_events_norecord_none,
    phase_count
};

constexpr std::string_view phase_names[phase_count] = {
    "lex_norecord_ms",                 "lex_norecord_single_ms",
    "lex_capture_ms",                  "lex_capture_single_ms",
    "lex_capture_destroy_ms",          "lex_tree_ms",
    "lex_fold_ms",                     "lex_tokens_destroy_ms",
    "lex_tree_destroy_ms",             "parse_norecord_ms",
    "parse_norecord_single_ms",        "parse_capture_ms",
    "parse_capture_single_ms",         "ast_fold_ms",
    "ast_destroy_ms",                  "parse_capture_destroy_ms",
    "lex_events_norecord_single_ms",   "lex_events_ms",
    "lex_events_single_ms",            "lex_events_destroy_ms",
    "parse_events_norecord_single_ms", "parse_events_ms",
    "parse_events_single_ms",            "ast_event_fold_ms",
    "parse_events_destroy_ms",           "lex_events_fold_ms",
    "lex_events_norecord_none_ms",       "parse_events_norecord_none_ms"};
static_assert(std::size(phase_names) == phase_count);

struct Phases
{
    double ms[phase_count]{};

    double& operator[](Phase phase) { return ms[phase]; }
    double operator[](Phase phase) const { return ms[phase]; }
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

// The capture executor over `Input`. The input's type decides whether output
// is kept: CaptureRecognitionContext keeps none. `Sparse` selects the log:
// false the linked graph, true the semantic events.
template<class Input, bool Sparse = false>
using Capture = peg::detail::CaptureContext<
    Input,
    Sparse,
    std::conditional_t<Sparse, peg::detail::CaptureCutFree, peg::detail::CaptureCutTracked>>;
template<class Ctx>
using NoRecords = peg::detail::CaptureRecognitionContext<Ctx>;

template<class Input, bool Sparse>
void emplace_capture(std::optional<Capture<Input, Sparse>>& capture,
                     Input& input,
                     peg::detail::CaptureStats* statistics)
{
#if defined(PEGLIB_CAPTURE_STATS)
    capture.emplace(input, statistics);
#else
    (void)statistics;
    capture.emplace(input);
#endif
}

template<class Input, bool Sparse>
void take_statistics(peg::detail::CaptureStats* statistics,
                     const Capture<Input, Sparse>& capture,
                     std::uint32_t root)
{
#if defined(PEGLIB_CAPTURE_STATS)
    if constexpr (peg::detail::store_captures_v<Input>) {
        if (statistics != nullptr) {
            *statistics = capture.log.statistics(root);
        }
    } else {
        (void)statistics;
        (void)capture;
        (void)root;
    }
#else
    (void)statistics;
    (void)capture;
    (void)root;
#endif
}

// One recognition run: constructing the contexts, resetting to the first line
// after a leading `#`, and the run; then destroying what it kept.
struct Timed
{
    double run{0};
    double destroy{0};
};

template<class Input, bool Sparse = false>
Timed lex_recognition(const Workload& workload,
                      TextStore& store,
                      peg::detail::CaptureStats* statistics)
{
    auto start = Clock::now();
    std::optional<Input> input{std::in_place, store.source, &store};
    std::optional<Capture<Input, Sparse>> capture;
    emplace_capture(capture, *input, statistics);
    input->reset(initial_position(store.source));
    const auto result = peg::detail::run_capture<LuaLexer, LuaLexer::lexer_tag>(*capture);
    const double run = elapsed(start);
    require(result.success && input->ended(), workload.name + ": capture lexing failed");
    take_statistics(statistics, *capture, result.capture);
    start = Clock::now();
    capture.reset();
    input.reset();
    return {run, elapsed(start)};
}

// The Token fold from the events the sparse log kept, under the single
// policy: the lexer's actions on their own, recognition left out.
void lex_events_fold_phase(const Workload& workload, const Prepared& expected, Phases& phases)
{
    using LexSingle = peg::Context<char, TextStore*, peg::diag_single>;
    TextStore store;
    store.source = workload.source;
    std::optional<LexSingle> input{std::in_place, store.source, &store};
    std::optional<Capture<LexSingle, true>> capture;
    emplace_capture(capture, *input, nullptr);
    input->reset(initial_position(store.source));
    const auto result = peg::detail::run_capture<LuaLexer, LuaLexer::lexer_tag>(*capture);
    require(result.success && input->ended(), workload.name + ": capture lexing failed");
    auto start = Clock::now();
    std::optional<std::vector<StreamToken>> tokens{
        std::in_place,
        peg::detail::fold_events<LuaLexer, LuaLexer::lexer_tag>(*input, capture->log, result.capture)};
    phases[Phase::lex_events_fold] += elapsed(start);
    require(tokens->size() == expected.raw_tokens,
            workload.name + ": the event token fold changed the output");
}

void lex_tree_phases(const Workload& workload, const Prepared& expected, Phases& phases)
{
    auto start = Clock::now();
    TextStore store;
    store.source = workload.source;
    std::optional<peg::Context<char, TextStore*>> input{std::in_place, store.source, &store};
    input->reset(initial_position(store.source));
    const auto result = peg::detail::run_rule<LuaLexer, LuaLexer::lexer_tag>(*input);
    phases[Phase::lex_tree] += elapsed(start);
    require(result.success && input->ended(), workload.name + ": tree lexing failed");
    start = Clock::now();
    std::optional<std::vector<StreamToken>> tokens{std::in_place,
        peg::detail::fold_rule<LuaLexer, LuaLexer::lexer_tag>(*input, *result.node)};
    phases[Phase::lex_fold] += elapsed(start);
    require(tokens->size() == expected.raw_tokens, workload.name + ": token fold changed output");
    start = Clock::now();
    tokens.reset();
    phases[Phase::lex_tokens_destroy] += elapsed(start);
    start = Clock::now();
    input.reset();
    phases[Phase::lex_tree_destroy] += elapsed(start);
}

// A recognition run over the prepared Tokens. With Fold set, the AST fold that
// parse_ast_capture performs follows in the same document, as do its
// destruction and the document's; they are added to their phases here: the
// graph's fold and destroy, or the events' with Sparse.
template<bool Fold, class Input, bool Sparse = false>
Timed parse_recognition(const Prepared& expected,
                        Phases& phases,
                        peg::detail::CaptureStats* statistics,
                        std::size_t* ast_nodes)
{
    std::optional<AstDocument> doc;
    doc.emplace(expected.tokens.shared_store());
    auto start = Clock::now();
    std::optional<Input> input{std::in_place, expected.tokens.tokens(),
                               ParserUser{&expected.tokens.store(), &*doc}};
    std::optional<Capture<Input, Sparse>> capture;
    emplace_capture(capture, *input, statistics);
    const auto result = peg::detail::run_capture<LuaParser, LuaParser::chunk_tag>(*capture);
    const double run = elapsed(start);
    require(result.success && input->mark() + 1 == expected.tokens.size(),
            "capture parsing failed");
    take_statistics(statistics, *capture, result.capture);
    if constexpr (Fold) {
        start = Clock::now();
        AstNode ast;
        if constexpr (Sparse) {
            ast = peg::detail::fold_events<LuaParser, LuaParser::chunk_tag>(
                *input, capture->log, result.capture);
            phases[Phase::ast_event_fold] += elapsed(start);
        } else {
            ast = peg::detail::fold_rule<LuaParser, LuaParser::chunk_tag>(
                *input, capture->log.view(result.capture));
            phases[Phase::ast_fold] += elapsed(start);
        }
        require(ast.index() == expected.root, "AST fold changed the root");
        if (ast_nodes != nullptr) {
            *ast_nodes = doc->node_count();
        }
        start = Clock::now();
        doc.reset();
        phases[Phase::ast_destroy] += elapsed(start);
    }
    start = Clock::now();
    capture.reset();
    input.reset();
    return {run, elapsed(start)};
}

Phases measure(const Workload& workload, int iterations)
{
    const auto expected = prepare(workload);
    using LexFull = peg::Context<char, TextStore*>;
    using LexSingle = peg::Context<char, TextStore*, peg::diag_single>;
    using LexNone = peg::Context<char, TextStore*, peg::diag_none>;
    using ParseFull = peg::Context<StreamToken, ParserUser>;
    using ParseSingle = peg::Context<StreamToken, ParserUser, peg::diag_single>;
    using ParseNone = peg::Context<StreamToken, ParserUser, peg::diag_none>;
    Phases result;
    for (int i = 0; i <= iterations; ++i) {
        Phases current;
        TextStore store;
        store.source = workload.source;
        current[Phase::lex_norecord] =
            lex_recognition<NoRecords<LexFull>>(workload, store, nullptr).run;
        current[Phase::lex_norecord_single] =
            lex_recognition<NoRecords<LexSingle>>(workload, store, nullptr).run;
        const auto lex_kept = lex_recognition<LexFull>(workload, store, nullptr);
        current[Phase::lex_capture] = lex_kept.run;
        current[Phase::lex_capture_destroy] = lex_kept.destroy;
        current[Phase::lex_capture_single] =
            lex_recognition<LexSingle>(workload, store, nullptr).run;
        lex_tree_phases(workload, expected, current);
        current[Phase::parse_norecord] =
            parse_recognition<false, NoRecords<ParseFull>>(expected, current, nullptr, nullptr)
                .run;
        current[Phase::parse_norecord_single] =
            parse_recognition<false, NoRecords<ParseSingle>>(expected, current, nullptr, nullptr)
                .run;
        // The destroy column is the storing run's: the records are what it
        // has to free.
        const auto parse_kept =
            parse_recognition<true, ParseFull>(expected, current, nullptr, nullptr);
        current[Phase::parse_capture] = parse_kept.run;
        current[Phase::parse_capture_destroy] = parse_kept.destroy;
        current[Phase::parse_capture_single] =
            parse_recognition<false, ParseSingle>(expected, current, nullptr, nullptr).run;
        // The same for the events parse_ast_capture records.
        current[Phase::lex_events_norecord_single] =
            lex_recognition<NoRecords<LexSingle>, true>(workload, store, nullptr).run;
        const auto lex_events = lex_recognition<LexFull, true>(workload, store, nullptr);
        current[Phase::lex_events] = lex_events.run;
        current[Phase::lex_events_destroy] = lex_events.destroy;
        current[Phase::lex_events_single] =
            lex_recognition<LexSingle, true>(workload, store, nullptr).run;
        current[Phase::parse_events_norecord_single] =
            parse_recognition<false, NoRecords<ParseSingle>, true>(
                expected, current, nullptr, nullptr)
                .run;
        const auto parse_events =
            parse_recognition<true, ParseFull, true>(expected, current, nullptr, nullptr);
        current[Phase::parse_events] = parse_events.run;
        current[Phase::parse_events_destroy] = parse_events.destroy;
        current[Phase::parse_events_single] =
            parse_recognition<false, ParseSingle, true>(expected, current, nullptr, nullptr)
                .run;
        current[Phase::lex_events_norecord_none] =
            lex_recognition<NoRecords<LexNone>, true>(workload, store, nullptr).run;
        current[Phase::parse_events_norecord_none] =
            parse_recognition<false, NoRecords<ParseNone>, true>(
                expected, current, nullptr, nullptr)
                .run;
        lex_events_fold_phase(workload, expected, current);
        if (i != 0) {
            for (int phase = 0; phase < phase_count; ++phase) {
                result.ms[phase] += current.ms[phase] / iterations;
            }
        }
    }
    return result;
}

void print(std::string_view suite, std::string_view workload, std::size_t files,
           std::size_t bytes, int iterations, const Phases& phases)
{
    std::cout << suite << '\t' << workload << '\t' << files << '\t' << bytes << '\t' << iterations
              << std::fixed << std::setprecision(3);
    for (const double ms : phases.ms) {
        std::cout << '\t' << ms;
    }
    std::cout << "\t1\n";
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
    into.record_count += from.record_count;
    into.reserved_records += from.reserved_records;
    into.reserved_bytes += from.reserved_bytes;
    into.reachable_records += from.reachable_records;
    into.records_rule += from.records_rule;
    into.records_leaf += from.records_leaf;
    into.records_choice += from.records_choice;
    into.records_container += from.records_container;
    into.records_diagnostic_only += from.records_diagnostic_only;
    into.records_shared += from.records_shared;
    into.events_written += from.events_written;
    into.events_rewound += from.events_rewound;
    into.events += from.events;
    into.events_rule += from.events_rule;
    into.events_leaf += from.events_leaf;
    into.events_choice += from.events_choice;
    into.events_repetition += from.events_repetition;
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

// One pass over a workload with the statistics kept: the parse also folds its
// AST, so that the node count is the output the records stand for. Both logs
// are run: the linked graph's records and the sparse events'.
struct StageStats
{
    peg::detail::CaptureStats capture;
    peg::detail::CaptureStats events;
    std::size_t tokens{0};
    std::size_t ast_nodes{0};
};

StageStats parser_stats(const Prepared& expected)
{
    StageStats result;
    Phases ignored;
    parse_recognition<true, peg::Context<StreamToken, ParserUser>>(
        expected, ignored, &result.capture, &result.ast_nodes);
    parse_recognition<true, peg::Context<StreamToken, ParserUser>, true>(
        expected, ignored, &result.events, nullptr);
    result.tokens = expected.raw_tokens;
    return result;
}

StageStats lexer_stats(const Workload& workload)
{
    TextStore store;
    store.source = workload.source;
    StageStats result;
    lex_recognition<peg::Context<char, TextStore*>>(workload, store, &result.capture);
    lex_recognition<peg::Context<char, TextStore*>, true>(workload, store, &result.events);
    return result;
}

void print_stats(std::string_view suite, std::string_view stage, std::size_t files,
                 const StageStats& stats)
{
    const auto& s = stats.capture;
    std::cout << suite << '\t' << stage << '\t' << files << '\t' << stats.tokens << '\t'
              << stats.ast_nodes << '\t' << s.rule_evaluations << '\t'
              << s.active_rule_visits << '\t' << s.max_active_rule_depth << '\t'
              << s.generic_rule_frames << '\t' << s.simple_rule_frames << '\t'
              << s.loop_rule_frames << '\t'
              << s.lr_head_frames << '\t' << s.alternative_failures << '\t'
              << s.repetition_failures << '\t' << s.choice_direct << '\t'
              << s.choice_groups << '\t' << s.choice_no_match << '\t'
              << s.choice_generic << '\t' << s.choice_skipped << '\t'
              << s.first_probes << '\t' << s.first_skipped_rules << '\t'
              << s.rewind_operations << '\t'
              << s.lr_attempts << '\t' << s.accepted_growth_rounds << '\t'
              << s.seed_hits << '\t' << s.record_count << '\t' << s.reachable_records
              << '\t' << s.records_rule << '\t' << s.records_leaf << '\t'
              << s.records_choice << '\t' << s.records_container << '\t'
              << s.records_diagnostic_only << '\t' << s.records_shared << '\t'
              << s.rewound_records << '\t' << s.undo_count << '\t'
              << s.reserved_bytes << '\t' << s.storage_allocations << '\t'
              << s.storage_allocated_bytes << '\t' << s.storage_peak_bytes << '\t'
              << s.shared_roots;
    const auto& e = stats.events;
    std::cout << '\t' << e.events_written << '\t' << e.events_rewound << '\t' << e.events
              << '\t' << e.events_rule << '\t' << e.events_leaf << '\t' << e.events_choice
              << '\t' << e.events_repetition << '\t' << e.storage_allocations << '\t'
              << e.storage_allocated_bytes << '\t' << e.storage_peak_bytes << "\t1\n";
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
                     "\tstream_token_bytes\tast_text_bytes\tsparse_event_bytes\n"
                  << sizeof(Token) << '\t' << sizeof(AstNode) << '\t' << sizeof(ys::lua::Box)
                  << '\t' << sizeof(peg::detail::CaptureRecord) << '\t'
                  << sizeof(StreamToken) << '\t' << sizeof(ys::lua::AstText) << '\t'
                  << sizeof(peg::detail::SemanticEvent) << '\n';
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
        StageStats lex_total;
        StageStats parse_total;
        for (const auto& workload : workloads) {
            const auto expected = prepare(workload);
            auto lex = lexer_stats(workload);
            auto parse = parser_stats(expected);
            lex_total.tokens += expected.raw_tokens;
            parse_total.tokens += expected.raw_tokens;
            parse_total.ast_nodes += parse.ast_nodes;
            add_stats(lex_total.capture, lex.capture);
            add_stats(parse_total.capture, parse.capture);
            add_stats(lex_total.events, lex.events);
            add_stats(parse_total.events, parse.events);
        }
        if (rule_stats) {
            std::cout << "suite\tstage\trule\tevaluations\tfailures\tchoice_direct"
                         "\tchoice_groups\tchoice_no_match\tchoice_generic\tchoice_skipped\tok\n";
            print_rule_stats(suite, "lex", lex_total.capture);
            print_rule_stats(suite, "parse-ast", parse_total.capture);
        } else {
            std::cout << "suite\tstage\tfiles\ttokens\tast_nodes\trule_evaluations"
                         "\tactive_rule_visits"
                         "\tmax_active_rule_depth\tgeneric_rule_frames\tsimple_rule_frames"
                         "\tloop_rule_frames"
                         "\tlr_head_frames\talternative_failures\trepetition_failures"
                         "\tchoice_direct\tchoice_groups\tchoice_no_match\tchoice_generic"
                         "\tchoice_skipped\tfirst_probes\tfirst_skipped_rules"
                         "\trewind_operations\tlr_attempts\tgrowth_rounds"
                         "\tseed_hits\trecords\treachable\trecords_rule\trecords_leaf"
                         "\trecords_choice\trecords_container\trecords_diagnostic_only"
                         "\trecords_shared\trewound\tundo\treserved_bytes"
                         "\tstorage_allocations\tstorage_allocated_bytes\tstorage_peak_bytes"
                         "\tshared_roots\tevents_written\tevents_rewound\tevents"
                         "\tevents_rule\tevents_leaf\tevents_choice\tevents_repetition"
                         "\tevents_storage_allocations\tevents_storage_allocated_bytes"
                         "\tevents_storage_peak_bytes\tok\n";
            print_stats(suite, "lex", workloads.size(), lex_total);
            print_stats(suite, "parse-ast", workloads.size(), parse_total);
        }
        return 0;
#else
        throw std::runtime_error{"--stats-only requires yueshi_frontend_stats"};
#endif
    }

    std::cout << "suite\tworkload\tfiles\tbytes\titerations";
    for (const auto name : phase_names) {
        std::cout << '\t' << name;
    }
    std::cout << "\tok\n";
    Phases total;
    std::size_t bytes = 0;
    for (const auto& workload : workloads) {
        const auto phases = measure(workload, iterations);
        for (int phase = 0; phase < phase_count; ++phase) {
            total.ms[phase] += phases.ms[phase];
        }
        bytes += workload.source.size();
        print(suite, workload.name, 1, workload.source.size(), iterations, phases);
    }
    print(suite, suite, workloads.size(), bytes, iterations, total);
    return 0;
} catch (const std::exception& error) {
    std::cerr << "yueshi_frontend_phases: " << error.what() << '\n';
    return 1;
}
