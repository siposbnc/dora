#pragma once

#include "dora/core/sort.h"

#include <cstddef>
#include <cstdint>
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
        std::uint32_t pane = 0; // the split it is in (an id of Session::layout)
    };

    // What is restored at start-up (and after a crash): the open tabs, in order.
    struct Session
    {
        std::vector<SessionTab> tabs;
        std::size_t active = 0;               // index into tabs: the active split's current tab
        std::wstring layout;                  // SplitLayout::serialize(); empty = one split
        std::vector<std::size_t> pane_tabs;   // each split's current tab (index into tabs)
    };

    // Plain, line-based text; tab-separated. Windows paths cannot contain tabs or newlines,
    // so no escaping is needed. Unknown lines are ignored (forward compatible).
    std::wstring serialize_session(const Session& session);
    std::optional<Session> parse_session(std::wstring_view text);

    // Writes atomically: a crash or power cut leaves either the old or the new file, never half.
    bool save_session_file(const std::wstring& file, const Session& session);
    std::optional<Session> load_session_file(const std::wstring& file);
}
