#include "dora/core/undo.h"

namespace dora::core
{
    std::wstring describe(UndoAction const& action, bool redo)
    {
        std::wstring text = redo ? L"Redo " : L"Undo ";
        switch (action.kind)
        {
        case UndoKind::Rename: text += L"rename"; break;
        case UndoKind::Move: text += L"move"; break;
        case UndoKind::Copy: text += L"copy"; break;
        case UndoKind::Create:
            text += action.steps.size() == 1 ? (action.steps.front().folder ? L"new folder" : L"new file") : L"new items";
            break;
        case UndoKind::Recycle: text += L"delete"; break;
        }
        if (action.steps.size() > 1) text += L" (" + std::to_wstring(action.steps.size()) + L" items)";
        return text;
    }

    void UndoHistory::push(std::deque<UndoAction>& stack, UndoAction action)
    {
        if (action.steps.empty() || m_limit == 0) return;
        stack.push_back(std::move(action));
        while (stack.size() > m_limit) stack.pop_front();
    }

    void UndoHistory::record(UndoAction action)
    {
        if (action.steps.empty()) return;
        m_redo.clear();
        push(m_undo, std::move(action));
    }

    std::optional<UndoAction> UndoHistory::take_undo()
    {
        if (m_undo.empty()) return std::nullopt;
        auto action = std::move(m_undo.back());
        m_undo.pop_back();
        return action;
    }

    std::optional<UndoAction> UndoHistory::take_redo()
    {
        if (m_redo.empty()) return std::nullopt;
        auto action = std::move(m_redo.back());
        m_redo.pop_back();
        return action;
    }

    void UndoHistory::undone(UndoAction action) { push(m_redo, std::move(action)); }

    void UndoHistory::redone(UndoAction action) { push(m_undo, std::move(action)); }
}
