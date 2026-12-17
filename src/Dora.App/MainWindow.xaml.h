#pragma once

#include "MainWindow.g.h"
#include "FileItem.h"
#include "FileListSource.h"
#include "Places.h"
#include "PreviewHost.h"

#include "dora/core/folder_size.h"
#include "dora/core/session.h"
#include "dora/core/keymap.h"
#include "dora/core/sort.h"
#include "dora/core/split_layout.h"
#include "dora/core/watcher.h"

#include <array>
#include <cstdio>
#include <functional>
#include <chrono>
#include <map>
#include <unordered_set>
#include <optional>
#include <deque>

namespace winrt::Dora::implementation
{
    // Everything that belongs to one tab. The window shows one tab at a time through a single
    // list control; switching tabs swaps the snapshot in, so it is instant and keeps scroll position.
    struct TabState
    {
        std::uint64_t id = 0;
        std::uint32_t pane = 0;               // the split it belongs to (Pane::id)
        std::wstring path;
        std::vector<std::wstring> back;
        std::vector<std::wstring> forward;
        ::dora::core::SortOrder sort{};
        std::int32_t view_mode = 0;           // its folder's view (design system: ViewControl): 0 details, 1 columns, 2 icons
        std::int32_t icon_zoom = 100;         // icons: percent of a 96 px picture

        ::dora::app::EntrySnapshot entries;   // last snapshot (partial while loading)
        bool loaded = false;                  // a complete listing has arrived
        std::uint32_t error = 0;
        std::stop_source stop;
        std::uint64_t generation = 0;         // bumps on every load; stale results are dropped
        std::chrono::steady_clock::time_point load_start{};
        bool first_shown = false;

        std::int32_t first_visible = 0;       // scroll position to restore when the tab is shown again
        std::wstring select_after_load;       // child to select when coming back up (e.g. after Backspace)
        std::wstring timing;                  // footer text: the drive's free space

        Microsoft::UI::Xaml::Controls::TabViewItem item{ nullptr };
        Microsoft::UI::Xaml::Controls::TextBlock header_text{ nullptr };
        Microsoft::UI::Xaml::Controls::ProgressRing header_ring{ nullptr };
        Microsoft::UI::Xaml::Controls::Image header_icon{ nullptr };     // the location's own icon
        Microsoft::UI::Xaml::Controls::FontIcon header_glyph{ nullptr }; // or Dora's folder glyph
        Microsoft::UI::Dispatching::DispatcherQueueTimer busy_timer{ nullptr }; // shows the spinner if loading is slow
        Microsoft::UI::Dispatching::DispatcherQueueTimer timeout_timer{ nullptr }; // network locations: give up after a while
        bool busy = false;
        bool stale = false;  // list still shows the previous folder while the new one loads (dimmed)
        bool silent = false; // current load is a live-update refresh: no dimming/spinner, keep selection

        // Filter (as you type, this folder) and search (this folder and below, Enter with Subfolders on)
        std::wstring filter;
        std::wstring search;
        bool contents = false;                      // the search looks inside files (Windows Search), not at names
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

        // Folder sizes being measured for this listing (stopped on navigation and on close).
        std::stop_source sizes_stop;
        ~TabState() { sizes_stop.request_stop(); }
    };

    struct ClosedTab
    {
        std::uint32_t index = 0; // position in the tab strip, to reopen it in the same place
        std::wstring path;
        std::vector<std::wstring> back;
        std::vector<std::wstring> forward;
        ::dora::core::SortOrder sort{};
    };


    // The named parts of one split, made from PaneTemplate (MainWindow.xaml). One list of
    // (type, name): it declares the members, finds them in a new split and gives MainWindow an
    // accessor of the same name that returns the active split's part, so code written for one
    // list (FileList(), PathBox()...) acts on whichever split is active.
#define DORA_PANE_PARTS(X)                                                   \
    X(Microsoft::UI::Xaml::Controls::TabView, Tabs)                          \
    X(Microsoft::UI::Xaml::Controls::Grid, DragRegion)                       \
    X(Microsoft::UI::Xaml::Controls::Grid, Card)                             \
    X(Microsoft::UI::Xaml::Controls::Grid, HeaderRow)                        \
    X(Microsoft::UI::Xaml::Controls::Button, BackButton)                     \
    X(Microsoft::UI::Xaml::Controls::Button, ForwardButton)                  \
    X(Microsoft::UI::Xaml::Controls::Grid, PathArea)                         \
    X(Microsoft::UI::Xaml::Controls::StackPanel, Breadcrumb)                 \
    X(Microsoft::UI::Xaml::Controls::AutoSuggestBox, PathBox)                \
    X(Microsoft::UI::Xaml::Controls::Grid, SearchArea)                       \
    X(Microsoft::UI::Xaml::Controls::TextBox, FilterBox)                     \
    X(Microsoft::UI::Xaml::Controls::Primitives::ToggleButton, SubfoldersToggle) \
    X(Microsoft::UI::Xaml::Controls::Primitives::ToggleButton, ContentsToggle) \
    X(Microsoft::UI::Xaml::Controls::Button, NewButton)                      \
    X(Microsoft::UI::Xaml::Controls::Button, MoreButton)                     \
    X(Microsoft::UI::Xaml::Controls::Grid, ColumnHeader)                     \
    X(Microsoft::UI::Xaml::Controls::Button, NameHeader)                     \
    X(Microsoft::UI::Xaml::Controls::FontIcon, NameArrow)                    \
    X(Microsoft::UI::Xaml::Controls::Button, ModifiedHeader)                 \
    X(Microsoft::UI::Xaml::Controls::TextBlock, ModifiedHeaderText)          \
    X(Microsoft::UI::Xaml::Controls::FontIcon, ModifiedArrow)                \
    X(Microsoft::UI::Xaml::Controls::Button, CreatedHeader)                  \
    X(Microsoft::UI::Xaml::Controls::FontIcon, CreatedArrow)                 \
    X(Microsoft::UI::Xaml::Controls::Button, TypeHeader)                     \
    X(Microsoft::UI::Xaml::Controls::FontIcon, TypeArrow)                    \
    X(Microsoft::UI::Xaml::Controls::Button, ExtensionHeader)                \
    X(Microsoft::UI::Xaml::Controls::Button, AttributesHeader)               \
    X(Microsoft::UI::Xaml::Controls::FontIcon, AttributesArrow)              \
    X(Microsoft::UI::Xaml::Controls::Button, SizeHeader)                     \
    X(Microsoft::UI::Xaml::Controls::FontIcon, SizeArrow)                    \
    X(Microsoft::UI::Xaml::Controls::ListView, FileList)                     \
    X(Microsoft::UI::Xaml::Controls::Canvas, MarqueeLayer)                   \
    X(Microsoft::UI::Xaml::Shapes::Rectangle, DropHighlight)                 \
    X(Microsoft::UI::Xaml::Controls::TextBox, RenameBox)                     \
    X(Microsoft::UI::Xaml::Shapes::Rectangle, Marquee)                       \
    X(Microsoft::UI::Xaml::Controls::ContentControl, FocusSink)              \
    X(Microsoft::UI::Xaml::Controls::StackPanel, LoadingPanel)               \
    X(Microsoft::UI::Xaml::Controls::TextBlock, LoadingText)                 \
    X(Microsoft::UI::Xaml::Controls::TextBlock, ListMessage)                 \
    X(Microsoft::UI::Xaml::Controls::TextBlock, CountText)                   \
    X(Microsoft::UI::Xaml::Controls::TextBlock, SelectionText)               \
    X(Microsoft::UI::Xaml::Controls::TextBlock, TimingText)                      X(Microsoft::UI::Xaml::Controls::Button, ViewButton)                         X(Microsoft::UI::Xaml::Shapes::Path, ViewChipIcons)                          X(Microsoft::UI::Xaml::Shapes::Path, ViewChipColumns)                        X(Microsoft::UI::Xaml::Shapes::Path, ViewChipDetails)                        X(Microsoft::UI::Xaml::Controls::TextBlock, ViewChipText)                    X(Microsoft::UI::Xaml::Controls::Button, DetailsToggle)                      X(Microsoft::UI::Xaml::Shapes::Path, DetailsToggleIcon)                      X(Microsoft::UI::Xaml::Controls::Grid, DetailsPanel)                         X(Microsoft::UI::Xaml::Controls::Border, DetailsPreview)                     X(Microsoft::UI::Xaml::Controls::ScrollViewer, DetailsInfo)                  X(Microsoft::UI::Xaml::Controls::Border, DetailsGrip)                        X(Microsoft::UI::Xaml::Controls::Border, DetailsGripLine)                 X(Microsoft::UI::Xaml::Controls::FontIcon, DetailsGlyph)                     X(Microsoft::UI::Xaml::Controls::Image, DetailsImage)                        X(Microsoft::UI::Xaml::Controls::ScrollViewer, DetailsTextScroll)            X(Microsoft::UI::Xaml::Controls::TextBlock, DetailsText)                     X(Microsoft::UI::Xaml::Controls::Border, DetailsCount)                       X(Microsoft::UI::Xaml::Controls::TextBlock, DetailsCountText)                X(Microsoft::UI::Xaml::Controls::TextBlock, DetailsName)                     X(Microsoft::UI::Xaml::Controls::TextBlock, DetailsType)                     X(Microsoft::UI::Xaml::Controls::Grid, DetailsFacts)                     \
    X(Microsoft::UI::Xaml::Controls::Border, SplitZone)                      \
    X(Microsoft::UI::Xaml::Controls::TextBlock, SplitZoneText)

    struct Pane
    {
        std::uint32_t id = 0;
        Microsoft::UI::Xaml::Controls::Grid root{ nullptr };
        Microsoft::UI::Xaml::Controls::Panel holder{ nullptr }; // the layout grid it sits in
#define DORA_PANE_MEMBER(type, name) type name{ nullptr };
        DORA_PANE_PARTS(DORA_PANE_MEMBER)
#undef DORA_PANE_MEMBER
        com_ptr<::dora::app::FileListSource> source;   // the rows this split shows
        std::shared_ptr<TabState> tab;                  // the tab this split shows
        Microsoft::UI::Xaml::Controls::ScrollViewer scroller{ nullptr };
        // Active vs. other splits: recoloured by UpdatePaneLooks.
        Microsoft::UI::Xaml::Media::SolidColorBrush tabBack, tabFore, selection, selectionHover, check, heading;
        std::uint64_t detailsGeneration = 0; // the details panel's latest content (late previews are dropped)
        bool detailsPending = false;         // an update is queued
        bool detailsShown = false;           // the panel is on and the split is wide enough
        std::unique_ptr<::dora::app::PreviewHost> preview; // live preview (Windows preview handlers), made on first use
        std::wstring previewPath;            // the file it shows or loads
        std::uint64_t previewGeneration = 0;
        bool previewTall = false;            // the preview block fills the panel's height
        std::int32_t appliedMode = -1; // the view its list is templated for (ApplyPaneTemplate)
        std::int32_t appliedZoom = 0;
        bool narrow = false; // too narrow for the optional columns and the wide search box
        bool veryNarrow = false;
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
        void OnPinnedHeaderTapped(IInspectable const&, Microsoft::UI::Xaml::Input::TappedRoutedEventArgs const&);
        void OnDrivesHeaderTapped(IInspectable const&, Microsoft::UI::Xaml::Input::TappedRoutedEventArgs const&);
        void OnSectionPointerEntered(IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void OnSectionPointerExited(IInspectable const&, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const&);
        void OnFilterTextChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::TextChangedEventArgs const&);
        void OnFilterKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnFilterGotFocus(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnFilterLostFocus(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSubfoldersToggled(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnContentsToggled(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnPaletteOpened(IInspectable const&, IInspectable const&);
        void OnPaletteClosed(IInspectable const&, IInspectable const&);
        void OnPaletteTextChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::TextChangedEventArgs const&);
        void OnPaletteKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnViewOptionClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnCreatedHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnTypeHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnAttributesHeaderClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnContainerContentChanging(Microsoft::UI::Xaml::Controls::ListViewBase const&,
                                        Microsoft::UI::Xaml::Controls::ContainerContentChangingEventArgs const&);
        void OnViewModeClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnViewResetClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnTransfersRowClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnTransfersClearClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnTransfersFlyoutOpened(IInspectable const&, IInspectable const&);
        void OnTransfersFlyoutClosed(IInspectable const&, IInspectable const&);
        void OnViewForAllClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnZoomInClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnDetailsPanelClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnZoomOutClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnViewFlyoutOpened(IInspectable const&, IInspectable const&);
        void OnViewFlyoutClosed(IInspectable const&, IInspectable const&);
        void OnViewSliderChanged(IInspectable const&, Microsoft::UI::Xaml::Controls::Primitives::RangeBaseValueChangedEventArgs const&);
        void OnSortMenuClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSplitRightClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnSplitDownClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnNextSplitClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnCloseSplitClick(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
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
        // Keyboard commands (BuildCommands); keys from m_keymap (Settings > Shortcuts).
        struct Command
        {
            std::wstring id;
            std::wstring label;
            std::wstring group;
            bool in_list = false; // only while a file list has the keyboard
            std::function<void()> run;
        };
        void BuildCommands();
        Command const* FindCommand(std::wstring_view id) const;
        void OnWindowKeyDown(IInspectable const& sender, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const& args);
        void ForwardOrMenu();
        std::wstring ChordText(::dora::core::KeyChord chord) const;
        std::wstring KeysText(wchar_t const* id) const;
        void ApplyKeyTexts();
        void ApplyKeyTexts(Pane& pane);
        std::vector<Command> m_commands;
        ::dora::core::Keymap m_keymap;
        bool m_dialogOpen = false; // Settings is open: window keys stay off
        void BuildPlaces();
        fire_and_forget LoadDrivesAsync();

        // Tabs
        TabPtr AddTab(std::wstring path, ::dora::core::SortOrder sort, bool select, std::int32_t insert_at = -1, std::int32_t pane = -1);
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
        void UpdateTabIcon(TabState const& tab);
        std::unique_ptr<::dora::app::IconCache> m_tabIcons; // tab icons (places, known folders, drives)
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
        void SetCutItems(std::shared_ptr<const std::unordered_set<std::wstring>> paths, std::function<bool()> still_there);
        std::shared_ptr<const std::unordered_set<std::wstring>> m_cutPaths; // cut, not yet pasted (lower-case full paths)
        std::function<bool()> m_cutStillThere;
        Microsoft::UI::Dispatching::DispatcherQueueTimer m_cutTimer{ nullptr };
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
        void UnliftRow();
        std::int32_t m_liftedIndex = -1; // the row shown see-through while it is picked up for a drag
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
        Microsoft::UI::Xaml::Controls::ListView List(); // the active split's list

        // Splits (panes). The active one is what the header, sidebar, keys and menus act on.
        Pane& P() { return *m_panes.at(m_pane); }
#define DORA_PANE_ACCESSOR(type, name) type name() { return P().name; }
        DORA_PANE_PARTS(DORA_PANE_ACCESSOR)
#undef DORA_PANE_ACCESSOR
        Pane& CreatePane(std::uint32_t id);
        Pane* PaneById(std::uint32_t id);
        Pane* PaneOfElement(IInspectable const& element);  // the split an element is in
        Pane* PaneShowing(TabState const& tab);             // the split showing this tab, if any
        void RebuildLayout();
        Microsoft::UI::Xaml::UIElement BuildLayoutNode(::dora::core::SplitNode& node);
        void SwitchPane(std::uint32_t id, bool focus = true);
        void EnsureActivePane(IInspectable const& sender);
        void SplitActive(::dora::core::SplitSide side, TabPtr moving = nullptr);
        void ClosePane(std::uint32_t id, bool keep_tabs);
        void MoveTabToPane(TabPtr const& tab, std::uint32_t pane, std::int32_t index = -1);
        void ShowTabInPane(Pane& pane, TabPtr const& tab);
        void NextSplit();
        void UpdatePaneLooks();
        void UpdatePaneWidth(Pane& pane);
        void UpdateSearchWidth(Pane& pane);
        void UpdateCaptionRegions();
        void RefreshPane(Pane& pane);
        // Runs f with `pane` standing in for the active split (no focus or title changes), so the
        // single-list code (UpdateCounts, PublishSnapshot...) updates a split that is not active.
        template <typename F>
        void WithPane(Pane& pane, F&& f)
        {
            if (pane.id == m_pane)
            {
                f();
                return;
            }
            const auto saved_pane = m_pane;
            auto saved_active = m_active;
            auto saved_source = m_source;
            m_pane = pane.id;
            m_active = pane.tab;
            m_source = pane.source;
            ++m_scoped;
            f();
            --m_scoped;
            m_pane = saved_pane;
            m_active = std::move(saved_active);
            m_source = std::move(saved_source);
        }
        // Dragging a tab: onto another split's tab strip (move it there) or a split's card (a new split).
        void OnPaneDragOver(Pane& pane, Microsoft::UI::Xaml::DragEventArgs const& args);
        void OnPaneDrop(Pane& pane, Microsoft::UI::Xaml::DragEventArgs const& args);
        std::optional<::dora::core::SplitSide> SplitSideAt(Pane& pane, Windows::Foundation::Point point);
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
        void FitRenameBox();             // tiles: as wide as the text, centred on the tile
        double m_renameCenterX = -1;     // tiles: the name's centre in the overlay (-1: rows)
        double m_renameMaxWidth = 0;
        ::dora::app::EntrySnapshot VisibleEntries(TabState& tab);
        void ApplyFilter();
        void StartSearch(std::wstring pattern, bool contents = false);
        void EndSearch();
        void OnSearchChip(bool contents); // Subfolders or Contents was clicked

        // Command palette (design system: CommandPalette).
        struct PaletteEntry
        {
            std::wstring id;
            std::wstring label;
            std::wstring group;
            std::wstring keys;
            std::function<void()> run;
        };
        void TogglePalette();
        void FillPalette();
        void HighlightPaletteRow(int index, bool scroll);
        void RunPaletteRow(int index);
        std::vector<PaletteEntry> m_paletteEntries;
        std::vector<std::size_t> m_paletteShown;   // rows on screen: indexes into m_paletteEntries
        int m_paletteIndex = -1;                   // the highlighted row
        std::vector<std::wstring> m_paletteRecent; // ids, most recent first (saved)
        std::function<void()> m_palettePending;    // runs once the palette has closed
        Microsoft::UI::Xaml::Controls::Control m_paletteReturn{ nullptr }; // had the keys before
        void LoadSettings();
        void SaveSettings();
        void ApplyTheme();
        void ApplyColumns();
        void ApplyView();                                // re-templates every split for its tab's view
        void ApplyPaneTemplate(Pane& pane, bool force);  // the split's list, for the view of the tab it shows
        // The view of the active tab's folder (inside WithPane: that split's).
        std::int32_t ViewMode() const;
        std::int32_t IconZoom() const;
        // Per-folder views: what a folder was last shown as, else the view of all folders.
        void ApplyFolderView(TabState& tab);
        void RememberFolderView(); // the active tab's view, for its folder
        void ResetFolderView();    // the active folder forgets its own view
        void UseViewForAll();      // the active folder's view becomes every folder's
        void SetViewMode(std::int32_t mode, bool focus_list = true);
        // The view as one scale (design system: ViewControl): 0 Details, 1 Columns, then the icon
        // zoom levels. Ctrl+wheel, the view panel's slider and Ctrl+= / Ctrl+- move along it.
        std::int32_t ViewLevel() const;
        void SetViewLevel(std::int32_t level);
        void ZoomBy(std::int32_t steps);
        void WheelZoom(std::int32_t delta); // mouse wheel delta (120 per notch) -> stops
        void UpdateViewControls();
        // The details panel (design system: DetailsPanel): on/off for every split, filled per split.
        void ToggleDetailsPanel();
        void ApplyDetailsPanel();
        void ScheduleDetails(Pane& pane);
        void UpdateDetails(); // the active (or WithPane) split's panel
        fire_and_forget LoadDetailsPreviewAsync(std::uint32_t pane_id, std::uint64_t generation, std::wstring path, bool folder, bool text);
        bool m_detailsPanel = false;
        bool m_folderSizes = true;        // measure folder sizes for the Size column (Settings)
        ::dora::app::EntrySnapshot WithKnownSizes(TabState const& tab, ::dora::app::EntrySnapshot snapshot) const;
        void StartFolderSizes(TabPtr const& tab);
        void ApplyFolderSizes(TabPtr const& tab, std::uint64_t generation, std::vector<std::pair<std::wstring, ::dora::core::FolderSize>> const& results, bool done);
        double m_detailsWidth = 300;      // the panel's width (dragged at its left edge; saved)
        void HookDetailsGrip(Pane& pane);
        double DetailsWidthFor(double card_width) const; // the panel's width in a split this wide
        void StartLivePreview(Pane& pane, std::wstring const& path);
        void StopLivePreview(Pane& pane);
        void SetPreviewTall(Pane& pane, bool tall);
        RECT PreviewBounds(Pane& pane);
        void SyncPreviews();
        Microsoft::UI::Dispatching::DispatcherQueueTimer m_previewTimer{ nullptr };
        void OnListWheel(IInspectable const& sender, Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
        // Where items are, in the list's content coordinates (scroll offsets included). Details:
        // one column of fixed-height rows. Icons: a grid filled row by row. Columns: a grid
        // filled column by column (`rows` items per column), scrolling sideways.
        struct ItemLayout
        {
            double width, height, origin_x, origin_y;
            std::int32_t columns;
            bool tiles;                 // a grid (Icons or Columns), not Details rows
            bool column_major = false;  // Columns
            std::int32_t rows = 1;      // Columns: items per column
            std::int32_t RowOf(std::int32_t index) const { return column_major ? index % rows : index / columns; }
            std::int32_t ColumnOf(std::int32_t index) const { return column_major ? index / rows : index % columns; }
            std::int32_t IndexAt(std::int32_t row, std::int32_t column) const { return column_major ? column * rows + row : row * columns + column; }
        };
        ItemLayout Layout();
        Windows::Foundation::Point ScrollOffset(); // the list's horizontal and vertical scroll offsets
        void BuildColumnsMenu(Windows::Foundation::Collections::IVector<Microsoft::UI::Xaml::Controls::MenuFlyoutItemBase> const& items);
        void ApplyViewOptions(bool hidden, bool system, bool extensions);
        std::wstring StartLocation() const;
        fire_and_forget OpenSettings();
        fire_and_forget OpenBatchRename(); // several items selected (design system: BatchRename)

        // Dora's copy queue (design system: Transfers). Paste and drops of file-system items go
        // through it; anything else (phones, other shell locations) through Windows' own copy.
        void StartTransfer(std::vector<std::wstring> paths, std::wstring target, bool move);
        void PasteFiles();
        fire_and_forget ConfirmCloseWithTransfers();
        void UpdateTransfers(); // the sidebar row and, while open, the panel (timer)
        struct TransferRowUi
        {
            Microsoft::UI::Xaml::Controls::StackPanel root{ nullptr };
            Microsoft::UI::Xaml::Controls::Border separator{ nullptr };
            Microsoft::UI::Xaml::Controls::TextBlock title{ nullptr };
            Microsoft::UI::Xaml::Controls::Button pause{ nullptr };
            Microsoft::UI::Xaml::Controls::FontIcon pauseIcon{ nullptr };
            Microsoft::UI::Xaml::Controls::Button cancel{ nullptr };
            Microsoft::UI::Xaml::Controls::FontIcon tick{ nullptr };
            Microsoft::UI::Xaml::Controls::ProgressBar bar{ nullptr };
            Microsoft::UI::Xaml::Controls::TextBlock meta{ nullptr };
            Microsoft::UI::Xaml::Controls::StackPanel ask{ nullptr };
            Microsoft::UI::Xaml::Controls::TextBlock askText{ nullptr };
            Microsoft::UI::Xaml::Controls::Grid fail{ nullptr };
            Microsoft::UI::Xaml::Controls::TextBlock failText{ nullptr };
            Microsoft::UI::Xaml::Controls::StackPanel failList{ nullptr };
            std::wstring titleKey, askKey, failKey; // what the texts were made from
            std::uint64_t lastBytes = 0;
            std::chrono::steady_clock::time_point lastAt{};
            double rate = 0; // bytes per second, smoothed
        };
        TransferRowUi MakeTransferRow(std::uint64_t id, bool move);
        std::map<std::uint64_t, TransferRowUi> m_transferRows;
        std::unordered_set<std::uint64_t> m_transferFailuresSeen; // their failures were shown in the panel
        Microsoft::UI::Dispatching::DispatcherQueueTimer m_transfersTimer{ nullptr };
        std::chrono::steady_clock::time_point m_transfersIdleSince{};
        bool m_transfersShown = false;
        bool m_verifyCopies = false;   // Settings > Copying
        bool m_closeConfirmed = false; // closing although transfers run
        fire_and_forget ShowProblems(std::wstring title, std::wstring text); // a plain message with OK
        std::int64_t SelectedCount();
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
        // The view of folders that have none of their own (saved as "viewMode", "iconZoom",
        // "defaultSort..."); a folder's own view lives in its tab (TabState::view_mode...).
        std::int32_t m_viewMode = 0;      // 0 details, 1 columns, 2 icons
        std::int32_t m_iconZoom = 100;    // icons: percent of a 96 px picture (one of zoom_levels)
        ::dora::core::SortOrder m_defaultSort{};
        bool m_updatingView = false;      // setting the slider from code: not a change by the person
        Microsoft::UI::Xaml::Controls::Button m_viewChipOpen{ nullptr }; // the chip whose panel is open
        Microsoft::UI::Xaml::DataTemplate m_detailsTemplate{ nullptr };
        Microsoft::UI::Xaml::Style m_detailsStyle{ nullptr };
        std::int32_t m_theme = 0;         // 0 = same as Windows, 1 = light, 2 = dark
        bool m_mica = true;               // translucent window background
        std::int32_t m_startMode = 0;     // 0 = last session's tabs, 1 = Home, 2 = This PC, 3 = m_startFolder
        std::wstring m_startFolder;
        bool m_pinnedFolded = false;      // sidebar sections folded (saved)
        bool m_drivesFolded = false;
        void ApplySidebarFolds();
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
        com_ptr<::dora::app::FileListSource> m_source;        // the active split's items
        std::map<std::uint32_t, std::unique_ptr<Pane>> m_panes;
        ::dora::core::SplitLayout m_layout;
        std::uint32_t m_pane = 0;                              // the active split
        int m_scoped = 0;                                      // inside WithPane
        bool m_hiDpiIcons = false;
        double m_captionInset = 0;                             // caption buttons' width (DIPs)
        TabPtr m_draggedTab;                                   // a tab being dragged (to another split)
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
