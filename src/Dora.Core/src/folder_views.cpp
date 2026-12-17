#include "dora/core/folder_views.h"

#include <windows.h>

#include <algorithm>
#include <cwchar>
#include <vector>

namespace dora::core
{
    std::wstring FolderViews::key_of(std::wstring_view folder)
    {
        std::wstring key{ folder };
        // "C:\x\" and "C:\x" are the same folder; "C:\" keeps its backslash.
        while (key.size() > 3 && key.back() == L'\\') key.pop_back();
        if (!key.empty()) ::CharUpperBuffW(key.data(), static_cast<DWORD>(key.size()));
        return key;
    }

    std::optional<FolderView> FolderViews::find(std::wstring_view folder) const
    {
        const auto it = m_index.find(key_of(folder));
        if (it == m_index.end()) return std::nullopt;
        return it->second->view;
    }

    void FolderViews::remember(std::wstring_view folder, FolderView const& view)
    {
        if (folder.empty()) return;
        auto key = key_of(folder);
        if (const auto it = m_index.find(key); it != m_index.end())
        {
            m_order.erase(it->second);
            m_index.erase(it);
        }
        m_order.push_back(Entry{ key, std::wstring{ folder }, view });
        m_index.emplace(std::move(key), std::prev(m_order.end()));
        while (m_order.size() > m_limit)
        {
            m_index.erase(m_order.front().key);
            m_order.pop_front();
        }
    }

    bool FolderViews::forget(std::wstring_view folder)
    {
        const auto it = m_index.find(key_of(folder));
        if (it == m_index.end()) return false;
        m_order.erase(it->second);
        m_index.erase(it);
        return true;
    }

    void FolderViews::clear()
    {
        m_order.clear();
        m_index.clear();
    }

    std::wstring FolderViews::save() const
    {
        std::wstring text;
        for (auto const& entry : m_order)
        {
            text += std::to_wstring(entry.view.mode) + L'\t' + std::to_wstring(entry.view.zoom) + L'\t' +
                    std::to_wstring(static_cast<int>(entry.view.sort.key)) + L'\t' + (entry.view.sort.ascending ? L'1' : L'0') + L'\t' +
                    (entry.view.sort.folders_first ? L'1' : L'0') + L'\t' + entry.path + L'\n';
        }
        return text;
    }

    void FolderViews::load(std::wstring_view text)
    {
        clear();
        std::size_t at = 0;
        while (at < text.size())
        {
            auto end = text.find(L'\n', at);
            if (end == std::wstring_view::npos) end = text.size();
            auto line = text.substr(at, end - at);
            at = end + 1;
            if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);

            std::vector<std::wstring_view> fields;
            std::size_t from = 0;
            for (int i = 0; i < 5; ++i)
            {
                const auto tab = line.find(L'\t', from);
                if (tab == std::wstring_view::npos) break;
                fields.push_back(line.substr(from, tab - from));
                from = tab + 1;
            }
            if (fields.size() != 5 || from >= line.size()) continue;
            auto number = [](std::wstring_view s, int& out) {
                if (s.empty() || s.size() > 6) return false;
                int value = 0;
                for (auto c : s)
                {
                    if (c < L'0' || c > L'9') return false;
                    value = value * 10 + (c - L'0');
                }
                out = value;
                return true;
            };
            int mode = 0, zoom = 0, key = 0;
            if (!number(fields[0], mode) || !number(fields[1], zoom) || !number(fields[2], key)) continue;
            if (mode > 2 || zoom < 10 || zoom > 1000 || key > static_cast<int>(SortKey::Attributes)) continue;
            FolderView view;
            view.mode = mode;
            view.zoom = zoom;
            view.sort.key = static_cast<SortKey>(key);
            view.sort.ascending = fields[3] == L"1";
            view.sort.folders_first = fields[4] == L"1";
            remember(line.substr(from), view);
        }
    }

    bool FolderViews::save_file(std::wstring const& file) const
    {
        const auto text = save();
        std::string bytes;
        if (!text.empty())
        {
            const int size = ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            bytes.resize(static_cast<std::size_t>(size));
            ::WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), bytes.data(), size, nullptr, nullptr);
        }
        const auto temp = file + L".tmp";
        HANDLE h = ::CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const bool ok = ::WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) && written == bytes.size();
        ::CloseHandle(h);
        if (!ok) return false;
        return ::MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING) != FALSE;
    }

    bool FolderViews::load_file(std::wstring const& file)
    {
        HANDLE h = ::CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        std::string bytes;
        bool ok = ::GetFileSizeEx(h, &size) && size.QuadPart < (64ll << 20);
        if (ok)
        {
            bytes.resize(static_cast<std::size_t>(size.QuadPart));
            DWORD read = 0;
            ok = bytes.empty() || (::ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr) && read == bytes.size());
        }
        ::CloseHandle(h);
        if (!ok) return false;
        std::wstring text;
        if (!bytes.empty())
        {
            const int count = ::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
            text.resize(static_cast<std::size_t>(count));
            ::MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), text.data(), count);
        }
        load(text);
        return true;
    }
}
