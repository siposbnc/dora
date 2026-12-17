#include "pch.h"
#include "FileItem.h"
#if __has_include("FileItem.g.cpp")
#include "FileItem.g.cpp"
#endif

#include "dora/core/format.h"
#include "dora/core/sort.h"

#include <algorithm>
#include <array>
#include <cwctype>

namespace winrt::Dora::implementation
{
    namespace
    {
        bool ext_in(std::wstring_view ext, std::initializer_list<std::wstring_view> list) noexcept
        {
            return std::any_of(list.begin(), list.end(), [&](std::wstring_view candidate) {
                return ::CompareStringOrdinal(ext.data(), static_cast<int>(ext.size()), candidate.data(),
                                              static_cast<int>(candidate.size()), TRUE) == CSTR_EQUAL;
            });
        }
    }

    wchar_t const* FileItem::GlyphFor(::dora::core::FileEntry const& entry) noexcept
    {
        if (entry.is_directory()) return L"\uE8B7"; // Folder
        const auto ext = ::dora::core::extension_of(entry.name);
        if (ext_in(ext, { L".png", L".jpg", L".jpeg", L".gif", L".bmp", L".webp", L".heic", L".tif", L".tiff", L".svg" }))
            return L"\uEB9F"; // Photo
        if (ext_in(ext, { L".mp4", L".mkv", L".mov", L".avi", L".wmv", L".webm" })) return L"\uE714"; // Video
        if (ext_in(ext, { L".mp3", L".flac", L".wav", L".m4a", L".ogg", L".aac" })) return L"\uE8D6"; // Audio
        if (ext_in(ext, { L".zip", L".7z", L".rar", L".tar", L".gz", L".msix", L".cab" })) return L"\uE7B8"; // Package
        if (ext_in(ext, { L".cpp", L".h", L".hpp", L".c", L".cs", L".js", L".ts", L".json", L".xml", L".xaml",
                          L".py", L".rs", L".go", L".sln", L".vcxproj", L".ps1", L".idl", L".toml", L".yml", L".yaml" }))
            return L"\uE943"; // Code
        if (ext_in(ext, { L".exe", L".msi", L".bat", L".cmd" })) return L"\uE756"; // CommandPrompt
        return L"\uE8A5"; // Document
    }

    FileItem::FileItem(::dora::core::FileEntry const& entry, std::int64_t now_ticks,
                       Microsoft::UI::Xaml::Media::Brush const& icon_brush, bool show_extension, std::wstring_view note,
                       std::wstring_view type_name, bool cloud)
        : m_iconBrush(icon_brush)
    {
        std::wstring_view name{ entry.name };
        if (!note.empty()) m_location = hstring{ note }; // e.g. "from D:\Work" in the Recycle Bin
        // Search results carry a relative path ("sub\deeper\file.txt"): show the name, and the
        // folder it is in after it.
        if (const auto slash = name.find_last_of(L'\\'); slash != std::wstring_view::npos)
        {
            m_location = hstring{ L"   in " + std::wstring{ name.substr(0, slash) } };
            name = name.substr(slash + 1);
        }
        const auto ext = entry.is_directory() ? std::wstring_view{} : ::dora::core::extension_of(name);
        m_stem = hstring{ name.substr(0, name.size() - ext.size()) };
        m_extension = show_extension ? hstring{ ext } : hstring{};
        m_modified = entry.last_write == 0 ? hstring{} : hstring{ ::dora::core::format_relative_date(entry.last_write, now_ticks) };
        m_size = entry.is_directory() && !entry.sized ? hstring{} : hstring{ ::dora::core::format_size(entry.size) };
        m_glyph = GlyphFor(entry);
        m_created = entry.creation == 0 ? hstring{} : hstring{ ::dora::core::format_relative_date(entry.creation, now_ticks) };
        m_typeName = hstring{ type_name };
        if (!ext.empty())
        {
            std::wstring upper{ ext.substr(1) };
            for (auto& ch : upper) ch = static_cast<wchar_t>(::towupper(ch));
            m_extensionText = hstring{ upper };
        }
        // Explorer's attribute letters.
        std::wstring letters;
        struct Flag { std::uint32_t bit; wchar_t letter; };
        static constexpr Flag flags[]{ { 0x1, L'R' }, { 0x2, L'H' }, { 0x4, L'S' }, { 0x20, L'A' }, { 0x800, L'C' },
                                       { 0x4000, L'E' }, { 0x400, L'L' }, { 0x1000, L'O' } };
        if (entry.tag == 0)
        {
            for (auto const& f : flags)
            {
                if (entry.attributes & f.bit) letters += f.letter;
            }
        }
        m_attributes = hstring{ letters };
        m_hidden = entry.tag == 0 && (entry.attributes & 0x2) != 0; // FILE_ATTRIBUTE_HIDDEN
        if (cloud)
        {
            // Same meaning as Explorer's status column: cloud = online-only, filled check = always
            // kept on this device, outline check = on this device (can be freed up).
            constexpr std::uint32_t pinned = 0x80000; // FILE_ATTRIBUTE_PINNED
            if (entry.is_online_only()) m_syncGlyph = L"   \uE753";
            else if (entry.attributes & pinned) m_syncGlyph = L"   \uEC61";
            else m_syncGlyph = L"   \uE930";
        }
        if (entry.tag != 0 && name.size() == 2 && name[1] == L':') m_glyph = L"\uEDA2"; // a drive in This PC
    }

    void FileItem::SetThumbnail(Microsoft::UI::Xaml::Media::ImageSource const& source)
    {
        m_thumbnail = source;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"Thumbnail" });
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"ShowTileGlyph" });
    }

    void FileItem::SetSize(hstring const& size)
    {
        if (m_size == size) return;
        m_size = size;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"Size" });
    }

    void FileItem::SetFolderFilled()
    {
        constexpr wchar_t filled[] = L"\uE8D5"; // FolderFill: the same shape as the outline E8B7
        if (m_glyph == filled) return;
        m_glyph = filled;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"Glyph" });
    }

    void FileItem::SetCut(bool cut)
    {
        if (m_cut == cut) return;
        m_cut = cut;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"ItemOpacity" });
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"TextOpacity" });
    }

    void FileItem::SetRenaming(bool renaming)
    {
        if (m_renaming == renaming) return;
        m_renaming = renaming;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"TextOpacity" });
    }

    void FileItem::SetChecked(bool checked)
    {
        if (m_checked == checked) return;
        m_checked = checked;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"ShowCheck" });
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"CheckOpacity" });
    }

    void FileItem::SetCursor(bool cursor)
    {
        if (m_cursor == cursor) return;
        m_cursor = cursor;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"CursorOpacity" });
    }

    void FileItem::SetIcon(Microsoft::UI::Xaml::Media::ImageSource const& icon)
    {
        m_icon = icon;
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"Icon" });
        m_propertyChanged(*this, Microsoft::UI::Xaml::Data::PropertyChangedEventArgs{ L"ShowGlyph" });
    }
}
