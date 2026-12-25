// Scope stack for alternation, repetition, optional, predicate, attempt and
// commit state on RecognitionTable. Mirrors Context's reach/floor/cut rules
// with checked 32-bit offsets; table cut/eviction policy lives in RecognitionTable.
#pragma once

#include "peglib/recognition_entry.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <vector>

namespace peg
{

enum class ScopeKind : std::uint8_t
{
    alt,
    rep,
    bounded,
    pred,
    attempt,
    commit
};

struct ScopeRecord
{
    Offset start = 0;
    Offset floor = 0;
    bool cut = false;
    ScopeKind scope = ScopeKind::alt;
    bool armed_at_entry = false;

    [[nodiscard]] constexpr Offset reach() const noexcept
    {
        const bool commits =
            scope == ScopeKind::alt || scope == ScopeKind::rep || scope == ScopeKind::commit;
        return cut && commits ? std::numeric_limits<Offset>::max() : start;
    }
};

static_assert(sizeof(ScopeRecord) == 12);

class ScopeStack
{
public:
    [[nodiscard]] std::size_t depth() const noexcept { return m_records.size(); }
    [[nodiscard]] bool empty() const noexcept { return m_records.empty(); }

    [[nodiscard]] const ScopeRecord& top() const
    {
        if (m_records.empty()) {
            throw std::logic_error{"peglib: ScopeStack::top on empty stack"};
        }
        return m_records.back();
    }

    [[nodiscard]] const ScopeRecord& at(std::size_t index) const
    {
        if (index >= m_records.size()) {
            throw std::out_of_range{"peglib: ScopeStack index out of range"};
        }
        return m_records[index];
    }

    // boundary is the enclosing rule's entry scope depth (0 only when the
    // caller deliberately means the whole stack). Cut query/mutation methods
    // below take boundary explicitly for the same reason; on a
    // RecognitionTable use table.cut_active()/cut_here()/cut() which pass the
    // innermost open rule's entry depth automatically.
    void push(ScopeKind scope, std::size_t start, std::size_t boundary)
    {
        if (boundary > m_records.size()) {
            throw std::logic_error{"peglib: scope boundary exceeds scope depth"};
        }
        const Offset start_offset =
            detail::checked_u32(start, "peglib: scope offset exceeds 32-bit range");
        const bool armed = cut_active(boundary);
        const Offset floor = m_records.empty() ? start_offset : m_records.back().floor;
        m_records.push_back(ScopeRecord{start_offset, floor, false, scope, armed});
    }

    void pop()
    {
        if (m_records.empty()) {
            throw std::logic_error{"peglib: ScopeStack::pop on empty stack"};
        }
        m_records.pop_back();
    }

    // Guard cleanup path: caller guarantees depth() > 0.
    void pop_noexcept() noexcept
    {
        assert(!m_records.empty());
        m_records.pop_back();
    }

    // Used by rewind(Mark). Surviving outer records keep cut/floor updates made
    // since the mark: committed cut decisions intentionally outlive a branch
    // failure, while records opened after the mark are removed.
    void rewind_to(std::size_t depth)
    {
        if (depth > m_records.size()) {
            throw std::logic_error{"peglib: cannot rewind ScopeStack to a larger depth"};
        }
        m_records.resize(depth);
    }

    [[nodiscard]] bool cut_active(std::size_t boundary) const noexcept
    {
        if (boundary > m_records.size()) {
            boundary = m_records.size();
        }
        for (std::size_t i = m_records.size(); i-- > boundary;) {
            const ScopeKind kind = m_records[i].scope;
            if (kind == ScopeKind::attempt || kind == ScopeKind::pred) {
                return false;
            }
            if (kind == ScopeKind::commit) {
                return m_records[i].cut;
            }
        }
        return false;
    }

    [[nodiscard]] bool cut_here(std::size_t boundary) const noexcept
    {
        return !m_records.empty() && cut_active(boundary) && !m_records.back().armed_at_entry;
    }

    // Arms or disarms the nearest visible commit region at or above boundary
    // (the innermost open rule's scope depth at entry).
    void apply_cut(bool active, std::size_t boundary)
    {
        if (boundary > m_records.size()) {
            throw std::logic_error{"peglib: cut boundary exceeds scope depth"};
        }
        for (std::size_t i = m_records.size(); i-- > boundary;) {
            const ScopeKind kind = m_records[i].scope;
            if (kind == ScopeKind::attempt || kind == ScopeKind::pred) {
                return;
            }
            if (kind != ScopeKind::commit) {
                continue;
            }
            m_records[i].cut = active;
            if (active) {
                for (std::size_t j = i + 1; j < m_records.size(); ++j) {
                    if (m_records[j].scope == ScopeKind::alt ||
                        m_records[j].scope == ScopeKind::rep) {
                        m_records[j].cut = true;
                    }
                }
            }
            for (std::size_t j = i; j < m_records.size(); ++j) {
                m_records[j].floor = j == 0
                                         ? m_records[j].reach()
                                         : std::min(m_records[j - 1].floor, m_records[j].reach());
            }
            return;
        }
    }

    void iteration_matched(std::size_t end)
    {
        if (m_records.empty()) {
            throw std::logic_error{"peglib: iteration_matched outside repetition scope"};
        }
        const Offset end_offset =
            detail::checked_u32(end, "peglib: iteration offset exceeds 32-bit range");
        ScopeRecord& record = m_records.back();
        record.start = end_offset;
        record.floor = m_records.size() == 1
                           ? record.reach()
                           : std::min(m_records[m_records.size() - 2].floor, record.reach());
    }

    [[nodiscard]] std::size_t lowest_reach(std::size_t current_position) const noexcept
    {
        if (m_records.empty()) {
            return current_position;
        }
        const Offset floor = m_records.back().floor;
        return floor == std::numeric_limits<Offset>::max() ? current_position : floor;
    }

    void clear() noexcept { m_records.clear(); }

    [[nodiscard]] const std::vector<ScopeRecord>& records() const noexcept { return m_records; }

private:
    std::vector<ScopeRecord> m_records;
};

} // namespace peg
