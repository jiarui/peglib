// RecognitionTable: sole owner of rule entries, accepted bodies, memo buckets,
// active scratch frames, scopes, LR invalidation generations and root identity.
#pragma once

#include "peglib/recognition_memo.h"
#include "peglib/recognition_scope.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <stdexcept>
#include <unordered_map>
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

    void set_item(std::uint32_t relative_index, BodyItem item)
    {
        if (m_frames.empty() || relative_index >= size() - m_frames.back().scratch_begin) {
            throw std::out_of_range{"peglib: ScratchStack::set_item outside innermost frame"};
        }
        m_items[m_frames.back().scratch_begin + relative_index] = item;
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
    bool evaluate = false;

    [[nodiscard]] bool owns_evaluation() const noexcept { return evaluate; }
    [[nodiscard]] bool reentrant() const noexcept
    {
        return !evaluate && status == MatchStatus::evaluating;
    }
    [[nodiscard]] bool matched() const noexcept { return status == MatchStatus::match; }
};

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

    [[nodiscard]] EntryRef find_memo(RuleId rule, std::size_t position) const
    {
        const auto pos =
            detail::checked_u32(position, "peglib: memo position exceeds 32-bit range");
        return m_memo.find(rule, pos, m_entries);
    }

    // Ordinary memo lookup / evaluation frame open. Completed non-lr_seed hits
    // below a recorded invalidation threshold are unlinked before any position
    // or root side effect, so stale sibling answers are never served.
    RuleLookup lookup_or_open(RuleId rule, std::size_t position)
    {
        if (rule.is_nil()) {
            throw std::invalid_argument{"peglib: lookup_or_open on nil RuleId"};
        }
        const Offset begin = detail::checked_u32(position, "peglib: position exceeds 32-bit range");
        if (EntryRef found = m_memo.find(rule, begin, m_entries); !found.is_nil()) {
            if (stale_memo_entry(found, position)) {
                unlink_from_memo(found);
            } else {
                const RecognitionEntry& entry = m_entries[found.value()];
                const MatchStatus status = status_of(entry.flags);
                if (m_scratch.open_rule_count() == 0) {
                    m_root = status == MatchStatus::match ? found : EntryRef::nil();
                }
                m_position = status == MatchStatus::match
                                 ? static_cast<std::size_t>(entry.source_end)
                                 : position;
                return RuleLookup{found, status, false};
            }
        }

        const bool outermost = m_scratch.open_rule_count() == 0;
        const EntryRef ref =
            append_entry(rule, begin, with_status(EntryFlags::none, MatchStatus::evaluating));
        try {
            m_scratch.open(ref, m_scopes.depth());
        } catch (...) {
            rollback_appended_entry(ref);
            throw;
        }
        try {
            m_memo.link(ref, m_entries);
        } catch (...) {
            m_scratch.close_innermost();
            rollback_appended_entry(ref);
            throw;
        }

        if (outermost) {
            m_root = EntryRef::nil();
        }
        m_position = position;
        return RuleLookup{ref, MatchStatus::evaluating, true};
    }

    // Appends an unlinked evaluating LR candidate with its own scratch frame.
    // It never enters the memo and never changes m_root.
    EntryRef open_lr_candidate(RuleId rule, std::size_t position)
    {
        if (rule.is_nil()) {
            throw std::invalid_argument{"peglib: open_lr_candidate on nil RuleId"};
        }
        const Offset begin = detail::checked_u32(position, "peglib: position exceeds 32-bit range");
        const EntryRef ref =
            append_entry(rule, begin, with_status(EntryFlags::none, MatchStatus::evaluating));
        try {
            m_scratch.open(ref, m_scopes.depth());
        } catch (...) {
            rollback_appended_entry(ref);
            throw;
        }
        m_position = position;
        return ref;
    }

    // Atomically replaces the bucket position of old_best with published
    // new_best (match or abort), moving memo_linked and lr_seed. Never touches
    // m_position; the caller synchronizes rctx/input position afterwards.
    void replace_memo(EntryRef old_best, EntryRef new_best)
    {
        m_memo.replace(old_best, new_best, m_entries);
        refresh_entry_round(new_best);
    }

    void set_lr_flag(EntryRef ref, EntryFlags flag, bool on) noexcept
    {
        if (on) {
            m_entries[ref.value()].flags |= flag;
        } else {
            m_entries[ref.value()].flags &= ~flag;
        }
    }

    void mark_lr_anchor(EntryRef ref) noexcept
    {
        m_entries[ref.value()].flags |= EntryFlags::lr_seed;
        m_entries[ref.value()].flags &= ~EntryFlags::lr_reentered;
    }

    void mark_lr_reentered(EntryRef ref) noexcept
    {
        m_entries[ref.value()].flags |= EntryFlags::lr_reentered;
    }

    void end_lr_head(EntryRef best) noexcept
    {
        m_entries[best.value()].flags &= ~(EntryFlags::lr_seed | EntryFlags::lr_reentered);
        refresh_entry_round(best);
    }

    void refresh_entry_round(EntryRef ref) noexcept
    {
        if (!m_entry_round.empty()) {
            m_entry_round[ref.value()] = m_lr_round;
        }
    }

    // Records a sibling-memo invalidation threshold at pos. Allocates on first
    // use or on a new map key; callers run inside a head scope and the outer
    // recognize_into_table catch resets the table and summaries on failure.
    void note_invalidation(std::size_t position)
    {
        const auto pos =
            detail::checked_u32(position, "peglib: invalidation position exceeds 32-bit range");
        ++m_lr_round;
        if (m_entry_round.empty()) {
            m_entry_round.assign(m_entries.size(), 0);
        }
        if (!m_invalidated_from) {
            m_invalidated_from =
                std::make_unique<std::unordered_map<std::uint32_t, std::uint32_t>>();
        }
        (*m_invalidated_from)[pos] = m_lr_round;
        if (position < m_min_invalidated_pos) {
            m_min_invalidated_pos = position;
        }
    }

    void set_root_ref(EntryRef ref)
    {
        if (!ref.is_nil()) {
            check_ref(ref);
            if (status_of(m_entries[ref.value()].flags) != MatchStatus::match) {
                throw std::logic_error{"peglib: set_root_ref requires a matched entry or nil"};
            }
        }
        m_root = ref;
    }

    void push_lr_head_start(std::size_t position)
    {
        m_lr_head_starts.push_back(
            detail::checked_u32(position, "peglib: LR head position exceeds 32-bit range"));
    }

    void pop_lr_head_start() noexcept
    {
        assert(!m_lr_head_starts.empty());
        m_lr_head_starts.pop_back();
    }

    [[nodiscard]] std::size_t lr_head_count() const noexcept { return m_lr_head_starts.size(); }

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

    void open_scope(ScopeKind kind) { open_scope(kind, m_position); }
    void open_scope(ScopeKind kind, std::size_t position)
    {
        m_scopes.push(kind, position, cut_boundary());
    }
    void close_scope() { m_scopes.pop(); }
    void close_scope_noexcept() noexcept { m_scopes.pop_noexcept(); }

    [[nodiscard]] std::uint32_t body_item_count() const noexcept
    {
        return m_scratch.open_rule_count() == 0
                   ? 0u
                   : static_cast<std::uint32_t>(m_scratch.size() -
                                                m_scratch.frames().back().scratch_begin);
    }

    void set_scratch_item(std::uint32_t relative_index, BodyItem item)
    {
        m_scratch.set_item(relative_index, item);
    }

    void cut()
    {
        m_scopes.apply_cut(true, cut_boundary());
        maybe_sweep_memo();
    }
    [[nodiscard]] bool cut_active() const noexcept { return m_scopes.cut_active(cut_boundary()); }
    [[nodiscard]] bool cut_here() const noexcept { return m_scopes.cut_here(cut_boundary()); }

    void iteration_matched(std::size_t end)
    {
        m_scopes.iteration_matched(end);
        m_position = end;
        maybe_sweep_memo();
    }

    [[nodiscard]] std::size_t lowest_reach() const noexcept
    {
        const std::size_t base = m_scopes.lowest_reach(m_position);
        if (m_lr_head_starts.empty()) {
            return base;
        }
        const auto it = std::min_element(m_lr_head_starts.begin(), m_lr_head_starts.end());
        return std::min(base, static_cast<std::size_t>(*it));
    }

    std::size_t sweep_memo_below_floor()
    {
        const std::size_t floor = lowest_reach();
        std::vector<EntryRef> protected_refs;
        protected_refs.reserve(m_scratch.open_rule_count() + 1);
        if (!m_root.is_nil()) {
            protected_refs.push_back(m_root);
        }
        for (const ScratchStack::Frame& frame : m_scratch.frames()) {
            protected_refs.push_back(frame.entry);
        }
        const BodyItem* scratch_items = m_scratch.data();
        for (std::uint32_t i = 0; i < m_scratch.size(); ++i) {
            if (scratch_items[i].kind() == BodyItemKind::child) {
                protected_refs.push_back(scratch_items[i].child_ref());
            }
        }
        std::sort(protected_refs.begin(), protected_refs.end());
        protected_refs.erase(std::unique(protected_refs.begin(), protected_refs.end()),
                             protected_refs.end());

        const Offset threshold = floor >= max_recognition_offset
                                     ? std::numeric_limits<Offset>::max()
                                     : static_cast<Offset>(floor);
        const std::size_t removed = m_memo.unlink_below(threshold, m_entries, protected_refs);
        m_swept_memo_links = m_memo.size();
        return removed;
    }

    void unlink_from_memo(EntryRef ref)
    {
        if (ref.is_nil() || static_cast<std::size_t>(ref.value()) >= m_entries.size()) {
            return;
        }
        if (!has_flag(m_entries[ref.value()].flags, EntryFlags::memo_linked)) {
            return;
        }
        m_memo.unlink(ref, m_entries);
        if (m_swept_memo_links > m_memo.size()) {
            m_swept_memo_links = m_memo.size();
        }
    }

    void clear_memo() noexcept
    {
        m_memo.clear(m_entries);
        m_entries.clear();
        m_body.clear();
        m_scratch.clear();
        m_scopes.clear();
        m_lr_head_starts.clear();
        m_entry_round.clear();
        m_invalidated_from.reset();
        m_min_invalidated_pos = npos;
        m_lr_round = 0;
        m_root = EntryRef::nil();
        m_swept_memo_links = 0;
    }

    RecognitionTable seal(EntryRef root) &&;

    [[nodiscard]] bool invariants_hold() const
    {
        if (!m_memo.invariants_hold(m_entries) ||
            (!m_entry_round.empty() && m_entry_round.size() != m_entries.size())) {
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
            if (status == MatchStatus::evaluating) {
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
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    EntryRef append_entry(RuleId rule, Offset begin, EntryFlags flags)
    {
        if (m_entries.size() >= max_recognition_offset) {
            throw std::length_error{"peglib: entry storage exceeds 32-bit capacity"};
        }
        m_entries.push_back(RecognitionEntry{begin, begin, 0, 0, EntryRef::nil(), rule, flags});
        const EntryRef ref{static_cast<std::size_t>(m_entries.size() - 1)};
        if (!m_entry_round.empty()) {
            try {
                m_entry_round.push_back(m_lr_round);
            } catch (...) {
                m_entries.pop_back();
                throw;
            }
        }
        return ref;
    }

    void rollback_appended_entry(EntryRef ref) noexcept
    {
        assert(!m_entries.empty() && ref.value() == m_entries.size() - 1);
        (void)ref;
        m_entries.pop_back();
        if (!m_entry_round.empty()) {
            m_entry_round.pop_back();
        }
    }

    [[nodiscard]] bool stale_memo_entry(EntryRef ref, std::size_t position) const noexcept
    {
        if (!m_invalidated_from || m_invalidated_from->empty() ||
            position < m_min_invalidated_pos) {
            return false;
        }
        const RecognitionEntry& e = m_entries[ref.value()];
        if (status_of(e.flags) == MatchStatus::evaluating ||
            has_flag(e.flags, EntryFlags::lr_seed)) {
            return false;
        }
        const auto it = m_invalidated_from->find(e.source_begin);
        if (it == m_invalidated_from->end()) {
            return false;
        }
        const std::uint32_t round = m_entry_round.empty() ? 0 : m_entry_round[ref.value()];
        return round < it->second;
    }

    void maybe_sweep_memo()
    {
        if (m_memo.size() >= 2 * m_swept_memo_links + 64) {
            sweep_memo_below_floor();
        }
    }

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
    std::vector<std::uint32_t> m_lr_head_starts;
    std::vector<std::uint32_t> m_entry_round;
    std::unique_ptr<std::unordered_map<std::uint32_t, std::uint32_t>> m_invalidated_from;
    std::size_t m_min_invalidated_pos = npos;
    std::uint32_t m_lr_round = 0;
    EntryRef m_root = EntryRef::nil();
    std::size_t m_position = 0;
    std::size_t m_swept_memo_links = 0;
};

static_assert(sizeof(RecognitionTable::Mark) == sizeof(std::size_t) + 2 * sizeof(std::uint32_t));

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

    void cut()
    {
        table->cut();
        if constexpr (requires { input->rec_release_before(std::size_t{}); }) {
            input->rec_release_before(table->lowest_reach());
        }
    }
    [[nodiscard]] bool cut_active() const noexcept { return table->cut_active(); }
    [[nodiscard]] bool cut_here() const noexcept { return table->cut_here(); }

    [[nodiscard]] std::size_t position() const noexcept { return input->mark(); }
    void set_position(std::size_t pos)
    {
        input->reset(pos);
        table->set_position(pos);
    }
    void reset(std::size_t pos) { set_position(pos); }
    void next()
    {
        input->next();
        table->set_position(input->mark());
    }
    void open_scope(ScopeKind kind) { table->open_scope(kind, input->mark()); }
    void close_scope() { table->close_scope(); }
    void iteration_matched(std::size_t end)
    {
        const std::size_t before = table->memo_buckets().size();
        table->iteration_matched(end);
        input->reset(end);
        if (table->memo_buckets().size() < before) {
            if constexpr (requires { input->rec_release_before(std::size_t{}); }) {
                input->rec_release_before(table->lowest_reach());
            }
        }
    }
    [[nodiscard]] std::size_t lowest_reach() const noexcept { return table->lowest_reach(); }
};

} // namespace peg

#include "peglib/recognition_table_seal.h"
