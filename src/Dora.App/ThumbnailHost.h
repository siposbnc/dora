#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace dora::app
{
    // Thumbnails, made by Dora.ShellHost.exe (see src/Dora.ShellHost/main.cpp): third-party
    // thumbnail providers run there, so one that crashes or hangs cannot take Dora down.
    //
    // One worker thread talks to the host. Requests are served newest first (what was scrolled
    // to last is on screen), and requests from an older generation (a previous folder or view)
    // are dropped. If the host dies or a request takes longer than 10 s, the host is restarted
    // and that file is not asked for again in this session.
    class ThumbnailHost
    {
    public:
        // Called on the worker thread. Empty pixels = no thumbnail (failed, skipped, cancelled).
        using Done = std::function<void(std::vector<std::uint8_t> pixels, std::uint32_t width, std::uint32_t height)>;

        static ThumbnailHost& Instance();

        void Request(std::wstring path, std::uint32_t size, std::uint64_t generation, Done done);

        // Forget queued requests older than `generation` (their callbacks get empty pixels).
        void SetGeneration(std::uint64_t generation);

        ~ThumbnailHost();

    private:
        ThumbnailHost();
        struct Job
        {
            std::wstring path;
            std::uint32_t size = 0;
            std::uint64_t generation = 0;
            Done done;
        };

        void Run(std::stop_token stop);
        bool StartHost();
        void StopHost();
        bool Ask(Job const& job, std::vector<std::uint8_t>& pixels, std::uint32_t& width, std::uint32_t& height,
                 bool& host_failed);

        std::mutex m_mutex;
        std::condition_variable_any m_wake;
        std::deque<Job> m_queue;
        std::uint64_t m_generation = 0;
        std::unordered_set<std::wstring> m_poisoned; // files that crashed or hung the host
        int m_restarts = 0;
        bool m_disabled = false;                     // host cannot start, or keeps dying

        void* m_job = nullptr;      // kill-on-close job: the host never outlives Dora
        void* m_process = nullptr;
        void* m_toHost = nullptr;   // our end of the host's stdin
        void* m_fromHost = nullptr; // our end of the host's stdout
        std::jthread m_worker;      // last: stops (and joins) before the members above go away
    };
}
