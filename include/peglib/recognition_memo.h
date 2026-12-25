// Packrat hash buckets for RecognitionTable. Buckets contain only EntryRef
// heads; collision chains and all memo keys/answers live in RecognitionEntry
// (memo_next, rule, source_begin, flags, source_end and body range).
#pragma once

#include "peglib/recognition_entry.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace peg
{

class MemoBuckets
{
public:
    explicit MemoBuckets(std::size_t initial_bucket_count = 0)
    {
        if (initial_bucket_count != 0) {
            validate_bucket_count(initial_bucket_count);
            m_buckets.assign(initial_bucket_count, EntryRef::nil());
        }
    }

    MemoBuckets(const MemoBuckets&) = delete;
    MemoBuckets& operator=(const MemoBuckets&) = delete;
    MemoBuckets(MemoBuckets&&) noexcept = default;
    MemoBuckets& operator=(MemoBuckets&&) noexcept = default;
    ~MemoBuckets() = default;

    [[nodiscard]] std::size_t bucket_count() const noexcept { return m_buckets.size(); }
    [[nodiscard]] std::size_t size() const noexcept { return m_size; }
    [[nodiscard]] bool empty() const noexcept { return m_size == 0; }

    [[nodiscard]] const EntryRef* bucket_heads() const noexcept
    {
        return m_buckets.empty() ? nullptr : m_buckets.data();
    }

    [[nodiscard]] static bool valid_bucket_count(std::size_t count) noexcept
    {
        return count >= 4 && (count & (count - 1)) == 0;
    }

    [[nodiscard]] static std::size_t hash_key(RuleId rule, std::uint32_t position) noexcept
    {
        auto h = static_cast<std::uint64_t>(rule.value());
        h ^= static_cast<std::uint64_t>(position) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= 0xa5a3564e27f8862bull;
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ull;
        h ^= h >> 27;
        h *= 0x94d049bb133111ebull;
        h ^= h >> 31;
        return static_cast<std::size_t>(h);
    }

    [[nodiscard]] static std::size_t bucket_index_for(RuleId rule,
                                                      std::uint32_t position,
                                                      std::size_t bucket_count) noexcept
    {
        assert(valid_bucket_count(bucket_count));
        return hash_key(rule, position) & (bucket_count - 1);
    }

    [[nodiscard]] EntryRef
    find(RuleId rule, std::uint32_t position, const EntryStorage& entries) const noexcept
    {
        if (m_buckets.empty()) {
            return EntryRef::nil();
        }
        const std::size_t b = bucket_index_for(rule, position, m_buckets.size());
        EntryRef current = m_buckets[b];
        std::size_t steps = 0;
        while (!current.is_nil()) {
            const std::size_t index = current.value();
            if (index >= entries.size() || ++steps > entries.size()) {
                assert(false && "MemoBuckets chain out of bounds or cyclic");
                return EntryRef::nil();
            }
            const RecognitionEntry& entry = entries[index];
            if (entry.rule == rule && entry.source_begin == position) {
                return current;
            }
            current = entry.memo_next;
        }
        return EntryRef::nil();
    }

    void link(EntryRef ref, EntryStorage& entries)
    {
        check_ref(ref, entries);
        RecognitionEntry& entry = entries[ref.value()];
        if (has_flag(entry.flags, EntryFlags::memo_linked)) {
            throw std::logic_error{"peglib: MemoBuckets::link on already linked entry"};
        }
        if (!entry.memo_next.is_nil()) {
            throw std::logic_error{"peglib: unlinked entry has non-nil memo_next"};
        }
        if (!find(entry.rule, entry.source_begin, entries).is_nil()) {
            throw std::logic_error{"peglib: duplicate memo key"};
        }

        if (m_buckets.empty()) {
            allocate_buckets(16);
        } else if (m_size + 1 > m_buckets.size() - m_buckets.size() / 4) {
            rehash(m_buckets.size() * 2, entries);
        }

        const std::size_t b =
            bucket_index_for(entry.rule, entry.source_begin, m_buckets.size());
        entry.memo_next = m_buckets[b];
        m_buckets[b] = ref;
        entry.flags |= EntryFlags::memo_linked;
        ++m_size;
    }

    void unlink(EntryRef ref, EntryStorage& entries)
    {
        check_ref(ref, entries);
        RecognitionEntry& entry = entries[ref.value()];
        if (!has_flag(entry.flags, EntryFlags::memo_linked)) {
            throw std::logic_error{"peglib: MemoBuckets::unlink on unlinked entry"};
        }

        const std::size_t b =
            bucket_index_for(entry.rule, entry.source_begin, m_buckets.size());
        const EntryRef previous = find_predecessor(ref, m_buckets[b], entries);
        if (previous.is_nil()) {
            m_buckets[b] = entry.memo_next;
        } else {
            entries[previous.value()].memo_next = entry.memo_next;
        }
        entry.memo_next = EntryRef::nil();
        entry.flags &= ~EntryFlags::memo_linked;
        --m_size;
    }

    // Atomically replaces the linked entry old_ref with the unlinked entry
    // new_ref in place in its bucket chain. All checks and the predecessor walk
    // finish before any link is modified; the splice itself is noexcept and
    // allocation-free. memo_linked and lr_seed move from old to new; m_size is
    // unchanged and old's answer/body/memo_next become an ordinary unlinked entry.
    void replace(EntryRef old_ref, EntryRef new_ref, EntryStorage& entries)
    {
        check_ref(old_ref, entries);
        check_ref(new_ref, entries);
        if (old_ref == new_ref) {
            throw std::logic_error{"peglib: MemoBuckets::replace requires distinct entries"};
        }
        const RecognitionEntry& old_entry = entries[old_ref.value()];
        const RecognitionEntry& new_entry = entries[new_ref.value()];
        if (!has_flag(old_entry.flags, EntryFlags::memo_linked)) {
            throw std::logic_error{"peglib: MemoBuckets::replace old entry is not memo-linked"};
        }
        if (has_flag(new_entry.flags, EntryFlags::memo_linked) ||
            !new_entry.memo_next.is_nil()) {
            throw std::logic_error{"peglib: MemoBuckets::replace new entry is already linked"};
        }
        if (old_entry.rule != new_entry.rule ||
            old_entry.source_begin != new_entry.source_begin) {
            throw std::invalid_argument{"peglib: MemoBuckets::replace key mismatch"};
        }
        const MatchStatus new_status = status_of(new_entry.flags);
        if (new_status != MatchStatus::match && new_status != MatchStatus::abort) {
            throw std::logic_error{"peglib: MemoBuckets::replace new entry must be match or abort"};
        }

        const std::size_t b =
            bucket_index_for(old_entry.rule, old_entry.source_begin, m_buckets.size());
        const EntryRef previous = find_predecessor(old_ref, m_buckets[b], entries);
        replace_linked(old_ref, new_ref, b, previous, entries);
    }

    void rehash(std::size_t bucket_count, EntryStorage& entries)
    {
        validate_bucket_count(bucket_count);
        const std::size_t max_load = bucket_count - bucket_count / 4;
        if (m_size > max_load) {
            throw std::invalid_argument{"peglib: rehash target would exceed load factor"};
        }
        if (bucket_count == m_buckets.size()) {
            return;
        }

        std::vector<EntryRef> next_buckets(bucket_count, EntryRef::nil());
        for (EntryRef head : m_buckets) {
            EntryRef current = head;
            while (!current.is_nil()) {
                RecognitionEntry& entry = entries[current.value()];
                EntryRef following = entry.memo_next;
                const std::size_t b =
                    bucket_index_for(entry.rule, entry.source_begin, bucket_count);
                entry.memo_next = next_buckets[b];
                next_buckets[b] = current;
                current = following;
            }
        }
        m_buckets.swap(next_buckets);
    }

    std::size_t unlink_below(Offset floor,
                             EntryStorage& entries,
                             const std::vector<EntryRef>& protected_sorted) noexcept
    {
        std::size_t removed = 0;
        if (m_buckets.empty() || m_size == 0) {
            return 0;
        }
        const auto is_protected = [&](EntryRef ref) noexcept {
            return std::binary_search(protected_sorted.begin(), protected_sorted.end(), ref);
        };
        for (EntryRef& head : m_buckets) {
            EntryRef current = head;
            EntryRef previous = EntryRef::nil();
            while (!current.is_nil()) {
                if (current.value() >= entries.size()) {
                    return removed;
                }
                RecognitionEntry& entry = entries[current.value()];
                const EntryRef next = entry.memo_next;
                const bool drop = entry.source_begin < floor &&
                                  status_of(entry.flags) != MatchStatus::evaluating &&
                                  !has_flag(entry.flags, EntryFlags::lr_seed) &&
                                  !is_protected(current);
                if (drop) {
                    if (previous.is_nil()) {
                        head = next;
                    } else {
                        entries[previous.value()].memo_next = next;
                    }
                    entry.memo_next = EntryRef::nil();
                    entry.flags &= ~EntryFlags::memo_linked;
                    --m_size;
                    ++removed;
                } else {
                    previous = current;
                }
                current = next;
            }
        }
        return removed;
    }

    void clear(EntryStorage& entries) noexcept
    {
        for (RecognitionEntry& entry : entries) {
            entry.flags &= ~(EntryFlags::memo_linked | EntryFlags::lr_seed);
            entry.memo_next = EntryRef::nil();
        }
        std::vector<EntryRef>{}.swap(m_buckets);
        m_size = 0;
    }

    [[nodiscard]] bool invariants_hold(const EntryStorage& entries) const
    {
        if (m_buckets.empty()) {
            return m_size == 0;
        }
        if (!valid_bucket_count(m_buckets.size()) || m_size > m_buckets.size()) {
            return false;
        }

        std::vector<std::uint8_t> seen(entries.size(), 0);
        std::size_t linked_count = 0;
        for (std::size_t b = 0; b < m_buckets.size(); ++b) {
            EntryRef current = m_buckets[b];
            std::size_t steps = 0;
            while (!current.is_nil()) {
                const std::size_t index = current.value();
                if (index >= entries.size() || seen[index] != 0 || ++steps > entries.size()) {
                    return false;
                }
                seen[index] = 1;
                ++linked_count;
                const RecognitionEntry& entry = entries[index];
                if (!has_flag(entry.flags, EntryFlags::memo_linked) ||
                    bucket_index_for(entry.rule, entry.source_begin, m_buckets.size()) != b) {
                    return false;
                }
                if (!entry.memo_next.is_nil() && entry.memo_next.value() >= entries.size()) {
                    return false;
                }
                current = entry.memo_next;
            }
        }

        if (linked_count != m_size) {
            return false;
        }
        for (std::size_t i = 0; i < entries.size(); ++i) {
            const RecognitionEntry& entry = entries[i];
            const bool linked = has_flag(entry.flags, EntryFlags::memo_linked);
            if (linked != (seen[i] != 0) ||
                (!linked && (!entry.memo_next.is_nil() ||
                             has_flag(entry.flags, EntryFlags::lr_seed)))) {
                return false;
            }
        }
        return true;
    }

private:
    static void validate_bucket_count(std::size_t count)
    {
        if (!valid_bucket_count(count)) {
            throw std::invalid_argument{"peglib: memo bucket count must be a power of two >= 4"};
        }
    }

    static void check_ref(EntryRef ref, const EntryStorage& entries)
    {
        if (ref.is_nil() || static_cast<std::size_t>(ref.value()) >= entries.size()) {
            throw std::out_of_range{"peglib: EntryRef out of range"};
        }
    }

    static EntryRef find_predecessor(EntryRef ref,
                                     EntryRef head,
                                     const EntryStorage& entries)
    {
        EntryRef current = head;
        EntryRef previous = EntryRef::nil();
        std::size_t steps = 0;
        while (!current.is_nil() && current != ref) {
            if (current.value() >= entries.size() || ++steps > entries.size()) {
                throw std::logic_error{"peglib: corrupt memo chain"};
            }
            previous = current;
            current = entries[current.value()].memo_next;
        }
        if (current != ref) {
            throw std::logic_error{"peglib: linked entry missing from its memo bucket"};
        }
        return previous;
    }

    void replace_linked(EntryRef old_ref,
                        EntryRef new_ref,
                        std::size_t b,
                        EntryRef previous,
                        EntryStorage& entries) noexcept
    {
        RecognitionEntry& old_entry = entries[old_ref.value()];
        RecognitionEntry& new_entry = entries[new_ref.value()];
        const EntryRef next = old_entry.memo_next;
        if (previous.is_nil()) {
            m_buckets[b] = new_ref;
        } else {
            entries[previous.value()].memo_next = new_ref;
        }
        new_entry.memo_next = next;
        if (has_flag(old_entry.flags, EntryFlags::lr_seed)) {
            new_entry.flags |= EntryFlags::lr_seed;
        } else {
            new_entry.flags &= ~EntryFlags::lr_seed;
        }
        new_entry.flags |= EntryFlags::memo_linked;
        old_entry.memo_next = EntryRef::nil();
        old_entry.flags &= ~(EntryFlags::memo_linked | EntryFlags::lr_seed);
    }

    void allocate_buckets(std::size_t count) { m_buckets.assign(count, EntryRef::nil()); }

    std::vector<EntryRef> m_buckets;
    std::size_t m_size = 0;
};

} // namespace peg
