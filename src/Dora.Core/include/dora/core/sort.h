#pragma once

#include "dora/core/file_entry.h"

#include <span>
#include <string_view>

namespace dora::core
{
    enum class SortKey
    {
        Name,
        Modified,
        Size,
        Type,       // by extension, then name
        Created,
        Attributes, // by the FILE_ATTRIBUTE_* bits
    };

    struct SortOrder
    {
        SortKey key = SortKey::Name;
        bool ascending = true;
        bool folders_first = true;
    };

    // Explorer-compatible "natural" comparison: digits compare as numbers
    // ("file2" < "file10"), case-insensitive. Same results as StrCmpLogicalW.
    int natural_compare(std::wstring_view a, std::wstring_view b) noexcept;

    // Extension including the dot ("report.docx" -> ".docx"); empty for none or dotfiles.
    std::wstring_view extension_of(std::wstring_view name) noexcept;

    // Stable sort. Folders stay first regardless of direction when folders_first is set.
    void sort_entries(std::span<FileEntry> entries, const SortOrder& order);
}
