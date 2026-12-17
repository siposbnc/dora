#pragma once

#include <string>
#include <string_view>

namespace dora::core
{
    // Windows Terminal's settings.json is "JSON with comments": // and /* */ comments and
    // trailing commas, which a strict JSON parser refuses. Returns the same text with the comments
    // blanked out (line breaks kept) and trailing commas removed. Strings are left untouched.
    std::wstring strip_json_comments(std::wstring_view text);

    // Arguments for wt.exe that open `folder` in a new window, with `profile` (a profile's name or
    // "{guid}") or the default profile when it is empty. A trailing backslash is kept from
    // escaping the closing quote, and semicolons (wt.exe's command separator) are escaped.
    std::wstring terminal_arguments(std::wstring_view folder, std::wstring_view profile = {});
}
