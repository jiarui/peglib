// Core value types for the RecognitionTable architecture: checked grammar-local
// rule ids, stable 32-bit entry indices, memo flags, entries and body items, and
// non-owning read-only views over published entries.
#pragma once

#include "peglib/input_core.h"

#include <compare>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace peg
{

using Offset = std::uint32_t;
using ItemIndex = std::uint32_t;

inline constexpr std::uint32_t entry_nil_value = std::numeric_limits<std::uint32_t>::max();
// Exclusive upper bound for checked 32-bit positions, counts and indices:
// UINT32_MAX itself stays reserved for nil sentinels.
inline constexpr std::size_t max_recognition_offset =
    static_cast<std::size_t>(std::numeric_limits<std::uint32_t>::max());

namespace detail
{

constexpr std::uint32_t checked_u32(std::size_t value, const char* what)
{
    if (value >= max_recognition_offset) {
        throw std::length_error{what};
    }
    return static_cast<std::uint32_t>(value);
}

} // namespace detail

// Grammar-local rule identity. Unlike detail::rule_number(), ids are unique
// only within one grammar and never depend on another grammar's registration.
class RuleId
{
public:
    constexpr RuleId() noexcept = default;
    explicit constexpr RuleId(std::size_t value)
        : m_value{detail::checked_u32(value, "peglib: RuleId exceeds 32-bit range")}
    {}

    static constexpr RuleId nil() noexcept
    {
        RuleId id;
        id.m_value = entry_nil_value;
        return id;
    }

    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return m_value; }
    [[nodiscard]] constexpr bool is_nil() const noexcept { return m_value == entry_nil_value; }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return !is_nil(); }

    friend constexpr bool operator==(RuleId, RuleId) = default;
    friend constexpr std::strong_ordering operator<=>(RuleId, RuleId) = default;

private:
    std::uint32_t m_value = entry_nil_value;
};

// Stable index into EntryStorage. Growing entries_ never changes an existing
// EntryRef; code keeps indices rather than references into vector elements.
class EntryRef
{
public:
    constexpr EntryRef() noexcept = default;
    explicit constexpr EntryRef(std::size_t value)
        : m_value{detail::checked_u32(value, "peglib: EntryRef exceeds 32-bit range")}
    {}

    static constexpr EntryRef nil() noexcept { return EntryRef{}; }

    [[nodiscard]] constexpr std::uint32_t value() const noexcept { return m_value; }
    [[nodiscard]] constexpr bool is_nil() const noexcept { return m_value == entry_nil_value; }
    [[nodiscard]] constexpr explicit operator bool() const noexcept { return !is_nil(); }

    friend constexpr bool operator==(EntryRef, EntryRef) = default;
    friend constexpr std::strong_ordering operator<=>(EntryRef, EntryRef) = default;

private:
    // For internal callers that already hold a checked, non-nil 32-bit index.
    static constexpr EntryRef from_checked_raw(std::uint32_t raw) noexcept
    {
        EntryRef r;
        r.m_value = raw;
        return r;
    }

    friend class EntryView;
    friend class EntryCursor;
    friend class RecognitionView;
    friend class RecognitionTable;

    std::uint32_t m_value = entry_nil_value;
};

namespace detail
{

template<class G>
struct grammar_rule_ids
{
    static inline std::mutex mutex;
    static inline std::size_t next = 0;
};

} // namespace detail

// Grammar-local checked RuleId for (G, Tag), independent of rule_number() and
// of other grammars' counters. First assignment order within G defines values.
template<class G, class Tag>
RuleId grammar_rule_id()
{
    static const RuleId id = [] {
        const std::scoped_lock lock{detail::grammar_rule_ids<G>::mutex};
        const std::size_t value = detail::grammar_rule_ids<G>::next;
        RuleId candidate{value};
        ++detail::grammar_rule_ids<G>::next;
        return candidate;
    }();
    return id;
}

enum class MatchStatus : std::uint8_t
{
    evaluating = 0,
    match = 1,
    fail = 2,
    abort = 3
};

// Low two bits store MatchStatus (0..3); the remaining bits are flags.
enum class EntryFlags : std::uint8_t
{
    none = 0,
    status_mask = 0x03,
    memo_linked = 0x04,
    lr_seed = 0x08,
    lr_reentered = 0x10
};

constexpr EntryFlags operator|(EntryFlags a, EntryFlags b) noexcept
{
    return static_cast<EntryFlags>(static_cast<std::uint8_t>(a) | static_cast<std::uint8_t>(b));
}

constexpr EntryFlags operator&(EntryFlags a, EntryFlags b) noexcept
{
    return static_cast<EntryFlags>(static_cast<std::uint8_t>(a) & static_cast<std::uint8_t>(b));
}

constexpr EntryFlags operator~(EntryFlags a) noexcept
{
    return static_cast<EntryFlags>(~static_cast<std::uint8_t>(a));
}

constexpr EntryFlags& operator|=(EntryFlags& a, EntryFlags b) noexcept
{
    a = a | b;
    return a;
}

constexpr EntryFlags& operator&=(EntryFlags& a, EntryFlags b) noexcept
{
    a = a & b;
    return a;
}

[[nodiscard]] constexpr bool has_flag(EntryFlags value, EntryFlags flag) noexcept
{
    return (value & flag) == flag;
}

[[nodiscard]] constexpr MatchStatus status_of(EntryFlags flags) noexcept
{
    return static_cast<MatchStatus>(static_cast<std::uint8_t>(flags) &
                                    static_cast<std::uint8_t>(EntryFlags::status_mask));
}

[[nodiscard]] constexpr EntryFlags with_status(EntryFlags flags, MatchStatus status) noexcept
{
    return (flags & ~EntryFlags::status_mask) |
           static_cast<EntryFlags>(static_cast<std::uint8_t>(status) &
                                   static_cast<std::uint8_t>(EntryFlags::status_mask));
}

// One immutable rule version answer. Key = (rule, source_begin) while linked
// in memo; answer = (status in flags, source_end, body range). For fail/abort,
// body_count is 0 and source_end equals source_begin.
struct RecognitionEntry
{
    Offset source_begin = 0;
    Offset source_end = 0;
    ItemIndex body_begin = 0;
    std::uint32_t body_count = 0;
    EntryRef memo_next = EntryRef::nil();
    RuleId rule = RuleId::nil();
    EntryFlags flags = EntryFlags::none;
};

static_assert(sizeof(EntryRef) == 4);
static_assert(sizeof(RuleId) == 4);
static_assert(sizeof(RecognitionEntry) == 28);
static_assert(std::is_trivially_copyable_v<RecognitionEntry>);

enum class BodyItemKind : std::uint8_t
{
    child,      // first = child EntryRef index
    leaf,       // first = source begin, second = source end
    choice,     // first = winner branch, second = body-relative end of branch items
    repetition, // first = count, second/third = [begin, end) in owning body items
    optional,   // first = 0 or 1, second/third = [begin, end) in owning body items
    group       // first = 0, second/third = [begin, end) of one variable iteration
};

// Compact control/body item. Body-item ranges are relative to the owning rule
// entry's body (not absolute BodyStorage indices), so seal can relocate an
// entry's body without rewriting its items. Void leaves, sequences and
// predicates record nothing; Drop recognition records no BodyItems at all.
//
// R1 Build layout contract (header before its range; sibling follows range_end):
//   - child / leaf: one item per matched rule_ref / value leaf.
//   - choice at k: winner items are [k + 1, branch_end()).
//   - optional at k: inner items are [range_begin(), range_end()) with
//     range_begin() == k + 1; count() is 0 or 1.
//   - repetition at k: [range_begin(), range_end()) with range_begin() == k + 1
//     holds count() rounds. For a zero-shape child the range is empty; for a
//     one-shape child it holds count() child/leaf items; for a variable-shape
//     child it holds count() flat groups, each [group header][inner items]
//     where group.range_begin() == group header index + 1 and the next group
//     header is at group.range_end() (last group ends at repetition range_end).
class BodyItem
{
public:
    constexpr BodyItem() noexcept = default;

    static BodyItem child(EntryRef ref)
    {
        if (ref.is_nil()) {
            throw std::invalid_argument{"peglib: BodyItem::child requires a non-nil EntryRef"};
        }
        BodyItem item;
        item.kind_ = BodyItemKind::child;
        item.first_ = ref.value();
        return item;
    }

    static BodyItem leaf(std::size_t source_begin, std::size_t source_end)
    {
        if (source_end < source_begin) {
            throw std::invalid_argument{"peglib: BodyItem leaf end precedes begin"};
        }
        BodyItem item;
        item.kind_ = BodyItemKind::leaf;
        item.first_ = detail::checked_u32(source_begin, "peglib: leaf offset exceeds 32-bit range");
        item.second_ = detail::checked_u32(source_end, "peglib: leaf offset exceeds 32-bit range");
        return item;
    }

    static BodyItem choice(std::size_t winner, std::size_t branch_end)
    {
        BodyItem item;
        item.kind_ = BodyItemKind::choice;
        item.first_ = detail::checked_u32(winner, "peglib: choice winner exceeds 32-bit range");
        item.second_ = detail::checked_u32(branch_end, "peglib: branch end exceeds 32-bit range");
        return item;
    }

    static BodyItem repetition(std::size_t count, std::size_t range_begin, std::size_t range_end)
    {
        return make_range(BodyItemKind::repetition, count, range_begin, range_end);
    }

    static BodyItem optional(bool present, std::size_t range_begin, std::size_t range_end)
    {
        return make_range(BodyItemKind::optional, present ? 1u : 0u, range_begin, range_end);
    }

    static BodyItem group(std::size_t range_begin, std::size_t range_end)
    {
        return make_range(BodyItemKind::group, 0, range_begin, range_end);
    }

    [[nodiscard]] constexpr BodyItemKind kind() const noexcept { return kind_; }
    [[nodiscard]] constexpr std::uint32_t first() const noexcept { return first_; }
    [[nodiscard]] constexpr std::uint32_t second() const noexcept { return second_; }
    [[nodiscard]] constexpr std::uint32_t third() const noexcept { return third_; }

    [[nodiscard]] EntryRef child_ref() const
    {
        require_kind(BodyItemKind::child);
        return EntryRef{static_cast<std::size_t>(first_)};
    }

    [[nodiscard]] Span source_span() const
    {
        require_kind(BodyItemKind::leaf);
        return Span{static_cast<std::size_t>(first_), static_cast<std::size_t>(second_)};
    }

    [[nodiscard]] std::uint32_t winner() const
    {
        require_kind(BodyItemKind::choice);
        return first_;
    }

    [[nodiscard]] std::uint32_t branch_end() const
    {
        require_kind(BodyItemKind::choice);
        return second_;
    }

    [[nodiscard]] std::uint32_t count() const
    {
        if (kind_ != BodyItemKind::repetition && kind_ != BodyItemKind::optional) {
            throw std::logic_error{"peglib: BodyItem is not a repetition/optional item"};
        }
        return first_;
    }

    [[nodiscard]] std::uint32_t range_begin() const
    {
        require_range();
        return second_;
    }

    [[nodiscard]] std::uint32_t range_end() const
    {
        require_range();
        return third_;
    }

private:
    static BodyItem
    make_range(BodyItemKind kind, std::size_t count, std::size_t begin, std::size_t end)
    {
        if (end < begin) {
            throw std::invalid_argument{"peglib: BodyItem range end precedes begin"};
        }
        BodyItem item;
        item.kind_ = kind;
        item.first_ = detail::checked_u32(count, "peglib: count exceeds 32-bit range");
        item.second_ = detail::checked_u32(begin, "peglib: range begin exceeds 32-bit range");
        item.third_ = detail::checked_u32(end, "peglib: range end exceeds 32-bit range");
        return item;
    }

    constexpr void require_kind(BodyItemKind expected) const
    {
        if (kind_ != expected) {
            throw std::logic_error{"peglib: BodyItem kind mismatch"};
        }
    }

    constexpr void require_range() const
    {
        if (kind_ != BodyItemKind::repetition && kind_ != BodyItemKind::optional &&
            kind_ != BodyItemKind::group) {
            throw std::logic_error{"peglib: BodyItem has no body-item range"};
        }
    }

    std::uint32_t first_ = 0;
    std::uint32_t second_ = 0;
    std::uint32_t third_ = 0;
    BodyItemKind kind_ = BodyItemKind::child;
    friend class EntryView;
    friend class EntryCursor;
};

static_assert(sizeof(BodyItem) == 16);
static_assert(std::is_trivially_copyable_v<BodyItem>);

using EntryStorage = std::vector<RecognitionEntry>;
using BodyStorage = std::vector<BodyItem>;

// Read-only range over one rule entry's BodyItems.
class EntryRange
{
public:
    using const_iterator = const BodyItem*;
    using value_type = BodyItem;

    constexpr EntryRange() noexcept = default;
    constexpr EntryRange(const BodyItem* data, std::size_t size) noexcept
        : m_data{size == 0 ? nullptr : data}, m_size{size}
    {}

    [[nodiscard]] constexpr const_iterator begin() const noexcept { return m_data; }
    [[nodiscard]] constexpr const_iterator end() const noexcept
    {
        return m_size == 0 ? m_data : m_data + m_size;
    }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] constexpr bool empty() const noexcept { return m_size == 0; }
    [[nodiscard]] constexpr const BodyItem* data() const noexcept { return m_data; }

    [[nodiscard]] const BodyItem& operator[](std::size_t index) const
    {
        if (index >= m_size) {
            throw std::out_of_range{"peglib: EntryRange index out of range"};
        }
        return m_data[index];
    }

private:
    const BodyItem* m_data = nullptr;
    std::size_t m_size = 0;
};

// Non-owning view of one entry in an immutable (or currently unmodified) table.
// Moving the owning ParseResult leaves the backing arrays in place; appending to
// a working table invalidates views, so callers keep EntryRef across appends and
// reacquire EntryView afterwards.
class EntryView
{
public:
    EntryView() noexcept = default;

    [[nodiscard]] bool valid() const noexcept { return m_entry != nullptr; }
    [[nodiscard]] explicit operator bool() const noexcept { return valid(); }

    [[nodiscard]] EntryRef ref() const noexcept
    {
        if (m_entry == nullptr) {
            return EntryRef::nil();
        }
        return EntryRef::from_checked_raw(static_cast<std::uint32_t>(m_entry - m_entries));
    }

    [[nodiscard]] RuleId rule() const noexcept { return m_entry ? m_entry->rule : RuleId::nil(); }

    [[nodiscard]] MatchStatus status() const noexcept
    {
        return m_entry ? status_of(m_entry->flags) : MatchStatus::fail;
    }

    [[nodiscard]] std::size_t source_begin() const noexcept
    {
        return m_entry ? static_cast<std::size_t>(m_entry->source_begin) : 0;
    }

    [[nodiscard]] std::size_t source_end() const noexcept
    {
        return m_entry ? static_cast<std::size_t>(m_entry->source_end) : 0;
    }

    [[nodiscard]] Span span() const noexcept { return Span{source_begin(), source_end()}; }

    [[nodiscard]] std::size_t body_count() const noexcept
    {
        return m_entry ? static_cast<std::size_t>(m_entry->body_count) : 0;
    }

    [[nodiscard]] EntryRange body() const noexcept
    {
        if (m_entry == nullptr || m_entry->body_count == 0) {
            return EntryRange{};
        }
        return EntryRange{m_body + m_entry->body_begin, m_entry->body_count};
    }

    [[nodiscard]] EntryView entry(EntryRef ref) const noexcept
    {
        if (m_entries == nullptr || ref.is_nil() ||
            static_cast<std::size_t>(ref.value()) >= m_entry_count) {
            return EntryView{};
        }
        const auto index = static_cast<std::size_t>(ref.value());
        return EntryView{m_entries, m_body, m_entry_count, index};
    }

    [[nodiscard]] EntryView child_at(std::size_t body_index) const noexcept
    {
        if (m_entry == nullptr || body_index >= body_count()) {
            return EntryView{};
        }
        const BodyItem& item = (m_body + m_entry->body_begin)[body_index];
        if (item.kind() != BodyItemKind::child) {
            return EntryView{};
        }
        return entry(EntryRef::from_checked_raw(item.first_));
    }

private:
    friend class RecognitionTable;
    friend class RecognitionView;

    EntryView(const RecognitionEntry* entries,
              const BodyItem* body,
              std::size_t entry_count,
              std::size_t index) noexcept
        : m_entries{entries}, m_body{body}, m_entry_count{entry_count}, m_entry{entries + index}
    {}

    const RecognitionEntry* m_entries = nullptr;
    const BodyItem* m_body = nullptr;
    std::size_t m_entry_count = 0;
    const RecognitionEntry* m_entry = nullptr;
};

// Non-owning read-only view of all entries in a table.
class RecognitionView
{
public:
    RecognitionView() noexcept = default;

    [[nodiscard]] std::size_t size() const noexcept { return m_entry_count; }
    [[nodiscard]] bool empty() const noexcept { return m_entry_count == 0; }

    [[nodiscard]] EntryView view(EntryRef ref) const noexcept
    {
        if (m_entries == nullptr || ref.is_nil() ||
            static_cast<std::size_t>(ref.value()) >= m_entry_count) {
            return EntryView{};
        }
        return EntryView{m_entries, m_body, m_entry_count, static_cast<std::size_t>(ref.value())};
    }

    [[nodiscard]] EntryView view(std::size_t index) const noexcept
    {
        return index < max_recognition_offset
                   ? view(EntryRef::from_checked_raw(static_cast<std::uint32_t>(index)))
                   : EntryView{};
    }

private:
    friend class RecognitionTable;

    RecognitionView(const RecognitionEntry* entries,
                    const BodyItem* body,
                    std::size_t entry_count) noexcept
        : m_entries{entries}, m_body{body}, m_entry_count{entry_count}
    {}

    const RecognitionEntry* m_entries = nullptr;
    const BodyItem* m_body = nullptr;
    std::size_t m_entry_count = 0;
};

// Non-owning DFS cursor shared by custom rule hooks. Each stack frame is one
// entry's body range. next() advances within the current frame only; enter()
// pushes a child entry's body and leave() returns to the parent item, which the
// caller advances with next() once done with that child. index() is the current
// item's index within the innermost frame's entry body (matching BodyItem range
// indices). reducer_context is a non-owning slot set by the reducer before a
// reduce_custom hook runs, used by peg::reduce_cursor_child helpers.
class EntryCursor
{
public:
    EntryCursor() = default;
    explicit EntryCursor(EntryView root) : m_view_source{root} { enter(root); }

    // Scoped root frame sharing this cursor's frame vector with nested custom
    // reductions. Each active hook still sees logical depth 1 (enter() makes 2),
    // cannot leave() below its own root, and restores outer base on destruction.
    class Scope
    {
    public:
        Scope(EntryCursor& cursor, EntryView root)
            : m_cursor{cursor}, m_saved_size{cursor.m_frames.size()}, m_saved_base{cursor.m_base},
              m_saved_source{cursor.m_view_source}
        {
            m_cursor.push_frame(root);
            m_cursor.m_base = m_saved_size;
            m_cursor.m_view_source = root;
        }
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;
        Scope(Scope&&) = delete;
        Scope& operator=(Scope&&) = delete;

        ~Scope() noexcept
        {
            while (m_cursor.m_frames.size() > m_saved_size) {
                m_cursor.m_frames.pop_back();
            }
            m_cursor.m_base = m_saved_base;
            m_cursor.m_view_source = m_saved_source;
        }

    private:
        EntryCursor& m_cursor;
        std::size_t m_saved_size;
        std::size_t m_saved_base;
        EntryView m_saved_source;
    };

    [[nodiscard]] std::size_t depth() const noexcept { return m_frames.size() - m_base; }
    [[nodiscard]] bool at_end() const noexcept
    {
        return depth() == 0 || m_frames.back().current == m_frames.back().end;
    }

    [[nodiscard]] std::size_t index() const noexcept
    {
        if (depth() == 0 || m_frames.back().begin == nullptr) {
            return 0;
        }
        return static_cast<std::size_t>(m_frames.back().current - m_frames.back().begin);
    }

    [[nodiscard]] void* reducer_context() const noexcept { return m_reducer; }
    void set_reducer_context(void* context) noexcept { m_reducer = context; }

    void enter(EntryView view)
    {
        if (!view) {
            throw std::invalid_argument{"peglib: EntryCursor::enter on empty EntryView"};
        }
        push_frame(view);
        m_view_source = view;
    }

    void leave()
    {
        if (depth() == 0) {
            throw std::logic_error{"peglib: EntryCursor::leave on empty cursor stack"};
        }
        m_frames.pop_back();
    }

    void next()
    {
        if (at_end()) {
            throw std::out_of_range{"peglib: EntryCursor::next past end of entry body"};
        }
        ++m_frames.back().current;
    }

    // Moves current frame position to body-relative index target within the
    // innermost frame. Target must lie in [index(), frame_body_size].
    void advance_to(std::size_t target)
    {
        if (depth() == 0) {
            throw std::out_of_range{"peglib: EntryCursor::advance_to on empty stack"};
        }
        const Frame& f = m_frames.back();
        const std::size_t size = f.begin == nullptr ? 0 : static_cast<std::size_t>(f.end - f.begin);
        if (target > size || target < index()) {
            throw std::out_of_range{"peglib: EntryCursor::advance_to out of range"};
        }
        m_frames.back().current = f.begin != nullptr ? f.begin + target : nullptr;
    }

    [[nodiscard]] const BodyItem& item() const
    {
        if (at_end()) {
            throw std::out_of_range{"peglib: EntryCursor::item at end of entry body"};
        }
        return *m_frames.back().current;
    }

    [[nodiscard]] EntryView child() const noexcept
    {
        if (at_end() || m_frames.back().current->kind() != BodyItemKind::child) {
            return EntryView{};
        }
        return m_view_source.entry(EntryRef::from_checked_raw(m_frames.back().current->first_));
    }

private:
    struct Frame
    {
        const BodyItem* begin;
        const BodyItem* current;
        const BodyItem* end;
    };

    void push_frame(EntryView view)
    {
        const EntryRange range = view.body();
        const BodyItem* first = range.data();
        m_frames.push_back(Frame{first, first, first ? first + range.size() : nullptr});
    }

    EntryView m_view_source;
    std::vector<Frame> m_frames;
    void* m_reducer = nullptr;
    std::size_t m_base = 0;
};

} // namespace peg
