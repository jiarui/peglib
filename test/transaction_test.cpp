#include "doctest.h"
#include "peglib/transaction.h"

#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <new>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
std::atomic<bool> g_track_allocations{false};
std::atomic<std::size_t> g_allocations_during_rewind{0};
} // namespace

void* operator new(std::size_t size)
{
    if (g_track_allocations.load(std::memory_order_relaxed)) {
        g_allocations_during_rewind.fetch_add(1, std::memory_order_relaxed);
    }
    if (void* p = std::malloc(size ? size : 1))
        return p;
    throw std::bad_alloc{};
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace
{

template<class T>
class TestStore
{
public:
    static constexpr std::size_t block_capacity = 4;

    bool prepare_block()
    {
        if (m_blocks.empty() || m_blocks.back().size() == block_capacity) {
            m_blocks.emplace_back();
            try {
                m_blocks.back().reserve(block_capacity);
            } catch (...) {
                m_blocks.pop_back();
                throw;
            }
            return true;
        }
        return false;
    }

    void drop_last_empty_block() noexcept
    {
        if (!m_blocks.empty() && m_blocks.back().empty()) {
            m_blocks.pop_back();
        }
    }

    template<class... A>
    T& emplace(A&&... args)
    {
        T& ref = m_blocks.back().emplace_back(std::forward<A>(args)...);
        ++m_size;
        return ref;
    }

    void pop_last_value() noexcept
    {
        m_blocks.back().pop_back();
        --m_size;
    }

    void release_last_block() noexcept
    {
        if (!m_blocks.empty() && m_blocks.back().empty()) {
            m_blocks.pop_back();
        }
    }

    std::size_t size() const noexcept { return m_size; }
    std::size_t blocks() const noexcept { return m_blocks.size(); }
    T& at(std::size_t i) noexcept { return m_blocks[i / block_capacity][i % block_capacity]; }

private:
    std::vector<std::vector<T>> m_blocks;
    std::size_t m_size{0};
};

struct PayloadA
{
    static inline int live = 0;
    int value;
    std::vector<int> owned;
    explicit PayloadA(int v) : value{v}, owned(3, v) { ++live; }
    PayloadA(const PayloadA&) = delete;
    PayloadA(PayloadA&& o) noexcept : value{o.value}, owned{std::move(o.owned)} { ++live; }
    ~PayloadA() { --live; }
};

struct PayloadB
{
    static inline int live = 0;
    int value;
    explicit PayloadB(int v) : value{v} { ++live; }
    PayloadB(const PayloadB&) = delete;
    PayloadB(PayloadB&& o) noexcept : value{o.value} { ++live; }
    ~PayloadB() { --live; }
};

struct BombValue
{
    static inline bool armed = false;
    static inline int live = 0;
    int value;
    explicit BombValue(int v) : value{v}
    {
        if (armed) {
            armed = false;
            throw 77;
        }
        ++live;
    }
    ~BombValue() { --live; }
};

struct TestArena
{
    TestStore<PayloadA> a;
    TestStore<PayloadB> b;
    TestStore<BombValue> bomb;
    std::vector<char> text;
    std::size_t nodes = 0;
};

class TestBackend
{
public:
    explicit TestBackend(TestArena& arena) noexcept : m_arena{&arena} {}

    template<class Txn, class T, class... A>
    T& make(Txn& txn, A&&... args)
    {
        auto& store = store_of<T>();
        const std::uint8_t id = type_id<T>();
        if (store.prepare_block()) {
            try {
                txn.append_op(peg::UndoOp{peg::UndoOpKind::release_block, id, 0, 0});
            } catch (...) {
                store.drop_last_empty_block();
                throw;
            }
        }
        T* created = &store.emplace(std::forward<A>(args)...);
        ++m_arena->nodes;
        try {
            txn.append_op(peg::UndoOp{peg::UndoOpKind::destroy_value, id, 0, 0});
        } catch (...) {
            store.pop_last_value();
            --m_arena->nodes;
            throw;
        }
        return *created;
    }

    void destroy_value(std::uint8_t type_id) noexcept
    {
        if (type_id == 0) {
            m_arena->a.pop_last_value();
            --m_arena->nodes;
        } else if (type_id == 1) {
            m_arena->b.pop_last_value();
            --m_arena->nodes;
        } else if (type_id == 2) {
            m_arena->bomb.pop_last_value();
            --m_arena->nodes;
        }
    }

    void release_block(std::uint8_t type_id) noexcept
    {
        if (type_id == 0)
            m_arena->a.release_last_block();
        else if (type_id == 1)
            m_arena->b.release_last_block();
        else if (type_id == 2)
            m_arena->bomb.release_last_block();
    }

    void restore_text(std::uint8_t, const peg::TextUndo& undo) noexcept
    {
        m_arena->text.resize(undo.old_size);
    }

private:
    TestArena* m_arena;

    template<class T>
    static constexpr std::uint8_t type_id()
    {
        if constexpr (std::is_same_v<T, PayloadA>)
            return 0;
        else if constexpr (std::is_same_v<T, PayloadB>)
            return 1;
        else
            return 2;
    }

    template<class T>
    auto& store_of()
    {
        if constexpr (std::is_same_v<T, PayloadA>)
            return m_arena->a;
        else if constexpr (std::is_same_v<T, PayloadB>)
            return m_arena->b;
        else
            return m_arena->bomb;
    }
};

using Txn = peg::SemanticTransaction<TestBackend>;

template<class T, class... A>
T& make(Txn& txn, A&&... args)
{
    return txn.backend().template make<Txn, T>(txn, std::forward<A>(args)...);
}

void append_text(Txn& txn, TestArena& arena, char c)
{
    const std::size_t old_size = arena.text.size();
    arena.text.push_back(c);
    txn.append_text_record(0, peg::TextUndo{old_size, false});
}

} // namespace

TEST_CASE("transaction: global reverse undo restores values, blocks, node_count and text without allocation")
{
    TestArena arena;
    Txn txn{TestBackend{arena}};

    const auto root_mark = txn.mark();
    std::vector<PayloadA*> before;
    for (int i = 0; i < 6; ++i)
        before.push_back(&make<PayloadA>(txn, 100 + i));

    const auto mid_mark = txn.mark();
    PayloadA& mid_ref = make<PayloadA>(txn, 999);
    append_text(txn, arena, 'a');
    append_text(txn, arena, 'b');
    append_text(txn, arena, 'c');
    CHECK(arena.text.size() == 3);

    const auto inner_mark = txn.mark();
    for (int i = 0; i < 7; ++i)
        make<PayloadA>(txn, 500 + i);
    for (int i = 0; i < 5; ++i)
        make<PayloadB>(txn, 900 + i);
    append_text(txn, arena, 'd');
    CHECK(PayloadA::live == 6 + 1 + 7);
    CHECK(arena.nodes == 6 + 1 + 7 + 5);

    g_allocations_during_rewind.store(0, std::memory_order_relaxed);
    g_track_allocations.store(true, std::memory_order_relaxed);
    txn.rewind(inner_mark);
    g_track_allocations.store(false, std::memory_order_relaxed);
    CHECK(g_allocations_during_rewind.load(std::memory_order_relaxed) == 0);
    CHECK(arena.nodes == 6 + 1);
    CHECK(PayloadA::live == 6 + 1);
    CHECK(&arena.a.at(6) == &mid_ref);
    CHECK(arena.text.size() == 3);

    g_track_allocations.store(true, std::memory_order_relaxed);
    txn.rewind(mid_mark);
    txn.rewind(root_mark);
    g_track_allocations.store(false, std::memory_order_relaxed);
    CHECK(g_allocations_during_rewind.load(std::memory_order_relaxed) == 0);

    CHECK(arena.nodes == 0);
    CHECK(PayloadA::live == 0);
    CHECK(PayloadB::live == 0);
    CHECK(arena.a.size() == 0);
    CHECK(arena.a.blocks() == 0);
    CHECK(arena.b.blocks() == 0);
    CHECK(arena.text.empty());
    (void)mid_ref;

    // Non-nested order check after a fresh batch: mid rewind keeps pre-mark addresses stable.
    PayloadA& keep = make<PayloadA>(txn, 1);
    const auto keep_mark = txn.mark();
    for (int i = 0; i < 9; ++i)
        make<PayloadB>(txn, i);
    make<PayloadA>(txn, 2);
    txn.rewind(keep_mark);
    CHECK(arena.a.size() == 1);
    CHECK(arena.b.size() == 0);
    CHECK(arena.nodes == 1);
    CHECK(&arena.a.at(0) == &keep);
    CHECK(keep.value == 1);
}

TEST_CASE("transaction: throwing constructors leave no unlogged object and release only new empty blocks")
{
    TestArena arena;
    Txn txn{TestBackend{arena}};
    const auto root = txn.mark();

    BombValue::armed = true;
    CHECK_THROWS_AS(make<BombValue>(txn, 1), int);
    // First block was created and its release op logged, but no Bomb was constructed.
    CHECK(arena.bomb.size() == 0);
    CHECK(arena.nodes == 0);
    CHECK(BombValue::live == 0);

    make<BombValue>(txn, 2); // same block now has one live object, no release op added
    BombValue::armed = true;
    CHECK_THROWS_AS(make<BombValue>(txn, 3), int);
    CHECK(arena.bomb.size() == 1);
    CHECK(arena.nodes == 1);
    CHECK(BombValue::live == 1);

    txn.rewind(root);
    CHECK(arena.bomb.size() == 0);
    CHECK(arena.bomb.blocks() == 0);
    CHECK(arena.nodes == 0);
    CHECK(BombValue::live == 0);
}
