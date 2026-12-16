#include <doctest.h>

#include "dora/core/path_search.h"

#include <windows.h>

#include <map>
#include <string>
#include <vector>

using namespace dora::core;

namespace
{
    // A small fake disk: folder -> its sub-folders.
    std::map<std::wstring, std::vector<std::wstring>> tree{
        { L"D:\\", { L"Dev", L"Dev Notes", L"Download", L"Program Files", L"Program Files (x86)", L"Games", L"Comics" } },
        { L"D:\\Dev", { L"dora", L"dora-corpus", L"tools" } },
        { L"D:\\Dev\\dora", { L"src", L"docs" } },
        { L"D:\\Program Files", { L"Git", L"dotnet" } },
        { L"D:\\Program Files (x86)", { L"CABAL Online (EU)", L"Steam", L"Microsoft" } },
        { L"C:\\", { L"Users", L"Windows" } },
        { L"C:\\Users", { L"me" } },
    };

    std::vector<std::wstring> list(std::wstring const& folder)
    {
        std::wstring key = folder;
        if (key.size() > 3 && key.back() == L'\\') key.pop_back();
        auto it = tree.find(key);
        return it == tree.end() ? std::vector<std::wstring>{} : it->second;
    }

    std::vector<std::wstring> paths(std::vector<PathSuggestion> const& s)
    {
        std::vector<std::wstring> out;
        for (auto const& x : s) out.push_back(x.path);
        return out;
    }

    bool contains(std::vector<std::wstring> const& v, std::wstring const& x)
    {
        return std::find(v.begin(), v.end(), x) != v.end();
    }
}

TEST_CASE("fragments: 'd files' finds both Program Files folders")
{
    const auto r = paths(suggest_paths(L"d files", {}, list));
    CHECK(contains(r, L"D:\\Program Files"));
    CHECK(contains(r, L"D:\\Program Files (x86)"));
}

TEST_CASE("fragments narrow level by level: 'd files cabal'")
{
    const auto r = paths(suggest_paths(L"d files cabal", {}, list));
    REQUIRE_FALSE(r.empty());
    CHECK(r.front() == L"D:\\Program Files (x86)\\CABAL Online (EU)");
}

TEST_CASE("fragments: 'd de dor' ranks D:\\Dev\\dora first")
{
    const auto r = paths(suggest_paths(L"d de dor", {}, list));
    REQUIRE_FALSE(r.empty());
    CHECK(r.front() == L"D:\\Dev\\dora");
    CHECK(contains(r, L"D:\\Dev\\dora-corpus"));
}

TEST_CASE("several words may narrow one folder name: 'd program files'")
{
    const auto r = paths(suggest_paths(L"d program files", {}, list));
    REQUIRE_FALSE(r.empty());
    CHECK(r.front() == L"D:\\Program Files");
}

TEST_CASE("case-insensitive, matches inside names")
{
    CHECK(contains(paths(suggest_paths(L"D X86 STEAM", {}, list)), L"D:\\Program Files (x86)\\Steam"));
    CHECK(contains(paths(suggest_paths(L"d ownl", {}, list)), L"D:\\Download"));
}

TEST_CASE("without a drive letter the search starts at the start points")
{
    const auto r = paths(suggest_paths(L"dor src", { L"D:\\Dev" }, list));
    REQUIRE_FALSE(r.empty());
    CHECK(r.front() == L"D:\\Dev\\dora\\src");
}

TEST_CASE("typed paths complete the last part, matching anywhere")
{
    const auto r = paths(suggest_paths(L"D:\\Pro", {}, list));
    CHECK(contains(r, L"D:\\Program Files"));
    CHECK(contains(r, L"D:\\Program Files (x86)"));
    CHECK(contains(paths(suggest_paths(L"D:\\Program Files (x86)\\line", {}, list)), L"D:\\Program Files (x86)\\CABAL Online (EU)"));
    CHECK(paths(suggest_paths(L"C:\\", {}, list)).size() == 2); // everything in C:\ when nothing typed after it
    CHECK(paths(suggest_paths(L"d:", {}, list)).size() == 7);
}

TEST_CASE("no match, empty input, a bare drive letter")
{
    CHECK(suggest_paths(L"d zzz", {}, list).empty());
    CHECK(suggest_paths(L"", {}, list).empty());
    CHECK(suggest_paths(L"d", {}, list).empty());
    CHECK(looks_like_path(L"D:\\x"));
    CHECK(looks_like_path(L"c:"));
    CHECK_FALSE(looks_like_path(L"d de dor"));
}

TEST_CASE("stopping returns no results")
{
    std::stop_source stop;
    stop.request_stop();
    CHECK(suggest_paths(L"d files", {}, list, stop.get_token()).empty());
}
