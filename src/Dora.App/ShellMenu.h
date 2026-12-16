#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace dora::app
{
    // What the person picked in the shell menu that Dora handles itself instead of Windows.
    struct ShellMenuResult
    {
        enum class Action
        {
            None,       // dismissed, or Windows handled the command (copy, delete, open with...)
            OpenFolder, // "Open" / "Explore" on a folder: navigate in Dora, not in Explorer
            NewTab,     // "Open in new tab/window" on a folder: a new Dora tab
        };
        Action action = Action::None;
        std::wstring path;
    };

    // Shows the native Windows context menu (the full classic menu, including third-party
    // entries) at `screen_point`. `names` are items inside `folder`; empty = the folder's
    // background menu (New, Paste...). Runs a modal menu loop on the calling (UI) thread.
    // extended = Shift was held (shows extra verbs, like Explorer).
    ShellMenuResult ShowShellMenu(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names,
                                  POINT screen_point, bool extended, bool single_folder);

    // Classic (Win32) menus follow Dora's theme: dark or light.
    void SetMenuTheme(bool dark);

    // Same, for items given by absolute shell ID lists (Recycle Bin items, drives, computers).
    // `targets` are where "Open" on each goes in Dora (empty = let Windows open it).
    ShellMenuResult ShowShellMenuForIds(HWND owner, std::vector<std::vector<std::uint8_t>> const& ids,
                                        std::vector<std::wstring> const& targets, POINT screen_point, bool extended);
}
