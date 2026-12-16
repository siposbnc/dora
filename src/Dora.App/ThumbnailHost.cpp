#include "pch.h"
#include "ThumbnailHost.h"

#include "Diagnostics.h"
#include "../Dora.ShellHost/protocol.h"

#include <chrono>
#include <memory>

namespace dora::app
{
    namespace
    {
        using namespace ::dora::shellhost;
        constexpr auto request_timeout = std::chrono::seconds(10);
        constexpr int max_restarts = 20;

        bool write_all(HANDLE h, void const* data, DWORD size)
        {
            auto const* p = static_cast<std::uint8_t const*>(data);
            while (size > 0)
            {
                DWORD put = 0;
                if (!::WriteFile(h, p, size, &put, nullptr) || put == 0) return false;
                p += put;
                size -= put;
            }
            return true;
        }

        bool read_all(HANDLE h, void* data, DWORD size)
        {
            auto* p = static_cast<std::uint8_t*>(data);
            while (size > 0)
            {
                DWORD got = 0;
                if (!::ReadFile(h, p, size, &got, nullptr) || got == 0) return false;
                p += got;
                size -= got;
            }
            return true;
        }
    }

    ThumbnailHost& ThumbnailHost::Instance()
    {
        static ThumbnailHost host;
        return host;
    }

    ThumbnailHost::ThumbnailHost()
    {
        m_worker = std::jthread([this](std::stop_token stop) { Run(stop); });
    }

    ThumbnailHost::~ThumbnailHost()
    {
        m_worker.request_stop();
        m_wake.notify_all();
        if (m_worker.joinable()) m_worker.join();
        StopHost();
        if (m_job) ::CloseHandle(m_job);
    }

    void ThumbnailHost::Request(std::wstring path, std::uint32_t size, std::uint64_t generation, Done done)
    {
        {
            std::lock_guard lock{ m_mutex };
            m_queue.push_back({ std::move(path), size, generation, std::move(done) });
        }
        m_wake.notify_one();
    }

    void ThumbnailHost::SetGeneration(std::uint64_t generation)
    {
        std::deque<Job> dropped;
        {
            std::lock_guard lock{ m_mutex };
            m_generation = generation;
            for (auto it = m_queue.begin(); it != m_queue.end();)
            {
                if (it->generation < generation)
                {
                    dropped.push_back(std::move(*it));
                    it = m_queue.erase(it);
                }
                else ++it;
            }
        }
        for (auto& job : dropped) job.done({}, 0, 0);
    }

    void ThumbnailHost::Run(std::stop_token stop)
    {
        ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        while (!stop.stop_requested())
        {
            Job job;
            {
                std::unique_lock lock{ m_mutex };
                m_wake.wait(lock, stop, [&] { return !m_queue.empty(); });
                if (stop.stop_requested()) break;
                job = std::move(m_queue.back()); // newest first: what is on screen now
                m_queue.pop_back();
                if (job.generation < m_generation || m_disabled || m_poisoned.contains(job.path))
                {
                    lock.unlock();
                    job.done({}, 0, 0);
                    continue;
                }
            }

            std::vector<std::uint8_t> pixels;
            std::uint32_t width = 0, height = 0;
            bool host_failed = false;
            const bool ok = Ask(job, pixels, width, height, host_failed);
            if (host_failed)
            {
                // Crashed or hung on this file: never ask for it again, start a fresh host.
                StopHost();
                std::lock_guard lock{ m_mutex };
                m_poisoned.insert(job.path);
                if (++m_restarts > max_restarts) m_disabled = true;
                diag::Trace((L"thumbnail host failed on " + job.path).c_str());
            }
            if (ok) job.done(std::move(pixels), width, height);
            else job.done({}, 0, 0);
        }
        // Anything still queued: tell the callers there is nothing coming.
        std::deque<Job> rest;
        {
            std::lock_guard lock{ m_mutex };
            rest.swap(m_queue);
        }
        for (auto& job : rest) job.done({}, 0, 0);
        ::CoUninitialize();
    }

    bool ThumbnailHost::StartHost()
    {
        if (m_process) return true;
        wchar_t exe[MAX_PATH * 2]{};
        ::GetModuleFileNameW(nullptr, exe, static_cast<DWORD>(std::size(exe)));
        std::wstring host{ exe };
        host = host.substr(0, host.find_last_of(L'\\') + 1) + L"Dora.ShellHost.exe";

        SECURITY_ATTRIBUTES inherit{ sizeof(inherit), nullptr, TRUE };
        HANDLE child_in = nullptr, to_host = nullptr, from_host = nullptr, child_out = nullptr;
        if (!::CreatePipe(&child_in, &to_host, &inherit, 0)) return false;
        if (!::CreatePipe(&from_host, &child_out, &inherit, 1 << 20))
        {
            ::CloseHandle(child_in);
            ::CloseHandle(to_host);
            return false;
        }
        ::SetHandleInformation(to_host, HANDLE_FLAG_INHERIT, 0);
        ::SetHandleInformation(from_host, HANDLE_FLAG_INHERIT, 0);

        // Hand the host exactly these two handles and nothing else.
        SIZE_T attr_size = 0;
        ::InitializeProcThreadAttributeList(nullptr, 1, 0, &attr_size);
        std::vector<std::uint8_t> attr_buffer(attr_size);
        auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attr_buffer.data());
        ::InitializeProcThreadAttributeList(attrs, 1, 0, &attr_size);
        HANDLE inherited[]{ child_in, child_out };
        ::UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), nullptr, nullptr);

        STARTUPINFOEXW startup{};
        startup.StartupInfo.cb = sizeof(startup);
        startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        startup.StartupInfo.hStdInput = child_in;
        startup.StartupInfo.hStdOutput = child_out;
        startup.StartupInfo.hStdError = nullptr;
        startup.lpAttributeList = attrs;
        PROCESS_INFORMATION info{};
        std::wstring command = L"\"" + host + L"\"";
        const BOOL started = ::CreateProcessW(host.c_str(), command.data(), nullptr, nullptr, TRUE,
                                              CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT |
                                                  BELOW_NORMAL_PRIORITY_CLASS,
                                              nullptr, nullptr, &startup.StartupInfo, &info);
        ::DeleteProcThreadAttributeList(attrs);
        ::CloseHandle(child_in);
        ::CloseHandle(child_out);
        if (!started)
        {
            ::CloseHandle(to_host);
            ::CloseHandle(from_host);
            std::lock_guard lock{ m_mutex };
            m_disabled = true; // no host (e.g. not packaged next to Dora): icons only
            return false;
        }
        if (!m_job)
        {
            m_job = ::CreateJobObjectW(nullptr, nullptr);
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
            limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
            if (m_job) ::SetInformationJobObject(m_job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        }
        if (m_job) ::AssignProcessToJobObject(m_job, info.hProcess);
        ::ResumeThread(info.hThread);
        ::CloseHandle(info.hThread);
        m_process = info.hProcess;
        m_toHost = to_host;
        m_fromHost = from_host;
        return true;
    }

    void ThumbnailHost::StopHost()
    {
        if (m_toHost) ::CloseHandle(m_toHost);
        if (m_fromHost) ::CloseHandle(m_fromHost);
        if (m_process)
        {
            ::TerminateProcess(m_process, 1);
            ::CloseHandle(m_process);
        }
        m_toHost = m_fromHost = m_process = nullptr;
    }

    bool ThumbnailHost::Ask(Job const& job, std::vector<std::uint8_t>& pixels, std::uint32_t& width, std::uint32_t& height,
                            bool& host_failed)
    {
        if (!StartHost()) return false;
        static std::uint32_t next_id = 0;
        ThumbRequest request{ ++next_id, job.size, static_cast<std::uint32_t>(job.path.size()) };
        if (!write_all(m_toHost, &request, sizeof(request)) ||
            !write_all(m_toHost, job.path.data(), static_cast<DWORD>(job.path.size() * sizeof(wchar_t))))
        {
            host_failed = true;
            return false;
        }

        // Wait for the answer, but not forever: a provider can hang.
        const auto deadline = std::chrono::steady_clock::now() + request_timeout;
        for (;;)
        {
            DWORD available = 0;
            if (!::PeekNamedPipe(m_fromHost, nullptr, 0, nullptr, &available, nullptr))
            {
                host_failed = true; // the host is gone (crashed)
                return false;
            }
            if (available >= sizeof(ThumbReply)) break;
            if (std::chrono::steady_clock::now() > deadline)
            {
                host_failed = true; // hung
                return false;
            }
            if (::WaitForSingleObject(m_process, 5) == WAIT_OBJECT_0)
            {
                // Exited; anything it managed to write is still in the pipe, checked above next round.
                DWORD left = 0;
                if (!::PeekNamedPipe(m_fromHost, nullptr, 0, nullptr, &left, nullptr) || left < sizeof(ThumbReply))
                {
                    host_failed = true;
                    return false;
                }
            }
        }

        ThumbReply reply{};
        if (!read_all(m_fromHost, &reply, sizeof(reply)) || reply.id != request.id)
        {
            host_failed = true;
            return false;
        }
        if (reply.status != 0) return false; // no thumbnail for this one; the host is fine
        if (reply.width == 0 || reply.height == 0 || reply.width > 4096 || reply.height > 4096)
        {
            host_failed = true;
            return false;
        }
        pixels.resize(static_cast<std::size_t>(reply.width) * reply.height * 4);
        if (!read_all(m_fromHost, pixels.data(), static_cast<DWORD>(pixels.size())))
        {
            host_failed = true;
            return false;
        }
        width = reply.width;
        height = reply.height;
        return true;
    }
}
