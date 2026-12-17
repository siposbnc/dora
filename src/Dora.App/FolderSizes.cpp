#include "pch.h"
#include "FolderSizes.h"

#include <thread>
#include <unordered_map>

namespace dora::app::folder_sizes
{
    namespace
    {
        using clock = std::chrono::steady_clock;
        constexpr auto fresh_for = std::chrono::minutes(2);
        constexpr std::size_t max_cached = 50000;

        struct Cache
        {
            std::mutex mutex;
            std::unordered_map<std::wstring, Known> known; // upper-case full path
        };
        Cache& cache()
        {
            static Cache instance;
            return instance;
        }

        std::wstring key_of(std::wstring path)
        {
            while (path.size() > 3 && path.back() == L'\\') path.pop_back();
            if (!path.empty()) ::CharUpperBuffW(path.data(), static_cast<DWORD>(path.size()));
            return path;
        }

        void remember(std::wstring const& path, ::dora::core::FolderSize const& size)
        {
            auto& c = cache();
            std::scoped_lock lock{ c.mutex };
            if (c.known.size() > max_cached) c.known.clear(); // bounded
            c.known[key_of(path)] = Known{ size, clock::now() };
        }
    }

    std::optional<Known> Cached(std::wstring const& path)
    {
        auto& c = cache();
        std::scoped_lock lock{ c.mutex };
        if (auto it = c.known.find(key_of(path)); it != c.known.end()) return it->second;
        return std::nullopt;
    }

    bool Fresh(Known const& known)
    {
        return clock::now() - known.measured < fresh_for;
    }

    bool Measurable(std::wstring const& folder)
    {
        // "C:\..." only: UNC paths are network shares, "::{...}" and "shell:" are virtual places.
        if (folder.size() < 2 || folder[1] != L':' || !::iswalpha(folder[0])) return false;
        const wchar_t root[]{ folder[0], L':', L'\\', 0 };
        const UINT type = ::GetDriveTypeW(root);
        return type == DRIVE_FIXED || type == DRIVE_REMOVABLE || type == DRIVE_RAMDISK;
    }

    void Measure(std::vector<std::wstring> paths, std::stop_token stop, std::function<void(Results, bool done)> report)
    {
        std::thread([paths = std::move(paths), stop = std::move(stop), report = std::move(report)]() {
            // Low I/O and CPU priority: the person's own work on the disk comes first.
            ::SetThreadPriority(::GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);
            Results batch;
            auto last_report = clock::now();
            for (auto const& path : paths)
            {
                if (stop.stop_requested()) break;
                const auto size = ::dora::core::measure_folder(path, stop);
                if (size.cancelled) break;
                remember(path, size);
                batch.emplace_back(path, size);
                if (clock::now() - last_report > std::chrono::milliseconds(250))
                {
                    report(std::move(batch), false);
                    batch.clear();
                    last_report = clock::now();
                }
            }
            ::SetThreadPriority(::GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
            if (!stop.stop_requested()) report(std::move(batch), true);
        }).detach();
    }
}
