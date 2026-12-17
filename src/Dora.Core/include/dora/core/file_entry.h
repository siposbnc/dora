#pragma once

#include <cstdint>
#include <string>

namespace dora::core
{
    // One item in a directory listing. Plain data: no WinRT, no COM, cheap to sort and copy.
    struct FileEntry
    {
        std::wstring name;
        std::uint64_t size = 0;           // bytes; 0 for directories
        std::int64_t last_write = 0;      // FILETIME as 100 ns ticks since 1601-01-01 (UTC)
        std::int64_t creation = 0;        // same unit as last_write
        std::uint32_t attributes = 0;     // FILE_ATTRIBUTE_* flags
        std::uint32_t tag = 0;            // places that are not folders (Recycle Bin...): 1-based index of
                                          // the item's shell identity; 0 for ordinary files (fits in padding)
        bool sized = false;               // a directory whose `size` has been measured (folder sizes)

        [[nodiscard]] bool is_directory() const noexcept { return (attributes & 0x10u) != 0; }   // FILE_ATTRIBUTE_DIRECTORY
        [[nodiscard]] bool is_hidden() const noexcept { return (attributes & 0x2u) != 0; }       // FILE_ATTRIBUTE_HIDDEN
        [[nodiscard]] bool is_system() const noexcept { return (attributes & 0x4u) != 0; }       // FILE_ATTRIBUTE_SYSTEM
        [[nodiscard]] bool is_reparse_point() const noexcept { return (attributes & 0x400u) != 0; } // FILE_ATTRIBUTE_REPARSE_POINT
        // Cloud placeholder whose content is not on disk (OneDrive "online-only").
        [[nodiscard]] bool is_online_only() const noexcept
        {
            constexpr std::uint32_t recall_on_data_access = 0x400000u; // FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
            constexpr std::uint32_t recall_on_open = 0x40000u;         // FILE_ATTRIBUTE_RECALL_ON_OPEN
            return (attributes & (recall_on_data_access | recall_on_open)) != 0;
        }
    };
}
