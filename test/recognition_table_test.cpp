#include "peglib/core.h"
#include "peglib/parse.h"

#include "doctest.h"

#include <memory>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{

using peg::ActionContext;
using peg::ArgRange;
using peg::BodyItem;
using peg::BodyItemKind;
using peg::entry_nil_value;
using peg::EntryCursor;
using peg::EntryFlags;
using peg::EntryRange;
using peg::EntryRef;
using peg::EntryStorage;
using peg::EntryView;
using peg::grammar_rule_id;
using peg::has_flag;
using peg::MatchStatus;
using peg::MemoBuckets;
using peg::Offset;
using peg::ParseResult;
using peg::RecognitionEntry;
using peg::RecognitionView;
using peg::RecognizerContext;
using peg::RuleId;
using peg::ScopeKind;
using peg::ScopeStack;
using peg::SkipMode;
using peg::status_of;
using peg::with_status;

using Table = peg::RecognitionTable;
using Lookup = peg::RuleLookup;
using Ref = peg::EntryRef;
using RId = peg::RuleId;

EntryFlags ev_flags(bool skip = false)
{
    return skip ? peg::EntryFlags::skip : peg::EntryFlags::none;
}

RId rid(std::size_t n)
{
    return RId{n};
}

Ref ref(std::size_t n)
{
    return Ref{n};
}

struct G1 : peg::recognition_grammar<G1>
{
    RULE(a) { return digit; };
    RULE(b) { return alpha; };
    PEG_START(a);
};

struct G2 : peg::recognition_grammar<G2>
{
    RULE(a) { return digit; };
    PEG_START(a);
};

struct G3 : peg::recognition_grammar<G3>
{
    RULE(a) { return digit; };
    PEG_START(a);
};

TEST_CASE("recognition: checked ids, flags and BodyItem layouts")
{
    static_assert(sizeof(RuleId) == 4);
    static_assert(sizeof(EntryRef) == 4);
    static_assert(sizeof(RecognitionEntry) == 28);
    static_assert(sizeof(BodyItem) == 16);
    static_assert(sizeof(Table::Mark) == sizeof(std::size_t) + 2 * sizeof(std::uint32_t));
    static_assert(std::is_trivially_copyable_v<RecognitionEntry>);
    static_assert(std::is_trivially_copyable_v<BodyItem>);

    CHECK_THROWS_AS(RId{entry_nil_value}, std::length_error);
    CHECK_THROWS_AS(Ref{peg::max_recognition_offset}, std::length_error);
    CHECK(RId::nil().is_nil());
    CHECK(!Ref::nil());

    CHECK(peg::status_of(peg::with_status(EntryFlags::skip, MatchStatus::abort)) ==
          MatchStatus::abort);
    CHECK(peg::has_flag(peg::with_status(EntryFlags::skip, MatchStatus::match), EntryFlags::skip));
    CHECK_FALSE(peg::has_flag(ev_flags(false), EntryFlags::skip));

    const BodyItem child = BodyItem::child(ref(3));
    CHECK(child.kind() == BodyItemKind::child);
    CHECK(child.child_ref() == ref(3));

    const BodyItem leaf = BodyItem::leaf(2, 7);
    CHECK(leaf.source_span().start == 2);
    CHECK(leaf.source_span().end == 7);
    CHECK_THROWS_AS((void)leaf.child_ref(), std::logic_error);
    CHECK_THROWS_AS(BodyItem::leaf(5, 4), std::invalid_argument);

    const BodyItem choice = BodyItem::choice(2, 4);
    CHECK(choice.winner() == 2);
    CHECK(choice.branch_end() == 4);

    const BodyItem rep = BodyItem::repetition(3, 1, 4);
    CHECK(rep.count() == 3);
    CHECK(rep.range_begin() == 1);
    CHECK(rep.range_end() == 4);

    const BodyItem opt = BodyItem::optional(false, 2, 2);
    CHECK(opt.count() == 0);
    CHECK(opt.range_end() == 2);
    CHECK_THROWS_AS((void)opt.source_span(), std::logic_error);

    const RId g1a0 = grammar_rule_id<G1, G1::a_tag>();
    const RId g1b = grammar_rule_id<G1, G1::b_tag>();
    const RId g2a = grammar_rule_id<G2, G2::a_tag>();
    CHECK(g1a0 == grammar_rule_id<G1, G1::a_tag>());
    CHECK_FALSE(g1a0 == g1b);
    CHECK_FALSE(g1a0.is_nil());
    // Grammar-local counter: another grammar starts its own sequence at 0.
    CHECK(g2a.value() == 0);
    // Touching the legacy process-wide rule registry does not shift a fresh
    // grammar's local RuleId counter (independent of registration order).
    (void)peg::detail::rule_number<G1::a_tag>();
    (void)peg::detail::rule_number<G1::b_tag>();
    (void)peg::detail::rule_number<G2::a_tag>();
    CHECK(grammar_rule_id<G3, G3::a_tag>().value() == 0);
}

TEST_CASE("recognition: MemoBuckets store only refs and preserve chain invariants")
{
    static_assert(std::is_same_v<
                  std::remove_cvref_t<decltype(*std::declval<const MemoBuckets&>().bucket_heads())>,
                  EntryRef>);

    MemoBuckets buckets{4};
    CHECK(buckets.bucket_count() == 4);
    CHECK(buckets.invariants_hold(EntryStorage{}));
    CHECK_THROWS_AS(MemoBuckets{5}, std::invalid_argument);

    EntryStorage entries;
    const RId rule = rid(11);
    const peg::SkipMode skip = SkipMode::skip;
    const std::size_t target_bucket = MemoBuckets::bucket_index_for(rule, 0, skip, 4);
    std::vector<std::size_t> positions;
    for (std::size_t p = 0; positions.size() < 3 && p < 500; ++p) {
        if (MemoBuckets::bucket_index_for(rule, static_cast<std::uint32_t>(p), skip, 4) ==
            target_bucket) {
            positions.push_back(p);
        }
    }
    REQUIRE(positions.size() == 3);

    std::vector<Ref> refs;
    for (std::size_t p : positions) {
        entries.push_back(RecognitionEntry{static_cast<Offset>(p),
                                           static_cast<Offset>(p),
                                           0,
                                           0,
                                           Ref::nil(),
                                           rule,
                                           ev_flags(true)});
        refs.push_back(Ref{entries.size() - 1});
    }

    for (Ref r : refs) {
        buckets.link(r, entries);
        CHECK(buckets.invariants_hold(entries));
    }
    CHECK(buckets.size() == 3);
    CHECK(buckets.bucket_count() == 4);
    CHECK(buckets.bucket_heads()[target_bucket] == refs[2]);
    CHECK(entries[refs[2].value()].memo_next == refs[1]);
    CHECK(entries[refs[1].value()].memo_next == refs[0]);
    CHECK(entries[refs[0].value()].memo_next.is_nil());
    for (std::size_t i = 0; i < refs.size(); ++i) {
        CHECK(buckets.find(rule, static_cast<std::uint32_t>(positions[i]), skip, entries) ==
              refs[i]);
        CHECK(peg::has_flag(entries[refs[i].value()].flags, EntryFlags::memo_pinned));
    }

    entries.push_back(RecognitionEntry{
        static_cast<Offset>(positions[0]), 0, 0, 0, Ref::nil(), rule, ev_flags(true)});
    const Ref duplicate{entries.size() - 1};
    CHECK_THROWS_AS(buckets.link(duplicate, entries), std::logic_error);
    CHECK(buckets.size() == 3);
    CHECK_FALSE(peg::has_flag(entries[duplicate.value()].flags, EntryFlags::memo_linked));

    // Unlink middle, then head, then tail; chains and flags stay exact.
    buckets.unlink(refs[1], entries);
    CHECK(buckets.find(rule, static_cast<std::uint32_t>(positions[1]), skip, entries).is_nil());
    CHECK(buckets.invariants_hold(entries));
    buckets.unlink(refs[2], entries);
    CHECK(buckets.bucket_heads()[target_bucket] == refs[0]);
    CHECK(buckets.invariants_hold(entries));
    CHECK_THROWS_AS(buckets.unlink(refs[1], entries), std::logic_error);
    buckets.unlink(refs[0], entries);
    CHECK(buckets.empty());
    CHECK(buckets.invariants_hold(entries));

    for (std::size_t i = 0; i < refs.size(); ++i) {
        buckets.link(refs[i], entries);
    }
    CHECK(buckets.find(rule, static_cast<std::uint32_t>(positions[1]), SkipMode::no_skip, entries)
              .is_nil());
    buckets.rehash(16, entries);
    CHECK(buckets.bucket_count() == 16);
    CHECK(buckets.invariants_hold(entries));
    CHECK_THROWS_AS(buckets.rehash(6, entries), std::invalid_argument);

    // Grow past 3 entries so shrinking to a 4-bucket/0.75-load table fails.
    entries.push_back(RecognitionEntry{static_cast<Offset>(positions[0] + 50),
                                       static_cast<Offset>(positions[0] + 50),
                                       0,
                                       0,
                                       Ref::nil(),
                                       rule,
                                       ev_flags(true)});
    const Ref extra{entries.size() - 1};
    buckets.link(extra, entries);
    CHECK(buckets.size() == 4);
    CHECK_THROWS_AS(buckets.rehash(4, entries), std::invalid_argument);
    CHECK(buckets.bucket_count() == 16);
    CHECK(buckets.invariants_hold(entries));

    // Invariant checker detects tampering on standalone storages.
    entries[refs[0].value()].memo_next = duplicate;
    CHECK_FALSE(buckets.invariants_hold(entries));
    entries[refs[0].value()].memo_next = Ref::nil();
    CHECK(buckets.invariants_hold(entries));

    buckets.clear(entries);
    CHECK(buckets.bucket_count() == 0);
    CHECK(buckets.size() == 0);
    CHECK(buckets.invariants_hold(entries));
    for (const RecognitionEntry& e : entries) {
        CHECK_FALSE(peg::has_flag(e.flags, EntryFlags::memo_linked));
        CHECK(e.memo_next.is_nil());
    }
}

TEST_CASE("recognition: lookup_or_open states, skip keys, reentry and immutability")
{
    Table table;
    const RId rule = rid(1);
    const RId other_rule = rid(2);

    Lookup miss = table.lookup_or_open(rule, SkipMode::no_skip, 3);
    REQUIRE(miss.evaluate);
    REQUIRE(miss.status == MatchStatus::evaluating);
    CHECK(table.open_rule_count() == 1);
    CHECK(table.entry_count() == 1);
    CHECK(table.invariants_hold());

    Lookup again = table.lookup_or_open(rule, SkipMode::no_skip, 3);
    CHECK_FALSE(again.evaluate);
    CHECK(again.reentrant());
    CHECK(again.entry == miss.entry);
    CHECK(table.entry_count() == 1);
    CHECK(table.open_rule_count() == 1);

    // Same rule and position with another SkipMode is a different memo key.
    Lookup nested = table.lookup_or_open(rule, SkipMode::skip, 3);
    REQUIRE(nested.evaluate);
    CHECK_FALSE(nested.entry == miss.entry);
    CHECK(table.open_rule_count() == 2);

    // Non-innermost completion is rejected.
    CHECK_THROWS_AS(table.succeed(miss.entry, 5), std::logic_error);

    table.push_leaf(3, 4);
    table.succeed(nested.entry, 4);
    CHECK(table.push_child(nested.entry) == 0);
    CHECK(table.open_rule_count() == 1);
    table.push_leaf(4, 5);
    table.succeed(miss.entry, 5);

    CHECK(table.root_ref() == miss.entry);
    CHECK(table.invariants_hold());
    CHECK(peg::status_of(table.entry(miss.entry).flags) == MatchStatus::match);
    CHECK(peg::status_of(table.entry(nested.entry).flags) == MatchStatus::match);
    CHECK(table.view(nested.entry).skipped());
    CHECK_FALSE(table.view(miss.entry).skipped());

    const EntryRef stable_outer = miss.entry;
    for (std::size_t i = 0; i < 64; ++i) {
        const std::size_t pos = 10 + i;
        Lookup r = table.lookup_or_open(other_rule, SkipMode::no_skip, pos);
        if (r.evaluate) {
            table.succeed(r.entry, pos + 1);
        }
    }
    // EntryRef values and published body ranges survive EntryStorage growth.
    CHECK(table.entry(stable_outer).source_end == 5);
    CHECK(table.view(stable_outer).body().size() == 2);
    CHECK(table.view(stable_outer).body()[0].child_ref() == nested.entry);
    CHECK(table.find_memo(rule, SkipMode::skip, 3) == nested.entry);

    // Done hits (success and failure) return the same entry and open no frame.
    const std::size_t entries_before_hit = table.entry_count();
    Lookup hit = table.lookup_or_open(rule, SkipMode::skip, 3);
    CHECK_FALSE(hit.evaluate);
    CHECK(hit.matched());
    CHECK(hit.entry == nested.entry);
    CHECK(table.open_rule_count() == 0);
    CHECK(table.entry_count() == entries_before_hit);

    Lookup failing = table.lookup_or_open(rule, SkipMode::no_skip, 20);
    REQUIRE(failing.evaluate);
    CHECK_THROWS_AS(table.fail(failing.entry, MatchStatus::match), std::invalid_argument);
    table.fail(failing.entry, MatchStatus::abort);
    CHECK(peg::status_of(table.entry(failing.entry).flags) == MatchStatus::abort);
    CHECK(table.entry(failing.entry).body_count == 0);
    Lookup fail_hit = table.lookup_or_open(rule, SkipMode::no_skip, 20);
    CHECK(fail_hit.status == MatchStatus::abort);
    CHECK_FALSE(fail_hit.evaluate);
    CHECK(fail_hit.entry == failing.entry);
    CHECK(table.invariants_hold());
}

TEST_CASE("recognition: Mark and rewind keep memo entries and parent frames")
{
    std::string input{"abcdefghij"};
    peg::Context<char> ctx{input};
    Table table;
    RecognizerContext rctx{&ctx, &table};
    static_assert(std::is_same_v<decltype(rctx), RecognizerContext<decltype(ctx)>>);

    const RId parent_rule = rid(100);
    const RId child_rule = rid(101);

    Lookup parent = table.lookup_or_open(parent_rule, SkipMode::no_skip, 0);
    REQUIRE(parent.evaluate);
    table.push_leaf(0, 1);
    ctx.reset(2);
    const Table::Mark branch_mark = rctx.mark();
    CHECK(branch_mark.input_position == 2);
    CHECK(branch_mark.scratch_size == 1);

    Lookup child = table.lookup_or_open(child_rule, SkipMode::no_skip, 2);
    table.open_scope(ScopeKind::alt);
    table.push_leaf(2, 3);
    table.succeed(child.entry, 3);
    table.close_scope();
    table.push_child(child.entry);

    ctx.reset(8);
    table.set_position(8);
    CHECK(table.scratch_size() == 2);
    CHECK(table.body_storage_size() == 1);

    rctx.rewind(branch_mark);
    CHECK(ctx.mark() == 2);
    CHECK(table.position() == 2);
    CHECK(table.scratch_size() == 1);
    CHECK(table.scope_depth() == 0);
    CHECK(table.open_rule_count() == 1);
    // rewind never truncates published entries/bodies or memo links.
    CHECK(table.entry_count() == 2);
    CHECK(table.body_storage_size() == 1);
    CHECK(table.find_memo(child_rule, SkipMode::no_skip, 2) == child.entry);
    CHECK(table.view(child.entry).body()[0].source_span().start == 2);
    CHECK(table.invariants_hold());

    // Reuse child through its memo hit: same EntryRef, no body copy, one child
    // BodyItem appended to the parent's current frame.
    ctx.reset(child.entry ? table.entry(child.entry).source_end : 3);
    Lookup child_hit = table.lookup_or_open(child_rule, SkipMode::no_skip, 2);
    CHECK_FALSE(child_hit.evaluate);
    CHECK(child_hit.entry == child.entry);
    table.push_child(child_hit.entry);
    const std::size_t body_before_parent = table.body_storage_size();
    table.succeed(parent.entry, 4);

    const EntryView root_view = table.root();
    CHECK(root_view.valid());
    CHECK(root_view.span().start == 0);
    CHECK(root_view.span().end == 4);
    // Rewind discarded the first branch's child BodyItem from parent scratch;
    // the parent kept its pre-mark leaf and received one child ref after retry.
    REQUIRE(root_view.body().size() == 2);
    CHECK(root_view.body()[0].source_span().start == 0);
    CHECK(root_view.body()[0].source_span().end == 1);
    CHECK(root_view.body()[1].child_ref() == child.entry);
    CHECK(root_view.child_at(1).ref() == child.entry);
    CHECK_FALSE(root_view.child_at(0).valid());
    CHECK(root_view.child_at(1).body().size() == 1);
    CHECK(root_view.child_at(1).body()[0].source_span().end == 3);
    // Child body was copied once into BodyStorage, never on its memo hit.
    CHECK(body_before_parent == 1);
    CHECK(table.body_storage_size() == body_before_parent + 2);
    CHECK(table.invariants_hold());

    // Invalid rewinds validate before mutating anything, including attempts
    // to rewind below the innermost still-open rule's scratch base.
    Lookup outer2 = table.lookup_or_open(rid(102), SkipMode::no_skip, 0);
    REQUIRE(outer2.evaluate);
    table.push_leaf(0, 1);
    const Table::Mark inside = table.mark(1);
    table.push_leaf(1, 2);
    Lookup inner2 = table.lookup_or_open(rid(103), SkipMode::no_skip, 1);
    REQUIRE(inner2.evaluate);
    CHECK_THROWS_AS(table.rewind(inside), std::logic_error);
    CHECK(table.open_rule_count() == 2);
    CHECK(table.scratch_size() == 2);
    table.fail(inner2.entry, MatchStatus::fail);
    // inner2 opened at scratch position 2: failing it preserves parent items.
    CHECK(table.scratch_size() == 2);
    table.rewind(inside);
    CHECK(table.scratch_size() == 1);

    Table::Mark too_large = table.mark(1);
    too_large.scratch_size += 10;
    const std::size_t before_entries = table.entry_count();
    CHECK_THROWS_AS(table.rewind(too_large), std::logic_error);
    CHECK(table.entry_count() == before_entries);
    CHECK(table.scratch_size() == 1);
    table.fail(outer2.entry, MatchStatus::fail);
    CHECK(table.invariants_hold());
}

TEST_CASE("recognition: fail memo, child completion errors and move semantics")
{
    Table table;
    Lookup child = table.lookup_or_open(rid(7), SkipMode::no_skip, 1);
    table.push_leaf(1, 2);
    CHECK_THROWS_AS(table.succeed(child.entry, 0), std::invalid_argument);
    CHECK(peg::status_of(table.entry(child.entry).flags) == MatchStatus::evaluating);
    CHECK(table.scratch_size() == 1);

    table.succeed(child.entry, 2);
    CHECK_THROWS_AS(table.succeed(child.entry, 3), std::logic_error);
    CHECK_THROWS_AS(table.fail(child.entry, MatchStatus::fail), std::logic_error);
    CHECK_THROWS_AS(table.push_child(ref(500)), std::out_of_range);

    Table moved{std::move(table)};
    CHECK(moved.entry_count() == 1);
    CHECK(moved.entry(child.entry).source_end == 2);
    CHECK(moved.find_memo(rid(7), SkipMode::no_skip, 1) == child.entry);
    CHECK(moved.invariants_hold());

    Table assigned;
    assigned = std::move(moved);
    CHECK(assigned.entry_count() == 1);
    CHECK(assigned.view(child.entry).body()[0].source_span().end == 2);
    CHECK(assigned.find_memo(rid(7), SkipMode::no_skip, 1) == child.entry);
    CHECK(assigned.invariants_hold());
}

TEST_CASE("recognition: failed outer root publishes no partial root entry")
{
    Table table;
    Lookup outer = table.lookup_or_open(rid(60), SkipMode::no_skip, 0);
    Lookup child = table.lookup_or_open(rid(61), SkipMode::no_skip, 1);
    table.succeed(child.entry, 2);
    table.push_child(child.entry);
    CHECK(table.root_ref().is_nil());
    table.fail(outer.entry, MatchStatus::fail);
    CHECK(table.root_ref().is_nil());
    CHECK_FALSE(static_cast<bool>(table.root()));
    CHECK(table.view(outer.entry).status() == MatchStatus::fail);
    CHECK(table.find_memo(rid(61), SkipMode::no_skip, 1) == child.entry);
    CHECK(table.invariants_hold());
}

TEST_CASE("recognition: ScopeStack cut, floor, isolation and rewind")
{
    ScopeStack scopes;
    scopes.push(ScopeKind::commit, 5);
    CHECK_FALSE(scopes.cut_active());
    scopes.apply_cut(true);
    CHECK(scopes.cut_active());
    CHECK(scopes.cut_here());

    scopes.push(ScopeKind::alt, 8);
    CHECK(scopes.top().armed_at_entry);
    CHECK_FALSE(scopes.cut_here());
    scopes.rewind_to(1);
    CHECK(scopes.depth() == 1);
    CHECK(scopes.cut_active());

    ScopeStack isolated;
    isolated.push(ScopeKind::commit, 0);
    isolated.apply_cut(true);
    isolated.push(ScopeKind::pred, 3);
    CHECK_FALSE(isolated.cut_active());
    isolated.pop();
    CHECK(isolated.cut_active());
    isolated.push(ScopeKind::attempt, 4);
    CHECK_FALSE(isolated.cut_active());
    isolated.pop();

    ScopeStack rep;
    rep.push(ScopeKind::rep, 10);
    rep.iteration_matched(15);
    CHECK(rep.top().start == 15);
    CHECK(rep.lowest_reach(20) == 15);
    CHECK_THROWS_AS(rep.iteration_matched(0x100000000ULL), std::length_error);

    // Rule cut boundary prevents a child cut from arming the caller's commit.
    Table table;
    Lookup outer = table.lookup_or_open(rid(30), SkipMode::no_skip, 0);
    table.set_position(2);
    table.open_scope(ScopeKind::commit);
    Lookup inner = table.lookup_or_open(rid(31), SkipMode::no_skip, 2);
    table.set_position(3);
    table.open_scope(ScopeKind::alt);
    table.cut();
    CHECK_FALSE(table.scopes().at(0).cut);
    CHECK_FALSE(table.scopes().cut_active(1));
    table.close_scope();
    table.fail(inner.entry, MatchStatus::fail);
    table.cut();
    CHECK(table.scopes().at(0).cut);
    table.fail(outer.entry, MatchStatus::abort);

    // rewind drops scopes opened after mark but retains committed outer cut.
    ScopeStack rewind_scopes;
    rewind_scopes.push(ScopeKind::commit, 0);
    const std::size_t mark_depth = rewind_scopes.depth();
    rewind_scopes.push(ScopeKind::alt, 2);
    rewind_scopes.apply_cut(true);
    rewind_scopes.rewind_to(mark_depth);
    CHECK(rewind_scopes.depth() == 1);
    CHECK(rewind_scopes.cut_active());
}

TEST_CASE("recognition: views, EntryCursor and ParseResult contracts")
{
    static_assert(std::is_default_constructible_v<ParseResult<G1, G1::a_tag>>);
    static_assert(std::is_move_constructible_v<ParseResult<G1, G1::a_tag>>);
    static_assert(std::is_nothrow_move_constructible_v<ParseResult<G1, G1::a_tag>>);
    static_assert(!std::is_copy_constructible_v<ParseResult<G1, G1::a_tag>>);
    static_assert(!std::is_convertible_v<ParseResult<G1, G1::a_tag>, bool>);

    ParseResult<G1, G1::a_tag> empty_result;
    CHECK_FALSE(static_cast<bool>(empty_result));
    CHECK_FALSE(empty_result.root());
    CHECK(empty_result.view().empty());
    CHECK(empty_result.action_context().input_size() == 0);
    ParseResult<G1, G1::a_tag> moved_result{std::move(empty_result)};
    CHECK_FALSE(static_cast<bool>(moved_result));

    Table table;
    Lookup c1 = table.lookup_or_open(rid(40), SkipMode::no_skip, 0);
    table.push_leaf(0, 1);
    table.succeed(c1.entry, 1);

    Lookup root = table.lookup_or_open(rid(41), SkipMode::no_skip, 0);
    table.push_child(c1.entry);
    table.push_leaf(1, 2);
    table.push_body(BodyItem::choice(0, 3));
    table.push_body(BodyItem::repetition(2, 0, 2));
    table.push_body(BodyItem::optional(true, 0, 1));
    table.succeed(root.entry, 5);

    const EntryView rv = table.view().view(root.entry);
    REQUIRE(rv);
    CHECK(rv.body_count() == 5);
    CHECK(rv.body().size() == 5);
    const EntryRange rbody = rv.body();
    CHECK_THROWS_AS((void)rbody[99], std::out_of_range);
    CHECK(rv.child_at(0).ref() == c1.entry);
    CHECK_FALSE(rv.child_at(1).valid());
    CHECK(table.view(ref(999)).valid() == false);
    CHECK(table.invariants_hold());

    EntryCursor cursor{rv};
    CHECK(cursor.depth() == 1);
    CHECK_FALSE(cursor.at_end());
    CHECK(cursor.item().kind() == BodyItemKind::child);
    REQUIRE(cursor.child().ref() == c1.entry);
    cursor.enter(cursor.child());
    CHECK(cursor.depth() == 2);
    CHECK(cursor.item().kind() == BodyItemKind::leaf);
    cursor.leave();
    CHECK(cursor.depth() == 1);
    CHECK(cursor.item().kind() == BodyItemKind::child);
    cursor.next();
    CHECK(cursor.item().kind() == BodyItemKind::leaf);
    CHECK(cursor.item().source_span().start == 1);
    CHECK_FALSE(cursor.child());
    cursor.next();
    CHECK(cursor.item().kind() == BodyItemKind::choice);
    cursor.next();
    CHECK(cursor.item().count() == 2);
    cursor.next();
    CHECK(cursor.item().kind() == BodyItemKind::optional);
    cursor.next();
    CHECK(cursor.at_end());
    CHECK_THROWS_AS((void)cursor.item(), std::out_of_range);
    CHECK_THROWS_AS(cursor.next(), std::out_of_range);
    cursor.leave();
    CHECK(cursor.at_end());
    CHECK_THROWS_AS(cursor.leave(), std::logic_error);
}

// ---- Actions API and type deduction fixtures ------------------------------

struct MoveBox
{
    std::unique_ptr<int> value = std::make_unique<int>(0);
    MoveBox() = default;
    explicit MoveBox(int n) : value{std::make_unique<int>(n)} {}
    MoveBox(MoveBox&&) noexcept = default;
    MoveBox& operator=(MoveBox&&) noexcept = default;
    MoveBox(const MoveBox&) = delete;
    MoveBox& operator=(const MoveBox&) = delete;
};

struct ChainCalc : peg::recognition_grammar<ChainCalc>
{
    RULE(number) { return +tok(digit); };
    RULE(factor) { return number | (ch('(') >> expr >> ch(')')); };
    RULE(term) { return factor >> *(ch('*') >> factor); };
    RULE(expr) { return (expr >> ch('+') >> term) | term; };
    PEG_START(expr);
};

struct ChainTypedA
{
    long long reduce(ChainCalc::number_tag, peg::Span, std::vector<char>) { return 1; }
    long long reduce(ChainCalc::term_tag, peg::Span, long long, std::vector<long long>)
    {
        return 2;
    }
    long long reduce(ChainCalc::expr_tag, peg::Span, long long, long long) { return 3; }
};

struct ChainTypedB
{
    struct Result
    {};
    Result reduce(ChainCalc::number_tag, peg::Span, std::vector<char>) { return {}; }
    Result reduce(ChainCalc::term_tag, peg::Span, Result, std::vector<Result>) { return {}; }
    Result reduce(ChainCalc::expr_tag, peg::Span, Result, Result) { return {}; }
    Result reduce(ChainCalc::expr_tag, peg::Span, Result r) { return r; }
    Result reduce(ChainCalc::factor_tag, peg::Span, Result r) { return r; }
};

struct SelfTyped
{
    long long reduce(ChainCalc::number_tag, peg::Span, std::vector<char>) { return 0; }
    long long reduce(ChainCalc::expr_tag, peg::Span, long long, long long) { return 1; }
};

struct SelfGrammar : peg::recognition_grammar<SelfGrammar>
{
    RULE(number) { return +tok(digit); };
    RULE(expr) { return (expr >> ch('+') >> number) | number; };
    RULE(cycle) { return cycle >> ch('x'); };
    RULE(m1) { return m2; };
    RULE(m2) { return m1; };
    PEG_START(expr);
};

struct NumberOnlyTyped
{
    long long reduce(SelfGrammar::number_tag, peg::Span, std::vector<char>) { return 0; }
};

struct MixedOutcomeTyped
{
    long long reduce(SelfGrammar::number_tag, peg::Span, std::vector<char>) { return 0; }
    int reduce(SelfGrammar::expr_tag, peg::Span, long long, long long) { return 1; }
};

struct MutualBase : peg::recognition_grammar<MutualBase>
{
    RULE(a) { return b | number; };
    RULE(b) { return a >> ch('x'); };
    RULE(number) { return +tok(digit); };
    PEG_START(a);
};

struct MutualTyped
{
    int reduce(MutualBase::number_tag, peg::Span, std::vector<char>) { return 1; }
};

struct TokenElement
{
    int id = 0;
};

struct TokenCalc : peg::recognition_grammar<TokenCalc>
{
    using element_type = TokenElement;
    RULE(one) { return tok(any); };
    RULE(many) { return +tok(any); };
    PEG_START(one);
};

struct TokenTyped
{
    int reduce(TokenCalc::one_tag, peg::Span, TokenElement t) { return t.id; }
    int reduce(TokenCalc::many_tag, peg::Span, std::vector<TokenElement> v)
    {
        return static_cast<int>(v.size());
    }
};

struct FixedMoveActions
{
    using value_type = MoveBox;

    template<class Tag>
    void enter(peg::ActionContext&, peg::EntryView)
    {}

    template<class Tag>
    MoveBox reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<MoveBox>)
    {
        return {};
    }

    template<class Tag>
    MoveBox reduce_custom(peg::ActionContext&, peg::EntryCursor&, peg::EntryView)
    {
        return {};
    }

    template<class E>
    MoveBox leaf(peg::ActionContext&, peg::Span)
    {
        return {};
    }

    MoveBox make_list(peg::ActionContext&, peg::ArgRange<MoveBox>) { return {}; }

    MoveBox make_optional(peg::ActionContext&, MoveBox v, bool) { return v; }

    template<class LevelTag>
    void chain_begin(peg::ActionContext&)
    {}

    template<class LevelTag>
    MoveBox chain_step(peg::ActionContext&, MoveBox acc, MoveBox, MoveBox rhs)
    {
        return std::move(acc);
    }

    template<class LevelTag>
    MoveBox chain_finish(peg::ActionContext&, MoveBox acc)
    {
        return acc;
    }
};

struct PartialFixed
{
    using value_type = int;
    template<class Tag>
    int reduce(peg::ActionContext&, peg::EntryView, peg::ArgRange<int>)
    {
        return 0;
    }
};

struct BadEnterFixed : PartialFixed
{
    template<class Tag>
    int enter(peg::ActionContext&, peg::EntryView)
    {
        return 1;
    }
};

struct NoReduceFixed
{
    using value_type = int;
};

template<class R, class A>
concept HasReduceCall = requires(R& r, A& a) { r.reduce(a); };

template<class G, class Tag, class A>
concept HasRuleShortcutCall =
    requires(peg::Context<char>& c, peg::rule_ref<Tag> r, A& a) { G::parse(r, c, a); };

TEST_CASE("recognition: typed rule result deduction and R0 seed findings")
{
    static_assert(peg::TypedRuleFor<ChainCalc, ChainCalc::number_tag, ChainTypedA>);
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<ChainCalc, ChainCalc::number_tag, ChainTypedA>,
                       long long>);
    // factor is transparent on both branches (single value per branch).
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<ChainCalc, ChainCalc::factor_tag, ChainTypedA>,
                       long long>);
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<ChainCalc, ChainCalc::term_tag, ChainTypedA>,
                       long long>);
    // Recursive expr has no RULE(name, T) type and no unary reduce: its base
    // branch term seeds long long and its binary branch is verified against it.
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<ChainCalc, ChainCalc::expr_tag, ChainTypedA>,
                       long long>);

    static_assert(peg::TypedRuleFor<ChainCalc, ChainCalc::expr_tag, ChainTypedB>);
    using BResult = ChainTypedB::Result;
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<ChainCalc, ChainCalc::expr_tag, ChainTypedB>,
                       BResult>);

    // A different Actions object over the same rules deduces its own result type.
    static_assert(
        !std::is_same_v<peg::rule_semantic_value_t<ChainCalc, ChainCalc::expr_tag, ChainTypedA>,
                        peg::rule_semantic_value_t<ChainCalc, ChainCalc::expr_tag, ChainTypedB>>);

    static_assert(!peg::TypedRuleFor<SelfGrammar, SelfGrammar::cycle_tag, NumberOnlyTyped>);
    static_assert(!peg::TypedRuleFor<SelfGrammar, SelfGrammar::m1_tag, NumberOnlyTyped>);
    static_assert(!peg::TypedRuleFor<SelfGrammar, SelfGrammar::m2_tag, NumberOnlyTyped>);
    // Binary branch with two values and no matching reduce is not transparent.
    static_assert(!peg::TypedRuleFor<SelfGrammar, SelfGrammar::expr_tag, NumberOnlyTyped>);
    // Branch return types must agree (int vs long long is rejected).
    static_assert(!peg::TypedRuleFor<SelfGrammar, SelfGrammar::expr_tag, MixedOutcomeTyped>);

    // Mutual recursion without local types seeds from a's non-recursive branch.
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<MutualBase, MutualBase::a_tag, MutualTyped>,
                       int>);
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<MutualBase, MutualBase::b_tag, MutualTyped>,
                       int>);

    // element_type on G supplies leaf value types for token-like inputs.
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<TokenCalc, TokenCalc::one_tag, TokenTyped>, int>);

    // Fixed value_type Actions never need local or inferred per-rule types.
    static_assert(peg::FixedValueActions<FixedMoveActions>);
    static_assert(!peg::TypedRuleFor<ChainCalc, ChainCalc::expr_tag, FixedMoveActions>);
    static_assert(
        std::is_same_v<peg::rule_semantic_value_t<ChainCalc, ChainCalc::expr_tag, FixedMoveActions>,
                       MoveBox>);

    static_assert(peg::has_value_enter_v<FixedMoveActions, ChainCalc::expr_tag>);
    static_assert(peg::value_reduce_fits_v<FixedMoveActions, ChainCalc::expr_tag>);
    static_assert(peg::has_value_reduce_custom_v<FixedMoveActions, ChainCalc::expr_tag>);
    static_assert(
        peg::has_value_leaf_v<FixedMoveActions, peg::tok_t<peg::pred_t<peg::detail::digit_fn>>>);
    static_assert(peg::has_value_make_list_v<FixedMoveActions>);
    static_assert(peg::has_value_make_optional_v<FixedMoveActions>);
    static_assert(peg::has_chain_begin_v<FixedMoveActions, ChainCalc::expr_tag>);
    static_assert(peg::has_chain_step_v<FixedMoveActions, ChainCalc::expr_tag>);
    static_assert(peg::has_chain_finish_v<FixedMoveActions, ChainCalc::expr_tag>);

    static_assert(!peg::has_value_enter_v<PartialFixed, ChainCalc::expr_tag>);
    static_assert(peg::value_reduce_fits_v<PartialFixed, ChainCalc::expr_tag>);
    static_assert(!peg::has_value_reduce_custom_v<PartialFixed, ChainCalc::expr_tag>);
    static_assert(!peg::has_value_enter_v<BadEnterFixed, ChainCalc::expr_tag>);
    static_assert(!peg::value_reduce_fits_v<NoReduceFixed, int>);
}

TEST_CASE("recognition: ActionContext, ArgRange and public parse signatures")
{
    std::string input{"12345"};
    peg::Context<char> ctx{input};
    ctx.reset(2);
    peg::ActionContext actx{ctx};
    CHECK(actx.has_input<peg::Context<char>>());
    CHECK_FALSE(actx.has_input<int>());
    CHECK(actx.input<peg::Context<char>>().mark() == 2);
    CHECK(&actx.input<peg::Context<char>>() == &ctx);
    CHECK(actx.position() == 2);
    CHECK(actx.input_size() == 5);
    CHECK(actx.slice(peg::Span{1, 4}) == "234");
    CHECK_THROWS_AS((void)actx.input<int>(), std::logic_error);

    peg::ActionContext default_ctx;
    CHECK(default_ctx.position() == 0);
    CHECK(default_ctx.input_size() == 0);
    CHECK_THROWS_AS((void)default_ctx.slice(peg::Span{0, 0}), std::logic_error);

    std::vector<TokenElement> tokens{{1}, {2}, {3}};
    peg::Context<TokenElement> tctx{tokens};
    peg::ActionContext token_actx{tctx};
    CHECK(token_actx.has_input<peg::Context<TokenElement>>());
    CHECK(token_actx.input_size() == 3);
    CHECK_THROWS_AS((void)token_actx.slice(peg::Span{0, 1}), std::logic_error);

    int values[]{1, 2, 3};
    peg::ArgRange<int> range{values, 3};
    peg::ArgRange<const int> const_range{range};
    range[0] = 10;
    CHECK(const_range[0] == 10);
    CHECK(const_range.size() == 3);
    int sum = 0;
    for (int v : const_range) {
        sum += v;
    }
    CHECK(sum == 15);
}

TEST_CASE("recognition: public parse/reduce/recognize signature types")
{
    using Ctx = peg::Context<char>;
    using StartResult = decltype(ChainCalc::parse(std::declval<Ctx&>()));
    using RuleResult = decltype(ChainCalc::parse(ChainCalc::number, std::declval<Ctx&>()));
    static_assert(std::is_same_v<StartResult, peg::ParseResult<ChainCalc, ChainCalc::expr_tag>>);
    static_assert(std::is_same_v<RuleResult, peg::ParseResult<ChainCalc, ChainCalc::number_tag>>);

    static_assert(std::is_same_v<decltype(ChainCalc::parse(std::declval<Ctx&>(),
                                                           std::declval<ChainTypedA&>())),
                                 std::optional<long long>>);
    static_assert(std::is_same_v<decltype(ChainCalc::parse(ChainCalc::number,
                                                           std::declval<Ctx&>(),
                                                           std::declval<FixedMoveActions&>())),
                                 std::optional<MoveBox>>);
    static_assert(std::is_same_v<decltype(ChainCalc::recognize(std::declval<Ctx&>())), bool>);
    static_assert(
        std::is_same_v<decltype(ChainCalc::recognize(ChainCalc::number, std::declval<Ctx&>())),
                       bool>);

    // Same sealed table, three consumers with three unrelated output types.
    static_assert(
        std::is_same_v<decltype(std::declval<StartResult&>().reduce(std::declval<ChainTypedA&>())),
                       long long>);
    static_assert(
        std::is_same_v<decltype(std::declval<StartResult&>().reduce(std::declval<ChainTypedB&>())),
                       ChainTypedB::Result>);
    static_assert(std::is_same_v<decltype(std::declval<StartResult&>().reduce(
                                     std::declval<FixedMoveActions&>())),
                                 MoveBox>);

    // An unsupported typed rule result cleanly removes shortcut and reduce.
    using Unsupported = peg::ParseResult<ChainCalc, ChainCalc::term_tag>;
    static_assert(!HasReduceCall<Unsupported, NumberOnlyTyped>);
    static_assert(!HasRuleShortcutCall<ChainCalc, ChainCalc::term_tag, NumberOnlyTyped>);
}
} // namespace
