#include "pch.h"
#include "ShellOps.h"

#include "dora/core/enumerate.h"

#include <shlobj.h>
#include <shobjidl.h>

#include <memory>
#include <thread>

using winrt::com_ptr;

namespace dora::app::shell
{
    namespace
    {
        struct PidlDeleter
        {
            void operator()(ITEMIDLIST* p) const noexcept { ::CoTaskMemFree(p); }
        };
        using unique_pidl = std::unique_ptr<ITEMIDLIST, PidlDeleter>;

        std::wstring join(std::wstring const& dir, std::wstring const& name)
        {
            return (!dir.empty() && dir.back() == L'\\') ? dir + name : dir + L"\\" + name;
        }

        // IContextMenu / IDataObject for items of one folder (what Explorer hands out too).
        template <typename T>
        com_ptr<T> ui_object(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names)
        {
            ITEMIDLIST* raw = nullptr;
            if (FAILED(::SHParseDisplayName(folder.c_str(), nullptr, &raw, 0, nullptr))) return nullptr;
            unique_pidl folder_pidl{ raw };
            com_ptr<IShellFolder> shell_folder;
            if (FAILED(::SHBindToObject(nullptr, folder_pidl.get(), nullptr, IID_PPV_ARGS(shell_folder.put())))) return nullptr;

            std::vector<unique_pidl> children;
            for (auto const& name : names)
            {
                ITEMIDLIST* child = nullptr;
                if (SUCCEEDED(shell_folder->ParseDisplayName(owner, nullptr, const_cast<LPWSTR>(name.c_str()), nullptr, &child, nullptr)))
                    children.emplace_back(child);
            }
            if (children.empty()) return nullptr;
            std::vector<PCUITEMID_CHILD> ids;
            for (auto const& c : children) ids.push_back(c.get());
            com_ptr<T> result;
            shell_folder->GetUIObjectOf(owner, static_cast<UINT>(ids.size()), ids.data(), __uuidof(T), nullptr, result.put_void());
            return result;
        }

        com_ptr<IShellItemArray> item_array(std::wstring const& folder, std::vector<std::wstring> const& names)
        {
            std::vector<unique_pidl> pidls;
            for (auto const& name : names)
            {
                ITEMIDLIST* raw = nullptr;
                if (SUCCEEDED(::SHParseDisplayName(join(folder, name).c_str(), nullptr, &raw, 0, nullptr))) pidls.emplace_back(raw);
            }
            if (pidls.empty()) return nullptr;
            std::vector<PCIDLIST_ABSOLUTE> ids;
            for (auto const& p : pidls) ids.push_back(p.get());
            com_ptr<IShellItemArray> array;
            ::SHCreateShellItemArrayFromIDLists(static_cast<UINT>(ids.size()), ids.data(), array.put());
            return array;
        }

        // Runs `work` on a fresh STA thread with OLE initialised (IFileOperation and its
        // progress/conflict dialogs need that). Detached: an operation may outlive a tab.
        template <typename Work>
        void on_operation_thread(Work work)
        {
            std::thread([work = std::move(work)]() mutable {
                if (FAILED(::OleInitialize(nullptr))) return;
                work();
                ::OleUninitialize();
            }).detach();
        }

        com_ptr<IFileOperation> make_operation(HWND owner, DWORD flags)
        {
            com_ptr<IFileOperation> op;
            if (FAILED(::CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(op.put())))) return nullptr;
            op->SetOwnerWindow(owner);
            op->SetOperationFlags(flags);
            return op;
        }

        // Pasting/copying into the folder the items come from makes "a - Copy.txt" like Explorer,
        // instead of a "source and destination are the same" dialog.
        bool any_from(IShellItemArray* items, std::wstring const& folder)
        {
            DWORD count = 0;
            items->GetCount(&count);
            for (DWORD i = 0; i < count; ++i)
            {
                com_ptr<IShellItem> item, parent;
                PWSTR path = nullptr;
                if (SUCCEEDED(items->GetItemAt(i, item.put())) && SUCCEEDED(item->GetParent(parent.put())) &&
                    SUCCEEDED(parent->GetDisplayName(SIGDN_FILESYSPATH, &path)))
                {
                    const bool same = ::CompareStringOrdinal(path, -1, folder.c_str(), -1, TRUE) == CSTR_EQUAL;
                    ::CoTaskMemFree(path);
                    if (same) return true;
                }
            }
            return false;
        }

        std::wstring unique_name(std::wstring const& folder, std::wstring const& base, std::wstring const& ext)
        {
            for (int n = 1; n < 10000; ++n)
            {
                std::wstring name = n == 1 ? base + ext : base + L" (" + std::to_wstring(n) + L")" + ext;
                const DWORD attributes = ::GetFileAttributesW(::dora::core::to_extended_length_path(join(folder, name)).c_str());
                if (attributes == INVALID_FILE_ATTRIBUTES) return name;
            }
            return {};
        }
    }

    bool InvokeVerb(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names, char const* verb)
    {
        auto menu = ui_object<IContextMenu>(owner, folder, names);
        if (!menu) return false;
        HMENU popup = ::CreatePopupMenu();
        // Some handlers only accept a verb after the menu has been built.
        menu->QueryContextMenu(popup, 0, 1, 0x7FFF, CMF_NORMAL);
        const std::wstring wide_verb(verb, verb + std::strlen(verb));
        CMINVOKECOMMANDINFOEX invoke{};
        invoke.cbSize = sizeof(invoke);
        invoke.fMask = CMIC_MASK_UNICODE | CMIC_MASK_ASYNCOK;
        invoke.hwnd = owner;
        invoke.lpVerb = verb;
        invoke.lpVerbW = wide_verb.c_str();
        invoke.lpDirectoryW = folder.c_str();
        invoke.nShow = SW_SHOWNORMAL;
        const bool ok = SUCCEEDED(menu->InvokeCommand(reinterpret_cast<CMINVOKECOMMANDINFO*>(&invoke)));
        ::DestroyMenu(popup);
        return ok;
    }

    std::function<bool()> CopyToClipboard(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names, bool cut)
    {
        auto data = ui_object<IDataObject>(owner, folder, names);
        if (!data) return {};
        // Tells the pasting app (Dora, Explorer...) whether to copy or move.
        FORMATETC format{ static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT)), nullptr,
                          DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medium{};
        medium.tymed = TYMED_HGLOBAL;
        medium.hGlobal = ::GlobalAlloc(GHND, sizeof(DWORD));
        if (medium.hGlobal)
        {
            *static_cast<DWORD*>(::GlobalLock(medium.hGlobal)) = cut ? DROPEFFECT_MOVE : (DROPEFFECT_COPY | DROPEFFECT_LINK);
            ::GlobalUnlock(medium.hGlobal);
            if (FAILED(data->SetData(&format, &medium, TRUE))) ::GlobalFree(medium.hGlobal);
        }
        if (FAILED(::OleSetClipboard(data.get()))) return {};
        return [data]() { return ::OleIsCurrentClipboard(data.get()) == S_OK; };
    }

    long DragItems(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names, unsigned long* effect_out)
    {
        auto data = ui_object<IDataObject>(owner, folder, names);
        if (!data) return E_FAIL;
        // A drag image from the shell (file icons / thumbnails), like Explorer's.
        com_ptr<IDragSourceHelper2> helper;
        if (SUCCEEDED(::CoCreateInstance(CLSID_DragDropHelper, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(helper.put()))))
        {
            helper->SetFlags(DSH_ALLOWDROPDESCRIPTIONTEXT);
            POINT cursor{};
            ::GetCursorPos(&cursor);
            helper->InitializeFromWindow(nullptr, &cursor, data.get());
        }
        DWORD effect = DROPEFFECT_NONE;
        const HRESULT hr = ::SHDoDragDrop(owner, data.get(), nullptr, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK, &effect);
        if (effect_out) *effect_out = effect;
        return hr;
    }

    void TransferPaths(HWND owner, std::vector<std::wstring> const& sources, std::wstring const& destination, bool move)
    {
        on_operation_thread([owner, sources, destination, move] {
            std::vector<unique_pidl> pidls;
            for (auto const& path : sources)
            {
                ITEMIDLIST* raw = nullptr;
                if (SUCCEEDED(::SHParseDisplayName(path.c_str(), nullptr, &raw, 0, nullptr))) pidls.emplace_back(raw);
            }
            if (pidls.empty()) return;
            std::vector<PCIDLIST_ABSOLUTE> ids;
            for (auto const& p : pidls) ids.push_back(p.get());
            com_ptr<IShellItemArray> items;
            if (FAILED(::SHCreateShellItemArrayFromIDLists(static_cast<UINT>(ids.size()), ids.data(), items.put()))) return;
            com_ptr<IShellItem> target;
            if (FAILED(::SHCreateItemFromParsingName(destination.c_str(), nullptr, IID_PPV_ARGS(target.put())))) return;
            DWORD flags = FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR | FOFX_ADDUNDORECORD;
            if (!move && any_from(items.get(), destination)) flags |= FOF_RENAMEONCOLLISION;
            auto op = make_operation(owner, flags);
            if (!op) return;
            if (move) op->MoveItems(items.get(), target.get());
            else op->CopyItems(items.get(), target.get());
            op->PerformOperations();
        });
    }

    bool CanPaste()
    {
        return ::IsClipboardFormatAvailable(CF_HDROP) != FALSE;
    }

    void PasteInto(HWND owner, std::wstring const& folder)
    {
        on_operation_thread([owner, folder] {
            com_ptr<IDataObject> data;
            if (FAILED(::OleGetClipboard(data.put()))) return;
            com_ptr<IShellItemArray> items;
            if (FAILED(::SHCreateShellItemArrayFromDataObject(data.get(), IID_PPV_ARGS(items.put())))) return;
            com_ptr<IShellItem> destination;
            if (FAILED(::SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(destination.put())))) return;

            DWORD effect = DROPEFFECT_COPY;
            FORMATETC format{ static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT)), nullptr,
                              DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
            STGMEDIUM medium{};
            if (SUCCEEDED(data->GetData(&format, &medium)))
            {
                if (auto p = static_cast<DWORD*>(::GlobalLock(medium.hGlobal)))
                {
                    effect = *p;
                    ::GlobalUnlock(medium.hGlobal);
                }
                ::ReleaseStgMedium(&medium);
            }
            const bool move = (effect & DROPEFFECT_MOVE) != 0;

            DWORD flags = FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR | FOFX_ADDUNDORECORD;
            if (!move && any_from(items.get(), folder)) flags |= FOF_RENAMEONCOLLISION;
            auto op = make_operation(owner, flags);
            if (!op) return;
            if (move) op->MoveItems(items.get(), destination.get());
            else op->CopyItems(items.get(), destination.get());
            BOOL aborted = FALSE;
            if (SUCCEEDED(op->PerformOperations()) && SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && !aborted && move)
                ::OleSetClipboard(nullptr); // a cut is used up once pasted, like in Explorer
        });
    }

    void Delete(HWND owner, std::wstring const& folder, std::vector<std::wstring> const& names, bool permanent)
    {
        on_operation_thread([owner, folder, names, permanent] {
            auto items = item_array(folder, names);
            if (!items) return;
            const DWORD flags = permanent ? (FOF_WANTNUKEWARNING) : (FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD);
            auto op = make_operation(owner, flags);
            if (!op) return;
            op->DeleteItems(items.get());
            op->PerformOperations();
        });
    }

    void Rename(HWND owner, std::wstring const& folder, std::wstring const& old_name, std::wstring const& new_name)
    {
        on_operation_thread([owner, folder, old_name, new_name] {
            com_ptr<IShellItem> item;
            if (FAILED(::SHCreateItemFromParsingName(join(folder, old_name).c_str(), nullptr, IID_PPV_ARGS(item.put())))) return;
            auto op = make_operation(owner, FOF_ALLOWUNDO | FOFX_ADDUNDORECORD);
            if (!op) return;
            op->RenameItem(item.get(), new_name.c_str(), nullptr);
            op->PerformOperations();
        });
    }

    void RunAsAdmin(HWND owner, std::wstring const& file)
    {
        SHELLEXECUTEINFOW info{ sizeof(info) };
        info.fMask = SEE_MASK_ASYNCOK;
        info.hwnd = owner;
        info.lpVerb = L"runas";
        info.lpFile = file.c_str();
        info.nShow = SW_SHOWNORMAL;
        ::ShellExecuteExW(&info);
    }

    void OpenWith(HWND owner, std::wstring const& file)
    {
        OPENASINFO info{};
        info.pcszFile = file.c_str();
        info.oaifInFlags = OAIF_ALLOW_REGISTRATION | OAIF_EXEC;
        ::SHOpenWithDialog(owner, &info);
    }

    void OpenTerminal(std::wstring const& folder)
    {
        // A trailing backslash would escape the closing quote ("C:\" -> C:\.).
        std::wstring dir = folder;
        if (!dir.empty() && dir.back() == L'\\') dir += L'.';
        const std::wstring args = L"-d \"" + dir + L"\"";
        const auto wt = reinterpret_cast<INT_PTR>(::ShellExecuteW(nullptr, nullptr, L"wt.exe", args.c_str(), nullptr, SW_SHOWNORMAL));
        if (wt <= 32) ::ShellExecuteW(nullptr, nullptr, L"powershell.exe", L"-NoLogo", folder.c_str(), SW_SHOWNORMAL);
    }

    std::wstring CreateNewFolder(std::wstring const& folder)
    {
        const auto name = unique_name(folder, L"New folder", L"");
        if (name.empty()) return {};
        return ::CreateDirectoryW(::dora::core::to_extended_length_path(join(folder, name)).c_str(), nullptr) ? name : std::wstring{};
    }

    std::wstring CreateNewTextFile(std::wstring const& folder)
    {
        const auto name = unique_name(folder, L"New Text Document", L".txt");
        if (name.empty()) return {};
        HANDLE h = ::CreateFileW(::dora::core::to_extended_length_path(join(folder, name)).c_str(), GENERIC_WRITE, 0, nullptr,
                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return {};
        ::CloseHandle(h);
        return name;
    }

    namespace
    {
        com_ptr<IShellItemArray> item_array(std::vector<IdList> const& ids)
        {
            std::vector<PCIDLIST_ABSOLUTE> list;
            for (auto const& id : ids)
            {
                if (!id.empty()) list.push_back(reinterpret_cast<PCIDLIST_ABSOLUTE>(id.data()));
            }
            com_ptr<IShellItemArray> items;
            if (list.empty() || FAILED(::SHCreateShellItemArrayFromIDLists(static_cast<UINT>(list.size()), list.data(), items.put())))
                return nullptr;
            return items;
        }
    }

    void InvokeVerbOnIds(HWND owner, std::vector<IdList> ids, char const* verb, std::function<void()> done)
    {
        on_operation_thread([owner, ids = std::move(ids), verb, done = std::move(done)] {
            if (auto items = item_array(ids))
            {
                com_ptr<IContextMenu> menu;
                if (SUCCEEDED(items->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(menu.put()))))
                {
                    if (HMENU popup = ::CreatePopupMenu())
                    {
                        if (SUCCEEDED(menu->QueryContextMenu(popup, 0, 1, 0x7FFF, CMF_NORMAL)))
                        {
                            CMINVOKECOMMANDINFO invoke{ sizeof(invoke) };
                            invoke.hwnd = owner;
                            invoke.lpVerb = verb;
                            invoke.nShow = SW_SHOWNORMAL;
                            menu->InvokeCommand(&invoke);
                        }
                        ::DestroyMenu(popup);
                    }
                }
            }
            if (done) done();
        });
    }

    void DeleteIds(HWND owner, std::vector<IdList> ids, std::function<void()> done)
    {
        on_operation_thread([owner, ids = std::move(ids), done = std::move(done)] {
            if (auto items = item_array(ids))
            {
                if (auto op = make_operation(owner, 0))
                {
                    op->DeleteItems(items.get());
                    op->PerformOperations();
                }
            }
            if (done) done();
        });
    }

    void RecyclePaths(HWND owner, std::vector<std::wstring> paths, std::function<void()> done)
    {
        on_operation_thread([owner, paths = std::move(paths), done = std::move(done)] {
            std::vector<IdList> ids;
            for (auto const& path : paths)
            {
                PIDLIST_ABSOLUTE pidl = nullptr;
                if (FAILED(::SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr))) continue;
                auto bytes = reinterpret_cast<std::uint8_t const*>(pidl);
                ids.emplace_back(bytes, bytes + ::ILGetSize(pidl));
                ::CoTaskMemFree(pidl);
            }
            if (auto items = item_array(ids))
            {
                if (auto op = make_operation(owner, FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD))
                {
                    op->DeleteItems(items.get());
                    op->PerformOperations();
                }
            }
            if (done) done();
        });
    }

    void EmptyRecycleBin(HWND owner, std::function<void()> done)
    {
        on_operation_thread([owner, done = std::move(done)] {
            ::SHEmptyRecycleBinW(owner, nullptr, 0);
            if (done) done();
        });
    }
}
