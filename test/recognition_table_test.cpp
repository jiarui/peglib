#include "peglib/parse.h"

#include "doctest.h"

#include <concepts>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <peglib.h>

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
using peg::status_of;
using peg::with_status;

using Table = peg::RecognitionTable;
using Lookup = peg::RuleLookup;
using Ref = peg::EntryRef;
using RId = peg::RuleId;

EntryFlags ev_flags(bool = false)
{
    return EntryFlags::none;
}

RId rid(std::size_t n)
{
    return RId{n};
}

Ref ref(std::size_t n)
{
    return Ref{n};
}

struct G1 : peg::grammar<G1>
{
    RULE(a) { return digit; };
    RULE(b) { return alpha; };
    PEG_START(a);
};

struct G2 : peg::grammar<G2>
{
    RULE(a) { return digit; };
    PEG_START(a);
};

struct G3 : peg::grammar<G3>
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

    CHECK(peg::status_of(peg::with_status(EntryFlags::lr_seed, MatchStatus::abort)) ==
          MatchStatus::abort);
    CHECK(peg::has_flag(peg::with_status(EntryFlags::lr_seed, MatchStatus::match),
                        EntryFlags::lr_seed));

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
    // Local RuleId counters are independent of earlier lookups.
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
    const std::size_t target_bucket = MemoBuckets::bucket_index_for(rule, 0, 4);
    std::vector<std::size_t> positions;
    for (std::size_t p = 0; positions.size() < 3 && p < 500; ++p) {
        if (MemoBuckets::bucket_index_for(rule, static_cast<std::uint32_t>(p), 4) ==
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
        CHECK(buckets.find(rule, static_cast<std::uint32_t>(positions[i]), entries) == refs[i]);
    }

    entries.push_back(RecognitionEntry{
        static_cast<Offset>(positions[0]), 0, 0, 0, Ref::nil(), rule, ev_flags(true)});
    const Ref duplicate{entries.size() - 1};
    CHECK_THROWS_AS(buckets.link(duplicate, entries), std::logic_error);
    CHECK(buckets.size() == 3);
    CHECK_FALSE(peg::has_flag(entries[duplicate.value()].flags, EntryFlags::memo_linked));

    // Unlink middle, then head, then tail; chains and flags stay exact.
    buckets.unlink(refs[1], entries);
    CHECK(buckets.find(rule, static_cast<std::uint32_t>(positions[1]), entries).is_nil());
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
    CHECK(buckets.find(rule, static_cast<std::uint32_t>(positions[1]), entries) == refs[1]);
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

TEST_CASE("recognition: lookup_or_open states, single memo key, reentry and immutability")
{
    Table table;
    const RId rule = rid(1);
    const RId other_rule = rid(2);

    Lookup miss = table.lookup_or_open(rule, 3);
    REQUIRE(miss.evaluate);
    REQUIRE(miss.status == MatchStatus::evaluating);
    CHECK(table.open_rule_count() == 1);
    CHECK(table.entry_count() == 1);
    CHECK(table.invariants_hold());

    Lookup again = table.lookup_or_open(rule, 3);
    CHECK_FALSE(again.evaluate);
    CHECK(again.reentrant());
    CHECK(again.entry == miss.entry);
    CHECK(table.entry_count() == 1);
    CHECK(table.open_rule_count() == 1);

    Lookup inner = table.lookup_or_open(other_rule, 3);
    REQUIRE(inner.evaluate);
    CHECK(inner.entry != miss.entry);
    CHECK(table.open_rule_count() == 2);

    CHECK_THROWS_AS(table.succeed(miss.entry, 5), std::logic_error);
    table.push_leaf(3, 4);
    table.succeed(inner.entry, 4);
    CHECK(table.push_child(inner.entry) == 0);
    CHECK(table.open_rule_count() == 1);
    table.push_leaf(4, 5);
    table.succeed(miss.entry, 5);

    CHECK(table.root_ref() == miss.entry);
    CHECK(table.invariants_hold());
    CHECK(peg::status_of(table.entry(miss.entry).flags) == MatchStatus::match);
    CHECK(peg::status_of(table.entry(inner.entry).flags) == MatchStatus::match);

    const EntryRef stable_outer = miss.entry;
    for (std::size_t i = 0; i < 64; ++i) {
        const std::size_t pos = 10 + i;
        Lookup r = table.lookup_or_open(rid(200 + i), pos);
        if (r.evaluate) {
            table.succeed(r.entry, pos + 1);
        }
    }
    CHECK(table.entry(stable_outer).source_end == 5);
    CHECK(table.view(stable_outer).body().size() == 2);
    CHECK(table.view(stable_outer).body()[0].child_ref() == inner.entry);
    CHECK(table.find_memo(rule, 3) == miss.entry);

    const std::size_t entries_before_hit = table.entry_count();
    Lookup hit = table.lookup_or_open(rule, 3);
    CHECK_FALSE(hit.evaluate);
    CHECK(hit.matched());
    CHECK(hit.entry == miss.entry);
    CHECK(table.open_rule_count() == 0);
    CHECK(table.entry_count() == entries_before_hit);
    CHECK(table.position() == 5);
    CHECK(table.mark().input_position == 5);
    CHECK(table.root_ref() == hit.entry);

    Lookup failing = table.lookup_or_open(rule, 20);
    REQUIRE(failing.evaluate);
    CHECK_THROWS_AS(table.fail(failing.entry, MatchStatus::match), std::invalid_argument);
    table.fail(failing.entry, MatchStatus::abort);
    CHECK(peg::status_of(table.entry(failing.entry).flags) == MatchStatus::abort);
    CHECK(table.entry(failing.entry).body_count == 0);
    Lookup fail_hit = table.lookup_or_open(rule, 20);
    CHECK(fail_hit.status == MatchStatus::abort);
    CHECK_FALSE(fail_hit.evaluate);
    CHECK(fail_hit.entry == failing.entry);
    CHECK(table.position() == 20);
    CHECK(table.root_ref().is_nil());
    CHECK(table.invariants_hold());

    Lookup outer_again = table.lookup_or_open(other_rule, 100);
    REQUIRE(outer_again.evaluate);
    Lookup nested_hit = table.lookup_or_open(rule, 3);
    CHECK_FALSE(nested_hit.evaluate);
    CHECK(nested_hit.matched());
    CHECK(table.position() == 5);
    CHECK(table.mark().input_position == 5);
    CHECK(table.root_ref().is_nil());
    table.push_child(nested_hit.entry);
    table.succeed(outer_again.entry, 100 + 5);
    CHECK(table.root_ref() == outer_again.entry);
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

    Lookup parent = table.lookup_or_open(parent_rule, 0);
    REQUIRE(parent.evaluate);
    table.push_leaf(0, 1);
    ctx.reset(2);
    const Table::Mark branch_mark = rctx.mark();
    CHECK(branch_mark.input_position == 2);
    CHECK(branch_mark.scratch_size == 1);

    Lookup child = table.lookup_or_open(child_rule, 2);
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
    CHECK(table.find_memo(child_rule, 2) == child.entry);
    CHECK(table.view(child.entry).body()[0].source_span().start == 2);
    CHECK(table.invariants_hold());

    // Reuse child through its memo hit: same EntryRef, no body copy, one child
    // BodyItem appended to the parent's current frame.
    ctx.reset(child.entry ? table.entry(child.entry).source_end : 3);
    Lookup child_hit = table.lookup_or_open(child_rule, 2);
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
    Lookup outer2 = table.lookup_or_open(rid(102), 0);
    REQUIRE(outer2.evaluate);
    table.push_leaf(0, 1);
    const Table::Mark inside = table.mark(1);
    table.push_leaf(1, 2);
    Lookup inner2 = table.lookup_or_open(rid(103), 1);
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
    Lookup child = table.lookup_or_open(rid(7), 1);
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
    CHECK(moved.find_memo(rid(7), 1) == child.entry);
    CHECK(moved.invariants_hold());

    Table assigned;
    assigned = std::move(moved);
    CHECK(assigned.entry_count() == 1);
    CHECK(assigned.view(child.entry).body()[0].source_span().end == 2);
    CHECK(assigned.find_memo(rid(7), 1) == child.entry);
    CHECK(assigned.invariants_hold());
}

TEST_CASE("recognition: failed outer root publishes no partial root entry")
{
    Table table;
    Lookup outer = table.lookup_or_open(rid(60), 0);
    Lookup child = table.lookup_or_open(rid(61), 1);
    table.succeed(child.entry, 2);
    table.push_child(child.entry);
    CHECK(table.root_ref().is_nil());
    table.fail(outer.entry, MatchStatus::fail);
    CHECK(table.root_ref().is_nil());
    CHECK_FALSE(static_cast<bool>(table.root()));
    CHECK(table.view(outer.entry).status() == MatchStatus::fail);
    CHECK(table.find_memo(rid(61), 1) == child.entry);
    CHECK(table.invariants_hold());
}

TEST_CASE("recognition: ScopeStack cut, floor, isolation and rewind")
{
    ScopeStack scopes;
    scopes.push(ScopeKind::commit, 5, 0);
    CHECK_FALSE(scopes.cut_active(0));
    scopes.apply_cut(true, 0);
    CHECK(scopes.cut_active(0));
    CHECK(scopes.cut_here(0));

    scopes.push(ScopeKind::alt, 8, 0);
    CHECK(scopes.top().armed_at_entry);
    CHECK_FALSE(scopes.cut_here(0));
    CHECK_FALSE(scopes.cut_active(1));
    scopes.rewind_to(1);
    CHECK(scopes.depth() == 1);
    CHECK(scopes.cut_active(0));

    ScopeStack isolated;
    isolated.push(ScopeKind::commit, 0, 0);
    isolated.apply_cut(true, 0);
    isolated.push(ScopeKind::pred, 3, 0);
    CHECK_FALSE(isolated.cut_active(0));
    isolated.pop();
    CHECK(isolated.cut_active(0));
    isolated.push(ScopeKind::attempt, 4, 0);
    CHECK_FALSE(isolated.cut_active(0));
    isolated.pop();

    ScopeStack rep;
    rep.push(ScopeKind::rep, 10, 0);
    rep.iteration_matched(15);
    CHECK(rep.top().start == 15);
    CHECK(rep.lowest_reach(20) == 15);
    CHECK_THROWS_AS(rep.iteration_matched(0x100000000ULL), std::length_error);

    // Rule cut boundary prevents a child cut from arming the caller's commit.
    Table table;
    Lookup outer = table.lookup_or_open(rid(30), 0);
    table.set_position(2);
    table.open_scope(ScopeKind::commit);
    Lookup inner = table.lookup_or_open(rid(31), 2);
    table.set_position(3);
    table.open_scope(ScopeKind::alt);
    table.cut();
    CHECK_FALSE(table.scopes().at(0).cut);
    CHECK_FALSE(table.scopes().cut_active(1));
    CHECK_FALSE(table.cut_active());
    CHECK_FALSE(table.cut_here());
    table.close_scope();
    table.fail(inner.entry, MatchStatus::fail);
    table.cut();
    CHECK(table.scopes().at(0).cut);
    CHECK(table.cut_active());
    CHECK(table.cut_here());
    table.fail(outer.entry, MatchStatus::abort);

    // Table and RecognizerContext cut_active/cut_here use the innermost open
    // rule's entry scope boundary rather than raw whole-stack depth 0.
    std::string cut_input{"abc"};
    peg::Context<char> cut_ctx{cut_input};
    Table table2;
    RecognizerContext rctx2{&cut_ctx, &table2};
    Lookup outer2 = table2.lookup_or_open(rid(32), 0);
    table2.open_scope(ScopeKind::commit); // record 0, outer rule boundary = 0
    rctx2.cut();
    CHECK(rctx2.cut_active());
    CHECK(rctx2.cut_here()); // record 0 was not armed at its own entry

    Lookup inner2 = table2.lookup_or_open(rid(33), 0); // boundary = 1
    table2.open_scope(ScopeKind::alt);                 // record 1
    CHECK_FALSE(table2.cut_active()); // outer commit at record 0 is below inner boundary
    CHECK_FALSE(table2.cut_here());

    table2.open_scope(ScopeKind::commit); // record 2, armed_at_entry = false
    rctx2.cut();                          // arms record 2 above inner boundary 1
    CHECK(table2.cut_active());
    CHECK(table2.cut_here());

    table2.open_scope(ScopeKind::alt); // record 3, armed_at_entry = true
    CHECK(table2.cut_active());
    CHECK_FALSE(table2.cut_here()); // innermost scope was entered already armed

    table2.close_scope();
    table2.close_scope();
    CHECK_FALSE(table2.cut_active()); // record 2 commit popped; back to record 1 alt
    table2.close_scope();
    table2.fail(inner2.entry, MatchStatus::fail);
    CHECK(table2.cut_active()); // back in outer rule: record 0 commit still armed
    table2.close_scope();
    table2.fail(outer2.entry, MatchStatus::fail);
    CHECK(table2.invariants_hold());

    // rewind drops scopes opened after mark but retains committed outer cut.
    ScopeStack rewind_scopes;
    rewind_scopes.push(ScopeKind::commit, 0, 0);
    const std::size_t mark_depth = rewind_scopes.depth();
    rewind_scopes.push(ScopeKind::alt, 2, 0);
    rewind_scopes.apply_cut(true, 0);
    rewind_scopes.rewind_to(mark_depth);
    CHECK(rewind_scopes.depth() == 1);
    CHECK(rewind_scopes.cut_active(0));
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
    ParseResult<G1, G1::a_tag> moved_result{std::move(empty_result)};
    CHECK_FALSE(static_cast<bool>(moved_result));

    Table table;
    Lookup c1 = table.lookup_or_open(rid(40), 0);
    table.push_leaf(0, 1);
    table.succeed(c1.entry, 1);

    Lookup root = table.lookup_or_open(rid(41), 0);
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

    EntryCursor shared{rv};
    shared.next();
    CHECK(shared.index() == 1u);
    {
        EntryCursor::Scope scope{shared, rv};
        CHECK(shared.depth() == 1u);
        CHECK(shared.index() == 0u);
        shared.next();
        CHECK(shared.index() == 1u);
        CHECK(shared.depth() == 1u);
    }
    CHECK(shared.depth() == 1u);
    CHECK(shared.index() == 1u);

    {
        EntryCursor::Scope scope{shared, rv};
        CHECK(shared.depth() == 1u);
        shared.leave();
        CHECK(shared.depth() == 0u);
        CHECK_THROWS_AS(shared.leave(), std::logic_error);
        CHECK(shared.depth() == 0u);
    }
    CHECK(shared.depth() == 1u);
    CHECK(shared.index() == 1u);

    {
        EntryCursor::Scope scope{shared, rv};
        shared.enter(rv);
        CHECK(shared.depth() == 2u);
    }
    CHECK(shared.depth() == 1u);
    CHECK(shared.index() == 1u);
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

struct ChainCalc : peg::grammar<ChainCalc>
{
    RULE(number) { return +tok(digit); };
    RULE(factor) { return number | (ch('(') >> expr >> ch(')')); };
    RULE(term) { return factor >> *(ch('*') >> factor); };
    RULE(expr) { return (expr >> ch('+') >> term) | term; };
    PEG_START(expr);
};

struct ChainTypedA
{
    struct NumberReducer
    {
        long long operator()(peg::Span, std::vector<char>) { return 1; }
    };
    struct TermReducer
    {
        long long operator()(peg::Span, long long, std::vector<long long>) { return 2; }
    };
    struct ExprReducer
    {
        long long operator()(peg::Span, long long, long long) { return 3; }
    };

    NumberReducer reducer(ChainCalc::number_tag) { return {}; }
    TermReducer reducer(ChainCalc::term_tag) { return {}; }
    ExprReducer reducer(ChainCalc::expr_tag) { return {}; }
};

struct ChainTypedB
{
    struct Result
    {};

    struct NumberReducer
    {
        Result operator()(peg::Span, std::vector<char>) { return {}; }
    };
    struct TermReducer
    {
        Result operator()(peg::Span, Result, std::vector<Result>) { return {}; }
    };
    struct ExprReducer
    {
        Result operator()(peg::Span, Result, Result) { return {}; }
        Result operator()(peg::Span, Result r) { return r; }
    };
    struct FactorReducer
    {
        Result operator()(peg::Span, Result r) { return r; }
    };

    NumberReducer reducer(ChainCalc::number_tag) { return {}; }
    TermReducer reducer(ChainCalc::term_tag) { return {}; }
    ExprReducer reducer(ChainCalc::expr_tag) { return {}; }
    FactorReducer reducer(ChainCalc::factor_tag) { return {}; }
};

struct SelfTyped
{
    struct NumberReducer
    {
        long long operator()(peg::Span, std::vector<char>) { return 0; }
    };
    struct ExprReducer
    {
        long long operator()(peg::Span, long long, long long) { return 1; }
    };

    NumberReducer reducer(ChainCalc::number_tag) { return {}; }
    ExprReducer reducer(ChainCalc::expr_tag) { return {}; }
};

struct SelfGrammar : peg::grammar<SelfGrammar>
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
    struct NumberReducer
    {
        long long operator()(peg::Span, std::vector<char>) { return 0; }
    };
    NumberReducer reducer(SelfGrammar::number_tag) { return {}; }
};

struct MixedOutcomeTyped
{
    struct NumberReducer
    {
        long long operator()(peg::Span, std::vector<char>) { return 0; }
    };
    struct ExprReducer
    {
        int operator()(peg::Span, long long, long long) { return 1; }
    };

    NumberReducer reducer(SelfGrammar::number_tag) { return {}; }
    ExprReducer reducer(SelfGrammar::expr_tag) { return {}; }
};

struct MutualBase : peg::grammar<MutualBase>
{
    RULE(a) { return b | number; };
    RULE(b) { return a >> ch('x'); };
    RULE(number) { return +tok(digit); };
    PEG_START(a);
};

struct MutualTyped
{
    struct NumberReducer
    {
        int operator()(peg::Span, std::vector<char>) { return 1; }
    };
    NumberReducer reducer(MutualBase::number_tag) { return {}; }
};

struct TokenElement
{
    int id = 0;
};

struct TokenCalc : peg::grammar<TokenCalc>
{
    using element_type = TokenElement;
    RULE(one) { return tok(any); };
    RULE(many) { return +tok(any); };
    PEG_START(one);
};

struct TokenTyped
{
    struct OneReducer
    {
        int operator()(peg::Span, TokenElement t) { return t.id; }
    };
    struct ManyReducer
    {
        int operator()(peg::Span, std::vector<TokenElement> v)
        {
            return static_cast<int>(v.size());
        }
    };

    OneReducer reducer(TokenCalc::one_tag) { return {}; }
    ManyReducer reducer(TokenCalc::many_tag) { return {}; }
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
    static_assert(
        std::is_same_v<StartResult, peg::ParseResult<ChainCalc, ChainCalc::expr_tag, Ctx>>);
    static_assert(
        std::is_same_v<RuleResult, peg::ParseResult<ChainCalc, ChainCalc::number_tag, Ctx>>);

    static_assert(std::is_same_v<decltype(ChainCalc::parse(std::declval<Ctx&>(),
                                                           std::declval<ChainTypedA&>())),
                                 std::optional<long long>>);
    static_assert(std::is_same_v<decltype(ChainCalc::parse(ChainCalc::number,
                                                           std::declval<Ctx&>(),
                                                           std::declval<FixedMoveActions&>())),
                                 std::optional<MoveBox>>);
    // recognize works on all three diagnostic policies and returns bool.
    using RecCtx = peg::Context<char, void, peg::diag_none>;
    static_assert(
        std::is_same_v<decltype(ChainCalc::recognize(std::declval<peg::Context<char>&>())), bool>);
    static_assert(std::is_same_v<decltype(ChainCalc::recognize(
                                     std::declval<peg::Context<char, void, peg::diag_single>&>())),
                                 bool>);
    static_assert(std::is_same_v<decltype(ChainCalc::recognize(std::declval<RecCtx&>())), bool>);
    static_assert(
        std::is_same_v<decltype(ChainCalc::recognize(ChainCalc::number, std::declval<RecCtx&>())),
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

    // Unsupported typed rule result fails TypedRuleFor (entry points report a fixed static_assert).
    static_assert(!peg::TypedRuleFor<ChainCalc, ChainCalc::term_tag, NumberOnlyTyped, Ctx>);
}

// ---- R0 review regression fixtures ----------------------------------------

// Two grammars differing in rule declaration order: anchored has declared
// std::string while its child text's inferred Map value is std::string_view.
// Neither Map insertion nor query root may let std::string_view shadow std::string;
// the anchor body is also genuinely reducible via static_cast to std::string.
struct AnchorShadowOrderA : peg::grammar<AnchorShadowOrderA>
{
    RULE(num) { return +tok(digit); };
    RULE(text) { return num >> ch('!'); };
    RULE(anchored, std::string) { return text; };
    RULE(parent) { return anchored; };
    RULE(pair_rule) { return anchored >> parent; };
    PEG_START(parent);
};

struct AnchorShadowOrderB : peg::grammar<AnchorShadowOrderB>
{
    RULE(pair_rule) { return anchored >> parent; };
    RULE(parent) { return anchored; };
    RULE(anchored, std::string) { return text; };
    RULE(text) { return num >> ch('!'); };
    RULE(num) { return +tok(digit); };
    PEG_START(parent);
};

template<class G>
struct AnchorShadowActions
{
    struct NumReducer
    {
        long long operator()(peg::Span, std::vector<char>) { return {}; };
    };
    struct TextReducer
    {
        auto operator()(peg::Span, long long) { return std::string_view{"abc"}; }
    };
    struct ParentReducer
    {
        int operator()(peg::Span, std::string) { return 0; };
    };
    struct PairReducer
    {
        double operator()(peg::Span, std::string, int) { return 0.0; };
    };

    NumReducer reducer(typename G::num_tag) { return {}; }
    TextReducer reducer(typename G::text_tag) { return {}; }
    ParentReducer reducer(typename G::parent_tag) { return {}; }
    PairReducer reducer(typename G::pair_rule_tag) { return {}; }
};

struct TokenNoAlias : peg::grammar<TokenNoAlias>
{
    RULE(one) { return tok(any); };
    RULE(many) { return +tok(any); };
    PEG_START(one);
};

struct TokenNoAliasTyped
{
    struct OneReducer
    {
        int operator()(peg::Span, TokenElement) { return 0; };
    };
    struct ManyReducer
    {
        int operator()(peg::Span, std::vector<TokenElement>) { return 0; };
    };

    OneReducer reducer(TokenNoAlias::one_tag) { return {}; }
    ManyReducer reducer(TokenNoAlias::many_tag) { return {}; }
};

struct MinimalTokenContext
{
    using value_type = TokenElement;
};

struct ValueCatGrammar : peg::grammar<ValueCatGrammar>
{
    RULE(base) { return +tok(digit); };
    RULE(moved_pair) { return base >> base; };
    RULE(rvalue_ref) { return base >> base; };
    RULE(lvalue_only) { return base >> base; };
    PEG_START(moved_pair);
};

struct ValueCatActions
{
    struct BaseReducer
    {
        MoveBox operator()(peg::Span, std::vector<char>) { return {}; };
    };
    struct MovedPairReducer
    {
        MoveBox operator()(peg::Span, MoveBox, MoveBox) { return {}; };
    };
    struct RvalueRefReducer
    {
        int operator()(peg::Span, MoveBox&&, const MoveBox&) { return 0; };
    };
    struct LvalueOnlyReducer
    {
        long long operator()(peg::Span, MoveBox&, MoveBox&) { return {}; };
    };

    BaseReducer reducer(ValueCatGrammar::base_tag) { return {}; }
    MovedPairReducer reducer(ValueCatGrammar::moved_pair_tag) { return {}; }
    RvalueRefReducer reducer(ValueCatGrammar::rvalue_ref_tag) { return {}; }
    LvalueOnlyReducer reducer(ValueCatGrammar::lvalue_only_tag) { return {}; }
};

struct OverloadGrammar : peg::grammar<OverloadGrammar>
{
    RULE(text, std::string) { return +alpha; };
    RULE(pick) { return text; };
    PEG_START(pick);
};

struct RvalueFirstActions
{
    struct PickReducer
    {
        int operator()(peg::Span, std::string&&) { return 0; };
        long long operator()(peg::Span, const std::string&) { return {}; };
    };

    PickReducer reducer(OverloadGrammar::pick_tag) { return {}; }
};

struct ConstRefActions
{
    struct PickReducer
    {
        long long operator()(peg::Span, const std::string&) { return {}; };
    };

    PickReducer reducer(OverloadGrammar::pick_tag) { return {}; }
};

struct RefResultActions
{
    struct PickReducer
    {
        const int& operator()(peg::Span, std::string) { return {}; };
    };

    PickReducer reducer(OverloadGrammar::pick_tag) { return {}; }
};

struct TupleCommitGrammar : peg::grammar<TupleCommitGrammar>
{
    RULE(num) { return +tok(digit); };
    RULE(committed) { return commit(num >> num); };
    RULE(attempted) { return attempt(num >> num); };
    RULE(tuple_child) { return num; };
    RULE(tuple_parent) { return tuple_child >> num; };
    PEG_START(tuple_parent);
};

struct TupleCommitActions
{
    struct NumReducer
    {
        int operator()(peg::Span, std::vector<char>) { return 0; };
    };
    struct CommittedReducer
    {
        long long operator()(peg::Span, int, int) { return {}; };
    };
    struct AttemptedReducer
    {
        double operator()(peg::Span, int, int) { return 0.0; };
    };
    struct TupleChildReducer
    {
        std::tuple<int, int> operator()(peg::Span, int) { return {0, 0}; }
    };
    struct TupleParentReducer
    {
        short operator()(peg::Span, std::tuple<int, int>, int) { return 0; };
    };

    NumReducer reducer(TupleCommitGrammar::num_tag) { return {}; }
    CommittedReducer reducer(TupleCommitGrammar::committed_tag) { return {}; }
    AttemptedReducer reducer(TupleCommitGrammar::attempted_tag) { return {}; }
    TupleChildReducer reducer(TupleCommitGrammar::tuple_child_tag) { return {}; }
    TupleParentReducer reducer(TupleCommitGrammar::tuple_parent_tag) { return {}; }
};

struct VoidValueActions
{
    using value_type = void;
};

struct MissingMarkInput
{
    std::size_t input_size() const noexcept { return 0; }
};

struct MissingSizeInput
{
    std::size_t mark() const noexcept { return 0; }
};

struct NonStringSliceInput
{
    std::size_t mark() const noexcept { return 3; }
    std::size_t input_size() const noexcept { return 7; }
    int slice(peg::Span) const noexcept { return 42; } // not convertible to std::string
};

struct NoStartGrammar : peg::grammar<NoStartGrammar>
{
    RULE(only, int) { return digit; };
};

struct EmptyTypedActions
{};

TEST_CASE("recognition: declared anchors are never shadowed by inferred map entries")
{
    using ActsA = AnchorShadowActions<AnchorShadowOrderA>;
    using ActsB = AnchorShadowActions<AnchorShadowOrderB>;

    static_assert(peg::TypedRuleFor<AnchorShadowOrderA, AnchorShadowOrderA::num_tag, ActsA>);
    static_assert(peg::TypedRuleFor<AnchorShadowOrderA, AnchorShadowOrderA::parent_tag, ActsA>);
    static_assert(peg::TypedRuleFor<AnchorShadowOrderA, AnchorShadowOrderA::pair_rule_tag, ActsA>);
    static_assert(
        std::is_same_v<
            peg::rule_semantic_value_t<AnchorShadowOrderA, AnchorShadowOrderA::num_tag, ActsA>,
            long long>);
    static_assert(
        std::is_same_v<
            peg::rule_semantic_value_t<AnchorShadowOrderA, AnchorShadowOrderA::anchored_tag, ActsA>,
            std::string>);
    static_assert(
        std::is_same_v<
            peg::rule_semantic_value_t<AnchorShadowOrderA, AnchorShadowOrderA::parent_tag, ActsA>,
            int>);
    static_assert(std::is_same_v<peg::rule_semantic_value_t<AnchorShadowOrderA,
                                                            AnchorShadowOrderA::pair_rule_tag,
                                                            ActsA>,
                                 double>);

    // Reversed declaration order and a different query root give the same
    // per-rule types (monotonicity / root independence of Map).
    static_assert(
        std::is_same_v<
            peg::rule_semantic_value_t<AnchorShadowOrderB, AnchorShadowOrderB::parent_tag, ActsB>,
            int>);
    static_assert(std::is_same_v<peg::rule_semantic_value_t<AnchorShadowOrderB,
                                                            AnchorShadowOrderB::pair_rule_tag,
                                                            ActsB>,
                                 double>);
    static_assert(
        std::is_same_v<
            peg::rule_semantic_value_t<AnchorShadowOrderB, AnchorShadowOrderB::anchored_tag, ActsB>,
            std::string>);

    // Without Reducers, text and num fall back to transparent argument types that
    // cannot convert to std::string, so the anchor is rejected cleanly at type level.
    static_assert(!peg::TypedRuleFor<AnchorShadowOrderA,
                                     AnchorShadowOrderA::anchored_tag,
                                     EmptyTypedActions>);

    // With convertible body values, reducing the anchor never calls a Reducer on
    // the anchored tag and produces the anchor type at runtime too.
    std::string src = "7!";
    peg::Context ctx{src};
    AnchorShadowActions<AnchorShadowOrderA> acts;
    auto anchored_v = AnchorShadowOrderA::parse(AnchorShadowOrderA::anchored, ctx, acts);
    REQUIRE(anchored_v.has_value());
    static_assert(std::is_same_v<std::remove_cvref_t<decltype(*anchored_v)>, std::string>);
    CHECK(*anchored_v == "abc");
}

TEST_CASE("recognition: real Ctx drives leaf value types without element_type")
{
    using TokenCtx = peg::Context<TokenElement>;
    static_assert(
        peg::TypedRuleFor<TokenNoAlias, TokenNoAlias::one_tag, TokenNoAliasTyped, TokenCtx>);
    static_assert(std::is_same_v<peg::rule_semantic_value_t<TokenNoAlias,
                                                            TokenNoAlias::one_tag,
                                                            TokenNoAliasTyped,
                                                            TokenCtx>,
                                 int>);
    static_assert(std::is_same_v<peg::rule_semantic_value_t<TokenNoAlias,
                                                            TokenNoAlias::many_tag,
                                                            TokenNoAliasTyped,
                                                            MinimalTokenContext>,
                                 int>);

    // parse(ctx, actions) uses TokenElement from ctx (not the default char guess).
    static_assert(std::is_same_v<decltype(TokenNoAlias::parse(std::declval<TokenCtx&>(),
                                                              std::declval<TokenNoAliasTyped&>())),
                                 std::optional<int>>);
    static_assert(std::is_same_v<decltype(TokenNoAlias::parse(TokenNoAlias::many,
                                                              std::declval<TokenCtx&>(),
                                                              std::declval<TokenNoAliasTyped&>())),
                                 std::optional<int>>);

    using TableResult = decltype(TokenNoAlias::parse(std::declval<TokenCtx&>()));
    static_assert(std::is_same_v<TableResult,
                                 peg::ParseResult<TokenNoAlias, TokenNoAlias::one_tag, TokenCtx>>);
    static_assert(std::is_same_v<decltype(std::declval<TableResult&>().reduce(
                                     std::declval<TokenNoAliasTyped&>())),
                                 int>);

    using ManyTableResult =
        decltype(TokenNoAlias::parse(TokenNoAlias::many, std::declval<TokenCtx&>()));
    static_assert(std::is_same_v<ManyTableResult,
                                 peg::ParseResult<TokenNoAlias, TokenNoAlias::many_tag, TokenCtx>>);
    static_assert(std::is_same_v<decltype(std::declval<ManyTableResult&>().reduce(
                                     std::declval<TokenNoAliasTyped&>())),
                                 int>);
}

TEST_CASE("recognition: Actions cvref handling and reduce value-category contract")
{
    // FixedValueActions strips cvref, so TypedRuleFor stays false for all cvrefs.
    static_assert(peg::FixedValueActions<FixedMoveActions&>);
    static_assert(peg::FixedValueActions<const FixedMoveActions&>);
    static_assert(peg::FixedValueActions<FixedMoveActions&&>);
    static_assert(!peg::FixedValueActions<VoidValueActions&>);
    static_assert(!peg::FixedValueActions<const VoidValueActions>);
    static_assert(!peg::TypedRuleFor<ChainCalc, ChainCalc::expr_tag, FixedMoveActions&>);
    static_assert(!peg::TypedRuleFor<ChainCalc, ChainCalc::expr_tag, const FixedMoveActions&>);
    static_assert(peg::TypedRuleFor<ChainCalc, ChainCalc::expr_tag, ChainTypedA&>);
    static_assert(peg::TypedRuleFor<ChainCalc, ChainCalc::expr_tag, const ChainTypedA&>);
    static_assert(peg::has_value_enter_v<FixedMoveActions&, ChainCalc::expr_tag>);
    static_assert(peg::value_reduce_fits_v<FixedMoveActions&, ChainCalc::expr_tag>);
    static_assert(peg::has_value_make_optional_v<const FixedMoveActions&>);

    // Move-only by-value, T&& and const T& overloads all match rvalue probing;
    // non-const lvalue-reference-only overloads do not (multi-arg branch fails).
    static_assert(
        peg::TypedRuleFor<ValueCatGrammar, ValueCatGrammar::moved_pair_tag, ValueCatActions>);
    static_assert(std::is_same_v<peg::rule_semantic_value_t<ValueCatGrammar,
                                                            ValueCatGrammar::moved_pair_tag,
                                                            ValueCatActions>,
                                 MoveBox>);
    static_assert(std::is_same_v<peg::rule_semantic_value_t<ValueCatGrammar,
                                                            ValueCatGrammar::rvalue_ref_tag,
                                                            ValueCatActions>,
                                 int>);
    static_assert(
        !peg::TypedRuleFor<ValueCatGrammar, ValueCatGrammar::lvalue_only_tag, ValueCatActions>);

    // Coexisting T&& and const T& overloads select T&& for rvalue arguments.
    static_assert(std::is_same_v<peg::rule_semantic_value_t<OverloadGrammar,
                                                            OverloadGrammar::pick_tag,
                                                            RvalueFirstActions>,
                                 int>);
    static_assert(
        std::is_same_v<
            peg::rule_semantic_value_t<OverloadGrammar, OverloadGrammar::pick_tag, ConstRefActions>,
            long long>);

    // reduce returning a reference type deduces its remove_cvref value type.
    using PickCtx = peg::Context<char>;
    static_assert(std::is_same_v<peg::rule_semantic_value_t<OverloadGrammar,
                                                            OverloadGrammar::pick_tag,
                                                            RefResultActions>,
                                 int>);
    static_assert(std::is_same_v<decltype(OverloadGrammar::parse(
                                     std::declval<PickCtx&>(), std::declval<RefResultActions&>())),
                                 std::optional<int>>);
}

TEST_CASE("recognition: commit/attempt sequence args and tuple child arguments")
{
    static_assert(peg::TypedRuleFor<TupleCommitGrammar,
                                    TupleCommitGrammar::committed_tag,
                                    TupleCommitActions>);
    static_assert(std::is_same_v<peg::rule_semantic_value_t<TupleCommitGrammar,
                                                            TupleCommitGrammar::committed_tag,
                                                            TupleCommitActions>,
                                 long long>);
    static_assert(std::is_same_v<peg::rule_semantic_value_t<TupleCommitGrammar,
                                                            TupleCommitGrammar::attempted_tag,
                                                            TupleCommitActions>,
                                 double>);
    // A child rule returning std::tuple<int, int> is ONE positional argument
    // in its parent sequence, not split into two separate int arguments.
    static_assert(std::is_same_v<peg::rule_semantic_value_t<TupleCommitGrammar,
                                                            TupleCommitGrammar::tuple_parent_tag,
                                                            TupleCommitActions>,
                                 short>);

    using Ctx = peg::Context<char>;
    static_assert(
        std::is_same_v<decltype(TupleCommitGrammar::parse(TupleCommitGrammar::tuple_child,
                                                          std::declval<Ctx&>(),
                                                          std::declval<TupleCommitActions&>())),
                       std::optional<std::tuple<int, int>>>);
}

TEST_CASE("recognition: ActionContext constructor constraints and start-tag gating")
{
    static_assert(std::is_constructible_v<ActionContext, peg::Context<char>&>);
    static_assert(!std::is_constructible_v<ActionContext, const peg::Context<char>&>);
    static_assert(!std::is_constructible_v<ActionContext, MissingMarkInput&>);
    static_assert(!std::is_constructible_v<ActionContext, MissingSizeInput&>);
    static_assert(std::is_constructible_v<ActionContext, NonStringSliceInput&>);
    static_assert(!std::is_constructible_v<ActionContext, NonStringSliceInput&&>);

    NonStringSliceInput input;
    ActionContext actx{input};
    CHECK(actx.position() == 3);
    CHECK(actx.input_size() == 7);
    CHECK_THROWS_AS((void)actx.slice(peg::Span{0, 1}), std::logic_error);

    using Ctx = peg::Context<char>;
    static_assert(!peg::detail::has_peg_start<NoStartGrammar>());
    static_assert(peg::detail::has_peg_start<ChainCalc>());
    static_assert(
        std::is_same_v<decltype(NoStartGrammar::parse(NoStartGrammar::only, std::declval<Ctx&>())),
                       peg::ParseResult<NoStartGrammar, NoStartGrammar::only_tag, Ctx>>);
    static_assert(
        std::is_same_v<decltype(NoStartGrammar::parse(NoStartGrammar::only,
                                                      std::declval<Ctx&>(),
                                                      std::declval<EmptyTypedActions&>())),
                       std::optional<int>>);
}

TEST_CASE("recognition: MemoBuckets::replace swaps link in place with flag transfer and checks")
{
    using Flags = peg::EntryFlags;
    const Flags match_f = peg::with_status(Flags::none, MatchStatus::match);
    const Flags fail_f = peg::with_status(Flags::none, MatchStatus::fail);
    const Flags abort_f = peg::with_status(Flags::none, MatchStatus::abort);

    MemoBuckets buckets{8};
    EntryStorage entries;
    const RId rule = rid(77);
    const std::size_t target_b = MemoBuckets::bucket_index_for(rule, 0, 8);
    std::size_t neighbor_pos = 1;
    while (MemoBuckets::bucket_index_for(rule, static_cast<std::uint32_t>(neighbor_pos), 8) !=
           target_b) {
        ++neighbor_pos;
    }

    auto push = [&](Offset begin, Offset end, Flags f, RId r) {
        entries.push_back(RecognitionEntry{begin, end, 0, 0, Ref::nil(), r, f});
        return Ref{entries.size() - 1};
    };

    // Chain built: link old0 (K0) then neighbor (K1, same bucket) -> chain [neighbor, old0].
    Ref old0 = push(0, 2, match_f | Flags::lr_seed, rule);
    Ref neighbor = push(
        static_cast<Offset>(neighbor_pos), static_cast<Offset>(neighbor_pos + 1), match_f, rule);
    Ref cand = push(0, 3, match_f, rule);
    Ref abort_cand = push(0, 0, abort_f, rule);
    Ref fail_cand = push(0, 1, fail_f, rule);
    Ref wrong_pos = push(1, 2, match_f, rule);
    Ref wrong_rule = push(0, 2, match_f, rid(78));

    buckets.link(old0, entries);
    buckets.link(neighbor, entries);
    REQUIRE(buckets.size() == 2u);
    REQUIRE(buckets.bucket_heads()[target_b] == neighbor);

    // Non-allocating in-place splice in middle/tail position (predecessor = neighbor).
    buckets.replace(old0, cand, entries);
    CHECK(buckets.size() == 2u);
    CHECK(buckets.bucket_heads()[target_b] == neighbor);
    CHECK(entries[neighbor.value()].memo_next == cand);
    CHECK(entries[cand.value()].memo_next.is_nil());
    CHECK(buckets.find(rule, 0, entries) == cand);
    CHECK(has_flag(entries[cand.value()].flags, Flags::memo_linked));
    CHECK(has_flag(entries[cand.value()].flags, Flags::lr_seed));
    CHECK_FALSE(has_flag(entries[old0.value()].flags, Flags::memo_linked));
    CHECK_FALSE(has_flag(entries[old0.value()].flags, Flags::lr_seed));
    CHECK(entries[old0.value()].memo_next.is_nil());
    CHECK(entries[old0.value()].source_end == 2u);
    CHECK(buckets.invariants_hold(entries));

    // Negative checks leave chain, flags and size untouched.
    CHECK_THROWS_AS(buckets.replace(cand, cand, entries), std::logic_error);
    CHECK_THROWS_AS(buckets.replace(Ref::nil(), cand, entries), std::out_of_range);
    CHECK_THROWS_AS(buckets.replace(cand, Ref{9999}, entries), std::out_of_range);
    CHECK_THROWS_AS(buckets.replace(cand, neighbor, entries),
                    std::logic_error); // new already linked
    CHECK_THROWS_AS(buckets.replace(neighbor, wrong_pos, entries),
                    std::invalid_argument); // key pos mismatch
    CHECK_THROWS_AS(buckets.replace(cand, wrong_rule, entries),
                    std::invalid_argument); // key rule mismatch
    CHECK_THROWS_AS(buckets.replace(cand, fail_cand, entries), std::logic_error); // new status fail

    // Unlinked old entry, and new entry with non-nil memo_next despite memo_linked clear.
    Ref unlinked_old = push(0, 2, match_f, rule);
    CHECK_THROWS_AS(buckets.replace(unlinked_old, cand, entries), std::logic_error);
    Ref bad_next = push(0, 2, match_f, rule);
    entries[bad_next.value()].memo_next = neighbor;
    CHECK_THROWS_AS(buckets.replace(cand, bad_next, entries), std::logic_error);
    entries[bad_next.value()].memo_next = Ref::nil();

    CHECK(buckets.size() == 2u);
    CHECK(buckets.find(rule, 0, entries) == cand);
    CHECK(buckets.invariants_hold(entries));

    // abort status candidate accepted by replace on head position (previous = nil).
    {
        MemoBuckets mb{8};
        EntryStorage es;
        es.push_back(RecognitionEntry{0, 2, 0, 0, Ref::nil(), rule, match_f | Flags::lr_seed});
        es.push_back(RecognitionEntry{0, 0, 0, 0, Ref::nil(), rule, abort_f});
        Ref o{0};
        Ref a{1};
        mb.link(o, es);
        mb.replace(o, a, es); // previous nil -> bucket head becomes a
        CHECK(mb.bucket_heads()[target_b] == a);
        CHECK(mb.find(rule, 0, es) == a);
        CHECK(has_flag(es[1].flags, Flags::memo_linked));
        CHECK(has_flag(es[1].flags, Flags::lr_seed));
        CHECK(mb.invariants_hold(es));
        CHECK_THROWS_AS(mb.replace(o, a, es), std::logic_error); // old no longer linked
        // evaluating status candidate rejected:
        es.push_back(RecognitionEntry{0, 0, 0, 0, Ref::nil(), rule, Flags::none});
        Ref ev{2};
        CHECK_THROWS_AS(mb.replace(a, ev, es), std::logic_error);
        (void)abort_cand;
    }
}

TEST_CASE("recognition: RecognitionTable replace_memo/open_lr_candidate LR seed lifecycle")
{
    using Flags = peg::EntryFlags;
    const RuleId rule{4242};
    Table t;
    Lookup lk = t.lookup_or_open(rule, 0);
    REQUIRE_FALSE(lk.matched());
    const Ref anchor = lk.entry;
    CHECK(t.open_rule_count() == 1u);
    t.mark_lr_anchor(anchor);
    CHECK(has_flag(t.entry(anchor).flags, Flags::lr_seed));
    t.succeed(anchor, 2);
    CHECK(t.open_rule_count() == 0u);
    CHECK(t.invariants_hold());

    const std::size_t memo_size = t.memo_buckets().size();
    Ref cand = t.open_lr_candidate(rule, 0);
    CHECK_FALSE(has_flag(t.entry(cand).flags, Flags::memo_linked));
    CHECK(t.invariants_hold()); // unlinked evaluating candidate with open scratch frame counts
    t.succeed(cand, 3);
    CHECK(t.entry(cand).source_end == 3u);
    t.replace_memo(anchor, cand);
    CHECK(t.find_memo(rule, 0) == cand);
    CHECK(t.memo_buckets().size() == memo_size);
    CHECK(has_flag(t.entry(cand).flags, Flags::lr_seed));
    CHECK_FALSE(has_flag(t.entry(anchor).flags, Flags::memo_linked));
    CHECK(t.entry(anchor).source_end == 2u); // old version body/range untouched
    CHECK(t.invariants_hold());

    // Abort candidate can also supersede best and then end_lr_head clears lr_seed.
    Ref cand2 = t.open_lr_candidate(rule, 0);
    t.fail(cand2, MatchStatus::abort);
    t.replace_memo(cand, cand2);
    CHECK(t.find_memo(rule, 0) == cand2);
    CHECK(t.memo_buckets().size() == memo_size);
    CHECK(t.view(cand2).status() == MatchStatus::abort);
    t.end_lr_head(cand2);
    CHECK_FALSE(has_flag(t.entry(cand2).flags, Flags::lr_seed));
    CHECK(t.invariants_hold());

    // set_root_ref validates status and clear() resets all LR/diagnostic work state.
    Ref m1 = t.open_lr_candidate(rule, 0);
    t.succeed(m1, 1);
    t.set_root_ref(m1);
    CHECK(t.root_ref() == m1);
    t.set_root_ref(Ref::nil());
    t.clear();
    CHECK(t.entry_count() == 0u);
    CHECK(t.memo_buckets().size() == 0u);
    CHECK(t.root_ref().is_nil());
    CHECK(t.lr_head_count() == 0u);
    CHECK(t.invariants_hold());
}

} // namespace
