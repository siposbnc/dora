#pragma once

#include "MainWindow.g.h"
#include "FileItem.h"
#include "FileListSource.h"

#include "dora/core/session.h"
#include "dora/core/sort.h"
#include "dora/core/watcher.h"

#include <cstdio>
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
        bool busy = false;
        bool stale = false;  // list still shows the previous folder while the new one loads (dimmed)
        bool silent = false; // current load is a live-update refresh: no dimming/spinner, keep selection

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
        void OnPathBoxKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnPathBoxLostFocus(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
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

    private:
        using clock = std::chrono::steady_clock;
        using TabPtr = std::shared_ptr<TabState>;

        void ConfigureWindow();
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
        void GoBack();
        void GoForward();
        void GoUp();
        void ShowPathBox();
        void HidePathBox();
        void Log(wchar_t const* format, ...);

        Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        HWND m_hwnd = nullptr;
        com_ptr<::dora::app::FileListSource> m_source;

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
