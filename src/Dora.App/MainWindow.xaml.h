#pragma once

#include "MainWindow.g.h"
#include "FileItem.h"
#include "FileListSource.h"
#include "Places.h"

#include "dora/core/session.h"
#include "dora/core/sort.h"
#include "dora/core/watcher.h"

#include <array>
#include <cstdio>
#include <functional>
#include <map>
#include <deque>

namespace winrt::Dora::implementation
{
    // Everything that belongs to one tab. The window shows one tab at a time through a single
    // list control; switching tabs swaps the snapshot in, so it is instant and keeps scroll position.
    struct TabState
    {
        std::uint64_t id = 0;
        std::wstring path;
        std::vector<std::wstring> back;
        std::vector<std::wstring> forward;
        ::dora::core::SortOrder sort{};

        ::dora::app::EntrySnapshot entries;   // last snapshot (partial while loading)
        bool loaded = false;                  // a complete listing has arrived
        std::uint32_t error = 0;
        std::stop_source stop;
        std::uint64_t generation = 0;         // bumps on every load; stale results are dropped
        std::chrono::steady_clock::time_point load_start{};
        bool first_shown = false;

        std::int32_t first_visible = 0;       // scroll position to restore when the tab is shown again
        std::wstring select_after_load;       // child to select when coming back up (e.g. after Backspace)
        std::wstring timing;

        Microsoft::UI::Xaml::Controls::TabViewItem item{ nullptr };
        Microsoft::UI::Xaml::Controls::TextBlock header_text{ nullptr };
        Microsoft::UI::Xaml::Controls::ProgressRing header_ring{ nullptr };
        Microsoft::UI::Dispatching::DispatcherQueueTimer busy_timer{ nullptr }; // shows the spinner if loading is slow
        Microsoft::UI::Dispatching::DispatcherQueueTimer timeout_timer{ nullptr }; // network locations: give up after a while
        bool busy = false;
        bool stale = false;  // list still shows the previous folder while the new one loads (dimmed)
        bool silent = false; // current load is a live-update refresh: no dimming/spinner, keep selection

        // Filter (as you type, this folder) and search (this folder and below, Enter with Subfolders on)
        std::wstring filter;
        std::wstring search;
        ::dora::app::EntrySnapshot filtered;        // cache: entries filtered by filtered_text
        ::dora::app::EntrySnapshot filtered_from;
        std::wstring filtered_text;
        std::wstring free_text;                     // "126 GB free" for the footer
        bool rename_after_load = false;             // a new folder: start renaming it once it shows
        bool cloud = false;                         // inside a OneDrive-style sync root (rows show sync status)
        std::shared_ptr<const ::dora::app::places::Items> place_items; // This PC, Recycle Bin...: the rows' shell items

        // Live updates: watches watched_path while the tab shows it.
        std::unique_ptr<::dora::core::DirectoryWatcher> watcher;
        std::wstring watched_path;
    };

    struct ClosedTab
    {
        std::uint32_t index = 0; // position in the tab strip, to reopen it in the same place
        std::wstring path;
        std::vector<std::wstring> back;
        std::vector<std::wstring> forward;
        ::dora::core::SortOrder sort{};
    };

    struct MainWindow : MainWindowT<MainWindow>
    {
        MainWindow();
        void InitializeComponent();

        // XAML event handlers
        void OnBackClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnForwardClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnNameHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnModifiedHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSizeHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnFileListDoubleTapped(IInspectable const&, Microsoft::UI::Xaml::Input::DoubleTappedRoutedEventArgs const&);
        void OnFileListKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnFileListSelectionChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnFileListContextRequested(Microsoft::UI::Xaml::UIElement const&, Microsoft::UI::Xaml::Input::ContextRequestedEventArgs const&);
        void OnRowCheckClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnRenameKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnRenameLostFocus(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnFileListCharacterReceived(Microsoft::UI::Xaml::UIElement const&, Microsoft::UI::Xaml::Input::CharacterReceivedRoutedEventArgs const&);
        void OnListDragEnter(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        void OnListDragOver(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        void OnListDrop(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        void OnPathBoxKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnPathBoxLostFocus(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnPinDragOver(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        void OnPinDragLeave(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        fire_and_forget OnPinDrop(IInspectable const&, Microsoft::UI::Xaml::DragEventArgs const&);
        void OnFilterTextChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::TextChangedEventArgs const&);
        void OnFilterKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnFilterGotFocus(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnFilterLostFocus(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSubfoldersToggled(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnViewOptionClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnCreatedHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnTypeHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnAttributesHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnContainerContentChanging(Microsoft::UI::Xaml::Controls::ListViewBase const&,
                                        Microsoft::UI::Xaml::Controls::ContainerContentChangingEventArgs const&);
        void OnViewModeClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSortMenuClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnTwoPanesClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSettingsClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnNewFolderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnNewTextFileClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnPathTextChanged(Microsoft::UI::Xaml::Controls::AutoSuggestBox const&, Microsoft::UI::Xaml::Controls::AutoSuggestBoxTextChangedEventArgs const&);
        void OnPathQuerySubmitted(Microsoft::UI::Xaml::Controls::AutoSuggestBox const&, Microsoft::UI::Xaml::Controls::AutoSuggestBoxQuerySubmittedEventArgs const&);
        void OnPathAreaTapped(IInspectable const&, Microsoft::UI::Xaml::Input::TappedRoutedEventArgs const&);
        void OnPathAreaPointerEntered(IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void OnPathAreaPointerExited(IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);

        void OnAddTabClick(Microsoft::UI::Xaml::Controls::TabView const&, IInspectable const&);
        void OnTabCloseRequested(Microsoft::UI::Xaml::Controls::TabView const&,
                                 Microsoft::UI::Xaml::Controls::TabViewTabCloseRequestedEventArgs const&);
        void OnTabSelectionChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::SelectionChangedEventArgs const&);
        void OnTabItemsChanged(Microsoft::UI::Xaml::Controls::TabView const&,
                               Windows::Foundation::Collections::IVectorChangedEventArgs const&);

        using AcceleratorArgs = Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs;
        using Accelerator = Microsoft::UI::Xaml::Input::KeyboardAccelerator;
        void OnBackAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnForwardAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnUpAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnRefreshAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnEditPathAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnNewTabAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnCloseTabAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnReopenTabAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnNextTabAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnPreviousTabAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnTabNumberAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnFindAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnRenameAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnCopyAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnCutAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnPasteAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnDeleteAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnCopyPathAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnPropertiesAccelerator(Accelerator const&, AcceleratorArgs const&);
        void OnNewFolderAccelerator(Accelerator const&, AcceleratorArgs const&);

    private:
        using clock = std::chrono::steady_clock;
        using TabPtr = std::shared_ptr<TabState>;

        void ConfigureWindow();
        void RestorePlacement();  // where (and on which screen) Dora was last closed
        void SavePlacement();
    public:
        void ShowRestored();      // after Activate: maximize if Dora was closed maximized
    private:
        void BuildPlaces();
        fire_and_forget LoadDrivesAsync();

        // Tabs
        TabPtr AddTab(std::wstring path, ::dora::core::SortOrder sort, bool select, std::int32_t insert_at = -1);
        void CloseTab(TabPtr const& tab);
        void CloseOtherTabs(TabPtr const& keep, bool only_to_the_right);
        void DuplicateTab(TabPtr const& tab);
        void ReopenClosedTab();
        void SelectTabAt(std::int32_t index);
        void ActivateTab(TabPtr const& tab);
        TabPtr TabFor(IInspectable const& item) const;
        TabPtr TabById(std::uint64_t id) const;
        void UpdateTabHeader(TabState const& tab);
        void SetBusy(TabState& tab, bool busy);
        void HookCloseButtonHover(Microsoft::UI::Xaml::Controls::TabViewItem const& item);
        Microsoft::UI::Xaml::Controls::MenuFlyout MakeTabMenu(std::uint64_t id);
        void RestoreSession(std::wstring const& extra_path);
        void SaveSession();

        // Folder in the active tab
        void Navigate(std::wstring path, bool record_history = true, std::wstring select_name = {});
        void StartLoad(TabPtr const& tab, bool silent = false);
        void WatchTab(TabPtr const& tab);
        void RefreshTab(TabPtr const& tab);
        fire_and_forget LoadAsync(TabPtr tab, std::uint64_t generation);
        fire_and_forget ResortAsync(TabPtr tab);
        void PublishSnapshot(TabPtr const& tab, ::dora::app::EntrySnapshot snapshot, bool complete, bool preserve_view = false);
        void ShowActiveTab();
        void SetSort(::dora::core::SortKey key);
        void UpdateSortArrows();
        void UpdateHeader();
        void UpdateCounts();
        void ShowMessage(std::wstring const& text);
        void SelectByName(std::wstring const& name);
        std::int32_t FirstVisibleIndex();
        void OpenSelected();

        // Selection helpers and file actions (menu + shortcuts)
        std::vector<::dora::core::FileEntry> SelectedEntries();
        std::vector<std::wstring> SelectedNames();
        void UpdateChecks();
        Microsoft::UI::Xaml::Controls::MenuFlyout BuildItemMenu(std::vector<::dora::core::FileEntry> const& picked);
        Microsoft::UI::Xaml::Controls::MenuFlyout BuildBackgroundMenu();
        void ShowClassicMenu(POINT screen, bool for_selection);
        void ShowDoraMenu(POINT screen, Windows::Foundation::Point list_point);
        void ShowDoraMenuAtSelection();
        void CopySelection(bool cut);
        void PasteHere();
        void DeleteSelection(bool permanent);
        void CopyPaths(bool quoted);
        void ShowProperties();
        fire_and_forget CreateNewItem(bool folder);

        // Drag (marquee) selection
        void OnListPointerPressed(IInspectable const& sender, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
        void OnListPointerMoved(IInspectable const& sender, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
        void OnListPointerReleased(IInspectable const& sender, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
        void UpdateMarquee();
        void EndMarquee();
        Microsoft::UI::Xaml::Controls::ScrollViewer ListScroller();
        bool IsSelected(std::int32_t index);
        std::int32_t RowAt(Windows::Foundation::Point list_point);
        void SetPressedRowLifted(bool lifted);
        void UpdateFocusVisual();

        // Dropping files into the list
        struct DropPlan
        {
            bool valid = false;
            bool move = false;
            std::wstring target;
        };
        DropPlan PlanDrop(Windows::Foundation::Point list_point, Windows::ApplicationModel::DataTransfer::DragDrop::DragDropModifiers modifiers);
        fire_and_forget FetchDragSources(Windows::ApplicationModel::DataTransfer::DataPackageView view);
        fire_and_forget DropAsync(Microsoft::UI::Xaml::DragEventArgs args, DropPlan plan);
        DropPlan PlanDropTo(std::wstring target, Windows::ApplicationModel::DataTransfer::DragDrop::DragDropModifiers modifiers);
        void AttachDropTarget(Microsoft::UI::Xaml::UIElement const& element, std::function<std::wstring()> target,
                              std::function<void()> on_long_hover = nullptr);
        void DragHoverBegin();
        void DragHoverEnd();

        // Dragging files out
        Windows::Foundation::IAsyncAction PrepareDragAsync(std::wstring folder, std::vector<::dora::core::FileEntry> entries,
                                                           std::int32_t first_index);
        fire_and_forget StartDragWhenReady(Microsoft::UI::Xaml::UIElement source, Microsoft::UI::Input::PointerPoint point);
        void OnDragStarting(Microsoft::UI::Xaml::DragStartingEventArgs const& args);
        void StartItemDrag();
        void ShowDropHighlight(std::int32_t row, bool whole_list, bool copy);
        void HideDropHighlight();
        void ApplyDragLook(Microsoft::UI::Xaml::DragEventArgs const& args, bool move);
        void GoBack();
        void GoForward();
        void GoUp();
        void FocusList();
        Microsoft::UI::Xaml::Controls::ListView List(); // the active pane's list
        void ArrangePanes();
        void RefreshOtherPane();
        void SwitchPane(std::int32_t pane);
        void EnableTwoPanes();
        void DisableTwoPanes();
        void SaveDual();
        void ReleasePaneOf(TabPtr const& tab);
        bool IsOtherList(IInspectable const& sender);
        void OtherPaneDragOver(Microsoft::UI::Xaml::DragEventArgs const& args);
        ::dora::app::EntrySnapshot FilteredEntries(TabState& tab);
        bool TypingInBox();
        bool InPlace() const;
        Microsoft::UI::Xaml::Controls::Button MakeSidebarButton(wchar_t const* glyph, std::wstring const& label);
        void BuildPinned();
        void SetPinned(std::wstring const& path, bool pinned);
        bool IsPinned(std::wstring const& path) const;
        void SavePins(); // the active tab shows This PC, Recycle Bin, Network or a server
        std::vector<::dora::app::places::Item> SelectedPlaceItems();
        Microsoft::UI::Xaml::Controls::MenuFlyout BuildPlaceItemMenu(std::vector<::dora::core::FileEntry> const& picked);
        Microsoft::UI::Xaml::Controls::MenuFlyout BuildPlaceBackgroundMenu();
        void RefreshTabsShowing(std::wstring path);
        void BeginRename(std::int32_t index);
        void EndRename(bool commit);
        ::dora::app::EntrySnapshot VisibleEntries(TabState& tab);
        void ApplyFilter();
        void StartSearch(std::wstring pattern);
        void EndSearch();
        void LoadSettings();
        void SaveSettings();
        void ApplyTheme();
        void ApplyColumns();
        void ApplyView();
        void SetViewMode(std::int32_t mode);
        // Where items are, in the list's content coordinates (x from the list's left edge, y from
        // the top of the scrolled content). Details: one column of fixed-height rows.
        struct ItemLayout
        {
            double width, height, origin_x, origin_y;
            std::int32_t columns;
            bool tiles;
        };
        ItemLayout Layout();
        void BuildColumnsMenu(Windows::Foundation::Collections::IVector<Microsoft::UI::Xaml::Controls::MenuFlyoutItemBase> const& items);
        void ApplyViewOptions(bool hidden, bool system, bool extensions);
        std::wstring StartLocation() const;
        fire_and_forget OpenSettings();
        fire_and_forget SuggestPathsAsync(std::wstring text, bool navigate_to_best);
        void ShowPathBox();
        void HidePathBox();
        void Log(wchar_t const* format, ...);

        Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        HWND m_hwnd = nullptr;
        bool m_startMaximized = false;
        bool m_showHidden = false;      // view options (saved in LocalSettings)
        bool m_showSystem = false;
        bool m_showExtensions = true;
        static constexpr std::int32_t column_type = 2;
        std::int32_t m_columns = column_type; // optional columns shown: 1 created, 2 type, 4 extension, 8 attributes
        std::uint32_t m_columnsVersion = 0;
        std::vector<std::pair<Microsoft::UI::Xaml::Controls::ToggleMenuFlyoutItem, std::int32_t>> m_columnToggles;
        std::int32_t m_viewMode = 0;      // 0 details, 1 small, 2 medium, 3 large icons
        Microsoft::UI::Xaml::DataTemplate m_detailsTemplate{ nullptr };
        Microsoft::UI::Xaml::Style m_detailsStyle{ nullptr };
        std::int32_t m_theme = 0;         // 0 = same as Windows, 1 = light, 2 = dark
        bool m_mica = true;               // translucent window background
        std::int32_t m_startMode = 0;     // 0 = last session's tabs, 1 = Home, 2 = This PC, 3 = m_startFolder
        std::wstring m_startFolder;
        std::vector<std::wstring> m_pins;  // pinned folders, in sidebar order (saved in LocalSettings)
        std::int32_t m_renameIndex = -1;  // inline rename in progress
        bool m_quietCursor = false;       // list focused by a click: hide the keyboard outline until a key moves it
        std::wstring m_renameFolder;
        std::wstring m_renameOld;
        std::wstring m_typeAhead;         // letters typed in the list (type-ahead selection)
        std::chrono::steady_clock::time_point m_typeAheadAt{};

        // Address box suggestions
        struct FolderCache
        {
            std::mutex mutex;
            std::map<std::wstring, std::vector<std::wstring>> folders;
        };
        std::shared_ptr<FolderCache> m_folderCache = std::make_shared<FolderCache>();
        std::stop_source m_suggestStop;
        std::uint64_t m_suggestGeneration = 0;

        // Drag selection state. Positions are in list-content coordinates (scroll offset included),
        // so the rectangle stays anchored while the list auto-scrolls.
        bool m_marqueeArmed = false;
        bool m_marqueeActive = false;
        bool m_marqueeAdditive = false;      // Ctrl held: add to the existing selection
        Windows::Foundation::Point m_marqueeStart{};
        Windows::Foundation::Point m_marqueeLast{};   // pointer, relative to the list (viewport)
        std::vector<std::pair<std::int32_t, std::int32_t>> m_marqueeBase; // selection before the drag (Ctrl)
        std::pair<std::int32_t, std::int32_t> m_marqueeRange{ -1, -1 };
        Microsoft::UI::Dispatching::DispatcherQueueTimer m_autoScroll{ nullptr };
        Microsoft::UI::Xaml::Controls::ScrollViewer m_scroller{ nullptr };

        // Press-and-hold on a row turns the next move into a file drag; a quick move selects.
        std::int32_t m_pressIndex = -1;
        bool m_dragArmed = false;
        Microsoft::UI::Dispatching::DispatcherQueueTimer m_holdTimer{ nullptr };

        // Paths being dragged over the list (fetched asynchronously on DragEnter).
        std::vector<std::wstring> m_dragSources;
        Windows::Foundation::IAsyncAction m_dragPrep{ nullptr };            // files + image for the next drag
        std::vector<Windows::Storage::IStorageItem> m_dragItems;
        Windows::Graphics::Imaging::SoftwareBitmap m_dragImage{ nullptr };      // "move" look
        Windows::Graphics::Imaging::SoftwareBitmap m_dragImageCopy{ nullptr };  // with a + badge
        Microsoft::UI::Input::PointerPoint m_pressPoint{ nullptr };             // starts the drag at hold time
        bool m_ownDrag = false;                                                 // a drag started in this window is running
        POINT m_dragOrigin{};                                                   // where it started (screen)
        bool m_dragReady = false;
        int m_dragOverCount = 0;                                             // drag currently over our targets
        int m_dragKeys = 0;                                                  // Ctrl/Shift state seen last
        Microsoft::UI::Dispatching::DispatcherQueueTimer m_dragKeyTimer{ nullptr };
        Microsoft::UI::Xaml::UIElement::DragStarting_revoker m_dragStarting;
        std::uint64_t m_dragGeneration = 0;
        com_ptr<::dora::app::FileListSource> m_source;        // the active pane's items
        std::array<com_ptr<::dora::app::FileListSource>, 2> m_sources;
        std::array<TabPtr, 2> m_paneTabs;                      // what each pane shows (second: two panes only)
        std::int32_t m_pane = 0;                               // active pane (= its column)
        bool m_dual = false;                                   // two panes
        TabPtr m_nextActive;                                   // CloseTab: the tab to show next
        Windows::Foundation::IAsyncOperation<Windows::ApplicationModel::DataTransfer::DataPackageOperation> m_dragOperation{ nullptr };
        bool m_dragCancelled = false;                          // Esc during our own drag

        std::vector<TabPtr> m_tabs;
        TabPtr m_active;
        std::deque<ClosedTab> m_closed;
        std::uint64_t m_nextTabId = 1;

        std::wstring m_sessionFile;
        bool m_useSession = true;
        bool m_restoring = false;
        bool m_exitAfterLoad = false;
        ::dora::core::SortOrder m_startSort{};
        FILE* m_log = nullptr;
    };
}

namespace winrt::Dora::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
