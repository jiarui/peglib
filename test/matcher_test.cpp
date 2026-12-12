// matcher(fn): the match-time primitive, ported from v1's matcher_test.cpp.
//
// `fn` reads the Context and returns the span it consumed, or nullopt to
// reject; the level of a Lua long bracket or the length of a balanced run
// are decided at match time, which no static expression can express. In v2
// the matcher yields that span (a value), where v1 left observing it to
// on_match.
#include "doctest.h"

#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "support.hpp"

namespace
{
bool fail_allocations = false;
}

// Forward every replaced form to the library's aligned functions: malloc/free
// would mismatch libstdc++'s nothrow allocation path under ASan and GCC's
// optimized new/delete checks. Include the sized and nothrow forms as well.
constexpr std::align_val_t test_align{__STDCPP_DEFAULT_NEW_ALIGNMENT__};

void* operator new(std::size_t size)
{
    if (fail_allocations) {
        throw std::bad_alloc{};
    }
    return ::operator new(size, test_align);
}
void* operator new[](std::size_t size)
{
    return ::operator new(size, test_align);
}
void operator delete(void* p) noexcept
{
    ::operator delete(p, test_align);
}
void operator delete[](void* p) noexcept
{
    ::operator delete(p, test_align);
}
void operator delete(void* p, std::size_t) noexcept
{
    ::operator delete(p, test_align);
}
void operator delete[](void* p, std::size_t) noexcept
{
    ::operator delete(p, test_align);
}
void* operator new(std::size_t size, const std::nothrow_t&) noexcept
{
    try {
        return ::operator new(size, test_align);
    } catch (...) {
        return nullptr;
    }
}
void* operator new[](std::size_t size, const std::nothrow_t&) noexcept
{
    try {
        return ::operator new(size, test_align);
    } catch (...) {
        return nullptr;
    }
}

namespace
{

// A run of N identical opening characters, any body, then the same N again:
// "<n><body<n>".
template<char D>
struct Balanced
{
    template<class Ctx>
    constexpr auto operator()(Ctx& c, peg::Span sp) const -> std::optional<peg::Span>
    {
        std::size_t open_end = sp.start;
        while (open_end < c.input_size() && c.at(open_end) == D) {
            ++open_end;
        }
        const std::size_t level = open_end - sp.start;
        if (level == 0) {
            return std::nullopt;
        }
        for (std::size_t scan = open_end; scan + level <= c.input_size(); ++scan) {
            bool close = true;
            for (std::size_t i = 0; i < level; ++i) {
                close = close && c.at(scan + i) == D;
            }
            if (close) {
                return peg::Span{sp.start, scan + level};
            }
        }
        return std::nullopt;
    }
};

// Accepts exactly one 'y'.
struct OnlyY
{
    template<class Ctx>
    constexpr auto operator()(Ctx& c, peg::Span sp) const -> std::optional<peg::Span>
    {
        if (sp.start < c.input_size() && c.at(sp.start) == 'y') {
            return peg::Span{sp.start, sp.start + 1};
        }
        return std::nullopt;
    }
};

// A Lua long bracket: "[", any number of "=", "[", a body, "]" with as many
// "=", "]". The level is known only once the input is read.
struct LongBracket
{
    template<class Ctx>
    constexpr auto operator()(Ctx& c, peg::Span sp) const -> std::optional<peg::Span>
    {
        if (sp.start + 2 > c.input_size() || c.at(sp.start) != '[') {
            return std::nullopt;
        }
        std::size_t pos = sp.start + 1;
        while (pos < c.input_size() && c.at(pos) == '=') {
            ++pos;
        }
        const std::size_t level = pos - sp.start - 1;
        if (pos >= c.input_size() || c.at(pos) != '[') {
            return std::nullopt;
        }
        ++pos;
        while (pos + level + 2 <= c.input_size()) {
            if (c.at(pos) == ']' && c.at(pos + level + 1) == ']') {
                bool equals = true;
                for (std::size_t i = 0; i < level; ++i) {
                    equals = equals && c.at(pos + 1 + i) == '=';
                }
                if (equals) {
                    return peg::Span{sp.start, pos + level + 2};
                }
            }
            ++pos;
        }
        return std::nullopt;
    }
};

struct Calls
{
    int calls = 0;
};

struct CountReject
{
    template<class Ctx>
    std::optional<peg::Span> operator()(Ctx& ctx, peg::Span) const
    {
        ++ctx.user().calls;
        return std::nullopt;
    }
};

struct ThrowWithAllocationFailure
{
    struct Activate
    {
        ~Activate() { fail_allocations = true; }
    };

    template<class Ctx>
    std::optional<peg::Span> operator()(Ctx&, peg::Span) const
    {
        Activate activate;
        static volatile const bool always = true;
        if (always) {
            throw std::runtime_error("matcher boom");
        }
        return std::nullopt;
    }
};

struct Runs
{
    int runs = 0;
    peg::Span inner{};
    char tail = '\0';
};

// The body of a long bracket, from the bracket's own span.
std::string body(const peg::Context<char>& ctx, peg::Span bracket)
{
    std::size_t level = 0;
    while (ctx.at(bracket.start + 1 + level) == '=') {
        ++level;
    }
    return ctx.slice(peg::Span{bracket.start + 2 + level, bracket.end - 2 - level});
}

} // namespace

struct PEG_GRAMMAR(MSeq, int)
{
    RULE(rule) { return matcher(Balanced<'x'>{}) >> tok('a'); };
    ACT(rule) = [](auto& c, peg::Span, peg::Span inner, char tail) -> int {
        c.user().runs += 1;
        c.user().inner = inner;
        c.user().tail = tail;
        return 0;
    };
    PEG_START(rule);
};

TEST_CASE("matcher: composes in a sequence and yields its span")
{
    // "xxaxxa": a level-2 pair "xxaxx", then 'a'.
    const std::string in{"xxaxxa"};
    peg::Context<char, Runs> ctx{in, Runs{}};
    auto v = MSeq::parse_ast(ctx);
    REQUIRE(v.has_value());
    CHECK(ctx.mark() == 6);
    CHECK(ctx.ended());
    CHECK(ctx.user().runs == 1);
    CHECK(ctx.user().inner.start == 0);
    CHECK(ctx.user().inner.end == 5);
    CHECK(ctx.user().tail == 'a');
}

struct PEG_GRAMMAR(MSpan, peg::Span)
{
    RULE(bal) { return matcher(Balanced<'x'>{}); }; // transparent: the span
    PEG_START(bal);
};

TEST_CASE("matcher: a rule that is a matcher yields the matched span")
{
    const std::string in{"xxx body xxx"};
    peg::Context ctx{in};
    auto sp = MSpan::parse_ast(ctx);
    static_assert(std::is_same_v<decltype(sp), std::optional<peg::Span>>);
    REQUIRE(sp.has_value());
    CHECK(sp->start == 0);
    CHECK(sp->end == in.size());
    CHECK(ctx.slice(*sp) == in);
    // A level-1 pair in the middle: from the first 'x' to the next one.
    ctx.reset(2);
    auto mid = MSpan::parse_ast(ctx);
    REQUIRE(mid.has_value());
    CHECK(ctx.slice(*mid) == "x body x");
    CHECK(mid->start == 2);
    CHECK(mid->end == 10);
}

struct PEG_GRAMMAR(MBack, peg::Span)
{
    RULE(bal) { return matcher(Balanced<'x'>{}); };
    ACT(bal) = [](auto& c, peg::Span, peg::Span matched) -> peg::Span {
        ++c.user().runs;
        return matched;
    };
    RULE(rule) { return (bal >> '!') | tok_lit("a"); };
    PEG_START(rule);
};

TEST_CASE("matcher: a backtracked match runs no action")
{
    // "xxaxx": bal matches the whole input, then '!' is missing, the branch
    // is backtracked - and "a" is not there either.
    {
        const std::string in{"xxaxx"};
        peg::Context<char, Runs> ctx{in, Runs{}};
        CHECK_FALSE(MBack::parse_ast(ctx).has_value());
        CHECK(ctx.user().runs == 0);
    }
    // And once it stays in the final tree, it runs exactly once.
    {
        const std::string in{"xxaxx!"};
        peg::Context<char, Runs> ctx{in, Runs{}};
        auto sp = MBack::parse_ast(ctx);
        REQUIRE(sp.has_value());
        CHECK(sp->end == 5);
        CHECK(ctx.user().runs == 1);
        CHECK(ctx.ended());
    }
    {
        const std::string in{"a"};
        peg::Context<char, Runs> ctx{in, Runs{}};
        auto sp = MBack::parse_ast(ctx);
        REQUIRE(sp.has_value());
        CHECK(sp->start == 0);
        CHECK(sp->end == 1);
        CHECK(ctx.user().runs == 0); // the second branch won
    }
}

struct PEG_GRAMMAR(MReject, peg::Span)
{
    RULE(r) { return matcher(OnlyY{}); };
    PEG_START(r);
};

TEST_CASE("matcher: nullopt rejects, and consumes nothing")
{
    {
        const std::string in{"n"};
        peg::Context ctx{in};
        CHECK_FALSE(MReject::parse_ast(ctx).has_value());
        CHECK(ctx.mark() == 0);
        CHECK(ctx.take_error().has_value());
    }
    {
        const std::string in{"yz"};
        peg::Context ctx{in};
        auto sp = MReject::parse_ast(ctx);
        REQUIRE(sp.has_value());
        CHECK(sp->start == 0);
        CHECK(sp->end == 1);
        CHECK(ctx.mark() == 1);
    }
}

struct PEG_GRAMMAR(MOnePass, peg::Span)
{
    RULE(r) { return matcher(CountReject{}); };
    PEG_START(r);
};

struct PEG_GRAMMAR(MThrow, peg::Span)
{
    RULE(r) { return matcher(ThrowWithAllocationFailure{}); };
    PEG_START(r);
};

TEST_CASE("matcher: a failed parse does not run a diagnostic second pass")
{
    const std::string in{"n"};
    peg::Context<char, Calls> ctx{in, Calls{}};
    CHECK_FALSE(MOnePass::parse(ctx));
    CHECK(ctx.user().calls == 1);
}

TEST_CASE("matcher: exception unwinding performs no diagnostic allocation")
{
    const std::string in{"n"};
    bool caught = false;
    fail_allocations = false;
    try {
        peg::Context ctx{in};
        (void)MThrow::parse(ctx);
    } catch (const std::runtime_error& e) {
        fail_allocations = false;
        caught = std::string_view{e.what()} == "matcher boom";
    } catch (...) {
        fail_allocations = false;
    }
    CHECK(caught);
}

struct PEG_GRAMMAR(MBracket, std::string)
{
    RULE(str) { return matcher(LongBracket{}); };
    ACT(str) = [](auto& c, peg::Span, peg::Span bracket) -> std::string {
        return body(c, bracket);
    };
    PEG_START(str);
};

TEST_CASE("matcher: a Lua long bracket, its level decided at match time")
{
    for (auto [in, want] : {std::pair{"[==[ body ]==] tail", " body "},
                            std::pair{"[[nested]]", "nested"},
                            std::pair{"[=[x]=]x", "x"},
                            std::pair{"[[]]", ""}}) {
        const std::string input{in};
        peg::Context ctx{input};
        auto s = MBracket::parse_ast(ctx);
        REQUIRE(s.has_value());
        CHECK(*s == want);
    }
    // A short close does not close a long open; an unterminated one rejects.
    for (std::string_view in : {"[==[ x ]=]", "[==[ x ", "=] x ]=]", "x ]=]"}) {
        const std::string input{in};
        peg::Context ctx{input};
        CHECK_FALSE(MBracket::parse_ast(ctx).has_value());
        CHECK(ctx.mark() == 0);
    }
}
