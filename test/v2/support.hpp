// Shared helpers for the v2 engine tests: an RAII temp file and tree
// comparison / dump helpers.
#pragma once
#include "peglib/v2/peglib.h"

#include <cstdio>
#include <fstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace v2test
{

// RAII temp file: created under PEGLIB_TEST_DATA_DIR and removed on
// destruction, so a REQUIRE that aborts the case (doctest unwinds the stack)
// does not leave a file behind.
struct TmpFile
{
    std::string path;

    explicit TmpFile(std::string_view name)
        : path{std::string(PEGLIB_TEST_DATA_DIR) + "/" + std::string{name}}
    {}
    TmpFile(std::string_view name, std::string_view content) : TmpFile{name} { write(content); }
    ~TmpFile()
    {
        if (!path.empty()) {
            std::remove(path.c_str());
        }
    }
    TmpFile(const TmpFile&) = delete;
    TmpFile& operator=(const TmpFile&) = delete;

    void write(std::string_view content) const
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("TmpFile: cannot open " + path);
        }
        out.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
};

// Structural equality of two trees: rule numbers, flags, offsets, winning
// branch, and recursively the children.
inline bool trees_equal(const peg::TreeNode* a, const peg::TreeNode* b)
{
    if (a == nullptr || b == nullptr) {
        return a == b;
    }
    if (a->tag != b->tag || a->flags != b->flags || a->start != b->start || a->end != b->end ||
        a->alt_winner != b->alt_winner || a->children.size() != b->children.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a->children.size(); ++i) {
        if (!trees_equal(a->children[i], b->children[i])) {
            return false;
        }
    }
    return true;
}

// One-line dump for failure messages:
//   name[start,end){child,...}
// Combinator nodes carry no kind, so they print as alt#winner or plain _.
inline std::string tree_to_string(const peg::TreeNode* n)
{
    if (n == nullptr) {
        return "null";
    }
    std::string out;
    if (n->tag == peg::combinator_tag) {
        out = n->alt_winner != static_cast<std::size_t>(-1) ? "alt#" + std::to_string(n->alt_winner)
                                                            : std::string{"_"};
    } else {
        out = std::string{peg::rule_name(n->tag)};
    }
    out += "[" + std::to_string(n->start) + "," + std::to_string(n->end) + ")";
    if (n->recovered()) {
        out += "recovered";
    }
    if (!n->children.empty()) {
        out += "{";
        bool first = true;
        for (const peg::TreeNode* c : n->children) {
            if (!first) {
                out += ",";
            }
            first = false;
            out += tree_to_string(c);
        }
        out += "}";
    }
    return out;
}

// The rule number of rule `tag` in grammar G for this Context type.
template<class G, class Tag, class Ctx = peg::Context<char>>
std::uint32_t rule_tag()
{
    return peg::detail::rule_entity<G, Tag, Ctx>().tag();
}

// Does f() throw E? (doctest's CHECK_THROWS_AS evaluates its expression as a
// statement, which discards a [[nodiscard]] result - an error under /WX.)
template<class E, class F>
bool throws(F&& f)
{
    try {
        std::forward<F>(f)();
    } catch (const E&) {
        return true;
    }
    return false;
}

// One parse through grammar G, over a copy of `input` - with everything the
// tree needs to stay alive: the Context owns the nodes, so it lives in the
// same object as the tree pointer. (A helper that returned only the tree
// would hand out a pointer into a destroyed Context.)
template<class G>
struct Parsed
{
    std::string in;
    peg::Context<char> ctx;
    peg::TreeNode* t = nullptr;
    std::size_t pos = 0;

    template<class Tag>
    Parsed(peg::rule_ref<Tag> rule, std::string_view input) : in{input}, ctx{in}
    {
        t = G::parse_tree(rule, ctx);
        pos = ctx.mark();
    }
    Parsed(const Parsed&) = delete;
    Parsed& operator=(const Parsed&) = delete;
};

} // namespace v2test
