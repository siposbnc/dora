#include <doctest.h>

#include "dora/core/transfer.h"

#include <windows.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

using namespace dora::core;
using namespace std::chrono_literals;
namespace fs = std::filesystem;

namespace
{
    struct Scratch
    {
        fs::path path;
        Scratch()
        {
            static int counter = 0;
            path = fs::temp_directory_path() / (L"dora-transfer-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(++counter));
            fs::create_directories(path);
        }
        ~Scratch()
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
        fs::path operator/(std::wstring const& name) const { return path / name; }
    };

    void write(fs::path const& file, std::string const& text)
    {
        fs::create_directories(file.parent_path());
        std::ofstream{ file, std::ios::binary } << text;
    }

    std::string read(fs::path const& file)
    {
        std::ifstream in{ file, std::ios::binary };
        return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
    }

    // Waits until the job is no longer queued or running.
    TransferState settle(TransferJob const& job)
    {
        const auto end = std::chrono::steady_clock::now() + 10s;
        for (;;)
        {
            const auto state = job.state();
            if (state == TransferState::Done || state == TransferState::Cancelled || state == TransferState::NeedsAnswer) return state;
            if (std::chrono::steady_clock::now() > end) return state;
            std::this_thread::sleep_for(5ms);
        }
    }
}

TEST_CASE("transfer: copies a folder tree and counts it")
{
    Scratch s;
    write(s / L"src\\tree\\a.txt", "alpha");
    write(s / L"src\\tree\\sub\\b.txt", "beta!");
    fs::create_directories(s / L"src\\tree\\empty");
    fs::create_directories(s / L"dst");
    TransferQueue queue;
    auto job = queue.add({ (s / L"src\\tree").wstring() }, (s / L"dst").wstring(), false, TransferOptions{ true });
    REQUIRE(settle(*job) == TransferState::Done);
    CHECK(read(s / L"dst\\tree\\a.txt") == "alpha");
    CHECK(read(s / L"dst\\tree\\sub\\b.txt") == "beta!");
    CHECK(fs::is_directory(s / L"dst\\tree\\empty"));
    CHECK(fs::exists(s / L"src\\tree\\a.txt"));
    const auto snap = job->snapshot();
    CHECK(snap.files_total == 2);
    CHECK(snap.bytes_total == 10);
    CHECK(snap.bytes_done == 10);
    CHECK(snap.failures.empty());
    auto done = job->take_done();
    REQUIRE(done.size() == 1);
    CHECK(done[0].second == (s / L"dst\\tree").wstring());
}

TEST_CASE("transfer: moving within a drive renames; the source is gone")
{
    Scratch s;
    write(s / L"src\\f\\x.txt", "x");
    write(s / L"src\\y.txt", "y");
    fs::create_directories(s / L"dst");
    TransferQueue queue;
    auto job = queue.add({ (s / L"src\\f").wstring(), (s / L"src\\y.txt").wstring() }, (s / L"dst").wstring(), true);
    REQUIRE(settle(*job) == TransferState::Done);
    CHECK(read(s / L"dst\\f\\x.txt") == "x");
    CHECK(read(s / L"dst\\y.txt") == "y");
    CHECK_FALSE(fs::exists(s / L"src\\f"));
    CHECK_FALSE(fs::exists(s / L"src\\y.txt"));
}

TEST_CASE("transfer: clashes are collected while the rest is copied, then answered")
{
    Scratch s;
    write(s / L"src\\d\\same.txt", "new");
    write(s / L"src\\d\\fresh.txt", "fresh");
    write(s / L"dst\\d\\same.txt", "old");
    TransferQueue queue;

    SUBCASE("keep both")
    {
        auto job = queue.add({ (s / L"src\\d").wstring() }, (s / L"dst").wstring(), false);
        REQUIRE(settle(*job) == TransferState::NeedsAnswer);
        CHECK(job->snapshot().clashes == 1);
        CHECK(read(s / L"dst\\d\\fresh.txt") == "fresh"); // folders merge; the rest went on
        queue.answer(job->id(), ClashChoice::KeepBoth);
        REQUIRE(settle(*job) == TransferState::Done);
        CHECK(read(s / L"dst\\d\\same.txt") == "old");
        CHECK(read(s / L"dst\\d\\same (2).txt") == "new");
    }
    SUBCASE("replace, moving")
    {
        auto job = queue.add({ (s / L"src\\d").wstring() }, (s / L"dst").wstring(), true);
        REQUIRE(settle(*job) == TransferState::NeedsAnswer);
        queue.answer(job->id(), ClashChoice::Replace);
        REQUIRE(settle(*job) == TransferState::Done);
        CHECK(read(s / L"dst\\d\\same.txt") == "new");
        CHECK_FALSE(fs::exists(s / L"src\\d")); // emptied, so removed
    }
    SUBCASE("skip")
    {
        auto job = queue.add({ (s / L"src\\d").wstring() }, (s / L"dst").wstring(), true);
        REQUIRE(settle(*job) == TransferState::NeedsAnswer);
        queue.answer(job->id(), ClashChoice::Skip);
        REQUIRE(settle(*job) == TransferState::Done);
        CHECK(read(s / L"dst\\d\\same.txt") == "old");
        CHECK(fs::exists(s / L"src\\d\\same.txt")); // the skipped one stays where it was
    }
}

TEST_CASE("transfer: copying into its own folder makes a copy; a folder can't go into itself")
{
    Scratch s;
    write(s / L"report.docx", "r");
    fs::create_directories(s / L"box");
    TransferQueue queue;
    auto job = queue.add({ (s / L"report.docx").wstring() }, s.path.wstring(), false);
    REQUIRE(settle(*job) == TransferState::Done);
    CHECK(fs::exists(s / L"report - Copy.docx"));
    job = queue.add({ (s / L"report.docx").wstring() }, s.path.wstring(), false);
    REQUIRE(settle(*job) == TransferState::Done);
    CHECK(fs::exists(s / L"report - Copy (2).docx"));

    job = queue.add({ (s / L"box").wstring() }, (s / L"box").wstring(), false);
    REQUIRE(settle(*job) == TransferState::Done);
    const auto snap = job->snapshot();
    REQUIRE(snap.failures.size() == 1);
    CHECK(snap.failures[0].error == transfer_error_into_itself);
}

TEST_CASE("transfer: failures don't stop the job and can be retried")
{
    Scratch s;
    write(s / L"src\\locked.txt", "locked");
    write(s / L"src\\ok.txt", "ok");
    fs::create_directories(s / L"dst");
    // Opened without sharing: it can't be read until this handle closes.
    HANDLE lock = ::CreateFileW((s / L"src\\locked.txt").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    REQUIRE(lock != INVALID_HANDLE_VALUE);
    TransferQueue queue;
    auto job = queue.add({ (s / L"src\\locked.txt").wstring(), (s / L"src\\ok.txt").wstring() }, (s / L"dst").wstring(), false);
    REQUIRE(settle(*job) == TransferState::Done);
    CHECK(read(s / L"dst\\ok.txt") == "ok");
    auto snap = job->snapshot();
    REQUIRE(snap.failures.size() == 1);
    CHECK(snap.failures[0].error == ERROR_SHARING_VIOLATION);
    ::CloseHandle(lock);
    queue.retry(job->id());
    REQUIRE(settle(*job) == TransferState::Done);
    CHECK(job->snapshot().failures.empty());
    CHECK(read(s / L"dst\\locked.txt") == "locked");
}

TEST_CASE("transfer: pause holds a job, cancel ends it, the next job runs")
{
    Scratch s;
    write(s / L"a.txt", "a");
    fs::create_directories(s / L"dst");
    TransferQueue queue;
    auto first = queue.add({ (s / L"a.txt").wstring() }, (s / L"dst").wstring(), false);
    queue.pause(first->id(), true); // (may already be done: then pause changes nothing)
    auto second = queue.add({ (s / L"a.txt").wstring() }, (s / L"dst").wstring(), false);
    queue.cancel(first->id());
    CHECK(settle(*first) != TransferState::Running);
    REQUIRE(settle(*second) == TransferState::Done);
    queue.clear_finished();
    CHECK(queue.jobs().empty());
}

TEST_CASE("transfer: copy and keep-both names")
{
    auto none = [](std::wstring const&) { return false; };
    CHECK(copy_name(L"a.txt", false, none) == L"a - Copy.txt");
    CHECK(copy_name(L"v1.2", true, none) == L"v1.2 - Copy");
    auto taken = [](std::wstring const& n) { return n == L"a - Copy.txt" || n == L"a (2).txt"; };
    CHECK(copy_name(L"a.txt", false, taken) == L"a - Copy (2).txt");
    CHECK(keep_both_name(L"a.txt", false, taken) == L"a (3).txt");
}
