// Context: the parse state, the node arena, and the rule entity
// (packrat memo + left-recursion seed/grow + cut + recovery).
//
//   Context<CharT, UserData> : position, input, memo, LR stack, cut stack,
//                              diagnostics, user data
//   TreeNode                 : parse tree node, immutable once published to
//                              the memo (DESIGN.md I3 / I4)
//   detail::RuleEntity<Ctx>  : one per (grammar, rule, Context type, skip
//                              mode); its body holder is the only virtual
//                              call boundary
//
// The engine of the previous API, ported behind compile-time grammars. What
// changed on purpose:
//   - every Context stack (LR frames, cut records) is unwound by ScopeGuard,
//     so an exception leaving a parse leaves the Context consistent and
//     reusable (I5);
//   - each rule match owns its node; nothing rewrites a memoized node (I4);
//   - cut-driven memo eviction keeps the entries of rules that are being
//     evaluated, and sweeps lazily. v1 dropped those entries at once, which
//     truncated the growth loop of a left-recursive rule whose body led to a
//     cut (DESIGN.md 4.5), and charged every cut a pass over the memo;
//   - a rule that nothing re-entered while its body ran runs its body once
//     (v1 ran every rule's body twice, see RuleEntity::grow);
//   - whether a joint skips is not Context state but the type of the bound
//     expression (expr.h, the skip mode): a rule's entity is per mode, so
//     run_skipper has no flag to consult and no reentrancy guard to keep, and
//     a rule's match depends on nothing but the rule and the position
//     (DESIGN.md I8).
#pragma once
#include "peglib/diagnostic.h"
#include "peglib/input.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace peg
{

struct TreeNode;

namespace detail
{

struct ParseResult
{
    bool success = false;
    TreeNode* node = nullptr;

    [[nodiscard]] explicit operator bool() const noexcept { return success; }
};

template<class Ctx>
struct IBody;

template<class Ctx>
class RuleEntity;

// RAII cleanup for parser internals (LR frames, cut records, skipper state).
template<class FuncType>
class ScopeGuard
{
public:
    explicit ScopeGuard(FuncType f) : m_cleanup{std::move(f)} {}
    ~ScopeGuard() { m_cleanup(); }

    ScopeGuard(const ScopeGuard&) = delete;
    ScopeGuard& operator=(const ScopeGuard&) = delete;

private:
    FuncType m_cleanup;
};

template<class FuncType>
ScopeGuard(FuncType) -> ScopeGuard<FuncType>;

// Placeholder for the user data member of a Context without user data.
struct Empty
{};

// The rule-name registry: rule numbers index into it. One mutex guards both
// the registry and the names; it is only taken when a rule entity is created
// (once per program) or a name is looked up (introspection only).
//
// Parameters and locals of a non-template function end in an underscore
// (`name_`): under MSVC /W4 a plain one that hides a global object of the
// including translation unit is C4459, an error under /WX. MSVC reports
// nothing of the kind for templates, so those keep plain names.
inline std::mutex& rule_names_mutex()
{
    static std::mutex mtx_;
    return mtx_;
}
inline std::vector<std::string_view>& rule_names()
{
    static std::vector<std::string_view> names_;
    return names_;
}

// Rule numbers are handed out sequentially as they are asked for. Returns
// the new number and remembers the name behind it.
inline std::uint32_t register_rule(std::string_view name_)
{
    const std::scoped_lock lock_{rule_names_mutex()};
    auto& names_ = rule_names();
    names_.push_back(name_);
    return static_cast<std::uint32_t>(names_.size() - 1);
}

// The rule number of the rule `Tag`: one per rule. It is handed out when the
// rule's first entity is built, and every later one (the entity for another
// Context type, or the one for the other skip mode, expr.h) takes the same.
template<class Tag>
std::uint32_t rule_number()
{
    static const std::uint32_t number_ = register_rule(Tag::name);
    return number_;
}

} // namespace detail

// Tag of every node built by a combinator (sequence, alternation, repetition,
// value leaves). Rule nodes carry their rule's number instead.
inline constexpr std::uint32_t combinator_tag = 0xFFFFFFFFu;

// TreeNode::flags
inline constexpr std::uint32_t node_recovered = 1;

struct TreeNode
{
    std::uint32_t tag = combinator_tag; // rule number, or combinator_tag
    std::uint32_t flags = 0;            // bit 0: node_recovered
    std::size_t start = 0;
    std::size_t end = 0;
    std::vector<TreeNode*> children;
    std::size_t alt_winner = static_cast<std::size_t>(-1); // alternation nodes only

    [[nodiscard]] bool recovered() const noexcept { return (flags & node_recovered) != 0; }
};

// Name of the rule that builds nodes with this tag. `tag_` must be a rule
// number (not combinator_tag).
[[nodiscard]] inline std::string_view rule_name(std::uint32_t tag_)
{
    const std::scoped_lock lock_{detail::rule_names_mutex()};
    const auto& names_ = detail::rule_names();
    assert(tag_ < names_.size() && "rule_name: not a rule tag");
    return tag_ < names_.size() ? names_[tag_] : std::string_view{};
}

template<class CharT, class UserData = void>
class Context
{
public:
    using value_type = CharT;
    using char_type = CharT;
    using user_type = UserData;
    using TreeNode = peg::TreeNode;
    using Entity = detail::RuleEntity<Context>;

    // -----------------------------------------------------------------------
    // Lifetime.
    //
    // (1) From a contiguous range (lvalue): stores a non-owning SpanSource
    //     pointing into `t`. The caller must keep the input alive for the
    //     Context's lifetime. Rvalues are refused: binding to a temporary
    //     would dangle silently.
    //
    // (2) From a FileSource rvalue: takes ownership (moved into a
    //     FileSourceSource adapter). No lifetime obligation on the caller.
    // -----------------------------------------------------------------------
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
    explicit Context(FileSource<C, PageSize>&& fs)
        : m_input{std::make_unique<FileSourceSource<C, PageSize>>(std::move(fs))},
          m_fast_data{nullptr}, m_input_size{m_input->size()}
    {}

    template<class C, std::size_t PageSize, class U = UserData>
        requires(std::same_as<C, CharT> && std::same_as<U, UserData>)
    Context(FileSource<C, PageSize>&& fs, U user) : Context(std::move(fs))
    {
        m_user = std::move(user);
    }

    // Move is allowed (e.g. from from_file); copy is not - copying mid-parse
    // would duplicate memo entries keyed by raw RuleEntity* and silently
    // corrupt furthest-error state.
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) noexcept = default;
    Context& operator=(Context&&) noexcept = default;

    // Immutable record of a successful (or recovered) match. Pure structure.
    //
    // Lifetime: TreeNode is owned by the Context's arena (m_node_arena); every
    // other reference - children, the packrat memo, the tree returned by
    // parse_tree() - is a NON-OWNING observer valid for the Context's
    // lifetime. The returned tree must not outlive its Context.
    struct RuleState
    {
        // End position of the cached result (genuinely part of the cached
        // ANSWER: a recovered result ends at the resync position, not
        // derivable from anything else).
        std::size_t last_pos = 0;
        detail::ParseResult cached;
        // True while the rule is being evaluated at this position: from the
        // moment its LR frame is pushed until its match returns. Cut eviction
        // and clear_siblings_at leave such an entry alone (a left-recursive
        // rule grows from its own live entry), and a re-entry is left
        // recursion exactly when it finds this flag. A flag on the entry
        // rather than a scan of the LR stack: that scan cost the nesting
        // depth per eviction.
        bool in_progress = false;
    };

    // Transient left-recursion control state, one per rule currently on the
    // call stack at a position. Stores NO parse answers (those live in the
    // memo); `last_pos` is the grow-loop progress marker. Lifetime is the C++
    // call - pushed at first-time entry, popped on return (ScopeGuard, so an
    // exception pops it too); zero heap allocation.
    struct LRFrame
    {
        const Entity* rule;
        std::size_t pos;
        std::size_t last_pos;
        bool is_head;
        LRFrame* next;
    };

    struct CutRecord
    {
        std::size_t pos;
        bool cut;
    };

    // -----------------------------------------------------------------------
    // Position
    // -----------------------------------------------------------------------

    [[nodiscard]] std::size_t input_size() const noexcept { return m_input_size; }
    [[nodiscard]] std::size_t mark() const noexcept { return m_position; }
    [[nodiscard]] bool ended() const noexcept { return m_position >= m_input_size; }

    // Element access. Uses the contiguous cache when available (zero virtual
    // dispatch); falls back to the virtual at() for paged sources.
    [[nodiscard]] value_type current() const
    {
        assert(m_position < m_input_size && "current() past end of input");
        if (m_fast_data) {
            return m_fast_data[m_position];
        }
        return m_input->at(m_position);
    }
    [[nodiscard]] value_type at(std::size_t offset) const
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
        // Upper bound enforced. The lower bound is NOT: after a cut, memo data
        // for earlier positions may have been released, but it is still valid
        // to rewind there and re-parse.
        assert(pos <= m_input_size && "reset past end of input");
        m_position = pos;
    }

    // The text of a match. Character-level grammars only (token payloads are
    // read with at()).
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

    // Data the grammar author attached to the Context, reachable from
    // actions and match-time predicates.
    [[nodiscard]] std::conditional_t<std::is_void_v<UserData>, detail::Empty, UserData>&
    user() noexcept
    {
        static_assert(!std::is_void_v<UserData>,
                      "peglib: this Context was created without user data; construct it as "
                      "Context ctx{input, my_state}");
        return m_user;
    }

    // -----------------------------------------------------------------------
    // Node arena
    // -----------------------------------------------------------------------

    // Allocate a fresh TreeNode owned by this Context's arena. The node lives
    // until the Context is destroyed (no per-node free - a monotonic pool).
    // On a failed branch the node simply becomes unreachable garbage in the
    // arena, which is correctness-neutral.
    [[nodiscard]] TreeNode* make_node() { return &m_node_arena.emplace_back(); }

    // How many nodes the Context has allocated so far: one per rule match
    // and per expression with a non-void result, the nodes of backtracked
    // matches included (they stay in the arena). What a parse cost in
    // memory; the benchmark harness (test/perf) reports it.
    [[nodiscard]] std::size_t node_count() const noexcept { return m_node_arena.size(); }

    // -----------------------------------------------------------------------
    // Packrat memo: (position -> rule entity -> RuleState)
    // -----------------------------------------------------------------------

    // Look up (rule, pos). `fresh` is true when no entry existed: the caller
    // is the first evaluator and must plant a seed. `state` is the memo
    // entry itself, not a copy: whatever the caller writes into it is the
    // memoized answer, and a rule growing from its own entry is never out of
    // step with it. The reference stays valid for the whole rule application
    // (node-based maps keep their entries across rehashing, and eviction and
    // clear_siblings_at never erase an entry that is in progress).
    struct MemoHit
    {
        bool fresh;
        RuleState& state;
    };
    [[nodiscard]] MemoHit rule_state(const Entity* rule, std::size_t pos)
    {
        auto& records = m_mem.try_emplace(pos).first->second;
        auto [iter, inserted] = records.emplace(rule, RuleState{});
        return MemoHit{inserted, iter->second};
    }

    // Drop every memo entry. The parse entry does this whenever an exception
    // leaves a rule: a growth loop cut short leaves partially-grown seeds in
    // the memo, which later parses must not see (I5). Only call it between
    // parses: while a rule is being evaluated, its match holds a reference
    // into the memo (MemoHit::state).
    void clear_memo()
    {
        m_mem.clear();
        m_swept = 0;
        reset_cut_floor();
    }

    // -----------------------------------------------------------------------
    // Left-recursion invocation stack + active-head index (transient)
    // -----------------------------------------------------------------------

    // Frame positions never decrease from the bottom of the stack to the top
    // (a rule's body only ever reads at or after the rule's own start).
    void lr_push(LRFrame* frame) noexcept
    {
        frame->next = m_lr_stack;
        m_lr_stack = frame;
    }

    [[nodiscard]] LRFrame* lr_top() noexcept { return m_lr_stack; }
    [[nodiscard]] const LRFrame* lr_top() const noexcept { return m_lr_stack; }

    void lr_pop(LRFrame* frame) noexcept
    {
        assert(m_lr_stack == frame && "lr_pop out of order");
        assert((!frame->next || frame->next->pos <= frame->pos) &&
               "LR frame positions must not decrease up the stack");
        m_lr_stack = frame->next;
    }

    // Is `rule` already being evaluated at `pos`? Scans the LR stack. True =>
    // this application is (directly or indirectly) left-recursive.
    // (Introspection: the engine itself reads a rule's own entry for this,
    // RuleState::in_progress, which costs nothing.)
    [[nodiscard]] bool lr_in_progress(const Entity* rule, std::size_t pos) const noexcept
    {
        for (const LRFrame* f = m_lr_stack; f != nullptr; f = f->next) {
            if (f->pos == pos && f->rule == rule) {
                return true;
            }
        }
        return false;
    }

    // Clear every memo entry at `pos` except `keep` AND except any rule
    // currently on the LR stack at `pos`. Called by a head's growth loop at
    // the start of each growth iteration so sibling (involved) rules are
    // re-evaluated against the head's freshly-grown seed instead of returning
    // a frozen result.
    void clear_siblings_at(std::size_t pos, const Entity* keep)
    {
        auto memos = m_mem.find(pos);
        if (memos == m_mem.end()) {
            return;
        }
        std::erase_if(memos->second, [keep](const auto& item) {
            return item.first != keep && !item.second.in_progress;
        });
    }

    // -----------------------------------------------------------------------
    // Cut
    // -----------------------------------------------------------------------

    // Set the current scope's cut flag. No-op when the cut stack is empty (a
    // cut appearing outside any alternation/repetition/predicate scope has
    // no scope to commit to - the flag is dropped).
    void cut(bool c) noexcept
    {
        if (m_cut.empty()) {
            return;
        }
        m_cut.back().cut = c;
        m_cut.back().pos = m_position;
    }

    [[nodiscard]] bool cut() const noexcept { return m_cut.empty() ? false : m_cut.back().cut; }

    void init_cut() { m_cut.emplace_back(m_position, false); }

    // Close the innermost cut scope. If the scope is committed, the memo
    // entries below the cut position are dead for the rest of it: nothing in
    // the scope can backtrack to them any more. An enclosing choice still
    // can (its branch may fail after this scope closed), and a rule applied
    // there again matches the same, whether it is parsed again or found in
    // the memo. So the entries are released lazily (evict_before); the input
    // pages before the cut are released at once.
    void remove_cut()
    {
        if (cut()) {
            evict_before(m_cut.back().pos);
        }
        m_cut.pop_back();
    }

    [[nodiscard]] std::size_t cut_depth() const noexcept { return m_cut.size(); }

    // The parse entry (grammar.h, run_rule) calls this: in a new parse no
    // position is dead yet, whatever an earlier parse on this Context cut.
    void reset_cut_floor() noexcept { m_cut_floor = npos; }

    // -----------------------------------------------------------------------
    // Auto-skip. The skipper fires between adjacent sequence children and
    // between repetition iterations; nowhere else. The parse entry installs
    // the grammar's skipper rule (PEG_SKIPPER). Whether a joint fires is
    // settled when the grammar is bound (the skip mode, expr.h): on, and off
    // below lexeme(e). The Context keeps no state for it.
    // -----------------------------------------------------------------------
    void run_skipper()
    {
        // The skipper's own entity is bound to skip nothing (grammar.h,
        // skipper_of), so none of its joints can call it again.
        if (m_skipper != nullptr) {
            m_skipper->match(*this);
        }
    }

    void set_skipper(const Entity* s) noexcept { m_skipper = s; }
    [[nodiscard]] bool has_skipper() const noexcept { return m_skipper != nullptr; }

    // -----------------------------------------------------------------------
    // Error tracking: furthest-failure position + expected set
    // -----------------------------------------------------------------------

    using expected_set = ExpectedSet;

    // Furthest-wins / same-position-accumulates / earlier-ignored.
    void record_failure(std::size_t pos, ExpectedItem item)
    {
        if (!m_has_error || pos > m_furthest_failure_pos) {
            m_furthest_failure_pos = pos;
            m_expected.clear();
            m_expected.insert(std::move(item));
            m_has_error = true;
        } else if (pos == m_furthest_failure_pos) {
            m_expected.insert(std::move(item));
        }
    }

    // Lazy variant: the ExpectedItem is produced by `producer` ONLY if `pos`
    // is furthest-or-tied (i.e. it would actually be retained). Under
    // ordered-choice backtracking, leaf failures happen at every non-matching
    // branch but only the ones at the furthest position are kept - so the
    // escaped display string is never built for a discarded failure.
    template<class Producer>
        requires std::invocable<Producer&> &&
                 std::convertible_to<std::invoke_result_t<Producer&>, ExpectedItem>
    void record_failure_lazy(std::size_t pos, Producer producer)
    {
        if (!m_has_error || pos > m_furthest_failure_pos) {
            m_furthest_failure_pos = pos;
            m_expected.clear();
            m_expected.insert(producer());
            m_has_error = true;
        } else if (pos == m_furthest_failure_pos) {
            m_expected.insert(producer());
        }
        // pos < furthest: producer never invoked - string never built.
    }

    [[nodiscard]] std::size_t furthest_failure_pos() const noexcept
    {
        return m_furthest_failure_pos;
    }
    [[nodiscard]] const expected_set& expected() const noexcept { return m_expected; }
    [[nodiscard]] bool has_error() const noexcept { return m_has_error; }

    // Move the error out as a Diagnostic. After this call, has_error() is false.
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

    // -----------------------------------------------------------------------
    // Multi-diagnostic accumulator (parallel to the furthest-failure path
    // above). Recovery reports one diagnostic per resync, so a parser can
    // report many errors per file.
    // -----------------------------------------------------------------------

    void record_diagnostic(Diagnostic diag) { m_diagnostics.push_back(std::move(diag)); }

    [[nodiscard]] const std::vector<Diagnostic>& diagnostics() const noexcept
    {
        return m_diagnostics;
    }
    [[nodiscard]] std::vector<Diagnostic> take_diagnostics()
    {
        return std::exchange(m_diagnostics, std::vector<Diagnostic>{});
    }

private:
    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    // A committed cut closed at `cut_pos`: the memo entries at positions
    // below it are dead. Let the input release the pages before it, and
    // sweep the memo only when it pays: a sweep costs a pass over every
    // entry, and cuts come with every statement of a real grammar, so one
    // pass per cut made a deep parse cost its nesting depth at every cut
    // (DESIGN.md 4.5). Sweeping when the memo has doubled since the last
    // sweep keeps the total sweeping proportional to the memo traffic and
    // the memo within twice its live size.
    //
    // Entries of rules that are being evaluated stay, whatever their
    // position (the entry's in_progress flag, RuleState). A left-recursive
    // rule reads its own memo entry back as the seed it grows from, and a
    // rule in the same cycle returns its live seed from the memo; without
    // those entries the growth loop stops early or restarts from a failure
    // seed.
    void evict_before(std::size_t cut_pos)
    {
        m_input->release_before(cut_pos);
        if (cut_pos < m_cut_floor) {
            m_cut_floor = cut_pos;
        }
        if (m_mem.size() < 2 * m_swept + sweep_slack) {
            return;
        }
        std::erase_if(m_mem, [this](auto& item) {
            auto& [pos, records] = item;
            if (pos >= m_cut_floor) {
                return false;
            }
            std::erase_if(records, [](const auto& entry) { return !entry.second.in_progress; });
            return records.empty();
        });
        m_swept = m_mem.size();
    }

    static constexpr std::size_t sweep_slack = 64;

    std::unique_ptr<InputSourceBase<CharT>> m_input;
    const CharT* m_fast_data;
    std::size_t m_position = 0;
    std::size_t m_input_size = 0;
    // Node arena: owns every TreeNode for this parse's lifetime. A deque
    // gives stable element addresses across growth and frees all nodes on
    // Context destruction with no per-node deallocation.
    std::deque<TreeNode> m_node_arena;
    // Packrat memo. Two-level, keyed by (position -> rule*). Both layers are
    // hash maps; the two-level shape (not a single flat (pos, rule) map) is
    // deliberate: clear_siblings_at and cut eviction must iterate every rule
    // AT a given position, which a flat map would turn into a full-table scan.
    std::unordered_map<std::size_t, std::unordered_map<const Entity*, RuleState>> m_mem;
    std::vector<CutRecord> m_cut;

    LRFrame* m_lr_stack = nullptr;

    // Cut eviction bookkeeping: the lowest committed cut position of the
    // current parse (npos: none), and the memo's size after the last sweep.
    std::size_t m_cut_floor = npos;
    std::size_t m_swept = 0;

    std::size_t m_furthest_failure_pos = 0;
    expected_set m_expected;
    bool m_has_error = false;

    std::vector<Diagnostic> m_diagnostics;

    const Entity* m_skipper = nullptr;

    std::conditional_t<std::is_void_v<UserData>, detail::Empty, UserData> m_user;
};

// Deduction: the element type comes from the input. With a second argument
// it is the user data type; without one there is none (Context<CharT, void>).
template<class Range>
Context(Range&) -> Context<std::ranges::range_value_t<Range>, void>;
template<class Range, class U>
Context(Range&, U) -> Context<std::ranges::range_value_t<Range>, U>;
template<class C, std::size_t PageSize>
Context(FileSource<C, PageSize>&&) -> Context<C, void>;
template<class C, std::size_t PageSize, class U>
Context(FileSource<C, PageSize>&&, U) -> Context<C, U>;

// Context over a file, opened by FileSource (page size in elements).
template<class CharT, std::size_t PageSize = 4096>
auto from_file(const std::string& path)
{
    return Context<CharT>(FileSource<CharT, PageSize>(path));
}
template<class CharT, std::size_t PageSize = 4096, class U>
auto from_file(const std::string& path, U&& user)
{
    return Context<CharT, U>(FileSource<CharT, PageSize>(path), std::forward<U>(user));
}

namespace detail
{

// The body holder: the only virtual call boundary of the engine. Holds the
// (bound) body expression by value.
template<class Ctx>
struct IBody
{
    virtual ~IBody() = default;
    virtual ParseResult parse(Ctx& context) const = 0;
};

template<class E, class Ctx>
struct Body final : IBody<Ctx>
{
    explicit Body(E e) : m_e{std::move(e)} {}
    ParseResult parse(Ctx& context) const override { return m_e.parse(context); }

private:
    E m_e;
};

// One rule of one grammar, for one Context type. Identity (the address) is
// the memo key and the seed-grow anchor, so a RuleEntity is never copied.
template<class Ctx>
class RuleEntity
{
public:
    using TreeNode = peg::TreeNode;

    // `body` is the grammar-bound body expression. `produces_node` says
    // whether the body's result type is non-void (I3): then the rule node's
    // single child is the body's node, otherwise the rule node has none.
    // `tag` is the rule's number (detail::rule_number), the same for every
    // entity the rule has.
    template<class E>
    RuleEntity(std::string_view name,
               std::string_view label,
               const RecoverSpec* recover,
               bool produces_node,
               std::uint32_t tag,
               E body)
        : m_name{name}, m_label{label}, m_recover{recover}, m_produces_node{produces_node},
          m_tag{tag}, m_body{std::make_unique<Body<E, Ctx>>(std::move(body))}
    {
        // Fallback for a predicate spec that was converted to plain
        // RecoverSpec and so lost its element type: a spec kept in its own
        // type (PEG_RECOVER does) was already rejected at compile time.
        if (m_recover != nullptr && m_recover->kind() == RecoverSpec::Kind::predicate &&
            m_recover->element_key() != type_key<typename Ctx::value_type>()) {
            throw std::logic_error(
                "peglib: recover_predicate on rule '" + std::string{name} +
                "': the predicate's element type is not the Context's element type");
        }
    }

    RuleEntity(const RuleEntity&) = delete;
    RuleEntity& operator=(const RuleEntity&) = delete;

    [[nodiscard]] std::uint32_t tag() const noexcept { return m_tag; }
    [[nodiscard]] std::string_view name() const noexcept { return m_name; }
    [[nodiscard]] bool produces_node() const noexcept { return m_produces_node; }

    // Rule application at ctx.mark(): memo lookup, left-recursive re-entry,
    // or a first-time evaluation with seed and growth.
    ParseResult match(Ctx& ctx) const;

private:
    // What a recovery diagnostic calls the rule: the spec's label, else the
    // rule's PEG_LABEL, else the rule's name.
    [[nodiscard]] std::string recovery_label() const
    {
        const std::string_view text = !m_recover->label().empty()
                                          ? std::string_view{m_recover->label()}
                                      : !m_label.empty() ? m_label
                                                         : m_name;
        return std::string{text};
    }

    // Seed-grow loop (Warth section 3.2). An ordinary rule runs its body
    // once: nothing re-entered it, so a second run could only repeat the
    // first. (v1 ran every rule twice and kept the second, memo-hit-heavy
    // run.) A left-recursive head (frame.is_head) runs it again and again
    // while the match grows; each growth iteration also clears the sibling
    // memo entries at start_pos so involved partner rules in an
    // indirect/mutual cycle are re-driven against the grown seed.
    ParseResult grow(Ctx& ctx,
                     std::size_t start_pos,
                     typename Ctx::RuleState& rule_state,
                     typename Ctx::LRFrame& frame) const;

    std::string_view m_name;
    std::string_view m_label;
    const RecoverSpec* m_recover;
    bool m_produces_node;
    std::uint32_t m_tag;
    std::unique_ptr<IBody<Ctx>> m_body;
};

template<class Ctx>
detail::ParseResult RuleEntity<Ctx>::match(Ctx& ctx) const
{
    const std::size_t start_pos = ctx.mark();
    auto hit = ctx.rule_state(this, start_pos);
    auto& state = hit.state; // the memo entry, live for the whole application

    if (!hit.fresh) {
        // Memo hit. If the rule is being evaluated at start_pos this is left
        // recursion: its frame becomes the head of a growth loop, and what
        // comes back is the seed it has grown to so far - the live entry, so
        // every rule of the cycle sees each growth step as it happens.
        if (state.in_progress) {
            for (auto* f = ctx.lr_top(); f != nullptr; f = f->next) {
                if (f->pos == start_pos && f->rule == this) {
                    f->is_head = true;
                    break;
                }
            }
        }
        ctx.reset(state.last_pos);
        return state.cached;
    }

    // First-time parse: track this rule on the LR invocation stack while its
    // body evaluates, so a left-recursive self-call can be detected. The
    // guard pops the frame and lowers the entry's in_progress flag on every
    // exit, including exceptions thrown out of the body (I5).
    typename Ctx::LRFrame frame{this, start_pos, start_pos, false, ctx.lr_top()};
    ctx.lr_push(&frame);
    state.in_progress = true;
    const ScopeGuard pop_frame{[&ctx, &frame, &state] {
        state.in_progress = false;
        ctx.lr_pop(&frame);
    }};

    auto inner = grow(ctx, start_pos, state, frame);

    if (!inner.success) {
        if (!m_label.empty()) {
            ctx.record_failure(
                start_pos,
                ExpectedItem{.kind = ExpectedKind::RuleLabel, .text = std::string{m_label}});
        } else {
            ctx.record_failure(
                start_pos,
                ExpectedItem{.kind = ExpectedKind::RuleName, .text = std::string{m_name}});
        }
        // Recovery: cut-committed failures are NOT recovered, and neither is
        // a failure at the end of the input. There is nothing left to resync
        // to: the scan would stop at once and the "recovered" match would be
        // empty. v1 produced one anyway (with its diagnostic), so a rule with
        // a recovery spec inside * or + reported a false error at the end of
        // every input (DESIGN.md 4.5). Elsewhere a recovery always consumes
        // at least the element it resynced to, or the rest of the input.
        if (m_recover != nullptr && !ctx.cut() && start_pos < ctx.input_size()) {
            std::size_t scan = start_pos;
            while (scan < ctx.input_size() && !m_recover->is_sync(ctx.at(scan))) {
                ++scan;
            }
            std::size_t resume_at = (scan < ctx.input_size()) ? scan + 1 : ctx.input_size();
            ctx.reset(resume_at);
            ctx.record_diagnostic(
                Diagnostic{start_pos, {ExpectedItem{ExpectedKind::RuleLabel, recovery_label()}}});
            // A recovered match produces a marker node (I3): the rule's
            // result type is non-void, so a parent never misses a child.
            TreeNode* node = ctx.make_node();
            node->tag = m_tag;
            node->flags |= node_recovered;
            node->start = start_pos;
            node->end = resume_at;
            ParseResult recovered{true, node};
            state.cached = recovered;
            state.last_pos = resume_at;
            return recovered;
        }
        ParseResult fail{false, nullptr};
        state.cached = fail;
        return fail;
    }

    // The rule always owns its node (I4); the body's node is its single
    // child when the body produces one.
    TreeNode* node = ctx.make_node();
    node->tag = m_tag;
    node->start = start_pos;
    node->end = ctx.mark();
    if (m_produces_node && inner.node != nullptr) {
        node->children.push_back(inner.node);
    }

    ParseResult result{true, node};
    state.cached = result;
    return result;
}

template<class Ctx>
detail::ParseResult RuleEntity<Ctx>::grow(Ctx& ctx,
                                          std::size_t start_pos,
                                          typename Ctx::RuleState& rule_state,
                                          typename Ctx::LRFrame& frame) const
{
    // Plant the failure seed: a left-recursive self-call during the body
    // parse must fail (not recurse forever).
    frame.last_pos = start_pos;
    rule_state.cached = ParseResult{};
    rule_state.last_pos = start_pos;

    ParseResult best{false, nullptr};

    while (true) {
        ctx.reset(start_pos);
        if (frame.is_head && best.success) {
            ctx.clear_siblings_at(start_pos, this);
        }
        auto result = m_body->parse(ctx);
        if (!result.success) {
            break;
        }
        const std::size_t end_pos = ctx.mark();
        if (end_pos <= frame.last_pos) {
            // Fixed point. Adopt `result` only when `best` is still empty
            // (first iteration matched zero-width - empty, lookahead, or any
            // body that consumes nothing here). Otherwise keep `best`: a
            // no-progress iteration cannot improve on the longest match, and
            // may be a REGRESSED parse (shorter than `best`) - overwriting
            // `best` with it silently drops the grown suffix.
            if (!best.success) {
                best = std::move(result);
            }
            rule_state.cached = best;
            rule_state.last_pos = frame.last_pos;
            break;
        }
        frame.last_pos = end_pos;
        best = result;
        rule_state.cached = result;
        rule_state.last_pos = end_pos;
        // Only a head can grow: the match of a rule that nothing re-entered
        // is final after its first run.
        if (!frame.is_head) {
            break;
        }
    }
    ctx.reset(frame.last_pos);
    return best;
}

} // namespace detail
} // namespace peg
