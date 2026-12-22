#pragma once

// Shared lex+parse entry point. Used by State (production) and by the
// load()/dofile() builtins (which need to compile source strings at runtime).
// Extracting this into a free function avoids giving the Evaluator a
// back-pointer to State.

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "lua/ast.h"
#include "lua/lex.h"
#include "lua/parser.h"

namespace ys
{
    namespace lua
    {
        struct ParseResult {
            std::optional<AstDocument> ast;
            std::vector<std::string> errors;
            // Convenience: did the compile succeed?
            explicit operator bool() const noexcept { return ast.has_value(); }
        };

        // Lex + parse a source string. The returned AstDocument owns the AST
        // node arena and shares the source/decoded TextStore. On failure,
        // `errors` holds the diagnostic strings and `ast` is std::nullopt.
        // `chunkname` is the source name used in error messages. `Diag` is the
        // requested diagnostic policy of both stages; capture uses a diag_none
        // success path and recomputes that policy on failure without replaying
        // actions. The full and single policies are instantiated in compile.cpp
        // and compile_single.cpp, respectively.
        template<class Diag = peg::diag_full>
        ParseResult compile_source(std::string source,
                                   std::string chunkname = "input",
                                   ParserMode mode = ParserMode::tree)
        {
            ParseResult result;
            bool lex_failed = false;
            TokenStream stream;
            {
                BasicTokenizer<Diag> tok{std::move(source), mode == ParserMode::capture
                                                            ? LexerMode::capture
                                                            : LexerMode::tree};
                tok.set_chunkname(chunkname);
                stream = tok.tokenize_stream();

                // A lex error is signalled by a sentinel token with id == -1
                // sitting just before the EOS token. Only then is the furthest-
                // failure diagnostic meaningful (peglib's take_error can return a
                // spurious "expected ..." from normal end-of-stream backtracking on a
                // CLEAN lex, which must not be reported as an error).
                for (std::size_t i = 0; i + 1 < stream.size(); ++i)
                    if (stream[i].id == -1) lex_failed = true;
                if (lex_failed)
                    if (auto le = tok.take_error())
                        result.errors.push_back(*le);
            }

            BasicParser<Diag> p{std::move(stream)};
            p.set_chunkname(chunkname);
            result.ast = p.parse(mode);
            for (auto& e : p.take_errors())
                result.errors.push_back(std::move(e));

            if (lex_failed) result.ast = std::nullopt;
            return result;
        }

        extern template ParseResult compile_source(std::string, std::string, ParserMode);
        extern template ParseResult compile_source<peg::diag_single>(
            std::string, std::string, ParserMode);
    } // namespace lua
}
