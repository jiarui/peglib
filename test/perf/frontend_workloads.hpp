#pragma once

#include <algorithm>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace peglib_bench::frontend
{

inline void require(bool condition, std::string_view message)
{
    if (!condition) {
        throw std::runtime_error{std::string{message}};
    }
}

struct Workload
{
    std::string name;
    std::string source;
    bool succeeds{true};
};

inline std::string read_file(const std::filesystem::path& path)
{
    std::ifstream input{path, std::ios::binary};
    require(input.good(), "cannot open " + path.string());
    return {std::istreambuf_iterator<char>{input}, {}};
}

inline std::vector<Workload> corpus(const std::filesystem::path& directory)
{
    std::vector<std::filesystem::path> paths;
    for (const auto& entry : std::filesystem::directory_iterator{directory}) {
        if (entry.path().extension() == ".lua") {
            paths.push_back(entry.path());
        }
    }
    std::sort(paths.begin(), paths.end());
    require(!paths.empty(), "no .lua files under " + directory.string());
    std::vector<Workload> result;
    for (const auto& path : paths) {
        result.push_back({path.filename().string(), read_file(path)});
    }
    return result;
}

inline std::vector<Workload> select_workload(std::vector<Workload> items, std::string_view name)
{
    if (name.empty()) {
        return items;
    }
    for (auto& item : items) {
        if (item.name == name) {
            std::vector<Workload> selected;
            selected.push_back(std::move(item));
            return selected;
        }
    }
    require(false, "no applicable workload named " + std::string{name});
    return {};
}

inline std::string lexical_input()
{
    std::string source;
    for (int i = 0; i < 128; ++i) {
        const auto id = std::to_string(i);
        source += "local identifier_" + id + " = 0x1.fp3 + 1234567890\n";
        source += "local text_" + id + " = \"abcdefghijklmnopqrstuvwxyz0123456789\\n\\x41\"\n";
        source += "local long_" + id + " = [==[" + std::string(384, 'x') + "]==]\n";
        source += "-- a line comment with spaces, punctuation and 1234567890\n";
        source += "identifier_" + id + " = identifier_" + id + "\n";
    }
    return source;
}

inline std::string expression_input()
{
    std::string source;
    for (int i = 0; i < 32; ++i) {
        source += "local value_" + std::to_string(i) + " = ";
        for (int j = 0; j < 128; ++j) {
            if (j) {
                source += (j % 3 == 0) ? " + " : (j % 3 == 1) ? " * " : " .. ";
            }
            source += "name" + std::to_string(j);
        }
        source += '\n';
    }
    source += "return value0\n";
    return source;
}

inline std::string statement_input()
{
    std::string source;
    for (int i = 0; i < 512; ++i) {
        const auto id = std::to_string(i);
        source += "object_" + id + ".field[index_" + id + "] = alpha + beta * gamma\n";
        source += "object_" + id + ":method(alpha, {key = 'value'}, 42)\n";
    }
    return source;
}

inline std::string list_input()
{
    std::string source;
    for (int i = 0; i < 32; ++i) {
        source += "local function target";
        source += std::to_string(i);
        source += "(";
        for (int j = 0; j < 64; ++j) {
            if (j) source += ", ";
            source += "parameter_" + std::to_string(j);
        }
        source += ")\nreturn target" + std::to_string(i) + "(";
        for (int j = 0; j < 64; ++j) {
            if (j) source += ", ";
            source += "parameter_" + std::to_string(j);
        }
        source += ")\nend\nlocal table_" + std::to_string(i) + " = {";
        for (int j = 0; j < 64; ++j) {
            if (j) source += ", ";
            if (j % 2 == 0) {
                source += "parameter_" + std::to_string(j);
            } else {
                source += "key_" + std::to_string(j) + " = parameter_" + std::to_string(j);
            }
        }
        source += "}\n";
    }
    return source;
}

inline std::string numeral_input()
{
    static constexpr std::string_view forms[] = {
        "0", "42", ".5", "1.", "1.25", "1e+2", "2E-3", "0xFF",
        "0X.8p+2", "0x.0p-3", "0x1.fp3", "1234567890", "7e0", "0xA23p-4",
        "3.1415926535", "0XDEADBEEF"};
    std::string source;
    for (int i = 0; i < 128; ++i) {
        source += "local number_" + std::to_string(i) + " = ";
        for (std::size_t j = 0; j < std::size(forms); ++j) {
            if (j) source += " + ";
            source += forms[j];
        }
        source += '\n';
    }
    return source;
}

inline std::vector<Workload> micro()
{
    std::string syntax_error;
    for (int i = 0; i < 128; ++i) {
        syntax_error += "local value_" + std::to_string(i) + " = " + std::to_string(i) + "\n";
    }
    syntax_error += "local = 1\n";
    return {{"lex-scan", lexical_input()},
            {"expr-dense", expression_input()},
            {"stat-dispatch", statement_input()},
            {"list-dense", list_input()},
            {"numeral-dense", numeral_input()},
            {"error-syntax", std::move(syntax_error), false},
            {"error-lex", "local before = 1\nlocal text = \"unterminated", false}};
}

} // namespace peglib_bench::frontend
