#pragma once

#include "FileItem.g.h"

#include "dora/core/file_entry.h"

namespace winrt::Dora::implementation
{
    struct FileItem : FileItemT<FileItem>
    {
        FileItem(::dora::core::FileEntry const& entry, std::int64_t now_ticks,
                 Microsoft::UI::Xaml::Media::Brush const& icon_brush);

        hstring Stem() const { return m_stem; }
        hstring Extension() const { return m_extension; }
        hstring Modified() const { return m_modified; }
        hstring Size() const { return m_size; }
        hstring Glyph() const { return m_glyph; }
        Microsoft::UI::Xaml::Media::Brush IconBrush() const { return m_iconBrush; }

        // Segoe Fluent Icons glyph for an entry. Placeholder until real shell icons land.
        static wchar_t const* GlyphFor(::dora::core::FileEntry const& entry) noexcept;

    private:
        hstring m_stem;
        hstring m_extension;
        hstring m_modified;
        hstring m_size;
        hstring m_glyph;
        Microsoft::UI::Xaml::Media::Brush m_iconBrush{ nullptr };
    };
}
