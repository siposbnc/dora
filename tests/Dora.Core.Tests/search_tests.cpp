#include <doctest.h>

#include "dora/core/search.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <set>
#include <string>

using namespace dora::core;
namespace fs = std::filesystem;

TEST_CASE("name_matches: contains, case-insensitive; wildcards when given")
{
    CHECK(name_matches(L"Q4 Report final.docx", L"report"));
    CHECK(name_matches(L"Q4 Report final.docx", L"REPORT FIN"));
    CHECK_FALSE(name_matches(L"notes.txt", L"report"));
    CHECK(name_matches(L"server.log", L"*.log"));
    CHECK_FALSE(name_matches(L"server.log.old", L"*.log"));
    CHECK(name_matches(L"IMG_2041.jpg", L"IMG_20??.jpg"));
    CHECK(name_matches(L"anything", L""));
}

TEST_CASE("search_tree finds matches at every depth, names relative to the root")
{
    const auto root = fs::temp_directory_path() / (L"dora-search-" + std::to_wstring(::GetCurrentProcessId()));
    fs::remove_all(root);
    fs::create_directories(root / L"a" / L"b" / L"c");
    fs::create_directories(root / L"logs");
    for (auto const& f : { L"top.log", L"top.txt", L"a\\one.log", L"a\\b\\c\\deep.log", L"logs\\x.txt" })
        std::ofstream(root / f) << "x";

    std::set<std::wstring> hits;
    std::size_t last_progress = 0;
    auto r = search_tree(
        root.wstring(), L"*.log", {}, {},
        [&](std::span<const FileEntry> batch) {
            for (auto const& e : batch) hits.insert(e.name);
        },
        [&](std::size_t n) { last_progress = n; });
    CHECK(r.error == 0);
    CHECK(hits == std::set<std::wstring>{ L"top.log", L"a\\one.log", L"a\\b\\c\\deep.log" });
    CHECK(last_progress == 5); // root, a, a\b, a\b\c, logs

    // "contains" also matches folders.
    hits.clear();
    search_tree(root.wstring(), L"log", {}, {}, [&](std::span<const FileEntry> batch) {
        for (auto const& e : batch) hits.insert(e.name);
    });
    CHECK(hits.count(L"logs") == 1);
    CHECK(hits.count(L"a\\b\\c\\deep.log") == 1);

    std::error_code ec;
    fs::remove_all(root, ec);
}

TEST_CASE("search_tree: missing root reports an error; stop cancels")
{
    auto r = search_tree(L"C:\\no\\such\\dora\\folder", L"x", {}, {}, [](std::span<const FileEntry>) {});
    CHECK(r.error != 0);

    std::stop_source stop;
    stop.request_stop();
    auto c = search_tree(fs::temp_directory_path().wstring(), L"x", {}, stop.get_token(), [](std::span<const FileEntry>) {});
    CHECK(c.cancelled);
}
