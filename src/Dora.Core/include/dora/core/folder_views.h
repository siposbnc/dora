#pragma once

#include "dora/core/sort.h"

#include <cstddef>
#include <cstdint>
#include <list>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace dora::core
{
    // How a folder is shown: the view mode (the app's numbering: 0 Details, 1 Columns, 2 Icons),
    // the icon zoom in percent and the sort order.
    struct FolderView
    {
        std::int32_t mode = 0;
        std::int32_t zoom = 100;
        SortOrder sort{};

        friend bool operator==(FolderView const& a, FolderView const& b)
        {
            return a.mode == b.mode && a.zoom == b.zoom && a.sort.key == b.sort.key && a.sort.ascending == b.sort.ascending &&
                   a.sort.folders_first == b.sort.folders_first;
        }
    };

    // The views people chose for particular folders. Paths compare the way Windows does (case
    // ignored, a trailing backslash ignored). Keeps the `limit` most recently changed folders.
    // Not thread-safe.
    class FolderViews
    {
    public:
        explicit FolderViews(std::size_t limit = 5000) : m_limit(limit) {}

        std::optional<FolderView> find(std::wstring_view folder) const;
        void remember(std::wstring_view folder, FolderView const& view); // becomes the most recent
        bool forget(std::wstring_view folder);
        void clear();
        std::size_t size() const { return m_order.size(); }

        // One line per folder, oldest first: "mode<TAB>zoom<TAB>key<TAB>ascending<TAB>folders_first<TAB>path".
        std::wstring save() const;
        // Reads what save() wrote; lines that don't parse are skipped.
        void load(std::wstring_view text);
        // The same, as a UTF-8 file (written to a temporary file first, then swapped in).
        bool save_file(std::wstring const& file) const;
        bool load_file(std::wstring const& file);

    private:
        struct Entry
        {
            std::wstring key;
            std::wstring path;
            FolderView view;
        };
        static std::wstring key_of(std::wstring_view folder);

        std::size_t m_limit;
        std::list<Entry> m_order; // oldest first
        std::unordered_map<std::wstring, std::list<Entry>::iterator> m_index;
    };
}
