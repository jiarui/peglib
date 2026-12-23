// Cross-platform frontend tests for the owning TokenStream, compact
// StreamToken text references, the AstDocument node arena and TextRef AST,
// and the legacy token-vector compatibility adapters.

#include "doctest.h"

#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "lua/ast.h"
#include "lua/text.h"

#include "lua/ast_print.h"
#include "lua/compile.h"
#include "lua/lex.h"
#include "lua/parser.h"

using namespace ys::lua;

namespace {
constexpr StreamToken::TokenIDType id_of(TokenID id)
{
    return static_cast<StreamToken::TokenIDType>(id);
}

std::string parse_sexp(std::string_view src, ParserMode mode = ParserMode::capture)
{
    auto result = compile_source(std::string{src}, "test", mode);
    REQUIRE_MESSAGE(result.ast.has_value(), "expected parse to succeed");
    REQUIRE_MESSAGE(result.errors.empty(), "expected no diagnostics");
    return ASTPrinter::to_sexp(*result.ast);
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
    CHECK(sizeof(Token) >= sizeof(StreamToken));
}

TEST_CASE("legacy tokenize adapter remains self-contained")
{
    std::vector<Token> tokens;
    {
        Tokenizer tokenizer{std::string{"print \"Hello\""}};
        tokens = tokenizer.tokenize();
    }
    REQUIRE(tokens.size() == 3);
    CHECK(tokens[0].text() == "print");
    CHECK(tokens[1].text() == "Hello");
}

TEST_CASE("Parser compatibility ctor and TokenStream path agree")
{
    const std::string source =
        "local function f(a, b)\n"
        "  local t = {a = a, [b] = b}\n"
        "  return t.a\n"
        "end\n"
        "goto done\n"
        "::done::\n"
        "return f(1, 'x\\ny')";

    auto legacy = Tokenizer{source}.tokenize();
    Parser legacy_parser{std::move(legacy)};
    auto legacy_ast = legacy_parser.parse(ParserMode::capture);
    REQUIRE(legacy_ast);
    const std::string legacy_sexp = ASTPrinter::to_sexp(*legacy_ast);

    auto stream = Tokenizer{source}.tokenize_stream();
    Parser stream_parser{std::move(stream)};
    auto stream_ast = stream_parser.parse(ParserMode::capture);
    REQUIRE(stream_ast);
    const std::string stream_sexp = ASTPrinter::to_sexp(*stream_ast);

    CHECK(legacy_sexp == stream_sexp);
    CHECK(stream_sexp.find("(LocalFunction f") != std::string::npos);
    CHECK(stream_sexp.find("(field-named a") != std::string::npos);
    CHECK(stream_sexp.find("(Goto done)") != std::string::npos);
    CHECK(stream_sexp.find("(Label done)") != std::string::npos);
}

TEST_CASE("tree and capture compile_source agree with moved Name payloads")
{
    const std::string source =
        "local x, y = 1, 2\n"
        "for i = 1, 3 do x = x + i end\n"
        "function M.f:m(p) return p end\n"
        "return x, \"s\\tq\"";
    auto tree = compile_source(source, "t", ParserMode::tree);
    auto capture = compile_source(source, "c", ParserMode::capture);
    REQUIRE(tree.ast);
    REQUIRE(capture.ast);
    CHECK(tree.errors.empty());
    CHECK(capture.errors.empty());
    CHECK(capture.ast->memory_usage().synthetic_bytes > 0);
    CHECK(ASTPrinter::to_sexp(*tree.ast) == ASTPrinter::to_sexp(*capture.ast));
    CHECK(parse_sexp("return 1").find("(IntLit 1)") != std::string::npos);
}

TEST_CASE("AstDocument owns the arena and TextRef AST after Parser dies")
{
    static_assert(std::is_trivially_copyable_v<AstNode>);
    static_assert(sizeof(AstNode) <= 16);
    static_assert(sizeof(AstText) == 16);

    AstDocument retained;
    {
        Tokenizer tokenizer{std::string{
            "local function f(a) return a end\n"
            "return f('a\\nb'), [[raw]]"}};
        auto stream = tokenizer.tokenize_stream();
        Parser parser{std::move(stream)};
        auto ast = parser.parse(ParserMode::capture);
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
    const std::string source =
        "local x = 'a\\nb'\n"
        "return x, 'plain'";
    auto result = compile_source(source, "arena", ParserMode::capture);
    REQUIRE(result.ast);
    REQUIRE(result.errors.empty());
    AstDocument& doc = *result.ast;
    const TextStore& store = doc.text_store();
    const auto usage = doc.memory_usage();
    CHECK(usage.nodes == doc.node_count());
    CHECK(usage.source_bytes >= source.size());
    CHECK(usage.payload_bytes > 0);
    CHECK(usage.list_bytes > 0);
    CHECK(usage.list_bytes == usage.list_capacity_bytes);
    CHECK(usage.list_size_bytes > 0);
    CHECK(usage.list_size_bytes <= usage.list_capacity_bytes);
    CHECK(usage.list_waste_bytes == usage.list_capacity_bytes - usage.list_size_bytes);
    CHECK(usage.list_count >= usage.list_blocks);
    CHECK(usage.list_blocks > 0);
    CHECK(doc.node_count() > 0);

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
    const std::string source =
        "local x, y = 1, 'a\\nb'\n"
        "return x + y, [[raw]]";

    // Where an error is reported and which Token it names. The words between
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

    // The AST: the same under either executor.
    auto reference = compile_source(source, "p", ParserMode::capture);
    REQUIRE(reference.ast);
    REQUIRE(reference.errors.empty());
    const std::string expected = ASTPrinter::to_sexp(*reference.ast);
    for (const ParserMode mode : {ParserMode::tree, ParserMode::capture}) {
        auto single = compile_source<Single>(source, "p", mode);
        REQUIRE(single.ast);
        REQUIRE(single.errors.empty());
        CHECK(ASTPrinter::to_sexp(*single.ast) == expected);
    }

    // A syntax error and a lexical one: no AST, as many errors, each at the
    // same place and naming the same Token.
    const std::string broken[] = {"local = 1\n",
                                  "local before = 1\nlocal text = \"unterminated"};
    for (const auto& broken_source : broken) {
        auto full = compile_source(broken_source, "chunk", ParserMode::capture);
        auto single = compile_source<Single>(broken_source, "chunk", ParserMode::capture);
        REQUIRE_FALSE(full.ast);
        REQUIRE_FALSE(single.ast);
        REQUIRE_FALSE(full.errors.empty());
        REQUIRE(single.errors.size() == full.errors.size());
        for (std::size_t i = 0; i < full.errors.size(); ++i) {
            CHECK(place(single.errors[i]) == place(full.errors[i]));
        }
    }
}

TEST_CASE("capture diagnostic retry matches one-pass diagnostics")
{
    const std::string broken[] = {
        "local = 1\n",
        "return 1 2",
        "local text = \"unterminated",
        "return \"\\999\"",
        "return @",
    };
    const auto check = [&broken]<class Diag> {
        for (const auto& source : broken) {
            auto reference = compile_source<Diag>(source, "retry", ParserMode::tree);
            auto actual = compile_source<Diag>(source, "retry", ParserMode::capture);
            CHECK(actual.ast.has_value() == reference.ast.has_value());
            CHECK(actual.errors == reference.errors);
        }
    };
    check.operator()<peg::diag_full>();
    check.operator()<peg::diag_single>();
}
