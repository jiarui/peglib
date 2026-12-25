// Context: input source ownership/access, position, user data and diagnostic
// policy state. Recognition memo, LR growth and cut scopes live in
// RecognitionTable; Context holds the per-entry diagnostic summary slots
// indexed by EntryRef and the furthest-failure report.
#pragma once

#include "peglib/diagnostic.h"
#include "peglib/input_core.h"

#include <algorithm>
#include <cassert>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace peg
{

namespace detail
{

struct Empty
{};

} // namespace detail

template<class CharT, class UserData = void, class Diag = diag_full>
class Context
{
    static_assert(std::same_as<Diag, diag_full> || std::same_as<Diag, diag_single> ||
                      std::same_as<Diag, diag_none>,
                  "peglib: the diagnostic policy must be diag_full, diag_single or diag_none");

public:
    using value_type = CharT;
    using char_type = CharT;
    using user_type = UserData;
    using diagnostic_type = Diag;
    static constexpr bool full_diagnostics = std::same_as<Diag, diag_full>;
    static constexpr bool diagnostics_enabled = !std::same_as<Diag, diag_none>;

    template<class Range>
        requires std::ranges::contiguous_range<Range> &&
                     std::same_as<std::ranges::range_value_t<Range>, CharT>
    explicit Context(Range& t)
        : m_input{std::make_unique<SpanSource<CharT>>(std::span<const CharT>(t).data(),
                                                      std::span<const CharT>(t).size())},
          m_fast_data{m_input->contiguous_data()}, m_input_size{m_input->size()}
    {}

    template<class Range, class U = UserData>
        requires(std::ranges::contiguous_range<Range> &&
                 std::same_as<std::ranges::range_value_t<Range>, CharT> &&
                 std::same_as<U, UserData>)
    Context(Range& t, U user) : Context(t)
    {
        m_user = std::move(user);
    }

    template<class Range>
    Context(Range&&) = delete;

    template<class C, std::size_t PageSize>
        requires std::same_as<C, CharT>
    explicit Context(FileSource<C, PageSize>&& fs);

    template<class C, std::size_t PageSize, class U = UserData>
        requires(std::same_as<C, CharT> && std::same_as<U, UserData>)
    Context(FileSource<C, PageSize>&& fs, U user);

    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) noexcept = default;
    Context& operator=(Context&&) noexcept = default;

    struct FailureSummary
    {
        std::size_t pos = 0;
        detail::FailureSet<Diag> set;

        [[nodiscard]] bool has() const noexcept { return set.has(); }
    };

    struct DiagnosticFrame
    {
        FailureSummary working;
        DiagnosticFrame* diagnostic_next = nullptr;
    };

    [[nodiscard]] std::size_t input_size() const noexcept { return m_input_size; }
    [[nodiscard]] const value_type* contiguous_data() const noexcept { return m_fast_data; }
    [[nodiscard]] std::size_t mark() const noexcept { return m_position; }
    [[nodiscard]] bool ended() const noexcept { return m_position >= m_input_size; }

    [[nodiscard]] const value_type& current() const
    {
        assert(m_position < m_input_size && "current() past end of input");
        if (m_fast_data) {
            return m_fast_data[m_position];
        }
        return m_input->at(m_position);
    }

    [[nodiscard]] const value_type& at(std::size_t offset) const
    {
        assert(offset < m_input_size && "at() past end of input");
        if (m_fast_data) {
            return m_fast_data[offset];
        }
        return m_input->at(offset);
    }

    [[nodiscard]] const InputSourceBase<CharT>& input() const noexcept { return *m_input; }

    void next() noexcept
    {
        if (m_position < m_input_size) {
            ++m_position;
        }
    }

    void reset(std::size_t pos) noexcept
    {
        assert(pos <= m_input_size && "reset past end of input");
        m_position = pos;
    }

    [[nodiscard]] std::basic_string<CharT> slice(std::size_t offset, std::size_t count) const
        requires std::is_integral_v<CharT>
    {
        return m_input->slice(offset, count);
    }

    [[nodiscard]] std::basic_string<CharT> slice(Span sp) const
        requires std::is_integral_v<CharT>
    {
        assert(sp.end >= sp.start && "slice: end before start");
        return slice(sp.start, sp.end - sp.start);
    }

    [[nodiscard]] std::conditional_t<std::is_void_v<UserData>, detail::Empty, UserData>&
    user() noexcept
    {
        static_assert(!std::is_void_v<UserData>,
                      "peglib: this Context was created without user data; construct it as "
                      "Context ctx{input, my_state}");
        return m_user;
    }

    using expected_set = ExpectedSet;

    void quiet_failures() noexcept
    {
        if constexpr (diagnostics_enabled) {
            ++m_quiet;
        }
    }

    void unquiet_failures() noexcept
    {
        if constexpr (diagnostics_enabled) {
            --m_quiet;
        }
    }

    void begin_parse()
    {
        m_quiet = 0;
        m_has_error = false;
        m_furthest_failure_pos = 0;
        m_expected.clear();
    }

    void diagnostic_push(DiagnosticFrame* frame) noexcept
    {
        if constexpr (diagnostics_enabled) {
            frame->diagnostic_next = m_diagnostic_stack;
            m_diagnostic_stack = frame;
        }
    }

    void diagnostic_pop(DiagnosticFrame* frame) noexcept
    {
        if constexpr (diagnostics_enabled) {
            assert(m_diagnostic_stack == frame && "diagnostic_pop out of order");
            m_diagnostic_stack = frame->diagnostic_next;
        }
    }

    [[nodiscard]] std::uint32_t open_rule(bool& quiet_call) noexcept
    {
        if constexpr (diagnostics_enabled) {
            quiet_call = m_quiet != 0;
            return std::exchange(m_quiet, 0);
        } else {
            quiet_call = false;
            return 0;
        }
    }

    void restore_quiet(std::uint32_t quiet) noexcept
    {
        if constexpr (diagnostics_enabled) {
            m_quiet = quiet;
        }
    }

    void record_failure(std::size_t pos, detail::Expectation item)
    {
        if constexpr (diagnostics_enabled) {
            if (!records_failure_at(pos)) {
                return;
            }
            if (m_diagnostic_stack == nullptr) {
                report_item(pos, item);
                return;
            }
            FailureSummary& into = m_diagnostic_stack->working;
            if constexpr (full_diagnostics) {
                if (pos < into.pos) {
                    return;
                }
            }
            if (pos > into.pos) {
                into = {};
            }
            into.pos = pos;
            if constexpr (full_diagnostics) {
                into.set.value = extended(into.set.value, item);
            } else if (!into.has()) {
                into.set.value = item;
            }
        }
    }

    void record_failure(std::size_t pos, ExpectedItem item)
    {
        if constexpr (diagnostics_enabled) {
            if (!records_failure_at(pos)) {
                return;
            }
            if (m_diagnostic_stack == nullptr) {
                report_item(pos, std::move(item));
                return;
            }
            const std::string_view text{item.text};
            auto found = m_owned_text.find(text);
            if (found == m_owned_text.end()) {
                m_owned.push_back(std::move(item.text));
                const std::string* owned = &m_owned.back();
                found = m_owned_text.emplace(std::string_view{*owned}, owned).first;
            }
            record_failure(
                pos, detail::Expectation{item.kind, detail::Form::owned, 0, 0, found->second});
        }
    }

    template<class Producer>
        requires std::invocable<Producer&> &&
                 std::convertible_to<std::invoke_result_t<Producer&>, detail::Expectation>
    void record_failure_lazy(std::size_t pos, Producer producer)
    {
        if constexpr (diagnostics_enabled) {
            if (records_failure_at(pos)) {
                record_failure(pos, producer());
            }
        }
    }

    template<class Producer>
        requires std::invocable<Producer&> &&
                 std::convertible_to<std::invoke_result_t<Producer&>, ExpectedItem>
    void record_failure_lazy(std::size_t pos, Producer producer)
    {
        if constexpr (diagnostics_enabled) {
            if (records_failure_at(pos)) {
                record_failure(pos, producer());
            }
        }
    }

    void merge_failure(FailureSummary& into, const FailureSummary& from)
    {
        if constexpr (diagnostics_enabled) {
            if (!from.has() || from.pos < into.pos) {
                return;
            }
            if constexpr (full_diagnostics) {
                if (from.pos > into.pos) {
                    into = from;
                } else {
                    into.set.value = united(into.set.value, from.set.value);
                }
            } else if (from.pos > into.pos || !into.has()) {
                into = from;
            }
        }
    }

    void absorb(const FailureSummary& from)
    {
        if constexpr (diagnostics_enabled) {
            if (m_quiet != 0) {
                return;
            }
            if (m_diagnostic_stack == nullptr) {
                report_summary(from);
            } else {
                merge_failure(m_diagnostic_stack->working, from);
            }
        }
    }

    [[nodiscard]] std::size_t furthest_failure_pos() const noexcept
    {
        return m_furthest_failure_pos;
    }
    [[nodiscard]] const expected_set& expected() const noexcept { return m_expected; }
    [[nodiscard]] bool has_error() const noexcept { return m_has_error; }

    [[nodiscard]] std::optional<Diagnostic> take_error()
    {
        if (!m_has_error) {
            return std::nullopt;
        }
        Diagnostic diag{m_furthest_failure_pos, std::move(m_expected)};
        m_has_error = false;
        m_expected.clear();
        m_furthest_failure_pos = 0;
        return diag;
    }

    // Per-entry summary slots aligned with the paired RecognitionTable's
    // EntryRef indices. All bodies compile to nothing under diag_none.
    void rec_entry_opened(std::size_t idx)
    {
        if constexpr (diagnostics_enabled) {
            if (m_rec_summaries.size() <= idx) {
                m_rec_summaries.resize(idx + 1);
            }
        }
    }

    void rec_publish_summary(std::size_t idx, const FailureSummary& summary)
    {
        if constexpr (diagnostics_enabled) {
            if (m_rec_summaries.size() <= idx) {
                m_rec_summaries.resize(idx + 1);
            }
            m_rec_summaries[idx] = summary;
        }
    }

    void rec_replay_summary(std::size_t idx)
    {
        if constexpr (diagnostics_enabled) {
            if (idx < m_rec_summaries.size()) {
                absorb(m_rec_summaries[idx]);
            }
        }
    }

    void rec_reset_summaries()
    {
        if constexpr (diagnostics_enabled) {
            m_rec_summaries.clear();
            m_has_error = false;
            m_furthest_failure_pos = 0;
            m_expected.clear();
            clear_expectation_storage();
        }
    }

    void rec_release_before(std::size_t floor) { m_input->release_before(floor); }

private:
    struct Extension
    {
        const detail::ExpectSet* base = nullptr;
        detail::Expectation item;
        const detail::ExpectSet* set = nullptr;
    };

    struct FullDiagnostics
    {
        std::vector<Extension> extensions;
        std::size_t extension_count = 0;
        std::deque<std::unique_ptr<const detail::ExpectSet>> set_store;
    };

    static constexpr std::size_t extension_initial = 256;

    static std::uint64_t mix64(std::uint64_t x) noexcept
    {
        x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ULL;
        x = (x ^ (x >> 27)) * 0x94d049bb133111ebULL;
        return x ^ (x >> 31);
    }

    static std::size_t extension_hash(const detail::ExpectSet* base,
                                      const detail::Expectation& item) noexcept
    {
        const auto address = reinterpret_cast<std::uint64_t>(item.text);
        const std::uint64_t fields = (static_cast<std::uint64_t>(item.kind) << 8) ^
                                     (static_cast<std::uint64_t>(item.form) << 16) ^
                                     (static_cast<std::uint64_t>(item.n) << 24) ^
                                     (static_cast<std::uint64_t>(item.m) << 44) ^ address;
        const auto mixed = reinterpret_cast<std::uint64_t>(base);
        return static_cast<std::size_t>(mix64(fields ^ mix64(mixed)));
    }

    [[nodiscard]] const detail::ExpectSet* extended(const detail::ExpectSet* base,
                                                    const detail::Expectation& item)
    {
        if (base != nullptr && base->has(item)) {
            return base;
        }
        if (m_full.extensions.empty()) {
            m_full.extensions.resize(extension_initial);
        }
        const std::size_t mask = m_full.extensions.size() - 1;
        std::size_t slot = extension_hash(base, item) & mask;
        while (m_full.extensions[slot].set != nullptr) {
            if (m_full.extensions[slot].base == base && m_full.extensions[slot].item == item) {
                return m_full.extensions[slot].set;
            }
            slot = (slot + 1) & mask;
        }
        auto made = std::make_unique<detail::ExpectSet>();
        made->base = base;
        if (base != nullptr) {
            made->items = base->items;
        }
        made->items.insert(std::lower_bound(made->items.begin(), made->items.end(), item), item);
        made->n = static_cast<std::uint32_t>(made->items.size());
        const detail::ExpectSet* set = made.get();
        m_full.set_store.push_back(std::move(made));
        m_full.extensions[slot] = Extension{base, item, set};
        if (++m_full.extension_count * 2 > m_full.extensions.size()) {
            std::vector<Extension> bigger{m_full.extensions.size() * 2};
            for (const auto& old : m_full.extensions) {
                if (old.set == nullptr) {
                    continue;
                }
                std::size_t i = extension_hash(old.base, old.item) & (bigger.size() - 1);
                while (bigger[i].set != nullptr) {
                    i = (i + 1) & (bigger.size() - 1);
                }
                bigger[i] = old;
            }
            m_full.extensions.swap(bigger);
        }
        return set;
    }

    [[nodiscard]] const detail::ExpectSet* united(const detail::ExpectSet* a,
                                                  const detail::ExpectSet* b)
    {
        if (a == b || b == nullptr) {
            return a;
        }
        if (a == nullptr) {
            return b;
        }
        if (a->n < b->n) {
            std::swap(a, b);
        }
        for (const auto& item : b->items) {
            a = extended(a, item);
        }
        return a;
    }

    void clear_expectation_storage()
    {
        if constexpr (full_diagnostics) {
            m_full.extensions.clear();
            m_full.extension_count = 0;
            m_full.set_store.clear();
        }
        m_owned_text.clear();
        m_owned.clear();
    }

    [[nodiscard]] bool records_failure_at(std::size_t pos) const noexcept
    {
        if constexpr (!diagnostics_enabled) {
            (void)pos;
            return false;
        } else {
            if (m_quiet != 0) {
                return false;
            }
            if constexpr (full_diagnostics) {
                return true;
            } else if (m_diagnostic_stack == nullptr) {
                return !m_has_error || pos > m_furthest_failure_pos;
            } else {
                const FailureSummary& into = m_diagnostic_stack->working;
                return pos > into.pos || (pos == into.pos && !into.has());
            }
        }
    }

    void report_item(std::size_t pos, ExpectedItem item)
    {
        if constexpr (!full_diagnostics) {
            if (m_has_error && pos <= m_furthest_failure_pos) {
                return;
            }
        }
        const bool replace = !m_has_error || pos > m_furthest_failure_pos;
        if (replace) {
            m_furthest_failure_pos = pos;
            m_expected.clear();
            m_has_error = true;
        }
        if (pos == m_furthest_failure_pos) {
            m_expected.insert(std::move(item));
        }
    }

    void report_item(std::size_t pos, const detail::Expectation& item)
    {
        report_item(pos, ExpectedItem{item.kind, detail::word(item)});
    }

    void report_summary(const FailureSummary& from)
    {
        if (!from.has()) {
            return;
        }
        if constexpr (full_diagnostics) {
            const bool replace = !m_has_error || from.pos > m_furthest_failure_pos;
            if (replace) {
                m_furthest_failure_pos = from.pos;
                m_expected.clear();
                m_has_error = true;
            }
            if (from.pos == m_furthest_failure_pos) {
                for (const auto& item : from.set.value->items) {
                    m_expected.insert(ExpectedItem{item.kind, detail::word(item)});
                }
            }
        } else {
            report_item(from.pos, from.set.value);
        }
    }

    std::unique_ptr<InputSourceBase<CharT>> m_input;
    const CharT* m_fast_data = nullptr;
    std::size_t m_input_size = 0;
    std::size_t m_position = 0;

    DiagnosticFrame* m_diagnostic_stack = nullptr;
    std::size_t m_furthest_failure_pos = 0;
    expected_set m_expected;
    bool m_has_error = false;
    std::uint32_t m_quiet = 0;

    std::vector<FailureSummary> m_rec_summaries;
    [[no_unique_address]] std::conditional_t<full_diagnostics, FullDiagnostics, detail::Empty>
        m_full;
    std::list<std::string> m_owned;
    std::unordered_map<std::string_view, const std::string*> m_owned_text;
    std::conditional_t<std::is_void_v<UserData>, detail::Empty, UserData> m_user;
};

template<class Range>
Context(Range&) -> Context<std::ranges::range_value_t<Range>, void>;
template<class Range, class U>
Context(Range&, U) -> Context<std::ranges::range_value_t<Range>, U>;
template<class C, std::size_t PageSize>
Context(FileSource<C, PageSize>&&) -> Context<C, void>;
template<class C, std::size_t PageSize, class U>
Context(FileSource<C, PageSize>&&, U) -> Context<C, U>;

} // namespace peg
