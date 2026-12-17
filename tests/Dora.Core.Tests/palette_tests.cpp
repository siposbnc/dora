#include <doctest.h>

#include "dora/core/command_match.h"
#include "dora/core/terminal.h"
#include "dora/core/windows_search.h"

using namespace dora::core;

TEST_CASE("command_match: letters in order, any case")
{
    auto m = command_match(L"New tab", L"nt");
    REQUIRE(m);
    CHECK(m->positions == std::vector<std::size_t>{ 0, 4 }); // word starts, not "New" + "t" inside nothing
    CHECK(command_match(L"Open in Terminal", L"open term"));
    CHECK(command_match(L"Open in Terminal", L"OIT"));
    CHECK_FALSE(command_match(L"New tab", L"xyz"));
    CHECK_FALSE(command_match(L"New tab", L"tn")); // order matters
}

TEST_CASE("command_match: an empty query matches everything")
{
    auto m = command_match(L"Refresh", L"  ");
    REQUIRE(m);
    CHECK(m->score == 0);
    CHECK(m->positions.empty());
}

TEST_CASE("command_match: a run beats scattered letters, a word start beats the middle")
{
    const auto run = command_match(L"Split right", L"rig");
    const auto scattered = command_match(L"Reopen closed tab", L"rig");
    REQUIRE(run);
    CHECK((!scattered || run->score > scattered->score));

    const auto start = command_match(L"Copy path", L"pa");
    const auto middle = command_match(L"Paste", L"as");
    REQUIRE(start);
    REQUIRE(middle);
    CHECK(start->positions == std::vector<std::size_t>{ 5, 6 });
    CHECK(start->score > middle->score);
}

TEST_CASE("command_match: falls back when word starts lead nowhere")
{
    // Preferring the word "a" at the end would leave no b and c after it.
    auto m = command_match(L"xa ybc a", L"abc");
    REQUIRE(m);
    CHECK(m->positions == std::vector<std::size_t>{ 1, 4, 5 });
}

TEST_CASE("strip_json_comments: comments and trailing commas go, strings stay")
{
    const auto text = strip_json_comments(L"{\n  // a comment\n  \"a\": \"http://x/*y*/\", /* block */\n  \"b\": [1, 2,],\n}\n");
    CHECK(text.find(L"comment") == std::wstring::npos);
    CHECK(text.find(L"block") == std::wstring::npos);
    CHECK(text.find(L"\"http://x/*y*/\"") != std::wstring::npos);
    CHECK(text.find(L"2,]") == std::wstring::npos);
    CHECK(text.find(L",\n}") == std::wstring::npos);
    CHECK(strip_json_comments(L"{\"q\": \"a\\\"//b\"}") == L"{\"q\": \"a\\\"//b\"}");
}

TEST_CASE("terminal_arguments: quoting, trailing backslash, semicolons")
{
    CHECK(terminal_arguments(L"C:\\Users") == L"-d \"C:\\Users\"");
    CHECK(terminal_arguments(L"C:\\") == L"-d \"C:\\.\"");
    CHECK(terminal_arguments(L"D:\\a;b") == L"-d \"D:\\a\\;b\"");
    CHECK(terminal_arguments(L"D:\\x", L"{0caa0dad-35be-5f56-a8ff-afceeeaa6101}") ==
          L"-p \"{0caa0dad-35be-5f56-a8ff-afceeeaa6101}\" -d \"D:\\x\"");
}

TEST_CASE("windows_search_scope: forward slashes, doubled quotes")
{
    CHECK(windows_search_scope(L"C:\\Users\\x") == L"AND SCOPE='file:C:/Users/x'");
    CHECK(windows_search_scope(L"C:\\Users\\x\\") == L"AND SCOPE='file:C:/Users/x'");
    CHECK(windows_search_scope(L"C:\\") == L"AND SCOPE='file:C:/'");
    CHECK(windows_search_scope(L"D:\\Bob's") == L"AND SCOPE='file:D:/Bob''s'");
}

TEST_CASE("relative_to: only paths below the root")
{
    CHECK(relative_to(L"C:\\Docs", L"C:\\docs\\sub\\a.txt") == std::wstring{ L"sub\\a.txt" });
    CHECK(relative_to(L"C:\\Docs\\", L"C:\\Docs\\a.txt") == std::wstring{ L"a.txt" });
    CHECK(relative_to(L"C:\\", L"C:\\a.txt") == std::wstring{ L"a.txt" });
    CHECK_FALSE(relative_to(L"C:\\Docs", L"C:\\Docs2\\a.txt"));
    CHECK_FALSE(relative_to(L"C:\\Docs", L"C:\\Docs"));
}
