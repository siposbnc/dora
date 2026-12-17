#pragma once

#include <optional>
#include <string>
#include <string_view>

namespace dora::core
{
    // Text for a Windows Search SQL restriction that limits a query to `folder` and everything
    // below it: "AND SCOPE='file:C:/Users/x/Docs'" (forward slashes, quotes doubled).
    std::wstring windows_search_scope(std::wstring_view folder);

    // The name a search result gets in the list: its path relative to `root`
    // ("sub\\file.txt"), when `path` is below `root` (compared case-insensitively).
    std::optional<std::wstring> relative_to(std::wstring_view root, std::wstring_view path);
}
