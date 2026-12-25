#pragma once

// Typed SemanticActions for LuaLexer (lua/lex_grammar.h). Only the 7 rules
// that build token values from character spans or token lists have Reducers;
// all other rules reduce transparently (transparent_one / declared-anchor
// transparent_zero). CTAD: BasicLuaLexerActions actions{m_context};

#include <algorithm>
#include <memory>
#include <utility>
#include <vector>

#include "lua/lex_grammar.h"

namespace ys
{
namespace lua
{

template<class Ctx>
struct BasicLuaLexerActions
{
    using grammar_type = lexconv::LuaLexer;

    Ctx* ctx;

    explicit BasicLuaLexerActions(Ctx& c) noexcept : ctx{std::addressof(c)} {}

    struct NumeralReducer
    {
        using result_type = StreamToken;
        Ctx* ctx;
        StreamToken operator()(peg::Span sp) const
        {
            return lexconv::numeral_token(ctx->slice(sp), sp);
        }
    };

    struct NameReducer
    {
        using result_type = StreamToken;
        Ctx* ctx;
        StreamToken operator()(peg::Span sp) const
        {
            return lexconv::name_token(ctx->slice(sp), sp);
        }
    };

    struct StringShortReducer
    {
        using result_type = StreamToken;
        Ctx* ctx;
        StreamToken operator()(peg::Span sp) const
        {
            return lexconv::short_string_token(
                *ctx->user(), ctx->slice(sp.start + 1, sp.end - sp.start - 2), sp);
        }
    };

    struct StringLongReducer
    {
        using result_type = StreamToken;
        Ctx* ctx;
        StreamToken operator()(peg::Span, peg::Span whole) const
        {
            return lexconv::long_string_token(*ctx, whole);
        }
    };

    struct CommentLongReducer
    {
        using result_type = StreamToken;
        StreamToken operator()(peg::Span, peg::Span) const { return StreamToken{}; }
    };

    struct OpsReducer
    {
        using result_type = StreamToken;
        Ctx* ctx;
        StreamToken operator()(peg::Span sp) const
        {
            return lexconv::operator_token(ctx->slice(sp), sp);
        }
    };

    struct LexerReducer
    {
        using result_type = std::vector<StreamToken>;
        std::vector<StreamToken> operator()(peg::Span, std::vector<StreamToken> v) const
        {
            v.erase(
                std::remove_if(v.begin(), v.end(), [](const StreamToken& t) { return t.id == -1; }),
                v.end());
            return v;
        }
    };

    template<class Tag>
    auto reducer(Tag)
    {
        using G = lexconv::LuaLexer;
        if constexpr (std::is_same_v<Tag, typename G::numeral_tag>) {
            return NumeralReducer{ctx};
        } else if constexpr (std::is_same_v<Tag, typename G::name_tag>) {
            return NameReducer{ctx};
        } else if constexpr (std::is_same_v<Tag, typename G::string_short_tag>) {
            return StringShortReducer{ctx};
        } else if constexpr (std::is_same_v<Tag, typename G::string_long_tag>) {
            return StringLongReducer{ctx};
        } else if constexpr (std::is_same_v<Tag, typename G::comment_long_tag>) {
            return CommentLongReducer{};
        } else if constexpr (std::is_same_v<Tag, typename G::ops_tag>) {
            return OpsReducer{ctx};
        } else if constexpr (std::is_same_v<Tag, typename G::lexer_tag>) {
            return LexerReducer{};
        }
    }
};

} // namespace lua
} // namespace ys
