// Global-order undo journal for speculative direct output transactions.
// The Backend owns concrete stores and implements destroy_value, release_block
// and restore_text for a Mark; this class owns only the ordered log.
#pragma once

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <stdexcept>
#include <utility>
#include <vector>

namespace peg
{

enum class UndoOpKind : std::uint8_t
{
    destroy_value,
    release_block,
    restore_text
};

struct UndoOp
{
    UndoOpKind kind = UndoOpKind::destroy_value;
    std::uint8_t type_id = 0;
    std::uint16_t reserved = 0;
    std::uint32_t auxiliary = 0; // restore_text: index into UndoJournal::text
};
static_assert(sizeof(UndoOp) == 8);

struct TextUndo
{
    std::size_t old_size = 0;
    bool reset_store = false;
};

struct UndoJournal
{
    std::vector<UndoOp> ops;
    std::vector<TextUndo> text;
};

struct SemanticMark
{
    std::size_t ops_size = 0;
    std::size_t text_size = 0;
};

// Backend requirements:
//   void destroy_value(std::uint8_t type_id) noexcept;
//   void release_block(std::uint8_t type_id) noexcept;
//   void restore_text(std::uint8_t target, const TextUndo&) noexcept;
// All three must never allocate or throw.
template<class Backend>
class SemanticTransaction
{
public:
    using Mark = SemanticMark;

    explicit SemanticTransaction(Backend backend) noexcept
        : m_backend{std::move(backend)}
    {}

    SemanticTransaction(const SemanticTransaction&) = delete;
    SemanticTransaction& operator=(const SemanticTransaction&) = delete;

    SemanticTransaction(SemanticTransaction&& other) noexcept
        : m_backend{std::move(other.m_backend)}, m_journal{std::move(other.m_journal)}
    {}

    SemanticTransaction& operator=(SemanticTransaction&&) = delete;

    Mark mark() const noexcept { return {m_journal.ops.size(), m_journal.text.size()}; }

    void append_op(UndoOp op) { m_journal.ops.push_back(op); }

    void append_text_record(std::uint8_t target, TextUndo value)
    {
        if (m_journal.text.size() >=
            static_cast<std::size_t>((std::numeric_limits<std::uint32_t>::max)())) {
            throw std::length_error{"peglib: undo text log exceeds uint32 index capacity"};
        }
        const auto index = static_cast<std::uint32_t>(m_journal.text.size());
        m_journal.text.push_back(value);
        try {
            m_journal.ops.push_back(UndoOp{UndoOpKind::restore_text, target, 0, index});
        } catch (...) {
            m_journal.text.pop_back();
            throw;
        }
    }

    Backend& backend() noexcept { return m_backend; }

    void rewind(Mark mark) noexcept
    {
        assert(mark.ops_size <= m_journal.ops.size() && mark.text_size <= m_journal.text.size());
        while (m_journal.ops.size() > mark.ops_size) {
            const UndoOp op = m_journal.ops.back();
            m_journal.ops.pop_back();
            switch (op.kind) {
            case UndoOpKind::destroy_value:
                m_backend.destroy_value(op.type_id);
                break;
            case UndoOpKind::release_block:
                m_backend.release_block(op.type_id);
                break;
            case UndoOpKind::restore_text: {
                assert(op.auxiliary < m_journal.text.size() &&
                       m_journal.text.size() > mark.text_size);
                const TextUndo undo = m_journal.text.back();
                m_journal.text.pop_back();
                m_backend.restore_text(op.type_id, undo);
                break;
            }
            }
        }
        assert(m_journal.text.size() == mark.text_size);
    }

private:
    Backend m_backend;
    UndoJournal m_journal;
};

} // namespace peg
