#include "pch.h"
#include "Places.h"

#include "dora/core/format.h"

#include <shlobj.h>
#include <shobjidl.h>
#include <lm.h>

#include <cstdio>

using winrt::com_ptr;

namespace dora::app::places
{
    namespace
    {
        constexpr std::uint32_t directory_attribute = FILE_ATTRIBUTE_DIRECTORY;

        bool equals(std::wstring_view a, std::wstring_view b) noexcept
        {
            return ::CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) ==
                   CSTR_EQUAL;
        }

        IdList copy_id(PCIDLIST_ABSOLUTE pidl)
        {
            if (!pidl) return {};
            const auto size = ::ILGetSize(pidl);
            auto bytes = reinterpret_cast<std::uint8_t const*>(pidl);
            return IdList(bytes, bytes + size);
        }

        IdList id_of(IShellItem* item)
        {
            PIDLIST_ABSOLUTE pidl = nullptr;
            if (FAILED(::SHGetIDListFromObject(item, &pidl))) return {};
            auto copy = copy_id(pidl);
            ::CoTaskMemFree(pidl);
            return copy;
        }

        std::wstring display_name(IShellItem* item, SIGDN kind)
        {
            PWSTR raw = nullptr;
            if (FAILED(item->GetDisplayName(kind, &raw))) return {};
            std::wstring s{ raw };
            ::CoTaskMemFree(raw);
            return s;
        }

        // COM for this thread pool thread while listing.
        struct ComScope
        {
            HRESULT hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            ~ComScope()
            {
                if (SUCCEEDED(hr)) ::CoUninitialize();
            }
        };

        Listing list_this_pc(std::stop_token stop)
        {
            Listing out;
            auto items = std::make_shared<Items>();
            wchar_t buffer[512]{};
            if (!::GetLogicalDriveStringsW(static_cast<DWORD>(std::size(buffer)), buffer)) return out;
            for (wchar_t const* root = buffer; *root && !stop.stop_requested(); root += std::wcslen(root) + 1)
            {
                const std::wstring path = root;
                const UINT type = ::GetDriveTypeW(root);
                std::wstring kind;
                switch (type)
                {
                case DRIVE_FIXED: kind = L"Local disk"; break;
                case DRIVE_REMOVABLE: kind = L"Removable"; break;
                case DRIVE_REMOTE: kind = L"Network drive"; break;
                case DRIVE_CDROM: kind = L"CD/DVD"; break;
                default: kind = L"Drive"; break;
                }
                // Label and space only for local drives: asking a network or empty optical drive can hang.
                if (type == DRIVE_FIXED || type == DRIVE_REMOVABLE)
                {
                    wchar_t label[MAX_PATH + 1]{};
                    if (::GetVolumeInformationW(root, label, static_cast<DWORD>(std::size(label)), nullptr, nullptr, nullptr, nullptr, 0) &&
                        label[0])
                        kind = label;
                    ULARGE_INTEGER free_bytes{}, total{};
                    if (::GetDiskFreeSpaceExW(root, &free_bytes, &total, nullptr))
                        kind += L"  ·  " + core::format_size(free_bytes.QuadPart) + L" free of " + core::format_size(total.QuadPart);
                }
                else if (type == DRIVE_REMOTE)
                {
                    wchar_t remote[MAX_PATH]{};
                    DWORD length = static_cast<DWORD>(std::size(remote));
                    const std::wstring letter = path.substr(0, 2);
                    if (::WNetGetConnectionW(letter.c_str(), remote, &length) == NO_ERROR) kind += L"  ·  " + std::wstring{ remote };
                }

                Item item;
                item.target = path;
                item.note = L"   " + kind;
                PIDLIST_ABSOLUTE pidl = nullptr;
                if (SUCCEEDED(::SHParseDisplayName(root, nullptr, &pidl, 0, nullptr)))
                {
                    item.id = copy_id(pidl);
                    ::CoTaskMemFree(pidl);
                }
                items->push_back(std::move(item));

                core::FileEntry e;
                e.name = path.substr(0, 2); // "C:"
                e.attributes = directory_attribute;
                e.tag = static_cast<std::uint32_t>(items->size());
                out.entries.push_back(std::move(e));
            }
            out.items = std::move(items);
            return out;
        }

        // $I file next to a deleted item's $R file: original path, size, time of deletion.
        bool read_recycle_info(std::wstring const& r_path, std::wstring& original, std::uint64_t& size, std::int64_t& deleted)
        {
            const auto slash = r_path.find_last_of(L'\\');
            if (slash == std::wstring::npos || r_path.size() < slash + 3 || r_path[slash + 1] != L'$') return false;
            std::wstring i_path = r_path;
            i_path[slash + 2] = L'I';
            FILE* f = _wfsopen(i_path.c_str(), L"rb", _SH_DENYNO);
            if (!f) return false;
            std::int64_t header[3]{};
            bool ok = std::fread(header, sizeof(header), 1, f) == 1;
            if (ok)
            {
                size = static_cast<std::uint64_t>(header[1]);
                deleted = header[2];
                if (header[0] == 2)
                {
                    std::int32_t length = 0;
                    ok = std::fread(&length, sizeof(length), 1, f) == 1 && length > 0 && length < 32768;
                    if (ok)
                    {
                        original.resize(static_cast<std::size_t>(length));
                        ok = std::fread(original.data(), sizeof(wchar_t), original.size(), f) == original.size();
                    }
                }
                else
                {
                    original.resize(MAX_PATH);
                    ok = std::fread(original.data(), sizeof(wchar_t), MAX_PATH, f) == MAX_PATH;
                }
                if (ok) original.resize(std::wcslen(original.c_str()));
            }
            std::fclose(f);
            return ok && !original.empty();
        }

        Listing list_recycle_bin(std::stop_token stop)
        {
            Listing out;
            auto items = std::make_shared<Items>();
            com_ptr<IShellItem> bin;
            if (FAILED(::SHGetKnownFolderItem(FOLDERID_RecycleBinFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(bin.put()))))
            {
                out.error = ERROR_PATH_NOT_FOUND;
                return out;
            }
            com_ptr<IEnumShellItems> children;
            if (FAILED(bin->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(children.put())))) return out; // empty bin
            com_ptr<IShellItem> child;
            while (!stop.stop_requested() && children->Next(1, child.put(), nullptr) == S_OK)
            {
                core::FileEntry e;
                Item item;
                item.id = id_of(child.get());
                const std::wstring r_path = display_name(child.get(), SIGDN_FILESYSPATH);
                std::wstring original;
                std::uint64_t size = 0;
                std::int64_t deleted = 0;
                if (!r_path.empty() && read_recycle_info(r_path, original, size, deleted))
                {
                    const auto slash = original.find_last_of(L'\\');
                    e.name = slash == std::wstring::npos ? original : original.substr(slash + 1);
                    if (slash != std::wstring::npos) item.note = L"   from " + original.substr(0, slash == 2 ? 3 : slash);
                    e.size = size;
                    e.last_write = deleted; // the "Modified" column shows when it was deleted
                }
                else e.name = display_name(child.get(), SIGDN_NORMALDISPLAY);
                if (!r_path.empty())
                {
                    const DWORD attributes = ::GetFileAttributesW(r_path.c_str());
                    if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) e.attributes = directory_attribute;
                }
                if (e.attributes & directory_attribute) e.size = 0;
                items->push_back(std::move(item));
                e.tag = static_cast<std::uint32_t>(items->size());
                out.entries.push_back(std::move(e));
                child = nullptr;
            }
            out.items = std::move(items);
            return out;
        }

        Listing list_network(std::stop_token stop)
        {
            Listing out;
            auto items = std::make_shared<Items>();
            com_ptr<IShellItem> network_folder;
            if (FAILED(::SHGetKnownFolderItem(FOLDERID_NetworkFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(network_folder.put()))))
            {
                out.error = ERROR_PATH_NOT_FOUND;
                return out;
            }
            com_ptr<IEnumShellItems> children;
            if (FAILED(network_folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(children.put()))))
            {
                out.items = std::move(items);
                return out;
            }
            com_ptr<IShellItem> child;
            while (!stop.stop_requested() && children->Next(1, child.put(), nullptr) == S_OK)
            {
                core::FileEntry e;
                Item item;
                item.id = id_of(child.get());
                e.name = display_name(child.get(), SIGDN_NORMALDISPLAY);
                const auto parsing = display_name(child.get(), SIGDN_DESKTOPABSOLUTEPARSING);
                if (parsing.starts_with(L"\\\\"))
                {
                    item.target = parsing; // a computer: its shares
                    e.attributes = directory_attribute;
                }
                else item.note = L"   device"; // media servers, printers...: opened by Windows
                items->push_back(std::move(item));
                e.tag = static_cast<std::uint32_t>(items->size());
                out.entries.push_back(std::move(e));
                child = nullptr;
            }
            out.items = std::move(items);
            return out;
        }

        Listing list_shares(std::wstring const& server, std::stop_token)
        {
            Listing out;
            auto items = std::make_shared<Items>();
            SHARE_INFO_1* shares = nullptr;
            DWORD read = 0, total = 0;
            const auto status = ::NetShareEnum(const_cast<LPWSTR>(server.c_str()), 1, reinterpret_cast<LPBYTE*>(&shares),
                                               MAX_PREFERRED_LENGTH, &read, &total, nullptr);
            if (status != NERR_Success && status != ERROR_MORE_DATA)
            {
                out.error = status;
                return out;
            }
            for (DWORD i = 0; i < read; ++i)
            {
                // Folders only; admin shares (C$, ADMIN$, IPC$) are hidden, as in Explorer.
                if ((shares[i].shi1_type & STYPE_MASK) != STYPE_DISKTREE || (shares[i].shi1_type & STYPE_SPECIAL)) continue;
                core::FileEntry e;
                e.name = shares[i].shi1_netname;
                e.attributes = directory_attribute;
                Item item;
                item.target = server + L"\\" + e.name;
                if (shares[i].shi1_remark && shares[i].shi1_remark[0]) item.note = L"   " + std::wstring{ shares[i].shi1_remark };
                items->push_back(std::move(item));
                e.tag = static_cast<std::uint32_t>(items->size());
                out.entries.push_back(std::move(e));
            }
            ::NetApiBufferFree(shares);
            out.items = std::move(items);
            return out;
        }
    }

    Kind kind_of(std::wstring_view path) noexcept
    {
        if (equals(path, this_pc)) return Kind::ThisPC;
        if (equals(path, recycle_bin)) return Kind::RecycleBin;
        if (equals(path, network)) return Kind::Network;
        // "\\server" alone (no share): its shares.
        if (path.size() > 2 && path.starts_with(L"\\\\") && path.find(L'\\', 2) == std::wstring_view::npos) return Kind::Server;
        return Kind::None;
    }

    std::wstring title_of(std::wstring_view path)
    {
        switch (kind_of(path))
        {
        case Kind::ThisPC: return L"This PC";
        case Kind::RecycleBin: return L"Recycle Bin";
        case Kind::Network: return L"Network";
        case Kind::Server: return std::wstring{ path.substr(2) };
        default: return std::wstring{ path };
        }
    }

    Listing list(std::wstring const& path, std::stop_token stop)
    {
        ComScope com;
        switch (kind_of(path))
        {
        case Kind::ThisPC: return list_this_pc(stop);
        case Kind::RecycleBin: return list_recycle_bin(stop);
        case Kind::Network: return list_network(stop);
        case Kind::Server: return list_shares(path, stop);
        default: return {};
        }
    }

    std::wstring resolve_shell_path(std::wstring const& typed)
    {
        if (is_virtual(typed)) return typed;
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(::SHParseDisplayName(typed.c_str(), nullptr, &pidl, 0, nullptr))) return {};
        std::wstring result;
        wchar_t path[MAX_PATH * 4]{};
        if (::SHGetPathFromIDListEx(pidl, path, static_cast<DWORD>(std::size(path)), GPFIDL_DEFAULT)) result = path;
        else
        {
            // Not a file-system folder: one of the places Dora shows itself?
            auto matches = [&](REFKNOWNFOLDERID id) {
                PIDLIST_ABSOLUTE known = nullptr;
                if (FAILED(::SHGetKnownFolderIDList(id, 0, nullptr, &known))) return false;
                const bool same = ::ILIsEqual(pidl, known);
                ::CoTaskMemFree(known);
                return same;
            };
            if (matches(FOLDERID_ComputerFolder)) result = this_pc;
            else if (matches(FOLDERID_RecycleBinFolder)) result = recycle_bin;
            else if (matches(FOLDERID_NetworkFolder)) result = network;
        }
        ::CoTaskMemFree(pidl);
        return result;
    }
}
