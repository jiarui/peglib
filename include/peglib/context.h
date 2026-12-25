// Context: parse state, node arena, and rule entities
// (packrat memo + left-recursion seed/grow + commit/attempt + recovery).
//
//   Context<CharT, UserData, Diag> : position, input, memo, LR stack, scope
//                                    stack, diagnostics, user data
//   TreeNode                 : parse tree node, immutable once published to
//                              the memo (DESIGN.md I3 / I4)
//   detail::RuleEntity<Ctx>  : one per (grammar, rule, Context type, skip
//                              mode); its body holder is the only virtual
//                              call boundary
//
// Core contracts:
//   - ParseResult is Match, Fail, or Abort (success + aborted + node). Abort
//     is a result, never a parser-control exception. Only attempt downgrades
//     it, and a rule boundary never inherits the caller's commit region.
//   - Every scope is unwound by ScopeGuard. The scope stack computes the memo
//     and paged-input floor; commit is only one kind of record in it (I5/I9).
//   - Each rule match owns its node. Recovered subtrees propagate through
//     void rules as diagnostic-only nodes; value folds skip those nodes.
//   - A growing head publishes Abort instead of its provisional seed. A final
//     recovered success invalidates dependents of the failure seed too.
//   - Skipper application is an implicit attempt, including the leading run.
//   - Recovery diagnostics are collected from the final tree. A rule's
//     furthest-failure summary is part of its immutable memo snapshot, merged
//     into whoever asked for the rule: one pass, no diagnostic re-evaluation.
//     Quiet (!e, the skipper) is a merge barrier.
//   - LR frames separate current work from completed-round history. A public
//     entry after an LR parse drops the old memo generation; expectation sets
//     and owned texts are reclaimed with memo eviction.
#pragma once
#include "peglib/diagnostic.h"
#include "peglib/input_core.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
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
    bool aborted = false;
    TreeNode* node = nullptr;

    constexpr ParseResult() = default;
    // Keep the public leaf protocol's (success, node, aborted) positional
    // form while storing the two flags together (16 bytes on 64-bit targets).
    constexpr ParseResult(bool success_, TreeNode* node_, bool aborted_ = false)
        : success{success_}, aborted{aborted_}, node{node_}
    {}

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

inline std::vector<std::string_view>& recovery_labels()
{
    static std::vector<std::string_view> labels_;
    return labels_;
}

inline void register_recovery_label(std::uint32_t tag_, std::string_view label_)
{
    const std::scoped_lock lock_{rule_names_mutex()};
    auto& labels_ = recovery_labels();
    if (labels_.size() <= tag_) {
        labels_.resize(static_cast<std::size_t>(tag_) + 1);
    }
    labels_[tag_] = label_;
}

[[nodiscard]] inline std::string_view registered_recovery_label(std::uint32_t tag_)
{
    const std::scoped_lock lock_{rule_names_mutex()};
    const auto& labels_ = recovery_labels();
    return tag_ < labels_.size() ? labels_[tag_] : std::string_view{};
}

} // namespace detail

// Tag of every node built by a combinator (sequence, alternation, repetition,
// value leaves). Rule nodes carry their rule's number instead.
inline constexpr std::uint32_t combinator_tag = 0xFFFFFFFFu;

// TreeNode::flags: this rule recovered, the subtree carries a recovery, and
// a node present only to carry diagnostics (no value for fold), respectively.
inline constexpr std::uint32_t node_recovered = 1;
inline constexpr std::uint32_t node_has_recovery = 2;
inline constexpr std::uint32_t node_diagnostic_only = 4;

struct TreeNode
{
    std::uint32_t tag = combinator_tag; // rule number, or combinator_tag
    std::uint32_t flags = 0;            // node_recovered / node_has_recovery / node_diagnostic_only
    std::size_t start = 0;
    std::size_t end = 0;
    std::vector<TreeNode*> children;
    std::size_t alt_winner = static_cast<std::size_t>(-1); // alternation nodes only

    [[nodiscard]] bool recovered() const noexcept { return (flags & node_recovered) != 0; }
    [[nodiscard]] bool has_recovery() const noexcept { return (flags & node_has_recovery) != 0; }
    [[nodiscard]] bool diagnostic_only() const noexcept
    {
        return (flags & node_diagnostic_only) != 0;
    }
};

namespace detail
{

inline const TreeNode& node_deref(const TreeNode* node)
{
    return *node;
}

template<class Node>
    requires(!std::is_pointer_v<Node>)
Node node_deref(const Node& node)
{
    return node;
}

} // namespace detail

// Name of the rule that builds nodes with this tag. `tag_` must be a rule
// number (not combinator_tag).
[[nodiscard]] inline std::string_view rule_name(std::uint32_t tag_)
{
    const std::scoped_lock lock_{detail::rule_names_mutex()};
    const auto& names_ = detail::rule_names();
    assert(tag_ < names_.size() && "rule_name: not a rule tag");
    return tag_ < names_.size() ? names_[tag_] : std::string_view{};
}

namespace detail
{

template<class Ctx>
class ConsumingFold
{
public:
    explicit ConsumingFold(Ctx& ctx) : m_ctx{ctx}, m_previous{ctx.m_consuming_fold}
    {
        if (ctx.m_mutable_data == nullptr) {
            throw std::invalid_argument{
                "peglib: consuming fold requires mutable contiguous input"};
        }
        ctx.m_consuming_fold = true;
    }
    ~ConsumingFold() { m_ctx.m_consuming_fold = m_previous; }

    ConsumingFold(const ConsumingFold&) = delete;
    ConsumingFold& operator=(const ConsumingFold&) = delete;

private:
    Ctx& m_ctx;
    bool m_previous;
};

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
    using TreeNode = peg::TreeNode;
    using Entity = detail::RuleEntity<Context>;

    template<class Range>
    [[nodiscard]] static CharT* mutable_range_data(Range& range) noexcept
    {
        if constexpr (std::is_const_v<
                          std::remove_reference_t<std::ranges::range_reference_t<Range>>>) {
            return nullptr;
        } else {
            return std::ranges::data(range);
        }
    }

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
          m_mutable_data{mutable_range_data(t)},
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

    // Move is allowed (e.g. from from_file); copy is not - copying mid-parse
    // would duplicate memo entries keyed by raw RuleEntity* and silently
    // corrupt furthest-error state.
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;
    Context(Context&&) noexcept = default;
    Context& operator=(Context&&) noexcept = default;

    // What a rule tried at its furthest failure: the position and the policy's
    // expectation storage (full's interned set, or single's first value).
    struct FailureSummary
    {
        std::size_t pos = 0;
        detail::FailureSet<Diag> set;

        [[nodiscard]] bool has() const noexcept { return set.has(); }
    };

    // Published rule answer: recognition and diagnostics form one snapshot.
    // in_progress is separate evaluation state, not part of that snapshot.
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
        // What the rule tried at its furthest failure, whatever it matched:
        // replayed into the caller wherever the entry is found in the memo.
        FailureSummary summary;
    };

    // The active rule's diagnostic working summary. Capture rules that cannot
    // left-recurse need only this frame; LRFrame extends it with recursion and
    // cut state. The diagnostic stack follows both kinds of rule.
    struct DiagnosticFrame
    {
        FailureSummary working;
        DiagnosticFrame* diagnostic_next = nullptr;
        bool quiet_call = false;
    };

    // Transient left-recursion control state, one per rule currently on the
    // call stack at a position. Stores NO parse answers (those live in the
    // memo); `last_pos` is the grow-loop progress marker. Lifetime is the C++
    // call - pushed at first-time entry, popped on return (ScopeGuard, so an
    // exception pops it too); zero heap allocation.
    struct LRFrame : DiagnosticFrame
    {
        LRFrame(const Entity* rule_, std::size_t start, bool head, LRFrame* parent)
            : rule{rule_}, pos{start}, last_pos{start}, is_head{head}, next{parent}
        {}

        const Entity* rule;
        std::size_t pos;
        std::size_t last_pos;
        bool is_head;
        // Scopes open when the rule was applied: a commit or cut below this
        // depth belongs to the caller and is invisible to the rule body.
        std::uint32_t cut_depth = 0;
        LRFrame* next;
        // Completed LR rounds. Only history is published; the inherited
        // working summary belongs to the current body evaluation.
        FailureSummary history;
    };

    // What an open scope can still rewind to (DESIGN.md I9). Sequences rewind
    // to their start on failure; these records are the places that can parse
    // again from an earlier position:
    //   alt      its start for the next branch on Fail; Abort stops that
    //   rep      the end of its last matched iteration; Abort stops it
    //   bounded  its start: an optional admits fewer matches on Fail
    //   pred     its start, always
    //   attempt  its start, and an Abort becomes Fail there
    //   commit   its start before cut; nowhere after cut while it is open.
    //            A successful commit pops without committing its caller.
    enum class Scope : std::uint8_t
    {
        alt,
        rep,
        bounded,
        pred,
        attempt,
        commit
    };

    // One open scope. `floor` is the lowest position this scope and every
    // scope below it can still rewind to (npos: none of them can), so the
    // top record's is the floor of the whole stack (lowest_reach).
    struct CutRecord
    {
        std::size_t start; // where the scope opened; rep: where its last iteration that
                           // matched ended, which is where it rewinds to
        std::size_t floor;
        bool cut;
        Scope scope;
        bool armed_at_entry; // the nearest visible commit was already armed

        // The lowest position the parse can be rewound to from inside this
        // scope. An armed commit, or an alternation/repetition below one,
        // cannot rewind. Bounded repetition, predicates and attempts keep
        // their own speculative rewind.
        [[nodiscard]] std::size_t reach() const noexcept
        {
            const bool commits =
                scope == Scope::alt || scope == Scope::rep || scope == Scope::commit;
            return cut && commits ? npos : start;
        }
    };

    // -----------------------------------------------------------------------
    // Position
    // -----------------------------------------------------------------------

    [[nodiscard]] std::size_t input_size() const noexcept { return m_input_size; }
    // The whole input as one array when the source is contiguous, null for a
    // paged one. A loop over many elements can then read the array and reset
    // to where it stopped: the position is the one stepping would reach, and
    // what is recorded for the stop is the same.
    [[nodiscard]] const value_type* contiguous_data() const noexcept { return m_fast_data; }
    [[nodiscard]] std::size_t mark() const noexcept { return m_position; }
    [[nodiscard]] bool ended() const noexcept { return m_position >= m_input_size; }

    // Element access. Uses the contiguous cache when available (zero virtual
    // dispatch); falls back to the virtual at() for paged sources.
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

    // A fold value copies by default. The explicit consuming parse entries
    // enable a move from mutable contiguous input during the final fold only.
    [[nodiscard]] bool consuming_fold_active() const noexcept { return m_consuming_fold; }

    [[nodiscard]] value_type fold_at(std::size_t offset)
    {
        if (m_consuming_fold) {
            assert(m_mutable_data != nullptr && offset < m_input_size);
            return std::move(m_mutable_data[offset]);
        }
        return at(offset);
    }

    template<class F>
    decltype(auto) fold_value_at(std::size_t offset, F&& fold)
    {
        if (m_consuming_fold) {
            assert(m_mutable_data != nullptr && offset < m_input_size);
            return std::forward<F>(fold)(std::move(m_mutable_data[offset]));
        }
        return std::forward<F>(fold)(at(offset));
    }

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
    // matches included (they stay in the arena). The skipper's matches make
    // none. What a parse cost in memory; the benchmark harness (test/perf)
    // reports it.
    [[nodiscard]] std::size_t node_count() const noexcept { return m_node_arena.size(); }

    // -----------------------------------------------------------------------
    // Packrat memo: (position -> rule entity -> RuleState)
    // -----------------------------------------------------------------------

    // What memo_limit() is unless it was set: the memo may grow with the
    // input as far as the floor lets it.
    static constexpr std::size_t no_memo_limit = static_cast<std::size_t>(-1);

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
        // I9: nothing below the floor can be asked for. Checked where a
        // wrong floor would show: a rule applied below it is one the floor
        // declared dead too early.
        assert(pos >= lowest_reach() && "rule_state: a rule applied below the floor");
        if (m_mem.size() >= 2 * m_swept + sweep_slack) {
            sweep();
        }
        if (m_entries >= m_memo_limit && m_entries > m_limit_swept) {
            // Before the insert: the entry it returns has to stay put.
            evict_lowest();
        }
        auto& records = m_mem.try_emplace(pos).first->second;
        auto [iter, inserted] = records.emplace(rule, RuleState{});
        if (inserted) {
            ++m_entries;
        }
        return MemoHit{inserted, iter->second};
    }

    // The most entries the memo holds. The floor is exact and some grammars
    // give it nothing to work with: a grammar of nested containers keeps an
    // outer choice or an optional open across everything inside it, so every
    // entry stays reachable (DESIGN.md 5.17). Over the limit the entries at
    // the lowest positions go, down to half the limit. That is not exact: an
    // enclosing choice may still rewind there, and the rule is then parsed
    // again, with the same result. So a limit bounds memory and gives up the
    // linear-time bound, for grammars that backtrack farther than the limit.
    // Entries that cannot be dropped stay: those of rules being evaluated,
    // and everything from the lowest position a left-recursive rule is
    // growing from on.
    void memo_limit(std::size_t entries) noexcept { m_memo_limit = entries; }
    [[nodiscard]] std::size_t memo_limit() const noexcept { return m_memo_limit; }

    // How many entries the memo holds now (the limit counts these).
    [[nodiscard]] std::size_t memo_count() const noexcept { return m_entries; }

    // How many interned expectation sets are currently retained, including
    // garbage awaiting the next memo-linked collection. Introspection only.
    [[nodiscard]] std::size_t expectation_set_count() const noexcept
    {
        if constexpr (full_diagnostics) {
            return m_full.set_store.size();
        } else {
            return 0;
        }
    }

    // Drop every memo entry, and with them the interned expectation sets (and
    // the custom leaves' texts): only entries and the parse's own summary
    // refer to those. The parse entry does this whenever an exception leaves a
    // rule. Only call it between parses: while a rule is being evaluated, its
    // match holds a reference into the memo (MemoHit::state).
    void clear_memo()
    {
        m_mem.clear();
        m_entries = 0;
        m_limit_swept = 0;
        m_swept = 0;
        clear_expectation_storage();
        m_memo_from_left_recursion = false;
    }

    // -----------------------------------------------------------------------
    // Left-recursion invocation stack + active-head index (transient)
    // -----------------------------------------------------------------------

    void diagnostic_push(DiagnosticFrame* frame) noexcept
    {
        (void)frame;
        if constexpr (diagnostics_enabled) {
            frame->diagnostic_next = m_diagnostic_stack;
            m_diagnostic_stack = frame;
        }
    }

    void diagnostic_pop(DiagnosticFrame* frame) noexcept
    {
        (void)frame;
        if constexpr (diagnostics_enabled) {
            assert(m_diagnostic_stack == frame && "diagnostic_pop out of order");
            m_diagnostic_stack = frame->diagnostic_next;
        }
    }

    // Frame positions never decrease from the bottom of the stack to the top
    // (a rule's body only ever reads at or after the rule's own start).
    void lr_push(LRFrame* frame) noexcept
    {
        diagnostic_push(frame);
        frame->next = m_lr_stack;
        m_lr_stack = frame;
    }

    [[nodiscard]] LRFrame* lr_top() noexcept { return m_lr_stack; }
    [[nodiscard]] const LRFrame* lr_top() const noexcept { return m_lr_stack; }

    void lr_pop(LRFrame* frame) noexcept
    {
        assert(m_lr_stack == frame && "lr_pop out of order");
        diagnostic_pop(frame);
        assert((!frame->next || frame->next->pos <= frame->pos) &&
               "LR frame positions must not decrease up the stack");
        if (frame->is_head) {
            // The lowest head is the first one pushed (frame positions do
            // not decrease up the stack), so it is the last one popped.
            if (--m_heads == 0) {
                m_head_pos = npos;
            }
        }
        m_lr_stack = frame->next;
    }

    // The frame's rule was re-entered at `pos` while being evaluated there
    // (RuleEntity::match): it is a left-recursive head. Its growth loop
    // rewinds to `pos` and runs the body again, hitting the memo up to where
    // the seed grew, so nothing from the lowest head's `pos` on is dead.
    void lr_head(std::size_t pos) noexcept
    {
        m_memo_from_left_recursion = true;
        if (m_heads == 0 || pos < m_head_pos) {
            m_head_pos = pos;
        }
        ++m_heads;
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
        const auto erased = std::erase_if(memos->second, [keep](const auto& item) {
            return item.first != keep && !item.second.in_progress;
        });
        m_entries -= erased;
        if (erased != 0) {
            reap_expectations();
        }
    }

    // -----------------------------------------------------------------------
    // Cut scopes and the floor
    // -----------------------------------------------------------------------

    // Arm the nearest commit region in the current rule. Attempt and
    // predicate scopes hide outer regions. The lexical check in expr.h keeps
    // a cut from crossing repetition, optional, or a rule reference.
    void cut(bool c) noexcept
    {
        const std::size_t boundary = m_lr_stack != nullptr ? m_lr_stack->cut_depth : 0;
        for (std::size_t i = m_cut.size(); i-- > boundary;) {
            const auto kind = m_cut[i].scope;
            if (kind == Scope::attempt || kind == Scope::pred) {
                return;
            }
            if (kind != Scope::commit) {
                continue;
            }
            m_cut[i].cut = c;
            if (c) {
                for (std::size_t j = i + 1; j < m_cut.size(); ++j) {
                    if (m_cut[j].scope == Scope::alt || m_cut[j].scope == Scope::rep) {
                        m_cut[j].cut = true;
                    }
                }
            }
            for (std::size_t j = i; j < m_cut.size(); ++j) {
                m_cut[j].floor =
                    j == 0 ? m_cut[j].reach() : std::min(m_cut[j - 1].floor, m_cut[j].reach());
            }
            if (c) {
                m_input->release_before(lowest_reach());
            }
            return;
        }
    }

    // Is the nearest visible commit region armed? An attempt or predicate is
    // an isolation boundary; a rule boundary is the frame's entry depth.
    [[nodiscard]] bool cut() const noexcept
    {
        const std::size_t boundary = m_lr_stack != nullptr ? m_lr_stack->cut_depth : 0;
        for (std::size_t i = m_cut.size(); i-- > boundary;) {
            const auto kind = m_cut[i].scope;
            if (kind == Scope::attempt || kind == Scope::pred) {
                return false;
            }
            if (kind == Scope::commit) {
                return m_cut[i].cut;
            }
        }
        return false;
    }

    // Was the visible commit armed only after the current scope opened? An
    // already-armed outer sequence does not suppress a nested choice's own
    // branches; it commits only after that whole choice fails.
    [[nodiscard]] bool cut_here() const noexcept
    {
        return !m_cut.empty() && cut() && !m_cut.back().armed_at_entry;
    }

    // Open the innermost scope at the current position, of the kind `scope`
    // (expr.h: alternation, repetition and predicate; an alternation when not
    // said). Its reach is where it opens, and nothing lies below the floor of
    // the scopes that are open already.
    void init_cut(Scope scope = Scope::alt)
    {
        const bool armed = cut();
        m_cut.push_back(CutRecord{
            m_position, m_cut.empty() ? m_position : m_cut.back().floor, false, scope, armed});
    }

    // A repetition's iteration matched and ended at `end` (repeat_parse,
    // expr.h): the repetition never rewinds behind it, so from there on the
    // entries before it are dead if nothing outside the repetition can
    // rewind there.
    void iteration_matched(std::size_t end) noexcept
    {
        auto& top = m_cut.back();
        top.start = end;
        top.floor =
            m_cut.size() == 1 ? top.reach() : std::min(m_cut[m_cut.size() - 2].floor, top.reach());
    }

    // Close the innermost cut scope. A rule applied where it could have
    // rewound to matches the same, parsed again or found in the memo; the
    // entries no open scope can reach any more go at the next sweep.
    void remove_cut() { m_cut.pop_back(); }

    [[nodiscard]] std::size_t cut_depth() const noexcept { return m_cut.size(); }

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
            // Nothing is expected from the skipper either: that there is no
            // blank here is not something a failure should offer.
            quiet_failures();
            const detail::ScopeGuard loud_again{[this] { unquiet_failures(); }};
            m_skipper->skip(*this);
        }
    }

    void set_skipper(const Entity* s) noexcept { m_skipper = s; }
    [[nodiscard]] bool has_skipper() const noexcept { return m_skipper != nullptr; }

    // -----------------------------------------------------------------------
    // Error tracking: furthest-failure position + expected set
    // -----------------------------------------------------------------------

    using expected_set = ExpectedSet;

    // A rule's summary is part of its answer: whatever the caller's state, the
    // rule records what it tried at its furthest failure, and merges it into
    // the rule that asked for it when it returns (or when it is found in the
    // memo). Quiet is the one exception, a barrier on that merge:
    //   - inside the operand of `!e` nothing is expected (what it tries is
    //     what the grammar forbids), and the skipper's failures are not
    //     offered either (run_skipper): the leaves record nothing there, and
    //     a rule asked for there keeps its summary to itself;
    //   - the rule itself still computes its own summary under the policy
    //     (quiet is relative to the rule: reset while its body runs), so found outside
    //     later, in this parse or a later one, it replays it;
    //   - `&e` is not quiet: what its operand tried is what was expected.
    // The report of a parse is the root rule's summary, worded when the root
    // rule returns. There is no second pass and nothing is run again.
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
        // A completed LR cycle can leave answers that depend on the order in
        // which its seed was entered. Keep ordinary cross-entry reuse, but do
        // not carry that history into another public parse.
        if (m_memo_from_left_recursion) {
            clear_memo();
        }
        m_quiet = 0;
        m_has_error = false;
        m_furthest_failure_pos = 0;
        m_expected.clear();
        m_diagnostics.clear();
    }

    // A failure inside the current rule (the top diagnostic frame): kept when
    // it is at that rule's furthest failure so far, whatever the rest of the
    // parse has reached. Outside any rule it goes into the report itself.
    void record_failure(std::size_t pos, detail::Expectation item)
    {
        (void)pos;
        (void)item;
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

    // A leaf's own item, worded already (a custom leaf's ExpectedItem): kept
    // for the Context. The built-in leaves record unworded ones.
    void record_failure(std::size_t pos, ExpectedItem item)
    {
        (void)pos;
        (void)item;
        if constexpr (diagnostics_enabled) {
            if (!records_failure_at(pos)) {
                return;
            }
            if (m_diagnostic_stack == nullptr) {
                report_item(pos, std::move(item));
                return;
            }
            // Intern the string object, not just its character buffer: an owned
            // Expectation points at the stable std::string in m_owned.
            const std::string_view text{item.text};
            auto found = m_owned_text.find(text);
            if (found == m_owned_text.end()) {
                m_owned.push_back(std::move(item.text));
                const std::string* owned = &m_owned.back();
                found = m_owned_text.emplace(std::string_view{*owned}, owned).first;
            }
            record_failure(pos,
                           detail::Expectation{item.kind, detail::Form::owned, 0, 0, found->second});
        }
    }

    template<class Producer>
        requires std::invocable<Producer&> &&
                 std::convertible_to<std::invoke_result_t<Producer&>, detail::Expectation>
    void record_failure_lazy(std::size_t pos, Producer producer)
    {
        (void)pos;
        (void)producer;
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
        (void)pos;
        (void)producer;
        if constexpr (diagnostics_enabled) {
            if (records_failure_at(pos)) {
                record_failure(pos, producer());
            }
        }
    }

    // Whether a failure at `pos` would be recorded right now. The executor
    // asks it before it replays, one after another, what several expressions
    // would each have recorded at one position: once one of them was not,
    // neither is the next.
    [[nodiscard]] bool keeps_failure_at(std::size_t pos) const noexcept
    {
        return records_failure_at(pos);
    }

    // Around a rule's body (RuleEntity::match). A rule asked for inside !e or
    // by the skipper keeps its summary to itself (`quiet_call`), but records
    // its policy's summary all the same: quiet is relative to the rule. Returns
    // the caller's quiet depth, which the rule gives back when it returns.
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
        (void)quiet;
        if constexpr (diagnostics_enabled) {
            m_quiet = quiet;
        }
    }

    void merge_failure(FailureSummary& into, const FailureSummary& from)
    {
        (void)into;
        (void)from;
        if constexpr (diagnostics_enabled) {
            if (!from.has() || from.pos < into.pos) {
                return;
            }
            if (from.pos > into.pos) {
                into = from;
            } else if constexpr (full_diagnostics) {
                into.set.value = united(into.set.value, from.set.value);
            } else if (!into.has()) {
                into = from;
            }
        }
    }

    // A summary goes to whoever asked for its rule: the caller rule (its
    // diagnostic frame is on top again), or the parse's report when no rule
    // did. Not when the rule was asked for inside !e or by the skipper.
    void absorb(const FailureSummary& from)
    {
        (void)from;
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

    // Publish a complete value snapshot. The summary holds an immutable set
    // handle or its own value, never a frame's working storage.
    void publish(RuleState& state,
                 detail::ParseResult result,
                 std::size_t last_pos,
                 const FailureSummary& summary) noexcept
    {
        state.cached = result;
        state.last_pos = last_pos;
        state.summary = summary;
    }

    // Both completed entries and provisional LR snapshots can be replayed.
    // The latter contain only completed rounds, never the current working set.
    void replay_failure(const RuleState& state) { absorb(state.summary); }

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

    // RecognitionTable per-entry diagnostic summaries, indexed by EntryRef.
    // All access is compiled out under diag_none.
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
            clear_expectation_storage();
        }
    }

    void rec_release_before(std::size_t floor)
    {
        m_input->release_before(floor);
    }

    // Recovery diagnostics are derived from the final tree. Backtracked
    // recovered nodes are unreachable, and a memo hit needs no side channel.
    void collect_diagnostics(const TreeNode* root)
    {
        m_diagnostics.clear();
        // The flag is set on every node above a recovery: a tree without it
        // has no recovered node to find.
        if (root != nullptr && root->has_recovery()) {
            append_recovery_diagnostics(root);
            std::stable_sort(m_diagnostics.begin(),
                             m_diagnostics.end(),
                             [](const Diagnostic& a, const Diagnostic& b) {
                                 return a.position() < b.position();
                             });
        }
    }

    [[nodiscard]] const std::vector<Diagnostic>& diagnostics() const noexcept
    {
        return m_diagnostics;
    }

    [[nodiscard]] std::vector<Diagnostic> take_diagnostics()
    {
        return std::exchange(m_diagnostics, std::vector<Diagnostic>{});
    }

private:
    void clear_expectation_storage()
    {
        if constexpr (full_diagnostics) {
            m_full.extensions.clear();
            m_full.extension_count = 0;
            m_full.set_store.clear();
            m_full.sets_at_last_gc = 0;
        }
        m_owned_text.clear();
        m_owned.clear();
        m_owned_at_last_gc = 0;
    }

    // The sets of a full Context: one object per distinct set of expectations,
    // shared by every summary that holds it, gone with the memo (clear_memo).
    // Every set is one set with one more expectation in it, and is found by
    // just that: (base, item). A leaf's first expectation extends no set.
    // The table is open-addressed and only grows: the pairs a grammar comes
    // up with are few, and each is asked for at every position.
    struct Extension
    {
        const detail::ExpectSet* base = nullptr;
        detail::Expectation item;
        const detail::ExpectSet* set = nullptr; // null: a free slot
    };

    struct FullDiagnostics
    {
        std::vector<Extension> extensions;
        std::size_t extension_count = 0;
        std::deque<std::unique_ptr<const detail::ExpectSet>> set_store;
        std::size_t sets_at_last_gc = 0;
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

    // `base` with `item` in it (sorted, unique): the set that already is
    // that, or a new one.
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

    // Everything either set expects: the smaller extends the larger, one
    // expectation at a time.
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

    static void mark_summary(const FailureSummary& summary,
                             std::unordered_set<const detail::ExpectSet*>& live)
    {
        const detail::ExpectSet* set = summary.set.value;
        while (set != nullptr && live.insert(set).second) {
            set = set->base;
        }
    }

    // Reclaim expectations unreachable from memo or active diagnostic/LR
    // frames. Full rebuilds the extension index because its keys contain
    // base-set addresses; single scans the one owned-text pointer in each
    // summary. Neither moves a live ExpectSet or string object.
    void collect_expectations()
    {
        if constexpr (full_diagnostics) {
            std::unordered_set<const detail::ExpectSet*> live;
            live.reserve(m_full.set_store.size());
            for (const auto& [pos, records] : m_mem) {
                for (const auto& [rule, state] : records) {
                    mark_summary(state.summary, live);
                }
            }
            for (const DiagnosticFrame* frame = m_diagnostic_stack; frame != nullptr;
                 frame = frame->diagnostic_next) {
                mark_summary(frame->working, live);
            }
            for (const LRFrame* frame = m_lr_stack; frame != nullptr; frame = frame->next) {
                mark_summary(frame->history, live);
            }

            std::unordered_set<std::string_view> live_text;
            for (const auto& set : m_full.set_store) {
                if (!live.contains(set.get())) {
                    continue;
                }
                for (const auto& item : set->items) {
                    if (item.form == detail::Form::owned) {
                        live_text.insert(item.owned_text());
                    }
                }
            }
            for (auto it = m_owned.begin(); it != m_owned.end();) {
                const std::string_view text{*it};
                if (live_text.contains(text)) {
                    ++it;
                } else {
                    m_owned_text.erase(text);
                    it = m_owned.erase(it);
                }
            }

            std::size_t table_size = extension_initial;
            while (live.size() * 2 > table_size) {
                table_size *= 2;
            }
            std::vector<Extension> rebuilt{table_size};
            std::size_t count = 0;
            for (const auto& old : m_full.extensions) {
                if (old.set == nullptr || !live.contains(old.set)) {
                    continue;
                }
                std::size_t slot = extension_hash(old.base, old.item) & (table_size - 1);
                while (rebuilt[slot].set != nullptr) {
                    slot = (slot + 1) & (table_size - 1);
                }
                rebuilt[slot] = old;
                ++count;
            }
            m_full.extensions.swap(rebuilt);
            m_full.extension_count = count;
            std::erase_if(m_full.set_store,
                          [&live](const auto& set) { return !live.contains(set.get()); });
            m_full.sets_at_last_gc = m_full.set_store.size();
        } else if constexpr (diagnostics_enabled) {
            std::unordered_set<const std::string*> live_text;
            const auto mark = [&live_text](const FailureSummary& summary) {
                if (summary.has() && summary.set.value.form == detail::Form::owned) {
                    live_text.insert(static_cast<const std::string*>(summary.set.value.text));
                }
            };
            for (const auto& [pos, records] : m_mem) {
                for (const auto& [rule, state] : records) {
                    mark(state.summary);
                }
            }
            for (const DiagnosticFrame* frame = m_diagnostic_stack; frame != nullptr;
                 frame = frame->diagnostic_next) {
                mark(frame->working);
            }
            for (const LRFrame* frame = m_lr_stack; frame != nullptr; frame = frame->next) {
                mark(frame->history);
            }
            for (auto it = m_owned.begin(); it != m_owned.end();) {
                if (live_text.contains(&*it)) {
                    ++it;
                } else {
                    m_owned_text.erase(std::string_view{*it});
                    it = m_owned.erase(it);
                }
            }
            m_owned_at_last_gc = m_owned.size();
        }
    }

    void reap_expectations()
    {
        if constexpr (full_diagnostics) {
            if (m_full.set_store.size() >= 2 * m_full.sets_at_last_gc + 64) {
                collect_expectations();
            }
        } else if constexpr (diagnostics_enabled) {
            if (m_owned.size() >= 2 * m_owned_at_last_gc + 64) {
                collect_expectations();
            }
        }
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

    // The report: the furthest position wins. Full accumulates ties; single
    // keeps its first item.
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

    // A root rule's summary, worded into the report.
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

    void append_recovery_diagnostics(const TreeNode* node)
    {
        if (!node->has_recovery()) {
            return;
        }
        if (node->recovered()) {
            const auto label = detail::registered_recovery_label(node->tag);
            m_diagnostics.push_back(Diagnostic{
                node->start, {ExpectedItem{ExpectedKind::RuleLabel, std::string{label}}}});
        }
        for (const TreeNode* child : node->children) {
            append_recovery_diagnostics(child);
        }
    }

    static constexpr std::size_t npos = static_cast<std::size_t>(-1);

    // The floor (I9): the lowest position the parse can still be rewound to
    // and go on from. An open scope can rewind to its reach (CutRecord), a
    // growing left-recursive rule to where it grows from (lr_head); with
    // neither on the stacks nothing behind the current position can be
    // reached again. A rule is never applied below it, so a memo entry there
    // can never be hit.
    //
    // It is read off the top of the cut stack: a scope's floor is fixed when
    // it opens (init_cut), because its reach only moves forward and never
    // below the floor of the scopes below it, which cannot move while it is
    // open. Only the bottom record's follows its own reach (cut,
    // iteration_matched).
    [[nodiscard]] std::size_t lowest_reach() const noexcept
    {
        std::size_t floor = m_cut.empty() ? npos : m_cut.back().floor;
        if (m_head_pos < floor) {
            floor = m_head_pos;
        }
        return floor == npos ? m_position : floor;
    }

    // The memo has doubled since its last sweep (rule_state): the entries
    // below the floor are dead, so drop them and let the input release the
    // pages before it. A sweep costs a pass over every entry, and the floor
    // rises with every iteration of every repetition, so sweeping at each
    // rise made a deep parse cost its nesting depth at every cut (DESIGN.md
    // 4.5); a scope event does not even look at the memo now. Sweeping when
    // the memo has doubled since the last sweep keeps the total sweeping
    // proportional to the memo traffic and the memo within twice its live
    // size.
    //
    // Entries of rules that are being evaluated stay, whatever their
    // position (the entry's in_progress flag, RuleState). A left-recursive
    // rule reads its own memo entry back as the seed it grows from, and a
    // rule in the same cycle returns its live seed from the memo; without
    // those entries the growth loop stops early or restarts from a failure
    // seed.
    void sweep()
    {
        const std::size_t floor = lowest_reach();
        m_input->release_before(floor);
        drop_before(floor);
    }

    // Let go of the memo before `below`: the entries of rules that are not
    // being evaluated at the positions below it, and the positions left
    // empty. The entries kept are the ones rules hold references to
    // (MemoHit::state), so nothing a rule still uses is let go of.
    void drop_before(std::size_t below)
    {
        std::erase_if(m_mem, [this, below](auto& item) {
            auto& [pos, records] = item;
            if (pos >= below) {
                return false;
            }
            m_entries -=
                std::erase_if(records, [](const auto& entry) { return !entry.second.in_progress; });
            return records.empty();
        });
        m_swept = m_mem.size();
        reap_expectations();
    }

    // The memo is over its limit (memo_limit). Keep the newest: from the
    // lowest position on, take positions until half the limit's worth of
    // entries that can go is left, and drop those; the entries of rules
    // being evaluated stay, and so does everything from the lowest head's
    // position on.
    void evict_lowest()
    {
        std::vector<std::pair<std::size_t, std::size_t>>
            loose; // a position, its entries that can go
        loose.reserve(m_mem.size());
        std::size_t going = 0; // how many entries can go, all positions together
        for (const auto& [pos, records] : m_mem) {
            const auto here = static_cast<std::size_t>(std::ranges::count_if(
                records, [](const auto& entry) { return !entry.second.in_progress; }));
            going += here;
            loose.emplace_back(pos, here);
        }
        std::sort(loose.begin(), loose.end());
        std::size_t drop = going > m_memo_limit / 2 ? going - m_memo_limit / 2 : 0;
        std::size_t gone = 0;
        std::size_t up_to = 0; // the entries below this position go
        for (const auto& [pos, here] : loose) {
            if (gone >= drop || pos >= m_head_pos) {
                break;
            }
            gone += here;
            up_to = pos + 1;
        }
        up_to = std::min(up_to, m_head_pos);
        drop_before(up_to);
        // Rules being evaluated can keep the memo over the limit. Then look
        // again once that many more were added, not at every rule application.
        m_limit_swept = m_entries + (m_entries >= m_memo_limit ? m_memo_limit / 2 : 0);
        m_swept = m_mem.size();
    }

    static constexpr std::size_t sweep_slack = 64;

    template<class>
    friend class detail::ConsumingFold;

    std::unique_ptr<InputSourceBase<CharT>> m_input;
    CharT* m_mutable_data = nullptr;
    const CharT* m_fast_data;
    bool m_consuming_fold = false;
    std::size_t m_position = 0;
    std::size_t m_input_size = 0;
    // Node arena: owns every TreeNode for this parse's lifetime. A deque
    // gives stable element addresses across growth and frees all nodes on
    // Context destruction with no per-node deallocation.
    std::deque<TreeNode> m_node_arena;
    // The memo: two hash tables, keyed by (position -> rule*). Two-level on
    // purpose, not a single flat (pos, rule) map: clear_siblings_at and the
    // sweeps must iterate every rule AT a given position, which a flat map
    // would turn into a full-table scan.
    using InnerMemo = std::unordered_map<const Entity*, RuleState>;
    using MemoValue = std::pair<const std::size_t, InnerMemo>;
    template<class T>
    struct PoolAllocator;
    using Memo = std::unordered_map<std::size_t,
                                    InnerMemo,
                                    std::hash<std::size_t>,
                                    std::equal_to<>,
                                    PoolAllocator<MemoValue>>;

    // Where the memo's position nodes come from. A position in the memo is
    // a node of the outer table, a heap allocation when it opens and a heap
    // free when a sweep lets it go, and a forward-moving parse opens one
    // per few rule applications. The pool hands out blocks of one size and
    // takes them back as they are let go of, so neither is more than a list
    // operation, and what a sweep lets go of is what the next position
    // takes. It keeps its peak, which is bounded with the memo (I9,
    // memo_limit) and goes back to the heap with the Context. The entries
    // at a position keep the ordinary allocator: giving them this one costs
    // its pointer in every position node. Anything that fits no block goes
    // to the heap as before.
    class NodePool
    {
    public:
        // A block holds a position node: its key, its table of entries and
        // its links in the table's list, 80 bytes in libstdc++ and 88 in
        // MSVC's library (104 in a debug build of it: iterator debugging
        // makes every table bigger). The block is the key and the table plus
        // two pointers: exactly that in MSVC's library, 8 bytes more than
        // the one link of libstdc++'s nodes needs. What does not fit a block
        // goes to the heap, so this is not a limit, only what the pool is
        // good for.
        static constexpr std::size_t block = (sizeof(MemoValue) + 2 * sizeof(void*) + 7) / 8 * 8;

        [[nodiscard]] void* take()
        {
            if (m_free == nullptr) {
                grow();
            }
            void* taken = m_free;
            m_free = *static_cast<void**>(taken);
            return taken;
        }

        void give(void* back) noexcept
        {
            *static_cast<void**>(back) = m_free;
            m_free = back;
        }

    private:
        void grow()
        {
            constexpr std::size_t blocks_per_carrier = 256;
            auto carrier = std::make_unique<unsigned char[]>(blocks_per_carrier * block);
            for (std::size_t i = blocks_per_carrier; i-- > 0;) {
                give(carrier.get() + i * block);
            }
            m_carriers.push_back(std::move(carrier));
        }

        std::vector<std::unique_ptr<unsigned char[]>> m_carriers;
        void* m_free = nullptr;
    };

    // The outer table's allocator: blocks of the Context's pool, the heap
    // for the rest. One without a pool (a default-constructed one) goes to
    // the heap for everything.
    //
    // It owns the pool with the Context, not just points at it. A Context
    // moves (from_file), and the table it leaves behind keeps its allocator
    // and, in a debug build of MSVC's library, a sentinel node of the pool:
    // the pool has to outlive every table that took blocks from it.
    template<class T>
    struct PoolAllocator
    {
        using value_type = T;
        // A Context moves, pool and all (from_file): its table takes its
        // allocator with it.
        using propagate_on_container_move_assignment = std::true_type;

        PoolAllocator() noexcept = default;
        explicit PoolAllocator(std::shared_ptr<NodePool> pool) noexcept : m_pool{std::move(pool)} {}
        template<class U>
        PoolAllocator(const PoolAllocator<U>& other) noexcept : m_pool{other.m_pool}
        {}
        // Moving one is copying it: it is a handle to the pool all the way,
        // and the one moved from stays what it was. A table keeps more than
        // one copy of its allocator (the list of its nodes, the array of its
        // buckets) and frees with one what another allocated; a table that
        // was moved from keeps its copies, and what it still holds.
        PoolAllocator(const PoolAllocator&) noexcept = default;
        PoolAllocator& operator=(const PoolAllocator&) noexcept = default;
        PoolAllocator(PoolAllocator&& other) noexcept : m_pool{other.m_pool} {}
        PoolAllocator& operator=(PoolAllocator&& other) noexcept
        {
            m_pool = other.m_pool;
            return *this;
        }

        [[nodiscard]] T* allocate(std::size_t n)
        {
            const std::size_t bytes = n * sizeof(T);
            return static_cast<T*>(bytes <= NodePool::block && m_pool != nullptr
                                       ? m_pool->take()
                                       : ::operator new(bytes));
        }

        void deallocate(T* p, std::size_t n) noexcept
        {
            if (n * sizeof(T) <= NodePool::block && m_pool != nullptr) {
                m_pool->give(p);
            } else {
                ::operator delete(p);
            }
        }

        template<class U>
        bool operator==(const PoolAllocator<U>& other) const noexcept
        {
            return m_pool == other.m_pool;
        }

    private:
        template<class U>
        friend struct PoolAllocator;
        std::shared_ptr<NodePool> m_pool;
    };

    std::shared_ptr<NodePool> m_pool{std::make_shared<NodePool>()};
    Memo m_mem{PoolAllocator<MemoValue>{m_pool}};
    std::size_t m_entries = 0; // how many entries m_mem holds (its size counts positions)
    // The memo limit (memo_limit): no_memo_limit unless set; and the count
    // the limit last looked at, so that it is enforced when the memo has
    // grown past it since.
    std::size_t m_memo_limit = no_memo_limit;
    std::size_t m_limit_swept = 0;
    std::vector<CutRecord> m_cut;

    DiagnosticFrame* m_diagnostic_stack = nullptr;
    LRFrame* m_lr_stack = nullptr;

    // The left-recursive heads being evaluated (lr_head): how many frames
    // are heads, and the lowest position one of them grows from (npos: none).
    std::size_t m_heads = 0;
    std::size_t m_head_pos = npos;

    std::size_t m_swept = 0; // the memo's size in positions after its last sweep

    std::size_t m_furthest_failure_pos = 0;
    expected_set m_expected;
    bool m_has_error = false;
    std::uint32_t m_quiet = 0; // !e operands and skipper runs being evaluated (quiet_failures)

    std::vector<FailureSummary> m_rec_summaries;
    std::vector<Diagnostic> m_diagnostics;
    // Full sets exist only in the full policy. Owned texts are shared by both;
    // list nodes keep their addresses stable across memo-linked collection.
    [[no_unique_address]]
    std::conditional_t<full_diagnostics, FullDiagnostics, detail::Empty> m_full;
    std::list<std::string> m_owned;
    std::unordered_map<std::string_view, const std::string*> m_owned_text;
    std::size_t m_owned_at_last_gc = 0;
    bool m_memo_from_left_recursion = false;

    const Entity* m_skipper = nullptr;

    std::conditional_t<std::is_void_v<UserData>, detail::Empty, UserData> m_user;
};

template<class CharT, class UserData = void>
using VerboseContext = Context<CharT, UserData, diag_full>;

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

// FileSource constructors and from_file() are defined in peglib/file.h.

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
    // whether the body has a value node; `produces_value` says that for the
    // rule itself. A body with no value can still contribute a diagnostic-
    // only recovered subtree. `tag` is the rule's shared number, and `recover`
    // entity the rule has. `recover` is the rule's spec in the type its
    // builder returned (PEG_RECOVER keeps it), or a plain RecoverSpec.
    template<class Spec, class E>
    RuleEntity(std::string_view name,
               std::string_view label,
               const Spec* recover,
               bool produces_node,
               bool produces_value,
               std::uint32_t tag,
               E body)
        : m_name{name}, m_label{label}, m_recover{recover}, m_produces_node{produces_node},
          m_produces_value{produces_value}, m_tag{tag},
          m_body{std::make_unique<Body<E, Ctx>>(std::move(body))}
    {
        if (m_recover != nullptr) {
            register_recovery_label(m_tag, recovery_label());
        }
        if constexpr (requires { typename Spec::predicate_type; }) {
            // A predicate spec in its own type: its call is bound to this
            // Context's element type here (rule_entity checked that the
            // predicate takes it).
            m_call = &Spec::template call<typename Ctx::value_type>;
        } else if (m_recover != nullptr && m_recover->kind() == RecoverSpec::Kind::predicate) {
            // A predicate spec converted to plain RecoverSpec. What is left is
            // the call made for the element type the predicate was written
            // for, and a type key to tell it by; the call of a generic lambda
            // or of a function pointer is lost.
            if (!m_recover->has_call()) {
                throw std::logic_error(
                    "peglib: recover_predicate on rule '" + std::string{name} +
                    "': the spec was converted to peg::RecoverSpec; keep the type "
                    "recover_predicate returns");
            }
            if (m_recover->element_key() != type_key<typename Ctx::value_type>()) {
                throw std::logic_error(
                    "peglib: recover_predicate on rule '" + std::string{name} +
                    "': the predicate's element type is not the Context's element type");
            }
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

    // The skipper at a joint (Context::run_skipper): the body alone. Its
    // match is over as soon as it returns and nothing is read back - no node
    // joins a tree, no action folds it - so it makes no memo entry and no
    // node. It runs at every joint of every rule; as a rule application it
    // was most of a parse's allocations (DESIGN.md 4.4). The rules the body
    // refers to are applied as usual. The skipper rule's own entry is what
    // tells a left-recursive rule that it re-entered itself, so a
    // left-recursive skipper does not match what it would as a rule
    // (DESIGN.md 5.18).
    ParseResult skip(Ctx& ctx) const
    {
        const std::size_t start = ctx.mark();
        ctx.init_cut(Ctx::Scope::attempt);
        const ScopeGuard close_scope{[&ctx] { ctx.remove_cut(); }};
        auto result = m_body->parse(ctx);
        if (!result.success) {
            ctx.reset(start);
            result.aborted = false;
        }
        return result;
    }

private:
    // What a recovery diagnostic calls the rule: the spec's label, else the
    // rule's PEG_LABEL, else the rule's name.
    [[nodiscard]] std::string_view recovery_label() const
    {
        const std::string_view text = !m_recover->label().empty()
                                          ? std::string_view{m_recover->label()}
                                      : !m_label.empty() ? m_label
                                                         : m_name;
        return text;
    }

    // The spec's test of one element: the predicate's call as bound to this
    // Context's element type, else the spec's own.
    [[nodiscard]] bool is_sync(const typename Ctx::value_type& e) const
    {
        return m_call != nullptr ? m_call(*m_recover, e) : m_recover->is_sync(e);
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

    // The rule's body and what comes of it: RuleEntity::match around it.
    ParseResult evaluate(Ctx& ctx,
                         std::size_t start_pos,
                         typename Ctx::RuleState& state,
                         typename Ctx::LRFrame& frame) const;

    std::string_view m_name;
    std::string_view m_label;
    const RecoverSpec* m_recover;
    // Set for a predicate spec kept in its own type: the predicate's call,
    // bound to the Context's element type.
    bool (*m_call)(const RecoverSpec&, const typename Ctx::value_type&) = nullptr;
    bool m_produces_node;
    bool m_produces_value;
    std::uint32_t m_tag;
    std::unique_ptr<IBody<Ctx>> m_body;
};

template<class Ctx>
detail::ParseResult RuleEntity<Ctx>::match(Ctx& ctx) const
{
    const std::size_t start_pos = ctx.mark();
    auto hit = ctx.rule_state(this, start_pos);
    auto& state = hit.state; // the memo entry, live for the whole application

    // A memo hit. The entry carries what the rule tried: it goes to whoever
    // asks for the rule here (Context::replay_failure), whatever the state
    // the rule was first evaluated in.
    if (!hit.fresh) {
        // If the rule is being evaluated at start_pos this is left
        // recursion: its frame becomes the head of a growth loop, and what
        // comes back is the seed it has grown to so far - the live entry, so
        // every rule of the cycle sees each growth step as it happens.
        if (state.in_progress) {
            for (auto* f = ctx.lr_top(); f != nullptr; f = f->next) {
                if (f->pos == start_pos && f->rule == this) {
                    if (!f->is_head) {
                        f->is_head = true;
                        ctx.lr_head(start_pos); // once per frame: it counts
                    }
                    break;
                }
            }
        }
        ctx.replay_failure(state);
        ctx.reset(state.last_pos);
        return state.cached;
    }

    // First-time parse: track this rule on the LR invocation stack while its
    // body evaluates, so a left-recursive self-call can be detected. The
    // guard pops the frame and lowers the entry's in_progress flag on every
    // exit, including exceptions thrown out of the body (I5). It allocates
    // nothing: it runs while an exception may be on its way out.
    typename Ctx::LRFrame frame{this, start_pos, false, ctx.lr_top()};
    frame.cut_depth = static_cast<std::uint32_t>(ctx.cut_depth());
    const std::uint32_t quiet = ctx.open_rule(frame.quiet_call);
    ctx.lr_push(&frame);
    state.in_progress = true;
    detail::ParseResult result;
    {
        const ScopeGuard pop_frame{[&ctx, &frame, &state, quiet] {
            ctx.restore_quiet(quiet);
            state.in_progress = false;
            ctx.lr_pop(&frame);
        }};
        result = evaluate(ctx, start_pos, state, frame);
        ctx.merge_failure(frame.history, frame.working);
        ctx.publish(state, result, ctx.mark(), frame.history);
    }
    // What the rule tried is part of its answer: the caller (its frame is on
    // top of the stack again) gets it, unless it asked inside !e.
    if (!frame.quiet_call) {
        ctx.absorb(state.summary);
    }
    return result;
}

template<class Ctx>
detail::ParseResult RuleEntity<Ctx>::evaluate(Ctx& ctx,
                                              std::size_t start_pos,
                                              typename Ctx::RuleState& state,
                                              typename Ctx::LRFrame& frame) const
{
    auto inner = grow(ctx, start_pos, state, frame);

    if (!inner.success) {
        if (!m_label.empty()) {
            ctx.record_failure(start_pos,
                               detail::Expectation{ExpectedKind::RuleLabel,
                                                   detail::Form::rule_label,
                                                   static_cast<std::uint32_t>(m_label.size()),
                                                   0,
                                                   m_label.data()});
        } else {
            ctx.record_failure(start_pos,
                               detail::Expectation{ExpectedKind::RuleName,
                                                   detail::Form::rule_name,
                                                   static_cast<std::uint32_t>(m_name.size()),
                                                   0,
                                                   m_name.data()});
        }
        // Recovery consumes only this rule's ordinary Fail; Abort bypasses
        // it, and an enclosing commit has no say. A failure at the end of the
        // input is not recovered: there is nothing left to resync to. A
        // recovery elsewhere consumes at least the sync element or the rest
        // of the input.
        if (m_recover != nullptr && !inner.aborted && start_pos < ctx.input_size()) {
            std::size_t scan = start_pos;
            while (scan < ctx.input_size() && !is_sync(ctx.at(scan))) {
                ++scan;
            }
            std::size_t resume_at = (scan < ctx.input_size()) ? scan + 1 : ctx.input_size();
            ctx.reset(resume_at);
            // A recovered match produces a marker node (I3): the rule's
            // result type is non-void, so a parent never misses a child.
            TreeNode* node = ctx.make_node();
            node->tag = m_tag;
            node->flags |=
                node_recovered | node_has_recovery | (m_produces_value ? 0u : node_diagnostic_only);
            node->start = start_pos;
            node->end = resume_at;
            ParseResult recovered{true, node};
            if (frame.is_head) {
                // A recovered success is a final answer too: entries computed
                // from the temporary failure seed must not survive it.
                ctx.clear_siblings_at(start_pos, this);
            }
            return recovered;
        }
        return ParseResult{false, nullptr, inner.aborted};
    }

    // The rule always owns its node (I4); the body's node is its single
    // child when the body produces one.
    TreeNode* node = ctx.make_node();
    node->tag = m_tag;
    node->start = start_pos;
    node->end = ctx.mark();
    if (!m_produces_value) {
        node->flags |= node_diagnostic_only;
    }
    if (inner.node != nullptr && inner.node->has_recovery()) {
        node->flags |= node_has_recovery;
    }
    if (inner.node != nullptr && (m_produces_node || inner.node->has_recovery())) {
        node->children.push_back(inner.node);
    }

    return ParseResult{true, node};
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
    ctx.publish(rule_state, ParseResult{}, start_pos, frame.history);

    ParseResult best{false, nullptr};

    while (true) {
        ctx.reset(start_pos);
        if (frame.is_head && best.success) {
            ctx.clear_siblings_at(start_pos, this);
        }
        frame.working = {};
        auto result = m_body->parse(ctx);
        ctx.merge_failure(frame.history, frame.working);
        frame.working = {};
        if (result.aborted) {
            // Abort is not a failure to grow from: it supersedes every
            // provisional seed and becomes the rule's final answer.
            ctx.clear_siblings_at(start_pos, this);
            frame.last_pos = start_pos;
            ctx.publish(rule_state, result, start_pos, frame.history);
            ctx.reset(start_pos);
            return result;
        }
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
            ctx.publish(rule_state, best, frame.last_pos, frame.history);
            break;
        }
        frame.last_pos = end_pos;
        best = result;
        ctx.publish(rule_state, result, end_pos, frame.history);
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
