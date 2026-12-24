// Lua 5.4.8's source-to-Proto front end: load and destroy, never execute.
// The semantic fingerprint is a binary chunk and the diagnostic one a syntax
// error's message, not a yueshi AST.
#include "frontend_workloads.hpp"

#include <lua.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#if defined(YUESHI_OFFICIAL_MEMORY_DRIVER)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#endif

namespace
{
using Clock = std::chrono::steady_clock;
using namespace peglib_bench::frontend;

static_assert(LUA_VERSION_NUM == 504 && LUA_VERSION_RELEASE_NUM == 50408,
              "the reference frontend must be Lua 5.4.8");

class Fingerprint
{
public:
    void bytes(const void* data, std::size_t size)
    {
        const auto* current = static_cast<const unsigned char*>(data);
        for (std::size_t i = 0; i < size; ++i) {
            m_hash ^= current[i];
            m_hash *= 1099511628211ULL;
        }
    }

    void text(std::string_view value) { bytes(value.data(), value.size()); }

    [[nodiscard]] std::string str() const
    {
        static constexpr char digits[] = "0123456789abcdef";
        std::string result(18, '0');
        result[1] = 'x';
        auto value = m_hash;
        for (std::size_t i = result.size(); i-- > 2;) {
            result[i] = digits[value & 0xf];
            value >>= 4;
        }
        return result;
    }

private:
    std::uint64_t m_hash{14695981039346656037ULL};
};

struct AllocationTracker
{
    std::size_t allocated{0};
    std::size_t allocations{0};
    std::size_t live{0};
    std::size_t live_peak{0};
    bool enabled{false};
};

void* tracked_allocate(void* user, void* pointer, std::size_t old_size, std::size_t new_size)
{
    auto& tracker = *static_cast<AllocationTracker*>(user);
    if (new_size == 0) {
        if (tracker.enabled && pointer != nullptr) {
            tracker.live -= old_size;
        }
        std::free(pointer);
        return nullptr;
    }
    void* result = std::realloc(pointer, new_size);
    if (result != nullptr && tracker.enabled) {
        tracker.allocated += new_size;
        ++tracker.allocations;
        if (pointer != nullptr) {
            tracker.live -= old_size;
        }
        tracker.live += new_size;
        tracker.live_peak = std::max(tracker.live_peak, tracker.live);
    }
    return result;
}

lua_State* make_state(AllocationTracker* tracker)
{
#if defined(YUESHI_OFFICIAL_ALLOCATION_TRACKING)
    if (tracker != nullptr) {
        return lua_newstate(tracked_allocate, tracker);
    }
    return luaL_newstate();
#else
    (void)tracker;
    return luaL_newstate();
#endif
}

struct Observation
{
    bool ok{false};
    std::size_t auxiliary{0};
    std::size_t retained{0};
};

// A chunk's dump is the semantic fingerprint and a syntax error's message the
// diagnostic one; a chunk that loads has no diagnostic, which is "-".
struct LoadResult
{
    Observation observation;
    std::string fingerprint;
    std::string diagnostic{"-"};
};

int dump_chunk(lua_State*, const void* data, std::size_t size, void* user)
{
    static_cast<Fingerprint*>(user)->bytes(data, size);
    return 0;
}

LoadResult load_once(const Workload& workload,
                     bool canonicalize,
                     AllocationTracker* tracker = nullptr)
{
    lua_State* state = make_state(tracker);
    require(state != nullptr, workload.name + ": cannot create the Lua state");
    std::string_view source{workload.source};
    if (!source.empty() && source.front() == '#') {
        const auto newline = source.find('\n');
        source = newline == std::string_view::npos ? std::string_view{"\n"}
                                                   : std::string_view{source}.substr(newline);
    }
    const auto status = luaL_loadbuffer(
        state, source.data(), source.size(), workload.name.c_str());
    const bool success = status == LUA_OK && lua_type(state, -1) == LUA_TFUNCTION;
    const char* message = status == LUA_OK ? nullptr : lua_tostring(state, -1);
    require(!workload.succeeds || success,
            workload.name + ": " + (message != nullptr ? message : "load returned no function"));
    require(workload.succeeds || !success, workload.name + ": expected a syntax error");
    const bool valid = workload.succeeds ? success : status == LUA_ERRSYNTAX && message != nullptr;
    Fingerprint hash;
    Fingerprint diagnostic;
    if (canonicalize) {
        hash.text("lua-5.4.8-source-to-proto-v1");
        if (success) {
            require(lua_dump(state, dump_chunk, &hash, 0) == 0,
                    workload.name + ": cannot dump the compiled chunk");
        } else if (message != nullptr) {
            diagnostic.text(message);
        }
    }
    LoadResult result{{valid, success ? 1 : static_cast<std::size_t>(status), 0}, {}, "-"};
    if (canonicalize) {
        result.fingerprint = hash.str();
        if (!workload.succeeds)
            result.diagnostic = diagnostic.str();
    }
    if (tracker != nullptr) {
        result.observation.retained = tracker->live;
    }
    lua_close(state);
    return result;
}

template<typename Run, typename Validate>
double measure(std::string_view name, int iterations, Run&& run, Validate&& validate)
{
    const auto check = [&](const Observation& observed) {
        require(observed.ok && validate(observed), std::string{name} + ": output check failed");
    };
    check(run());
    const auto begin = Clock::now();
    for (int i = 0; i < iterations; ++i) {
        check(run());
    }
    const double seconds = std::chrono::duration<double>(Clock::now() - begin).count();
    return seconds / static_cast<double>(iterations);
}

struct Result
{
    std::string suite;
    std::string workload;
    std::size_t files{1};
    std::size_t bytes{0};
    int iterations{1};
    double milliseconds{0};
    std::string fingerprint;
    std::string diagnostic{"-"};
};

void print(const Result& result)
{
    const double mib =
        static_cast<double>(result.bytes) / (1024.0 * 1024.0 * result.milliseconds / 1000.0);
    std::cout << result.suite << "\tofficial-full\t" << result.workload << '\t' << result.files << '\t'
              << result.bytes << '\t' << result.iterations << '\t' << std::fixed
              << std::setprecision(3) << result.milliseconds << '\t' << mib
              << "\t-\t-\t-\t" << result.fingerprint << '\t' << result.diagnostic
              << "\tofficial/lua-5.4.8\t1\n";
}

Result run_workload(const Workload& workload, const std::string& suite, int iterations)
{
    const auto reference = load_once(workload, true);
    require(reference.observation.ok, workload.name + ": reference load failed");
    const double seconds = measure(
        workload.name + "/official-full",
        iterations,
        [&] { return load_once(workload, false).observation; },
        [&](const Observation& observed) {
            return observed.auxiliary == reference.observation.auxiliary;
        });
    return {suite,
            workload.name,
            1,
            workload.source.size(),
            iterations,
            seconds * 1000.0,
            reference.fingerprint,
            reference.diagnostic};
}

void run_suite(const std::vector<Workload>& workloads,
               const std::string& suite,
               int iterations,
               bool per_file)
{
    require(!workloads.empty(), "an empty benchmark suite");
    Result total{suite, suite, 0, 0, iterations, 0, {}, "-"};
    Fingerprint hash;
    Fingerprint diagnostic;
    bool any_diagnostic = false;
    for (const auto& workload : workloads) {
        auto result = run_workload(workload, suite, iterations);
        hash.text(workload.name);
        hash.text(result.fingerprint);
        diagnostic.text(workload.name);
        diagnostic.text(result.diagnostic);
        // A suite's diagnostic fingerprint is "-" while no workload of it has one.
        any_diagnostic = any_diagnostic || result.diagnostic != "-";
        ++total.files;
        total.bytes += result.bytes;
        total.milliseconds += result.milliseconds;
        if (per_file) {
            result.workload = suite + "/" + result.workload;
            print(result);
        }
    }
    total.fingerprint = hash.str();
    total.diagnostic = any_diagnostic ? diagnostic.str() : "-";
    print(total);
}

std::vector<Workload> workloads(const std::string& suite)
{
    require(suite == "corpus" || suite == "micro" || suite == "all",
            "unknown --suite: " + suite);
    auto result = suite == "micro" ? micro() : corpus(YUESHI_CORPUS_DIR);
    if (suite == "all") {
        auto directed = micro();
        result.insert(result.end(),
                      std::make_move_iterator(directed.begin()),
                      std::make_move_iterator(directed.end()));
    }
    return result;
}

int positive(std::string_view text, std::string_view option)
{
    int value = 0;
    const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
    require(parsed.ec == std::errc{} && parsed.ptr == text.data() + text.size() && value > 0,
            std::string{option} + " needs a positive integer");
    return value;
}

#if defined(YUESHI_OFFICIAL_MEMORY_DRIVER)
struct ProcessMemory
{
    std::size_t peak_working_set;
    std::size_t peak_private;
};

ProcessMemory process_memory()
{
    PROCESS_MEMORY_COUNTERS_EX counters{};
    counters.cb = sizeof(counters);
    require(GetProcessMemoryInfo(GetCurrentProcess(),
                                 reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters),
                                 sizeof(counters)) != 0,
            "GetProcessMemoryInfo failed");
    return {counters.PeakWorkingSetSize, counters.PeakPagefileUsage};
}

struct MemoryRow
{
    std::string suite;
    std::string workload;
    std::size_t files{0};
    std::size_t bytes{0};
    std::size_t allocated{0};
    std::size_t allocations{0};
    std::size_t live_peak{0};
    std::size_t retained{0};
    ProcessMemory process{};
};

MemoryRow run_memory(const std::string& suite, const std::string& selected)
{
    MemoryRow row{suite, selected.empty() ? suite : selected};
    for (const auto& workload : workloads(suite)) {
        if (!selected.empty() && workload.name != selected) {
            continue;
        }
        require(load_once(workload, false).observation.ok,
                workload.name + ": output check failed during warmup");
        AllocationTracker tracker;
        tracker.enabled = true;
        const auto measured = load_once(workload, false, &tracker);
        require(measured.observation.ok, workload.name + ": output check failed");
        require(tracker.live == 0, workload.name + ": Lua allocations escaped lua_close");
        ++row.files;
        row.bytes += workload.source.size();
        row.allocated += tracker.allocated;
        row.allocations += tracker.allocations;
        row.live_peak = std::max(row.live_peak, tracker.live_peak);
        row.retained += measured.observation.retained;
    }
    require(!selected.empty() ? row.files == 1 : row.files != 0,
            "no applicable workload named " + selected);
    row.process = process_memory();
    return row;
}

void print(const MemoryRow& row)
{
#if defined(YUESHI_OFFICIAL_ALLOCATION_TRACKING)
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
    const auto count = [](const std::optional<std::size_t>& value) {
        return value ? std::to_string(*value) : "-";
    };
    std::cout << row.suite << "\tofficial-full\t" << row.workload << '\t' << row.files << '\t' << row.bytes
              << '\t' << count(allocated) << '\t' << count(allocations) << '\t' << count(live_peak)
              << '\t' << count(retained) << '\t' << row.process.peak_working_set << '\t'
              << row.process.peak_private << "\t1\n";
}

void list_memory(const std::string& suite)
{
    const auto items = workloads(suite);
    std::cout << "suite\tstage\tworkload\tfiles\tbytes\n";
    std::size_t bytes = 0;
    for (const auto& workload : items) {
        bytes += workload.source.size();
        std::cout << suite << "\tofficial-full\t" << workload.name << "\t1\t" << workload.source.size()
                  << '\n';
    }
    std::cout << suite << "\tofficial-full\t" << suite << '\t' << items.size() << '\t' << bytes << '\n';
}

int memory_main(int argc, char** argv)
{
    std::string suite = "all";
    std::string stage;
    std::string workload;
    bool list = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--list") {
            list = true;
        } else if (arg == "--suite" && i + 1 < argc) {
            suite = argv[++i];
        } else if (arg == "--stage" && i + 1 < argc) {
            stage = argv[++i];
        } else if (arg == "--workload" && i + 1 < argc) {
            workload = argv[++i];
        } else {
            std::cerr << "unknown or incomplete option: " << arg << '\n';
            return 2;
        }
    }
    if (list) {
        require(stage.empty() && workload.empty(), "--list cannot be combined with a measurement");
        list_memory(suite);
    } else {
        require(stage == "full" || stage == "official-full",
                "official Lua memory measurement requires --stage official-full");
        std::cout << "suite\tstage\tworkload\tfiles\tbytes\tallocated_bytes\tallocations"
                     "\tlive_peak_bytes\tretained_bytes\tpeak_working_set_bytes"
                     "\tpeak_private_bytes\tok\n";
        print(run_memory(suite, workload));
    }
    return 0;
}
#endif

std::vector<Workload> official_micro(std::string_view selected = {})
{
    auto items = micro();
    items.erase(std::remove_if(items.begin(),
                               items.end(),
                               [](const Workload& item) { return item.name == "lex-scan"; }),
                items.end());
    return select_workload(std::move(items), selected);
}

void usage()
{
    std::cout << "usage: yueshi_official_bench [--quick] [--iterations N]\n"
                 "                             [--suite corpus|micro|all] [--per-file]\n"
                 "                             [--workload NAME]\n"
                 "  --quick: smoke mode (1 warmup + 1 timed iteration, overrides --iterations);\n"
                 "           by default runs corpus and micro (all except lex-scan) including errors.\n";
}

} // namespace

int main(int argc, char** argv)
try {
#if defined(YUESHI_OFFICIAL_MEMORY_DRIVER)
    return memory_main(argc, argv);
#else
    int iterations = 3;
    std::string suite = "corpus";
    std::string selected_workload;
    bool per_file = false;
    bool quick = false;
    bool suite_given = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg{argv[i]};
        if (arg == "--quick") {
            quick = true;
        } else if (arg == "--iterations" && i + 1 < argc) {
            iterations = positive(argv[++i], "--iterations");
        } else if (arg == "--suite" && i + 1 < argc) {
            suite = argv[++i];
            suite_given = true;
        } else if (arg == "--workload" && i + 1 < argc) {
            selected_workload = argv[++i];
        } else if (arg == "--per-file") {
            per_file = true;
        } else if (arg == "--help") {
            usage();
            return 0;
        } else {
            std::cerr << "unknown or incomplete option: " << arg << '\n';
            usage();
            return 2;
        }
    }
    if (quick) {
        iterations = 1;
        if (!suite_given) {
            suite = "all";
        }
    }
    require(suite == "corpus" || suite == "micro" || (suite == "all" && quick),
            "unknown --suite: " + suite);
    require(suite == "corpus" || suite == "all" || !selected_workload.empty(),
            "official --suite micro needs --workload; lex-scan exceeds Lua's local-variable limit");
    require(selected_workload != "lex-scan",
            "official Lua rejects lex-scan: 384 locals exceed its limit of 200");
    std::cout << "suite\tstage\tworkload\tfiles\tbytes\titerations\tms\tmib_s\ttokens"
                 "\tnodes\tmemo\tsemantic_digest\tdiagnostic_digest\tmode\tok\n";
    if (suite == "corpus" || suite == "all") {
        run_suite(select_workload(corpus(YUESHI_CORPUS_DIR), selected_workload),
                  "corpus", iterations, per_file);
    }
    if (suite == "all") {
        run_suite(official_micro(), "micro", iterations, per_file);
    } else if (suite == "micro") {
        run_suite(select_workload(micro(), selected_workload), "micro", iterations, per_file);
    }
    return 0;
#endif
} catch (const std::exception& error) {
    std::cerr << "yueshi_official_bench: " << error.what() << '\n';
    return 1;
}
