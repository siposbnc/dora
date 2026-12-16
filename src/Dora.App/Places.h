#pragma once

#include "dora/core/file_entry.h"

#include <cstdint>
#include <memory>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// Locations that are not plain folders: This PC, the Recycle Bin, the network, a server's shares.
// They are listed through the shell, so their rows carry a shell identity (an ID list) next to
// the usual FileEntry: FileEntry::tag is a 1-based index into Listing::items.
namespace dora::app::places
{
    enum class Kind
    {
        None,       // a normal folder
        ThisPC,     // drives
        RecycleBin, // deleted items (restore, delete, empty)
        Network,    // computers on the network
        Server,     // "\\server": its shared folders
    };

    inline constexpr wchar_t this_pc[] = L"shell:MyComputerFolder";
    inline constexpr wchar_t recycle_bin[] = L"shell:RecycleBinFolder";
    inline constexpr wchar_t network[] = L"shell:NetworkPlacesFolder";

    Kind kind_of(std::wstring_view path) noexcept;
    inline bool is_virtual(std::wstring_view path) noexcept { return kind_of(path) != Kind::None; }
    std::wstring title_of(std::wstring_view path); // "This PC", "Recycle Bin", "Network", "server"

    using IdList = std::vector<std::uint8_t>; // an absolute ITEMIDLIST, copied (safe across threads)

    struct Item
    {
        IdList id;
        std::wstring target; // where opening it goes: "C:\", "\\server", "\\server\share"; empty = no folder
        std::wstring note;   // shown after the name: "126 GB free of 931 GB", "from D:\Work"
    };
    using Items = std::vector<Item>;

    struct Listing
    {
        std::vector<core::FileEntry> entries;
        std::shared_ptr<const Items> items;
        std::uint32_t error = 0;
    };

    // Background thread. May take a while (network); checks `stop`.
    Listing list(std::wstring const& path, std::stop_token stop);

    // What a typed "shell:Downloads" / "shell:RecycleBinFolder" / "::{GUID}" means for Dora:
    // a file-system folder, one of the places above, or empty when Dora cannot show it.
    std::wstring resolve_shell_path(std::wstring const& typed);
}
