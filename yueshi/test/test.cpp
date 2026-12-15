#include "doctest.h"
#include "lua/lex.h"

using namespace ys::lua;

namespace {
// Shorthand for the underlying-type id of a TokenID.
constexpr Token::TokenIDType id_of(TokenID t) {
    return static_cast<Token::TokenIDType>(t);
}
} // namespace

TEST_CASE("test_tokens")
{
    std::string input = "input";
    auto toks = Tokenizer{input}.tokenize();
    REQUIRE(toks.size() == 2);
    CHECK(toks[0].id == id_of(TokenID::TK_NAME));
    CHECK(toks[0].text() == input);
    CHECK(toks[1].id == id_of(TokenID::TK_EOS));
}

TEST_CASE("token payload ownership")
{
    Token number;
    number.id = id_of(TokenID::TK_INT);
    number.info.integer = 42;
    Token decimal;
    decimal.id = id_of(TokenID::TK_FLT);
    decimal.info.floating = 4.5;
    Token short_name;
    short_name.id = id_of(TokenID::TK_NAME);
    short_name.set_text("short");
    Token long_name;
    long_name.id = id_of(TokenID::TK_NAME);
    const std::string long_text = "a_name_longer_than_fifteen_bytes";
    long_name.set_text(long_text);

    Token copied = long_name;
    CHECK(copied.text() == long_text);
    copied.set_text("changed");
    CHECK(long_name.text() == long_text);
    Token moved = std::move(long_name);
    CHECK(moved.text() == long_text);
    CHECK(long_name.text().empty());
    CHECK(moved.take_text() == long_text);
    CHECK(short_name.text() == "short");
    CHECK(number.integer() == 42);
    CHECK(decimal.floating() == 4.5);
}

TEST_CASE("test_tokens_paren_string")
{
    std::string input = R"(print ("Hello"
    ))";
    auto toks = Tokenizer{input}.tokenize();
    // print ( "Hello" )
    REQUIRE(toks.size() == 5);
    CHECK(toks[0].id == id_of(TokenID::TK_NAME));
    CHECK(toks[0].text() == "print");
    CHECK(toks[1].id == '(');
    CHECK(toks[2].id == id_of(TokenID::TK_STRING));
    CHECK(toks[2].text() == "Hello");
    CHECK(toks[3].id == ')');
    CHECK(toks[4].id == id_of(TokenID::TK_EOS));
}

TEST_CASE("test_multiline")
{
    std::string input{R"(AA
    BB
    '123')"};
    auto toks = Tokenizer{input}.tokenize();
    REQUIRE(toks.size() == 4);
    CHECK(toks[0].id == id_of(TokenID::TK_NAME));
    CHECK(toks[0].text() == "AA");
    CHECK(toks[1].id == id_of(TokenID::TK_NAME));
    CHECK(toks[1].text() == "BB");
    CHECK(toks[2].id == id_of(TokenID::TK_STRING));
    CHECK(toks[2].text() == "123");
    CHECK(toks[3].id == id_of(TokenID::TK_EOS));
}

TEST_CASE("test_long_str")
{
    SUBCASE("level-0 long string")
    {
        std::string input{R"([[adf
asdf]])"};
        auto toks = Tokenizer{input}.tokenize();
        REQUIRE(toks.size() == 2);
        CHECK(toks[0].id == id_of(TokenID::TK_STRING));
        // long-bracket body is not escape-decoded; it's the raw bytes between
        // the brackets (minus the leading newline and the closing ]]).
        CHECK(toks[0].text().size() == input.size() - 4);
        CHECK(toks[1].id == id_of(TokenID::TK_EOS));
    }
    SUBCASE("mixed int / float / level-2 long string")
    {
        std::string input{R"(123 0.5 [==[adf
asdf]==])"};
        auto toks = Tokenizer{input}.tokenize();
        REQUIRE(toks.size() == 4);
        CHECK(toks[0].id == id_of(TokenID::TK_INT));
        CHECK(toks[0].integer() == 123);
        CHECK(toks[1].id == id_of(TokenID::TK_FLT));
        CHECK(toks[1].floating() == 0.5);
        CHECK(toks[2].id == id_of(TokenID::TK_STRING));
        CHECK(toks[2].text().size() == 8);
        CHECK(toks[3].id == id_of(TokenID::TK_EOS));
    }
    SUBCASE("UTF-8 string literal")
    {
        std::string input{R"("été")"};
        auto toks = Tokenizer{input}.tokenize();
        REQUIRE(toks.size() == 2);
        CHECK(toks[0].id == id_of(TokenID::TK_STRING));
        CHECK(toks[0].text().size() == 5);
        CHECK(toks[1].id == id_of(TokenID::TK_EOS));
    }
}

TEST_CASE("test_comment")
{
    SUBCASE("long-bracket comment")
    {
        std::string input{R"(--[[adf
asdf]])"};
        auto toks = Tokenizer{input}.tokenize();
        REQUIRE(toks.size() == 1);
        CHECK(toks[0].id == id_of(TokenID::TK_EOS));
    }
}

TEST_CASE("test_files")
{
    auto toks = Tokenizer{"print"}.tokenize();
    REQUIRE(toks.size() == 2);
    CHECK(toks[0].id == id_of(TokenID::TK_NAME));
    CHECK(toks[0].text() == "print");
    CHECK(toks[1].id == id_of(TokenID::TK_EOS));
}
