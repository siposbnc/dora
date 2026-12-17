#include "pch.h"
#include "ShellOps.h"

#include "dora/core/enumerate.h"
#include "dora/core/terminal.h"
#include "dora/core/undo.h"

#include <shlobj.h>
#include <shobjidl.h>

#include <memory>
#include <optional>
#include <thread>
#include <unordered_set>

#include <winrt/Windows.Data.Json.h>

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

        // ---- undo: what operations did ------------------------------------------------------

        std::wstring path_of(IShellItem* item)
        {
            PWSTR raw = nullptr;
            if (!item || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &raw))) return {};
            std::wstring path{ raw };
            ::CoTaskMemFree(raw);
            return path;
        }

        std::wstring upper(std::wstring text)
        {
            if (!text.empty()) ::CharUpperBuffW(text.data(), static_cast<DWORD>(text.size()));
            return text;
        }

        std::wstring parent_path(std::wstring const& path)
        {
            const auto slash = path.find_last_of(L'\\');
            if (slash == std::wstring::npos) return {};
            if (slash == 2 && path.size() > 1 && path[1] == L':') return path.substr(0, 3); // "C:\"
            return path.substr(0, slash);
        }

        std::wstring leaf(std::wstring const& path)
        {
            const auto slash = path.find_last_of(L'\\');
            return slash == std::wstring::npos ? path : path.substr(slash + 1);
        }

        bool exists(std::wstring const& path)
        {
            return ::GetFileAttributesW(::dora::core::to_extended_length_path(path).c_str()) != INVALID_FILE_ATTRIBUTES;
        }

        std::vector<std::wstring> paths_of(IShellItemArray* items)
        {
            std::vector<std::wstring> paths;
            DWORD count = 0;
            if (!items || FAILED(items->GetCount(&count))) return paths;
            for (DWORD i = 0; i < count; ++i)
            {
                com_ptr<IShellItem> item;
                if (SUCCEEDED(items->GetItemAt(i, item.put())))
                    if (auto path = path_of(item.get()); !path.empty()) paths.push_back(std::move(path));
            }
            return paths;
        }

#ifndef COPYENGINE_S_DONT_PROCESS_CHILDREN
#define COPYENGINE_S_DONT_PROCESS_CHILDREN _HRESULT_TYPEDEF_(0x00270008L)
#endif
#ifndef COPYENGINE_S_KEEP_BOTH
#define COPYENGINE_S_KEEP_BOTH _HRESULT_TYPEDEF_(0x0027000CL)
#endif
#ifndef COPYENGINE_S_COLLISIONRESOLVED
#define COPYENGINE_S_COLLISIONRESOLVED _HRESULT_TYPEDEF_(0x0027000EL)
#endif

        // Listens to an IFileOperation and writes down what it did to the items it was given
        // (not to the files inside a copied folder, which it reports too). Skipped, failed and
        // merged items are left out, so undo only reverses what really happened.
        struct RecordingSink : winrt::implements<RecordingSink, IFileOperationProgressSink>
        {
            ::dora::core::UndoAction action;
            std::unordered_set<std::wstring> top; // upper-case full paths of the given items

            RecordingSink(::dora::core::UndoKind kind, std::vector<std::wstring> const& sources)
            {
                action.kind = kind;
                for (auto const& s : sources) top.insert(upper(s));
            }

            // Done, also when Windows says so with a success code: DONT_PROCESS_CHILDREN is what
            // it reports for a renamed, moved or copied item whose children need no own work.
            static bool done(HRESULT hr)
            {
                return hr == S_OK || hr == COPYENGINE_S_DONT_PROCESS_CHILDREN || hr == COPYENGINE_S_KEEP_BOTH ||
                       hr == COPYENGINE_S_COLLISIONRESOLVED;
            }

            void add(IShellItem* item, HRESULT hr, IShellItem* created)
            {
                if (!done(hr) || !created) return;
                auto from = path_of(item);
                if (from.empty() || !top.contains(upper(from))) return;
                ::dora::core::UndoStep step;
                step.from = std::move(from);
                if (action.kind == ::dora::core::UndoKind::Recycle)
                {
                    step.to = path_of(created); // its file in $Recycle.Bin ("$R...")
                    PIDLIST_ABSOLUTE pidl = nullptr;
                    if (SUCCEEDED(::SHGetIDListFromObject(created, &pidl)))
                    {
                        auto bytes = reinterpret_cast<std::uint8_t const*>(pidl);
                        step.bin.assign(bytes, bytes + ::ILGetSize(pidl));
                        ::CoTaskMemFree(pidl);
                    }
                    if (step.to.empty() && step.bin.empty()) return;
                }
                else
                {
                    step.to = path_of(created);
                    if (step.to.empty()) return;
                }
                action.steps.push_back(std::move(step));
            }

            HRESULT __stdcall StartOperations() noexcept final { return S_OK; }
            HRESULT __stdcall FinishOperations(HRESULT) noexcept final { return S_OK; }
            HRESULT __stdcall PreRenameItem(DWORD, IShellItem*, LPCWSTR) noexcept final { return S_OK; }
            HRESULT __stdcall PostRenameItem(DWORD, IShellItem* item, LPCWSTR, HRESULT hr, IShellItem* created) noexcept final
            {
                add(item, hr, created);
                return S_OK;
            }
            HRESULT __stdcall PreMoveItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) noexcept final { return S_OK; }
            HRESULT __stdcall PostMoveItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* created) noexcept final
            {
                add(item, hr, created);
                return S_OK;
            }
            HRESULT __stdcall PreCopyItem(DWORD, IShellItem*, IShellItem*, LPCWSTR) noexcept final { return S_OK; }
            HRESULT __stdcall PostCopyItem(DWORD, IShellItem* item, IShellItem*, LPCWSTR, HRESULT hr, IShellItem* created) noexcept final
            {
                add(item, hr, created);
                return S_OK;
            }
            HRESULT __stdcall PreDeleteItem(DWORD, IShellItem*) noexcept final { return S_OK; }
            HRESULT __stdcall PostDeleteItem(DWORD, IShellItem* item, HRESULT hr, IShellItem* created) noexcept final
            {
                add(item, hr, created); // `created` is the item in the Recycle Bin (none when deleted for good)
                return S_OK;
            }
            HRESULT __stdcall PreNewItem(DWORD, IShellItem*, LPCWSTR) noexcept final { return S_OK; }
            HRESULT __stdcall PostNewItem(DWORD, IShellItem*, LPCWSTR, LPCWSTR, DWORD, HRESULT, IShellItem*) noexcept final { return S_OK; }
            HRESULT __stdcall UpdateProgress(UINT, UINT) noexcept final { return S_OK; }
            HRESULT __stdcall ResetTimer() noexcept final { return S_OK; }
            HRESULT __stdcall PauseTimer() noexcept final { return S_OK; }
            HRESULT __stdcall ResumeTimer() noexcept final { return S_OK; }
        };

        // Runs the operation while recording what it does. Returns whether it ran without errors
        // or cancellation, and what it did (possibly part of it).
        bool perform(IFileOperation* op, RecordingSink* sink)
        {
            DWORD cookie = 0;
            const bool advised = sink && SUCCEEDED(op->Advise(sink, &cookie));
            const HRESULT hr = op->PerformOperations();
            if (advised) op->Unadvise(cookie);
            BOOL aborted = FALSE;
            op->GetAnyOperationsAborted(&aborted);
            return SUCCEEDED(hr) && !aborted;
        }

        struct UndoState
        {
            std::mutex mutex;
            ::dora::core::UndoHistory history;
            bool busy = false; // an undo or redo is running
        };
        UndoState& undo_state()
        {
            static UndoState state;
            return state;
        }

        void record(::dora::core::UndoAction action)
        {
            if (action.steps.empty()) return;
            auto& state = undo_state();
            std::scoped_lock lock{ state.mutex };
            state.history.record(std::move(action));
        }

        com_ptr<IShellItem> item_at(std::wstring const& path)
        {
            com_ptr<IShellItem> item;
            ::SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(item.put()));
            return item;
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
            auto sink = winrt::make_self<RecordingSink>(move ? ::dora::core::UndoKind::Move : ::dora::core::UndoKind::Copy, sources);
            perform(op.get(), sink.get());
            record(std::move(sink->action));
        });
    }

    bool CanPaste()
    {
        return ::IsClipboardFormatAvailable(CF_HDROP) != FALSE;
    }

    bool ClipboardPaths(std::vector<std::wstring>& paths, bool& move)
    {
        paths.clear();
        move = false;
        com_ptr<IDataObject> data;
        if (FAILED(::OleGetClipboard(data.put()))) return false;
        FORMATETC drop{ CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        STGMEDIUM medium{};
        if (FAILED(data->GetData(&drop, &medium))) return false;
        if (auto hdrop = static_cast<HDROP>(::GlobalLock(medium.hGlobal)))
        {
            const UINT count = ::DragQueryFileW(hdrop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < count; ++i)
            {
                std::wstring path(::DragQueryFileW(hdrop, i, nullptr, 0) + 1, L'\0');
                path.resize(::DragQueryFileW(hdrop, i, path.data(), static_cast<UINT>(path.size())));
                if (!path.empty()) paths.push_back(std::move(path));
            }
            ::GlobalUnlock(medium.hGlobal);
        }
        ::ReleaseStgMedium(&medium);
        FORMATETC effect_format{ static_cast<CLIPFORMAT>(::RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT)), nullptr, DVASPECT_CONTENT, -1,
                                 TYMED_HGLOBAL };
        if (SUCCEEDED(data->GetData(&effect_format, &medium)))
        {
            if (auto p = static_cast<DWORD*>(::GlobalLock(medium.hGlobal)))
            {
                move = (*p & DROPEFFECT_MOVE) != 0;
                ::GlobalUnlock(medium.hGlobal);
            }
            ::ReleaseStgMedium(&medium);
        }
        return !paths.empty();
    }

    void ClearClipboard()
    {
        ::OleSetClipboard(nullptr);
    }

    void TransferItems(HWND owner, std::vector<std::pair<std::wstring, std::wstring>> items, bool move)
    {
        on_operation_thread([owner, items = std::move(items), move] {
            auto op = make_operation(owner, FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR | FOFX_ADDUNDORECORD);
            if (!op) return;
            std::vector<std::wstring> sources;
            for (auto const& [source, target] : items)
            {
                auto item = item_at(source);
                auto folder = item_at(parent_path(target));
                if (!item || !folder) continue;
                const auto name = leaf(target);
                if (move) op->MoveItem(item.get(), folder.get(), name.c_str(), nullptr);
                else op->CopyItem(item.get(), folder.get(), name.c_str(), nullptr);
                sources.push_back(source);
            }
            if (sources.empty()) return;
            auto sink = winrt::make_self<RecordingSink>(move ? ::dora::core::UndoKind::Move : ::dora::core::UndoKind::Copy, sources);
            perform(op.get(), sink.get());
            record(std::move(sink->action));
        });
    }

    void RecordUndo(::dora::core::UndoAction action)
    {
        record(std::move(action));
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
            auto sink = winrt::make_self<RecordingSink>(move ? ::dora::core::UndoKind::Move : ::dora::core::UndoKind::Copy,
                                                        paths_of(items.get()));
            const bool ok = perform(op.get(), sink.get());
            record(std::move(sink->action));
            if (ok && move) ::OleSetClipboard(nullptr); // a cut is used up once pasted, like in Explorer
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
            if (permanent)
            {
                op->PerformOperations(); // cannot be undone
                return;
            }
            auto sink = winrt::make_self<RecordingSink>(::dora::core::UndoKind::Recycle, paths_of(items.get()));
            perform(op.get(), sink.get());
            record(std::move(sink->action));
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
            auto sink = winrt::make_self<RecordingSink>(::dora::core::UndoKind::Rename, std::vector{ join(folder, old_name) });
            perform(op.get(), sink.get());
            record(std::move(sink->action));
        });
    }

    void RenameMany(std::wstring const& folder, std::vector<std::pair<std::wstring, std::wstring>> steps,
                    std::function<void(std::vector<RenameFailure>)> done)
    {
        std::thread([folder, steps = std::move(steps), done = std::move(done)] {
            // A parked name ("~dora-rename-3~old.txt", see rename_steps) back to the item's own.
            static constexpr std::wstring_view parked_prefix = L"~dora-rename-";
            auto original = [](std::wstring const& name) {
                if (!name.starts_with(parked_prefix)) return name;
                const auto tilde = name.find(L'~', parked_prefix.size());
                return tilde == std::wstring::npos ? name : name.substr(tilde + 1);
            };
            auto move = [&](std::wstring const& from, std::wstring const& to) {
                return ::MoveFileExW(::dora::core::to_extended_length_path(join(folder, from)).c_str(),
                                     ::dora::core::to_extended_length_path(join(folder, to)).c_str(), 0) != FALSE;
            };
            std::vector<RenameFailure> failures;
            std::unordered_set<std::wstring> failed; // upper-case original names
            ::dora::core::UndoAction action;
            action.kind = ::dora::core::UndoKind::Rename;
            for (auto const& [from, to] : steps)
            {
                const auto own = original(from);
                if (failed.contains(upper(own))) continue; // its first step failed: it stayed as it was
                if (move(from, to))
                {
                    if (!to.starts_with(parked_prefix)) action.steps.push_back({ join(folder, own), join(folder, to) });
                    continue;
                }
                const DWORD error = ::GetLastError();
                failures.push_back({ own, error });
                failed.insert(upper(own));
                if (from != own) move(from, own); // parked: put it back under its own name
            }
            record(std::move(action));
            if (done) done(std::move(failures));
        }).detach();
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

    namespace
    {
        // Where Windows Terminal keeps its settings: the Store version, Preview, then unpackaged.
        std::wstring terminal_settings_file()
        {
            PWSTR raw = nullptr;
            if (FAILED(::SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw))) return {};
            const std::wstring local = raw;
            ::CoTaskMemFree(raw);
            for (auto const* relative : { L"\\Packages\\Microsoft.WindowsTerminal_8wekyb3d8bbwe\\LocalState\\settings.json",
                                          L"\\Packages\\Microsoft.WindowsTerminalPreview_8wekyb3d8bbwe\\LocalState\\settings.json",
                                          L"\\Microsoft\\Windows Terminal\\settings.json" })
            {
                std::wstring path = local + relative;
                if (::GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return path;
            }
            return {};
        }

        std::wstring read_utf8(std::wstring const& path)
        {
            HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                        OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return {};
            std::string bytes;
            LARGE_INTEGER size{};
            if (::GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart < 8 * 1024 * 1024)
            {
                bytes.resize(static_cast<std::size_t>(size.QuadPart));
                DWORD read = 0;
                if (!::ReadFile(file, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) read = 0;
                bytes.resize(read);
            }
            ::CloseHandle(file);
            if (bytes.size() >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) bytes.erase(0, 3);
            if (bytes.empty()) return {};
            const int count = ::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
            std::wstring text(static_cast<std::size_t>(count), L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), count);
            return text;
        }

        std::vector<TerminalProfile> parse_profiles(std::wstring const& text)
        {
            using namespace winrt::Windows::Data::Json;
            std::vector<TerminalProfile> profiles;
            JsonObject root{ nullptr };
            if (!JsonObject::TryParse(::dora::core::strip_json_comments(text), root)) return profiles;
            // "profiles" is either { "defaults": {...}, "list": [...] } or the list itself.
            JsonArray list{ nullptr };
            if (root.HasKey(L"profiles"))
            {
                auto value = root.GetNamedValue(L"profiles");
                if (value.ValueType() == JsonValueType::Array) list = value.GetArray();
                else if (value.ValueType() == JsonValueType::Object)
                {
                    auto object = value.GetObject();
                    if (object.HasKey(L"list") && object.GetNamedValue(L"list").ValueType() == JsonValueType::Array)
                        list = object.GetNamedArray(L"list");
                }
            }
            if (!list) return profiles;
            for (auto const& value : list)
            {
                if (value.ValueType() != JsonValueType::Object) continue;
                auto profile = value.GetObject();
                if (profile.GetNamedBoolean(L"hidden", false)) continue;
                std::wstring name{ profile.GetNamedString(L"name", L"") };
                std::wstring guid{ profile.GetNamedString(L"guid", L"") };
                if (name.empty() || guid.empty()) continue;
                profiles.push_back({ std::move(name), std::move(guid) });
            }
            return profiles;
        }
    }

    std::vector<TerminalProfile> TerminalProfiles()
    {
        static std::wstring cached_path;
        static FILETIME cached_time{};
        static std::vector<TerminalProfile> cached;
        const auto path = terminal_settings_file();
        if (path.empty()) return {};
        WIN32_FILE_ATTRIBUTE_DATA data{};
        if (!::GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &data)) return {};
        if (path == cached_path && ::CompareFileTime(&data.ftLastWriteTime, &cached_time) == 0) return cached;
        try
        {
            cached = parse_profiles(read_utf8(path));
        }
        catch (...)
        {
            cached.clear();
        }
        cached_path = path;
        cached_time = data.ftLastWriteTime;
        return cached;
    }

    void OpenTerminal(std::wstring const& folder, std::wstring const& profile)
    {
        const auto args = ::dora::core::terminal_arguments(folder, profile);
        const auto wt = reinterpret_cast<INT_PTR>(::ShellExecuteW(nullptr, nullptr, L"wt.exe", args.c_str(), nullptr, SW_SHOWNORMAL));
        if (wt <= 32) ::ShellExecuteW(nullptr, nullptr, L"powershell.exe", L"-NoLogo", folder.c_str(), SW_SHOWNORMAL);
    }

    std::wstring CreateNewFolder(std::wstring const& folder)
    {
        const auto name = unique_name(folder, L"New folder", L"");
        if (name.empty()) return {};
        if (!::CreateDirectoryW(::dora::core::to_extended_length_path(join(folder, name)).c_str(), nullptr)) return {};
        record({ ::dora::core::UndoKind::Create, { { L"", join(folder, name), {}, true } } });
        return name;
    }

    std::wstring CreateNewTextFile(std::wstring const& folder)
    {
        const auto name = unique_name(folder, L"New Text Document", L".txt");
        if (name.empty()) return {};
        HANDLE h = ::CreateFileW(::dora::core::to_extended_length_path(join(folder, name)).c_str(), GENERIC_WRITE, 0, nullptr,
                                 CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return {};
        ::CloseHandle(h);
        record({ ::dora::core::UndoKind::Create, { { L"", join(folder, name), {}, false } } });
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

    namespace
    {
        void invoke_verb_on(HWND owner, std::vector<IdList> const& ids, char const* verb)
        {
            auto items = item_array(ids);
            if (!items) return;
            com_ptr<IContextMenu> menu;
            if (FAILED(items->BindToHandler(nullptr, BHID_SFUIObject, IID_PPV_ARGS(menu.put())))) return;
            HMENU popup = ::CreatePopupMenu();
            if (!popup) return;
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

    void InvokeVerbOnIds(HWND owner, std::vector<IdList> ids, char const* verb, std::function<void()> done)
    {
        on_operation_thread([owner, ids = std::move(ids), verb, done = std::move(done)] {
            invoke_verb_on(owner, ids, verb);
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
                    auto sink = winrt::make_self<RecordingSink>(::dora::core::UndoKind::Recycle, paths);
                    perform(op.get(), sink.get());
                    record(std::move(sink->action));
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

    // ---- undo / redo ------------------------------------------------------------------------------

    namespace
    {
        using ::dora::core::UndoAction;
        using ::dora::core::UndoKind;

        bool recycle(HWND owner, std::vector<std::wstring> const& paths)
        {
            std::vector<unique_pidl> pidls;
            for (auto const& path : paths)
            {
                ITEMIDLIST* raw = nullptr;
                if (SUCCEEDED(::SHParseDisplayName(path.c_str(), nullptr, &raw, 0, nullptr))) pidls.emplace_back(raw);
            }
            if (pidls.empty()) return false;
            std::vector<PCIDLIST_ABSOLUTE> ids;
            for (auto const& p : pidls) ids.push_back(p.get());
            com_ptr<IShellItemArray> items;
            if (FAILED(::SHCreateShellItemArrayFromIDLists(static_cast<UINT>(ids.size()), ids.data(), items.put()))) return false;
            // Undoing a copy or a new item: to the Recycle Bin without asking (it can be got back).
            auto op = make_operation(owner, FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOF_NOCONFIRMATION);
            if (!op) return false;
            op->DeleteItems(items.get());
            return perform(op.get(), nullptr);
        }

        // Reverses an action. True when it was (at least partly) reversed.
        bool reverse(HWND owner, UndoAction const& action)
        {
            switch (action.kind)
            {
            case UndoKind::Rename:
            case UndoKind::Move:
            {
                auto op = make_operation(owner, FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR);
                if (!op) return false;
                bool any = false;
                for (auto const& step : action.steps)
                {
                    if (!exists(step.to)) continue; // moved on or deleted since
                    auto item = item_at(step.to);
                    if (!item) continue;
                    if (action.kind == UndoKind::Rename)
                    {
                        op->RenameItem(item.get(), leaf(step.from).c_str(), nullptr);
                    }
                    else
                    {
                        const auto folder = parent_path(step.from);
                        if (!exists(folder)) ::SHCreateDirectoryExW(nullptr, folder.c_str(), nullptr);
                        auto destination = item_at(folder);
                        if (!destination) continue;
                        op->MoveItem(item.get(), destination.get(), leaf(step.from).c_str(), nullptr);
                    }
                    any = true;
                }
                return any && perform(op.get(), nullptr);
            }
            case UndoKind::Copy:
            case UndoKind::Create:
            {
                std::vector<std::wstring> made;
                for (auto const& step : action.steps)
                    if (exists(step.to)) made.push_back(step.to);
                return recycle(owner, made);
            }
            case UndoKind::Recycle:
            {
                // Find the items among the Recycle Bin's own (their "$R..." files), so the
                // Recycle Bin restores them, as its Restore command does.
                std::unordered_set<std::wstring> wanted;
                for (auto const& step : action.steps)
                    if (!step.to.empty() && !exists(step.from)) wanted.insert(upper(step.to));
                std::vector<IdList> ids;
                com_ptr<IShellItem> bin;
                com_ptr<IEnumShellItems> children;
                if (!wanted.empty() &&
                    SUCCEEDED(::SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(bin.put()))) &&
                    SUCCEEDED(bin->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(children.put()))))
                {
                    com_ptr<IShellItem> child;
                    while (ids.size() < wanted.size() && children->Next(1, child.put(), nullptr) == S_OK)
                    {
                        if (wanted.contains(upper(path_of(child.get()))))
                        {
                            PIDLIST_ABSOLUTE pidl = nullptr;
                            if (SUCCEEDED(::SHGetIDListFromObject(child.get(), &pidl)))
                            {
                                auto bytes = reinterpret_cast<std::uint8_t const*>(pidl);
                                ids.emplace_back(bytes, bytes + ::ILGetSize(pidl));
                                ::CoTaskMemFree(pidl);
                            }
                        }
                        child = nullptr;
                    }
                }
                if (ids.empty()) return false;
                invoke_verb_on(owner, ids, "undelete"); // Restore, as in the Recycle Bin
                // Restoring may finish a moment later; wait briefly for the first item to come back.
                for (int i = 0; i < 40; ++i)
                {
                    for (auto const& step : action.steps)
                        if (exists(step.from)) return true;
                    ::Sleep(50);
                }
                return false;
            }
            }
            return false;
        }

        // Does an action again. Returns what was done this time (names may differ, and deleted
        // items get new Recycle Bin IDs), to be undone later.
        UndoAction redo(HWND owner, UndoAction const& action)
        {
            UndoAction done{ action.kind, {} };
            std::vector<std::wstring> sources;
            for (auto const& step : action.steps)
                if (!step.from.empty() && exists(step.from)) sources.push_back(step.from);

            switch (action.kind)
            {
            case UndoKind::Create:
                for (auto const& step : action.steps)
                {
                    if (exists(step.to)) continue;
                    const auto path = ::dora::core::to_extended_length_path(step.to);
                    bool made = false;
                    if (step.folder) made = ::CreateDirectoryW(path.c_str(), nullptr) != FALSE;
                    else if (HANDLE h = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
                             h != INVALID_HANDLE_VALUE)
                    {
                        ::CloseHandle(h);
                        made = true;
                    }
                    if (made) done.steps.push_back(step);
                }
                return done;
            case UndoKind::Recycle:
            {
                std::vector<unique_pidl> pidls;
                for (auto const& path : sources)
                {
                    ITEMIDLIST* raw = nullptr;
                    if (SUCCEEDED(::SHParseDisplayName(path.c_str(), nullptr, &raw, 0, nullptr))) pidls.emplace_back(raw);
                }
                if (pidls.empty()) return done;
                std::vector<PCIDLIST_ABSOLUTE> ids;
                for (auto const& p : pidls) ids.push_back(p.get());
                com_ptr<IShellItemArray> items;
                if (FAILED(::SHCreateShellItemArrayFromIDLists(static_cast<UINT>(ids.size()), ids.data(), items.put()))) return done;
                auto op = make_operation(owner, FOF_ALLOWUNDO | FOFX_RECYCLEONDELETE | FOFX_ADDUNDORECORD);
                if (!op) return done;
                op->DeleteItems(items.get());
                auto sink = winrt::make_self<RecordingSink>(UndoKind::Recycle, sources);
                perform(op.get(), sink.get());
                return std::move(sink->action);
            }
            default:
            {
                auto op = make_operation(owner, FOF_ALLOWUNDO | FOF_NOCONFIRMMKDIR | FOFX_ADDUNDORECORD);
                if (!op) return done;
                for (auto const& step : action.steps)
                {
                    if (step.from.empty() || !exists(step.from)) continue;
                    auto item = item_at(step.from);
                    if (!item) continue;
                    if (action.kind == UndoKind::Rename)
                    {
                        op->RenameItem(item.get(), leaf(step.to).c_str(), nullptr);
                        continue;
                    }
                    auto destination = item_at(parent_path(step.to));
                    if (!destination) continue;
                    if (action.kind == UndoKind::Move) op->MoveItem(item.get(), destination.get(), leaf(step.to).c_str(), nullptr);
                    else op->CopyItem(item.get(), destination.get(), leaf(step.to).c_str(), nullptr);
                }
                auto sink = winrt::make_self<RecordingSink>(action.kind, sources);
                perform(op.get(), sink.get());
                return std::move(sink->action);
            }
            }
        }
    }

    std::wstring NextUndo()
    {
        auto& state = undo_state();
        std::scoped_lock lock{ state.mutex };
        auto const* next = state.history.next_undo();
        return next && !state.busy ? ::dora::core::describe(*next, false) : std::wstring{};
    }

    std::wstring NextRedo()
    {
        auto& state = undo_state();
        std::scoped_lock lock{ state.mutex };
        auto const* next = state.history.next_redo();
        return next && !state.busy ? ::dora::core::describe(*next, true) : std::wstring{};
    }

    void Undo(HWND owner)
    {
        on_operation_thread([owner] {
            auto& state = undo_state();
            std::optional<UndoAction> action;
            {
                std::scoped_lock lock{ state.mutex };
                if (state.busy) return;
                action = state.history.take_undo();
                if (!action) return;
                state.busy = true;
            }
            const bool reversed = reverse(owner, *action);
            std::scoped_lock lock{ state.mutex };
            state.busy = false;
            if (reversed) state.history.undone(std::move(*action));
        });
    }

    void Redo(HWND owner)
    {
        on_operation_thread([owner] {
            auto& state = undo_state();
            std::optional<UndoAction> action;
            {
                std::scoped_lock lock{ state.mutex };
                if (state.busy) return;
                action = state.history.take_redo();
                if (!action) return;
                state.busy = true;
            }
            auto done = redo(owner, *action);
            std::scoped_lock lock{ state.mutex };
            state.busy = false;
            state.history.redone(std::move(done));
        });
    }
}
