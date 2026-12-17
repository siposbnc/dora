#pragma once

#include <cstdint>
#include <stop_token>
#include <string_view>

namespace dora::core
{
    struct FolderSize
    {
        std::uint64_t bytes = 0;   // the files' sizes added up (as the file system reports them)
        std::uint64_t files = 0;
        std::uint64_t folders = 0; // sub-folders, at any depth
        bool partial = false;      // some part could not be read (access denied) or was skipped
        bool cancelled = false;
    };

    // Adds up everything under `folder`, at any depth, hidden and system files included.
    // Links and junctions are counted but not followed (no loops, nothing counted twice through
    // them), and cloud folders whose contents are not on this PC are not opened (that would
    // fetch them). Blocking I/O: call from a background thread. Checks `stop` per folder.
    FolderSize measure_folder(std::wstring_view folder, std::stop_token stop);
}
