#pragma once

#include "dora/core/folder_size.h"

#include <chrono>
#include <functional>
#include <optional>
#include <stop_token>
#include <string>
#include <utility>
#include <vector>

// Folder sizes for the list's Size column (and the details panel): measured in the background,
// one folder after another at low I/O priority, and remembered for a while.
namespace dora::app::folder_sizes
{
    struct Known
    {
        ::dora::core::FolderSize size;
        std::chrono::steady_clock::time_point measured{};
    };

    // Measured before (any thread). Full path.
    std::optional<Known> Cached(std::wstring const& path);

    // Measured recently enough to show without measuring again.
    bool Fresh(Known const& known);

    // Folders on this PC's own drives (fixed, removable). Not network shares, mapped drives or
    // virtual places: measuring those would load the network.
    bool Measurable(std::wstring const& folder);

    using Results = std::vector<std::pair<std::wstring, ::dora::core::FolderSize>>; // full path, size

    // Measures `paths` in order on a background thread of its own (low I/O priority). `report`
    // runs on that thread: with what was measured since the last call, about four times a
    // second, and a last time with done = true (not after a stop).
    void Measure(std::vector<std::wstring> paths, std::stop_token stop, std::function<void(Results, bool done)> report);
}
