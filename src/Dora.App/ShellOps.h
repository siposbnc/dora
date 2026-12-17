#pragma once

#include "dora/core/undo.h"

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

// File actions done the Windows way (same dialogs, undo, Recycle Bin and conflict handling as
// Explorer). Anything that can take long runs on its own STA thread so the window never waits.
namespace dora::app::shell
{
    // Runs a canonical shell verb ("properties", "link"...) on items in `folder`. UI thread.
    bool InvokeVerb(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names, char const* verb);

    // Puts the items on the clipboard as files (paste works in Explorer and other apps too).
    // Returns a check that is true while these items are still what the clipboard holds (empty
    // function when nothing was put there): cut items stay dimmed until then.
    std::function<bool()> CopyToClipboard(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names, bool cut);

    // Starts a Windows drag of the items (drop them in Explorer, on the desktop, into mail...).
    // Runs the drag loop and returns when the drop is done. UI thread, mouse button down.
    // Returns the HRESULT of the drag loop (DRAGDROP_S_DROP / DRAGDROP_S_CANCEL...) and the effect.
    long DragItems(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names, unsigned long* effect = nullptr);

    // Copies or moves full paths into destination (used for drops). Background thread.
    void TransferPaths(HWND owner, std::vector<std::wstring> const& sources, std::wstring const& destination, bool move);

    // True when the clipboard holds files.
    bool CanPaste();

    // The full paths of the files on the clipboard, and whether they were cut (to be moved).
    // False when it holds no files. UI thread.
    bool ClipboardPaths(std::vector<std::wstring>& paths, bool& move);
    void ClearClipboard(); // a cut is used up once pasted

    // Hands items to Windows' own copy engine, each to its exact target path (Dora's copy queue:
    // "Retry with Windows", which can ask for administrator rights). Background thread.
    void TransferItems(HWND owner, std::vector<std::pair<std::wstring, std::wstring>> items, bool move);

    // Adds an action done outside these functions (Dora's copy queue) to undo. Any thread.
    void RecordUndo(::dora::core::UndoAction action);

    // Pastes clipboard files into `folder` (copy, or move after a cut). Background thread.
    void PasteInto(HWND owner, std::wstring const& folder);

    // To the Recycle Bin, or permanently (Windows asks first). Background thread.
    void Delete(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names, bool permanent);

    // Renames one item (Explorer's rules: conflicts, undo). Background thread.
    void Rename(HWND owner, std::wstring const& folder, std::wstring const& old_name, std::wstring const& new_name);

    // Renames several items in `folder` (design system: BatchRename), following
    // dora::core::rename_steps, as one undo action. Background thread; `done` is called there with
    // the items that could not be renamed (their old names and the Win32 errors), none when all went well.
    struct RenameFailure
    {
        std::wstring name;
        unsigned long error = 0;
    };
    void RenameMany(std::wstring const& folder, std::vector<std::pair<std::wstring, std::wstring>> steps,
                    std::function<void(std::vector<RenameFailure>)> done);

    // Starts a program elevated (UAC prompt).
    void RunAsAdmin(HWND owner, std::wstring const& file);

    void OpenWith(HWND owner, std::wstring const& file);

    // Items identified by shell ID lists (Recycle Bin items, drives, network computers).
    using IdList = std::vector<std::uint8_t>;

    // Runs a verb on them ("undelete" = restore, "properties", "open"). Background STA thread;
    // `done` is called there when it has finished.
    void InvokeVerbOnIds(HWND owner, std::vector<IdList> ids, char const* verb, std::function<void()> done = {});

    // Deletes them for good (Windows asks first). Background thread; `done` afterwards.
    void DeleteIds(HWND owner, std::vector<IdList> ids, std::function<void()> done = {});

    // Full paths to the Recycle Bin (a drop on Recycle Bin). Background thread; `done` afterwards.
    void RecyclePaths(HWND owner, std::vector<std::wstring> paths, std::function<void()> done = {});

    // Empties the Recycle Bin (Windows asks first). Background thread; `done` afterwards.
    void EmptyRecycleBin(HWND owner, std::function<void()> done = {});

    // Windows Terminal's profiles (PowerShell, Command Prompt, Ubuntu...), in its own order,
    // hidden ones left out. Empty when Windows Terminal is not installed or its settings can't be
    // read. Read from its settings file (again only when the file has changed). UI thread.
    struct TerminalProfile
    {
        std::wstring name;
        std::wstring guid; // "{...}"
    };
    std::vector<TerminalProfile> TerminalProfiles();

    // Opens Windows Terminal in `folder`, with `profile` ("{guid}") or its default profile; without
    // Windows Terminal, PowerShell.
    void OpenTerminal(std::wstring const& folder, std::wstring const& profile = {});

    // Creates "New folder" / "New folder (2)"... or an empty file. Returns the name used, or
    // empty on failure. Blocking file I/O: call from a background thread.
    std::wstring CreateNewFolder(std::wstring const& folder);
    std::wstring CreateNewTextFile(std::wstring const& folder);

    // Undo / redo of Dora's own file actions (rename, move, copy, new item, delete to the
    // Recycle Bin), newest first, shared by every window of this process. Each runs on its own
    // thread; Windows shows its usual dialogs (conflicts, progress).
    void Undo(HWND owner);
    void Redo(HWND owner);
    // "Undo rename", "Redo move (3 items)"; empty when there is nothing (or one is running).
    std::wstring NextUndo();
    std::wstring NextRedo();
}
