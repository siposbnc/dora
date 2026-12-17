#include <doctest.h>

#include "dora/core/folder_size.h"

#include <windows.h>

#include <filesystem>
#include <fstream>
#include <string>

using namespace dora::core;
namespace fs = std::filesystem;

namespace
{
    struct TempTree
    {
        fs::path root;
        TempTree()
        {
            root = fs::temp_directory_path() / (L"dora-size-" + std::to_wstring(::GetCurrentProcessId()) + L"-" + std::to_wstring(::GetTickCount64()));
            fs::create_directories(root / L"a" / L"b");
            fs::create_directories(root / L"empty");
            write(root / L"one.bin", 100);
            write(root / L"a" / L"two.bin", 250);
            write(root / L"a" / L"b" / L"three.bin", 1000);
        }
        ~TempTree()
        {
            std::error_code ec;
            fs::remove_all(root, ec);
        }
        static void write(fs::path const& path, std::size_t bytes)
        {
            std::ofstream out(path, std::ios::binary);
            out << std::string(bytes, 'x');
        }
    };
}

TEST_CASE("folder size: adds up files at every depth")
{
    TempTree tree;
    const auto size = measure_folder(tree.root.wstring(), {});
    CHECK(size.bytes == 1350);
    CHECK(size.files == 3);
    CHECK(size.folders == 3); // a, a\b, empty
    CHECK_FALSE(size.partial);
    CHECK_FALSE(size.cancelled);
}

TEST_CASE("folder size: an empty folder is zero")
{
    TempTree tree;
    const auto size = measure_folder((tree.root / L"empty").wstring(), {});
    CHECK(size.bytes == 0);
    CHECK(size.files == 0);
    CHECK(size.folders == 0);
}

TEST_CASE("folder size: junctions are counted, not followed")
{
    TempTree tree;
    // A junction back to the root would loop forever if followed.
    const auto link = (tree.root / L"a" / L"loop").wstring();
    const std::wstring command = L"cmd /c mklink /J \"" + link + L"\" \"" + tree.root.wstring() + L"\" >nul 2>&1";
    _wsystem(command.c_str());
    if (!fs::exists(link))
    {
        MESSAGE("could not make a junction here; skipped");
        return;
    }
    const auto size = measure_folder(tree.root.wstring(), {});
    CHECK(size.bytes == 1350);
    CHECK(size.folders == 4);
}

TEST_CASE("folder size: stops when asked")
{
    TempTree tree;
    std::stop_source stop;
    stop.request_stop();
    const auto size = measure_folder(tree.root.wstring(), stop.get_token());
    CHECK(size.cancelled);
}

TEST_CASE("folder size: a missing folder is partial, not an error")
{
    const auto size = measure_folder(L"C:\\this folder does not exist 7f3a", {});
    CHECK(size.partial);
    CHECK(size.bytes == 0);
}
