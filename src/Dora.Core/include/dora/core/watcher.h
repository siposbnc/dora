#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace dora::core
{
    // Watches one directory (not its subfolders) and reports that "something changed".
    //
    // Changes are coalesced: the callback runs once `quiet` after the last change, but at
    // least every `max_delay` while changes keep coming (a build writing thousands of files
    // must not starve the view). The callback runs on the watcher's own thread.
    //
    // It deliberately does not say *what* changed: re-listing a folder is fast and always
    // correct, while incremental updates break on buffer overflows, renames across folders
    // and network shares that only report "something".
    class DirectoryWatcher
    {
    public:
        using Callback = std::function<void()>;

        DirectoryWatcher(std::wstring_view directory, Callback on_change,
                         std::chrono::milliseconds quiet = std::chrono::milliseconds(150),
                         std::chrono::milliseconds max_delay = std::chrono::milliseconds(1000));
        ~DirectoryWatcher(); // stops and joins; no callback runs after it returns

        DirectoryWatcher(const DirectoryWatcher&) = delete;
        DirectoryWatcher& operator=(const DirectoryWatcher&) = delete;

        // False if the directory could not be watched (missing, no permission, or a file
        // system without change notifications). The view then simply does not live-update.
        [[nodiscard]] bool active() const noexcept;

    private:
        struct Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
