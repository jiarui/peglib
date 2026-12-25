// Out-of-line RecognitionTable::seal definition, split from recognition_table.h
// to keep each header below the size budget. Included at the end of
// recognition_table.h and also safe to include directly.
#pragma once

#include "peglib/recognition_table.h"

namespace peg
{

// Entry bodies form a DAG by construction: every child reference points to a
// strictly earlier published match entry. seal uses an explicit stack to mark
// reachable entries, assigns dense refs in old-index order, then copies entries
// and contiguous bodies while remapping child EntryRefs. Only status survives
// in flags; memo/scratch/scopes/LR working state stay default-empty.
inline RecognitionTable RecognitionTable::seal(EntryRef root) &&
{
    check_ref(root);
    if (status_of(entry(root).flags) != MatchStatus::match) {
        throw std::invalid_argument{"peglib: seal requires a matched root entry"};
    }

    std::vector<EntryRef> remap(m_entries.size(), EntryRef::nil());
    std::vector<EntryRef> todo{root};
    remap[root.value()] = root;
    while (!todo.empty()) {
        const EntryRef cur = todo.back();
        todo.pop_back();
        const RecognitionEntry& e = m_entries[cur.value()];
        const std::size_t end = static_cast<std::size_t>(e.body_begin) + e.body_count;
        for (std::size_t j = e.body_begin; j < end; ++j) {
            const BodyItem& item = m_body[j];
            if (item.kind() != BodyItemKind::child) {
                continue;
            }
            const EntryRef child = item.child_ref();
            if (static_cast<std::size_t>(child.value()) >= m_entries.size()) {
                throw std::logic_error{"peglib: child EntryRef out of range during seal"};
            }
            if (remap[child.value()].is_nil()) {
                remap[child.value()] = child;
                todo.push_back(child);
            }
        }
    }

    RecognitionTable out;
    std::size_t next = 0;
    std::size_t body_total = 0;
    for (std::size_t i = 0; i < m_entries.size(); ++i) {
        if (!remap[i].is_nil()) {
            remap[i] = EntryRef{next};
            ++next;
            body_total += m_entries[i].body_count;
        }
    }
    out.m_entries.reserve(next);
    out.m_body.reserve(body_total);

    for (std::size_t i = 0; i < m_entries.size(); ++i) {
        if (remap[i].is_nil()) {
            continue;
        }
        const RecognitionEntry& src = m_entries[i];
        const ItemIndex body_begin =
            detail::checked_u32(out.m_body.size(), "peglib: sealed body index overflow");
        const EntryFlags flags = src.flags & EntryFlags::status_mask;
        out.m_entries.push_back(RecognitionEntry{src.source_begin,
                                                 src.source_end,
                                                 body_begin,
                                                 src.body_count,
                                                 EntryRef::nil(),
                                                 src.rule,
                                                 flags});
        const std::size_t first = src.body_begin;
        const std::size_t last = first + src.body_count;
        for (std::size_t j = first; j < last; ++j) {
            const BodyItem& item = m_body[j];
            if (item.kind() == BodyItemKind::child) {
                out.m_body.push_back(BodyItem::child(remap[item.child_ref().value()]));
            } else {
                out.m_body.push_back(item);
            }
        }
    }

    out.m_root = remap[root.value()];
    out.m_position = static_cast<std::size_t>(m_entries[root.value()].source_end);
    return out;
}

} // namespace peg
