#include "dora/core/windows_search.h"

#include <windows.h>

namespace dora::core
{
    std::wstring windows_search_scope(std::wstring_view folder)
    {
        std::wstring url = L"file:";
        for (wchar_t c : folder)
        {
            if (c == L'\\') url.push_back(L'/');
            else if (c == L'\'') url += L"''";
            else url.push_back(c);
        }
        while (url.size() > 5 && url.back() == L'/' && url[url.size() - 2] != L':') url.pop_back(); // "C:/" stays
        return L"AND SCOPE='" + url + L"'";
    }

    std::optional<std::wstring> relative_to(std::wstring_view root, std::wstring_view path)
    {
        while (!root.empty() && root.back() == L'\\') root.remove_suffix(1);
        if (path.size() <= root.size() + 1 || path[root.size()] != L'\\') return std::nullopt;
        if (::CompareStringOrdinal(root.data(), static_cast<int>(root.size()), path.data(), static_cast<int>(root.size()), TRUE) != CSTR_EQUAL)
            return std::nullopt;
        return std::wstring{ path.substr(root.size() + 1) };
    }
}
