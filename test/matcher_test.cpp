// matcher(fn): the match-time primitive on RecognitionTable.
//
// `fn` reads the Context and returns the span it consumed, or nullopt to
// reject; the level of a Lua long bracket or the length of a balanced run
// are decided at match time. The matcher yields a peg::Span value to typed
// Reducers, which decide what to build from it.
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
    if (fail_allocations) {
        throw std::bad_alloc{};
    }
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

struct Runs
{
    int runs = 0;
    peg::Span inner{};
    char tail = '\0';
};

struct CallCountUser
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

struct EmptyActions
{};

} // namespace

struct PEG_GRAMMAR(MSeq)
{
    RULE(rule) { return matcher(Balanced<'x'>{}) >> tok('a'); };
    PEG_START(rule);
};

struct MSeqActions
{
    Runs* runs;

    struct R
    {
        using result_type = int;
        Runs* runs;
        int operator()(peg::Span, peg::Span inner, char tail) const
        {
            runs->runs += 1;
            runs->inner = inner;
            runs->tail = tail;
            return 0;
        }
    };

    R reducer(MSeq::rule_tag) { return {runs}; }
};

TEST_CASE("matcher: composes in a sequence and yields its span")
{
    const std::string in{"xxaxxa"};
    Runs runs{};
    peg::Context ctx{in};
    MSeqActions actions{&runs};
    auto v = MSeq::parse(ctx, actions);
    REQUIRE(v.has_value());
    CHECK(ctx.mark() == 6);
    CHECK(ctx.ended());
    CHECK(runs.runs == 1);
    CHECK(runs.inner.start == 0);
    CHECK(runs.inner.end == 5);
    CHECK(runs.tail == 'a');
}

struct PEG_GRAMMAR(MSpan)
{
    RULE(bal) { return matcher(Balanced<'x'>{}); };
    PEG_START(bal);
};

TEST_CASE("matcher: a rule that is a matcher yields the matched span")
{
    const std::string in{"xxx body xxx"};
    peg::Context ctx{in};
    EmptyActions ea;
    auto sp = MSpan::parse(ctx, ea);
    static_assert(std::is_same_v<decltype(sp), std::optional<peg::Span>>);
    REQUIRE(sp.has_value());
    CHECK(sp->start == 0);
    CHECK(sp->end == in.size());
    CHECK(ctx.slice(*sp) == in);
    ctx.reset(2);
    auto mid = MSpan::parse(ctx, ea);
    REQUIRE(mid.has_value());
    CHECK(ctx.slice(*mid) == "x body x");
    CHECK(mid->start == 2);
    CHECK(mid->end == 10);
}

struct PEG_GRAMMAR(MBack)
{
    RULE(bal) { return matcher(Balanced<'x'>{}); };
    RULE(rule) { return (bal >> ch('!')) | tok_lit("a"); };
    PEG_START(rule);
};

struct MBackActions
{
    Runs* runs;

    struct R
    {
        using result_type = peg::Span;
        Runs* runs;
        peg::Span operator()(peg::Span, peg::Span matched) const
        {
            ++runs->runs;
            return matched;
        }
    };

    R reducer(MBack::bal_tag) { return {runs}; }
};

TEST_CASE("matcher: a backtracked match runs no Reducer")
{
    {
        const std::string in{"xxaxx"};
        peg::Context ctx{in};
        Runs runs{};
        MBackActions actions{&runs};
        CHECK_FALSE(MBack::parse(ctx, actions).has_value());
        CHECK(runs.runs == 0);
    }
    {
        const std::string in{"xxaxx!"};
        peg::Context ctx{in};
        Runs runs{};
        MBackActions actions{&runs};
        auto sp = MBack::parse(ctx, actions);
        REQUIRE(sp.has_value());
        CHECK(sp->end == 5);
        CHECK(runs.runs == 1);
        CHECK(ctx.ended());
    }
    {
        const std::string in{"a"};
        peg::Context ctx{in};
        Runs runs{};
        MBackActions actions{&runs};
        auto sp = MBack::parse(ctx, actions);
        REQUIRE(sp.has_value());
        CHECK(sp->start == 0);
        CHECK(sp->end == 1);
        CHECK(runs.runs == 0); // the second branch won, bal's Reducer never called
    }
}

struct PEG_GRAMMAR(MReject)
{
    RULE(r) { return matcher(OnlyY{}); };
    PEG_START(r);
};

TEST_CASE("matcher: nullopt rejects, and consumes nothing")
{
    EmptyActions ea;
    {
        const std::string in{"n"};
        peg::Context ctx{in};
        CHECK_FALSE(MReject::parse(ctx, ea).has_value());
        CHECK(ctx.mark() == 0);
        CHECK(ctx.take_error().has_value());
    }
    {
        const std::string in{"yz"};
        peg::Context ctx{in};
        auto sp = MReject::parse(ctx, ea);
        REQUIRE(sp.has_value());
        CHECK(sp->start == 0);
        CHECK(sp->end == 1);
        CHECK(ctx.mark() == 1);
    }
}

struct PEG_GRAMMAR(MOnePass)
{
    RULE(r) { return matcher(CountReject{}); };
    PEG_START(r);
};

struct PEG_GRAMMAR(MThrow)
{
    RULE(r) { return matcher(ThrowWithAllocationFailure{}); };
    PEG_START(r);
};

TEST_CASE("matcher: a failed parse does not run a diagnostic second pass")
{
    const std::string in{"n"};
    peg::Context<char, CallCountUser> ctx{in, CallCountUser{}};
    CHECK_FALSE(MOnePass::recognize(ctx));
    CHECK(ctx.user().calls == 1);
}

TEST_CASE("matcher: exception unwinding performs no diagnostic allocation")
{
    const std::string in{"n"};
    bool caught = false;
    fail_allocations = false;
    try {
        peg::Context ctx{in};
        (void)MThrow::recognize(ctx);
    } catch (const std::runtime_error& e) {
        fail_allocations = false;
        caught = std::string_view{e.what()} == "matcher boom";
    } catch (...) {
        fail_allocations = false;
    }
    CHECK(caught);
}

static std::string body_text(const peg::Context<char>& ctx, peg::Span bracket)
{
    std::size_t level = 0;
    while (ctx.at(bracket.start + 1 + level) == '=') {
        ++level;
    }
    return ctx.slice(peg::Span{bracket.start + 2 + level, bracket.end - 2 - level});
}

struct PEG_GRAMMAR(MBracket)
{
    RULE(str) { return matcher(LongBracket{}); };
    PEG_START(str);
};

struct MBracketActions
{
    const peg::Context<char>* ctx;

    struct BodyR
    {
        using result_type = std::string;
        const peg::Context<char>* ctx;
        std::string operator()(peg::Span, peg::Span bracket) const
        {
            return body_text(*ctx, bracket);
        }
    };

    BodyR reducer(MBracket::str_tag) { return {ctx}; }
};

TEST_CASE("matcher: a Lua long bracket, its level decided at match time")
{
    for (auto [in, want] : {std::pair{"[==[ body ]==] tail", " body "},
                            std::pair{"[[nested]]", "nested"},
                            std::pair{"[=[x]=]x", "x"},
                            std::pair{"[[]]", ""}}) {
        const std::string input{in};
        peg::Context ctx{input};
        MBracketActions actions{&ctx};
        auto s = MBracket::parse(ctx, actions);
        REQUIRE(s.has_value());
        CHECK(*s == want);
    }
    for (std::string_view in : {"[==[ x ]=]", "[==[ x ", "=] x ]=]", "x ]=]"}) {
        const std::string input{in};
        peg::Context ctx{input};
        MBracketActions actions{&ctx};
        CHECK_FALSE(MBracket::parse(ctx, actions).has_value());
        CHECK(ctx.mark() == 0);
    }
}
