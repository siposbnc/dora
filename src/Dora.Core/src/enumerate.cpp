#include "dora/core/enumerate.h"

#include <windows.h>

#include <algorithm>
#include <memory>
#include <vector>

namespace dora::core
{
    namespace
    {
        struct HandleCloser
        {
            void operator()(HANDLE h) const noexcept
            {
                if (h && h != INVALID_HANDLE_VALUE) ::CloseHandle(h);
            }
        };
        using unique_handle = std::unique_ptr<void, HandleCloser>;

        struct FindCloser
        {
            void operator()(HANDLE h) const noexcept
            {
                if (h && h != INVALID_HANDLE_VALUE) ::FindClose(h);
            }
        };
        using unique_find = std::unique_ptr<void, FindCloser>;

        std::int64_t to_ticks(const LARGE_INTEGER& li) noexcept { return li.QuadPart; }

        std::int64_t to_ticks(const FILETIME& ft) noexcept
        {
            return static_cast<std::int64_t>((static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime);
        }

        bool is_dot_or_dotdot(std::wstring_view name) noexcept
        {
            return name == L"." || name == L"..";
        }

        bool passes_filter(std::uint32_t attributes, const EnumerateOptions& options) noexcept
        {
            const bool hidden = (attributes & FILE_ATTRIBUTE_HIDDEN) != 0;
            const bool system = (attributes & FILE_ATTRIBUTE_SYSTEM) != 0;
            if (hidden && system && !options.include_system) return false; // protected OS files
            if (hidden && !options.include_hidden) return false;
            return true;
        }

        // Fast path: one call returns as many entries as fit in the buffer, with sizes,
        // times and attributes. Works on NTFS, ReFS, FAT and SMB shares.
        // Returns false (and leaves result untouched) when the file system does not support it.
        bool enumerate_with_handle(const std::wstring& path, const EnumerateOptions& options,
                                   const std::stop_token& stop, const EntryBatchCallback& on_batch,
                                   EnumerateResult& result)
        {
            unique_handle dir{ ::CreateFileW(path.c_str(), FILE_LIST_DIRECTORY,
                                             FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr) };
            if (dir.get() == INVALID_HANDLE_VALUE)
            {
                dir.release();
                result.error = ::GetLastError();
                return true; // a real error, not "unsupported": report it
            }

            const std::size_t words = std::max<std::uint32_t>(options.buffer_bytes, 4096) / sizeof(std::uint64_t);
            std::vector<std::uint64_t> buffer(words); // 8-byte aligned, as the API requires
            std::vector<FileEntry> batch;
            batch.reserve(1024);

            bool first = true;
            for (;;)
            {
                if (stop.stop_requested())
                {
                    result.cancelled = true;
                    return true;
                }

                const auto info_class = first ? FileFullDirectoryRestartInfo : FileFullDirectoryInfo;
                if (!::GetFileInformationByHandleEx(dir.get(), info_class, buffer.data(),
                                                    static_cast<DWORD>(buffer.size() * sizeof(std::uint64_t))))
                {
                    const DWORD err = ::GetLastError();
                    if (err == ERROR_NO_MORE_FILES) return true;
                    if (first && (err == ERROR_INVALID_PARAMETER || err == ERROR_NOT_SUPPORTED ||
                                  err == ERROR_INVALID_FUNCTION))
                    {
                        return false; // fall back to FindFirstFileEx
                    }
                    result.error = err;
                    return true;
                }
                first = false;

                batch.clear();
                auto* bytes = reinterpret_cast<const std::byte*>(buffer.data());
                for (;;)
                {
                    const auto* info = reinterpret_cast<const FILE_FULL_DIR_INFO*>(bytes);
                    const std::wstring_view name{ info->FileName, info->FileNameLength / sizeof(wchar_t) };
                    if (!is_dot_or_dotdot(name) && passes_filter(info->FileAttributes, options))
                    {
                        FileEntry& e = batch.emplace_back();
                        e.name.assign(name);
                        e.attributes = info->FileAttributes;
                        e.size = e.is_directory() ? 0 : static_cast<std::uint64_t>(info->EndOfFile.QuadPart);
                        e.last_write = to_ticks(info->LastWriteTime);
                        e.creation = to_ticks(info->CreationTime);
                    }
                    if (info->NextEntryOffset == 0) break;
                    bytes += info->NextEntryOffset;
                }

                if (!batch.empty())
                {
                    result.count += batch.size();
                    on_batch(std::span<const FileEntry>{ batch });
                }
            }
        }

        void enumerate_with_find(const std::wstring& path, const EnumerateOptions& options,
                                 const std::stop_token& stop, const EntryBatchCallback& on_batch,
                                 EnumerateResult& result)
        {
            std::wstring pattern = path;
            if (!pattern.empty() && pattern.back() != L'\\') pattern += L'\\';
            pattern += L'*';

            WIN32_FIND_DATAW data{};
            unique_find find{ ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch,
                                                 nullptr, FIND_FIRST_EX_LARGE_FETCH) };
            if (find.get() == INVALID_HANDLE_VALUE)
            {
                find.release();
                const DWORD err = ::GetLastError();
                result.error = (err == ERROR_FILE_NOT_FOUND) ? 0 : err; // empty directory
                return;
            }

            std::vector<FileEntry> batch;
            batch.reserve(512);
            auto flush = [&] {
                if (batch.empty()) return;
                result.count += batch.size();
                on_batch(std::span<const FileEntry>{ batch });
                batch.clear();
            };

            do
            {
                const std::wstring_view name{ data.cFileName };
                if (!is_dot_or_dotdot(name) && passes_filter(data.dwFileAttributes, options))
                {
                    FileEntry& e = batch.emplace_back();
                    e.name.assign(name);
                    e.attributes = data.dwFileAttributes;
                    e.size = e.is_directory()
                                 ? 0
                                 : ((static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow);
                    e.last_write = to_ticks(data.ftLastWriteTime);
                    e.creation = to_ticks(data.ftCreationTime);
                }
                if (batch.size() == 512)
                {
                    flush();
                    if (stop.stop_requested())
                    {
                        result.cancelled = true;
                        return;
                    }
                }
            } while (::FindNextFileW(find.get(), &data));

            const DWORD err = ::GetLastError();
            flush();
            if (err != ERROR_NO_MORE_FILES) result.error = err;
        }
    }

    std::wstring to_extended_length_path(std::wstring_view path)
    {
        std::wstring p{ path };
        std::replace(p.begin(), p.end(), L'/', L'\\');

        if (p.starts_with(LR"(\\?\)") || p.starts_with(LR"(\\.\)")) return p;
        if (p.starts_with(LR"(\\)")) return LR"(\\?\UNC\)" + p.substr(2);
        const bool drive_absolute = p.size() >= 3 && p[1] == L':' && p[2] == L'\\' &&
                                    ((p[0] >= L'A' && p[0] <= L'Z') || (p[0] >= L'a' && p[0] <= L'z'));
        if (drive_absolute) return LR"(\\?\)" + p;
        return p;
    }

    EnumerateResult enumerate_directory(std::wstring_view directory, const EnumerateOptions& options,
                                        std::stop_token stop, const EntryBatchCallback& on_batch)
    {
        EnumerateResult result;
        const std::wstring path = to_extended_length_path(directory);
        if (!enumerate_with_handle(path, options, stop, on_batch, result))
        {
            enumerate_with_find(path, options, stop, on_batch, result);
        }
        return result;
    }
}
