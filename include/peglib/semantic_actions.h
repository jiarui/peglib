// SemanticActions contracts independent of grammar ACT members:
//   - typed Actions: actions.reducer(Tag{})(Span, body values...), with optional
//     per-tag Reducer result seeds from Reducer::result_type or a single
//     non-template explicit-return operator() (deduced in semantic_type_deduce.h
//     via semantic_node_types.h). ResultOnlyReducer<R> supplies a seed only.
//   - fixed value_type Actions: enter<Tag>, reduce<Tag>(ActionContext&, EntryView,
//     ArgRange<V>) and optional reduce_custom/leaf/list/optional/chain hooks.
// Also provides ActionContext, ArgRange, ReductionArena<V> and the shared checked
// SemBodyCursor used by both runtime reducers.
#pragma once

#include "peglib/recognition_entry.h"

#include <concepts>
#include <cstddef>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace peg
{

template<class T>
inline constexpr char action_input_type_tag{};

// Type-erased read-only access to the input Context during reduction. Function
// pointers (not virtual calls) bridge Context types; typed hooks can also
// recover their exact Context type with input<Ctx>() without RTTI.
class ActionContext
{
public:
    ActionContext() noexcept = default;

    template<class Ctx>
        requires(!std::is_const_v<Ctx> &&
                 !std::is_same_v<std::remove_cvref_t<Ctx>, ActionContext> &&
                 requires(const Ctx& c) {
                     c.mark();
                     c.input_size();
                 })
    explicit ActionContext(Ctx& input) noexcept
        : m_input{std::addressof(input)}, m_type_tag{&action_input_type_tag<std::remove_cv_t<Ctx>>},
          m_position{[](const void* p) noexcept -> std::size_t {
              return static_cast<const Ctx*>(p)->mark();
          }},
          m_size{[](const void* p) noexcept -> std::size_t {
              return static_cast<const Ctx*>(p)->input_size();
          }}
    {
        if constexpr (requires(const Ctx& c, Span s) {
                          { c.slice(s) } -> std::convertible_to<std::string>;
                      }) {
            m_slice = [](const void* p, Span s) -> std::string {
                return static_cast<const Ctx*>(p)->slice(s);
            };
        }
    }

    template<class Input>
    [[nodiscard]] bool has_input() const noexcept
    {
        using T = std::remove_cv_t<Input>;
        return m_input != nullptr && m_type_tag == &action_input_type_tag<T>;
    }

    template<class Input>
    [[nodiscard]] std::remove_cv_t<Input>& input()
    {
        using T = std::remove_cv_t<Input>;
        if (!has_input<T>()) {
            throw std::logic_error{"peglib: ActionContext holds a different input Context type"};
        }
        return *static_cast<T*>(m_input);
    }

    template<class Input>
    [[nodiscard]] const std::remove_cv_t<Input>& input() const
    {
        using T = std::remove_cv_t<Input>;
        if (!has_input<T>()) {
            throw std::logic_error{"peglib: ActionContext holds a different input Context type"};
        }
        return *static_cast<const T*>(m_input);
    }

    [[nodiscard]] std::size_t position() const noexcept
    {
        return m_position ? m_position(m_input) : 0;
    }

    [[nodiscard]] std::size_t input_size() const noexcept { return m_size ? m_size(m_input) : 0; }

    [[nodiscard]] std::string slice(Span span) const
    {
        if (!m_input || !m_slice) {
            throw std::logic_error{"peglib: ActionContext input does not support string slicing"};
        }
        return m_slice(m_input, span);
    }

private:
    void* m_input = nullptr;
    const void* m_type_tag = nullptr;
    std::size_t (*m_position)(const void*) noexcept = nullptr;
    std::size_t (*m_size)(const void*) noexcept = nullptr;
    std::string (*m_slice)(const void*, Span) = nullptr;
};

// Contiguous arguments to a fixed-value reduce hook. Valid only for the
// duration of the hook; recursive arena growth must not be triggered while a
// caller retains pointers from this range.
template<class V>
class ArgRange
{
public:
    using value_type = V;

    constexpr ArgRange() noexcept = default;
    constexpr ArgRange(V* data, std::size_t size) noexcept : m_span{data, size} {}
    constexpr ArgRange(std::span<V> values) noexcept : m_span{values} {}

    template<class U>
        requires std::is_convertible_v<U*, V*>
    constexpr ArgRange(ArgRange<U> other) noexcept : m_span{other.data(), other.size()}
    {}

    [[nodiscard]] constexpr auto begin() const noexcept { return m_span.begin(); }
    [[nodiscard]] constexpr auto end() const noexcept { return m_span.end(); }
    [[nodiscard]] constexpr V* data() const noexcept { return m_span.data(); }
    [[nodiscard]] constexpr std::size_t size() const noexcept { return m_span.size(); }
    [[nodiscard]] constexpr bool empty() const noexcept { return m_span.empty(); }

    [[nodiscard]] V& operator[](std::size_t index) const noexcept { return m_span[index]; }

private:
    std::span<V> m_span{};
};

// Contiguous value stack backing ArgRange<V> for fixed value_type hooks.
// Values above a mark are destroyed by pop_to in reverse construction order.
// ArgRange views handed to a hook are valid only during that hook call.
template<class V>
class ReductionArena
{
public:
    using value_type = V;
    using size_type = std::size_t;

    ReductionArena() = default;
    ReductionArena(const ReductionArena&) = delete;
    ReductionArena& operator=(const ReductionArena&) = delete;
    ReductionArena(ReductionArena&&) noexcept = default;
    ReductionArena& operator=(ReductionArena&&) noexcept = default;
    ~ReductionArena() = default;

    [[nodiscard]] size_type size() const noexcept { return m_values.size(); }
    [[nodiscard]] bool empty() const noexcept { return m_values.empty(); }
    [[nodiscard]] V* data() noexcept { return m_values.empty() ? nullptr : m_values.data(); }
    [[nodiscard]] const V* data() const noexcept
    {
        return m_values.empty() ? nullptr : m_values.data();
    }
    [[nodiscard]] V& operator[](size_type index) noexcept { return m_values[index]; }
    [[nodiscard]] const V& operator[](size_type index) const noexcept { return m_values[index]; }

    template<class U>
    void push(U&& value)
    {
        m_values.push_back(std::forward<U>(value));
    }

    void pop_to(size_type mark) noexcept
    {
        while (m_values.size() > mark) {
            m_values.pop_back();
        }
    }

    void clear() noexcept { pop_to(0); }

private:
    std::vector<V> m_values;
};

namespace detail
{

template<class Actions>
using fixed_value_type_t = typename std::remove_cvref_t<Actions>::value_type;

} // namespace detail

template<class Actions>
concept FixedValueActions = requires { typename detail::fixed_value_type_t<Actions>; } &&
                            !std::is_void_v<detail::fixed_value_type_t<Actions>>;

// Seed-only Reducer for transparent rules / pure transparent cycles that need a
// rule result type seed without an operator(). Branches fall back to
// transparent_one / transparent_zero; non-void R must match the branch type under
// AllBranchesMatch, while R = void discards the branch value (AllBranchesReducibleToR).
template<class R>
struct ResultOnlyReducer
{
    using result_type = R;
};

namespace detail
{

template<class Actions, class Tag>
concept ValueEnterHook = FixedValueActions<Actions> &&
                         requires(std::remove_cvref_t<Actions>& a, ActionContext& c, EntryView v) {
                             { a.template enter<Tag>(c, v) } -> std::same_as<void>;
                         };

template<class Actions, class Tag>
concept ValueReduceHook =
    FixedValueActions<Actions> &&
    requires(std::remove_cvref_t<Actions>& a, ActionContext& c, EntryView v) {
        {
            a.template reduce<Tag>(c, v, ArgRange<fixed_value_type_t<Actions>>{})
        } -> std::convertible_to<fixed_value_type_t<Actions>>;
    };

template<class Actions, class Tag>
concept ValueCustomHook =
    FixedValueActions<Actions> &&
    requires(std::remove_cvref_t<Actions>& a, ActionContext& c, EntryCursor& cursor, EntryView v) {
        {
            a.template reduce_custom<Tag>(c, cursor, v)
        } -> std::convertible_to<fixed_value_type_t<Actions>>;
    };

template<class Actions, class E>
concept ValueLeafHook = FixedValueActions<Actions> &&
                        requires(std::remove_cvref_t<Actions>& a, ActionContext& c, Span s) {
                            {
                                a.template leaf<E>(c, s)
                            } -> std::convertible_to<fixed_value_type_t<Actions>>;
                        };

template<class Actions>
concept ValueListHook =
    FixedValueActions<Actions> && requires(std::remove_cvref_t<Actions>& a, ActionContext& c) {
        {
            a.make_list(c, ArgRange<fixed_value_type_t<Actions>>{})
        } -> std::convertible_to<fixed_value_type_t<Actions>>;
    };

template<class Actions>
concept ValueOptionalHook =
    FixedValueActions<Actions> && requires(std::remove_cvref_t<Actions>& a, ActionContext& c) {
        {
            a.make_optional(c, std::declval<fixed_value_type_t<Actions>>(), bool{})
        } -> std::convertible_to<fixed_value_type_t<Actions>>;
    };

template<class Tag, class = void>
struct TagDeclared
{
    using type = void;
};

template<class Tag>
    requires requires { typename Tag::declared; }
struct TagDeclared<Tag, void>
{
    using type = typename Tag::declared;
};

template<class Actions, class LevelTag>
concept ValueChainBeginHook =
    FixedValueActions<Actions> && requires(std::remove_cvref_t<Actions>& a, ActionContext& c) {
        { a.template chain_begin<LevelTag>(c) } -> std::same_as<void>;
    };

template<class Actions, class LevelTag>
concept ValueChainStepHook =
    FixedValueActions<Actions> && requires(std::remove_cvref_t<Actions>& a, ActionContext& c) {
        {
            a.template chain_step<LevelTag>(c,
                                            std::declval<fixed_value_type_t<Actions>>(),
                                            std::declval<fixed_value_type_t<Actions>>(),
                                            std::declval<fixed_value_type_t<Actions>>())
        } -> std::convertible_to<fixed_value_type_t<Actions>>;
    };

template<class Actions, class LevelTag>
concept ValueChainFinishHook =
    FixedValueActions<Actions> && requires(std::remove_cvref_t<Actions>& a, ActionContext& c) {
        {
            a.template chain_finish<LevelTag>(c, std::declval<fixed_value_type_t<Actions>>())
        } -> std::convertible_to<fixed_value_type_t<Actions>>;
    };

template<class Actions, class LevelTag>
concept ValueChainPreRhsHook =
    FixedValueActions<Actions> && requires(std::remove_cvref_t<Actions>& a, ActionContext& c) {
        {
            a.template chain_pre_rhs<LevelTag>(c,
                                               std::declval<fixed_value_type_t<Actions>>(),
                                               std::declval<const fixed_value_type_t<Actions>&>())
        } -> std::convertible_to<fixed_value_type_t<Actions>>;
    };

template<class Actions, class LevelTag>
concept ValueChainStepRhsTokHook =
    FixedValueActions<Actions> && requires(std::remove_cvref_t<Actions>& a, ActionContext& c) {
        {
            a.template chain_step<LevelTag>(c,
                                            std::size_t{},
                                            std::declval<fixed_value_type_t<Actions>>(),
                                            std::declval<fixed_value_type_t<Actions>>(),
                                            std::declval<fixed_value_type_t<Actions>>())
        } -> std::convertible_to<fixed_value_type_t<Actions>>;
    };

template<class Tag>
using tag_declared_t = typename TagDeclared<Tag>::type;

template<class T>
using box = std::type_identity<T>;

struct no_value
{};

template<class B>
concept boxed = requires { typename B::type; };

// Reducer object type returned by actions.reducer(Tag{}). type = void means
// this Tag has no Reducer (selector missing, or selector returns void, e.g. an
// if constexpr selector without a final else). A Reducer object itself can
// never have void type, so void is an unambiguous sentinel here.
template<class Actions, class Tag, class = void>
struct TagReducer
{
    using type = void;
};

template<class Actions, class Tag>
struct TagReducer<Actions,
                  Tag,
                  std::void_t<decltype(std::declval<std::remove_cvref_t<Actions>&>().reducer(
                      std::declval<Tag>()))>>
{
    using raw_type =
        decltype(std::declval<std::remove_cvref_t<Actions>&>().reducer(std::declval<Tag>()));
    using type = std::conditional_t<std::is_void_v<std::remove_cvref_t<raw_type>>,
                                    void,
                                    std::remove_cvref_t<raw_type>>;
};

template<class Actions, class Tag>
using tag_reducer_t = typename TagReducer<Actions, Tag>::type;

// Single shared expression for probing and extracting Reducer call results.
// Runtime reduction evaluates the exact counterpart
//   actions->reducer(Tag{})(span, std::forward<Vals>(vals)...)
// on a non-cv Actions lvalue with xvalue arguments (std::declval<Args>() below).
// Selector result cvref is preserved on the object expression (Red prvalue,
// Red& or const Red&), so ref-qualified / non-const operator() mismatches are
// classified identically in static probing and runtime invocation.
template<class Actions, class Tag, class... Args>
using reducer_call_result_t = decltype(std::declval<std::remove_cvref_t<Actions>&>().reducer(
    std::declval<Tag>())(std::declval<Span>(), std::declval<Args>()...));

template<class Actions, class Tag, class... Args>
concept RuleReducerInvocable =
    requires { std::declval<reducer_call_result_t<Actions, Tag, Args...>>(); };

// Member function pointer return types for all non-volatile cv/ref/noexcept
// combinations. Primary template is intentionally undefined: an unsupported
// qualifier form fails substitution inside std::void_t below.
template<class M>
struct MemberFnResult;

template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...)>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) const>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) &>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) const&>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) &&>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) const&&>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) noexcept>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) const noexcept>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) & noexcept>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) const & noexcept>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) && noexcept>
{
    using type = R;
};
template<class R, class C, class... A>
struct MemberFnResult<R (C::*)(A...) const && noexcept>
{
    using type = R;
};

template<class Red, class = void>
struct ReducerResultType
{
    static constexpr bool found = false;
};

template<class Red>
struct ReducerResultType<Red, std::void_t<typename Red::result_type>>
{
    static constexpr bool found = true;
    using type = std::remove_cvref_t<typename Red::result_type>;
};

// Extracts box<R> from &Red::operator() only for a single non-template
// operator() whose member function pointer type matches MemberFnResult.
// Overloaded / template operator() (and non-class Red) cleanly yield no_value.
// Contract: this path is ONLY valid for an explicit non-auto return type;
// taking the address of an auto-return operator() instantiates its body.
template<class Red, class = void>
struct ReducerOperatorSeed
{
    using box_type = no_value;
};

template<class Red>
struct ReducerOperatorSeed<Red,
                           std::void_t<typename MemberFnResult<decltype(&Red::operator())>::type>>
{
    using box_type =
        box<std::remove_cvref_t<typename MemberFnResult<decltype(&Red::operator())>::type>>;
};

// Compile-time static seed box for (Actions, Tag): box<R> (R may be void) or
// no_value. Pure type computation: never executes the selector body at run
// time and never touches operator() when Red::result_type is present.
template<class Actions, class Tag>
consteval auto reducer_seed_box()
{
    using Red = tag_reducer_t<Actions, Tag>;
    if constexpr (std::is_same_v<Red, void>) {
        return no_value{};
    } else if constexpr (ReducerResultType<Red>::found) {
        return box<typename ReducerResultType<Red>::type>{};
    } else {
        return typename ReducerOperatorSeed<Red>::box_type{};
    }
}

// Shared checked cursor over one entry's BodyItems for typed and fixed-value
// reduction. Item range indices in BodyItem are relative to body.begin().
struct SemBodyCursor
{
    EntryView view{};
    EntryRange body{};
    std::size_t pos = 0;

    explicit SemBodyCursor(EntryView v) noexcept : view{v}, body{v.body()} {}

    [[nodiscard]] bool at_end() const noexcept { return pos == body.size(); }

    void expect_pos(std::size_t target, const char* what) const
    {
        if (pos != target) {
            throw std::logic_error{what};
        }
    }

    void expect_body_end() const
    {
        expect_pos(body.size(), "peglib: reduction did not consume rule body");
    }

    const BodyItem& peek() const
    {
        if (pos >= body.size()) {
            throw std::logic_error{"peglib: reduction cursor reached end of entry body"};
        }
        return body[pos];
    }

    void next()
    {
        (void)peek();
        ++pos;
    }

    void advance_to(std::size_t target)
    {
        if (target < pos || target > body.size()) {
            throw std::logic_error{"peglib: invalid reduction cursor target"};
        }
        pos = target;
    }

    EntryView take_child()
    {
        const BodyItem& item = peek();
        if (item.kind() != BodyItemKind::child) {
            throw std::logic_error{"peglib: reduction expected child body item"};
        }
        EntryView child_view = view.entry(item.child_ref());
        ++pos;
        if (!child_view) {
            throw std::logic_error{"peglib: reduction child EntryRef out of range"};
        }
        return child_view;
    }

    Span take_leaf()
    {
        const BodyItem& item = peek();
        if (item.kind() != BodyItemKind::leaf) {
            throw std::logic_error{"peglib: reduction expected leaf body item"};
        }
        ++pos;
        return item.source_span();
    }

    BodyItem take_header(BodyItemKind expected, const char* what)
    {
        const BodyItem& item = peek();
        if (item.kind() != expected) {
            throw std::logic_error{what};
        }
        ++pos;
        return item;
    }
};

} // namespace detail

// Public compile-time capability queries used by R2's reducer dispatch.
template<class Actions, class Tag>
inline constexpr bool has_value_enter_v = detail::ValueEnterHook<Actions, Tag>;
template<class Actions, class Tag>
inline constexpr bool value_reduce_fits_v = detail::ValueReduceHook<Actions, Tag>;
template<class Actions, class Tag>
inline constexpr bool has_value_reduce_custom_v = detail::ValueCustomHook<Actions, Tag>;
template<class Actions, class E>
inline constexpr bool has_value_leaf_v = detail::ValueLeafHook<Actions, E>;
template<class Actions>
inline constexpr bool has_value_make_list_v = detail::ValueListHook<Actions>;
template<class Actions>
inline constexpr bool has_value_make_optional_v = detail::ValueOptionalHook<Actions>;
template<class Actions, class LevelTag>
inline constexpr bool has_chain_begin_v = detail::ValueChainBeginHook<Actions, LevelTag>;
template<class Actions, class LevelTag>
inline constexpr bool has_chain_step_v = detail::ValueChainStepHook<Actions, LevelTag>;
template<class Actions, class LevelTag>
inline constexpr bool has_chain_finish_v = detail::ValueChainFinishHook<Actions, LevelTag>;
template<class Actions, class LevelTag>
inline constexpr bool has_chain_pre_rhs_v = detail::ValueChainPreRhsHook<Actions, LevelTag>;
template<class Actions, class LevelTag>
inline constexpr bool has_chain_step_rhs_tok_v =
    detail::ValueChainStepRhsTokHook<Actions, LevelTag>;

} // namespace peg
