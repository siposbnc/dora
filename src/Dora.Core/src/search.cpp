#include "dora/core/search.h"

#include <windows.h>
#include <shlwapi.h>

#include <string>
#include <vector>

namespace dora::core
{
    bool name_matches(std::wstring_view name, std::wstring_view pattern)
    {
        if (pattern.empty()) return true;
        const std::wstring p{ pattern };
        if (p.find_first_of(L"*?") != std::wstring::npos)
        {
            const std::wstring n{ name };
            return ::PathMatchSpecExW(n.c_str(), p.c_str(), PMSF_NORMAL) == S_OK;
        }
        // Case-insensitive "contains", by the same rules Windows uses for file names.
        return ::FindNLSStringEx(LOCALE_NAME_INVARIANT, FIND_FROMSTART | NORM_IGNORECASE, name.data(),
                                 static_cast<int>(name.size()), pattern.data(), static_cast<int>(pattern.size()), nullptr,
                                 nullptr, nullptr, 0) >= 0;
    }

    EnumerateResult search_tree(std::wstring_view root, std::wstring_view pattern, SearchOptions const& options,
                                std::stop_token stop, EntryBatchCallback const& on_batch,
                                std::function<void(std::size_t)> const& progress)
    {
        EnumerateResult total;
        std::wstring base{ root };
        if (!base.empty() && base.back() == L'\\') base.pop_back();

        EnumerateOptions listing;
        listing.include_hidden = options.include_hidden;
        listing.include_system = options.include_system;

        std::vector<std::wstring> pending{ L"" }; // folders to visit, relative to root
        std::size_t scanned = 0;
        std::vector<FileEntry> found;
        found.reserve(256);

        while (!pending.empty())
        {
            if (stop.stop_requested())
            {
                total.cancelled = true;
                return total;
            }
            const std::wstring relative = std::move(pending.back());
            pending.pop_back();
            const std::wstring folder = relative.empty() ? base : base + L"\\" + relative;
            const std::wstring prefix = relative.empty() ? std::wstring{} : relative + L"\\";

            const auto result = enumerate_directory(folder, listing, stop, [&](std::span<const FileEntry> batch) {
                for (auto const& e : batch)
                {
                    if (e.is_directory() && !e.is_reparse_point()) pending.push_back(prefix + e.name);
                    if (total.count + found.size() < options.max_results && name_matches(e.name, pattern))
                    {
                        FileEntry hit = e;
                        hit.name = prefix + e.name;
                        found.push_back(std::move(hit));
                    }
                }
            });
            if (relative.empty() && result.error != 0)
            {
                total.error = result.error; // the root itself could not be opened
                return total;
            }
            ++scanned;
            if (!found.empty())
            {
                total.count += found.size();
                on_batch(std::span<const FileEntry>{ found });
                found.clear();
            }
            if (progress) progress(scanned);
            if (total.count >= options.max_results) break;
        }
        return total;
    }
}
