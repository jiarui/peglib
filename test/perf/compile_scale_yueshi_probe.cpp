// Yueshi full-grammar compile-scale probe (compiled by compile_scale.ps1 without
// a macro define and without /bigobj): instantiates full
// LuaParser (~65 rules) typed AST deduction + reduction and fixed value_type
// BytecodeBackend hooks/chain/reduce_custom reduction without linking.
#include "lua/bytecode_backend.h"
#include "lua/parser_actions.h"
#include "lua/parser_grammar.h"
#include <peglib/parse.h>

namespace compile_scale_yueshi_probe
{

using G = ys::lua::parserconv::LuaParser;
using Ctx = ys::lua::BytecodeBackend::InputCtx;

static_assert(peg::TypedRuleFor<G, G::chunk_tag, ys::lua::BasicLuaAstActions<Ctx>, Ctx>);
static_assert(peg::FixedValueActions<ys::lua::BytecodeBackend>);

std::size_t run_ast_table(Ctx& ctx, ys::lua::AstDocument& doc)
{
    ctx.user().doc = &doc;
    auto parsed = G::parse(ctx);
    if (!parsed) {
        return 0;
    }
    ys::lua::BasicLuaAstActions<Ctx> actions{ctx};
    ys::lua::AstNode root = parsed.reduce(actions);
    doc.set_root(root);
    return parsed.view().size();
}

std::size_t run_shortcuts(Ctx& ctx, ys::lua::AstDocument& doc)
{
    ctx.user().doc = &doc;
    ys::lua::BasicLuaAstActions<Ctx> ast_actions{ctx};
    auto ast = G::parse(ctx, ast_actions);
    return ast ? 1u : 0u;
}

std::size_t run_bytecode_shortcut(Ctx& ctx, ys::lua::LoweringContext& lc)
{
    ys::lua::BytecodeBackend backend{lc};
    auto out = G::parse(G::chunk, ctx, backend);
    return out ? lc.built_root != nullptr : false;
}

} // namespace compile_scale_yueshi_probe
