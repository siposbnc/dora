#include "pch.h"
#include "ShellMenu.h"

#include <commctrl.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <memory>

using winrt::com_ptr;

namespace dora::app
{
    namespace
    {
        constexpr UINT first_command = 1;
        constexpr UINT last_command = 0x7FFF;
        constexpr UINT_PTR subclass_id = 0xD0A;

        struct PidlDeleter
        {
            void operator()(ITEMIDLIST* p) const noexcept { ::CoTaskMemFree(p); }
        };
        using unique_pidl = std::unique_ptr<ITEMIDLIST, PidlDeleter>;

        // Owner-drawn entries ("Send to", "Open with" icons, some third-party menus) need the
        // menu messages forwarded to the handler while the menu is open.
        LRESULT CALLBACK forward_menu_messages(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR data)
        {
            switch (msg)
            {
            case WM_INITMENUPOPUP:
            case WM_DRAWITEM:
            case WM_MEASUREITEM:
            case WM_MENUCHAR:
            {
                auto* menu = reinterpret_cast<IContextMenu*>(data);
                if (com_ptr<IContextMenu3> cm3; SUCCEEDED(menu->QueryInterface(IID_PPV_ARGS(cm3.put()))))
                {
                    LRESULT result = 0;
                    if (SUCCEEDED(cm3->HandleMenuMsg2(msg, wp, lp, &result))) return msg == WM_INITMENUPOPUP ? 0 : (result ? result : TRUE);
                }
                else if (com_ptr<IContextMenu2> cm2; SUCCEEDED(menu->QueryInterface(IID_PPV_ARGS(cm2.put()))))
                {
                    if (msg != WM_MENUCHAR && SUCCEEDED(cm2->HandleMenuMsg(msg, wp, lp))) return msg == WM_INITMENUPOPUP ? 0 : TRUE;
                }
                break;
            }
            default: break;
            }
            return ::DefSubclassProc(hwnd, msg, wp, lp);
        }

        std::wstring verb_of(IContextMenu* menu, UINT offset)
        {
            wchar_t verb[128]{};
            if (FAILED(menu->GetCommandString(offset, GCS_VERBW, nullptr, reinterpret_cast<LPSTR>(verb), static_cast<UINT>(std::size(verb)))))
                return {};
            std::wstring v{ verb };
            std::transform(v.begin(), v.end(), v.begin(), [](wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
            return v;
        }

        // Classic Win32 menus only follow dark mode through uxtheme's (undocumented, but stable
        // since Windows 10 1903 and used by Explorer itself) SetPreferredAppMode. Looked up by
        // ordinal and skipped if missing, so the worst case is a light menu.
        void use_dark_menus_once()
        {
            static const bool done = [] {
                enum class PreferredAppMode { Default, AllowDark, ForceDark, ForceLight, Max };
                using SetPreferredAppMode = PreferredAppMode(WINAPI*)(PreferredAppMode);
                using FlushMenuThemes = void(WINAPI*)();
                if (HMODULE uxtheme = ::LoadLibraryExW(L"uxtheme.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32))
                {
                    auto set_mode = reinterpret_cast<SetPreferredAppMode>(::GetProcAddress(uxtheme, MAKEINTRESOURCEA(135)));
                    auto flush = reinterpret_cast<FlushMenuThemes>(::GetProcAddress(uxtheme, MAKEINTRESOURCEA(136)));
                    if (set_mode) set_mode(PreferredAppMode::ForceDark); // Dora's UI is dark
                    if (flush) flush();
                }
                return true;
            }();
            (void)done;
        }

        std::wstring join(std::wstring const& dir, std::wstring const& name)
        {
            return (!dir.empty() && dir.back() == L'\\') ? dir + name : dir + L"\\" + name;
        }
    }

    ShellMenuResult ShowShellMenu(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names,
                                  POINT screen_point, bool extended, bool single_folder)
    {
        ShellMenuResult result;

        // The folder as a shell folder (works for drives, UNC shares, special folders).
        ITEMIDLIST* raw = nullptr;
        if (FAILED(::SHParseDisplayName(folder.c_str(), nullptr, &raw, 0, nullptr))) return result;
        unique_pidl folder_pidl{ raw };
        com_ptr<IShellFolder> shell_folder;
        if (FAILED(::SHBindToObject(nullptr, folder_pidl.get(), nullptr, IID_PPV_ARGS(shell_folder.put())))) return result;

        com_ptr<IContextMenu> menu;
        std::vector<unique_pidl> children;
        if (names.empty())
        {
            if (FAILED(shell_folder->CreateViewObject(owner, IID_PPV_ARGS(menu.put())))) return result;
        }
        else
        {
            for (auto const& name : names)
            {
                ITEMIDLIST* child = nullptr;
                if (SUCCEEDED(shell_folder->ParseDisplayName(owner, nullptr, const_cast<LPWSTR>(name.c_str()), nullptr, &child, nullptr)))
                    children.emplace_back(child);
            }
            if (children.empty()) return result;
            std::vector<PCUITEMID_CHILD> ids;
            for (auto const& c : children) ids.push_back(c.get());
            if (FAILED(shell_folder->GetUIObjectOf(owner, static_cast<UINT>(ids.size()), ids.data(), IID_IContextMenu, nullptr,
                                                   menu.put_void())))
                return result;
        }

        use_dark_menus_once();
        HMENU popup = ::CreatePopupMenu();
        if (!popup) return result;
        UINT flags = CMF_NORMAL;
        if (extended) flags |= CMF_EXTENDEDVERBS;
        if (FAILED(menu->QueryContextMenu(popup, 0, first_command, last_command, flags)))
        {
            ::DestroyMenu(popup);
            return result;
        }

        ::SetWindowSubclass(owner, forward_menu_messages, subclass_id, reinterpret_cast<DWORD_PTR>(menu.get()));
        const UINT command = static_cast<UINT>(::TrackPopupMenuEx(popup, TPM_RETURNCMD | TPM_RIGHTBUTTON, screen_point.x,
                                                                   screen_point.y, owner, nullptr));
        ::RemoveWindowSubclass(owner, forward_menu_messages, subclass_id);
        ::DestroyMenu(popup);
        if (command < first_command) return result;

        const UINT offset = command - first_command;
        const std::wstring verb = verb_of(menu.get(), offset);

        // Folder navigation stays inside Dora.
        if (names.size() == 1)
        {
            const std::wstring target = join(folder, names.front());
            const bool is_folder = single_folder;
            if (is_folder && (verb == L"open" || verb == L"explore"))
            {
                result.action = ShellMenuResult::Action::OpenFolder;
                result.path = target;
                return result;
            }
            if (is_folder && (verb == L"opennewtab" || verb == L"opennewwindow" || verb == L"opennewprocess"))
            {
                result.action = ShellMenuResult::Action::NewTab;
                result.path = target;
                return result;
            }
        }

        CMINVOKECOMMANDINFOEX invoke{};
        invoke.cbSize = sizeof(invoke);
        invoke.fMask = CMIC_MASK_UNICODE | CMIC_MASK_PTINVOKE | CMIC_MASK_ASYNCOK;
        if (::GetKeyState(VK_CONTROL) < 0) invoke.fMask |= CMIC_MASK_CONTROL_DOWN;
        if (::GetKeyState(VK_SHIFT) < 0) invoke.fMask |= CMIC_MASK_SHIFT_DOWN;
        invoke.hwnd = owner;
        invoke.lpVerb = MAKEINTRESOURCEA(offset);
        invoke.lpVerbW = MAKEINTRESOURCEW(offset);
        invoke.lpDirectoryW = folder.c_str();
        invoke.nShow = SW_SHOWNORMAL;
        invoke.ptInvoke = screen_point;
        menu->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&invoke));
        return result;
    }
}
