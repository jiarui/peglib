// Real Lua frontend throughput, with output checks outside the timed region.
// Not a CTest: use frontend_paired.sh for alternating before/after runs.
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

namespace
{
using Clock = std::chrono::steady_clock;
using ys::lua::AstNode;
using ys::lua::Token;
using ys::lua::TokenID;

void require(bool condition, std::string_view message)
{
    if (!condition)
        throw std::runtime_error{std::string{message}};
}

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

std::string token_fingerprint(const std::vector<Token>& tokens)
{
    Fingerprint hash;
    for (const auto& token : tokens) {
        hash.number(static_cast<std::uint64_t>(token.id));
        hash.number(token.start);
        hash.number(token.end);
        std::visit(
            [&](const auto& value) {
                using T = std::decay_t<decltype(value)>;
                if constexpr (std::is_same_v<T, long long>) {
                    hash.number(1);
                    hash.number(static_cast<std::uint64_t>(value));
                } else if constexpr (std::is_same_v<T, double>) {
                    static_assert(sizeof(double) == sizeof(std::uint64_t));
                    hash.number(2);
                    hash.number(std::bit_cast<std::uint64_t>(value));
                } else {
                    hash.number(3);
                    hash.text(value);
                }
            },
            token.info);
    }
    return hash.str();
}

std::string ast_fingerprint(const AstNode& ast)
{
    Fingerprint hash;
    hash.text(ys::lua::ASTPrinter::to_sexp(ast));
    return hash.str();
}

struct Workload
{
    std::string name;
    std::string source;
    bool succeeds{true};
};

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

class BenchTokenizer : public ys::lua::Tokenizer
{
public:
    using Tokenizer::Tokenizer;
    [[nodiscard]] Stats stats() const { return {m_context.node_count(), m_context.memo_count()}; }
};

struct LexResult
{
    Observation observation;
    std::vector<Token> tokens;
    std::string fingerprint;
};

LexResult lex_once(const Workload& workload, bool canonicalize)
{
    BenchTokenizer tokenizer{workload.source};
    auto tokens = tokenizer.tokenize();
    const bool valid =
        !tokens.empty() && tokens.back().id == static_cast<Token::TokenIDType>(TokenID::TK_EOS) &&
        std::none_of(tokens.begin(), std::prev(tokens.end()), [](const Token& token) {
            return token.id == -1;
        });
    LexResult result{{valid, tokenizer.stats(), tokens.size()}, std::move(tokens), {}};
    if (canonicalize)
        result.fingerprint = token_fingerprint(result.tokens);
    return result;
}

struct ParseResult
{
    Observation observation;
    std::string fingerprint;
};

ParseResult parse_once(const std::vector<Token>& tokens, bool canonicalize)
{
    peg::Context<Token> context{tokens};
    auto ast = ys::lua::parserconv::LuaParser::parse_ast(context);
    const bool valid = ast && context.mark() + 1 == tokens.size();
    ParseResult result{
        {valid, {context.node_count(), context.memo_count()}, ast ? ast->index() : 0}, {}};
    if (canonicalize && ast)
        result.fingerprint = ast_fingerprint(*ast);
    return result;
}

struct FullResult
{
    Observation observation;
    std::string fingerprint;
    std::size_t errors{0};
};

FullResult full_once(const Workload& workload, bool canonicalize)
{
    auto result = ys::lua::compile_source(workload.source, workload.name);
    const bool valid = workload.succeeds ? result.ast && result.errors.empty()
                                         : !result.ast && !result.errors.empty();
    FullResult out{{valid, {}, result.ast ? result.ast->index() : result.errors.size()},
                   {},
                   result.errors.size()};
    if (canonicalize) {
        Fingerprint hash;
        if (result.ast)
            hash.text(ys::lua::ASTPrinter::to_sexp(*result.ast));
        for (const auto& error : result.errors)
            hash.text(error);
        out.fingerprint = hash.str();
    }
    return out;
}

struct Reference
{
    Stats lex;
    Stats parse;
    std::size_t tokens{0};
    std::size_t auxiliary{0};
    std::string fingerprint;
    std::vector<Token> prepared;
};

Reference prepare(const Workload& workload)
{
    Reference reference;
    if (!workload.succeeds) {
        const auto full = full_once(workload, true);
        require(full.observation.ok,
                workload.name + ": expected a failed compile with a diagnostic");
        reference.auxiliary = full.errors;
        reference.fingerprint = full.fingerprint;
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
              << '\t' << result.fingerprint << "\t1\n";
}

std::vector<Result> run_valid(const Workload& workload, std::string suite, int iterations)
{
    const auto reference = prepare(workload);
    const auto valid_lex = [&](const Observation& observed) {
        return same_stats(observed, reference.lex) && observed.auxiliary == reference.tokens;
    };
    const auto valid_parse = [&](const Observation& observed) {
        return same_stats(observed, reference.parse) && observed.auxiliary == reference.auxiliary;
    };
    const auto valid_full = [&](const Observation& observed) {
        return observed.auxiliary == reference.auxiliary;
    };
    const double lex = measure(
        workload.name + "/lex",
        iterations,
        [&] { return lex_once(workload, false).observation; },
        valid_lex);
    const double parse = measure(
        workload.name + "/parse",
        iterations,
        [&] { return parse_once(reference.prepared, false).observation; },
        valid_parse);
    const double full = measure(
        workload.name + "/full",
        iterations,
        [&] { return full_once(workload, false).observation; },
        valid_full);

    return {{suite,
             "lex",
             workload.name,
             1,
             workload.source.size(),
             iterations,
             lex * 1000.0,
             reference.tokens,
             reference.lex.nodes,
             reference.lex.memo,
             reference.fingerprint},
            {suite,
             "parse",
             workload.name,
             1,
             workload.source.size(),
             iterations,
             parse * 1000.0,
             reference.tokens,
             reference.parse.nodes,
             reference.parse.memo,
             reference.fingerprint},
            {suite,
             "full",
             workload.name,
             1,
             workload.source.size(),
             iterations,
             full * 1000.0,
             reference.tokens,
             std::nullopt,
             std::nullopt,
             reference.fingerprint}};
}

Result run_error(const Workload& workload, std::string suite, int iterations)
{
    const auto reference = prepare(workload);
    const double seconds = measure(
        workload.name + "/full",
        iterations,
        [&] { return full_once(workload, false).observation; },
        [&](const Observation& observed) { return observed.auxiliary == reference.auxiliary; });
    return {std::move(suite),
            "full",
            workload.name,
            1,
            workload.source.size(),
            iterations,
            seconds * 1000.0,
            std::nullopt,
            std::nullopt,
            std::nullopt,
            reference.fingerprint};
}

void run_suite(const std::vector<Workload>& workloads,
               const std::string& suite,
               int iterations,
               bool per_file)
{
    require(!workloads.empty(), "an empty benchmark suite");
    std::map<std::string, Result> totals;
    Fingerprint hash;
    for (const auto& workload : workloads) {
        auto results = workload.succeeds
                           ? run_valid(workload, suite, iterations)
                           : std::vector<Result>{run_error(workload, suite, iterations)};
        hash.text(workload.name);
        hash.text(results.front().fingerprint);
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
    for (const std::string_view stage : {"lex", "parse", "full"}) {
        if (auto it = totals.find(std::string{stage}); it != totals.end()) {
            it->second.fingerprint = hash.str();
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

FullResult recovery_once(std::string_view input, bool canonicalize)
{
    peg::Context<char> context{input};
    const auto* tree = RecoveryBench::parse_tree(context);
    auto diagnostics = context.take_diagnostics();
    FullResult result{
        {tree && context.ended(), {context.node_count(), context.memo_count()}, diagnostics.size()},
        {},
        0};
    if (canonicalize) {
        Fingerprint hash;
        hash.text("peglib-recovery-v1");
        hash.number(context.mark());
        if (tree)
            tree_fingerprint(hash, tree);
        for (const auto& diagnostic : diagnostics) {
            hash.number(diagnostic.position());
            for (const auto& expected : diagnostic.expected()) {
                hash.number(static_cast<unsigned>(expected.kind));
                hash.text(expected.text);
            }
        }
        result.fingerprint = hash.str();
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
           reference.fingerprint});
}

std::string read_file(const std::filesystem::path& path)
{
    std::ifstream input{path, std::ios::binary};
    require(input.good(), "cannot open " + path.string());
    return {std::istreambuf_iterator<char>{input}, {}};
}

std::vector<Workload> corpus(const std::filesystem::path& directory)
{
    std::vector<std::filesystem::path> paths;
    for (const auto& entry : std::filesystem::directory_iterator{directory}) {
        if (entry.path().extension() == ".lua")
            paths.push_back(entry.path());
    }
    std::sort(paths.begin(), paths.end());
    require(!paths.empty(), "no .lua files under " + directory.string());
    std::vector<Workload> result;
    for (const auto& path : paths) {
        result.push_back({path.filename().string(), read_file(path)});
    }
    return result;
}

std::string lexical_input()
{
    std::string source;
    for (int i = 0; i < 128; ++i) {
        const auto id = std::to_string(i);
        source += "local identifier_" + id + " = 0x1.fp3 + 1234567890\n";
        source += "local text_" + id + " = \"abcdefghijklmnopqrstuvwxyz0123456789\\n\\x41\"\n";
        source += "local long_" + id + " = [==[" + std::string(384, 'x') + "]==]\n";
        source += "-- a line comment with spaces, punctuation and 1234567890\n";
        source += "identifier_" + id + " = identifier_" + id + "\n";
    }
    return source;
}

std::string expression_input()
{
    std::string source;
    for (int i = 0; i < 32; ++i) {
        source += "local value_" + std::to_string(i) + " = ";
        for (int j = 0; j < 128; ++j) {
            if (j)
                source += (j % 3 == 0) ? " + " : (j % 3 == 1) ? " * " : " .. ";
            source += "name" + std::to_string(j);
        }
        source += '\n';
    }
    source += "return value0\n";
    return source;
}

std::string statement_input()
{
    std::string source;
    for (int i = 0; i < 512; ++i) {
        const auto id = std::to_string(i);
        source += "object_" + id + ".field[index_" + id + "] = alpha + beta * gamma\n";
        source += "object_" + id + ":method(alpha, {key = 'value'}, 42)\n";
    }
    return source;
}

std::vector<Workload> micro()
{
    std::string syntax_error;
    for (int i = 0; i < 128; ++i) {
        syntax_error += "local value_" + std::to_string(i) + " = " + std::to_string(i) + "\n";
    }
    syntax_error += "local = 1\n";
    return {{"lex-scan", lexical_input()},
            {"expr-dense", expression_input()},
            {"stat-dispatch", statement_input()},
            {"error-syntax", std::move(syntax_error), false},
            {"error-lex", "local before = 1\nlocal text = \"unterminated", false}};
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
           "                            [--per-file] [file.lua ...]\n";
}

} // namespace

int main(int argc, char** argv)
try {
    int iterations = 3;
    std::string suite = "all";
    bool per_file = false;
    std::vector<std::filesystem::path> files;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--quick") {
            iterations = 1;
        } else if (arg == "--iterations" && i + 1 < argc) {
            iterations = positive(argv[++i], "--iterations");
        } else if (arg == "--suite" && i + 1 < argc) {
            suite = argv[++i];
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
    require(suite == "all" || suite == "corpus" || suite == "micro", "unknown --suite: " + suite);

    std::cout << "suite\tstage\tworkload\tfiles\tbytes\titerations\tms\tmib_s\ttokens"
                 "\tnodes\tmemo\tdigest\tok\n";
    if (!files.empty()) {
        std::vector<Workload> custom;
        for (const auto& path : files)
            custom.push_back({path.filename().string(), read_file(path)});
        run_suite(custom, "custom", iterations, per_file);
    } else {
        if (suite == "all" || suite == "corpus") {
            run_suite(corpus(YUESHI_CORPUS_DIR), "corpus", iterations, per_file);
        }
        if (suite == "all" || suite == "micro") {
            run_suite(micro(), "micro", iterations, per_file);
            run_recovery(iterations);
        }
    }
    return 0;
} catch (const std::exception& error) {
    std::cerr << "yueshi_frontend_bench: " << error.what() << '\n';
    return 1;
}
