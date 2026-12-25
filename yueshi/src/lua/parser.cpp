#include "lua/parser.h"

#include <sstream>
#include <utility>

#include "lua/parser_actions.h"

using namespace peg;
using namespace ys::lua;

namespace ys::lua
{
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

template<class Diag>
std::vector<std::string> collect_parser_syntax_errors(
    peg::Context<StreamToken, ParserUser, Diag>& ctx, const TokenStream& stream,
    std::string_view chunkname, std::size_t consumed)
{
    std::vector<std::string> out;
    if (auto d = ctx.take_error()) {
        out.push_back(format_chunk_error(
            stream, stream.store().source, chunkname, d->position(), parser_diagnostic_text(*d)));
    } else {
        out.push_back(format_chunk_error(
            stream, stream.store().source, chunkname, consumed, "syntax error"));
    }
    return out;
}
} // namespace ys::lua

template<class Diag>
std::optional<AstDocument> BasicParser<Diag>::parse()
{
    m_consumed = 0;
    m_last_failed = false;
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
        m_last_failed = !ast || (m_consumed + 1 < m_stream.size());
        if (m_last_failed) {
            // Rule failed, or did not reach the EOS sentinel.
            return std::nullopt;
        }
        document.set_root(*ast);
        return std::move(document);
    } catch (...) {
        m_consumed = 0;
        m_last_failed = false;
        m_context.rec_reset_summaries();
        throw;
    }
}

template<class Diag>
std::vector<std::string> BasicParser<Diag>::take_errors()
{
    if (!m_last_failed) {
        return {};
    }
    return collect_parser_syntax_errors(m_context, m_stream, m_chunkname, m_consumed);
}

template class ys::lua::BasicParser<peg::diag_full>;
template class ys::lua::BasicParser<peg::diag_single>;
template std::vector<std::string>
ys::lua::collect_parser_syntax_errors<peg::diag_full>(peg::Context<StreamToken, ParserUser, peg::diag_full>&,
                                                      const TokenStream&, std::string_view, std::size_t);
template std::vector<std::string>
ys::lua::collect_parser_syntax_errors<peg::diag_single>(peg::Context<StreamToken, ParserUser, peg::diag_single>&,
                                                        const TokenStream&, std::string_view, std::size_t);
