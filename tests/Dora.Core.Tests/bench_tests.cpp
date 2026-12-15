// Micro-benchmarks for the core library. Skipped by default; run with:
//   set DORA_BENCH_DIR=D:\Dev\dora-corpus\flat-100k
//   Dora.Core.Tests.exe -ts=bench --no-skip
#include <doctest.h>

#include "dora/core/enumerate.h"
#include "dora/core/sort.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace dora::core;

namespace
{
    double ms_since(std::chrono::steady_clock::time_point t0)
    {
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    }
}

TEST_SUITE("bench" * doctest::skip())
{
    TEST_CASE("enumerate and sort a large folder")
    {
        wchar_t dir[MAX_PATH]{};
        if (!::GetEnvironmentVariableW(L"DORA_BENCH_DIR", dir, MAX_PATH))
        {
            MESSAGE("DORA_BENCH_DIR not set; nothing to measure");
            return;
        }

        for (int run = 0; run < 3; ++run)
        {
            // 1. Enumeration only (callback just counts).
            auto t0 = std::chrono::steady_clock::now();
            std::size_t count = 0;
            enumerate_directory(dir, {}, {}, [&](std::span<const FileEntry> b) { count += b.size(); });
            const double enum_only = ms_since(t0);

            // 2. Enumeration + collecting into one vector (what the app does).
            t0 = std::chrono::steady_clock::now();
            std::vector<FileEntry> all;
            enumerate_directory(dir, {}, {}, [&](std::span<const FileEntry> b) { all.insert(all.end(), b.begin(), b.end()); });
            const double enum_collect = ms_since(t0);

            // 3. Sorting by name / size.
            auto by_name = all;
            t0 = std::chrono::steady_clock::now();
            sort_entries(by_name, SortOrder{ SortKey::Name, true, true });
            const double sort_name = ms_since(t0);

            auto by_size = all;
            t0 = std::chrono::steady_clock::now();
            sort_entries(by_size, SortOrder{ SortKey::Size, false, true });
            const double sort_size = ms_since(t0);

            // 4. Copying the vector (each partial snapshot costs this).
            t0 = std::chrono::steady_clock::now();
            auto copy = all;
            const double copy_ms = ms_since(t0);

            std::printf("run %d: %zu items | enumerate %.1f ms | +collect %.1f ms | sort name %.1f ms | sort size %.1f ms | copy %.1f ms\n",
                        run, count, enum_only, enum_collect, sort_name, sort_size, copy_ms);
            CHECK(copy.size() == count);
        }
    }
}
