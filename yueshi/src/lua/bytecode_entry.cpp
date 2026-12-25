#include "peglib/parse.h"

#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "lua/bytecode_backend.h"
#include "lua/bytecode_compiler.h"
#include "lua/heap.h"
#include "lua/parser.h"
#include "lua/vm.h"

namespace ys
{
namespace lua
{
namespace
{
using FastCtx = peg::Context<StreamToken, ParserUser, peg::diag_none>;

bool verify_recursive(const Prototype* p, std::string& err)
{
    if (!p) {
        err = "null prototype in tree";
        return false;
    }
    if (!verify(*p, err))
        return false;
    for (const Prototype* ch : p->children)
        if (!verify_recursive(ch, err))
            return false;
    return true;
}

void init_lowering(LoweringContext& lc,
                   Heap& heap,
                   FastCtx& fast,
                   const TokenStream& stream,
                   const std::string& chunkname,
                   const std::string& source)
{
    lc.heap = &heap;
    lc.chunkname = chunkname;
    lc.in = &fast;
    lc.token_lines.resize(stream.size(), 1);
    std::uint32_t line = 1;
    std::size_t byte_pos = 0;
    for (std::size_t i = 0; i < stream.size(); ++i) {
        std::size_t st = stream[i].start;
        if (st > source.size())
            st = source.size();
        while (byte_pos < st) {
            if (source[byte_pos] == '\n')
                ++line;
            ++byte_pos;
        }
        lc.token_lines[i] = line;
    }

    lc.push_function(false);
    FunctionState& root_fs = lc.fs();
    root_fs.proto.set_vararg(true);
    root_fs.proto.set_param_count(0);
    root_fs.params_bound = true;
    const std::uint32_t env_name_idx = root_fs.proto.add_string(heap, "_ENV");
    root_fs.proto.add_upvalue({env_name_idx, 0, false, false});
}
} // namespace

template<class Diag>
BytecodeCompileResult compile_bytecode(Heap& heap, std::string source, std::string chunkname)
{
    // Lowering builds Prototype*/String* graphs in raw builder structs
    // (linked bottom-up only at the end). Keep the documented
    // no-GC-during-compile contract even under YUESHI_GC_STRESS.
    Heap::GcSuppressGuard gc_suppress(heap);
    BytecodeCompileResult result;
    bool lex_failed = false;
    std::vector<std::string> lex_errors;
    TokenStream stream;
    {
        BasicTokenizer<Diag> tok{source};
        tok.set_chunkname(chunkname);
        stream = tok.tokenize_stream();
        for (std::size_t i = 0; i + 1 < stream.size(); ++i) {
            if (stream[i].id == -1)
                lex_failed = true;
        }
        if (lex_failed) {
            if (auto le = tok.take_error())
                lex_errors.push_back(*le);
        }
    }

    FastCtx fast{stream.tokens(), ParserUser{&stream.store(), nullptr}};
    auto parsed = parserconv::LuaParser::parse(fast);
    const bool full_ok = parsed && !lex_failed && !(fast.mark() + 1 < stream.size());
    if (!full_ok) {
        result.errors = std::move(lex_errors);
        peg::Context<StreamToken, ParserUser, Diag> dctx{stream.tokens(),
                                                         ParserUser{&stream.store(), nullptr}};
        (void)parserconv::LuaParser::recognize(dctx);
        const std::size_t consumed = dctx.mark();
        if (auto d = dctx.take_error()) {
            if (d->position() > consumed) {
                result.errors.push_back(format_chunk_error(
                    stream, source, chunkname, d->position(), parser_diagnostic_text(*d)));
            }
        }
        return result;
    }

    LoweringContext lc;
    init_lowering(lc, heap, fast, stream, chunkname, source);
    BytecodeBackend backend{lc};
    auto record_std_error = [&](const char* msg) {
        const std::size_t off = lc.cur_byte_off;
        std::size_t ln = 1;
        for (std::size_t i = 0; i < off && i < source.size(); ++i)
            if (source[i] == '\n')
                ++ln;
        result.errors.push_back(chunkname + ":" + std::to_string(ln) + ": " + msg);
        result.proto = nullptr;
        result.closure = nullptr;
    };
    try {
        (void)parsed.reduce(backend);
    } catch (const LuaError& e) {
        std::string msg = e.what();
        if (!e.from_error()) {
            std::string src = e.has_position() ? e.position() : std::string{};
            if (src.empty()) {
                std::size_t ln = 1;
                for (std::size_t i = 0; i < e.offset() && i < source.size(); ++i)
                    if (source[i] == '\n')
                        ++ln;
                msg = chunkname + ":" + std::to_string(ln) + ": " + msg;
            }
        }
        result.errors.push_back(std::move(msg));
        result.proto = nullptr;
        result.closure = nullptr;
        return result;
    } catch (const std::invalid_argument& e) {
        record_std_error(e.what());
        return result;
    } catch (const std::length_error& e) {
        record_std_error(e.what());
        return result;
    } catch (const std::out_of_range& e) {
        record_std_error(e.what());
        return result;
    }

    Prototype* root = lc.built_root;
    if (!root) {
        result.errors.push_back("internal error: root prototype was not built");
        return result;
    }
    std::string verify_err;
    if (!verify_recursive(root, verify_err)) {
        result.errors.push_back("internal bytecode verification failed: " + verify_err);
        return result;
    }
    result.proto = root;
    result.closure = nullptr; // bound via Evaluator overload or make_root_closure
    return result;
}

template<class Diag>
BytecodeCompileResult compile_bytecode(Evaluator& ev, std::string source, std::string chunkname)
{
    auto result = compile_bytecode<Diag>(ev.heap(), std::move(source), std::move(chunkname));
    if (result.proto)
        result.closure = make_root_closure(ev, result.proto);
    return result;
}

template BytecodeCompileResult compile_bytecode<peg::diag_full>(Heap&, std::string, std::string);
template BytecodeCompileResult compile_bytecode<peg::diag_single>(Heap&, std::string, std::string);
template BytecodeCompileResult
compile_bytecode<peg::diag_full>(Evaluator&, std::string, std::string);
template BytecodeCompileResult
compile_bytecode<peg::diag_single>(Evaluator&, std::string, std::string);

} // namespace lua
} // namespace ys
