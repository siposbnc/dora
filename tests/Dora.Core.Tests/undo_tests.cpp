#include <doctest.h>

#include "dora/core/undo.h"

using namespace dora::core;

namespace
{
    UndoAction rename(std::wstring from, std::wstring to)
    {
        return { UndoKind::Rename, { { std::move(from), std::move(to) } } };
    }
}

TEST_CASE("undo: undo and redo move actions between the stacks")
{
    UndoHistory history;
    history.record(rename(L"C:\\a", L"C:\\b"));
    history.record(rename(L"C:\\b", L"C:\\c"));
    REQUIRE(history.undo_count() == 2);

    auto last = history.take_undo();
    REQUIRE(last);
    CHECK(last->steps.front().to == L"C:\\c");
    history.undone(*last);
    CHECK(history.undo_count() == 1);
    CHECK(history.redo_count() == 1);

    auto again = history.take_redo();
    REQUIRE(again);
    history.redone(*again);
    CHECK(history.undo_count() == 2);
    CHECK(history.redo_count() == 0);
}

TEST_CASE("undo: a new action clears redo, redoing does not")
{
    UndoHistory history;
    history.record(rename(L"C:\\a", L"C:\\b"));
    history.record(rename(L"C:\\x", L"C:\\y"));
    history.undone(*history.take_undo());
    history.undone(*history.take_undo());
    CHECK(history.redo_count() == 2);

    history.redone(*history.take_redo());
    CHECK(history.redo_count() == 1); // the other one can still be redone

    history.record(rename(L"C:\\p", L"C:\\q"));
    CHECK(history.redo_count() == 0);
    CHECK(history.undo_count() == 2);
}

TEST_CASE("undo: a failed undo drops the action")
{
    UndoHistory history;
    history.record(rename(L"C:\\a", L"C:\\b"));
    auto taken = history.take_undo();
    CHECK(taken);
    CHECK(history.undo_count() == 0);
    CHECK(history.redo_count() == 0);
    CHECK_FALSE(history.take_undo());
    CHECK_FALSE(history.take_redo());
}

TEST_CASE("undo: empty actions are ignored and the history is limited")
{
    UndoHistory history(3);
    history.record({ UndoKind::Copy, {} });
    CHECK(history.undo_count() == 0);
    for (int i = 0; i < 5; ++i) history.record(rename(L"C:\\" + std::to_wstring(i), L"C:\\n" + std::to_wstring(i)));
    CHECK(history.undo_count() == 3);
    CHECK(history.next_undo()->steps.front().from == L"C:\\4");
    history.take_undo();
    history.take_undo();
    CHECK(history.take_undo()->steps.front().from == L"C:\\2"); // 0 and 1 fell off
}

TEST_CASE("undo: descriptions")
{
    CHECK(describe(rename(L"a", L"b"), false) == L"Undo rename");
    UndoAction move{ UndoKind::Move, { { L"a", L"b" }, { L"c", L"d" }, { L"e", L"f" } } };
    CHECK(describe(move, true) == L"Redo move (3 items)");
    UndoAction folder{ UndoKind::Create, { { L"", L"C:\\New folder", {}, true } } };
    CHECK(describe(folder, false) == L"Undo new folder");
    UndoAction bin{ UndoKind::Recycle, { { L"C:\\a", L"" } } };
    CHECK(describe(bin, false) == L"Undo delete");
}
