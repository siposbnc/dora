#include <doctest.h>

#include "dora/core/sort.h"

#include <windows.h>
#include <shlwapi.h>

#include <string>
#include <vector>

using namespace dora::core;

namespace
{
    FileEntry file(std::wstring name, std::uint64_t size = 0, std::int64_t modified = 0)
    {
        FileEntry e;
        e.name = std::move(name);
        e.size = size;
        e.last_write = modified;
        e.attributes = FILE_ATTRIBUTE_ARCHIVE;
        return e;
    }

    FileEntry folder(std::wstring name, std::int64_t modified = 0)
    {
        FileEntry e;
        e.name = std::move(name);
        e.last_write = modified;
        e.attributes = FILE_ATTRIBUTE_DIRECTORY;
        return e;
    }

    std::vector<std::wstring> names(const std::vector<FileEntry>& v)
    {
        std::vector<std::wstring> out;
        for (const auto& e : v) out.push_back(e.name);
        return out;
    }

    int sign(int v) { return (v > 0) - (v < 0); }

    std::string utf8(const std::wstring& w)
    {
        if (w.empty()) return {};
        const int n = ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
        std::string s(static_cast<std::size_t>(n), '\0');
        ::WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
        return s;
    }
}

TEST_CASE("natural_compare orders digit runs as numbers")
{
    CHECK(natural_compare(L"screenshot-2.png", L"screenshot-10.png") < 0);
    CHECK(natural_compare(L"screenshot-10.png", L"screenshot-9.png") > 0);
    CHECK(natural_compare(L"IMG_2031", L"img_2031") == 0); // case-insensitive
    CHECK(natural_compare(L"a", L"b") < 0);
}

TEST_CASE("natural_compare agrees with StrCmpLogicalW (Explorer's order)")
{
    const std::vector<std::wstring> samples{
        L"file1.txt", L"file10.txt", L"file2.txt", L"File02.txt", L"file 2.txt", L"_readme", L"README.md",
        L"readme.MD", L"a-b", L"a_b", L"ab", L"x9", L"x09", L"x009", L"résumé.docx", L"resume.docx",
        L"Ünïcode", L"unicode", L"1", L"01", L"001", L"10", L"9", L"", L".gitignore", L"~tmp",
    };
    for (const auto& a : samples)
    {
        for (const auto& b : samples)
        {
            INFO("a=", utf8(a), " b=", utf8(b));
            CHECK(sign(natural_compare(a, b)) == sign(::StrCmpLogicalW(a.c_str(), b.c_str())));
        }
    }
}

TEST_CASE("extension_of")
{
    CHECK(extension_of(L"report.docx") == L".docx");
    CHECK(extension_of(L"archive.tar.gz") == L".gz");
    CHECK(extension_of(L".gitignore").empty());
    CHECK(extension_of(L"LICENSE").empty());
}

TEST_CASE("sort by name: folders first, natural order")
{
    std::vector<FileEntry> v{ file(L"screenshot-10.png"), folder(L"src"), file(L"screenshot-2.png"),
                              folder(L"assets"), file(L"README.md"), file(L"screenshot-9.png") };
    sort_entries(v, SortOrder{ SortKey::Name, true, true });
    CHECK(names(v) == std::vector<std::wstring>{ L"assets", L"src", L"README.md", L"screenshot-2.png",
                                                 L"screenshot-9.png", L"screenshot-10.png" });
}

TEST_CASE("descending keeps folders first")
{
    std::vector<FileEntry> v{ file(L"a.txt"), folder(L"x"), file(L"b.txt"), folder(L"y") };
    sort_entries(v, SortOrder{ SortKey::Name, false, true });
    CHECK(names(v) == std::vector<std::wstring>{ L"y", L"x", L"b.txt", L"a.txt" });
}

TEST_CASE("sort by size, ties broken by name")
{
    std::vector<FileEntry> v{ file(L"big", 900), file(L"small-b", 10), file(L"small-a", 10), folder(L"dir") };
    sort_entries(v, SortOrder{ SortKey::Size, true, true });
    CHECK(names(v) == std::vector<std::wstring>{ L"dir", L"small-a", L"small-b", L"big" });
}

TEST_CASE("descending by size keeps ties in A-to-Z order")
{
    std::vector<FileEntry> v{ folder(L"b"), folder(L"a"), file(L"y", 5), file(L"x", 5), file(L"big", 50) };
    sort_entries(v, SortOrder{ SortKey::Size, false, true });
    CHECK(names(v) == std::vector<std::wstring>{ L"a", L"b", L"big", L"x", L"y" });
}

TEST_CASE("sort by modified")
{
    std::vector<FileEntry> v{ file(L"new", 0, 300), file(L"old", 0, 100), file(L"mid", 0, 200) };
    sort_entries(v, SortOrder{ SortKey::Modified, false, true });
    CHECK(names(v) == std::vector<std::wstring>{ L"new", L"mid", L"old" });
}

TEST_CASE("sort by type groups extensions")
{
    std::vector<FileEntry> v{ file(L"b.png"), file(L"a.txt"), file(L"c.md"), file(L"a.png"), file(L"noext") };
    sort_entries(v, SortOrder{ SortKey::Type, true, true });
    CHECK(names(v) == std::vector<std::wstring>{ L"noext", L"c.md", L"a.png", L"b.png", L"a.txt" });
}

TEST_CASE("sorting 100k entries")
{
    std::vector<FileEntry> v;
    v.reserve(100'000);
    for (int i = 100'000; i > 0; --i) v.push_back(file(L"file-" + std::to_wstring(i) + L".dat", static_cast<std::uint64_t>(i)));
    sort_entries(v, SortOrder{});
    CHECK(v.front().name == L"file-1.dat");
    CHECK(v[1].name == L"file-2.dat");
    CHECK(v.back().name == L"file-100000.dat");
}

TEST_CASE("sort by created and by attributes; ties stay A to Z")
{
    std::vector<FileEntry> e(3);
    e[0].name = L"c"; e[0].creation = 300; e[0].attributes = 0x20;
    e[1].name = L"a"; e[1].creation = 100; e[1].attributes = 0x21;
    e[2].name = L"b"; e[2].creation = 100; e[2].attributes = 0x20;
    sort_entries(e, { SortKey::Created, true, true });
    CHECK(e[0].name == L"a");
    CHECK(e[1].name == L"b");
    CHECK(e[2].name == L"c");
    sort_entries(e, { SortKey::Attributes, false, true });
    CHECK(e[0].name == L"a"); // 0x21 first when descending
    CHECK(e[1].name == L"b"); // then the 0x20 ones, A to Z
    CHECK(e[2].name == L"c");
}
