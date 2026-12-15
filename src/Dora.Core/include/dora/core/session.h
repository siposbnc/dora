#pragma once

#include "dora/core/sort.h"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace dora::core
{
    struct SessionTab
    {
        std::wstring path;
        SortOrder sort{};
    };

    // What is restored at start-up (and after a crash): the open tabs, in order.
    struct Session
    {
        std::vector<SessionTab> tabs;
        std::size_t active = 0;
    };

    // Plain, line-based text; tab-separated. Windows paths cannot contain tabs or newlines,
    // so no escaping is needed. Unknown lines are ignored (forward compatible).
    std::wstring serialize_session(const Session& session);
    std::optional<Session> parse_session(std::wstring_view text);

    // Writes atomically: a crash or power cut leaves either the old or the new file, never half.
    bool save_session_file(const std::wstring& file, const Session& session);
    std::optional<Session> load_session_file(const std::wstring& file);
}
