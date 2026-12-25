// R2 yueshi AST typed Actions compile-scale probe: instantiates full LuaParser
// (~65 rules) typed deduction (shared type map) and reduction without linking.
#include "lua/recognition_actions.h"

namespace recognition_r2_yueshi_probe
{

using G = ys::lua::parserconv::LuaParser;
using Ctx = ys::lua::RecognitionInputCtx;

static_assert(peg::TypedRuleFor<G, G::chunk_tag, ys::lua::LuaAstActions, Ctx>);

std::size_t run_ast_table(Ctx& ctx, ys::lua::AstDocument& doc)
{
    auto parsed = peg::parse_recognition<G, G::chunk_tag>(ctx);
    if (!parsed) {
        return 0;
    }
    ys::lua::LuaAstActions actions{ctx};
    ys::lua::AstNode root = parsed.reduce(actions);
    doc.set_root(root);
    return parsed.view().size();
}

} // namespace recognition_r2_yueshi_probe
