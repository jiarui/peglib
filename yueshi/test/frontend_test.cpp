// Cross-platform frontend tests for the owning TokenStream, compact
// StreamToken text references, the AstDocument node arena and TextRef AST.

#include "doctest.h"

#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "lua/ast.h"
#include "lua/ast_print.h"
#include "lua/compile.h"
#include "lua/lex.h"
#include "lua/parser.h"
#include "lua/text.h"

using namespace ys::lua;

namespace
{
constexpr StreamToken::TokenIDType id_of(TokenID id)
{
    return static_cast<StreamToken::TokenIDType>(id);
}

} // namespace

TEST_CASE("TokenStream owns source and resolved text after Tokenizer dies")
{
    auto make_stream = [] {
        Tokenizer tokenizer{std::string{"local a = \"x\\ny\" -- c\nreturn [[long\nbracket]]"}};
        return tokenizer.tokenize_stream();
    };
    TokenStream stream = make_stream();
    REQUIRE(stream.size() >= 6);
    CHECK(stream[0].id == id_of(TokenID::TK_LOCAL));
    CHECK(stream[1].id == id_of(TokenID::TK_NAME));
    CHECK(stream.text(stream[1]) == "a");

    bool saw_short_string = false;
    bool saw_long_string = false;
    for (const auto& token : stream) {
        if (token.id != id_of(TokenID::TK_STRING))
            continue;
        if (stream.text(token) == "x\ny")
            saw_short_string = true;
        if (stream.text(token) == "long\nbracket")
            saw_long_string = true;
    }
    CHECK(saw_short_string);
    CHECK(saw_long_string);

    // Moving the owning stream keeps every TextRef valid (offsets, not
    // pointers, are stored in tokens and AST refs).
    TokenStream moved = std::move(stream);
    CHECK(moved.text(moved[1]) == "a");
    CHECK(std::string{moved.text(moved.back())}.empty());
}

TEST_CASE("TokenStream handles escapes, embedded NUL, and missing newline trim")
{
    std::string source = "\"a\\0b\" \"\\x41\\u{42}\"";
    auto stream = Tokenizer{source}.tokenize_stream();
    REQUIRE(stream.size() == 3);
    CHECK(stream[0].id == id_of(TokenID::TK_STRING));
    const std::string first{stream.text(stream[0])};
    REQUIRE(first.size() == 3);
    CHECK(first[0] == 'a');
    CHECK(first[1] == '\0');
    CHECK(first[2] == 'b');
    CHECK(stream.text(stream[1]) == "AB");
}

TEST_CASE("compact stream tokens are trivially copyable")
{
    static_assert(std::is_trivially_copyable_v<StreamToken>);
    CHECK(sizeof(StreamToken) <= 24);
}

TEST_CASE("AstDocument::add_text uses a document-owned store without mutating shared TextStore")
{
    AstDocument doc;
    {
        Tokenizer tokenizer{std::string{"local x = 1\nreturn x"}};
        Parser parser{tokenizer.tokenize_stream()};
        auto ast = parser.parse();
        REQUIRE(ast.has_value());
        REQUIRE(parser.take_errors().empty());
        doc = std::move(*ast);
    }
    const TextStore& shared = doc.text_store();
    const std::size_t decoded_before = shared.decoded.size();
    const std::size_t source_before = shared.source.size();

    const AstText syn1 = doc.add_text("self_synthetic");
    CHECK(syn1.view() == "self_synthetic");
    CHECK(syn1.store != &shared);
    CHECK(shared.decoded.size() == decoded_before);
    CHECK(shared.source.size() == source_before);

    AstDocument moved = std::move(doc);
    CHECK(syn1.view() == "self_synthetic");
    const AstText syn2 = moved.add_text("second_name");
    CHECK(syn2.view() == "second_name");
    CHECK(syn2.store == syn1.store);
    CHECK(moved.text_store().decoded.size() == decoded_before);
}

TEST_CASE("AstDocument owns the arena and TextRef AST after Parser dies")
{
    static_assert(std::is_trivially_copyable_v<AstNode>);
    static_assert(sizeof(AstNode) <= 16);
    static_assert(sizeof(AstText) == 16);

    AstDocument retained;
    {
        Tokenizer tokenizer{std::string{"local function f(a) return a end\n"
                                        "return f('a\\nb'), [[raw]]"}};
        auto stream = tokenizer.tokenize_stream();
        Parser parser{std::move(stream)};
        auto ast = parser.parse();
        REQUIRE(ast);
        retained = std::move(*ast);
    }
    // Tokenizer, TokenStream and Parser are all gone; the document still owns
    // its arena and shared TextStore (source + decoded arena).
    const std::string sexp = ASTPrinter::to_sexp(retained);
    CHECK(sexp.find("(LocalFunction f") != std::string::npos);
    CHECK(sexp.find("(StrLit \"a\nb\")") != std::string::npos);
    CHECK(sexp.find("(StrLit \"raw\")") != std::string::npos);
}

TEST_CASE("AST text fields are source slices or decoded-arena TextRefs")
{
    const std::string source = "local x = 'a\\nb'\n"
                               "return x, 'plain'";
    auto result = compile_source(source, "arena");
    REQUIRE(result.ast);
    REQUIRE(result.errors.empty());
    AstDocument& doc = *result.ast;
    const TextStore& store = doc.text_store();
    CHECK(doc.node_count() > 0);
    CHECK(store.source.size() >= source.size());

    const AstNode root = doc.root();
    REQUIRE(holds<Chunk>(root));
    const Chunk& chunk = get<Chunk>(root);
    REQUIRE(chunk.body.stmts.size() == 2);

    const LocalDecl& decl = get<LocalDecl>(chunk.body.stmts[0]);
    REQUIRE(decl.values);
    REQUIRE(decl.values->size() == 1);
    const StrLit& escaped = get<StrLit>(*(*decl.values)[0]);
    CHECK(escaped.value.view() == "a\nb");
    CHECK(escaped.value.ref.arena());
    CHECK(escaped.value.ref.index() < store.decoded.size());

    const Return& ret = get<Return>(chunk.body.stmts[1]);
    REQUIRE(ret.values);
    REQUIRE(ret.values->size() == 2);
    const Name& xname = get<Name>(*(*ret.values)[0]);
    CHECK(xname.name.view() == "x");
    CHECK_FALSE(xname.name.ref.arena());
    const char* xdata = xname.name.view().data();
    CHECK(xdata >= store.source.data());
    CHECK(xdata < store.source.data() + store.source.size());

    const StrLit& plain = get<StrLit>(*(*ret.values)[1]);
    CHECK(plain.value.view() == "plain");
    CHECK_FALSE(plain.value.ref.arena());

    // Moving the document keeps arena pointers and TextStore views valid.
    const AstNode saved_root = root;
    const StrLit saved_escaped = escaped;
    AstDocument moved = std::move(doc);
    CHECK(holds<Chunk>(saved_root));
    CHECK(saved_escaped.value.view() == "a\nb");
    CHECK(plain.value.view() == "plain");
    CHECK(ASTPrinter::to_sexp(saved_root).find("(Name \"x\")") != std::string::npos);
    CHECK(ASTPrinter::to_sexp(moved) == ASTPrinter::to_sexp(saved_root));
}

TEST_CASE("the single diagnostic policy lexes, parses and fails where the default does")
{
    using Single = peg::diag_single;
    const std::string source = "local x, y = 1, 'a\\nb'\n"
                               "return x + y, [[raw]]";

    // Where an error is reported and which token it names. The words between
    // are the policy's own.
    const auto place = [](const std::string& error) {
        return std::pair{error.substr(0, error.find("expected ")),
                         error.substr(error.rfind(" near '"))};
    };

    // Tokens: the same ids, spans and text.
    auto full_stream = Tokenizer{source}.tokenize_stream();
    auto single_stream = BasicTokenizer<Single>{source}.tokenize_stream();
    REQUIRE(single_stream.size() == full_stream.size());
    for (std::size_t i = 0; i < full_stream.size(); ++i) {
        CHECK(single_stream[i].id == full_stream[i].id);
        CHECK(single_stream[i].start == full_stream[i].start);
        CHECK(single_stream[i].end == full_stream[i].end);
        CHECK(single_stream.text(single_stream[i]) == full_stream.text(full_stream[i]));
    }

    // The AST: the same under both policies.
    auto reference = compile_source(source, "p");
    REQUIRE(reference.ast);
    REQUIRE(reference.errors.empty());
    const std::string expected = ASTPrinter::to_sexp(*reference.ast);
    auto single_clean = compile_source<Single>(source, "p");
    REQUIRE(single_clean.ast);
    REQUIRE(single_clean.errors.empty());
    CHECK(ASTPrinter::to_sexp(*single_clean.ast) == expected);

    // A syntax error and a lexical one: compare error counts and places.
    const std::string broken[] = {"local = 1\n", "local before = 1\nlocal text = \"unterminated"};
    for (const auto& broken_source : broken) {
        auto full = compile_source(broken_source, "chunk");
        auto single = compile_source<Single>(broken_source, "chunk");
        REQUIRE_FALSE(full.ast);
        REQUIRE_FALSE(single.ast);
        REQUIRE_FALSE(full.errors.empty());
        REQUIRE(single.errors.size() == full.errors.size());
        for (std::size_t i = 0; i < full.errors.size(); ++i) {
            CHECK(place(single.errors[i]) == place(full.errors[i]));
        }
    }
}
