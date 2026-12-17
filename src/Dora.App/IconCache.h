#pragma once

#include "dora/core/file_entry.h"

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace dora::app
{
    // System file icons for the list, loaded off the UI thread and cached.
    //
    // Most types share one icon per extension (".txt", ".pdf"), looked up without touching
    // the file. Types whose icon lives in the file itself (.exe, .lnk, .ico, .url, ...) are
    // cached per path. UI thread only (except the loading, which it does in the background).
    class IconCache
    {
    public:
        using ImageSource = winrt::Microsoft::UI::Xaml::Media::ImageSource;
        using Ready = std::function<void(ImageSource const&)>;

        // `large` = 32 px source icons (for scale > 100%), else 16 px.
        explicit IconCache(bool large);

        // Cache key for an entry: ".ext" for most files, the full path for per-file icons.
        static std::wstring KeyFor(::dora::core::FileEntry const& entry, std::wstring const& full_path);

        // Returns the cached icon, or null and calls `ready` later (on the UI thread) once
        // loaded. Several requests for the same key share one load.
        ImageSource Get(std::wstring const& key, std::wstring const& full_path, Ready ready);

        // A folder or place's own icon (tabs). Null, now or in `ready`, also means "no icon of its
        // own" (a plain folder): use Dora's folder glyph. `ready` is only called with an icon.
        ImageSource GetLocation(std::wstring const& path, Ready ready);
        bool Has(std::wstring const& key) const; // loaded (icon or none)

    private:
        winrt::fire_and_forget Load(std::wstring key, std::wstring full_path);

        bool m_large;
        winrt::Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        std::unordered_map<std::wstring, ImageSource> m_icons;          // null value = failed, use glyph
        std::unordered_map<std::wstring, std::vector<Ready>> m_waiting; // loads in flight
        std::size_t m_perFileCount = 0;
        std::shared_ptr<bool> m_alive = std::make_shared<bool>(true);
    public:
        ~IconCache() { *m_alive = false; }
    };
}
