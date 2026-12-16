#pragma once

#include "dora/core/enumerate.h"

#include <cstddef>
#include <functional>
#include <stop_token>
#include <string_view>

namespace dora::core
{
    // Does `name` match what someone typed in the search box?
    // With * or ? it is a wildcard pattern over the whole name ("*.log", "IMG_20??.jpg");
    // otherwise a case-insensitive "contains" ("report" matches "Q4 Report final.docx").
    bool name_matches(std::wstring_view name, std::wstring_view pattern);

    struct SearchOptions
    {
        bool include_hidden = false;
        bool include_system = false;
        std::size_t max_results = 100'000;
    };

    // Searches `root` and everything below it for names matching `pattern`.
    // Results stream to `on_batch` as they are found; each entry's `name` is its path relative
    // to `root` ("sub\\deeper\\file.txt"), so root + "\\" + name is the full path.
    // Links and junctions are listed but not followed (no loops, no surprise trips to other
    // drives). `progress` gets the number of folders looked at so far. Checks `stop` often.
    EnumerateResult search_tree(std::wstring_view root, std::wstring_view pattern, SearchOptions const& options,
                                std::stop_token stop, EntryBatchCallback const& on_batch,
                                std::function<void(std::size_t folders_scanned)> const& progress = {});
}
