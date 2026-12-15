#pragma once

#include <cstdint>
#include <string>

namespace dora::core
{
    // "0 B", "312 B", "9.6 KB", "4.0 MB", "1.2 GB" (1024-based, one decimal under 100).
    std::wstring format_size(std::uint64_t bytes);

    // Relative, human date in local time, as in the mockup:
    //   same day      -> "Today, 14:02"
    //   previous day  -> "Yesterday, 18:02"
    //   same year     -> "9 Dec"
    //   other years   -> "4 Mar 2025"
    // `ticks` and `now_ticks` are FILETIME ticks (UTC). Uses the system time zone.
    std::wstring format_relative_date(std::int64_t ticks, std::int64_t now_ticks);

    // Current time as FILETIME ticks (UTC).
    std::int64_t now_ticks() noexcept;
}
