#include <doctest.h>

#include "dora/core/session.h"

#include <windows.h>

#include <filesystem>

using namespace dora::core;

TEST_CASE("session round-trips through text")
{
    Session s;
    s.tabs.push_back({ L"D:\\Projects\\harbor", SortOrder{ SortKey::Name, true, true } });
    s.tabs.push_back({ L"\\\\nas\\media\\Movies 2026", SortOrder{ SortKey::Size, false, true } });
    s.tabs.push_back({ L"C:\\Users\\me\\Résumé – 日本語", SortOrder{ SortKey::Modified, false, true } });
    s.active = 1;

    const auto parsed = parse_session(serialize_session(s));
    REQUIRE(parsed.has_value());
    REQUIRE(parsed->tabs.size() == 3);
    CHECK(parsed->active == 1);
    CHECK(parsed->tabs[0].path == L"D:\\Projects\\harbor");
    CHECK(parsed->tabs[1].path == L"\\\\nas\\media\\Movies 2026");
    CHECK(parsed->tabs[1].sort.key == SortKey::Size);
    CHECK_FALSE(parsed->tabs[1].sort.ascending);
    CHECK(parsed->tabs[2].path == L"C:\\Users\\me\\Résumé – 日本語");
    CHECK(parsed->tabs[2].sort.key == SortKey::Modified);
}

TEST_CASE("parse rejects other files and tolerates damage")
{
    CHECK_FALSE(parse_session(L"").has_value());
    CHECK_FALSE(parse_session(L"{\"json\": true}").has_value());

    // Unknown lines, CRLF endings, an out-of-range active index, a broken tab line.
    const auto s = parse_session(L"dora-session\t1\r\nactive\t9\r\nfuture-thing\tx\r\ntab\tname\r\ntab\tsize\tasc\tC:\\a\r\n");
    REQUIRE(s.has_value());
    REQUIRE(s->tabs.size() == 1);
    CHECK(s->tabs[0].path == L"C:\\a");
    CHECK(s->active == 0);
}

TEST_CASE("session file is written atomically and read back")
{
    const auto dir = std::filesystem::temp_directory_path() / (L"dora-session-" + std::to_wstring(::GetCurrentProcessId()));
    std::filesystem::create_directories(dir);
    const auto file = (dir / L"session.txt").wstring();

    Session s;
    s.tabs.push_back({ L"D:\\x", {} });
    REQUIRE(save_session_file(file, s));
    s.tabs.push_back({ L"D:\\y", {} });
    s.active = 1;
    REQUIRE(save_session_file(file, s)); // replaces the existing file

    const auto loaded = load_session_file(file);
    REQUIRE(loaded.has_value());
    CHECK(loaded->tabs.size() == 2);
    CHECK(loaded->active == 1);
    CHECK_FALSE(std::filesystem::exists(file + L".tmp"));
    CHECK_FALSE(load_session_file(file + L".missing").has_value());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
