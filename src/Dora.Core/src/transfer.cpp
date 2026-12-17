#include "dora/core/transfer.h"

#include "dora/core/enumerate.h"
#include "dora/core/sort.h"

#include <windows.h>

#include <algorithm>
#include <cstring>

namespace dora::core
{
    namespace
    {
        std::wstring xp(std::wstring const& path)
        {
            return to_extended_length_path(path);
        }

        std::wstring join(std::wstring const& folder, std::wstring const& name)
        {
            if (!folder.empty() && folder.back() == L'\\') return folder + name;
            return folder + L'\\' + name;
        }

        std::wstring parent_of(std::wstring const& path)
        {
            const auto slash = path.find_last_of(L'\\');
            if (slash == std::wstring::npos) return {};
            if (slash == 2 && path.size() > 1 && path[1] == L':') return path.substr(0, 3); // "C:\"
            return path.substr(0, slash);
        }

        std::wstring leaf_of(std::wstring const& path)
        {
            const auto slash = path.find_last_of(L'\\');
            return slash == std::wstring::npos ? path : path.substr(slash + 1);
        }

        std::wstring upper(std::wstring text)
        {
            if (!text.empty()) ::CharUpperBuffW(text.data(), static_cast<DWORD>(text.size()));
            return text;
        }

        std::wstring trimmed(std::wstring path)
        {
            while (path.size() > 3 && path.back() == L'\\') path.pop_back();
            return path;
        }

        bool same_path(std::wstring const& a, std::wstring const& b)
        {
            return upper(trimmed(a)) == upper(trimmed(b));
        }

        // `path` is `folder` or somewhere inside it.
        bool inside(std::wstring const& path, std::wstring const& folder)
        {
            const auto p = upper(trimmed(path)), f = upper(trimmed(folder));
            if (p == f) return true;
            const auto prefix = f.back() == L'\\' ? f : f + L'\\';
            return p.starts_with(prefix);
        }

        // "C:\" or "\\server\share\": paths on different roots can't be renamed into each other.
        // (A volume mounted in a folder is caught when MoveFileEx says ERROR_NOT_SAME_DEVICE.)
        std::wstring root_of(std::wstring const& path)
        {
            if (path.size() >= 2 && path[1] == L':') return upper(path.substr(0, 2));
            if (path.starts_with(L"\\\\"))
            {
                const auto server_end = path.find(L'\\', 2);
                if (server_end == std::wstring::npos) return upper(path);
                const auto share_end = path.find(L'\\', server_end + 1);
                return upper(path.substr(0, share_end));
            }
            return upper(path);
        }

        struct Info
        {
            DWORD attributes = 0;
            std::uint64_t size = 0;
            DWORD tag = 0; // reparse tag
        };

        std::optional<Info> stat(std::wstring const& path)
        {
            WIN32_FIND_DATAW data{};
            HANDLE find = ::FindFirstFileExW(xp(path).c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
            if (find != INVALID_HANDLE_VALUE)
            {
                ::FindClose(find);
                Info info;
                info.attributes = data.dwFileAttributes;
                info.size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                info.tag = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? data.dwReserved0 : 0;
                return info;
            }
            WIN32_FILE_ATTRIBUTE_DATA attr{}; // roots ("C:\") can't be found by FindFirstFile
            if (!::GetFileAttributesExW(xp(path).c_str(), GetFileExInfoStandard, &attr)) return std::nullopt;
            Info info;
            info.attributes = attr.dwFileAttributes;
            info.size = (static_cast<std::uint64_t>(attr.nFileSizeHigh) << 32) | attr.nFileSizeLow;
            return info;
        }

        DWORD attributes_of(std::wstring const& path)
        {
            return ::GetFileAttributesW(xp(path).c_str());
        }

        bool is_folder(DWORD attributes)
        {
            return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
        }

        // A symbolic link or junction: copied or moved as the link, never followed. (Cloud
        // placeholders are reparse points too, with other tags: those are ordinary items.)
        bool is_link(Info const& info)
        {
            return (info.attributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                   (info.tag == IO_REPARSE_TAG_SYMLINK || info.tag == IO_REPARSE_TAG_MOUNT_POINT);
        }

        struct Child
        {
            std::wstring name;
            Info info;
        };

        std::vector<Child> children_of(std::wstring const& folder, DWORD* error = nullptr)
        {
            std::vector<Child> list;
            WIN32_FIND_DATAW data{};
            HANDLE find = ::FindFirstFileExW(xp(join(folder, L"*")).c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr,
                                             FIND_FIRST_EX_LARGE_FETCH);
            if (find == INVALID_HANDLE_VALUE)
            {
                if (error) *error = ::GetLastError();
                return list;
            }
            do
            {
                if (data.cFileName[0] == L'.' && (data.cFileName[1] == 0 || (data.cFileName[1] == L'.' && data.cFileName[2] == 0))) continue;
                Child child;
                child.name = data.cFileName;
                child.info.attributes = data.dwFileAttributes;
                child.info.size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
                child.info.tag = (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? data.dwReserved0 : 0;
                list.push_back(std::move(child));
            } while (::FindNextFileW(find, &data));
            ::FindClose(find);
            return list;
        }

        void copy_folder_times(std::wstring const& source, std::wstring const& target)
        {
            auto open = [](std::wstring const& path, DWORD access) {
                return ::CreateFileW(xp(path).c_str(), access, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_BACKUP_SEMANTICS, nullptr);
            };
            HANDLE from = open(source, FILE_READ_ATTRIBUTES);
            if (from == INVALID_HANDLE_VALUE) return;
            FILETIME created{}, accessed{}, written{};
            const bool ok = ::GetFileTime(from, &created, &accessed, &written) != FALSE;
            ::CloseHandle(from);
            if (!ok) return;
            HANDLE to = open(target, FILE_WRITE_ATTRIBUTES);
            if (to == INVALID_HANDLE_VALUE) return;
            ::SetFileTime(to, &created, &accessed, &written);
            ::CloseHandle(to);
        }

        DWORD CALLBACK copy_progress(LARGE_INTEGER, LARGE_INTEGER transferred, LARGE_INTEGER, LARGE_INTEGER, DWORD, DWORD, HANDLE, HANDLE,
                                     LPVOID data)
        {
            auto job = static_cast<TransferJob*>(data);
            return job->on_copy_progress(static_cast<std::uint64_t>(transferred.QuadPart)) ? PROGRESS_CONTINUE : PROGRESS_CANCEL;
        }

        std::pair<std::wstring, std::wstring> split_name(std::wstring const& name, bool folder)
        {
            if (folder) return { name, {} };
            const std::wstring ext{ extension_of(name) };
            return { name.substr(0, name.size() - ext.size()), ext };
        }
    }

    std::wstring copy_name(std::wstring const& name, bool folder, std::function<bool(std::wstring const&)> const& exists)
    {
        const auto [base, ext] = split_name(name, folder);
        for (int n = 1; n < 100000; ++n)
        {
            auto candidate = base + L" - Copy" + (n == 1 ? std::wstring{} : L" (" + std::to_wstring(n) + L")") + ext;
            if (!exists(candidate)) return candidate;
        }
        return base + L" - Copy" + ext;
    }

    std::wstring keep_both_name(std::wstring const& name, bool folder, std::function<bool(std::wstring const&)> const& exists)
    {
        const auto [base, ext] = split_name(name, folder);
        for (int n = 2; n < 100000; ++n)
        {
            auto candidate = base + L" (" + std::to_wstring(n) + L")" + ext;
            if (!exists(candidate)) return candidate;
        }
        return name;
    }

    // ---- job -----------------------------------------------------------------------------------

    TransferJob::TransferJob(std::uint64_t id, std::vector<std::wstring> sources, std::wstring destination, bool move, TransferOptions options)
        : m_id(id), m_sources(std::move(sources)), m_destination(std::move(destination)), m_move(move), m_options(options)
    {
        for (auto const& source : m_sources) m_work.push_back(Work{ source, {}, std::nullopt, true });
    }

    TransferState TransferJob::state() const
    {
        std::scoped_lock lock{ m_mutex };
        return m_state;
    }

    TransferSnapshot TransferJob::snapshot() const
    {
        TransferSnapshot s;
        s.id = m_id;
        s.move = m_move;
        s.items = m_sources.size();
        s.destination = m_destination;
        s.paused = m_paused.load();
        s.verifying = m_verifying.load();
        s.bytes_done = m_bytes_done.load();
        s.bytes_total = m_bytes_total.load();
        s.files_done = m_files_done.load();
        s.files_total = m_files_total.load();
        std::scoped_lock lock{ m_mutex };
        s.state = m_state;
        s.current = m_current;
        s.clashes = m_clashes.size();
        s.failures = m_failures;
        return s;
    }

    std::vector<std::pair<std::wstring, std::wstring>> TransferJob::take_done()
    {
        std::scoped_lock lock{ m_mutex };
        std::vector<std::pair<std::wstring, std::wstring>> fresh(m_done.begin() + static_cast<std::ptrdiff_t>(m_done_taken), m_done.end());
        m_done_taken = m_done.size();
        return fresh;
    }

    std::vector<TransferFailure> TransferJob::take_failures()
    {
        std::scoped_lock lock{ m_mutex };
        return std::exchange(m_failures, {});
    }

    bool TransferJob::has_work() const
    {
        return !m_work.empty();
    }

    void TransferJob::wait_while_paused()
    {
        if (!m_paused.load()) return;
        std::unique_lock lock{ m_mutex };
        m_resume.wait(lock, [&] { return !m_paused.load() || m_cancel.load(); });
    }

    bool TransferJob::on_copy_progress(std::uint64_t transferred)
    {
        m_bytes_done.store(m_file_base + transferred);
        wait_while_paused();
        return !stopping();
    }

    void TransferJob::fail(std::wstring const& source, std::wstring const& target, std::uint32_t error, bool top)
    {
        std::scoped_lock lock{ m_mutex };
        m_failures.push_back(TransferFailure{ source, target, error, top });
    }

    void TransferJob::finished_item(std::wstring const& source, std::wstring const& target, bool top)
    {
        if (!top) return;
        std::scoped_lock lock{ m_mutex };
        m_done.emplace_back(source, target);
    }

    void TransferJob::count(std::wstring const& source, bool same_volume_move)
    {
        auto info = stat(source);
        if (!info) return;
        if (!is_folder(info->attributes) || is_link(*info))
        {
            m_files_total += 1;
            m_bytes_total += is_folder(info->attributes) ? 0 : info->size;
            return;
        }
        // A folder moved within its drive to a free name is one rename.
        if (same_volume_move && attributes_of(join(m_destination, leaf_of(source))) == INVALID_FILE_ATTRIBUTES)
        {
            m_files_total += 1;
            return;
        }
        std::vector<std::wstring> folders{ source };
        while (!folders.empty() && !stopping())
        {
            const auto folder = std::move(folders.back());
            folders.pop_back();
            for (auto const& child : children_of(folder))
            {
                if (is_folder(child.info.attributes) && !is_link(child.info)) folders.push_back(join(folder, child.name));
                else
                {
                    m_files_total += 1;
                    m_bytes_total += is_folder(child.info.attributes) ? 0 : child.info.size;
                }
            }
        }
    }

    void TransferJob::run()
    {
        {
            std::scoped_lock lock{ m_mutex };
            if (m_cancel.load())
            {
                m_state = TransferState::Cancelled;
                m_work.clear();
                return;
            }
            m_state = m_counted ? TransferState::Running : TransferState::Counting;
        }
        if (!m_counted)
        {
            for (auto const& source : m_sources)
            {
                if (stopping()) break;
                count(source, m_move && root_of(source) == root_of(m_destination));
            }
            std::scoped_lock lock{ m_mutex };
            m_counted = true;
            m_state = TransferState::Running;
        }

        for (;;)
        {
            Work work;
            {
                std::scoped_lock lock{ m_mutex };
                if (m_work.empty() || m_cancel.load()) break;
                work = std::move(m_work.front());
                m_work.pop_front();
            }
            const auto& to = work.target.empty() ? m_destination : work.target;
            process(work, m_move && root_of(work.source) == root_of(to));
        }

        std::scoped_lock lock{ m_mutex };
        m_current.clear();
        m_verifying = false;
        if (m_cancel.load())
        {
            m_state = TransferState::Cancelled;
            m_work.clear();
            m_clashes.clear();
            return;
        }
        if (!m_clashes.empty())
        {
            m_state = TransferState::NeedsAnswer;
            return;
        }
        // Moved-from folders whose content has all gone (deepest first; a folder that still has
        // something in it stays).
        for (auto it = m_leftover_folders.rbegin(); it != m_leftover_folders.rend(); ++it) ::RemoveDirectoryW(xp(*it).c_str());
        m_leftover_folders.clear();
        m_state = TransferState::Done;
    }

    void TransferJob::process(Work const& work, bool same_volume)
    {
        if (stopping()) return;
        wait_while_paused();
        if (stopping()) return;

        auto info = stat(work.source);
        if (!info)
        {
            const DWORD error = ::GetLastError();
            fail(work.source, work.target, error ? error : ERROR_FILE_NOT_FOUND, work.top);
            return;
        }
        const bool folder = is_folder(info->attributes);
        const bool link = is_link(*info);
        std::wstring target = work.target;
        if (work.top && target.empty())
        {
            const auto name = leaf_of(work.source);
            if (same_path(parent_of(work.source), m_destination))
            {
                if (m_move)
                {
                    m_files_done += 1; // moving into the folder it is in: nothing to do
                    m_bytes_done += folder ? 0 : info->size;
                    return;
                }
                // Copying into its own folder makes "name - Copy", like Explorer.
                target = join(m_destination, copy_name(name, folder && !link, [&](std::wstring const& n) {
                                  return attributes_of(join(m_destination, n)) != INVALID_FILE_ATTRIBUTES;
                              }));
            }
            else
            {
                target = join(m_destination, name);
            }
            if (folder && !link && inside(m_destination, work.source))
            {
                fail(work.source, target, transfer_error_into_itself, true);
                return;
            }
        }
        {
            std::scoped_lock lock{ m_mutex };
            m_current = work.source;
        }
        if (folder && !link) process_folder(work.source, target, same_volume, work.top);
        else process_file(work.source, target, folder ? 0 : info->size, info->attributes, folder && link, work.choice, same_volume, work.top);
    }

    void TransferJob::process_folder(std::wstring const& source, std::wstring const& target, bool same_volume, bool top)
    {
        const DWORD existing = attributes_of(target);
        if (m_move && same_volume && existing == INVALID_FILE_ATTRIBUTES)
        {
            if (::MoveFileExW(xp(source).c_str(), xp(target).c_str(), 0))
            {
                m_files_done += 1;
                finished_item(source, target, top);
                return;
            }
            const DWORD error = ::GetLastError();
            if (error != ERROR_NOT_SAME_DEVICE)
            {
                fail(source, target, error, top);
                return;
            }
            same_volume = false; // another volume mounted in a folder: copy, then delete
        }
        if (existing == INVALID_FILE_ATTRIBUTES)
        {
            if (!::CreateDirectoryExW(xp(source).c_str(), xp(target).c_str(), nullptr) && ::GetLastError() != ERROR_ALREADY_EXISTS)
            {
                fail(source, target, ::GetLastError(), top);
                return;
            }
        }
        else if (!is_folder(existing))
        {
            fail(source, target, transfer_error_type_clash, top);
            return;
        }

        DWORD error = 0;
        const auto children = children_of(source, &error);
        if (children.empty() && error != 0 && error != ERROR_FILE_NOT_FOUND && error != ERROR_NO_MORE_FILES)
        {
            fail(source, target, error, top);
            return;
        }
        for (auto const& child : children)
        {
            if (stopping()) return;
            process(Work{ join(source, child.name), join(target, child.name), std::nullopt, false }, same_volume);
        }
        if (stopping()) return;
        copy_folder_times(source, target);
        if (m_move)
        {
            std::scoped_lock lock{ m_mutex };
            m_leftover_folders.push_back(source);
        }
        finished_item(source, target, top);
    }

    void TransferJob::process_file(std::wstring const& source, std::wstring target, std::uint64_t size, std::uint32_t attributes,
                                   bool folder_link, std::optional<ClashChoice> choice, bool same_volume, bool top)
    {
        const DWORD existing = attributes_of(target);
        bool replace = false;
        if (existing != INVALID_FILE_ATTRIBUTES)
        {
            if (same_path(source, target))
            {
                m_files_done += 1;
                m_bytes_done += size;
                return;
            }
            if (is_folder(existing) != folder_link)
            {
                fail(source, target, transfer_error_type_clash, top);
                return;
            }
            if (!choice)
            {
                std::scoped_lock lock{ m_mutex };
                m_clashes.push_back(Work{ source, target, std::nullopt, top });
                return;
            }
            switch (*choice)
            {
            case ClashChoice::Skip:
                m_files_done += 1;
                m_bytes_done += size;
                return;
            case ClashChoice::KeepBoth:
            {
                const auto folder = parent_of(target);
                target = join(folder, keep_both_name(leaf_of(target), folder_link, [&](std::wstring const& n) {
                                  return attributes_of(join(folder, n)) != INVALID_FILE_ATTRIBUTES;
                              }));
                break;
            }
            case ClashChoice::Replace:
                replace = true;
                if (existing & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))
                    ::SetFileAttributesW(xp(target).c_str(), existing & ~(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
                break;
            }
        }

        m_file_base = m_bytes_done.load();
        if (m_move && same_volume)
        {
            if (::MoveFileExW(xp(source).c_str(), xp(target).c_str(), replace ? MOVEFILE_REPLACE_EXISTING : 0))
            {
                m_bytes_done = m_file_base + size;
                m_files_done += 1;
                finished_item(source, target, top);
                return;
            }
            const DWORD error = ::GetLastError();
            if (error != ERROR_NOT_SAME_DEVICE)
            {
                fail(source, target, error, top);
                return;
            }
        }
        if (folder_link && (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        {
            // A junction can't be copied as a link by CopyFileEx; a folder symbolic link can.
            auto info = stat(source);
            if (info && info->tag == IO_REPARSE_TAG_MOUNT_POINT)
            {
                fail(source, target, transfer_error_folder_link, top);
                return;
            }
        }
        if (!copy_one(source, target, replace, (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0, top)) return;
        if (m_options.verify && !folder_link && !(attributes & FILE_ATTRIBUTE_REPARSE_POINT))
        {
            m_verifying = true;
            const bool same = verify_one(source, target);
            m_verifying = false;
            if (stopping()) return;
            if (!same)
            {
                fail(source, target, transfer_error_mismatch, top);
                return;
            }
        }
        if (m_move)
        {
            if (attributes & FILE_ATTRIBUTE_READONLY) ::SetFileAttributesW(xp(source).c_str(), attributes & ~FILE_ATTRIBUTE_READONLY);
            const BOOL removed = folder_link ? ::RemoveDirectoryW(xp(source).c_str()) : ::DeleteFileW(xp(source).c_str());
            if (!removed)
            {
                fail(source, target, ::GetLastError(), top);
                return;
            }
        }
        m_bytes_done = m_file_base + size;
        m_files_done += 1;
        finished_item(source, target, top);
    }

    bool TransferJob::copy_one(std::wstring const& source, std::wstring const& target, bool replace, bool link, bool top)
    {
        DWORD flags = replace ? 0 : COPY_FILE_FAIL_IF_EXISTS;
        // A symbolic link is copied as the link. Cloud placeholders (other reparse tags) are
        // copied as files: Windows fetches their content.
        if (link)
        {
            auto info = stat(source);
            if (info && info->tag == IO_REPARSE_TAG_SYMLINK) flags |= COPY_FILE_COPY_SYMLINK;
        }
        if (::CopyFileExW(xp(source).c_str(), xp(target).c_str(), copy_progress, this, nullptr, flags)) return true;
        const DWORD error = ::GetLastError();
        if (stopping()) return false; // cancelled: CopyFileEx removed the partial copy
        fail(source, target, error, top);
        return false;
    }

    bool TransferJob::verify_one(std::wstring const& source, std::wstring const& target)
    {
        // Read from the disk, not from the cache that the copy just filled.
        auto open = [](std::wstring const& path) {
            HANDLE h = ::CreateFileW(xp(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                     FILE_FLAG_NO_BUFFERING | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (h == INVALID_HANDLE_VALUE)
                h = ::CreateFileW(xp(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                  FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            return h;
        };
        HANDLE a = open(source);
        if (a == INVALID_HANDLE_VALUE) return false;
        HANDLE b = open(target);
        if (b == INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(a);
            return false;
        }
        constexpr DWORD chunk = 1 << 20; // a multiple of every sector size, as unbuffered reads need
        auto* first = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, chunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        auto* second = static_cast<std::uint8_t*>(::VirtualAlloc(nullptr, chunk, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        bool same = first && second;
        while (same && !stopping())
        {
            DWORD got_a = 0, got_b = 0;
            if (!::ReadFile(a, first, chunk, &got_a, nullptr) || !::ReadFile(b, second, chunk, &got_b, nullptr))
            {
                same = false;
                break;
            }
            if (got_a != got_b || std::memcmp(first, second, got_a) != 0)
            {
                same = false;
                break;
            }
            if (got_a == 0) break;
            wait_while_paused();
        }
        if (first) ::VirtualFree(first, 0, MEM_RELEASE);
        if (second) ::VirtualFree(second, 0, MEM_RELEASE);
        ::CloseHandle(a);
        ::CloseHandle(b);
        return same;
    }

    // ---- queue ---------------------------------------------------------------------------------

    TransferQueue::TransferQueue()
    {
        m_thread = std::thread([this] { worker(); });
    }

    TransferQueue::~TransferQueue()
    {
        {
            std::scoped_lock lock{ m_mutex };
            m_quit = true;
            for (auto const& job : m_jobs)
            {
                job->m_cancel = true;
                job->m_resume.notify_all();
            }
        }
        m_wake.notify_all();
        if (m_thread.joinable()) m_thread.join();
    }

    std::shared_ptr<TransferJob> TransferQueue::add(std::vector<std::wstring> sources, std::wstring destination, bool move, TransferOptions options)
    {
        std::shared_ptr<TransferJob> job;
        {
            std::scoped_lock lock{ m_mutex };
            job = std::make_shared<TransferJob>(m_next_id++, std::move(sources), std::move(destination), move, options);
            m_jobs.push_back(job);
        }
        m_wake.notify_all();
        return job;
    }

    std::vector<std::shared_ptr<TransferJob>> TransferQueue::jobs() const
    {
        std::scoped_lock lock{ m_mutex };
        return m_jobs;
    }

    std::shared_ptr<TransferJob> TransferQueue::find(std::uint64_t id) const
    {
        std::scoped_lock lock{ m_mutex };
        for (auto const& job : m_jobs)
        {
            if (job->id() == id) return job;
        }
        return nullptr;
    }

    void TransferQueue::pause(std::uint64_t id, bool paused)
    {
        if (auto job = find(id))
        {
            job->m_paused = paused;
            std::scoped_lock lock{ job->m_mutex };
            job->m_resume.notify_all();
        }
    }

    void TransferQueue::cancel(std::uint64_t id)
    {
        auto job = find(id);
        if (!job) return;
        job->m_cancel = true;
        {
            std::scoped_lock lock{ job->m_mutex };
            job->m_resume.notify_all();
            // Not running: it ends here (a running one ends when the worker sees the flag).
            if (job->m_state == TransferState::Waiting || job->m_state == TransferState::NeedsAnswer)
            {
                job->m_state = TransferState::Cancelled;
                job->m_work.clear();
                job->m_clashes.clear();
            }
        }
        m_wake.notify_all();
    }

    void TransferQueue::answer(std::uint64_t id, ClashChoice choice)
    {
        auto job = find(id);
        if (!job) return;
        {
            std::scoped_lock lock{ job->m_mutex };
            if (job->m_state != TransferState::NeedsAnswer) return;
            for (auto& clash : job->m_clashes)
            {
                clash.choice = choice;
                job->m_work.push_back(std::move(clash));
            }
            job->m_clashes.clear();
            job->m_state = TransferState::Waiting;
        }
        m_wake.notify_all();
    }

    void TransferQueue::retry(std::uint64_t id)
    {
        auto job = find(id);
        if (!job) return;
        {
            std::scoped_lock lock{ job->m_mutex };
            if (job->m_failures.empty() || (job->m_state != TransferState::Done && job->m_state != TransferState::NeedsAnswer)) return;
            for (auto& failure : job->m_failures)
            {
                // Again, replacing what the failed attempt left (a copy that didn't match, a copy
                // whose original couldn't be deleted).
                job->m_work.push_back(TransferJob::Work{ failure.source, failure.target, ClashChoice::Replace, failure.top });
            }
            job->m_failures.clear();
            job->m_state = TransferState::Waiting;
        }
        m_wake.notify_all();
    }

    void TransferQueue::clear_finished()
    {
        std::scoped_lock lock{ m_mutex };
        std::erase_if(m_jobs, [](std::shared_ptr<TransferJob> const& job) {
            const auto state = job->state();
            return state == TransferState::Done || state == TransferState::Cancelled;
        });
    }

    void TransferQueue::on_stopped(std::function<void(TransferJob&)> callback)
    {
        std::scoped_lock lock{ m_mutex };
        m_on_stopped = std::move(callback);
    }

    void TransferQueue::worker()
    {
        for (;;)
        {
            std::shared_ptr<TransferJob> job;
            std::function<void(TransferJob&)> callback;
            {
                std::unique_lock lock{ m_mutex };
                m_wake.wait(lock, [&] {
                    if (m_quit) return true;
                    for (auto const& j : m_jobs)
                    {
                        if (j->state() == TransferState::Waiting) return true;
                    }
                    return false;
                });
                if (m_quit) return;
                for (auto const& j : m_jobs)
                {
                    if (j->state() == TransferState::Waiting)
                    {
                        job = j;
                        break;
                    }
                }
                callback = m_on_stopped;
            }
            job->run();
            if (callback) callback(*job);
        }
    }
}
