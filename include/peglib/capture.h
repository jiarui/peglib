// Experimental capture-based recognition for parse_ast_capture().
// Captures are lightweight, index-linked records in fixed-size segments.
// Failed branches rewind records and shared sibling links; the final graph is
// folded without materializing TreeNodes.
#pragma once
#include "peglib/expr.h"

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
#endif

template<class Allocator>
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

    [[nodiscard]] std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] std::size_t capacity() const noexcept { return m_blocks.size() * block_size; }
    [[nodiscard]] CaptureRecord& back() { return (*this)[m_size - 1]; }
    [[nodiscard]] CaptureRecord& operator[](std::size_t index)
    {
        return m_blocks[index / block_size][index % block_size];
    }
    [[nodiscard]] const CaptureRecord& operator[](std::size_t index) const
    {
        return m_blocks[index / block_size][index % block_size];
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

private:
    static constexpr std::size_t block_size = 256;
    using BlockAllocator =
        typename std::allocator_traits<Allocator>::template rebind_alloc<CaptureRecord*>;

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
    std::vector<CaptureRecord*, BlockAllocator> m_blocks;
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
class CaptureLog
{
public:
#if defined(PEGLIB_CAPTURE_STATS)
    explicit CaptureLog(CaptureStats* stats = nullptr)
        : m_stats{stats}, m_undo{UndoAllocator{stats}}, m_records{RecordAllocator{stats}}
    {}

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
    using Records = CaptureSegments<RecordAllocator>;
    CaptureStats* m_stats;
    std::vector<SiblingUndo, UndoAllocator> m_undo;
#else
    using Records = CaptureSegments<std::allocator<CaptureRecord>>;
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

template<class Ctx>
struct CaptureContext
{
#if defined(PEGLIB_CAPTURE_STATS)
    explicit CaptureContext(Ctx& input_, CaptureStats* stats = nullptr) : input{&input_}, log{stats}
    {}
#else
    explicit CaptureContext(Ctx& input_) : input{&input_} {}
#endif

    Ctx* input;
    CaptureLog<store_captures_v<Ctx>> log;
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

template<class Ctx, class F>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const pred_t<F>& e)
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

// What a bound expression contributes to the output, by the event it needs:
// nothing, a leaf's range, a rule boundary, a choice with its winner, a
// repetition with its count, or a shared subgraph. A sequence has no event
// of its own: its value is its children's, in order. produces_node is what
// the capture records go by today, whether the expression yields a value.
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

template<class Ctx, class E>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const E& e)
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

template<class Ctx, class E>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const tok_t<E>& e)
{
    const std::size_t start = ctx.input->mark();
    auto result = capture_expr(ctx, e.inner);
    if (!result.success) {
        return {false, no_capture, result.aborted};
    }
    const auto capture = ctx.log.open_leaf(start);
    ctx.log.finish(capture, ctx.input->mark());
    return {true, capture};
}

template<class Ctx, std::size_t N>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const tok_lit_t<N>& e)
{
    const std::size_t start = ctx.input->mark();
    auto result = lit_t<N>{e.text}.parse(*ctx.input);
    if (!result.success) {
        return {false, no_capture, result.aborted};
    }
    const auto capture = ctx.log.open_leaf(start);
    ctx.log.finish(capture, ctx.input->mark());
    return {true, capture};
}

template<class Ctx, class F>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const matcher_t<F>& e)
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
    const auto capture = ctx.log.open_leaf(start);
    ctx.log.finish(capture, consumed->end);
    return {true, capture};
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

template<class E, class Ctx, bool Active = capture_requires_cut_scope<E>::value>
class CaptureCutScope;
template<class E, class Ctx>
class CaptureCutScope<E, Ctx, true>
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
template<class E, class Ctx>
class CaptureCutScope<E, Ctx, false>
{
public:
    CaptureCutScope(Ctx&, typename Ctx::Scope) {}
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
    const auto& ordinary = rule_entity<G, Tag, typename CaptureBase<Ctx>::type, Skip>();
    input.record_failure(start,
                         Expectation{ExpectedKind::RuleName,
                                     Form::rule_name,
                                     static_cast<std::uint32_t>(ordinary.name().size()),
                                     0,
                                     ordinary.name().data()});
}

template<class G, class Tag, bool Skip, class Ctx>
void record_capture_failure(CaptureContext<Ctx>& ctx, std::size_t start)
{
    record_capture_input_failure<G, Tag, Skip>(*ctx.input, start);
}

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult finish_capture_rule(CaptureContext<Ctx>& ctx, std::size_t start, CaptureResult result)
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

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult finish_simple_capture_rule(CaptureContext<Ctx>& ctx,
                                         std::size_t start,
                                         CaptureResult result)
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    if constexpr (!Tag::template has_action<G>() && OutputPlan<Body, Ctx>::produces_node) {
        if (result.capture != no_capture && !ctx.log.has_recovery(result.capture)) {
            return result;
        }
    }
    return finish_capture_rule<G, Tag, Skip>(ctx, start, result);
}

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_loop_rule(CaptureContext<Ctx>& ctx)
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
    static const Body body = bind_expr<G, Skip>(Tag::template body<G>());
    auto result = capture_expr(ctx, body);
    if (!result.success) {
        input.reset(start);
        record_capture_failure<G, Tag, Skip>(ctx, start);
        ctx.log.rewind(log_mark);
        return result;
    }
    return finish_capture_rule<G, Tag, Skip>(ctx, start, result);
}

template<class Body, std::size_t Winner, class Ctx>
CaptureResult capture_loop_winner(CaptureContext<Ctx>& ctx, std::size_t start, CaptureResult result)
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

template<class G, class Tail, bool Skip, class Base, class Ctx>
CaptureResult capture_loop_body(CaptureContext<Ctx>& ctx,
                                const alt<bound_rule<G, Tail, Skip>, Base>& body,
                                std::size_t start,
                                bool seed)
{
    using Body = alt<bound_rule<G, Tail, Skip>, Base>;
    auto& input = *ctx.input;
    const CaptureCutScope<Body, Ctx> cut_scope{input, Ctx::Scope::alt};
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

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_planned_rule_body(CaptureContext<Ctx>& ctx);

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_simple_rule(CaptureContext<Ctx>& ctx)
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
    const auto& lr_identity = rule_entity<G, Tag, typename CaptureBase<Ctx>::type, Skip>();
    typename Ctx::LRFrame frame{.rule = &lr_identity,
                                .pos = start,
                                .last_pos = start,
                                .is_head = false,
                                .next = input.lr_top(),
                                .working = {},
                                .history = {}};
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
    return finish_simple_capture_rule<G, Tag, Skip>(ctx, start, result);
}

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_generic_rule(CaptureContext<Ctx>& ctx)
{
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
    typename Ctx::LRFrame frame{.rule = &lr_identity,
                                .pos = start,
                                .last_pos = start,
                                .is_head = has_loop,
                                .next = input.lr_top(),
                                .working = {},
                                .history = {}};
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
        static const Body body = bind_expr<G, Skip>(Tag::template body<G>());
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

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_rule(CaptureContext<Ctx>& ctx)
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    constexpr bool has_loop = capture_lr_plan<G, Tag, Skip, Body>::value;
    CaptureResult result;
    if constexpr (!has_loop && !capture_may_left_recurse_v<G, Tag, Skip, Body>) {
        result = capture_simple_rule<G, Tag, Skip>(ctx);
    } else {
        result = capture_generic_rule<G, Tag, Skip>(ctx);
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note_rule(rule_entity<G, Tag, typename CaptureBase<Ctx>::type, Skip>().name(),
                      result.success);
#endif
    return result;
}

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const bound_rule<G, Tag, Skip>&)
{
    return capture_rule<G, Tag, Skip>(ctx);
}

template<std::size_t I = 0, bool Skip, class... A, class Ctx>
CaptureResult capture_seq(CaptureContext<Ctx>& ctx,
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
        return capture_seq<I + 1>(ctx, e, start, parent);
    }
}

template<bool Skip, class... A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const seq<Skip, A...>& e)
{
    const std::size_t start = ctx.input->mark();
    const auto log_mark = ctx.log.mark();
    std::uint32_t parent = no_capture;
    if constexpr (OutputPlan<seq<Skip, A...>, Ctx>::produces_node) {
        parent = ctx.log.open(start);
    }
    auto result = capture_seq(ctx, e, start, parent);
    if (!result.success) {
        ctx.input->reset(start);
        ctx.log.rewind(log_mark);
        return result;
    }
    if (parent != no_capture) {
        ctx.log.finish(parent, ctx.input->mark());
    }
    return result;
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

template<class G, class Tag, bool Skip, class = void>
inline constexpr bool capture_constexpr_body_v = false;
template<class G, class Tag, bool Skip>
inline constexpr bool capture_constexpr_body_v<
    G,
    Tag,
    Skip,
    std::void_t<std::integral_constant<int, (capture_body_value<G, Tag, Skip>(), 0)>>> = true;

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
        return First::matches(ctx, capture_body<G, Tag, Skip>());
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
};
template<std::size_t I, class Head, class... Tail>
struct capture_prefix_plan<I, Head, Tail...> : capture_prefix_plan<I - 1, Tail...>
{};

template<class G, class Tag, bool Skip, class Prefix, class Ctx>
CaptureResult capture_factored_rule(CaptureContext<Ctx>& ctx,
                                    std::size_t start,
                                    std::size_t prefix_end,
                                    CaptureResult prefix)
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
    typename Ctx::LRFrame frame{.rule = &lr_identity,
                                .pos = start,
                                .last_pos = start,
                                .is_head = false,
                                .next = input.lr_top(),
                                .working = {},
                                .history = {}};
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
        static const Body body = bind_expr<G, Skip>(Tag::template body<G>());
        input.reset(prefix_end);
        frame.working = {};
        if constexpr (Shape::whole) {
            result = prefix;
        } else {
            std::uint32_t parent = no_capture;
            if constexpr (OutputPlan<Body, Ctx>::produces_node) {
                parent = ctx.log.open(start);
            }
            result = capture_seq<1>(ctx, body, start, parent);
            if (result.success && parent != no_capture) {
                if constexpr (OutputPlan<Prefix, Ctx>::produces_node) {
                    ctx.log.prepend_child(parent, prefix.capture);
                }
                ctx.log.finish(parent, input.mark());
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
        result = finish_simple_capture_rule<G, Tag, Skip>(ctx, start, result);
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note_rule(lr_identity.name(), result.success);
#endif
    return result;
}

template<class Prefix, class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_factored_rule_for(CaptureContext<Ctx>& ctx,
                                        const bound_rule<G, Tag, Skip>&,
                                        std::size_t start,
                                        std::size_t prefix_end,
                                        CaptureResult prefix)
{
    return capture_factored_rule<G, Tag, Skip, Prefix>(ctx, start, prefix_end, prefix);
}

template<std::size_t I = 0, bool Factor = true, class... A, class Ctx>
CaptureResult capture_alt(CaptureContext<Ctx>& ctx, const alt<A...>& e, std::size_t start);

template<std::size_t I, class... A, class Ctx>
CaptureResult capture_alt_success(CaptureContext<Ctx>& ctx,
                                  const alt<A...>&,
                                  std::size_t start,
                                  CaptureResult result)
{
    if constexpr (OutputPlan<alt<A...>, Ctx>::produces_node) {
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

template<std::size_t I, std::size_t End, class Prefix, class... A, class Ctx>
CaptureResult capture_factored_branches(CaptureContext<Ctx>& ctx,
                                        const alt<A...>& e,
                                        std::size_t start,
                                        std::size_t prefix_end,
                                        CaptureResult prefix,
                                        CaptureMark group_mark,
                                        CaptureMark prefix_mark)
{
    if constexpr (I == End) {
        ctx.log.rewind(group_mark);
        ctx.input->reset(start);
        return capture_alt<End>(ctx, e, start);
    } else {
        auto result = capture_factored_rule_for<Prefix>(
            ctx, get<I>(e.kids), start, prefix_end, prefix);
        if (result.success) {
            return capture_alt_success<I>(ctx, e, start, result);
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
        return capture_factored_branches<I + 1, End, Prefix>(
            ctx, e, start, prefix_end, prefix, group_mark, prefix_mark);
    }
}

template<std::size_t I, class Prefix, std::size_t Count, class... A, class Ctx>
CaptureResult capture_factored_alt(CaptureContext<Ctx>& ctx,
                                   const alt<A...>& e,
                                   std::size_t start)
{
    const auto group_mark = ctx.log.mark();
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
        return capture_alt<I, false>(ctx, e, start);
    }
    const auto prefix_end = ctx.input->mark();
    const auto prefix_mark = ctx.log.mark();
    return capture_factored_branches<I, I + Count, Prefix>(
        ctx, e, start, prefix_end, prefix, group_mark, prefix_mark);
}

// One branch after another. A branch whose deciding element is known and is
// not the current one records what it would record on failure and is not run.
template<std::size_t I, bool Factor, class... A, class Ctx>
CaptureResult capture_alt(CaptureContext<Ctx>& ctx, const alt<A...>& e, std::size_t start)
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
                return capture_alt<I + 1>(ctx, e, start);
            }
        }
        using PrefixPlan = capture_prefix_plan<I, A...>;
        if constexpr (Factor && PrefixPlan::enabled) {
            using Prefix = typename PrefixPlan::Prefix;
            if constexpr (OutputPlan<Prefix, Ctx>::produces_node) {
                return capture_factored_alt<I, Prefix, PrefixPlan::count>(ctx, e, start);
            }
        }
        const auto log_mark = ctx.log.mark();
        auto result = capture_expr(ctx, get<I>(e.kids));
        if (result.success) {
            return capture_alt_success<I>(ctx, e, start, result);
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
        return capture_alt<I + 1>(ctx, e, start);
    }
}

// The branches a choice table skipped: each records what it would record on
// failure, in order, so the diagnostics are those of the ordered path.
template<std::size_t I, class... A, class Ctx>
void capture_alt_skipped_before(CaptureContext<Ctx>& ctx, const alt<A...>& e, std::size_t first)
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
            return capture_alt<I>(ctx, e, start);                                                   \
        } else {                                                                                    \
            assert(false);                                                                          \
            return {};                                                                              \
        }

// Continue the ordered path at the branch the table named. The branch's own
// element is looked at again there: that is one comparison, against a second
// instantiation of every branch.
template<class... A, class Ctx, std::size_t... I>
CaptureResult capture_alt_run(CaptureContext<Ctx>& ctx,
                              const alt<A...>& e,
                              std::size_t start,
                              std::uint32_t first,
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
        using Runner = CaptureResult (*)(CaptureContext<Ctx>&, const alt<A...>&, std::size_t);
        static constexpr Runner runners[] = {
            [](CaptureContext<Ctx>& c, const alt<A...>& value, std::size_t position) {
                return capture_alt<I>(c, value, position);
            }...};
        return runners[first](ctx, e, start);
    }
}

#undef PEGLIB_DETAIL_CAPTURE_CHOICE_CASE

// The choice of one alternation, decided by its table. The branches before
// the first candidate are skipped; from there the ordered path runs with its
// fallbacks and diagnostics, so the winner and the records are the same.
template<class... A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx,
                           const alt<A...>& e,
                           const CaptureChoicePlan<alt<A...>, Ctx>& plan)
{
    const CaptureCutScope<alt<A...>, Ctx> cut_scope{*ctx.input, Ctx::Scope::alt};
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
    if (choice.first == 0) {
        return capture_alt(ctx, e, start);
    }
    return capture_alt_run(ctx, e, start, choice.first, std::index_sequence_for<A...>{});
}

template<class... A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const alt<A...>& e)
{
    const CaptureCutScope<alt<A...>, Ctx> cut_scope{*ctx.input, Ctx::Scope::alt};
    return capture_alt(ctx, e, ctx.input->mark());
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

    CaptureResult run(CaptureContext<Ctx>& ctx) const { return capture_expr(ctx, body, choice); }

private:
    Body body;
    CaptureChoicePlan<Body, Ctx> choice;
};

// A plan whose body is a constant expression is built at compile time; one
// whose grammar has expressions that are not literal types is initialized on
// first use.
template<class G, class Tag, bool Skip, class Ctx, class Body, class = void>
inline constexpr bool capture_constexpr_plan_v = false;
template<class G, class Tag, bool Skip, class Ctx, class Body>
inline constexpr bool capture_constexpr_plan_v<
    G,
    Tag,
    Skip,
    Ctx,
    Body,
    std::void_t<std::integral_constant<int, (CaptureRulePlan<G, Tag, Skip, Ctx, Body, true>{}, 0)>>>
    = true;

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_planned_rule_body(CaptureContext<Ctx>& ctx)
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    if constexpr (capture_choice_supported<Body, Ctx>()) {
        if constexpr (capture_constexpr_plan_v<G, Tag, Skip, Ctx, Body>) {
            static constexpr CaptureRulePlan<G, Tag, Skip, Ctx, Body, true> plan{};
            return plan.run(ctx);
        } else {
            static const CaptureRulePlan<G, Tag, Skip, Ctx, Body, true> plan{};
            return plan.run(ctx);
        }
    } else {
        static const Body body = bind_expr<G, Skip>(Tag::template body<G>());
        return capture_expr(ctx, body);
    }
}


template<bool Skip, class Ctx, class E, class Child>
CaptureResult capture_repeat(CaptureContext<Ctx>& ctx,
                             const E& e,
                             Child&& child,
                             std::size_t min_rep,
                             std::int64_t max_rep,
                             bool node_out)
{
    using Scope = typename Ctx::Scope;
    auto& input = *ctx.input;
    const bool unbounded = max_rep < 0;
    input.init_cut(unbounded ? Scope::rep : Scope::bounded);
    const ScopeGuard close_scope{[&input] { input.remove_cut(); }};
    const std::size_t initial = input.mark();
    const auto initial_log = ctx.log.mark();
    std::uint32_t parent = node_out ? ctx.log.open(initial) : no_capture;
    std::size_t count = 0;
    bool failed = false;
    std::size_t last_success = initial;

    while (max_rep < 0 || count < static_cast<std::size_t>(max_rep)) {
        if constexpr (Skip) {
            if (count > 0) {
                input.run_skipper();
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
            input.iteration_matched(last_success);
        }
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
    if (parent != no_capture) {
        ctx.log.finish(parent, input.mark());
    }
    return {true, parent};
}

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

template<class A, class Ctx>
CaptureResult capture_scalar_repeat(CaptureContext<Ctx>& ctx, const A& e, std::size_t min_rep)
{
    auto& input = *ctx.input;
    const std::size_t initial = input.mark();
    input.init_cut(Ctx::Scope::rep);
    const ScopeGuard close_scope{[&input] { input.remove_cut(); }};
    std::size_t count = 0;
    using First = capture_first<A>;
    if constexpr (!First::known) {
        if (ctx.prefix_probe) {
            throw CapturePrefixUnsupported{};
        }
    }
    while (First::matches(input, e)) {
        input.next();
        ++count;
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
        input.iteration_matched(input.mark());
    }
    return {true, no_capture};
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const star<Skip, A>& e)
{
    if constexpr (capture_scalar_leaf_v<A> && !OutputPlan<star<Skip, A>, Ctx>::produces_node) {
        return capture_scalar_repeat(ctx, e.kid, 0);
    } else {
        return capture_repeat<Skip>(
            ctx,
            e.kid,
            [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); },
            0,
            -1,
            OutputPlan<star<Skip, A>, Ctx>::produces_node);
    }
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const plus<Skip, A>& e)
{
    if constexpr (capture_scalar_leaf_v<A> && !OutputPlan<plus<Skip, A>, Ctx>::produces_node) {
        return capture_scalar_repeat(ctx, e.kid, 1);
    } else {
        return capture_repeat<Skip>(
            ctx,
            e.kid,
            [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); },
            1,
            -1,
            OutputPlan<plus<Skip, A>, Ctx>::produces_node);
    }
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const times<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx,
        e.kid,
        [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); },
        e.n,
        static_cast<std::int64_t>(e.n),
        OutputPlan<times<Skip, A>, Ctx>::produces_node);
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const opt<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx,
        e.kid,
        [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); },
        0,
        1,
        OutputPlan<opt<Skip, A>, Ctx>::produces_node);
}

template<class E, class Ctx, class Child>
CaptureResult capture_predicate(CaptureContext<Ctx>& ctx, Child&& child, bool negate)
{
    auto& input = *ctx.input;
    const CaptureCutScope<E, Ctx> cut_scope{input, Ctx::Scope::pred};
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

template<class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const not_<A>& e)
{
    return capture_predicate<A>(
        ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, true);
}

template<class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const and_<A>& e)
{
    return capture_predicate<A>(
        ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, false);
}

template<class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const commit<A>& e)
{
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

template<class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const attempt<A>& e)
{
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

template<class G, class Tag, class Ctx>
CaptureResult run_capture(CaptureContext<Ctx>& capture)
{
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
