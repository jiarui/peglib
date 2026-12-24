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
#include <utility>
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

    // Exposed for diagnostics/tests: the element type itself is only EntryRef.
    [[nodiscard]] const EntryRef* bucket_heads() const noexcept
    {
        return m_buckets.empty() ? nullptr : m_buckets.data();
    }

    [[nodiscard]] static bool valid_bucket_count(std::size_t count) noexcept
    {
        return count >= 4 && (count & (count - 1)) == 0;
    }

    [[nodiscard]] static std::size_t
    hash_key(RuleId rule, std::uint32_t position, SkipMode skip) noexcept
    {
        auto h = static_cast<std::uint64_t>(rule.value());
        h ^= static_cast<std::uint64_t>(position) + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        h ^= skip == SkipMode::skip ? 0xd6e8feb86659fd93ull : 0xa5a3564e27f8862bull;
        h ^= h >> 30;
        h *= 0xbf58476d1ce4e5b9ull;
        h ^= h >> 27;
        h *= 0x94d049bb133111ebull;
        h ^= h >> 31;
        return static_cast<std::size_t>(h);
    }

    [[nodiscard]] static std::size_t bucket_index_for(RuleId rule,
                                                      std::uint32_t position,
                                                      SkipMode skip,
                                                      std::size_t bucket_count) noexcept
    {
        assert(valid_bucket_count(bucket_count));
        return hash_key(rule, position, skip) & (bucket_count - 1);
    }

    [[nodiscard]] EntryRef find(RuleId rule,
                                std::uint32_t position,
                                SkipMode skip,
                                const EntryStorage& entries) const noexcept
    {
        if (m_buckets.empty()) {
            return EntryRef::nil();
        }
        const std::size_t b = bucket_index_for(rule, position, skip, m_buckets.size());
        EntryRef current = m_buckets[b];
        std::size_t steps = 0;
        while (!current.is_nil()) {
            const std::size_t index = current.value();
            if (index >= entries.size() || ++steps > entries.size()) {
                assert(false && "MemoBuckets chain out of bounds or cyclic");
                return EntryRef::nil();
            }
            const RecognitionEntry& entry = entries[index];
            if (entry.rule == rule && entry.source_begin == position &&
                skip_of(entry.flags) == skip) {
                return current;
            }
            current = entry.memo_next;
        }
        return EntryRef::nil();
    }

    // Links an unlinked entry at the head of its key's bucket. Duplicate live
    // keys are rejected rather than creating ambiguous memo answers.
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
        if (!find(entry.rule, entry.source_begin, skip_of(entry.flags), entries).is_nil()) {
            throw std::logic_error{"peglib: duplicate memo key"};
        }

        if (m_buckets.empty()) {
            allocate_buckets(16);
        } else if (m_size + 1 > m_buckets.size() - m_buckets.size() / 4) {
            rehash(m_buckets.size() * 2, entries);
        }

        const std::size_t b = bucket_index_for(
            entry.rule, entry.source_begin, skip_of(entry.flags), m_buckets.size());
        entry.memo_next = m_buckets[b];
        m_buckets[b] = ref;
        entry.flags |= EntryFlags::memo_linked | EntryFlags::memo_pinned;
        ++m_size;
    }

    // Unlinks without touching entries_, body ranges or answers. Cut sweeps use
    // this to drop unreachable bucket links; entries and bodies stay allocated.
    void unlink(EntryRef ref, EntryStorage& entries)
    {
        check_ref(ref, entries);
        RecognitionEntry& entry = entries[ref.value()];
        if (!has_flag(entry.flags, EntryFlags::memo_linked)) {
            throw std::logic_error{"peglib: MemoBuckets::unlink on unlinked entry"};
        }

        const std::size_t b = bucket_index_for(
            entry.rule, entry.source_begin, skip_of(entry.flags), m_buckets.size());
        EntryRef current = m_buckets[b];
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

        if (previous.is_nil()) {
            m_buckets[b] = entry.memo_next;
        } else {
            entries[previous.value()].memo_next = entry.memo_next;
        }
        entry.memo_next = EntryRef::nil();
        entry.flags &= ~(EntryFlags::memo_linked | EntryFlags::memo_pinned);
        --m_size;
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

        // Allocation happens before any link mutation; relinking itself is
        // noexcept, so rehash has the strong exception guarantee.
        std::vector<EntryRef> next_buckets(bucket_count, EntryRef::nil());
        for (EntryRef head : m_buckets) {
            EntryRef current = head;
            while (!current.is_nil()) {
                RecognitionEntry& entry = entries[current.value()];
                EntryRef following = entry.memo_next;
                const std::size_t b = bucket_index_for(
                    entry.rule, entry.source_begin, skip_of(entry.flags), bucket_count);
                entry.memo_next = next_buckets[b];
                next_buckets[b] = current;
                current = following;
            }
        }
        m_buckets.swap(next_buckets);
    }

    // Single-pass removal of bucket links for published entries with
    // source_begin < floor. protected_sorted must be sorted and contain no
    // duplicates (binary searched by EntryRef). Entries still being evaluated
    // and lr_seed entries are always kept. Allocation-free and noexcept: only
    // chain links, memo_next and link flags are touched; entry answers and
    // bodies stay intact. Returns the number of links removed.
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
                    return removed; // corrupt index: stop rather than walk out of bounds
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
                    entry.flags &= ~(EntryFlags::memo_linked | EntryFlags::memo_pinned);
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
            if (has_flag(entry.flags, EntryFlags::memo_linked)) {
                entry.flags &= ~(EntryFlags::memo_linked | EntryFlags::memo_pinned);
            }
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
                    bucket_index_for(
                        entry.rule, entry.source_begin, skip_of(entry.flags), m_buckets.size()) !=
                        b) {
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
            const bool pinned = has_flag(entry.flags, EntryFlags::memo_pinned);
            if (linked != (seen[i] != 0) || (pinned && !linked) ||
                (!linked && !entry.memo_next.is_nil())) {
                return false;
            }
        }
        return true;
    }

private:
    static SkipMode skip_of(EntryFlags flags) noexcept
    {
        return has_flag(flags, EntryFlags::skip) ? SkipMode::skip : SkipMode::no_skip;
    }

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

    void allocate_buckets(std::size_t count) { m_buckets.assign(count, EntryRef::nil()); }

    std::vector<EntryRef> m_buckets;
    std::size_t m_size = 0;
};

} // namespace peg
