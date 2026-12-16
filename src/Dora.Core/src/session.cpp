#include "dora/core/session.h"

#include <windows.h>

#include <algorithm>
#include <string>
#include <vector>

namespace dora::core
{
    namespace
    {
        constexpr std::wstring_view header = L"dora-session\t1";

        std::wstring_view key_name(SortKey key) noexcept
        {
            switch (key)
            {
            case SortKey::Modified: return L"modified";
            case SortKey::Size: return L"size";
            case SortKey::Type: return L"type";
            case SortKey::Created: return L"created";
            case SortKey::Attributes: return L"attributes";
            case SortKey::Name: break;
            }
            return L"name";
        }

        SortKey key_from(std::wstring_view s) noexcept
        {
            if (s == L"modified") return SortKey::Modified;
            if (s == L"size") return SortKey::Size;
            if (s == L"type") return SortKey::Type;
            if (s == L"created") return SortKey::Created;
            if (s == L"attributes") return SortKey::Attributes;
            return SortKey::Name;
        }

        std::vector<std::wstring_view> split(std::wstring_view line, wchar_t sep, std::size_t max_parts)
        {
            std::vector<std::wstring_view> parts;
            while (parts.size() + 1 < max_parts)
            {
                const auto pos = line.find(sep);
                if (pos == std::wstring_view::npos) break;
                parts.push_back(line.substr(0, pos));
                line.remove_prefix(pos + 1);
            }
            parts.push_back(line); // the last part keeps any remaining separators
            return parts;
        }

        std::string to_utf8(std::wstring_view w)
        {
            if (w.empty()) return {};
            const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
            std::string s(static_cast<std::size_t>(n), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
            return s;
        }

        std::wstring from_utf8(std::string_view s)
        {
            if (s.empty()) return {};
            const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
            std::wstring w(static_cast<std::size_t>(n), L'\0');
            ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
            return w;
        }
    }

    std::wstring serialize_session(const Session& session)
    {
        std::wstring out{ header };
        out += L"\nactive\t" + std::to_wstring(session.active) + L"\n";
        for (const auto& tab : session.tabs)
        {
            out += L"tab\t";
            out += key_name(tab.sort.key);
            out += tab.sort.ascending ? L"\tasc\t" : L"\tdesc\t";
            out += tab.path;
            out += L"\n";
        }
        // Splits (newer lines; older versions ignore them and open every tab in one split).
        if (!session.layout.empty())
        {
            out += L"layout\t" + session.layout + L"\n";
            out += L"panes";
            for (const auto& tab : session.tabs) out += L"\t" + std::to_wstring(tab.pane);
            out += L"\n";
            out += L"panetabs";
            for (auto index : session.pane_tabs) out += L"\t" + std::to_wstring(index);
            out += L"\n";
        }
        return out;
    }

    std::optional<Session> parse_session(std::wstring_view text)
    {
        if (!text.starts_with(header)) return std::nullopt;

        Session session;
        std::size_t active = 0;
        std::vector<std::uint32_t> panes;
        auto numbers = [](std::wstring_view rest) {
            std::vector<std::size_t> out;
            while (!rest.empty())
            {
                const auto tab = rest.find(L'\t');
                const auto part = rest.substr(0, tab);
                if (!part.empty()) out.push_back(static_cast<std::size_t>(std::wcstoull(std::wstring{ part }.c_str(), nullptr, 10)));
                if (tab == std::wstring_view::npos) break;
                rest.remove_prefix(tab + 1);
            }
            return out;
        };
        while (!text.empty())
        {
            auto end = text.find(L'\n');
            auto line = text.substr(0, end);
            text.remove_prefix(end == std::wstring_view::npos ? text.size() : end + 1);
            if (!line.empty() && line.back() == L'\r') line.remove_suffix(1);

            if (line.starts_with(L"layout\t"))
            {
                session.layout.assign(line.substr(7));
                continue;
            }
            if (line.starts_with(L"panes\t"))
            {
                for (auto n : numbers(line.substr(6))) panes.push_back(static_cast<std::uint32_t>(n));
                continue;
            }
            if (line.starts_with(L"panetabs\t"))
            {
                session.pane_tabs = numbers(line.substr(9));
                continue;
            }
            const auto parts = split(line, L'\t', 4);
            if (parts[0] == L"active" && parts.size() >= 2)
            {
                active = static_cast<std::size_t>(std::wcstoull(std::wstring{ parts[1] }.c_str(), nullptr, 10));
            }
            else if (parts[0] == L"tab" && parts.size() == 4 && !parts[3].empty())
            {
                SessionTab tab;
                tab.sort.key = key_from(parts[1]);
                tab.sort.ascending = parts[2] != L"desc";
                tab.path.assign(parts[3]);
                session.tabs.push_back(std::move(tab));
            }
        }
        session.active = session.tabs.empty() ? 0 : std::min(active, session.tabs.size() - 1);
        if (!session.layout.empty() && panes.size() == session.tabs.size())
        {
            for (std::size_t i = 0; i < panes.size(); ++i) session.tabs[i].pane = panes[i];
            std::erase_if(session.pane_tabs, [&](std::size_t i) { return i >= session.tabs.size(); });
        }
        else
        {
            session.layout.clear(); // incomplete split information: everything in one split
            session.pane_tabs.clear();
        }
        return session;
    }

    bool save_session_file(const std::wstring& file, const Session& session)
    {
        const std::string bytes = to_utf8(serialize_session(session));
        const std::wstring temp = file + L".tmp";

        HANDLE h = ::CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        const bool ok = ::WriteFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr) &&
                        written == bytes.size() && ::FlushFileBuffers(h);
        ::CloseHandle(h);
        if (!ok)
        {
            ::DeleteFileW(temp.c_str());
            return false;
        }
        return ::MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    }

    std::optional<Session> load_session_file(const std::wstring& file)
    {
        HANDLE h = ::CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return std::nullopt;
        LARGE_INTEGER size{};
        std::string bytes;
        if (::GetFileSizeEx(h, &size) && size.QuadPart > 0 && size.QuadPart < 4 * 1024 * 1024)
        {
            bytes.resize(static_cast<std::size_t>(size.QuadPart));
            DWORD read = 0;
            if (!::ReadFile(h, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) bytes.clear();
            bytes.resize(read);
        }
        ::CloseHandle(h);
        return parse_session(from_utf8(bytes));
    }
}
