#include <doctest.h>

#include "dora/core/watcher.h"

#include <windows.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace dora::core;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace
{
    struct WatchDir
    {
        fs::path path;
        WatchDir()
        {
            static int counter = 0;
            path = fs::temp_directory_path() / (L"dora-watch-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(++counter));
            fs::create_directories(path);
        }
        ~WatchDir()
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    };

    bool wait_for(const std::atomic<int>& value, int at_least, std::chrono::milliseconds timeout)
    {
        const auto end = std::chrono::steady_clock::now() + timeout;
        while (value.load() < at_least && std::chrono::steady_clock::now() < end) std::this_thread::sleep_for(10ms);
        return value.load() >= at_least;
    }
}

TEST_CASE("watcher reports a new file once changes settle")
{
    WatchDir d;
    std::atomic<int> calls{ 0 };
    DirectoryWatcher w(d.path.wstring(), [&] { ++calls; }, 100ms, 1000ms);
    REQUIRE(w.active());

    std::ofstream(d.path / L"new.txt") << "hello";
    CHECK(wait_for(calls, 1, 2000ms));
}

TEST_CASE("a burst of changes is coalesced into few callbacks")
{
    WatchDir d;
    std::atomic<int> calls{ 0 };
    DirectoryWatcher w(d.path.wstring(), [&] { ++calls; }, 150ms, 5000ms);
    REQUIRE(w.active());

    for (int i = 0; i < 200; ++i) std::ofstream(d.path / (L"f" + std::to_wstring(i))) << i;
    REQUIRE(wait_for(calls, 1, 3000ms));
    std::this_thread::sleep_for(400ms);
    CHECK(calls.load() <= 2);
}

TEST_CASE("continuous changes still report at least every max_delay")
{
    WatchDir d;
    std::atomic<int> calls{ 0 };
    DirectoryWatcher w(d.path.wstring(), [&] { ++calls; }, 300ms, 400ms);
    REQUIRE(w.active());

    // A change every 50 ms never leaves 300 ms of quiet; max_delay must kick in anyway.
    const auto end = std::chrono::steady_clock::now() + 1500ms;
    int i = 0;
    while (std::chrono::steady_clock::now() < end)
    {
        std::ofstream(d.path / (L"tick" + std::to_wstring(i++))) << i;
        std::this_thread::sleep_for(50ms);
    }
    CHECK(calls.load() >= 2);
}

TEST_CASE("missing directory: inactive, no throw")
{
    DirectoryWatcher w(L"C:\\this\\does\\not\\exist\\dora", [] {});
    CHECK_FALSE(w.active());
}

TEST_CASE("destroying the watcher stops callbacks")
{
    WatchDir d;
    std::atomic<int> calls{ 0 };
    {
        DirectoryWatcher w(d.path.wstring(), [&] { ++calls; }, 50ms, 200ms);
        REQUIRE(w.active());
    }
    std::ofstream(d.path / L"after.txt") << "x";
    std::this_thread::sleep_for(300ms);
    CHECK(calls.load() == 0);
}
