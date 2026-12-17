#pragma once

#include "dora/core/enumerate.h"

#include <cstdint>
#include <stop_token>
#include <string>

// Searching the text inside files through the Windows Search index (the "Contents" chip).
// Only what Windows has indexed can be found; there is no slow fallback that reads every file.
namespace dora::app::content_search
{
    // EnumerateResult::error values of their own (bit 29: application-defined codes).
    constexpr std::uint32_t error_not_indexed = 0x2000'0001; // the folder is outside Windows Search's locations
    constexpr std::uint32_t error_no_service = 0x2000'0002;  // Windows Search is turned off or not answering

    // Files below `root` whose contents match `query` (Windows Search's query syntax: words,
    // "quoted phrases", OR...). Entries are named by their path relative to `root`, as in a
    // subfolder search, and come in batches. Background thread (it initialises COM itself);
    // checks `stop` between batches.
    ::dora::core::EnumerateResult Run(std::wstring const& root, std::wstring const& query, bool include_hidden, bool include_system,
                                      std::stop_token stop, ::dora::core::EntryBatchCallback const& on_batch);
}
