#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>
#include <string>
#include <vector>

namespace dora::core
{
    // What a file action did, in enough detail to reverse it (undo) and to do it again (redo).
    enum class UndoKind : std::uint8_t
    {
        Rename,  // from -> to (same folder)
        Move,    // from -> to
        Copy,    // from was copied to `to`
        Create,  // a new folder or file at `to`
        Recycle, // `from` went to the Recycle Bin; `bin` identifies it there
    };

    struct UndoStep
    {
        std::wstring from;              // full path before the action (empty for Create)
        std::wstring to;                // full path after it (Recycle: its "$R..." file in $Recycle.Bin)
        std::vector<std::uint8_t> bin;  // Recycle: the item's shell ID list in the Recycle Bin
        bool folder = false;            // Create: a folder (else an empty file)
    };

    struct UndoAction
    {
        UndoKind kind = UndoKind::Rename;
        std::vector<UndoStep> steps;
    };

    // "Undo rename", "Redo move (3 items)": for menus and tooltips.
    std::wstring describe(UndoAction const& action, bool redo);

    // Undo and redo stacks, Explorer style: a new action clears what could be redone; undoing
    // moves an action to the redo stack and redoing moves it back. Actions are taken off a stack
    // while they run (take_*) and put back by the caller when they succeed (undone / redone), so
    // a failed undo just drops the action. Not thread-safe: the caller locks.
    class UndoHistory
    {
    public:
        explicit UndoHistory(std::size_t limit = 100) : m_limit(limit) {}

        void record(UndoAction action);        // a new action the person did
        std::optional<UndoAction> take_undo(); // newest undoable action, removed
        std::optional<UndoAction> take_redo();
        void undone(UndoAction action);        // it was reversed: can be redone now
        void redone(UndoAction action);        // it was done again: can be undone (redo stack kept)

        UndoAction const* next_undo() const { return m_undo.empty() ? nullptr : &m_undo.back(); }
        UndoAction const* next_redo() const { return m_redo.empty() ? nullptr : &m_redo.back(); }
        std::size_t undo_count() const { return m_undo.size(); }
        std::size_t redo_count() const { return m_redo.size(); }

    private:
        void push(std::deque<UndoAction>& stack, UndoAction action);
        std::size_t m_limit;
        std::deque<UndoAction> m_undo;
        std::deque<UndoAction> m_redo;
    };
}
