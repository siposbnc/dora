#include "dora/core/format.h"

#include <windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace dora::core
{
    namespace
    {
        constexpr std::int64_t ticks_per_day = 864'000'000'000LL;

        SYSTEMTIME to_local(std::int64_t ticks) noexcept
        {
            FILETIME ft{ static_cast<DWORD>(ticks & 0xFFFFFFFF), static_cast<DWORD>(static_cast<std::uint64_t>(ticks) >> 32) };
            SYSTEMTIME utc{}, local{};
            ::FileTimeToSystemTime(&ft, &utc);
            ::SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);
            return local;
        }

        bool same_day(const SYSTEMTIME& a, const SYSTEMTIME& b) noexcept
        {
            return a.wYear == b.wYear && a.wMonth == b.wMonth && a.wDay == b.wDay;
        }

        constexpr std::array<const wchar_t*, 12> months{ L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun",
                                                         L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec" };
    }

    std::wstring format_size(std::uint64_t bytes)
    {
        wchar_t buf[32];
        if (bytes < 1024)
        {
            std::swprintf(buf, std::size(buf), L"%llu B", static_cast<unsigned long long>(bytes));
            return buf;
        }
        const double kb = static_cast<double>(bytes) / 1024.0;
        if (kb < 1024.0)
        {
            std::swprintf(buf, std::size(buf), L"%.0f KB", std::max(1.0, std::round(kb)));
            return buf;
        }
        static constexpr std::array<const wchar_t*, 4> units{ L"MB", L"GB", L"TB", L"PB" };
        double v = kb / 1024.0;
        std::size_t u = 0;
        while (v >= 1024.0 && u + 1 < units.size())
        {
            v /= 1024.0;
            ++u;
        }
        if (v < 100.0) std::swprintf(buf, std::size(buf), L"%.1f %s", v, units[u]);
        else std::swprintf(buf, std::size(buf), L"%.0f %s", v, units[u]);
        return buf;
    }

    std::wstring format_relative_date(std::int64_t ticks, std::int64_t now)
    {
        if (ticks <= 0) return {};
        const SYSTEMTIME t = to_local(ticks);
        const SYSTEMTIME today = to_local(now);
        const SYSTEMTIME yesterday = to_local(now - ticks_per_day);

        wchar_t buf[48];
        if (same_day(t, today))
        {
            std::swprintf(buf, std::size(buf), L"Today, %02u:%02u", t.wHour, t.wMinute);
        }
        else if (same_day(t, yesterday))
        {
            std::swprintf(buf, std::size(buf), L"Yesterday, %02u:%02u", t.wHour, t.wMinute);
        }
        else if (t.wYear == today.wYear)
        {
            std::swprintf(buf, std::size(buf), L"%u %s", t.wDay, months[t.wMonth - 1]);
        }
        else
        {
            std::swprintf(buf, std::size(buf), L"%u %s %u", t.wDay, months[t.wMonth - 1], t.wYear);
        }
        return buf;
    }

    std::int64_t now_ticks() noexcept
    {
        FILETIME ft{};
        ::GetSystemTimePreciseAsFileTime(&ft);
        return static_cast<std::int64_t>((static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
    }
}
