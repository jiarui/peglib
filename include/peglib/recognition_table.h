// RecognitionTable: sole owner of rule entries, accepted bodies, memo buckets,
// active scratch frames, scopes and root identity. Lookup/publish/rewind are
// implemented in R0; expression recognition, cut memo eviction and seal land
// in R1/R2 (seal is declared here for the target API shape).
#pragma once

#include "peglib/recognition_memo.h"
#include "peglib/recognition_scope.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <utility>
#include <vector>

namespace peg
{

class ScratchStack
{
public:
    struct Frame
    {
        EntryRef entry;
        std::uint32_t scratch_begin;
        std::uint32_t scope_depth;
    };

    ScratchStack() = default;
    ScratchStack(const ScratchStack&) = delete;
    ScratchStack& operator=(const ScratchStack&) = delete;
    ScratchStack(ScratchStack&&) noexcept = default;
    ScratchStack& operator=(ScratchStack&&) noexcept = default;
    ~ScratchStack() = default;

    [[nodiscard]] std::uint32_t size() const noexcept
    {
        return static_cast<std::uint32_t>(m_items.size());
    }

    [[nodiscard]] std::size_t open_rule_count() const noexcept { return m_frames.size(); }
    [[nodiscard]] const BodyItem* data() const noexcept
    {
        return m_items.empty() ? nullptr : m_items.data();
    }

    [[nodiscard]] const Frame& frame(std::size_t depth_from_bottom) const
    {
        if (depth_from_bottom >= m_frames.size()) {
            throw std::out_of_range{"peglib: ScratchStack frame out of range"};
        }
        return m_frames[depth_from_bottom];
    }

    const Frame& top_frame() const
    {
        if (m_frames.empty()) {
            throw std::logic_error{"peglib: no open rule frame on ScratchStack"};
        }
        return m_frames.back();
    }

    void open(EntryRef entry, std::size_t scope_depth)
    {
        m_frames.push_back(
            Frame{entry, size(), detail::checked_u32(scope_depth, "peglib: scope depth overflow")});
    }

    // Appends to the innermost open rule frame and returns its body-relative
    // item position within that frame.
    std::uint32_t push(BodyItem item)
    {
        if (m_frames.empty()) {
            throw std::logic_error{"peglib: push_body outside an open rule frame"};
        }
        const std::uint32_t relative = size() - top_frame().scratch_begin;
        detail::checked_u32(size(), "peglib: scratch size overflow");
        m_items.push_back(item);
        return relative;
    }

    void close_innermost() noexcept
    {
        assert(!m_frames.empty());
        m_items.erase(m_items.begin() + m_frames.back().scratch_begin, m_items.end());
        m_frames.pop_back();
    }

    void rewind_to(std::uint32_t new_size)
    {
        if (new_size > size()) {
            throw std::logic_error{"peglib: rewind cannot grow scratch"};
        }
        if (!m_frames.empty() && new_size < m_frames.back().scratch_begin) {
            throw std::logic_error{"peglib: rewind crosses innermost open rule frame"};
        }
        m_items.resize(new_size);
    }

    void clear() noexcept
    {
        m_items.clear();
        m_frames.clear();
    }

    [[nodiscard]] const std::vector<Frame>& frames() const noexcept { return m_frames; }

private:
    std::vector<BodyItem> m_items;
    std::vector<Frame> m_frames;
};

struct RuleLookup
{
    EntryRef entry = EntryRef::nil();
    MatchStatus status = MatchStatus::evaluating;
    bool evaluate = false; // true iff this call opened the entry and owns evaluation

    [[nodiscard]] bool owns_evaluation() const noexcept { return evaluate; }
    [[nodiscard]] bool reentrant() const noexcept
    {
        return !evaluate && status == MatchStatus::evaluating;
    }
    [[nodiscard]] bool matched() const noexcept { return status == MatchStatus::match; }
};

struct AuxiliaryData
{};

class RecognitionTable
{
public:
    struct Mark
    {
        std::size_t input_position;
        std::uint32_t scratch_size;
        std::uint32_t scope_depth;
    };

    RecognitionTable() = default;
    RecognitionTable(const RecognitionTable&) = delete;
    RecognitionTable& operator=(const RecognitionTable&) = delete;
    RecognitionTable(RecognitionTable&&) noexcept = default;
    RecognitionTable& operator=(RecognitionTable&&) noexcept = default;
    ~RecognitionTable() = default;

    [[nodiscard]] std::size_t entry_count() const noexcept { return m_entries.size(); }
    [[nodiscard]] std::size_t body_storage_size() const noexcept { return m_body.size(); }
    [[nodiscard]] std::uint32_t scratch_size() const noexcept { return m_scratch.size(); }
    [[nodiscard]] std::size_t scope_depth() const noexcept { return m_scopes.depth(); }
    [[nodiscard]] std::size_t open_rule_count() const noexcept
    {
        return m_scratch.open_rule_count();
    }

    [[nodiscard]] const EntryStorage& entries() const noexcept { return m_entries; }
    [[nodiscard]] const BodyStorage& body_storage() const noexcept { return m_body; }
    [[nodiscard]] const MemoBuckets& memo_buckets() const noexcept { return m_memo; }
    [[nodiscard]] const ScopeStack& scopes() const noexcept { return m_scopes; }
    [[nodiscard]] std::size_t position() const noexcept { return m_position; }

    [[nodiscard]] const RecognitionEntry& entry(EntryRef ref) const
    {
        check_ref(ref);
        return m_entries[ref.value()];
    }

    [[nodiscard]] EntryView view(EntryRef ref) const noexcept
    {
        if (ref.is_nil() || static_cast<std::size_t>(ref.value()) >= m_entries.size()) {
            return EntryView{};
        }
        return EntryView{m_entries.data(),
                         m_body.empty() ? nullptr : m_body.data(),
                         m_entries.size(),
                         static_cast<std::size_t>(ref.value())};
    }

    [[nodiscard]] RecognitionView view() const noexcept
    {
        return RecognitionView{
            m_entries.data(), m_body.empty() ? nullptr : m_body.data(), m_entries.size()};
    }

    [[nodiscard]] EntryRef root_ref() const noexcept { return m_root; }
    [[nodiscard]] EntryView root() const noexcept { return view(m_root); }

    [[nodiscard]] EntryRef find_memo(RuleId rule, SkipMode skip, std::size_t position) const
    {
        const auto pos =
            detail::checked_u32(position, "peglib: memo position exceeds 32-bit range");
        return m_memo.find(rule, pos, skip, m_entries);
    }

    // Miss appends an evaluating entry and links it to its bucket in one
    // transaction, then opens its scratch frame. Done hit and evaluating
    // reentry open no frame and return evaluate=false. On a match hit m_position
    // becomes entry.source_end (the position the caller resumes input at after
    // adopting the memoized match) and table.mark() agrees with it; on failure
    // or reentry hits m_position stays position. When no rule frame is open, a
    // matched hit also publishes m_root = found and a non-match clears m_root
    // to nil, matching miss -> succeed / fail on an outermost rule. Inside an
    // open outer rule m_root is left for that rule's own completion.
    RuleLookup lookup_or_open(RuleId rule, SkipMode skip, std::size_t position)
    {
        if (rule.is_nil()) {
            throw std::invalid_argument{"peglib: lookup_or_open on nil RuleId"};
        }
        const Offset begin = detail::checked_u32(position, "peglib: position exceeds 32-bit range");
        if (EntryRef found = m_memo.find(rule, begin, skip, m_entries); !found.is_nil()) {
            const RecognitionEntry& entry = m_entries[found.value()];
            const MatchStatus status = status_of(entry.flags);
            if (m_scratch.open_rule_count() == 0) {
                m_root = status == MatchStatus::match ? found : EntryRef::nil();
            }
            m_position = status == MatchStatus::match ? static_cast<std::size_t>(entry.source_end)
                                                      : position;
            return RuleLookup{found, status, false};
        }
        if (m_entries.size() >= max_recognition_offset) {
            throw std::length_error{"peglib: entry storage exceeds 32-bit capacity"};
        }

        EntryFlags flags = with_status(EntryFlags::none, MatchStatus::evaluating);
        if (skip == SkipMode::skip) {
            flags |= EntryFlags::skip;
        }
        const bool outermost = m_scratch.open_rule_count() == 0;
        m_entries.push_back(RecognitionEntry{begin, begin, 0, 0, EntryRef::nil(), rule, flags});
        const EntryRef ref{static_cast<std::size_t>(m_entries.size() - 1)};
        try {
            m_scratch.open(ref, m_scopes.depth());
        } catch (...) {
            m_entries.pop_back();
            throw;
        }
        try {
            m_memo.link(ref, m_entries);
        } catch (...) {
            m_scratch.close_innermost();
            m_entries.pop_back();
            throw;
        }

        if (outermost) {
            m_root = EntryRef::nil();
        }
        m_position = position;
        return RuleLookup{ref, MatchStatus::evaluating, true};
    }

    // Publishes match in place and moves the current frame's BodyItems into
    // BodyStorage. The caller records a child match in its parent frame with
    // push_child(returned_ref) after this returns.
    EntryRef succeed(EntryRef ref, std::size_t end)
    {
        check_innermost(ref);
        RecognitionEntry& slot = m_entries[ref.value()];
        if (end < slot.source_begin) {
            throw std::invalid_argument{"peglib: succeed end precedes rule source_begin"};
        }
        const Offset end_offset =
            detail::checked_u32(end, "peglib: match end exceeds 32-bit range");
        const std::uint32_t frame_begin = m_scratch.top_frame().scratch_begin;
        const auto count = static_cast<std::size_t>(m_scratch.size() - frame_begin);
        if (count >= max_recognition_offset || count > max_recognition_offset - m_body.size()) {
            throw std::length_error{"peglib: body storage exceeds 32-bit capacity"};
        }
        const ItemIndex body_begin =
            detail::checked_u32(m_body.size(), "peglib: body index overflow");
        const std::uint32_t body_count = detail::checked_u32(count, "peglib: body count overflow");

        if (count != 0) {
            const BodyItem* first = m_scratch.data() + frame_begin;
            m_body.insert(m_body.end(), first, first + count);
        }

        slot.source_end = end_offset;
        slot.body_begin = body_begin;
        slot.body_count = body_count;
        slot.flags = with_status(slot.flags, MatchStatus::match);
        m_scratch.close_innermost();
        if (m_scratch.open_rule_count() == 0) {
            m_root = ref;
        }
        m_position = end;
        return ref;
    }

    EntryRef fail(EntryRef ref, MatchStatus status)
    {
        if (status != MatchStatus::fail && status != MatchStatus::abort) {
            throw std::invalid_argument{"peglib: fail requires MatchStatus::fail or abort"};
        }
        check_innermost(ref);
        RecognitionEntry& slot = m_entries[ref.value()];
        slot.source_end = slot.source_begin;
        slot.body_begin = 0;
        slot.body_count = 0;
        slot.flags = with_status(slot.flags, status);
        m_scratch.close_innermost();
        return ref;
    }

    // Appends a direct body item to the innermost open rule frame and returns
    // its body-relative position in that frame.
    std::uint32_t push_body(BodyItem item) { return m_scratch.push(item); }

    std::uint32_t push_child(EntryRef child)
    {
        check_ref(child);
        if (status_of(m_entries[child.value()].flags) != MatchStatus::match) {
            throw std::invalid_argument{"peglib: push_child requires a matched rule entry"};
        }
        return push_body(BodyItem::child(child));
    }

    std::uint32_t push_leaf(std::size_t source_begin, std::size_t source_end)
    {
        return push_body(BodyItem::leaf(source_begin, source_end));
    }

    [[nodiscard]] Mark mark() const noexcept { return mark(m_position); }
    [[nodiscard]] Mark mark(std::size_t input_position) const noexcept
    {
        return Mark{input_position, m_scratch.size(), static_cast<std::uint32_t>(m_scopes.depth())};
    }

    void set_position(std::size_t position) noexcept { m_position = position; }

    // Restores scratch, scope depth and position. Never shrinks EntryStorage or
    // BodyStorage and never overwrites a memo-linked entry.
    void rewind(Mark mark_value)
    {
        if (mark_value.scratch_size > m_scratch.size()) {
            throw std::logic_error{"peglib: rewind scratch size exceeds current scratch"};
        }
        if (static_cast<std::size_t>(mark_value.scope_depth) > m_scopes.depth()) {
            throw std::logic_error{"peglib: rewind scope depth exceeds current scopes"};
        }
        m_scratch.rewind_to(mark_value.scratch_size);
        m_scopes.rewind_to(mark_value.scope_depth);
        m_position = mark_value.input_position;
    }

    void open_scope(ScopeKind kind) { m_scopes.push(kind, m_position, cut_boundary()); }

    void close_scope() { m_scopes.pop(); }

    // R0 advances scope cut/floor state only; memo-bucket eviction below floor
    // and its root/scratch protections are verified in R1. All three use the
    // innermost open rule's entry scope depth as cut boundary, so a child
    // rule's cut never arms a caller's commit across the rule boundary.
    void cut() { m_scopes.apply_cut(true, cut_boundary()); }
    [[nodiscard]] bool cut_active() const noexcept { return m_scopes.cut_active(cut_boundary()); }
    [[nodiscard]] bool cut_here() const noexcept { return m_scopes.cut_here(cut_boundary()); }

    void iteration_matched(std::size_t end)
    {
        m_scopes.iteration_matched(end);
        m_position = end;
    }

    // R2: returns a compact immutable table reachable from root (the caller
    // records the remapped root ref in ParseResult) and drops memo/scratch/scope
    // workspaces and speculative entries.
    RecognitionTable seal(EntryRef root) &&;

    [[nodiscard]] bool invariants_hold() const
    {
        if (!m_memo.invariants_hold(m_entries)) {
            return false;
        }
        std::vector<std::uint8_t> live_frames(m_entries.size(), 0);
        std::size_t live_evaluating = 0;
        for (const RecognitionEntry& e : m_entries) {
            const MatchStatus status = status_of(e.flags);
            if (e.rule.is_nil() || e.source_end < e.source_begin) {
                return false;
            }
            if (status == MatchStatus::match) {
                if (static_cast<std::size_t>(e.body_begin) + e.body_count > m_body.size()) {
                    return false;
                }
            } else if (e.body_count != 0) {
                return false;
            }
            if (status == MatchStatus::evaluating && has_flag(e.flags, EntryFlags::memo_linked)) {
                ++live_evaluating;
            }
        }

        std::uint32_t previous_begin = 0;
        const std::vector<ScratchStack::Frame>& frames = m_scratch.frames();
        for (std::size_t i = 0; i < frames.size(); ++i) {
            const ScratchStack::Frame& frame = frames[i];
            const std::size_t index = frame.entry.value();
            if (frame.entry.is_nil() || index >= m_entries.size() ||
                status_of(m_entries[index].flags) != MatchStatus::evaluating ||
                live_frames[index] != 0 || frame.scratch_begin > m_scratch.size() ||
                (i != 0 && frame.scratch_begin < previous_begin) ||
                frame.scope_depth > m_scopes.depth()) {
                return false;
            }
            live_frames[index] = 1;
            previous_begin = frame.scratch_begin;
        }

        std::size_t frame_count = 0;
        for (std::uint8_t seen : live_frames) {
            frame_count += seen != 0 ? 1u : 0u;
        }
        if (frame_count != live_evaluating) {
            return false;
        }
        if (!m_root.is_nil() &&
            (static_cast<std::size_t>(m_root.value()) >= m_entries.size() ||
             status_of(m_entries[m_root.value()].flags) != MatchStatus::match)) {
            return false;
        }
        return true;
    }

private:
    [[nodiscard]] std::size_t cut_boundary() const noexcept
    {
        return m_scratch.open_rule_count() == 0
                   ? 0
                   : static_cast<std::size_t>(m_scratch.frames().back().scope_depth);
    }

    void check_ref(EntryRef ref) const
    {
        if (ref.is_nil() || static_cast<std::size_t>(ref.value()) >= m_entries.size()) {
            throw std::out_of_range{"peglib: EntryRef out of range"};
        }
    }

    void check_innermost(EntryRef ref) const
    {
        check_ref(ref);
        if (m_scratch.open_rule_count() == 0 || m_scratch.top_frame().entry != ref) {
            throw std::logic_error{"peglib: rule completion is not the innermost open rule"};
        }
        if (status_of(m_entries[ref.value()].flags) != MatchStatus::evaluating) {
            throw std::logic_error{"peglib: entry is no longer evaluating"};
        }
    }

    EntryStorage m_entries;
    BodyStorage m_body;
    MemoBuckets m_memo;
    ScratchStack m_scratch;
    ScopeStack m_scopes;
    [[no_unique_address]] AuxiliaryData m_auxiliary;
    EntryRef m_root = EntryRef::nil();
    std::size_t m_position = 0;
};

static_assert(sizeof(RecognitionTable::Mark) == sizeof(std::size_t) + 2 * sizeof(std::uint32_t));

// Input position lives in InputContext; table-only rewind restores table
// scratch/scopes, and RecognizerContext::rewind restores both atomically with
// respect to validation errors.
template<class InputContext>
struct RecognizerContext
{
    using input_context = InputContext;

    InputContext* input;
    RecognitionTable* table;

    [[nodiscard]] RecognitionTable::Mark mark() const noexcept
    {
        return table->mark(input->mark());
    }

    void rewind(RecognitionTable::Mark mark_value)
    {
        table->rewind(mark_value);
        input->reset(mark_value.input_position);
    }

    void cut() { table->cut(); }
    [[nodiscard]] bool cut_active() const noexcept { return table->cut_active(); }
    [[nodiscard]] bool cut_here() const noexcept { return table->cut_here(); }
};

} // namespace peg
