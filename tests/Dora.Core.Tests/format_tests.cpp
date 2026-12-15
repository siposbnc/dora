#include <doctest.h>

#include "dora/core/format.h"

#include <windows.h>

using namespace dora::core;

namespace
{
    // Local wall-clock time -> FILETIME ticks (UTC), so tests do not depend on the time zone.
    std::int64_t local_ticks(WORD year, WORD month, WORD day, WORD hour, WORD minute)
    {
        SYSTEMTIME local{ year, month, 0, day, hour, minute, 0, 0 };
        SYSTEMTIME utc{};
        ::TzSpecificLocalTimeToSystemTime(nullptr, &local, &utc);
        FILETIME ft{};
        ::SystemTimeToFileTime(&utc, &ft);
        return static_cast<std::int64_t>((static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
    }
}

TEST_CASE("format_size")
{
    CHECK(format_size(0) == L"0 B");
    CHECK(format_size(312) == L"312 B");
    CHECK(format_size(1024) == L"1 KB");
    CHECK(format_size(9840) == L"10 KB");
    CHECK(format_size(217'088) == L"212 KB");
    CHECK(format_size(4'201'877) == L"4.0 MB");
    CHECK(format_size(48'213'004) == L"46.0 MB");
    CHECK(format_size(1'288'490'189) == L"1.2 GB");
    CHECK(format_size(200ull * 1024 * 1024 * 1024) == L"200 GB");
}

TEST_CASE("format_relative_date")
{
    const auto now = local_ticks(2026, 12, 15, 16, 30);
    CHECK(format_relative_date(local_ticks(2026, 12, 15, 14, 2), now) == L"Today, 14:02");
    CHECK(format_relative_date(local_ticks(2026, 12, 14, 18, 2), now) == L"Yesterday, 18:02");
    CHECK(format_relative_date(local_ticks(2026, 12, 9, 7, 44), now) == L"9 Dec");
    CHECK(format_relative_date(local_ticks(2025, 3, 4, 11, 11), now) == L"4 Mar 2025");
    CHECK(format_relative_date(0, now).empty());
}
