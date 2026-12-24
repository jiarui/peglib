// Experimental direct semantic reduction: typed values are produced as each
// rule body matches locally, without TreeNode, CaptureRecord or SemanticEvent.
#pragma once
#include "peglib/capture.h"
#include "peglib/transaction.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{

enum class DirectMatch : std::uint8_t
{
    fail,
    match,
    abort
};

template<class T>
struct DirectResult
{
    using value_type = T;
    DirectMatch status = DirectMatch::fail;
    std::optional<T> value;
};

template<>
struct DirectResult<void>
{
    using value_type = void;
    DirectMatch status = DirectMatch::fail;
};

enum class DirectDemand : std::uint8_t
{
    drop,
    build
};

struct DirectStats
{
    std::size_t rule_evaluations = 0;
    std::size_t build_rules = 0;
    std::size_t drop_rules = 0;
    std::size_t values_constructed = 0;
    std::size_t values_discarded = 0;
    std::size_t actions_called = 0;
    std::size_t action_exceptions = 0;
    std::size_t undo_written = 0;
    std::size_t undo_rewound = 0;
    std::size_t undo_peak_bytes = 0;
    std::size_t list_size_bytes = 0;
    std::size_t list_capacity_bytes = 0;
    std::size_t choice_direct = 0;
    std::size_t choice_groups = 0;
    std::size_t choice_no_match = 0;
    std::size_t choice_generic = 0;
};

template<class T>
struct DirectSlot
{
    alignas(T) unsigned char storage[sizeof(T)];
    bool engaged = false;

    DirectSlot() = default;
    DirectSlot(const DirectSlot&) = delete;
    DirectSlot& operator=(const DirectSlot&) = delete;

    ~DirectSlot() { reset(); }

    void reset() noexcept
    {
        if (engaged) {
            std::destroy_at(ptr());
            engaged = false;
        }
    }

    template<class... A>
    T& emplace(A&&... args)
    {
        reset();
        T* object = new (storage) T(std::forward<A>(args)...);
        engaged = true;
        return *object;
    }

    T* ptr() noexcept { return reinterpret_cast<T*>(storage); }
    const T* ptr() const noexcept { return reinterpret_cast<const T*>(storage); }

    T move_out()
    {
        T value = std::move(*ptr());
        reset();
        return value;
    }
};

struct EmptyTransaction
{
    using Mark = std::monostate;
    Mark mark() const noexcept { return {}; }
    void rewind(Mark) noexcept {}
};

struct EmptyDirectStats
{
};

namespace detail
{
struct DirectStatsPointer
{
    DirectStats* value = nullptr;
    DirectStats* stats() const noexcept { return value; }
};

template<class StatsPolicy>
DirectStats* direct_stats_of(const StatsPolicy& policy) noexcept
{
    if constexpr (requires { policy.stats(); }) {
        return policy.stats();
    } else {
        return nullptr;
    }
}

template<class Transaction>
struct DirectMark
{
    std::size_t input_position = 0;
    typename Transaction::Mark output;
};
} // namespace detail

template<class Transaction>
using DirectMark = detail::DirectMark<Transaction>;

template<class CtxT, class Transaction = EmptyTransaction, class StatsPolicy = EmptyDirectStats,
         bool TrackCut = false>
struct DirectContext
{
    using input_context = CtxT;
    using transaction_type = Transaction;
    static constexpr bool track_cut = TrackCut;
    CtxT* input;
    [[no_unique_address]] Transaction output{};
    [[no_unique_address]] StatsPolicy stats{};
    bool prefix_probe = false;

    explicit DirectContext(CtxT& input_, Transaction transaction = Transaction{},
                           StatsPolicy statistics = StatsPolicy())
        : input{&input_}, output{std::move(transaction)}, stats{std::move(statistics)}
    {}

    std::size_t mark() const noexcept { return input->mark(); }
    bool ended() const noexcept { return input->ended(); }
    std::size_t input_size() const noexcept { return input->input_size(); }
    const typename CtxT::value_type& current() const { return input->current(); }
    const typename CtxT::value_type& at(std::size_t i) const { return input->at(i); }
    void next() noexcept { input->next(); }
    void reset(std::size_t pos) noexcept { input->reset(pos); }
    auto& user() noexcept { return input->user(); }

    template<class... A>
    decltype(auto) slice(A&&... args) const
    {
        return input->slice(std::forward<A>(args)...);
    }

    template<class T, class... A, class Tx = Transaction>
        requires requires(Tx& tx) {
            tx.backend().template make_tracked<T>(tx, std::declval<A>()...);
        }
    auto direct_make_output(A&&... args)
        -> decltype(std::declval<Tx&>().backend().template make_tracked<T>(
            std::declval<Tx&>(), std::declval<A>()...))
    {
        return output.backend().template make_tracked<T>(output, std::forward<A>(args)...);
    }

    template<class Tx = Transaction>
        requires requires(Tx& tx) {
            tx.backend().add_text_tracked(tx, std::declval<std::string_view>());
        }
    auto direct_add_text(std::string_view text)
        -> decltype(std::declval<Tx&>().backend().add_text_tracked(std::declval<Tx&>(), text))
    {
        return output.backend().add_text_tracked(output, text);
    }
};

template<class CtxT, class Transaction, class StatsPolicy, bool TrackCut = false>
class DirectBranch
{
    using Context = DirectContext<CtxT, Transaction, StatsPolicy, TrackCut>;

public:
    DirectBranch(Context& ctx, std::size_t input_position)
        : m_ctx{ctx}, m_mark{input_position, ctx.output.mark()}
    {}

    DirectBranch(const DirectBranch&) = delete;
    DirectBranch& operator=(const DirectBranch&) = delete;

    void commit() noexcept { m_committed = true; }

    void keep_input_on_unwind() noexcept { m_reset_input = false; }

    void rewind() noexcept
    {
        if (!m_committed) {
            m_ctx.output.rewind(m_mark.output);
            m_ctx.input->reset(m_mark.input_position);
            m_committed = true;
        }
    }

    void rewind_output_only() noexcept
    {
        if (!m_committed) {
            m_ctx.output.rewind(m_mark.output);
            m_committed = true;
        }
    }

    ~DirectBranch()
    {
        if (!m_committed) {
            m_ctx.output.rewind(m_mark.output);
            if (m_reset_input) {
                m_ctx.input->reset(m_mark.input_position);
            }
        }
    }

private:
    Context& m_ctx;
    DirectMark<Transaction> m_mark;
    bool m_committed = false;
    bool m_reset_input = true;
};

template<class CtxT, class Transaction, class StatsPolicy, bool TrackCut>
DirectBranch(DirectContext<CtxT, Transaction, StatsPolicy, TrackCut>&, std::size_t)
    -> DirectBranch<CtxT, Transaction, StatsPolicy, TrackCut>;

// Opt-in for a user value/void leaf whose parse() and fold() semantics are
// compatible with the direct executor. Leaves without this trait are rejected
// at the entry instead of being silently routed to another ACT protocol.
template<class E, class = void>
struct direct_custom_leaf : std::false_type
{
};

namespace detail
{

template<class G, class Tag, DirectDemand Demand>
using direct_rule_value_t =
    std::conditional_t<Demand == DirectDemand::drop, void,
                       rule_result<typename G::node_type, Tag>>;

template<class G, class Tag, class CtxT, DirectDemand Demand, bool Skip = true>

template<class InCtx, class E, DirectDemand Demand>
using direct_out_t = std::conditional_t<Demand == DirectDemand::drop, void,
                                        expr_result_t<InCtx, E>>;

template<class DirectR, class... A>
DirectR direct_make_ok(A&&... args)
{
    if constexpr (std::is_void_v<typename DirectR::value_type>) {
        return DirectR{DirectMatch::match};
    } else {
        return DirectR{DirectMatch::match,
                 std::optional<typename DirectR::value_type>{std::in_place,
                                                       std::forward<A>(args)...}};
    }
}

template<class DirectR, class BranchR>
DirectR direct_adopt_result(BranchR&& source)
{
    if constexpr (std::is_void_v<typename DirectR::value_type>) {
        return DirectR{source.status};
    } else {
        if (source.status == DirectMatch::match) {
            return DirectR{source.status, std::move(source.value)};
        }
        return DirectR{source.status};
    }
}

template<class DC>
void direct_note_rule(DC& ctx, bool build)
{
    if (auto* stats = direct_stats_of(ctx.stats)) {
        ++stats->rule_evaluations;
        if (build) {
            ++stats->build_rules;
        } else {
            ++stats->drop_rules;
        }
    }
}

template<class E>
inline constexpr bool direct_custom_leaf_v = direct_custom_leaf<E>::value;

template<class E>
inline constexpr bool is_not_direct_v = false;
template<class A>
inline constexpr bool is_not_direct_v<not_<A>> = true;
template<class E>
inline constexpr bool is_and_direct_v = false;
template<class A>
inline constexpr bool is_and_direct_v<and_<A>> = true;

template<class E>
inline constexpr bool is_commit_direct_v = false;
template<class A>
inline constexpr bool is_commit_direct_v<commit<A>> = true;
template<class E>
inline constexpr bool is_attempt_direct_v = false;
template<class A>
inline constexpr bool is_attempt_direct_v<attempt<A>> = true;

template<class DC, bool Active>
class DirectCutScope
{
public:
    DirectCutScope(typename DC::input_context& input, typename DC::input_context::Scope scope)
        : m_input{input}
    {
        if constexpr (Active) {
            m_input.init_cut(scope);
        } else {
            (void)m_input;
            (void)scope;
        }
    }
    ~DirectCutScope()
    {
        if constexpr (Active) {
            m_input.remove_cut();
        }
    }

private:
    typename DC::input_context& m_input;
};

template<class E, class DC>
auto direct_fold_leaf(DC& ctx, std::size_t start, std::size_t end)
    -> expr_result_t<typename DC::input_context, E>
{
    using InCtx = typename DC::input_context;
    if constexpr (requires { E::template fold<InCtx>(*ctx.input, EventLeaf{start, end}); }) {
        return E::template fold<InCtx>(*ctx.input, EventLeaf{start, end});
    } else {
        TreeNode node{};
        node.start = start;
        node.end = end;
        return E::template fold<InCtx>(*ctx.input, &node);
    }
}

template<class G, class E, class InCtx, bool AllowCut = false, class Seen = typelist<>>
struct direct_supported : std::false_type
{
};

template<class G, class F, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, pred_t<F>, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, any_t, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, eof_t, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, eol_t, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class V, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, ch<V>, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class V, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, rng_t<V>, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, std::size_t N, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, set_t<N>, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, std::size_t N, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, lit_t<N>, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class T, class V, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, tok_is<T, V>, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, eps_t, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class E, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, tok_t<E>, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, std::size_t N, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, tok_lit_t<N>, InCtx, AllowCut, Seen> : std::true_type
{};
template<class G, class F, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, matcher_t<F>, InCtx, AllowCut, Seen> : std::true_type
{};

template<class G, class E, class InCtx, bool AllowCut, class Seen>
    requires(direct_custom_leaf_v<E>)
struct direct_supported<G, E, InCtx, AllowCut, Seen> : std::true_type
{
};

template<class G, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, cut_t, InCtx, AllowCut, Seen>
    : std::bool_constant<AllowCut>
{};
template<class G, class A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, commit<A>, InCtx, AllowCut, Seen>
    : std::bool_constant<AllowCut && direct_supported<G, A, InCtx, AllowCut, Seen>::value>
{};
template<class G, class A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, attempt<A>, InCtx, AllowCut, Seen>
    : std::bool_constant<AllowCut && direct_supported<G, A, InCtx, AllowCut, Seen>::value>
{};

template<class T, class List>
struct direct_type_in_list;
template<class T, class... Ts>
struct direct_type_in_list<T, typelist<Ts...>> : std::bool_constant<(std::is_same_v<T, Ts> || ...)>
{};

template<int Mode, class G, class Tag, bool Skip, class InCtx, bool AllowCut, class List>
struct direct_rule_support_step;

template<class G, class Tag, bool Skip, class InCtx, bool AllowCut, class List>
struct direct_rule_support_step<0, G, Tag, Skip, InCtx, AllowCut, List>
{
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    using NextList = append_t<List, Tag>;
    static constexpr bool value =
        direct_supported<G, Body, InCtx, AllowCut, NextList>::value;
};

template<class G, class Tag, bool Skip, class InCtx, bool AllowCut, class List>
struct direct_rule_support_step<1, G, Tag, Skip, InCtx, AllowCut, List> : std::true_type
{
};

template<class G, class Tag, bool Skip, class InCtx, bool AllowCut, class List>
struct direct_rule_support_step<2, G, Tag, Skip, InCtx, AllowCut, List> : std::false_type
{
};

template<bool SameG, class G, class G2, class Tag, bool Skip, class InCtx, bool AllowCut, class List>
struct direct_rule_support_mode;

template<class G, class G2, class Tag, bool Skip, class InCtx, bool AllowCut, class List>
struct direct_rule_support_mode<false, G, G2, Tag, Skip, InCtx, AllowCut, List>
    : std::integral_constant<int, 2>
{
};

template<class G, class Tag, bool Skip, class InCtx, bool AllowCut, class List>
struct direct_rule_support_mode<true, G, G, Tag, Skip, InCtx, AllowCut, List>
    : std::integral_constant<
          int, Tag::template has_recover<G>()
                   ? 2
                   : (direct_type_in_list<Tag, List>::value ? 1 : 0)>
{
};

template<class G, class G2, class Tag, bool Skip, class InCtx, bool AllowCut, class List>
struct direct_supported<G, bound_rule<G2, Tag, Skip>, InCtx, AllowCut, List>
    : direct_rule_support_step<
          direct_rule_support_mode<std::is_same_v<G, G2>, G, G2, Tag, Skip, InCtx, AllowCut,
                                   List>::value,
          G, Tag, Skip, InCtx, AllowCut, List>
{
};

template<class G, bool Skip, class... A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, seq<Skip, A...>, InCtx, AllowCut, Seen>
    : std::conjunction<direct_supported<G, A, InCtx, AllowCut, Seen>...>
{};
template<class G, class... A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, alt<A...>, InCtx, AllowCut, Seen>
    : std::conjunction<direct_supported<G, A, InCtx, AllowCut, Seen>...>
{};
template<class G, bool Skip, class A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, star<Skip, A>, InCtx, AllowCut, Seen>
    : direct_supported<G, A, InCtx, AllowCut, Seen>
{};
template<class G, bool Skip, class A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, plus<Skip, A>, InCtx, AllowCut, Seen>
    : direct_supported<G, A, InCtx, AllowCut, Seen>
{};
template<class G, bool Skip, class A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, times<Skip, A>, InCtx, AllowCut, Seen>
    : direct_supported<G, A, InCtx, AllowCut, Seen>
{};
template<class G, bool Skip, class A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, opt<Skip, A>, InCtx, AllowCut, Seen>
    : direct_supported<G, A, InCtx, AllowCut, Seen>
{};
template<class G, class A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, not_<A>, InCtx, AllowCut, Seen>
    : direct_supported<G, A, InCtx, AllowCut, Seen>
{};
template<class G, class A, class InCtx, bool AllowCut, class Seen>
struct direct_supported<G, and_<A>, InCtx, AllowCut, Seen>
    : direct_supported<G, A, InCtx, AllowCut, Seen>
{};

template<class G, class Target, class E, class Seen = typelist<>>
struct direct_left_reentry : std::false_type
{};

template<int Mode, class G, class Target, class Tag, bool Skip, class List>
struct direct_lr_ref_step;

template<class G, class Target, class Tag, bool Skip, class List>
struct direct_lr_ref_step<0, G, Target, Tag, Skip, List>
    : direct_left_reentry<G, Target,
                          bind_t<G, decltype(Tag::template body<G>()), Skip>,
                          append_t<List, Tag>>
{
};

template<class G, class Target, class Tag, bool Skip, class List>
struct direct_lr_ref_step<1, G, Target, Tag, Skip, List> : std::true_type
{};

template<class G, class Target, class Tag, bool Skip, class List>
struct direct_lr_ref_step<2, G, Target, Tag, Skip, List> : std::false_type
{};

template<class G, class Target, class G2, class Tag, bool Skip, class List>
struct direct_left_reentry<G, Target, bound_rule<G2, Tag, Skip>, List>
    : direct_lr_ref_step<
          !std::is_same_v<G, G2> ? 2
                                 : (std::is_same_v<Tag, Target>
                                        ? 1
                                        : (direct_type_in_list<Tag, List>::value ? 2 : 0)),
          G, Target, Tag, Skip, List>
{
};

template<bool Skip, class G, class Target, class Seen, class... A>
struct direct_lr_seq;

template<bool Skip, class G, class Target, class Seen, class A>
struct direct_lr_seq<Skip, G, Target, Seen, A>
    : direct_left_reentry<G, Target, A, Seen>
{};

template<bool Skip, class G, class Target, class Seen, class A, class F, class... Rest>
struct direct_lr_seq<Skip, G, Target, Seen, A, F, Rest...>
{
    static constexpr bool value =
        direct_left_reentry<G, Target, A, Seen>::value ||
        (capture_nullable<A, Seen>::value &&
         direct_lr_seq<Skip, G, Target, Seen, F, Rest...>::value);
};

template<bool Skip, class G, class Target, class Seen, class... A>
struct direct_left_reentry<G, Target, seq<Skip, A...>, Seen>
    : direct_lr_seq<Skip, G, Target, Seen, A...>
{};

template<class G, class Target, class Seen, class... A>
struct direct_left_reentry<G, Target, alt<A...>, Seen>
    : std::disjunction<direct_left_reentry<G, Target, A, Seen>...>
{};
template<bool Skip, class G, class Target, class A, class Seen>
struct direct_left_reentry<G, Target, star<Skip, A>, Seen>
    : direct_left_reentry<G, Target, A, Seen>
{};
template<bool Skip, class G, class Target, class A, class Seen>
struct direct_left_reentry<G, Target, plus<Skip, A>, Seen>
    : direct_left_reentry<G, Target, A, Seen>
{};
template<bool Skip, class G, class Target, class A, class Seen>
struct direct_left_reentry<G, Target, times<Skip, A>, Seen>
    : direct_left_reentry<G, Target, A, Seen>
{};
template<bool Skip, class G, class Target, class A, class Seen>
struct direct_left_reentry<G, Target, opt<Skip, A>, Seen>
    : direct_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct direct_left_reentry<G, Target, not_<A>, Seen> : direct_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct direct_left_reentry<G, Target, and_<A>, Seen> : direct_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct direct_left_reentry<G, Target, commit<A>, Seen> : direct_left_reentry<G, Target, A, Seen>
{};
template<class G, class Target, class A, class Seen>
struct direct_left_reentry<G, Target, attempt<A>, Seen> : direct_left_reentry<G, Target, A, Seen>
{};

template<class G, class Tag, class InCtx, bool AllowCut = false>
inline constexpr bool direct_entry_supported_v =
    !requires { G::_peg_skipper; } &&
    direct_supported<G, bound_rule<G, Tag, true>, InCtx, AllowCut>::value &&
    !direct_left_reentry<G, Tag, bind_t<G, decltype(Tag::template body<G>()), true>,
                         typelist<Tag>>::value;

template<class InCtx, class E, DirectDemand Demand>
inline constexpr DirectDemand direct_child_demand_v =
    (Demand == DirectDemand::build && !std::is_void_v<expr_result_t<InCtx, E>>)
        ? DirectDemand::build
        : DirectDemand::drop;

} // namespace detail

template<class E, class CtxT, DirectDemand Demand>
struct DirectOutputPlan
{
    using result_type = detail::direct_out_t<CtxT, E, Demand>;
    static constexpr bool builds_value =
        Demand == DirectDemand::build && !std::is_void_v<detail::expr_result_t<CtxT, E>>;
    static constexpr bool invokes_action = false;
    static constexpr bool needs_span = false;
    static constexpr bool needs_transaction = false;
};

template<class G, class Tag, bool Skip, class CtxT, DirectDemand Demand>
struct DirectOutputPlan<detail::bound_rule<G, Tag, Skip>, CtxT, Demand>
{
    using result_type = detail::direct_rule_value_t<G, Tag, Demand>;
    static constexpr bool builds_value = !std::is_void_v<result_type>;
    static constexpr bool invokes_action =
        Demand == DirectDemand::build && Tag::template has_action<G>();
    static constexpr bool needs_span = invokes_action;
    static constexpr bool needs_transaction = false;
};

template<class G, class Tag, class CtxT, DirectDemand Demand, bool Skip = true>
struct DirectRulePlan
{
    template<class DC>
    static auto run(DC& ctx)
        -> DirectResult<detail::direct_rule_value_t<G, Tag, Demand>>;
};

namespace detail
{

template<class E>
struct direct_is_tok : std::false_type
{};
template<class A>
struct direct_is_tok<tok_t<A>> : std::true_type
{};
template<class E>
inline constexpr bool direct_is_tok_v = direct_is_tok<E>::value;

template<class E>
struct direct_is_tok_lit : std::false_type
{};
template<std::size_t N>
struct direct_is_tok_lit<tok_lit_t<N>> : std::true_type
{};
template<class E>
inline constexpr bool direct_is_tok_lit_v = direct_is_tok_lit<E>::value;

template<class E>
struct direct_is_matcher : std::false_type
{};
template<class F>
struct direct_is_matcher<matcher_t<F>> : std::true_type
{};
template<class E>
inline constexpr bool direct_is_matcher_v = direct_is_matcher<E>::value;

template<class E>
struct direct_bound_info;
template<class G, class Tag, bool Skip>
struct direct_bound_info<bound_rule<G, Tag, Skip>>
{
    using grammar = G;
    using tag = Tag;
    static constexpr bool skip = Skip;
};

template<DirectDemand Demand, class DC, class E>
DirectResult<direct_out_t<typename DC::input_context, E, Demand>>
direct_expr(DC& ctx, const E& e);

template<DirectDemand Demand, bool Skip, class G, class Tag, class DC>
DirectResult<direct_rule_value_t<G, Tag, Demand>> direct_rule_call(DC& ctx);

template<DirectDemand Demand, bool Skip, class G, class Tag, class DC>
DirectResult<direct_rule_value_t<G, Tag, Demand>>
direct_rule_body_planned(DC& ctx, std::size_t start);

template<class T>
void direct_repack_exact(std::vector<T>& values, std::size_t extra = 0)
{
    if (values.capacity() == values.size() + extra) {
        return;
    }
    std::vector<T> exact;
    exact.reserve(values.size() + extra);
    for (auto& value : values) {
        exact.push_back(std::move(value));
    }
    values.swap(exact);
}

template<class G, class Tag, class DirectR, class DC, class... A>
DirectResult<DirectR> direct_call_rule_action(DC& ctx, Span span, A&&... args);

template<class G, class Tag, bool Skip, DirectDemand Demand, class DC, class BV>
DirectResult<direct_rule_value_t<G, Tag, Demand>>
direct_rule_finish_body(DC& ctx, std::size_t start, DirectResult<BV>&& body_result);

template<DirectDemand Demand, bool Skip, class G, class Tag, class DC, class Runner>
DirectResult<direct_rule_value_t<G, Tag, Demand>>
direct_rule_frame_at(DC& ctx, std::size_t rule_start, std::size_t body_start, Runner&& runner);

template<class E>
struct direct_is_pred : std::false_type
{};
template<class F>
struct direct_is_pred<pred_t<F>> : std::true_type
{};

template<class E, class DC>
DirectResult<void> direct_void_leaf(DC& ctx, const E& e)
{
    if (ctx.prefix_probe) {
        if constexpr (direct_is_pred<E>::value) {
            if constexpr (!capture_first_pred_v<std::remove_cvref_t<decltype(e.f)>>) {
                throw CapturePrefixUnsupported{};
            }
        } else if constexpr (!capture_plain_leaf_v<E>) {
            throw CapturePrefixUnsupported{};
        }
    }
    auto result = e.parse(*ctx.input);
    if (result.success) {
        return {DirectMatch::match};
    }
    return {result.aborted ? DirectMatch::abort : DirectMatch::fail};
}

template<class DirectR, class E, class DC>
DirectR direct_value_leaf_result(DC& ctx, const E& e, std::size_t start, std::size_t end, bool ok, bool aborted)
{
    if (!ok) {
        return {aborted ? DirectMatch::abort : DirectMatch::fail};
    }
    if constexpr (std::is_void_v<typename DirectR::value_type>) {
        (void)ctx;
        (void)e;
        (void)start;
        (void)end;
        return {DirectMatch::match};
    } else {
        return direct_make_ok<DirectR>(direct_fold_leaf<E>(ctx, start, end));
    }
}

template<DirectDemand Demand, class DC, class A>
auto direct_tok(DC& ctx, const tok_t<A>& e) -> DirectResult<direct_out_t<typename DC::input_context, tok_t<A>, Demand>>
{
    using DirectR = DirectResult<direct_out_t<typename DC::input_context, tok_t<A>, Demand>>;
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    auto inner = e.inner.parse(input);
    if (!inner.success) {
        return DirectR{inner.aborted ? DirectMatch::abort : DirectMatch::fail};
    }
    if constexpr (Demand == DirectDemand::drop) {
        return DirectR{DirectMatch::match};
    } else {
        return direct_make_ok<DirectR>(direct_fold_leaf<tok_t<A>>(ctx, start, input.mark()));
    }
}

template<DirectDemand Demand, class DC, std::size_t N>
auto direct_tok_lit(DC& ctx, const tok_lit_t<N>& e)
    -> DirectResult<direct_out_t<typename DC::input_context, tok_lit_t<N>, Demand>>
{
    using DirectR = DirectResult<direct_out_t<typename DC::input_context, tok_lit_t<N>, Demand>>;
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    auto lit = lit_t<N>{e.text}.parse(input);
    if (!lit.success) {
        return DirectR{DirectMatch::fail};
    }
    if constexpr (Demand == DirectDemand::drop) {
        return DirectR{DirectMatch::match};
    } else {
        return direct_make_ok<DirectR>(direct_fold_leaf<tok_lit_t<N>>(ctx, start, input.mark()));
    }
}

template<DirectDemand Demand, class DC, class F>
auto direct_matcher(DC& ctx, const matcher_t<F>& e)
    -> DirectResult<direct_out_t<typename DC::input_context, matcher_t<F>, Demand>>
{
    using DirectR = DirectResult<direct_out_t<typename DC::input_context, matcher_t<F>, Demand>>;
    if (ctx.prefix_probe) {
        throw CapturePrefixUnsupported{};
    }
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    std::optional<Span> consumed = e.f(input, Span{start, start});
    if (!consumed) {
        return DirectR{DirectMatch::fail};
    }
    input.reset(consumed->end);
    if constexpr (Demand == DirectDemand::drop) {
        return DirectR{DirectMatch::match};
    } else {
        return direct_make_ok<DirectR>(Span{start, consumed->end});
    }
}

template<class ResultT, std::size_t I, DirectDemand Demand, class DC, bool Skip, class... A, class K,
         class... Acc>
ResultT direct_seq_step(DC& ctx, const seq<Skip, A...>& e, K& k, Acc&&... acc)
{
    if constexpr (I == sizeof...(A)) {
        return k(std::forward<Acc>(acc)...);
    } else {
        if constexpr (I > 0 && Skip) {
            ctx.input->run_skipper();
        }
        using Child = child_type_t<I, child_list<A...>>;
        constexpr DirectDemand ChildDemand = direct_child_demand_v<typename DC::input_context, Child, Demand>;
        using ChildOut = direct_out_t<typename DC::input_context, Child, ChildDemand>;
        auto result = direct_expr<ChildDemand>(ctx, get<I>(e.kids));
        if (result.status != DirectMatch::match) {
            return ResultT{result.status};
        } else if constexpr (std::is_void_v<ChildOut>) {
            return direct_seq_step<ResultT, I + 1, Demand>(ctx, e, k, std::forward<Acc>(acc)...);
        } else {
            return direct_seq_step<ResultT, I + 1, Demand>(
                ctx, e, k, std::forward<Acc>(acc)..., std::move(*result.value));
        }
    }
}

template<class ResultT, DirectDemand Demand, class DC, bool Skip, class... A, class K>
ResultT direct_seq_run(DC& ctx, const seq<Skip, A...>& e, K& k)
{
    const std::size_t start = ctx.input->mark();
    DirectBranch branch{ctx, start};
    ResultT result = direct_seq_step<ResultT, 0, Demand>(ctx, e, k);
    if (result.status == DirectMatch::match) {
        branch.commit();
    }
    return result;
}

template<DirectDemand Demand, class DC, bool Skip, class... A>
auto direct_seq(DC& ctx, const seq<Skip, A...>& e)
    -> DirectResult<direct_out_t<typename DC::input_context, seq<Skip, A...>, Demand>>
{
    using Out = direct_out_t<typename DC::input_context, seq<Skip, A...>, Demand>;
    using DirectR = DirectResult<Out>;
    auto k = [](auto&&... values) -> DirectR {
        return direct_make_ok<DirectR>(std::forward<decltype(values)>(values)...);
    };
    return direct_seq_run<DirectR, Demand>(ctx, e, k);
}

template<std::size_t I, DirectDemand Demand, bool Factor = true, class... A, class DC>
auto direct_alt_ordered(DC& ctx, const alt<A...>& e, std::size_t start)
    -> DirectResult<direct_out_t<typename DC::input_context, alt<A...>, Demand>>;

template<std::size_t Idx, class DC, class... A, class PV>
auto direct_factored_rule_for(DC& ctx, const alt<A...>& e, std::size_t start,
                              std::size_t prefix_end, std::optional<PV>& prefix_value)
{
    (void)e;
    using InCtx = typename DC::input_context;
    using BranchExpr = child_type_t<Idx, child_list<A...>>;
    using BInfo = direct_bound_info<BranchExpr>;
    using G = typename BInfo::grammar;
    using Tag = typename BInfo::tag;
    static constexpr bool RuleSkip = BInfo::skip;
    using Body = bind_t<G, decltype(Tag::template body<G>()), RuleSkip>;
    using Shape = capture_body_prefix<Body, RuleSkip>;
    using BodyOut = expr_result_t<InCtx, Body>;
    using RuleOut = direct_rule_value_t<G, Tag, DirectDemand::build>;
    using RR = DirectResult<RuleOut>;
    const auto& body = capture_body<G, Tag, RuleSkip>();

    return direct_rule_frame_at<DirectDemand::build, RuleSkip, G, Tag>(
        ctx, start, prefix_end, [&](DC& c, std::size_t rule_start) -> RR {
            if constexpr (Shape::whole) {
                DirectResult<BodyOut> body_r =
                    direct_make_ok<DirectResult<BodyOut>>(std::move(*prefix_value));
                return direct_rule_finish_body<G, Tag, RuleSkip, DirectDemand::build>(
                    c, rule_start, std::move(body_r));
            } else {
                auto k = [&](auto&&... rest_values) -> DirectResult<BodyOut> {
                    return direct_make_ok<DirectResult<BodyOut>>(
                        std::move(*prefix_value),
                        std::forward<decltype(rest_values)>(rest_values)...);
                };
                auto body_r = direct_seq_step<DirectResult<BodyOut>, 1, DirectDemand::build>(
                    c, body, k);
                return direct_rule_finish_body<G, Tag, RuleSkip, DirectDemand::build>(
                    c, rule_start, std::move(body_r));
            }
        });
}

template<std::size_t I, std::size_t End, class Prefix, class... A, class DC, class PV>
DirectResult<direct_out_t<typename DC::input_context, alt<A...>, DirectDemand::build>>
direct_factored_branches(DC& ctx, const alt<A...>& e, std::size_t start,
                         std::size_t prefix_end, std::optional<PV>& prefix_value)
{
    using Alt = alt<A...>;
    using DirectR = DirectResult<direct_out_t<typename DC::input_context, Alt, DirectDemand::build>>;
    if constexpr (I == End) {
        return DirectR{DirectMatch::fail};
    } else {
        auto result = direct_factored_rule_for<I>(ctx, e, start, prefix_end, prefix_value);
        if (result.status == DirectMatch::match) {
            return direct_adopt_result<DirectR>(std::move(result));
        }
        if (result.status == DirectMatch::abort ||
            (DC::track_cut && ctx.input->cut_here())) {
            return DirectR{DirectMatch::abort};
        }
        ctx.input->reset(start);
        return direct_factored_branches<I + 1, End, Prefix>(ctx, e, start, prefix_end,
                                                           prefix_value);
    }
}

template<std::size_t I, std::size_t End, class G, class List, class InCtx>
consteval bool direct_factored_allowed_value()
{
    return []<std::size_t... K>(std::index_sequence<K...>) {
        return (( !direct_separated_list_action<
                    G, typename child_type_t<I + K, List>::tag, InCtx>()) && ...);
    }(std::make_index_sequence<End - I>{});
}

template<std::size_t I, std::size_t Count, class Prefix, class... A, class DC>
auto direct_factored_alt(DC& ctx, const alt<A...>& e, std::size_t start)
    -> DirectResult<direct_out_t<typename DC::input_context, alt<A...>, DirectDemand::build>>
{
    using InCtx = typename DC::input_context;
    using Alt = alt<A...>;
    using DirectR = DirectResult<direct_out_t<typename DC::input_context, Alt, DirectDemand::build>>;
    auto& input = *ctx.input;
    DirectBranch group_branch{ctx, start};
    DirectResult<direct_out_t<InCtx, Prefix, DirectDemand::build>> prefix{DirectMatch::fail};
    bool unsupported = false;
    {
        const bool previous = std::exchange(ctx.prefix_probe, true);
        const ScopeGuard restore_probe{[&ctx, previous] { ctx.prefix_probe = previous; }};
        try {
            prefix = direct_expr<DirectDemand::build>(ctx, Prefix{});
        } catch (const CapturePrefixUnsupported&) {
            unsupported = true;
        }
    }
    if (unsupported || prefix.status != DirectMatch::match) {
        group_branch.rewind();
        input.reset(start);
        return direct_alt_ordered<I, DirectDemand::build, false>(ctx, e, start);
    }
    const std::size_t prefix_end = input.mark();
    auto factored = direct_factored_branches<I, I + Count, Prefix>(
        ctx, e, start, prefix_end, prefix.value);
    if (factored.status == DirectMatch::match) {
        group_branch.commit();
        return direct_adopt_result<DirectR>(std::move(factored));
    }
    if (factored.status == DirectMatch::abort || (DC::track_cut && input.cut_here())) {
        group_branch.rewind_output_only();
        return DirectR{DirectMatch::abort};
    }
    group_branch.rewind();
    input.reset(start);
    return direct_alt_ordered<I + Count, DirectDemand::build>(ctx, e, start);
}

template<std::size_t I, DirectDemand Demand, bool Factor, class... A, class DC>
auto direct_alt_ordered(DC& ctx, const alt<A...>& e, std::size_t start)
    -> DirectResult<direct_out_t<typename DC::input_context, alt<A...>, Demand>>
{
    using Alt = alt<A...>;
    using DirectR = DirectResult<direct_out_t<typename DC::input_context, Alt, Demand>>;
    if constexpr (I == sizeof...(A)) {
        return DirectR{DirectMatch::fail};
    } else {
        using BranchType = child_type_t<I, child_list<A...>>;
        using Info = StaticInfo<BranchType>;
        if constexpr (Info::dispatchable) {
            if (!Info::matches(*ctx.input, get<I>(e.kids))) {
                Info::fail(*ctx.input, get<I>(e.kids));
                return direct_alt_ordered<I + 1, Demand>(ctx, e, start);
            }
        }
        auto run_one = [&]() -> DirectR {
            DirectMatch status = DirectMatch::fail;
            {
                DirectBranch branch{ctx, start};
                constexpr DirectDemand BranchDemand =
                    direct_child_demand_v<typename DC::input_context, BranchType, Demand>;
                auto result = direct_expr<BranchDemand>(ctx, get<I>(e.kids));
                if (result.status == DirectMatch::match) {
                    branch.commit();
                    return direct_adopt_result<DirectR>(std::move(result));
                }
                status = result.status;
                const bool keep_position =
                    status == DirectMatch::abort ||
                    (DC::track_cut && ctx.input->cut_here());
                if (keep_position) {
                    branch.keep_input_on_unwind();
                }
            }
            if (status == DirectMatch::abort || (DC::track_cut && ctx.input->cut_here())) {
                return DirectR{DirectMatch::abort};
            }
            return direct_alt_ordered<I + 1, Demand>(ctx, e, start);
        };
        using PrefixPlan = capture_prefix_plan<I, A...>;
        using PrefixType = typename PrefixPlan::Prefix;
        if constexpr (Factor && Demand == DirectDemand::build && PrefixPlan::enabled &&
                      capture_prefix_node<PrefixType, typename DC::input_context>::value) {
            using FactG = typename direct_bound_info<PrefixType>::grammar;
            constexpr std::size_t GroupEnd = I + PrefixPlan::count;
            if constexpr (direct_factored_allowed_value<I, GroupEnd, FactG,
                                                      child_list<A...>, typename DC::input_context>()) {
                return direct_factored_alt<I, PrefixPlan::count, PrefixType>(ctx, e, start);
            } else {
                return run_one();
            }
        } else {
            return run_one();
        }
    }
}

template<std::size_t I, class... A, class DC>
void direct_alt_skipped_before(DC& ctx, const alt<A...>& e, std::uint32_t first)
{
    if constexpr (I < sizeof...(A)) {
        if (I == first) {
            return;
        }
        using Branch = child_type_t<I, child_list<A...>>;
        using Info = StaticInfo<Branch>;
        if constexpr (Info::dispatchable) {
            Info::fail(*ctx.input, get<I>(e.kids));
        }
        direct_alt_skipped_before<I + 1>(ctx, e, first);
    }
}

#define PEGLIB_DETAIL_DIRECT_CHOICE_CASE(I)                                                        \
    case I:                                                                                        \
        if constexpr (I < sizeof...(A)) {                                                         \
            return direct_alt_ordered<I, Demand>(ctx, e, start);                                  \
        } else {                                                                                   \
            return DirectR{DirectMatch::fail};                                                           \
        }

template<DirectDemand Demand, class... A, class DC, std::size_t... I>
DirectResult<direct_out_t<typename DC::input_context, alt<A...>, Demand>>
direct_alt_dispatch(DC& ctx, const alt<A...>& e, std::size_t start, std::uint32_t first,
                    std::index_sequence<I...>)
{
    using DirectR = DirectResult<direct_out_t<typename DC::input_context, alt<A...>, Demand>>;
    if (first == 0) {
        return direct_alt_ordered<0, Demand>(ctx, e, start);
    }
    if constexpr (sizeof...(A) <= 32) {
        switch (first) {
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(0)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(1)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(2)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(3)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(4)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(5)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(6)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(7)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(8)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(9)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(10)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(11)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(12)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(13)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(14)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(15)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(16)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(17)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(18)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(19)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(20)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(21)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(22)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(23)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(24)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(25)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(26)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(27)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(28)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(29)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(30)
            PEGLIB_DETAIL_DIRECT_CHOICE_CASE(31)
            default:
                return DirectR{DirectMatch::fail};
        }
    } else {
        using Runner = DirectR (*)(DC&, const alt<A...>&, std::size_t);
        static constexpr Runner runners[] = {
            [](DC& c, const alt<A...>& value, std::size_t position) -> DirectR {
                return direct_alt_ordered<I, Demand>(c, value, position);
            }...};
        return runners[first](ctx, e, start);
    }
}

#undef PEGLIB_DETAIL_DIRECT_CHOICE_CASE

template<DirectDemand Demand, class... A, class DC>
auto direct_alt_choice(DC& ctx, const alt<A...>& e,
                       const CaptureChoicePlan<alt<A...>, typename DC::input_context>& plan)
    -> DirectResult<direct_out_t<typename DC::input_context, alt<A...>, Demand>>
{
    using DirectR = DirectResult<direct_out_t<typename DC::input_context, alt<A...>, Demand>>;
    DirectCutScope<DC, DC::track_cut && capture_requires_cut_scope<alt<A...>>::value>
        cut_scope{*ctx.input, DC::input_context::Scope::alt};
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    DirectBranch branch{ctx, start};
    auto choice = plan.choose(input);
    if (choice.first == 0 && choice.result != CaptureChoiceResult::no_match) {
        choice.result = CaptureChoiceResult::generic;
    }
    direct_alt_skipped_before<0>(ctx, e, choice.first);
    if (auto* stats = direct_stats_of(ctx.stats)) {
        switch (choice.result) {
        case CaptureChoiceResult::direct:
            ++stats->choice_direct;
            break;
        case CaptureChoiceResult::group:
            ++stats->choice_groups;
            break;
        case CaptureChoiceResult::no_match:
            ++stats->choice_no_match;
            break;
        case CaptureChoiceResult::generic:
            ++stats->choice_generic;
            break;
        }
    }
    if (choice.result == CaptureChoiceResult::no_match) {
        return DirectR{DirectMatch::fail};
    }
    DirectR result = direct_alt_dispatch<Demand>(ctx, e, start, choice.first,
                                           std::index_sequence_for<A...>{});
    if (result.status == DirectMatch::match) {
        branch.commit();
    } else if (result.status == DirectMatch::abort) {
        branch.keep_input_on_unwind();
    }
    return result;
}

template<DirectDemand Demand, class... A, class DC>
auto direct_alt(DC& ctx, const alt<A...>& e)
    -> DirectResult<direct_out_t<typename DC::input_context, alt<A...>, Demand>>
{
    DirectCutScope<DC, DC::track_cut && capture_requires_cut_scope<alt<A...>>::value>
        cut_scope{*ctx.input, DC::input_context::Scope::alt};
    return direct_alt_ordered<0, Demand>(ctx, e, ctx.input->mark());
}

template<class E>
struct direct_tok_scalar : std::false_type
{};
template<class Inner>
struct direct_tok_scalar<tok_t<Inner>> : std::bool_constant<capture_scalar_leaf_v<Inner>>
{};

template<bool Skip, DirectDemand Demand, class Rep, class DC, class A>
auto direct_scalar_repeat(DC& ctx, const A& e, std::size_t min_rep)
    -> DirectResult<direct_out_t<typename DC::input_context, Rep, Demand>>
{
    using InCtx = typename DC::input_context;
    using DirectR = DirectResult<direct_out_t<InCtx, Rep, Demand>>;
    auto& input = *ctx.input;
    DirectCutScope<DC, DC::track_cut> cut_scope{input, DC::input_context::Scope::rep};
    const std::size_t initial = input.mark();
    DirectBranch branch{ctx, initial};
    std::size_t count = 0;

    if constexpr (capture_scalar_leaf_v<A>) {
        const auto* data = input.contiguous_data();
        if (data != nullptr) {
            using Element = typename InCtx::value_type;
            const Element* position = data + initial;
            const Element* const end = data + input.input_size();
            CaptureElementProbe<const Element> probe{position};
            while (position < end) {
                probe.element = position;
                if (!capture_leaf_matches_exact(probe, e)) {
                    break;
                }
                ++position;
            }
            count = static_cast<std::size_t>(position - data) - initial;
            input.reset(initial + count);
        } else {
            while (capture_leaf_matches_exact(input, e)) {
                input.next();
                ++count;
            }
        }
        capture_first<A>::fail(input, e);
        if (count < min_rep) {
            return DirectR{DirectMatch::fail};
        }
        branch.commit();
        return DirectR{DirectMatch::match};
    } else {
        const auto& inner = e.inner;
        const auto* data = input.contiguous_data();
        std::size_t end_position = initial;
        if (data != nullptr) {
            using Element = typename InCtx::value_type;
            const Element* position = data + initial;
            const Element* const limit = data + input.input_size();
            CaptureElementProbe<const Element> probe{position};
            while (position < limit) {
                probe.element = position;
                if (!capture_leaf_matches_exact(probe, inner)) {
                    break;
                }
                ++position;
            }
            end_position = static_cast<std::size_t>(position - data);
            count = end_position - initial;
            input.reset(end_position);
        } else {
            while (capture_leaf_matches_exact(input, inner)) {
                input.next();
                ++count;
            }
            end_position = input.mark();
        }
        capture_first<A>::fail(input, e);
        if (count < min_rep) {
            return DirectR{DirectMatch::fail};
        }
        if constexpr (Demand == DirectDemand::drop) {
            branch.commit();
            return DirectR{DirectMatch::match};
        } else {
            using ItemValue = expr_result_t<InCtx, A>;
            std::vector<ItemValue> values;
            values.reserve(count);
            for (std::size_t pos = initial; pos < end_position; ++pos) {
                values.push_back(direct_fold_leaf<A>(ctx, pos, pos + 1));
            }
            input.reset(end_position);
            branch.commit();
            if (auto* stats = direct_stats_of(ctx.stats)) {
                stats->list_size_bytes += values.size() * sizeof(ItemValue);
                stats->list_capacity_bytes += values.capacity() * sizeof(ItemValue);
            }
            return direct_make_ok<DirectR>(std::move(values));
        }
    }
}

template<class E>
inline constexpr bool direct_skip_of_v = false;
template<bool S, class A>
inline constexpr bool direct_skip_of_v<star<S, A>> = S;
template<bool S, class A>
inline constexpr bool direct_skip_of_v<plus<S, A>> = S;
template<bool S, class A>
inline constexpr bool direct_skip_of_v<times<S, A>> = S;

template<DirectDemand Demand, class Rep, class DC, class A>
auto direct_repeat_generic(DC& ctx, const Rep& rep, const A& e, std::size_t min_rep, std::int64_t max_rep)
    -> DirectResult<direct_out_t<typename DC::input_context, Rep, Demand>>
{
    (void)rep;
    using InCtx = typename DC::input_context;
    using DirectR = DirectResult<direct_out_t<InCtx, Rep, Demand>>;
    constexpr bool KeepItems = Demand == DirectDemand::build && !std::is_void_v<expr_result_t<InCtx, A>>;
    constexpr DirectDemand ChildDemand = direct_child_demand_v<InCtx, A, Demand>;
    using ChildOut = direct_out_t<InCtx, A, ChildDemand>;
    auto& input = *ctx.input;
    const bool unbounded = max_rep < 0;
    DirectCutScope<DC, DC::track_cut> cut_scope{
        input, unbounded ? DC::input_context::Scope::rep : DC::input_context::Scope::bounded};
    const std::size_t initial = input.mark();
    DirectBranch outer{ctx, initial};
    using StoredItem = std::conditional_t<KeepItems, expr_result_t<InCtx, A>, int>;
    std::vector<StoredItem> values;
    if constexpr (KeepItems) {
        if (max_rep >= 0) {
            values.reserve(static_cast<std::size_t>(max_rep));
        }
    }
    std::size_t count = 0;
    std::size_t last_success = initial;
    bool failed = false;

    while (max_rep < 0 || count < static_cast<std::size_t>(max_rep)) {
        {
            DirectBranch iteration{ctx, last_success};
            if constexpr (direct_skip_of_v<Rep>) {
                if (count > 0) {
                    input.run_skipper();
                }
            }
            const std::size_t before = input.mark();
            using RepFirst = capture_repetition_first<A>;
            if constexpr (RepFirst::known && !RepFirst::nullable) {
                if (!RepFirst::matches(input, e)) {
                    RepFirst::fail(input, e);
                    failed = true;
                    break;
                }
            }
            auto result = direct_expr<ChildDemand>(ctx, e);
            if (result.status != DirectMatch::match) {
                if (result.status == DirectMatch::abort) {
                    return DirectR{DirectMatch::abort};
                }
                failed = true;
                break;
            } else {
                if constexpr (KeepItems) {
                    if constexpr (!std::is_void_v<ChildOut>) {
                        values.push_back(std::move(*result.value));
                    }
                }
                ++count;
                last_success = input.mark();
                if constexpr (DC::track_cut) {
                    input.iteration_matched(last_success);
                }
                const bool no_progress = input.mark() == before;
                iteration.commit();
                if (no_progress) {
                    break;
                }
            }
        }
    }
    if (count < min_rep) {
        return DirectR{DirectMatch::fail};
    }
    if (failed) {
        input.reset(last_success);
    }
    if constexpr (KeepItems) {
        direct_repack_exact(values);
        if (auto* stats = direct_stats_of(ctx.stats)) {
            stats->list_size_bytes += values.size() * sizeof(StoredItem);
            stats->list_capacity_bytes += values.capacity() * sizeof(StoredItem);
        }
    }
    outer.commit();
    if constexpr (KeepItems) {
        return direct_make_ok<DirectR>(std::move(values));
    } else {
        return DirectR{DirectMatch::match};
    }
}


template<DirectDemand Demand, class DC, bool Skip, class A>
auto direct_opt(DC& ctx, const opt<Skip, A>& e)
    -> DirectResult<direct_out_t<typename DC::input_context, opt<Skip, A>, Demand>>
{
    using InCtx = typename DC::input_context;
    using DirectR = DirectResult<direct_out_t<InCtx, opt<Skip, A>, Demand>>;
    constexpr bool KeepItem = Demand == DirectDemand::build && !std::is_void_v<expr_result_t<InCtx, A>>;
    constexpr DirectDemand ChildDemand = direct_child_demand_v<InCtx, A, Demand>;
    auto& input = *ctx.input;
    DirectCutScope<DC, DC::track_cut> cut_scope{input, DC::input_context::Scope::bounded};
    const std::size_t initial = input.mark();
    DirectBranch outer{ctx, initial};
    std::optional<std::conditional_t<KeepItem, expr_result_t<InCtx, A>, int>> item;
    {
        DirectBranch iteration{ctx, initial};
        using OptFirst = capture_repetition_first<A>;
        if constexpr (OptFirst::known && !OptFirst::nullable) {
            if (!OptFirst::matches(input, e.kid)) {
                OptFirst::fail(input, e.kid);
                iteration.commit();
                outer.commit();
                return direct_make_ok<DirectR>();
            }
        }
        auto result = direct_expr<ChildDemand>(ctx, e.kid);
        if (result.status == DirectMatch::match) {
            if constexpr (KeepItem) {
                item.emplace(std::move(*result.value));
            }
            iteration.commit();
        } else if (result.status == DirectMatch::abort) {
            return DirectR{DirectMatch::abort};
        }
    }
    outer.commit();
    if constexpr (KeepItem) {
        return direct_make_ok<DirectR>(std::move(item));
    } else {
        return direct_make_ok<DirectR>();
    }
}

template<class DC, class A, class Child>
DirectResult<void> direct_predicate(DC& ctx, const A& e, Child&& child, bool negate)
{
    (void)e;
    auto& input = *ctx.input;
    DirectCutScope<DC, DC::track_cut && capture_requires_cut_scope<A>::value>
        cut_scope{input, DC::input_context::Scope::pred};
    const std::size_t start = input.mark();
    DirectBranch branch{ctx, start};
    branch.keep_input_on_unwind();
    DirectMatch child_status = DirectMatch::fail;
    bool aborted = false;
    {
        if (negate) {
            input.quiet_failures();
        }
        const ScopeGuard loud_again{[&input, negate] {
            if (negate) {
                input.unquiet_failures();
            }
        }};
        auto result = child(ctx);
        child_status = result.status;
        aborted = result.status == DirectMatch::abort;
    }
    input.reset(start);
    branch.rewind_output_only();
    if (aborted) {
        return {DirectMatch::abort};
    }
    const bool ok = negate ? child_status != DirectMatch::match : child_status == DirectMatch::match;
    return {ok ? DirectMatch::match : DirectMatch::fail};
}

template<bool OneVector, class DC, bool Skip, class... A>
auto direct_separated_list_build(DC& ctx, const seq<Skip, A...>& e)
{
    using InCtx = typename DC::input_context;
    using E = seq<Skip, A...>;
    using Shape = SeparatedListShape<E>;
    using Item = typename Shape::ItemType;
    using Sep = typename Shape::Separator;
    using RItem = expr_result_t<InCtx, Item>;
    using Suffix = typename Shape::Suffix;
    using BodyOut = expr_result_t<InCtx, E>;
    using Out = std::conditional_t<OneVector, std::vector<RItem>, BodyOut>;
    using DirectR = DirectResult<Out>;
    using SepFirst = StaticInfo<Sep>;

    auto& input = *ctx.input;
    const std::size_t initial = input.mark();
    DirectBranch outer{ctx, initial};
    auto first_r = direct_expr<DirectDemand::build>(ctx, get<0>(e.kids));
    if (first_r.status != DirectMatch::match) {
        return DirectR{first_r.status};
    }
    if constexpr (Shape::skip) {
        input.run_skipper();
    }
    const auto& suffix = get<1>(e.kids).kid;
    const auto& separator = get<0>(suffix.kids);
    const auto& item = get<1>(suffix.kids);
    [[maybe_unused]] std::optional<RItem> first;
    [[maybe_unused]] std::vector<RItem> rest;
    [[maybe_unused]] std::vector<RItem> all;
    if constexpr (OneVector) {
        all.push_back(std::move(*first_r.value));
    } else {
        first.emplace(std::move(*first_r.value));
    }
    first_r.value.reset();

    std::size_t count = 0;
    std::size_t last_success = input.mark();
    bool failed = false;
    while (true) {
        {
            DirectBranch iteration{ctx, last_success};
            if constexpr (Shape::skip) {
                if (count > 0) {
                    input.run_skipper();
                }
            }
            const std::size_t before = input.mark();
            if (!SepFirst::matches(input, separator)) {
                SepFirst::fail(input, separator);
                failed = true;
                break;
            }
            auto sep_r = direct_expr<DirectDemand::drop>(ctx, separator);
            DirectMatch item_status = DirectMatch::fail;
            std::optional<RItem> item_value;
            if (sep_r.status == DirectMatch::match) {
                if constexpr (Shape::skip) {
                    input.run_skipper();
                }
                auto item_r = direct_expr<DirectDemand::build>(ctx, item);
                item_status = item_r.status;
                if (item_r.status == DirectMatch::match) {
                    item_value.emplace(std::move(*item_r.value));
                } else if (item_r.status == DirectMatch::abort) {
                    return DirectR{DirectMatch::abort};
                }
            } else if (sep_r.status == DirectMatch::abort) {
                return DirectR{DirectMatch::abort};
            }
            if (item_status != DirectMatch::match) {
                failed = true;
                break;
            }
            if constexpr (OneVector) {
                all.push_back(std::move(*item_value));
            } else {
                rest.push_back(std::move(*item_value));
            }
            ++count;
            last_success = input.mark();
            iteration.commit();
            (void)before;
            if (input.mark() == before) {
                break;
            }
        }
    }
    if (count < Shape::minimum) {
        return DirectR{DirectMatch::fail};
    }
    if (failed) {
        input.reset(last_success);
    }
    if constexpr (OneVector) {
        if (all.capacity() != all.size()) {
            all.shrink_to_fit();
        }
    } else {
        direct_repack_exact(rest, 1);
    }
    outer.commit();
    if constexpr (OneVector) {
        return direct_make_ok<DirectR>(std::move(all));
    } else {
        return DirectR{DirectMatch::match, std::optional<BodyOut>{
                                       std::in_place, std::move(*first), std::move(rest)}};
    }
}

template<class DC, bool Skip, class... A>
DirectResult<void> direct_separated_list_drop(DC& ctx, const seq<Skip, A...>& e)
{
    using E = seq<Skip, A...>;
    using Shape = SeparatedListShape<E>;
    using Sep = typename Shape::Separator;
    using SepFirst = StaticInfo<Sep>;
    auto& input = *ctx.input;
    const std::size_t initial = input.mark();
    DirectBranch outer{ctx, initial};
    auto first = direct_expr<DirectDemand::drop>(ctx, get<0>(e.kids));
    if (first.status != DirectMatch::match) {
        return {first.status};
    }
    if constexpr (Shape::skip) {
        input.run_skipper();
    }
    const auto& suffix = get<1>(e.kids).kid;
    const auto& separator = get<0>(suffix.kids);
    const auto& item = get<1>(suffix.kids);
    std::size_t count = 0;
    std::size_t last_success = input.mark();
    bool failed = false;
    while (true) {
        {
            DirectBranch iteration{ctx, last_success};
            if constexpr (Shape::skip) {
                if (count > 0) {
                    input.run_skipper();
                }
            }
            const std::size_t before = input.mark();
            if (!SepFirst::matches(input, separator)) {
                SepFirst::fail(input, separator);
                failed = true;
                break;
            }
            auto sep_r = direct_expr<DirectDemand::drop>(ctx, separator);
            if (sep_r.status != DirectMatch::match) {
                if (sep_r.status == DirectMatch::abort) {
                    return {DirectMatch::abort};
                }
                failed = true;
                break;
            }
            if constexpr (Shape::skip) {
                input.run_skipper();
            }
            auto item_r = direct_expr<DirectDemand::drop>(ctx, item);
            if (item_r.status != DirectMatch::match) {
                if (item_r.status == DirectMatch::abort) {
                    return {DirectMatch::abort};
                }
                failed = true;
                break;
            }
            ++count;
            last_success = input.mark();
            iteration.commit();
            if (input.mark() == before) {
                break;
            }
        }
    }
    if (count < Shape::minimum) {
        return {DirectMatch::fail};
    }
    if (failed) {
        input.reset(last_success);
    }
    outer.commit();
    return {DirectMatch::match};
}

template<class G, class Tag, class DirectR, class DC, class... A>
DirectResult<DirectR> direct_call_rule_action(DC& ctx, Span span, A&&... args)
{
    using InCtx = typename DC::input_context;
    static_assert(action_fits<G, Tag, InCtx>(),
                  "peglib: ACT(name) does not fit the rule body's direct result");
    if (auto* stats = direct_stats_of(ctx.stats)) {
        ++stats->actions_called;
    }
    try {
        constexpr auto act = Tag::template action<G>();
        auto call_with = [&](auto& action_input) -> DirectResult<DirectR> {
            if constexpr (std::is_void_v<DirectR>) {
                invoke_action<DirectR>(act, action_input, span, std::forward<A>(args)...);
                return {DirectMatch::match};
            } else {
                return direct_make_ok<DirectResult<DirectR>>(
                    invoke_action<DirectR>(act, action_input, span, std::forward<A>(args)...));
            }
        };
        if constexpr (requires { ctx.output.backend(); }) {
            using Act = std::remove_cv_t<decltype(Tag::template action<G>())>;
            if constexpr (action_matches_v<Act, DC, DirectR, typelist<A...>>) {
                return call_with(ctx);
            } else {
                return call_with(*ctx.input);
            }
        } else {
            return call_with(*ctx.input);
        }
    } catch (...) {
        if (auto* stats = direct_stats_of(ctx.stats)) {
            ++stats->action_exceptions;
        }
        throw;
    }
}

template<class G, class Tag, bool Skip, DirectDemand Demand, class DC, class BV>
DirectResult<direct_rule_value_t<G, Tag, Demand>>
direct_rule_finish_body(DC& ctx, std::size_t start, DirectResult<BV>&& body_result)
{
    using RuleResult = rule_result<typename G::node_type, Tag>;
    using DirectR = DirectResult<direct_rule_value_t<G, Tag, Demand>>;
    if (body_result.status != DirectMatch::match) {
        return DirectR{body_result.status};
    }
    if constexpr (Demand == DirectDemand::drop) {
        return DirectR{DirectMatch::match};
    } else if constexpr (Tag::template has_action<G>()) {
        const Span span{start, ctx.input->mark()};
        if constexpr (std::is_void_v<BV>) {
            return direct_call_rule_action<G, Tag, RuleResult>(ctx, span);
        } else if constexpr (is_tuple_v<BV>) {
            return std::apply(
                [&](auto&&... values) {
                    return direct_call_rule_action<G, Tag, RuleResult>(
                        ctx, span, std::move(values)...);
                },
                std::move(*body_result.value));
        } else {
            return direct_call_rule_action<G, Tag, RuleResult>(ctx, span,
                                                               std::move(*body_result.value));
        }
    } else if constexpr (std::is_void_v<RuleResult>) {
        return DirectR{DirectMatch::match};
    } else if constexpr (std::is_void_v<BV>) {
        static_assert(std::is_default_constructible_v<RuleResult>,
                      "peglib: a rule without ACT whose body is void yields a default value");
        return direct_make_ok<DirectR>();
    } else {
        return DirectR{DirectMatch::match, std::move(body_result.value)};
    }
}

template<DirectDemand Demand, bool Skip, class G, class Tag, class DC, class Runner>
DirectResult<direct_rule_value_t<G, Tag, Demand>>
direct_rule_frame_at(DC& ctx, std::size_t rule_start, std::size_t body_start, Runner&& runner)
{
    using DirectR = DirectResult<direct_rule_value_t<G, Tag, Demand>>;
    using InCtx = typename DC::input_context;
    direct_note_rule(ctx, Demand == DirectDemand::build);
    auto& input = *ctx.input;
    DirectBranch branch{ctx, rule_start};
    DirectR result{DirectMatch::fail};
    if constexpr (DC::track_cut) {
        const auto& lr_identity = rule_entity<G, Tag, InCtx, Skip>();
        typename InCtx::LRFrame frame{&lr_identity, rule_start, false, input.lr_top()};
        frame.cut_depth = static_cast<std::uint32_t>(input.cut_depth());
        const std::uint32_t quiet = input.open_rule(frame.quiet_call);
        input.lr_push(&frame);
        {
            const ScopeGuard pop_frame{[&input, &frame, quiet] {
                input.restore_quiet(quiet);
                input.lr_pop(&frame);
            }};
            input.reset(body_start);
            result = runner(ctx, rule_start);
            input.merge_failure(frame.history, frame.working);
            frame.working = {};
            if (result.status != DirectMatch::match) {
                input.reset(rule_start);
                record_capture_input_failure<G, Tag, Skip>(input, rule_start);
                input.merge_failure(frame.history, frame.working);
                frame.working = {};
            }
        }
        if (!frame.quiet_call) {
            input.absorb(frame.history);
        }
    } else if constexpr (InCtx::diagnostics_enabled) {
        typename InCtx::DiagnosticFrame frame;
        const std::uint32_t quiet = input.open_rule(frame.quiet_call);
        input.diagnostic_push(&frame);
        {
            const ScopeGuard pop_frame{[&input, &frame, quiet] {
                input.restore_quiet(quiet);
                input.diagnostic_pop(&frame);
            }};
            input.reset(body_start);
            result = runner(ctx, rule_start);
            if (result.status != DirectMatch::match) {
                input.reset(rule_start);
                record_capture_input_failure<G, Tag, Skip>(input, rule_start);
            }
        }
        if (!frame.quiet_call) {
            input.absorb(frame.working);
        }
    } else {
        input.reset(body_start);
        result = runner(ctx, rule_start);
        if (result.status != DirectMatch::match) {
            input.reset(rule_start);
        }
    }
    if (result.status == DirectMatch::match) {
        branch.commit();
    }
    return result;
}

template<DirectDemand Demand, bool Skip, class G, class Tag, class DC, class Runner>
DirectResult<direct_rule_value_t<G, Tag, Demand>>
direct_rule_with_runner(DC& ctx, Runner&& runner)
{
    const std::size_t start = ctx.input->mark();
    return direct_rule_frame_at<Demand, Skip, G, Tag>(ctx, start, start,
                                                       std::forward<Runner>(runner));
}

template<class G, class RootTag, bool Skip, std::size_t I,
         bool Base = (I == capture_chain<G, RootTag, Skip>::count)>
struct direct_chain_value
{
    using tag_type = capture_chain_level_tag<G, RootTag, Skip, I>;
    using type = rule_result<typename G::node_type, tag_type>;
};

template<class G, class RootTag, bool Skip, std::size_t I>
struct direct_chain_value<G, RootTag, Skip, I, true>
{
    using tag_type = typename capture_chain<G, RootTag, Skip>::Base;
    using type = rule_result<typename G::node_type, tag_type>;
};

template<class G, class RootTag, bool Skip, std::size_t I, DirectDemand Demand>
using direct_chain_value_t = std::conditional_t<
    Demand == DirectDemand::drop, void, typename direct_chain_value<G, RootTag, Skip, I>::type>;

template<class G, class RootTag, bool Skip, std::size_t I, class DC>
DirectResult<direct_chain_value_t<G, RootTag, Skip, I, DirectDemand::build>>
direct_chain_operand_build(DC& ctx);

template<class G, class RootTag, bool Skip, std::size_t I, class DC>
DirectResult<direct_chain_value_t<G, RootTag, Skip, I, DirectDemand::build>>
direct_chain_level_build(DC& ctx)
{
    using InCtx = typename DC::input_context;
    using LevelTag = capture_chain_level_tag<G, RootTag, Skip, I>;
    using Level = capture_chain_level<G, LevelTag, Skip>;
    using LevelResult = rule_result<typename G::node_type, LevelTag>;
    static_assert(!std::is_void_v<LevelResult>, "peglib: direct operator chain level result is void");
    using Body = bind_t<G, decltype(LevelTag::template body<G>()), Skip>;
    using BodyResult = expr_result_t<InCtx, Body>;
    using Rest = std::tuple_element_t<1, BodyResult>;
    using Ops = typename Level::Ops;
    using OpExpr = typename capture_chain_branch<Ops>::type;
    using DirectR = DirectResult<LevelResult>;

    const auto& body = capture_body<G, LevelTag, Skip>();
    const auto& ops = get<0>(get<1>(body.kids).kid.kids);
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    DirectBranch outer{ctx, start};
    auto first_r = direct_chain_operand_build<G, RootTag, Skip, I + 1>(ctx);
    if (first_r.status != DirectMatch::match) {
        input.reset(start);
        record_capture_input_failure<G, LevelTag, Skip>(input, start);
        return DirectR{first_r.status};
    }
    auto first = std::move(*first_r.value);
    Rest rest{};
    bool rhs_failed = false;
    while (capture_chain_token_level<G, RootTag, Skip>(input) == I) {
        const std::size_t before = input.mark();
        {
            DirectBranch iteration{ctx, before};
            input.next();
            auto rhs_r = direct_chain_operand_build<G, RootTag, Skip,
                                                    Level::left ? I + 1 : I>(ctx);
            if (rhs_r.status != DirectMatch::match) {
                if (rhs_r.status == DirectMatch::abort) {
                    input.reset(start);
                    record_capture_input_failure<G, LevelTag, Skip>(input, start);
                    return DirectR{DirectMatch::abort};
                }
                rhs_failed = true;
                break;
            }
            auto op = direct_fold_leaf<OpExpr>(ctx, before, input.mark());
            if constexpr (Level::left) {
                rest.emplace_back(std::move(op), std::move(*rhs_r.value));
            } else {
                rest.emplace(std::move(op), std::move(*rhs_r.value));
            }
            iteration.commit();
        }
        if constexpr (Level::right) {
            break;
        }
    }
    if (!rhs_failed) {
        capture_first<Ops, typelist<>>::fail(input, ops);
    }
    const Span span{start, input.mark()};
    outer.commit();
    return direct_call_rule_action<G, LevelTag, LevelResult>(ctx, span, std::move(first),
                                                            std::move(rest));
}

template<class G, class RootTag, bool Skip, std::size_t I, class DC>
DirectResult<direct_chain_value_t<G, RootTag, Skip, I, DirectDemand::build>>
direct_chain_operand_build(DC& ctx)
{
    if constexpr (I == capture_chain<G, RootTag, Skip>::count) {
        using Base = typename capture_chain<G, RootTag, Skip>::Base;
        return direct_rule_call<DirectDemand::build, Skip, G, Base>(ctx);
    } else {
        return direct_chain_level_build<G, RootTag, Skip, I>(ctx);
    }
}

template<class G, class RootTag, bool Skip, std::size_t I, class DC>
DirectResult<void> direct_chain_operand_drop(DC& ctx);

template<class G, class RootTag, bool Skip, std::size_t I, class DC>
DirectResult<void> direct_chain_level_drop(DC& ctx)
{
    using LevelTag = capture_chain_level_tag<G, RootTag, Skip, I>;
    using Level = capture_chain_level<G, LevelTag, Skip>;
    using Ops = typename Level::Ops;
    const auto& body = capture_body<G, LevelTag, Skip>();
    const auto& ops = get<0>(get<1>(body.kids).kid.kids);
    auto& input = *ctx.input;
    const std::size_t start = input.mark();
    DirectBranch outer{ctx, start};
    auto first = direct_chain_operand_drop<G, RootTag, Skip, I + 1>(ctx);
    if (first.status != DirectMatch::match) {
        input.reset(start);
        record_capture_input_failure<G, LevelTag, Skip>(input, start);
        return {first.status};
    }
    bool rhs_failed = false;
    while (capture_chain_token_level<G, RootTag, Skip>(input) == I) {
        const std::size_t before = input.mark();
        {
            DirectBranch iteration{ctx, before};
            input.next();
            auto rhs = direct_chain_operand_drop<G, RootTag, Skip, Level::left ? I + 1 : I>(ctx);
            if (rhs.status != DirectMatch::match) {
                if (rhs.status == DirectMatch::abort) {
                    input.reset(start);
                    record_capture_input_failure<G, LevelTag, Skip>(input, start);
                    return {DirectMatch::abort};
                }
                rhs_failed = true;
                break;
            }
            iteration.commit();
        }
        if constexpr (Level::right) {
            break;
        }
    }
    if (!rhs_failed) {
        capture_first<Ops, typelist<>>::fail(input, ops);
    }
    outer.commit();
    return {DirectMatch::match};
}

template<class G, class RootTag, bool Skip, std::size_t I, class DC>
DirectResult<void> direct_chain_operand_drop(DC& ctx)
{
    if constexpr (I == capture_chain<G, RootTag, Skip>::count) {
        using Base = typename capture_chain<G, RootTag, Skip>::Base;
        return direct_rule_call<DirectDemand::drop, Skip, G, Base>(ctx);
    } else {
        return direct_chain_level_drop<G, RootTag, Skip, I>(ctx);
    }
}

template<class Rep, class InCtx>
struct DirectRuleLoopOk : std::false_type
{};
template<bool OuterSkip, class G, class Tag, bool RuleSkip, class InCtx>
struct DirectRuleLoopOk<star<OuterSkip, bound_rule<G, Tag, RuleSkip>>, InCtx>
{
    static constexpr bool value = [] {
        using Rule = bound_rule<G, Tag, RuleSkip>;
        using Body = bind_t<G, decltype(Tag::template body<G>()), RuleSkip>;
        return OuterSkip == RuleSkip && !Tag::template has_recover<G>() &&
               !capture_reaches_lr<G, Rule>::value && capture_choice_supported<Body, InCtx>() &&
               capture_constexpr_plan_v<G, Tag, RuleSkip, InCtx, Body>;
    }();
};
template<bool OuterSkip, class G, class Tag, bool RuleSkip, class InCtx>
struct DirectRuleLoopOk<plus<OuterSkip, bound_rule<G, Tag, RuleSkip>>, InCtx>
{
    static constexpr bool value = [] {
        using Rule = bound_rule<G, Tag, RuleSkip>;
        using Body = bind_t<G, decltype(Tag::template body<G>()), RuleSkip>;
        return OuterSkip == RuleSkip && !Tag::template has_recover<G>() &&
               !capture_reaches_lr<G, Rule>::value && capture_choice_supported<Body, InCtx>() &&
               capture_constexpr_plan_v<G, Tag, RuleSkip, InCtx, Body>;
    }();
};

template<class Rep>
struct DirectRuleLoopTraits;
template<bool OuterSkip, class G, class Tag, bool RuleSkip>
struct DirectRuleLoopTraits<star<OuterSkip, bound_rule<G, Tag, RuleSkip>>>
{
    using grammar = G;
    using tag = Tag;
    static constexpr bool rule_skip = RuleSkip;
    using rule_result_type = rule_result<typename G::node_type, Tag>;
};
template<bool OuterSkip, class G, class Tag, bool RuleSkip>
struct DirectRuleLoopTraits<plus<OuterSkip, bound_rule<G, Tag, RuleSkip>>>
{
    using grammar = G;
    using tag = Tag;
    static constexpr bool rule_skip = RuleSkip;
    using rule_result_type = rule_result<typename G::node_type, Tag>;
};

template<DirectDemand Demand, class Rep, class DC>
auto direct_rule_loop_rep(DC& ctx, const Rep& e, std::size_t min_rep)
    -> DirectResult<direct_out_t<typename DC::input_context, Rep, Demand>>
{
    static_assert(DirectRuleLoopOk<Rep, typename DC::input_context>::value);
    using InCtx = typename DC::input_context;
    using Traits = DirectRuleLoopTraits<Rep>;
    using G = typename Traits::grammar;
    using Tag = typename Traits::tag;
    using DirectR = DirectResult<direct_out_t<InCtx, Rep, Demand>>;
    using RuleResult = typename Traits::rule_result_type;
    static_assert(Demand == DirectDemand::drop || !std::is_void_v<RuleResult>);
    constexpr bool KeepItems = Demand == DirectDemand::build && !std::is_void_v<RuleResult>;
    constexpr bool SkipJoints = direct_skip_of_v<Rep>;
    static constexpr std::int64_t max_rep = -1;

    auto& input = *ctx.input;
    const auto& plan = capture_rule_plan<G, Tag, Traits::rule_skip, InCtx>();
    const auto& rule_body = plan.expression();
    const auto& choice = plan.choice_plan();
    const std::size_t initial = input.mark();
    DirectBranch outer{ctx, initial};
    using StoredItem = std::conditional_t<KeepItems, RuleResult, int>;
    std::vector<StoredItem> values;
    std::size_t count = 0;
    std::size_t last_success = initial;
    bool failed = false;
    (void)e;

    while (max_rep < 0 || count < static_cast<std::size_t>(max_rep)) {
        {
            DirectBranch iteration{ctx, last_success};
            if constexpr (SkipJoints) {
                if (count > 0) {
                    input.run_skipper();
                }
            }
            const std::size_t before = input.mark();
            auto item = direct_rule_with_runner<Demand, Traits::rule_skip, G, Tag>(
                ctx, [&](DC& c, std::size_t rule_start) -> DirectResult<direct_rule_value_t<G, Tag, Demand>> {
                    auto body_r = direct_alt_choice<Demand>(c, rule_body, choice);
                    return direct_rule_finish_body<G, Tag, Traits::rule_skip, Demand>(
                        c, rule_start, std::move(body_r));
                });
            if (item.status != DirectMatch::match) {
                if (item.status == DirectMatch::abort) {
                    return DirectR{DirectMatch::abort};
                }
                failed = true;
                break;
            } else {
                if constexpr (KeepItems) {
                    values.push_back(std::move(*item.value));
                }
                ++count;
                last_success = input.mark();
                if constexpr (DC::track_cut) {
                    input.iteration_matched(last_success);
                }
                const bool no_progress = input.mark() == before;
                iteration.commit();
                if (no_progress) {
                    break;
                }
            }
        }
    }
    if (count < min_rep) {
        return DirectR{DirectMatch::fail};
    }
    if (failed) {
        input.reset(last_success);
    }
    if constexpr (KeepItems) {
        direct_repack_exact(values);
        if (auto* stats = direct_stats_of(ctx.stats)) {
            stats->list_size_bytes += values.size() * sizeof(StoredItem);
            stats->list_capacity_bytes += values.capacity() * sizeof(StoredItem);
        }
    }
    outer.commit();
    if constexpr (KeepItems) {
        return direct_make_ok<DirectR>(std::move(values));
    } else {
        return DirectR{DirectMatch::match};
    }
}

template<DirectDemand Demand, bool Skip, class G, class Tag, class DC>
DirectResult<direct_rule_value_t<G, Tag, Demand>>
direct_rule_body_planned(DC& ctx, std::size_t start)
{
    using InCtx = typename DC::input_context;
    using RuleResult = rule_result<typename G::node_type, Tag>;
    using Body = bind_t<G, decltype(Tag::template body<G>()), Skip>;
    using BodyOut = expr_result_t<InCtx, Body>;
    using DirectR = DirectResult<direct_rule_value_t<G, Tag, Demand>>;
    const auto& body = capture_body<G, Tag, Skip>();

    auto finish = [&](auto&& body_result) -> DirectR {
        return direct_rule_finish_body<G, Tag, Skip, Demand>(
            ctx, start, std::forward<decltype(body_result)>(body_result));
    };

    if constexpr (capture_chain_v<G, Tag, Skip> && !DC::track_cut) {
        if constexpr (Demand == DirectDemand::drop) {
            return direct_chain_level_drop<G, Tag, Skip, 0>(ctx);
        } else {
            return direct_chain_level_build<G, Tag, Skip, 0>(ctx);
        }
    } else if constexpr (Demand == DirectDemand::build &&
                         direct_separated_list_action<G, Tag, InCtx>()) {
        if constexpr (SeparatedListPlan<Body, InCtx, true, CaptureCutFree>::value && !DC::track_cut) {
            auto values = direct_separated_list_build<true>(ctx, body);
            if (values.status != DirectMatch::match) {
                return DirectR{values.status};
            }
            return direct_call_rule_action<G, Tag, RuleResult>(
                ctx, Span{start, ctx.input->mark()}, std::move(*values.value));
        } else {
            return finish(direct_expr<Demand>(ctx, body));
        }
    } else if constexpr (SeparatedListPlan<Body, InCtx, true, CaptureCutFree>::value && !DC::track_cut) {
        if constexpr (Demand == DirectDemand::drop) {
            return finish(direct_separated_list_drop(ctx, body));
        } else {
            return finish(direct_separated_list_build<false>(ctx, body));
        }
    } else if constexpr (sizeof(typename InCtx::value_type) == 1 && capture_trie_rule_v<G, Tag, Skip>) {
        static_assert(std::is_void_v<BodyOut>);
        static constexpr auto trie = capture_trie_value(capture_body_value<G, Tag, Skip>());
        auto scanned = capture_trie_run(ctx, trie, body);
        return finish(DirectResult<BodyOut>{scanned.success ? DirectMatch::match : DirectMatch::fail});
    } else {
        auto run_plain = [&]() -> DirectResult<direct_out_t<InCtx, Body, Demand>> {
            if constexpr (capture_choice_supported<Body, InCtx>()) {
                const auto& plan = capture_rule_plan<G, Tag, Skip, InCtx>();
                return direct_alt_choice<Demand>(ctx, plan.expression(), plan.choice_plan());
            } else {
                return direct_expr<Demand>(ctx, body);
            }
        };
        if constexpr (!InCtx::diagnostics_enabled && RegularScanPlan<Body, InCtx>::value) {
            static_assert(std::is_void_v<BodyOut>);
            auto& input = *ctx.input;
            const auto* data = input.contiguous_data();
            if (data != nullptr && !input.has_skipper()) {
                std::size_t position = start;
                if (!RegularScanner<Body>::run(body, data, input.input_size(), position)) {
                    input.reset(start);
                    return finish(DirectResult<BodyOut>{DirectMatch::fail});
                }
                input.reset(position);
                return finish(DirectResult<BodyOut>{DirectMatch::match});
            }
        }
        return finish(run_plain());
    }
}

template<DirectDemand Demand, bool Skip, class G, class Tag, class DC>
DirectResult<direct_rule_value_t<G, Tag, Demand>> direct_rule_call(DC& ctx)
{
    using InCtx = typename DC::input_context;
    static_assert(!Tag::template has_recover<G>(),
                  "peglib: direct executor does not support PEG_RECOVER");
    static_assert(action_fits<G, Tag, InCtx>(),
                  "peglib: ACT(name) does not fit its body under the direct entry");
    return direct_rule_with_runner<Demand, Skip, G, Tag>(
        ctx, [](DC& c, std::size_t start) -> DirectResult<direct_rule_value_t<G, Tag, Demand>> {
            return direct_rule_body_planned<Demand, Skip, G, Tag>(c, start);
        });
}


template<class>
inline constexpr bool direct_dependent_false_v = false;

template<DirectDemand Demand, class DC, class E>
DirectResult<direct_out_t<typename DC::input_context, E, Demand>>
direct_expr(DC& ctx, const E& e)
{
    using InCtx = typename DC::input_context;
    using Out = direct_out_t<InCtx, E, Demand>;
    using DirectR = DirectResult<Out>;

    if constexpr (is_bound_rule_v<E>) {
        using Info = direct_bound_info<E>;
        return DirectRulePlan<typename Info::grammar, typename Info::tag, InCtx, Demand,
                              Info::skip>::run(ctx);
    } else if constexpr (is_seq_v<E>) {
        return direct_seq<Demand>(ctx, e);
    } else if constexpr (is_alt_v<E>) {
        return direct_alt<Demand>(ctx, e);
    } else if constexpr (is_star_v<E>) {
        using A = child_t<E>;
        if constexpr (DirectRuleLoopOk<E, InCtx>::value && !DC::track_cut) {
            return direct_rule_loop_rep<Demand>(ctx, e, 0);
        } else if constexpr (capture_scalar_leaf_v<A> || direct_tok_scalar<A>::value) {
            return direct_scalar_repeat<direct_skip_of_v<E>, Demand, E>(ctx, e.kid, 0);
        } else {
            return direct_repeat_generic<Demand, E>(ctx, e, e.kid, 0, -1);
        }
    } else if constexpr (is_plus_v<E>) {
        using A = child_t<E>;
        if constexpr (DirectRuleLoopOk<E, InCtx>::value && !DC::track_cut) {
            return direct_rule_loop_rep<Demand>(ctx, e, 1);
        } else if constexpr (capture_scalar_leaf_v<A> || direct_tok_scalar<A>::value) {
            return direct_scalar_repeat<direct_skip_of_v<E>, Demand, E>(ctx, e.kid, 1);
        } else {
            return direct_repeat_generic<Demand, E>(ctx, e, e.kid, 1, -1);
        }
    } else if constexpr (is_times_v<E>) {
        return direct_repeat_generic<Demand, E>(ctx, e, e.kid, e.n, static_cast<std::int64_t>(e.n));
    } else if constexpr (is_opt_v<E>) {
        return direct_opt<Demand>(ctx, e);
    } else if constexpr (is_not_direct_v<E>) {
        return direct_predicate(ctx, e.kid, [&](auto& c) { return direct_expr<DirectDemand::drop>(c, e.kid); }, true);
    } else if constexpr (is_and_direct_v<E>) {
        return direct_predicate(ctx, e.kid, [&](auto& c) { return direct_expr<DirectDemand::drop>(c, e.kid); }, false);
    } else if constexpr (direct_is_tok_v<E>) {
        return direct_tok<Demand>(ctx, e);
    } else if constexpr (direct_is_tok_lit_v<E>) {
        return direct_tok_lit<Demand>(ctx, e);
    } else if constexpr (direct_is_matcher_v<E>) {
        return direct_matcher<Demand>(ctx, e);
    } else if constexpr (direct_custom_leaf_v<E>) {
        if (ctx.prefix_probe) {
            throw CapturePrefixUnsupported{};
        }
        const std::size_t leaf_start = ctx.input->mark();
        auto parsed = e.parse(*ctx.input);
        if (!parsed.success) {
            return DirectR{parsed.aborted ? DirectMatch::abort : DirectMatch::fail};
        }
        if constexpr (Demand == DirectDemand::drop || std::is_void_v<expr_result_t<InCtx, E>>) {
            return DirectR{DirectMatch::match};
        } else {
            if (parsed.node != nullptr) {
                return direct_make_ok<DirectR>(direct_fold_leaf<E>(ctx, parsed.node->start,
                                                             parsed.node->end));
            }
            return direct_make_ok<DirectR>(
                direct_fold_leaf<E>(ctx, leaf_start, ctx.input->mark()));
        }
    } else if constexpr (std::is_same_v<E, cut_t>) {
        static_assert(DC::track_cut, "peglib: cut_t outside a tracked direct entry");
        ctx.input->cut(true);
        return DirectR{DirectMatch::match};
    } else if constexpr (is_commit_direct_v<E>) {
        if (ctx.prefix_probe) {
            throw CapturePrefixUnsupported{};
        }
        auto& input = *ctx.input;
        input.init_cut(DC::input_context::Scope::commit);
        const ScopeGuard close_scope{[&input] { input.remove_cut(); }};
        auto result = direct_expr<Demand>(ctx, e.kid);
        if (result.status != DirectMatch::match && result.status != DirectMatch::abort &&
            input.cut()) {
            result.status = DirectMatch::abort;
        }
        return result;
    } else if constexpr (is_attempt_direct_v<E>) {
        auto& input = *ctx.input;
        const std::size_t start = input.mark();
        DirectBranch branch{ctx, start};
        input.init_cut(DC::input_context::Scope::attempt);
        const ScopeGuard close_scope{[&input] { input.remove_cut(); }};
        auto result = direct_expr<Demand>(ctx, e.kid);
        if (result.status != DirectMatch::match) {
            input.reset(start);
            branch.rewind_output_only();
            return DirectR{DirectMatch::fail};
        }
        branch.commit();
        return direct_adopt_result<DirectR>(std::move(result));
    } else {
        return direct_void_leaf(ctx, e);
    }
}

} // namespace detail

template<class G, class Tag, class CtxT, DirectDemand Demand, bool Skip>
template<class DC>
auto DirectRulePlan<G, Tag, CtxT, Demand, Skip>::run(DC& ctx)
    -> DirectResult<detail::direct_rule_value_t<G, Tag, Demand>>
{
    static_assert(std::is_same_v<typename DC::input_context, CtxT>);
    return detail::direct_rule_call<Demand, Skip, G, Tag>(ctx);
}

namespace detail
{

template<DirectDemand Demand, class G, class Tag, class CtxT, class Transaction = EmptyTransaction,
         class StatsPolicy = EmptyDirectStats>
DirectResult<direct_rule_value_t<G, Tag, Demand>>
run_direct_context(CtxT& input, Transaction transaction = Transaction{},
                   StatsPolicy statistics = StatsPolicy())
{
    static_assert(!std::is_same_v<Transaction, void>);
    static_assert(
        direct_entry_supported_v<G, Tag, CtxT, true>,
        "peglib: direct entry requires a non-LR, skipper-free, recovery-free grammar of known "
        "expressions; unsupported capabilities are never silently rerouted");
    if (input.consuming_fold_active()) {
        throw std::logic_error{"peglib: direct entry does not support ConsumingFold"};
    }
    constexpr bool track_cut = !capture_cut_free_v<G, Tag>;
    input.begin_parse();
    input.set_skipper(nullptr);
    DirectContext<CtxT, Transaction, StatsPolicy, track_cut> direct{
        input, std::move(transaction), std::move(statistics)};
    try {
        return DirectRulePlan<G, Tag, CtxT, Demand, true>::run(direct);
    } catch (...) {
        input.clear_memo();
        throw;
    }
}

template<class G, class Tag, class CtxT>
std::optional<rule_result<typename G::node_type, Tag>>
run_parse_direct_stats(CtxT& input, DirectStats& stats)
{
    auto result = run_direct_context<DirectDemand::build, G, Tag>(
        input, EmptyTransaction{}, DirectStatsPointer{&stats});
    if (result.status == DirectMatch::match) {
        return std::move(result.value);
    }
    return std::nullopt;
}

template<class G, class Tag, class CtxT>
bool run_recognize_direct_stats(CtxT& input, DirectStats& stats)
{
    auto result = run_direct_context<DirectDemand::drop, G, Tag>(
        input, EmptyTransaction{}, DirectStatsPointer{&stats});
    return result.status == DirectMatch::match;
}

} // namespace detail

template<class Derived, class NodeType>
template<class Tag, class CtxT>
std::optional<detail::rule_result<NodeType, Tag>>
grammar<Derived, NodeType>::parse_direct(rule_ref<Tag> /*rule*/, CtxT& ctx)
{
    using DirectR = detail::rule_result<NodeType, Tag>;
    static_assert(!std::is_void_v<DirectR>,
                  "peglib: parse_direct requires a non-void rule result; use recognize_direct");
    auto result = detail::run_direct_context<DirectDemand::build, Derived, Tag>(
        ctx, EmptyTransaction{}, EmptyDirectStats{});
    if (result.status == DirectMatch::match) {
        return std::move(result.value);
    }
    return std::nullopt;
}

template<class Derived, class NodeType>
template<class CtxT>
auto grammar<Derived, NodeType>::parse_direct(CtxT& ctx)
{
    return parse_direct(Derived::_peg_start, ctx);
}

template<class Derived, class NodeType>
template<class Tag, class CtxT>
bool grammar<Derived, NodeType>::recognize_direct(rule_ref<Tag> /*rule*/, CtxT& ctx)
{
    auto result = detail::run_direct_context<DirectDemand::drop, Derived, Tag>(
        ctx, EmptyTransaction{}, EmptyDirectStats{});
    return result.status == DirectMatch::match;
}

template<class Derived, class NodeType>
template<class CtxT>
bool grammar<Derived, NodeType>::recognize_direct(CtxT& ctx)
{
    return recognize_direct(Derived::_peg_start, ctx);
}

} // namespace peg
