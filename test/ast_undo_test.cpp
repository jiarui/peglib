#include "doctest.h"
#include "peglib.h"
#include "lua/ast.h"
#include "lua/parser_grammar.h"

#include <string>
#include <utility>
#include <vector>

namespace
{
using ys::lua::AstDocument;
using ys::lua::AstNode;
using ys::lua::AstText;
using ys::lua::Block;
using ys::lua::IntLit;
using ys::lua::get;
using ys::lua::holds;
using ys::lua::parserconv::make_ast;
using ys::lua::detail::AstUndoBackend;

struct TestUser
{
    AstDocument* doc = nullptr;
};

std::size_t hash_ast(const AstNode& node)
{
    if (holds<IntLit>(node)) {
        const auto& lit = get<IntLit>(node);
        return static_cast<std::size_t>(lit.value) * 1315423911u + lit.start * 17 + lit.end;
    }
    if (holds<Block>(node)) {
        std::size_t h = 0x9e3779b9u + get<Block>(node).stmts.size();
        for (const auto& child : get<Block>(node).stmts)
            h = h * 33u + hash_ast(child);
        return h;
    }
    return 0;
}

struct PEG_GRAMMAR(DirectAstG, AstNode)
{
    RULE(num, AstNode) { return +tok(digit); };
    ACT(num) = [](auto& c, peg::Span sp, std::vector<char> ds) -> AstNode {
        long long v = 0;
        for (char ch : ds)
            v = v * 10 + (ch - '0');
        return make_ast(c, IntLit{v, sp.start, sp.end});
    };
    RULE(first, AstNode) { return num >> ch(',') >> num; };
    ACT(first) = [](auto& c, peg::Span sp, AstNode a, AstNode b) -> AstNode {
        Block block;
        block.stmts = {a, b};
        block.start = sp.start;
        block.end = sp.end;
        return make_ast(c, block);
    };
    RULE(good, AstNode) { return num >> ch(',') >> num; };
    ACT(good) = [](auto& c, peg::Span sp, AstNode a, AstNode b) -> AstNode {
        Block block;
        block.stmts = {a, b};
        block.start = sp.start;
        block.end = sp.end;
        return make_ast(c, block);
    };
    RULE(root, AstNode) { return ((first >> ch('!')) | good) >> eof; };
    PEG_START(root);
};

} // namespace

TEST_CASE("ast undo: AstDocument tracked construction restores blocks, node_count and synthetic text")
{
    AstDocument doc;
    peg::SemanticTransaction<AstUndoBackend> txn{AstUndoBackend{doc}};

    const auto root_mark = txn.mark();
    std::vector<AstNode> keep;
    for (int i = 0; i < 50; ++i)
        keep.push_back(txn.backend().make_tracked<IntLit>(
            txn, IntLit{1000 + i, static_cast<std::size_t>(i), static_cast<std::size_t>(i + 1)}));
    CHECK(doc.node_count() == 50);
    const auto payload_before = doc.memory_usage().payload_bytes;
    CHECK(payload_before > 0);

    const auto mid_mark = txn.mark();
    for (int i = 0; i < 100; ++i)
        txn.backend().make_tracked<IntLit>(txn, IntLit{5000 + i, 0, 1});
    AstText text = txn.backend().add_text_tracked(txn, "self");
    CHECK(text.view() == "self");
    CHECK(doc.node_count() == 150);
    CHECK(doc.memory_usage().synthetic_bytes > 0);

    txn.rewind(mid_mark);
    CHECK(doc.node_count() == 50);
    CHECK(doc.memory_usage().payload_bytes == payload_before);
    CHECK(doc.memory_usage().synthetic_bytes == 0);
    for (int i = 0; i < 50; ++i) {
        REQUIRE(holds<IntLit>(keep[static_cast<std::size_t>(i)]));
        CHECK(get<IntLit>(keep[static_cast<std::size_t>(i)]).value == 1000 + i);
    }

    txn.rewind(root_mark);
    CHECK(doc.node_count() == 0);
    CHECK(doc.memory_usage().payload_bytes == 0);
    CHECK(doc.memory_usage().synthetic_bytes == 0);

    for (int i = 0; i < 5; ++i)
        keep.push_back(txn.backend().make_tracked<IntLit>(
            txn, IntLit{77, static_cast<std::size_t>(0), static_cast<std::size_t>(1)}));
    AstDocument moved{std::move(doc)};
    CHECK(moved.node_count() == 5);
    CHECK(get<IntLit>(keep.back()).value == 77);
}

TEST_CASE("ast undo: direct backtracking rolls back speculative AST nodes and matches capture on success")
{
    using InputCtx = peg::Context<char, void, peg::diag_none>;
    using CapCtx = peg::Context<char, TestUser, peg::diag_none>;
    for (std::string input : {std::string{"10,20"}, std::string{"10,20!"}, std::string{"10,20x"},
                              std::string{"10,20!tail"}}) {
        AstDocument ddoc;
        InputCtx dctx{input};
        peg::SemanticTransaction<AstUndoBackend> txn{AstUndoBackend{ddoc}};
        auto dres = peg::detail::run_direct_context<peg::DirectDemand::build, DirectAstG,
                                                    DirectAstG::root_tag>(
            dctx, std::move(txn), peg::EmptyDirectStats{});

        AstDocument cdoc;
        CapCtx cctx{input, TestUser{&cdoc}};
        auto cap = DirectAstG::parse_ast_capture(cctx);

        CHECK((dres.status == peg::DirectMatch::match) == cap.has_value());
        CHECK(dctx.mark() == cctx.mark());
        CHECK(ddoc.node_count() == cdoc.node_count());
        if (cap.has_value() && dres.value.has_value()) {
            CHECK(hash_ast(*dres.value) == hash_ast(*cap));
            CHECK(ddoc.node_count() == 3);
        } else {
            CHECK(ddoc.node_count() == 0);
            CHECK(ddoc.memory_usage().payload_bytes == 0);
            CHECK(cdoc.node_count() == 0);
        }
    }
}
