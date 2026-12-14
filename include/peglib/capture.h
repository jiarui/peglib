// Experimental capture-based recognition for parse_ast_capture().
// Captures are lightweight, index-linked records. Failed branches rewind the
// record stream; the final stream is folded without materializing TreeNodes.
#pragma once
#include "peglib/expr.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace peg::detail
{

inline constexpr std::uint32_t no_capture = std::numeric_limits<std::uint32_t>::max();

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
    [[nodiscard]] std::size_t mark() const noexcept { return m_records.size(); }
    void rewind(std::size_t mark) { m_records.resize(mark); }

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
        if (parent_record.first_child == no_capture) {
            parent_record.first_child = child;
        } else {
            m_records[parent_record.last_child].next_sibling = child;
        }
        parent_record.last_child = child;
        ++parent_record.child_count;
    }

    std::uint32_t share(std::uint32_t index)
    {
        assert(index < m_records.size());
        if (m_records.size() >= no_capture) {
            throw std::length_error{"peglib: too many captures"};
        }
        // A seed occurrence needs its own sibling link; its children stay shared.
        const auto record = m_records[index];
        m_records.push_back(record);
        m_records.back().next_sibling = no_capture;
        return static_cast<std::uint32_t>(m_records.size() - 1);
    }

    void finish(std::uint32_t index, std::size_t end) { m_records[index].end = end; }
    void set_tag(std::uint32_t index, std::uint32_t tag) { m_records[index].tag = tag; }
    void set_winner(std::uint32_t index, std::size_t winner) { m_records[index].alt_winner = winner; }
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
    std::vector<CaptureRecord> m_records;
};

class CaptureView
{
public:
    CaptureView(const CaptureLog& log, std::uint32_t index)
        : start{log.record(index).start}, end{log.record(index).end},
          alt_winner{log.record(index).alt_winner}, tag{log.record(index).tag},
          flags{log.record(index).flags}, children{log, index}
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
    std::size_t end;
    CaptureRuleState* next;
};

template<class Ctx>
struct CaptureContext
{
    explicit CaptureContext(Ctx& input_) : input{&input_} {}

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

template<class G, class Tag, bool Skip, class Ctx>
CaptureResult capture_rule(CaptureContext<Ctx>& ctx)
{
    if constexpr (Tag::template has_recover<G>()) {
        throw std::logic_error{"peglib: parse_ast_capture does not support recovery yet"};
    }
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    const auto log_mark = ctx.log.mark();
    const auto& lr_identity = rule_entity<G, Tag, Ctx, Skip>();
    const auto& ordinary = lr_identity;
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
        input.reset(active->end);
        auto result = active->result;
        if (result.capture != no_capture) {
            result.capture = ctx.log.share(result.capture);
        }
        return result;
    }

    typename Ctx::LRFrame frame{.rule = &lr_identity,
                                .pos = start,
                                .last_pos = start,
                                .is_head = false,
                                .next = input.lr_top(),
                                .working = {},
                                .history = {}};
    frame.cut_depth = static_cast<std::uint32_t>(input.cut_depth());
    CaptureRuleState<Ctx> state{.frame = &frame,
                                .result = {},
                                .end = start,
                                .next = ctx.rules};
    const std::uint32_t quiet = input.open_rule(frame.quiet_call);
    input.lr_push(&frame);
    ctx.rules = &state;
    {
        const ScopeGuard pop_frame{[&ctx, &input, &frame, &state, quiet] {
            ctx.rules = state.next;
            input.restore_quiet(quiet);
            input.lr_pop(&frame);
        }};
        using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
        static const Body body = bind_expr<G, Skip>(Tag::template body<G>());
        while (true) {
            input.reset(start);
            const auto attempt_mark = ctx.log.mark();
            frame.working = {};
            auto attempt = capture_expr(ctx, body);
            input.merge_failure(frame.history, frame.working);
            frame.working = {};
            if (attempt.aborted) {
                state.result = attempt;
                state.end = start;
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
            frame.last_pos = end;
            state.result = attempt;
            state.end = end;
            if (!frame.is_head) {
                break;
            }
        }
        if (!state.result.success) {
            input.reset(start);
            const auto label = label_of<G, Tag>();
            if (!label.empty()) {
                input.record_failure(start,
                                     Expectation{ExpectedKind::RuleLabel,
                                                 Form::rule_label,
                                                 static_cast<std::uint32_t>(label.size()),
                                                 0,
                                                 label.data()});
            } else {
                input.record_failure(start,
                                     Expectation{ExpectedKind::RuleName,
                                                 Form::rule_name,
                                                 static_cast<std::uint32_t>(ordinary.name().size()),
                                                 0,
                                                 ordinary.name().data()});
            }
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

    const auto capture = ctx.log.open(start);
    ctx.log.set_tag(capture, ordinary.tag());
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
        ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, 0, -1,
        star<Skip, A>::template produces_node<Ctx>);
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const plus<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, 1, -1,
        plus<Skip, A>::template produces_node<Ctx>);
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const times<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, e.n,
        static_cast<std::int64_t>(e.n), times<Skip, A>::template produces_node<Ctx>);
}

template<bool Skip, class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const opt<Skip, A>& e)
{
    return capture_repeat<Skip>(
        ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, 0, 1,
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
    return capture_predicate(ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, true);
}

template<class A, class Ctx>
CaptureResult capture_expr(CaptureContext<Ctx>& ctx, const and_<A>& e)
{
    return capture_predicate(ctx, [&](CaptureContext<Ctx>& c) { return capture_expr(c, e.kid); }, false);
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
    static_assert(!requires { G::_peg_skipper; },
                  "peglib: parse_ast_capture does not support skippers yet");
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
