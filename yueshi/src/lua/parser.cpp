#include "lua/parser.h"
#include "lua/parser_grammar.h"
#include <sstream>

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

// Build a human-readable "expected ..." suffix from a Diagnostic's expected
// set, without requiring a SourceMap (the Parser only has tokens).
static std::string diagnostic_text(const peg::Diagnostic& d)
{
    std::ostringstream os;
    const auto& exp = d.expected();
    if (exp.empty()) {
        os << "unexpected input";
    } else {
        os << "expected ";
        bool first = true;
        for (const auto& item : exp) {
            if (!first) os << " or ";
            first = false;
            os << item.text;
        }
    }
    return os.str();
}
} // namespace ys::lua

// ---------------------------------------------------------------------------
// Parser implementation
// ---------------------------------------------------------------------------

TokenStream Parser::make_compat_stream(std::vector<Token> tokens)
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

Parser::Parser(std::vector<Token> tokens)
    : m_stream(make_compat_stream(std::move(tokens)))
    , m_context(m_stream.tokens(), ParserUser{&m_stream.store(), nullptr})
{
}

Parser::Parser(TokenStream stream)
    : m_stream(std::move(stream))
    , m_context(m_stream.tokens(), ParserUser{&m_stream.store(), nullptr})
{
    m_source = m_stream.store().source;
}

std::optional<AstDocument> Parser::parse(ParserMode mode)
{
    AstDocument document{m_stream.shared_store()};
    m_context.user().doc = &document;
    auto ast = mode == ParserMode::capture
                   ? parserconv::LuaParser::parse_ast_capture(parserconv::LuaParser::chunk,
                                                               m_context)
                   : parserconv::LuaParser::parse_ast(parserconv::LuaParser::chunk, m_context);
    m_consumed = m_context.mark();
#ifdef YS_PARSER_DEBUG
    std::cerr << "[parser] parse_ast: ast=" << (ast ? "has_value" : "nullopt")
              << " consumed=" << m_consumed << " ntokens=" << m_stream.size() << "\n";
#endif
    if (!ast || m_consumed + 1 < m_stream.size()) {
        // Did not reach the EOS sentinel: the block did not cover the input.
        return std::nullopt;
    }
    document.set_root(*ast);
    return std::move(document);
}

std::vector<std::string> Parser::take_errors()
{
    std::vector<std::string> out;
    // Convert a byte offset to a 1-based line number via m_source.
    auto line_of = [this](std::size_t byte) -> std::size_t {
        std::size_t line = 1;
        for (std::size_t i = 0; i < byte && i < m_source.size(); ++i)
            if (m_source[i] == '\n') ++line;
        return line;
    };
    // Render the token text at an index for the "near '<token>'" suffix.
    auto token_text = [this](std::size_t tok_idx) -> std::string {
        if (tok_idx < m_stream.size()) {
            const StreamToken& t = m_stream[tok_idx];
            if (!m_source.empty() && t.start < m_source.size()) {
                std::size_t end = t.end;
                if (end > m_source.size()) end = m_source.size();
                return std::string(m_source.substr(t.start, end - t.start));
            }
        }
        return "<eof>";
    };
    auto emit = [&](std::size_t tok_idx, const std::string& text) {
        std::size_t byte = (tok_idx < m_stream.size()) ? m_stream[tok_idx].start : 0;
        return m_chunkname + ":" + std::to_string(line_of(byte)) + ": " +
               text + " near '" + token_text(tok_idx) + "'";
    };
    // Furthest-failure channel (single). Suppress failures that did not reach
    // beyond what the successful parse consumed — those are normal PEG
    // backtracking at a block/statement boundary (the closing keyword or EOS).
    if (auto d = m_context.take_error()) {
        if (d->position() > m_consumed) {
            out.push_back(emit(d->position(), diagnostic_text(*d)));
        }
    }
    // Recovery-point channel (multi).
    for (auto& d : m_context.take_diagnostics()) {
        out.push_back(emit(d.position(), diagnostic_text(d)));
    }
    return out;
}

