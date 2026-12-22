// Context (v2 kernel): position tracking, input access, user data, cut stack
// lifecycle, cut-driven input release. Ported from the v1 context_test.cpp.
#include "doctest.h"

#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "support.hpp"
#include "peglib/file.h"

// ---------------------------------------------------------------------------
// Position
// ---------------------------------------------------------------------------

TEST_CASE("context-basic-position")
{
    std::string input = "hello";
    peg::Context ctx{input};

    static_assert(std::is_same_v<decltype(ctx)::value_type, char>);
    CHECK_FALSE(ctx.ended());
    CHECK(ctx.current() == 'h');

    ctx.next();
    CHECK(ctx.current() == 'e');

    for (int i = 0; i < 10; ++i)
        ctx.next();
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

TEST_CASE("context-reset-allows-rewind-past-last-cut")
{
    // reset()'s lower bound is intentionally NOT enforced: after a cut, memo /
    // buffer data for earlier positions has been released, but it is still
    // valid to rewind there and re-parse from scratch.
    std::string input = "abcdef";
    peg::Context ctx{input};

    ctx.next();
    ctx.next();
    ctx.next();
    CHECK(ctx.current() == 'd');
    ctx.init_cut(peg::Context<char>::Scope::commit);
    ctx.cut(true); // commits; the input before this position is released
    ctx.remove_cut();

    ctx.reset(0);
    CHECK(ctx.current() == 'a');
    ctx.next();
    CHECK(ctx.current() == 'b');
}

// ---------------------------------------------------------------------------
// Input access
// ---------------------------------------------------------------------------

TEST_CASE("context-input-slice-and-at-read-by-offset")
{
    std::string input = "xyz";
    peg::Context ctx{input};

    CHECK(ctx.input_size() == 3);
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
    CHECK(state.hits == 0); // the Context holds its own copy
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

struct PEG_GRAMMAR(MvPairs, void)
{
    RULE(word) { return +alpha; };
    RULE(pairs) { return *(word >> ',') >> word; };
    PEG_START(pairs);
};

} // namespace

TEST_CASE("context-literal-rule-entities-have-stable-namespace-storage")
{
    using Ctx = peg::Context<char>;
    static_assert(peg::detail::constexpr_rule_body_v<MvPairs, MvPairs::pairs_tag, true>);
    const auto& entity = peg::detail::rule_entity<MvPairs, MvPairs::pairs_tag, Ctx>();
    CHECK(&entity == &peg::detail::rule_entity_storage<MvPairs, MvPairs::pairs_tag, Ctx, true>);
    CHECK(&entity == &peg::detail::rule_entity<MvPairs, MvPairs::pairs_tag, Ctx>());
    CHECK(entity.name() == MvPairs::pairs_tag::name);
}

TEST_CASE("context-move-hands-a-parsed-memo-over-whichever-goes-first")
{
    const std::string input = "ab,cd,ef";
    const auto entries_of_a_parse = [&] {
        peg::Context once{input};
        REQUIRE(MvPairs::parse(once));
        return once.memo_count();
    }();
    REQUIRE(entries_of_a_parse > 1);

    // The memo travels with the Context, and the one moved from may be
    // destroyed before or after it: what is left in a moved-from Context
    // goes back to the memo's storage, and parses go on in the other.
    {
        peg::Context from{input};
        REQUIRE(MvPairs::parse(from));
        peg::Context into{std::move(from)};
        CHECK(into.memo_count() == entries_of_a_parse);
        CHECK(into.ended());
        into.reset(0);
        REQUIRE(MvPairs::parse(into));
        CHECK(into.memo_count() == entries_of_a_parse);
    }
    {
        peg::Context into{input};
        REQUIRE(MvPairs::parse(into)); // entries of its own before the assignment
        {
            peg::Context from{input};
            REQUIRE(MvPairs::parse(from));
            into = std::move(from);
        }
        CHECK(into.memo_count() == entries_of_a_parse);
        CHECK(into.ended());
        into.reset(0);
        REQUIRE(MvPairs::parse(into));
        CHECK(into.memo_count() == entries_of_a_parse);
    }
    {
        peg::Context from{input};
        REQUIRE(MvPairs::parse(from));
        peg::Context into{input};
        REQUIRE(MvPairs::parse(into));
        into = std::move(from);
        CHECK(into.memo_count() == entries_of_a_parse);
    }
}

// ---------------------------------------------------------------------------
// Cut stack
// ---------------------------------------------------------------------------

TEST_CASE("context-cut-stack-lifecycle")
{
    std::string input = "abc";
    peg::Context ctx{input};

    // Alternation / repetition / predicate scopes push the records; here we
    // only exercise the API surface to make sure init/remove are balanced.
    CHECK(ctx.cut_depth() == 0);
    ctx.init_cut(peg::Context<char>::Scope::commit);
    CHECK(ctx.cut_depth() == 1);
    CHECK_FALSE(ctx.cut());
    ctx.cut(true);
    CHECK(ctx.cut());
    ctx.remove_cut();
    CHECK(ctx.cut_depth() == 0);
    // A cut with no scope is dropped, not remembered
    ctx.cut(true);
    CHECK_FALSE(ctx.cut());
}

TEST_CASE("context-release-before-skipped-for-span-source")
{
    // Span-backed Context: committing a cut has nothing to release.
    std::string input = "abcdef";
    peg::Context ctx{input};

    ctx.init_cut(peg::Context<char>::Scope::commit);
    ctx.cut(true);
    ctx.remove_cut();
    CHECK(ctx.at(0) == 'a');
}

TEST_CASE("context-release-before-invoked-for-filesource")
{
    // FileSource-backed Context: cut + remove_cut releases the buffer content
    // before the cut position. After release, re-reading from earlier
    // positions must still work (FileSource re-reads from disk).
    //
    // A 64-element page so that advancing 100 positions puts us past the
    // first buffer window; release_before(100) then evicts buffer 0.
    const std::string license_path = std::string(PEGLIB_PROJECT_ROOT) + "/LICENSE";
    auto ctx = peg::from_file<char, 64>(license_path);

    const auto start = ctx.mark();
    const char start_char = ctx.current();

    for (int i = 0; i < 100; ++i) {
        ctx.next();
    }
    REQUIRE_FALSE(ctx.ended());

    ctx.init_cut(peg::Context<char>::Scope::commit);
    ctx.cut(true);
    ctx.remove_cut();

    ctx.reset(start);
    CHECK(ctx.current() == start_char);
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
    // An lvalue, a const lvalue or a literal names the type of the data, as
    // the second argument of the constructor does; the Context is not one
    // whose user data is a reference or an array. An lvalue is copied.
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
