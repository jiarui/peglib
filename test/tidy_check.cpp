// Dedicated translation unit for clang-tidy analysis (see root CMakeLists.txt
// PEGLIB_ENABLE_CLANG_TIDY). Not in ctest; EXCLUDE_FROM_ALL target built via
// --target peglib_tidy_check. Instantiates the
// RecognitionTable public surface: Context, grammar macros, six entry points,
// ParseResult, typed and fixed SemanticActions, chain hooks, diagnostics,
// SourceMap/Diagnostic::format, to_dot and FileSource/from_file.

#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <peglib.h>
#include <peglib/file.h>

namespace
{

constexpr auto take_two = [](auto& ctx, peg::Span at) -> std::optional<peg::Span> {
    if (ctx.input_size() - at.start >= 2) {
        return peg::Span{at.start, at.start + 2};
    }
    return std::nullopt;
};

struct PEG_GRAMMAR(TidyCharG)
{
    RULE(n) { return +tok(digit); };
    RULE(pair) { return n >> ch(',') >> n; };
    RULE(list) { return pair >> *(ch(';') >> pair) | eps; };
    RULE(lr_num) { return +tok(digit); };
    RULE(lr) { return (lr >> ch('-') >> lr_num) | lr_num; };
    RULE(word) { return alpha >> *alnum; };
    static constexpr auto take_two_m = matcher(take_two);
    RULE(item) { return commit(ch('.') >> take_two_m >> cut >> ch('!')) | matcher(take_two); };
    PEG_LABEL(word, "identifier");
    PEG_START(list);
};

struct PEG_GRAMMAR(TidyItemG)
{
    static constexpr auto dot_m = matcher(take_two);
    RULE(item)
    {
        return attempt(commit(ch('.') >> dot_m)) | ch('!') | any | rng('a', 'z') | set("xy");
    };
    RULE(whole) { return item >> eof; };
    PEG_START(whole);
};

struct TidyTypedActions
{
    const peg::Context<char>* input;

    struct NumR
    {
        using result_type = long long;
        long long operator()(peg::Span, const std::vector<char>& digits) const
        {
            long long n = 0;
            for (const char c : digits) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct PairR
    {
        using result_type = long long;
        long long operator()(peg::Span, long long a, long long b) const { return a * 10 + b; }
    };
    struct ListR
    {
        using result_type = long long;
        long long operator()(peg::Span) const { return 0; }
        long long operator()(peg::Span, long long first, const std::vector<long long>& rest) const
        {
            long long total = first;
            for (const long long v : rest) {
                total += v;
            }
            return total;
        }
    };
    struct LRNumR
    {
        using result_type = long long;
        long long operator()(peg::Span, const std::vector<char>& digits) const
        {
            long long n = 0;
            for (const char c : digits) {
                n = n * 10 + (c - '0');
            }
            return n;
        }
    };
    struct LRR
    {
        using result_type = long long;
        long long operator()(peg::Span, long long a, long long b) const { return a - b; }
        long long operator()(peg::Span, long long a) const { return a; }
    };

    NumR reducer(TidyCharG::n_tag) { return {}; }
    PairR reducer(TidyCharG::pair_tag) { return {}; }
    ListR reducer(TidyCharG::list_tag) { return {}; }
    LRNumR reducer(TidyCharG::lr_num_tag) { return {}; }
    LRR reducer(TidyCharG::lr_tag) { return {}; }
};

struct TidyFixedActions
{
    using value_type = long long;

    template<class Tag>
    void enter(peg::ActionContext&, peg::EntryView)
    {}

    template<class E>
    long long leaf(peg::ActionContext&, peg::Span sp) const
    {
        return static_cast<long long>(sp.end - sp.start);
    }

    long long make_list(peg::ActionContext&, peg::ArgRange<long long> items) const
    {
        long long total = 0;
        for (const long long v : items) {
            total += v;
        }
        return total;
    }

    long long make_optional(peg::ActionContext&, long long v, bool present) const
    {
        return present ? v : 0;
    }

    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> args) const
    {
        long long total = 0;
        for (const long long v : args) {
            total += v;
        }
        return total;
    }

    template<class Tag>
    long long reduce_custom(peg::ActionContext&, peg::EntryCursor& cur, peg::EntryView view) const
        requires std::is_same_v<Tag, TidyCharG::pair_tag>
    {
        while (!cur.at_end()) {
            cur.next();
        }
        return static_cast<long long>(view.span().end - view.span().start);
    }

    template<class LevelTag>
    void chain_begin(peg::ActionContext&)
    {}

    template<class LevelTag>
    long long chain_pre_rhs(peg::ActionContext&, long long acc, const long long&) const
    {
        return acc;
    }

    template<class LevelTag>
    long long
    chain_step(peg::ActionContext&, std::size_t, long long acc, long long, long long rhs) const
    {
        return acc + rhs;
    }

    template<class LevelTag>
    long long chain_finish(peg::ActionContext&, long long acc) const
    {
        return acc;
    }
};

struct TidyTok
{
    int id = 0;
    int value = 0;
};

struct PEG_GRAMMAR(TidyTokenChainG)
{
    static constexpr auto op(int id) { return peg::tok(peg::tok_is<TidyTok, int>{id, "op"}); }
    static constexpr auto op_group() { return op('+') | op('-'); }
    RULE(num, long long) { return peg::tok(peg::tok_is<TidyTok, int>{1, "number"}); };
    RULE(add, long long) { return num >> *((op_group()) >> num); };
    RULE(start) { return add >> eof; };
    PEG_START(start);
};

struct TidyChainFixed
{
    using value_type = long long;

    long long leaf(peg::ActionContext&, peg::Span sp) const
    {
        return static_cast<long long>(sp.end - sp.start);
    }

    template<class Tag>
    long long reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<long long> args) const
    {
        if constexpr (std::is_same_v<Tag, TidyTokenChainG::num_tag>) {
            return args.empty() ? 0 : args[0];
        } else {
            long long total = 0;
            for (const long long v : args) {
                total += v;
            }
            return total;
        }
    }

    template<class LevelTag>
    void chain_begin(peg::ActionContext&)
    {}

    template<class LevelTag>
    long long chain_pre_rhs(peg::ActionContext&, long long acc, const long long&) const
    {
        return acc;
    }

    template<class LevelTag>
    long long
    chain_step(peg::ActionContext&, std::size_t, long long acc, long long, long long rhs) const
    {
        return acc + rhs;
    }

    template<class LevelTag>
    long long chain_finish(peg::ActionContext&, long long acc) const
    {
        return acc;
    }
};

struct TidyTokenTyped
{
    struct NumR
    {
        using result_type = long long;
        long long operator()(peg::Span, TidyTok t) const { return static_cast<long long>(t.value); }
    };
    struct AddR
    {
        using result_type = long long;
        long long operator()(peg::Span,
                             long long first,
                             const std::vector<std::tuple<TidyTok, long long>>& rest) const
        {
            long long acc = first;
            for (const auto& item : rest) {
                acc += std::get<1>(item);
            }
            return acc;
        }
    };
    NumR reducer(TidyTokenChainG::num_tag) { return {}; }
    AddR reducer(TidyTokenChainG::add_tag) { return {}; }
};

std::size_t probe_char_entries()
{
    std::string input = "1,2;3,4";
    peg::Context ctx{input};
    std::size_t score = TidyCharG::recognize(ctx) ? 1u : 0u;
    ctx.reset(0);
    score += TidyCharG::recognize(TidyCharG::list, ctx) ? 2u : 0u;
    ctx.reset(0);
    auto p1 = TidyCharG::parse(ctx);
    if (p1) {
        TidyFixedActions fixed;
        score += static_cast<std::size_t>(p1.reduce(fixed));
    }
    ctx.reset(0);
    TidyTypedActions typed{&ctx};
    const auto v = TidyCharG::parse(ctx, typed);
    if (v.has_value()) {
        score += static_cast<std::size_t>(*v);
    }
    ctx.reset(0);
    const auto vlr = TidyCharG::parse(TidyCharG::lr, ctx, typed);
    if (vlr.has_value()) {
        score += static_cast<std::size_t>(*vlr);
    }
    ctx.reset(0);
    auto p2 = TidyCharG::parse(TidyCharG::pair, ctx);
    TidyFixedActions fixed2;
    score += static_cast<std::size_t>(p2.reduce(fixed2));
    score += ctx.has_error() ? 1u : 0u;
    score += ctx.expected().size();
    score += ctx.furthest_failure_pos();
    if (const auto err = ctx.take_error()) {
        const peg::SourceMap map{std::string_view{input}};
        score += err->format(map, "tidy").size();
    }
    ctx.begin_parse();
    score += TidyCharG::to_dot().size() % 7u;
    score += TidyCharG::to_dot(TidyCharG::list).size() % 5u;
    return score;
}

std::size_t probe_items()
{
    std::string input = "..!";
    peg::Context ctx{input};
    TidyFixedActions fixed;
    const auto a = TidyItemG::parse(ctx, fixed);
    TidyFixedActions fixed2;
    const auto b = TidyItemG::parse(TidyItemG::item, ctx, fixed2);
    return (a ? 1u : 0u) + (b ? 2u : 0u);
}

std::size_t probe_tokens()
{
    std::vector<TidyTok> tokens{{1, 4}, {2, 0}, {1, 6}, {9, 0}};
    peg::Context ctx{tokens};
    TidyChainFixed fixed;
    const auto v = TidyTokenChainG::parse(ctx, fixed);
    TidyTokenTyped typed;
    ctx.reset(0);
    const auto t = TidyTokenChainG::parse(ctx, typed);
    ctx.reset(0);
    const std::size_t ok = TidyTokenChainG::recognize(TidyTokenChainG::start, ctx) ? 1u : 0u;
    const std::size_t fv = v.has_value() ? static_cast<std::size_t>(*v) : 0u;
    const std::size_t tv = t.has_value() ? static_cast<std::size_t>(*t) : 0u;
    return fv + tv + ok;
}

void instantiate_file_api(const std::string& path)
{
    auto ctx = peg::from_file<char, 64>(path);
    const std::size_t pos = ctx.mark();
    ctx.reset(pos);
    peg::FileSource<char, 64> fs{path};
    const peg::SourceMap map{fs};
    (void)map;
}

} // namespace

int main(int argc, char** argv)
{
    try {
        const std::size_t score = probe_char_entries() + probe_items() + probe_tokens();
        if (argc > 1) {
            instantiate_file_api(std::string{argv[1]});
        }
        return score == static_cast<std::size_t>(-1) ? 1 : 0;
    } catch (...) {
        return 2;
    }
}
