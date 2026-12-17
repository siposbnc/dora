#include <doctest.h>

#include "dora/core/folder_views.h"

using namespace dora::core;

TEST_CASE("folder views: remembered per folder, case and trailing backslash ignored")
{
    FolderViews views;
    FolderView icons{ 2, 150, { SortKey::Modified, false, true } };
    views.remember(L"C:\\Photos", icons);
    CHECK(views.find(L"c:\\photos\\") == icons);
    CHECK_FALSE(views.find(L"C:\\Photos\\2026").has_value());
    views.remember(L"C:\\", FolderView{});
    CHECK(views.find(L"c:\\").has_value());
    CHECK(views.forget(L"C:\\PHOTOS"));
    CHECK_FALSE(views.find(L"C:\\Photos").has_value());
}

TEST_CASE("folder views: the least recently changed go first past the limit")
{
    FolderViews views{ 2 };
    views.remember(L"C:\\a", FolderView{ 1 });
    views.remember(L"C:\\b", FolderView{ 2 });
    views.remember(L"C:\\a", FolderView{ 0 }); // a is now the newest
    views.remember(L"C:\\c", FolderView{ 2 });
    CHECK(views.size() == 2);
    CHECK_FALSE(views.find(L"C:\\b").has_value());
    CHECK(views.find(L"C:\\a").has_value());
}

TEST_CASE("folder views: save and load round trip, bad lines skipped")
{
    FolderViews views;
    views.remember(L"D:\\Music\\Ünïcode name", FolderView{ 2, 75, { SortKey::Size, false, false } });
    views.remember(L"\\\\nas\\share", FolderView{ 1, 100, { SortKey::Type, true, true } });
    FolderViews loaded;
    loaded.load(views.save() + L"garbage line\n9\t9\t9\t9\t9\tC:\\bad\n");
    CHECK(loaded.size() == 2);
    CHECK(loaded.find(L"d:\\music\\ünïcode name") == views.find(L"D:\\Music\\Ünïcode name"));
    CHECK(loaded.find(L"\\\\NAS\\share")->mode == 1);
}
