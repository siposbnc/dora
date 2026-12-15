#pragma once

#include "dora/core/file_entry.h"

#include <cstdint>
#include <functional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace dora::core
{
    struct EnumerateOptions
    {
        bool include_hidden = false;
        bool include_system = false;
        // Size of the buffer handed to the file system per call. Larger = fewer round trips,
        // which matters most on network shares.
        std::uint32_t buffer_bytes = 256 * 1024;
    };

    struct EnumerateResult
    {
        std::uint32_t error = 0;     // Win32 error code; 0 on success
        std::size_t count = 0;       // entries delivered
        bool cancelled = false;
    };

    // Called with each batch of entries as soon as the file system returns it.
    // Runs on the enumerating thread; the span is only valid during the call.
    using EntryBatchCallback = std::function<void(std::span<const FileEntry>)>;

    // Lists the immediate children of `directory` (no recursion). Never throws for I/O
    // errors: they come back in EnumerateResult::error. Checks `stop` between batches.
    // Must not be called on a UI thread: it blocks on I/O.
    EnumerateResult enumerate_directory(std::wstring_view directory,
                                        const EnumerateOptions& options,
                                        std::stop_token stop,
                                        const EntryBatchCallback& on_batch);

    // Adds the \\?\ (or \\?\UNC\) prefix so paths longer than MAX_PATH work.
    // Returns the path unchanged if it already has a prefix or is relative.
    std::wstring to_extended_length_path(std::wstring_view path);
}
