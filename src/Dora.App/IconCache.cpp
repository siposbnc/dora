#include "pch.h"
#include "IconCache.h"

#include "dora/core/sort.h"

#include <commoncontrols.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>
#include <winrt/Windows.Storage.Streams.h>

#include <algorithm>
#include <cwctype>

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

        // Runs on a background thread. Only per-file icons touch the disk.
        Pixels load_icon(std::wstring const& key, std::wstring const& full_path, bool large)
        {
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

        co_await resume_background();
        // Shell icon lookups are COM calls; make sure this pool thread is in the MTA.
        const HRESULT com = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Pixels pixels = load_icon(key, full_path, large);
        if (SUCCEEDED(com)) ::CoUninitialize();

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
