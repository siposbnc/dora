#include "pch.h"
#include "Diagnostics.h"

#include <dbghelp.h>
#include <winmeta.h>
#include <TraceLoggingProvider.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <vector>

// {63d10ab6-80d6-4ea5-a24e-3d2989cdb180}
TRACELOGGING_DEFINE_PROVIDER(g_doraProvider, "Dora",
                             (0x63d10ab6, 0x80d6, 0x4ea5, 0xa2, 0x4e, 0x3d, 0x29, 0x89, 0xcd, 0xb1, 0x80));

namespace dora::app::diag
{
    namespace
    {
        wchar_t g_crashFolder[MAX_PATH * 2]{}; // fixed buffer: usable when the heap may be broken
        LPTOP_LEVEL_EXCEPTION_FILTER g_previousFilter = nullptr;
        std::terminate_handler g_previousTerminate = nullptr;

        void write_dump(EXCEPTION_POINTERS* exception)
        {
            if (!g_crashFolder[0]) return;
            ::CreateDirectoryW(g_crashFolder, nullptr);
            SYSTEMTIME now{};
            ::GetLocalTime(&now);
            wchar_t path[MAX_PATH * 2 + 64]{};
            swprintf_s(path, L"%s\\dora-%04u%02u%02u-%02u%02u%02u-%u.dmp", g_crashFolder, now.wYear, now.wMonth, now.wDay,
                       now.wHour, now.wMinute, now.wSecond, ::GetCurrentProcessId());
            HANDLE file = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return;
            MINIDUMP_EXCEPTION_INFORMATION info{};
            info.ThreadId = ::GetCurrentThreadId();
            info.ExceptionPointers = exception;
            info.ClientPointers = FALSE;
            const auto type = static_cast<MINIDUMP_TYPE>(MiniDumpWithThreadInfo | MiniDumpWithIndirectlyReferencedMemory |
                                                         MiniDumpWithUnloadedModules | MiniDumpScanMemory);
            ::MiniDumpWriteDump(::GetCurrentProcess(), ::GetCurrentProcessId(), file, type, exception ? &info : nullptr,
                                nullptr, nullptr);
            ::CloseHandle(file);
            TraceLoggingWrite(g_doraProvider, "CrashDump", TraceLoggingLevel(WINEVENT_LEVEL_CRITICAL),
                              TraceLoggingWideString(path, "Path"));
        }

        LONG WINAPI on_unhandled(EXCEPTION_POINTERS* exception)
        {
            write_dump(exception);
            // Let Windows Error Reporting see it too.
            return g_previousFilter ? g_previousFilter(exception) : EXCEPTION_CONTINUE_SEARCH;
        }

        void on_terminate()
        {
            write_dump(nullptr);
            if (g_previousTerminate) g_previousTerminate();
            std::abort();
        }

        void keep_newest(std::wstring const& folder, std::size_t keep)
        {
            std::error_code ec;
            std::vector<std::filesystem::directory_entry> dumps;
            for (auto const& e : std::filesystem::directory_iterator(folder, ec))
            {
                if (e.path().extension() == L".dmp") dumps.push_back(e);
            }
            if (dumps.size() <= keep) return;
            std::sort(dumps.begin(), dumps.end(), [](auto const& a, auto const& b) { return a.path().filename() > b.path().filename(); });
            for (std::size_t i = keep; i < dumps.size(); ++i) std::filesystem::remove(dumps[i].path(), ec);
        }
    }

    void Install()
    {
        TraceLoggingRegister(g_doraProvider);
        try
        {
            const std::wstring folder = std::wstring{ winrt::Windows::Storage::ApplicationData::Current().LocalFolder().Path() } + L"\\crashes";
            wcsncpy_s(g_crashFolder, folder.c_str(), _TRUNCATE);
            keep_newest(folder, 5);
        }
        catch (...)
        {
            // No package identity (unpackaged run): no dumps.
        }
        g_previousFilter = ::SetUnhandledExceptionFilter(on_unhandled);
        g_previousTerminate = std::set_terminate(on_terminate);
        TraceLoggingWrite(g_doraProvider, "Start", TraceLoggingLevel(WINEVENT_LEVEL_INFO),
                          TraceLoggingUInt32(::GetCurrentProcessId(), "ProcessId"));
    }

    void Reinstall()
    {
        auto previous = ::SetUnhandledExceptionFilter(on_unhandled);
        if (previous != on_unhandled) g_previousFilter = previous;
    }

    void WriteDump(std::wstring const& reason)
    {
        TraceLoggingWrite(g_doraProvider, "Unhandled", TraceLoggingLevel(WINEVENT_LEVEL_ERROR),
                          TraceLoggingWideString(reason.c_str(), "Message"));
        write_dump(nullptr);
    }

    void Trace(wchar_t const* text)
    {
        TraceLoggingWrite(g_doraProvider, "Log", TraceLoggingLevel(WINEVENT_LEVEL_VERBOSE), TraceLoggingWideString(text, "Text"));
    }
}
