// Experimental capture-based recognition for parse_ast_capture().
// Captures are lightweight, index-linked records in fixed-size segments.
// Failed branches rewind records and shared sibling links; the final graph is
// folded without materializing TreeNodes.
#pragma once
#include "peglib/expr.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#if defined(PEGLIB_CAPTURE_STATS)
#include <algorithm>
#endif
#include <stdexcept>
#include <utility>
#include <vector>

namespace peg::detail
{

inline constexpr std::uint32_t no_capture = std::numeric_limits<std::uint32_t>::max();
inline constexpr std::uint32_t capture_shared = 0x80u;

struct CaptureRecord
{
    std::size_t start = 0;
    std::size_t end = 0;
    std::size_t alt_winner = static_cast<std::size_t>(-1);
    std::uint32_t tag = combinator_tag;
    std::uint32_t flags = 0;
    std::uint32_t first_child = no_capture;
    std::uint32_t last_child = no_capture;
    std::uint32_t next_sibling = no_capture;
    std::uint32_t child_count = 0;
};

#if defined(PEGLIB_CAPTURE_STATS)
struct CaptureStats
{
    std::size_t rule_evaluations = 0;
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
    std::size_t storage_allocations = 0;
    std::size_t storage_allocated_bytes = 0;
    std::size_t storage_live_bytes = 0;
    std::size_t storage_peak_bytes = 0;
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
        Iterator(const CaptureLog& log, std::uint32_t index) : m_log{&log}, m_index{index} {}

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
        const CaptureLog* m_log = nullptr;
        std::uint32_t m_index = no_capture;
    };

    CaptureChildren(const CaptureLog& log, std::uint32_t parent) : m_log{&log}, m_parent{parent} {}

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] bool empty() const { return size() == 0; }
    CaptureView operator[](std::size_t index) const;
    [[nodiscard]] Iterator begin() const;
    [[nodiscard]] Iterator end() const { return {*m_log, no_capture}; }

private:
    const CaptureLog* m_log;
    std::uint32_t m_parent;
};

class CaptureLog
{
public:
#if defined(PEGLIB_CAPTURE_STATS)
    enum class Counter
    {
        rule_evaluation,
        lr_attempt,
        growth_round,
        seed_hit
    };

    explicit CaptureLog(CaptureStats* stats = nullptr)
        : m_stats{stats}, m_undo{UndoAllocator{stats}}, m_records{RecordAllocator{stats}}
    {}

    void note(Counter counter)
    {
        if (m_stats == nullptr) {
            return;
        }
        switch (counter) {
        case Counter::rule_evaluation:
            ++m_stats->rule_evaluations;
            break;
        case Counter::lr_attempt:
            ++m_stats->lr_attempts;
            break;
        case Counter::growth_round:
            ++m_stats->accepted_growth_rounds;
            break;
        case Counter::seed_hit:
            ++m_stats->seed_hits;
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
        if (m_records.size() >= no_capture) {
            throw std::length_error{"peglib: too many captures"};
        }
        m_records.emplace_back();
        m_records.back().start = start;
        return static_cast<std::uint32_t>(m_records.size() - 1);
    }

    void add_child(std::uint32_t parent, std::uint32_t child)
    {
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

    std::uint32_t share(std::uint32_t index)
    {
        assert(index < m_records.size());
#if defined(PEGLIB_CAPTURE_STATS)
        if (m_stats != nullptr) {
            ++m_stats->shared_roots;
        }
#endif
        m_records[index].flags |= capture_shared;
        return index;
    }

    void finish(std::uint32_t index, std::size_t end) { m_records[index].end = end; }
    void set_tag(std::uint32_t index, std::uint32_t tag) { m_records[index].tag = tag; }
    void set_winner(std::uint32_t index, std::size_t winner)
    {
        m_records[index].alt_winner = winner;
    }
    void add_flags(std::uint32_t index, std::uint32_t flags) { m_records[index].flags |= flags; }
    [[nodiscard]] bool has_recovery(std::uint32_t index) const
    {
        return (m_records[index].flags & node_has_recovery) != 0;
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
    CaptureView(const CaptureLog& log, std::uint32_t index)
        : start{log.record(index).start}, end{log.record(index).end},
          alt_winner{log.record(index).alt_winner}, tag{log.record(index).tag},
          flags{log.record(index).flags &
                (node_recovered | node_has_recovery | node_diagnostic_only)},
          children{log, index}
    {}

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

inline CaptureView CaptureLog::view(std::uint32_t index) const
{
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
struct CaptureContext
{
#if defined(PEGLIB_CAPTURE_STATS)
    explicit CaptureContext(Ctx& input_, CaptureStats* stats = nullptr) : input{&input_}, log{stats}
    {}
#else
    explicit CaptureContext(Ctx& input_) : input{&input_} {}
#endif

    Ctx* input;
    CaptureLog log;
    CaptureRuleState<Ctx>* rules = nullptr;
};

template<class Ctx, class E>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const E& e)
{
    static_assert(!E::template produces_node<Ctx>,
                  "peglib: this value leaf has no capture adapter");
    auto result = e.parse(*ctx.input);
    return {result.success, no_capture, result.aborted};
}

template<class Ctx, class E>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const tok_t<E>& e)
{
    const std::size_t start = ctx.input->mark();
    auto result = e.inner.parse(*ctx.input);
    if (!result.success) {
        return {false, no_capture, result.aborted};
    }
    const auto capture = ctx.log.open(start);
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
    const auto capture = ctx.log.open(start);
    ctx.log.finish(capture, ctx.input->mark());
    return {true, capture};
}

template<class Ctx, class F>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const matcher_t<F>& e)
{
    const std::size_t start = ctx.input->mark();
    std::optional<Span> consumed = e.f(*ctx.input, Span{start, start});
    if (!consumed) {
        return {};
    }
    ctx.input->reset(consumed->end);
    const auto capture = ctx.log.open(start);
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
void record_capture_failure(CaptureContext<Ctx>& ctx, std::size_t start)
{
    auto& input = *ctx.input;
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
    const auto& ordinary = rule_entity<G, Tag, Ctx, Skip>();
    input.record_failure(start,
                         Expectation{ExpectedKind::RuleName,
                                     Form::rule_name,
                                     static_cast<std::uint32_t>(ordinary.name().size()),
                                     0,
                                     ordinary.name().data()});
}

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult finish_capture_rule(CaptureContext<Ctx>& ctx, std::size_t start, CaptureResult result)
{
    auto& input = *ctx.input;
    const auto capture = ctx.log.open(start);
    ctx.log.set_tag(capture, rule_entity<G, Tag, Ctx, Skip>().tag());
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
        if constexpr (Body::template produces_node<Ctx>) {
            ctx.log.add_child(capture, result.capture);
        } else if (ctx.log.has_recovery(result.capture)) {
            ctx.log.add_child(capture, result.capture);
        }
    }
    return {true, capture};
}

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_loop_rule(CaptureContext<Ctx>& ctx)
{
    if constexpr (Tag::template has_recover<G>()) {
        throw std::logic_error{"peglib: parse_ast_capture does not support recovery yet"};
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureLog::Counter::rule_evaluation);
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
    if constexpr (Body::template produces_node<Ctx>) {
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
    }
    return result;
}

template<class G, class Tail, bool Skip, class Base, class Ctx>
CaptureResult capture_loop_body(CaptureContext<Ctx>& ctx,
                                const alt<bound_rule<G, Tail, Skip>, Base>& body,
                                std::size_t start,
                                bool seed)
{
    using Body = alt<bound_rule<G, Tail, Skip>, Base>;
    auto& input = *ctx.input;
    input.init_cut(Ctx::Scope::alt);
    const ScopeGuard close_scope{[&input] { input.remove_cut(); }};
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
CaptureResult capture_rule(CaptureContext<Ctx>& ctx)
{
    if constexpr (Tag::template has_recover<G>()) {
        throw std::logic_error{"peglib: parse_ast_capture does not support recovery yet"};
    }
#if defined(PEGLIB_CAPTURE_STATS)
    ctx.log.note(CaptureLog::Counter::rule_evaluation);
#endif
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    const auto log_mark = ctx.log.mark();
    const auto& lr_identity = rule_entity<G, Tag, Ctx, Skip>();
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    constexpr bool has_loop = capture_lr_plan<G, Tag, Skip, Body>::value;
    for (auto* active = ctx.rules; active != nullptr; active = active->next) {
        auto* head = active->frame;
        if (head->rule != &lr_identity || head->pos != start) {
            continue;
        }
        if (!head->is_head) {
            head->is_head = true;
            input.lr_head(start);
        }
        input.absorb(head->history);
        input.reset(head->last_pos);
#if defined(PEGLIB_CAPTURE_STATS)
        ctx.log.note(CaptureLog::Counter::seed_hit);
#endif
        auto result = active->result;
        if (result.capture != no_capture) {
            result.capture = ctx.log.share(result.capture);
        }
        return result;
    }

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
    {
        const ScopeGuard pop_frame{[&ctx, &input, &frame, &state, quiet] {
            ctx.rules = state.next;
            input.restore_quiet(quiet);
            input.lr_pop(&frame);
        }};
        static const Body body = bind_expr<G, Skip>(Tag::template body<G>());
        bool seed = true;
        while (true) {
            input.reset(start);
#if defined(PEGLIB_CAPTURE_STATS)
            ctx.log.note(CaptureLog::Counter::lr_attempt);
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
                ctx.log.note(CaptureLog::Counter::growth_round);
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
            if constexpr (E::template produces_node<Ctx>) {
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
    if constexpr (seq<Skip, A...>::template produces_node<Ctx>) {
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

template<std::size_t I = 0, class... A, class Ctx>
CaptureResult capture_alt(CaptureContext<Ctx>& ctx, const alt<A...>& e, std::size_t start)
{
    if constexpr (I == sizeof...(A)) {
        return {};
    } else {
        const auto log_mark = ctx.log.mark();
        auto result = capture_expr(ctx, get<I>(e.kids));
        if (result.success) {
            if constexpr (alt<A...>::template produces_node<Ctx>) {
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
            }
            return result;
        }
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

template<class... A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const alt<A...>& e)
{
    ctx.input->init_cut(Ctx::Scope::alt);
    const ScopeGuard close_scope{[&input = *ctx.input] { input.remove_cut(); }};
    return capture_alt(ctx, e, ctx.input->mark());
}

template<bool Skip, class Ctx, class Child>
CaptureResult capture_repeat(CaptureContext<Ctx>& ctx,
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
        auto result = child(ctx);
        if (!result.success) {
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

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const star<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx,
        [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); },
        0,
        -1,
        star<Skip, A>::template produces_node<Ctx>);
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const plus<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx,
        [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); },
        1,
        -1,
        plus<Skip, A>::template produces_node<Ctx>);
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const times<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx,
        [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); },
        e.n,
        static_cast<std::int64_t>(e.n),
        times<Skip, A>::template produces_node<Ctx>);
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const opt<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx,
        [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); },
        0,
        1,
        opt<Skip, A>::template produces_node<Ctx>);
}

template<class Ctx, class Child>
CaptureResult capture_predicate(CaptureContext<Ctx>& ctx, Child&& child, bool negate)
{
    auto& input = *ctx.input;
    input.init_cut(Ctx::Scope::pred);
    const ScopeGuard close_scope{[&input] { input.remove_cut(); }};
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
    return capture_predicate(
        ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, true);
}

template<class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const and_<A>& e)
{
    return capture_predicate(
        ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, false);
}

template<class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const commit<A>& e)
{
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
