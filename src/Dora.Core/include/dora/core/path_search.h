#pragma once

#include <cstddef>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

namespace dora::core
{
    struct PathSuggestion
    {
        std::wstring path;
        int score = 0; // higher is better
    };

    // Lists the names of the sub-folders of a folder (not files). Injected so the search can be
    // tested without a disk, and so the app can cache listings while someone types.
    using ListFolders = std::function<std::vector<std::wstring>(std::wstring const& folder)>;

    // Folder suggestions for what someone types in the address box.
    //
    // Two kinds of input:
    //  * A path ("D:\Pro", "C:\Users\me\", "\\nas\media\Mov"): the last part is matched against
    //    the folders inside the part before it. Matches anywhere in the name, not only at the start.
    //  * Fragments ("d de dor", "d files cabal"): words separated by spaces, each narrowing one
    //    level deeper. A first word of one letter is that drive ("d" -> D:\); otherwise the search
    //    starts from `start_points` (e.g. the current folder and the drives). A word may also
    //    narrow the folder already matched, so "d program files" finds "D:\Program Files".
    //
    // Ranking per word: start of the name > start of a word inside it > anywhere; shorter names
    // first on ties. Case-insensitive. Checks `stop` between folder listings.
    std::vector<PathSuggestion> suggest_paths(std::wstring_view query, std::vector<std::wstring> const& start_points,
                                              ListFolders const& list_folders, std::stop_token stop = {},
                                              std::size_t max_results = 10);

    // True if the text looks like a path rather than fragments (has a separator or a drive colon).
    bool looks_like_path(std::wstring_view text) noexcept;
}
