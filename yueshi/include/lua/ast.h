#pragma once

// Lua 5.4 arena AST.
//
// The parser builds nodes directly into an AstDocument's node arena. An
// AstNode is a 16-byte variant of stable, non-owning payload pointers; a Box is
// the same handle and supports the historical `*box` / `box->` spelling. Child
// links and list elements never own heap pointers.
//
// All textual fields are AstText: a TextRef into the TextStore shared with the
// TokenStream plus the store pointer used to resolve it. Names, unescaped
// string literals and long-bracket strings therefore remain zero-copy slices
// of the source; escaped strings reference the decoded-text arena. No AST node
// owns or allocates a std::string.
//
// AstDocument owns the TextStore and the node arena. A handle is only valid
// while its owning AstDocument (or an AstText's TextStore) is alive. Every
// node carries its source byte range [start, end).

#include <cstddef>
#include <cstdint>
#include <vector>
#include <tuple>
#include <memory>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include "lua/text.h"
#include "peglib/transaction.h"

#include <cassert>

namespace ys
{
    namespace lua
    {
        namespace detail
        {
            struct AstArena;
            struct AstUndoBackend;
        } // namespace detail

        using AstArena = detail::AstArena;

        // A view over a string stored in the document's TextStore.
        struct AstText {
            const TextStore* store{nullptr};
            TextRef ref{};

            [[nodiscard]] std::string_view view() const noexcept
            {
                return store ? store->resolve(ref) : std::string_view{};
            }
            [[nodiscard]] std::string str() const
            {
                return std::string{view()};
            }
            [[nodiscard]] bool empty() const noexcept { return ref.length == 0; }
            [[nodiscard]] std::size_t size() const noexcept { return ref.length; }

            operator std::string_view() const noexcept { return view(); }

            friend bool operator==(AstText a, std::string_view b) noexcept
            {
                return a.view() == b;
            }
            friend bool operator==(std::string_view a, AstText b) noexcept
            {
                return a == b.view();
            }
            friend bool operator!=(AstText a, std::string_view b) noexcept
            {
                return !(a == b);
            }
            friend bool operator!=(std::string_view a, AstText b) noexcept
            {
                return !(a == b);
            }
        };

        inline std::ostream& operator<<(std::ostream& os, AstText text)
        {
            const auto sv = text.view();
            os.write(sv.data(), static_cast<std::streamsize>(sv.size()));
            return os;
        }

        struct Nil; struct Skip;
        struct True; struct False; struct IntLit; struct FltLit; struct StrLit; struct Vararg;
        struct Name; struct BinOp; struct UnOp; struct Paren; struct Index; struct Field;
        struct Call; struct MethodCall; struct TableCtor; struct FieldEntry;
        struct FuncBody; struct FuncDef; struct Block; struct Chunk;
        struct Assign; struct CallStat; struct Do; struct While; struct Repeat; struct If;
        struct NumericFor; struct GenericFor; struct LocalDecl; struct LocalFunction;
        struct FuncStat; struct FuncName; struct Goto; struct Label; struct Break; struct Return;

        using AstNodeVariant = std::variant<
            Nil*, Skip*, True*, False*, IntLit*, FltLit*, StrLit*, Vararg*,
            Name*, BinOp*, UnOp*, Paren*, Index*, Field*, Call*, MethodCall*,
            TableCtor*, FieldEntry*, FuncBody*, FuncDef*, Block*, Chunk*,
            Assign*, CallStat*, Do*, While*, Repeat*, If*, NumericFor*, GenericFor*,
            LocalDecl*, LocalFunction*, FuncStat*, FuncName*, Goto*, Label*, Break*, Return*
        >;

        // Handles used for both AstNode and Box. `Box` is retained as a
        // spelling for child slots; `*box` is the identity and `box->` is the
        // handle itself.
        struct AstNode {
            AstNodeVariant v{};

            [[nodiscard]] bool valid() const noexcept
            {
                return !v.valueless_by_exception() &&
                       std::visit([](const auto* p) { return p != nullptr; }, v);
            }
            [[nodiscard]] explicit operator bool() const noexcept { return valid(); }
            [[nodiscard]] std::size_t index() const noexcept { return v.index(); }

            AstNode& operator*() noexcept { return *this; }
            const AstNode& operator*() const noexcept { return *this; }
            AstNode* operator->() noexcept { return this; }
            const AstNode* operator->() const noexcept { return this; }

            [[nodiscard]] std::size_t start() const noexcept;
            [[nodiscard]] std::size_t end() const noexcept;
        };

        using Box = AstNode;

        enum class BinOpKind : unsigned char {
            // arithmetic
            Add, Sub, Mul, Div, FloorDiv, Mod, Pow,    // + - * / // % ^
            Concat,                                     // ..
            // relational
            Lt, Le, Gt, Ge, Eq, Ne,                     // < <= > >= == ~=
            // bitwise
            BAnd, BOr, BXor, Shl, Shr,                  // & | ~ << >>
            // logical
            And, Or,                                    // and or
        };

        enum class UnOpKind : unsigned char {
            Neg, Not, Len, BNot,                        // - not # ~
        };

        // Variable attribute: <const>, <close>, none, or invalid (unknown
        // spelling — rejected at compile time; Lua 5.4 §3.3.7).
        enum class Attrib : unsigned char { None, Const, Close, Invalid };

        // -------------------------------------------------------------------
        // Arena node payload structs. Every alternative has start/end fields;
        // child edges are AstNode handles and text fields are AstText views.
        // -------------------------------------------------------------------

        // First alternative — must be default-constructible. Represents both
        // Lua `nil` and "no value".
        struct Nil { std::size_t start{0}, end{0}; };

        // Transparent result for rules whose match should not appear in the
        // AST.
        struct Skip { std::size_t start{0}, end{0}; };

        // --- Literals ---
        struct True   { std::size_t start{0}, end{0}; };
        struct False  { std::size_t start{0}, end{0}; };
        struct IntLit { long long value{0}; std::size_t start{0}, end{0}; };
        struct FltLit { double value{0.0}; std::size_t start{0}, end{0}; };
        struct StrLit { AstText value; std::size_t start{0}, end{0}; };
        struct Vararg { std::size_t start{0}, end{0}; };

        // --- Primary expressions ---
        struct Name { AstText name; std::size_t start{0}, end{0}; };

        struct BinOp {
            BinOpKind op{};
            AstNode lhs{};
            AstNode rhs{};
            std::size_t start{0}, end{0};
        };

        struct UnOp {
            UnOpKind op{};
            AstNode operand{};
            std::size_t start{0}, end{0};
        };

        struct Paren { AstNode exp{}; std::size_t start{0}, end{0}; };

        struct Index { AstNode obj{}; AstNode key{}; std::size_t start{0}, end{0}; };

        struct Field { AstNode obj{}; AstText name; std::size_t start{0}, end{0}; };

        struct Call {
            AstNode func{};
            std::vector<AstNode> args;
            std::size_t start{0}, end{0};
        };

        struct MethodCall {
            AstNode obj{};
            AstText method;
            std::vector<AstNode> args;
            std::size_t start{0}, end{0};
        };

        struct FieldEntry {
            enum class Kind : unsigned char { Positional, Bracketed, Named };
            Kind kind{Kind::Positional};
            AstNode key{};
            AstNode value{};
            AstText name;
            std::size_t start{0}, end{0};
        };

        struct TableCtor {
            std::vector<FieldEntry> fields;
            std::size_t start{0}, end{0};
        };

        struct Param {
            enum class Kind : unsigned char { Name, Vararg };
            Kind kind{Kind::Name};
            AstText name;
            std::size_t start{0}, end{0};
        };

        struct FuncBody {
            std::vector<Param> params;
            AstNode body{};  // holds a Block
            std::size_t start{0}, end{0};
        };

        struct FuncDef { FuncBody body; std::size_t start{0}, end{0}; };

        // --- Statements ---
        struct Block {
            std::vector<AstNode> stmts;
            std::size_t start{0}, end{0};
        };

        struct Chunk { Block body; std::size_t start{0}, end{0}; };

        struct Assign {
            std::vector<AstNode> targets;
            std::vector<AstNode> values;
            std::size_t start{0}, end{0};
        };

        struct CallStat { AstNode call{}; std::size_t start{0}, end{0}; };
        struct Do { AstNode body{}; std::size_t start{0}, end{0}; };

        struct While {
            AstNode cond{};
            AstNode body{};
            std::size_t start{0}, end{0};
        };

        struct Repeat {
            AstNode body{};
            AstNode cond{};
            std::size_t start{0}, end{0};
        };

        struct If {
            std::vector<std::pair<AstNode, AstNode>> branches;
            std::optional<AstNode> else_body;
            std::size_t start{0}, end{0};
        };

        struct NumericFor {
            AstText var;
            AstNode init{};
            AstNode limit{};
            std::optional<AstNode> step;
            AstNode body{};
            std::size_t start{0}, end{0};
        };

        struct GenericFor {
            std::vector<AstText> names;
            std::vector<AstNode> exprs;
            AstNode body{};
            std::size_t start{0}, end{0};
        };

        struct LocalDecl {
            std::vector<AstText> names;
            std::vector<Attrib> attribs;
            std::optional<std::vector<AstNode>> values;
            std::vector<AstText> invalid_attr_names;
            std::size_t start{0}, end{0};
        };

        struct LocalFunction {
            AstText name;
            FuncBody body;
            std::size_t start{0}, end{0};
        };

        struct FuncName {
            std::vector<AstText> fields;
            std::optional<AstText> method;
            std::size_t start{0}, end{0};
        };

        struct FuncStat {
            FuncName name;
            FuncBody body;
            std::size_t start{0}, end{0};
        };

        struct Goto { AstText label; std::size_t start{0}, end{0}; };
        struct Label { AstText name; std::size_t start{0}, end{0}; };
        struct Break { std::size_t start{0}, end{0}; };

        struct Return {
            std::optional<std::vector<AstNode>> values;
            std::size_t start{0}, end{0};
        };

        struct AstMemoryUsage {
            std::size_t source_bytes{0};
            std::size_t decoded_bytes{0};
            std::size_t synthetic_bytes{0};
            std::size_t payload_bytes{0};
            std::size_t list_bytes{0}; // retained capacity, kept for the existing report
            std::size_t list_size_bytes{0};
            std::size_t list_capacity_bytes{0};
            std::size_t list_waste_bytes{0};
            std::size_t list_count{0};
            std::size_t list_blocks{0};
            std::size_t overhead_bytes{0};
            std::size_t nodes{0};
        };

        namespace detail
        {
            // Stable-address slab store. Unlike std::deque (which allocates a
            // block per element for types larger than 8 bytes on MSVC), each
            // slab reserves a fixed batch and never reallocates while filling;
            // outer vector growth only moves the inner vector headers, keeping
            // element addresses stable. Empty stores allocate nothing.
            template<class T>
            class ChunkedStore {
            public:
                static constexpr std::size_t block_capacity =
                    sizeof(T) >= 512 ? 1
                                     : (512 / sizeof(T) >= 4 ? 512 / sizeof(T) : 4);

                // Ensures the next emplace_back uses a pre-reserved block. Returns
                // true when a new block object was appended to m_blocks.
                bool prepare_block_for_next()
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

                void pop_last_value() noexcept
                {
                    assert(!m_blocks.empty() && !m_blocks.back().empty());
                    m_blocks.back().pop_back();
                    --m_size;
                }

                void release_last_block() noexcept
                {
                    assert(!m_blocks.empty() && m_blocks.back().empty());
                    m_blocks.pop_back();
                }

                template<class... Args>
                T& emplace_back(Args&&... args)
                {
                    if (m_blocks.empty() || m_blocks.back().size() == block_capacity) {
                        m_blocks.emplace_back();
                        m_blocks.back().reserve(block_capacity);
                    }
                    m_blocks.back().emplace_back(std::forward<Args>(args)...);
                    ++m_size;
                    return m_blocks.back().back();
                }

                [[nodiscard]] T& operator[](std::size_t i) noexcept
                {
                    return m_blocks[i / block_capacity][i % block_capacity];
                }
                [[nodiscard]] const T& operator[](std::size_t i) const noexcept
                {
                    return m_blocks[i / block_capacity][i % block_capacity];
                }
                [[nodiscard]] std::size_t size() const noexcept { return m_size; }
                [[nodiscard]] std::size_t payload_bytes() const noexcept
                {
                    std::size_t bytes = 0;
                    for (const auto& block : m_blocks)
                        bytes += block.capacity() * sizeof(T);
                    return bytes;
                }
                [[nodiscard]] std::size_t overhead_bytes() const noexcept
                {
                    return m_blocks.capacity() * sizeof(std::vector<T>);
                }
                template<class F>
                void for_each(F&& fn) const
                {
                    for (const auto& block : m_blocks)
                        for (const auto& value : block) fn(value);
                }

            private:
                std::vector<std::vector<T>> m_blocks;
                std::size_t m_size{0};
            };

            struct AstArena {
                using Stores = std::tuple<
                    ChunkedStore<Nil>, ChunkedStore<Skip>,
                    ChunkedStore<True>, ChunkedStore<False>, ChunkedStore<IntLit>,
                    ChunkedStore<FltLit>, ChunkedStore<StrLit>, ChunkedStore<Vararg>,
                    ChunkedStore<Name>, ChunkedStore<BinOp>, ChunkedStore<UnOp>,
                    ChunkedStore<Paren>, ChunkedStore<Index>, ChunkedStore<Field>,
                    ChunkedStore<Call>, ChunkedStore<MethodCall>,
                    ChunkedStore<TableCtor>, ChunkedStore<FieldEntry>,
                    ChunkedStore<FuncBody>, ChunkedStore<FuncDef>,
                    ChunkedStore<Block>, ChunkedStore<Chunk>, ChunkedStore<Assign>,
                    ChunkedStore<CallStat>, ChunkedStore<Do>, ChunkedStore<While>,
                    ChunkedStore<Repeat>, ChunkedStore<If>, ChunkedStore<NumericFor>,
                    ChunkedStore<GenericFor>, ChunkedStore<LocalDecl>,
                    ChunkedStore<LocalFunction>, ChunkedStore<FuncStat>,
                    ChunkedStore<FuncName>, ChunkedStore<Goto>, ChunkedStore<Label>,
                    ChunkedStore<Break>, ChunkedStore<Return>
                >;

                Stores stores;
                std::size_t size{0};

                template<class T, class... Args>
                AstNode add(Args&&... args)
                {
                    auto& store = std::get<ChunkedStore<T>>(stores);
                    T& value = store.emplace_back(std::forward<Args>(args)...);
                    ++size;
                    return AstNode{AstNodeVariant{&value}};
                }
            };

            struct AstListUsage {
                std::size_t size{0};
                std::size_t capacity{0};
                std::size_t count{0};
                std::size_t blocks{0};
            };

            inline AstListUsage operator+(AstListUsage a, const AstListUsage& b) noexcept
            {
                a.size += b.size;
                a.capacity += b.capacity;
                a.count += b.count;
                a.blocks += b.blocks;
                return a;
            }

            template<class T>
            AstListUsage vector_usage(const std::vector<T>& values) noexcept
            {
                return {values.size() * sizeof(T),
                        values.capacity() * sizeof(T),
                        1,
                        values.capacity() != 0 ? std::size_t{1} : std::size_t{0}};
            }

            template<class T>
            AstListUsage ast_list_bytes(const T&) noexcept { return {}; }
            inline AstListUsage ast_list_bytes(const Call& x) noexcept
            {
                return vector_usage(x.args);
            }
            inline AstListUsage ast_list_bytes(const MethodCall& x) noexcept
            {
                return vector_usage(x.args);
            }
            inline AstListUsage ast_list_bytes(const TableCtor& x) noexcept
            {
                return vector_usage(x.fields);
            }
            inline AstListUsage ast_list_bytes(const FuncBody& x) noexcept
            {
                return vector_usage(x.params);
            }
            inline AstListUsage ast_list_bytes(const FuncDef& x) noexcept
            {
                return ast_list_bytes(x.body);
            }
            inline AstListUsage ast_list_bytes(const Block& x) noexcept
            {
                return vector_usage(x.stmts);
            }
            inline AstListUsage ast_list_bytes(const Chunk& x) noexcept
            {
                return vector_usage(x.body.stmts);
            }
            inline AstListUsage ast_list_bytes(const Assign& x) noexcept
            {
                return vector_usage(x.targets) + vector_usage(x.values);
            }
            inline AstListUsage ast_list_bytes(const If& x) noexcept
            {
                return vector_usage(x.branches);
            }
            inline AstListUsage ast_list_bytes(const GenericFor& x) noexcept
            {
                return vector_usage(x.names) + vector_usage(x.exprs);
            }
            inline AstListUsage ast_list_bytes(const LocalDecl& x) noexcept
            {
                return vector_usage(x.names) + vector_usage(x.attribs) +
                       (x.values ? vector_usage(*x.values) : AstListUsage{}) +
                       vector_usage(x.invalid_attr_names);
            }
            inline AstListUsage ast_list_bytes(const LocalFunction& x) noexcept
            {
                return ast_list_bytes(x.body);
            }
            inline AstListUsage ast_list_bytes(const FuncStat& x) noexcept
            {
                return vector_usage(x.name.fields) + ast_list_bytes(x.body);
            }
            inline AstListUsage ast_list_bytes(const FuncName& x) noexcept
            {
                return vector_usage(x.fields);
            }
            inline AstListUsage ast_list_bytes(const Return& x) noexcept
            {
                return x.values ? vector_usage(*x.values) : AstListUsage{};
            }

            template<class T>
            void measure_ast_store(const ChunkedStore<T>& store, AstMemoryUsage& usage)
            {
                usage.payload_bytes += store.payload_bytes();
                usage.overhead_bytes += store.overhead_bytes();
                store.for_each([&](const T& value) {
                    const auto lists = ast_list_bytes(value);
                    usage.list_bytes += lists.capacity;
                    usage.list_size_bytes += lists.size;
                    usage.list_capacity_bytes += lists.capacity;
                    usage.list_waste_bytes += lists.capacity - lists.size;
                    usage.list_count += lists.count;
                    usage.list_blocks += lists.blocks;
                });
            }
        } // namespace detail

        class AstDocument
        {
        public:
            AstDocument();
            explicit AstDocument(std::shared_ptr<TextStore> text);

            AstDocument(const AstDocument&) = delete;
            AstDocument& operator=(const AstDocument&) = delete;
            AstDocument(AstDocument&&) noexcept;
            AstDocument& operator=(AstDocument&&) noexcept;
            ~AstDocument();

            template<class T, class... Args>
            AstNode make(Args&&... args)
            {
                return m_arena->add<T>(std::forward<Args>(args)...);
            }

            // Materialize a synthetic identifier into a document-owned
            // auxiliary store (freed with the document, never mutating the
            // TokenStream's shared TextStore during parsing).
            [[nodiscard]] AstText add_text(std::string_view text)
            {
                if (!m_synthetic) m_synthetic = std::make_unique<TextStore>();
                return AstText{m_synthetic.get(), m_synthetic->add_decoded(text)};
            }

            void set_root(AstNode root) noexcept { m_root = root; }
            [[nodiscard]] AstNode root() const noexcept { return m_root; }
            [[nodiscard]] std::size_t node_count() const noexcept
            {
                return m_arena ? m_arena->size : 0;
            }
            [[nodiscard]] std::size_t index() const noexcept
            {
                return m_root.index();
            }
            [[nodiscard]] const TextStore& text_store() const noexcept { return *m_text; }
            [[nodiscard]] TextStore& text_store() noexcept { return *m_text; }
            [[nodiscard]] std::shared_ptr<TextStore> shared_text_store() const noexcept
            {
                return m_text;
            }

            // On-demand capacity accounting for benchmarks; no hot-path state.
            [[nodiscard]] AstMemoryUsage memory_usage() const noexcept
            {
                AstMemoryUsage usage;
                if (m_text) {
                    usage.source_bytes = m_text->source.capacity();
                    usage.decoded_bytes = m_text->decoded.capacity();
                }
                if (m_synthetic) {
                    usage.synthetic_bytes = sizeof(TextStore) +
                        m_synthetic->source.capacity() + m_synthetic->decoded.capacity();
                }
                if (m_arena) {
                    usage.nodes = m_arena->size;
                    usage.overhead_bytes = sizeof(detail::AstArena);
                    std::apply([&](const auto&... store) {
                        (detail::measure_ast_store(store, usage), ...);
                    }, m_arena->stores);
                }
                return usage;
            }

        private:
            friend struct detail::AstUndoBackend;
            std::shared_ptr<TextStore> m_text;
            std::unique_ptr<AstArena> m_arena;
            std::unique_ptr<TextStore> m_synthetic;
            AstNode m_root;
        };

        template<typename T>
        bool holds(const AstNode& n) noexcept
        {
            if (!n) return false;
            return std::holds_alternative<T*>(n.v);
        }

        template<typename T>
        T& get(AstNode& n)
        {
            return *std::get<T*>(n.v);
        }
        template<typename T>
        const T& get(const AstNode& n)
        {
            return *std::get<T*>(n.v);
        }

        template<typename Visitor>
        decltype(auto) visit_ast(Visitor&& visitor, const AstNode& n)
        {
            return std::visit([&](auto* p) -> decltype(auto) {
                using T = std::remove_pointer_t<std::remove_cvref_t<decltype(p)>>;
                return std::forward<Visitor>(visitor)(
                    *static_cast<const T*>(p));
            }, n.v);
        }

        template<typename Visitor>
        decltype(auto) visit_ast(Visitor&& visitor, AstNode& n)
        {
            return std::visit([&](auto* p) -> decltype(auto) {
                return std::forward<Visitor>(visitor)(*p);
            }, n.v);
        }

        inline std::size_t AstNode::start() const noexcept
        {
            if (!*this) return 0;
            return visit_ast([](const auto& x) -> std::size_t { return x.start; }, *this);
        }

        inline std::size_t AstNode::end() const noexcept
        {
            if (!*this) return 0;
            return visit_ast([](const auto& x) -> std::size_t { return x.end; }, *this);
        }

        // -------------------------------------------------------------------
        // AstDocument inline definitions (need complete AstArena).
        // -------------------------------------------------------------------
        inline AstDocument::AstDocument()
            : AstDocument(std::make_shared<TextStore>())
        {
        }

        inline AstDocument::AstDocument(std::shared_ptr<TextStore> text)
            : m_text{std::move(text)}
            , m_arena{std::make_unique<AstArena>()}
        {
            if (!m_text) m_text = std::make_shared<TextStore>();
        }

        inline AstDocument::AstDocument(AstDocument&&) noexcept = default;
        inline AstDocument& AstDocument::operator=(AstDocument&&) noexcept = default;
        inline AstDocument::~AstDocument() = default;

        namespace detail
        {
            // Tracked AstDocument construction for direct semantic reduction.
            // Block and object entries are separate so a block is released only
            // after every object appended after its allocation was destroyed.
            struct AstUndoBackend
            {
                using UndoOp = peg::UndoOp;
                using UndoOpKind = peg::UndoOpKind;
                using TextUndo = peg::TextUndo;

                explicit AstUndoBackend(AstDocument& doc) noexcept : m_doc{&doc} {}

                template<class T, class Txn, class... Args>
                AstNode make_tracked(Txn& txn, Args&&... args)
                {
                    using StoreTuple = AstArena::Stores;
                    static_assert(std::tuple_size_v<StoreTuple> < 256,
                                  "peglib: AstUndoBackend type id fits uint8_t");
                    constexpr std::uint8_t type_id = type_index<T>();
                    auto& store = std::get<ChunkedStore<T>>(m_doc->m_arena->stores);
                    if (store.prepare_block_for_next()) {
                        try {
                            txn.append_op(UndoOp{UndoOpKind::release_block, type_id, 0, 0});
                        } catch (...) {
                            store.drop_last_empty_block();
                            throw;
                        }
                    }
                    T& ref = store.emplace_back(std::forward<Args>(args)...);
                    ++m_doc->m_arena->size;
                    try {
                        txn.append_op(UndoOp{UndoOpKind::destroy_value, type_id, 0, 0});
                    } catch (...) {
                        store.pop_last_value();
                        --m_doc->m_arena->size;
                        throw;
                    }
                    return AstNode{AstNodeVariant{&ref}};
                }

                template<class Txn>
                AstText add_text_tracked(Txn& txn, std::string_view text)
                {
                    const bool had_store = static_cast<bool>(m_doc->m_synthetic);
                    const std::size_t old_size =
                        had_store ? m_doc->m_synthetic->decoded.size() : 0;
                    AstText out = m_doc->add_text(text);
                    try {
                        txn.append_text_record(0, TextUndo{old_size, !had_store});
                    } catch (...) {
                        if (m_doc->m_synthetic) {
                            m_doc->m_synthetic->decoded.resize(old_size);
                            if (!had_store)
                                m_doc->m_synthetic.reset();
                        }
                        throw;
                    }
                    return out;
                }

                void destroy_value(std::uint8_t type_id) noexcept
                {
                    auto& stores = m_doc->m_arena->stores;
                    auto pop_one = [&]<std::size_t... I>(std::index_sequence<I...>) {
                        ((I == type_id
                              ? static_cast<void>(std::get<I>(stores).pop_last_value())
                              : static_cast<void>(0)), ...);
                    };
                    pop_one(std::make_index_sequence<
                            std::tuple_size_v<AstArena::Stores>>{});
                    assert(m_doc->m_arena->size > 0);
                    --m_doc->m_arena->size;
                }

                void release_block(std::uint8_t type_id) noexcept
                {
                    auto& stores = m_doc->m_arena->stores;
                    auto release_one = [&]<std::size_t... I>(std::index_sequence<I...>) {
                        ((I == type_id
                              ? static_cast<void>(std::get<I>(stores).release_last_block())
                              : static_cast<void>(0)), ...);
                    };
                    release_one(std::make_index_sequence<
                                std::tuple_size_v<AstArena::Stores>>{});
                }

                void restore_text(std::uint8_t target, const TextUndo& undo) noexcept
                {
                    if (target == 0) {
                        if (m_doc->m_synthetic) {
                            m_doc->m_synthetic->decoded.resize(undo.old_size);
                            if (undo.reset_store)
                                m_doc->m_synthetic.reset();
                        }
                    } else if (m_doc->m_text) {
                        m_doc->m_text->decoded.resize(undo.old_size);
                    }
                }

            private:
                AstDocument* m_doc;

                template<class T, std::size_t... I>
                static constexpr std::uint8_t type_index_impl(std::index_sequence<I...>)
                {
                    constexpr std::size_t matches =
                        (std::size_t{0} + ... + (std::is_same_v<
                             std::tuple_element_t<I, AstArena::Stores>, ChunkedStore<T>> ? std::size_t{1} : std::size_t{0}));
                    static_assert(matches == 1, "T must be one AstArena store type");
                    return static_cast<std::uint8_t>(
                        (std::size_t{0} + ... + (std::is_same_v<
                             std::tuple_element_t<I, AstArena::Stores>, ChunkedStore<T>> ? I : std::size_t{0})));
                }

                template<class T>
                static constexpr std::uint8_t type_index()
                {
                    return type_index_impl<T>(
                        std::make_index_sequence<
                            std::tuple_size_v<AstArena::Stores>>{});
                }
            };
        } // namespace detail

    } // namespace lua
} // namespace ys
