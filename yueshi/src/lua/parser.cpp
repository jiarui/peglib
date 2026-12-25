#include "lua/parser.h"

#include <sstream>
#include <utility>

#include "lua/parser_actions.h"

using namespace peg;
using namespace ys::lua;

// ADL hook so peglib diagnostics can render an owned Token's type name.
namespace ys::lua
{
std::string to_display(const Token& t)
{
    std::ostringstream os;
    os << t;
    return os.str();
}

std::string parser_diagnostic_text(const peg::Diagnostic& d)
{
    std::ostringstream os;
    const auto& exp = d.expected();
    if (exp.empty()) {
        os << "unexpected input";
    } else {
        os << "expected ";
        bool first = true;
        for (const auto& item : exp) {
            if (!first)
                os << " or ";
            first = false;
            os << item.text;
        }
    }
    return os.str();
}

std::string format_chunk_error(const TokenStream& stream,
                               std::string_view source,
                               std::string_view chunkname,
                               std::size_t tok_idx,
                               const std::string& text)
{
    auto line_of = [&](std::size_t byte) -> std::size_t {
        std::size_t line = 1;
        for (std::size_t i = 0; i < byte && i < source.size(); ++i)
            if (source[i] == '\n')
                ++line;
        return line;
    };
    auto token_text = [&](std::size_t index) -> std::string {
        if (index < stream.size()) {
            const StreamToken& t = stream[index];
            if (!source.empty() && t.start < source.size()) {
                std::size_t end = t.end;
                if (end > source.size())
                    end = source.size();
                return std::string(source.substr(t.start, end - t.start));
            }
        }
        return "<eof>";
    };
    const std::size_t byte = (tok_idx < stream.size()) ? stream[tok_idx].start : 0;
    std::string out{chunkname};
    out += ":";
    out += std::to_string(line_of(byte));
    out += ": ";
    out += text;
    out += " near '";
    out += token_text(tok_idx);
    out += "'";
    return out;
}
} // namespace ys::lua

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

template<class Diag>
std::optional<AstDocument> BasicParser<Diag>::parse()
{
    m_consumed = 0;
    m_context.reset(0);
    AstDocument document{m_stream.shared_store()};
    m_context.user().doc = &document;
    struct DocGuard
    {
        ParserUser& user;
        ~DocGuard() { user.doc = nullptr; }
    } doc_guard{m_context.user()};
    try {
        BasicLuaAstActions actions{m_context};
        auto ast = parserconv::LuaParser::parse(m_context, actions);
        m_consumed = m_context.mark();
        if (!ast || m_consumed + 1 < m_stream.size()) {
            // Did not reach the EOS sentinel: the block did not cover the input.
            return std::nullopt;
        }
        document.set_root(*ast);
        return std::move(document);
    } catch (...) {
        m_consumed = 0;
        m_context.rec_reset_summaries();
        throw;
    }
}

template<class Diag>
std::vector<std::string> BasicParser<Diag>::take_errors()
{
    std::vector<std::string> out;
    if (auto d = m_context.take_error()) {
        // Suppress failures that did not reach beyond what the successful parse
        // consumed — normal PEG backtracking at a block/statement boundary.
        if (d->position() > m_consumed) {
            out.push_back(format_chunk_error(
                m_stream, m_source, m_chunkname, d->position(), parser_diagnostic_text(*d)));
        }
    }
    return out;
}

template class ys::lua::BasicParser<peg::diag_full>;
template class ys::lua::BasicParser<peg::diag_single>;
