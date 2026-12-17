#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Dora's own copy queue (design system: Transfers). Copies and moves of file-system items, one
// job after another on a worker thread. A job carries on past problems: names that already
// exist in the target are collected and asked about once, failures are listed and can be
// retried. Jobs can be paused, resumed and cancelled. No UI and no COM here.
namespace dora::core
{
    // What to do with items whose name already exists in the target.
    enum class ClashChoice : std::uint8_t
    {
        Replace,
        Skip,
        KeepBoth, // the copy gets "name (2).ext"
    };

    enum class TransferState : std::uint8_t
    {
        Waiting,     // queued, or answered/retried and queued again
        Counting,    // adding up what there is to copy
        Running,
        NeedsAnswer, // done apart from the clashes, which wait for a ClashChoice
        Done,        // finished (possibly with failures)
        Cancelled,
    };

    // Dora's own error codes for failures (the rest are Win32 error codes).
    constexpr std::uint32_t transfer_error_into_itself = 0x20000010; // a folder into itself or its subfolder
    constexpr std::uint32_t transfer_error_mismatch = 0x20000011;    // the copy didn't read back the same
    constexpr std::uint32_t transfer_error_folder_link = 0x20000012; // a junction to another folder (not copied)
    constexpr std::uint32_t transfer_error_type_clash = 0x20000013;  // a file where a folder is (or the other way)

    struct TransferFailure
    {
        std::wstring source;
        std::wstring target;
        std::uint32_t error = 0;
        bool top = false; // one of the items the job was given
    };

    struct TransferOptions
    {
        bool verify = false; // read both files back after each copy; a move deletes only after
    };

    // A moment's view of a job, for the UI.
    struct TransferSnapshot
    {
        std::uint64_t id = 0;
        bool move = false;
        std::size_t items = 0;        // the items it was given
        std::wstring destination;     // the folder they go to
        TransferState state = TransferState::Waiting;
        bool paused = false;
        bool verifying = false;       // checking the current copy
        std::uint64_t bytes_done = 0;
        std::uint64_t bytes_total = 0;
        std::uint64_t files_done = 0;
        std::uint64_t files_total = 0;
        std::wstring current;         // full path being worked on
        std::size_t clashes = 0;      // waiting for an answer
        std::vector<TransferFailure> failures;
    };

    class TransferJob
    {
    public:
        TransferJob(std::uint64_t id, std::vector<std::wstring> sources, std::wstring destination, bool move, TransferOptions options);

        std::uint64_t id() const { return m_id; }
        bool move() const { return m_move; }
        TransferSnapshot snapshot() const;
        TransferState state() const;

        // The items it put in place: (source, what it became), each given item once, for undo.
        // Returns what was added since the last call.
        std::vector<std::pair<std::wstring, std::wstring>> take_done();
        // Takes the failures out of the job (to hand them to someone else, e.g. Windows' copy).
        std::vector<TransferFailure> take_failures();

        // Internal: CopyFileEx's progress for the file being copied. False to cancel it.
        bool on_copy_progress(std::uint64_t transferred);

    private:
        friend class TransferQueue;
        struct Work
        {
            std::wstring source;
            std::wstring target; // empty for a given item: worked out when it runs
            std::optional<ClashChoice> choice;
            bool top = false;
        };

        bool has_work() const;  // queued work (lock held by caller)
        void run();             // worker thread
        void process(Work const& work, bool same_volume);
        void process_folder(std::wstring const& source, std::wstring const& target, bool same_volume, bool top);
        void process_file(std::wstring const& source, std::wstring target, std::uint64_t size, std::uint32_t attributes,
                          bool folder_link, std::optional<ClashChoice> choice, bool same_volume, bool top);
        bool copy_one(std::wstring const& source, std::wstring const& target, bool replace, bool link, bool top);
        bool verify_one(std::wstring const& source, std::wstring const& target);
        void count(std::wstring const& source, bool same_volume_move);
        void fail(std::wstring const& source, std::wstring const& target, std::uint32_t error, bool top);
        void finished_item(std::wstring const& source, std::wstring const& target, bool top);
        void wait_while_paused();
        bool stopping() const { return m_cancel.load(); }

        const std::uint64_t m_id;
        const std::vector<std::wstring> m_sources;
        const std::wstring m_destination;
        const bool m_move;
        const TransferOptions m_options;

        mutable std::mutex m_mutex;
        std::condition_variable m_resume;
        TransferState m_state = TransferState::Waiting;
        bool m_counted = false;
        std::deque<Work> m_work;
        std::vector<Work> m_clashes;
        std::vector<TransferFailure> m_failures;
        std::vector<std::pair<std::wstring, std::wstring>> m_done;
        std::size_t m_done_taken = 0;
        std::vector<std::wstring> m_leftover_folders; // moved-from folders to remove once empty
        std::wstring m_current;

        std::atomic<bool> m_paused{ false };
        std::atomic<bool> m_cancel{ false };
        std::atomic<bool> m_verifying{ false };
        std::atomic<std::uint64_t> m_bytes_done{ 0 }, m_bytes_total{ 0 }, m_files_done{ 0 }, m_files_total{ 0 };
        std::uint64_t m_file_base = 0; // bytes_done before the file being copied
    };

    class TransferQueue
    {
    public:
        TransferQueue();
        ~TransferQueue(); // cancels what is running and waits for the worker
        TransferQueue(TransferQueue const&) = delete;
        TransferQueue& operator=(TransferQueue const&) = delete;

        // Copies (or moves) full paths into `destination`. Starts when the jobs before it are done.
        std::shared_ptr<TransferJob> add(std::vector<std::wstring> sources, std::wstring destination, bool move,
                                         TransferOptions options = {});

        std::vector<std::shared_ptr<TransferJob>> jobs() const; // in the order they were added
        std::shared_ptr<TransferJob> find(std::uint64_t id) const;

        void pause(std::uint64_t id, bool paused);
        void cancel(std::uint64_t id);
        void answer(std::uint64_t id, ClashChoice choice); // for all of the job's clashes
        void retry(std::uint64_t id);                      // its failures, again
        void clear_finished();                             // drops Done and Cancelled jobs without clashes

        // Called on the worker thread whenever a job stops running (done, cancelled, needs an
        // answer): to record undo, to tell the UI.
        void on_stopped(std::function<void(TransferJob&)> callback);

    private:
        void worker();

        mutable std::mutex m_mutex;
        std::condition_variable m_wake;
        std::vector<std::shared_ptr<TransferJob>> m_jobs;
        std::function<void(TransferJob&)> m_on_stopped;
        std::uint64_t m_next_id = 1;
        bool m_quit = false;
        std::thread m_thread;
    };

    // "report - Copy.docx", "report - Copy (2).docx"...: a free name for copying `name` into the
    // folder it is in. `exists` says whether a name is taken.
    std::wstring copy_name(std::wstring const& name, bool folder, std::function<bool(std::wstring const&)> const& exists);
    // "report (2).docx", "report (3).docx"...: a free name next to an existing one.
    std::wstring keep_both_name(std::wstring const& name, bool folder, std::function<bool(std::wstring const&)> const& exists);
}
