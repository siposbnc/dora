#include "pch.h"
#include "IconCache.h"

#include "dora/core/sort.h"

#include <commoncontrols.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <atomic>
#include <coroutine>
#include <cwctype>
#include <thread>

using namespace winrt;

namespace dora::app
{
    namespace
    {
        struct Pixels
        {
            int width = 0;
            int height = 0;
            std::vector<std::uint8_t> bgra; // premultiplied, top-down
        };

        // Icons stored in the file itself rather than per type.
        bool has_own_icon(std::wstring_view ext)
        {
            static constexpr std::wstring_view own[]{ L".exe", L".lnk", L".ico", L".url", L".cur", L".ani",
                                                      L".scr", L".msc", L".cpl", L".appref-ms", L".website" };
            return std::any_of(std::begin(own), std::end(own), [&](std::wstring_view e) {
                return ::CompareStringOrdinal(e.data(), static_cast<int>(e.size()), ext.data(), static_cast<int>(ext.size()),
                                              TRUE) == CSTR_EQUAL;
            });
        }

        Pixels icon_to_pixels(HICON icon)
        {
            Pixels out;
            ICONINFO info{};
            if (!::GetIconInfo(icon, &info)) return out;
            BITMAP bm{};
            if (info.hbmColor && ::GetObjectW(info.hbmColor, sizeof(bm), &bm))
            {
                out.width = bm.bmWidth;
                out.height = bm.bmHeight;
                BITMAPINFO bi{};
                bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bi.bmiHeader.biWidth = out.width;
                bi.bmiHeader.biHeight = -out.height; // top-down
                bi.bmiHeader.biPlanes = 1;
                bi.bmiHeader.biBitCount = 32;
                bi.bmiHeader.biCompression = BI_RGB;
                out.bgra.resize(static_cast<std::size_t>(out.width) * out.height * 4);
                HDC dc = ::GetDC(nullptr);
                ::GetDIBits(dc, info.hbmColor, 0, static_cast<UINT>(out.height), out.bgra.data(), &bi, DIB_RGB_COLORS);

                const std::size_t n = static_cast<std::size_t>(out.width) * out.height;
                bool has_alpha = false;
                for (std::size_t i = 0; i < n && !has_alpha; ++i) has_alpha = out.bgra[i * 4 + 3] != 0;
                if (!has_alpha && info.hbmMask)
                {
                    // Old-style icon: transparency comes from the AND mask (white = transparent).
                    std::vector<std::uint8_t> mask(n * 4);
                    ::GetDIBits(dc, info.hbmMask, 0, static_cast<UINT>(out.height), mask.data(), &bi, DIB_RGB_COLORS);
                    for (std::size_t i = 0; i < n; ++i) out.bgra[i * 4 + 3] = mask[i * 4] ? 0 : 255;
                }
                ::ReleaseDC(nullptr, dc);

                for (std::size_t i = 0; i < n; ++i) // WriteableBitmap wants premultiplied alpha
                {
                    const unsigned a = out.bgra[i * 4 + 3];
                    for (int c = 0; c < 3; ++c) out.bgra[i * 4 + c] = static_cast<std::uint8_t>(out.bgra[i * 4 + c] * a / 255);
                }
            }
            if (info.hbmColor) ::DeleteObject(info.hbmColor);
            if (info.hbmMask) ::DeleteObject(info.hbmMask);
            return out;
        }

        // Background threads in the single-threaded COM apartment. Some icon handlers only work
        // there: in the MTA, SHGetFileInfo hands back the blank-document icon for a .url (its
        // handler, the Internet Shortcut object, is apartment-threaded). Two threads, so one slow
        // per-file icon does not hold up the rest.
        class StaThreads
        {
        public:
            static StaThreads& Instance()
            {
                static auto* threads = new StaThreads(); // never destroyed: threads die with the process
                return *threads;
            }

            void Post(std::coroutine_handle<> resume)
            {
                auto& worker = m_workers[m_next++ % std::size(m_workers)];
                {
                    std::lock_guard lock{ worker.mutex };
                    worker.queue.push_back(resume);
                }
                ::SetEvent(worker.wake);
            }

        private:
            struct Worker
            {
                std::mutex mutex;
                std::vector<std::coroutine_handle<>> queue;
                HANDLE wake = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
            };

            StaThreads()
            {
                for (auto& worker : m_workers)
                {
                    std::thread([&worker] {
                        ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
                        ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
                        for (;;)
                        {
                            DWORD index = 0;
                            // Pumps COM calls and window messages while idle, as an STA should.
                            ::CoWaitForMultipleHandles(COWAIT_DISPATCH_CALLS | COWAIT_DISPATCH_WINDOW_MESSAGES, INFINITE, 1,
                                                       &worker.wake, &index);
                            std::vector<std::coroutine_handle<>> work;
                            {
                                std::lock_guard lock{ worker.mutex };
                                work.swap(worker.queue);
                            }
                            for (auto handle : work) handle.resume();
                        }
                    }).detach();
                }
            }

            Worker m_workers[2];
            std::atomic<std::uint32_t> m_next{ 0 };
        };

        struct resume_on_sta
        {
            bool await_ready() const noexcept { return false; }
            void await_suspend(std::coroutine_handle<> handle) { StaThreads::Instance().Post(handle); }
            void await_resume() const noexcept {}
        };

        // A location's own icon (Desktop, Downloads, a drive, This PC, a folder with a custom
        // icon). Nothing for a folder that just has the plain folder icon: Dora draws its own.
        Pixels load_location_icon(std::wstring const& path, bool large)
        {
            // Network paths: no shell lookups that could wait on a server.
            if (path.starts_with(L"\\\\")) return {};
            PIDLIST_ABSOLUTE pidl = nullptr;
            if (FAILED(::SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl) return {};
            SHFILEINFOW info{};
            const bool found = ::SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &info, sizeof(info), SHGFI_PIDL | SHGFI_SYSICONINDEX) != 0;
            ::CoTaskMemFree(pidl);
            if (!found) return {};
            SHFILEINFOW plain{};
            if (::SHGetFileInfoW(L"folder", FILE_ATTRIBUTE_DIRECTORY, &plain, sizeof(plain), SHGFI_USEFILEATTRIBUTES | SHGFI_SYSICONINDEX) &&
                plain.iIcon == info.iIcon)
                return {};
            com_ptr<IImageList> list;
            if (FAILED(::SHGetImageList(large ? SHIL_LARGE : SHIL_SMALL, IID_PPV_ARGS(list.put())))) return {};
            HICON icon = nullptr;
            if (FAILED(list->GetIcon(info.iIcon, ILD_TRANSPARENT, &icon)) || !icon) return {};
            auto pixels = icon_to_pixels(icon);
            ::DestroyIcon(icon);
            return pixels;
        }

        // Runs on an STA background thread. Only per-file icons touch the disk.
        Pixels load_icon(std::wstring const& key, std::wstring const& full_path, bool large)
        {
            if (key.starts_with(L"@")) return load_location_icon(full_path, large);
            const bool per_file = !key.starts_with(L".") && !key.empty();
            SHFILEINFOW info{};
            UINT flags = SHGFI_SYSICONINDEX;
            if (!per_file) flags |= SHGFI_USEFILEATTRIBUTES;
            const std::wstring target = per_file ? full_path : L"x" + key;
            if (!::SHGetFileInfoW(target.c_str(), FILE_ATTRIBUTE_NORMAL, &info, sizeof(info), flags)) return {};

            com_ptr<IImageList> list;
            if (FAILED(::SHGetImageList(large ? SHIL_LARGE : SHIL_SMALL, IID_PPV_ARGS(list.put())))) return {};
            HICON icon = nullptr;
            if (FAILED(list->GetIcon(info.iIcon, ILD_TRANSPARENT, &icon)) || !icon) return {};
            auto pixels = icon_to_pixels(icon);
            ::DestroyIcon(icon);
            return pixels;
        }
    }

    IconCache::IconCache(bool large)
        : m_large(large), m_dispatcher(Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread())
    {
    }

    std::wstring IconCache::KeyFor(::dora::core::FileEntry const& entry, std::wstring const& full_path)
    {
        const auto ext = ::dora::core::extension_of(entry.name);
        // Per-file icons read the file; never do that for cloud files that are not on this device
        // (it would download them) or offline files. Those get their type's icon.
        constexpr std::uint32_t offline = 0x1000; // FILE_ATTRIBUTE_OFFLINE
        if (has_own_icon(ext) && !entry.is_online_only() && !(entry.attributes & offline)) return full_path;
        std::wstring key{ ext.empty() ? std::wstring_view{ L"." } : ext };
        std::transform(key.begin(), key.end(), key.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        return key;
    }

    IconCache::ImageSource IconCache::GetLocation(std::wstring const& path, Ready ready)
    {
        return Get(L"@" + path, path, std::move(ready));
    }

    bool IconCache::Has(std::wstring const& key) const
    {
        return m_icons.contains(key);
    }

    IconCache::ImageSource IconCache::Get(std::wstring const& key, std::wstring const& full_path, Ready ready)
    {
        if (auto it = m_icons.find(key); it != m_icons.end()) return it->second;
        auto& waiting = m_waiting[key];
        waiting.push_back(std::move(ready));
        if (waiting.size() == 1) Load(key, full_path);
        return nullptr;
    }

    fire_and_forget IconCache::Load(std::wstring key, std::wstring full_path)
    {
        auto alive = m_alive;
        auto dispatcher = m_dispatcher;
        const bool large = m_large;

        co_await resume_on_sta{};
        Pixels pixels = load_icon(key, full_path, large);

        co_await wil::resume_foreground(dispatcher);
        if (!*alive) co_return;

        ImageSource source{ nullptr };
        if (pixels.width > 0 && !pixels.bgra.empty())
        {
            Microsoft::UI::Xaml::Media::Imaging::WriteableBitmap bitmap(pixels.width, pixels.height);
            std::memcpy(bitmap.PixelBuffer().data(), pixels.bgra.data(), pixels.bgra.size());
            bitmap.Invalidate();
            source = bitmap;
        }

        // Per-file icons (one per .exe, .lnk...) are bounded so huge folders cannot grow memory forever.
        const bool per_file = !key.starts_with(L".");
        if (per_file && ++m_perFileCount > 4000)
        {
            std::erase_if(m_icons, [](auto const& kv) { return !kv.first.starts_with(L"."); });
            m_perFileCount = 0;
        }
        m_icons.insert_or_assign(key, source);

        auto callbacks = std::move(m_waiting[key]);
        m_waiting.erase(key);
        if (source)
        {
            for (auto const& callback : callbacks) callback(source);
        }
    }
}
