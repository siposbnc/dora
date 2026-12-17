#include "pch.h"
#include "FileListSource.h"
#include "FileItem.h"
#include "ThumbnailHost.h"

#include "dora/core/format.h"
#include "dora/core/sort.h"

#include <shellapi.h>

using namespace winrt;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Foundation::Collections;

namespace dora::app
{
    namespace
    {
        struct ChangedArgs : implements<ChangedArgs, IVectorChangedEventArgs>
        {
            ChangedArgs(CollectionChange change, std::uint32_t index) : m_change(change), m_index(index) {}
            CollectionChange CollectionChange() const noexcept { return m_change; }
            std::uint32_t Index() const noexcept { return m_index; }

        private:
            Windows::Foundation::Collections::CollectionChange m_change;
            std::uint32_t m_index;
        };

        struct Iterator : implements<Iterator, IIterator<IInspectable>>
        {
            explicit Iterator(com_ptr<FileListSource> owner) : m_owner(std::move(owner)) {}

            IInspectable Current()
            {
                if (!HasCurrent()) throw hresult_out_of_bounds();
                return m_owner->GetAt(m_index);
            }
            bool HasCurrent() const noexcept { return m_index < m_owner->Size(); }
            bool MoveNext() noexcept
            {
                if (HasCurrent()) ++m_index;
                return HasCurrent();
            }
            std::uint32_t GetMany(array_view<IInspectable> items)
            {
                const auto n = m_owner->GetMany(m_index, items);
                m_index += n;
                return n;
            }

        private:
            com_ptr<FileListSource> m_owner;
            std::uint32_t m_index = 0;
        };

        Microsoft::UI::Xaml::Media::Brush app_brush(wchar_t const* key)
        {
            auto resources = Microsoft::UI::Xaml::Application::Current().Resources();
            return resources.Lookup(box_value(key)).as<Microsoft::UI::Xaml::Media::Brush>();
        }
    }

    FileListSource::FileListSource(bool large_icons)
        : m_entries(std::make_shared<const EntryList>()),
          m_iconCache(large_icons),
          m_folderBrush(app_brush(L"DoraFolderBrush")),
          m_fileBrush(app_brush(L"DoraMutedBrush")),
          m_dispatcher(Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread())
    {
    }

    void FileListSource::Reset(EntrySnapshot entries, std::wstring folder)
    {
        m_folder = std::move(folder);
        m_checked.clear();
        m_cursor = -1;
        m_entries = entries ? std::move(entries) : std::make_shared<const EntryList>();
        m_items.clear();
        m_items.resize(m_entries->size());
        m_fillQueue.clear(); // folder checks for the previous rows
        // Thumbnails still queued for the previous contents are not wanted any more.
        ++m_thumbGeneration;
        if (m_thumbSize > 0) ::dora::app::ThumbnailHost::Instance().SetGeneration(m_thumbGeneration);
        m_now = ::dora::core::now_ticks();
        m_changed(*this, make<ChangedArgs>(CollectionChange::Reset, 0u));
    }

    ::dora::core::FileEntry const* FileListSource::EntryAt(std::uint32_t index) const noexcept
    {
        return index < m_entries->size() ? &(*m_entries)[index] : nullptr;
    }

    IInspectable FileListSource::GetAt(std::uint32_t index)
    {
        if (index >= m_entries->size()) throw hresult_out_of_bounds();
        auto& slot = m_items[index];
        if (!slot)
        {
            const auto& entry = (*m_entries)[index];
            auto item = make_self<winrt::Dora::implementation::FileItem>(entry, m_now,
                                                                         entry.is_directory() ? m_folderBrush : m_fileBrush,
                                                                         m_showExtensions,
                                                                         [&]() -> std::wstring_view {
                                                                             auto place = PlaceItemOf(entry);
                                                                             return place ? std::wstring_view{ place->note } : std::wstring_view{};
                                                                         }(),
                                                                         entry.tag != 0 ? std::wstring_view{} : std::wstring_view{ TypeNameOf(entry) },
                                                                         m_cloud && entry.tag == 0);
            if (!entry.is_directory() && entry.tag == 0)
            {
                // Real icon from the cache, or later: the row shows its glyph until then.
                std::wstring full = m_folder;
                if (!full.empty() && full.back() != L'\\') full += L'\\';
                full += entry.name;
                const auto key = IconCache::KeyFor(entry, full);
                winrt::weak_ref<winrt::Dora::implementation::FileItem> weak_item{ item };
                if (auto icon = m_iconCache.Get(key, full, [weak_item](auto const& source) {
                        if (auto strong = weak_item.get()) strong->SetIcon(source);
                    }))
                {
                    item->SetIcon(icon);
                }
            }
            if (entry.is_directory() && entry.tag == 0) RequestFolderFill(entry, item);
            if (m_thumbSize > 0) RequestThumbnail(entry, item);
            if (IsChecked(index)) item->SetChecked(true);
            if (m_cut && IsCut(entry)) item->SetCut(true);
            if (static_cast<std::int32_t>(index) == m_cursor) item->SetCursor(true);
            slot = item.as<IInspectable>();
        }
        return slot;
    }

    bool FileListSource::IsChecked(std::uint32_t index) const noexcept
    {
        const auto i = static_cast<std::int32_t>(index);
        for (auto const& [first, last] : m_checked)
        {
            if (i >= first && i <= last) return true;
        }
        return false;
    }

    void FileListSource::SetCheckedRanges(std::vector<std::pair<std::int32_t, std::int32_t>> ranges)
    {
        m_checked = std::move(ranges);
        for (std::uint32_t i = 0; i < m_items.size(); ++i)
        {
            if (m_items[i]) winrt::get_self<winrt::Dora::implementation::FileItem>(m_items[i].as<winrt::Dora::FileItem>())->SetChecked(IsChecked(i));
        }
    }

    bool FileListSource::IsCut(::dora::core::FileEntry const& entry) const
    {
        if (!m_cut || m_cut->empty() || entry.tag != 0) return false;
        std::wstring full = m_folder;
        if (!full.empty() && full.back() != L'\\') full += L'\\';
        full += entry.name;
        for (auto& ch : full) ch = static_cast<wchar_t>(::towlower(ch));
        return m_cut->contains(full);
    }

    void FileListSource::SetCutPaths(std::shared_ptr<const std::unordered_set<std::wstring>> cut)
    {
        m_cut = std::move(cut);
        for (std::uint32_t i = 0; i < m_items.size(); ++i)
        {
            if (m_items[i])
                winrt::get_self<winrt::Dora::implementation::FileItem>(m_items[i].as<winrt::Dora::FileItem>())->SetCut(IsCut((*m_entries)[i]));
        }
    }

    void FileListSource::SetRenaming(std::int32_t index, bool renaming)
    {
        if (index < 0 || static_cast<std::size_t>(index) >= m_items.size()) return;
        if (renaming) GetAt(static_cast<std::uint32_t>(index)); // make sure the row object exists
        if (auto& slot = m_items[static_cast<std::size_t>(index)])
            winrt::get_self<winrt::Dora::implementation::FileItem>(slot.as<winrt::Dora::FileItem>())->SetRenaming(renaming);
    }

    void FileListSource::SetCursor(std::int32_t index)
    {
        if (index == m_cursor) return;
        auto set = [this](std::int32_t i, bool on) {
            if (i >= 0 && static_cast<std::size_t>(i) < m_items.size() && m_items[static_cast<std::size_t>(i)])
                winrt::get_self<winrt::Dora::implementation::FileItem>(m_items[static_cast<std::size_t>(i)].as<winrt::Dora::FileItem>())->SetCursor(on);
        };
        set(m_cursor, false);
        m_cursor = index;
        set(m_cursor, true);
    }

    void FileListSource::ApplyFolderSizes(std::unordered_map<std::wstring, std::uint64_t> const& sizes)
    {
        if (!m_entries || sizes.empty()) return;
        auto updated = std::make_shared<EntryList>(*m_entries);
        for (std::size_t i = 0; i < updated->size(); ++i)
        {
            auto& entry = (*updated)[i];
            if (!entry.is_directory()) continue;
            std::wstring key = entry.name;
            ::CharUpperBuffW(key.data(), static_cast<DWORD>(key.size()));
            const auto found = sizes.find(key);
            if (found == sizes.end()) continue;
            entry.size = found->second;
            entry.sized = true;
            if (i < m_items.size() && m_items[i])
                winrt::get_self<winrt::Dora::implementation::FileItem>(m_items[i].as<winrt::Dora::FileItem>())
                    ->SetSize(winrt::hstring{ ::dora::core::format_size(entry.size) });
        }
        m_entries = std::move(updated);
    }

    std::uint32_t FileListSource::Size() const noexcept
    {
        return static_cast<std::uint32_t>(m_entries->size());
    }

    bool FileListSource::IndexOf(IInspectable const& value, std::uint32_t& index) const
    {
        // Only rows that were created can be asked about, so searching the cache is enough.
        for (std::uint32_t i = 0; i < m_items.size(); ++i)
        {
            if (m_items[i] && m_items[i] == value)
            {
                index = i;
                return true;
            }
        }
        index = 0;
        return false;
    }

    std::uint32_t FileListSource::GetMany(std::uint32_t start, array_view<IInspectable> items)
    {
        const auto size = Size();
        if (start >= size) return 0;
        const auto n = std::min<std::uint32_t>(items.size(), size - start);
        for (std::uint32_t i = 0; i < n; ++i) items[i] = GetAt(start + i);
        return n;
    }

    IVectorView<IInspectable> FileListSource::GetView()
    {
        return *this;
    }

    void FileListSource::SetAt(std::uint32_t, IInspectable const&) { throw hresult_illegal_method_call(); }
    void FileListSource::InsertAt(std::uint32_t, IInspectable const&) { throw hresult_illegal_method_call(); }
    void FileListSource::RemoveAt(std::uint32_t) { throw hresult_illegal_method_call(); }
    void FileListSource::Append(IInspectable const&) { throw hresult_illegal_method_call(); }
    void FileListSource::RemoveAtEnd() { throw hresult_illegal_method_call(); }
    void FileListSource::Clear() { throw hresult_illegal_method_call(); }
    void FileListSource::ReplaceAll(array_view<IInspectable const>) { throw hresult_illegal_method_call(); }

    IIterator<IInspectable> FileListSource::First()
    {
        return make<Iterator>(get_strong());
    }

    event_token FileListSource::VectorChanged(VectorChangedEventHandler<IInspectable> const& handler)
    {
        return m_changed.add(handler);
    }

    void FileListSource::VectorChanged(event_token const& token) noexcept
    {
        m_changed.remove(token);
    }

    std::wstring const& FileListSource::TypeNameOf(::dora::core::FileEntry const& entry)
    {
        // The shell's type name ("Text Document"), looked up once per extension; it comes from the
        // registry (no file access), so it is cheap enough for the rows being shown.
        const bool folder = entry.is_directory();
        std::wstring key = folder ? std::wstring{ L"<folder>" } : std::wstring{ ::dora::core::extension_of(entry.name) };
        for (auto& ch : key) ch = static_cast<wchar_t>(::towlower(ch));
        if (auto it = m_typeNames.find(key); it != m_typeNames.end()) return it->second;
        SHFILEINFOW info{};
        std::wstring name;
        const std::wstring probe = folder ? std::wstring{ L"folder" } : L"x" + key;
        if (::SHGetFileInfoW(probe.c_str(), folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &info, sizeof(info),
                             SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES))
            name = info.szTypeName;
        return m_typeNames.emplace(std::move(key), std::move(name)).first->second;
    }
    void FileListSource::RequestThumbnail(::dora::core::FileEntry const& entry,
                                          winrt::com_ptr<winrt::Dora::implementation::FileItem> const& item)
    {
        // Folders keep Dora's glyph; cloud files that are not on this device are never touched
        // (a thumbnail would download them); places (drives, Recycle Bin) have no file to show.
        constexpr std::uint32_t offline = 0x1000;
        if (entry.is_directory() || entry.tag != 0 || entry.is_online_only() || (entry.attributes & offline)) return;
        std::wstring full = m_folder;
        if (!full.empty() && full.back() != L'\\') full += L'\\';
        full += entry.name;
        const std::wstring key = std::to_wstring(m_thumbSize) + L"|" + std::to_wstring(entry.last_write) + L"|" + full;
        if (auto it = m_thumbs.find(key); it != m_thumbs.end())
        {
            item->SetThumbnail(it->second);
            return;
        }
        winrt::weak_ref<winrt::Dora::implementation::FileItem> weak_item{ item };
        auto weak_self = get_weak();
        auto dispatcher = m_dispatcher;
        ::dora::app::ThumbnailHost::Instance().Request(
            full, m_thumbSize, m_thumbGeneration,
            [weak_item, weak_self, dispatcher, key](std::vector<std::uint8_t> pixels, std::uint32_t width, std::uint32_t height) {
                if (pixels.empty()) return;
                dispatcher.TryEnqueue([weak_item, weak_self, key, pixels = std::move(pixels), width, height]() {
                    auto self = weak_self.get();
                    if (!self) return;
                    Microsoft::UI::Xaml::Media::Imaging::WriteableBitmap bitmap(static_cast<std::int32_t>(width),
                                                                                static_cast<std::int32_t>(height));
                    std::memcpy(bitmap.PixelBuffer().data(), pixels.data(), pixels.size());
                    bitmap.Invalidate();
                    if (self->m_thumbs.size() > 600) self->m_thumbs.clear(); // bounded: recent ones only
                    self->m_thumbs.insert_or_assign(key, bitmap);
                    if (auto strong = weak_item.get()) strong->SetThumbnail(bitmap);
                });
            });
    }

    namespace
    {
        // Whether a folder holds anything (one directory read; stops at the first entry).
        bool folder_has_content(std::wstring const& path)
        {
            std::wstring pattern = path;
            if (!pattern.empty() && pattern.back() != L'\\') pattern += L'\\';
            pattern += L'*';
            WIN32_FIND_DATAW data{};
            HANDLE find = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
            if (find == INVALID_HANDLE_VALUE) return false; // empty, or not readable: the outline
            bool any = false;
            do
            {
                const std::wstring_view name{ data.cFileName };
                if (name != L"." && name != L"..")
                {
                    any = true;
                    break;
                }
            } while (::FindNextFileW(find, &data));
            ::FindClose(find);
            return any;
        }
    }

    void FileListSource::RequestFolderFill(::dora::core::FileEntry const& entry,
                                           winrt::com_ptr<winrt::Dora::implementation::FileItem> const& item)
    {
        // Never read cloud folders that are not on this device (that would fetch them) or offline ones.
        constexpr std::uint32_t offline = 0x1000, recall_on_open = 0x40000, recall_on_access = 0x400000;
        if (entry.is_online_only() || (entry.attributes & (offline | recall_on_open | recall_on_access))) return;
        std::wstring full = m_folder;
        if (!full.empty() && full.back() != L'\\') full += L'\\';
        full += entry.name;
        std::wstring key = std::to_wstring(entry.last_write) + L"|" + full;
        if (auto it = m_hasContent.find(key); it != m_hasContent.end())
        {
            if (it->second) item->SetFolderFilled(); // known: no outline-then-solid flicker
            return;
        }
        m_fillQueue.push_back({ std::move(full), std::move(key), winrt::weak_ref<winrt::Dora::implementation::FileItem>{ item } });
        if (m_fillRunning) return;
        m_fillRunning = true;
        // Once the list has made this pass's rows, so they go as one batch.
        m_dispatcher.TryEnqueue(winrt::Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
            if (auto self = weak.get()) self->RunFillQueue();
        });
    }

    winrt::fire_and_forget FileListSource::RunFillQueue()
    {
        auto strong = get_strong();
        while (!m_fillQueue.empty())
        {
            auto batch = std::move(m_fillQueue);
            m_fillQueue.clear();
            std::vector<std::wstring> paths;
            paths.reserve(batch.size());
            for (auto const& job : batch) paths.push_back(job.path);

            co_await winrt::resume_background();
            std::vector<char> has(paths.size());
            for (std::size_t i = 0; i < paths.size(); ++i) has[i] = folder_has_content(paths[i]);
            co_await wil::resume_foreground(m_dispatcher);

            if (m_hasContent.size() > 20000) m_hasContent.clear(); // bounded
            for (std::size_t i = 0; i < batch.size(); ++i)
            {
                m_hasContent.insert_or_assign(batch[i].key, has[i] != 0);
                if (has[i])
                {
                    if (auto item = batch[i].item.get()) item->SetFolderFilled();
                }
            }
        }
        m_fillRunning = false;
    }
}
