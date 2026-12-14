// Diagnostics: the "expected" set recorded at the furthest failure position,
// Diagnostic (a value object), the user-facing ParseError exception, and
// RecoverSpec (how a rule resyncs).
#pragma once
#include "peglib/sourcemap.h"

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

// Context's diagnostic policy: one expectation at the furthest position, or
// the complete set. This does not change recognition or summary replay.
struct diag_single {};
struct diag_full {};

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
    [[nodiscard]] std::string format(const SourceMap& map_, std::string_view filename_) const
    {
        auto loc_ = map_.locate(m_pos);
        std::ostringstream oss_;
        oss_ << filename_ << ':' << loc_.line << ':' << loc_.column << ": error: ";
        if (m_expected.empty()) {
            oss_ << "unexpected input";
        } else {
            oss_ << "expected ";
            const std::size_t n_ = m_expected.size();
            std::size_t i_ = 0;
            for (const auto& item_ : m_expected) {
                if (i_ > 0) {
                    oss_ << (i_ + 1 == n_ ? " or " : ", ");
                }
                oss_ << item_.text;
                ++i_;
            }
        }
        return oss_.str();
    }

private:
    std::size_t m_pos;
    ExpectedSet m_expected;
};

// A user-facing exception with the same data as Diagnostic. Parser control
// uses ParseResult::aborted instead; this type is not thrown by the engine.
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

// ===========================================================================
// RecoverSpec: how a rule resyncs after an ordinary body failure. It scans
// forward one element at a time until is_sync(e) is true (or input ends),
// consumes that one sync element, and reports success with a recovered marker
// node. Abort bypasses recovery; final-tree traversal creates the diagnostic.
//
// The spec is independent of the element type (a grammar does not know it),
// so it is matched against whatever the Context yields:
//   sync_set({';', '}'}) : an integer or enum element is compared with the
//                          set, a token by its .id (the convention of tok_is)
//   recover_eol()        : '\n'
//   recover_eof()        : never syncs; consumes the rest of the input
//   recover_predicate(f) : a callable taking the element
//
// A spec that cannot match an element type does not compile for it. Each
// builder returns a type of its own, PEG_RECOVER keeps it, and the rule
// checks it where it meets the Context (rule_entity).
//
// Not a constexpr object (it owns storage), hence PEG_RECOVER keeps it in a
// `static inline const` member.
// ===========================================================================
namespace detail
{

// A unique address per type, without RTTI.
template<typename T>
const void* type_key() noexcept
{
    static const char k{};
    return &k;
}

// What sync_set compares with the set as it is: an integer, or an enum.
template<typename E>
concept sync_key = std::is_integral_v<E> || std::is_enum_v<E>;

// An element sync_set compares with the set through its id: a token, which
// tok_is also matches by `.id`.
template<typename E>
concept has_sync_id =
    requires(const E& e) { requires sync_key<std::remove_cvref_t<decltype(e.id)>>; };

// The element type a predicate's parameter names, its references and cv not
// part of it (`[](const Token&)` is written for Token): of a function
// pointer, or of a callable's one operator(). Nothing else is defined for:
// ask through written_for_one_element and predicate_element_of, which look
// first (a generic lambda's operator() is a template).
template<typename F>
struct predicate_element;
template<typename R, typename E>
struct predicate_element<R (*)(E)>
{
    using type = std::remove_cvref_t<E>;
};
template<typename R, typename C, typename E>
struct predicate_element<R (C::*)(E) const>
{
    using type = std::remove_cvref_t<E>;
};
template<typename R, typename C, typename E>
struct predicate_element<R (C::*)(E)>
{
    using type = std::remove_cvref_t<E>;
};
template<typename R, typename C, typename E>
struct predicate_element<R (C::*)(E) const noexcept>
{
    using type = std::remove_cvref_t<E>;
};
template<typename R, typename C, typename E>
struct predicate_element<R (C::*)(E) noexcept>
{
    using type = std::remove_cvref_t<E>;
};

// Whether the element type a callable was written for is known: a function
// pointer's, or that of one operator() with one parameter. A generic lambda's
// is not.
template<typename F>
concept written_for_one_element =
    (std::is_pointer_v<F> && requires { typename predicate_element<F>::type; }) ||
    (!std::is_pointer_v<F> && requires { &F::operator(); } &&
     requires { typename predicate_element<decltype(&F::operator())>::type; });

// That element type, for what written_for_one_element says it is known for.
template<typename F>
struct predicate_element_of
{
    using type = typename predicate_element<decltype(&F::operator())>::type;
};
template<typename F>
    requires std::is_pointer_v<F>
struct predicate_element_of<F>
{
    using type = typename predicate_element<F>::type;
};

// That element type, or void when it is not known.
template<typename F>
struct element_or_void
{
    using type = void;
};
template<typename F>
    requires written_for_one_element<F>
struct element_or_void<F>
{
    using type = typename predicate_element_of<F>::type;
};

} // namespace detail

class RecoverSpec
{
public:
    enum class Kind : std::uint8_t
    {
        set,
        eol,
        eof,
        predicate
    };

    [[nodiscard]] Kind kind() const noexcept { return m_kind; }
    // Optional; falls back to the rule's name in the diagnostic.
    [[nodiscard]] const std::string& label() const noexcept { return m_label; }
    // Kind::predicate only, for a spec that was converted to plain
    // RecoverSpec: detail::type_key of the element type its call was made
    // for. A rule entity rejects the mismatch when the rule is first used for
    // a Context of another element type.
    [[nodiscard]] const void* element_key() const noexcept { return m_element_key; }
    // Kind::predicate only: whether the spec holds the call, made for one
    // element type. A predicate spec kept in its own type is not called
    // through this (a rule entity binds its predicate to the Context's
    // element type); converted to plain RecoverSpec, the call of a generic
    // lambda or of a function pointer is lost.
    [[nodiscard]] bool has_call() const noexcept { return m_pred != nullptr; }

    // Is `e` a synchronization point?
    template<typename E>
    bool is_sync(const E& e) const
    {
        switch (m_kind) {
        case Kind::set:
            // An integer or an enum is compared with the set as it is, a token
            // (tok_is: one whose .id equals v) by its id.
            if constexpr (detail::sync_key<E>) {
                return std::binary_search(
                    m_sync.begin(), m_sync.end(), static_cast<std::int64_t>(e));
            } else if constexpr (detail::has_sync_id<E>) {
                return std::binary_search(
                    m_sync.begin(), m_sync.end(), static_cast<std::int64_t>(e.id));
            } else {
                // Nothing to compare with the set: a rule with this spec does
                // not compile for such an element type (rule_entity).
                return false;
            }
        case Kind::eol:
            if constexpr (std::is_integral_v<E>) {
                return static_cast<std::uint32_t>(e) == 0x0A;
            } else {
                // Not a character stream: rejected the same way.
                return false;
            }
        case Kind::eof:
            return false;
        case Kind::predicate:
        default:
            return m_pred(static_cast<const void*>(&e));
        }
    }

    // Internal. Use the builders below (sync_set, recover_eol, recover_eof,
    // recover_predicate); `pred_` takes a `const E*` for the predicate's
    // element type E and `element_key_` is detail::type_key<E>().
    RecoverSpec(Kind kind_,
                std::vector<std::int64_t> sync_,
                bool (*pred_)(const void*) = nullptr,
                const void* element_key_ = nullptr,
                std::string label_ = {})
        : m_kind{kind_}, m_sync{std::move(sync_)}, m_pred{pred_}, m_element_key{element_key_},
          m_label{std::move(label_)}
    {}

private:
    Kind m_kind;
    std::vector<std::int64_t> m_sync;      // Kind::set: sorted, unique
    bool (*m_pred)(const void*) = nullptr; // Kind::predicate: takes `const E*`
    const void* m_element_key = nullptr;
    std::string m_label;
};

// The spec of sync_set, in a type of its own: a rule checks, where it meets
// the Context, that the element is something the set can be compared with.
class SyncSetSpec : public RecoverSpec
{
public:
    using RecoverSpec::RecoverSpec;
};

// Builders.
template<typename T>
    requires(std::is_integral_v<T> || std::is_enum_v<T>)
SyncSetSpec sync_set(std::initializer_list<T> sync, std::string label = {})
{
    std::vector<std::int64_t> keys;
    keys.reserve(sync.size());
    for (T t : sync) {
        keys.push_back(static_cast<std::int64_t>(t));
    }
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return SyncSetSpec{RecoverSpec::Kind::set, std::move(keys), nullptr, nullptr, std::move(label)};
}

// The spec of recover_eol, in a type of its own: it is for a character
// stream, and a rule says so where it meets a Context of another element type.
class EolSpec : public RecoverSpec
{
public:
    using RecoverSpec::RecoverSpec;
};

inline EolSpec recover_eol(std::string label_ = {})
{
    return EolSpec{RecoverSpec::Kind::eol, {}, nullptr, nullptr, std::move(label_)};
}

// Predicate that never matches: forces the scanner to EOF, then reports
// recovered success.
inline RecoverSpec recover_eof(std::string label_ = {})
{
    return RecoverSpec{RecoverSpec::Kind::eof, {}, nullptr, nullptr, std::move(label_)};
}

// A predicate spec keeps its callable, as the other specs keep their kind:
// recover_predicate returns this, and PEG_RECOVER keeps the type. Where the
// rule meets the Context, the callable has to take the Context's element
// type, and the rule entity binds the call to it (call). Converted to plain
// RecoverSpec, only the call made for the element type the callable was
// written for is left, with a type key; a generic lambda's call is lost.
template<class F>
class RecoverPredicateSpec : public RecoverSpec
{
public:
    // The callable, and the element type it was written for (void when that is
    // not known: a generic lambda).
    using predicate_type = F;
    using element_type = typename detail::element_or_void<F>::type;

    RecoverPredicateSpec(RecoverSpec base_, F f_) : RecoverSpec{std::move(base_)}, m_f{f_} {}

    // The predicate on one element. `spec_` is a RecoverPredicateSpec<F>.
    template<class E>
    static bool call(const RecoverSpec& spec_, const E& e)
    {
        return static_cast<bool>(static_cast<const RecoverPredicateSpec&>(spec_).m_f(e));
    }

private:
    F m_f{};
};

// Arbitrary condition, e.g. "semicolon or newline". `f` is what pred(f) is: a
// captureless callable or a function pointer. It has to be callable as
// bool(const E&), E the Context's element type, whichever way it names E
// (`[](char c)`, `[](const Token&)`, `[](const auto&)`); one that the element
// cannot be passed to is rejected where the rule meets the Context.
template<typename F>
RecoverPredicateSpec<F> recover_predicate(F f, std::string label = {})
{
    static_assert(std::is_empty_v<F> || std::is_pointer_v<F>,
                  "peglib: recover_predicate takes a captureless callable or a function pointer");
    // Without a call: what a conversion to plain RecoverSpec is left with,
    // unless one is made here.
    RecoverSpec base{RecoverSpec::Kind::predicate, {}, nullptr, nullptr, std::move(label)};
    if constexpr (std::is_empty_v<F> && detail::written_for_one_element<F>) {
        // The call for the element type the callable was written for: a
        // stateless callable has one body, and it takes that type.
        using E = typename detail::predicate_element_of<F>::type;
        if constexpr (std::predicate<F, const E&>) {
            base = RecoverSpec{
                RecoverSpec::Kind::predicate,
                {},
                [](const void* p) { return static_cast<bool>(F{}(*static_cast<const E*>(p))); },
                detail::type_key<E>(),
                base.label()};
        }
    }
    return RecoverPredicateSpec<F>{std::move(base), f};
}

} // namespace peg
