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
//   - memo eviction keeps the entries of rules that are being evaluated, and
//     sweeps lazily. v1 dropped those entries at once, which truncated the
//     growth loop of a left-recursive rule whose body led to a cut (DESIGN.md
//     4.5), and charged every cut a pass over the memo;
//   - a rule that nothing re-entered while its body ran runs its body once
//     (v1 ran every rule's body twice, see RuleEntity::grow);
//   - whether a joint skips is not Context state but the type of the bound
//     expression (expr.h, the skip mode): a rule's entity is per mode, so
//     run_skipper has no flag to consult and no reentrancy guard to keep, and
//     a rule's match depends on nothing but the rule and the position
//     (DESIGN.md I8);
//   - the memo gives memory back by what can still rewind, not by cuts: the
//     floor is the lowest position an open scope or a growing left-recursive
//     rule can still rewind to, so a repetition drops its finished iterations
//     as it goes on, cut or no cut, and nothing is ever parsed twice for it
//     (DESIGN.md I9);
//   - the memo's nodes come from a pool of the Context, so that letting them
//     go and taking new ones is a list operation (DESIGN.md 4.4);
//   - the skipper's body runs alone: no memo entry and no node at every joint
//     (DESIGN.md 4.4);
//   - a report comes of running rules, and a memo hit runs nothing: the memo
//     goes with the report that is taken, so a later parse on the Context
//     reports what a fresh one does (take_error, DESIGN.md I10);
//   - nothing is expected from the operand of !e, nor from the skipper: what
//     they try is not reported, and a rule evaluated in there runs again
//     when it is used elsewhere (quiet_failures, DESIGN.md I11);
//   - a recovery's diagnostic goes with the match when it is undone: what a
//     parse leaves is the recoveries of the matches that stand, and a failed
//     parse leaves none (undo_diagnostics, DESIGN.md I12).
#pragma once
#include "peglib/diagnostic.h"
#include "peglib/input.h"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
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
        // Evaluated with failures quiet (the operand of !e, the skipper:
        // quiet_failures). Found outside them, the rule runs again, and what
        // it tries is expected there.
        bool quiet = false;
        // The cached result is a recovered match (RuleEntity::match). A memo
        // hit reports its diagnostic again: the match was undone, maybe, and
        // its diagnostic with it (undo_diagnostics).
        bool recovered = false;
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
        // Where the diagnostics stood when the rule was applied, and when
        // the body last ran in the growth loop: undone if the rule fails, or
        // if that run fails or does not grow the match (undo_diagnostics).
        // Kept once a recovery has happened in the Context (recoveries());
        // before the first one there is nothing to undo.
        std::size_t diag_mark = 0;
        std::size_t tried_mark = 0;
    };

    // What an open scope can still rewind to (DESIGN.md I9). The scopes are
    // the only places the engine moves the position backwards and parses on
    // from; a failing sequence rewinds to its start and returns failure, and
    // nothing is parsed there again.
    //   alt      its start, to try the next branch; nowhere once a cut
    //            committed the branch, which now succeeds or fails the parse
    //   rep      never back into an iteration that matched: it stops where the
    //            next one was tried; nowhere after a cut, which commits
    //   bounded  its start: an iteration that fails is just fewer matches,
    //            and a cut commits nothing there (DESIGN.md 4.6)
    //   pred     its start, always
    enum class Scope : std::uint8_t
    {
        alt,
        rep,
        bounded,
        pred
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

        // The lowest position the parse can be rewound to from inside this
        // scope. A committed alternation or unbounded repetition never
        // rewinds: its branch either succeeds or fails the parse. A bounded
        // repetition and a predicate are where they started, cut or not.
        [[nodiscard]] std::size_t reach() const noexcept
        {
            const bool commits = scope == Scope::alt || scope == Scope::rep;
            return cut && commits ? npos : start;
        }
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

    // Drop every memo entry. The parse entry does this whenever an exception
    // leaves a rule: a growth loop cut short leaves partially-grown seeds in
    // the memo, which later parses must not see (I5). take_error and
    // take_diagnostics do it when they take a report (I10). Only call it
    // between parses: while a rule is being evaluated, its match holds a
    // reference into the memo (MemoHit::state).
    void clear_memo()
    {
        m_mem.clear();
        m_entries = 0;
        m_limit_swept = 0;
        m_swept = 0;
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
    }

    // -----------------------------------------------------------------------
    // Cut scopes and the floor
    // -----------------------------------------------------------------------

    // Set the current scope's cut flag. No-op when the cut stack is empty (a
    // cut appearing outside any alternation/repetition/predicate scope has
    // no scope to commit to - the flag is dropped). A scope's reach only
    // moves forward, and it is never below the floor of the scopes below it,
    // which cannot move while it is open: so a scope's floor is the one it
    // opened with, except the bottom record's, which is its own reach.
    void cut(bool c) noexcept
    {
        if (m_cut.empty()) {
            return;
        }
        auto& top = m_cut.back();
        top.cut = c;
        if (m_cut.size() == 1) {
            top.floor = top.reach();
        }
        if (c) {
            // What the scope can no longer rewind to is not read again: the
            // input may let its pages go now (FileSource).
            m_input->release_before(lowest_reach());
        }
    }

    [[nodiscard]] bool cut() const noexcept { return m_cut.empty() ? false : m_cut.back().cut; }

    // Open the innermost scope at the current position, of the kind `scope`
    // (expr.h: alternation, repetition and predicate; an alternation when not
    // said). Its reach is where it opens, and nothing lies below the floor of
    // the scopes that are open already.
    void init_cut(Scope scope = Scope::alt)
    {
        m_cut.push_back(
            CutRecord{m_position, m_cut.empty() ? m_position : m_cut.back().floor, false, scope});
        if (m_recovered) {
            m_marks.emplace_back();
        }
    }

    // A repetition's iteration matched and ended at `end` (repeat_parse,
    // expr.h): the repetition never rewinds behind it, so from there on the
    // entries before it are dead if nothing outside the repetition can
    // rewind there.
    void iteration_matched(std::size_t end) noexcept
    {
        auto& top = m_cut.back();
        top.start = end;
        if (m_cut.size() == 1) {
            top.floor = top.reach(); // the bottom record's floor is its own reach
        }
    }

    // Close the innermost cut scope. A rule applied where it could have
    // rewound to matches the same, parsed again or found in the memo; the
    // entries no open scope can reach any more go at the next sweep.
    void remove_cut()
    {
        m_cut.pop_back();
        if (m_recovered) {
            m_marks.pop_back();
        }
    }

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
            // Nothing it recovered is a recovery of the parse: its match is
            // over as soon as it returns (undo_diagnostics). Skipper runs do
            // not nest, so one mark does.
            const detail::ScopeGuard undo{[this] { undo_skip(); }};
            if (m_recovered) {
                m_skip_mark = m_diagnostics.size();
            }
            m_skipper->skip(*this);
        }
    }

    void set_skipper(const Entity* s) noexcept { m_skipper = s; }
    [[nodiscard]] bool has_skipper() const noexcept { return m_skipper != nullptr; }

    // -----------------------------------------------------------------------
    // Error tracking: furthest-failure position + expected set
    // -----------------------------------------------------------------------

    using expected_set = ExpectedSet;

    // Inside the operand of `!e`, and while the skipper runs, nothing is
    // expected (expr.h, predicate_parse; run_skipper): what they try there is
    // what the grammar forbids, or what is simply not there to skip, and a
    // parse that fails somewhere else must not offer it. record_failure does
    // nothing while any of them is being evaluated. An entry made in there
    // keeps that in RuleState::quiet.
    void quiet_failures() noexcept { ++m_quiet; }
    void unquiet_failures() noexcept { --m_quiet; }
    [[nodiscard]] bool failures_quiet() const noexcept { return m_quiet != 0; }

    // Furthest-wins / same-position-accumulates / earlier-ignored.
    void record_failure(std::size_t pos, ExpectedItem item)
    {
        if (!m_has_error || pos > m_furthest_failure_pos) {
            if (m_quiet != 0) {
                return;
            }
            m_furthest_failure_pos = pos;
            m_expected.clear();
            m_expected.insert(std::move(item));
            m_has_error = true;
        } else if (pos == m_furthest_failure_pos) {
            if (m_quiet != 0) {
                return;
            }
            m_expected.insert(std::move(item));
        }
    }

    // Lazy variant: the ExpectedItem is produced by `producer` ONLY if `pos`
    // is furthest-or-tied (i.e. it would actually be retained). Under
    // ordered-choice backtracking, leaf failures happen at every non-matching
    // branch but only the ones at the furthest position are kept - so the
    // escaped display string is never built for a discarded failure. The
    // quiet check sits after the comparisons, on the paths that would keep
    // something: a failure behind the furthest one costs nothing extra, and
    // it is the common one where a grammar backtracks.
    template<class Producer>
        requires std::invocable<Producer&> &&
                 std::convertible_to<std::invoke_result_t<Producer&>, ExpectedItem>
    void record_failure_lazy(std::size_t pos, Producer producer)
    {
        if (!m_has_error || pos > m_furthest_failure_pos) {
            if (m_quiet != 0) {
                return; // the producer is not invoked either
            }
            m_furthest_failure_pos = pos;
            m_expected.clear();
            m_expected.insert(producer());
            m_has_error = true;
        } else if (pos == m_furthest_failure_pos) {
            if (m_quiet != 0) {
                return;
            }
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

    // Move the error out as a Diagnostic. After this call, has_error() is
    // false, and the memo is gone (I10). A report comes of running rules,
    // and a memo hit runs nothing: a failure found in the memo reports
    // nothing, and a match found there hides what the alternatives inside
    // it expected. So the memo goes with the report that is taken, and a
    // later parse on this Context reports what a fresh one does. Between
    // parses, like clear_memo().
    [[nodiscard]] std::optional<Diagnostic> take_error()
    {
        if (!m_has_error) {
            return std::nullopt;
        }
        Diagnostic diag{m_furthest_failure_pos, std::move(m_expected)};
        m_has_error = false;
        m_expected.clear();
        m_furthest_failure_pos = 0;
        clear_memo();
        return diag;
    }

    // -----------------------------------------------------------------------
    // Multi-diagnostic accumulator (parallel to the furthest-failure path
    // above). Recovery reports one diagnostic per resync, so a parser can
    // report many errors per file. record_diagnostic takes one of the
    // caller's own.
    // -----------------------------------------------------------------------

    // The diagnostics follow the matches. Actions run for the matches that
    // stand at the end, never for what was backtracked; a recovery's
    // diagnostic does the same. A match that recovered is undone with its
    // diagnostic: whatever may be undone takes a mark (where the diagnostics
    // stood) and puts the list back to it when it is undone - a rule that
    // fails after it (RuleEntity::match), a branch of an alternation that is
    // given up, an iteration of a repetition that fails, the operand of a
    // predicate, the run of the skipper, a run of a left-recursive head's
    // body that fails or does not grow the match, the whole parse
    // (grammar.h, run_rule). What the list holds after a parse is what the
    // matches of that parse recovered, and a failed parse recovers nothing.
    //
    // A recovered match found in the memo reports its diagnostic again
    // (RuleEntity::match): the match was undone, maybe, and the diagnostic
    // with it. What undid it cannot have left the diagnostic in place for.
    //
    // None of this costs anything until a recovery has happened in this
    // Context (recoveries()): before the first one there is no diagnostic,
    // and a mark of 0 is right for everything open at that moment.

    // A recovered match was made (RuleEntity::match).
    void note_recovery()
    {
        if (!m_recovered) {
            m_recovered = true;
            m_marks.assign(m_cut.size(), {}); // the scopes open now start at 0
        }
    }
    [[nodiscard]] bool recoveries() const noexcept { return m_recovered; }

    [[nodiscard]] std::size_t diagnostic_mark() const noexcept { return m_diagnostics.size(); }
    void undo_diagnostics(std::size_t mark_) noexcept
    {
        if (m_diagnostics.size() > mark_) {
            m_diagnostics.erase(m_diagnostics.begin() + static_cast<std::ptrdiff_t>(mark_),
                                m_diagnostics.end());
        }
    }

    // The innermost scope's marks: where its diagnostics begin, and where
    // those of its current iteration begin (a repetition sets the second at
    // the start of every iteration). One per open scope, kept from the first
    // recovery on (init_cut, remove_cut).
    void mark_scope() noexcept { m_marks.back().first = m_diagnostics.size(); }
    void mark_iteration() noexcept { m_marks.back().second = m_diagnostics.size(); }
    void undo_scope() noexcept { undo_diagnostics(m_marks.back().first); }
    void undo_iteration() noexcept { undo_diagnostics(m_marks.back().second); }

    // The skipper's run (run_skipper): skipper runs do not nest.
    void undo_skip() noexcept { undo_diagnostics(m_skip_mark); }

    void record_diagnostic(Diagnostic diag) { m_diagnostics.push_back(std::move(diag)); }

    [[nodiscard]] const std::vector<Diagnostic>& diagnostics() const noexcept
    {
        return m_diagnostics;
    }
    // Move the diagnostics out. The memo goes with them (I10): a later parse
    // would find the matches that recovered in it, and a memo hit runs
    // nothing. Within one parse a recovered match found in the memo reports
    // again, since what undid it may have taken its diagnostic (undo_diagnostics).
    [[nodiscard]] std::vector<Diagnostic> take_diagnostics()
    {
        std::vector<Diagnostic> taken = std::exchange(m_diagnostics, std::vector<Diagnostic>{});
        if (!taken.empty()) {
            clear_memo();
        }
        return taken;
    }

private:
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

    std::unique_ptr<InputSourceBase<CharT>> m_input;
    const CharT* m_fast_data;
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

    std::vector<Diagnostic> m_diagnostics;
    // The bookkeeping of undo_diagnostics, from the first recovery in this
    // Context on (note_recovery): one (scope's mark, iteration's mark) per
    // open scope, and the mark of the skipper's run.
    bool m_recovered = false;
    std::vector<std::pair<std::size_t, std::size_t>> m_marks;
    std::size_t m_skip_mark = 0;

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

// Context over a file, opened by FileSource (page size in elements). With
// user data, it is taken by value, as the constructors take it: an lvalue is
// copied, and whatever is passed names the type of the data, not of the
// member (from_file(path, data) is the Context that Context{input, data} is).
template<class CharT, std::size_t PageSize = 4096>
auto from_file(const std::string& path)
{
    return Context<CharT>(FileSource<CharT, PageSize>(path));
}
template<class CharT, std::size_t PageSize = 4096, class U>
auto from_file(const std::string& path, U user)
{
    return Context<CharT, U>(FileSource<CharT, PageSize>(path), std::move(user));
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
    // entity the rule has. `recover` is the rule's spec in the type its
    // builder returned (PEG_RECOVER keeps it), or a plain RecoverSpec.
    template<class Spec, class E>
    RuleEntity(std::string_view name,
               std::string_view label,
               const Spec* recover,
               bool produces_node,
               std::uint32_t tag,
               E body)
        : m_name{name}, m_label{label}, m_recover{recover}, m_produces_node{produces_node},
          m_tag{tag}, m_body{std::make_unique<Body<E, Ctx>>(std::move(body))}
    {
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
    ParseResult skip(Ctx& ctx) const { return m_body->parse(ctx); }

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

    std::string_view m_name;
    std::string_view m_label;
    const RecoverSpec* m_recover;
    // Set for a predicate spec kept in its own type: the predicate's call,
    // bound to the Context's element type.
    bool (*m_call)(const RecoverSpec&, const typename Ctx::value_type&) = nullptr;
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

    // A memo hit, unless the entry was made with failures quiet (the operand
    // of !e, the skipper) and is used where they are not: then the rule runs
    // again, and what it tries is expected here.
    const bool again = !hit.fresh && state.quiet && !ctx.failures_quiet();
    if (!hit.fresh && !again) {
        // Memo hit. If the rule is being evaluated at start_pos this is left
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
        if (state.recovered) {
            // The match was undone, maybe, and its diagnostic with it
            // (Context::undo_diagnostics): used here, it is reported here.
            ctx.record_diagnostic(
                Diagnostic{start_pos, {ExpectedItem{ExpectedKind::RuleLabel, recovery_label()}}});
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
    state.quiet = ctx.failures_quiet();
    state.recovered = false; // the body runs; what it recovers is recorded as it goes
    if (ctx.recoveries()) {
        frame.diag_mark = ctx.diagnostic_mark(); // undone if the rule fails
    }
    const ScopeGuard pop_frame{[&ctx, &frame, &state] {
        state.in_progress = false;
        ctx.lr_pop(&frame);
    }};

    auto inner = grow(ctx, start_pos, state, frame);

    if (!inner.success) {
        // What the body matched before it failed is undone, and what that
        // recovered goes with it (Context::undo_diagnostics).
        if (ctx.recoveries()) {
            ctx.undo_diagnostics(frame.diag_mark);
        }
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
            while (scan < ctx.input_size() && !is_sync(ctx.at(scan))) {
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
            state.recovered = true; // a memo hit of it reports the diagnostic again
            ctx.note_recovery();    // from now on, what undoes a match undoes its diagnostic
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
        // A run of the body that fails, or that does not grow the match, is
        // undone with what it recovered (Context::undo_diagnostics). A run
        // that grows the match holds the one before: the longer match begins
        // with the shorter one, found in the memo, and its recoveries stand.
        if (ctx.recoveries()) {
            frame.tried_mark = ctx.diagnostic_mark();
        }
        auto result = m_body->parse(ctx);
        if (!result.success) {
            if (ctx.recoveries()) {
                ctx.undo_diagnostics(frame.tried_mark);
            }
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
            } else if (ctx.recoveries()) {
                ctx.undo_diagnostics(frame.tried_mark);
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
