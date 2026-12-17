#include <doctest.h>

#include "dora/core/batch_rename.h"

#include <unordered_map>

using namespace dora::core;

namespace
{
    std::vector<RenameItem> files(std::initializer_list<const wchar_t*> names)
    {
        std::vector<RenameItem> items;
        for (auto n : names) items.push_back(RenameItem{ n, false });
        return items;
    }
}

TEST_CASE("batch rename: replace text, case-insensitive by default, extension kept")
{
    RenameRule rule;
    rule.find = L"img_";
    rule.replace = L"Lisbon ";
    const auto items = files({ L"IMG_2041.jpg", L"notes.txt", L"img_img_.png" });
    const auto result = preview_renames(items, rule, {});
    CHECK(result.rows[0].new_name == L"Lisbon 2041.jpg");
    CHECK_FALSE(result.rows[1].changed());
    CHECK(result.rows[2].new_name == L"Lisbon Lisbon .png");
    CHECK(result.changes == 2);
    CHECK(result.problems == 0);

    rule.match_case = true;
    CHECK_FALSE(preview_renames(items, rule, {}).rows[0].changed());
}

TEST_CASE("batch rename: the extension changes only when asked; folders are whole names")
{
    RenameRule rule;
    rule.find = L"txt";
    rule.replace = L"md";
    std::vector<RenameItem> items{ { L"a.txt", false }, { L"txt.folder", true } };
    auto result = preview_renames(items, rule, {});
    CHECK_FALSE(result.rows[0].changed());
    CHECK(result.rows[1].new_name == L"md.folder");
    rule.include_extension = true;
    CHECK(preview_renames(items, rule, {}).rows[0].new_name == L"a.md");
}

TEST_CASE("batch rename: regular expressions with groups; a bad pattern is reported")
{
    RenameRule rule;
    rule.regex = true;
    rule.find = L"(\\d+)-(\\d+)";
    rule.replace = L"$2-$1";
    const auto items = files({ L"12-34.txt" });
    CHECK(preview_renames(items, rule, {}).rows[0].new_name == L"34-12.txt");
    rule.find = L"(unclosed";
    const auto bad = preview_renames(items, rule, {});
    CHECK(bad.pattern_error);
    CHECK_FALSE(bad.rows[0].changed());
}

TEST_CASE("batch rename: numbering pads to the widest number and keeps extensions")
{
    RenameRule rule;
    rule.mode = RenameMode::Number;
    rule.pattern = L"Trip {n}";
    std::vector<RenameItem> items;
    for (int i = 0; i < 12; ++i) items.push_back({ L"f" + std::to_wstring(i) + L".jpg", false });
    auto result = preview_renames(items, rule, {});
    CHECK(result.rows[0].new_name == L"Trip 01.jpg");
    CHECK(result.rows[11].new_name == L"Trip 12.jpg");
    rule.pattern = L"Trip";
    rule.start = 7;
    CHECK(preview_renames(files({ L"a.png", L"b.png" }), rule, {}).rows[1].new_name == L"Trip 8.png");
}

TEST_CASE("batch rename: problems are found")
{
    RenameRule rule;
    rule.find = L"a";
    rule.replace = L"";
    const std::vector<std::wstring> others{ L"B.TXT" };
    auto result = preview_renames(files({ L"ab.txt", L"b.txt" }), rule, others);
    CHECK(result.rows[0].problem == RenameProblem::Duplicate); // "b.txt" also stays as it is
    rule.find = L"x";
    rule.replace = L"?";
    CHECK(preview_renames(files({ L"x.txt" }), rule, {}).rows[0].problem == RenameProblem::InvalidCharacter);
    rule.replace = L"";
    CHECK(preview_renames(files({ L"x" }), rule, {}).rows[0].problem == RenameProblem::Empty);
    rule.find = L"q";
    rule.replace = L"b";
    CHECK(preview_renames(files({ L"q.txt" }), rule, others).rows[0].problem == RenameProblem::Exists);
    CHECK(check_name(L"nul.txt") == RenameProblem::Reserved);
    CHECK(check_name(L"COM3") == RenameProblem::Reserved);
    CHECK(check_name(L"COMPUTER") == RenameProblem::None);
    CHECK(check_name(L"name.") == RenameProblem::TrailingSpaceOrDot);
}

TEST_CASE("batch rename: case-only changes are allowed; swaps go through a temporary name")
{
    RenameRule rule;
    rule.find = L"photo";
    rule.replace = L"Photo";
    rule.match_case = true;
    auto result = preview_renames(files({ L"photo.jpg" }), rule, {});
    CHECK(result.rows[0].problem == RenameProblem::None);
    CHECK(rename_steps(result.rows).size() == 1);

    // a -> b, b -> a: applying the steps in order to a set of names never collides.
    std::vector<RenamePreview> rows{ { L"a.txt", L"b.txt" }, { L"b.txt", L"c.txt" }, { L"c.txt", L"a.txt" } };
    auto steps = rename_steps(rows);
    std::unordered_map<std::wstring, int> folder{ { L"a.txt", 1 }, { L"b.txt", 2 }, { L"c.txt", 3 } };
    for (auto const& [from, to] : steps)
    {
        REQUIRE(folder.contains(from));
        REQUIRE_FALSE(folder.contains(to));
        folder[to] = folder[from];
        folder.erase(from);
    }
    CHECK(folder[L"b.txt"] == 1);
    CHECK(folder[L"c.txt"] == 2);
    CHECK(folder[L"a.txt"] == 3);
    CHECK(folder.size() == 3);
}
