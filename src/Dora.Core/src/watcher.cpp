#include "dora/core/watcher.h"
#include "dora/core/enumerate.h"

#include <windows.h>

#include <atomic>
#include <thread>
#include <vector>

namespace dora::core
{
    struct DirectoryWatcher::Impl
    {
        HANDLE directory = INVALID_HANDLE_VALUE;
        HANDLE io_event = nullptr;
        HANDLE stop_event = nullptr;
        Callback on_change;
        std::chrono::milliseconds quiet;
        std::chrono::milliseconds max_delay;
        std::thread thread;
        bool ok = false;
        std::vector<std::uint64_t> buffer = std::vector<std::uint64_t>(64 * 1024 / sizeof(std::uint64_t)); // DWORD-aligned
        OVERLAPPED overlapped{};

        static constexpr DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                                        FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE |
                                        FILE_NOTIFY_CHANGE_ATTRIBUTES | FILE_NOTIFY_CHANGE_CREATION;

        bool arm()
        {
            ::ResetEvent(io_event);
            overlapped = {};
            overlapped.hEvent = io_event;
            return ::ReadDirectoryChangesW(directory, buffer.data(), static_cast<DWORD>(buffer.size() * sizeof(std::uint64_t)),
                                           FALSE, filter, nullptr, &overlapped, nullptr) != FALSE;
        }

        ~Impl()
        {
            if (stop_event) ::SetEvent(stop_event);
            if (thread.joinable()) thread.join();
            if (directory != INVALID_HANDLE_VALUE) ::CloseHandle(directory);
            if (io_event) ::CloseHandle(io_event);
            if (stop_event) ::CloseHandle(stop_event);
        }

        void run()
        {
            using clock = std::chrono::steady_clock;
            bool pending = false;
            clock::time_point first_change{};
            clock::time_point last_change{};

            for (;;)
            {
                DWORD timeout = INFINITE;
                if (pending)
                {
                    const auto now = clock::now();
                    const auto due = std::min(last_change + quiet, first_change + max_delay);
                    timeout = now >= due ? 0 : static_cast<DWORD>(std::chrono::duration_cast<std::chrono::milliseconds>(due - now).count());
                }

                HANDLE handles[]{ stop_event, io_event };
                const DWORD wait = ::WaitForMultipleObjects(2, handles, FALSE, timeout);
                if (wait == WAIT_OBJECT_0) break; // stop

                if (wait == WAIT_OBJECT_0 + 1)
                {
                    DWORD bytes = 0;
                    const bool ok_io = ::GetOverlappedResult(directory, &overlapped, &bytes, FALSE) != FALSE;
                    // bytes == 0 means the buffer overflowed: still "something changed".
                    const auto now = clock::now();
                    if (!pending) first_change = now;
                    pending = true;
                    last_change = now;
                    if (!ok_io && ::GetLastError() != ERROR_NOTIFY_ENUM_DIR) break; // directory gone, share dropped...
                    if (!arm()) break;
                    continue;
                }

                if (wait == WAIT_TIMEOUT && pending)
                {
                    pending = false;
                    on_change();
                    continue;
                }
                break; // WAIT_FAILED
            }

            ::CancelIoEx(directory, &overlapped);
            DWORD ignored = 0;
            ::GetOverlappedResult(directory, &overlapped, &ignored, TRUE);
            // The folder itself may have been deleted or renamed: let the view find out.
            if (pending || ::WaitForSingleObject(stop_event, 0) != WAIT_OBJECT_0) on_change();
        }
    };

    DirectoryWatcher::DirectoryWatcher(std::wstring_view directory, Callback on_change, std::chrono::milliseconds quiet,
                                       std::chrono::milliseconds max_delay)
        : m_impl(std::make_unique<Impl>())
    {
        auto& impl = *m_impl;
        impl.on_change = std::move(on_change);
        impl.quiet = quiet;
        impl.max_delay = max_delay;

        const std::wstring path = to_extended_length_path(directory);
        impl.directory = ::CreateFileW(path.c_str(), FILE_LIST_DIRECTORY,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                       FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (impl.directory == INVALID_HANDLE_VALUE) return;
        impl.io_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        impl.stop_event = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!impl.io_event || !impl.stop_event) return;

        // Start listening before the constructor returns, so no change made right after it is missed.
        if (!impl.arm()) return;
        impl.ok = true;
        impl.thread = std::thread([&impl] { impl.run(); });
    }

    DirectoryWatcher::~DirectoryWatcher() = default;

    bool DirectoryWatcher::active() const noexcept
    {
        return m_impl && m_impl->ok;
    }
}
