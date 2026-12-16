#include "dora/core/sort.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <numeric>
#include <string>
#include <vector>

namespace dora::core
{
    namespace
    {
        // Same flags StrCmpLogicalW uses: case-insensitive, digit runs compared as numbers.
        constexpr DWORD natural_flags = NORM_IGNORECASE | SORT_DIGITSASNUMBERS;

        // A binary sort key: comparing two keys with memcmp gives the same order as
        // CompareStringEx with the same flags, but costs a fraction of it. Computing keys
        // once per entry makes sorting 100k names cheap.
        std::string make_sort_key(std::wstring_view text)
        {
            if (text.empty()) return {};
            const int len = static_cast<int>(text.size());
            const int needed = ::LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_SORTKEY | natural_flags, text.data(),
                                               len, nullptr, 0, nullptr, nullptr, 0);
            if (needed <= 0) return {};
            std::string key(static_cast<std::size_t>(needed), '\0');
            ::LCMapStringEx(LOCALE_NAME_USER_DEFAULT, LCMAP_SORTKEY | natural_flags, text.data(), len,
                            reinterpret_cast<LPWSTR>(key.data()), needed, nullptr, nullptr, 0);
            if (!key.empty() && key.back() == '\0') key.pop_back(); // drop terminator
            return key;
        }

        int compare_keys(const std::string& a, const std::string& b) noexcept
        {
            const std::size_t n = std::min(a.size(), b.size());
            const int c = n ? std::memcmp(a.data(), b.data(), n) : 0;
            if (c != 0) return c < 0 ? -1 : 1;
            if (a.size() == b.size()) return 0;
            return a.size() < b.size() ? -1 : 1;
        }

        template <typename T>
        int three_way(T a, T b) noexcept
        {
            return a < b ? -1 : (b < a ? 1 : 0);
        }
    }

    int natural_compare(std::wstring_view a, std::wstring_view b) noexcept
    {
        const int r = ::CompareStringEx(LOCALE_NAME_USER_DEFAULT, natural_flags, a.data(), static_cast<int>(a.size()),
                                        b.data(), static_cast<int>(b.size()), nullptr, nullptr, 0);
        return r == CSTR_LESS_THAN ? -1 : (r == CSTR_GREATER_THAN ? 1 : 0);
    }

    std::wstring_view extension_of(std::wstring_view name) noexcept
    {
        const auto dot = name.find_last_of(L'.');
        if (dot == std::wstring_view::npos || dot == 0) return {};
        return name.substr(dot);
    }

    void sort_entries(std::span<FileEntry> entries, const SortOrder& order)
    {
        const std::size_t n = entries.size();
        if (n < 2) return;

        std::vector<std::string> name_keys(n);
        std::vector<std::string> ext_keys;
        for (std::size_t i = 0; i < n; ++i) name_keys[i] = make_sort_key(entries[i].name);
        if (order.key == SortKey::Type)
        {
            ext_keys.resize(n);
            for (std::size_t i = 0; i < n; ++i)
            {
                if (!entries[i].is_directory()) ext_keys[i] = make_sort_key(extension_of(entries[i].name));
            }
        }

        std::vector<std::size_t> index(n);
        std::iota(index.begin(), index.end(), std::size_t{ 0 });

        const int direction = order.ascending ? 1 : -1;
        auto less = [&](std::size_t l, std::size_t r) {
            const FileEntry& a = entries[l];
            const FileEntry& b = entries[r];
            if (order.folders_first && a.is_directory() != b.is_directory()) return a.is_directory();

            int c = 0;
            switch (order.key)
            {
            case SortKey::Name: return compare_keys(name_keys[l], name_keys[r]) * direction < 0;
            case SortKey::Modified: c = three_way(a.last_write, b.last_write); break;
            case SortKey::Size: c = three_way(a.size, b.size); break;
            case SortKey::Type: c = compare_keys(ext_keys[l], ext_keys[r]); break;
            case SortKey::Created: c = three_way(a.creation, b.creation); break;
            case SortKey::Attributes: c = three_way(a.attributes, b.attributes); break;
            }
            if (c != 0) return c * direction < 0;
            // Ties on the chosen column are always listed A to Z, whatever the direction.
            return compare_keys(name_keys[l], name_keys[r]) < 0;
        };
        std::stable_sort(index.begin(), index.end(), less);

        std::vector<FileEntry> sorted;
        sorted.reserve(n);
        for (std::size_t i : index) sorted.push_back(std::move(entries[i]));
        std::move(sorted.begin(), sorted.end(), entries.begin());
    }
}
