#pragma once

#include <cstddef>
#include <optional>
#include <string_view>
#include <vector>

namespace dora::core
{
    struct TextMatch
    {
        int score = 0;                       // higher is better
        std::vector<std::size_t> positions;  // indexes into the text of the letters that matched
    };

    // Does `text` (a command's label) match what someone typed in the command palette? The typed
    // letters must appear in order, case-insensitively; spaces in `query` are ignored ("nt" and
    // "new t" both find "New tab"). A run of letters ranks above scattered ones, and letters at
    // the start of a word above letters inside one. An empty query matches with score 0.
    std::optional<TextMatch> command_match(std::wstring_view text, std::wstring_view query);
}
