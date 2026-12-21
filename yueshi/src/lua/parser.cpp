#include "lua/parser.h"

using namespace peg;
using namespace ys::lua;

// ---------------------------------------------------------------------------
// to_display: ADL hook so peglib diagnostics render a token's id (not the
// generic "<token>" placeholder). Defined in the ys::lua namespace so peglib's
// to_display CPO (peglib/diagnostic.h) finds it via ADL on Token.
// We reuse the lexer's operator<< (which prints the token type name).
// ---------------------------------------------------------------------------
namespace ys::lua {
std::string to_display(const Token& t)
{
    std::ostringstream os;
    os << t;
    return os.str();
}
} // namespace ys::lua

// ---------------------------------------------------------------------------
// Parser support outside the grammar executors. The tree/capture entries are
// instantiated separately for each diagnostic policy in parser_*_*.cpp.
// ---------------------------------------------------------------------------

template<class Diag>
TokenStream BasicParser<Diag>::make_compat_stream(std::vector<Token> tokens)
{
    auto store = std::make_shared<TextStore>();
    std::vector<StreamToken> out;
    out.reserve(tokens.size());
    for (const Token& token : tokens) {
        StreamToken t;
        t.id = token.id;
        t.start = static_cast<std::uint32_t>(token.start);
        t.end = static_cast<std::uint32_t>(token.end);
        if (token.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_INT)) {
            t.info.integer = token.integer();
        } else if (token.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_FLT)) {
            t.info.floating = token.floating();
        } else if (token.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_NAME) ||
                   token.id == static_cast<StreamToken::TokenIDType>(TokenID::TK_STRING)) {
            t.info.text = store->add_decoded(token.text());
        }
        out.push_back(t);
    }
    return TokenStream{std::move(store), std::move(out)};
}

template ys::lua::TokenStream
ys::lua::BasicParser<>::make_compat_stream(std::vector<ys::lua::Token>);
template ys::lua::TokenStream
ys::lua::BasicParser<peg::diag_single>::make_compat_stream(std::vector<ys::lua::Token>);
