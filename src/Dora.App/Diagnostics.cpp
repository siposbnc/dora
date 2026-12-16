#include "pch.h"
#include "Diagnostics.h"

#include <dbghelp.h>
#include <winmeta.h>
#include <TraceLoggingProvider.h>

#include <algorithm>
#include <exception>
#include <filesystem>
#include <string>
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

        // Writes a dump; returns its path (empty when there is no crash folder).
        std::wstring write_dump(EXCEPTION_POINTERS* exception)
        {
            if (!g_crashFolder[0]) return {};
            ::CreateDirectoryW(g_crashFolder, nullptr);
            SYSTEMTIME now{};
            ::GetLocalTime(&now);
            wchar_t path[MAX_PATH * 2 + 64]{};
            swprintf_s(path, L"%s\\dora-%04u%02u%02u-%02u%02u%02u-%u.dmp", g_crashFolder, now.wYear, now.wMonth, now.wDay,
                       now.wHour, now.wMinute, now.wSecond, ::GetCurrentProcessId());
            HANDLE file = ::CreateFileW(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return {};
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
            return path;
        }

        // A short note beside the dump (dora-....txt): what went wrong, readable without a debugger.
        void write_note(std::wstring const& dump, std::wstring const& text)
        {
            if (dump.empty()) return;
            const std::wstring note = dump.substr(0, dump.size() - 4) + L".txt";
            HANDLE file = ::CreateFileW(note.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE) return;
            const int bytes = ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr);
            std::string utf8(static_cast<std::size_t>(bytes), '\0');
            ::WideCharToMultiByte(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), utf8.data(), bytes, nullptr, nullptr);
            DWORD written = 0;
            ::WriteFile(file, utf8.data(), static_cast<DWORD>(utf8.size()), &written, nullptr);
            ::CloseHandle(file);
        }

        LONG WINAPI on_unhandled(EXCEPTION_POINTERS* exception)
        {
            const auto dump = write_dump(exception);
            if (exception && exception->ExceptionRecord)
            {
                // Exception code, and where: module + offset (symbols: the matching .pdb).
                wchar_t text[600]{};
                const auto address = exception->ExceptionRecord->ExceptionAddress;
                HMODULE module = nullptr;
                wchar_t name[MAX_PATH]{};
                if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                         static_cast<LPCWSTR>(address), &module))
                    ::GetModuleFileNameW(module, name, MAX_PATH);
                swprintf_s(text, L"Unhandled exception 0x%08X at %s+0x%llX", exception->ExceptionRecord->ExceptionCode, name,
                           static_cast<unsigned long long>(static_cast<const char*>(address) - reinterpret_cast<const char*>(module)));
                write_note(dump, text);
            }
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
        write_note(write_dump(nullptr), reason);
    }

    void Trace(wchar_t const* text)
    {
        TraceLoggingWrite(g_doraProvider, "Log", TraceLoggingLevel(WINEVENT_LEVEL_VERBOSE), TraceLoggingWideString(text, "Text"));
    }
}
