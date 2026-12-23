// Generic semantic fold over the sparse capture event log. Instead of
// rebuilding AST node values through each rule's ACT, it walks the final
// accepted event log once and delegates semantic construction to a Backend.
//
// Recognition runs the sparse executor unchanged (same capture events and
// cursor layout as fold_event/fold_rule_events in capture_fold.h). Lowering
// therefore runs only on the accepted path, in left-to-right evaluation order,
// and never executes actions on branches that were later backtracked.
#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>

#include "peglib/capture.h"
#include "peglib/capture_fold.h"

namespace peg
{
    // Default optional hooks for a semantic backend. A backend inherits from
    // this, defines `value_type`, and overrides hooks it needs. `value_type`
    // must be default-constructible and movable (V{} is void / absent value).
    struct SemanticBackendBase
    {
        template<class Tag>
        struct custom_rule : std::false_type
        {
        };

        template<class LevelTag, class Ctx>
        static void chain_begin(Ctx&)
        {
        }

        template<class Ctx, class V>
        static V make_optional(Ctx&, V value, bool present)
        {
            return present ? std::move(value) : V{};
        }

        template<class LevelTag, class Ctx, class V>
        static V chain_pre_rhs(Ctx&, V acc, const V&)
        {
            return acc;
        }

        template<class LevelTag, class Ctx, class V>
        static V chain_finish(Ctx&, V acc)
        {
            return acc;
        }
    };

    namespace detail
    {
        template<class E, class G, class Backend, class InputCtx>
        typename Backend::value_type sem_fold_expr(Backend& b, InputCtx& in,
                                                  const auto& log, auto& cursor);

        template<class G, class Tag, class Backend, class InputCtx>
        typename Backend::value_type sem_fold_rule(Backend& b, InputCtx& in,
                                                  const auto& log, auto& cursor);

        template<class T>
        struct sem_is_seq : std::false_type
        {
        };
        template<bool Skip, class... A>
        struct sem_is_seq<seq<Skip, A...>> : std::true_type
        {
        };

        template<class Log>
        const SemanticEvent& sem_event_at(const Log& log, std::uint32_t i) noexcept
        {
            return log.block_at(i)[i & (static_cast<std::uint32_t>(Log::block_size) - 1u)];
        }

        inline void sem_expect_cursor(std::uint32_t got, std::uint32_t want)
        {
            if (got != want)
                throw std::logic_error("peglib: semantic fold cursor does not match event range");
        }

        template<std::size_t Lo, std::size_t Hi, class G, class... A,
                 class Backend, class InputCtx>
        typename Backend::value_type sem_alt_branch(Backend& b, InputCtx& in,
                                                   const auto& log, auto& cursor,
                                                   std::size_t winner)
        {
            if constexpr (Hi - Lo == 1) {
                using Branch = child_type_t<Lo, child_list<A...>>;
                return sem_fold_expr<Branch, G>(b, in, log, cursor);
            } else {
                constexpr std::size_t mid = (Lo + Hi) / 2;
                if (winner < mid) {
                    return sem_alt_branch<Lo, mid, G, A...>(b, in, log, cursor, winner);
                } else {
                    return sem_alt_branch<mid, Hi, G, A...>(b, in, log, cursor, winner);
                }
            }
        }

        template<class Ctx, class G, class Producers>
        struct sem_producer_list;

        template<class Ctx, class G>
        struct sem_producer_list<Ctx, G, typelist<>>
        {
            template<class Backend, class InputCtx>
            static std::vector<typename Backend::value_type>
            collect(Backend&, InputCtx&, const auto&, auto&)
            {
                return {};
            }
        };

        template<class Ctx, class G, class... Es>
        struct sem_producer_list<Ctx, G, typelist<Es...>>
        {
            template<class Backend, class InputCtx>
            static std::vector<typename Backend::value_type>
            collect(Backend& b, InputCtx& in, const auto& log, auto& cursor)
            {
                std::vector<typename Backend::value_type> out;
                out.reserve(sizeof...(Es));
                auto one = [&]<class E>() {
                    out.push_back(sem_fold_expr<E, G>(b, in, log, cursor));
                };
                // Built-in comma fold is sequenced left-to-right.
                ((one.template operator()<Es>(), void()), ...);
                return out;
            }
        };

        template<class Item, class Suffix, class G, class Backend, class InputCtx>
        std::vector<typename Backend::value_type>
        sem_separated_items(Backend& b, InputCtx& in, const auto& log, auto& cursor)
        {
            using V = typename Backend::value_type;
            std::vector<V> out;
            out.push_back(sem_fold_expr<Item, G>(b, in, log, cursor));
            const auto& ev = *cursor;
            if (ev.kind != static_cast<std::uint32_t>(EventKind::repetition))
                throw std::logic_error("peglib: semantic fold expected repetition event");
            const std::uint32_t count = ev.auxiliary;
            const std::uint32_t rep_end = ev.subtree_end;
            ++cursor;
            out.reserve(static_cast<std::size_t>(count) + 1);
            for (std::uint32_t i = 0; i < count; ++i)
                out.push_back(sem_fold_expr<Suffix, G>(b, in, log, cursor));
            sem_expect_cursor(cursor.index(), rep_end);
            return out;
        }

        template<std::size_t J, class G, class Tag, class Backend, class InputCtx>
        typename Backend::value_type sem_chain_sub(Backend& b, InputCtx& in,
                                                  const auto& log, auto& cursor,
                                                  std::size_t rhs_tok, std::uint32_t end);

        template<std::size_t I, class G, class Tag, class Backend, class InputCtx>
        typename Backend::value_type sem_chain_level_run(Backend& b, InputCtx& in,
                                                        const auto& log, auto& cursor,
                                                        std::uint32_t end)
        {
            using V = typename Backend::value_type;
            using LevelTag = capture_chain_level_tag<G, Tag, true, I>;
            using Level = capture_chain_level<G, LevelTag, true>;
            using Branch = typename capture_chain_branch<typename Level::Ops>::type;

            b.template chain_begin<LevelTag>(in);
            V acc = sem_chain_sub<I + 1, G, Tag>(b, in, log, cursor, 0, end);

            for (;;) {
                std::uint32_t next_level =
                    static_cast<std::uint32_t>(capture_chain<G, Tag, true>::count);
                if (cursor.index() != end) {
                    next_level = capture_chain_level_of<G, Tag, true>(
                        capture_choice_number(in.at((*cursor).source_start).id));
                }
                if (next_level != I) break;

                const std::size_t rhs_tok = (*cursor).source_end;
                V op = sem_fold_expr<Branch, G>(b, in, log, cursor);
                acc = b.template chain_pre_rhs<LevelTag>(in, std::move(acc), op);
                V rhs = sem_chain_sub<(Level::left ? I + 1 : I), G, Tag>(
                    b, in, log, cursor, rhs_tok, end);
                acc = b.template chain_step<LevelTag>(in, rhs_tok, std::move(acc),
                                                     std::move(op), std::move(rhs));
            }
            return b.template chain_finish<LevelTag>(in, std::move(acc));
        }

        template<std::size_t J, class G, class Tag, class Backend, class InputCtx>
        typename Backend::value_type sem_chain_sub(Backend& b, InputCtx& in,
                                                  const auto& log, auto& cursor,
                                                  std::size_t rhs_tok, std::uint32_t end)
        {
            if constexpr (J == capture_chain<G, Tag, true>::count) {
                using Base = typename capture_chain<G, Tag, true>::Base;
                (void)rhs_tok;
                return sem_fold_rule<G, Base>(b, in, log, cursor);
            } else {
                (void)rhs_tok;
                return sem_chain_level_run<J, G, Tag>(b, in, log, cursor, end);
            }
        }

        template<class E, class G, class Backend, class InputCtx>
        struct sem_event_folder;

        template<bool Skip, class... A, class G, class Backend, class InputCtx>
        struct sem_event_folder<seq<Skip, A...>, G, Backend, InputCtx>
        {
            using V = typename Backend::value_type;
            using Body = seq<Skip, A...>;

            static V run(Backend& b, InputCtx& in, const auto& log, auto& cursor)
            {
                if constexpr (SeparatedListFold<Body, InputCtx>::value) {
                    using Shape = SeparatedListShape<Body>;
                    auto items = sem_separated_items<typename Shape::ItemType,
                                                     typename Shape::Suffix, G>(
                        b, in, log, cursor);
                    return b.make_list(in, items.data(), items.size());
                } else {
                    using Producers = typename node_children<InputCtx, typelist<>, A...>::type;
                    auto vals = sem_producer_list<InputCtx, G, Producers>::collect(
                        b, in, log, cursor);
                    if (vals.size() == 1) return std::move(vals[0]);
                    return b.make_list(in, vals.data(), vals.size());
                }
            }
        };

        template<class... A, class G, class Backend, class InputCtx>
        struct sem_event_folder<alt<A...>, G, Backend, InputCtx>
        {
            using V = typename Backend::value_type;

            static V run(Backend& b, InputCtx& in, const auto& log, auto& cursor)
            {
                const auto& ev = *cursor;
                if (ev.kind != static_cast<std::uint32_t>(EventKind::choice) ||
                    ev.auxiliary >= sizeof...(A))
                    throw std::logic_error("peglib: semantic fold bad choice event");
                const std::size_t winner = ev.auxiliary;
                const std::uint32_t end = ev.subtree_end;
                ++cursor;
                V result = sem_alt_branch<0, sizeof...(A), G, A...>(b, in, log, cursor, winner);
                sem_expect_cursor(cursor.index(), end);
                return result;
            }
        };

        template<class A, class G, class Backend, class InputCtx>
        struct sem_rep_folder
        {
            static typename Backend::value_type run(Backend& b, InputCtx& in,
                                                    const auto& log, auto& cursor)
            {
                const auto& ev = *cursor;
                if (ev.kind != static_cast<std::uint32_t>(EventKind::repetition))
                    throw std::logic_error("peglib: semantic fold bad repetition event");
                const std::uint32_t count = ev.auxiliary;
                const std::uint32_t end = ev.subtree_end;
                ++cursor;
                std::vector<typename Backend::value_type> items;
                items.reserve(count);
                for (std::uint32_t i = 0; i < count; ++i)
                    items.push_back(sem_fold_expr<A, G>(b, in, log, cursor));
                sem_expect_cursor(cursor.index(), end);
                return b.make_list(in, items.data(), items.size());
            }
        };

        template<bool Skip, class A, class G, class Backend, class InputCtx>
        struct sem_event_folder<star<Skip, A>, G, Backend, InputCtx>
            : sem_rep_folder<A, G, Backend, InputCtx>
        {
        };
        template<bool Skip, class A, class G, class Backend, class InputCtx>
        struct sem_event_folder<plus<Skip, A>, G, Backend, InputCtx>
            : sem_rep_folder<A, G, Backend, InputCtx>
        {
        };
        template<bool Skip, class A, class G, class Backend, class InputCtx>
        struct sem_event_folder<times<Skip, A>, G, Backend, InputCtx>
            : sem_rep_folder<A, G, Backend, InputCtx>
        {
        };

        template<bool Skip, class A, class G, class Backend, class InputCtx>
        struct sem_event_folder<opt<Skip, A>, G, Backend, InputCtx>
        {
            static typename Backend::value_type run(Backend& b, InputCtx& in,
                                                    const auto& log, auto& cursor)
            {
                using V = typename Backend::value_type;
                const auto& ev = *cursor;
                if (ev.kind != static_cast<std::uint32_t>(EventKind::repetition) ||
                    ev.auxiliary > 1)
                    throw std::logic_error("peglib: semantic fold bad optional event");
                const bool present = ev.auxiliary != 0;
                const std::uint32_t end = ev.subtree_end;
                ++cursor;
                V inner = present ? sem_fold_expr<A, G>(b, in, log, cursor) : V{};
                sem_expect_cursor(cursor.index(), end);
                return b.make_optional(in, std::move(inner), present);
            }
        };

        template<class A, class G, class Backend, class InputCtx>
        struct sem_event_folder<commit<A>, G, Backend, InputCtx>
        {
            static typename Backend::value_type run(Backend& b, InputCtx& in,
                                                    const auto& log, auto& cursor)
            {
                return sem_fold_expr<A, G>(b, in, log, cursor);
            }
        };

        template<class A, class G, class Backend, class InputCtx>
        struct sem_event_folder<attempt<A>, G, Backend, InputCtx>
        {
            static typename Backend::value_type run(Backend& b, InputCtx& in,
                                                    const auto& log, auto& cursor)
            {
                return sem_fold_expr<A, G>(b, in, log, cursor);
            }
        };

        template<class G2, class Tag, bool Skip, class G, class Backend, class InputCtx>
        struct sem_event_folder<bound_rule<G2, Tag, Skip>, G, Backend, InputCtx>
        {
            static typename Backend::value_type run(Backend& b, InputCtx& in,
                                                    const auto& log, auto& cursor)
            {
                return sem_fold_rule<G2, Tag>(b, in, log, cursor);
            }
        };

        template<class E, class G, class Backend, class InputCtx>
        typename Backend::value_type sem_fold_expr(Backend& b, InputCtx& in,
                                                  const auto& log, auto& cursor)
        {
            using V = typename Backend::value_type;
            if constexpr (std::is_void_v<expr_result_t<InputCtx, E>>) {
                return V{};
            } else if constexpr (requires {
                                     E::template fold<InputCtx>(
                                         in, std::declval<const EventLeaf&>());
                                 }) {
                const auto& ev = *cursor;
                if (ev.kind != static_cast<std::uint32_t>(EventKind::leaf))
                    throw std::logic_error("peglib: semantic fold expected leaf event");
                const Span sp{ev.source_start, ev.source_end};
                ++cursor;
                return b.template leaf<E>(in, sp);
            } else {
                return sem_event_folder<E, G, Backend, InputCtx>::run(b, in, log, cursor);
            }
        }

        template<class Ctx, class Seq>
        struct node_children_of_seq;

        template<class Ctx, bool Skip, class... A>
        struct node_children_of_seq<Ctx, seq<Skip, A...>>
        {
            using type = typename node_children<Ctx, typelist<>, A...>::type;
        };

        // Folds a rule's body values without invoking rule_fold, returning the
        // positional argument vector that rule_fold expects.
        template<class G, class Tag, class Backend, class InputCtx>
        std::vector<typename Backend::value_type>
        sem_rule_body_values(Backend& b, InputCtx& in, const auto& log, auto& cursor)
        {
            using V = typename Backend::value_type;
            using Body = bind_t<G, decltype(Tag::template body<G>())>;
            if constexpr (sem_is_seq<Body>::value &&
                          SeparatedListFold<Body, InputCtx>::value) {
                using Shape = SeparatedListShape<Body>;
                return sem_separated_items<typename Shape::ItemType,
                                           typename Shape::Suffix, G>(
                    b, in, log, cursor);
            } else if constexpr (sem_is_seq<Body>::value) {
                using Producers = typename node_children_of_seq<InputCtx, Body>::type;
                return sem_producer_list<InputCtx, G, Producers>::collect(b, in, log, cursor);
            } else if constexpr (std::is_void_v<expr_result_t<InputCtx, Body>>) {
                return {};
            } else {
                return {sem_fold_expr<Body, G>(b, in, log, cursor)};
            }
        }

        template<class G, class Tag, class Backend, class InputCtx>
        typename Backend::value_type sem_fold_rule(Backend& b, InputCtx& in,
                                                  const auto& log, auto& cursor)
        {
            using V = typename Backend::value_type;
            if constexpr (!Tag::template has_action<G>()) {
                b.template rule_enter<Tag>(in, std::optional<Span>{});
                const std::uint32_t first_event = cursor.index();
                auto vals = sem_rule_body_values<G, Tag>(b, in, log, cursor);
                const std::uint32_t last_event = cursor.index();
                std::optional<Span> span;
                if (last_event > first_event) {
                    span = Span{sem_event_at(log, first_event).source_start,
                                sem_event_at(log, last_event - 1).source_end};
                }
                return b.template rule_fold<Tag>(
                    in, span, vals.empty() ? nullptr : vals.data(), vals.size());
            } else {
                const auto& ev = *cursor;
                if (ev.kind != static_cast<std::uint32_t>(EventKind::rule))
                    throw std::logic_error("peglib: semantic fold expected rule event");
                const Span span{ev.source_start, ev.source_end};
                const std::uint32_t end = ev.subtree_end;
                ++cursor;
                b.template rule_enter<Tag>(in, std::optional<Span>{span});

                if constexpr (Backend::template custom_rule<Tag>::value) {
                    V out = b.template custom_fold<Tag>(in, log, cursor, span, end);
                    sem_expect_cursor(cursor.index(), end);
                    return out;
                } else if constexpr (rule_event_plan<G, Tag, InputCtx>::value) {
                    V chain_val = sem_chain_level_run<0, G, Tag>(b, in, log, cursor, end);
                    sem_expect_cursor(cursor.index(), end);
                    return b.template rule_fold<Tag>(in, span, &chain_val, 1);
                } else {
                    auto vals = sem_rule_body_values<G, Tag>(b, in, log, cursor);
                    sem_expect_cursor(cursor.index(), end);
                    return b.template rule_fold<Tag>(
                        in, span, vals.empty() ? nullptr : vals.data(), vals.size());
                }
            }
        }

    } // namespace detail

    // Public fold helpers (usable inside a backend's custom_fold for subrules).
    template<class E, class G, class Backend, class InputCtx>
    typename Backend::value_type fold_semantic_expr(Backend& b, InputCtx& in,
                                                   const auto& log, auto& cursor)
    {
        return detail::sem_fold_expr<E, G>(b, in, log, cursor);
    }

    template<class G, class Tag, class Backend, class InputCtx>
    typename Backend::value_type fold_semantic_rule(Backend& b, InputCtx& in,
                                                   const auto& log, auto& cursor)
    {
        return detail::sem_fold_rule<G, Tag>(b, in, log, cursor);
    }

    // Run sparse capture recognition from rule_ref<Tag> and fold its events
    // through Backend without building AST nodes or calling grammar ACTs.
    // Returns std::nullopt when recognition fails. Recognition must be sparse
    // (no reachable left recursion). On semantic/lowering exceptions the input
    // memo cache is cleared and the exception propagates.
    template<class G, class Tag, class Backend, class InputCtx>
    std::optional<typename Backend::value_type>
    parse_semantic_capture(rule_ref<Tag>, InputCtx& input, Backend& backend)
    {
        static_assert(detail::capture_sparse_v<G, Tag>,
                      "peglib: parse_semantic_capture requires a sparse (non-LR) entry rule");
        using Capture = std::conditional_t<
            detail::capture_cut_free_v<G, Tag>,
            detail::CaptureContext<InputCtx, true, detail::CaptureCutFree>,
            detail::CaptureContext<InputCtx, true>>;
        Capture capture{input};
        const auto r = detail::run_capture<G, Tag>(capture);
        if (!r.success) return std::nullopt;
        try {
            detail::EventCursor cursor{capture.log};
            auto value = detail::sem_fold_rule<G, Tag>(backend, input, capture.log, cursor);
            detail::sem_expect_cursor(cursor.index(), r.capture);
            return value;
        } catch (...) {
            input.clear_memo();
            throw;
        }
    }

} // namespace peg
