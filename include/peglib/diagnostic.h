// Diagnostics: the "expected" set recorded at the furthest failure position,
// Diagnostic (a value object), and the ParseError exception type.
#pragma once

#include <algorithm>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <initializer_list>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{

class SourceMap;

enum class ExpectedKind
{
    RuleLabel, // from PEG_LABEL(name, text)
    RuleName,  // the rule's own name
    Literal,   // character/string literal
    Range,     // character range 'a'..'z' (and sets, comma-joined)
};

struct ExpectedItem
{
    ExpectedKind kind;
    std::string text; // already escaped for display

    bool operator==(const ExpectedItem& rhs_) const noexcept
    {
        return kind == rhs_.kind && text == rhs_.text;
    }
    bool operator<(const ExpectedItem& rhs_) const noexcept
    {
        if (kind != rhs_.kind)
            return kind < rhs_.kind;
        return text < rhs_.text;
    }
};

// Context's diagnostic policy: one expectation at the furthest position, the
// complete set, or no expectation recording. diag_none is an explicit
// recognition policy; it does not change parser control flow or semantic fold.
struct diag_single
{};
struct diag_full
{};
struct diag_none
{};

// What was expected, before it is worded. It is worded when a summary enters
// the public report; a rule's published summary holds these values.
namespace detail
{

enum class Form : std::uint8_t
{
    char1,      // n: the element, a byte zero-extended
    char_wide,  // n: the element, zero-extended
    range1,     // n, m: the bounds
    range_wide, // n, m: the bounds
    set,        // text[0..n): the elements, comma-joined
    literal,    // text[0..n): escaped as a string
    name,       // text[0..n): in angle brackets
    rule_name,  // text[0..n): as it is
    rule_label, // text[0..n): as it is
    owned       // text: a std::string the Context owns (a custom leaf's item)
};

struct Expectation
{
    ExpectedKind kind;
    Form form;
    std::uint32_t n = 0;
    std::uint32_t m = 0;
    const void* text = nullptr;

    [[nodiscard]] const std::string& owned_text() const noexcept
    {
        return *static_cast<const std::string*>(text);
    }

    // What a text names lives as long as the grammar (a leaf's own data, a
    // string literal), or is the Context's one copy of it (Form::owned): an
    // address compares it like any other field.
    friend bool operator==(const Expectation& a, const Expectation& b) noexcept
    {
        return a.kind == b.kind && a.form == b.form && a.n == b.n && a.m == b.m && a.text == b.text;
    }
    friend bool operator<(const Expectation& a, const Expectation& b) noexcept
    {
        if (a.kind != b.kind) {
            return a.kind < b.kind;
        }
        if (a.form != b.form) {
            return a.form < b.form;
        }
        if (a.n != b.n) {
            return a.n < b.n;
        }
        if (a.m != b.m) {
            return a.m < b.m;
        }
        return std::less<const void*>{}(a.text, b.text);
    }
};

// A set of expectations at one position: sorted and unique items. The Context
// interns each (base, item) extension, so summaries built through the same
// extension share it; equality is by items, not by object identity.
struct ExpectSet
{
    const ExpectSet* base = nullptr;
    std::uint32_t n = 0;
    std::vector<Expectation> items;

    [[nodiscard]] bool has(const Expectation& e) const noexcept
    {
        for (const Expectation& item : items) {
            if (item == e) {
                return true;
            }
        }
        return false;
    }
};

template<class Diag>
struct FailureSet;

template<>
struct FailureSet<diag_full>
{
    const ExpectSet* value = nullptr;

    [[nodiscard]] bool has() const noexcept { return value != nullptr; }
};

template<>
struct FailureSet<diag_single>
{
    // A kind outside ExpectedKind is the empty marker: char and range
    // expectations legitimately have no text pointer.
    Expectation value{static_cast<ExpectedKind>(-1), Form::char1};

    [[nodiscard]] bool has() const noexcept { return value.kind != static_cast<ExpectedKind>(-1); }
};

template<>
struct FailureSet<diag_none>
{
    [[nodiscard]] bool has() const noexcept { return false; }
};

} // namespace detail

// ===========================================================================
// ExpectedSet: the "expected" collection at the furthest failure position.
//
// A sorted, deduplicated std::vector rather than std::set. The set is small
// (typically a handful of items at one position), so the RB-tree node
// allocation + descent that std::set pays per insert is pure overhead here.
// Exposes the subset of std::set's interface actually used.
// ===========================================================================
class ExpectedSet
{
public:
    using value_type = ExpectedItem;
    using iterator = typename std::vector<ExpectedItem>::iterator;
    using const_iterator = typename std::vector<ExpectedItem>::const_iterator;

    ExpectedSet() = default;
    explicit ExpectedSet(std::vector<ExpectedItem> v_) : m_items{std::move(v_)} {}
    // initializer_list ctor: convenience for tests / explicit construction.
    // Sorts + dedups (callers may pass unsorted).
    ExpectedSet(std::initializer_list<ExpectedItem> il_) : m_items{il_}
    {
        std::sort(m_items.begin(), m_items.end());
        m_items.erase(std::unique(m_items.begin(), m_items.end()), m_items.end());
    }

    [[nodiscard]] bool empty() const noexcept { return m_items.empty(); }
    [[nodiscard]] std::size_t size() const noexcept { return m_items.size(); }
    void clear() noexcept { return m_items.clear(); }

    [[nodiscard]] iterator begin() noexcept { return m_items.begin(); }
    [[nodiscard]] iterator end() noexcept { return m_items.end(); }
    [[nodiscard]] const_iterator begin() const noexcept { return m_items.begin(); }
    [[nodiscard]] const_iterator end() const noexcept { return m_items.end(); }

    // Insert keeping sorted + deduped. Returns an iterator to the item (new or
    // existing) plus whether a new element was inserted, mirroring std::set.
    std::pair<iterator, bool> insert(ExpectedItem item_)
    {
        auto it_ = std::lower_bound(m_items.begin(), m_items.end(), item_);
        if (it_ != m_items.end() && *it_ == item_) {
            return {it_, false};
        }
        return {m_items.insert(it_, std::move(item_)), true};
    }

private:
    std::vector<ExpectedItem> m_items;
};

// ===========================================================================
// to_display: customization point for rendering an element for display in
// expected-set messages, as UTF-8 std::string (without surrounding quotes).
//
// Integral element type: char passes through byte-for-byte; wider integrals
// are UTF-8 encoded as a single codepoint.
//
// Non-integral element type (e.g. a downstream token type): the CPO looks up
// an ADL hook `std::string to_display(const T&)` in the value's namespace. If
// found, used verbatim; if not, the placeholder "<token>" is emitted.
// ===========================================================================
namespace detail
{
template<typename CharT>
    requires std::is_integral_v<CharT>
std::string integral_to_display(CharT c)
{
    if constexpr (sizeof(CharT) == 1) {
        return std::string{static_cast<char>(c)};
    } else {
        auto cp = static_cast<std::uint32_t>(c);
        std::string out;
        if (cp <= 0x7F) {
            out += static_cast<char>(cp);
        } else if (cp <= 0x7FF) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp <= 0xFFFF) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
        return out;
    }
}

template<typename CharT>
concept has_adl_to_display = requires(const CharT& c) { to_display(c); };

template<typename CharT>
    requires(!std::is_integral_v<CharT>)
std::string custom_or_placeholder(const CharT& c)
{
    if constexpr (has_adl_to_display<CharT>) {
        return to_display(c);
    } else {
        return "<token>";
    }
}
} // namespace detail

struct to_display_fn
{
    template<typename CharT>
    std::string operator()(const CharT& c) const
    {
        if constexpr (std::is_integral_v<CharT>) {
            return detail::integral_to_display(c);
        } else {
            return detail::custom_or_placeholder(c);
        }
    }
};
inline constexpr to_display_fn to_display_cpo{};

// Escape a single element for display in expected-set messages.
//   - Printable ASCII (0x20..0x7E): the character in single quotes.
//   - Common control chars: C-style escapes in single quotes.
//   - Other single-byte: '\xNN'.
//   - Other wider integral types: '\UNNNNNNNN' (full codepoint width).
//   - Non-integral types: CPO output in angle brackets (the placeholder
//     `<token>` as it is).
template<typename CharT>
std::string escape_char_for_expected(CharT c)
{
    if constexpr (std::is_integral_v<CharT>) {
        std::string s;
        s += '\'';
        const auto v = static_cast<unsigned long>(static_cast<std::uint32_t>(c));
        switch (v) {
        case '\t':
            s += "\\t";
            break;
        case '\n':
            s += "\\n";
            break;
        case '\r':
            s += "\\r";
            break;
        case '\\':
            s += "\\\\";
            break;
        case '\'':
            s += "\\'";
            break;
        default:
            if (v >= 0x20 && v <= 0x7E) {
                s += static_cast<char>(v);
            } else if constexpr (sizeof(CharT) == 1) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\x%02X", static_cast<unsigned char>(c));
                s += buf;
            } else {
                char buf[16];
                std::snprintf(buf, sizeof(buf), "\\U%08X", static_cast<unsigned>(v));
                s += buf;
            }
            break;
        }
        s += '\'';
        return s;
    } else {
        const std::string shown = to_display_cpo(c);
        // The placeholder comes in its brackets already.
        return shown == "<token>" ? shown : '<' + shown + '>';
    }
}

inline std::string escape_string_for_expected(std::string_view s_)
{
    std::string out_;
    out_ += '"';
    for (char c_ : s_) {
        switch (c_) {
        case '\t':
            out_ += "\\t";
            break;
        case '\n':
            out_ += "\\n";
            break;
        case '\r':
            out_ += "\\r";
            break;
        case '\\':
            out_ += "\\\\";
            break;
        case '"':
            out_ += "\\\"";
            break;
        default:
            if (static_cast<unsigned char>(c_) >= 0x20 && static_cast<unsigned char>(c_) <= 0x7E) {
                out_ += c_;
            } else {
                char buf_[8];
                std::snprintf(buf_, sizeof(buf_), "\\x%02X", static_cast<unsigned char>(c_));
                out_ += buf_;
            }
            break;
        }
    }
    out_ += '"';
    return out_;
}

// Overload for wider / non-integral basic_strings.
template<typename CharT>
    requires(!std::is_same_v<CharT, char>)
std::string escape_string_for_expected(const std::basic_string<CharT>& s)
{
    std::string out;
    out += '"';
    for (const auto& e : s) {
        if constexpr (std::is_integral_v<CharT>) {
            const auto v = static_cast<unsigned long>(static_cast<std::uint32_t>(e));
            switch (v) {
            case '\t':
                out += "\\t";
                break;
            case '\n':
                out += "\\n";
                break;
            case '\r':
                out += "\\r";
                break;
            case '\\':
                out += "\\\\";
                break;
            case '"':
                out += "\\\"";
                break;
            default:
                if (v >= 0x20 && v <= 0x7E) {
                    out += static_cast<char>(v);
                } else {
                    char buf[16];
                    std::snprintf(buf, sizeof(buf), "\\U%08X", static_cast<unsigned>(v));
                    out += buf;
                }
                break;
            }
        } else {
            out += to_display_cpo(e);
        }
    }
    out += '"';
    return out;
}

namespace detail
{
// The display text of one expectation, what its leaf would have built.
inline std::string word(const Expectation& e)
{
    const auto one = [](std::uint32_t code) {
        return escape_char_for_expected(static_cast<char>(static_cast<unsigned char>(code)));
    };
    const auto wide = [](std::uint32_t code) {
        return escape_char_for_expected(static_cast<char32_t>(code));
    };
    switch (e.form) {
    case Form::char1:
        return one(e.n);
    case Form::char_wide:
        return wide(e.n);
    case Form::range1:
        return one(e.n) + ".." + one(e.m);
    case Form::range_wide:
        return wide(e.n) + ".." + wide(e.m);
    default:
        break;
    }
    if (e.form == Form::owned) {
        return e.owned_text();
    }
    const std::string_view text{static_cast<const char*>(e.text), e.n};
    if (e.form == Form::literal) {
        return escape_string_for_expected(text);
    }
    if (e.form == Form::set) {
        std::string out;
        bool first = true;
        for (char c : text) {
            if (!first) {
                out += ", ";
            }
            first = false;
            out += escape_char_for_expected(c);
        }
        return out;
    }
    if (e.form == Form::name) {
        return '<' + std::string{text} + '>';
    }
    return std::string{text};
}
} // namespace detail

// Value-object representation of a parse failure: furthest position + the set
// of "expected" items at that position.
class Diagnostic
{
public:
    Diagnostic(std::size_t pos_, ExpectedSet expected_)
        : m_pos{pos_}, m_expected{std::move(expected_)}
    {}

    [[nodiscard]] std::size_t position() const noexcept { return m_pos; }
    [[nodiscard]] const ExpectedSet& expected() const noexcept { return m_expected; }

    // "filename:line:col: error: expected A or B or C"; empty set -> "unexpected input".
    // The definition is provided by peglib/diagnostic_format.h.
    [[nodiscard]] std::string format(const SourceMap& map_, std::string_view filename_) const;

private:
    std::size_t m_pos;
    ExpectedSet m_expected;
};

// A public exception value carrying failure position and expected items. The
// engine itself reports via Context::take_error() rather than throwing it.
class ParseError : public std::runtime_error
{
public:
    ParseError(std::size_t pos_, ExpectedSet expected_)
        : std::runtime_error{"peg::ParseError: cut-committed branch failed"}, m_pos{pos_},
          m_expected{std::move(expected_)}
    {
        std::ostringstream oss_;
        oss_ << "parse error at offset " << m_pos;
        if (!m_expected.empty()) {
            oss_ << ": expected ";
            bool first_ = true;
            for (const auto& item_ : m_expected) {
                if (!first_)
                    oss_ << " or ";
                first_ = false;
                oss_ << item_.text;
            }
        }
        m_what = oss_.str();
    }

    [[nodiscard]] std::size_t position() const noexcept { return m_pos; }
    [[nodiscard]] const ExpectedSet& expected() const noexcept { return m_expected; }

    [[nodiscard]] Diagnostic to_diagnostic() const { return Diagnostic{m_pos, m_expected}; }

    [[nodiscard]] const char* what() const noexcept override { return m_what.c_str(); }

private:
    std::size_t m_pos;
    ExpectedSet m_expected;
    std::string m_what;
};

} // namespace peg
