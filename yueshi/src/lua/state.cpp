#include "lua/state.h"

#include <fstream>
#include <iostream>
#include <iterator>
#include <sstream>
#include <utility>

#include "lua/compile.h"
#include "lua/goto_check.h"

namespace ys
{
    namespace lua
    {
        State::State()
            : m_out(&std::cout), m_eval(m_heap, *m_out) {}

        std::optional<AstDocument> State::parse_source(const std::string& source,
                                                       std::vector<std::string>& errors)
        {
            auto pr = compile_source(source);
            errors = std::move(pr.errors);
            return std::move(pr.ast);
        }

        ValueVec State::run_string(const std::string& source)
        {
            if (m_eval.exec_backend() == ExecBackend::Bytecode) {
                std::string name = source.size() <= 40
                    ? source : source.substr(0, 40);
                std::string err;
                Closure* clo = m_eval.try_compile_bytecode_closure(
                    source, name, std::nullopt, err);
                if (!clo) {
                    LuaError le(err, 0);
                    le.position(err);
                    throw le;
                }
                m_eval.set_debug_source(source, name);
                LuaValue fv = LuaValue::closure(clo);
                Evaluator::RootGuard pin(m_eval, fv);
                return m_eval.call_value(fv, {}, 0);
            }

            std::vector<std::string> errors;
            auto ast = parse_source(source, errors);
            if (!ast)
                throw LuaError("syntax error before evaluation", 0);
            check_goto_scopes(*ast, source);
            // Source name for debug.getinfo: a short preview of the source,
            // matching reference Lua's [string "..."] convention.
            std::string name = source.size() <= 40
                ? source : source.substr(0, 40);
            m_eval.set_debug_source(source, name);
            return m_eval.run(std::move(*ast));
        }

        // Read a whole file into a string.
        static std::string slurp(const std::string& path)
        {
            std::ifstream is(path, std::ios::binary);
            return std::string{std::istreambuf_iterator<char>{is}, {}};
        }

        bool State::run_file(const std::string& path)
        {
            std::string source = slurp(path);
            if (m_eval.exec_backend() == ExecBackend::Bytecode) {
                std::string err;
                Closure* clo = m_eval.try_compile_bytecode_closure(
                    source, "@" + path, std::nullopt, err);
                if (!clo) {
                    *m_out << err << "\n";
                    return false;
                }
                m_eval.set_debug_source(source, "@" + path);
                LuaValue fv = LuaValue::closure(clo);
                Evaluator::RootGuard pin(m_eval, fv);
                try {
                    m_eval.call_value(fv, {}, 0);
                    return true;
                } catch (const LuaError& e) {
                    *m_out << "lua: " << m_eval.format_runtime_error(e) << "\n";
                    return false;
                }
            }

            std::vector<std::string> errors;
            auto ast = parse_source(source, errors);

            if (!errors.empty()) {
                for (const auto& e : errors) *m_out << e << "\n";
                return false;
            }
            if (!ast) {
                *m_out << path << ": parse failed\n";
                return false;
            }
            try {
                check_goto_scopes(*ast, source);
                m_eval.set_debug_source(source, "@" + path);
                m_eval.run(std::move(*ast));
                return true;
            }
            catch (const LuaError& e) {
                *m_out << "lua: " << e.what() << "\n";
                return false;
            }
        }

    } // namespace lua
} // namespace ys
