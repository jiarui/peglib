#include "lua/bytecode_backend.h"
#include "lua/bytecode_compiler.h"
#include "lua/parser.h"

#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include "lua/heap.h"
#include "lua/vm.h"
#include "peglib/context.h"

namespace ys
{
    namespace lua
    {
        namespace
        {
            bool verify_recursive(const Prototype* p, std::string& err)
            {
                if (!p) {
                    err = "null prototype in tree";
                    return false;
                }
                if (!verify(*p, err)) return false;
                for (const Prototype* ch : p->children)
                    if (!verify_recursive(ch, err)) return false;
                return true;
            }
        } // namespace

        template<class Diag>
        BytecodeCompileResult compile_bytecode(Heap& heap, std::string source,
                                              std::string chunkname, bool capture)
        {
            (void)capture;
            // Lowering builds Prototype*/String* graphs in raw builder structs
            // (linked bottom-up only at the end). Keep the documented
            // no-GC-during-compile contract even under YUESHI_GC_STRESS.
            Heap::GcSuppressGuard gc_suppress(heap);
            BytecodeCompileResult result;
            bool lex_failed = false;
            std::vector<std::string> lex_errors;
            TokenStream stream;
            {
                BasicTokenizer<Diag> tok{source, LexerMode::capture};
                tok.set_chunkname(chunkname);
                stream = tok.tokenize_stream();
                for (std::size_t i = 0; i + 1 < stream.size(); ++i) {
                    if (stream[i].id == -1) lex_failed = true;
                }
                if (lex_failed) {
                    if (auto le = tok.take_error()) lex_errors.push_back(*le);
                }
            }

            using G = BytecodeBackend::Grammar;
            using Tag = typename G::chunk_tag;
            using FastCtx = peg::Context<StreamToken, ParserUser, peg::diag_none>;

            FastCtx fast{stream.tokens(), ParserUser{&stream.store(), nullptr}};
            using Capture = std::conditional_t<
                peg::detail::capture_cut_free_v<G, Tag>,
                peg::detail::CaptureContext<FastCtx, true, peg::detail::CaptureCutFree>,
                peg::detail::CaptureContext<FastCtx, true>>;

            Capture cap{fast};
            const auto r = peg::detail::run_capture<G, Tag>(cap);
            const bool full_ok = r.success && !lex_failed &&
                                 !(fast.mark() + 1 < stream.size());
            if (!full_ok) {
                fast.clear_memo();
                result.errors = std::move(lex_errors);
                BasicParser<Diag> p{std::move(stream)};
                p.set_chunkname(chunkname);
                (void)p.parse(ParserMode::capture);
                for (auto& e : p.take_errors())
                    result.errors.push_back(std::move(e));
                return result;
            }

            LoweringContext lc;
            lc.heap = &heap;
            lc.chunkname = chunkname;
            lc.in = &fast;
            lc.token_lines.resize(stream.size(), 1);
            {
                std::uint32_t line = 1;
                std::size_t byte_pos = 0;
                for (std::size_t i = 0; i < stream.size(); ++i) {
                    std::size_t st = stream[i].start;
                    if (st > source.size()) st = source.size();
                    while (byte_pos < st) {
                        if (source[byte_pos] == '\n') ++line;
                        ++byte_pos;
                    }
                    lc.token_lines[i] = line;
                }
            }

            lc.push_function(false);
            FunctionState& root_fs = lc.fs();
            root_fs.proto.set_vararg(true);
            root_fs.proto.set_param_count(0);
            root_fs.params_bound = true;
            const std::uint32_t env_name_idx = root_fs.proto.add_string(heap, "_ENV");
            root_fs.proto.add_upvalue({env_name_idx, 0, false, false});

            BytecodeBackend backend{lc};
            auto record_std_error = [&](const char* msg) {
                const std::size_t off = lc.cur_byte_off;
                std::size_t ln = 1;
                for (std::size_t i = 0; i < off && i < source.size(); ++i)
                    if (source[i] == '\n') ++ln;
                result.errors.push_back(chunkname + ":" + std::to_string(ln) + ": " + msg);
                result.proto = nullptr;
                result.closure = nullptr;
            };
            try {
                peg::detail::EventCursor cursor{cap.log};
                SemValue folded = peg::fold_semantic_rule<G, Tag>(
                    backend, fast, cap.log, cursor);
                (void)folded;
                peg::detail::sem_expect_cursor(cursor.index(), r.capture);
            } catch (const LuaError& e) {
                fast.clear_memo();
                std::string msg = e.what();
                if (!e.from_error()) {
                    std::string src = e.has_position() ? e.position() : std::string{};
                    if (src.empty()) {
                        std::size_t ln = 1;
                        for (std::size_t i = 0; i < e.offset() && i < source.size(); ++i)
                            if (source[i] == '\n') ++ln;
                        msg = chunkname + ":" + std::to_string(ln) + ": " + msg;
                    }
                }
                result.errors.push_back(std::move(msg));
                result.proto = nullptr;
                result.closure = nullptr;
                return result;
            } catch (const std::invalid_argument& e) {
                fast.clear_memo();
                record_std_error(e.what());
                return result;
            } catch (const std::length_error& e) {
                fast.clear_memo();
                record_std_error(e.what());
                return result;
            } catch (const std::out_of_range& e) {
                fast.clear_memo();
                record_std_error(e.what());
                return result;
            } catch (...) {
                fast.clear_memo();
                throw;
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
        BytecodeCompileResult compile_bytecode(Evaluator& ev, std::string source,
                                              std::string chunkname, bool capture)
        {
            auto result = compile_bytecode<Diag>(ev.heap(), std::move(source),
                                                std::move(chunkname), capture);
            if (result.proto) result.closure = make_root_closure(ev, result.proto);
            return result;
        }

        template BytecodeCompileResult compile_bytecode<peg::diag_full>(
            Heap&, std::string, std::string, bool);
        template BytecodeCompileResult compile_bytecode<peg::diag_single>(
            Heap&, std::string, std::string, bool);
        template BytecodeCompileResult compile_bytecode<peg::diag_full>(
            Evaluator&, std::string, std::string, bool);
        template BytecodeCompileResult compile_bytecode<peg::diag_single>(
            Evaluator&, std::string, std::string, bool);

    } // namespace lua
} // namespace ys
