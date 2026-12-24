// Experimental capture-based recognition for parse_ast_capture().
// Captures are lightweight records in fixed-size segments. The linked log
// is a parent/child graph: failed branches rewind records and shared sibling
// links, the final graph is folded without materializing TreeNodes. The
// sparse log is for a rule that reaches no left recursion: semantic events
// in the order the fold reads them (capture_fold.h), where backtracking is a
// truncation.
#pragma once
#include "peglib/capture_fold.h"
#include "peglib/grammar.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#if defined(PEGLIB_CAPTURE_STATS)
#include <algorithm>
#include <map>
#include <string>
#endif
#include <string_view>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{

// Optional static classification for a user predicate (pred) or matcher
// (matcher). A functor that provides it declares
//
//     static constexpr bool classified = true;
//     static constexpr bool contains(CharT c);
//
// and a matcher also
//
//     static constexpr bool zero_width = ...;
//
// contains must accept every element the functor accepts, and the functor
// must have no side effects: a branch whose first element is outside the
// class is skipped without calling the functor. zero_width says whether a
// matcher may succeed without consuming input; such a matcher is nullable and
// never excluded. Without these members the class is unknown and the generic
// ordered path runs. CharT is the Context's value_type.
template<class F, class CharT, class = void>
struct predicate_class
{
    static constexpr bool known = false;
};

template<class F, class CharT>
struct predicate_class<F, CharT,
                       std::void_t<decltype(F::classified),
                                   decltype(F::contains(std::declval<CharT>()))>>
{
    static constexpr bool known = F::classified;

    static constexpr bool contains(CharT c) noexcept(noexcept(F::contains(c)))
    {
        return F::contains(c);
    }
};

template<class F, class CharT, class = void>
struct matcher_class
{
    static constexpr bool known = false;
};

template<class F, class CharT>
struct matcher_class<F, CharT,
                     std::void_t<decltype(F::classified),
                                 decltype(F::contains(std::declval<CharT>())),
                                 decltype(F::zero_width)>>
{
    static constexpr bool known = F::classified;
    static constexpr bool zero_width = F::zero_width;

    static constexpr bool contains(CharT c) noexcept(noexcept(F::contains(c)))
    {
        return F::contains(c);
    }
};

} // namespace peg

namespace peg::detail
{

inline constexpr std::uint32_t no_capture = std::numeric_limits<std::uint32_t>::max();
inline constexpr std::uint32_t capture_shared = 0x80u;
inline constexpr std::uint32_t capture_has_winner = 0x100u;
// Statistics builds mark a value leaf's record with this. Such a record has no
// tag and no winner, which is also what an empty repetition looks like.
inline constexpr std::uint32_t capture_leaf = 0x200u;

struct CaptureRecord
{
    std::size_t start = 0;
    std::size_t end = 0;
    std::uint32_t tag = combinator_tag;
    std::uint32_t flags = 0;
    std::uint32_t first_child = no_capture;
    std::uint32_t last_child = no_capture;
    std::uint32_t next_sibling = no_capture;
    std::uint32_t child_count = 0;
};

enum class CaptureChoiceResult : unsigned char
{
    no_match,
    direct,
    group,
    generic
};

struct CaptureChoiceEntry
{
    std::uint32_t first = no_capture;
    CaptureChoiceResult result = CaptureChoiceResult::no_match;
};

#if defined(PEGLIB_CAPTURE_STATS)
struct CaptureRuleStats
{
    std::size_t evaluations = 0;
    std::size_t failures = 0;
    std::size_t choice_direct = 0;
    std::size_t choice_groups = 0;
    std::size_t choice_no_match = 0;
    std::size_t choice_generic = 0;
    std::size_t choice_skipped = 0;
};

struct CaptureStats
{
    std::size_t rule_evaluations = 0;
    std::size_t active_rule_visits = 0;
    std::size_t max_active_rule_depth = 0;
    std::size_t generic_rule_frames = 0;
    std::size_t simple_rule_frames = 0;
    std::size_t loop_rule_frames = 0;
    std::size_t lr_head_frames = 0;
    std::size_t alternative_failures = 0;
    std::size_t repetition_failures = 0;
    std::size_t choice_direct = 0;
    std::size_t choice_groups = 0;
    std::size_t choice_no_match = 0;
    std::size_t choice_generic = 0;
    std::size_t choice_skipped = 0;
    // FIRST probes and skipped rule branches on the ordered path.
    std::size_t first_probes = 0;
    std::size_t first_skipped_rules = 0;
    std::size_t rewind_operations = 0;
    std::size_t lr_attempts = 0;
    std::size_t accepted_growth_rounds = 0;
    std::size_t seed_hits = 0;
    std::size_t shared_roots = 0;
    std::size_t rewound_records = 0;
    std::size_t undo_count = 0;
    std::size_t undo_reserved_bytes = 0;
    std::size_t record_count = 0;
    std::size_t reserved_records = 0;
    std::size_t reserved_bytes = 0;
    std::size_t reachable_records = 0;
    // The reachable records by the event they stand for: a rule with a value,
    // a value leaf, an alternation with its winner, a repetition or sequence
    // with its children, and a boundary kept for diagnostics alone (a void
    // rule, or a recovery's parent). records_shared counts those a
    // left-recursive seed handed out again, whatever kind they are.
    std::size_t records_rule = 0;
    std::size_t records_leaf = 0;
    std::size_t records_choice = 0;
    std::size_t records_container = 0;
    std::size_t records_diagnostic_only = 0;
    std::size_t records_shared = 0;
    // What the sparse log keeps: every event written, those backtracking
    // removed, and those left, by kind.
    std::size_t events_written = 0;
    std::size_t events_rewound = 0;
    std::size_t events = 0;
    std::size_t events_rule = 0;
    std::size_t events_leaf = 0;
    std::size_t events_choice = 0;
    std::size_t events_repetition = 0;
    std::size_t storage_allocations = 0;
    std::size_t storage_allocated_bytes = 0;
    std::size_t storage_live_bytes = 0;
    std::size_t storage_peak_bytes = 0;
    std::map<std::string, CaptureRuleStats, std::less<>> rules;
};

enum class CaptureCounter
{
    rule_evaluation,
    active_rule_visit,
    generic_rule_frame,
    simple_rule_frame,
    loop_rule_frame,
    lr_head_frame,
    alternative_failure,
    repetition_failure,
    choice_direct,
    choice_group,
    choice_no_match,
    choice_generic,
    choice_skipped,
    first_probe,
    first_skipped_rule,
    rewind_operation,
    lr_attempt,
    growth_round,
    seed_hit
};

template<class T>
class CaptureAllocator
{
public:
    using value_type = T;

    explicit CaptureAllocator(CaptureStats* stats = nullptr) noexcept : m_stats{stats} {}
    template<class U>
    CaptureAllocator(const CaptureAllocator<U>& other) noexcept : m_stats{other.stats()}
    {}

    [[nodiscard]] T* allocate(std::size_t count)
    {
        auto* result = std::allocator<T>{}.allocate(count);
        if (m_stats != nullptr) {
            const auto bytes = count * sizeof(T);
            ++m_stats->storage_allocations;
            m_stats->storage_allocated_bytes += bytes;
            m_stats->storage_live_bytes += bytes;
            m_stats->storage_peak_bytes =
                std::max(m_stats->storage_peak_bytes, m_stats->storage_live_bytes);
        }
        return result;
    }

    void deallocate(T* pointer, std::size_t count) noexcept
    {
        if (m_stats != nullptr) {
            m_stats->storage_live_bytes -= count * sizeof(T);
        }
        std::allocator<T>{}.deallocate(pointer, count);
    }

    [[nodiscard]] CaptureStats* stats() const noexcept { return m_stats; }
    friend bool operator==(const CaptureAllocator&, const CaptureAllocator&) noexcept = default;

private:
    CaptureStats* m_stats;
};

// The counters the executor notes, kept the same way by both logs.
class CaptureNotes
{
public:
    explicit CaptureNotes(CaptureStats* stats) noexcept : m_stats{stats} {}

    void note(CaptureCounter counter)
    {
        if (m_stats == nullptr) {
            return;
        }
        switch (counter) {
        case CaptureCounter::rule_evaluation:
            ++m_stats->rule_evaluations;
            break;
        case CaptureCounter::active_rule_visit:
            ++m_stats->active_rule_visits;
            break;
        case CaptureCounter::generic_rule_frame:
            ++m_stats->generic_rule_frames;
            break;
        case CaptureCounter::simple_rule_frame:
            ++m_stats->simple_rule_frames;
            break;
        case CaptureCounter::loop_rule_frame:
            ++m_stats->loop_rule_frames;
            break;
        case CaptureCounter::lr_head_frame:
            ++m_stats->lr_head_frames;
            break;
        case CaptureCounter::alternative_failure:
            ++m_stats->alternative_failures;
            break;
        case CaptureCounter::repetition_failure:
            ++m_stats->repetition_failures;
            break;
        case CaptureCounter::choice_direct:
            ++m_stats->choice_direct;
            break;
        case CaptureCounter::choice_group:
            ++m_stats->choice_groups;
            break;
        case CaptureCounter::choice_no_match:
            ++m_stats->choice_no_match;
            break;
        case CaptureCounter::choice_generic:
            ++m_stats->choice_generic;
            break;
        case CaptureCounter::choice_skipped:
            ++m_stats->choice_skipped;
            break;
        case CaptureCounter::first_probe:
            ++m_stats->first_probes;
            break;
        case CaptureCounter::first_skipped_rule:
            ++m_stats->first_skipped_rules;
            break;
        case CaptureCounter::rewind_operation:
            ++m_stats->rewind_operations;
            break;
        case CaptureCounter::lr_attempt:
            ++m_stats->lr_attempts;
            break;
        case CaptureCounter::growth_round:
            ++m_stats->accepted_growth_rounds;
            break;
        case CaptureCounter::seed_hit:
            ++m_stats->seed_hits;
            break;
        }
    }

    void note_active_depth(std::size_t depth)
    {
        if (m_stats != nullptr) {
            m_stats->max_active_rule_depth = std::max(m_stats->max_active_rule_depth, depth);
        }
    }

    void note_rule(std::string_view name, bool success)
    {
        if (m_stats == nullptr) {
            return;
        }
        auto it = m_stats->rules.find(name);
        if (it == m_stats->rules.end()) {
            it = m_stats->rules.emplace(std::string{name}, CaptureRuleStats{}).first;
        }
        auto& rule = it->second;
        ++rule.evaluations;
        if (!success) {
            ++rule.failures;
        }
    }

    void note_choice(std::string_view name, CaptureChoiceEntry choice, std::size_t skipped)
    {
        if (m_stats == nullptr) {
            return;
        }
        auto& rule = m_stats->rules[std::string{name}];
        rule.choice_skipped += skipped;
        switch (choice.result) {
        case CaptureChoiceResult::direct:
            ++rule.choice_direct;
            break;
        case CaptureChoiceResult::group:
            ++rule.choice_groups;
            break;
        case CaptureChoiceResult::no_match:
            ++rule.choice_no_match;
            break;
        case CaptureChoiceResult::generic:
            ++rule.choice_generic;
            break;
        }
    }

    [[nodiscard]] CaptureStats* stats() const noexcept { return m_stats; }

protected:
    CaptureStats* m_stats;
};

// What a log takes its counters from: the notes in a statistics build, which
// the executor calls on the log.
using CaptureNotesBase = CaptureNotes;
#else
struct CaptureNotesBase
{};
#endif

// Records in fixed-size blocks: an index stays valid however many are
// added, and growth never holds two copies of the whole log.
template<class T, class Allocator = std::allocator<T>>
class CaptureSegments
{
public:
    explicit CaptureSegments(const Allocator& allocator = Allocator{})
        : m_allocator{allocator}, m_blocks{BlockAllocator{allocator}}
    {}
    CaptureSegments(const CaptureSegments&) = delete;
    CaptureSegments& operator=(const CaptureSegments&) = delete;

    ~CaptureSegments()
    {
        resize(0);
        for (auto* block : m_blocks) {
            std::allocator_traits<Allocator>::deallocate(m_allocator, block, block_size);
        }
    }

    static constexpr std::size_t block_size = 256;

    [[nodiscard]] std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] std::size_t capacity() const noexcept { return m_blocks.size() * block_size; }
    [[nodiscard]] T& back() { return (*this)[m_size - 1]; }
    [[nodiscard]] T& operator[](std::size_t index)
    {
        return m_blocks[index / block_size][index % block_size];
    }
    [[nodiscard]] const T& operator[](std::size_t index) const
    {
        return m_blocks[index / block_size][index % block_size];
    }
    // The block holding the record `index`, for a reader that keeps it. One
    // past the last record on a block boundary names the last block.
    [[nodiscard]] const T* block_at(std::size_t index) const
    {
        assert(m_size != 0);
        return m_blocks[std::min(index / block_size, m_blocks.size() - 1)];
    }

    void resize(std::size_t size)
    {
        assert(size <= m_size);
        while (m_size != size) {
            --m_size;
            std::destroy_at(std::addressof((*this)[m_size]));
        }
    }

    void emplace_back()
    {
        reserve_one();
        std::construct_at(std::addressof((*this)[m_size]));
        ++m_size;
    }
    // One complete record, as an event is written.
    void emplace_back(const T& value)
    {
        reserve_one();
        std::construct_at(std::addressof((*this)[m_size]), value);
        ++m_size;
    }

private:
    using BlockAllocator = typename std::allocator_traits<Allocator>::template rebind_alloc<T*>;

    void reserve_one()
    {
        if (m_size != capacity()) {
            return;
        }
        auto* block = std::allocator_traits<Allocator>::allocate(m_allocator, block_size);
        try {
            m_blocks.push_back(block);
        } catch (...) {
            std::allocator_traits<Allocator>::deallocate(m_allocator, block, block_size);
            throw;
        }
    }

    Allocator m_allocator;
    std::vector<T*, BlockAllocator> m_blocks;
    std::size_t m_size = 0;
};

struct CaptureMark
{
    std::size_t records;
    std::size_t undo;
};

template<bool Store = true>
class CaptureLog;
class CaptureView;

class CaptureChildren
{
public:
    class Iterator
    {
    public:
        using iterator_category = std::forward_iterator_tag;
        using value_type = CaptureView;
        using difference_type = std::ptrdiff_t;
        using pointer = void;
        using reference = CaptureView;

        Iterator() = default;
        Iterator(const CaptureLog<>& log, std::uint32_t index) : m_log{&log}, m_index{index} {}

        CaptureView operator*() const;
        Iterator& operator++();
        Iterator operator++(int)
        {
            auto previous = *this;
            ++*this;
            return previous;
        }
        friend bool operator==(const Iterator&, const Iterator&) noexcept = default;

    private:
        const CaptureLog<>* m_log = nullptr;
        std::uint32_t m_index = no_capture;
    };

    CaptureChildren(const CaptureLog<>& log, std::uint32_t parent) : m_log{&log}, m_parent{parent} {}

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] bool empty() const { return size() == 0; }
    CaptureView operator[](std::size_t index) const;
    [[nodiscard]] Iterator begin() const;
    [[nodiscard]] Iterator end() const { return {*m_log, no_capture}; }

private:
    const CaptureLog<>* m_log;
    std::uint32_t m_parent;
};

template<bool Store>
class CaptureLog : public CaptureNotesBase
{
public:
#if defined(PEGLIB_CAPTURE_STATS)
    explicit CaptureLog(CaptureStats* stats = nullptr)
        : CaptureNotesBase{stats}, m_undo{UndoAllocator{stats}}, m_records{RecordAllocator{stats}}
    {}

    [[nodiscard]] CaptureStats statistics(std::uint32_t root) const
    {
        auto result = m_stats != nullptr ? *m_stats : CaptureStats{};
        result.record_count = m_records.size();
        result.reserved_records = m_records.capacity();
        result.reserved_bytes = result.reserved_records * sizeof(CaptureRecord);
        result.undo_count = m_undo.size();
        result.undo_reserved_bytes = m_undo.capacity() * sizeof(SiblingUndo);
        if (root == no_capture) {
            return result;
        }
        std::vector<unsigned char> seen(m_records.size(), 0);
        std::vector<std::uint32_t> pending{root};
        while (!pending.empty()) {
            const auto index = pending.back();
            pending.pop_back();
            if (seen[index] != 0) {
                continue;
            }
            seen[index] = 1;
            ++result.reachable_records;
            const auto flags = m_records[index].flags;
            if ((flags & capture_has_winner) != 0) {
                ++result.records_choice;
            } else if (m_records[index].tag != combinator_tag) {
                ++((flags & node_diagnostic_only) != 0 ? result.records_diagnostic_only
                                                       : result.records_rule);
            } else if ((flags & capture_leaf) != 0) {
                ++result.records_leaf;
            } else if ((flags & node_diagnostic_only) != 0) {
                ++result.records_diagnostic_only;
            } else {
                ++result.records_container;
            }
            if ((flags & capture_shared) != 0) {
                ++result.records_shared;
            }
            for (auto child = first_child(index); child != no_capture;
                 child = next_sibling(child)) {
                pending.push_back(child);
            }
        }
        return result;
    }
#endif

    [[nodiscard]] CaptureMark mark() const noexcept { return {m_records.size(), m_undo.size()}; }
    void rewind(CaptureMark mark)
    {
#if defined(PEGLIB_CAPTURE_STATS)
        if (m_stats != nullptr) {
            ++m_stats->rewind_operations;
        }
#endif
        while (m_undo.size() > mark.undo) {
            const auto undo = m_undo.back();
            m_undo.pop_back();
            if (undo.index < mark.records) {
                m_records[undo.index].next_sibling = undo.previous;
            }
        }
#if defined(PEGLIB_CAPTURE_STATS)
        if (m_stats != nullptr) {
            m_stats->rewound_records += m_records.size() - mark.records;
        }
#endif
        m_records.resize(mark.records);
    }

    std::uint32_t open(std::size_t start)
    {
        if constexpr (!Store) {
            (void)start;
            return no_capture;
        } else {
            if (m_records.size() >= no_capture) {
                throw std::length_error{"peglib: too many captures"};
            }
            m_records.emplace_back();
            m_records.back().start = start;
            return static_cast<std::uint32_t>(m_records.size() - 1);
        }
    }

    // A value leaf's record. Without statistics this is open().
    [[nodiscard]] std::uint32_t open_leaf(std::size_t start)
    {
        const auto index = open(start);
#if defined(PEGLIB_CAPTURE_STATS)
        if constexpr (Store) {
            m_records[index].flags |= capture_leaf;
        }
#else
        (void)index;
#endif
        return index;
    }

    void add_child(std::uint32_t parent, std::uint32_t child)
    {
        if constexpr (!Store) {
            (void)parent;
            (void)child;
            return;
        } else {
            assert(parent != no_capture && child != no_capture);
            auto& parent_record = m_records[parent];
            set_next_sibling(child, no_capture);
            if (parent_record.first_child == no_capture) {
                parent_record.first_child = child;
            } else {
                set_next_sibling(parent_record.last_child, child);
            }
            parent_record.last_child = child;
            ++parent_record.child_count;
        }
    }

    void prepend_child(std::uint32_t parent, std::uint32_t child)
    {
        if constexpr (!Store) {
            (void)parent;
            (void)child;
            return;
        } else {
            assert(parent != no_capture && child != no_capture);
            auto& parent_record = m_records[parent];
            set_next_sibling(child, parent_record.first_child);
            if (parent_record.last_child == no_capture) {
                parent_record.last_child = child;
            }
            parent_record.first_child = child;
            ++parent_record.child_count;
        }
    }

    std::uint32_t share(std::uint32_t index)
    {
        if constexpr (!Store) {
            (void)index;
            return no_capture;
        } else {
            assert(index < m_records.size());
#if defined(PEGLIB_CAPTURE_STATS)
            if (m_stats != nullptr) {
                ++m_stats->shared_roots;
            }
#endif
            m_records[index].flags |= capture_shared;
            return index;
        }
    }

    void finish(std::uint32_t index, std::size_t end)
    {
        if constexpr (Store) {
            m_records[index].end = end;
        } else {
            (void)index;
            (void)end;
        }
    }
    void set_tag(std::uint32_t index, std::uint32_t tag)
    {
        if constexpr (Store) {
            m_records[index].tag = tag;
        } else {
            (void)index;
            (void)tag;
        }
    }
    void set_winner(std::uint32_t index, std::size_t winner)
    {
        if constexpr (Store) {
            if (winner >= combinator_tag) {
                throw std::length_error{"peglib: too many alternation branches"};
            }
            auto& record = m_records[index];
            assert(record.tag == combinator_tag);
            record.tag = static_cast<std::uint32_t>(winner);
            record.flags |= capture_has_winner;
        } else {
            (void)index;
            (void)winner;
        }
    }
    void add_flags(std::uint32_t index, std::uint32_t flags)
    {
        if constexpr (Store) {
            m_records[index].flags |= flags;
        } else {
            (void)index;
            (void)flags;
        }
    }
    [[nodiscard]] bool has_recovery(std::uint32_t index) const
    {
        if constexpr (Store) {
            return (m_records[index].flags & node_has_recovery) != 0;
        } else {
            (void)index;
            return false;
        }
    }

    [[nodiscard]] const CaptureRecord& record(std::uint32_t index) const
    {
        assert(index < m_records.size());
        return m_records[index];
    }
    [[nodiscard]] std::uint32_t first_child(std::uint32_t index) const
    {
        return record(index).first_child;
    }
    [[nodiscard]] std::uint32_t next_sibling(std::uint32_t index) const
    {
        return record(index).next_sibling;
    }
    [[nodiscard]] std::uint32_t child_count(std::uint32_t index) const
    {
        return record(index).child_count;
    }

    CaptureView view(std::uint32_t index) const;
    [[nodiscard]] std::size_t size() const noexcept { return m_records.size(); }

private:
    struct SiblingUndo
    {
        std::uint32_t index;
        std::uint32_t previous;
    };

    void set_next_sibling(std::uint32_t index, std::uint32_t next)
    {
        auto& record = m_records[index];
        if (record.next_sibling == next) {
            return;
        }
        if ((record.flags & capture_shared) != 0) {
            m_undo.push_back({index, record.next_sibling});
        }
        record.next_sibling = next;
    }

#if defined(PEGLIB_CAPTURE_STATS)
    using RecordAllocator = CaptureAllocator<CaptureRecord>;
    using UndoAllocator = CaptureAllocator<SiblingUndo>;
    using Records = CaptureSegments<CaptureRecord, RecordAllocator>;
    std::vector<SiblingUndo, UndoAllocator> m_undo;
#else
    using Records = CaptureSegments<CaptureRecord>;
    std::vector<SiblingUndo> m_undo;
#endif
    Records m_records;
};

class CaptureView
{
public:
    CaptureView(const CaptureLog<>& log, std::uint32_t index)
        : start{log.record(index).start}, end{log.record(index).end},
          alt_winner{winner(log.record(index))}, tag{view_tag(log.record(index))},
          flags{log.record(index).flags &
                (node_recovered | node_has_recovery | node_diagnostic_only)},
          children{log, index}
    {}

private:
    [[nodiscard]] static std::size_t winner(const CaptureRecord& record)
    {
        return (record.flags & capture_has_winner) != 0 ? record.tag
                                                        : static_cast<std::size_t>(-1);
    }
    [[nodiscard]] static std::uint32_t view_tag(const CaptureRecord& record)
    {
        return (record.flags & capture_has_winner) != 0 ? combinator_tag : record.tag;
    }

public:

    [[nodiscard]] bool recovered() const noexcept { return (flags & node_recovered) != 0; }
    [[nodiscard]] bool has_recovery() const noexcept { return (flags & node_has_recovery) != 0; }
    [[nodiscard]] bool diagnostic_only() const noexcept
    {
        return (flags & node_diagnostic_only) != 0;
    }

    std::size_t start;
    std::size_t end;
    std::size_t alt_winner;
    std::uint32_t tag;
    std::uint32_t flags;
    CaptureChildren children;
};

template<bool Store>
CaptureView CaptureLog<Store>::view(std::uint32_t index) const
{
    static_assert(Store, "recognition-only capture logs have no views");
    return {*this, index};
}

inline CaptureView CaptureChildren::Iterator::operator*() const
{
    assert(m_index != no_capture);
    return CaptureView{*m_log, m_index};
}

inline CaptureChildren::Iterator& CaptureChildren::Iterator::operator++()
{
    m_index = m_log->next_sibling(m_index);
    return *this;
}

inline std::size_t CaptureChildren::size() const
{
    return m_log->child_count(m_parent);
}

inline CaptureView CaptureChildren::operator[](std::size_t index) const
{
    assert(index < size());
    auto it = begin();
    for (std::size_t i = 0; i < index; ++i) {
        ++it;
    }
    return *it;
}

inline CaptureChildren::Iterator CaptureChildren::begin() const
{
    return {*m_log, m_log->first_child(m_parent)};
}

// The sparse log: the semantic events of a parse, in the order the fold
// reads them (capture_fold.h). An event that heads others, a rule's, an
// alternation's or a repetition's, is opened before them and closed once
// they are written; a leaf is one complete event. Backtracking is a
// truncation: no event links to another, so there is nothing to undo.
// Store false keeps the control flow and no event, the control the phases
// measure against.
template<bool Store = true>
class EventLog : public CaptureNotesBase
{
#if defined(PEGLIB_CAPTURE_STATS)
    using EventAllocator = CaptureAllocator<SemanticEvent>;
    using Segments = CaptureSegments<SemanticEvent, EventAllocator>;
#else
    using Segments = CaptureSegments<SemanticEvent>;
#endif

public:
#if defined(PEGLIB_CAPTURE_STATS)
    explicit EventLog(CaptureStats* stats = nullptr)
        : CaptureNotesBase{stats}, m_events{EventAllocator{stats}}
    {}
#else
    EventLog() = default;
#endif

    static constexpr std::size_t block_size = Segments::block_size;

    [[nodiscard]] CaptureMark mark() const noexcept { return {m_events.size(), 0}; }

    void rewind(CaptureMark mark)
    {
#if defined(PEGLIB_CAPTURE_STATS)
        if (m_stats != nullptr) {
            ++m_stats->rewind_operations;
            m_stats->events_rewound += m_events.size() - mark.records;
        }
#else
        (void)mark;
#endif
        m_events.resize(mark.records);
    }

    // The event that heads others. close() sets where its range and its
    // events end.
    [[nodiscard]] std::uint32_t open(EventKind kind, std::size_t start)
    {
        note_written();
        if constexpr (!Store) {
            (void)kind;
            (void)start;
            return no_capture;
        } else {
            reserve_one();
            const auto index = static_cast<std::uint32_t>(m_events.size());
            m_events.emplace_back(SemanticEvent{start,
                                                start,
                                                static_cast<std::uint32_t>(kind),
                                                0,
                                                index + 1,
                                                0});
            return index;
        }
    }
    void close(std::uint32_t index, std::size_t end)
    {
        if constexpr (Store) {
            auto& event = m_events[index];
            event.source_end = end;
            event.subtree_end = static_cast<std::uint32_t>(m_events.size());
        } else {
            (void)index;
            (void)end;
        }
    }
    void set_winner(std::uint32_t index, std::size_t winner)
    {
        if constexpr (Store) {
            if (winner >= combinator_tag) {
                throw std::length_error{"peglib: too many alternation branches"};
            }
            assert(m_events[index].kind == static_cast<std::uint32_t>(EventKind::choice));
            m_events[index].auxiliary = static_cast<std::uint32_t>(winner);
        } else {
            (void)index;
            (void)winner;
        }
    }
    void set_count(std::uint32_t index, std::size_t count)
    {
        if constexpr (Store) {
            assert(m_events[index].kind == static_cast<std::uint32_t>(EventKind::repetition));
            m_events[index].auxiliary = static_cast<std::uint32_t>(count);
        } else {
            (void)index;
            (void)count;
        }
    }
    // A value leaf's event, complete. What a parent gets: the index after it.
    [[nodiscard]] std::uint32_t leaf(std::size_t start, std::size_t end)
    {
        note_written();
        if constexpr (!Store) {
            (void)start;
            (void)end;
            return no_capture;
        } else {
            reserve_one();
            const auto index = static_cast<std::uint32_t>(m_events.size());
            m_events.emplace_back(SemanticEvent{start,
                                                end,
                                                static_cast<std::uint32_t>(EventKind::leaf),
                                                0,
                                                index + 1,
                                                0});
            return index + 1;
        }
    }

    [[nodiscard]] std::size_t size() const noexcept { return m_events.size(); }
    [[nodiscard]] const SemanticEvent& operator[](std::size_t index) const
    {
        return m_events[index];
    }
    // The block of storage holding the event `index`: for a fold's cursor.
    [[nodiscard]] const SemanticEvent* block_at(std::size_t index) const
    {
        return m_events.block_at(index);
    }

#if defined(PEGLIB_CAPTURE_STATS)
    // The events up to `end`, by kind.
    [[nodiscard]] CaptureStats statistics(std::uint32_t end) const
    {
        auto result = m_stats != nullptr ? *m_stats : CaptureStats{};
        result.reserved_records = m_events.capacity();
        result.reserved_bytes = result.reserved_records * sizeof(SemanticEvent);
        const auto count = std::min<std::size_t>(end, m_events.size());
        result.events = count;
        for (std::size_t index = 0; index < count; ++index) {
            switch (static_cast<EventKind>(m_events[index].kind)) {
            case EventKind::rule:
                ++result.events_rule;
                break;
            case EventKind::leaf:
                ++result.events_leaf;
                break;
            case EventKind::choice:
                ++result.events_choice;
                break;
            case EventKind::repetition:
                ++result.events_repetition;
                break;
            }
        }
        return result;
    }
#endif

private:
    void reserve_one()
    {
        if (m_events.size() >= no_capture) {
            throw std::length_error{"peglib: too many events"};
        }
    }
    void note_written()
    {
#if defined(PEGLIB_CAPTURE_STATS)
        if (m_stats != nullptr) {
            ++m_stats->events_written;
        }
#endif
    }

    Segments m_events;
};

struct CapturePrefixUnsupported
{};

struct CaptureResult
{
    bool success = false;
    bool aborted = false;
    std::uint32_t capture = no_capture;

    constexpr CaptureResult() = default;
    constexpr CaptureResult(bool success_, std::uint32_t capture_, bool aborted_ = false)
        : success{success_}, aborted{aborted_}, capture{capture_}
    {}

    [[nodiscard]] explicit operator bool() const noexcept { return success; }
};

template<class Ctx>
struct CaptureRuleState
{
    typename Ctx::LRFrame* frame;
    CaptureResult result;
    CaptureRuleState* next;
};

template<class Ctx>
struct CaptureRecognitionContext : Ctx
{
    using Ctx::Ctx;
    using capture_base = Ctx;
    static constexpr bool store_captures = false;
};

template<class Ctx, class = void>
struct CaptureBase
{
    using type = Ctx;
};
template<class Ctx>
struct CaptureBase<Ctx, std::void_t<typename Ctx::capture_base>>
{
    using type = typename Ctx::capture_base;
};

template<class Ctx, class = void>
inline constexpr bool store_captures_v = true;
template<class Ctx>
inline constexpr bool store_captures_v<Ctx, std::void_t<decltype(Ctx::store_captures)>> =
    Ctx::store_captures;

// What a capture run keeps besides the input: the log, and the active
// left-recursive rules. `Sparse` selects the executor's output: the linked
// graph (CaptureLog), or semantic events in the order the fold reads them
// (EventLog), which has no seed graph. parse_ast_capture chooses by the rule
// it starts from (capture_sparse_v): a rule that reaches no left recursion
// records events, any other keeps the graph. `Cut` selects the tracked
// backtrack/cut protocol or the entry-proven cut-free protocol.
struct CaptureCutTracked
{
    static constexpr bool track_cut = true;
};
struct CaptureCutFree
{
    static constexpr bool track_cut = false;
};

template<class Ctx, bool Sparse = false, class Cut = CaptureCutTracked>
struct CaptureContext
{
    static constexpr bool track_cut = Cut::track_cut;
#if defined(PEGLIB_CAPTURE_STATS)
    explicit CaptureContext(Ctx& input_, CaptureStats* stats = nullptr) : input{&input_}, log{stats}
    {}
#else
    explicit CaptureContext(Ctx& input_) : input{&input_} {}
#endif

    using Log = std::conditional_t<Sparse,
                                   EventLog<store_captures_v<Ctx>>,
                                   CaptureLog<store_captures_v<Ctx>>>;
    Ctx* input;
    Log log;
    CaptureRuleState<Ctx>* rules = nullptr;
    bool prefix_probe = false;
#if defined(PEGLIB_CAPTURE_STATS)
    std::size_t active_rules = 0;
#endif
};

template<class F>
inline constexpr bool capture_builtin_pred_v = false;
template<>
inline constexpr bool capture_builtin_pred_v<digit_fn> = true;
template<>
inline constexpr bool capture_builtin_pred_v<xdigit_fn> = true;
template<>
inline constexpr bool capture_builtin_pred_v<alpha_fn> = true;
template<>
inline constexpr bool capture_builtin_pred_v<alnum_fn> = true;
template<>
inline constexpr bool capture_builtin_pred_v<upper_fn> = true;
template<>
inline constexpr bool capture_builtin_pred_v<lower_fn> = true;
template<>
inline constexpr bool capture_builtin_pred_v<space_fn> = true;
template<>
inline constexpr bool capture_builtin_pred_v<blank_fn> = true;
template<>
inline constexpr bool capture_builtin_pred_v<punct_fn> = true;

// A functor that declares F::classified has a class; whether that class is
// given for a Context's element type is asked of the trait for that type.
template<class F, class = void>
inline constexpr bool capture_pred_classified_v = false;
template<class F>
inline constexpr bool capture_pred_classified_v<F, std::void_t<decltype(F::classified)>> =
    F::classified;

template<class F>
inline constexpr bool capture_first_pred_v = capture_builtin_pred_v<F> ||
                                             capture_pred_classified_v<F>;

template<class F, class = void>
inline constexpr bool capture_matcher_classified_v = false;
template<class F>
inline constexpr bool capture_matcher_classified_v<
    F,
    std::void_t<decltype(F::classified), decltype(F::zero_width)>> = F::classified;

// A matcher without a zero_width declaration may match empty.
template<class F, class = void>
inline constexpr bool capture_matcher_zero_width_v = true;
template<class F>
inline constexpr bool capture_matcher_zero_width_v<F, std::void_t<decltype(F::zero_width)>> =
    F::zero_width;

template<class Ctx, bool Sparse, class Cut, class F>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const pred_t<F>& e)
{
    if constexpr (!capture_first_pred_v<F>) {
        if (ctx.prefix_probe) {
            throw CapturePrefixUnsupported{};
        }
    }
    auto result = e.parse(*ctx.input);
    return {result.success, no_capture, result.aborted};
}

template<class E>
inline constexpr bool capture_plain_leaf_v = false;
template<class V>
inline constexpr bool capture_plain_leaf_v<ch<V>> = true;
template<class V>
inline constexpr bool capture_plain_leaf_v<rng_t<V>> = true;
template<std::size_t N>
inline constexpr bool capture_plain_leaf_v<set_t<N>> = true;
template<std::size_t N>
inline constexpr bool capture_plain_leaf_v<lit_t<N>> = true;
template<class T, class V>
inline constexpr bool capture_plain_leaf_v<tok_is<T, V>> = true;
template<>
inline constexpr bool capture_plain_leaf_v<any_t> = true;
template<>
inline constexpr bool capture_plain_leaf_v<eof_t> = true;
template<>
inline constexpr bool capture_plain_leaf_v<eol_t> = true;
template<>
inline constexpr bool capture_plain_leaf_v<eps_t> = true;

// What a bound expression contributes to the output: nothing, a leaf's
// range, a rule boundary, a choice with its winner, a repetition with its
// count, or a shared subgraph. A sequence has no event of its own: its value
// is its children's, in order. The sparse log is these kinds exactly (a
// minimal rule boundary, a void body without an action, records nothing
// there); the linked graph goes by produces_node alone, whether the
// expression yields a value.
enum class CaptureOutput : unsigned char
{
    none,
    leaf,
    rule,
    choice,
    repetition,
    shared_graph
};

template<bool ProducesNode, CaptureOutput Kind, bool Minimal = false>
struct capture_output_plan
{
    static constexpr bool produces_node = ProducesNode;
    static constexpr CaptureOutput kind = Kind;
    // A rule boundary kept for diagnostics alone: a void body and no action.
    static constexpr bool minimal = Minimal;
};

template<class E, class Ctx>
struct OutputPlan
    : capture_output_plan<E::template produces_node<Ctx>,
                          E::template produces_node<Ctx> ? CaptureOutput::leaf : CaptureOutput::none>
{};
template<bool Skip, class... A, class Ctx>
struct OutputPlan<seq<Skip, A...>, Ctx>
    : capture_output_plan<seq<Skip, A...>::template produces_node<Ctx>, CaptureOutput::none>
{};
template<class... A, class Ctx>
struct OutputPlan<alt<A...>, Ctx>
    : capture_output_plan<alt<A...>::template produces_node<Ctx>,
                          alt<A...>::template produces_node<Ctx> ? CaptureOutput::choice
                                                                : CaptureOutput::none>
{};
template<bool Skip, class A, class Ctx>
struct OutputPlan<star<Skip, A>, Ctx>
    : capture_output_plan<star<Skip, A>::template produces_node<Ctx>,
                          star<Skip, A>::template produces_node<Ctx> ? CaptureOutput::repetition
                                                                    : CaptureOutput::none>
{};
template<bool Skip, class A, class Ctx>
struct OutputPlan<plus<Skip, A>, Ctx>
    : capture_output_plan<plus<Skip, A>::template produces_node<Ctx>,
                          plus<Skip, A>::template produces_node<Ctx> ? CaptureOutput::repetition
                                                                     : CaptureOutput::none>
{};
template<bool Skip, class A, class Ctx>
struct OutputPlan<times<Skip, A>, Ctx>
    : capture_output_plan<times<Skip, A>::template produces_node<Ctx>,
                          times<Skip, A>::template produces_node<Ctx> ? CaptureOutput::repetition
                                                                      : CaptureOutput::none>
{};
template<bool Skip, class A, class Ctx>
struct OutputPlan<opt<Skip, A>, Ctx>
    : capture_output_plan<opt<Skip, A>::template produces_node<Ctx>,
                          opt<Skip, A>::template produces_node<Ctx> ? CaptureOutput::repetition
                                                                   : CaptureOutput::none>
{};

template<class E, class Ctx, bool Sparse, class Cut>
struct SeparatedListPlan : std::false_type
{};

template<class E, class Ctx, bool Sparse, class Cut>
CaptureResult capture_separated_list(CaptureContext<Ctx, Sparse, Cut>& ctx, const E& e);

template<class Ctx, bool Sparse, class Cut, class E>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const E& e)
{
    if constexpr (!capture_plain_leaf_v<E>) {
        if (ctx.prefix_probe) {
            throw CapturePrefixUnsupported{};
        }
    }
    static_assert(!OutputPlan<E, Ctx>::produces_node,
                  "peglib: this value leaf has no capture adapter");
    auto result = e.parse(*ctx.input);
    return {result.success, no_capture, result.aborted};
}

// What a value leaf leaves behind, for input it matched from `start` to
// `end`: its record, or in a sparse log its event. The capture is what a
// parent links, or nothing to link: the record's index there, in a sparse
// log the index after the event.
template<class Ctx, bool Sparse, class Cut>
CaptureResult capture_value_leaf(CaptureContext<Ctx, Sparse, Cut>& ctx, std::size_t start, std::size_t end)
{
    if constexpr (Sparse) {
        return {true, ctx.log.leaf(start, end)};
    } else {
        const auto capture = ctx.log.open_leaf(start);
        ctx.log.finish(capture, end);
        return {true, capture};
    }
}

template<class Ctx, bool Sparse, class Cut, class E>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const tok_t<E>& e)
{
    const std::size_t start = ctx.input->mark();
    auto result = capture_expr(ctx, e.inner);
    if (!result.success) {
        return {false, no_capture, result.aborted};
    }
    return capture_value_leaf(ctx, start, ctx.input->mark());
}

template<class Ctx, bool Sparse, class Cut, std::size_t N>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const tok_lit_t<N>& e)
{
    const std::size_t start = ctx.input->mark();
    auto result = lit_t<N>{e.text}.parse(*ctx.input);
    if (!result.success) {
        return {false, no_capture, result.aborted};
    }
    return capture_value_leaf(ctx, start, ctx.input->mark());
}

template<class Ctx, bool Sparse, class Cut, class F>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const matcher_t<F>& e)
{
    if (ctx.prefix_probe) {
        throw CapturePrefixUnsupported{};
    }
    const std::size_t start = ctx.input->mark();
    std::optional<Span> consumed = e.f(*ctx.input, Span{start, start});
    if (!consumed) {
        return {};
    }
    ctx.input->reset(consumed->end);
    return capture_value_leaf(ctx, start, consumed->end);
}

template<class E>
inline constexpr bool capture_lr_leaf_v = false;
template<class F>
inline constexpr bool capture_lr_leaf_v<pred_t<F>> = true;
template<>
inline constexpr bool capture_lr_leaf_v<any_t> = true;
template<>
inline constexpr bool capture_lr_leaf_v<eof_t> = true;
template<>
inline constexpr bool capture_lr_leaf_v<eol_t> = true;
template<class V>
inline constexpr bool capture_lr_leaf_v<ch<V>> = true;
template<class V>
inline constexpr bool capture_lr_leaf_v<rng_t<V>> = true;
template<std::size_t N>
inline constexpr bool capture_lr_leaf_v<set_t<N>> = true;
template<std::size_t N>
inline constexpr bool capture_lr_leaf_v<lit_t<N>> = true;
template<class T, class V>
inline constexpr bool capture_lr_leaf_v<tok_is<T, V>> = true;
template<class E>
inline constexpr bool capture_lr_leaf_v<tok_t<E>> = capture_lr_leaf_v<E>;
template<std::size_t N>
inline constexpr bool capture_lr_leaf_v<tok_lit_t<N>> = true;
template<class F>
inline constexpr bool capture_lr_leaf_v<matcher_t<F>> = true;
template<>
inline constexpr bool capture_lr_leaf_v<eps_t> = true;
template<>
inline constexpr bool capture_lr_leaf_v<cut_t> = true;

enum class CaptureScopeEffect : unsigned
{
    none = 0,
    cut = 1,
    floor = 2,
    unknown = 4
};

constexpr CaptureScopeEffect operator|(CaptureScopeEffect a, CaptureScopeEffect b) noexcept
{
    return static_cast<CaptureScopeEffect>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}

template<class E>
struct capture_local_scope_effects
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::unknown>
{};
template<class F>
struct capture_local_scope_effects<pred_t<F>>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<>
struct capture_local_scope_effects<any_t>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<>
struct capture_local_scope_effects<eof_t>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<>
struct capture_local_scope_effects<eol_t>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<class V>
struct capture_local_scope_effects<ch<V>>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<class V>
struct capture_local_scope_effects<rng_t<V>>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<std::size_t N>
struct capture_local_scope_effects<set_t<N>>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<std::size_t N>
struct capture_local_scope_effects<lit_t<N>>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<class T, class V>
struct capture_local_scope_effects<tok_is<T, V>>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<std::size_t N>
struct capture_local_scope_effects<tok_lit_t<N>>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<>
struct capture_local_scope_effects<eps_t>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::none>
{};
template<>
struct capture_local_scope_effects<cut_t>
    : std::integral_constant<CaptureScopeEffect, CaptureScopeEffect::cut>
{};
template<class F>
struct capture_local_scope_effects<matcher_t<F>>
    : std::integral_constant<CaptureScopeEffect,
                             capture_matcher_classified_v<F> ? CaptureScopeEffect::none
                                                            : CaptureScopeEffect::unknown>
{};
template<class E>
struct capture_local_scope_effects<tok_t<E>> : capture_local_scope_effects<E>
{};
template<bool Skip, class... A>
struct capture_local_scope_effects<seq<Skip, A...>>
{
    static constexpr CaptureScopeEffect value =
        (CaptureScopeEffect::none | ... | capture_local_scope_effects<A>::value);
};
template<class... A>
struct capture_local_scope_effects<alt<A...>>
{
    static constexpr CaptureScopeEffect value =
        (CaptureScopeEffect::none | ... | capture_local_scope_effects<A>::value);
};
template<bool Skip, class A>
struct capture_local_scope_effects<star<Skip, A>>
{
    static constexpr CaptureScopeEffect value =
        CaptureScopeEffect::floor | capture_local_scope_effects<A>::value;
};
template<bool Skip, class A>
struct capture_local_scope_effects<plus<Skip, A>>
{
    static constexpr CaptureScopeEffect value =
        CaptureScopeEffect::floor | capture_local_scope_effects<A>::value;
};
template<bool Skip, class A>
struct capture_local_scope_effects<opt<Skip, A>> : capture_local_scope_effects<A>
{};
template<bool Skip, class A>
struct capture_local_scope_effects<times<Skip, A>> : capture_local_scope_effects<A>
{};
template<class A>
struct capture_local_scope_effects<not_<A>> : capture_local_scope_effects<A>
{};
template<class A>
struct capture_local_scope_effects<and_<A>> : capture_local_scope_effects<A>
{};
template<class A>
struct capture_local_scope_effects<lexeme<A>> : capture_local_scope_effects<A>
{};
template<class A>
struct capture_local_scope_effects<commit<A>>
{
    static constexpr CaptureScopeEffect value =
        CaptureScopeEffect::cut | capture_local_scope_effects<A>::value;
};
template<class A>
struct capture_local_scope_effects<attempt<A>>
{
    static constexpr CaptureScopeEffect value =
        CaptureScopeEffect::cut | capture_local_scope_effects<A>::value;
};

template<class E, class Seen = typelist<>>
struct capture_requires_cut_scope : std::true_type
{};
template<class F, class Seen>
struct capture_requires_cut_scope<pred_t<F>, Seen> : std::false_type
{};
template<class Seen>
struct capture_requires_cut_scope<any_t, Seen> : std::false_type
{};
template<class Seen>
struct capture_requires_cut_scope<eof_t, Seen> : std::false_type
{};
template<class Seen>
struct capture_requires_cut_scope<eol_t, Seen> : std::false_type
{};
template<class V, class Seen>
struct capture_requires_cut_scope<ch<V>, Seen> : std::false_type
{};
template<class V, class Seen>
struct capture_requires_cut_scope<rng_t<V>, Seen> : std::false_type
{};
template<std::size_t N, class Seen>
struct capture_requires_cut_scope<set_t<N>, Seen> : std::false_type
{};
template<std::size_t N, class Seen>
struct capture_requires_cut_scope<lit_t<N>, Seen> : std::false_type
{};
template<class T, class V, class Seen>
struct capture_requires_cut_scope<tok_is<T, V>, Seen> : std::false_type
{};
template<class E, class Seen>
struct capture_requires_cut_scope<tok_t<E>, Seen> : capture_requires_cut_scope<E, Seen>
{};
template<std::size_t N, class Seen>
struct capture_requires_cut_scope<tok_lit_t<N>, Seen> : std::false_type
{};
template<class Seen>
struct capture_requires_cut_scope<eps_t, Seen> : std::false_type
{};
template<class G, class Tag, bool Skip, class... Seen>
struct capture_requires_cut_scope<bound_rule<G, Tag, Skip>, typelist<Seen...>>
{
    using Rule = bound_rule<G, Tag, Skip>;
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    static constexpr bool value = [] {
        if constexpr (sizeof...(Seen) != 0) {
            return true;
        } else {
            return capture_requires_cut_scope<Body, typelist<Rule>>::value;
        }
    }();
};
template<bool Skip, class... A, class Seen>
struct capture_requires_cut_scope<seq<Skip, A...>, Seen> : std::disjunction<capture_requires_cut_scope<A, Seen>...>
{};
template<class... A, class Seen>
struct capture_requires_cut_scope<alt<A...>, Seen> : std::disjunction<capture_requires_cut_scope<A, Seen>...>
{};
template<bool Skip, class A, class Seen>
struct capture_requires_cut_scope<star<Skip, A>, Seen> : std::true_type
{};
template<bool Skip, class A, class Seen>
struct capture_requires_cut_scope<plus<Skip, A>, Seen> : std::true_type
{};
template<bool Skip, class A, class Seen>
struct capture_requires_cut_scope<opt<Skip, A>, Seen> : capture_requires_cut_scope<A, Seen>
{};
template<bool Skip, class A, class Seen>
struct capture_requires_cut_scope<times<Skip, A>, Seen> : capture_requires_cut_scope<A, Seen>
{};
template<class A, class Seen>
struct capture_requires_cut_scope<not_<A>, Seen> : capture_requires_cut_scope<A, Seen>
{};
template<class A, class Seen>
struct capture_requires_cut_scope<and_<A>, Seen> : capture_requires_cut_scope<A, Seen>
{};
template<class A, class Seen>
struct capture_requires_cut_scope<lexeme<A>, Seen> : capture_requires_cut_scope<A, Seen>
{};
template<class A, class Seen>
struct capture_requires_cut_scope<attempt<A>, Seen> : capture_requires_cut_scope<A, Seen>
{};

template<class E, class Ctx, class Cut, bool Active = Cut::track_cut && capture_requires_cut_scope<E>::value>
class CaptureCutScope;
template<class E, class Ctx, class Cut>
class CaptureCutScope<E, Ctx, Cut, true>
{
public:
    CaptureCutScope(Ctx& input, typename Ctx::Scope scope) : m_input{input}
    {
        m_input.init_cut(scope);
    }
    ~CaptureCutScope() { m_input.remove_cut(); }

private:
    Ctx& m_input;
};
template<class E, class Ctx, class Cut>
class CaptureCutScope<E, Ctx, Cut, false>
{
public:
    CaptureCutScope(Ctx&, typename Ctx::Scope) {}
};

template<class Ctx, class Cut, bool Active = Cut::track_cut>
class CaptureCutProtocolScope;
template<class Ctx, class Cut>
class CaptureCutProtocolScope<Ctx, Cut, true>
{
public:
    CaptureCutProtocolScope(Ctx& input, typename Ctx::Scope scope) : m_input{input}
    {
        m_input.init_cut(scope);
    }
    ~CaptureCutProtocolScope() { m_input.remove_cut(); }

private:
    Ctx& m_input;
};
template<class Ctx, class Cut>
class CaptureCutProtocolScope<Ctx, Cut, false>
{
public:
    CaptureCutProtocolScope(Ctx&, typename Ctx::Scope) {}
};

template<class E, class Seen = typelist<>>
struct capture_nullable : std::true_type
{};
template<class F, class Seen>
struct capture_nullable<pred_t<F>, Seen> : std::false_type
{};
template<class Seen>
struct capture_nullable<any_t, Seen> : std::false_type
{};
template<class Seen>
struct capture_nullable<eof_t, Seen> : std::true_type
{};
template<class Seen>
struct capture_nullable<eol_t, Seen> : std::true_type
{};
template<class V, class Seen>
struct capture_nullable<ch<V>, Seen> : std::false_type
{};
template<class V, class Seen>
struct capture_nullable<rng_t<V>, Seen> : std::false_type
{};
template<std::size_t N, class Seen>
struct capture_nullable<set_t<N>, Seen> : std::false_type
{};
template<std::size_t N, class Seen>
struct capture_nullable<lit_t<N>, Seen> : std::bool_constant<N == 1>
{};
template<class T, class V, class Seen>
struct capture_nullable<tok_is<T, V>, Seen> : std::false_type
{};
template<class E, class Seen>
struct capture_nullable<tok_t<E>, Seen> : std::false_type
{};
template<std::size_t N, class Seen>
struct capture_nullable<tok_lit_t<N>, Seen> : std::bool_constant<N == 1>
{};
template<class F, class Seen>
struct capture_nullable<matcher_t<F>, Seen> : std::true_type
{};
template<class Seen>
struct capture_nullable<eps_t, Seen> : std::true_type
{};
template<class Seen>
struct capture_nullable<cut_t, Seen> : std::true_type
{};
template<class G, class Tag, bool Skip, class... Seen>
struct capture_nullable<bound_rule<G, Tag, Skip>, typelist<Seen...>> : std::true_type
{};
template<bool Skip, class... A, class Seen>
struct capture_nullable<seq<Skip, A...>, Seen> : std::conjunction<capture_nullable<A, Seen>...>
{};
template<class... A, class Seen>
struct capture_nullable<alt<A...>, Seen> : std::disjunction<capture_nullable<A, Seen>...>
{};
template<bool Skip, class A, class Seen>
struct capture_nullable<star<Skip, A>, Seen> : std::true_type
{};
template<bool Skip, class A, class Seen>
struct capture_nullable<plus<Skip, A>, Seen> : capture_nullable<A, Seen>
{};
template<bool Skip, class A, class Seen>
struct capture_nullable<opt<Skip, A>, Seen> : std::true_type
{};
template<bool Skip, class A, class Seen>
struct capture_nullable<times<Skip, A>, Seen> : std::true_type
{};
template<class A, class Seen>
struct capture_nullable<not_<A>, Seen> : std::true_type
{};
template<class A, class Seen>
struct capture_nullable<and_<A>, Seen> : std::true_type
{};
template<class A, class Seen>
struct capture_nullable<lexeme<A>, Seen> : capture_nullable<A, Seen>
{};
template<class A, class Seen>
struct capture_nullable<commit<A>, Seen> : capture_nullable<A, Seen>
{};
template<class A, class Seen>
struct capture_nullable<attempt<A>, Seen> : capture_nullable<A, Seen>
{};

template<class G, class Target, class E, class Seen = typelist<>>
struct capture_left_reentry : std::bool_constant<!capture_lr_leaf_v<E>>
{};
template<class G, class Target, class Tag, bool Skip, class... Seen>
struct capture_left_reentry<G, Target, bound_rule<G, Tag, Skip>, typelist<Seen...>>
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    static constexpr bool value = [] {
        if constexpr (std::is_same_v<Tag, Target>) {
            return true;
        } else if constexpr ((std::is_same_v<Tag, Seen> || ...)) {
            return false;
        } else {
            return capture_left_reentry<G, Target, Body, typelist<Seen..., Tag>>::value;
        }
    }();
};
template<class G, class Target, class Seen, class... A>
struct capture_left_sequence;
template<class G, class Target, class Seen>
struct capture_left_sequence<G, Target, Seen> : std::false_type
{};
template<class G, class Target, class Seen, class A, class... Rest>
struct capture_left_sequence<G, Target, Seen, A, Rest...>
    : std::bool_constant<capture_left_reentry<G, Target, A, Seen>::value ||
                         (capture_nullable<A, Seen>::value &&
                          capture_left_sequence<G, Target, Seen, Rest...>::value)>
{};
template<class G, class Target, bool Skip, class... A, class Seen>
struct capture_left_reentry<G, Target, seq<Skip, A...>, Seen>
    : capture_left_sequence<G, Target, Seen, A...>
{};
template<class G, class Target, class... A, class Seen>
struct capture_left_reentry<G, Target, alt<A...>, Seen>
    : std::disjunction<capture_left_reentry<G, Target, A, Seen>...>
{};
template<class G, class Target, bool Skip, class A, class Seen>
struct capture_left_reentry<G, Target, star<Skip, A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, bool Skip, class A, class Seen>
struct capture_left_reentry<G, Target, plus<Skip, A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, bool Skip, class A, class Seen>
struct capture_left_reentry<G, Target, opt<Skip, A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, bool Skip, class A, class Seen>
struct capture_left_reentry<G, Target, times<Skip, A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct capture_left_reentry<G, Target, not_<A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct capture_left_reentry<G, Target, and_<A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct capture_left_reentry<G, Target, lexeme<A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct capture_left_reentry<G, Target, commit<A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct capture_left_reentry<G, Target, attempt<A>, Seen>
    : capture_left_reentry<G, Target, A, Seen>
{};

template<class G, class Tag, bool Skip, class Body>
inline constexpr bool capture_may_left_recurse_v =
    capture_left_reentry<G, Tag, Body, typelist<Tag>>::value;

// One walk over all rule references selects the executor and proves its cut
// capability. A rule on the path adds neither left recursion nor a scope
// effect; concrete effects always have a finite path without that repetition.
// The walk is instantiated once per (expression, path of rules), at the entry.
template<class G, class E, class Seen = typelist<>>
struct capture_reaches_lr : std::false_type
{
    static constexpr CaptureScopeEffect scope_effects = capture_local_scope_effects<E>::value;
};
template<class G, class Tag, bool Skip, class Path, bool OnPath, bool Recover>
struct capture_rule_reachability;
template<class G, class Tag, bool Skip, class... Seen, bool Recover>
struct capture_rule_reachability<G, Tag, Skip, typelist<Seen...>, true, Recover> : std::false_type
{
    static constexpr CaptureScopeEffect scope_effects = CaptureScopeEffect::none;
};
template<class G, class Tag, bool Skip, class... Seen, bool Recover>
struct capture_rule_reachability<G, Tag, Skip, typelist<Seen...>, false, Recover>
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    using Next = capture_reaches_lr<G, Body, typelist<Seen..., Tag>>;
    static constexpr bool value = capture_may_left_recurse_v<G, Tag, Skip, Body> || Next::value;
    static constexpr CaptureScopeEffect scope_effects =
        Recover ? CaptureScopeEffect::unknown : Next::scope_effects;
};
template<class G, class Tag, bool Skip, class... Seen>
struct capture_reaches_lr<G, bound_rule<G, Tag, Skip>, typelist<Seen...>>
    : capture_rule_reachability<G,
                                Tag,
                                Skip,
                                typelist<Seen...>,
                                (std::is_same_v<Tag, Seen> || ...),
                                Tag::template has_recover<G>()>
{};
template<class G, bool Skip, class... A, class Seen>
struct capture_reaches_lr<G, seq<Skip, A...>, Seen>
    : std::bool_constant<(capture_reaches_lr<G, A, Seen>::value || ...)>
{
    static constexpr CaptureScopeEffect scope_effects =
        (CaptureScopeEffect::none | ... | capture_reaches_lr<G, A, Seen>::scope_effects);
};
template<class G, class... A, class Seen>
struct capture_reaches_lr<G, alt<A...>, Seen>
    : std::bool_constant<(capture_reaches_lr<G, A, Seen>::value || ...)>
{
    static constexpr CaptureScopeEffect scope_effects =
        (CaptureScopeEffect::none | ... | capture_reaches_lr<G, A, Seen>::scope_effects);
};
template<class G, bool Skip, class A, class Seen>
struct capture_reaches_lr<G, star<Skip, A>, Seen> : capture_reaches_lr<G, A, Seen>
{
    static constexpr CaptureScopeEffect scope_effects =
        CaptureScopeEffect::floor | capture_reaches_lr<G, A, Seen>::scope_effects;
};
template<class G, bool Skip, class A, class Seen>
struct capture_reaches_lr<G, plus<Skip, A>, Seen> : capture_reaches_lr<G, A, Seen>
{
    static constexpr CaptureScopeEffect scope_effects =
        CaptureScopeEffect::floor | capture_reaches_lr<G, A, Seen>::scope_effects;
};
template<class G, bool Skip, class A, class Seen>
struct capture_reaches_lr<G, opt<Skip, A>, Seen> : capture_reaches_lr<G, A, Seen>
{};
template<class G, bool Skip, class A, class Seen>
struct capture_reaches_lr<G, times<Skip, A>, Seen> : capture_reaches_lr<G, A, Seen>
{};
template<class G, class A, class Seen>
struct capture_reaches_lr<G, not_<A>, Seen> : capture_reaches_lr<G, A, Seen>
{};
template<class G, class A, class Seen>
struct capture_reaches_lr<G, and_<A>, Seen> : capture_reaches_lr<G, A, Seen>
{};
template<class G, class A, class Seen>
struct capture_reaches_lr<G, lexeme<A>, Seen> : capture_reaches_lr<G, A, Seen>
{};
template<class G, class A, class Seen>
struct capture_reaches_lr<G, commit<A>, Seen> : capture_reaches_lr<G, A, Seen>
{
    static constexpr CaptureScopeEffect scope_effects =
        CaptureScopeEffect::cut | capture_reaches_lr<G, A, Seen>::scope_effects;
};
template<class G, class A, class Seen>
struct capture_reaches_lr<G, attempt<A>, Seen> : capture_reaches_lr<G, A, Seen>
{
    static constexpr CaptureScopeEffect scope_effects =
        CaptureScopeEffect::cut | capture_reaches_lr<G, A, Seen>::scope_effects;
};

// Whether parse_ast_capture runs the sparse event executor from a rule: it
// does unless left recursion is reachable from it.
template<class G, class Tag, bool Skip = true>
inline constexpr bool capture_sparse_v =
    !capture_reaches_lr<G, bound_rule<G, Tag, Skip>>::value;

template<class G, class Tag>
inline constexpr CaptureScopeEffect capture_rule_scope_effects_v =
    capture_reaches_lr<G, bound_rule<G, Tag, true>>::scope_effects;

template<class G, class Tag>
inline constexpr bool capture_cut_free_v =
    (static_cast<unsigned>(capture_rule_scope_effects_v<G, Tag>) &
     (static_cast<unsigned>(CaptureScopeEffect::cut) |
      static_cast<unsigned>(CaptureScopeEffect::unknown))) == 0;

// A rule that may left-recurse is a shared subgraph. Otherwise a rule with
// an action is a rule boundary; one without an action forwards its body when
// the body has a value, and keeps a boundary for diagnostics alone when it
// does not.
template<class G, class Tag, bool Skip, class Ctx>
struct OutputPlan<bound_rule<G, Tag, Skip>, Ctx>
    : capture_output_plan<
          bound_rule<G, Tag, Skip>::template produces_node<Ctx>,
          capture_may_left_recurse_v<G,
                                     Tag,
                                     Skip,
                                     bind_t<G, decltype(Tag::template body<G>()), Skip>>
              ? CaptureOutput::shared_graph
              : (Tag::template has_action<G>() ||
                 !bind_t<G, decltype(Tag::template body<G>()), Skip>::template produces_node<Ctx>)
                  ? CaptureOutput::rule
                  : CaptureOutput::none,
          !Tag::template has_action<G>() &&
              !bind_t<G, decltype(Tag::template body<G>()), Skip>::template produces_node<Ctx>>
{};

template<class E, class Seen>
struct capture_lr_local : std::bool_constant<capture_lr_leaf_v<E>>
{};

template<class G, class Tag, bool Skip, class... Seen>
struct capture_lr_local<bound_rule<G, Tag, Skip>, typelist<Seen...>>
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    static constexpr bool value = [] {
        if constexpr ((std::is_same_v<Tag, Seen> || ...)) {
            return false;
        } else {
            return capture_lr_local<Body, typelist<Seen..., Tag>>::value;
        }
    }();
};

template<bool Skip, class... A, class Seen>
struct capture_lr_local<seq<Skip, A...>, Seen> : std::conjunction<capture_lr_local<A, Seen>...>
{};
template<class... A, class Seen>
struct capture_lr_local<alt<A...>, Seen> : std::conjunction<capture_lr_local<A, Seen>...>
{};
template<bool Skip, class A, class Seen>
struct capture_lr_local<star<Skip, A>, Seen> : capture_lr_local<A, Seen>
{};
template<bool Skip, class A, class Seen>
struct capture_lr_local<plus<Skip, A>, Seen> : capture_lr_local<A, Seen>
{};
template<bool Skip, class A, class Seen>
struct capture_lr_local<opt<Skip, A>, Seen> : capture_lr_local<A, Seen>
{};
template<bool Skip, class A, class Seen>
struct capture_lr_local<times<Skip, A>, Seen> : capture_lr_local<A, Seen>
{};
template<class A, class Seen>
struct capture_lr_local<not_<A>, Seen> : capture_lr_local<A, Seen>
{};
template<class A, class Seen>
struct capture_lr_local<and_<A>, Seen> : capture_lr_local<A, Seen>
{};
template<class A, class Seen>
struct capture_lr_local<lexeme<A>, Seen> : capture_lr_local<A, Seen>
{};
template<class A, class Seen>
struct capture_lr_local<commit<A>, Seen> : capture_lr_local<A, Seen>
{};
template<class A, class Seen>
struct capture_lr_local<attempt<A>, Seen> : capture_lr_local<A, Seen>
{};

template<class G, class Tag, class Tail, bool Skip, class E>
struct capture_lr_tail : std::false_type
{};
template<class G, class Tag, class Tail, bool Skip, bool BodySkip, class... Rest>
struct capture_lr_tail<G, Tag, Tail, Skip, seq<BodySkip, bound_rule<G, Tag, Skip>, Rest...>>
    : std::bool_constant<BodySkip == Skip && sizeof...(Rest) != 0 &&
                         (capture_lr_local<Rest, typelist<Tag, Tail>>::value && ...)>
{};

template<class G, class Tag, bool Skip, class Body>
struct capture_lr_plan : std::false_type
{};
template<class G, class Tag, bool Skip, class Tail, class Base>
struct capture_lr_plan<G, Tag, Skip, alt<bound_rule<G, Tail, Skip>, Base>>
{
    using TailBody = bind_t<G, decltype(Tail::template body<G>()), Skip>;
    static constexpr bool value =
        !Tail::template has_recover<G>() && capture_lr_tail<G, Tag, Tail, Skip, TailBody>::value;
};

template<class G, class Tag, bool Skip, class Ctx>
void record_capture_input_failure(Ctx& input, std::size_t start)
{
    const auto label = label_of<G, Tag>();
    if (!label.empty()) {
        input.record_failure(start,
                             Expectation{ExpectedKind::RuleLabel,
                                         Form::rule_label,
                                         static_cast<std::uint32_t>(label.size()),
                                         0,
                                         label.data()});
        return;
    }
    input.record_failure(start,
                         Expectation{ExpectedKind::RuleName,
                                     Form::rule_name,
                                     static_cast<std::uint32_t>(Tag::name.size()),
                                     0,
                                     Tag::name.data()});
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
void record_capture_failure(CaptureContext<Ctx, Sparse, Cut>& ctx, std::size_t start)
{
    record_capture_input_failure<G, Tag, Skip>(*ctx.input, start);
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult finish_capture_rule(CaptureContext<Ctx, Sparse, Cut>& ctx, std::size_t start, CaptureResult result)
{
    auto& input = *ctx.input;
    const auto capture = ctx.log.open(start);
    ctx.log.set_tag(capture, rule_entity<G, Tag, typename CaptureBase<Ctx>::type, Skip>().tag());
    ctx.log.finish(capture, input.mark());
    using Result = rule_result<typename G::node_type, Tag>;
    if constexpr (std::is_void_v<Result>) {
        ctx.log.add_flags(capture, node_diagnostic_only);
    }
    if (result.capture != no_capture) {
        if (ctx.log.has_recovery(result.capture)) {
            ctx.log.add_flags(capture, node_has_recovery);
        }
        using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
        if constexpr (OutputPlan<Body, Ctx>::produces_node) {
            ctx.log.add_child(capture, result.capture);
        } else if (ctx.log.has_recovery(result.capture)) {
            ctx.log.add_child(capture, result.capture);
        }
    }
    return {true, capture};
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult finish_simple_capture_rule(CaptureContext<Ctx, Sparse, Cut>& ctx,
                                         std::size_t start,
                                         CaptureResult result)
{
    if constexpr (Sparse) {
        // The rule's event, when it has one, was opened before its body
        // (capture_open_rule_event) and closed after it. The capture is the
        // index after everything the rule wrote.
        (void)start;
        return CaptureResult{true, static_cast<std::uint32_t>(ctx.log.size())};
    } else {
        using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
        if constexpr (!Tag::template has_action<G>() && OutputPlan<Body, Ctx>::produces_node) {
            if (result.capture != no_capture && !ctx.log.has_recovery(result.capture)) {
                return result;
            }
        }
        return finish_capture_rule<G, Tag, Skip>(ctx, start, result);
    }
}

// The event of a rule in a sparse log: one with an action writes its range
// before its body runs, so that the body's events follow it. A rule without
// an action writes none, whether it forwards its body's value or, for a
// void body, yields a default one: neither has anything to say.
template<class G, class Tag, class Ctx, bool Sparse, class Cut>
[[nodiscard]] std::uint32_t capture_open_rule_event(CaptureContext<Ctx, Sparse, Cut>& ctx, std::size_t start)
{
    if constexpr (Sparse && Tag::template has_action<G>()) {
        return ctx.log.open(EventKind::rule, start);
    } else {
        (void)start;
        return no_capture;
    }
}

template<class Ctx, bool Sparse, class Cut>
void capture_close_rule_event(CaptureContext<Ctx, Sparse, Cut>& ctx, std::uint32_t event)
{
    if constexpr (Sparse) {
        if (event != no_capture) {
            ctx.log.close(event, ctx.input->mark());
        }
    } else {
        (void)event;
    }
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_loop_rule(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    if constexpr (Tag::template has_recover<G>()) {
        throw std::logic_error{"peglib: parse_ast_capture does not support recovery yet"};
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureCounter::rule_evaluation);
#endif
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    const auto log_mark = ctx.log.mark();
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    const auto& body = capture_body<G, Tag, Skip>();
    auto result = capture_expr(ctx, body);
    if (!result.success) {
        input.reset(start);
        record_capture_failure<G, Tag, Skip>(ctx, start);
        ctx.log.rewind(log_mark);
        return result;
    }
    return finish_capture_rule<G, Tag, Skip>(ctx, start, result);
}

template<class Body, std::size_t Winner, class Ctx, bool Sparse, class Cut>
CaptureResult capture_loop_winner(CaptureContext<Ctx, Sparse, Cut>& ctx, std::size_t start, CaptureResult result)
{
    if constexpr (OutputPlan<Body, Ctx>::produces_node) {
        const auto parent = ctx.log.open(start);
        ctx.log.set_winner(parent, Winner);
        ctx.log.finish(parent, ctx.input->mark());
        if (result.capture != no_capture) {
            ctx.log.add_child(parent, result.capture);
            if (ctx.log.has_recovery(result.capture)) {
                ctx.log.add_flags(parent, node_has_recovery);
            }
        }
        return {true, parent};
    } else {
        return result;
    }
}

template<class G, class Tail, bool Skip, class Base, class Ctx, bool Sparse, class Cut>
CaptureResult capture_loop_body(CaptureContext<Ctx, Sparse, Cut>& ctx,
                                const alt<bound_rule<G, Tail, Skip>, Base>& body,
                                std::size_t start,
                                bool seed)
{
    using Body = alt<bound_rule<G, Tail, Skip>, Base>;
    auto& input = *ctx.input;
    const CaptureCutScope<Body, Ctx, Cut> cut_scope{input, Ctx::Scope::alt};
    const auto log_mark = ctx.log.mark();
    CaptureResult result;
    if (seed) {
        record_capture_failure<G, Tail, Skip>(ctx, start);
        if (input.cut_here()) {
            return {false, no_capture, true};
        }
        result = capture_expr(ctx, get<1>(body.kids));
    } else {
        result = capture_loop_rule<G, Tail, Skip>(ctx);
        if (result.success) {
            return capture_loop_winner<Body, 0>(ctx, start, result);
        }
        ctx.log.rewind(log_mark);
        if (result.aborted) {
            return result;
        }
        if (input.cut_here()) {
            return {false, no_capture, true};
        }
        input.reset(start);
        result = capture_expr(ctx, get<1>(body.kids));
    }
    if (result.success) {
        return capture_loop_winner<Body, 1>(ctx, start, result);
    }
    ctx.log.rewind(log_mark);
    if (result.aborted) {
        return result;
    }
    if (input.cut_here()) {
        return {false, no_capture, true};
    }
    input.reset(start);
    return result;
}

template<class E, class Ctx>
struct RegularScanPlan : std::false_type
{};

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_regular_scan_rule(CaptureContext<Ctx, Sparse, Cut>& ctx);

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_planned_rule_body(CaptureContext<Ctx, Sparse, Cut>& ctx);

// One cut-free rule evaluation around an already selected body plan. Ordinary
// rules pass capture_planned_rule_body; a rule loop passes its cached choice
// plan. Both retain exactly the same event, rollback and diagnostic protocol.
template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut, class Body>
CaptureResult capture_cut_free_rule_body(CaptureContext<Ctx, Sparse, Cut>& ctx, Body&& body)
{
    static_assert(!Cut::track_cut);
    if constexpr (Tag::template has_recover<G>()) {
        throw std::logic_error{"peglib: parse_ast_capture does not support recovery yet"};
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureCounter::rule_evaluation);
    ctx.log.note(CaptureCounter::simple_rule_frame);
#endif
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    const auto log_mark = ctx.log.mark();
    const auto event = capture_open_rule_event<G, Tag>(ctx, start);
    CaptureResult result;
    if constexpr (Ctx::diagnostics_enabled) {
        typename Ctx::DiagnosticFrame frame;
        const std::uint32_t quiet = input.open_rule(frame.quiet_call);
        input.diagnostic_push(&frame);
        {
            const ScopeGuard pop_frame{[&input, &frame, quiet] {
                input.restore_quiet(quiet);
                input.diagnostic_pop(&frame);
            }};
            result = body(ctx);
            if (!result.success) {
                input.reset(start);
                record_capture_failure<G, Tag, Skip>(ctx, start);
            }
        }
        if (!frame.quiet_call) {
            input.absorb(frame.working);
        }
    } else {
        result = body(ctx);
        if (!result.success) {
            input.reset(start);
        }
    }
    if (!result.success) {
        ctx.log.rewind(log_mark);
        return result;
    }
    capture_close_rule_event(ctx, event);
    return finish_simple_capture_rule<G, Tag, Skip>(ctx, start, result);
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_light_rule(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    return capture_cut_free_rule_body<G, Tag, Skip>(ctx, [](auto& c) {
        return capture_planned_rule_body<G, Tag, Skip>(c);
    });
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_bare_rule(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    return capture_cut_free_rule_body<G, Tag, Skip>(ctx, [](auto& c) {
        return capture_planned_rule_body<G, Tag, Skip>(c);
    });
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_simple_rule(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    if constexpr (Tag::template has_recover<G>()) {
        throw std::logic_error{"peglib: parse_ast_capture does not support recovery yet"};
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureCounter::rule_evaluation);
    ctx.log.note(CaptureCounter::simple_rule_frame);
#endif
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    const auto log_mark = ctx.log.mark();
    const auto event = capture_open_rule_event<G, Tag>(ctx, start);
    const auto& lr_identity = rule_entity<G, Tag, typename CaptureBase<Ctx>::type, Skip>();
    typename Ctx::LRFrame frame{&lr_identity, start, false, input.lr_top()};
    frame.cut_depth = static_cast<std::uint32_t>(input.cut_depth());
    const std::uint32_t quiet = input.open_rule(frame.quiet_call);
    input.lr_push(&frame);
    CaptureResult result;
    {
        const ScopeGuard pop_frame{[&input, &frame, quiet] {
            input.restore_quiet(quiet);
            input.lr_pop(&frame);
        }};
        input.reset(start);
        frame.working = {};
        result = capture_planned_rule_body<G, Tag, Skip>(ctx);
        input.merge_failure(frame.history, frame.working);
        frame.working = {};
        if (!result.success) {
            input.reset(start);
            record_capture_failure<G, Tag, Skip>(ctx, start);
            input.merge_failure(frame.history, frame.working);
            frame.working = {};
        }
    }
    if (!frame.quiet_call) {
        input.absorb(frame.history);
    }
    if (!result.success) {
        ctx.log.rewind(log_mark);
        return result;
    }
    capture_close_rule_event(ctx, event);
    return finish_simple_capture_rule<G, Tag, Skip>(ctx, start, result);
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_generic_rule(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    static_assert(!Sparse,
                  "peglib: the sparse event executor does not grow left recursion: it needs the "
                  "linked log's seed graph, which parse_ast_capture keeps for a rule that "
                  "reaches a left-recursive rule");
    if (ctx.prefix_probe) {
        throw CapturePrefixUnsupported{};
    }
    if constexpr (Tag::template has_recover<G>()) {
        throw std::logic_error{"peglib: parse_ast_capture does not support recovery yet"};
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureCounter::rule_evaluation);
#endif
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    const auto log_mark = ctx.log.mark();
    const auto& lr_identity =
        rule_entity<G, Tag, typename CaptureBase<Ctx>::type, Skip>();
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    constexpr bool has_loop = capture_lr_plan<G, Tag, Skip, Body>::value;
    for (auto* active = ctx.rules; active != nullptr; active = active->next) {
#if defined(PEGLIB_CAPTURE_STATS)
        ctx.log.note(CaptureCounter::active_rule_visit);
#endif
        auto* head = active->frame;
        if (head->rule != &lr_identity || head->pos != start) {
            continue;
        }
        if (!head->is_head) {
            head->is_head = true;
            input.lr_head(start);
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureCounter::lr_head_frame);
#endif
        }
        input.absorb(head->history);
        input.reset(head->last_pos);
#if defined(PEGLIB_CAPTURE_STATS)
        ctx.log.note(CaptureCounter::seed_hit);
#endif
        auto result = active->result;
        if (result.capture != no_capture) {
            result.capture = ctx.log.share(result.capture);
        }
        return result;
    }

#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureCounter::generic_rule_frame);
    if constexpr (has_loop) {
        ctx.log.note(CaptureCounter::loop_rule_frame);
        ctx.log.note(CaptureCounter::lr_head_frame);
    }
#endif
    typename Ctx::LRFrame frame{&lr_identity, start, has_loop, input.lr_top()};
    frame.cut_depth = static_cast<std::uint32_t>(input.cut_depth());
    CaptureRuleState<Ctx> state{.frame = &frame, .result = {}, .next = ctx.rules};
    const std::uint32_t quiet = input.open_rule(frame.quiet_call);
    input.lr_push(&frame);
    if constexpr (has_loop) {
        input.lr_head(start);
    }
    ctx.rules = &state;
#if defined(PEGLIB_CAPTURE_STATS)
    ++ctx.active_rules;
    ctx.log.note_active_depth(ctx.active_rules);
#endif
    {
        const ScopeGuard pop_frame{[&ctx, &input, &frame, &state, quiet] {
#if defined(PEGLIB_CAPTURE_STATS)
            --ctx.active_rules;
#endif
            ctx.rules = state.next;
            input.restore_quiet(quiet);
            input.lr_pop(&frame);
        }};
        const auto& body = capture_body<G, Tag, Skip>();
        bool seed = true;
        while (true) {
            input.reset(start);
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureCounter::lr_attempt);
#endif
            const auto attempt_mark = ctx.log.mark();
            frame.working = {};
            auto attempt = [&] {
                if constexpr (has_loop) {
                    return capture_loop_body(ctx, body, start, seed);
                } else {
                    return capture_expr(ctx, body);
                }
            }();
            seed = false;
            input.merge_failure(frame.history, frame.working);
            frame.working = {};
            if (attempt.aborted) {
                state.result = attempt;
                frame.last_pos = start;
                input.reset(start);
                break;
            }
            if (!attempt.success) {
                ctx.log.rewind(attempt_mark);
                break;
            }
            const auto end = input.mark();
            if (end <= frame.last_pos) {
                if (!state.result.success) {
                    state.result = attempt;
                } else {
                    ctx.log.rewind(attempt_mark);
                }
                input.reset(frame.last_pos);
                break;
            }
#if defined(PEGLIB_CAPTURE_STATS)
            if (state.result.success) {
                ctx.log.note(CaptureCounter::growth_round);
            }
#endif
            frame.last_pos = end;
            state.result = attempt;
            if (!frame.is_head) {
                break;
            }
        }
        if (!state.result.success) {
            input.reset(start);
            record_capture_failure<G, Tag, Skip>(ctx, start);
            input.merge_failure(frame.history, frame.working);
            frame.working = {};
        }
    }
    if (!frame.quiet_call) {
        input.absorb(frame.history);
    }
    auto result = state.result;
    if (!result.success) {
        ctx.log.rewind(log_mark);
        return result;
    }
    return finish_capture_rule<G, Tag, Skip>(ctx, start, result);
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_rule(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    constexpr bool has_loop = capture_lr_plan<G, Tag, Skip, Body>::value;
    CaptureResult result;
    // A sparse log never reaches left recursion (capture_sparse_v). Its
    // cut-free entries use only a diagnostic frame; tracked entries keep the
    // simple LR/cut frame. Linked non-LR rules use the same simple frame.
    if constexpr (!Cut::track_cut && !Ctx::diagnostics_enabled) {
        result = capture_bare_rule<G, Tag, Skip>(ctx);
    } else if constexpr (!Cut::track_cut) {
        result = capture_light_rule<G, Tag, Skip>(ctx);
    } else if constexpr (Sparse ||
                         (!has_loop && !capture_may_left_recurse_v<G, Tag, Skip, Body>)) {
        result = capture_simple_rule<G, Tag, Skip>(ctx);
    } else {
        result = capture_generic_rule<G, Tag, Skip>(ctx);
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note_rule(Tag::name, result.success);
#endif
    return result;
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const bound_rule<G, Tag, Skip>&)
{
    return capture_rule<G, Tag, Skip>(ctx);
}

// A sequence's children in order. In a linked log the parent takes each one
// that produced a record; a sequence has no event of its own in a sparse
// log, where the children's events simply follow one another.
template<std::size_t I = 0, bool Skip, class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_seq(CaptureContext<Ctx, Sparse, Cut>& ctx,
                          const seq<Skip, A...>& e,
                          std::size_t start,
                          std::uint32_t parent)
{
    if constexpr (I == sizeof...(A)) {
        return {true, parent};
    } else {
        if constexpr (I > 0 && Skip) {
            ctx.input->run_skipper();
        }
        using E = child_type_t<I, child_list<A...>>;
        auto result = capture_expr(ctx, get<I>(e.kids));
        if (!result.success) {
            return {false, no_capture, result.aborted};
        }
        if constexpr (!Sparse) {
            if (result.capture != no_capture) {
                if constexpr (OutputPlan<E, Ctx>::produces_node) {
                    ctx.log.add_child(parent, result.capture);
                }
                if (ctx.log.has_recovery(result.capture)) {
                    if (parent == no_capture) {
                        parent = ctx.log.open(start);
                        ctx.log.add_flags(parent, node_diagnostic_only);
                    }
                    ctx.log.add_child(parent, result.capture);
                    ctx.log.add_flags(parent, node_has_recovery);
                }
            }
        }
        return capture_seq<I + 1>(ctx, e, start, parent);
    }
}

template<bool Skip, class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const seq<Skip, A...>& e)
{
    if constexpr (SeparatedListPlan<seq<Skip, A...>, Ctx, Sparse, Cut>::value) {
        return capture_separated_list(ctx, e);
    } else {
        const std::size_t start = ctx.input->mark();
        const auto log_mark = ctx.log.mark();
        std::uint32_t parent = no_capture;
        if constexpr (!Sparse && OutputPlan<seq<Skip, A...>, Ctx>::produces_node) {
            parent = ctx.log.open(start);
        }
        auto result = capture_seq(ctx, e, start, parent);
        if (!result.success) {
            ctx.input->reset(start);
            ctx.log.rewind(log_mark);
            return result;
        }
        if constexpr (!Sparse) {
            if (parent != no_capture) {
                ctx.log.finish(parent, ctx.input->mark());
            }
        }
        return result;
    }
}

enum class CaptureKeyKind : unsigned char
{
    unknown,
    character,
    token_id,
    mixed
};

template<class Key, CaptureKeyKind Kind>
struct CaptureKeyProbe;

template<class Key>
struct CaptureKeyProbe<Key, CaptureKeyKind::character>
{
    using value_type = Key;
    Key key;

    constexpr bool ended() const noexcept { return false; }
    constexpr Key current() const noexcept { return key; }
};

template<class Key>
struct CaptureKeyToken
{
    Key id;
};

template<class Key>
struct CaptureKeyProbe<Key, CaptureKeyKind::token_id>
{
    using value_type = CaptureKeyToken<Key>;
    Key key;

    constexpr bool ended() const noexcept { return false; }
    constexpr CaptureKeyToken<Key> current() const noexcept { return {key}; }
};

// A reader of one element, for a FIRST chain that is asked about an element
// of the input array instead of the Context's position: never ended, the
// current element the one it points to. A loop over a contiguous input steps
// through the array itself.
template<class T>
struct CaptureElementProbe
{
    using value_type = std::remove_cv_t<T>;
    const T* element;

    constexpr bool ended() const noexcept { return false; }
    constexpr const T& current() const noexcept { return *element; }
};

template<class E, class Seen = typelist<>>
struct capture_first
{
    static constexpr bool known = false;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::unknown;
};

template<class V, class Seen>
struct capture_first<ch<V>, Seen>
{
    static constexpr bool known = true;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::character;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const ch<V>& e)
    {
        return !ctx.ended() && elem_eq(ctx.current(), e.v);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const ch<V>& e)
    {
        record_char(ctx, e.v);
    }
};

template<class V, class Seen>
struct capture_first<rng_t<V>, Seen>
{
    static constexpr bool known = true;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::character;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const rng_t<V>& e)
    {
        return !ctx.ended() && elem_le(e.lo, ctx.current()) && elem_le(ctx.current(), e.hi);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const rng_t<V>& e)
    {
        record_range(ctx, e.lo, e.hi);
    }
};

template<std::size_t N, class Seen>
struct capture_first<set_t<N>, Seen>
{
    static constexpr bool known = true;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::character;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const set_t<N>& e)
    {
        if (ctx.ended()) {
            return false;
        }
        for (char c : e.chars) {
            if (elem_eq(ctx.current(), c)) {
                return true;
            }
        }
        return false;
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const set_t<N>& e)
    {
        record_set(ctx, e.chars);
    }
};

template<class T, class V, class Seen>
struct capture_first<tok_is<T, V>, Seen>
{
    static constexpr bool known = true;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::token_id;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const tok_is<T, V>& e)
    {
        return !ctx.ended() && ctx.current().id == e.v;
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const tok_is<T, V>& e)
    {
        record_name(ctx, e.name);
    }
};

template<class F, class Seen>
struct capture_first<pred_t<F>, Seen>
{
    static constexpr bool known = capture_first_pred_v<F>;
    static constexpr bool nullable = false;
    // The class is over elements of the Context's value_type; a plan for
    // characters or token ids asks for that type when it probes.
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::character;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const pred_t<F>& e)
    {
        if (ctx.ended()) {
            return false;
        }
        if constexpr (capture_builtin_pred_v<F> ||
                      !predicate_class<F, typename Ctx::value_type>::known) {
            return e.f(ctx.current());
        } else {
            return predicate_class<F, typename Ctx::value_type>::contains(ctx.current());
        }
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const pred_t<F>&)
    {
        if constexpr (requires { F::name; }) {
            record_name(ctx, F::name);
        } else {
            record_name(ctx, "terminal");
        }
    }
};

// A classified matcher is excluded on its first element like a leaf. A
// matcher that may match empty, or whose class is unknown, is nullable here:
// it can succeed whatever the element is, so nothing may skip it.
template<class F, class Seen>
struct capture_first<matcher_t<F>, Seen>
{
    static constexpr bool known =
        capture_matcher_classified_v<F> && !capture_matcher_zero_width_v<F>;
    static constexpr bool nullable = !known;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::character;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const matcher_t<F>&)
    {
        if (ctx.ended()) {
            return false;
        }
        if constexpr (capture_matcher_classified_v<F>) {
            return matcher_class<F, typename Ctx::value_type>::contains(ctx.current());
        } else {
            return false;
        }
    }
    template<class Ctx>
    static void fail(Ctx&, const matcher_t<F>&)
    {
        // A rejected matcher records no expectation of its own; the rule
        // around it records its failure.
    }
};

template<class Seen>
struct capture_first<any_t, Seen>
{
    static constexpr bool known = true;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::unknown;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const any_t&)
    {
        return !ctx.ended();
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const any_t&)
    {
        record_name(ctx, "any element");
    }
};

template<class Seen>
struct capture_first<eol_t, Seen>
{
    static constexpr bool known = true;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::character;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const eol_t&)
    {
        if (ctx.ended()) {
            return false;
        }
        const auto c = code_of(ctx.current());
        return c == 0x0D || c == 0x0A;
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const eol_t&)
    {
        record_char(ctx, '\n');
    }
};

template<std::size_t N, class Seen>
struct capture_first<lit_t<N>, Seen>
{
    static constexpr bool known = N > 1;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::character;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const lit_t<N>& e)
    {
        return !ctx.ended() && elem_eq(ctx.current(), e.text[0]);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const lit_t<N>& e)
    {
        record_literal(ctx, e.text);
    }
};

template<std::size_t N, class Seen>
struct capture_first<tok_lit_t<N>, Seen>
{
    static constexpr bool known = N > 1;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::character;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const tok_lit_t<N>& e)
    {
        return !ctx.ended() && elem_eq(ctx.current(), e.text[0]);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const tok_lit_t<N>& e)
    {
        record_literal(ctx, e.text);
    }
};

template<class E, class Seen>
struct capture_first<tok_t<E>, Seen>
{
    using First = capture_first<E, Seen>;
    static constexpr bool known = First::known;
    static constexpr bool nullable = First::nullable;
    static constexpr CaptureKeyKind key_kind = First::key_kind;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const tok_t<E>& e)
    {
        return First::matches(ctx, e.inner);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const tok_t<E>& e)
    {
        First::fail(ctx, e.inner);
    }
};

// A rule's bound body. For a grammar whose expressions are literal types the
// body is a constant expression, and then it is one constant-initialized
// object that compile-time plans and the hot paths both refer to. Otherwise
// it is an ordinary function-local static.
template<class G, class Tag, bool Skip>
constexpr auto capture_body_value()
{
    return bind_expr<G, Skip>(Tag::template body<G>());
}

template<class G, class Tag, bool Skip>
inline constexpr bool capture_constexpr_body_v = constexpr_rule_body_v<G, Tag, Skip>;

template<class G, class Tag, bool Skip>
struct CaptureBodyValue
{
    static constexpr auto value = capture_body_value<G, Tag, Skip>();
};

template<class G, class Tag, bool Skip>
const auto& capture_body_dynamic()
{
    static const auto body = capture_body_value<G, Tag, Skip>();
    return body;
}

template<class G, class Tag, bool Skip>
constexpr const auto& capture_body()
{
    if constexpr (capture_constexpr_body_v<G, Tag, Skip>) {
        return CaptureBodyValue<G, Tag, Skip>::value;
    } else {
        return capture_body_dynamic<G, Tag, Skip>();
    }
}

// Which of the 256 values of an 8-bit element can start an expression. The
// FIRST chain is asked once for each value, at compile time, so the table
// says what the chain would: it is a backend for the same FIRST, not a
// second analysis. It is built for a rule whose body is a constant
// expression, whose FIRST is known and cannot match empty and is decided by
// a character. A wider element, a token id, a body that is not a constant
// expression or an unknown FIRST keep the chain.
struct CaptureFirstTable
{
    std::array<std::uint64_t, 4> bits{};

    constexpr void set(std::size_t value) noexcept
    {
        bits[value >> 6] |= std::uint64_t{1} << (value & 63);
    }
    [[nodiscard]] constexpr bool test(std::size_t value) const noexcept
    {
        return ((bits[value >> 6] >> (value & 63)) & std::uint64_t{1}) != 0;
    }
};

template<class G, class Tag, bool Skip, class Key>
constexpr CaptureFirstTable capture_first_table_value()
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    using Chain = capture_first<Body, typelist<Tag>>;
    CaptureFirstTable table;
    for (std::size_t value = 0; value < 256; ++value) {
        const CaptureKeyProbe<Key, CaptureKeyKind::character> probe{
            static_cast<Key>(static_cast<unsigned char>(value))};
        if (Chain::matches(probe, capture_body_value<G, Tag, Skip>())) {
            table.set(value);
        }
    }
    return table;
}

// True, with the table, when the rule is one the table is for and the table
// is a constant expression; false otherwise.
template<class G, class Tag, bool Skip, class Key, bool Eligible, class = void>
struct capture_first_table : std::false_type
{
};

template<class G, class Tag, bool Skip, class Key>
struct capture_first_table<
    G,
    Tag,
    Skip,
    Key,
    true,
    std::enable_if_t<capture_constexpr_body_v<G, Tag, Skip>>>
    : std::true_type
{
    static constexpr CaptureFirstTable table = capture_first_table_value<G, Tag, Skip, Key>();
};

template<class G, class Tag, bool Skip, class Key>
struct capture_first_table_rule;

template<class G, class Tag, bool Skip, class Seen, bool Recursive>
struct capture_first_rule
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    using First = capture_first<Body, Seen>;
    static constexpr bool known = First::known && !Tag::template has_recover<G>();
    static constexpr bool nullable = First::nullable;
    static constexpr CaptureKeyKind key_kind = First::key_kind;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const bound_rule<G, Tag, Skip>&)
    {
        using Key = typename Ctx::value_type;
        if constexpr (sizeof(Key) == 1 && known && !nullable &&
                      key_kind == CaptureKeyKind::character) {
            using Table = capture_first_table_rule<G, Tag, Skip, Key>;
            if constexpr (Table::value) {
                return !ctx.ended() && Table::table.test(static_cast<unsigned char>(ctx.current()));
            } else {
                return First::matches(ctx, capture_body<G, Tag, Skip>());
            }
        } else {
            return First::matches(ctx, capture_body<G, Tag, Skip>());
        }
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const bound_rule<G, Tag, Skip>&)
    {
        First::fail(ctx, capture_body<G, Tag, Skip>());
        if constexpr (!First::nullable) {
            // A body that can match empty takes that path here and the rule
            // succeeds with nothing consumed; only a non-nullable body fails
            // and makes the rule record its own failure.
            record_capture_input_failure<G, Tag, Skip>(ctx, ctx.mark());
        }
    }
};

template<class G, class Tag, bool Skip, class Seen>
struct capture_first_rule<G, Tag, Skip, Seen, true>
{
    static constexpr bool known = false;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::unknown;
};

// A chain this long is worth a table; a shorter one is cheaper to run than
// its table was to build.
inline constexpr std::size_t capture_first_table_leasts = 12;

// How many leaf tests the FIRST chain of an expression makes for one
// element, at most: what decides whether a table pays for its building. It
// counts the chain's shape, not what the chain answers.
template<class E, class Seen = typelist<>>
struct capture_first_leaves : std::integral_constant<std::size_t, 1>
{
};
template<class Seen, class... A>
struct capture_first_leaves_seq : std::integral_constant<std::size_t, 0>
{
};
template<class Seen, class Head, class... Rest>
struct capture_first_leaves_seq<Seen, Head, Rest...>
{
    // The head decides, unless it can match empty: then the rest is asked too.
    // if constexpr discards the unselected branch so a non-nullable head never
    // instantiates the rest's recursion chain.
    static constexpr std::size_t value = [] {
        if constexpr (capture_nullable<Head, Seen>::value) {
            return capture_first_leaves<Head, Seen>::value +
                   capture_first_leaves_seq<Seen, Rest...>::value;
        } else {
            return capture_first_leaves<Head, Seen>::value;
        }
    }();
};
template<bool Skip, class... A, class Seen>
struct capture_first_leaves<seq<Skip, A...>, Seen> : capture_first_leaves_seq<Seen, A...>
{
};
template<class... A, class Seen>
struct capture_first_leaves<alt<A...>, Seen>
    : std::integral_constant<std::size_t, (capture_first_leaves<A, Seen>::value + ...)>
{
};
template<bool Skip, class A, class Seen>
struct capture_first_leaves<star<Skip, A>, Seen> : capture_first_leaves<A, Seen>
{
};
template<bool Skip, class A, class Seen>
struct capture_first_leaves<plus<Skip, A>, Seen> : capture_first_leaves<A, Seen>
{
};
template<bool Skip, class A, class Seen>
struct capture_first_leaves<opt<Skip, A>, Seen> : capture_first_leaves<A, Seen>
{
};
template<bool Skip, class A, class Seen>
struct capture_first_leaves<times<Skip, A>, Seen> : capture_first_leaves<A, Seen>
{
};
template<class G, class Tag, bool Skip, class... Seen>
struct capture_first_leaves<bound_rule<G, Tag, Skip>, typelist<Seen...>>
{
    // A rule on the path is not looked through again. if constexpr keeps the
    // unselected recursive instantiation from being formed (a ternary would
    // instantiate both sides and recurse forever on rule cycles).
    static constexpr std::size_t value = [] {
        if constexpr ((std::is_same_v<Tag, Seen> || ...)) {
            return std::size_t{0};
        } else {
            return capture_first_leaves<bind_t<G, decltype(Tag::template body<G>()), Skip>,
                                        typelist<Seen..., Tag>>::value;
        }
    }();
};

// The FIRST table of one rule for one element type. The rule is one the table
// is for when the element is 8 bits, its FIRST is known, cannot match empty
// and is decided by a character, and its chain is long enough to be worth a
// table; asked of the rule's own answers, so that a rule the table is not
// for never tries to build one.
template<class G, class Tag, bool Skip, class Key>
struct capture_first_table_rule
    : capture_first_table<
          G,
          Tag,
          Skip,
          Key,
          sizeof(Key) == 1 && capture_first_rule<G, Tag, Skip, typelist<Tag>, false>::known &&
              !capture_first_rule<G, Tag, Skip, typelist<Tag>, false>::nullable &&
              capture_first_rule<G, Tag, Skip, typelist<Tag>, false>::key_kind ==
                  CaptureKeyKind::character &&
              capture_first_leaves<bound_rule<G, Tag, Skip>>::value >= capture_first_table_leasts>
{
};

template<class G, class Tag, bool Skip, class... Seen>
struct capture_first<bound_rule<G, Tag, Skip>, typelist<Seen...>>
    : capture_first_rule<G,
                         Tag,
                         Skip,
                         typelist<Seen..., Tag>,
                         (std::is_same_v<Tag, Seen> || ...)>
{};

consteval CaptureKeyKind capture_common_key(CaptureKeyKind a, CaptureKeyKind b)
{
    if (a == CaptureKeyKind::unknown) {
        return b;
    }
    if (b == CaptureKeyKind::unknown) {
        return a;
    }
    return a == b ? a : CaptureKeyKind::mixed;
}

template<CaptureKeyKind... K>
struct capture_key_union;
template<>
struct capture_key_union<>
{
    static constexpr CaptureKeyKind value = CaptureKeyKind::unknown;
};
template<CaptureKeyKind Head, CaptureKeyKind... Rest>
struct capture_key_union<Head, Rest...>
{
    static constexpr CaptureKeyKind value =
        capture_common_key(Head, capture_key_union<Rest...>::value);
};

template<class... A, class Seen>
struct capture_first<alt<A...>, Seen>
{
    static constexpr bool known = (capture_first<A, Seen>::known && ...);
    static constexpr bool nullable = (capture_first<A, Seen>::nullable || ...);
    static constexpr CaptureKeyKind key_kind =
        capture_key_union<capture_first<A, Seen>::key_kind...>::value;

    template<class Ctx, std::size_t... I>
    static constexpr bool matches_impl(Ctx& ctx, const alt<A...>& e, std::index_sequence<I...>)
    {
        return (capture_first<A, Seen>::matches(ctx, get<I>(e.kids)) || ...);
    }
    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const alt<A...>& e)
    {
        return matches_impl(ctx, e, std::index_sequence_for<A...>{});
    }
    template<class Ctx, std::size_t... I>
    static void fail_impl(Ctx& ctx, const alt<A...>& e, std::index_sequence<I...>)
    {
        // An ordered choice evaluated on an element outside its FIRST runs
        // every branch up to the first one that can match empty; that branch
        // succeeds with nothing consumed and the rest never run.
        bool stopped = false;
        const auto branch = [&](const auto& value) {
            if (stopped) {
                return;
            }
            using Branch = std::remove_cvref_t<decltype(value)>;
            capture_first<Branch, Seen>::fail(ctx, value);
            if constexpr (capture_first<Branch, Seen>::nullable) {
                stopped = true;
            }
        };
        (branch(get<I>(e.kids)), ...);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const alt<A...>& e)
    {
        fail_impl(ctx, e, std::index_sequence_for<A...>{});
    }
};

template<class Seen, bool Skip, class... A>
struct capture_first_seq_info;
template<class Seen, bool Skip>
struct capture_first_seq_info<Seen, Skip>
{
    static constexpr bool known = true;
    static constexpr bool nullable = true;
    static constexpr CaptureKeyKind key_kind = CaptureKeyKind::unknown;
};
template<class Seen, bool Skip, bool Nullable, class Head, class... Rest>
struct capture_first_seq_step;
template<class Seen, bool Skip, class Head, class... Rest>
struct capture_first_seq_step<Seen, Skip, false, Head, Rest...>
{
    using First = capture_first<Head, Seen>;
    static constexpr bool known = First::known;
    static constexpr bool nullable = false;
    static constexpr CaptureKeyKind key_kind = First::key_kind;
};
template<class Seen, bool Skip, class Head, class... Rest>
struct capture_first_seq_step<Seen, Skip, true, Head, Rest...>
{
    using First = capture_first<Head, Seen>;
    using Tail = capture_first_seq_info<Seen, Skip, Rest...>;
    static constexpr bool known = First::known && Tail::known;
    static constexpr bool nullable = Tail::nullable;
    static constexpr CaptureKeyKind key_kind =
        capture_common_key(First::key_kind, Tail::key_kind);
};

template<class Seen, bool Skip, class Head, class... Rest>
struct capture_first_seq_info<Seen, Skip, Head, Rest...>
    : capture_first_seq_step<Seen,
                             Skip,
                             capture_first<Head, Seen>::nullable,
                             Head,
                             Rest...>
{};

template<bool Skip, class A, class... Rest, class Seen>
struct capture_first<seq<Skip, A, Rest...>, Seen>
    : capture_first_seq_info<Seen, Skip, A, Rest...>
{
    using Sequence = seq<Skip, A, Rest...>;

    template<std::size_t I, class Ctx>
    static constexpr bool matches_at(Ctx& ctx, const Sequence& e)
    {
        if constexpr (I == Sequence::arity) {
            return false;
        } else {
            using Head = child_type_t<I, child_list<A, Rest...>>;
            using First = capture_first<Head, Seen>;
            const bool matched = First::matches(ctx, get<I>(e.kids));
            if constexpr (First::nullable) {
                return matched || matches_at<I + 1>(ctx, e);
            } else {
                return matched;
            }
        }
    }
    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const Sequence& e)
    {
        return matches_at<0>(ctx, e);
    }

    template<std::size_t I, class Ctx>
    static void fail_at(Ctx& ctx, const Sequence& e)
    {
        if constexpr (I < Sequence::arity) {
            using Head = child_type_t<I, child_list<A, Rest...>>;
            using First = capture_first<Head, Seen>;
            First::fail(ctx, get<I>(e.kids));
            if constexpr (First::nullable) {
                fail_at<I + 1>(ctx, e);
            }
        }
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const Sequence& e)
    {
        fail_at<0>(ctx, e);
    }
};

template<bool Skip, class A, class Seen>
struct capture_first<plus<Skip, A>, Seen>
{
    using First = capture_first<A, Seen>;
    static constexpr bool known = First::known;
    static constexpr bool nullable = First::nullable;
    static constexpr CaptureKeyKind key_kind = First::key_kind;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const plus<Skip, A>& e)
    {
        return First::matches(ctx, e.kid);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const plus<Skip, A>& e)
    {
        First::fail(ctx, e.kid);
    }
};
template<bool Skip, class A, class Seen>
struct capture_first<star<Skip, A>, Seen>
{
    using First = capture_first<A, Seen>;
    static constexpr bool known = First::known;
    static constexpr bool nullable = true;
    static constexpr CaptureKeyKind key_kind = First::key_kind;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const star<Skip, A>& e)
    {
        return First::matches(ctx, e.kid);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const star<Skip, A>& e)
    {
        First::fail(ctx, e.kid);
    }
};
template<bool Skip, class A, class Seen>
struct capture_first<opt<Skip, A>, Seen>
{
    using First = capture_first<A, Seen>;
    static constexpr bool known = First::known;
    static constexpr bool nullable = true;
    static constexpr CaptureKeyKind key_kind = First::key_kind;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const opt<Skip, A>& e)
    {
        return First::matches(ctx, e.kid);
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const opt<Skip, A>& e)
    {
        First::fail(ctx, e.kid);
    }
};

template<class E>
struct capture_repetition_first
{
    static constexpr bool known = false;
    static constexpr bool nullable = true;
};
template<bool Skip, class Ops, class Operand>
struct capture_repetition_first<seq<Skip, Ops, Operand>>
{
    using First = capture_first<Ops>;
    static constexpr bool known = First::known;
    static constexpr bool nullable = First::nullable;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const seq<Skip, Ops, Operand>& e)
    {
        return First::matches(ctx, get<0>(e.kids));
    }
    template<class Ctx>
    static void fail(Ctx& ctx, const seq<Skip, Ops, Operand>& e)
    {
        First::fail(ctx, get<0>(e.kids));
    }
};

enum class CaptureNullability : unsigned char
{
    no,
    yes,
    unknown
};

// What evaluating an expression may do before its first terminal consumes
// input. A branch is skipped or table-dispatched on its first element only
// when nothing of the kind can happen on the way to that element.
enum class CaptureEffect : unsigned
{
    none = 0,
    cut = 1,            // a cut, or a commit or attempt region is entered
    matcher = 2,        // a matcher whose class is unknown is called
    recovery = 4,       // a rule with an error recovery
    left_recursion = 8, // a rule that may left-recurse
    unknown = 16        // an expression this analysis does not know
};

constexpr CaptureEffect operator|(CaptureEffect a, CaptureEffect b) noexcept
{
    return static_cast<CaptureEffect>(static_cast<unsigned>(a) | static_cast<unsigned>(b));
}

// The effects on an expression's left edge: those of its first element, and
// of the next one for as long as the elements before it can match empty.
template<class E, class Seen = typelist<>>
struct capture_left_effects : std::integral_constant<CaptureEffect, CaptureEffect::unknown>
{};
template<class F, class Seen>
struct capture_left_effects<pred_t<F>, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<class Seen>
struct capture_left_effects<any_t, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<class Seen>
struct capture_left_effects<eof_t, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<class Seen>
struct capture_left_effects<eol_t, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<class V, class Seen>
struct capture_left_effects<ch<V>, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<class V, class Seen>
struct capture_left_effects<rng_t<V>, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<std::size_t N, class Seen>
struct capture_left_effects<set_t<N>, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<std::size_t N, class Seen>
struct capture_left_effects<lit_t<N>, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<class T, class V, class Seen>
struct capture_left_effects<tok_is<T, V>, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<std::size_t N, class Seen>
struct capture_left_effects<tok_lit_t<N>, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
template<class E, class Seen>
struct capture_left_effects<tok_t<E>, Seen> : capture_left_effects<E, Seen>
{};
template<class Seen>
struct capture_left_effects<eps_t, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::none>
{};
// A classified matcher is called only on elements in its class and has no
// side effects; one without a class is an unknown call.
template<class F, class Seen>
struct capture_left_effects<matcher_t<F>, Seen>
    : std::integral_constant<CaptureEffect,
                              capture_matcher_classified_v<F> ? CaptureEffect::none
                                                             : CaptureEffect::matcher>
{
};
template<class Seen>
struct capture_left_effects<cut_t, Seen>
    : std::integral_constant<CaptureEffect, CaptureEffect::cut>
{};
template<class A, class Seen>
struct capture_left_effects<commit<A>, Seen>
{
    static constexpr CaptureEffect value =
        CaptureEffect::cut | capture_left_effects<A, Seen>::value;
};
template<class A, class Seen>
struct capture_left_effects<attempt<A>, Seen>
{
    static constexpr CaptureEffect value =
        CaptureEffect::cut | capture_left_effects<A, Seen>::value;
};
template<class A, class Seen>
struct capture_left_effects<lexeme<A>, Seen> : capture_left_effects<A, Seen>
{};
template<bool Through, class A, bool Skip, class Seen, class... Rest>
struct capture_seq_left_effects;
// The first element decides: what follows is not on the left edge.
template<class A, bool Skip, class Seen, class... Rest>
struct capture_seq_left_effects<false, A, Skip, Seen, Rest...> : capture_left_effects<A, Seen>
{};
// The first element can match empty, so the rest of the sequence is on the
// left edge too.
template<class A, bool Skip, class Seen, class... Rest>
struct capture_seq_left_effects<true, A, Skip, Seen, Rest...>
{
    static constexpr CaptureEffect value =
        capture_left_effects<A, Seen>::value | capture_left_effects<seq<Skip, Rest...>, Seen>::value;
};
template<bool Skip, class A, class... Rest, class Seen>
struct capture_left_effects<seq<Skip, A, Rest...>, Seen>
    : capture_seq_left_effects<sizeof...(Rest) != 0 && capture_first<A, Seen>::nullable,
                               A,
                               Skip,
                               Seen,
                               Rest...>
{};
template<class... A, class Seen>
struct capture_left_effects<alt<A...>, Seen>
{
    static constexpr CaptureEffect value =
        (CaptureEffect::none | ... | capture_left_effects<A, Seen>::value);
};
template<bool Skip, class A, class Seen>
struct capture_left_effects<star<Skip, A>, Seen> : capture_left_effects<A, Seen>
{};
template<bool Skip, class A, class Seen>
struct capture_left_effects<plus<Skip, A>, Seen> : capture_left_effects<A, Seen>
{};
template<bool Skip, class A, class Seen>
struct capture_left_effects<times<Skip, A>, Seen> : capture_left_effects<A, Seen>
{};
template<bool Skip, class A, class Seen>
struct capture_left_effects<opt<Skip, A>, Seen> : capture_left_effects<A, Seen>
{};
template<class A, class Seen>
struct capture_left_effects<not_<A>, Seen> : capture_left_effects<A, Seen>
{};
template<class A, class Seen>
struct capture_left_effects<and_<A>, Seen> : capture_left_effects<A, Seen>
{};
// The rules seen on the path to a rule's left edge, and whether this one is
// among them: a rule on the path cannot be looked through again.
template<class Tag, class Seen>
inline constexpr bool capture_tag_on_path_v = false;
template<class Tag, class... Seen>
inline constexpr bool capture_tag_on_path_v<Tag, typelist<Seen...>> =
    (std::is_same_v<Tag, Seen> || ...);
template<class Seen, class Tag>
struct capture_path_push;
template<class... Seen, class Tag>
struct capture_path_push<typelist<Seen...>, Tag>
{
    using type = typelist<Seen..., Tag>;
};
template<class Seen, class Tag>
using capture_path_push_t = typename capture_path_push<Seen, Tag>::type;

template<class G, class Tag, bool Skip, class Path>
struct capture_rule_left_body;
template<class G, class Tag, bool Skip, class Path, bool OnPath = capture_tag_on_path_v<Tag, Path>>
struct capture_rule_left_through;
template<class G, class Tag, bool Skip, class Path>
struct capture_rule_left_through<G, Tag, Skip, Path, true>
    : std::integral_constant<CaptureEffect, CaptureEffect::unknown>
{};
template<class G, class Tag, bool Skip, class Path>
struct capture_rule_left_through<G, Tag, Skip, Path, false>
    : capture_rule_left_body<G, Tag, Skip, capture_path_push_t<Path, Tag>>
{};
template<class G, class Tag, bool Skip, class Path>
struct capture_rule_left_body
    : capture_left_effects<bind_t<G, decltype(Tag::template body<G>()), Skip>, Path>
{};
template<class G, class Tag, bool Skip, class Path, bool Recursive>
struct capture_rule_left_recursive;
// A rule with a recovery has that effect; one that may left-recurse is not
// looked through; otherwise its body's left edge is the rule's.
template<class G,
         class Tag,
         bool Skip,
         class Path,
         bool Recover = Tag::template has_recover<G>()>
struct capture_rule_left_effects;
template<class G, class Tag, bool Skip, class Path>
struct capture_rule_left_effects<G, Tag, Skip, Path, true>
    : std::integral_constant<CaptureEffect, CaptureEffect::recovery>
{};
template<class G, class Tag, bool Skip, class Path>
struct capture_rule_left_effects<G, Tag, Skip, Path, false>
    : capture_rule_left_recursive<
          G,
          Tag,
          Skip,
          Path,
          capture_may_left_recurse_v<G,
                                     Tag,
                                     Skip,
                                     bind_t<G, decltype(Tag::template body<G>()), Skip>>>
{};
template<class G, class Tag, bool Skip, class Path, bool Recursive>
struct capture_rule_left_recursive;
template<class G, class Tag, bool Skip, class Path>
struct capture_rule_left_recursive<G, Tag, Skip, Path, true>
    : std::integral_constant<CaptureEffect, CaptureEffect::left_recursion>
{};
template<class G, class Tag, bool Skip, class Path>
struct capture_rule_left_recursive<G, Tag, Skip, Path, false>
    : capture_rule_left_through<G, Tag, Skip, Path>
{};
template<class G, class Tag, bool Skip, class Path>
struct capture_left_effects<bound_rule<G, Tag, Skip>, Path> : capture_rule_left_effects<G, Tag, Skip, Path>
{};

// StaticInfo<E>: what is known about a bound expression before anything
// runs: what its first element can be, whether it can match nothing, and
// what it may do before its first terminal. FIRST, nullable and effects are
// read together here, and nowhere else.
template<class E, class Seen = typelist<>>
struct StaticInfo
{
    using First = capture_first<E, Seen>;

    static constexpr bool first_known = First::known;
    static constexpr CaptureKeyKind key_kind = First::key_kind;
    static constexpr CaptureNullability nullable =
        First::known ? (First::nullable ? CaptureNullability::yes : CaptureNullability::no)
                     : CaptureNullability::unknown;
    static constexpr bool may_be_nullable = First::nullable || !First::known;
    static constexpr CaptureEffect effects = capture_left_effects<E, Seen>::value;

    // The first element decides: it is known, cannot match nothing, and
    // nothing observable happens on the way to it. Such a branch is skipped
    // when the element is outside FIRST, or found by a choice table.
    static constexpr bool dispatchable =
        First::known && !First::nullable && effects == CaptureEffect::none;

    template<class Ctx>
    static constexpr bool matches(Ctx& ctx, const E& e)
    {
        return First::matches(ctx, e);
    }

    // What the expression records when it is evaluated on an element outside
    // its FIRST: every failure up to the first empty success.
    template<class Ctx>
    static void fail(Ctx& ctx, const E& e)
    {
        First::fail(ctx, e);
    }
};

template<class E, class Ctx, bool Sparse, class Cut, bool Shape = SeparatedListShape<E>::value>
struct SeparatedListPlanFor : std::false_type
{};

template<class E, class Ctx, bool Sparse, class Cut>
struct SeparatedListPlanFor<E, Ctx, Sparse, Cut, true>
{
    using Shape = SeparatedListShape<E>;
    using Item = typename Shape::ItemType;
    using Separator = typename Shape::Separator;
    using SeparatorInfo = StaticInfo<Separator>;
    static constexpr bool value =
        Sparse && !Cut::track_cut && SeparatorInfo::first_known &&
        !SeparatorInfo::may_be_nullable && OutputPlan<Item, Ctx>::produces_node &&
        !OutputPlan<Separator, Ctx>::produces_node;
};

template<bool Skip, class Item, bool TailSkip, class Sep, class TailItem,
         class Ctx, bool Sparse, class Cut>
struct SeparatedListPlan<seq<Skip, Item, star<TailSkip, seq<Skip, Sep, TailItem>>>,
                         Ctx, Sparse, Cut>
    : std::bool_constant<SeparatedListPlanFor<
          seq<Skip, Item, star<TailSkip, seq<Skip, Sep, TailItem>>>, Ctx, Sparse, Cut>::value>
{};

template<bool Skip, class Item, bool TailSkip, class Sep, class TailItem,
         class Ctx, bool Sparse, class Cut>
struct SeparatedListPlan<seq<Skip, Item, plus<TailSkip, seq<Skip, Sep, TailItem>>>,
                         Ctx, Sparse, Cut>
    : std::bool_constant<SeparatedListPlanFor<
          seq<Skip, Item, plus<TailSkip, seq<Skip, Sep, TailItem>>>, Ctx, Sparse, Cut>::value>
{};

// The two children of a separated list are evaluated under the repetition's
// own protocol, without constructing and dispatching each suffix sequence.
// The separator's FIRST only rejects an iteration; actual consumption still
// goes through the original expression, which matters for predicate classes
// that are strict supersets of their consuming predicates.
template<class E, class Ctx, bool Sparse, class Cut>
CaptureResult capture_separated_list(CaptureContext<Ctx, Sparse, Cut>& ctx, const E& e)
{
    using Shape = SeparatedListShape<E>;
    using Separator = typename Shape::Separator;
    using First = StaticInfo<Separator>;
    static_assert(SeparatedListPlan<E, Ctx, Sparse, Cut>::value);
    auto& input = *ctx.input;
    const std::size_t initial = input.mark();
    const auto initial_log = ctx.log.mark();
    auto first = capture_expr(ctx, get<0>(e.kids));
    if (!first.success) {
        input.reset(initial);
        ctx.log.rewind(initial_log);
        return first;
    }
    if constexpr (Shape::skip) {
        input.run_skipper();
    }
    const auto& suffix = get<1>(e.kids).kid;
    const auto& separator = get<0>(suffix.kids);
    const auto& item = get<1>(suffix.kids);
    const std::size_t repetition_start = input.mark();
    const auto parent = ctx.log.open(EventKind::repetition, repetition_start);
    std::size_t count = 0;
    std::size_t last_success = repetition_start;
    bool failed = false;
    while (true) {
        if constexpr (Shape::skip) {
            if (count > 0) {
                input.run_skipper();
            }
        }
        const std::size_t before = input.mark();
        const auto before_log = ctx.log.mark();
        if (!First::matches(input, separator)) {
            First::fail(input, separator);
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureCounter::repetition_failure);
#endif
            failed = true;
            break;
        }
        auto separator_result = capture_expr(ctx, separator);
        if (separator_result.success) {
            if constexpr (Shape::skip) {
                input.run_skipper();
            }
            separator_result = capture_expr(ctx, item);
        }
        if (!separator_result.success) {
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureCounter::repetition_failure);
#endif
            ctx.log.rewind(before_log);
            if (separator_result.aborted) {
                input.reset(initial);
                ctx.log.rewind(initial_log);
                return {false, no_capture, true};
            }
            failed = true;
            break;
        }
        ++count;
        last_success = input.mark();
        if (input.mark() == before) {
            break;
        }
    }
    if (count < Shape::minimum) {
        input.reset(initial);
        ctx.log.rewind(initial_log);
        return {};
    }
    if (failed) {
        input.reset(last_success);
    }
    ctx.log.set_count(parent, count);
    ctx.log.close(parent, input.mark());
    return {true, static_cast<std::uint32_t>(ctx.log.size())};
}

template<class Body, class Ctx>
class CaptureChoicePlan;

template<class... A>
struct capture_alt_key_types;
template<>
struct capture_alt_key_types<>
{
    static constexpr CaptureKeyKind value = CaptureKeyKind::unknown;
};
template<class Head, class... Rest>
struct capture_alt_key_types<Head, Rest...>
{
    using Info = StaticInfo<Head>;
    static constexpr CaptureKeyKind current =
        Info::dispatchable ? Info::key_kind : CaptureKeyKind::unknown;
    static constexpr CaptureKeyKind value =
        capture_common_key(current, capture_alt_key_types<Rest...>::value);
};

template<class Body>
struct capture_alt_key;
template<class... A>
struct capture_alt_key<alt<A...>>
{
    static constexpr CaptureKeyKind value = capture_alt_key_types<A...>::value;
};

// A choice table needs a body that is a choice of at least four branches
// whose deciding elements are all characters or all token ids.
template<class Body, class Ctx>
consteval bool capture_choice_supported()
{
    if constexpr (!is_alt_v<Body>) {
        return false;
    } else if constexpr (Body::arity < 4) {
        return false;
    } else {
        constexpr auto kind = capture_alt_key<Body>::value;
        if constexpr (kind == CaptureKeyKind::character) {
            return sizeof(typename Ctx::value_type) == 1;
        } else if constexpr (kind == CaptureKeyKind::token_id) {
            using Value = typename Ctx::value_type;
            if constexpr (requires(const Value& value) { value.id; }) {
                using Key = std::remove_cv_t<decltype(std::declval<const Value&>().id)>;
                return std::is_integral_v<Key> || std::is_enum_v<Key>;
            } else {
                return false;
            }
        } else {
            return false;
        }
    }
}

template<class Ctx, CaptureKeyKind Kind>
struct CaptureChoiceKey;

template<class Ctx>
struct CaptureChoiceKey<Ctx, CaptureKeyKind::character>
{
    using type = typename Ctx::value_type;

    static constexpr type current(const Ctx& ctx) { return ctx.current(); }
    static constexpr std::int64_t number(type value)
    {
        return static_cast<unsigned char>(value);
    }
    static constexpr type from_number(std::int64_t value) { return static_cast<type>(value); }
};

template<class Ctx>
struct CaptureChoiceKey<Ctx, CaptureKeyKind::token_id>
{
    using type = std::remove_cv_t<decltype(std::declval<const typename Ctx::value_type&>().id)>;

    static constexpr type current(const Ctx& ctx) { return ctx.current().id; }
    static constexpr std::int64_t number(type value)
    {
        if constexpr (std::is_enum_v<type>) {
            return static_cast<std::int64_t>(
                static_cast<std::underlying_type_t<type>>(value));
        } else {
            return static_cast<std::int64_t>(value);
        }
    }
    static constexpr type from_number(std::int64_t value) { return static_cast<type>(value); }
};

template<class V>
constexpr std::int64_t capture_choice_number(const V& value)
{
    if constexpr (std::is_enum_v<V>) {
        return static_cast<std::int64_t>(static_cast<std::underlying_type_t<V>>(value));
    } else {
        return static_cast<std::int64_t>(value);
    }
}

// The token ids on an expression's left edge: through a choice, and through
// a sequence up to its first element that cannot match empty. Anything that
// is not a token comparison makes the bounds unusable.
template<class E>
constexpr bool capture_first_token_bounds(const E&, std::int64_t&, std::int64_t&)
{
    return false;
}

template<class T, class V>
constexpr bool capture_first_token_bounds(const tok_is<T, V>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest)
{
    const auto value = capture_choice_number(e.v);
    lowest = std::min(lowest, value);
    highest = std::max(highest, value);
    return true;
}

template<class E>
constexpr bool capture_first_token_bounds(const tok_t<E>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest)
{
    return capture_first_token_bounds(e.inner, lowest, highest);
}

template<class... A>
constexpr bool capture_first_token_bounds(const alt<A...>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest);
template<bool Skip, class... A>
constexpr bool capture_first_token_bounds(const seq<Skip, A...>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest);
template<bool Skip, class A>
constexpr bool capture_first_token_bounds(const plus<Skip, A>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest);
template<bool Skip, class A>
constexpr bool capture_first_token_bounds(const star<Skip, A>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest);
template<bool Skip, class A>
constexpr bool capture_first_token_bounds(const opt<Skip, A>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest);

template<class G, class Tag, bool Skip>
constexpr bool capture_first_token_bounds(const bound_rule<G, Tag, Skip>&,
                                          std::int64_t& lowest,
                                          std::int64_t& highest)
{
    return capture_first_token_bounds(capture_body<G, Tag, Skip>(), lowest, highest);
}

template<class... A>
constexpr bool capture_first_token_bounds(const alt<A...>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest)
{
    return e.map_children([&](const auto&... child) {
        return (capture_first_token_bounds(child, lowest, highest) && ...);
    });
}

template<std::size_t I, bool Skip, class... A>
constexpr bool capture_first_token_bounds_seq(const seq<Skip, A...>& e,
                                              std::int64_t& lowest,
                                              std::int64_t& highest)
{
    if constexpr (I == sizeof...(A)) {
        return true;
    } else {
        using Child = child_type_t<I, child_list<A...>>;
        if (!capture_first_token_bounds(get<I>(e.kids), lowest, highest)) {
            return false;
        }
        if constexpr (capture_first<Child>::nullable) {
            return capture_first_token_bounds_seq<I + 1>(e, lowest, highest);
        } else {
            return true;
        }
    }
}

template<bool Skip, class... A>
constexpr bool capture_first_token_bounds(const seq<Skip, A...>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest)
{
    return capture_first_token_bounds_seq<0>(e, lowest, highest);
}

template<bool Skip, class A>
constexpr bool capture_first_token_bounds(const plus<Skip, A>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest)
{
    return capture_first_token_bounds(e.kid, lowest, highest);
}
template<bool Skip, class A>
constexpr bool capture_first_token_bounds(const star<Skip, A>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest)
{
    return capture_first_token_bounds(e.kid, lowest, highest);
}
template<bool Skip, class A>
constexpr bool capture_first_token_bounds(const opt<Skip, A>& e,
                                          std::int64_t& lowest,
                                          std::int64_t& highest)
{
    return capture_first_token_bounds(e.kid, lowest, highest);
}

// The choice table of one alternation. For every element it says which is
// the first branch that may match it and how many may: one (direct), several
// (group), none (no_match), or that the decision is not static from some
// branch on (generic). Where the body is a constant expression the table is
// built at compile time and the plan is a constant-initialized object.
template<class... A, class Ctx>
class CaptureChoicePlan<alt<A...>, Ctx>
{
    using Alt = alt<A...>;
    static constexpr CaptureKeyKind kind = capture_alt_key_types<A...>::value;
    // Every byte for characters; token ids must stay under the same size.
    static constexpr std::size_t table_size = kind == CaptureKeyKind::character ? 256 : 512;
    using KeyTraits = CaptureChoiceKey<Ctx, kind>;
    using Key = typename KeyTraits::type;

public:
    constexpr explicit CaptureChoicePlan(const Alt& e, std::string_view name) : m_name{name}
    {
        m_outside = classify<false>(e, Key{});
        m_table.fill(m_outside);
        if constexpr (kind == CaptureKeyKind::character) {
            m_last_key = 255;
            for (std::int64_t value = 0; value < 256; ++value) {
                m_table[static_cast<std::size_t>(value)] =
                    classify<true>(e, KeyTraits::from_number(value));
            }
        } else {
            std::int64_t lowest = std::numeric_limits<std::int64_t>::max();
            std::int64_t highest = std::numeric_limits<std::int64_t>::min();
            bool valid = true;
            e.map_children([&]<class... E>(const E&... branch) {
                const auto add = [&]<class B>(const B& value) {
                    using Info = StaticInfo<B>;
                    if constexpr (Info::dispatchable &&
                                  Info::key_kind == CaptureKeyKind::token_id) {
                        valid = capture_first_token_bounds(value, lowest, highest) && valid;
                    }
                };
                (add(branch), ...);
            });
            if (!valid || lowest > highest || lowest < 0 ||
                highest >= static_cast<std::int64_t>(table_size)) {
                m_usable = false;
                m_outside = {0, CaptureChoiceResult::generic};
                return;
            }
            m_first_key = lowest;
            m_last_key = highest;
            for (auto value = lowest; value <= highest; ++value) {
                m_table[static_cast<std::size_t>(value - lowest)] =
                    classify<true>(e, KeyTraits::from_number(value));
            }
        }
    }

    std::string_view name() const noexcept { return m_name; }

    static constexpr CaptureKeyKind element_kind = kind;
    static constexpr std::size_t size = table_size;

    // The decision for one element, table bounds included.
    constexpr CaptureChoiceEntry entry(Key key) const
    {
        if (!m_usable) {
            return {0, CaptureChoiceResult::generic};
        }
        const auto value = KeyTraits::number(key);
        if (value < m_first_key || value > m_last_key) {
            return m_outside;
        }
        return m_table[static_cast<std::size_t>(value - m_first_key)];
    }

    CaptureChoiceEntry choose(const Ctx& ctx) const
    {
        if (!m_usable) {
            return {0, CaptureChoiceResult::generic};
        }
        if (ctx.ended()) {
            return m_outside;
        }
        return entry(KeyTraits::current(ctx));
    }

private:
    // The branches up to the first that cannot be decided on its first
    // element: that one ends the static decision with whatever candidates
    // were found before it.
    template<bool Match, std::size_t... I>
    static constexpr CaptureChoiceEntry classify(const Alt& e, Key key, std::index_sequence<I...>)
    {
        CaptureChoiceEntry out;
        std::uint32_t candidates = 0;
        bool stopped = false;
        CaptureKeyProbe<Key, kind> probe{key};
        const auto branch = [&](std::size_t index, const auto& value) {
            if (stopped) {
                return;
            }
            using Branch = std::remove_cvref_t<decltype(value)>;
            using Info = StaticInfo<Branch>;
            if constexpr (Info::dispatchable && Info::key_kind == kind) {
                if constexpr (Match) {
                    if (Info::matches(probe, value)) {
                        if (out.first == no_capture) {
                            out.first = static_cast<std::uint32_t>(index);
                        }
                        ++candidates;
                    }
                }
            } else {
                if (out.first == no_capture) {
                    out.first = static_cast<std::uint32_t>(index);
                    out.result = CaptureChoiceResult::generic;
                } else {
                    ++candidates;
                }
                stopped = true;
            }
        };
        (branch(I, get<I>(e.kids)), ...);
        if (out.result != CaptureChoiceResult::generic) {
            out.result = out.first == no_capture
                ? CaptureChoiceResult::no_match
                : (candidates == 1 ? CaptureChoiceResult::direct
                                   : CaptureChoiceResult::group);
        }
        return out;
    }

    template<bool Match>
    static constexpr CaptureChoiceEntry classify(const Alt& e, Key key)
    {
        return classify<Match>(e, key, std::index_sequence_for<A...>{});
    }

    std::array<CaptureChoiceEntry, table_size> m_table{};
    CaptureChoiceEntry m_outside;
    std::string_view m_name;
    std::int64_t m_first_key = 0;
    std::int64_t m_last_key = 0;
    bool m_usable = true;
};

template<class Body, bool Skip>
struct capture_body_prefix
{
    static constexpr bool value = false;
    static constexpr bool whole = false;
    using Prefix = void;
};
template<bool Skip, class G, class Tag, bool BodySkip>
struct capture_body_prefix<bound_rule<G, Tag, BodySkip>, Skip>
{
    static constexpr bool value = BodySkip == Skip;
    static constexpr bool whole = value;
    using Prefix = bound_rule<G, Tag, BodySkip>;
};
template<bool Skip, bool BodySkip, class G, class Tag, bool PrefixSkip, class... Rest>
struct capture_body_prefix<seq<BodySkip, bound_rule<G, Tag, PrefixSkip>, Rest...>, Skip>
{
    static constexpr bool value = BodySkip == Skip && PrefixSkip == Skip;
    static constexpr bool whole = false;
    using Prefix = bound_rule<G, Tag, PrefixSkip>;
};

template<class E>
struct capture_branch_prefix
{
    static constexpr bool value = false;
    using Prefix = void;
};
template<class G, class Tag, bool Skip>
struct capture_branch_prefix<bound_rule<G, Tag, Skip>>
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    using Shape = capture_body_prefix<Body, Skip>;
    static constexpr bool value =
        Shape::value && !Tag::template has_recover<G>() &&
        !capture_may_left_recurse_v<G, Tag, Skip, Body>;
    using Prefix = typename Shape::Prefix;
};

template<class Prefix, class Branch, bool = capture_branch_prefix<Branch>::value>
struct capture_same_prefix : std::false_type
{};
template<class Prefix, class Branch>
struct capture_same_prefix<Prefix, Branch, true>
    : std::is_same<Prefix, typename capture_branch_prefix<Branch>::Prefix>
{};

template<class Prefix, class... Branches>
struct capture_prefix_run;
template<class Prefix>
struct capture_prefix_run<Prefix> : std::integral_constant<std::size_t, 0>
{};
template<class Prefix, class Head, class... Tail>
struct capture_prefix_run<Prefix, Head, Tail...>
    : std::integral_constant<std::size_t,
                             capture_same_prefix<Prefix, Head>::value
                                 ? 1 + capture_prefix_run<Prefix, Tail...>::value
                                 : 0>
{};

// How many of the branches I .. I+N-1 of a child list have an action.
template<class G, class List, std::size_t I, std::size_t N>
struct capture_factored_actions
    : std::integral_constant<std::size_t,
                             capture_factored_actions<G, List, I + 1, N - 1>::value +
                                 (child_type_t<I, List>::tag::template has_action<G>() ? 1 : 0)>
{};
template<class G, class List, std::size_t I>
struct capture_factored_actions<G, List, I, 0> : std::integral_constant<std::size_t, 0>
{};

template<class Branch, bool IsRule = capture_branch_prefix<Branch>::value>
struct capture_branch_grammar
{
    using type = void;
};
template<class Branch>
struct capture_branch_grammar<Branch, true>
{
    using type = typename Branch::grammar;
};

template<std::size_t I, class... Branches>
struct capture_prefix_plan;
template<class Head, class... Tail>
struct capture_prefix_plan<0, Head, Tail...>
{
    using Start = capture_branch_prefix<Head>;
    using Prefix = typename Start::Prefix;
    static constexpr std::size_t count =
        Start::value ? 1 + capture_prefix_run<Prefix, Tail...>::value : 0;
    static constexpr bool enabled = Start::value && count >= 2;
    // A sparse log opens one rule event before the shared prefix, for
    // whichever of these branches wins: so they have to agree on whether a
    // branch has one, and then either all open it or none does.
    static constexpr std::size_t actions = capture_factored_actions<
        typename capture_branch_grammar<Head>::type,
        child_list<Head, Tail...>,
        0,
        count>::value;
    static constexpr bool rule_event = actions != 0;
    static constexpr bool uniform_events = actions == 0 || actions == count;
};
template<std::size_t I, class Head, class... Tail>
struct capture_prefix_plan<I, Head, Tail...> : capture_prefix_plan<I - 1, Tail...>
{
};

// Whether the shared prefix of a factoring produces a record of its own. A
// branch without one has `void` for its prefix, and `OutputPlan<void>` names
// nothing: MSVC instantiates the right operand of an `if constexpr`
// condition's `&&` all the same.
template<class Prefix, class Ctx>
struct capture_prefix_node : std::false_type
{
};
template<class G, class Tag, bool Skip, class Ctx>
struct capture_prefix_node<bound_rule<G, Tag, Skip>, Ctx>
    : std::bool_constant<OutputPlan<bound_rule<G, Tag, Skip>, Ctx>::produces_node>
{
};

template<class G, class Tag, bool Skip, class Prefix, class Ctx, bool Sparse, class Cut>
CaptureResult capture_factored_rule(CaptureContext<Ctx, Sparse, Cut>& ctx,
                                    std::size_t start,
                                    std::size_t prefix_end,
                                    CaptureResult prefix,
                                    std::uint32_t event)
{
    if constexpr (Tag::template has_recover<G>()) {
        throw std::logic_error{"peglib: parse_ast_capture does not support recovery yet"};
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureCounter::rule_evaluation);
    ctx.log.note(CaptureCounter::simple_rule_frame);
#endif
    auto& input = *ctx.input;
    const auto& lr_identity = rule_entity<G, Tag, typename CaptureBase<Ctx>::type, Skip>();
    typename Ctx::LRFrame frame{&lr_identity, start, false, input.lr_top()};
    frame.cut_depth = static_cast<std::uint32_t>(input.cut_depth());
    const std::uint32_t quiet = input.open_rule(frame.quiet_call);
    input.lr_push(&frame);
    CaptureResult result;
    {
        const ScopeGuard pop_frame{[&input, &frame, quiet] {
            input.restore_quiet(quiet);
            input.lr_pop(&frame);
        }};
        using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
        using Shape = capture_body_prefix<Body, Skip>;
        const auto& body = capture_body<G, Tag, Skip>();
        input.reset(prefix_end);
        frame.working = {};
        if constexpr (Shape::whole) {
            result = prefix;
        } else {
            std::uint32_t parent = no_capture;
            if constexpr (!Sparse && OutputPlan<Body, Ctx>::produces_node) {
                parent = ctx.log.open(start);
            }
            // In a sparse log the prefix's events are already where the
            // fold reads them, after the rule's: what is left is the rest.
            result = capture_seq<1>(ctx, body, start, parent);
            if constexpr (!Sparse) {
                if (result.success && parent != no_capture) {
                    if constexpr (OutputPlan<Prefix, Ctx>::produces_node) {
                        ctx.log.prepend_child(parent, prefix.capture);
                    }
                    ctx.log.finish(parent, input.mark());
                }
            }
        }
        input.merge_failure(frame.history, frame.working);
        frame.working = {};
        if (!result.success) {
            input.reset(start);
            record_capture_failure<G, Tag, Skip>(ctx, start);
            input.merge_failure(frame.history, frame.working);
            frame.working = {};
        }
    }
    if (!frame.quiet_call) {
        input.absorb(frame.history);
    }
    if (result.success) {
        capture_close_rule_event(ctx, event);
        result = finish_simple_capture_rule<G, Tag, Skip>(ctx, start, result);
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note_rule(lr_identity.name(), result.success);
#endif
    return result;
}

template<class Prefix, class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_factored_rule_for(CaptureContext<Ctx, Sparse, Cut>& ctx,
                                        const bound_rule<G, Tag, Skip>&,
                                        std::size_t start,
                                        std::size_t prefix_end,
                                        CaptureResult prefix,
                                        std::uint32_t event)
{
    return capture_factored_rule<G, Tag, Skip, Prefix>(ctx, start, prefix_end, prefix, event);
}

template<std::size_t I = 0, bool Factor = true, class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_alt(CaptureContext<Ctx, Sparse, Cut>& ctx,
                          const alt<A...>& e,
                          std::size_t start,
                          std::uint32_t event);

// The alternation's output once branch I won. A linked log opens the
// alternation's record here, around the winner's. A sparse log opened its
// event before the first branch ran (capture_alt_eval): the winner goes on
// that, and the capture is the index after the winner's events.
template<std::size_t I, class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_alt_success(CaptureContext<Ctx, Sparse, Cut>& ctx,
                                  const alt<A...>&,
                                  std::size_t start,
                                  CaptureResult result,
                                  std::uint32_t event)
{
    if constexpr (Sparse) {
        (void)start;
        if constexpr (alt<A...>::template produces_node<Ctx>) {
            ctx.log.set_winner(event, I);
            return CaptureResult{true, static_cast<std::uint32_t>(ctx.log.size())};
        } else {
            return result;
        }
    } else if constexpr (OutputPlan<alt<A...>, Ctx>::produces_node) {
        const auto parent = ctx.log.open(start);
        ctx.log.set_winner(parent, I);
        ctx.log.finish(parent, ctx.input->mark());
        if (result.capture != no_capture) {
            ctx.log.add_child(parent, result.capture);
            if (ctx.log.has_recovery(result.capture)) {
                ctx.log.add_flags(parent, node_has_recovery);
            }
        }
        return {true, parent};
    } else {
        return result;
    }
}

template<std::size_t I, std::size_t End, class Prefix, class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_factored_branches(CaptureContext<Ctx, Sparse, Cut>& ctx,
                                        const alt<A...>& e,
                                        std::size_t start,
                                        std::size_t prefix_end,
                                        CaptureResult prefix,
                                        CaptureMark group_mark,
                                        CaptureMark prefix_mark,
                                        std::uint32_t event,
                                        std::uint32_t rule_event)
{
    if constexpr (I == End) {
        ctx.log.rewind(group_mark);
        ctx.input->reset(start);
        return capture_alt<End>(ctx, e, start, event);
    } else {
        auto result = capture_factored_rule_for<Prefix>(
            ctx, get<I>(e.kids), start, prefix_end, prefix, rule_event);
        if (result.success) {
            return capture_alt_success<I>(ctx, e, start, result, event);
        }
#if defined(PEGLIB_CAPTURE_STATS)
        ctx.log.note(CaptureCounter::alternative_failure);
#endif
        ctx.log.rewind(prefix_mark);
        if (result.aborted) {
            ctx.log.rewind(group_mark);
            return result;
        }
        if (ctx.input->cut_here()) {
            ctx.log.rewind(group_mark);
            return {false, no_capture, true};
        }
        return capture_factored_branches<I + 1, End, Prefix>(ctx,
                                                             e,
                                                             start,
                                                             prefix_end,
                                                             prefix,
                                                             group_mark,
                                                             prefix_mark,
                                                             event,
                                                             rule_event);
    }
}

template<std::size_t I, class Prefix, std::size_t Count, class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_factored_alt(CaptureContext<Ctx, Sparse, Cut>& ctx,
                                   const alt<A...>& e,
                                   std::size_t start,
                                   std::uint32_t event)
{
    const auto group_mark = ctx.log.mark();
    // The factored rules' event comes first in a sparse log: the shared
    // prefix's events are written before it is known which of them wins.
    std::uint32_t rule_event = no_capture;
    if constexpr (Sparse && capture_prefix_plan<I, A...>::rule_event) {
        rule_event = ctx.log.open(EventKind::rule, start);
    }
    CaptureResult prefix;
    bool unsupported = false;
    {
        const bool previous = std::exchange(ctx.prefix_probe, true);
        const ScopeGuard restore_probe{[&ctx, previous] { ctx.prefix_probe = previous; }};
        try {
            prefix = capture_expr(ctx, Prefix{});
        } catch (const CapturePrefixUnsupported&) {
            unsupported = true;
        }
    }
    if (unsupported || !prefix.success) {
        ctx.log.rewind(group_mark);
        ctx.input->reset(start);
        return capture_alt<I, false>(ctx, e, start, event);
    }
    const auto prefix_end = ctx.input->mark();
    const auto prefix_mark = ctx.log.mark();
    return capture_factored_branches<I, I + Count, Prefix>(ctx,
                                                            e,
                                                            start,
                                                            prefix_end,
                                                            prefix,
                                                            group_mark,
                                                            prefix_mark,
                                                            event,
                                                            rule_event);
}

// One branch after another. A branch whose deciding element is known and is
// not the current one records what it would record on failure and is not run.
template<std::size_t I, bool Factor, class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_alt(CaptureContext<Ctx, Sparse, Cut>& ctx,
                          const alt<A...>& e,
                          std::size_t start,
                          std::uint32_t event)
{
    if constexpr (I == sizeof...(A)) {
        return {};
    } else {
        using Branch = child_type_t<I, child_list<A...>>;
        using Info = StaticInfo<Branch>;
        if constexpr (Info::dispatchable) {
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureCounter::first_probe);
#endif
            if (!Info::matches(*ctx.input, get<I>(e.kids))) {
#if defined(PEGLIB_CAPTURE_STATS)
                ctx.log.note(CaptureCounter::alternative_failure);
                if constexpr (is_bound_rule_v<Branch>) {
                    ctx.log.note(CaptureCounter::first_skipped_rule);
                }
#endif
                Info::fail(*ctx.input, get<I>(e.kids));
                return capture_alt<I + 1>(ctx, e, start, event);
            }
        }
        // One condition, and the branch that is not factored in its else:
        // MSVC takes a return that ends the branch of a nested `if constexpr`
        // for the end of the block around it, and reports what follows the
        // block as unreachable code (C4702) in a Debug build.
        using PrefixPlan = capture_prefix_plan<I, A...>;
        if constexpr (Factor && PrefixPlan::enabled &&
                      (!Sparse || PrefixPlan::uniform_events) &&
                      capture_prefix_node<typename PrefixPlan::Prefix, Ctx>::value) {
            return capture_factored_alt<I, typename PrefixPlan::Prefix, PrefixPlan::count>(
                ctx, e, start, event);
        } else {
            const auto log_mark = ctx.log.mark();
            auto result = capture_expr(ctx, get<I>(e.kids));
            if (result.success) {
                return capture_alt_success<I>(ctx, e, start, result, event);
            }
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureCounter::alternative_failure);
#endif
            ctx.log.rewind(log_mark);
            if (result.aborted) {
                return result;
            }
            if (ctx.input->cut_here()) {
                return {false, no_capture, true};
            }
            ctx.input->reset(start);
            return capture_alt<I + 1>(ctx, e, start, event);
        }
    }
}

// The branches a choice table skipped: each records what it would record on
// failure, in order, so the diagnostics are those of the ordered path.
template<std::size_t I, class... A, class Ctx, bool Sparse, class Cut>
void capture_alt_skipped_before(CaptureContext<Ctx, Sparse, Cut>& ctx, const alt<A...>& e, std::size_t first)
{
    if constexpr (I < sizeof...(A)) {
        if (I == first) {
            return;
        }
        using Branch = child_type_t<I, child_list<A...>>;
        using Info = StaticInfo<Branch>;
        if constexpr (Info::dispatchable) {
            Info::fail(*ctx.input, get<I>(e.kids));
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureCounter::alternative_failure);
            ctx.log.note(CaptureCounter::choice_skipped);
            if constexpr (is_bound_rule_v<Branch>) {
                ctx.log.note(CaptureCounter::first_skipped_rule);
            }
#endif
        }
        capture_alt_skipped_before<I + 1>(ctx, e, first);
    }
}

#define PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(I)                                                        \
    case I:                                                                                         \
        if constexpr (I < sizeof...(A)) {                                                          \
            return capture_alt<I>(ctx, e, start, event);                                            \
        } else {                                                                                    \
            assert(false);                                                                          \
            return {};                                                                              \
        }

// Continue the ordered path at the branch the table named. The branch's own
// element is looked at again there: that is one comparison, against a second
// instantiation of every branch.
template<class... A, class Ctx, bool Sparse, class Cut, std::size_t... I>
CaptureResult capture_alt_run(CaptureContext<Ctx, Sparse, Cut>& ctx,
                              const alt<A...>& e,
                              std::size_t start,
                              std::uint32_t first,
                              std::uint32_t event,
                              std::index_sequence<I...>)
{
    if constexpr (sizeof...(A) <= 32) {
        switch (first) {
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(0)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(1)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(2)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(3)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(4)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(5)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(6)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(7)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(8)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(9)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(10)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(11)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(12)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(13)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(14)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(15)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(16)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(17)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(18)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(19)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(20)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(21)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(22)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(23)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(24)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(25)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(26)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(27)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(28)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(29)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(30)
            PEGLIB_DETAIL_CAPTURE_CHOICE_CASE(31)
            default:
                break;
        }
        assert(false);
        return {};
    } else {
        using Runner = CaptureResult (*)(CaptureContext<Ctx, Sparse, Cut>&,
                                         const alt<A...>&,
                                         std::size_t,
                                         std::uint32_t);
        static constexpr Runner runners[] = {
            [](CaptureContext<Ctx, Sparse, Cut>& c, const alt<A...>& value, std::size_t position, std::uint32_t event) {
                return capture_alt<I>(c, value, position, event);
            }...};
        return runners[first](ctx, e, start, event);
    }
}

#undef PEGLIB_DETAIL_CAPTURE_CHOICE_CASE

// One evaluation of an alternation: its branches in order from `first` on,
// with the alternation's own output around it. A sparse log writes the
// alternation's event before the first branch runs, so that the winner's
// events follow it; when every branch fails the event goes with them. A
// linked log opens nothing here: its record is opened around the winner.
template<class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_alt_eval(CaptureContext<Ctx, Sparse, Cut>& ctx,
                               const alt<A...>& e,
                               std::size_t start,
                               std::uint32_t first)
{
    const auto log_mark = ctx.log.mark();
    std::uint32_t event = no_capture;
    if constexpr (Sparse && alt<A...>::template produces_node<Ctx>) {
        event = ctx.log.open(EventKind::choice, start);
    }
    auto result = first == 0
                      ? capture_alt(ctx, e, start, event)
                      : capture_alt_run(ctx, e, start, first, event,
                                        std::index_sequence_for<A...>{});
    if constexpr (Sparse) {
        if (!result.success) {
            ctx.log.rewind(log_mark);
        } else if (event != no_capture) {
            ctx.log.close(event, ctx.input->mark());
        }
    }
    return result;
}

// The choice of one alternation, decided by its table. The branches before
// the first candidate are skipped; from there the ordered path runs with its
// fallbacks and diagnostics, so the winner and the events are the same.
template<class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx,
                           const alt<A...>& e,
                           const CaptureChoicePlan<alt<A...>, Ctx>& plan)
{
    const CaptureCutScope<alt<A...>, Ctx, Cut> cut_scope{*ctx.input, Ctx::Scope::alt};
    const auto start = ctx.input->mark();
    auto choice = plan.choose(*ctx.input);
    // Nothing is skipped when the first candidate is the first branch.
    if (choice.first == 0 && choice.result != CaptureChoiceResult::no_match) {
        choice.result = CaptureChoiceResult::generic;
    }
    capture_alt_skipped_before<0>(ctx, e, choice.first);
#if defined(PEGLIB_CAPTURE_STATS)
    switch (choice.result) {
    case CaptureChoiceResult::direct:
        ctx.log.note(CaptureCounter::choice_direct);
        break;
    case CaptureChoiceResult::group:
        ctx.log.note(CaptureCounter::choice_group);
        break;
    case CaptureChoiceResult::no_match:
        ctx.log.note(CaptureCounter::choice_no_match);
        break;
    case CaptureChoiceResult::generic:
        ctx.log.note(CaptureCounter::choice_generic);
        break;
    }
    ctx.log.note_choice(
        plan.name(), choice, choice.first == no_capture ? sizeof...(A) : choice.first);
#endif
    if (choice.result == CaptureChoiceResult::no_match) {
        return {};
    }
    return capture_alt_eval(ctx, e, start, choice.first);
}

template<class... A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const alt<A...>& e)
{
    const CaptureCutScope<alt<A...>, Ctx, Cut> cut_scope{*ctx.input, Ctx::Scope::alt};
    return capture_alt_eval(ctx, e, ctx.input->mark(), 0);
}

template<class G,
         class Tag,
         bool Skip,
         class Ctx,
         class Body = bind_t<G, decltype(Tag::template body<G>()), Skip>,
         bool UseChoice = capture_choice_supported<Body, Ctx>()>
class CaptureRulePlan;

// The plan of a rule whose body is a choice table: the bound body and the
// table over it.
template<class G, class Tag, bool Skip, class Ctx, class Body>
class CaptureRulePlan<G, Tag, Skip, Ctx, Body, true>
{
public:
    constexpr CaptureRulePlan()
        : body{bind_expr<G, Skip>(Tag::template body<G>())}, choice{body, Tag::name}
    {
    }

    template<bool Sparse, class Cut>
    CaptureResult run(CaptureContext<Ctx, Sparse, Cut>& ctx) const
    {
        return capture_expr(ctx, body, choice);
    }

    const Body& expression() const noexcept { return body; }
    const CaptureChoicePlan<Body, Ctx>& choice_plan() const noexcept { return choice; }

private:
    Body body;
    CaptureChoicePlan<Body, Ctx> choice;
};

// A plan whose body is a constant expression is built at compile time; one
// whose grammar has expressions that are not literal types is initialized on
// first use. Reuse the body probe instead of constructing the complete table
// once for detection and again for static initialization.
template<class G, class Tag, bool Skip, class Ctx, class Body, class = void>
inline constexpr bool capture_constexpr_plan_v = capture_constexpr_body_v<G, Tag, Skip>;

template<class G, class Tag, bool Skip, class Ctx,
         class Body = bind_t<G, decltype(Tag::template body<G>()), Skip>>
const CaptureRulePlan<G, Tag, Skip, Ctx, Body, true>& capture_rule_plan()
{
    if constexpr (capture_constexpr_plan_v<G, Tag, Skip, Ctx, Body>) {
        static constexpr CaptureRulePlan<G, Tag, Skip, Ctx, Body, true> plan{};
        return plan;
    } else {
        static const CaptureRulePlan<G, Tag, Skip, Ctx, Body, true> plan{};
        return plan;
    }
}

template<bool OuterSkip, class Rule, class Ctx, bool Sparse, class Cut>
struct RuleLoopPlanFor : std::false_type
{};

template<bool OuterSkip, class G, class Tag, bool RuleSkip, class Ctx, bool Sparse, class Cut>
struct RuleLoopPlanFor<OuterSkip, bound_rule<G, Tag, RuleSkip>, Ctx, Sparse, Cut>
{
    using Grammar = G;
    using RuleTag = Tag;
    using Rule = bound_rule<G, Tag, RuleSkip>;
    using Body = bind_t<G, decltype(Tag::template body<G>()), RuleSkip>;
    static constexpr bool outer_skip = OuterSkip;
    static constexpr bool rule_skip = RuleSkip;
    static constexpr bool value =
        Sparse && !Cut::track_cut && OuterSkip == RuleSkip &&
        !Tag::template has_recover<G>() && OutputPlan<Rule, Ctx>::produces_node &&
        !capture_reaches_lr<G, Rule>::value && capture_choice_supported<Body, Ctx>() &&
        capture_constexpr_plan_v<G, Tag, RuleSkip, Ctx, Body>;
};

template<class E, class Ctx, bool Sparse, class Cut>
struct RuleLoopPlan : std::false_type
{};

template<bool Skip, class Rule, class Ctx, bool Sparse, class Cut>
struct RuleLoopPlan<star<Skip, Rule>, Ctx, Sparse, Cut>
    : RuleLoopPlanFor<Skip, Rule, Ctx, Sparse, Cut>
{};

template<bool Skip, class Rule, class Ctx, bool Sparse, class Cut>
struct RuleLoopPlan<plus<Skip, Rule>, Ctx, Sparse, Cut>
    : RuleLoopPlanFor<Skip, Rule, Ctx, Sparse, Cut>
{};

// ---------------------------------------------------------------------------
// Operator chains
// ---------------------------------------------------------------------------
// A precedence ladder written as rules `L = N >> *((ops) >> N)` (one that
// binds to the left) and `L = N >> -(ops >> L)` (one that binds to the
// right) is evaluated one level at a time: every operand passes through all
// of them, and each opens a frame, writes its event and probes its
// operators. Where the levels are levels of one chain, the entry rule's body
// runs them as one loop instead. The operand is evaluated as it was; what
// lies between the operands, the operators, is looked up in one table that
// says which level takes the token. The levels in between leave no frame and
// no event; the fold calls their actions in the order the ladder's fold
// would, with the same arguments, so the value is the ladder's.

// Whether evaluation can end in Abort: through every rule an expression
// references, a rule on the path not looked through again. A custom expression
// implements ParseResult and may abort, so an unknown one is a barrier. The
// built-in leaves below are the ones known not to.
template<class G, class E, class Seen = typelist<>>
struct capture_reaches_cut : std::true_type
{
};
template<class G, class F, class Seen>
struct capture_reaches_cut<G, pred_t<F>, Seen> : std::false_type
{
};
template<class G, class Seen>
struct capture_reaches_cut<G, any_t, Seen> : std::false_type
{
};
template<class G, class Seen>
struct capture_reaches_cut<G, eof_t, Seen> : std::false_type
{
};
template<class G, class Seen>
struct capture_reaches_cut<G, eol_t, Seen> : std::false_type
{
};
template<class G, class V, class Seen>
struct capture_reaches_cut<G, ch<V>, Seen> : std::false_type
{
};
template<class G, class V, class Seen>
struct capture_reaches_cut<G, rng_t<V>, Seen> : std::false_type
{
};
template<class G, std::size_t N, class Seen>
struct capture_reaches_cut<G, set_t<N>, Seen> : std::false_type
{
};
template<class G, std::size_t N, class Seen>
struct capture_reaches_cut<G, lit_t<N>, Seen> : std::false_type
{
};
template<class G, class T, class V, class Seen>
struct capture_reaches_cut<G, tok_is<T, V>, Seen> : std::false_type
{
};
template<class G, class E, class Seen>
struct capture_reaches_cut<G, tok_t<E>, Seen> : capture_reaches_cut<G, E, Seen>
{
};
template<class G, std::size_t N, class Seen>
struct capture_reaches_cut<G, tok_lit_t<N>, Seen> : std::false_type
{
};
template<class G, class F, class Seen>
struct capture_reaches_cut<G, matcher_t<F>, Seen> : std::false_type
{
};
template<class G, class Seen>
struct capture_reaches_cut<G, eps_t, Seen> : std::false_type
{
};
template<class G, class Seen>
struct capture_reaches_cut<G, cut_t, Seen> : std::true_type
{
};
template<class G, class A, class Seen>
struct capture_reaches_cut<G, commit<A>, Seen> : std::true_type
{
};
template<class G, class A, class Seen>
struct capture_reaches_cut<G, attempt<A>, Seen> : std::true_type
{
};
template<class G, class Tag, bool Skip, class... Seen>
struct capture_reaches_cut<G, bound_rule<G, Tag, Skip>, typelist<Seen...>>
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    static constexpr bool value = [] {
        if constexpr ((std::is_same_v<Tag, Seen> || ...)) {
            return false;
        } else {
            return capture_reaches_cut<G, Body, typelist<Seen..., Tag>>::value;
        }
    }();
};
template<class G, bool Skip, class... A, class Seen>
struct capture_reaches_cut<G, seq<Skip, A...>, Seen>
    : std::bool_constant<(capture_reaches_cut<G, A, Seen>::value || ...)>
{
};
template<class G, class... A, class Seen>
struct capture_reaches_cut<G, alt<A...>, Seen>
    : std::bool_constant<(capture_reaches_cut<G, A, Seen>::value || ...)>
{
};
template<class G, bool Skip, class A, class Seen>
struct capture_reaches_cut<G, star<Skip, A>, Seen> : capture_reaches_cut<G, A, Seen>
{
};
template<class G, bool Skip, class A, class Seen>
struct capture_reaches_cut<G, plus<Skip, A>, Seen> : capture_reaches_cut<G, A, Seen>
{
};
template<class G, bool Skip, class A, class Seen>
struct capture_reaches_cut<G, times<Skip, A>, Seen> : capture_reaches_cut<G, A, Seen>
{
};
template<class G, bool Skip, class A, class Seen>
struct capture_reaches_cut<G, opt<Skip, A>, Seen> : capture_reaches_cut<G, A, Seen>
{
};
template<class G, class A, class Seen>
struct capture_reaches_cut<G, not_<A>, Seen> : capture_reaches_cut<G, A, Seen>
{
};
template<class G, class A, class Seen>
struct capture_reaches_cut<G, and_<A>, Seen> : capture_reaches_cut<G, A, Seen>
{
};
template<class G, class A, class Seen>
struct capture_reaches_cut<G, lexeme<A>, Seen> : capture_reaches_cut<G, A, Seen>
{
};

// One level of a chain: a rule whose body is an operand and then zero or
// more (operator operand), both operands the same rule; or an operand and
// one optional (operator this rule).
template<class G,
         class Tag,
         bool Skip,
         class Body = bind_t<G, decltype(Tag::template body<G>()), Skip>>
struct capture_chain_level
{
    static constexpr bool left = false;
    static constexpr bool right = false;
    using Operand = Tag;
    using Ops = void;
};
template<class G, class Tag, bool Skip, bool S, class Next, class Operators>
struct capture_chain_level<
    G,
    Tag,
    Skip,
    seq<S, bound_rule<G, Next, S>, star<S, seq<S, Operators, bound_rule<G, Next, S>>>>>
{
    static constexpr bool left = true;
    static constexpr bool right = false;
    using Operand = Next;
    using Ops = Operators;
};
template<class G, class Tag, bool Skip, bool S, class Next, class Operators>
struct capture_chain_level<
    G,
    Tag,
    Skip,
    seq<S, bound_rule<G, Next, S>, opt<S, seq<S, Operators, bound_rule<G, Tag, S>>>>>
{
    static constexpr bool left = false;
    static constexpr bool right = true;
    using Operand = Next;
    using Ops = Operators;
};

// The operators of a level: a value token, or an alternation of them all
// over one token type, so that the operator's value is the token whatever
// branch matched.
template<class Ops>
struct capture_chain_ops
{
    static constexpr bool value = false;
    static constexpr std::size_t count = 0;
};
template<class T, class V>
struct capture_chain_ops<tok_t<tok_is<T, V>>>
{
    static constexpr bool value = true;
    static constexpr std::size_t count = 1;
};
// The token type an operator's expression is over: none for anything else.
template<class Ops>
struct capture_chain_token
{
    using type = void;
};
template<class T, class V>
struct capture_chain_token<tok_t<tok_is<T, V>>>
{
    using type = T;
};
template<class A, class... Rest>
struct capture_chain_same_token
    : std::bool_constant<capture_chain_ops<A>::value && (capture_chain_ops<Rest>::value && ...) &&
                         (std::is_same_v<typename capture_chain_token<A>::type,
                                         typename capture_chain_token<Rest>::type> && ...)>
{
};
template<class... A>
struct capture_chain_ops<alt<A...>>
    : std::bool_constant<(sizeof...(A) >= 2) && capture_chain_same_token<A...>::value>
{
    static constexpr std::size_t count = sizeof...(A);
};

// The expression the fold reads an operator's leaf through: the token, or
// the alternation's first branch (every branch reads it the same way).
template<class Ops>
struct capture_chain_branch;
template<class E>
struct capture_chain_branch<tok_t<E>>
{
    using type = tok_t<E>;
};
template<class... A>
struct capture_chain_branch<alt<A...>>
{
    using type = child_type_t<0, child_list<A...>>;
};

// Whether the rule is a level of a chain: of the shape, with an action, a
// constant body (its operators are read at compile time), operators that are
// value tokens over one type, and no recovery. A rule on the path is not
// looked through again.
template<class G, class Tag, bool Skip, class Path>
inline constexpr bool capture_chain_is_level_v =
    !capture_tag_on_path_v<Tag, Path> && [] {
        using Level = capture_chain_level<G, Tag, Skip>;
        return (Level::left || Level::right) && Tag::template has_action<G>() &&
               !Tag::template has_recover<G>() && capture_constexpr_body_v<G, Tag, Skip> &&
               capture_chain_ops<typename Level::Ops>::value;
    }();

template<class T, class List>
struct capture_chain_cons;
template<class T, class... Ts>
struct capture_chain_cons<T, typelist<Ts...>>
{
    using type = typelist<T, Ts...>;
};

// The levels from a rule: itself, then the operand of each level for as long
// as that is a level too. What is left is the operand they all take.
template<bool Level, class G, class Tag, bool Skip, class Path>
struct capture_chain_from;
template<class G, class Tag, bool Skip, class Path>
struct capture_chain_from<false, G, Tag, Skip, Path>
{
    using Levels = typelist<>;
    using Base = Tag;
};
template<class G, class Tag, bool Skip, class Path>
struct capture_chain_from<true, G, Tag, Skip, Path>
{
    using Level = capture_chain_level<G, Tag, Skip>;
    using Below =
        capture_chain_from<capture_chain_is_level_v<G, typename Level::Operand, Skip, append_t<Path, Tag>>,
                           G,
                           typename Level::Operand,
                           Skip,
                           append_t<Path, Tag>>;
    using Levels = typename capture_chain_cons<Tag, typename Below::Levels>::type;
    using Base = typename Below::Base;
};

template<class List, std::size_t I>
struct capture_chain_at;
template<class... Ts, std::size_t I>
struct capture_chain_at<typelist<Ts...>, I>
{
    using type = child_type_t<I, child_list<Ts...>>;
};

// One operator of a chain: its token id and its level.
struct CaptureChainOp
{
    std::int64_t id = 0;
    std::uint32_t level = 0;
};

// The table has a fixed size, so that a switch over its ids can be written
// once; the slots past the chain's operators hold ids of their own, below
// every id a token has, and name no level.
inline constexpr std::size_t capture_chain_table_size = 64;
using CaptureChainTable = std::array<CaptureChainOp, capture_chain_table_size>;

// The chain from a rule: its levels, lowest precedence first. Whether it runs
// is capture_chain_v below.
template<class G, class Tag, bool Skip>
struct capture_chain
{
    using From =
        capture_chain_from<capture_chain_is_level_v<G, Tag, Skip, typelist<>>, G, Tag, Skip, typelist<>>;
    using Levels = typename From::Levels;
    using Base = typename From::Base;
    static constexpr std::size_t count = Levels::size;
};

template<class G, class Tag, bool Skip, std::size_t I>
using capture_chain_level_tag = typename capture_chain_at<typename capture_chain<G, Tag, Skip>::Levels, I>::type;

// How many operators the levels hold.
template<class G,
         class Tag,
         bool Skip,
         std::size_t I = 0,
         bool More = (I < capture_chain<G, Tag, Skip>::count)>
struct capture_chain_op_count : std::integral_constant<std::size_t, 0>
{
};
template<class G, class Tag, bool Skip, std::size_t I>
struct capture_chain_op_count<G, Tag, Skip, I, true>
    : std::integral_constant<
          std::size_t,
          capture_chain_ops<
              typename capture_chain_level<G, capture_chain_level_tag<G, Tag, Skip, I>, Skip>::Ops>::count +
              capture_chain_op_count<G, Tag, Skip, I + 1>::value>
{
};

// One operator in the next slot; `at` counts past the table's end too, and
// nothing is written there.
constexpr void capture_chain_put(auto& table, std::size_t& at, std::int64_t id, std::size_t level)
{
    if (at < table.size()) {
        table[at] = CaptureChainOp{id, static_cast<std::uint32_t>(level)};
    }
    ++at;
}

template<class... A>
constexpr void capture_chain_add_ops(auto& table, std::size_t& at, std::size_t level, const alt<A...>& ops)
{
    ops.map_children([&](const auto&... branch) {
        (capture_chain_put(table, at, capture_choice_number(branch.inner.v), level), ...);
    });
}
template<class E>
constexpr void capture_chain_add_ops(auto& table, std::size_t& at, std::size_t level, const tok_t<E>& ops)
{
    capture_chain_put(table, at, capture_choice_number(ops.inner.v), level);
}

// The operators of the levels I on, from slot `at`: each level's body is its
// operand, then the repetition or the optional, whose first element is the
// operators.
template<std::size_t I, class G, class Tag, bool Skip>
constexpr CaptureChainTable capture_chain_table_fill(CaptureChainTable table, std::size_t& at)
{
    if constexpr (I < capture_chain<G, Tag, Skip>::count) {
        using LevelTag = capture_chain_level_tag<G, Tag, Skip, I>;
        constexpr auto body = capture_body_value<G, LevelTag, Skip>();
        const auto& ops = get<0>(get<1>(body.kids).kid.kids);
        capture_chain_add_ops(table, at, I, ops);
        return capture_chain_table_fill<I + 1, G, Tag, Skip>(table, at);
    } else {
        (void)at;
        return table;
    }
}

// No operator of two levels: the next token then would not say which level
// takes it.
template<class G, class Tag, bool Skip>
struct capture_chain_disjoint
{
    static constexpr bool value = [] {
        CaptureChainTable table{};
        std::size_t at = 0;
        table = capture_chain_table_fill<0, G, Tag, Skip>(table, at);
        const std::size_t held = at < table.size() ? at : table.size();
        for (std::size_t i = 0; i < held; ++i) {
            for (std::size_t j = 0; j < i; ++j) {
                if (table[i].id == table[j].id) {
                    return false;
                }
            }
        }
        return true;
    }();
};

// A rule that is no level is no chain, and nothing more is asked of it. One
// that is: a chain whose operand nothing under can abort (an Abort inside
// the ladder would stop it where the loop cannot), which the table holds,
// and in which no operator is of two levels.
template<bool Chain, class G, class Tag, bool Skip>
struct capture_chain_whole : std::false_type
{
};
template<class G, class Tag, bool Skip>
struct capture_chain_whole<true, G, Tag, Skip>
    : std::bool_constant<
          !capture_reaches_cut<
              G,
              bound_rule<G, typename capture_chain<G, Tag, Skip>::Base, Skip>>::value &&
          capture_chain_op_count<G, Tag, Skip>::value <= capture_chain_table_size &&
          capture_chain_disjoint<G, Tag, Skip>::value>
{
};

template<class G, class Tag, bool Skip>
inline constexpr bool capture_chain_v =
    capture_chain_whole<(capture_chain<G, Tag, Skip>::count != 0), G, Tag, Skip>::value;

template<class G, class Tag, bool Skip>
consteval CaptureChainTable capture_chain_table()
{
    CaptureChainTable table{};
    std::size_t at = 0;
    table = capture_chain_table_fill<0, G, Tag, Skip>(table, at);
    const std::uint32_t none = static_cast<std::uint32_t>(capture_chain<G, Tag, Skip>::count);
    const std::int64_t below = (std::numeric_limits<std::int64_t>::min)();
    for (std::size_t slot = at; slot < table.size(); ++slot) {
        table[slot] = CaptureChainOp{below + static_cast<std::int64_t>(slot), none};
    }
    return table;
}

// The level of the operator with this token id: the chain's count when it
// is none.
template<class G, class Tag, bool Skip>
std::uint32_t capture_chain_level_of(std::int64_t id)
{
    static constexpr auto table = capture_chain_table<G, Tag, Skip>();
    switch (id) {
#define PEGLIB_DETAIL_CHAIN_CASE(I)                                                                   \
    case table[I].id:                                                                                 \
        return table[I].level;
        PEGLIB_DETAIL_CHAIN_CASE(0)
        PEGLIB_DETAIL_CHAIN_CASE(1)
        PEGLIB_DETAIL_CHAIN_CASE(2)
        PEGLIB_DETAIL_CHAIN_CASE(3)
        PEGLIB_DETAIL_CHAIN_CASE(4)
        PEGLIB_DETAIL_CHAIN_CASE(5)
        PEGLIB_DETAIL_CHAIN_CASE(6)
        PEGLIB_DETAIL_CHAIN_CASE(7)
        PEGLIB_DETAIL_CHAIN_CASE(8)
        PEGLIB_DETAIL_CHAIN_CASE(9)
        PEGLIB_DETAIL_CHAIN_CASE(10)
        PEGLIB_DETAIL_CHAIN_CASE(11)
        PEGLIB_DETAIL_CHAIN_CASE(12)
        PEGLIB_DETAIL_CHAIN_CASE(13)
        PEGLIB_DETAIL_CHAIN_CASE(14)
        PEGLIB_DETAIL_CHAIN_CASE(15)
        PEGLIB_DETAIL_CHAIN_CASE(16)
        PEGLIB_DETAIL_CHAIN_CASE(17)
        PEGLIB_DETAIL_CHAIN_CASE(18)
        PEGLIB_DETAIL_CHAIN_CASE(19)
        PEGLIB_DETAIL_CHAIN_CASE(20)
        PEGLIB_DETAIL_CHAIN_CASE(21)
        PEGLIB_DETAIL_CHAIN_CASE(22)
        PEGLIB_DETAIL_CHAIN_CASE(23)
        PEGLIB_DETAIL_CHAIN_CASE(24)
        PEGLIB_DETAIL_CHAIN_CASE(25)
        PEGLIB_DETAIL_CHAIN_CASE(26)
        PEGLIB_DETAIL_CHAIN_CASE(27)
        PEGLIB_DETAIL_CHAIN_CASE(28)
        PEGLIB_DETAIL_CHAIN_CASE(29)
        PEGLIB_DETAIL_CHAIN_CASE(30)
        PEGLIB_DETAIL_CHAIN_CASE(31)
        PEGLIB_DETAIL_CHAIN_CASE(32)
        PEGLIB_DETAIL_CHAIN_CASE(33)
        PEGLIB_DETAIL_CHAIN_CASE(34)
        PEGLIB_DETAIL_CHAIN_CASE(35)
        PEGLIB_DETAIL_CHAIN_CASE(36)
        PEGLIB_DETAIL_CHAIN_CASE(37)
        PEGLIB_DETAIL_CHAIN_CASE(38)
        PEGLIB_DETAIL_CHAIN_CASE(39)
        PEGLIB_DETAIL_CHAIN_CASE(40)
        PEGLIB_DETAIL_CHAIN_CASE(41)
        PEGLIB_DETAIL_CHAIN_CASE(42)
        PEGLIB_DETAIL_CHAIN_CASE(43)
        PEGLIB_DETAIL_CHAIN_CASE(44)
        PEGLIB_DETAIL_CHAIN_CASE(45)
        PEGLIB_DETAIL_CHAIN_CASE(46)
        PEGLIB_DETAIL_CHAIN_CASE(47)
        PEGLIB_DETAIL_CHAIN_CASE(48)
        PEGLIB_DETAIL_CHAIN_CASE(49)
        PEGLIB_DETAIL_CHAIN_CASE(50)
        PEGLIB_DETAIL_CHAIN_CASE(51)
        PEGLIB_DETAIL_CHAIN_CASE(52)
        PEGLIB_DETAIL_CHAIN_CASE(53)
        PEGLIB_DETAIL_CHAIN_CASE(54)
        PEGLIB_DETAIL_CHAIN_CASE(55)
        PEGLIB_DETAIL_CHAIN_CASE(56)
        PEGLIB_DETAIL_CHAIN_CASE(57)
        PEGLIB_DETAIL_CHAIN_CASE(58)
        PEGLIB_DETAIL_CHAIN_CASE(59)
        PEGLIB_DETAIL_CHAIN_CASE(60)
        PEGLIB_DETAIL_CHAIN_CASE(61)
        PEGLIB_DETAIL_CHAIN_CASE(62)
        PEGLIB_DETAIL_CHAIN_CASE(63)
#undef PEGLIB_DETAIL_CHAIN_CASE
    default:
        return static_cast<std::uint32_t>(capture_chain<G, Tag, Skip>::count);
    }
}

// The level of the operator the current token is; the chain's count when the
// input ended or the token starts no operator.
template<class G, class Tag, bool Skip, class Ctx>
std::uint32_t capture_chain_token_level(const Ctx& input)
{
    if (input.ended()) {
        return static_cast<std::uint32_t>(capture_chain<G, Tag, Skip>::count);
    }
    return capture_chain_level_of<G, Tag, Skip>(capture_choice_number(input.current().id));
}

// One operand of level I: the level above it, or, past the last level, the
// operand every level takes, evaluated as the rule it is.
template<class G, class Tag, bool Skip, class Ctx, bool Sparse, std::size_t I, class Cut>
CaptureResult capture_chain_operand(CaptureContext<Ctx, Sparse, Cut>& ctx);

// Level I of the chain at the input's position: what the level's rule does
// without its frame and its event. The operand; then, for as long as the next
// token is an operator of this level, the operator's event and the operand
// after it (the level above for a level that binds to the left, this level
// for one that binds to the right).
//
// The records are the rule's. An operand that fails makes the level record
// its own failure, as a rule whose first child failed does. A repetition
// that ends because the next token starts none of its operators records what
// that probe records; one that ends because the operand after an operator
// failed records nothing and leaves the operator unconsumed.
template<class G, class Tag, bool Skip, class Ctx, bool Sparse, std::size_t I, class Cut>
CaptureResult capture_chain_run(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    using LevelTag = capture_chain_level_tag<G, Tag, Skip, I>;
    using Level = capture_chain_level<G, LevelTag, Skip>;
    using Ops = typename Level::Ops;
    constexpr auto body = capture_body_value<G, LevelTag, Skip>();
    const auto& ops = get<0>(get<1>(body.kids).kid.kids);
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    const auto initial_log = ctx.log.mark();
    auto first = capture_chain_operand<G, Tag, Skip, Ctx, Sparse, I + 1>(ctx);
    if (!first.success) {
        input.reset(start);
        ctx.log.rewind(initial_log);
        record_capture_failure<G, LevelTag, Skip>(ctx, start);
        return {false, no_capture, first.aborted};
    }
    while (capture_chain_token_level<G, Tag, Skip>(input) == I) {
        const auto log_mark = ctx.log.mark();
        const std::size_t before = input.mark();
        input.next();
        capture_value_leaf(ctx, before, input.mark());
        auto rhs = capture_chain_operand<G, Tag, Skip, Ctx, Sparse, Level::left ? I + 1 : I>(ctx);
        if (!rhs.success) {
            if (rhs.aborted) {
                input.reset(start);
                ctx.log.rewind(initial_log);
                record_capture_failure<G, LevelTag, Skip>(ctx, start);
                return {false, no_capture, true};
            }
            ctx.log.rewind(log_mark);
            input.reset(before);
            return {true, no_capture};
        }
        if constexpr (Level::right) {
            // The optional is satisfied: nothing is probed after it.
            return {true, no_capture};
        }
    }
    capture_first<Ops, typelist<>>::fail(input, ops);
    return {true, no_capture};
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, std::size_t I, class Cut>
CaptureResult capture_chain_operand(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    if constexpr (I == capture_chain<G, Tag, Skip>::count) {
        return capture_rule<G, typename capture_chain<G, Tag, Skip>::Base, Skip>(ctx);
    } else {
        return capture_chain_run<G, Tag, Skip, Ctx, Sparse, I>(ctx);
    }
}

// The fold of the chain. `cursor` is at the operand's first event when it has
// one, and `start` is its input position even when it has none. The chain's
// events end at index `end`, and `stop` is where the whole chain ends, which
// is where its last operand ends.
// The value of level I: what the level's rule returns. It is said here, not
// deduced: a level that binds to the right folds its own level again.
template<class G, class Tag, std::size_t I, class Ctx>
rule_result<typename G::node_type, capture_chain_level_tag<G, Tag, true, I>>
fold_chain_level(Ctx& ctx,
                 auto& cursor,
                 std::size_t start,
                 std::uint32_t end,
                 std::size_t stop);

template<class G, class Tag, std::size_t I, class Ctx>
auto fold_chain_operand(Ctx& ctx, auto& cursor, std::size_t start, std::uint32_t end, std::size_t stop)
{
    if constexpr (I == capture_chain<G, Tag, true>::count) {
        (void)start;
        return fold_rule_events<G, typename capture_chain<G, Tag, true>::Base, Ctx>(ctx, cursor);
    } else {
        return fold_chain_level<G, Tag, I, Ctx>(ctx, cursor, start, end, stop);
    }
}

// The level of the operator that follows what was just folded: none when the
// chain's events are over. The operator is one leaf, whose start is the
// token's index.
template<class G, class Tag, class Ctx>
std::uint32_t fold_chain_next(Ctx& ctx, const auto& cursor, std::uint32_t end)
{
    if (cursor.index() == end) {
        return static_cast<std::uint32_t>(capture_chain<G, Tag, true>::count);
    }
    return capture_chain_level_of<G, Tag, true>(
        capture_choice_number(ctx.at((*cursor).source_start).id));
}

// Level I from its events, as the ladder's fold goes through the level's
// rule: the first operand's value, each (operator, operand) of this level in
// turn, then the action, with the span from the first operand's start to
// where the level ends. The levels above leave no events: their actions are
// the calls made while an operand is folded.
template<class G, class Tag, std::size_t I, class Ctx>
rule_result<typename G::node_type, capture_chain_level_tag<G, Tag, true, I>>
fold_chain_level(Ctx& ctx, auto& cursor, std::size_t start, std::uint32_t end, std::size_t stop)
{
    using LevelTag = capture_chain_level_tag<G, Tag, true, I>;
    using Level = capture_chain_level<G, LevelTag, true>;
    using Body = bind_t<G, decltype(LevelTag::template body<G>()), true>;
    using BodyResult = expr_result_t<Ctx, Body>;
    using Rest = std::tuple_element_t<1, BodyResult>;
    using Branch = typename capture_chain_branch<typename Level::Ops>::type;
    auto first = fold_chain_operand<G, Tag, I + 1, Ctx>(ctx, cursor, start, end, stop);
    Rest rest{};
    while (fold_chain_next<G, Tag>(ctx, cursor, end) == I) {
        const std::size_t rhs_start = (*cursor).source_end;
        auto op = fold_event<Branch>(ctx, cursor);
        auto rhs = fold_chain_operand<G, Tag, Level::left ? I + 1 : I, Ctx>(
            ctx, cursor, rhs_start, end, stop);
        if constexpr (Level::left) {
            rest.emplace_back(std::move(op), std::move(rhs));
        } else {
            rest.emplace(std::move(op), std::move(rhs));
            break;
        }
    }
    const std::size_t finish = cursor.index() == end ? stop : (*cursor).source_start;
    using Result = rule_result<typename G::node_type, LevelTag>;
    if constexpr (!action_fits<G, LevelTag, Ctx>()) {
        return action_mismatch<Result>();
    } else {
        constexpr auto act = LevelTag::template action<G>();
        return invoke_action<Result>(act, ctx, Span{start, finish},
                                     std::move(first), std::move(rest));
    }
}

// A rule whose body ran as a chain: its event stands for the whole chain,
// and the levels are read back as the chain wrote them.
template<class G, class Tag, class Ctx>
struct rule_event_plan<G, Tag, Ctx, std::enable_if_t<capture_chain_v<G, Tag, true>>>
{
    static constexpr bool value = true;

    template<class Cursor>
    static auto fold(Ctx& ctx, Cursor& cursor, Span span, std::uint32_t end)
    {
        return fold_chain_level<G, Tag, 0, Ctx>(ctx, cursor, span.start, end, span.end);
    }
};

// A rule whose body is an alternation of literals, each lit("...") or one
// character, and a constant expression: a trie over their spellings, built at
// compile time. An ordered choice of literals is decided by the first
// characters alone: a literal matches when it is a prefix of the input, so the
// winner is the one lowest in the grammar's order among those that are, and
// the walk follows the input only as far as the trie goes. It does not take
// the longest match unless the grammar's order says so.
//
// What is recorded is the ordered path's: nothing for the winner; on failure
// every literal in order; on success each literal before the winner that is
// not a prefix of the input, while the position keeps expectations (under the
// single policy that is the first of them). A literal that fails records at
// the alternation's start whatever it matched before, so the positions agree.
// So the pass goes over the literals before the winner only, and stops at the
// first record the position does not keep; the literals are read from the
// rule's body by index, none is passed along.
//
// The walk reads a table with a row of 256 entries a node: the node an element
// leads to. The plan is for an input of 8-bit elements, like the FIRST table.
template<class E>
struct capture_trie_literal : std::false_type
{
};
template<std::size_t N>
struct capture_trie_literal<lit_t<N>> : std::bool_constant<(N > 1)>
{
};
template<class V>
struct capture_trie_literal<ch<V>> : std::bool_constant<sizeof(V) == 1>
{
};

template<class E>
struct capture_trie_body : std::false_type
{
};
template<class... A>
struct capture_trie_body<alt<A...>>
    : std::bool_constant<(sizeof...(A) >= 2) && (capture_trie_literal<A>::value && ...)>
{
};

template<class G,
         class Tag,
         bool Skip,
         class Body = bind_t<G, decltype(Tag::template body<G>()), Skip>>
inline constexpr bool capture_trie_rule_v =
    capture_constexpr_body_v<G, Tag, Skip> && capture_trie_body<Body>::value;

// A literal's length in elements, and its element at `depth`.
template<class E>
struct capture_trie_length : std::integral_constant<std::size_t, 0>
{
};
template<std::size_t N>
struct capture_trie_length<lit_t<N>> : std::integral_constant<std::size_t, N - 1>
{
};
template<class V>
struct capture_trie_length<ch<V>> : std::integral_constant<std::size_t, 1>
{
};

template<std::size_t N>
constexpr char capture_trie_element(const lit_t<N>& literal, std::size_t depth)
{
    return literal.text[depth];
}
template<class V>
constexpr char capture_trie_element(const ch<V>& literal, std::size_t)
{
    return static_cast<char>(literal.v);
}

template<class... A>
struct CaptureLiteralTrie
{
    static constexpr std::size_t count = sizeof...(A);
    // Every literal adds at most one node per element: the root, and one
    // more wherever it leaves the paths already in.
    static constexpr std::size_t node_capacity = 1 + (capture_trie_length<A>::value + ... + 0);
    static constexpr std::size_t longest = [] {
        std::size_t value = 0;
        ((value = std::max(value, capture_trie_length<A>::value)), ...);
        return value;
    }();

    // A node's number fits a byte while there can be fewer than 255 of them;
    // the value that is left over says an element leads nowhere.
    static constexpr bool small = node_capacity < 255;
    using Index = std::conditional_t<small, std::uint8_t, std::uint16_t>;
    static constexpr Index none = static_cast<Index>(small ? 0xFF : 0xFFFF);
    static_assert(node_capacity < 0xFFFF, "peglib: a literal trie of more than 65534 nodes");

    // One row of 256 entries a node: the node each element leads to. The rows
    // of the nodes nothing leaves are never read.
    std::array<Index, node_capacity * 256> next{};
    // The literal lowest in the grammar's order that ends at each node
    // (no_capture when none does).
    std::array<std::uint32_t, node_capacity> terminal{};
    std::array<std::uint32_t, count> end_node{};
    std::array<std::uint32_t, count> length{};
    std::uint32_t node_count{1};
};

template<class... A>
constexpr CaptureLiteralTrie<A...> capture_trie_value(const alt<A...>& e)
{
    using Trie = CaptureLiteralTrie<A...>;
    Trie trie;
    trie.next.fill(Trie::none);
    trie.terminal.fill(no_capture);
    const auto add = [&]<std::size_t I>(std::integral_constant<std::size_t, I>) {
        using Literal = child_type_t<I, child_list<A...>>;
        const auto& literal = get<I>(e.kids);
        constexpr std::size_t length = capture_trie_length<Literal>::value;
        std::size_t node = 0;
        for (std::size_t depth = 0; depth < length; ++depth) {
            const std::size_t entry = node * 256 + static_cast<unsigned char>(capture_trie_element(literal, depth));
            if (trie.next[entry] == Trie::none) {
                trie.next[entry] = static_cast<typename Trie::Index>(trie.node_count++);
            }
            node = trie.next[entry];
        }
        if (trie.terminal[node] == no_capture || I < trie.terminal[node]) {
            trie.terminal[node] = static_cast<std::uint32_t>(I);
        }
        trie.end_node[I] = static_cast<std::uint32_t>(node);
        trie.length[I] = static_cast<std::uint32_t>(length);
    };
    [&]<std::size_t... I>(std::index_sequence<I...>) {
        (add(std::integral_constant<std::size_t, I>{}), ...);
    }(std::index_sequence_for<A...>{});
    return trie;
}

// What the ordered path records for a literal it tried and left behind. False
// when the position no longer keeps expectations: nothing after it is kept
// either.
template<class Literal, class Ctx>
bool capture_trie_record(Ctx& input, const Literal& literal, std::size_t start)
{
    if (!input.keeps_failure_at(start)) {
        return false;
    }
    capture_first<Literal, typelist<>>::fail(input, literal);
    return true;
}

// The same for the literal at index I of the rule's body.
template<std::size_t I, class Body, class Ctx>
bool capture_trie_record_indexed(Ctx& input, const Body& body, std::size_t start)
{
    return capture_trie_record(input, get<I>(body.kids), start);
}

// One literal of the record pass, and whether the pass goes on. A literal at
// or past the limit ends it, and so does one the position kept no record of.
template<std::size_t I, class Trie, class Body, class Ctx>
bool capture_trie_record_step(bool keep,
                              std::size_t limit,
                              const Trie& trie,
                              std::size_t depth,
                              const std::uint32_t* path,
                              Ctx& input,
                              const Body& body,
                              std::size_t start)
{
    if (!keep || I >= limit) {
        return false;
    }
    const std::uint32_t length = trie.length[I];
    if (depth < length || path[length] != trie.end_node[I]) {
        return capture_trie_record_indexed<I>(input, body, start);
    }
    return true;
}

// The literals are laid out one after another, each with its own record
// call: a loop that finds the call by the literal's number is a chain of
// compares for every record, and under the full policy every failed
// literal before the winner makes one.
template<std::size_t... I, class Trie, class Body, class Ctx>
void capture_trie_record_pass(std::index_sequence<I...>,
                              const Trie& trie,
                              const Body& body,
                              Ctx& input,
                              std::size_t start,
                              std::size_t depth,
                              const std::uint32_t* path,
                              std::size_t limit)
{
    bool keep = true;
    ((keep = capture_trie_record_step<I>(keep, limit, trie, depth, path, input, body, start)), ...);
}

template<class CtxT, class... A>
CaptureResult capture_trie_run(CtxT& ctx,
                               const CaptureLiteralTrie<A...>& trie,
                               const alt<A...>& body)
{
    using Trie = CaptureLiteralTrie<A...>;
    using TrieInput = std::remove_reference_t<decltype(*ctx.input)>;
    static_assert(sizeof(typename TrieInput::value_type) == 1,
                  "peglib: internal: a literal trie over 8-bit elements");
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    const std::size_t size = input.input_size();
    // The node the walk is at after each depth: a literal matched when the
    // node where it ends is the one on the path.
    std::uint32_t path[Trie::longest + 1];
    path[0] = 0;
    std::uint32_t node = 0;
    std::size_t depth = 0;
    std::uint32_t winner = no_capture;
    std::size_t winner_length = 0;
    while (depth < Trie::longest && start + depth < size) {
        const auto next = trie.next[node * 256 + static_cast<unsigned char>(input.at(start + depth))];
        if (next == Trie::none) {
            break;
        }
        node = next;
        path[++depth] = node;
        const std::uint32_t terminal = trie.terminal[node];
        if (terminal != no_capture && (winner == no_capture || terminal < winner)) {
            winner = terminal;
            winner_length = depth;
        }
    }
    // Only the literals before the winner can have failed, in the grammar's
    // order; the first record the position does not keep ends the pass.
    capture_trie_record_pass(std::index_sequence_for<A...>{},
                             trie,
                             body,
                             input,
                             start,
                             depth,
                             path,
                             winner == no_capture ? Trie::count : winner);
    if (winner == no_capture) {
        return {};
    }
    input.reset(start + winner_length);
    return {true, no_capture};
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_trie_rule(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    static constexpr auto trie = capture_trie_value(capture_body_value<G, Tag, Skip>());
    const auto& body = capture_body<G, Tag, Skip>();
    return capture_trie_run(ctx, trie, body);
}

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_planned_rule_body(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    if constexpr (Sparse && capture_chain_v<G, Tag, Skip>) {
        // The rule's frame and event are the chain's; the levels in between
        // are run inside the body (capture_chain_run).
        return capture_chain_run<G, Tag, Skip, Ctx, Sparse, 0>(ctx);
    } else if constexpr (sizeof(typename Ctx::value_type) == 1 && capture_trie_rule_v<G, Tag, Skip>) {
        return capture_trie_rule<G, Tag, Skip>(ctx);
    } else if constexpr (Sparse && !Cut::track_cut && !Ctx::diagnostics_enabled &&
                         sizeof(typename Ctx::value_type) == 1 &&
                         capture_constexpr_body_v<G, Tag, Skip> &&
                         RegularScanPlan<Body, Ctx>::value) {
        return capture_regular_scan_rule<G, Tag, Skip>(ctx);
    } else if constexpr (capture_choice_supported<Body, Ctx>()) {
        return capture_rule_plan<G, Tag, Skip, Ctx, Body>().run(ctx);
    } else {
        const auto& body = capture_body<G, Tag, Skip>();
        return capture_expr(ctx, body);
    }
}


// A leaf that consumes at most one element on its own: a repetition of it
// has no iteration structure to keep.
template<class E>
inline constexpr bool capture_scalar_leaf_v = false;
template<class F>
inline constexpr bool capture_scalar_leaf_v<pred_t<F>> = true;
template<class V>
inline constexpr bool capture_scalar_leaf_v<ch<V>> = true;
template<class V>
inline constexpr bool capture_scalar_leaf_v<rng_t<V>> = true;
template<std::size_t N>
inline constexpr bool capture_scalar_leaf_v<set_t<N>> = true;
template<class T, class V>
inline constexpr bool capture_scalar_leaf_v<tok_is<T, V>> = true;
template<>
inline constexpr bool capture_scalar_leaf_v<any_t> = true;

// FIRST may be a classified superset, which is enough to reject a branch but
// not to consume an element. A predicate's consuming test is the functor
// itself; the other scalar leaves have exact FIRST tests.
template<class Ctx, class E>
constexpr bool capture_leaf_matches_exact(Ctx& input, const E& e)
{
    return capture_first<E, typelist<>>::matches(input, e);
}
template<class Ctx, class F>
constexpr bool capture_leaf_matches_exact(Ctx& input, const pred_t<F>& e)
{
    return !input.ended() && e.f(input.current());
}

template<class E>
inline constexpr bool capture_regular_scalar_v = false;
template<class F>
inline constexpr bool capture_regular_scalar_v<pred_t<F>> = true;
template<class V>
inline constexpr bool capture_regular_scalar_v<ch<V>> = true;
template<class V>
inline constexpr bool capture_regular_scalar_v<rng_t<V>> = true;
template<std::size_t N>
inline constexpr bool capture_regular_scalar_v<set_t<N>> = true;

template<class F, class Ctx>
struct RegularScanPlan<pred_t<F>, Ctx> : std::bool_constant<capture_first_pred_v<F>>
{};
template<class V, class Ctx>
struct RegularScanPlan<ch<V>, Ctx> : std::true_type
{};
template<class V, class Ctx>
struct RegularScanPlan<rng_t<V>, Ctx> : std::true_type
{};
template<std::size_t N, class Ctx>
struct RegularScanPlan<set_t<N>, Ctx> : std::true_type
{};
template<std::size_t N, class Ctx>
struct RegularScanPlan<lit_t<N>, Ctx> : std::true_type
{};
template<bool Skip, class... A, class Ctx>
struct RegularScanPlan<seq<Skip, A...>, Ctx> : std::conjunction<RegularScanPlan<A, Ctx>...>
{};
template<class... A, class Ctx>
struct RegularScanPlan<alt<A...>, Ctx> : std::conjunction<RegularScanPlan<A, Ctx>...>
{};
template<bool Skip, class A, class Ctx>
struct RegularScanPlan<star<Skip, A>, Ctx> : RegularScanPlan<A, Ctx>
{};
template<bool Skip, class A, class Ctx>
struct RegularScanPlan<plus<Skip, A>, Ctx> : RegularScanPlan<A, Ctx>
{};
template<bool Skip, class A, class Ctx>
struct RegularScanPlan<times<Skip, A>, Ctx> : RegularScanPlan<A, Ctx>
{};
template<bool Skip, class A, class Ctx>
struct RegularScanPlan<opt<Skip, A>, Ctx> : RegularScanPlan<A, Ctx>
{};

template<class E>
struct RegularScanner
{
    static_assert(capture_regular_scalar_v<E>, "peglib: internal: a regular scalar leaf");

    template<class Element>
    static bool run(const E& e, const Element* data, std::size_t size, std::size_t& position)
    {
        if (position == size) {
            return false;
        }
        const CaptureElementProbe<const Element> probe{data + position};
        if (!capture_leaf_matches_exact(probe, e)) {
            return false;
        }
        ++position;
        return true;
    }
};

template<std::size_t N>
struct RegularScanner<lit_t<N>>
{
    template<class Element>
    static bool run(const lit_t<N>& e, const Element* data, std::size_t size, std::size_t& position)
    {
        const std::size_t start = position;
        for (char c : e.text) {
            if (position == size || !elem_eq(data[position], c)) {
                position = start;
                return false;
            }
            ++position;
        }
        return true;
    }
};

template<bool Skip, class... A>
struct RegularScanner<seq<Skip, A...>>
{
    template<class Element>
    static bool run(const seq<Skip, A...>& e, const Element* data, std::size_t size,
                    std::size_t& position)
    {
        const std::size_t start = position;
        const bool matched = e.map_children([&](const auto&... child) {
            return (RegularScanner<std::remove_cvref_t<decltype(child)>>::run(
                        child, data, size, position) && ...);
        });
        if (!matched) {
            position = start;
        }
        return matched;
    }
};

template<class... A>
struct RegularScanner<alt<A...>>
{
    template<std::size_t I = 0, class Element>
    static bool branch(const alt<A...>& e, const Element* data, std::size_t size,
                       std::size_t& position, std::size_t start)
    {
        if constexpr (I == sizeof...(A)) {
            return false;
        } else {
            position = start;
            using Branch = child_type_t<I, child_list<A...>>;
            if (RegularScanner<Branch>::run(get<I>(e.kids), data, size, position)) {
                return true;
            }
            return branch<I + 1>(e, data, size, position, start);
        }
    }

    template<class Element>
    static bool run(const alt<A...>& e, const Element* data, std::size_t size,
                    std::size_t& position)
    {
        const std::size_t start = position;
        const bool matched = branch(e, data, size, position, start);
        if (!matched) {
            position = start;
        }
        return matched;
    }
};

template<class A, class Element>
bool capture_regular_repeat(const A& e, const Element* data, std::size_t size,
                            std::size_t& position, std::size_t min_rep, std::int64_t max_rep)
{
    const std::size_t initial = position;
    std::size_t last_success = initial;
    std::size_t count = 0;
    bool failed = false;
    while (max_rep < 0 || count < static_cast<std::size_t>(max_rep)) {
        const std::size_t before = position;
        if (!RegularScanner<A>::run(e, data, size, position)) {
            failed = true;
            break;
        }
        ++count;
        last_success = position;
        if (position == before) {
            break;
        }
    }
    if (count < min_rep) {
        position = initial;
        return false;
    }
    if (failed) {
        position = last_success;
    }
    return true;
}

template<bool Skip, class A>
struct RegularScanner<star<Skip, A>>
{
    template<class Element>
    static bool run(const star<Skip, A>& e, const Element* data, std::size_t size,
                    std::size_t& position)
    {
        return capture_regular_repeat(e.kid, data, size, position, 0, -1);
    }
};

template<bool Skip, class A>
struct RegularScanner<plus<Skip, A>>
{
    template<class Element>
    static bool run(const plus<Skip, A>& e, const Element* data, std::size_t size,
                    std::size_t& position)
    {
        return capture_regular_repeat(e.kid, data, size, position, 1, -1);
    }
};

template<bool Skip, class A>
struct RegularScanner<times<Skip, A>>
{
    template<class Element>
    static bool run(const times<Skip, A>& e, const Element* data, std::size_t size,
                    std::size_t& position)
    {
        return capture_regular_repeat(e.kid, data, size, position, e.n,
                                      static_cast<std::int64_t>(e.n));
    }
};

template<bool Skip, class A>
struct RegularScanner<opt<Skip, A>>
{
    template<class Element>
    static bool run(const opt<Skip, A>& e, const Element* data, std::size_t size,
                    std::size_t& position)
    {
        return capture_regular_repeat(e.kid, data, size, position, 0, 1);
    }
};

template<class G, class Tag, bool Skip, class Ctx, bool Sparse, class Cut>
CaptureResult capture_regular_scan_rule(CaptureContext<Ctx, Sparse, Cut>& ctx)
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    static_assert(Sparse && !Cut::track_cut && !Ctx::diagnostics_enabled &&
                  RegularScanPlan<Body, Ctx>::value);
    const auto& body = capture_body<G, Tag, Skip>();
    auto& input = *ctx.input;
    const auto* data = input.contiguous_data();
    if (data == nullptr || input.has_skipper()) {
        return capture_expr(ctx, body);
    }
    const std::size_t start = input.mark();
    std::size_t position = start;
    if (!RegularScanner<Body>::run(body, data, input.input_size(), position)) {
        input.reset(start);
        return {};
    }
    input.reset(position);
    return {true, no_capture};
}

// Whether evaluating an expression can end in Abort: it holds a cut, a commit
// or an attempt region, or something this does not look into (a rule
// reference, a predicate).
template<class E, class Seen = typelist<>>
struct capture_may_abort : std::false_type
{
};
template<class A, class Seen>
struct capture_may_abort<commit<A>, Seen> : std::true_type
{
};
template<class A, class Seen>
struct capture_may_abort<attempt<A>, Seen> : std::true_type
{
};
template<class Seen>
struct capture_may_abort<cut_t, Seen> : std::true_type
{
};
template<class G, class Tag, bool Skip, class... Seen>
struct capture_may_abort<bound_rule<G, Tag, Skip>, typelist<Seen...>> : std::true_type
{
};
template<class A, class Seen>
struct capture_may_abort<not_<A>, Seen> : std::true_type
{
};
template<class A, class Seen>
struct capture_may_abort<and_<A>, Seen> : std::true_type
{
};
template<bool Skip, class... A, class Seen>
struct capture_may_abort<seq<Skip, A...>, Seen>
    : std::bool_constant<(capture_may_abort<A, Seen>::value || ...)>
{
};
template<class... A, class Seen>
struct capture_may_abort<alt<A...>, Seen>
    : std::bool_constant<(capture_may_abort<A, Seen>::value || ...)>
{
};
template<bool Skip, class A, class Seen>
struct capture_may_abort<star<Skip, A>, Seen> : capture_may_abort<A, Seen>
{
};
template<bool Skip, class A, class Seen>
struct capture_may_abort<plus<Skip, A>, Seen> : capture_may_abort<A, Seen>
{
};
template<bool Skip, class A, class Seen>
struct capture_may_abort<times<Skip, A>, Seen> : capture_may_abort<A, Seen>
{
};
template<bool Skip, class A, class Seen>
struct capture_may_abort<opt<Skip, A>, Seen> : capture_may_abort<A, Seen>
{
};
template<class A, class Seen>
struct capture_may_abort<lexeme<A>, Seen> : capture_may_abort<A, Seen>
{
};

// An alternation `A... | S` whose last branch S is one single-element leaf,
// and whose other branches are each decided by their first element, a
// character like S's: at an element that S matches and none of them can start
// with, the iteration is S alone.
//
// A run of such elements is scanned as one. What the scan leaves out is what
// each of those iterations recorded, the first elements of the branches before
// S; it is never reported. Nothing can stop the repetition before it exits
// (nothing in the alternation can abort), and it exits at the first element
// that is not one of these, where the ordered path records those same first
// elements again, and S's failure, at a position after every scanned one. The
// records of the scanned positions were kept by the rule's own summary alone,
// which S, a leaf, never leaves, and a later position replaces them under both
// policies.
// What the scan needs of one branch of the alternation. Before the last:
// decided by its first element, a character. The last: one single-element
// leaf whose FIRST is a character's.
template<class E, bool Last>
struct capture_tail_branch : std::false_type
{
};
template<class E>
struct capture_tail_branch<E, false>
    : std::bool_constant<StaticInfo<E>::dispatchable &&
                         StaticInfo<E>::key_kind == CaptureKeyKind::character>
{
};
template<class E>
struct capture_tail_branch<E, true>
    : std::bool_constant<capture_scalar_leaf_v<E> && capture_first<E>::known &&
                         !capture_first<E>::nullable &&
                         capture_first<E>::key_kind == CaptureKeyKind::character>
{
};

// Whether every branch of the list is as above, the last one as the last.
template<class List>
struct capture_tail_branches : std::true_type
{
};
template<class E, class... Rest>
struct capture_tail_branches<typelist<E, Rest...>>
    : std::bool_constant<capture_tail_branch<E, sizeof...(Rest) == 0>::value &&
                         capture_tail_branches<typelist<Rest...>>::value>
{
};

template<class E>
struct capture_scalar_tail : std::false_type
{
};
template<class... A>
struct capture_scalar_tail<alt<A...>>
    : std::bool_constant<(sizeof...(A) >= 2) && capture_tail_branches<typelist<A...>>::value &&
                         !capture_may_abort<alt<A...>>::value>
{
    // Whether a branch before the last can start with the probe's element.
    template<class Ctx>
    static constexpr bool head(const alt<A...>& e, Ctx& probe)
    {
        return [&]<std::size_t... I>(std::index_sequence<I...>) {
            return (capture_first<child_type_t<I, child_list<A...>>, typelist<>>::matches(
                        probe, get<I>(e.kids)) || ...);
        }(std::make_index_sequence<sizeof...(A) - 1>{});
    }

    // What the ordered path asks of the last branch once it gets there: its
    // exact consuming test, not a predicate's possibly wider FIRST class.
    template<class Ctx>
    static constexpr bool tail(const alt<A...>& e, Ctx& probe)
    {
        constexpr std::size_t last = sizeof...(A) - 1;
        return capture_leaf_matches_exact(probe, get<last>(e.kids));
    }
};

// How many elements at the current position only the last branch matches:
// the position moves past them. Zero for a paged input or with a skipper,
// whose joint would have to run between the iterations.
template<class... A, class Ctx>
std::size_t capture_tail_scan(Ctx& input, const alt<A...>& e)
{
    const auto* data = input.contiguous_data();
    if (data == nullptr || input.has_skipper()) {
        return 0;
    }
    using Scan = capture_scalar_tail<alt<A...>>;
    using Element = typename Ctx::value_type;
    const std::size_t start = input.mark();
    const Element* position = data + start;
    const Element* const end = data + input.input_size();
    while (position < end) {
        const CaptureElementProbe<const Element> probe{position};
        if (Scan::head(e, probe) || !Scan::tail(e, probe)) {
            break;
        }
        ++position;
    }
    input.reset(static_cast<std::size_t>(position - data));
    return static_cast<std::size_t>(position - data) - start;
}

// The loop behind * + n* ?. `NodeOut` says whether the repetition has a
// result: then its record, or its event, is written before the first
// iteration. A linked log takes each child that produced a record under
// it; a sparse log sets the count on the event once the loop is over, as
// the iterations' events already follow it in order. `Skip` says whether
// the skipper runs between the iterations (the repetition's skip mode).
//
// Failure protocol: an ordinary Fail ends an unbounded repetition when its
// minimum is met, and admits fewer matches for a bounded one. Abort always
// propagates. An outer armed commit turns a real repetition failure into
// Abort, but does not turn normal successful termination into one.
template<bool Skip, bool NodeOut, class Ctx, bool Sparse, class Cut, class E, class Child>
CaptureResult capture_repeat(CaptureContext<Ctx, Sparse, Cut>& ctx,
                             const E& e,
                             Child&& child,
                             std::size_t min_rep,
                             std::int64_t max_rep)
{
    using Scope = typename Ctx::Scope;
    auto& input = *ctx.input;
    const bool unbounded = max_rep < 0;
    const CaptureCutProtocolScope<Ctx, Cut> cut_scope{
        input, unbounded ? Scope::rep : Scope::bounded};
    const std::size_t initial = input.mark();
    const auto initial_log = ctx.log.mark();
    std::uint32_t parent = no_capture;
    if constexpr (NodeOut) {
        if constexpr (Sparse) {
            parent = ctx.log.open(EventKind::repetition, initial);
        } else {
            parent = ctx.log.open(initial);
        }
    }
    std::size_t count = 0;
    bool failed = false;
    std::size_t last_success = initial;

    while (max_rep < 0 || count < static_cast<std::size_t>(max_rep)) {
        if constexpr (Skip) {
            if (count > 0) {
                input.run_skipper();
            }
        }
        // A run of iterations that only the last branch of the alternation
        // matches: each consumed one element and kept nothing.
        if constexpr (!NodeOut && capture_scalar_tail<E>::value) {
            if (unbounded) {
                const std::size_t run = capture_tail_scan(input, e);
                if (run != 0) {
                    count += run;
                    last_success = input.mark();
                    if constexpr (Cut::track_cut) {
                        input.iteration_matched(last_success);
                    }
                }
            }
        }
        const std::size_t before = input.mark();
        const auto before_log = ctx.log.mark();
        using First = capture_repetition_first<E>;
        if constexpr (First::known && !First::nullable) {
            if (!First::matches(input, e)) {
                First::fail(input, e);
#if defined(PEGLIB_CAPTURE_STATS)
                ctx.log.note(CaptureCounter::repetition_failure);
#endif
                failed = true;
                break;
            }
        }
        auto result = child(ctx);
        if (!result.success) {
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureCounter::repetition_failure);
#endif
            ctx.log.rewind(before_log);
            if (result.aborted) {
                input.reset(initial);
                ctx.log.rewind(initial_log);
                return {false, no_capture, true};
            }
            failed = true;
            break;
        }
        ++count;
        last_success = input.mark();
        if (unbounded) {
            if constexpr (Cut::track_cut) {
                input.iteration_matched(last_success);
            }
        }
        if constexpr (!Sparse) {
            if (result.capture != no_capture) {
                if (parent == no_capture) {
                    parent = ctx.log.open(initial);
                    ctx.log.add_flags(parent, node_diagnostic_only);
                }
                ctx.log.add_child(parent, result.capture);
                if (ctx.log.has_recovery(result.capture)) {
                    ctx.log.add_flags(parent, node_has_recovery);
                }
            }
        }
        if (input.mark() == before) {
            break;
        }
    }
    if (count < min_rep) {
        input.reset(initial);
        ctx.log.rewind(initial_log);
        return {};
    }
    if (failed) {
        input.reset(last_success);
    }
    if constexpr (Sparse) {
        if constexpr (NodeOut) {
            ctx.log.set_count(parent, count);
            ctx.log.close(parent, input.mark());
            return CaptureResult{true, static_cast<std::uint32_t>(ctx.log.size())};
        } else {
            return {true, no_capture};
        }
    } else {
        if (parent != no_capture) {
            ctx.log.finish(parent, input.mark());
        }
        return {true, parent};
    }
}

// A +/* repetition of one constant, choice-planned rule. The plan is selected
// once outside the loop; each iteration goes through the shared cut-free rule
// wrapper, so its semantic event and full/single diagnostic frame are intact.
template<class Repetition, class Ctx, bool Sparse, class Cut>
CaptureResult capture_rule_loop(CaptureContext<Ctx, Sparse, Cut>& ctx,
                                const Repetition& e,
                                std::size_t min_rep)
{
    using Loop = RuleLoopPlan<Repetition, Ctx, Sparse, Cut>;
    using G = typename Loop::Grammar;
    using Tag = typename Loop::RuleTag;
    static_assert(Loop::value);
    const auto& plan = capture_rule_plan<G, Tag, Loop::rule_skip, Ctx>();
    return capture_repeat<Loop::outer_skip, true>(
        ctx,
        e.kid,
        [&plan](auto& c) {
            auto result = capture_cut_free_rule_body<G, Tag, Loop::rule_skip>(
                c, [&plan](auto& body_ctx) { return plan.run(body_ctx); });
#if defined(PEGLIB_CAPTURE_STATS)
            c.log.note_rule(Tag::name, result.success);
#endif
            return result;
        },
        min_rep,
        -1);
}

template<class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_scalar_repeat(CaptureContext<Ctx, Sparse, Cut>& ctx, const A& e, std::size_t min_rep)
{
    auto& input = *ctx.input;
    const std::size_t initial = input.mark();
    const CaptureCutProtocolScope<Ctx, Cut> cut_scope{input, Ctx::Scope::rep};
    std::size_t count = 0;
    using First = capture_first<A>;
    if constexpr (!First::known) {
        if (ctx.prefix_probe) {
            throw CapturePrefixUnsupported{};
        }
    }
    // Over a contiguous input the elements are counted in the array and the
    // position set once: the same elements, and what is recorded afterwards
    // is recorded at the same position, the one after the last of them.
    const auto* data = input.contiguous_data();
    if (data != nullptr) {
        using Element = typename Ctx::value_type;
        const Element* position = data + initial;
        const Element* const end = data + input.input_size();
        CaptureElementProbe<const Element> probe{position};
        while (position < end) {
            probe.element = position;
            if (!capture_leaf_matches_exact(probe, e)) {
                break;
            }
            ++position;
        }
        count = static_cast<std::size_t>(position - data) - initial;
        input.reset(initial + count);
    } else {
        while (capture_leaf_matches_exact(input, e)) {
            input.next();
            ++count;
        }
    }
    First::fail(input, e);
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureCounter::repetition_failure);
#endif
    if (count < min_rep) {
        input.reset(initial);
        return {};
    }
    if (count != 0) {
        if constexpr (Cut::track_cut) {
            input.iteration_matched(input.mark());
        }
    }
    return {true, no_capture};
}

template<bool Skip, class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const star<Skip, A>& e)
{
    constexpr bool node_out = OutputPlan<star<Skip, A>, Ctx>::produces_node;
    if constexpr (RuleLoopPlan<star<Skip, A>, Ctx, Sparse, Cut>::value) {
        return capture_rule_loop(ctx, e, 0);
    } else if constexpr (capture_scalar_leaf_v<A> && !node_out) {
        return capture_scalar_repeat(ctx, e.kid, 0);
    } else {
        return capture_repeat<Skip, node_out>(
            ctx,
            e.kid,
            [&](auto& c) { return capture_expr(c, e.kid); },
            0,
            -1);
    }
}

template<bool Skip, class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const plus<Skip, A>& e)
{
    constexpr bool node_out = OutputPlan<plus<Skip, A>, Ctx>::produces_node;
    if constexpr (RuleLoopPlan<plus<Skip, A>, Ctx, Sparse, Cut>::value) {
        return capture_rule_loop(ctx, e, 1);
    } else if constexpr (capture_scalar_leaf_v<A> && !node_out) {
        return capture_scalar_repeat(ctx, e.kid, 1);
    } else {
        return capture_repeat<Skip, node_out>(
            ctx,
            e.kid,
            [&](auto& c) { return capture_expr(c, e.kid); },
            1,
            -1);
    }
}

template<bool Skip, class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const times<Skip, A>& e)
{
    return capture_repeat<Skip, OutputPlan<times<Skip, A>, Ctx>::produces_node>(
        ctx,
        e.kid,
        [&](auto& c) { return capture_expr(c, e.kid); },
        e.n,
        static_cast<std::int64_t>(e.n));
}

template<bool Skip, class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const opt<Skip, A>& e)
{
    return capture_repeat<Skip, OutputPlan<opt<Skip, A>, Ctx>::produces_node>(
        ctx,
        e.kid,
        [&](auto& c) { return capture_expr(c, e.kid); },
        0,
        1);
}

template<class E, class Ctx, bool Sparse, class Cut, class Child>
CaptureResult capture_predicate(CaptureContext<Ctx, Sparse, Cut>& ctx, Child&& child, bool negate)
{
    auto& input = *ctx.input;
    const CaptureCutScope<E, Ctx, Cut> cut_scope{input, Ctx::Scope::pred};
    const std::size_t start = input.mark();
    const auto log_mark = ctx.log.mark();
    if (negate) {
        input.quiet_failures();
    }
    const ScopeGuard loud_again{[&input, negate] {
        if (negate) {
            input.unquiet_failures();
        }
    }};
    auto result = child(ctx);
    input.reset(start);
    ctx.log.rewind(log_mark);
    if (result.aborted) {
        return result;
    }
    if (negate) {
        return {!result.success, no_capture};
    }
    return {result.success, no_capture};
}

template<class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const not_<A>& e)
{
    return capture_predicate<A>(
        ctx, [&](auto& c) { return capture_expr(c, e.kid); }, true);
}

template<class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const and_<A>& e)
{
    return capture_predicate<A>(
        ctx, [&](auto& c) { return capture_expr(c, e.kid); }, false);
}

template<class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const commit<A>& e)
{
    static_assert(Cut::track_cut, "peglib: a commit region requires cut tracking");
    if (ctx.prefix_probe) {
        throw CapturePrefixUnsupported{};
    }
    ctx.input->init_cut(Ctx::Scope::commit);
    const ScopeGuard close_scope{[&input = *ctx.input] { input.remove_cut(); }};
    auto result = capture_expr(ctx, e.kid);
    if (!result.success && !result.aborted && ctx.input->cut()) {
        result.aborted = true;
    }
    return result;
}

template<class A, class Ctx, bool Sparse, class Cut>
CaptureResult capture_expr(CaptureContext<Ctx, Sparse, Cut>& ctx, const attempt<A>& e)
{
    static_assert(Cut::track_cut, "peglib: an attempt region requires cut tracking");
    const std::size_t start = ctx.input->mark();
    const auto log_mark = ctx.log.mark();
    ctx.input->init_cut(Ctx::Scope::attempt);
    const ScopeGuard close_scope{[&input = *ctx.input] { input.remove_cut(); }};
    auto result = capture_expr(ctx, e.kid);
    if (!result.success) {
        ctx.input->reset(start);
        ctx.log.rewind(log_mark);
        result.aborted = false;
    }
    return result;
}

template<class G, class Tag, class Ctx, bool Sparse, class Cut>
CaptureResult run_capture(CaptureContext<Ctx, Sparse, Cut>& capture)
{
    static_assert(Cut::track_cut || (Sparse && capture_cut_free_v<G, Tag>),
                  "peglib: CaptureCutFree requires a sparse entry with no cut or unknown capability");
    static_assert(
        !requires { G::_peg_skipper; }, "peglib: parse_ast_capture does not support skippers yet");
    auto& input = *capture.input;
    input.begin_parse();
    try {
        input.set_skipper(nullptr);
        return capture_rule<G, Tag, true>(capture);
    } catch (...) {
        input.clear_memo();
        throw;
    }
}

} // namespace peg::detail


namespace peg
{

template<class Derived, class NodeType>
template<class Tag, class Ctx>
bool grammar<Derived, NodeType>::recognize_capture(rule_ref<Tag> /*rule*/, Ctx& ctx)
{
    if constexpr (detail::capture_sparse_v<Derived, Tag>) {
        using Capture = std::conditional_t<
            detail::capture_cut_free_v<Derived, Tag>,
            detail::CaptureContext<Ctx, true, detail::CaptureCutFree>,
            detail::CaptureContext<Ctx, true>>;
        Capture capture{ctx};
        return detail::run_capture<Derived, Tag>(capture).success;
    } else {
        detail::CaptureContext<Ctx> capture{ctx};
        return detail::run_capture<Derived, Tag>(capture).success;
    }
}

template<class Derived, class NodeType>
template<class Ctx>
bool grammar<Derived, NodeType>::recognize_capture(Ctx& ctx)
{
    return recognize_capture(Derived::_peg_start, ctx);
}

template<class Derived, class NodeType>
template<class Tag, class Ctx>
std::optional<detail::rule_result<NodeType, Tag>>
grammar<Derived, NodeType>::parse_ast_capture(rule_ref<Tag> /*rule*/,
                                              Ctx& ctx
#if defined(PEGLIB_CAPTURE_STATS)
                                              ,
                                              detail::CaptureStats* stats
#endif
)
{
    if constexpr (detail::capture_sparse_v<Derived, Tag>) {
        using Capture = std::conditional_t<
            detail::capture_cut_free_v<Derived, Tag>,
            detail::CaptureContext<Ctx, true, detail::CaptureCutFree>,
            detail::CaptureContext<Ctx, true>>;
#if defined(PEGLIB_CAPTURE_STATS)
        Capture capture{ctx, stats};
#else
        Capture capture{ctx};
#endif
        const auto r = detail::run_capture<Derived, Tag>(capture);
#if defined(PEGLIB_CAPTURE_STATS)
        if (stats != nullptr) {
            *stats = capture.log.statistics(r.capture);
        }
#endif
        if (!r.success) {
            return std::nullopt;
        }
        try {
            return detail::fold_events<Derived, Tag>(ctx, capture.log, r.capture);
        } catch (...) {
            ctx.clear_memo();
            throw;
        }
    } else {
#if defined(PEGLIB_CAPTURE_STATS)
        detail::CaptureContext<Ctx> capture{ctx, stats};
#else
        detail::CaptureContext<Ctx> capture{ctx};
#endif
        const auto r = detail::run_capture<Derived, Tag>(capture);
#if defined(PEGLIB_CAPTURE_STATS)
        if (stats != nullptr) {
            *stats = capture.log.statistics(r.capture);
        }
#endif
        if (!r.success) {
            return std::nullopt;
        }
        try {
            return detail::fold_rule<Derived, Tag>(ctx, capture.log.view(r.capture));
        } catch (...) {
            ctx.clear_memo();
            throw;
        }
    }
}

template<class Derived, class NodeType>
template<class Ctx>
auto grammar<Derived, NodeType>::parse_ast_capture(Ctx& ctx)
{
    return parse_ast_capture(Derived::_peg_start, ctx);
}

template<class Derived, class NodeType>
template<class Tag, class Ctx>
std::optional<detail::rule_result<NodeType, Tag>>
grammar<Derived, NodeType>::parse_ast_capture_consuming(rule_ref<Tag> rule,
                                                        Ctx& ctx
#if defined(PEGLIB_CAPTURE_STATS)
                                                        ,
                                                        detail::CaptureStats* stats
#endif
)
{
    const detail::ConsumingFold consuming{ctx};
#if defined(PEGLIB_CAPTURE_STATS)
    return parse_ast_capture(rule, ctx, stats);
#else
    (void)rule;
    return parse_ast_capture(rule, ctx);
#endif
}

template<class Derived, class NodeType>
template<class Ctx>
auto grammar<Derived, NodeType>::parse_ast_capture_consuming(Ctx& ctx)
{
    return parse_ast_capture_consuming(Derived::_peg_start, ctx);
}

} // namespace peg
