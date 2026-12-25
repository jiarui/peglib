// Context public API after R3: position tracking, input access, user data,
// move semantics, diagnostic state, and release_before on paged FileSource.
#include "doctest.h"

#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "support.hpp"
#include <peglib/file.h>

namespace
{
struct PEG_GRAMMAR(InlineCutCtx)
{
    RULE(g) { return commit(ch('a') >> cut >> ch('b')); };
    PEG_START(g);
};

struct PEG_GRAMMAR(DiagCtxG)
{
    RULE(pair) { return ch('x') >> ch('y') >> eof; };
    PEG_START(pair);
};

struct PEG_GRAMMAR(FileCutG)
{
    RULE(g) { return commit(+alpha >> cut >> lit("==")); };
    PEG_START(g);
};
} // namespace

TEST_CASE("context-basic-position")
{
    std::string input = "hello";
    peg::Context ctx{input};

    static_assert(std::is_same_v<decltype(ctx)::value_type, char>);
    CHECK_FALSE(ctx.ended());
    CHECK(ctx.current() == 'h');

    ctx.next();
    CHECK(ctx.current() == 'e');

    for (int i = 0; i < 10; ++i) {
        ctx.next();
    }
    CHECK(ctx.ended());
}

TEST_CASE("context-state-save-restore")
{
    std::string input = "abcdef";
    peg::Context ctx{input};

    ctx.next();
    ctx.next();
    CHECK(ctx.current() == 'c');

    const auto saved = ctx.mark();
    ctx.next();
    ctx.next();
    CHECK(ctx.current() == 'e');

    ctx.reset(saved);
    CHECK(ctx.current() == 'c');
}

TEST_CASE("context-reset-rewinds-after-parse-with-cut")
{
    // After a commit/cut parse on contiguous input, reset(0) still rewinds freely.
    std::string input = "ab";
    peg::Context ctx{input};
    CHECK(InlineCutCtx::recognize(ctx));
    CHECK(ctx.ended());
    ctx.reset(0);
    CHECK(ctx.current() == 'a');
    CHECK(InlineCutCtx::recognize(ctx));
    CHECK(ctx.ended());
}

TEST_CASE("context-input-slice-and-at-read-by-offset")
{
    std::string input = "xyz";
    peg::Context ctx{input};

    CHECK(ctx.input_size() == 3);
    CHECK(ctx.contiguous_data() != nullptr);
    CHECK(ctx.at(0) == 'x');
    CHECK(ctx.at(2) == 'z');
    CHECK(ctx.input().slice(0, 3) == "xyz");
    CHECK(ctx.input().slice(1, 2) == "yz");
    CHECK(ctx.slice(1, 2) == "yz");
    CHECK(ctx.slice(peg::Span{1, 3}) == "yz");
}

TEST_CASE("context-accepts-any-contiguous-character-range")
{
    const std::string owner = "ab";
    const std::string_view view = owner;
    const std::vector<char> vec{'a', 'b'};
    const std::u32string wide = U"ab";

    peg::Context c1{view};
    peg::Context c2{vec};
    peg::Context c3{wide};
    static_assert(std::is_same_v<decltype(c3)::value_type, char32_t>);
    CHECK(c1.at(1) == 'b');
    CHECK(c2.at(1) == 'b');
    CHECK(c3.at(1) == U'b');
    CHECK(c3.slice(0, 2) == U"ab");
}

TEST_CASE("context-user-data-reaches-actions-and-moves-with-the-context")
{
    struct State
    {
        int hits = 0;
    };
    std::string input = "ab";
    State state;
    peg::Context ctx{input, state};
    static_assert(std::is_same_v<decltype(ctx)::user_type, State>);

    ctx.user().hits += 1;
    CHECK(state.hits == 0);
    CHECK(ctx.user().hits == 1);

    peg::Context moved{std::move(ctx)};
    CHECK(moved.user().hits == 1);
    CHECK(moved.current() == 'a');
}

TEST_CASE("context-without-user-data")
{
    std::string input = "a";
    const peg::Context ctx{input};
    static_assert(std::is_same_v<decltype(ctx)::user_type, void>);
    CHECK(ctx.mark() == 0);
}

namespace
{

struct PEG_GRAMMAR(MvPairs)
{
    RULE(word) { return +alpha; };
    RULE(pairs) { return *(word >> ch(',')) >> word; };
    PEG_START(pairs);
};

} // namespace

TEST_CASE("context-move-preserves-usability-and-parse-state")
{
    const std::string input = "ab,cd,ef";
    {
        peg::Context from{input};
        REQUIRE(MvPairs::recognize(from));
        CHECK(from.ended());
        peg::Context into{std::move(from)};
        CHECK(into.ended());
        into.reset(0);
        REQUIRE(MvPairs::recognize(into));
        CHECK(into.ended());
    }
    {
        peg::Context into{input};
        REQUIRE(MvPairs::recognize(into));
        {
            peg::Context from{input};
            REQUIRE(MvPairs::recognize(from));
            into = std::move(from);
        }
        CHECK(into.ended());
        into.reset(0);
        REQUIRE(MvPairs::recognize(into));
        CHECK(into.ended());
    }
}

TEST_CASE("context-diagnostic-policies-and-begin-parse")
{
    std::string input = "xz";
    peg::Context<char, void, peg::diag_full> fctx{input};
    CHECK_FALSE(DiagCtxG::recognize(fctx));
    CHECK(fctx.has_error());
    CHECK(fctx.furthest_failure_pos() == 1);
    CHECK_FALSE(fctx.expected().empty());
    auto fe = fctx.take_error();
    REQUIRE(fe.has_value());
    CHECK_FALSE(fctx.has_error());

    peg::Context<char, void, peg::diag_single> sctx{input};
    CHECK_FALSE(DiagCtxG::recognize(sctx));
    CHECK(sctx.has_error());
    CHECK(sctx.furthest_failure_pos() == 1);
    CHECK(sctx.expected().size() == 1);
    sctx.begin_parse();
    CHECK_FALSE(sctx.has_error());
    CHECK(sctx.expected().empty());
    CHECK(sctx.furthest_failure_pos() == 0);

    peg::Context<char, void, peg::diag_none> nctx{input};
    static_assert(!decltype(nctx)::diagnostics_enabled);
    static_assert(!decltype(nctx)::full_diagnostics);
    CHECK_FALSE(DiagCtxG::recognize(nctx));
    CHECK_FALSE(nctx.has_error());
    CHECK(!nctx.take_error().has_value());
}

TEST_CASE("context-rec-release-before-on-filesource-rereads-from-disk")
{
    const std::string license_path = std::string(PEGLIB_PROJECT_ROOT) + "/LICENSE";
    auto ctx = peg::from_file<char, 64>(license_path);
    CHECK(ctx.contiguous_data() == nullptr);

    const auto start = ctx.mark();
    const char start_char = ctx.current();
    for (int i = 0; i < 100; ++i) {
        ctx.next();
    }
    REQUIRE_FALSE(ctx.ended());

    // Direct release_before + recognizer cut both leave earlier offsets readable via disk re-read.
    ctx.rec_release_before(100);
    ctx.reset(start);
    CHECK(ctx.current() == start_char);
}

TEST_CASE("context-release-before-invoked-by-grammar-cut-on-filesource")
{
    const peglib_test::TmpFile tmp{"ctx_cut_page.txt", std::string(200, 'a') + "=="};
    auto ctx = peg::from_file<char, 16>(tmp.path);
    CHECK(FileCutG::recognize(ctx));
    CHECK(ctx.ended());
    ctx.reset(0);
    CHECK(ctx.at(0) == 'a');
    CHECK(ctx.slice(0, 4) == "aaaa");
}

TEST_CASE("context-from-file-with-user-data")
{
    struct where
    {
        std::size_t n = 0;
    };
    const std::string license_path = std::string(PEGLIB_PROJECT_ROOT) + "/LICENSE";
    auto ctx = peg::from_file<char, 64>(license_path, where{});
    static_assert(std::is_same_v<decltype(ctx)::user_type, where>);
    ctx.user().n = ctx.input_size();
    CHECK(ctx.user().n > 0);
    CHECK_FALSE(ctx.ended());
}

TEST_CASE("context-from-file-takes-the-user-data-as-the-constructor-does")
{
    struct where
    {
        std::size_t n = 0;
    };
    const std::string license_path = std::string(PEGLIB_PROJECT_ROOT) + "/LICENSE";
    std::string input{"x"};
    where data{};
    data.n = 7;
    const where const_data{};

    peg::Context in_memory{input, data};
    auto from_lvalue = peg::from_file<char, 64>(license_path, data);
    auto from_const = peg::from_file<char, 64>(license_path, const_data);
    auto from_literal = peg::from_file<char, 64>(license_path, "in a file");

    static_assert(std::is_same_v<decltype(from_lvalue)::user_type, decltype(in_memory)::user_type>);
    static_assert(std::is_same_v<decltype(from_const)::user_type, decltype(in_memory)::user_type>);
    static_assert(std::is_same_v<decltype(from_literal)::user_type, const char*>);

    CHECK(in_memory.user().n == 7);
    CHECK(from_lvalue.user().n == 7);
    from_lvalue.user().n = 1;
    CHECK(data.n == 7);
    CHECK(from_const.user().n == 0);
    CHECK(std::string_view{from_literal.user()} == "in a file");
    CHECK_FALSE(from_lvalue.ended());
}
