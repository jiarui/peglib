#include "doctest.h"
#include "lua/lex.h"

using namespace ys::lua;

namespace {
// Shorthand for the underlying-type id of a TokenID.
constexpr StreamToken::TokenIDType id_of(TokenID t) {
    return static_cast<StreamToken::TokenIDType>(t);
}
} // namespace

TEST_CASE("test_tokens")
{
    std::string input = "input";
    auto stream = Tokenizer{input}.tokenize_stream();
    REQUIRE(stream.size() == 2);
    CHECK(stream[0].id == id_of(TokenID::TK_NAME));
    CHECK(stream.text_at(0) == input);
    CHECK(stream[1].id == id_of(TokenID::TK_EOS));
}

TEST_CASE("test_tokens_paren_string")
{
    std::string input = R"(print ("Hello"
    ))";
    auto stream = Tokenizer{input}.tokenize_stream();
    // print ( "Hello" )
    REQUIRE(stream.size() == 5);
    CHECK(stream[0].id == id_of(TokenID::TK_NAME));
    CHECK(stream.text_at(0) == "print");
    CHECK(stream[1].id == '(');
    CHECK(stream[2].id == id_of(TokenID::TK_STRING));
    CHECK(stream.text_at(2) == "Hello");
    CHECK(stream[3].id == ')');
    CHECK(stream[4].id == id_of(TokenID::TK_EOS));
}

TEST_CASE("test_multiline")
{
    std::string input{R"(AA
    BB
    '123')"};
    auto stream = Tokenizer{input}.tokenize_stream();
    REQUIRE(stream.size() == 4);
    CHECK(stream[0].id == id_of(TokenID::TK_NAME));
    CHECK(stream.text_at(0) == "AA");
    CHECK(stream[1].id == id_of(TokenID::TK_NAME));
    CHECK(stream.text_at(1) == "BB");
    CHECK(stream[2].id == id_of(TokenID::TK_STRING));
    CHECK(stream.text_at(2) == "123");
    CHECK(stream[3].id == id_of(TokenID::TK_EOS));
}

TEST_CASE("test_long_str")
{
    SUBCASE("level-0 long string")
    {
        std::string input{R"([[adf
asdf]])"};
        auto stream = Tokenizer{input}.tokenize_stream();
        REQUIRE(stream.size() == 2);
        CHECK(stream[0].id == id_of(TokenID::TK_STRING));
        // long-bracket body is not escape-decoded; it's the raw bytes between
        // the brackets (minus the leading newline and the closing ]]).
        CHECK(stream.text_at(0).size() == input.size() - 4);
        CHECK(stream[1].id == id_of(TokenID::TK_EOS));
    }
    SUBCASE("mixed int / float / level-2 long string")
    {
        std::string input{R"(123 0.5 [==[adf
asdf]==])"};
        auto stream = Tokenizer{input}.tokenize_stream();
        REQUIRE(stream.size() == 4);
        CHECK(stream[0].id == id_of(TokenID::TK_INT));
        CHECK(stream[0].integer() == 123);
        CHECK(stream[1].id == id_of(TokenID::TK_FLT));
        CHECK(stream[1].floating() == 0.5);
        CHECK(stream[2].id == id_of(TokenID::TK_STRING));
        CHECK(stream.text_at(2).size() == 8);
        CHECK(stream[3].id == id_of(TokenID::TK_EOS));
    }
    SUBCASE("UTF-8 string literal")
    {
        std::string input{R"("été")"};
        auto stream = Tokenizer{input}.tokenize_stream();
        REQUIRE(stream.size() == 2);
        CHECK(stream[0].id == id_of(TokenID::TK_STRING));
        CHECK(stream.text_at(0).size() == 5);
        CHECK(stream[1].id == id_of(TokenID::TK_EOS));
    }
}

TEST_CASE("test_comment")
{
    SUBCASE("long-bracket comment")
    {
        std::string input{R"(--[[adf
asdf]])"};
        auto stream = Tokenizer{input}.tokenize_stream();
        REQUIRE(stream.size() == 1);
        CHECK(stream[0].id == id_of(TokenID::TK_EOS));
    }
}

TEST_CASE("test_files")
{
    auto stream = Tokenizer{"print"}.tokenize_stream();
    REQUIRE(stream.size() == 2);
    CHECK(stream[0].id == id_of(TokenID::TK_NAME));
    CHECK(stream.text_at(0) == "print");
    CHECK(stream[1].id == id_of(TokenID::TK_EOS));
}
