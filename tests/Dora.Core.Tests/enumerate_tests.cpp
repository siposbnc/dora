#include <doctest.h>

#include "dora/core/enumerate.h"

#include <windows.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <string>

using namespace dora::core;
namespace fs = std::filesystem;

namespace
{
    // A fresh temporary directory, removed when the test ends.
    struct TempDir
    {
        fs::path path;
        TempDir()
        {
            static int counter = 0;
            path = fs::temp_directory_path() / (L"dora-test-" + std::to_wstring(::GetCurrentProcessId()) + L"-" +
                                                std::to_wstring(++counter));
            fs::remove_all(fs::path(L"\\\\?\\" + path.wstring()));
            fs::create_directories(path);
        }
        ~TempDir()
        {
            std::error_code ec;
            // Extended-length form so trees deeper than MAX_PATH are removed too.
            fs::remove_all(fs::path(L"\\\\?\\" + path.wstring()), ec);
        }
        void file(const std::wstring& name, std::size_t bytes = 0) const
        {
            std::ofstream out(path / name, std::ios::binary);
            out << std::string(bytes, 'x');
        }
    };

    std::set<std::wstring> list_names(const std::wstring& dir, const EnumerateOptions& options = {},
                                      EnumerateResult* result_out = nullptr)
    {
        std::set<std::wstring> names;
        auto result = enumerate_directory(dir, options, {}, [&](std::span<const FileEntry> batch) {
            for (const auto& e : batch) names.insert(e.name);
        });
        if (result_out) *result_out = result;
        return names;
    }
}

TEST_CASE("to_extended_length_path")
{
    CHECK(to_extended_length_path(L"C:\\data") == L"\\\\?\\C:\\data");
    CHECK(to_extended_length_path(L"d:/projects/harbor") == L"\\\\?\\d:\\projects\\harbor");
    CHECK(to_extended_length_path(L"\\\\nas\\media") == L"\\\\?\\UNC\\nas\\media");
    CHECK(to_extended_length_path(L"\\\\?\\C:\\x") == L"\\\\?\\C:\\x");
    CHECK(to_extended_length_path(L"relative\\path") == L"relative\\path");
}

TEST_CASE("lists files and folders with sizes, skipping . and ..")
{
    TempDir t;
    t.file(L"a.txt", 5);
    t.file(L"b.bin", 2048);
    fs::create_directory(t.path / L"sub");

    std::map<std::wstring, FileEntry> found;
    auto r = enumerate_directory(t.path.wstring(), {}, {}, [&](std::span<const FileEntry> batch) {
        for (const auto& e : batch) found[e.name] = e;
    });
    CHECK(r.error == 0);
    CHECK(r.count == 3);
    REQUIRE(found.size() == 3);
    CHECK(found[L"a.txt"].size == 5);
    CHECK(found[L"b.bin"].size == 2048);
    CHECK(found[L"sub"].is_directory());
    CHECK(found[L"sub"].size == 0);
    CHECK(found[L"a.txt"].last_write > 0);
}

TEST_CASE("hidden files are skipped unless requested")
{
    TempDir t;
    t.file(L"visible.txt");
    t.file(L"secret.txt");
    ::SetFileAttributesW((t.path / L"secret.txt").c_str(), FILE_ATTRIBUTE_HIDDEN);

    CHECK(list_names(t.path.wstring()) == std::set<std::wstring>{ L"visible.txt" });
    EnumerateOptions show;
    show.include_hidden = true;
    CHECK(list_names(t.path.wstring(), show) == std::set<std::wstring>{ L"visible.txt", L"secret.txt" });
}

TEST_CASE("Unicode names round-trip")
{
    TempDir t;
    t.file(L"résumé – 日本語 🎉.txt");
    CHECK(list_names(t.path.wstring()) == std::set<std::wstring>{ L"résumé – 日本語 🎉.txt" });
}

TEST_CASE("paths longer than MAX_PATH")
{
    TempDir t;
    std::wstring deep = L"\\\\?\\" + t.path.wstring();
    for (int i = 0; i < 6; ++i)
    {
        deep += L"\\" + std::wstring(50, static_cast<wchar_t>(L'a' + i));
        REQUIRE(::CreateDirectoryW(deep.c_str(), nullptr));
    }
    REQUIRE(deep.size() > MAX_PATH);
    const std::wstring file = deep + L"\\deep.txt";
    HANDLE h = ::CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    REQUIRE(h != INVALID_HANDLE_VALUE);
    ::CloseHandle(h);

    EnumerateResult r;
    // Pass the path *without* the prefix: enumerate_directory must add it.
    CHECK(list_names(deep.substr(4), {}, &r) == std::set<std::wstring>{ L"deep.txt" });
    CHECK(r.error == 0);
}

TEST_CASE("missing directory reports an error, no throw")
{
    EnumerateResult r;
    CHECK(list_names(L"C:\\this\\does\\not\\exist\\dora", {}, &r).empty());
    CHECK(r.error == ERROR_PATH_NOT_FOUND);
}

TEST_CASE("many entries arrive in several batches and can be cancelled")
{
    TempDir t;
    for (int i = 0; i < 3000; ++i) t.file(L"f" + std::to_wstring(i) + L".txt");

    EnumerateOptions small;
    small.buffer_bytes = 16 * 1024;
    int batches = 0;
    std::size_t total = 0;
    std::multiset<std::wstring> seen_names;
    auto r = enumerate_directory(t.path.wstring(), small, {}, [&](std::span<const FileEntry> b) {
        ++batches;
        total += b.size();
        for (const auto& e : b) seen_names.insert(e.name);
    });
    CHECK(r.error == 0);
    for (const auto& n : std::set<std::wstring>(seen_names.begin(), seen_names.end()))
    {
        if (seen_names.count(n) > 1)
        {
            std::string ascii;
            for (wchar_t c : n) ascii += static_cast<char>(c & 0x7F);
            FAIL_CHECK("duplicate entry: ", ascii);
        }
    }
    CHECK(total == 3000);
    CHECK(batches > 1);

    std::stop_source stop;
    std::size_t seen = 0;
    auto cancelled = enumerate_directory(t.path.wstring(), small, stop.get_token(), [&](std::span<const FileEntry> b) {
        seen += b.size();
        stop.request_stop();
    });
    CHECK(cancelled.cancelled);
    CHECK(seen < 3000);
}
