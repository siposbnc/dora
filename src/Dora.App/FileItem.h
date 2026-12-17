#pragma once

#include "FileItem.g.h"

#include "dora/core/file_entry.h"

namespace winrt::Dora::implementation
{
    struct FileItem : FileItemT<FileItem>
    {
        FileItem(::dora::core::FileEntry const& entry, std::int64_t now_ticks,
                 Microsoft::UI::Xaml::Media::Brush const& icon_brush, bool show_extension = true,
                 std::wstring_view note = {}, std::wstring_view type_name = {},
                 bool cloud = false);

        hstring Stem() const { return m_stem; }
        hstring Extension() const { return m_extension; }
        hstring Location() const { return m_location; }
        hstring Modified() const { return m_modified; }
        hstring Size() const { return m_size; }
        hstring Created() const { return m_created; }
        hstring TypeName() const { return m_typeName; }
        hstring ExtensionText() const { return m_extensionText; }
        hstring Attributes() const { return m_attributes; }
        hstring SyncGlyph() const { return m_syncGlyph; }
        Microsoft::UI::Xaml::Media::ImageSource Thumbnail() const { return m_thumbnail; }
        bool ShowTileGlyph() const { return !m_thumbnail; }
        void SetThumbnail(Microsoft::UI::Xaml::Media::ImageSource const& source);
        hstring Glyph() const { return m_glyph; }
        Microsoft::UI::Xaml::Media::Brush IconBrush() const { return m_iconBrush; }
        Microsoft::UI::Xaml::Media::ImageSource Icon() const { return m_icon; }
        bool ShowGlyph() const { return m_icon == nullptr; }
        bool ShowCheck() const { return m_checked; }
        double CheckOpacity() const { return m_checked ? 1.0 : 0.0; }
        void SetChecked(bool checked);
        double CursorOpacity() const { return m_cursor ? 1.0 : 0.0; }
        double ItemOpacity() const { return m_cut ? 0.4 : m_hidden ? 0.55 : 1.0; }
        double TextOpacity() const { return m_renaming ? 0.0 : ItemOpacity(); }
        void SetCut(bool cut);
        void SetRenaming(bool renaming);
        void SetCursor(bool cursor);

        // UI thread. Folders: the solid folder glyph once the folder is known to hold something
        // (empty ones keep the outline).
        void SetFolderFilled();

        // UI thread. Folders: their measured size arrives later (folder sizes).
        void SetSize(hstring const& size);

        // UI thread. Swaps the placeholder glyph for the real icon.
        void SetIcon(Microsoft::UI::Xaml::Media::ImageSource const& icon);

        event_token PropertyChanged(Microsoft::UI::Xaml::Data::PropertyChangedEventHandler const& handler)
        {
            return m_propertyChanged.add(handler);
        }
        void PropertyChanged(event_token const& token) noexcept { m_propertyChanged.remove(token); }

        // Segoe Fluent Icons glyph for an entry: folders, and files until their icon is loaded.
        static wchar_t const* GlyphFor(::dora::core::FileEntry const& entry) noexcept;

    private:
        hstring m_stem;
        hstring m_extension;
        hstring m_location;
        hstring m_modified;
        hstring m_size;
        hstring m_created;
        hstring m_typeName;
        hstring m_extensionText;
        hstring m_attributes;
        hstring m_syncGlyph;
        Microsoft::UI::Xaml::Media::ImageSource m_thumbnail{ nullptr };
        hstring m_glyph;
        Microsoft::UI::Xaml::Media::Brush m_iconBrush{ nullptr };
        Microsoft::UI::Xaml::Media::ImageSource m_icon{ nullptr };
        bool m_checked = false;
        bool m_cursor = false;
        bool m_hidden = false;   // hidden attribute: shown dimmed (design system: FileRow)
        bool m_cut = false;      // cut to the clipboard: dimmed until pasted
        bool m_renaming = false; // its name is being edited in place
        event<Microsoft::UI::Xaml::Data::PropertyChangedEventHandler> m_propertyChanged;
    };
}
