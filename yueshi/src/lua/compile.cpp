#include "lua/compile.h"

#include <utility>

#include "lua/lex.h"
#include "lua/parser.h"

namespace ys
{
    namespace lua
    {
        ParseResult compile_source(std::string source,
                                   std::string chunkname,
                                   ParserMode mode)
        {
            ParseResult result;
            // Keep a view of the source BEFORE the move: the Parser needs it
            // to resolve token byte-offsets to line numbers and to extract the
            // "near '<token>'" text for error messages.
            std::string_view src_view = source;

            std::vector<Token> tokens;
            bool lex_failed = false;
            {
                Tokenizer tok{source, mode == ParserMode::capture ? LexerMode::capture
                                                                  : LexerMode::tree};
                tok.set_chunkname(chunkname);
                tokens = tok.tokenize();

                // A lex error is signalled by a sentinel token with id == -1
                // sitting just before the EOS token. Only then is the furthest-
                // failure diagnostic meaningful (peglib's take_error can return a
                // spurious "expected ..." from normal end-of-stream backtracking on
                // a CLEAN lex, which must not be reported as an error).
                for (std::size_t i = 0; i + 1 < tokens.size(); ++i)
                    if (tokens[i].id == -1) lex_failed = true;
                if (lex_failed)
                    if (auto le = tok.take_error())
                        result.errors.push_back(*le);
            }

            Parser p{std::move(tokens)};
            p.set_chunkname(chunkname);
            p.set_source(src_view);
            result.ast = p.parse(mode);
            for (auto& e : p.take_errors())
                result.errors.push_back(std::move(e));

            if (lex_failed) result.ast = std::nullopt;
            return result;
        }
    } // namespace lua
} // namespace ys
