#include "dora/core/folder_size.h"

#include "dora/core/enumerate.h"

#include <string>
#include <vector>

namespace dora::core
{
    namespace
    {
        constexpr std::uint32_t reparse_point = 0x400;          // FILE_ATTRIBUTE_REPARSE_POINT
        constexpr std::uint32_t offline = 0x1000;               // FILE_ATTRIBUTE_OFFLINE
        constexpr std::uint32_t recall_on_open = 0x40000;       // FILE_ATTRIBUTE_RECALL_ON_OPEN
        constexpr std::uint32_t recall_on_data_access = 0x400000; // FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS

        std::wstring join(std::wstring const& dir, std::wstring const& name)
        {
            return (!dir.empty() && dir.back() == L'\\') ? dir + name : dir + L"\\" + name;
        }
    }

    FolderSize measure_folder(std::wstring_view folder, std::stop_token stop)
    {
        FolderSize result;
        EnumerateOptions options;
        options.include_hidden = true;
        options.include_system = true;
        options.buffer_bytes = 64 * 1024;

        std::vector<std::wstring> pending{ std::wstring{ folder } };
        while (!pending.empty())
        {
            if (stop.stop_requested())
            {
                result.cancelled = true;
                return result;
            }
            const std::wstring current = std::move(pending.back());
            pending.pop_back();
            const auto listed = enumerate_directory(current, options, stop, [&](std::span<const FileEntry> batch) {
                for (auto const& entry : batch)
                {
                    if (!entry.is_directory())
                    {
                        ++result.files;
                        result.bytes += entry.size;
                        continue;
                    }
                    ++result.folders;
                    if (entry.attributes & reparse_point) continue; // a link: not followed
                    if (entry.attributes & (recall_on_open | recall_on_data_access | offline))
                    {
                        result.partial = true; // in the cloud only: opening it would fetch it
                        continue;
                    }
                    pending.push_back(join(current, entry.name));
                }
            });
            if (listed.cancelled)
            {
                result.cancelled = true;
                return result;
            }
            if (listed.error != 0) result.partial = true;
        }
        return result;
    }
}
