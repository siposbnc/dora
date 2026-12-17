#pragma once

#include "IconCache.h"
#include "Places.h"
#include "FileItem.h"
#include "dora/core/file_entry.h"

#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace dora::app
{
    using EntryList = std::vector<::dora::core::FileEntry>;
    using EntrySnapshot = std::shared_ptr<const EntryList>;

    // Read-only, virtualizing items source for the file list.
    //
    // The list control only asks for the rows it shows (GetAt), so a FileItem is created
    // per visible row, not per entry: a 100k-item folder costs one native vector plus a
    // few dozen WinRT objects. Contents are swapped as a whole (Reset); the enumeration
    // and sorting happen off the UI thread and hand over an immutable snapshot.
    struct FileListSource
        : winrt::implements<FileListSource,
                            winrt::Windows::Foundation::Collections::IObservableVector<winrt::Windows::Foundation::IInspectable>,
                            winrt::Windows::Foundation::Collections::IVector<winrt::Windows::Foundation::IInspectable>,
                            winrt::Windows::Foundation::Collections::IVectorView<winrt::Windows::Foundation::IInspectable>,
                            winrt::Windows::Foundation::Collections::IIterable<winrt::Windows::Foundation::IInspectable>>
    {
        using IInspectable = winrt::Windows::Foundation::IInspectable;

        explicit FileListSource(bool large_icons);

        // UI thread only. 'folder' is where the entries live (for per-file icons).
        void Reset(EntrySnapshot entries, std::wstring folder);
        EntrySnapshot Entries() const noexcept { return m_entries; }
        ::dora::core::FileEntry const* EntryAt(std::uint32_t index) const noexcept;

        // Rows inside these [first, last] ranges show a checkmark (only used for multi-selection;
        // pass none to hide all). Applies to existing rows and to rows created later.
        void SetCheckedRanges(std::vector<std::pair<std::int32_t, std::int32_t>> ranges);

        // File extensions on/off (takes effect at the next Reset).
        void SetShowExtensions(bool show) noexcept { m_showExtensions = show; }
        void SetCloud(bool cloud) noexcept { m_cloud = cloud; } // a OneDrive-style folder: rows show sync status

        // Icon views: thumbnails of this edge length in pixels (0 = details view, none). Takes
        // effect at the next Reset.
        void SetThumbnailSize(std::uint32_t pixels) noexcept { m_thumbSize = pixels; }

        // Places that are not folders: the rows' shell items (notes, IDs). Takes effect at the next Reset.
        void SetPlaceItems(std::shared_ptr<const places::Items> items) noexcept { m_placeItems = std::move(items); }
        places::Item const* PlaceItemOf(::dora::core::FileEntry const& entry) const noexcept
        {
            if (!m_placeItems || entry.tag == 0 || entry.tag > m_placeItems->size()) return nullptr;
            return &(*m_placeItems)[entry.tag - 1];
        }

        // Cut items (full paths, lower case) are dimmed until pasted. Applies to existing rows too.
        void SetCutPaths(std::shared_ptr<const std::unordered_set<std::wstring>> cut);
        // The row whose name is being edited in place hides its own name meanwhile.
        void SetRenaming(std::int32_t index, bool renaming);

        // Folder sizes measured since the last Reset: the rows show them, in place (no Reset, so
        // scrolling and selection are untouched). Keyed by upper-case name. UI thread.
        void ApplyFolderSizes(std::unordered_map<std::wstring, std::uint64_t> const& sizes);

        // Row that shows the keyboard-cursor outline (-1 = none).
        void SetCursor(std::int32_t index);

        // IVector / IVectorView
        IInspectable GetAt(std::uint32_t index);
        std::uint32_t Size() const noexcept;
        bool IndexOf(IInspectable const& value, std::uint32_t& index) const;
        std::uint32_t GetMany(std::uint32_t start, winrt::array_view<IInspectable> items);
        winrt::Windows::Foundation::Collections::IVectorView<IInspectable> GetView();
        void SetAt(std::uint32_t, IInspectable const&);
        void InsertAt(std::uint32_t, IInspectable const&);
        void RemoveAt(std::uint32_t);
        void Append(IInspectable const&);
        void RemoveAtEnd();
        void Clear();
        void ReplaceAll(winrt::array_view<IInspectable const>);

        // IIterable
        winrt::Windows::Foundation::Collections::IIterator<IInspectable> First();

        // IObservableVector
        winrt::event_token VectorChanged(
            winrt::Windows::Foundation::Collections::VectorChangedEventHandler<IInspectable> const& handler);
        void VectorChanged(winrt::event_token const& token) noexcept;

    private:
        EntrySnapshot m_entries;
        std::wstring m_folder;
        IconCache m_iconCache;
        std::wstring const& TypeNameOf(::dora::core::FileEntry const& entry); // cached per extension
        std::unordered_map<std::wstring, std::wstring> m_typeNames;
        std::vector<IInspectable> m_items;     // lazily created row objects, same indices as m_entries
        std::vector<std::pair<std::int32_t, std::int32_t>> m_checked;
        std::int32_t m_cursor = -1;
        bool m_showExtensions = true;
        bool m_cloud = false;
        std::uint32_t m_thumbSize = 0;
        std::uint64_t m_thumbGeneration = 0;
        std::unordered_map<std::wstring, winrt::Microsoft::UI::Xaml::Media::ImageSource> m_thumbs; // recent thumbnails
        winrt::Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        void RequestThumbnail(::dora::core::FileEntry const& entry, winrt::com_ptr<winrt::Dora::implementation::FileItem> const& item);
        // Folders that hold something get the solid folder glyph. Checked off the UI thread for the
        // rows being shown, a batch at a time; answers are kept (keyed by the folder's
        // last-write time, which changes when its contents do).
        struct FillJob
        {
            std::wstring path;
            std::wstring key;
            winrt::weak_ref<winrt::Dora::implementation::FileItem> item;
        };
        void RequestFolderFill(::dora::core::FileEntry const& entry, winrt::com_ptr<winrt::Dora::implementation::FileItem> const& item);
        winrt::fire_and_forget RunFillQueue();
        std::vector<FillJob> m_fillQueue;
        bool m_fillRunning = false;
        std::unordered_map<std::wstring, bool> m_hasContent;
        std::shared_ptr<const places::Items> m_placeItems;
        std::shared_ptr<const std::unordered_set<std::wstring>> m_cut;
        bool IsCut(::dora::core::FileEntry const& entry) const;
        bool IsChecked(std::uint32_t index) const noexcept;
        std::int64_t m_now = 0;                // "now" for relative dates, fixed per snapshot
        winrt::Microsoft::UI::Xaml::Media::Brush m_folderBrush{ nullptr };
        winrt::Microsoft::UI::Xaml::Media::Brush m_fileBrush{ nullptr };
        winrt::event<winrt::Windows::Foundation::Collections::VectorChangedEventHandler<IInspectable>> m_changed;
    };
}
