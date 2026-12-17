#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "ShellMenu.h"
#include "ShellOps.h"
#include "dora/core/enumerate.h"
#include "dora/core/format.h"
#include "dora/core/path_search.h"
#include "dora/core/search.h"
#include "Places.h"
#include "Diagnostics.h"
#include "ThumbnailHost.h"
#include "FolderSizes.h"
#include "ContentSearch.h"
#include "dora/core/command_match.h"
#include "dora/core/folder_views.h"
#include "dora/core/batch_rename.h"
#include "dora/core/transfer.h"
#include <limits>

#include <winternl.h>
#include <cfapi.h>

#include <algorithm>
#include <functional>
#include <share.h>
#include <cstdarg>
#include <cwchar>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Input;
using Windows::Foundation::Collections::IVector;
namespace core = ::dora::core;
namespace app = ::dora::app;

namespace winrt::Dora::implementation
{
    namespace
    {
        // A palette brush from App.xaml (recoloured in place by ApplyTheme).
        Microsoft::UI::Xaml::Media::Brush dora_brush(wchar_t const* key)
        {
            return Microsoft::UI::Xaml::Application::Current().Resources().Lookup(winrt::box_value(key)).as<Microsoft::UI::Xaml::Media::Brush>();
        }

        // Views (m_viewMode) and the icon zoom levels (see "views" below).
        constexpr std::int32_t view_details = 0, view_columns = 1, view_icons = 2;
        constexpr double min_details_width = 240, max_details_width = 900; // the details panel (dragged)
        constexpr double min_list_width = 520;                              // what the list keeps next to it
        constexpr std::int32_t zoom_levels[]{ 50, 75, 100, 125, 150, 200, 250, 300 }; // icons, % of a 96 px picture
        constexpr std::int32_t level_count = 2 + static_cast<std::int32_t>(std::size(zoom_levels));

        std::int32_t nearest_zoom_index(std::int32_t zoom)
        {
            std::int32_t best = 0;
            for (std::int32_t i = 0; i < static_cast<std::int32_t>(std::size(zoom_levels)); ++i)
            {
                if (std::abs(zoom_levels[i] - zoom) < std::abs(zoom_levels[best] - zoom)) best = i;
            }
            return best;
        }
    }

    namespace
    {
        constexpr std::size_t max_closed_tabs = 25;

        double ms(std::chrono::steady_clock::duration d)
        {
            return std::chrono::duration<double, std::milli>(d).count();
        }

        std::wstring group_digits(std::size_t n)
        {
            std::wstring s = std::to_wstring(n);
            for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<std::size_t>(i), L",");
            return s;
        }

        std::wstring known_folder(KNOWNFOLDERID const& id)
        {
            PWSTR raw = nullptr;
            std::wstring result;
            if (SUCCEEDED(::SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw))) result = raw;
            ::CoTaskMemFree(raw);
            return result;
        }

        bool is_root(std::wstring const& path)
        {
            if (path.size() <= 3 && path.size() >= 2 && path[1] == L':') return true; // "C:" or "C:\"
            if (path.starts_with(L"\\\\"))
            {
                // \\server\share is the root of a UNC path
                const auto server_end = path.find(L'\\', 2);
                if (server_end == std::wstring::npos) return true;
                const auto share_end = path.find(L'\\', server_end + 1);
                return share_end == std::wstring::npos || share_end == path.size() - 1;
            }
            return false;
        }

        std::wstring trim_trailing_slash(std::wstring path)
        {
            while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
            if (path.size() == 2 && path[1] == L':') path += L'\\';
            return path;
        }

        std::wstring parent_of(std::wstring const& path)
        {
            if (is_root(path)) return path;
            const auto trimmed = trim_trailing_slash(path);
            const auto slash = trimmed.find_last_of(L'\\');
            if (slash == std::wstring::npos) return path;
            return trim_trailing_slash(trimmed.substr(0, slash));
        }

        // Last path component as shown to people: "harbor", "D:", "media" for \\nas\media.
        std::wstring leaf_name(std::wstring const& path)
        {
            if (path.size() <= 3 && path.size() >= 2 && path[1] == L':') return path.substr(0, 2);
            const auto trimmed = trim_trailing_slash(path);
            const auto slash = trimmed.find_last_of(L'\\');
            return slash == std::wstring::npos ? trimmed : trimmed.substr(slash + 1);
        }

        std::wstring join(std::wstring const& dir, std::wstring const& name)
        {
            if (!dir.empty() && dir.back() == L'\\') return dir + name;
            return dir + L"\\" + name;
        }

        bool same_path(std::wstring const& a, std::wstring const& b)
        {
            return ::CompareStringOrdinal(a.c_str(), static_cast<int>(a.size()), b.c_str(), static_cast<int>(b.size()),
                                          TRUE) == CSTR_EQUAL;
        }

        // UNC paths, mapped network drives, the Network place and servers.
        bool is_network_path(std::wstring const& path)
        {
            if (path.starts_with(L"\\\\")) return true;
            const auto kind = app::places::kind_of(path);
            if (kind == app::places::Kind::Network || kind == app::places::Kind::Server) return true;
            if (path.size() >= 2 && path[1] == L':')
            {
                const std::wstring root = path.substr(0, 2) + L"\\";
                return ::GetDriveTypeW(root.c_str()) == DRIVE_REMOTE;
            }
            return false;
        }

        // "nas" for \\nas\media\x, "Z:" for a mapped drive, "the network" for the Network place.
        std::wstring network_host(std::wstring const& path)
        {
            if (path.starts_with(L"\\\\"))
            {
                const auto end = path.find(L'\\', 2);
                return path.substr(2, end == std::wstring::npos ? std::wstring::npos : end - 2);
            }
            if (app::places::kind_of(path) == app::places::Kind::Network) return L"the network";
            return path.substr(0, 2);
        }

        std::wstring error_text(std::uint32_t error)
        {
            switch (error)
            {
            case ERROR_ACCESS_DENIED: return L"You don't have permission to open this folder.";
            case ERROR_PATH_NOT_FOUND:
            case ERROR_FILE_NOT_FOUND: return L"This folder doesn't exist any more.";
            case ERROR_BAD_NETPATH:
            case ERROR_BAD_NET_NAME:
            case ERROR_NETNAME_DELETED:
            case ERROR_SEM_TIMEOUT:
            case ERROR_HOST_UNREACHABLE:
            case ERROR_NETWORK_UNREACHABLE: return L"The network location isn't answering.";
            case ERROR_DIRECTORY: return L"That's a file, not a folder.";
            case app::content_search::error_not_indexed:
                return L"Windows Search doesn't index this folder, so its files' contents can't be searched.";
            case app::content_search::error_no_service:
                return L"Windows Search isn't available, so files' contents can't be searched.";
            default: break;
            }
            wchar_t* buffer = nullptr;
            ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                             nullptr, error, 0, reinterpret_cast<LPWSTR>(&buffer), 0, nullptr);
            std::wstring text = L"Couldn't open this folder. ";
            if (buffer) text += buffer;
            ::LocalFree(buffer);
            return text;
        }

        template <typename T>
        T app_resource(wchar_t const* key)
        {
            return Application::Current().Resources().Lookup(box_value(key)).as<T>();
        }

        Button make_quiet_button(UIElement const& content)
        {
            Button button;
            button.Style(app_resource<Style>(L"DoraQuietButton"));
            button.HorizontalAlignment(HorizontalAlignment::Stretch);
            button.Content(content);
            return button;
        }
    }

    namespace
    {
        // Dora's copy queue, shared by every window of this process. What its jobs put in place
        // goes to undo when they stop (copy: the copies; move: where the items went).
        core::TransferQueue& transfer_queue()
        {
            static core::TransferQueue queue;
            static const bool hooked = [] {
                queue.on_stopped([](core::TransferJob& job) {
                    auto done = job.take_done();
                    if (done.empty()) return;
                    core::UndoAction action;
                    action.kind = job.move() ? core::UndoKind::Move : core::UndoKind::Copy;
                    for (auto& [from, to] : done) action.steps.push_back(core::UndoStep{ std::move(from), std::move(to) });
                    app::shell::RecordUndo(std::move(action));
                });
                return true;
            }();
            (void)hooked;
            return queue;
        }

        // Drive and network paths: Dora's queue copies these itself.
        bool file_system_path(std::wstring const& path)
        {
            if (path.size() >= 3 && path[1] == L':' && path[2] == L'\\') return true;
            return path.starts_with(L"\\\\") && !path.starts_with(L"\\\\?\\") && !path.starts_with(L"\\\\.\\");
        }

        // "Backup", "E:", "share": how a destination is named in the panel.
        std::wstring destination_name(std::wstring const& path)
        {
            auto trimmed = path;
            while (trimmed.size() > 3 && trimmed.back() == L'\\') trimmed.pop_back();
            if (trimmed.size() <= 3 && trimmed.size() >= 2 && trimmed[1] == L':') return trimmed.substr(0, 2);
            const auto slash = trimmed.find_last_of(L'\\');
            return slash == std::wstring::npos ? trimmed : trimmed.substr(slash + 1);
        }

        std::wstring time_left(double seconds)
        {
            if (seconds < 50) return L"less than a minute";
            if (seconds < 90 * 60) return L"about " + std::to_wstring(static_cast<int>(seconds / 60 + 0.5)) + L" min";
            return L"about " + std::to_wstring(static_cast<int>(seconds / 3600 + 0.5)) + L" h";
        }
    }

    // ---- construction ------------------------------------------------------------------------

    MainWindow::MainWindow()
    {
        m_dispatcher = Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();

        try
        {
            const std::wstring folder{ Windows::Storage::ApplicationData::Current().LocalFolder().Path() };
            // Shared, so tools can read the log while Dora runs.
            m_log = _wfsopen((folder + L"\\perf.log").c_str(), L"a, ccs=UTF-8", _SH_DENYNO);
            m_sessionFile = folder + L"\\session.txt";
        }
        catch (...)
        {
            m_log = nullptr; // no package identity (unpackaged run): no log, no session
        }

        Closed([this](auto&&, auto&&) {
            SavePlacement();
            for (auto const& tab : m_tabs) tab->stop.request_stop();
            if (m_log) std::fclose(m_log);
            m_log = nullptr;
        });
    }

    // ---- window placement ----------------------------------------------------------------------
    //
    // Saved when the window closes (the normal rectangle, in screen pixels, plus whether it was
    // maximized) and put back at start-up, so Dora reopens where it was closed, on that screen.
    // A position that no longer lands on a screen (monitor unplugged, resolution changed) is
    // ignored and Windows picks the place as before.

    void MainWindow::SavePlacement()
    {
        if (!m_hwnd) return;
        WINDOWPLACEMENT wp{ sizeof(wp) };
        if (!::GetWindowPlacement(m_hwnd, &wp)) return;
        const auto& r = wp.rcNormalPosition;
        const bool maximized = wp.showCmd == SW_SHOWMAXIMIZED || (wp.flags & WPF_RESTORETOMAXIMIZED) != 0;
        wchar_t text[96];
        swprintf_s(text, L"%ld,%ld,%ld,%ld,%d", r.left, r.top, r.right, r.bottom, maximized ? 1 : 0);
        Log(L"placement\tsave\t%s\n", text);
        try
        {
            Windows::Storage::ApplicationData::Current().LocalSettings().Values().Insert(L"windowPlacement", box_value(hstring{ text }));
        }
        catch (...)
        {
        }
    }

    void MainWindow::RestorePlacement()
    {
        if (!m_hwnd) return;
        std::wstring text;
        try
        {
            if (auto value = Windows::Storage::ApplicationData::Current().LocalSettings().Values().TryLookup(L"windowPlacement"))
                text = unbox_value<hstring>(value).c_str();
        }
        catch (...)
        {
            return;
        }
        RECT r{};
        int maximized = 0;
        if (text.empty() || swscanf_s(text.c_str(), L"%ld,%ld,%ld,%ld,%d", &r.left, &r.top, &r.right, &r.bottom, &maximized) != 5)
        {
            Log(L"placement\tnone saved\n");
            return;
        }
        if (r.right - r.left < 200 || r.bottom - r.top < 150) return;
        // The title bar must be on a screen that still exists, or the window could not be grabbed.
        const POINT grab{ r.left + std::min<LONG>(120, (r.right - r.left) / 2), r.top + 12 };
        if (!::MonitorFromPoint(grab, MONITOR_DEFAULTTONULL)) return;

        WINDOWPLACEMENT wp{ sizeof(wp) };
        ::GetWindowPlacement(m_hwnd, &wp);
        wp.flags = 0;
        wp.showCmd = SW_HIDE; // the window is shown later by Activate
        wp.rcNormalPosition = r;
        // Twice: the first move may cross to a screen with another DPI, which rescales the window;
        // the second puts the size back to the saved one at that screen's DPI.
        ::SetWindowPlacement(m_hwnd, &wp);
        ::SetWindowPlacement(m_hwnd, &wp);
        m_startMaximized = maximized != 0;
        RECT now{};
        ::GetWindowRect(m_hwnd, &now);
        Log(L"placement\trestore\t%s\tnow=%ld,%ld,%ld,%ld\n", text.c_str(), now.left, now.top, now.right, now.bottom);
    }

    void MainWindow::ShowRestored()
    {
        if (m_startMaximized && m_hwnd) ::ShowWindow(m_hwnd, SW_MAXIMIZE);
    }

    void MainWindow::InitializeComponent()
    {
        MainWindowT::InitializeComponent();

        ConfigureWindow();
        // 32 px source icons on scaled displays (downscaled crisply), 16 px at 100%.
        m_hiDpiIcons = m_hwnd && ::GetDpiForWindow(m_hwnd) > 96;
        m_tabIcons = std::make_unique<app::IconCache>(m_hiDpiIcons);
        m_detailsTemplate = Root().Resources().Lookup(box_value(L"DetailsTemplate")).as<DataTemplate>();
        m_detailsStyle = Root().Resources().Lookup(box_value(L"DetailsItemStyle")).as<Style>();
        LoadSettings();
        BuildCommands();
        {
            // Choose the Details columns: ... > Show columns (each split's column labels get their own menu).
            MenuFlyoutSubItem columns;
            columns.Text(L"Show columns");
            BuildColumnsMenu(columns.Items());
            ViewMenu().Items().InsertAt(3, columns);
        }
        // The first split; the session may add more (RestoreSession).
        m_layout = core::SplitLayout{};
        CreatePane(0);
        m_pane = 0;
        m_source = P().source;
        RebuildLayout();
        ApplyTheme();
        ApplyColumns();
        ApplyView();
        ApplyKeyTexts();
        // The copy queue's row and panel follow the jobs (design system: Transfers).
        m_transfersTimer = m_dispatcher.CreateTimer();
        m_transfersTimer.Interval(std::chrono::milliseconds(300));
        m_transfersTimer.Tick([weak = get_weak()](auto&&, auto&&) {
            if (auto self = weak.get()) self->UpdateTransfers();
        });
        m_transfersTimer.Start();
        // Closing Dora stops its transfers: ask first while some still run.
        AppWindow().Closing([weak = get_weak()](auto&&, Microsoft::UI::Windowing::AppWindowClosingEventArgs const& args) {
            auto self = weak.get();
            if (!self || self->m_closeConfirmed) return;
            bool running = false;
            for (auto const& job : transfer_queue().jobs())
            {
                const auto state = job->state();
                if (state != core::TransferState::Done && state != core::TransferState::Cancelled) running = true;
            }
            if (!running) return;
            args.Cancel(true);
            self->ConfirmCloseWithTransfers();
        });
        // The view panel: Ctrl+wheel keeps working over the list while it is open (input passes
        // through its light-dismiss layer), and over the panel itself the wheel moves the slider.
        ViewFlyout().OverlayInputPassThroughElement(Root());
        ViewPanel().AddHandler(UIElement::PointerWheelChangedEvent(),
                               box_value(PointerEventHandler{ [this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
                                   const auto delta = args.GetCurrentPoint(sender.as<UIElement>()).Properties().MouseWheelDelta();
                                   args.Handled(true);
                                   WheelZoom(delta);
                               } }),
                               true);
        SplitHost().SizeChanged([this](auto&&, auto&&) { UpdateCaptionRegions(); });
        // SetTitleBar re-applies its own region when the mark's area changes: add the tab strips again.
        LogoArea().SizeChanged([this](auto&&, auto&&) {
            m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
                if (auto self = weak.get()) self->UpdateCaptionRegions();
            });
        });
        Root().ActualThemeChanged([this](auto&&, auto&&) { ApplyTheme(); }); // Windows switched light/dark
        BuildPlaces();
        PinDropZone().DragEnter([this](IInspectable const&, DragEventArgs const& args) { FetchDragSources(args.DataView()); });
        LoadDrivesAsync();

        // Every keyboard command, wherever the focus is (OnWindowKeyDown decides what applies).
        Root().PreviewKeyDown({ this, &MainWindow::OnWindowKeyDown });

        // Type-ahead selection: letters typed anywhere outside a text box pick a row.
        Root().AddHandler(UIElement::CharacterReceivedEvent(),
                          box_value(Windows::Foundation::TypedEventHandler<UIElement, CharacterReceivedRoutedEventArgs>{
                              this, &MainWindow::OnFileListCharacterReceived }),
                          true); // the ListView marks characters handled itself

        // Mouse buttons 4/5: back/forward, anywhere in the window.
        Root().AddHandler(UIElement::PointerPressedEvent(),
                          box_value(PointerEventHandler([this](IInspectable const&, PointerRoutedEventArgs const& args) {
                              const auto props = args.GetCurrentPoint(Root()).Properties();
                              if (props.IsXButton1Pressed()) { GoBack(); args.Handled(true); }
                              else if (props.IsXButton2Pressed()) { GoForward(); args.Handled(true); }
                          })),
                          true);

        // Command line: dora.exe [folder] [--sort=name|modified|size] [--exit-after-load]
        std::wstring start;
        int argc = 0;
        if (auto argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc))
        {
            for (int i = 1; i < argc; ++i)
            {
                const std::wstring_view arg{ argv[i] };
                if (arg == L"--exit-after-load") m_exitAfterLoad = true;
                else if (arg == L"--crash-test")
                {
                    // Checks that a crash leaves a dump in LocalState\crashes.
                    Root().Loaded([](auto&&, auto&&) { throw hresult_error(E_FAIL, L"--crash-test"); });
                }
                else if (arg == L"--sort=size") m_startSort = { core::SortKey::Size, false, true };
                else if (arg == L"--sort=modified") m_startSort = { core::SortKey::Modified, false, true };
                else if (arg == L"--sort=name") m_startSort = { core::SortKey::Name, true, true };
                else if (!arg.starts_with(L"--")) start = arg;
            }
            ::LocalFree(argv);
        }

        // Scripted timing runs must not read or change the person's session.
        m_useSession = !m_exitAfterLoad && !m_sessionFile.empty();
        if (m_useSession && m_startMode == 0) RestoreSession(start);
        else AddTab(start.empty() ? StartLocation() : start, m_startSort, true);
        UpdatePaneLooks();
    }

    void MainWindow::ConfigureWindow()
    {
        ExtendsContentIntoTitleBar(true);
        // The mark drags the window; so does the empty strip after each top split's tabs
        // (UpdateCaptionRegions adds those).
        SetTitleBar(LogoArea());

        auto title_bar = AppWindow().TitleBar();
        title_bar.PreferredHeightOption(Microsoft::UI::Windowing::TitleBarHeightOption::Tall);
        title_bar.ButtonBackgroundColor(Microsoft::UI::Colors::Transparent());
        title_bar.ButtonInactiveBackgroundColor(Microsoft::UI::Colors::Transparent());

        HWND hwnd{};
        m_inner.as<::IWindowNative>()->get_WindowHandle(&hwnd);
        m_hwnd = hwnd;
        const UINT dpi = hwnd ? ::GetDpiForWindow(hwnd) : 96;
        AppWindow().Resize({ ::MulDiv(1360, static_cast<int>(dpi), 96), ::MulDiv(860, static_cast<int>(dpi), 96) });
        RestorePlacement();

        // Keep the top-right split's tabs out from under the caption buttons (UpdateCaptionRegions).
        m_captionInset = title_bar.RightInset() / (dpi / 96.0);
    }

    void MainWindow::BuildPlaces()
    {
        struct Place
        {
            wchar_t const* label;
            wchar_t const* glyph;
            KNOWNFOLDERID const* id;
        };
        static constexpr Place places[]{
            { L"Home", L"\uE80F", &FOLDERID_Profile },        { L"Desktop", L"\uE7F4", &FOLDERID_Desktop },
            { L"Downloads", L"\uE896", &FOLDERID_Downloads }, { L"Documents", L"\uE8A5", &FOLDERID_Documents },
            { L"Pictures", L"\uEB9F", &FOLDERID_Pictures },   { L"Music", L"\uE8D6", &FOLDERID_Music },
        };

        for (auto const& place : places)
        {
            const std::wstring path = known_folder(*place.id);
            if (path.empty()) continue;
            auto button = MakeSidebarButton(place.glyph, place.label);
            button.Click([this, path](auto&&, auto&&) { Navigate(path); });
            AttachDropTarget(button, [path]() { return path; });
            PlacesPanel().Children().Append(button);
        }

        // Places that are not folders. Dropping files on the Recycle Bin deletes them.
        struct System
        {
            wchar_t const* label;
            wchar_t const* glyph;
            wchar_t const* path;
        };
        static constexpr System system[]{
            { L"This PC", L"\uE7F8", app::places::this_pc },
            { L"Network", L"\uE968", app::places::network },
            { L"Recycle Bin", L"\uE74D", app::places::recycle_bin },
        };
        for (auto const& place : system)
        {
            const std::wstring path = place.path;
            auto button = MakeSidebarButton(place.glyph, place.label);
            button.Click([this, path](auto&&, auto&&) { Navigate(path); });
            if (path == app::places::recycle_bin) AttachDropTarget(button, [path]() { return path; });
            SystemPanel().Children().Append(button);
        }

        // Pinned folders.
        try
        {
            auto value = Windows::Storage::ApplicationData::Current().LocalSettings().Values().TryLookup(L"pins");
            std::wstring text = value ? std::wstring{ unbox_value<hstring>(value) } : std::wstring{};
            std::size_t start = 0;
            while (start < text.size())
            {
                auto end = text.find(L'\n', start);
                if (end == std::wstring::npos) end = text.size();
                if (end > start) m_pins.push_back(text.substr(start, end - start));
                start = end + 1;
            }
        }
        catch (...)
        {
        }
        BuildPinned();
    }

    Button MainWindow::MakeSidebarButton(wchar_t const* glyph, std::wstring const& label)
    {
        StackPanel content;
        content.Orientation(Orientation::Horizontal);
        content.Spacing(12);
        FontIcon icon;
        icon.Glyph(glyph);
        icon.FontSize(16);
        TextBlock text;
        text.Text(label);
        text.TextTrimming(TextTrimming::CharacterEllipsis);
        content.Children().Append(icon);
        content.Children().Append(text);
        auto button = make_quiet_button(content);
        // Keys belong to the list after a click here (and the button keeps no pressed look).
        button.Click([this](auto&&, auto&&) { FocusList(); });
        return button;
    }

    void MainWindow::BuildPinned()
    {
        auto panel = PinnedPanel().Children();
        panel.Clear();
        ApplySidebarFolds(); // the hint only shows with no pins, in an unfolded section
        for (auto const& path : m_pins)
        {
            auto button = MakeSidebarButton(L"\uE718", leaf_name(path));
            ToolTipService::SetToolTip(button, box_value(path));
            button.Click([this, path](auto&&, auto&&) { Navigate(path); });
            AttachDropTarget(button, [path]() { return path; }); // drop files into a pinned folder

            MenuFlyout menu;
            auto add = [&](wchar_t const* text, wchar_t const* glyph, std::function<void(MainWindow&)> action) {
                MenuFlyoutItem item;
                item.Text(text);
                FontIcon icon;
                icon.Glyph(glyph);
                icon.Foreground(dora_brush(L"DoraMutedBrush")); // menu icons are quieter than labels
                item.Icon(icon);
                item.Click([weak = get_weak(), action](auto&&, auto&&) {
                    if (auto self = weak.get()) action(*self);
                });
                menu.Items().Append(item);
            };
            add(L"Open in new tab", L"\uE8A7", [path](MainWindow& w) { w.AddTab(path, w.m_active ? w.m_active->sort : core::SortOrder{}, true); });
            add(L"Move up", L"\uE70E", [path](MainWindow& w) {
                auto it = std::find(w.m_pins.begin(), w.m_pins.end(), path);
                if (it != w.m_pins.end() && it != w.m_pins.begin()) std::iter_swap(it, it - 1);
                w.SavePins();
                w.BuildPinned();
            });
            add(L"Unpin", L"\uE77A", [path](MainWindow& w) { w.SetPinned(path, false); });
            button.ContextFlyout(menu);
            panel.Append(button);
        }
    }

    bool MainWindow::IsPinned(std::wstring const& path) const
    {
        return std::any_of(m_pins.begin(), m_pins.end(), [&](auto const& p) { return same_path(p, path); });
    }

    void MainWindow::SetPinned(std::wstring const& path, bool pinned)
    {
        if (pinned)
        {
            if (IsPinned(path)) return;
            m_pins.push_back(path);
        }
        else
        {
            std::erase_if(m_pins, [&](auto const& p) { return same_path(p, path); });
        }
        SavePins();
        BuildPinned();
    }

    void MainWindow::SavePins()
    {
        std::wstring text;
        for (auto const& p : m_pins)
        {
            if (!text.empty()) text += L'\n';
            text += p;
        }
        try
        {
            Windows::Storage::ApplicationData::Current().LocalSettings().Values().Insert(L"pins", box_value(hstring{ text }));
        }
        catch (...)
        {
        }
    }

    void MainWindow::OnPinDragOver(IInspectable const&, DragEventArgs const& args)
    {
        using Op = Windows::ApplicationModel::DataTransfer::DataPackageOperation;
        // Pin folders (files cannot be pinned). The drag's paths come from FetchDragSources.
        bool any_folder = false;
        for (auto const& source : m_dragSources)
        {
            const DWORD attributes = ::GetFileAttributesW(source.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY)) any_folder = true;
        }
        args.AcceptedOperation(any_folder ? Op::Link : Op::None);
        args.DragUIOverride().IsCaptionVisible(false);
        args.DragUIOverride().IsGlyphVisible(false);
        PinDropZone().Background(any_folder ? app_resource<Media::Brush>(L"DoraSelectionBrush") : Media::SolidColorBrush{ Microsoft::UI::Colors::Transparent() });
        PinHint().Visibility(Visibility::Visible);
        if (any_folder) PinHint().Text(L"Drop to pin");
    }

    void MainWindow::OnPinDragLeave(IInspectable const&, DragEventArgs const&)
    {
        PinDropZone().Background(Media::SolidColorBrush{ Microsoft::UI::Colors::Transparent() });
        PinHint().Text(L"Drag a folder here to pin it");
        ApplySidebarFolds(); // the hint only shows with no pins, in an unfolded section
    }

    fire_and_forget MainWindow::OnPinDrop(IInspectable const& sender, DragEventArgs const& args)
    {
        auto weak = get_weak();
        OnPinDragLeave(sender, args);
        auto deferral = args.GetDeferral();
        std::vector<std::wstring> folders;
        try
        {
            for (auto const& item : co_await args.DataView().GetStorageItemsAsync())
            {
                if (item.IsOfType(Windows::Storage::StorageItemTypes::Folder)) folders.emplace_back(item.Path());
            }
        }
        catch (...)
        {
        }
        deferral.Complete();
        auto self = weak.get();
        if (!self) co_return;
        for (auto const& folder : folders) self->SetPinned(trim_trailing_slash(folder), true);
    }

    fire_and_forget MainWindow::LoadDrivesAsync()
    {
        auto weak = get_weak();
        auto dispatcher = m_dispatcher;

        struct Drive
        {
            std::wstring root;
            std::wstring label;
            std::wstring free;
            double used = 0;
        };

        co_await resume_background();

        std::vector<Drive> drives;
        wchar_t buffer[512]{};
        if (::GetLogicalDriveStringsW(static_cast<DWORD>(std::size(buffer)), buffer))
        {
            for (wchar_t const* root = buffer; *root; root += std::wcslen(root) + 1)
            {
                Drive d;
                d.root = root;
                const UINT type = ::GetDriveTypeW(root);
                d.label = std::wstring{ root, 2 }; // "C:"
                // Never touch network or removable drives here: they can block for many seconds.
                if (type == DRIVE_FIXED)
                {
                    ULARGE_INTEGER free_bytes{}, total{};
                    if (::GetDiskFreeSpaceExW(root, &free_bytes, &total, nullptr) && total.QuadPart)
                    {
                        d.free = core::format_size(free_bytes.QuadPart) + L" free";
                        d.used = 1.0 - static_cast<double>(free_bytes.QuadPart) / static_cast<double>(total.QuadPart);
                    }
                }
                else if (type == DRIVE_REMOTE) d.free = L"network";
                else if (type == DRIVE_REMOVABLE) d.free = L"removable";
                else if (type == DRIVE_CDROM) d.free = L"optical";
                drives.push_back(std::move(d));
            }
        }

        co_await wil::resume_foreground(dispatcher);
        auto self = weak.get();
        if (!self) co_return;

        auto faint = app_resource<Media::Brush>(L"DoraFaintBrush");
        auto accent = app_resource<Media::Brush>(L"DoraAccentBrush");
        for (auto const& d : drives)
        {
            Grid content;
            content.RowSpacing(6);
            content.RowDefinitions().Append(RowDefinition{});
            content.RowDefinitions().Append(RowDefinition{});
            content.ColumnDefinitions().Append(ColumnDefinition{});
            ColumnDefinition right;
            right.Width(GridLengthHelper::Auto());
            content.ColumnDefinitions().Append(right);

            TextBlock label;
            label.Text(d.label);
            TextBlock free;
            free.Text(d.free);
            free.Foreground(faint);
            Grid::SetColumn(free, 1);

            Grid track;
            track.Height(2);
            track.Width(150);
            track.HorizontalAlignment(HorizontalAlignment::Left);
            track.Background(app_resource<Media::Brush>(L"DoraTrackBrush"));
            Microsoft::UI::Xaml::Shapes::Rectangle bar;
            bar.Height(2);
            bar.Width(150 * d.used);
            bar.HorizontalAlignment(HorizontalAlignment::Left);
            bar.Fill(d.used > 0.9 ? app_resource<Media::Brush>(L"DoraDangerBrush") : accent); // nearly full
            track.Children().Append(bar);
            Grid::SetRow(track, 1);
            Grid::SetColumnSpan(track, 2);

            content.Children().Append(label);
            content.Children().Append(free);
            content.Children().Append(track);

            auto button = make_quiet_button(content);
            button.MinHeight(48); // grows with the text at larger scaling instead of clipping it
            button.Padding(ThicknessHelper::FromLengths(10, 6, 10, 6));
            button.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            const std::wstring root = d.root;
            button.Click([self, root](auto&&, auto&&) { self->Navigate(root); });
            self->AttachDropTarget(button, [root]() { return root; });
            self->DrivesPanel().Children().Append(button);
        }
    }

    // ---- tabs --------------------------------------------------------------------------------

    MainWindow::TabPtr MainWindow::AddTab(std::wstring path, core::SortOrder sort, bool select, std::int32_t insert_at, std::int32_t pane_id)
    {
        auto tab = std::make_shared<TabState>();
        tab->id = m_nextTabId++;
        tab->pane = pane_id >= 0 && PaneById(static_cast<std::uint32_t>(pane_id)) ? static_cast<std::uint32_t>(pane_id) : m_pane;
        auto& pane = *PaneById(tab->pane);
        tab->path = trim_trailing_slash(std::move(path));
        tab->sort = sort;
        ApplyFolderView(*tab); // the folder's own view (and sort), or the one all folders use

        TabViewItem item;
        item.Tag(box_value(tab->id));
        item.IsClosable(true);
        item.ContextFlyout(MakeTabMenu(tab->id));
        // Middle-click closes, as in browsers. handledEventsToo: the tab handles pointer input itself.
        item.AddHandler(UIElement::PointerPressedEvent(),
                        box_value(PointerEventHandler([weak = get_weak(), id = tab->id](IInspectable const& sender,
                                                                                        PointerRoutedEventArgs const& args) {
                            auto self = weak.get();
                            if (!self) return;
                            if (args.GetCurrentPoint(sender.as<UIElement>()).Properties().IsMiddleButtonPressed())
                            {
                                if (auto t = self->TabById(id)) self->CloseTab(t);
                                args.Handled(true);
                            }
                        })),
                        true);
        // Header: the location's icon (a spinner in its place while a slow load runs) and the
        // folder name, which is shown right away, before anything has loaded.
        StackPanel header;
        header.Orientation(Orientation::Horizontal);
        header.Spacing(8);
        Grid icon_slot;
        icon_slot.Width(16);
        icon_slot.Height(16);
        icon_slot.VerticalAlignment(VerticalAlignment::Center);
        FontIcon glyph;
        glyph.FontSize(15);
        glyph.Glyph(L"\uE8B7");
        glyph.Foreground(app_resource<Media::Brush>(L"DoraFolderBrush"));
        Image icon;
        icon.Width(16);
        icon.Height(16);
        icon_slot.Children().Append(glyph);
        icon_slot.Children().Append(icon);
        ProgressRing ring;
        ring.Width(12);
        ring.Height(12);
        ring.MinWidth(12);
        ring.MinHeight(12);
        ring.IsActive(false);
        ring.Visibility(Visibility::Collapsed);
        ring.Foreground(app_resource<Media::Brush>(L"DoraAccentBrush"));
        ring.VerticalAlignment(VerticalAlignment::Center);
        TextBlock text;
        text.VerticalAlignment(VerticalAlignment::Center);
        text.MaxWidth(180); // long folder names end in "…" (full path in the tooltip)
        text.TextTrimming(TextTrimming::CharacterEllipsis);
        icon_slot.Children().Append(ring);
        header.Children().Append(icon_slot);
        header.Children().Append(text);
        item.Header(header);
        tab->header_text = text;
        tab->header_ring = ring;
        tab->header_icon = icon;
        tab->header_glyph = glyph;
        HookCloseButtonHover(item);

        tab->item = item;
        m_tabs.push_back(tab);
        // Drop on a tab: into that tab's folder. Hover a moment: the tab opens, to drop deeper inside.
        AttachDropTarget(
            item, [weak_tab = std::weak_ptr<TabState>(tab)]() { auto t = weak_tab.lock(); return t ? t->path : std::wstring{}; },
            [weak = get_weak(), weak_tab = std::weak_ptr<TabState>(tab)]() {
                auto self = weak.get();
                if (auto t = weak_tab.lock(); self && t && t != self->m_active) self->ActivateTab(t);
            });
        UpdateTabHeader(*tab);

        auto items = pane.Tabs.TabItems();
        if (insert_at >= 0 && static_cast<std::uint32_t>(insert_at) < items.Size()) items.InsertAt(static_cast<std::uint32_t>(insert_at), item);
        else items.Append(item);

        if (select)
        {
            if (pane.id != m_pane) SwitchPane(pane.id, false);
            pane.Tabs.SelectedItem(item); // -> OnTabSelectionChanged -> ActivateTab
        }
        SaveSession();
        return tab;
    }

    void MainWindow::CloseTab(TabPtr const& tab)
    {
        if (!tab) return;
        if (m_tabs.size() == 1)
        {
            // Closing the last tab closes the window, like a browser. The session keeps it.
            Close();
            return;
        }

        tab->stop.request_stop();
        auto* pane = PaneById(tab->pane);
        if (!pane) return;
        auto items = pane->Tabs.TabItems();
        std::uint32_t index = 0;
        const bool found = items.IndexOf(tab->item, index);
        m_closed.push_front({ index, tab->path, tab->back, tab->forward, tab->sort });
        if (m_closed.size() > max_closed_tabs) m_closed.pop_back();
        if (tab->busy_timer) tab->busy_timer.Stop();
        tab->watcher.reset();
        m_tabs.erase(std::remove(m_tabs.begin(), m_tabs.end(), tab), m_tabs.end());

        if (items.Size() <= 1)
        {
            // The split's last tab: the split closes (the window has other tabs, in other splits).
            if (found) items.RemoveAt(index);
            pane->tab = nullptr;
            ClosePane(pane->id, false);
            SaveSession();
            return;
        }

        const bool was_shown = pane->tab == tab;
        if (was_shown) pane->tab = nullptr;
        if (tab == m_active) m_active = nullptr; // the closed tab must not count as current
        if (found) items.RemoveAt(index);
        if (was_shown)
        {
            // Removing the selected item may or may not make TabView select a neighbour (and raise
            // SelectionChanged). Either way, make sure the split shows the tab that ends up selected.
            auto next = TabFor(pane->Tabs.SelectedItem());
            if (!next)
            {
                pane->Tabs.SelectedIndex(static_cast<std::int32_t>(std::min(index, items.Size() - 1)));
                next = TabFor(pane->Tabs.SelectedItem());
            }
            if (next && pane->tab != next) ShowTabInPane(*pane, next);
        }
        SaveSession();
    }

    void MainWindow::CloseOtherTabs(TabPtr const& keep, bool only_to_the_right)
    {
        auto* pane = PaneById(keep->pane);
        if (!pane) return;
        auto items = pane->Tabs.TabItems();
        std::uint32_t keep_index = 0;
        if (!items.IndexOf(keep->item, keep_index)) return;
        std::vector<TabPtr> doomed;
        for (std::uint32_t i = 0; i < items.Size(); ++i)
        {
            if (i == keep_index || (only_to_the_right && i < keep_index)) continue;
            if (auto t = TabFor(items.GetAt(i))) doomed.push_back(t);
        }
        ActivateTab(keep);
        for (auto const& t : doomed) CloseTab(t);
    }

    void MainWindow::DuplicateTab(TabPtr const& tab)
    {
        std::uint32_t index = 0;
        if (auto* pane = PaneById(tab->pane)) pane->Tabs.TabItems().IndexOf(tab->item, index);
        auto copy = AddTab(tab->path, tab->sort, true, static_cast<std::int32_t>(index + 1), static_cast<std::int32_t>(tab->pane));
        copy->back = tab->back;
        copy->forward = tab->forward;
        UpdateHeader();
    }

    void MainWindow::ReopenClosedTab()
    {
        if (m_closed.empty()) return;
        auto closed = std::move(m_closed.front());
        m_closed.pop_front();
        auto tab = AddTab(closed.path, closed.sort, true, static_cast<std::int32_t>(closed.index));
        tab->back = std::move(closed.back);
        tab->forward = std::move(closed.forward);
        UpdateHeader();
    }

    void MainWindow::SelectTabAt(std::int32_t index)
    {
        auto items = Tabs().TabItems();
        if (items.Size() == 0) return;
        index = std::clamp<std::int32_t>(index, 0, static_cast<std::int32_t>(items.Size()) - 1);
        Tabs().SelectedIndex(index);
    }

    void MainWindow::ActivateTab(TabPtr const& tab)
    {
        if (!tab) return;
        if (tab->pane != m_pane && PaneById(tab->pane)) SwitchPane(tab->pane); // its split becomes the active one
        if (tab == m_active) return;
        if (tab->item && Tabs().SelectedItem() != tab->item)
        {
            Tabs().SelectedItem(tab->item); // -> OnTabSelectionChanged -> here again
            if (tab == m_active) return;
        }
        if (m_active) m_active->first_visible = FirstVisibleIndex();
        m_active = tab;
        P().tab = tab;
        HidePathBox();
        ShowActiveTab();
        if (tab->generation == 0) StartLoad(tab); // first time this tab is shown (e.g. restored at start-up)
        SaveSession();
    }

    MainWindow::TabPtr MainWindow::TabFor(IInspectable const& item) const
    {
        if (!item) return nullptr;
        auto tab_item = item.try_as<TabViewItem>();
        if (!tab_item || !tab_item.Tag()) return nullptr;
        return TabById(unbox_value<std::uint64_t>(tab_item.Tag()));
    }

    MainWindow::TabPtr MainWindow::TabById(std::uint64_t id) const
    {
        for (auto const& t : m_tabs)
        {
            if (t->id == id) return t;
        }
        return nullptr;
    }

    void MainWindow::UpdateTabHeader(TabState const& tab)
    {
        tab.header_text.Text(app::places::is_virtual(tab.path) ? app::places::title_of(tab.path) : leaf_name(tab.path));
        ToolTipService::SetToolTip(tab.item, box_value(tab.path));
        UpdateTabIcon(tab);
    }

    void MainWindow::UpdateTabIcon(TabState const& tab)
    {
        // The place's own icon (Desktop, Downloads, a drive, This PC...); a plain folder gets
        // Dora's folder glyph, solid when it holds something (like the folders in the list).
        if (!tab.header_icon || !m_tabIcons) return;
        const bool busy = tab.busy;
        const bool filled = tab.entries && !tab.entries->empty();
        tab.header_glyph.Glyph(filled ? L"\uE8D5" : L"\uE8B7");
        auto show = [](TabState const& t, Media::ImageSource const& source, bool spinning) {
            t.header_icon.Source(source);
            t.header_icon.Visibility(source && !spinning ? Visibility::Visible : Visibility::Collapsed);
            t.header_glyph.Visibility(!source && !spinning ? Visibility::Visible : Visibility::Collapsed);
        };
        const auto id = tab.id;
        const auto path = tab.path;
        auto source = m_tabIcons->GetLocation(path, [weak = get_weak(), id, path, show](Media::ImageSource const& loaded) {
            auto self = weak.get();
            if (!self) return;
            if (auto t = self->TabById(id); t && t->path == path) show(*t, loaded, t->busy);
        });
        show(tab, source, busy);
    }

    void MainWindow::SetBusy(TabState& tab, bool busy)
    {
        tab.busy = busy;
        tab.header_ring.IsActive(busy);
        tab.header_ring.Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
        UpdateTabIcon(tab); // the spinner takes the icon's place
        if (auto* pane = PaneShowing(tab))
        {
            const bool nothing_yet = !tab.entries || tab.entries->empty();
            pane->LoadingPanel.Visibility(busy && nothing_yet ? Visibility::Visible : Visibility::Collapsed);
        }
    }

    void MainWindow::HookCloseButtonHover(TabViewItem const& item)
    {
        // The close button stays in the layout (so tab widths never jump) but is only visible
        // while the pointer is over the tab. Keyboard users close with Ctrl+W.
        auto set_visible = [](TabViewItem const& tab_item, bool visible) {
            std::vector<DependencyObject> stack{ tab_item };
            while (!stack.empty())
            {
                auto node = stack.back();
                stack.pop_back();
                if (auto element = node.try_as<FrameworkElement>(); element && element.Name() == L"CloseButton")
                {
                    element.Opacity(visible ? 1.0 : 0.0);
                    return;
                }
                const auto count = Media::VisualTreeHelper::GetChildrenCount(node);
                for (std::int32_t i = 0; i < count; ++i) stack.push_back(Media::VisualTreeHelper::GetChild(node, i));
            }
        };
        item.Loaded([set_visible](IInspectable const& sender, auto&&) { set_visible(sender.as<TabViewItem>(), false); });
        item.PointerEntered([set_visible](IInspectable const& sender, auto&&) { set_visible(sender.as<TabViewItem>(), true); });
        item.PointerExited([set_visible](IInspectable const& sender, auto&&) { set_visible(sender.as<TabViewItem>(), false); });
        item.PointerCanceled([set_visible](IInspectable const& sender, auto&&) { set_visible(sender.as<TabViewItem>(), false); });
    }

    MenuFlyout MainWindow::MakeTabMenu(std::uint64_t id)
    {
        MenuFlyout menu;
        auto add = [&](wchar_t const* text, wchar_t const* hint, auto action) {
            MenuFlyoutItem entry;
            entry.Text(text);
            if (hint) entry.KeyboardAcceleratorTextOverride(hint);
            entry.Click([weak = get_weak(), id, action](auto&&, auto&&) {
                if (auto self = weak.get())
                {
                    if (auto tab = self->TabById(id)) action(*self, tab);
                }
            });
            menu.Items().Append(entry);
        };
        add(L"Duplicate tab", nullptr, [](MainWindow& w, TabPtr const& t) { w.DuplicateTab(t); });
        add(L"Close tab", KeysText(L"tab.close").c_str(), [](MainWindow& w, TabPtr const& t) { w.CloseTab(t); });
        add(L"Close other tabs", nullptr, [](MainWindow& w, TabPtr const& t) { w.CloseOtherTabs(t, false); });
        add(L"Close tabs to the right", nullptr, [](MainWindow& w, TabPtr const& t) { w.CloseOtherTabs(t, true); });
        menu.Items().Append(MenuFlyoutSeparator{});
        add(L"Reopen closed tab", KeysText(L"tab.reopen").c_str(), [](MainWindow& w, TabPtr const&) { w.ReopenClosedTab(); });
        return menu;
    }

    void MainWindow::RestoreSession(std::wstring const& extra_path)
    {
        m_restoring = true;
        if (auto session = core::load_session_file(m_sessionFile); session && !session->tabs.empty())
        {
            // The splits first (each must end up with at least one tab, or it is dropped).
            std::optional<core::SplitLayout> layout;
            if (!session->layout.empty()) layout = core::SplitLayout::parse(session->layout);
            if (layout)
            {
                for (auto id : layout->panes())
                {
                    const bool used = std::any_of(session->tabs.begin(), session->tabs.end(), [&](auto const& t) { return t.pane == id; });
                    if (!used) layout->remove(id);
                }
                m_layout = *layout;
                for (auto id : m_layout.panes())
                {
                    if (!PaneById(id)) CreatePane(id);
                }
                if (!m_layout.contains(0))
                {
                    // Split 0 was closed in that session (it has no tabs yet): drop it.
                    m_panes.erase(0);
                    m_pane = m_layout.panes().front();
                    m_source = P().source;
                }
                RebuildLayout();
                ApplyView();
                ApplyColumns();
            }
            for (auto const& t : session->tabs)
                AddTab(t.path, t.sort, false, -1, layout && m_layout.contains(t.pane) ? static_cast<std::int32_t>(t.pane) : static_cast<std::int32_t>(m_pane));
            // Each split's current tab (tabs were added in session order, so indices match m_tabs).
            const auto panes = m_layout.panes();
            for (std::size_t p = 0; p < panes.size(); ++p)
            {
                auto* pane = PaneById(panes[p]);
                std::size_t index = p < session->pane_tabs.size() ? session->pane_tabs[p] : SIZE_MAX;
                TabPtr shown = index < m_tabs.size() && m_tabs[index]->pane == pane->id ? m_tabs[index] : nullptr;
                if (!shown)
                {
                    for (auto const& t : m_tabs)
                    {
                        if (t->pane == pane->id)
                        {
                            shown = t;
                            break;
                        }
                    }
                }
                if (shown && pane->id != m_pane && extra_path.empty()) ShowTabInPane(*pane, shown);
            }
            if (extra_path.empty() && session->active < m_tabs.size()) ActivateTab(m_tabs[session->active]);
        }
        if (!extra_path.empty()) AddTab(extra_path, m_startSort, true);
        if (m_tabs.empty()) AddTab(known_folder(FOLDERID_Profile), m_startSort, true);
        // Any split left without a tab shows the first tab of its own, or closes.
        for (auto id : m_layout.panes())
        {
            auto* pane = PaneById(id);
            if (pane && !pane->tab)
            {
                if (pane->Tabs.TabItems().Size() > 0) ShowTabInPane(*pane, TabFor(pane->Tabs.TabItems().GetAt(0)));
            }
        }
        if (!m_active) ActivateTab(m_tabs.front());
        m_restoring = false;
        SaveSession();
    }

    void MainWindow::SaveSession()
    {
        if (!m_useSession || m_restoring) return;
        core::Session session;
        const auto panes = m_layout.panes();
        for (auto id : panes)
        {
            auto* pane = PaneById(id);
            if (!pane) continue;
            auto items = pane->Tabs.TabItems();
            std::size_t shown = SIZE_MAX;
            for (std::uint32_t i = 0; i < items.Size(); ++i)
            {
                if (auto t = TabFor(items.GetAt(i)))
                {
                    if (t == pane->tab) shown = session.tabs.size();
                    if (t == m_active) session.active = session.tabs.size();
                    session.tabs.push_back({ t->path, t->sort, id });
                }
            }
            session.pane_tabs.push_back(shown == SIZE_MAX ? 0 : shown);
        }
        if (panes.size() > 1) session.layout = m_layout.serialize();
        else session.pane_tabs.clear();
        if (!core::save_session_file(m_sessionFile, session)) Log(L"session\tsave failed\terror=%lu\n", ::GetLastError());
    }

    // ---- loading a folder --------------------------------------------------------------------

    void MainWindow::Navigate(std::wstring path, bool record_history, std::wstring select_name)
    {
        if (!m_active) return;
        auto& tab = *m_active;
        HidePathBox();
        if (path.starts_with(L"::") || (path.size() > 6 && ::CompareStringOrdinal(path.c_str(), 6, L"shell:", 6, TRUE) == CSTR_EQUAL))
        {
            // "shell:Downloads" -> its folder; This PC / Recycle Bin / Network are shown by Dora;
            // anything else (Control Panel...) is handed to Windows.
            auto resolved = app::places::resolve_shell_path(path);
            if (resolved.empty())
            {
                ::ShellExecuteW(m_hwnd, nullptr, L"explorer.exe", path.c_str(), nullptr, SW_SHOWNORMAL);
                return;
            }
            path = std::move(resolved);
        }
        path = trim_trailing_slash(std::move(path));
        if (record_history && !tab.path.empty() && !same_path(path, tab.path))
        {
            tab.back.push_back(tab.path);
            tab.forward.clear();
        }
        tab.watcher.reset(); // stop watching the folder we are leaving
        tab.filter.clear();
        tab.search.clear();
        tab.contents = false;
        FilterBox().Text(L"");
        tab.path = std::move(path);
        // The new folder's own view (and sort), or the one all folders use.
        ApplyFolderView(tab);
        if (P().appliedMode != tab.view_mode || (tab.view_mode == view_icons && P().appliedZoom != tab.icon_zoom))
        {
            ApplyPaneTemplate(P(), false);
            m_source->Reset(VisibleEntries(tab), tab.path);
        }
        UpdateSortArrows();
        UpdateViewControls();
        tab.select_after_load = std::move(select_name);
        tab.first_visible = 0;
        // Until the new folder arrives, the old rows stay visible but dimmed, so a fast folder
        // swaps in without a blank flash. If it takes longer, the busy timer clears them.
        tab.stale = true;
        List().Opacity(0.4);
        UpdateTabHeader(tab);
        UpdateHeader();
        StartLoad(m_active);
        SaveSession();
    }

    void MainWindow::StartLoad(TabPtr const& tab, bool silent)
    {
        tab->stop.request_stop();
        tab->stop = std::stop_source{};
        if (!silent) tab->sizes_stop.request_stop(); // another folder: its sizes are no longer wanted
        tab->silent = silent;
        tab->load_start = clock::now();
        const auto generation = ++tab->generation;
        if (silent)
        {
            // Live update: the current rows stay as they are until the fresh listing replaces them.
            LoadAsync(tab, generation);
            return;
        }

        tab->loaded = false;
        tab->error = 0;
        tab->first_shown = false;
        tab->timing.clear(); // the footer shows free space once the listing is in
        if (auto* pane = PaneShowing(*tab)) pane->TimingText.Text(tab->timing);

        // Spinner only when loading is noticeably slow; fast folders would just flicker.
        SetBusy(*tab, false);
        if (tab->busy_timer) tab->busy_timer.Stop();
        tab->busy_timer = m_dispatcher.CreateTimer(); // fresh timer per load: no stacked Tick handlers
        tab->busy_timer.IsRepeating(false);
        tab->busy_timer.Interval(std::chrono::milliseconds(150));
        tab->busy_timer.Tick([weak = get_weak(), weak_tab = std::weak_ptr<TabState>(tab), generation](auto&&, auto&&) {
            auto self = weak.get();
            auto t = weak_tab.lock();
            if (!self || !t || t->generation != generation || t->loaded) return;
            if (t->stale && !t->first_shown)
            {
                // Slow folder: stop showing the previous folder's rows as if they were current.
                t->entries = std::make_shared<const app::EntryList>();
                t->stale = false;
                if (t == self->m_active)
                {
                    self->m_source->Reset(t->entries, t->path);
                    self->List().Opacity(1.0);
                    self->UpdateCounts();
                }
            }
            self->SetBusy(*t, true);
        });
        tab->busy_timer.Start();

        // Network locations: say what is happening, and give up if the other side never answers
        // (the OS can take a minute or more to time out; the late result is dropped).
        const bool network = is_network_path(tab->path);
        if (auto* pane = PaneShowing(*tab)) pane->LoadingText.Text(network ? L"Connecting to " + network_host(tab->path) + L"…" : L"Loading…");
        if (tab->timeout_timer) tab->timeout_timer.Stop();
        tab->timeout_timer = nullptr;
        if (network)
        {
            tab->timeout_timer = m_dispatcher.CreateTimer();
            tab->timeout_timer.IsRepeating(false);
            tab->timeout_timer.Interval(std::chrono::seconds(30));
            tab->timeout_timer.Tick([weak = get_weak(), weak_tab = std::weak_ptr<TabState>(tab), generation](auto&&, auto&&) {
                auto self = weak.get();
                auto t = weak_tab.lock();
                if (!self || !t || t->generation != generation || t->loaded || (t->entries && !t->entries->empty())) return;
                t->stop.request_stop();
                ++t->generation; // whatever arrives later is dropped
                t->loaded = true;
                t->error = ERROR_SEM_TIMEOUT;
                t->timing.clear();
                self->SetBusy(*t, false);
                if (t == self->m_active)
                {
                    self->ShowMessage(network_host(t->path) + L" isn't answering. Press F5 to try again.");
                    self->TimingText().Text(L"");
                    self->List().Opacity(1.0);
                }
            });
            tab->timeout_timer.Start();
        }

        LoadAsync(tab, generation);
    }

    fire_and_forget MainWindow::LoadAsync(TabPtr tab, std::uint64_t generation)
    {
        auto weak = get_weak();
        auto dispatcher = m_dispatcher;
        const auto stop = tab->stop.get_token();
        const auto order = tab->sort;
        const auto path = tab->path;
        const auto start = tab->load_start;
        const bool silent = tab->silent;
        const auto search = tab->search;
        const bool contents = tab->contents;
        core::EnumerateOptions options;
        options.include_hidden = m_showHidden;
        options.include_system = m_showSystem;

        co_await resume_background();

        app::EntryList all;
        all.reserve(256);
        auto last_publish = start;
        bool published = false;
        auto publish_partial = [&] {
            auto partial = std::make_shared<app::EntryList>(all);
            core::sort_entries(*partial, order);
            dispatcher.TryEnqueue([weak, tab, generation, partial]() {
                if (auto self = weak.get(); self && tab->generation == generation) self->PublishSnapshot(tab, partial, false);
            });
        };
        auto on_batch = [&](std::span<const core::FileEntry> batch) {
            all.insert(all.end(), batch.begin(), batch.end());
            const auto now = clock::now();
            if (silent) return; // a refresh replaces the rows once, when complete
            // The first batch goes on screen at once. After that, intermediate updates are only
            // worth their cost (copy + sort) when the location is slow, e.g. a network share:
            // for a local folder the complete, sorted list follows within milliseconds anyway.
            if (!published)
            {
                published = true;
                last_publish = now;
                publish_partial();
            }
            else if (now - start > std::chrono::milliseconds(search.empty() ? 500 : 0) &&
                     now - last_publish > std::chrono::milliseconds(search.empty() ? 750 : 300))
            {
                // Searches always stream (results appear while it keeps looking).
                last_publish = now;
                publish_partial();
            }
        };
        core::EnumerateResult result;
        std::shared_ptr<const app::places::Items> place_items;
        if (app::places::is_virtual(path))
        {
            // This PC, Recycle Bin, Network, a server's shares: listed through the shell.
            auto listing = app::places::list(path, stop);
            all = std::move(listing.entries);
            place_items = std::move(listing.items);
            result.error = listing.error;
            result.count = all.size();
            result.cancelled = stop.stop_requested();
        }
        else if (search.empty()) result = core::enumerate_directory(path, options, stop, on_batch);
        else if (contents)
            result = app::content_search::Run(path, search, options.include_hidden, options.include_system, stop, on_batch);
        else
        {
            core::SearchOptions search_options;
            search_options.include_hidden = options.include_hidden;
            search_options.include_system = options.include_system;
            result = core::search_tree(path, search, search_options, stop, on_batch);
        }
        // A OneDrive-style folder? (rows then show sync status; nothing is ever downloaded to list it)
        bool cloud = false;
        if (!app::places::is_virtual(path))
        {
            CF_SYNC_ROOT_BASIC_INFO info{};
            DWORD length = 0;
            cloud = SUCCEEDED(::CfGetSyncRootInfoByPath(path.c_str(), CF_SYNC_ROOT_INFO_BASIC, &info, sizeof(info), &length)) ||
                    length > 0;
        }
        // Free space for the footer (local drives only: asking a network drive can hang).
        std::wstring free_text;
        if (path.size() >= 2 && path[1] == L':')
        {
            const std::wstring root = path.substr(0, 2) + L"\\";
            const UINT type = ::GetDriveTypeW(root.c_str());
            ULARGE_INTEGER free_bytes{};
            if ((type == DRIVE_FIXED || type == DRIVE_REMOVABLE) && ::GetDiskFreeSpaceExW(root.c_str(), &free_bytes, nullptr, nullptr))
                free_text = path.substr(0, 2) + L" " + core::format_size(free_bytes.QuadPart) + L" free";
        }
        const auto enumerated = clock::now();
        if (result.cancelled) co_return;

        core::sort_entries(all, order);
        const auto sorted = clock::now();
        auto snapshot = std::make_shared<const app::EntryList>(std::move(all));

        co_await wil::resume_foreground(dispatcher);
        auto self = weak.get();
        if (!self || tab->generation != generation) co_return;

        tab->error = snapshot->empty() ? result.error : 0;
        tab->free_text = free_text;
        tab->place_items = std::move(place_items);
        tab->cloud = cloud;
        self->PublishSnapshot(tab, snapshot, true, silent);
        const auto shown = clock::now();
        if (tab->error == 0 && search.empty() && !app::places::is_virtual(path)) self->WatchTab(tab);
        if (!search.empty() && snapshot->empty() && tab->error == 0 && tab == self->m_active)
            self->ShowMessage(contents ? L"No file here or below contains \u201C" + search + L"\u201D."
                                       : L"Nothing found for \u201C" + search + L"\u201D here or below.");

        if (silent)
        {
            if (tab->error != 0)
            {
                tab->timing.clear();
                if (tab == self->m_active)
                {
                    self->ShowMessage(error_text(tab->error));
                    self->TimingText().Text(L"");
                }
            }
            self->Log(L"refresh\t%s\titems=%zu\terror=%u\ttotal_ms=%.1f\n", path.c_str(), snapshot->size(), result.error,
                      ms(shown - start));
            co_return;
        }

        // The footer shows the drive's free space (load times only go to the log, see Log).
        tab->timing = tab->error != 0 ? std::wstring{} : free_text;
        if (tab == self->m_active)
        {
            self->TimingText().Text(tab->timing);
            if (tab->error != 0) self->ShowMessage(error_text(tab->error));
        }
        self->Log(L"load\t%s\titems=%zu\terror=%u\tenumerate_ms=%.1f\tsort_ms=%.1f\ttotal_ms=%.1f\n", path.c_str(),
                  snapshot->size(), result.error, ms(enumerated - start), ms(sorted - enumerated), ms(shown - start));

        if (self->m_exitAfterLoad)
        {
            // Let one frame render, then quit (used by scripted benchmark runs).
            dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak]() {
                if (auto s = weak.get()) s->Close();
            });
        }
    }

    void MainWindow::WatchTab(TabPtr const& tab)
    {
        if (tab->watcher && tab->watcher->active() && same_path(tab->watched_path, tab->path)) return;
        auto dispatcher = m_dispatcher;
        // The callback runs on the watcher's thread: only hop to the UI thread from there.
        tab->watcher = std::make_unique<core::DirectoryWatcher>(
            tab->path, [weak = get_weak(), weak_tab = std::weak_ptr<TabState>(tab), dispatcher]() {
                dispatcher.TryEnqueue([weak, weak_tab]() {
                    auto self = weak.get();
                    auto t = weak_tab.lock();
                    if (self && t) self->RefreshTab(t);
                });
            });
        tab->watched_path = tab->path;
    }

    void MainWindow::RefreshTab(TabPtr const& tab)
    {
        // Ignore if a navigation is in progress (it will show fresh content anyway) or the tab is gone.
        if (!tab->loaded || std::find(m_tabs.begin(), m_tabs.end(), tab) == m_tabs.end()) return;
        StartLoad(tab, true);
    }

    void MainWindow::PublishSnapshot(TabPtr const& tab, app::EntrySnapshot snapshot, bool complete, bool preserve_view)
    {
        if (complete && snapshot && m_scoped == 0) // once (not again in the WithPane call below)
        {
            // Folder sizes: what is known shows at once; the rest is measured in the background.
            snapshot = WithKnownSizes(*tab, std::move(snapshot));
            m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak(), tab]() {
                if (auto self = weak.get()) self->StartFolderSizes(tab);
            });
        }
        if (complete && tab->header_glyph)
        {
            // Empty or not decides the tab's folder glyph (outline / solid).
            const bool filled = snapshot && !snapshot->empty();
            tab->header_glyph.Glyph(filled ? L"\uE8D5" : L"\uE8B7");
        }
        // A tab on screen in a split that is not active: update that split as if it were.
        if (tab != m_active)
        {
            if (auto* pane = PaneShowing(*tab))
            {
                WithPane(*pane, [&]() { PublishSnapshot(tab, std::move(snapshot), complete, preserve_view); });
                return;
            }
        }
        if (preserve_view && tab == m_active)
        {
            // Live update: keep what the person sees and has selected, matched by name, since
            // indices shift when files come and go.
            std::vector<std::wstring> selected;
            for (auto const& range : List().SelectedRanges())
            {
                for (auto i = range.FirstIndex(); i <= range.LastIndex(); ++i)
                {
                    if (auto e = m_source->EntryAt(static_cast<std::uint32_t>(i))) selected.push_back(e->name);
                }
            }
            std::wstring top;
            if (auto e = m_source->EntryAt(static_cast<std::uint32_t>(std::max(0, FirstVisibleIndex())))) top = e->name;

            tab->entries = std::move(snapshot);
            tab->loaded = true;
            m_source->Reset(VisibleEntries(*tab), tab->path);
            ShowMessage(tab->entries->empty() && tab->error == 0 ? L"This folder is empty." : L"");

            std::sort(selected.begin(), selected.end());
            auto const& entries = *tab->entries;
            std::optional<std::uint32_t> top_index;
            for (std::uint32_t i = 0; i < entries.size(); ++i)
            {
                if (!top.empty() && !top_index && same_path(entries[i].name, top)) top_index = i;
                if (std::binary_search(selected.begin(), selected.end(), entries[i].name))
                    List().SelectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ static_cast<std::int32_t>(i), 1 });
            }
            if (top_index) List().ScrollIntoView(m_source->GetAt(*top_index), ScrollIntoViewAlignment::Leading);
            if (!tab->select_after_load.empty())
            {
                // e.g. a folder just made with New folder: select only it and bring it into view.
                SelectByName(tab->select_after_load);
                tab->select_after_load.clear();
                if (tab->rename_after_load)
                {
                    tab->rename_after_load = false;
                    BeginRename(List().SelectedIndex());
                }
            }
            UpdateCounts();
            UpdateChecks();
            return;
        }
        if (preserve_view)
        {
            tab->entries = std::move(snapshot); // inactive tab: just keep it current
            tab->loaded = true;
            return;
        }

        tab->entries = std::move(snapshot);
        tab->stale = false;
        if (tab == m_active) List().Opacity(1.0);
        if (complete)
        {
            tab->loaded = true;
            if (tab->busy_timer) tab->busy_timer.Stop();
        }
        // Spinner off when done; the big "Loading…" goes away as soon as anything is on screen.
        SetBusy(*tab, tab->busy && !complete);
        if (!tab->first_shown)
        {
            tab->first_shown = true;
            Log(L"first\t%s\tfirst_ms=%.1f\n", tab->path.c_str(), ms(clock::now() - tab->load_start));
        }
        if (tab != m_active)
        {
            return; // otherwise shown when the tab is selected
        }

        m_source->Reset(VisibleEntries(*tab), tab->path);
        ShowMessage(complete && tab->entries->empty() && tab->error == 0 ? L"This folder is empty." : L"");
        UpdateCounts();
        if (complete && !tab->select_after_load.empty())
        {
            SelectByName(tab->select_after_load);
            tab->select_after_load.clear();
        }
        // Keyboard focus belongs in the list after a navigation (type-ahead, arrows, Enter).
        if (complete && !TypingInBox()) FocusList();
    }

    void MainWindow::ShowActiveTab()
    {
        auto& tab = *m_active;
        ApplyPaneTemplate(P(), false); // this tab's folder may have another view than the last one shown here
        FilterBox().Text(tab.search.empty() ? tab.filter : tab.search);
        SubfoldersToggle().IsChecked(!tab.search.empty() && !tab.contents);
        ContentsToggle().IsChecked(!tab.search.empty() && tab.contents);
        m_source->SetShowExtensions(m_showExtensions);
        m_source->Reset(VisibleEntries(tab), tab.path);
        UpdateHeader();
        UpdateSortArrows();
        UpdateCounts();
        TimingText().Text(tab.timing);
        List().Opacity(tab.stale ? 0.4 : 1.0);
        SetBusy(tab, tab.busy); // refresh the "Loading…" panel for this tab
        UpdateViewControls();
        if (tab.error != 0) ShowMessage(error_text(tab.error));
        else ShowMessage(tab.loaded && tab.entries && tab.entries->empty() ? L"This folder is empty." : L"");

        // Restore the scroll position once the list has laid out the new rows.
        if (tab.first_visible > 0)
        {
            m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low,
                                    [weak = get_weak(), t = m_active, index = tab.first_visible]() {
                                        auto self = weak.get();
                                        if (!self || self->m_active != t) return;
                                        if (static_cast<std::uint32_t>(index) < self->m_source->Size())
                                        {
                                            self->List().ScrollIntoView(self->m_source->GetAt(static_cast<std::uint32_t>(index)),
                                                                            ScrollIntoViewAlignment::Leading);
                                        }
                                    });
        }
        // Focus the list after the tab strip has finished its own focus handling, so keys like
        // Backspace and Enter work right after Ctrl+Tab / Ctrl+1..9 or a click on a tab.
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
            if (auto self = weak.get(); self && !self->TypingInBox())
                self->FocusList();
        });
    }

    fire_and_forget MainWindow::ResortAsync(TabPtr tab)
    {
        auto weak = get_weak();
        auto dispatcher = m_dispatcher;
        const auto order = tab->sort;
        const auto generation = tab->generation;
        auto current = tab->entries;
        if (!current) co_return;
        const auto start = clock::now();

        co_await resume_background();
        auto sorted = std::make_shared<app::EntryList>(*current);
        core::sort_entries(*sorted, order);
        const auto done = clock::now();

        co_await wil::resume_foreground(dispatcher);
        auto self = weak.get();
        if (!self || tab->generation != generation) co_return;
        self->PublishSnapshot(tab, sorted, tab->loaded);
        tab->timing = tab->free_text;
        if (auto* pane = self->PaneShowing(*tab)) pane->TimingText.Text(tab->timing);
        self->Log(L"sort\titems=%zu\tsort_ms=%.1f\ttotal_ms=%.1f\n", sorted->size(), ms(done - start),
                  ms(clock::now() - start));
    }

    // ---- folder sizes ---------------------------------------------------------------------------

    namespace
    {
        bool wants_folder_sizes(TabState const& tab)
        {
            return tab.search.empty() && app::folder_sizes::Measurable(tab.path);
        }
    }

    app::EntrySnapshot MainWindow::WithKnownSizes(TabState const& tab, app::EntrySnapshot snapshot) const
    {
        if (!m_folderSizes || !snapshot || !wants_folder_sizes(tab)) return snapshot;
        std::shared_ptr<app::EntryList> updated;
        for (std::size_t i = 0; i < snapshot->size(); ++i)
        {
            auto const& entry = (*snapshot)[i];
            if (!entry.is_directory() || entry.sized) continue;
            auto known = app::folder_sizes::Cached(join(tab.path, entry.name));
            if (!known) continue;
            if (!updated) updated = std::make_shared<app::EntryList>(*snapshot);
            (*updated)[i].size = known->size.bytes;
            (*updated)[i].sized = true;
        }
        return updated ? updated : snapshot;
    }

    void MainWindow::StartFolderSizes(TabPtr const& tab)
    {
        tab->sizes_stop.request_stop();
        if (!m_folderSizes || !tab->entries || !wants_folder_sizes(*tab)) return;
        // Folders not measured lately, in the order they are listed (what is on screen first).
        std::vector<std::wstring> paths;
        for (auto const& entry : *tab->entries)
        {
            if (!entry.is_directory()) continue;
            auto path = join(tab->path, entry.name);
            if (auto known = app::folder_sizes::Cached(path); known && app::folder_sizes::Fresh(*known)) continue;
            paths.push_back(std::move(path));
        }
        if (paths.empty()) return;
        tab->sizes_stop = std::stop_source{};
        app::folder_sizes::Measure(std::move(paths), tab->sizes_stop.get_token(),
                                   [weak = get_weak(), dispatcher = m_dispatcher, weak_tab = std::weak_ptr<TabState>(tab),
                                    generation = tab->generation](app::folder_sizes::Results results, bool done) {
                                       dispatcher.TryEnqueue([weak, weak_tab, generation, results = std::move(results), done]() {
                                           auto self = weak.get();
                                           auto tab = weak_tab.lock();
                                           if (self && tab) self->ApplyFolderSizes(tab, generation, results, done);
                                       });
                                   });
    }

    void MainWindow::ApplyFolderSizes(TabPtr const& tab, std::uint64_t generation,
                                      std::vector<std::pair<std::wstring, core::FolderSize>> const& results, bool done)
    {
        if (!tab->entries || tab->path.empty()) return;
        // Results are keyed by name: they still apply after a live update of the same folder,
        // but not after going elsewhere (the paths no longer match).
        std::unordered_map<std::wstring, std::uint64_t> by_name;
        const auto prefix = join(tab->path, L"");
        for (auto const& [path, size] : results)
        {
            if (path.size() <= prefix.size() || ::CompareStringOrdinal(path.c_str(), static_cast<int>(prefix.size()), prefix.c_str(),
                                                                       static_cast<int>(prefix.size()), TRUE) != CSTR_EQUAL)
                continue;
            std::wstring name = path.substr(prefix.size());
            ::CharUpperBuffW(name.data(), static_cast<DWORD>(name.size()));
            by_name[std::move(name)] = size.bytes;
        }
        if (!by_name.empty())
        {
            auto updated = std::make_shared<app::EntryList>(*tab->entries);
            for (auto& entry : *updated)
            {
                if (!entry.is_directory()) continue;
                std::wstring key = entry.name;
                ::CharUpperBuffW(key.data(), static_cast<DWORD>(key.size()));
                if (auto it = by_name.find(key); it != by_name.end())
                {
                    entry.size = it->second;
                    entry.sized = true;
                }
            }
            tab->entries = updated; // the filter cache follows (it compares this pointer)
            if (auto* pane = PaneShowing(*tab))
            {
                pane->source->ApplyFolderSizes(by_name);
                WithPane(*pane, [&]() { UpdateCounts(); }); // selection size; the details panel follows
            }
        }
        // Sorted by size: put the folders in their place once all are measured.
        if (done && tab->sort.key == core::SortKey::Size && tab->generation == generation) ResortAsync(tab);
    }

    void MainWindow::SetSort(core::SortKey key)
    {
        if (!m_active) return;
        auto& sort = m_active->sort;
        if (sort.key == key) sort.ascending = !sort.ascending;
        else
        {
            sort.key = key;
            // Newest / largest first is what people want when they switch to these columns.
            sort.ascending = key == core::SortKey::Name || key == core::SortKey::Type;
        }
        UpdateSortArrows();
        ResortAsync(m_active);
        RememberFolderView();
        SaveSession();
    }

    void MainWindow::UpdateSortArrows()
    {
        if (!m_active) return;
        auto const& sort = m_active->sort;
        auto text = app_resource<Media::Brush>(L"DoraTextBrush");
        auto muted = app_resource<Media::Brush>(L"DoraFaintBrush");
        const wchar_t* glyph = sort.ascending ? L"\uE70E" : L"\uE70D"; // ChevronUp / ChevronDown
        const std::pair<FontIcon, core::SortKey> arrows[]{
            { NameArrow(), core::SortKey::Name },
            { ModifiedArrow(), core::SortKey::Modified },
            { SizeArrow(), core::SortKey::Size },
            { CreatedArrow(), core::SortKey::Created },
            { TypeArrow(), core::SortKey::Type },
            { AttributesArrow(), core::SortKey::Attributes },
        };
        const std::pair<Button, core::SortKey> headers[]{
            { NameHeader(), core::SortKey::Name },
            { ModifiedHeader(), core::SortKey::Modified },
            { SizeHeader(), core::SortKey::Size },
            { CreatedHeader(), core::SortKey::Created },
            { TypeHeader(), core::SortKey::Type },
            { ExtensionHeader(), core::SortKey::Type },
            { AttributesHeader(), core::SortKey::Attributes },
        };
        for (auto const& [arrow, key] : arrows)
        {
            arrow.Visibility(key == sort.key ? Visibility::Visible : Visibility::Collapsed);
            arrow.Glyph(glyph);
        }
        for (auto const& [header, key] : headers) header.Foreground(key == sort.key ? text : muted);
    }

    void MainWindow::UpdateHeader()
    {
        if (!m_active) return;
        auto const& path = m_active->path;
        BackButton().IsEnabled(!m_active->back.empty());
        ForwardButton().IsEnabled(!m_active->forward.empty());

        // Split into (label, path) segments. "D:\Projects\harbor" -> D:, Projects, harbor.
        std::vector<std::pair<std::wstring, std::wstring>> segments;
        std::size_t pos = 0;
        if (path.starts_with(L"\\\\"))
        {
            const auto server_end = path.find(L'\\', 2);
            const auto share_end = server_end == std::wstring::npos ? std::wstring::npos : path.find(L'\\', server_end + 1);
            const auto prefix = path.substr(0, share_end);
            segments.emplace_back(prefix.substr(2), prefix);
            pos = share_end == std::wstring::npos ? path.size() : share_end + 1;
        }
        else if (path.size() >= 2 && path[1] == L':')
        {
            segments.emplace_back(path.substr(0, 2), path.substr(0, 2) + L"\\");
            pos = 3;
        }
        while (pos < path.size())
        {
            auto next = path.find(L'\\', pos);
            if (next == std::wstring::npos) next = path.size();
            const auto part = path.substr(pos, next - pos);
            if (!part.empty()) segments.emplace_back(part, path.substr(0, next));
            pos = next + 1;
        }
        if (app::places::is_virtual(path))
        {
            segments.clear();
            segments.emplace_back(app::places::title_of(path), path);
        }
        if (segments.empty()) segments.emplace_back(path, path);
        ModifiedHeaderText().Text(app::places::kind_of(path) == app::places::Kind::RecycleBin ? L"Deleted" : L"Modified");

        if (!m_scoped) Title(segments.back().first + L" - Dora");

        auto crumbs = Breadcrumb().Children();
        crumbs.Clear();
        auto faint = app_resource<Media::Brush>(L"DoraFaintBrush");
        auto divider = app_resource<Media::Brush>(L"DoraDividerBrush");

        // Show at most the last three ancestors (one in a narrow split, none in a very narrow one,
        // so the folder's own name always fits); the full path is one Ctrl+L away.
        const double card_width = P().Card.ActualWidth();
        const std::size_t ancestors = card_width > 0 && card_width < 560 ? 0 : P().narrow ? 1 : 3;
        const std::size_t first = segments.size() > ancestors + 1 ? segments.size() - ancestors - 1 : 0;
        if (first > 0)
        {
            TextBlock more;
            more.Text(L"…  /");
            more.FontSize(15);
            more.Foreground(divider);
            more.VerticalAlignment(VerticalAlignment::Center);
            crumbs.Append(more);
        }
        for (std::size_t i = first; i + 1 < segments.size(); ++i)
        {
            TextBlock label;
            label.Text(segments[i].first);
            label.FontSize(15);
            Button button;
            button.Style(app_resource<Style>(L"DoraQuietButton"));
            button.Foreground(faint);
            button.Padding(ThicknessHelper::FromLengths(6, 0, 6, 0));
            button.Content(label);
            const std::wstring target = segments[i].second;
            const std::wstring child = segments[i + 1].first;
            button.Click([this, target, child](auto&&, auto&&) { Navigate(target, true, child); });
            AttachDropTarget(button, [target]() { return target; }); // drop on a parent folder
            crumbs.Append(button);

            TextBlock slash;
            slash.Text(L"/");
            slash.FontSize(15);
            slash.Foreground(divider);
            slash.VerticalAlignment(VerticalAlignment::Center);
            crumbs.Append(slash);
        }

        TextBlock heading;
        heading.Text(segments.back().first);
        heading.FontSize(22);
        heading.FontWeight(Microsoft::UI::Text::FontWeights::SemiBold());
        heading.Foreground(P().heading); // full strength in the active split, dimmed in the others
        heading.VerticalAlignment(VerticalAlignment::Center);
        heading.Margin(ThicknessHelper::FromLengths(6, 0, 0, 2));
        crumbs.Append(heading);
    }

    void MainWindow::UpdateCounts()
    {
        auto entries = m_source->Entries();
        std::size_t folders = 0;
        for (auto const& e : *entries) folders += e.is_directory() ? 1 : 0;
        const std::size_t files = entries->size() - folders;

        std::wstring text;
        if (folders) text += group_digits(folders) + (folders == 1 ? L" folder" : L" folders");
        if (folders && files) text += L", ";
        if (files) text += group_digits(files) + (files == 1 ? L" file" : L" files");
        CountText().Text(text);

        std::size_t selected = 0;
        std::size_t selected_files = 0;
        std::uint64_t bytes = 0;
        for (auto const& range : List().SelectedRanges())
        {
            for (auto i = range.FirstIndex(); i <= range.LastIndex(); ++i)
            {
                if (auto e = m_source->EntryAt(static_cast<std::uint32_t>(i)))
                {
                    ++selected;
                    if (!e->is_directory() || e->sized) // folders count once their size is measured
                    {
                        ++selected_files;
                        bytes += e->size;
                    }
                }
            }
        }
        // Only sizes that are known: files, and folders once measured.
        std::wstring selection;
        if (selected) selection = group_digits(selected) + L" selected";
        if (selected_files) selection += L" · " + core::format_size(bytes);
        SelectionText().Text(selection);
        ScheduleDetails(P()); // the details panel follows the selection
    }

    void MainWindow::ShowMessage(std::wstring const& text)
    {
        ListMessage().Text(text);
        ListMessage().Visibility(text.empty() ? Visibility::Collapsed : Visibility::Visible);
    }

    void MainWindow::SelectByName(std::wstring const& name)
    {
        auto entries = m_source->Entries();
        for (std::uint32_t i = 0; i < entries->size(); ++i)
        {
            if (same_path((*entries)[i].name, name))
            {
                List().SelectedIndex(static_cast<std::int32_t>(i));
                List().ScrollIntoView(m_source->GetAt(i));
                return;
            }
        }
    }

    std::int32_t MainWindow::FirstVisibleIndex()
    {
        if (auto panel = List().ItemsPanelRoot().try_as<ItemsStackPanel>()) return panel.FirstVisibleIndex();
        if (auto grid = List().ItemsPanelRoot().try_as<ItemsWrapGrid>()) return grid.FirstVisibleIndex();
        return 0;
    }

    void MainWindow::OpenSelected()
    {
        std::vector<core::FileEntry const*> picked;
        for (auto const& range : List().SelectedRanges())
        {
            for (auto i = range.FirstIndex(); i <= range.LastIndex() && picked.size() < 16; ++i)
            {
                if (auto e = m_source->EntryAt(static_cast<std::uint32_t>(i))) picked.push_back(e);
            }
        }
        if (picked.empty() || !m_active) return;

        if (InPlace())
        {
            // Drives, computers, shares open in Dora; Recycle Bin items show their properties;
            // other things (media servers...) are opened by Windows.
            const bool bin = app::places::kind_of(m_active->path) == app::places::Kind::RecycleBin;
            std::vector<app::shell::IdList> others;
            for (auto const* e : picked)
            {
                auto place = m_source->PlaceItemOf(*e);
                if (!place) continue;
                if (!bin && !place->target.empty())
                {
                    if (picked.size() == 1) Navigate(place->target);
                    else AddTab(place->target, m_active->sort, false);
                }
                else others.push_back(place->id);
            }
            if (!others.empty()) app::shell::InvokeVerbOnIds(m_hwnd, std::move(others), bin ? "properties" : "open");
            return;
        }

        if (picked.size() == 1 && picked.front()->is_directory())
        {
            Navigate(join(m_active->path, picked.front()->name));
            return;
        }
        // Several items: files open in their apps, folders open in new tabs (this tab stays put).
        const auto folder = m_active->path;
        const auto sort = m_active->sort;
        for (auto const* e : picked)
        {
            if (e->is_directory()) continue;
            const std::wstring full = join(m_active->path, e->name);
            SHELLEXECUTEINFOW info{ sizeof(info) };
            info.fMask = SEE_MASK_ASYNCOK | SEE_MASK_FLAG_NO_UI;
            info.lpVerb = nullptr; // default verb
            info.lpFile = full.c_str();
            info.nShow = SW_SHOWNORMAL;
            ::ShellExecuteExW(&info);
        }
        std::vector<std::wstring> folders;
        for (auto const* e : picked)
        {
            if (e->is_directory()) folders.push_back(join(folder, e->name));
        }
        for (auto const& path : folders) AddTab(path, sort, false);
    }

    void MainWindow::GoBack()
    {
        if (!m_active || m_active->back.empty()) return;
        auto& tab = *m_active;
        const auto from = tab.path;
        tab.forward.push_back(from);
        auto target = std::move(tab.back.back());
        tab.back.pop_back();
        // Coming back out of a subfolder: select it, as Explorer does.
        auto select = same_path(parent_of(from), target) ? leaf_name(from) : std::wstring{};
        Navigate(std::move(target), false, std::move(select));
    }

    void MainWindow::GoForward()
    {
        if (!m_active || m_active->forward.empty()) return;
        auto& tab = *m_active;
        tab.back.push_back(tab.path);
        auto target = std::move(tab.forward.back());
        tab.forward.pop_back();
        Navigate(std::move(target), false);
    }

    void MainWindow::GoUp()
    {
        if (!m_active) return;
        const auto from = m_active->path;
        using app::places::Kind;
        const auto kind = app::places::kind_of(from);
        if (kind == Kind::Server)
        {
            Navigate(app::places::network);
            return;
        }
        if (kind != Kind::None) return; // This PC, Recycle Bin, Network: already at the top
        const auto parent = parent_of(from);
        if (!same_path(parent, from)) Navigate(parent, true, leaf_name(from));
        else if (from.starts_with(L"\\"))
        {
            // \\server\share -> \\server (its shares)
            const auto slash = from.find(L'\\', 2);
            if (slash != std::wstring::npos) Navigate(from.substr(0, slash), true, from.substr(slash + 1));
        }
        else Navigate(app::places::this_pc, true, from.substr(0, 2)); // a drive -> This PC
    }

    void MainWindow::ShowPathBox()
    {
        if (!m_active) return;
        Breadcrumb().Visibility(Visibility::Collapsed);
        PathArea().Background(Media::SolidColorBrush{ Microsoft::UI::Colors::Transparent() });
        PathBox().Visibility(Visibility::Visible);
        PathBox().Text(m_active->path);
        PathBox().ItemsSource(nullptr);
        m_folderCache = std::make_shared<FolderCache>();
        PathBox().Focus(FocusState::Programmatic);
        // Select the whole path so typing replaces it (the TextBox lives inside the AutoSuggestBox).
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
            auto self = weak.get();
            if (!self) return;
            std::vector<DependencyObject> stack{ self->PathBox() };
            while (!stack.empty())
            {
                auto node = stack.back();
                stack.pop_back();
                if (auto box = node.try_as<TextBox>())
                {
                    // The first time the box is shown its template is only now applied, so the
                    // Focus() above found nothing to focus: focus the text field itself.
                    if (self->PathBox().Visibility() == Visibility::Visible) box.Focus(FocusState::Keyboard);
                    box.SelectAll();
                    return;
                }
                const auto count = Media::VisualTreeHelper::GetChildrenCount(node);
                for (std::int32_t i = 0; i < count; ++i) stack.push_back(Media::VisualTreeHelper::GetChild(node, i));
            }
        });
    }

    void MainWindow::HidePathBox()
    {
        PathBox().Visibility(Visibility::Collapsed);
        Breadcrumb().Visibility(Visibility::Visible);
    }

    void MainWindow::Log(wchar_t const* format, ...)
    {
        wchar_t line[2048];
        va_list args;
        va_start(args, format);
        std::vswprintf(line, std::size(line), format, args);
        va_end(args);
        app::diag::Trace(line); // ETW (provider "Dora"), see Diagnostics.h
        if (!m_log) return;
        std::fputws(line, m_log);
        std::fflush(m_log);
    }

    // ---- event handlers -----------------------------------------------------------------------

    void MainWindow::OnBackClick(IInspectable const&, RoutedEventArgs const&) { GoBack(); }
    void MainWindow::OnForwardClick(IInspectable const&, RoutedEventArgs const&) { GoForward(); }

    void MainWindow::OnNameHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Name); }
    void MainWindow::OnModifiedHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Modified); }
    void MainWindow::OnSizeHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Size); }
    void MainWindow::OnCreatedHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Created); }
    void MainWindow::OnTypeHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Type); }
    void MainWindow::OnAttributesHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Attributes); }

    void MainWindow::OnFileListDoubleTapped(IInspectable const&, DoubleTappedRoutedEventArgs const&) { OpenSelected(); }

    void MainWindow::OnFileListKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        m_quietCursor = false; // the keyboard is in use: show where the cursor is
        switch (args.Key())
        {
        case Windows::System::VirtualKey::Enter:
            if (::GetKeyState(VK_MENU) < 0) break; // Alt+Enter is "Open with" (keyboard accelerator)
            OpenSelected();
            args.Handled(true);
            break;
        case Windows::System::VirtualKey::Back: // Backspace goes up a folder (decided in docs/MVP.md)
            GoUp();
            args.Handled(true);
            break;
        case Windows::System::VirtualKey::Left:
        case Windows::System::VirtualKey::Right:
        {
            // Plain arrows only: Alt/Ctrl/Shift+arrow keep their own meanings. In icon views the
            // arrows move between tiles (Backspace / Alt+Up go up).
            if (ViewMode() != view_details) break;
            if (::GetKeyState(VK_SHIFT) < 0 || ::GetKeyState(VK_CONTROL) < 0 || ::GetKeyState(VK_MENU) < 0) break;
            if (args.Key() == Windows::System::VirtualKey::Left)
            {
                GoUp(); // to the parent, with the folder we came from selected
            }
            else
            {
                const auto picked = SelectedEntries();
                if (picked.size() == 1 && picked.front().is_directory()) Navigate(join(m_active->path, picked.front().name));
            }
            args.Handled(true);
            break;
        }
        default: break;
        }
    }

    void MainWindow::OnFileListSelectionChanged(IInspectable const& sender, SelectionChangedEventArgs const& args)
    {
        // A split that is not active (its rows were replaced): update its footer, not the active one's.
        if (auto* pane = PaneOfElement(sender); pane && pane->id != m_pane && !m_scoped)
        {
            WithPane(*pane, [&]() { OnFileListSelectionChanged(sender, args); });
            return;
        }
        UpdateCounts();
        UpdateChecks();
        // After the list has applied the new selection state to the focused row.
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
            if (auto self = weak.get()) self->UpdateFocusVisual();
        });
    }

    void MainWindow::OnFileListContextRequested(UIElement const&, ContextRequestedEventArgs const& args)
    {
        args.Handled(true);
        if (!m_active || !m_hwnd) return;

        auto is_selected = [this](std::int32_t index) {
            for (auto const& range : List().SelectedRanges())
            {
                if (index >= range.FirstIndex() && index <= range.LastIndex()) return true;
            }
            return false;
        };

        // Which row was clicked (if any)?
        std::int32_t index = -1;
        for (auto node = args.OriginalSource().try_as<DependencyObject>(); node; node = Media::VisualTreeHelper::GetParent(node))
        {
            if (auto container = node.try_as<ListViewItem>())
            {
                index = List().IndexFromContainer(container);
                break;
            }
            if (node == List()) break;
        }

        Windows::Foundation::Point where{};
        const bool by_mouse = args.TryGetPosition(Root(), where);
        POINT screen{};
        if (by_mouse)
        {
            // Explorer behaviour: right-clicking an unselected row selects just it; right-clicking
            // empty space clears the selection and shows the folder's own menu.
            if (index >= 0 && !is_selected(index)) List().SelectedIndex(index);
            if (index < 0) List().SelectedIndex(-1);
            ::GetCursorPos(&screen);
        }
        else
        {
            // Shift+F10 / Menu key: open at the first selected row (or the list's corner).
            UIElement anchor = List();
            for (auto const& range : List().SelectedRanges())
            {
                if (auto c = List().ContainerFromIndex(range.FirstIndex()).try_as<UIElement>()) anchor = c;
                break;
            }
            const auto p = anchor.TransformToVisual(Root()).TransformPoint({ 24, 24 });
            const double scale = Root().XamlRoot().RasterizationScale();
            screen = { static_cast<LONG>(p.X * scale), static_cast<LONG>(p.Y * scale) };
            ::ClientToScreen(m_hwnd, &screen);
        }

        // Shift+right-click goes straight to the full Windows menu (the "extended" menu power
        // users expect); everything else gets Dora's own short menu.
        if (::GetKeyState(VK_SHIFT) < 0)
        {
            ShowClassicMenu(screen, index >= 0 || !by_mouse);
            return;
        }

        Windows::Foundation::Point at{};
        if (by_mouse)
        {
            args.TryGetPosition(List(), at);
            // A few pixels off the pointer: right on the menu's edge, Windows shows a resize cursor.
            at.X += 3;
            at.Y += 3;
            ShowDoraMenu(screen, at);
        }
        else
        {
            ShowDoraMenuAtSelection();
        }
    }

    void MainWindow::ShowDoraMenu(POINT screen, Windows::Foundation::Point list_point)
    {
        const auto picked = SelectedEntries();
        auto menu = picked.empty() ? BuildBackgroundMenu() : BuildItemMenu(picked);
        // Remember where the menu opened: "Classic context menu" reopens Windows' menu right there.
        menu.Items().Append(MenuFlyoutSeparator{});
        MenuFlyoutItem classic;
        classic.Text(L"Classic context menu");
        classic.KeyboardAcceleratorTextOverride(L"Shift+F10");
        {
            FontIcon icon;
            icon.Glyph(L"\uE8FD"); // a list: the long Windows menu
            icon.Foreground(dora_brush(L"DoraMutedBrush"));
            classic.Icon(icon);
        }
        classic.Click([weak = get_weak(), screen, for_selection = !picked.empty()](auto&&, auto&&) {
            if (auto self = weak.get()) self->ShowClassicMenu(screen, for_selection);
        });
        menu.Items().Append(classic);

        Primitives::FlyoutShowOptions options;
        options.Position(list_point);
        options.ShowMode(Primitives::FlyoutShowMode::Standard);
        menu.ShowAt(List(), options);
    }

    void MainWindow::ShowDoraMenuAtSelection()
    {
        // Keyboard: open at the first selected row (or the list's corner).
        UIElement anchor = List();
        for (auto const& range : List().SelectedRanges())
        {
            if (auto c = List().ContainerFromIndex(range.FirstIndex()).try_as<UIElement>()) anchor = c;
            break;
        }
        const auto p = anchor.TransformToVisual(Root()).TransformPoint({ 48, 24 });
        const double scale = Root().XamlRoot().RasterizationScale();
        POINT screen{ static_cast<LONG>(p.X * scale), static_cast<LONG>(p.Y * scale) };
        ::ClientToScreen(m_hwnd, &screen);
        ShowDoraMenu(screen, anchor.TransformToVisual(List()).TransformPoint({ 48, 24 }));
    }

    // ---- address box: paths, fragments ("d de dor") and suggestions ----------------------------

    namespace
    {
        std::wstring clean_typed(std::wstring typed)
        {
            // Trim whitespace and surrounding quotes, as pasted from "Copy as path"; expand %VARS%.
            while (!typed.empty() && (typed.back() == L' ' || typed.back() == L'"')) typed.pop_back();
            while (!typed.empty() && (typed.front() == L' ' || typed.front() == L'"')) typed.erase(0, 1);
            wchar_t expanded[32768];
            if (::ExpandEnvironmentStringsW(typed.c_str(), expanded, static_cast<DWORD>(std::size(expanded)))) typed = expanded;
            return typed;
        }
    }

    void MainWindow::OnPathBoxKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        // Esc closes the suggestions first, then the box.
        if (args.Key() == Windows::System::VirtualKey::Escape && !PathBox().IsSuggestionListOpen())
        {
            HidePathBox();
            FocusList();
            args.Handled(true);
        }
    }

    void MainWindow::OnPathTextChanged(AutoSuggestBox const& sender, AutoSuggestBoxTextChangedEventArgs const& args)
    {
        if (args.Reason() != AutoSuggestionBoxTextChangeReason::UserInput) return;
        SuggestPathsAsync(std::wstring{ sender.Text() }, false);
    }

    void MainWindow::OnPathQuerySubmitted(AutoSuggestBox const&, AutoSuggestBoxQuerySubmittedEventArgs const& args)
    {
        if (auto chosen = args.ChosenSuggestion())
        {
            Navigate(std::wstring{ unbox_value<hstring>(chosen) });
            FocusList();
            return;
        }
        const auto typed = clean_typed(std::wstring{ args.QueryText() });
        if (typed.empty())
        {
            ::MessageBeep(MB_ICONWARNING);
            return;
        }
        if (core::looks_like_path(typed) || typed.starts_with(L"::") ||
            (typed.size() > 6 && ::CompareStringOrdinal(typed.c_str(), 6, L"shell:", 6, TRUE) == CSTR_EQUAL))
        {
            // No existence check here: on an unreachable network path it would block the UI thread
            // for many seconds. The background load reports "doesn't exist" / "isn't answering".
            Navigate(typed);
            FocusList();
            return;
        }
        // Fragments ("d de dor"): go straight to the best match.
        SuggestPathsAsync(typed, true);
    }

    fire_and_forget MainWindow::SuggestPathsAsync(std::wstring text, bool navigate_to_best)
    {
        auto weak = get_weak();
        const auto generation = ++m_suggestGeneration;
        m_suggestStop.request_stop();
        m_suggestStop = std::stop_source{};
        const auto stop = m_suggestStop.get_token();
        auto cache = m_folderCache;
        const std::wstring current = m_active ? m_active->path : std::wstring{};
        text = clean_typed(std::move(text));

        // Typing fast: only search once the person pauses briefly.
        if (!navigate_to_best) co_await winrt::resume_after(std::chrono::milliseconds(90));
        co_await resume_background();
        if (stop.stop_requested()) co_return;

        // Start points for words without a drive letter: this folder, then the local drives.
        std::vector<std::wstring> starts;
        if (!current.empty()) starts.push_back(current);
        wchar_t drives[512]{};
        if (::GetLogicalDriveStringsW(static_cast<DWORD>(std::size(drives)), drives))
        {
            for (wchar_t const* root = drives; *root; root += std::wcslen(root) + 1)
            {
                if (::GetDriveTypeW(root) == DRIVE_FIXED) starts.emplace_back(root);
            }
        }

        // Folder listings are cached while the box is open (typing re-asks for the same folders).
        auto list_folders = [cache, &stop](std::wstring const& folder) {
            {
                std::lock_guard lock(cache->mutex);
                if (auto it = cache->folders.find(folder); it != cache->folders.end()) return it->second;
            }
            // Runs in the background and stops when the person types on, so a slow (network)
            // folder only delays its own suggestions.
            std::vector<std::wstring> names;
            core::enumerate_directory(folder, {}, stop, [&](std::span<const core::FileEntry> batch) {
                for (auto const& e : batch)
                {
                    if (e.is_directory() && names.size() < 5000) names.push_back(e.name);
                }
            });
            std::lock_guard lock(cache->mutex);
            cache->folders[folder] = names;
            return names;
        };

        auto results = core::suggest_paths(text, starts, list_folders, stop, 10);

        co_await wil::resume_foreground(m_dispatcher);
        auto self = weak.get();
        if (!self || self->m_suggestGeneration != generation) co_return;

        if (navigate_to_best)
        {
            if (results.empty()) ::MessageBeep(MB_ICONWARNING);
            else
            {
                self->Navigate(results.front().path);
                self->FocusList();
            }
            co_return;
        }
        auto items = winrt::single_threaded_observable_vector<IInspectable>();
        for (auto const& r : results) items.Append(box_value(r.path));
        self->PathBox().ItemsSource(items);
        self->PathBox().IsSuggestionListOpen(!results.empty());
    }

    void MainWindow::OnPathBoxLostFocus(IInspectable const&, RoutedEventArgs const&)
    {
        // Clicking a suggestion briefly moves focus into the suggestion list: check a moment later.
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
            auto self = weak.get();
            if (!self || self->PathBox().Visibility() == Visibility::Collapsed) return;
            auto focused = Input::FocusManager::GetFocusedElement(self->PathBox().XamlRoot()).try_as<DependencyObject>();
            for (auto node = focused; node; node = Media::VisualTreeHelper::GetParent(node))
            {
                if (node == self->PathBox()) return;
            }
            if (!self->PathBox().IsSuggestionListOpen()) self->HidePathBox();
        });
    }

    void MainWindow::OnPathAreaTapped(IInspectable const&, TappedRoutedEventArgs const& args)
    {
        if (PathBox().Visibility() == Visibility::Visible) return;
        // A click on a folder name in the breadcrumb navigates (the button handles it); a click
        // anywhere else in the area means "let me type".
        for (auto node = args.OriginalSource().try_as<DependencyObject>(); node && node != PathArea();
             node = Media::VisualTreeHelper::GetParent(node))
        {
            if (node.try_as<Button>()) return;
        }
        ShowPathBox();
        args.Handled(true);
    }

    void MainWindow::OnPathAreaPointerEntered(IInspectable const&, PointerRoutedEventArgs const&)
    {
        if (PathBox().Visibility() == Visibility::Collapsed) PathArea().Background(app_resource<Media::Brush>(L"DoraActiveBrush"));
    }

    void MainWindow::OnPathAreaPointerExited(IInspectable const&, PointerRoutedEventArgs const&)
    {
        PathArea().Background(Media::SolidColorBrush{ Microsoft::UI::Colors::Transparent() });
    }

    void MainWindow::OnAddTabClick(TabView const&, IInspectable const&)
    {
        AddTab(known_folder(FOLDERID_Profile), {}, true);
    }

    void MainWindow::OnTabCloseRequested(TabView const&, TabViewTabCloseRequestedEventArgs const& args)
    {
        CloseTab(TabFor(args.Tab()));
    }

    void MainWindow::OnTabSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
        if (auto tab = TabFor(Tabs().SelectedItem())) ActivateTab(tab);
    }


    void MainWindow::OnTabItemsChanged(TabView const&, Windows::Foundation::Collections::IVectorChangedEventArgs const&)
    {
        SaveSession(); // order changed (drag to reorder), or a tab was added/removed
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
            if (auto self = weak.get()) self->UpdateCaptionRegions(); // the empty strip after the tabs moved
        });
    }

    void MainWindow::OnBackAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        GoBack();
        args.Handled(true);
    }

    void MainWindow::OnForwardAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        // In the list with something selected, Alt+Right opens the item menu (feedback.md);
        // anywhere else it stays Forward (mouse button 5 is Forward too).
        auto focused = Input::FocusManager::GetFocusedElement(List().XamlRoot()).try_as<DependencyObject>();
        bool in_list = false;
        for (auto node = focused; node; node = Media::VisualTreeHelper::GetParent(node))
        {
            if (node == List())
            {
                in_list = true;
                break;
            }
        }
        if (in_list && List().SelectedRanges().Size() > 0)
        {
            ShowDoraMenuAtSelection();
            args.Handled(true);
            return;
        }
        GoForward();
        args.Handled(true);
    }

    void MainWindow::OnUpAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        GoUp();
        args.Handled(true);
    }

    void MainWindow::OnRefreshAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        if (m_active) StartLoad(m_active);
        args.Handled(true);
    }

    void MainWindow::OnEditPathAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        ShowPathBox();
        args.Handled(true);
    }

    void MainWindow::OnNewTabAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        AddTab(known_folder(FOLDERID_Profile), {}, true);
        args.Handled(true);
    }

    void MainWindow::OnCloseTabAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        CloseTab(m_active);
        args.Handled(true);
    }

    void MainWindow::OnReopenTabAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        ReopenClosedTab();
        args.Handled(true);
    }

    void MainWindow::OnNextTabAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        const auto count = static_cast<std::int32_t>(Tabs().TabItems().Size());
        if (count > 0) SelectTabAt((Tabs().SelectedIndex() + 1) % count);
        args.Handled(true);
    }

    void MainWindow::OnPreviousTabAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        const auto count = static_cast<std::int32_t>(Tabs().TabItems().Size());
        if (count > 0) SelectTabAt((Tabs().SelectedIndex() - 1 + count) % count);
        args.Handled(true);
    }

    void MainWindow::OnTabNumberAccelerator(Accelerator const& sender, AcceleratorArgs const& args)
    {
        const auto key = static_cast<std::int32_t>(sender.Key()) - static_cast<std::int32_t>(Windows::System::VirtualKey::Number1);
        // Ctrl+1..8 pick that tab; Ctrl+9 is always the last one (browser convention).
        SelectTabAt(key >= 8 ? static_cast<std::int32_t>(Tabs().TabItems().Size()) - 1 : key);
        args.Handled(true);
    }

    // ---- selection, menus and file actions ----------------------------------------------------

    std::vector<core::FileEntry> MainWindow::SelectedEntries()
    {
        std::vector<core::FileEntry> picked;
        for (auto const& range : List().SelectedRanges())
        {
            for (auto i = range.FirstIndex(); i <= range.LastIndex(); ++i)
            {
                if (auto e = m_source->EntryAt(static_cast<std::uint32_t>(i))) picked.push_back(*e);
            }
        }
        return picked;
    }

    std::vector<std::wstring> MainWindow::SelectedNames()
    {
        std::vector<std::wstring> names;
        for (auto const& e : SelectedEntries()) names.push_back(e.name);
        return names;
    }

    void MainWindow::UpdateChecks()
    {
        // Checkmarks only make sense when more than one row is selected.
        std::vector<std::pair<std::int32_t, std::int32_t>> ranges;
        std::int64_t count = 0;
        for (auto const& range : List().SelectedRanges())
        {
            ranges.emplace_back(range.FirstIndex(), range.LastIndex());
            count += static_cast<std::int64_t>(range.Length());
        }
        if (count < 2) ranges.clear();
        m_source->SetCheckedRanges(std::move(ranges));
    }

    MenuFlyout MainWindow::BuildItemMenu(std::vector<core::FileEntry> const& picked)
    {
        if (InPlace()) return BuildPlaceItemMenu(picked);
        MenuFlyout menu;
        auto add = [&](IVector<MenuFlyoutItemBase> const& items, wchar_t const* text, wchar_t const* glyph, wchar_t const* keys,
                       std::function<void(MainWindow&)> action) {
            MenuFlyoutItem item;
            item.Text(text);
            if (glyph)
            {
                FontIcon icon;
                icon.Glyph(glyph);
                icon.Foreground(dora_brush(L"DoraMutedBrush")); // menu icons are quieter than labels
                item.Icon(icon);
            }
            if (keys) item.KeyboardAcceleratorTextOverride(keys);
            item.Click([weak = get_weak(), action](auto&&, auto&&) {
                if (auto self = weak.get()) action(*self);
            });
            items.Append(item);
        };
        auto items = menu.Items();
        const bool single = picked.size() == 1;
        const bool single_folder = single && picked.front().is_directory();
        const bool single_file = single && !picked.front().is_directory();
        const std::wstring first_path = join(m_active->path, picked.front().name);

        add(items, L"Open", L"\uE8E5", L"Enter", [](MainWindow& w) { w.OpenSelected(); });
        if (single_folder)
            add(items, L"Open in new tab", L"\uE8A7", nullptr, [first_path](MainWindow& w) { w.AddTab(first_path, w.m_active->sort, true); });
        if (single_file)
            add(items, L"Open with…", L"\uE7AC", KeysText(L"file.openWith").c_str(), [first_path](MainWindow& w) { app::shell::OpenWith(w.m_hwnd, first_path); });
        items.Append(MenuFlyoutSeparator{});
        add(items, L"Cut", L"\uE8C6", KeysText(L"file.cut").c_str(), [](MainWindow& w) { w.CopySelection(true); });
        add(items, L"Copy", L"\uE8C8", KeysText(L"file.copy").c_str(), [](MainWindow& w) { w.CopySelection(false); });
        add(items, L"Delete", L"\uE74D", KeysText(L"file.delete").c_str(), [](MainWindow& w) { w.DeleteSelection(false); });
        if (single)
            add(items, L"Rename", L"\uE8AC", KeysText(L"file.rename").c_str(), [](MainWindow& w) { w.BeginRename(w.List().SelectedIndex()); });
        else if (picked.size() > 1)
            add(items, L"Rename\u2026", L"\uE8AC", KeysText(L"file.rename").c_str(), [](MainWindow& w) { w.OpenBatchRename(); });
        items.Append(MenuFlyoutSeparator{});
        add(items, L"Copy path", L"\uE71B", KeysText(L"file.copyPath").c_str(), [](MainWindow& w) { w.CopyPaths(false); });
        if (single_folder)
        {
            if (IsPinned(first_path)) add(items, L"Unpin from sidebar", L"\uE77A", nullptr, [first_path](MainWindow& w) { w.SetPinned(first_path, false); });
            else add(items, L"Pin to sidebar", L"\uE718", nullptr, [first_path](MainWindow& w) { w.SetPinned(first_path, true); });
        }
        else if (std::all_of(picked.begin(), picked.end(), [](auto const& e) { return e.is_directory(); }))
        {
            std::vector<std::wstring> folders;
            for (auto const& e : picked) folders.push_back(join(m_active->path, e.name));
            add(items, L"Pin to sidebar", L"\uE718", nullptr, [folders](MainWindow& w) {
                for (auto const& f : folders) w.SetPinned(f, true);
            });
        }
        add(items, L"Properties", L"\uE946", nullptr, [](MainWindow& w) { w.ShowProperties(); });

        MenuFlyoutSubItem more;
        more.Text(L"More");
        add(more.Items(), L"Copy as \"path\"", nullptr, nullptr, [](MainWindow& w) { w.CopyPaths(true); });
        add(more.Items(), L"Create shortcut", nullptr, nullptr, [](MainWindow& w) {
            app::shell::InvokeVerb(w.m_hwnd, w.m_active->path, w.SelectedNames(), "link");
        });
        add(more.Items(), L"Delete permanently", nullptr, KeysText(L"file.deletePermanently").c_str(), [](MainWindow& w) { w.DeleteSelection(true); });
        if (single_file)
        {
            const auto ext = core::extension_of(picked.front().name);
            for (auto program : { L".exe", L".bat", L".cmd", L".msi", L".com" })
            {
                if (same_path(std::wstring{ ext }, program))
                {
                    add(more.Items(), L"Run as administrator", nullptr, nullptr,
                        [first_path](MainWindow& w) { app::shell::RunAsAdmin(w.m_hwnd, first_path); });
                    break;
                }
            }
        }
        if (single_folder)
            add(more.Items(), L"Open in Terminal", nullptr, nullptr, [first_path](MainWindow&) { app::shell::OpenTerminal(first_path); });
        items.Append(MenuFlyoutSeparator{});
        items.Append(more);
        return menu;
    }

    MenuFlyout MainWindow::BuildBackgroundMenu()
    {
        if (InPlace()) return BuildPlaceBackgroundMenu();
        MenuFlyout menu;
        auto add = [&](IVector<MenuFlyoutItemBase> const& items, wchar_t const* text, wchar_t const* glyph, wchar_t const* keys,
                       std::function<void(MainWindow&)> action, bool enabled = true) {
            MenuFlyoutItem item;
            item.Text(text);
            item.IsEnabled(enabled);
            if (glyph)
            {
                FontIcon icon;
                icon.Glyph(glyph);
                icon.Foreground(dora_brush(enabled ? L"DoraMutedBrush" : L"DoraDisabledBrush")); // menu icons are quieter than labels
                item.Icon(icon);
            }
            if (keys) item.KeyboardAcceleratorTextOverride(keys);
            item.Click([weak = get_weak(), action](auto&&, auto&&) {
                if (auto self = weak.get()) action(*self);
            });
            items.Append(item);
        };
        auto items = menu.Items();
        const auto folder = m_active->path;
        add(items, L"New folder", L"\uE8F4", KeysText(L"file.newFolder").c_str(), [](MainWindow& w) { w.CreateNewItem(true); });
        if (app::shell::CanPaste()) add(items, L"Paste", L"\uE77F", KeysText(L"file.paste").c_str(), [](MainWindow& w) { w.PasteHere(); });
        if (const auto undo = app::shell::NextUndo(); !undo.empty())
            add(items, undo.c_str(), L"\uE7A7", KeysText(L"file.undo").c_str(), [](MainWindow& w) { app::shell::Undo(w.m_hwnd); });
        if (const auto redo = app::shell::NextRedo(); !redo.empty())
            add(items, redo.c_str(), L"\uE7A6", KeysText(L"file.redo").c_str(), [](MainWindow& w) { app::shell::Redo(w.m_hwnd); });
        items.Append(MenuFlyoutSeparator{});
        add(items, L"Open in Terminal", L"\uE756", KeysText(L"folder.terminal").c_str(), [folder](MainWindow&) { app::shell::OpenTerminal(folder); });
        add(items, L"Copy path", L"\uE71B", nullptr, [folder](MainWindow&) {
            Windows::ApplicationModel::DataTransfer::DataPackage package;
            package.SetText(folder);
            Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
        });

        MenuFlyoutSubItem more;
        more.Text(L"More");
        add(more.Items(), L"New text document", nullptr, nullptr, [](MainWindow& w) { w.CreateNewItem(false); });
        if (!IsPinned(folder)) add(more.Items(), L"Pin this folder", nullptr, nullptr, [folder](MainWindow& w) { w.SetPinned(folder, true); });
        // Windows Terminal's other profiles (design system: Menu).
        if (const auto profiles = app::shell::TerminalProfiles(); profiles.size() > 1)
        {
            MenuFlyoutSubItem terminal;
            terminal.Text(L"Open in Terminal as");
            for (auto const& profile : profiles)
                add(terminal.Items(), profile.name.c_str(), nullptr, nullptr,
                    [folder, guid = profile.guid](MainWindow&) { app::shell::OpenTerminal(folder, guid); });
            more.Items().Append(terminal);
        }
        add(more.Items(), L"Properties", nullptr, nullptr, [folder](MainWindow& w) {
            // Properties of the folder itself: ask its parent for the "properties" verb.
            const auto parent = parent_of(folder);
            if (!same_path(parent, folder)) app::shell::InvokeVerb(w.m_hwnd, parent, { leaf_name(folder) }, "properties");
        });
        items.Append(MenuFlyoutSeparator{});
        items.Append(more);
        return menu;
    }

    void MainWindow::ShowClassicMenu(POINT screen, bool for_selection)
    {
        if (!m_active) return;
        if (InPlace() && for_selection)
        {
            std::vector<app::shell::IdList> ids;
            std::vector<std::wstring> targets;
            for (auto const& place : SelectedPlaceItems())
            {
                ids.push_back(place.id);
                targets.push_back(place.target);
            }
            if (ids.empty()) return;
            m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low,
                                    [weak = get_weak(), tab = m_active, ids, targets, screen]() {
                                        auto self = weak.get();
                                        if (!self || self->m_active != tab) return;
                                        const auto picked = app::ShowShellMenuForIds(self->m_hwnd, ids, targets, screen, true);
                                        if (picked.action == app::ShellMenuResult::Action::OpenFolder) self->Navigate(picked.path);
                                        else if (picked.action == app::ShellMenuResult::Action::NewTab) self->AddTab(picked.path, tab->sort, true);
                                        // Restore / delete from the Recycle Bin: show the result.
                                        self->RefreshTabsShowing(tab->path);
                                    });
            return;
        }
        std::vector<std::wstring> names;
        bool single_folder = false;
        if (for_selection)
        {
            for (auto const& e : SelectedEntries())
            {
                names.push_back(e.name);
                single_folder = e.is_directory();
            }
        }
        single_folder = single_folder && names.size() == 1;
        // The Windows menu runs a modal loop on this thread; open it one tick later so pending
        // drawing (selection, our flyout closing) happens first.
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low,
                                [weak = get_weak(), tab = m_active, names, screen, single_folder]() {
                                    auto self = weak.get();
                                    if (!self || self->m_active != tab) return;
                                    const auto picked = app::ShowShellMenu(self->m_hwnd, tab->path, names, screen, true, single_folder);
                                    switch (picked.action)
                                    {
                                    case app::ShellMenuResult::Action::OpenFolder: self->Navigate(picked.path); break;
                                    case app::ShellMenuResult::Action::NewTab: self->AddTab(picked.path, tab->sort, true); break;
                                    case app::ShellMenuResult::Action::None: break; // Windows did it; live updates show changes
                                    }
                                });
    }

    void MainWindow::CopySelection(bool cut)
    {
        if (InPlace()) return;
        if (cut) StopLivePreview(P()); // a preview handler may hold the file open
        auto names = SelectedNames();
        if (names.empty()) return;
        auto still_there = app::shell::CopyToClipboard(m_hwnd, m_active->path, names, cut);
        // Cut items stay dimmed until they are pasted or the clipboard holds something else.
        std::shared_ptr<std::unordered_set<std::wstring>> paths;
        if (cut && still_there)
        {
            paths = std::make_shared<std::unordered_set<std::wstring>>();
            for (auto const& name : names)
            {
                auto full = join(m_active->path, name);
                for (auto& ch : full) ch = static_cast<wchar_t>(::towlower(ch));
                paths->insert(std::move(full));
            }
        }
        SetCutItems(std::move(paths), cut ? std::move(still_there) : std::function<bool()>{});
    }

    void MainWindow::SetCutItems(std::shared_ptr<const std::unordered_set<std::wstring>> paths, std::function<bool()> still_there)
    {
        m_cutPaths = std::move(paths);
        m_cutStillThere = std::move(still_there);
        for (auto& [id, pane] : m_panes) pane->source->SetCutPaths(m_cutPaths);
        if (!m_cutPaths)
        {
            if (m_cutTimer) m_cutTimer.Stop();
            return;
        }
        if (!m_cutTimer)
        {
            m_cutTimer = m_dispatcher.CreateTimer();
            m_cutTimer.Interval(std::chrono::milliseconds(500));
            m_cutTimer.Tick([weak = get_weak()](auto&&, auto&&) {
                auto self = weak.get();
                if (!self || !self->m_cutPaths) return;
                if (!self->m_cutStillThere || !self->m_cutStillThere()) self->SetCutItems(nullptr, {}); // pasted, or replaced
            });
        }
        m_cutTimer.Start();
    }

    void MainWindow::PasteHere()
    {
        if (m_active && !InPlace() && app::shell::CanPaste()) PasteFiles();
    }

    void MainWindow::DeleteSelection(bool permanent)
    {
        StopLivePreview(P()); // a preview handler may hold the file open
        if (InPlace())
        {
            // In the Recycle Bin, Delete removes items for good (Windows asks first).
            if (app::places::kind_of(m_active->path) != app::places::Kind::RecycleBin) return;
            std::vector<app::shell::IdList> ids;
            for (auto const& place : SelectedPlaceItems()) ids.push_back(place.id);
            if (ids.empty()) return;
            app::shell::DeleteIds(m_hwnd, std::move(ids), [weak = get_weak(), dispatcher = m_dispatcher, path = m_active->path] {
                dispatcher.TryEnqueue([weak, path] { if (auto self = weak.get()) self->RefreshTabsShowing(path); });
            });
            return;
        }
        if (auto names = SelectedNames(); !names.empty()) app::shell::Delete(m_hwnd, m_active->path, names, permanent);
    }

    void MainWindow::CopyPaths(bool quoted)
    {
        std::wstring text;
        std::vector<std::wstring> fulls;
        if (InPlace())
        {
            for (auto const& place : SelectedPlaceItems())
            {
                if (!place.target.empty()) fulls.push_back(place.target);
            }
        }
        else
        {
            for (auto const& name : SelectedNames()) fulls.push_back(join(m_active->path, name));
        }
        for (auto const& full : fulls)
        {
            if (!text.empty()) text += L"\r\n";
            text += quoted ? L"\"" + full + L"\"" : full;
        }
        if (text.empty()) return;
        Windows::ApplicationModel::DataTransfer::DataPackage package;
        package.SetText(text);
        Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
    }

    void MainWindow::ShowProperties()
    {
        if (InPlace())
        {
            std::vector<app::shell::IdList> ids;
            for (auto const& place : SelectedPlaceItems()) ids.push_back(place.id);
            if (!ids.empty()) app::shell::InvokeVerbOnIds(m_hwnd, std::move(ids), "properties");
            return;
        }
        if (auto names = SelectedNames(); !names.empty()) app::shell::InvokeVerb(m_hwnd, m_active->path, names, "properties");
    }

    fire_and_forget MainWindow::CreateNewItem(bool folder)
    {
        if (!m_active || InPlace()) co_return;
        auto weak = get_weak();
        auto tab = m_active;
        const auto where = tab->path;
        co_await resume_background();
        const auto name = folder ? app::shell::CreateNewFolder(where) : app::shell::CreateNewTextFile(where);
        co_await wil::resume_foreground(m_dispatcher);
        auto self = weak.get();
        if (!self || name.empty()) co_return;
        // The live update that follows shows it; select it then (rename comes with file operations).
        if (same_path(tab->path, where))
        {
            tab->select_after_load = name;
            tab->rename_after_load = true; // like Explorer: type the new name straight away
        }
    }

    void MainWindow::OnRowCheckClick(IInspectable const& sender, RoutedEventArgs const&)
    {
        // The checkmark removes just that row from the multi-selection.
        for (auto node = sender.try_as<DependencyObject>(); node; node = Media::VisualTreeHelper::GetParent(node))
        {
            if (auto container = node.try_as<ListViewItem>())
            {
                const auto index = List().IndexFromContainer(container);
                if (index >= 0) List().DeselectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ index, 1 });
                return;
            }
        }
    }

    void MainWindow::OnCopyAccelerator(Accelerator const&, AcceleratorArgs const& args) { CopySelection(false); args.Handled(true); }
    void MainWindow::OnCutAccelerator(Accelerator const&, AcceleratorArgs const& args) { CopySelection(true); args.Handled(true); }
    void MainWindow::OnPasteAccelerator(Accelerator const&, AcceleratorArgs const& args) { PasteHere(); args.Handled(true); }
    void MainWindow::OnDeleteAccelerator(Accelerator const& sender, AcceleratorArgs const& args)
    {
        DeleteSelection(sender.Modifiers() == Windows::System::VirtualKeyModifiers::Shift);
        args.Handled(true);
    }
    void MainWindow::OnCopyPathAccelerator(Accelerator const&, AcceleratorArgs const& args) { CopyPaths(false); args.Handled(true); }
    void MainWindow::OnPropertiesAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        // Alt+Enter: "Open with" for a file (feedback.md); folders have no Open with, so Properties.
        const auto picked = SelectedEntries();
        if (picked.size() == 1 && !picked.front().is_directory() && m_active && !InPlace())
            app::shell::OpenWith(m_hwnd, join(m_active->path, picked.front().name));
        else
            ShowProperties();
        args.Handled(true);
    }
    void MainWindow::OnNewFolderAccelerator(Accelerator const&, AcceleratorArgs const& args) { CreateNewItem(true); args.Handled(true); }

    // ---- drag (marquee) selection -------------------------------------------------------------
    //
    // Rows are a fixed 34 px tall, so the rows under the rectangle follow from its position and
    // the scroll offset alone; no hit-testing of containers is needed, and it works for rows
    // that are scrolled out of view (and so have no container) while the list auto-scrolls.

    namespace
    {
        constexpr double row_height = 34.0;
        constexpr double drag_threshold = 6.0;
    }

    ScrollViewer MainWindow::ListScroller()
    {
        auto& pane = P();
        if (pane.scroller) return pane.scroller;
        std::vector<DependencyObject> stack{ List() };
        while (!stack.empty())
        {
            auto node = stack.back();
            stack.pop_back();
            if (auto scroller = node.try_as<ScrollViewer>()) return pane.scroller = scroller;
            const auto count = Media::VisualTreeHelper::GetChildrenCount(node);
            for (std::int32_t i = 0; i < count; ++i) stack.push_back(Media::VisualTreeHelper::GetChild(node, i));
        }
        return nullptr;
    }

    void MainWindow::OnListPointerPressed(IInspectable const& sender, PointerRoutedEventArgs const& args)
    {
        EnsureActivePane(sender); // a click in another split makes it the active one
        const auto point = args.GetCurrentPoint(List());
        if (!point.Properties().IsLeftButtonPressed()) return;
        // Not when the press is on a row's checkmark, the scrollbar, or the header.
        for (auto node = args.OriginalSource().try_as<DependencyObject>(); node && node != List();
             node = Media::VisualTreeHelper::GetParent(node))
        {
            if (node.try_as<Button>() || node.try_as<Primitives::ScrollBar>()) return;
        }
        const auto offset = ScrollOffset();
        m_marqueeArmed = true;
        m_marqueeActive = false;
        m_marqueeLast = point.Position();
        m_marqueeStart = { point.Position().X + offset.X, point.Position().Y + offset.Y };
        m_marqueeAdditive = (args.KeyModifiers() & Windows::System::VirtualKeyModifiers::Control) == Windows::System::VirtualKeyModifiers::Control;
        m_marqueeRange = { -1, -1 };
        m_pressPoint = point;

        // Pressed on a row? Holding still for a moment picks it up for a file drag.
        UnliftRow();
        m_pressIndex = -1;
        m_dragArmed = false;
        for (auto node = args.OriginalSource().try_as<DependencyObject>(); node && node != List();
             node = Media::VisualTreeHelper::GetParent(node))
        {
            if (auto container = node.try_as<ListViewItem>())
            {
                m_pressIndex = List().IndexFromContainer(container);
                break;
            }
        }
        if (InPlace()) m_pressIndex = -1; // nothing to drag out of This PC / Recycle Bin (marquee still works)
        if (m_pressIndex >= 0)
        {
            m_quietCursor = false;
            // Focus follows the pressed row right away: a drag never delivers the click that would
            // move it, which left the keyboard outline on the previously focused row.
            if (auto row = List().ContainerFromIndex(m_pressIndex).try_as<Control>()) row.Focus(FocusState::Pointer);
            if (!m_holdTimer)
            {
                m_holdTimer = m_dispatcher.CreateTimer();
                m_holdTimer.IsRepeating(false);
                m_holdTimer.Interval(std::chrono::milliseconds(180));
                m_holdTimer.Tick([weak = get_weak()](auto&&, auto&&) {
                    auto self = weak.get();
                    if (!self || !self->m_marqueeArmed || self->m_marqueeActive) return;
                    self->m_dragArmed = true;
                    self->SetPressedRowLifted(true); // feedback: the row is picked up
                    // Get files + drag image ready now, so the drag starts the instant the pointer moves.
                    std::vector<core::FileEntry> entries;
                    if (self->IsSelected(self->m_pressIndex)) entries = self->SelectedEntries();
                    else if (auto e = self->m_source->EntryAt(static_cast<std::uint32_t>(self->m_pressIndex))) entries.push_back(*e);
                    if (!entries.empty() && self->m_active)
                    {
                        self->m_dragPrep = self->PrepareDragAsync(self->m_active->path, std::move(entries), self->m_pressIndex);
                        self->StartItemDrag(); // the drag image appears now, without waiting for a move
                    }
                });
            }
            m_holdTimer.Stop();
            m_holdTimer.Start();
        }
    }

    void MainWindow::OnListPointerMoved(IInspectable const&, PointerRoutedEventArgs const& args)
    {
        if (!m_marqueeArmed) return;
        const auto point = args.GetCurrentPoint(List());
        if (!point.Properties().IsLeftButtonPressed())
        {
            EndMarquee();
            return;
        }
        m_marqueeLast = point.Position();
        if (!m_marqueeActive)
        {
            const auto offset = ScrollOffset();
            const double dx = m_marqueeLast.X + offset.X - m_marqueeStart.X;
            const double dy = m_marqueeLast.Y + offset.Y - m_marqueeStart.Y;
            if (dx * dx + dy * dy < drag_threshold * drag_threshold) return;

            if (m_holdTimer) m_holdTimer.Stop();
            m_marqueeActive = true;
            List().CapturePointer(args.Pointer());
            // Ctrl+drag adds to what was selected before; a plain drag starts a new selection.
            m_marqueeBase.clear();
            if (m_marqueeAdditive)
            {
                for (auto const& r : List().SelectedRanges()) m_marqueeBase.emplace_back(r.FirstIndex(), r.LastIndex());
            }
            Marquee().Visibility(Visibility::Visible);
            if (!m_autoScroll)
            {
                m_autoScroll = m_dispatcher.CreateTimer();
                m_autoScroll.Interval(std::chrono::milliseconds(30));
                m_autoScroll.Tick([weak = get_weak()](auto&&, auto&&) {
                    auto self = weak.get();
                    if (!self || !self->m_marqueeActive) return;
                    // Near the top/bottom edge (Columns: left/right): scroll, faster the further out
                    // the pointer is.
                    const bool sideways = self->ViewMode() == view_columns;
                    const double extent = sideways ? self->List().ActualWidth() : self->List().ActualHeight();
                    const double at = sideways ? self->m_marqueeLast.X : self->m_marqueeLast.Y;
                    double step = 0;
                    if (at < 24) step = -std::min(60.0, 24 - at + 6);
                    else if (at > extent - 24) step = std::min(60.0, at - (extent - 24) + 6);
                    if (step == 0) return;
                    if (auto scroller = self->ListScroller())
                    {
                        if (sideways) scroller.ChangeView(scroller.HorizontalOffset() + step, nullptr, nullptr, true);
                        else scroller.ChangeView(nullptr, scroller.VerticalOffset() + step, nullptr, true);
                        self->UpdateMarquee();
                    }
                });
            }
            m_autoScroll.Start();
        }
        UpdateMarquee();
        args.Handled(true);
    }

    void MainWindow::OnListPointerReleased(IInspectable const&, PointerRoutedEventArgs const& args)
    {
        if (m_marqueeArmed && m_pressIndex < 0)
        {
            // A plain click on empty space (no drag): nothing selected, like Explorer.
            if (!m_marqueeActive && ::GetKeyState(VK_CONTROL) >= 0 && ::GetKeyState(VK_SHIFT) >= 0)
            {
                const auto count = static_cast<std::uint32_t>(m_source->Size());
                if (count > 0) List().DeselectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ 0, count });
            }
            // Empty space (or a drag selection): keys (type-ahead, F2, arrows) should go to the
            // list. The list hands focus to its inner scroller, which ignores them, so focus a row
            // once the list is done with the click, without the keyboard outline until a key is used.
            m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
                auto self = weak.get();
                if (!self) return;
                const auto count = static_cast<std::int32_t>(self->m_source->Size());
                const auto selected = self->List().SelectedIndex();
                const auto index = selected >= 0 ? selected : (count > 0 ? 0 : -1);
                auto row = index >= 0 ? self->List().ContainerFromIndex(index).try_as<Control>() : nullptr;
                if (!row)
                {
                    self->FocusList();
                    return;
                }
                self->m_quietCursor = true;
                row.Focus(FocusState::Pointer);
                self->UpdateFocusVisual();
            });
        }
        if (m_marqueeActive)
        {
            List().ReleasePointerCapture(args.Pointer());
            args.Handled(true);
        }
        EndMarquee();
    }

    void MainWindow::EndMarquee()
    {
        if (m_holdTimer) m_holdTimer.Stop();
        if (m_dragArmed) SetPressedRowLifted(false);
        m_dragArmed = false;
        m_marqueeArmed = false;
        m_marqueeActive = false;
        if (m_autoScroll) m_autoScroll.Stop();
        Marquee().Visibility(Visibility::Collapsed);
    }

    void MainWindow::UpdateMarquee()
    {
        const auto scroll = ScrollOffset();
        const double offset = scroll.Y;
        const double top_content = std::min<double>(m_marqueeStart.Y, m_marqueeLast.Y + offset);
        const double bottom_content = std::max<double>(m_marqueeStart.Y, m_marqueeLast.Y + offset);
        const double left = std::min<double>(m_marqueeStart.X, m_marqueeLast.X + scroll.X);
        const double right = std::max<double>(m_marqueeStart.X, m_marqueeLast.X + scroll.X);

        // Draw it (viewport coordinates; clipped to the list area by the overlay canvas).
        const double top_view = std::max(0.0, top_content - offset);
        const double bottom_view = std::min(List().ActualHeight(), bottom_content - offset);
        const double left_view = std::max(0.0, left - scroll.X);
        const double right_view = std::min(List().ActualWidth(), right - scroll.X);
        Canvas::SetLeft(Marquee(), left_view);
        Canvas::SetTop(Marquee(), top_view);
        Marquee().Width(std::max(1.0, right_view - left_view));
        Marquee().Height(std::max(1.0, bottom_view - top_view));

        // Rows it touches.
        const auto count = static_cast<std::int32_t>(m_source->Size());
        if (count == 0) return;
        if (const auto layout = Layout(); layout.tiles)
        {
            // Icons / Columns: the block of items under the rectangle (rows r0..r1, columns c0..c1).
            auto r0 = static_cast<std::int32_t>(std::max(0.0, top_content - layout.origin_y) / layout.height);
            auto r1 = static_cast<std::int32_t>(std::max(0.0, bottom_content - layout.origin_y) / layout.height);
            auto c0 = static_cast<std::int32_t>(std::max(0.0, left - layout.origin_x) / layout.width);
            auto c1 = static_cast<std::int32_t>(std::max(0.0, right - layout.origin_x) / layout.width);
            if (layout.column_major)
            {
                r0 = std::clamp(r0, 0, layout.rows - 1);
                r1 = std::clamp(r1, 0, layout.rows - 1);
            }
            else
            {
                c0 = std::clamp(c0, 0, layout.columns - 1);
                c1 = std::clamp(c1, 0, layout.columns - 1);
            }
            const std::pair<std::int32_t, std::int32_t> key{ r0 * 4096 + c0, r1 * 4096 + c1 };
            if (key == m_marqueeRange) return;
            m_marqueeRange = key;
            List().DeselectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ 0, static_cast<std::uint32_t>(count) });
            for (auto const& [a, b] : m_marqueeBase)
                List().SelectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ a, static_cast<std::uint32_t>(b - a + 1) });
            // One run of consecutive indexes per row (Icons) or per column (Columns).
            const auto [outer0, outer1, inner0, inner1] = layout.column_major ? std::array{ c0, c1, r0, r1 } : std::array{ r0, r1, c0, c1 };
            for (auto o = outer0; o <= outer1; ++o)
            {
                const auto first_index = layout.column_major ? layout.IndexAt(inner0, o) : layout.IndexAt(o, inner0);
                if (first_index >= count) break;
                const auto last_index = std::min(layout.column_major ? layout.IndexAt(inner1, o) : layout.IndexAt(o, inner1), count - 1);
                List().SelectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ first_index, static_cast<std::uint32_t>(last_index - first_index + 1) });
            }
            return;
        }
        std::int32_t first = static_cast<std::int32_t>(top_content / row_height);
        std::int32_t last = static_cast<std::int32_t>(bottom_content / row_height);
        first = std::clamp(first, 0, count - 1);
        last = std::clamp(last, 0, count - 1);
        if (top_content >= count * row_height) return; // entirely below the last row
        if (std::pair{ first, last } == m_marqueeRange) return;
        m_marqueeRange = { first, last };

        List().DeselectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ 0, static_cast<std::uint32_t>(count) });
        for (auto const& [a, b] : m_marqueeBase)
            List().SelectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ a, static_cast<std::uint32_t>(b - a + 1) });
        List().SelectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ first, static_cast<std::uint32_t>(last - first + 1) });
    }

    bool MainWindow::IsSelected(std::int32_t index)
    {
        for (auto const& range : List().SelectedRanges())
        {
            if (index >= range.FirstIndex() && index <= range.LastIndex()) return true;
        }
        return false;
    }

    std::int32_t MainWindow::RowAt(Windows::Foundation::Point list_point)
    {
        const auto offset = ScrollOffset();
        const auto layout = Layout();
        const double y = list_point.Y + offset.Y - layout.origin_y;
        const double x = list_point.X + offset.X - layout.origin_x;
        if (y < 0 || (layout.tiles && x < 0)) return -1;
        const auto row = static_cast<std::int32_t>(y / layout.height);
        const auto column = layout.tiles ? static_cast<std::int32_t>(x / layout.width) : 0;
        if (layout.column_major ? row >= layout.rows : column >= layout.columns) return -1;
        const auto index = layout.IndexAt(row, column);
        return index < static_cast<std::int32_t>(m_source->Size()) ? index : -1;
    }

    void MainWindow::UnliftRow()
    {
        // The lifted row back to full opacity, and any other realized row too: list containers
        // are reused for other items, and one left at 60% made random items look hidden.
        m_liftedIndex = -1;
        for (auto& [id, pane] : m_panes)
        {
            if (auto panel = pane->FileList.ItemsPanelRoot())
                for (auto const& child : panel.Children()) child.Opacity(1.0);
        }
    }

    void MainWindow::SetPressedRowLifted(bool lifted)
    {
        if (m_pressIndex < 0) return;
        if (!lifted && m_liftedIndex < 0) return;
        const auto index = lifted ? m_pressIndex : m_liftedIndex;
        m_liftedIndex = lifted ? m_pressIndex : -1;
        if (auto container = List().ContainerFromIndex(index).try_as<UIElement>()) container.Opacity(lifted ? 0.6 : 1.0);
    }

    void MainWindow::UpdateFocusVisual()
    {
        // The keyboard cursor only needs an outline when it sits on a row that is not selected
        // (Ctrl+arrows); on a selected row the highlight already shows where it is. Drawn by the
        // row template (CursorOpacity), not the system focus rectangle, so it updates reliably.
        std::int32_t cursor = -1;
        if (m_quietCursor)
        {
            m_source->SetCursor(-1); // focused by a click on empty space: no outline yet
            return;
        }
        if (auto focused = Input::FocusManager::GetFocusedElement(List().XamlRoot()).try_as<ListViewItem>())
        {
            const auto index = List().IndexFromContainer(focused);
            std::int64_t selected = 0;
            for (auto const& r : List().SelectedRanges()) selected += static_cast<std::int64_t>(r.Length());
            // Unselected row: always. Selected row: only within a multi-selection (feedback.md).
            if (index >= 0 && (!IsSelected(index) || selected > 1)) cursor = index;
        }
        m_source->SetCursor(cursor);
    }

    // ---- dropping files into the list ---------------------------------------------------------

    namespace
    {
        // "D:" or "\\server\share": items on the same volume are moved by default, like Explorer.
        std::wstring volume_of(std::wstring const& path)
        {
            if (path.size() >= 2 && path[1] == L':') return path.substr(0, 2);
            if (path.starts_with(L"\\\\"))
            {
                const auto server = path.find(L'\\', 2);
                const auto share = server == std::wstring::npos ? std::wstring::npos : path.find(L'\\', server + 1);
                return path.substr(0, share);
            }
            return path;
        }
    }

    fire_and_forget MainWindow::FetchDragSources(Windows::ApplicationModel::DataTransfer::DataPackageView view)
    {
        auto weak = get_weak();
        const auto generation = ++m_dragGeneration;
        m_dragSources.clear();
        if (!view.Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems())) co_return;
        std::vector<std::wstring> paths;
        try
        {
            for (auto const& item : co_await view.GetStorageItemsAsync()) paths.emplace_back(item.Path());
        }
        catch (...)
        {
            co_return;
        }
        auto self = weak.get();
        if (self && self->m_dragGeneration == generation) self->m_dragSources = std::move(paths);
    }

    MainWindow::DropPlan MainWindow::PlanDrop(Windows::Foundation::Point list_point,
                                              Windows::ApplicationModel::DataTransfer::DragDrop::DragDropModifiers modifiers)
    {
        if (m_ownDrag)
        {
            // Held a row and let go without moving: a long click, not a drop (else Ctrl+long-click
            // would duplicate the file).
            POINT now{};
            ::GetCursorPos(&now);
            const long dx = now.x - m_dragOrigin.x, dy = now.y - m_dragOrigin.y;
            if (dx * dx + dy * dy < 8 * 8) return {};
        }
        using Modifiers = Windows::ApplicationModel::DataTransfer::DragDrop::DragDropModifiers;
        DropPlan plan;
        if (!m_active) return plan;

        // Over a folder row: into that folder. Anywhere else: into the folder on screen.
        std::wstring target = m_active->path;
        if (const auto row = RowAt(list_point); row >= 0)
        {
            if (auto e = m_source->EntryAt(static_cast<std::uint32_t>(row)); e && e->is_directory())
            {
                // In This PC / a server: a drive or share row. Elsewhere: a sub-folder.
                if (auto place = m_source->PlaceItemOf(*e)) target = place->target;
                else target = join(m_active->path, e->name);
            }
        }
        return PlanDropTo(std::move(target), modifiers);
    }

    MainWindow::DropPlan MainWindow::PlanDropTo(std::wstring target,
                                                Windows::ApplicationModel::DataTransfer::DragDrop::DragDropModifiers modifiers)
    {
        using Modifiers = Windows::ApplicationModel::DataTransfer::DragDrop::DragDropModifiers;
        DropPlan plan;
        plan.target = std::move(target);
        if (plan.target.empty()) return plan;
        if (const auto kind = app::places::kind_of(plan.target); kind != app::places::Kind::None)
        {
            // Onto the Recycle Bin: delete. This PC, Network, a server: nowhere to put files.
            plan.valid = kind == app::places::Kind::RecycleBin && !m_dragSources.empty();
            plan.move = true;
            return plan;
        }

        // The drag's reported modifiers stay empty for drags started in Dora; read the keyboard.
        const bool shift = (::GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0 || (modifiers & Modifiers::Shift) == Modifiers::Shift;
        const bool ctrl = (::GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0 || (modifiers & Modifiers::Control) == Modifiers::Control;
        if (shift && !ctrl) plan.move = true;
        else if (ctrl) plan.move = false;
        else plan.move = !m_dragSources.empty() && same_path(volume_of(m_dragSources.front()), volume_of(plan.target));

        plan.valid = true;
        for (auto const& source : m_dragSources)
        {
            // A folder cannot go into itself, and moving files to where they already are is a no-op.
            if (same_path(source, plan.target)) plan.valid = false;
            if (plan.move && same_path(parent_of(source), plan.target)) plan.valid = false;
        }
        return plan;
    }

    void MainWindow::OnListDragEnter(IInspectable const& sender, DragEventArgs const& args)
    {
        if (m_draggedTab) return; // a tab, not files: the split's card handles it
        EnsureActivePane(sender); // files dragged into another split: it acts like the active one
        DragHoverBegin();
        FetchDragSources(args.DataView());
    }

    void MainWindow::OnListDragOver(IInspectable const& sender, DragEventArgs const& args)
    {
        if (m_ownDrag && m_dragCancelled)
        {
            args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::None);
            return;
        }
        if (m_draggedTab) return; // a tab: the split's card handles it
        EnsureActivePane(sender);
        using Op = Windows::ApplicationModel::DataTransfer::DataPackageOperation;
        if (!args.DataView().Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems()))
        {
            args.AcceptedOperation(Op::None);
            return;
        }
        const auto position = args.GetPosition(List());
        const auto plan = PlanDrop(position, args.Modifiers());
        if (!plan.valid)
        {
            args.AcceptedOperation(Op::None);
            ApplyDragLook(args, true); // no "not allowed" bubble either
            args.DragUIOverride().IsGlyphVisible(false);
            HideDropHighlight();
            return;
        }
        args.AcceptedOperation(plan.move ? Op::Move : Op::Copy);
        ApplyDragLook(args, plan.move);
        // Show where it lands: the folder row under the pointer, or the whole list for this folder.
        const auto row = RowAt(position);
        const bool on_folder_row = row >= 0 && m_source->EntryAt(static_cast<std::uint32_t>(row)) &&
                                   m_source->EntryAt(static_cast<std::uint32_t>(row))->is_directory();
        ShowDropHighlight(on_folder_row ? row : -1, !on_folder_row, !plan.move);
    }

    void MainWindow::OnListDrop(IInspectable const& sender, DragEventArgs const& args)
    {
        DragHoverEnd();
        HideDropHighlight();
        if (m_ownDrag && m_dragCancelled) return; // Esc was pressed
        if (m_draggedTab) return;
        EnsureActivePane(sender);
        const auto plan = PlanDrop(args.GetPosition(List()), args.Modifiers());
        if (plan.valid) DropAsync(args, plan);
    }

    fire_and_forget MainWindow::DropAsync(DragEventArgs args, DropPlan plan)
    {
        auto weak = get_weak();
        auto deferral = args.GetDeferral();
        std::vector<std::wstring> paths;
        try
        {
            for (auto const& item : co_await args.DataView().GetStorageItemsAsync()) paths.emplace_back(item.Path());
        }
        catch (...)
        {
        }
        deferral.Complete();
        auto self = weak.get();
        if (!self || paths.empty()) co_return;
        if (app::places::kind_of(plan.target) == app::places::Kind::RecycleBin)
        {
            app::shell::RecyclePaths(self->m_hwnd, std::move(paths), [weak, dispatcher = self->m_dispatcher] {
                dispatcher.TryEnqueue([weak] { if (auto s = weak.get()) s->RefreshTabsShowing(app::places::recycle_bin); });
            });
            co_return;
        }
        // Dora's copy queue (or Windows' engine for shell locations). Live updates show the result.
        self->StartTransfer(std::move(paths), plan.target, plan.move);
    }

    // ---- dragging files out --------------------------------------------------------------------

    Windows::Foundation::IAsyncAction MainWindow::PrepareDragAsync(std::wstring folder, std::vector<core::FileEntry> entries,
                                                                   std::int32_t first_index)
    {
        auto strong = get_strong();
        m_dragReady = false;
        m_dragItems.clear();
        m_dragImage = nullptr;
        m_dragImageCopy = nullptr;
        try
        {
            // The drag image: icon + name of the first item; several items become a stack with a count.
            const auto count = entries.size();
            GhostName().Text(entries.front().name);
            GhostCount().Visibility(count > 1 ? Visibility::Visible : Visibility::Collapsed);
            GhostCountText().Text(std::to_wstring(count));
            GhostBack1().Visibility(count > 1 ? Visibility::Visible : Visibility::Collapsed);
            GhostBack2().Visibility(count > 2 ? Visibility::Visible : Visibility::Collapsed);
            Media::ImageSource icon{ nullptr };
            hstring glyph = entries.front().is_directory() ? L"\uE8B7" : L"\uE8A5";
            if (first_index >= 0 && static_cast<std::uint32_t>(first_index) < m_source->Size())
            {
                if (auto item = m_source->GetAt(static_cast<std::uint32_t>(first_index)).try_as<Dora::FileItem>())
                {
                    icon = item.Icon();
                    glyph = item.Glyph();
                }
            }
            GhostIcon().Source(icon);
            GhostGlyph().Glyph(glyph);
            GhostGlyph().Visibility(icon ? Visibility::Collapsed : Visibility::Visible);
            GhostGlyph().Foreground(app_resource<Media::Brush>(entries.front().is_directory() ? L"DoraFolderBrush" : L"DoraMutedBrush"));
            DragGhost().UpdateLayout();

            // Two looks: plain (move) and with a + badge (copy); DragOver switches between them.
            for (int variant = 0; variant < 2; ++variant)
            {
                GhostCopyBadge().Visibility(variant == 1 ? Visibility::Visible : Visibility::Collapsed);
                DragGhost().UpdateLayout();
                Media::Imaging::RenderTargetBitmap render;
                co_await render.RenderAsync(DragGhost());
                auto pixels = co_await render.GetPixelsAsync();
                if (render.PixelWidth() > 0)
                {
                    auto image = Windows::Graphics::Imaging::SoftwareBitmap::CreateCopyFromBuffer(
                        pixels, Windows::Graphics::Imaging::BitmapPixelFormat::Bgra8, render.PixelWidth(), render.PixelHeight(),
                        Windows::Graphics::Imaging::BitmapAlphaMode::Premultiplied);
                    (variant == 0 ? m_dragImage : m_dragImageCopy) = image;
                }
            }
            GhostCopyBadge().Visibility(Visibility::Collapsed);

            // The files themselves, as storage items (what Explorer and other apps accept).
            std::vector<Windows::Storage::IStorageItem> items;
            for (auto const& entry : entries)
            {
                const auto path = join(folder, entry.name);
                try
                {
                    if (entry.is_directory()) items.push_back(co_await Windows::Storage::StorageFolder::GetFolderFromPathAsync(path));
                    else items.push_back(co_await Windows::Storage::StorageFile::GetFileFromPathAsync(path));
                }
                catch (...)
                {
                    // vanished or inaccessible: drag the rest
                }
            }
            m_dragItems = std::move(items);
            m_dragReady = !m_dragItems.empty();
        }
        catch (...)
        {
            m_dragReady = false;
        }
    }

    fire_and_forget MainWindow::StartDragWhenReady(UIElement source, Microsoft::UI::Input::PointerPoint point)
    {
        auto strong = get_strong();
        try
        {
            co_await m_dragPrep; // usually finished during the hold already
        }
        catch (...)
        {
        }
        m_dragPrep = nullptr;
        // Only while the button is still down (a released button means it was a click after all).
        const int button = ::GetSystemMetrics(SM_SWAPBUTTON) ? VK_RBUTTON : VK_LBUTTON;
        if (!m_dragReady || (::GetAsyncKeyState(button) & 0x8000) == 0) co_return;
        try
        {
            m_dragCancelled = false;
            auto operation = source.StartDragAsync(point);
            m_dragOperation = operation;
            co_await operation;
        }
        catch (...)
        {
            // Cancelled (Esc) or failed: nothing was dropped.
        }
        // The drag is over, wherever it ended: stop watching modifier keys, put the row back.
        m_dragOperation = nullptr;
        m_dragCancelled = false;
        m_ownDrag = false;
        m_dragOverCount = 0;
        if (m_dragKeyTimer) m_dragKeyTimer.Stop();
        HideDropHighlight();
        if (auto row = source.try_as<UIElement>()) row.Opacity(1.0);
        UnliftRow();
        m_dragItems.clear();
        m_dragImage = nullptr;
        m_dragImageCopy = nullptr;
    }

    void MainWindow::OnDragStarting(DragStartingEventArgs const& args)
    {
        try
        {
            if (!m_dragReady)
            {
                args.Cancel(true);
                return;
            }
            using Op = Windows::ApplicationModel::DataTransfer::DataPackageOperation;
            args.Data().RequestedOperation(Op::Copy | Op::Move | Op::Link);
            args.Data().SetStorageItems(m_dragItems);
            if (m_dragImage) args.DragUI().SetContentFromSoftwareBitmap(m_dragImage, { 14, 14 });
        }
        catch (...)
        {
            args.Cancel(true);
        }
    }

    // ---- drop targets outside the list (tabs, breadcrumb, sidebar) ----------------------------

    void MainWindow::AttachDropTarget(UIElement const& element, std::function<std::wstring()> target,
                                      std::function<void()> on_long_hover)
    {
        element.AllowDrop(true);
        auto timer = std::make_shared<Microsoft::UI::Dispatching::DispatcherQueueTimer>(nullptr);
        auto highlight = [](UIElement const& e, bool on) {
            if (auto control = e.try_as<Control>())
            {
                if (on) control.Background(app_resource<Media::Brush>(L"DoraSelectionBrush"));
                else control.ClearValue(Control::BackgroundProperty());
            }
        };
        auto stop = [timer] {
            if (*timer) (*timer).Stop();
        };

        element.DragEnter([this, highlight, timer, on_long_hover](IInspectable const& sender, DragEventArgs const& args) {
            FetchDragSources(args.DataView());
            DragHoverBegin();
            highlight(sender.as<UIElement>(), true);
            if (on_long_hover)
            {
                // Spring-loaded: hovering a moment opens it (e.g. a tab), to drop deeper inside.
                if (!*timer)
                {
                    *timer = m_dispatcher.CreateTimer();
                    (*timer).IsRepeating(false);
                    (*timer).Interval(std::chrono::milliseconds(600));
                    (*timer).Tick([on_long_hover](auto&&, auto&&) { on_long_hover(); });
                }
                (*timer).Start();
            }
        });
        element.DragOver([this, target](IInspectable const&, DragEventArgs const& args) {
            using Op = Windows::ApplicationModel::DataTransfer::DataPackageOperation;
            if (m_ownDrag && m_dragCancelled)
            {
                args.AcceptedOperation(Op::None);
                return;
            }
            if (!args.DataView().Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems()))
            {
                args.AcceptedOperation(Op::None);
                return;
            }
            const auto plan = PlanDropTo(target(), args.Modifiers());
            if (!plan.valid)
            {
                args.AcceptedOperation(Op::None);
                ApplyDragLook(args, true);
                args.DragUIOverride().IsGlyphVisible(false);
                return;
            }
            args.AcceptedOperation(plan.move ? Op::Move : Op::Copy);
            ApplyDragLook(args, plan.move);
        });
        element.DragLeave([this, highlight, stop](IInspectable const& sender, DragEventArgs const&) {
            DragHoverEnd();
            highlight(sender.as<UIElement>(), false);
            stop();
        });
        element.Drop([this, highlight, stop, target](IInspectable const& sender, DragEventArgs const& args) {
            DragHoverEnd();
            highlight(sender.as<UIElement>(), false);
            stop();
            if (m_ownDrag && m_dragCancelled) return; // Esc was pressed
            const auto plan = PlanDropTo(target(), args.Modifiers());
            if (plan.valid) DropAsync(args, plan);
        });
    }

    // While something is dragged over Dora, Ctrl/Shift changes must update copy/move (and the
    // caption) at once. XAML only re-asks on pointer movement, so when the keys change we move the
    // pointer one pixel and straight back: invisible, but it makes the drag ask again.
    void MainWindow::DragHoverBegin()
    {
        if (++m_dragOverCount > 1) return;
        auto keys = [] { return ((::GetAsyncKeyState(VK_CONTROL) & 0x8000) ? 1 : 0) | ((::GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 2 : 0); };
        m_dragKeys = keys();
        if (!m_dragKeyTimer)
        {
            m_dragKeyTimer = m_dispatcher.CreateTimer();
            m_dragKeyTimer.Interval(std::chrono::milliseconds(40));
            m_dragKeyTimer.Tick([weak = get_weak(), keys](auto&&, auto&&) {
                auto self = weak.get();
                if (!self) return;
                if (self->m_ownDrag && !self->m_dragCancelled && (::GetAsyncKeyState(VK_ESCAPE) & 0x8000))
                {
                    // Esc: cancel the drag. Cancelling the operation ends it; should Windows keep its
                    // drag loop running anyway, every target in Dora now refuses the drop.
                    self->m_dragCancelled = true;
                    self->HideDropHighlight();
                    if (auto operation = std::exchange(self->m_dragOperation, nullptr)) operation.Cancel();
                    return;
                }
                const int now = keys();
                if (now == self->m_dragKeys) return;
                self->m_dragKeys = now;
                POINT p{};
                ::GetCursorPos(&p);
                const int left = ::GetSystemMetrics(SM_XVIRTUALSCREEN), top = ::GetSystemMetrics(SM_YVIRTUALSCREEN);
                const int width = ::GetSystemMetrics(SM_CXVIRTUALSCREEN), height = ::GetSystemMetrics(SM_CYVIRTUALSCREEN);
                auto absolute = [&](int x, int y) {
                    INPUT in{};
                    in.type = INPUT_MOUSE;
                    in.mi.dx = static_cast<LONG>((x - left) * 65535LL / std::max(1, width - 1));
                    in.mi.dy = static_cast<LONG>((y - top) * 65535LL / std::max(1, height - 1));
                    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
                    return in;
                };
                INPUT inputs[]{ absolute(p.x + 1, p.y), absolute(p.x, p.y) };
                ::SendInput(2, inputs, sizeof(INPUT));
            });
        }
        m_dragKeyTimer.Start();
    }

    void MainWindow::DragHoverEnd()
    {
        if (m_dragOverCount > 0 && --m_dragOverCount > 0) return;
        m_dragOverCount = 0;
        if (m_dragKeyTimer) m_dragKeyTimer.Stop();
    }

    void MainWindow::StartItemDrag()
    {
        // Held still on a row: this press is a file drag, not a selection drag.
        const auto index = m_pressIndex;
        m_marqueeArmed = false;
        m_marqueeActive = false;
        m_dragArmed = false;
        if (index < 0 || !m_dragPrep || !m_pressPoint)
        {
            UnliftRow(); // no drag after all
            return;
        }
        if (!IsSelected(index)) List().SelectedIndex(index);
        List().ReleasePointerCaptures();
        UIElement source = List();
        if (auto row = List().ContainerFromIndex(index).try_as<UIElement>()) source = row;
        m_dragStarting = source.DragStarting(auto_revoke, [this](UIElement const&, DragStartingEventArgs const& e) { OnDragStarting(e); });
        m_ownDrag = true;
        ::GetCursorPos(&m_dragOrigin);
        StartDragWhenReady(source, m_pressPoint);
    }

    void MainWindow::ApplyDragLook(DragEventArgs const& args, bool move)
    {
        // No caption popup: the target lights up instead. A drag from Dora shows its own image,
        // with a + badge while copying; drags from other apps keep Windows' small copy/move glyph.
        auto look = args.DragUIOverride();
        look.IsCaptionVisible(false);
        auto const& image = move ? m_dragImage : m_dragImageCopy;
        if (image)
        {
            look.IsGlyphVisible(false);
            look.SetContentFromSoftwareBitmap(image, { 14, 14 });
        }
    }

    void MainWindow::ShowDropHighlight(std::int32_t row, bool whole_list, bool copy)
    {
        auto highlight = DropHighlight();
        auto scroller = ListScroller();
        const double offset = scroller ? scroller.VerticalOffset() : 0.0;
        const double width = List().ActualWidth();
        if (whole_list)
        {
            Canvas::SetLeft(highlight, 6);
            Canvas::SetTop(highlight, 2);
            highlight.Width(std::max(0.0, width - 12));
            highlight.Height(std::max(0.0, List().ActualHeight() - 6));
        }
        else
        {
            if (const auto layout = Layout(); layout.tiles)
            {
                const auto scroll = ScrollOffset();
                const double inset = layout.column_major ? 0 : 3; // tiles have a margin; column rows do not
                Canvas::SetLeft(highlight, layout.origin_x + layout.ColumnOf(row) * layout.width - scroll.X + inset);
                Canvas::SetTop(highlight, layout.origin_y + layout.RowOf(row) * layout.height - offset + inset);
                highlight.Width(layout.width - 2 * inset);
                highlight.Height(layout.height - 2 * inset);
            }
            else
            {
                Canvas::SetLeft(highlight, 12);
                Canvas::SetTop(highlight, row * row_height - offset);
                highlight.Width(std::max(0.0, width - 24));
                highlight.Height(row_height);
            }
        }
        // Copy: dashed outline (the dragged image also shows a +). Move: solid.
        Media::DoubleCollection dashes;
        if (copy)
        {
            dashes.Append(4);
            dashes.Append(3);
        }
        highlight.StrokeDashArray(dashes);
        highlight.Visibility(Visibility::Visible);
    }

    void MainWindow::HideDropHighlight()
    {
        DropHighlight().Visibility(Visibility::Collapsed);
    }

    bool MainWindow::TypingInBox()
    {
        // The path box is open, or a text field (search, rename, a dialog) has the keyboard:
        // loading a folder must not pull focus away from it.
        if (PathBox().Visibility() == Visibility::Visible) return true;
        auto focused = Input::FocusManager::GetFocusedElement(Root().XamlRoot());
        return focused && (focused.try_as<TextBox>() || focused.try_as<AutoSuggestBox>());
    }

    void MainWindow::FocusList()
    {
        if (m_scoped) return; // a split that is not active never takes the keyboard
        // An empty ListView cannot hold focus; the sink keeps keys (Backspace, Left) working.
        if (m_source && m_source->Size() == 0) FocusSink().Focus(FocusState::Programmatic);
        else List().Focus(FocusState::Programmatic);
    }

    // ---- filter, search, view options ----------------------------------------------------------

    app::EntrySnapshot MainWindow::VisibleEntries(TabState& tab)
    {
        m_source->SetPlaceItems(tab.place_items);
        m_source->SetCloud(tab.cloud);
        return FilteredEntries(tab);
    }

    app::EntrySnapshot MainWindow::FilteredEntries(TabState& tab)
    {
        if (!tab.entries) return std::make_shared<const app::EntryList>();
        if (tab.filter.empty() || !tab.search.empty()) return tab.entries;
        if (tab.filtered && tab.filtered_from == tab.entries && tab.filtered_text == tab.filter) return tab.filtered;
        auto filtered = std::make_shared<app::EntryList>();
        for (auto const& e : *tab.entries)
        {
            if (core::name_matches(e.name, tab.filter)) filtered->push_back(e);
        }
        tab.filtered = filtered;
        tab.filtered_from = tab.entries;
        tab.filtered_text = tab.filter;
        return tab.filtered;
    }

    void MainWindow::ApplyFilter()
    {
        if (!m_active) return;
        auto& tab = *m_active;
        m_source->Reset(VisibleEntries(tab), tab.path);
        const bool none = tab.loaded && m_source->Size() == 0;
        if (!tab.filter.empty() && none && tab.entries && !tab.entries->empty())
            ShowMessage(L"Nothing here matches \u201C" + tab.filter + L"\u201D.");
        else ShowMessage(tab.loaded && tab.entries && tab.entries->empty() ? L"This folder is empty." : L"");
        UpdateCounts();
    }

    void MainWindow::OnFilterTextChanged(IInspectable const&, TextChangedEventArgs const&)
    {
        if (!m_active) return;
        std::wstring text{ FilterBox().Text() };
        // With "Subfolders" or "Contents" on, typing only edits the query; Enter runs the search.
        if (SubfoldersToggle().IsChecked().Value() || ContentsToggle().IsChecked().Value()) return;
        if (!m_active->search.empty()) return;
        if (text == m_active->filter) return;
        m_active->filter = std::move(text);
        ApplyFilter();
    }

    // The search area shows a 1 px accent edge while its box has the keys (design system: TextField).
    void MainWindow::OnFilterGotFocus(IInspectable const& sender, RoutedEventArgs const&)
    {
        if (auto* pane = PaneOfElement(sender))
        {
            pane->SearchArea.BorderBrush(app_resource<Media::Brush>(L"DoraAccentBrush"));
            UpdateSearchWidth(*pane);
        }
    }

    void MainWindow::OnFilterLostFocus(IInspectable const& sender, RoutedEventArgs const&)
    {
        if (auto* pane = PaneOfElement(sender))
        {
            pane->SearchArea.BorderBrush(app_resource<Media::Brush>(L"DoraClearBrush"));
            UpdateSearchWidth(*pane);
        }
    }

    // Narrow splits show only the search icon until it is used (design: Dora Split View, three splits).
    void MainWindow::UpdateSearchWidth(Pane& pane)
    {
        const double width = pane.Card.ActualWidth();
        const bool compact = width > 0 && width < 700;
        const bool in_use = pane.FilterBox.FocusState() != FocusState::Unfocused || !pane.FilterBox.Text().empty();
        const bool icon_only = compact && !in_use;
        pane.SearchArea.Width(icon_only ? 36 : compact ? 200 : 360);
        pane.SearchArea.Padding(icon_only ? ThicknessHelper::FromLengths(10, 0, 0, 0) : ThicknessHelper::FromLengths(11, 0, 3, 0));
        pane.SubfoldersToggle.Visibility(compact ? Visibility::Collapsed : Visibility::Visible);
        pane.ContentsToggle.Visibility(compact ? Visibility::Collapsed : Visibility::Visible);
        ToolTipService::SetToolTip(pane.SearchArea, icon_only ? box_value(L"Search (Ctrl+F)") : nullptr);
    }

    void MainWindow::OnFilterKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        using Windows::System::VirtualKey;
        if (!m_active) return;
        switch (args.Key())
        {
        case VirtualKey::Escape:
            // Esc: clear the filter / leave the search, back to the list.
            FilterBox().Text(L"");
            if (!m_active->search.empty()) EndSearch();
            else
            {
                m_active->filter.clear();
                ApplyFilter();
            }
            FocusList();
            args.Handled(true);
            break;
        case VirtualKey::Enter:
            if (SubfoldersToggle().IsChecked().Value() || ContentsToggle().IsChecked().Value())
            {
                std::wstring pattern{ FilterBox().Text() };
                if (!pattern.empty()) StartSearch(std::move(pattern), ContentsToggle().IsChecked().Value());
            }
            else
            {
                FocusList();
                if (m_source->Size() > 0 && List().SelectedRanges().Size() == 0) List().SelectedIndex(0);
            }
            args.Handled(true);
            break;
        case VirtualKey::Down:
            FocusList();
            if (m_source->Size() > 0 && List().SelectedRanges().Size() == 0) List().SelectedIndex(0);
            args.Handled(true);
            break;
        default: break;
        }
    }

    void MainWindow::OnSubfoldersToggled(IInspectable const&, RoutedEventArgs const&) { OnSearchChip(false); }
    void MainWindow::OnContentsToggled(IInspectable const&, RoutedEventArgs const&) { OnSearchChip(true); }

    void MainWindow::OnSearchChip(bool contents)
    {
        if (!m_active) return;
        auto clicked = contents ? ContentsToggle() : SubfoldersToggle();
        const bool on = clicked.IsChecked().Value();
        std::wstring text{ FilterBox().Text() };
        if (on)
        {
            // Switch from filtering (or the other kind of search) to searching below this folder.
            (contents ? SubfoldersToggle() : ContentsToggle()).IsChecked(false);
            m_active->filter.clear();
            ApplyFilter();
            if (!text.empty()) StartSearch(std::move(text), contents);
            else FilterBox().Focus(FocusState::Programmatic);
        }
        else
        {
            if (!m_active->search.empty()) EndSearch();
            m_active->filter = std::move(text);
            ApplyFilter();
        }
    }

    void MainWindow::StartSearch(std::wstring pattern, bool contents)
    {
        if (!m_active) return;
        if (InPlace())
        {
            // Nothing below these to search: filter what is shown instead.
            SubfoldersToggle().IsChecked(false);
            ContentsToggle().IsChecked(false);
            m_active->filter = std::move(pattern);
            ApplyFilter();
            return;
        }
        m_active->watcher.reset(); // results do not live-update
        m_active->search = std::move(pattern);
        m_active->contents = contents;
        m_active->filter.clear();
        m_active->stale = true;
        List().Opacity(0.4);
        StartLoad(m_active);
        FocusList();
    }

    void MainWindow::EndSearch()
    {
        if (!m_active || m_active->search.empty()) return;
        m_active->search.clear();
        m_active->contents = false;
        SubfoldersToggle().IsChecked(false);
        ContentsToggle().IsChecked(false);
        StartLoad(m_active); // back to the plain folder listing
    }

    void MainWindow::OnFindAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        FilterBox().Focus(FocusState::Programmatic);
        FilterBox().SelectAll();
        args.Handled(true);
    }

    void MainWindow::OnNewFolderClick(IInspectable const&, RoutedEventArgs const&) { CreateNewItem(true); }
    void MainWindow::OnNewTextFileClick(IInspectable const&, RoutedEventArgs const&) { CreateNewItem(false); }

    void MainWindow::OnViewOptionClick(IInspectable const&, RoutedEventArgs const&)
    {
        ApplyViewOptions(ShowHiddenItem().IsChecked(), ShowSystemItem().IsChecked(), ShowExtensionsItem().IsChecked());
    }

    void MainWindow::ApplyViewOptions(bool hidden, bool system, bool extensions)
    {
        const bool relist = hidden != m_showHidden || system != m_showSystem;
        ShowHiddenItem().IsChecked(hidden);
        ShowSystemItem().IsChecked(system);
        ShowExtensionsItem().IsChecked(extensions);
        m_showHidden = hidden;
        m_showSystem = system;
        m_showExtensions = extensions;
        SaveSettings();
        for (auto& [id, pane] : m_panes) pane->source->SetShowExtensions(m_showExtensions);
        if (relist)
        {
            // Hidden/system files change what is listed: reload open tabs (others reload when shown).
            for (auto const& tab : m_tabs)
            {
                if (PaneShowing(*tab)) StartLoad(tab);
                else tab->generation = 0;
            }
        }
        else
        {
            ApplyFilter(); // only the names' look changed
            for (auto& [id, pane] : m_panes)
            {
                if (id != m_pane) RefreshPane(*pane);
            }
        }
    }

    void MainWindow::LoadSettings()
    {
        try
        {
            auto values = Windows::Storage::ApplicationData::Current().LocalSettings().Values();
            auto read = [&](wchar_t const* key, bool fallback) {
                auto v = values.TryLookup(key);
                return v ? unbox_value<bool>(v) : fallback;
            };
            m_showHidden = read(L"showHidden", false);
            m_showSystem = read(L"showSystem", false);
            m_showExtensions = read(L"showExtensions", true);
            m_mica = read(L"mica", true);
            auto read_int = [&](wchar_t const* key, std::int32_t fallback) {
                auto v = values.TryLookup(key);
                return v ? unbox_value<std::int32_t>(v) : fallback;
            };
            m_theme = std::clamp(read_int(L"theme", 0), 0, 2);
            m_columns = read_int(L"columns", column_type);
            // "view" was 0 details, 1-3 small/medium/large icons; "viewMode" replaced it.
            if (values.HasKey(L"viewMode"))
            {
                m_viewMode = std::clamp(read_int(L"viewMode", 0), 0, 2);
                m_iconZoom = zoom_levels[nearest_zoom_index(read_int(L"iconZoom", 100))];
            }
            else if (const auto old = read_int(L"view", 0); old > 0)
            {
                m_viewMode = view_icons;
                m_iconZoom = old == 1 ? 75 : old == 2 ? 100 : 150;
            }
            m_defaultSort.key = static_cast<core::SortKey>(std::clamp(read_int(L"defaultSortKey", 0), 0, static_cast<int>(core::SortKey::Attributes)));
            m_defaultSort.ascending = read(L"defaultSortAscending", true);
            m_startMode = std::clamp(read_int(L"startMode", 0), 0, 3);
            m_pinnedFolded = read(L"pinnedFolded", false);
            m_detailsPanel = read(L"detailsPanel", false);
            m_folderSizes = read(L"folderSizes", true);
            m_verifyCopies = read(L"verifyCopies", false);
            m_detailsWidth = std::clamp(static_cast<double>(read_int(L"detailsWidth", 300)), min_details_width, max_details_width);
            m_drivesFolded = read(L"drivesFolded", false);
            if (auto v = values.TryLookup(L"startFolder")) m_startFolder = std::wstring{ unbox_value<hstring>(v) };
        }
        catch (...)
        {
        }
        ShowHiddenItem().IsChecked(m_showHidden);
        ShowSystemItem().IsChecked(m_showSystem);
        ShowExtensionsItem().IsChecked(m_showExtensions);
        for (auto& [id, pane] : m_panes) pane->source->SetShowExtensions(m_showExtensions); // (splits made later set it themselves)
    }

    // ---- details panel (design system: DetailsPanel) ------------------------------------------------

    namespace
    {
        bool is_text_file(std::wstring_view name)
        {
            static constexpr std::wstring_view text_types[]{
                L".txt", L".md", L".markdown", L".log", L".ini", L".cfg", L".conf", L".json", L".jsonc", L".xml", L".xaml",
                L".yml", L".yaml", L".toml", L".csv", L".tsv", L".c", L".cc", L".cpp", L".cxx", L".h", L".hpp", L".hxx",
                L".cs", L".js", L".mjs", L".ts", L".tsx", L".jsx", L".py", L".rs", L".go", L".java", L".kt", L".swift",
                L".rb", L".php", L".lua", L".ps1", L".psm1", L".psd1", L".bat", L".cmd", L".sh", L".css", L".scss", L".less",
                L".html", L".htm", L".svg", L".sql", L".idl", L".sln", L".vcxproj", L".csproj", L".props", L".targets",
                L".gitignore", L".gitattributes", L".editorconfig", L".manifest", L".appxmanifest", L".reg", L".nfo",
                L".srt", L".vtt", L".tex", L".rst", L".cmake", L".gradle", L".properties", L".env" };
            const auto ext = core::extension_of(name);
            std::wstring_view probe = ext.empty() ? name : ext; // ".gitignore" has no stem
            if (ext.empty() && !name.starts_with(L".")) return false;
            return std::any_of(std::begin(text_types), std::end(text_types), [&](std::wstring_view t) {
                return ::CompareStringOrdinal(t.data(), static_cast<int>(t.size()), probe.data(), static_cast<int>(probe.size()), TRUE) == CSTR_EQUAL;
            });
        }

        // The first lines of a text file, or nothing when it does not look like text.
        std::optional<std::wstring> read_text_preview(std::wstring const& path)
        {
            constexpr DWORD max_bytes = 16 * 1024;
            HANDLE file = ::CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                        OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (file == INVALID_HANDLE_VALUE) return std::nullopt;
            std::string bytes(max_bytes, '\0');
            DWORD got = 0;
            const BOOL read = ::ReadFile(file, bytes.data(), max_bytes, &got, nullptr);
            ::CloseHandle(file);
            if (!read) return std::nullopt;
            bytes.resize(got);
            std::wstring text;
            if (got >= 2 && static_cast<unsigned char>(bytes[0]) == 0xFF && static_cast<unsigned char>(bytes[1]) == 0xFE)
            {
                text.assign(reinterpret_cast<wchar_t const*>(bytes.data() + 2), (got - 2) / 2);
            }
            else
            {
                std::size_t start = 0;
                if (got >= 3 && bytes.compare(0, 3, "\xEF\xBB\xBF") == 0) start = 3;
                if (bytes.find('\0', start) != std::string::npos) return std::nullopt; // binary
                // A cut-off UTF-8 sequence at the end: drop the partial character.
                std::size_t end = bytes.size();
                while (end > start && end > bytes.size() - 4 && (static_cast<unsigned char>(bytes[end - 1]) & 0xC0) == 0x80) --end;
                if (end > start && (static_cast<unsigned char>(bytes[end - 1]) & 0xC0) == 0xC0) --end;
                const char* data = bytes.data() + start;
                const int length = static_cast<int>(end - start);
                UINT code_page = CP_UTF8;
                int chars = ::MultiByteToWideChar(code_page, MB_ERR_INVALID_CHARS, data, length, nullptr, 0);
                if (chars == 0 && length > 0)
                {
                    code_page = CP_ACP; // not UTF-8: the system's code page
                    chars = ::MultiByteToWideChar(code_page, 0, data, length, nullptr, 0);
                }
                text.resize(static_cast<std::size_t>(chars));
                if (chars > 0) ::MultiByteToWideChar(code_page, code_page == CP_UTF8 ? MB_ERR_INVALID_CHARS : 0, data, length, text.data(), chars);
            }
            // Tabs as four spaces, no carriage returns, at most 200 lines.
            std::wstring out;
            out.reserve(text.size());
            int lines = 0;
            for (wchar_t ch : text)
            {
                if (ch == L'\r') continue;
                if (ch == L'\t') { out += L"    "; continue; }
                if (ch == L'\n' && ++lines >= 200) break;
                out += ch;
            }
            return out;
        }

        std::wstring attribute_words(std::uint32_t attributes)
        {
            struct Word { std::uint32_t bit; wchar_t const* text; };
            static constexpr Word words[]{ { 0x1, L"Read-only" }, { 0x2, L"Hidden" }, { 0x4, L"System" }, { 0x20, L"Archive" },
                                           { 0x800, L"Compressed" }, { 0x4000, L"Encrypted" }, { 0x400, L"Link" }, { 0x1000, L"Offline" } };
            std::wstring out;
            for (auto const& w : words)
            {
                if (!(attributes & w.bit)) continue;
                if (!out.empty()) out += L", ";
                out += w.text;
            }
            return out.empty() ? std::wstring{ L"None" } : out;
        }

        std::wstring type_name_of(core::FileEntry const& entry)
        {
            if (entry.is_directory()) return L"Folder";
            SHFILEINFOW info{};
            const std::wstring probe = L"x" + std::wstring{ core::extension_of(entry.name) };
            if (::SHGetFileInfoW(probe.c_str(), FILE_ATTRIBUTE_NORMAL, &info, sizeof(info), SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES))
                return info.szTypeName;
            return L"File";
        }
    }

    double MainWindow::DetailsWidthFor(double card_width) const
    {
        if (card_width <= 0) return m_detailsWidth;
        return std::clamp(m_detailsWidth, min_details_width, std::max(min_details_width, card_width - min_list_width));
    }

    void MainWindow::OnDetailsPanelClick(IInspectable const&, RoutedEventArgs const&)
    {
        ToggleDetailsPanel();
    }

    void MainWindow::ToggleDetailsPanel()
    {
        m_detailsPanel = !m_detailsPanel;
        SaveSettings();
        ApplyDetailsPanel();
    }

    void MainWindow::ApplyDetailsPanel()
    {
        DetailsPanelItem().IsChecked(m_detailsPanel);
        for (auto& [id, pane] : m_panes)
        {
            auto& p = *pane;
            // Only where there is room for it next to the list.
            const double width = p.Card.ActualWidth();
            // Shown whenever the list can keep min_list_width next to the narrowest panel; a wide panel
            // gives way to the list (DetailsWidthFor) rather than disappearing.
            p.detailsShown = m_detailsPanel && (width <= 0 || width >= min_list_width + min_details_width);
            p.DetailsPanel.Width(DetailsWidthFor(width));
            p.DetailsPanel.Visibility(p.detailsShown ? Visibility::Visible : Visibility::Collapsed);
            if (!p.detailsShown) StopLivePreview(p);
            p.DetailsToggle.Background(dora_brush(m_detailsPanel ? L"DoraAccentFillBrush" : L"DoraClearBrush"));
            p.DetailsToggleIcon.Stroke(dora_brush(m_detailsPanel ? L"DoraAccentBrush" : L"DoraMutedBrush"));
            const auto keys = KeysText(L"view.detailsPanel");
            ToolTipService::SetToolTip(p.DetailsToggle, box_value(keys.empty() ? std::wstring{ L"Details panel" } : L"Details panel (" + keys + L")"));
            if (p.detailsShown) ScheduleDetails(p);
            UpdatePaneWidth(p); // the list is narrower (or wider) now: columns, search box
        }
    }

    void MainWindow::ScheduleDetails(Pane& pane)
    {
        if (!pane.detailsShown || pane.detailsPending) return;
        pane.detailsPending = true;
        // Once per burst of selection changes (a drag selection changes it many times).
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak(), id = pane.id]() {
            auto self = weak.get();
            if (!self) return;
            auto* p = self->PaneById(id);
            if (!p) return;
            p->detailsPending = false;
            if (p->detailsShown && p->tab) self->WithPane(*p, [&]() { self->UpdateDetails(); });
        });
    }

    void MainWindow::UpdateDetails()
    {
        auto& pane = P();
        if (!m_active) return;
        const auto generation = ++pane.detailsGeneration;
        const auto now = core::now_ticks();
        auto picked = SelectedEntries();
        std::wstring live; // a file to show with its Windows preview handler
        struct Finish // on every way out: start or stop the live preview
        {
            MainWindow& w;
            Pane& pane;
            std::wstring& live;
            ~Finish()
            {
                try
                {
                    if (live.empty()) w.StopLivePreview(pane);
                    else w.StartLivePreview(pane, live);
                }
                catch (...) // never out of a destructor
                {
                }
            }
        } finish{ *this, pane, live };

        pane.DetailsImage.Source(nullptr);
        pane.DetailsTextScroll.Visibility(Visibility::Collapsed);
        pane.DetailsText.Text(L"");
        pane.DetailsCount.Visibility(Visibility::Collapsed);
        pane.DetailsGlyph.Visibility(Visibility::Visible);
        pane.DetailsGlyph.Foreground(dora_brush(L"DoraMutedBrush"));
        auto facts = pane.DetailsFacts;
        facts.Children().Clear();
        facts.RowDefinitions().Clear();
        auto add_fact = [&](std::wstring const& label, std::wstring const& value) {
            if (value.empty()) return;
            const auto row = static_cast<std::int32_t>(facts.RowDefinitions().Size());
            facts.RowDefinitions().Append(RowDefinition{});
            TextBlock name;
            name.Text(label);
            name.FontSize(12);
            name.Foreground(dora_brush(L"DoraFaintBrush"));
            TextBlock text;
            text.Text(value);
            text.FontSize(12);
            text.TextWrapping(TextWrapping::Wrap);
            text.TextAlignment(TextAlignment::Right);
            text.HorizontalAlignment(HorizontalAlignment::Right);
            text.Foreground(dora_brush(L"DoraTextBrush"));
            text.IsTextSelectionEnabled(true);
            Grid::SetRow(name, row);
            Grid::SetRow(text, row);
            Grid::SetColumn(text, 1);
            facts.Children().Append(name);
            facts.Children().Append(text);
        };
        auto set_name = [&](std::wstring const& stem, std::wstring const& ext) {
            auto inlines = pane.DetailsName.Inlines();
            inlines.Clear();
            Documents::Run a;
            a.Text(stem);
            inlines.Append(a);
            if (!ext.empty())
            {
                Documents::Run b;
                b.Text(ext);
                b.Foreground(dora_brush(L"DoraFaintBrush"));
                b.FontWeight(Microsoft::UI::Text::FontWeights::Normal());
                inlines.Append(b);
            }
        };
        auto counts = [](std::size_t folders, std::size_t files) {
            std::wstring text;
            if (folders) text += group_digits(folders) + (folders == 1 ? L" folder" : L" folders");
            if (folders && files) text += L", ";
            if (files) text += group_digits(files) + (files == 1 ? L" file" : L" files");
            return text.empty() ? std::wstring{ L"Empty" } : text;
        };

        if (picked.empty())
        {
            // Nothing selected: the folder itself.
            const auto& tab = *m_active;
            set_name(app::places::is_virtual(tab.path) ? app::places::title_of(tab.path) : leaf_name(tab.path), L"");
            pane.DetailsType.Text(app::places::is_virtual(tab.path) ? L"" : L"Folder");
            std::size_t folders = 0, files = 0;
            if (tab.entries)
                for (auto const& e : *tab.entries) (e.is_directory() ? folders : files) += 1;
            pane.DetailsGlyph.Glyph(folders + files > 0 ? L"\uE8D5" : L"\uE8B7");
            pane.DetailsGlyph.Foreground(dora_brush(L"DoraFolderBrush"));
            add_fact(L"Contains", counts(folders, files));
            if (!tab.free_text.empty()) add_fact(L"Drive", tab.free_text);
            if (!app::places::is_virtual(tab.path)) add_fact(L"Location", tab.path);
            return;
        }

        if (picked.size() > 1)
        {
            std::size_t folders = 0, files = 0;
            std::uint64_t bytes = 0;
            bool all_sized = true;
            for (auto const& e : picked)
            {
                if (e.is_directory())
                {
                    ++folders;
                    if (e.sized) bytes += e.size;
                    else all_sized = false;
                }
                else
                {
                    ++files;
                    bytes += e.size;
                }
            }
            set_name(group_digits(picked.size()) + L" items", L"");
            pane.DetailsType.Text(counts(folders, files));
            pane.DetailsGlyph.Glyph(FileItem::GlyphFor(picked.front()));
            if (picked.front().is_directory()) pane.DetailsGlyph.Foreground(dora_brush(L"DoraFolderBrush"));
            pane.DetailsCount.Visibility(Visibility::Visible);
            pane.DetailsCountText.Text(group_digits(picked.size()));
            if (files || (folders && all_sized)) add_fact(folders && !all_sized ? L"Size of files" : L"Size", core::format_size(bytes));
            return;
        }

        // One item.
        const auto& e = picked.front();
        std::wstring name = e.name;
        std::wstring location;
        if (const auto slash = name.find_last_of(L'\\'); slash != std::wstring::npos)
        {
            location = name.substr(0, slash); // a search result: the sub-folder it is in
            name = name.substr(slash + 1);
        }
        const auto ext = e.is_directory() ? std::wstring_view{} : core::extension_of(name);
        set_name(name.substr(0, name.size() - ext.size()), m_showExtensions ? std::wstring{ ext } : std::wstring{});
        const bool place = e.tag != 0;
        pane.DetailsType.Text(place ? L"" : type_name_of(e));
        pane.DetailsGlyph.Glyph(FileItem::GlyphFor(e));
        if (e.is_directory()) pane.DetailsGlyph.Foreground(dora_brush(L"DoraFolderBrush"));
        if (!e.is_directory() && !place) add_fact(L"Size", core::format_size(e.size));
        if (e.is_directory() && e.sized && !place)
        {
            add_fact(L"Size", core::format_size(e.size));
            if (auto known = app::folder_sizes::Cached(join(m_active->path, e.name)))
            {
                std::size_t inner_folders = static_cast<std::size_t>(known->size.folders), inner_files = static_cast<std::size_t>(known->size.files);
                std::wstring text;
                if (inner_folders) text += group_digits(inner_folders) + (inner_folders == 1 ? L" folder" : L" folders");
                if (inner_folders && inner_files) text += L", ";
                if (inner_files) text += group_digits(inner_files) + (inner_files == 1 ? L" file" : L" files");
                add_fact(L"Contains", text.empty() ? std::wstring{ L"Empty" } : text);
            }
        }
        if (e.last_write) add_fact(L"Modified", core::format_relative_date(e.last_write, now));
        if (e.creation) add_fact(L"Created", core::format_relative_date(e.creation, now));
        if (!place) add_fact(L"Attributes", attribute_words(e.attributes));
        if (!location.empty()) add_fact(L"In", location);
        if (place || InPlace()) return;

        // Preview, off the UI thread: text, a thumbnail, or (folders) whether it holds anything.
        constexpr std::uint32_t offline = 0x1000;
        if (e.is_online_only() || (e.attributes & offline)) return; // never download a file to preview it
        const bool text = !e.is_directory() && e.size <= 8u * 1024 * 1024 && is_text_file(name);
        const auto path = join(m_active->path, e.name);
        // Documents (PDF, Office, fonts...): Windows' own preview, as in Explorer's preview pane.
        // Text keeps Dora's quicker text view. The thumbnail below shows until it is ready.
        if (!e.is_directory() && !text && app::PreviewHost::CanPreview(name)) live = path;
        LoadDetailsPreviewAsync(pane.id, generation, path, e.is_directory(), text);
    }

    fire_and_forget MainWindow::LoadDetailsPreviewAsync(std::uint32_t pane_id, std::uint64_t generation, std::wstring path, bool folder, bool text)
    {
        auto weak = get_weak();
        auto dispatcher = m_dispatcher;
        auto current = [weak, pane_id, generation]() -> Pane* {
            auto self = weak.get();
            if (!self) return nullptr;
            auto* pane = self->PaneById(pane_id);
            return pane && pane->detailsGeneration == generation ? pane : nullptr;
        };

        if (folder)
        {
            co_await resume_background();
            std::wstring pattern = join(path, L"*");
            WIN32_FIND_DATAW data{};
            bool any = false;
            HANDLE find = ::FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, 0);
            if (find != INVALID_HANDLE_VALUE)
            {
                do
                {
                    const std::wstring_view n{ data.cFileName };
                    if (n != L"." && n != L"..") { any = true; break; }
                } while (::FindNextFileW(find, &data));
                ::FindClose(find);
            }
            co_await wil::resume_foreground(dispatcher);
            if (auto* pane = current()) pane->DetailsGlyph.Glyph(any ? L"\uE8D5" : L"\uE8B7");
            co_return;
        }

        if (text)
        {
            co_await resume_background();
            auto preview = read_text_preview(path);
            co_await wil::resume_foreground(dispatcher);
            auto* pane = current();
            if (!pane) co_return;
            if (preview)
            {
                pane->DetailsText.Text(*preview);
                pane->DetailsTextScroll.Visibility(Visibility::Visible);
                pane->DetailsGlyph.Visibility(Visibility::Collapsed);
                co_return;
            }
            // Not text after all: fall through to a thumbnail.
        }

        // A thumbnail (or the file's own icon, large) from Dora.ShellHost.
        double scale = 1.0;
        if (auto self = weak.get(); self && self->Root().XamlRoot()) scale = self->Root().XamlRoot().RasterizationScale();
        const auto size = static_cast<std::uint32_t>(256 * scale);
        app::ThumbnailHost::Instance().Request(
            path, size, UINT64_MAX, // never dropped by the list's generations
            [dispatcher, current](std::vector<std::uint8_t> pixels, std::uint32_t width, std::uint32_t height) {
                if (pixels.empty()) return;
                dispatcher.TryEnqueue([current, pixels = std::move(pixels), width, height]() {
                    auto* pane = current();
                    if (!pane) return;
                    Media::Imaging::WriteableBitmap bitmap(static_cast<std::int32_t>(width), static_cast<std::int32_t>(height));
                    std::memcpy(bitmap.PixelBuffer().data(), pixels.data(), pixels.size());
                    bitmap.Invalidate();
                    pane->DetailsImage.Source(bitmap);
                    pane->DetailsGlyph.Visibility(Visibility::Collapsed);
                });
            });
    }

    // ---- live preview in the details panel (design system: DetailsPanel) -----------------------------

    void MainWindow::SetPreviewTall(Pane& pane, bool tall)
    {
        if (tall == pane.previewTall) return;
        pane.previewTall = tall;
        auto rows = pane.DetailsPanel.RowDefinitions();
        rows.GetAt(0).Height(tall ? GridLength{ 1, GridUnitType::Star } : GridLength{ 0, GridUnitType::Auto });
        rows.GetAt(1).Height(tall ? GridLength{ 0, GridUnitType::Auto } : GridLength{ 1, GridUnitType::Star });
        pane.DetailsInfo.MaxHeight(tall ? 260.0 : std::numeric_limits<double>::infinity());
        pane.DetailsPreview.Height(tall ? std::numeric_limits<double>::quiet_NaN() : 176.0);
    }

    RECT MainWindow::PreviewBounds(Pane& pane)
    {
        RECT rect{};
        auto root = Root().XamlRoot();
        if (!root || pane.DetailsPreview.Visibility() != Visibility::Visible) return rect;
        const double scale = root.RasterizationScale();
        const auto origin = pane.DetailsPreview.TransformToVisual(nullptr).TransformPoint({ 0, 0 });
        const auto size = pane.DetailsPreview.ActualSize();
        rect.left = static_cast<LONG>(std::lround(origin.X * scale));
        rect.top = static_cast<LONG>(std::lround(origin.Y * scale));
        rect.right = static_cast<LONG>(std::lround((origin.X + size.x) * scale));
        rect.bottom = static_cast<LONG>(std::lround((origin.Y + size.y) * scale));
        return rect;
    }

    void MainWindow::StartLivePreview(Pane& pane, std::wstring const& path)
    {
        if (pane.preview && pane.preview->Active() && same_path(pane.previewPath, path)) return; // already showing it
        if (!pane.preview)
        {
            pane.preview = std::make_unique<app::PreviewHost>(
                m_hwnd, [weak = get_weak(), dispatcher = m_dispatcher, id = pane.id](std::uint64_t generation, bool ok) {
                    dispatcher.TryEnqueue([weak, id, generation, ok]() {
                        auto self = weak.get();
                        if (!self) return;
                        auto* p = self->PaneById(id);
                        if (!p || !p->preview || p->previewGeneration != generation) return;
                        if (ok)
                        {
                            p->preview->Move(self->PreviewBounds(*p));
                            p->preview->Reveal(generation);
                        }
                        else
                        {
                            self->StopLivePreview(*p); // the thumbnail stays
                        }
                    });
                });
        }
        SetPreviewTall(pane, true);
        pane.DetailsPanel.UpdateLayout(); // the block's new size, for the preview window
        auto color = [](Media::Brush const& brush, COLORREF fallback) {
            if (auto solid = brush.try_as<Media::SolidColorBrush>())
            {
                const auto c = solid.Color();
                return RGB(c.R, c.G, c.B);
            }
            return fallback;
        };
        const COLORREF background = color(pane.DetailsPreview.Background(), RGB(35, 35, 40));
        const COLORREF text = color(pane.DetailsName.Foreground(), RGB(236, 236, 238));
        double scale = 1.0;
        if (auto root = Root().XamlRoot()) scale = root.RasterizationScale();
        pane.previewPath = path;
        pane.previewGeneration = pane.preview->Show(path, PreviewBounds(pane), background, text, static_cast<int>(std::lround(12 * scale)));
        if (!m_previewTimer)
        {
            m_previewTimer = m_dispatcher.CreateTimer();
            m_previewTimer.Interval(std::chrono::milliseconds(100));
            m_previewTimer.Tick([weak = get_weak()](auto&&, auto&&) {
                if (auto self = weak.get()) self->SyncPreviews();
            });
        }
        m_previewTimer.Start();
    }

    void MainWindow::StopLivePreview(Pane& pane)
    {
        if (pane.preview) pane.preview->Clear();
        pane.previewPath.clear();
        pane.previewGeneration = 0;
        SetPreviewTall(pane, false);
    }

    // Keeps each preview window on its block (the panel moves with resizes, splits, scrolling of
    // the window layout) and out of the way of menus, tooltips and dialogs drawn over it: XAML
    // cannot draw above a window.
    void MainWindow::SyncPreviews()
    {
        bool any = false;
        auto root = Root().XamlRoot();
        for (auto& [id, p] : m_panes)
        {
            if (!p->preview || !p->preview->Active()) continue;
            any = true;
            const auto bounds = PreviewBounds(*p);
            p->preview->Move(bounds);
            bool covered = m_dialogOpen;
            if (!covered && root)
            {
                const double scale = root.RasterizationScale();
                for (auto const& popup : Media::VisualTreeHelper::GetOpenPopupsForXamlRoot(root))
                {
                    auto child = popup.Child().try_as<FrameworkElement>();
                    if (!child) continue;
                    try
                    {
                        const auto at = child.TransformToVisual(nullptr).TransformPoint({ 0, 0 });
                        const auto size = child.ActualSize();
                        RECT area{ static_cast<LONG>(at.X * scale), static_cast<LONG>(at.Y * scale),
                                   static_cast<LONG>((at.X + size.x) * scale), static_cast<LONG>((at.Y + size.y) * scale) };
                        RECT overlap{};
                        if (::IntersectRect(&overlap, &area, &bounds))
                        {
                            covered = true;
                            break;
                        }
                    }
                    catch (...)
                    {
                    }
                }
            }
            p->preview->SetHidden(covered);
        }
        if (!any && m_previewTimer) m_previewTimer.Stop();
    }

    void MainWindow::HookDetailsGrip(Pane& pane)
    {
        auto grip = pane.DetailsGrip;
        auto line = pane.DetailsGripLine;
        try
        {
            grip.as<IUIElementProtected>().ProtectedCursor(
                Microsoft::UI::Input::InputSystemCursor::Create(Microsoft::UI::Input::InputSystemCursorShape::SizeWestEast));
        }
        catch (...)
        {
        }
        struct Drag
        {
            bool on = false;
            double start_x = 0;
            double start_width = 0;
        };
        auto drag = std::make_shared<Drag>();
        const auto id = pane.id;
        grip.PointerEntered([line](auto&&, auto&&) { line.Opacity(0.8); });
        grip.PointerExited([line, drag](auto&&, auto&&) { if (!drag->on) line.Opacity(0); });
        grip.PointerPressed([this, drag, id](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            auto* p = PaneById(id);
            if (!p || !sender.as<UIElement>().CapturePointer(args.Pointer())) return;
            drag->on = true;
            drag->start_x = args.GetCurrentPoint(p->Card).Position().X;
            drag->start_width = p->DetailsPanel.ActualWidth() > 0 ? p->DetailsPanel.ActualWidth() : m_detailsWidth;
            args.Handled(true);
        });
        grip.PointerMoved([this, drag, id](IInspectable const&, PointerRoutedEventArgs const& args) {
            if (!drag->on) return;
            auto* p = PaneById(id);
            if (!p) return;
            const double card = p->Card.ActualWidth();
            const double x = args.GetCurrentPoint(p->Card).Position().X;
            // The list keeps at least min_list_width; the panel stays between 240 and 900 px.
            const double widest = std::max(min_details_width, std::min(max_details_width, card - min_list_width));
            const double width = std::round(std::clamp(drag->start_width - (x - drag->start_x), min_details_width, widest));
            if (width == m_detailsWidth) return;
            m_detailsWidth = width;
            for (auto& [pid, other] : m_panes) UpdatePaneWidth(*other);
            SyncPreviews();
        });
        auto end = [this, drag, line](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            if (!drag->on) return;
            drag->on = false;
            sender.as<UIElement>().ReleasePointerCapture(args.Pointer());
            line.Opacity(0);
            SaveSettings();
        };
        grip.PointerReleased(end);
        grip.PointerCaptureLost([drag, line](auto&&, auto&&) {
            drag->on = false;
            line.Opacity(0);
        });
    }

    // ---- sidebar sections fold (design system: Sidebar) ---------------------------------------------

    void MainWindow::ApplySidebarFolds()
    {
        PinnedPanel().Visibility(m_pinnedFolded ? Visibility::Collapsed : Visibility::Visible);
        if (m_pinnedFolded) PinHint().Visibility(Visibility::Collapsed);
        else PinHint().Visibility(m_pins.empty() ? Visibility::Visible : Visibility::Collapsed);
        PinnedChevron().Glyph(m_pinnedFolded ? L"\uE76C" : L"\uE70D");
        DrivesPanel().Visibility(m_drivesFolded ? Visibility::Collapsed : Visibility::Visible);
        DrivesChevron().Glyph(m_drivesFolded ? L"\uE76C" : L"\uE70D");
    }

    void MainWindow::OnPinnedHeaderTapped(IInspectable const&, TappedRoutedEventArgs const&)
    {
        m_pinnedFolded = !m_pinnedFolded;
        SaveSettings();
        ApplySidebarFolds();
    }

    void MainWindow::OnDrivesHeaderTapped(IInspectable const&, TappedRoutedEventArgs const&)
    {
        m_drivesFolded = !m_drivesFolded;
        SaveSettings();
        ApplySidebarFolds();
    }

    void MainWindow::OnSectionPointerEntered(IInspectable const& sender, PointerRoutedEventArgs const&)
    {
        sender.as<Grid>().Background(dora_brush(L"DoraActiveBrush"));
    }

    void MainWindow::OnSectionPointerExited(IInspectable const& sender, PointerRoutedEventArgs const&)
    {
        sender.as<Grid>().Background(dora_brush(L"DoraClearBrush"));
    }

    void MainWindow::SaveSettings()
    {
        try
        {
            auto values = Windows::Storage::ApplicationData::Current().LocalSettings().Values();
            values.Insert(L"showHidden", box_value(m_showHidden));
            values.Insert(L"showSystem", box_value(m_showSystem));
            values.Insert(L"showExtensions", box_value(m_showExtensions));
            values.Insert(L"mica", box_value(m_mica));
            values.Insert(L"theme", box_value(m_theme));
            values.Insert(L"columns", box_value(m_columns));
            values.Insert(L"viewMode", box_value(m_viewMode));
            values.Insert(L"iconZoom", box_value(m_iconZoom));
            values.Insert(L"defaultSortKey", box_value(static_cast<std::int32_t>(m_defaultSort.key)));
            values.Insert(L"defaultSortAscending", box_value(m_defaultSort.ascending));
            values.Insert(L"startMode", box_value(m_startMode));
            values.Insert(L"pinnedFolded", box_value(m_pinnedFolded));
            values.Insert(L"detailsPanel", box_value(m_detailsPanel));
            values.Insert(L"folderSizes", box_value(m_folderSizes));
            values.Insert(L"verifyCopies", box_value(m_verifyCopies));
            values.Insert(L"detailsWidth", box_value(static_cast<std::int32_t>(m_detailsWidth)));
            values.Insert(L"drivesFolded", box_value(m_drivesFolded));
            values.Insert(L"startFolder", box_value(hstring{ m_startFolder }));
        }
        catch (...)
        {
        }
    }

    // ---- inline rename and type-ahead ---------------------------------------------------------

    void MainWindow::BeginRename(std::int32_t index)
    {
        if (!m_active || index < 0 || InPlace()) return;
        StopLivePreview(P()); // a preview handler may hold the file open
        auto entry = m_source->EntryAt(static_cast<std::uint32_t>(index));
        if (!entry) return;
        // Search results carry "sub\name": rename inside that sub-folder.
        std::wstring name = entry->name, folder = m_active->path;
        if (const auto slash = name.find_last_of(L'\\'); slash != std::wstring::npos)
        {
            folder = join(folder, name.substr(0, slash));
            name = name.substr(slash + 1);
        }
        m_renameIndex = index;
        m_renameFolder = folder;
        m_renameOld = name;
        const bool is_folder = entry->is_directory();
        List().ScrollIntoView(m_source->GetAt(static_cast<std::uint32_t>(index)));
        // Place it once the row is in view.
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak(), index, name, is_folder]() {
            auto self = weak.get();
            if (!self || self->m_renameIndex != index) return;
            auto box = self->RenameBox();
            // Exactly where the row shows its name, in the same font: the name itself becomes
            // editable (it hides meanwhile, SetRenaming), with no box of its own.
            auto container = self->List().ContainerFromIndex(index).try_as<ListViewItem>();
            auto root = container ? container.ContentTemplateRoot().try_as<FrameworkElement>() : nullptr;
            auto name_text = root ? root.FindName(L"NameText").try_as<TextBlock>() : nullptr;
            if (!name_text) return;
            const bool tiles = self->ViewMode() == view_icons;
            const auto at = name_text.TransformToVisual(self->MarqueeLayer()).TransformPoint({ 0, 0 });
            const double list_right = self->List().ActualWidth() - 8;
            box.FontSize(name_text.FontSize());
            box.TextAlignment(tiles ? TextAlignment::Center : TextAlignment::Left);
            box.HorizontalTextAlignment(tiles ? TextAlignment::Center : TextAlignment::Left); // the one TextBox honours (tiles: centred like the name)
            box.TextWrapping(tiles ? TextWrapping::Wrap : TextWrapping::NoWrap);
            double width = name_text.ActualWidth();
            if (self->ViewMode() == view_columns) width = std::max(width, 320.0); // long names may run over the next column
            else if (!tiles) width = std::max(width + 24, 320.0);                 // Details: room to type a longer name
            width = std::min(width, std::max(80.0, list_right - at.X));
            Canvas::SetLeft(box, at.X);
            box.Width(width);
            box.Height(std::numeric_limits<double>::quiet_NaN());
            // Tiles: the box is as wide as the text and centred under the picture, like the name
            // (and follows it while typing, FitRenameBox); the text box itself does not centre.
            // (The tile, not the name's text block: the name is always centred in its tile.)
            const auto tile_at = container.TransformToVisual(self->MarqueeLayer()).TransformPoint({ 0, 0 });
            self->m_renameCenterX = tiles ? tile_at.X + container.ActualWidth() / 2 : -1;
            self->m_renameMaxWidth = container.ActualWidth() - 8;
            self->m_source->SetRenaming(index, true);
            box.Visibility(Visibility::Visible);
            box.Text(name);
            self->FitRenameBox();
            box.UpdateLayout(); // its template exists from here on
            // Vertically: its line on the name's line (rows), or from the name's top (tiles).
            Canvas::SetTop(box, tiles ? at.Y : at.Y + (name_text.ActualHeight() - box.ActualHeight()) / 2);
            // No clear (x) button: it is a name being edited, not a search field.
            for (auto node : { box.as<DependencyObject>() })
            {
                std::vector<DependencyObject> stack{ node };
                while (!stack.empty())
                {
                    auto d = stack.back();
                    stack.pop_back();
                    if (auto button = d.try_as<Button>(); button && button.Name() == L"DeleteButton")
                    {
                        button.Width(0);
                        button.MinWidth(0);
                        button.Opacity(0);
                        button.IsHitTestVisible(false);
                        button.IsTabStop(false);
                    }
                    const auto count = Media::VisualTreeHelper::GetChildrenCount(d);
                    for (std::int32_t i = 0; i < count; ++i) stack.push_back(Media::VisualTreeHelper::GetChild(d, i));
                }
            }
            box.Focus(FocusState::Programmatic);
            // Select the name without its extension, so typing keeps ".docx" (folders: everything).
            const auto ext = is_folder ? std::wstring_view{} : core::extension_of(name);
            box.Select(0, static_cast<std::int32_t>(name.size() - ext.size()));
        });
    }

    void MainWindow::FitRenameBox()
    {
        if (m_renameCenterX < 0) return; // rows: the box keeps its width
        auto box = RenameBox();
        TextBlock probe;
        probe.FontSize(box.FontSize());
        probe.FontFamily(box.FontFamily());
        probe.Text(box.Text());
        probe.Measure({ std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity() });
        const double width = std::clamp(probe.DesiredSize().Width + 6.0, 24.0, m_renameMaxWidth); // + the caret
        Canvas::SetLeft(box, m_renameCenterX - width / 2);
        box.Width(width);
    }

    void MainWindow::EndRename(bool commit)
    {
        if (m_renameIndex < 0) return;
        const auto folder = m_renameFolder, old_name = m_renameOld;
        std::wstring new_name{ RenameBox().Text() };
        m_source->SetRenaming(m_renameIndex, false);
        m_renameIndex = -1;
        RenameBox().Visibility(Visibility::Collapsed);
        while (!new_name.empty() && (new_name.back() == L' ' || new_name.back() == L'.')) new_name.pop_back(); // as Windows does
        if (commit && !new_name.empty() && new_name != old_name && new_name.find_first_of(L"\\/:*?\"<>|") == std::wstring::npos)
        {
            app::shell::Rename(m_hwnd, folder, old_name, new_name);
            // The live update that follows shows it; keep it selected under its new name.
            if (m_active && same_path(folder, m_active->path)) m_active->select_after_load = new_name;
        }
        FocusList();
    }

    void MainWindow::OnRenameKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        if (args.Key() == Windows::System::VirtualKey::Enter)
        {
            std::wstring typed{ RenameBox().Text() };
            if (typed.find_first_of(L"\\/:*?\"<>|") != std::wstring::npos)
            {
                ::MessageBeep(MB_ICONWARNING); // not allowed in file names; keep editing
            }
            else EndRename(true);
            args.Handled(true);
        }
        else if (args.Key() == Windows::System::VirtualKey::Escape)
        {
            EndRename(false);
            args.Handled(true);
        }
    }

    void MainWindow::OnRenameLostFocus(IInspectable const&, RoutedEventArgs const&)
    {
        EndRename(true); // clicking elsewhere keeps the new name, like Explorer
    }

    void MainWindow::OnRenameAccelerator(Accelerator const&, AcceleratorArgs const& args)
    {
        if (SelectedCount() > 1 && !InPlace()) OpenBatchRename();
        else if (List().SelectedRanges().Size() > 0) BeginRename(List().SelectedIndex());
        args.Handled(true);
    }

    void MainWindow::OnFileListCharacterReceived(UIElement const&, CharacterReceivedRoutedEventArgs const& args)
    {
        // Type-ahead: letters jump to the first name starting with them; the same letter again
        // moves on to the next match. A pause of a second starts over.
        const wchar_t ch = args.Character();
        if (ch < L' ' || ::GetKeyState(VK_CONTROL) < 0 || ::GetKeyState(VK_MENU) < 0 || m_renameIndex >= 0) return;
        // Typing into a text box (path, search, rename) is not type-ahead.
        for (auto node = args.OriginalSource().try_as<DependencyObject>(); node; node = Media::VisualTreeHelper::GetParent(node))
        {
            if (node.try_as<TextBox>() || node.try_as<AutoSuggestBox>()) return;
        }
        const auto now = clock::now();
        if (now - m_typeAheadAt > std::chrono::milliseconds(1000)) m_typeAhead.clear();
        m_typeAheadAt = now;
        const bool repeat = m_typeAhead.size() == 1 && m_typeAhead[0] == ch;
        if (!repeat) m_typeAhead += ch;

        const auto count = static_cast<std::int32_t>(m_source->Size());
        if (count == 0) return;
        const auto current = std::max(0, List().SelectedIndex());
        const std::int32_t first = repeat ? current + 1 : current;
        for (std::int32_t step = 0; step < count; ++step)
        {
            const auto i = (first + step) % count;
            auto e = m_source->EntryAt(static_cast<std::uint32_t>(i));
            if (e && e->name.size() >= m_typeAhead.size() &&
                ::CompareStringOrdinal(e->name.c_str(), static_cast<int>(m_typeAhead.size()), m_typeAhead.c_str(),
                                       static_cast<int>(m_typeAhead.size()), TRUE) == CSTR_EQUAL)
            {
                List().SelectedIndex(i);
                List().ScrollIntoView(m_source->GetAt(static_cast<std::uint32_t>(i)));
                // Move the keyboard cursor too, so arrows continue from here (and no stale outline).
                List().UpdateLayout();
                if (auto row = List().ContainerFromIndex(i).try_as<Control>()) row.Focus(FocusState::Keyboard);
                break;
            }
        }
        args.Handled(true);
    }


    // ---- This PC, Recycle Bin, Network ---------------------------------------------------------

    bool MainWindow::InPlace() const
    {
        return m_active && app::places::is_virtual(m_active->path);
    }

    std::vector<app::places::Item> MainWindow::SelectedPlaceItems()
    {
        std::vector<app::places::Item> out;
        for (auto const& e : SelectedEntries())
        {
            if (auto place = m_source->PlaceItemOf(e)) out.push_back(*place);
        }
        return out;
    }

    void MainWindow::RefreshTabsShowing(std::wstring path)
    {
        for (auto const& tab : m_tabs)
        {
            if (!same_path(tab->path, path)) continue;
            if (PaneShowing(*tab)) StartLoad(tab, true);
            else tab->generation = 0; // reloads when shown
        }
    }

    MenuFlyout MainWindow::BuildPlaceItemMenu(std::vector<core::FileEntry> const& picked)
    {
        MenuFlyout menu;
        auto add = [&](wchar_t const* text, wchar_t const* glyph, wchar_t const* keys, std::function<void(MainWindow&)> action) {
            MenuFlyoutItem item;
            item.Text(text);
            if (glyph)
            {
                FontIcon icon;
                icon.Glyph(glyph);
                icon.Foreground(dora_brush(L"DoraMutedBrush")); // menu icons are quieter than labels
                item.Icon(icon);
            }
            if (keys) item.KeyboardAcceleratorTextOverride(keys);
            item.Click([weak = get_weak(), action](auto&&, auto&&) {
                if (auto self = weak.get()) action(*self);
            });
            menu.Items().Append(item);
        };
        const auto path = m_active->path;
        std::vector<app::shell::IdList> ids;
        std::wstring first_target;
        for (auto const& e : picked)
        {
            if (auto place = m_source->PlaceItemOf(e))
            {
                ids.push_back(place->id);
                if (first_target.empty()) first_target = place->target;
            }
        }
        auto refresh_after = [path](MainWindow& w) {
            return [weak = w.get_weak(), dispatcher = w.m_dispatcher, path] {
                dispatcher.TryEnqueue([weak, path] { if (auto self = weak.get()) self->RefreshTabsShowing(path); });
            };
        };

        if (app::places::kind_of(path) == app::places::Kind::RecycleBin)
        {
            add(L"Restore", L"\uE777", nullptr, [ids, refresh_after](MainWindow& w) {
                app::shell::InvokeVerbOnIds(w.m_hwnd, ids, "undelete", refresh_after(w));
            });
            add(L"Delete permanently", L"\uE74D", L"Del", [](MainWindow& w) { w.DeleteSelection(true); });
            menu.Items().Append(MenuFlyoutSeparator{});
            add(L"Properties", L"\uE946", nullptr, [](MainWindow& w) { w.ShowProperties(); });
            return menu;
        }

        add(L"Open", L"\uE8E5", L"Enter", [](MainWindow& w) { w.OpenSelected(); });
        if (picked.size() == 1 && !first_target.empty())
            add(L"Open in new tab", L"\uE8A7", nullptr, [first_target](MainWindow& w) { w.AddTab(first_target, w.m_active->sort, true); });
        menu.Items().Append(MenuFlyoutSeparator{});
        if (!first_target.empty()) add(L"Copy path", L"\uE71B", KeysText(L"file.copyPath").c_str(), [](MainWindow& w) { w.CopyPaths(false); });
        add(L"Properties", L"\uE946", nullptr, [](MainWindow& w) { w.ShowProperties(); });
        return menu;
    }

    MenuFlyout MainWindow::BuildPlaceBackgroundMenu()
    {
        MenuFlyout menu;
        const auto path = m_active->path;
        auto add = [&](wchar_t const* text, wchar_t const* glyph, wchar_t const* keys, std::function<void(MainWindow&)> action) {
            MenuFlyoutItem item;
            item.Text(text);
            if (glyph)
            {
                FontIcon icon;
                icon.Glyph(glyph);
                icon.Foreground(dora_brush(L"DoraMutedBrush")); // menu icons are quieter than labels
                item.Icon(icon);
            }
            if (keys) item.KeyboardAcceleratorTextOverride(keys);
            item.Click([weak = get_weak(), action](auto&&, auto&&) {
                if (auto self = weak.get()) action(*self);
            });
            menu.Items().Append(item);
        };
        if (app::places::kind_of(path) == app::places::Kind::RecycleBin)
        {
            const bool empty = !m_active->entries || m_active->entries->empty();
            if (!empty)
            {
                add(L"Empty Recycle Bin", L"\uE74D", nullptr, [path](MainWindow& w) {
                    app::shell::EmptyRecycleBin(w.m_hwnd, [weak = w.get_weak(), dispatcher = w.m_dispatcher, path] {
                        dispatcher.TryEnqueue([weak, path] { if (auto self = weak.get()) self->RefreshTabsShowing(path); });
                    });
                });
                add(L"Restore all", L"\uE777", nullptr, [path](MainWindow& w) {
                    std::vector<app::shell::IdList> ids;
                    if (w.m_active && w.m_active->place_items)
                    {
                        for (auto const& place : *w.m_active->place_items) ids.push_back(place.id);
                    }
                    app::shell::InvokeVerbOnIds(w.m_hwnd, std::move(ids), "undelete", [weak = w.get_weak(), dispatcher = w.m_dispatcher, path] {
                        dispatcher.TryEnqueue([weak, path] { if (auto self = weak.get()) self->RefreshTabsShowing(path); });
                    });
                });
                menu.Items().Append(MenuFlyoutSeparator{});
            }
        }
        add(L"Refresh", L"\uE72C", L"F5", [](MainWindow& w) { if (w.m_active) w.StartLoad(w.m_active); });
        return menu;
    }


    // ---- theme and settings --------------------------------------------------------------------

    namespace
    {
        struct PaletteEntry
        {
            wchar_t const* key;
            std::uint32_t dark;  // 0xAARRGGBB
            std::uint32_t light;
        };
        // One brush object per key (App.xaml); ApplyTheme recolours them in place, so everything
        // that uses them (XAML and code-built elements alike) follows without being rebuilt.
        constexpr PaletteEntry palette[]{
            { L"DoraWindowBrush", 0xFF141416, 0xFFEDEDF0 },
            { L"DoraSurfaceBrush", 0xFF1B1B1F, 0xFFFBFBFC },
            { L"DoraRaisedBrush", 0xFF232328, 0xFFEEEEF2 },
            { L"DoraHoverBrush", 0xFF222227, 0xFFF0F0F4 },
            { L"DoraActiveBrush", 0xFF1F1F23, 0xFFE9E9EE },
            { L"DoraTextBrush", 0xFFECECEE, 0xFF1B1B1F },
            { L"DoraMutedBrush", 0xFF9C9CA6, 0xFF5A5A64 },
            { L"DoraFaintBrush", 0xFF8A8A94, 0xFF73737D },
            { L"DoraDividerBrush", 0xFF4A4A52, 0xFFB4B4BC },
            { L"DoraAccentBrush", 0xFF9D8CFF, 0xFF6A55E6 },
            { L"DoraFolderBrush", 0xFFB8ADFF, 0xFF7B69EE },
            { L"DoraSelectionBrush", 0xFF322F47, 0xFFE3DEFF },
            { L"DoraSelectionHoverBrush", 0xFF38354F, 0xFFD8D1FF },
            { L"DoraTabHoverBrush", 0xFF1A1A1D, 0xFFE4E4E9 },
            { L"DoraPressedBrush", 0xFF26262B, 0xFFE2E2E8 },
            { L"DoraPressedStrongBrush", 0xFF2C2C32, 0xFFDADAE1 },
            { L"DoraDisabledBrush", 0xFF5E5E66, 0xFFA6A6AE },
            { L"DoraOutlineBrush", 0xFF55555F, 0xFF9C9CA8 },
            { L"DoraGhost1Brush", 0xFF26262C, 0xFFEFEFF3 },
            { L"DoraGhost2Brush", 0xFF2A2A31, 0xFFF5F5F8 },
            { L"DoraGhost3Brush", 0xFF2F2F37, 0xFFFFFFFF },
            { L"DoraGhostBorderBrush", 0xFF3A3A42, 0xFFD2D2DA },
            { L"DoraGhostBorderStrongBrush", 0xFF45454E, 0xFFC2C2CC },
            { L"DoraAccentFillBrush", 0x1F9D8CFF, 0x1F6A55E6 },
            { L"DoraAccentFillStrongBrush", 0x269D8CFF, 0x266A55E6 },
            { L"DoraTrackBrush", 0xFF2A2A30, 0xFFD9D9E0 },
            { L"DoraCloseHoverBrush", 0xFF2A2A31, 0xFFDEDEE4 },
            { L"DoraWarnBrush", 0xFFF2A65A, 0xFFB86614 },
            { L"DoraDangerBrush", 0xFFF2685F, 0xFFC4312A },
            // Floating surfaces (menus, tooltips, suggestion lists) and dialogs; see App.xaml.
            { L"DoraOverlayBrush", 0xFF202025, 0xFFFFFFFF },
            { L"DoraOverlayBorderBrush", 0xFF33333B, 0xFFDCDCE3 },
            { L"DoraOverlayHoverBrush", 0xFF2B2B32, 0xFFEFEFF4 },
            { L"DoraOverlayPressedBrush", 0xFF323239, 0xFFE6E6ED },
            { L"DoraAccentHoverBrush", 0xFFB0A2FF, 0xFF5B47D6 },
            { L"DoraAccentPressedBrush", 0xFF8A78F5, 0xFF4F3CC4 },
            { L"DoraOnAccentBrush", 0xFF141416, 0xFFFFFFFF },
            { L"DoraSmokeBrush", 0x73000000, 0x33141416 },
            { L"DoraSplitOutlineBrush", 0x739D8CFF, 0x806A55E6 }, // the active split's card edge
        };

        Windows::UI::Color argb(std::uint32_t v)
        {
            return Microsoft::UI::ColorHelper::FromArgb(static_cast<std::uint8_t>(v >> 24), static_cast<std::uint8_t>(v >> 16),
                                                        static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v));
        }
    }

    void MainWindow::ApplyTheme()
    {
        Root().RequestedTheme(m_theme == 1 ? ElementTheme::Light : m_theme == 2 ? ElementTheme::Dark : ElementTheme::Default);
        const bool dark = Root().ActualTheme() == ElementTheme::Dark;
        const bool mica = m_mica && Microsoft::UI::Composition::SystemBackdrops::MicaController::IsSupported();

        auto resources = Application::Current().Resources();
        for (auto const& entry : palette)
        {
            auto brush = resources.Lookup(box_value(entry.key)).try_as<Media::SolidColorBrush>();
            if (!brush) continue;
            std::uint32_t color = dark ? entry.dark : entry.light;
            if (mica && std::wstring_view{ entry.key } == L"DoraWindowBrush") color &= 0x00FFFFFF; // let Mica show through
            brush.Color(argb(color));
        }

        if (mica)
        {
            if (!SystemBackdrop()) SystemBackdrop(Media::MicaBackdrop{});
        }
        else SystemBackdrop(nullptr);

        auto title_bar = AppWindow().TitleBar();
        auto color_of = [&](wchar_t const* key) {
            for (auto const& entry : palette)
            {
                if (std::wstring_view{ entry.key } == key) return argb(dark ? entry.dark : entry.light);
            }
            return Microsoft::UI::Colors::Transparent();
        };
        title_bar.ButtonForegroundColor(color_of(L"DoraMutedBrush"));
        title_bar.ButtonInactiveForegroundColor(color_of(L"DoraFaintBrush"));
        title_bar.ButtonHoverBackgroundColor(color_of(L"DoraPressedBrush"));
        title_bar.ButtonHoverForegroundColor(color_of(L"DoraTextBrush"));
        title_bar.ButtonPressedBackgroundColor(color_of(L"DoraPressedStrongBrush"));
        title_bar.ButtonPressedForegroundColor(color_of(L"DoraTextBrush"));
        app::SetMenuTheme(dark);
        UpdatePaneLooks();
    }

    std::wstring MainWindow::StartLocation() const
    {
        switch (m_startMode)
        {
        case 2: return app::places::this_pc;
        case 3:
            if (!m_startFolder.empty()) return m_startFolder;
            [[fallthrough]];
        default: return known_folder(FOLDERID_Profile);
        }
    }

    void MainWindow::OnSettingsClick(IInspectable const&, RoutedEventArgs const&) { OpenSettings(); }

    std::int64_t MainWindow::SelectedCount()
    {
        std::int64_t count = 0;
        for (auto const& range : List().SelectedRanges()) count += static_cast<std::int64_t>(range.Length());
        return count;
    }

    namespace
    {
        // Why a file action failed, in a few words (design system: Writing).
        std::wstring failure_reason(std::uint32_t error)
        {
            switch (error)
            {
            case ERROR_ACCESS_DENIED: return L"Access denied";
            case ERROR_SHARING_VIOLATION:
            case ERROR_LOCK_VIOLATION:
            case ERROR_USER_MAPPED_FILE: return L"In use by another app";
            case ERROR_DISK_FULL:
            case ERROR_HANDLE_DISK_FULL: return L"Disk full";
            case ERROR_FILE_NOT_FOUND:
            case ERROR_PATH_NOT_FOUND: return L"Not there any more";
            case ERROR_ALREADY_EXISTS:
            case ERROR_FILE_EXISTS: return L"Already exists";
            case ERROR_FILENAME_EXCED_RANGE: return L"Path too long";
            case ERROR_WRITE_PROTECT: return L"The disk is write-protected";
            case ERROR_NOT_READY: return L"The drive isn't ready";
            case ERROR_BAD_NETPATH:
            case ERROR_NETNAME_DELETED:
            case ERROR_UNEXP_NET_ERR: return L"The network location isn't answering";
            case ERROR_INVALID_NAME: return L"Not a valid name";
            case core::transfer_error_into_itself: return L"Can't go inside itself";
            case core::transfer_error_mismatch: return L"Copy didn't match";
            case core::transfer_error_folder_link: return L"Folder link (junction)";
            case core::transfer_error_type_clash: return L"A file and a folder share the name";
            default: break;
            }
            wchar_t* text = nullptr;
            ::FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0,
                             reinterpret_cast<wchar_t*>(&text), 0, nullptr);
            std::wstring reason = text ? text : L"";
            if (text) ::LocalFree(text);
            while (!reason.empty() && (reason.back() == L'\n' || reason.back() == L'\r' || reason.back() == L'.' || reason.back() == L' '))
                reason.pop_back();
            return reason.empty() ? L"Error " + std::to_wstring(error) : reason;
        }

        std::wstring rename_problem_text(core::RenameProblem problem)
        {
            switch (problem)
            {
            case core::RenameProblem::Empty: return L"Empty";
            case core::RenameProblem::InvalidCharacter: return L"Can't contain \\ / : * ? \" < > |";
            case core::RenameProblem::TrailingSpaceOrDot: return L"Ends with a space or dot";
            case core::RenameProblem::Reserved: return L"Reserved by Windows";
            case core::RenameProblem::TooLong: return L"Too long";
            case core::RenameProblem::Duplicate: return L"Same as another";
            case core::RenameProblem::Exists: return L"Already exists";
            default: return {};
            }
        }

        std::wstring upper_text(std::wstring text)
        {
            if (!text.empty()) ::CharUpperBuffW(text.data(), static_cast<DWORD>(text.size()));
            return text;
        }
    }

    fire_and_forget MainWindow::ShowProblems(std::wstring title, std::wstring text)
    {
        if (m_dialogOpen) co_return;
        auto weak = get_weak();
        ContentDialog dialog;
        dialog.XamlRoot(Root().XamlRoot());
        dialog.RequestedTheme(Root().ActualTheme());
        dialog.Title(box_value(title));
        TextBlock body;
        body.Text(text);
        body.TextWrapping(TextWrapping::Wrap);
        body.MaxWidth(480);
        dialog.Content(body);
        dialog.CloseButtonText(L"OK");
        m_dialogOpen = true;
        co_await dialog.ShowAsync();
        if (auto self = weak.get()) self->m_dialogOpen = false;
    }

    // ---- copy queue (design system: Transfers) -------------------------------------------------

    void MainWindow::StartTransfer(std::vector<std::wstring> paths, std::wstring target, bool move)
    {
        if (paths.empty() || target.empty()) return;
        const bool ours = file_system_path(target) && std::all_of(paths.begin(), paths.end(), file_system_path);
        if (!ours)
        {
            app::shell::TransferPaths(m_hwnd, paths, target, move); // Windows' engine knows the shell's locations
            return;
        }
        StopLivePreview(P()); // a previewed file is held open
        transfer_queue().add(std::move(paths), std::move(target), move, core::TransferOptions{ m_verifyCopies });
        UpdateTransfers();
    }

    void MainWindow::PasteFiles()
    {
        if (!m_active || InPlace()) return;
        std::vector<std::wstring> paths;
        bool move = false;
        if (file_system_path(m_active->path) && app::shell::ClipboardPaths(paths, move) &&
            std::all_of(paths.begin(), paths.end(), file_system_path))
        {
            StartTransfer(std::move(paths), m_active->path, move);
            if (move) app::shell::ClearClipboard(); // a cut is used up once pasted, like in Explorer
            return;
        }
        app::shell::PasteInto(m_hwnd, m_active->path);
    }

    fire_and_forget MainWindow::ConfirmCloseWithTransfers()
    {
        if (m_dialogOpen) co_return;
        auto weak = get_weak();
        ContentDialog dialog;
        dialog.XamlRoot(Root().XamlRoot());
        dialog.RequestedTheme(Root().ActualTheme());
        dialog.Title(box_value(L"Transfers are still running"));
        TextBlock body;
        body.Text(L"Closing Dora stops them. What was already copied stays.");
        body.TextWrapping(TextWrapping::Wrap);
        dialog.Content(body);
        dialog.PrimaryButtonText(L"Stop and close");
        dialog.CloseButtonText(L"Keep going");
        dialog.DefaultButton(ContentDialogButton::Close);
        m_dialogOpen = true;
        const auto result = co_await dialog.ShowAsync();
        auto self = weak.get();
        if (!self) co_return;
        self->m_dialogOpen = false;
        if (result != ContentDialogResult::Primary) co_return;
        for (auto const& job : transfer_queue().jobs()) transfer_queue().cancel(job->id());
        self->m_closeConfirmed = true;
        self->Close();
    }

    MainWindow::TransferRowUi MainWindow::MakeTransferRow(std::uint64_t id, bool move)
    {
        TransferRowUi ui;
        ui.root = StackPanel{};
        ui.separator = Border{};
        ui.separator.Height(1);
        ui.separator.Margin(ThicknessHelper::FromLengths(8, 0, 8, 0));
        ui.separator.Background(dora_brush(L"DoraOverlayBorderBrush"));
        ui.root.Children().Append(ui.separator);

        StackPanel job;
        job.Padding(ThicknessHelper::FromUniformLength(10));
        job.Spacing(6);
        ui.root.Children().Append(job);

        // Title line, with Pause/Resume and Cancel (or a check when done).
        Grid line;
        line.ColumnSpacing(4);
        for (auto width : { GridLengthHelper::FromValueAndType(1, GridUnitType::Star), GridLengthHelper::Auto(), GridLengthHelper::Auto() })
        {
            ColumnDefinition c;
            c.Width(width);
            line.ColumnDefinitions().Append(c);
        }
        ui.title = TextBlock{};
        ui.title.VerticalAlignment(VerticalAlignment::Center);
        ui.title.TextTrimming(TextTrimming::CharacterEllipsis);
        ui.title.Foreground(dora_brush(L"DoraTextBrush"));
        line.Children().Append(ui.title);
        auto icon_button = [&](wchar_t const* glyph, wchar_t const* tip, std::int32_t column, FontIcon& icon) {
            Button b;
            b.Style(app_resource<Style>(L"DoraQuietButton"));
            b.Width(28);
            b.Height(28);
            b.Padding(ThicknessHelper::FromUniformLength(0));
            b.HorizontalContentAlignment(HorizontalAlignment::Center);
            b.CornerRadius(CornerRadiusHelper::FromUniformRadius(7));
            icon = FontIcon{};
            icon.Glyph(glyph);
            icon.FontSize(14);
            icon.Foreground(dora_brush(L"DoraMutedBrush"));
            b.Content(icon);
            ToolTipService::SetToolTip(b, box_value(tip));
            Grid::SetColumn(b, column);
            line.Children().Append(b);
            return b;
        };
        ui.pause = icon_button(L"\uE769", L"Pause", 1, ui.pauseIcon);
        FontIcon cancel_icon{ nullptr };
        ui.cancel = icon_button(L"\uE711", L"Cancel", 2, cancel_icon);
        ui.tick = FontIcon{};
        ui.tick.Glyph(L"\uE73E");
        ui.tick.FontSize(14);
        ui.tick.Width(28);
        ui.tick.Foreground(dora_brush(L"DoraAccentBrush"));
        ui.tick.Visibility(Visibility::Collapsed);
        Grid::SetColumn(ui.tick, 2);
        line.Children().Append(ui.tick);
        job.Children().Append(line);
        ui.pause.Click([weak = get_weak(), id](auto&&, auto&&) {
            auto self = weak.get();
            if (!self) return;
            if (auto j = transfer_queue().find(id)) transfer_queue().pause(id, !j->snapshot().paused);
            self->UpdateTransfers();
        });
        ui.cancel.Click([weak = get_weak(), id](auto&&, auto&&) {
            transfer_queue().cancel(id);
            if (auto self = weak.get()) self->UpdateTransfers();
        });

        ui.bar = ProgressBar{};
        ui.bar.Maximum(1000);
        ui.bar.Height(4);
        ui.bar.MinHeight(4);
        ui.bar.CornerRadius(CornerRadiusHelper::FromUniformRadius(2));
        ui.bar.Background(dora_brush(L"DoraTrackBrush"));
        ui.bar.Foreground(dora_brush(L"DoraAccentBrush"));
        job.Children().Append(ui.bar);

        ui.meta = TextBlock{};
        ui.meta.FontSize(12);
        ui.meta.Foreground(dora_brush(L"DoraFaintBrush"));
        ui.meta.TextTrimming(TextTrimming::CharacterEllipsis);
        job.Children().Append(ui.meta);

        auto mini = [](wchar_t const* text, wchar_t const* back, wchar_t const* hover) {
            Button b;
            b.Style(app_resource<Style>(L"DoraQuietButton"));
            b.Resources().Insert(box_value(L"ButtonBackgroundPointerOver"), dora_brush(hover));
            b.Resources().Insert(box_value(L"ButtonBackgroundPressed"), dora_brush(hover));
            b.Content(box_value(text));
            b.FontSize(12);
            b.Height(24);
            b.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
            b.CornerRadius(CornerRadiusHelper::FromUniformRadius(7));
            b.Background(dora_brush(back));
            b.Foreground(dora_brush(L"DoraTextBrush"));
            return b;
        };

        // Clashes: asked once for all of them.
        ui.ask = StackPanel{};
        ui.ask.Spacing(8);
        ui.ask.Padding(ThicknessHelper::FromUniformLength(10));
        ui.ask.CornerRadius(CornerRadiusHelper::FromUniformRadius(9));
        ui.ask.Background(dora_brush(L"DoraOverlayHoverBrush"));
        ui.ask.Margin(ThicknessHelper::FromLengths(0, 2, 0, 0));
        ui.ask.Visibility(Visibility::Collapsed);
        ui.askText = TextBlock{};
        ui.askText.TextWrapping(TextWrapping::Wrap);
        ui.askText.Foreground(dora_brush(L"DoraTextBrush"));
        ui.ask.Children().Append(ui.askText);
        StackPanel answers;
        answers.Orientation(Orientation::Horizontal);
        answers.Spacing(6);
        for (auto const& [text, choice] : { std::pair{ L"Replace", core::ClashChoice::Replace }, std::pair{ L"Skip", core::ClashChoice::Skip },
                                            std::pair{ L"Keep both", core::ClashChoice::KeepBoth } })
        {
            auto b = mini(text, L"DoraOverlayPressedBrush", L"DoraDividerBrush");
            b.Click([weak = get_weak(), id, choice = choice](auto&&, auto&&) {
                transfer_queue().answer(id, choice);
                if (auto self = weak.get()) self->UpdateTransfers();
            });
            answers.Children().Append(b);
        }
        ui.ask.Children().Append(answers);
        job.Children().Append(ui.ask);

        // Failures: retry, or hand them to Windows.
        ui.fail = Grid{};
        ui.fail.ColumnSpacing(8);
        ui.fail.Margin(ThicknessHelper::FromLengths(0, 2, 0, 0));
        ui.fail.Visibility(Visibility::Collapsed);
        {
            ColumnDefinition a;
            a.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
            ColumnDefinition b;
            b.Width(GridLengthHelper::Auto());
            ui.fail.ColumnDefinitions().Append(a);
            ui.fail.ColumnDefinitions().Append(b);
        }
        ui.failText = TextBlock{};
        ui.failText.VerticalAlignment(VerticalAlignment::Center);
        ui.failText.TextTrimming(TextTrimming::CharacterEllipsis);
        ui.failText.Foreground(dora_brush(L"DoraDangerBrush"));
        ui.fail.Children().Append(ui.failText);
        StackPanel retries;
        retries.Orientation(Orientation::Horizontal);
        retries.Spacing(6);
        Grid::SetColumn(retries, 1);
        auto retry = mini(L"Retry", L"DoraOverlayHoverBrush", L"DoraOverlayPressedBrush");
        retry.Click([weak = get_weak(), id](auto&&, auto&&) {
            transfer_queue().retry(id);
            if (auto self = weak.get()) self->UpdateTransfers();
        });
        auto windows = mini(L"Retry with Windows", L"DoraOverlayHoverBrush", L"DoraOverlayPressedBrush");
        ToolTipService::SetToolTip(windows, box_value(L"Windows' own copy, which can ask for administrator rights"));
        windows.Click([weak = get_weak(), id, move](auto&&, auto&&) {
            auto self = weak.get();
            auto job = transfer_queue().find(id);
            if (!self || !job) return;
            std::vector<std::pair<std::wstring, std::wstring>> items;
            for (auto& f : job->take_failures()) items.emplace_back(std::move(f.source), std::move(f.target));
            if (!items.empty()) app::shell::TransferItems(self->m_hwnd, std::move(items), move);
            self->UpdateTransfers();
        });
        retries.Children().Append(retry);
        retries.Children().Append(windows);
        ui.fail.Children().Append(retries);
        job.Children().Append(ui.fail);
        ui.failList = StackPanel{};
        ui.failList.Spacing(2);
        ui.failList.Visibility(Visibility::Collapsed);
        job.Children().Append(ui.failList);
        return ui;
    }

    void MainWindow::UpdateTransfers()
    {
        using State = core::TransferState;
        const auto jobs = transfer_queue().jobs();
        std::vector<core::TransferSnapshot> snaps;
        snaps.reserve(jobs.size());
        for (auto const& job : jobs) snaps.push_back(job->snapshot());
        const auto now = std::chrono::steady_clock::now();
        const bool panel_open = TransfersFlyout().IsOpen();

        std::size_t active = 0, needs_answer = 0, failed_unseen = 0, items = 0;
        bool all_paused = true, failed_move = false, any_move = false;
        std::uint64_t bytes_done = 0, bytes_total = 0, files_done = 0, files_total = 0;
        for (auto const& s : snaps)
        {
            const bool running = s.state == State::Waiting || s.state == State::Counting || s.state == State::Running;
            if (running || s.state == State::NeedsAnswer)
            {
                bytes_done += s.bytes_done;
                bytes_total += s.bytes_total;
                files_done += s.files_done;
                files_total += s.files_total;
            }
            if (running)
            {
                ++active;
                items += s.items;
                any_move = any_move || s.move;
                if (!s.paused) all_paused = false;
            }
            if (s.state == State::NeedsAnswer) ++needs_answer;
            if (!s.failures.empty())
            {
                if (panel_open) m_transferFailuresSeen.insert(s.id);
                else if (!m_transferFailuresSeen.contains(s.id))
                {
                    failed_unseen += s.failures.size();
                    failed_move = s.move;
                }
            }
        }

        // The sidebar row: while there is something to show, and 5 s after the last job ends well.
        const bool busy = active || needs_answer || failed_unseen;
        if (busy) m_transfersIdleSince = {};
        else if (m_transfersShown && m_transfersIdleSince == std::chrono::steady_clock::time_point{}) m_transfersIdleSince = now;
        const bool show = busy || panel_open || (m_transfersShown && now - m_transfersIdleSince < std::chrono::seconds(5));
        if (show != m_transfersShown)
        {
            m_transfersShown = show;
            TransfersRow().Visibility(show ? Visibility::Visible : Visibility::Collapsed);
            if (!show) m_transfersIdleSince = {};
        }
        if (show)
        {
            const double fraction = bytes_total ? static_cast<double>(bytes_done) / static_cast<double>(bytes_total)
                                    : files_total ? static_cast<double>(files_done) / static_cast<double>(files_total)
                                                  : (busy ? 0.0 : 1.0);
            const double clamped = std::clamp(fraction, 0.0, 1.0);
            std::wstring label;
            wchar_t const* dot = nullptr;
            if (needs_answer)
            {
                dot = L"DoraWarnBrush";
                label = L"Waiting for you";
            }
            else if (failed_unseen && !active)
            {
                dot = L"DoraDangerBrush";
                label = group_digits(failed_unseen) + (failed_move ? L" couldn't be moved" : L" couldn't be copied");
            }
            else if (active > 1) label = std::to_wstring(active) + L" transfers";
            else if (active == 1)
            {
                if (all_paused) label = L"Paused";
                else label = std::wstring{ any_move ? L"Moving " : L"Copying " } + group_digits(items) + (items == 1 ? L" item" : L" items");
            }
            else label = L"Done";
            TransfersLabel().Text(label);
            TransfersDot().Visibility(dot ? Visibility::Visible : Visibility::Collapsed);
            if (dot) TransfersDot().Fill(dora_brush(dot));
            const bool finished = !dot && !active && !needs_answer;
            TransfersRing().Visibility(dot || finished ? Visibility::Collapsed : Visibility::Visible);
            TransfersDone().Visibility(finished ? Visibility::Visible : Visibility::Collapsed);
            TransfersRing().Value(active || needs_answer ? clamped * 1000 : 1000);
            TransfersPercent().Text(active || needs_answer ? std::to_wstring(static_cast<int>(clamped * 100)) + L"%" : L"");
            TransfersLine().Visibility(active || needs_answer ? Visibility::Visible : Visibility::Collapsed);
            TransfersLineScale().ScaleX(clamped);
            TransfersRow().Background(dora_brush(panel_open ? L"DoraAccentFillBrush" : L"DoraClearBrush"));
        }
        if (!panel_open) return;

        // The panel: one block per job, in the order they started.
        bool any_finished = false;
        std::unordered_set<std::uint64_t> alive;
        auto list = TransfersList().Children();
        std::uint32_t position = 0;
        for (auto const& s : snaps)
        {
            alive.insert(s.id);
            auto it = m_transferRows.find(s.id);
            if (it == m_transferRows.end()) it = m_transferRows.emplace(s.id, MakeTransferRow(s.id, s.move)).first;
            auto& ui = it->second;
            std::uint32_t at = 0;
            if (!list.IndexOf(ui.root, at)) list.InsertAt(position, ui.root);
            else if (at != position)
            {
                list.RemoveAt(at);
                list.InsertAt(position, ui.root);
            }
            ui.separator.Visibility(position == 0 ? Visibility::Collapsed : Visibility::Visible);
            ++position;

            const bool done = s.state == State::Done;
            const bool cancelled = s.state == State::Cancelled;
            if (done || cancelled) any_finished = true;
            const auto where = destination_name(s.destination);
            const auto count = group_digits(s.items) + (s.items == 1 ? L" item" : L" items");
            const std::wstring verb = done ? (s.move ? L"Moved " : L"Copied ") : (s.move ? L"Moving " : L"Copying ");
            if (auto key = verb + count + L"\n" + where; key != ui.titleKey)
            {
                ui.titleKey = key;
                ui.title.Inlines().Clear();
                Microsoft::UI::Xaml::Documents::Run lead;
                lead.Text(verb + count + L" to ");
                Microsoft::UI::Xaml::Documents::Run name;
                name.Text(where);
                name.FontWeight(Microsoft::UI::Text::FontWeights::SemiBold());
                ui.title.Inlines().Append(lead);
                ui.title.Inlines().Append(name);
                ToolTipService::SetToolTip(ui.title, box_value(s.destination));
            }
            const bool live = !done && !cancelled;
            ui.pause.Visibility(live ? Visibility::Visible : Visibility::Collapsed);
            ui.cancel.Visibility(live ? Visibility::Visible : Visibility::Collapsed);
            ui.tick.Visibility(done && s.failures.empty() ? Visibility::Visible : Visibility::Collapsed);
            ui.pauseIcon.Glyph(s.paused ? L"\uE768" : L"\uE769");
            ToolTipService::SetToolTip(ui.pause, box_value(s.paused ? L"Resume" : L"Pause"));

            const double fraction = s.bytes_total ? static_cast<double>(s.bytes_done) / static_cast<double>(s.bytes_total)
                                    : s.files_total ? static_cast<double>(s.files_done) / static_cast<double>(s.files_total)
                                                    : 0.0;
            ui.bar.Visibility(live ? Visibility::Visible : Visibility::Collapsed);
            ui.bar.Value(std::clamp(fraction, 0.0, 1.0) * 1000);
            ui.bar.Foreground(dora_brush(s.paused ? L"DoraFaintBrush" : L"DoraAccentBrush"));

            // Speed, smoothed over the updates.
            if (ui.lastAt != std::chrono::steady_clock::time_point{})
            {
                const double seconds = std::chrono::duration<double>(now - ui.lastAt).count();
                if (seconds >= 0.25)
                {
                    const double instant = s.bytes_done >= ui.lastBytes ? static_cast<double>(s.bytes_done - ui.lastBytes) / seconds : 0.0;
                    ui.rate = ui.rate == 0 ? instant : ui.rate * 0.7 + instant * 0.3;
                    ui.lastBytes = s.bytes_done;
                    ui.lastAt = now;
                }
            }
            else
            {
                ui.lastBytes = s.bytes_done;
                ui.lastAt = now;
            }

            const std::wstring amount = s.bytes_total ? core::format_size(s.bytes_done) + L" of " + core::format_size(s.bytes_total)
                                                      : group_digits(static_cast<std::size_t>(s.files_done)) + L" of " +
                                                            group_digits(static_cast<std::size_t>(s.files_total)) + L" items";
            std::wstring meta;
            switch (s.state)
            {
            case State::Waiting: meta = L"Waiting"; break;
            case State::Counting: meta = L"Counting\u2026"; break;
            case State::Running:
                if (s.paused) meta = L"Paused \u00B7 " + amount;
                else if (s.verifying) meta = L"Checking copies\u2026 \u00B7 " + amount;
                else
                {
                    meta = amount;
                    if (ui.rate > 1024 && s.bytes_total > s.bytes_done)
                    {
                        meta += L" \u00B7 " + core::format_size(static_cast<std::uint64_t>(ui.rate)) + L"/s \u00B7 " +
                                time_left(static_cast<double>(s.bytes_total - s.bytes_done) / ui.rate) + L" left";
                    }
                }
                break;
            case State::NeedsAnswer: meta = amount; break;
            case State::Done:
                meta = s.failures.empty() ? L"Done \u00B7 " + group_digits(static_cast<std::size_t>(s.files_total)) +
                                                (s.files_total == 1 ? L" item" : L" items") +
                                                (s.bytes_total ? L" \u00B7 " + core::format_size(s.bytes_total) : L"")
                                          : L"Done \u00B7 " + group_digits(static_cast<std::size_t>(s.files_done)) + L" of " +
                                                group_digits(static_cast<std::size_t>(s.files_total)) + L" items";
                break;
            case State::Cancelled: meta = L"Cancelled"; break;
            }
            ui.meta.Text(meta);

            const bool asking = s.state == State::NeedsAnswer && s.clashes > 0;
            ui.ask.Visibility(asking ? Visibility::Visible : Visibility::Collapsed);
            if (asking)
            {
                if (auto key = std::to_wstring(s.clashes) + L"\n" + where; key != ui.askKey)
                {
                    ui.askKey = key;
                    ui.askText.Inlines().Clear();
                    Microsoft::UI::Xaml::Documents::Run lead;
                    lead.Text(group_digits(s.clashes) + (s.clashes == 1 ? L" item already exists in " : L" items already exist in "));
                    Microsoft::UI::Xaml::Documents::Run name;
                    name.Text(where);
                    name.FontWeight(Microsoft::UI::Text::FontWeights::SemiBold());
                    ui.askText.Inlines().Append(lead);
                    ui.askText.Inlines().Append(name);
                }
            }

            const bool failing = !s.failures.empty() && (done || s.state == State::NeedsAnswer);
            ui.fail.Visibility(failing ? Visibility::Visible : Visibility::Collapsed);
            ui.failList.Visibility(failing ? Visibility::Visible : Visibility::Collapsed);
            if (failing)
            {
                ui.failText.Text(group_digits(s.failures.size()) + (s.move ? L" couldn't be moved" : L" couldn't be copied"));
                if (auto key = std::to_wstring(s.failures.size()) + L"\n" + s.failures.front().source; key != ui.failKey)
                {
                    ui.failKey = key;
                    ui.failList.Children().Clear();
                    constexpr std::size_t shown = 5;
                    for (std::size_t i = 0; i < s.failures.size() && i < shown; ++i)
                    {
                        Grid row;
                        row.ColumnSpacing(12);
                        ColumnDefinition a;
                        a.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
                        ColumnDefinition b;
                        b.Width(GridLengthHelper::Auto());
                        row.ColumnDefinitions().Append(a);
                        row.ColumnDefinitions().Append(b);
                        TextBlock name;
                        name.Text(leaf_name(s.failures[i].source));
                        name.TextTrimming(TextTrimming::CharacterEllipsis);
                        name.Foreground(dora_brush(L"DoraTextBrush"));
                        ToolTipService::SetToolTip(name, box_value(s.failures[i].source));
                        TextBlock reason;
                        reason.Text(failure_reason(s.failures[i].error));
                        reason.FontSize(12);
                        reason.VerticalAlignment(VerticalAlignment::Center);
                        reason.Foreground(dora_brush(L"DoraFaintBrush"));
                        Grid::SetColumn(reason, 1);
                        row.Children().Append(name);
                        row.Children().Append(reason);
                        ui.failList.Children().Append(row);
                    }
                    if (s.failures.size() > shown)
                    {
                        TextBlock more;
                        more.Text(L"and " + group_digits(s.failures.size() - shown) + L" more");
                        more.FontSize(12);
                        more.Foreground(dora_brush(L"DoraFaintBrush"));
                        ui.failList.Children().Append(more);
                    }
                }
            }
        }
        // Jobs cleared away: their blocks go too.
        for (auto it = m_transferRows.begin(); it != m_transferRows.end();)
        {
            if (alive.contains(it->first))
            {
                ++it;
                continue;
            }
            std::uint32_t at = 0;
            if (list.IndexOf(it->second.root, at)) list.RemoveAt(at);
            it = m_transferRows.erase(it);
        }
        TransfersClearButton().Visibility(any_finished ? Visibility::Visible : Visibility::Collapsed);
    }

    void MainWindow::OnTransfersRowClick(IInspectable const&, RoutedEventArgs const&)
    {
        Primitives::FlyoutShowOptions options;
        options.Placement(Primitives::FlyoutPlacementMode::RightEdgeAlignedBottom);
        TransfersFlyout().ShowAt(TransfersRow(), options);
    }

    void MainWindow::OnTransfersClearClick(IInspectable const&, RoutedEventArgs const&)
    {
        transfer_queue().clear_finished();
        UpdateTransfers();
    }

    void MainWindow::OnTransfersFlyoutOpened(IInspectable const&, IInspectable const&)
    {
        UpdateTransfers();
    }

    void MainWindow::OnTransfersFlyoutClosed(IInspectable const&, IInspectable const&)
    {
        UpdateTransfers();
        FocusList();
    }

    fire_and_forget MainWindow::OpenBatchRename()
    {
        if (!m_active || InPlace() || m_dialogOpen) co_return;
        const auto picked = SelectedEntries();
        if (picked.size() < 2) co_return;
        auto weak = get_weak();
        const std::wstring folder = m_active->path;

        // The selected items in the order the list shows them, and the names that stay.
        auto items = std::make_shared<std::vector<core::RenameItem>>();
        std::unordered_set<std::wstring> chosen;
        for (auto const& e : picked)
        {
            items->push_back(core::RenameItem{ e.name, e.is_directory() });
            chosen.insert(upper_text(e.name));
        }
        auto others = std::make_shared<std::vector<std::wstring>>();
        if (m_active->entries)
        {
            for (auto const& e : *m_active->entries)
            {
                if (!chosen.contains(upper_text(e.name))) others->push_back(e.name);
            }
        }

        ContentDialog dialog;
        dialog.XamlRoot(Root().XamlRoot());
        dialog.RequestedTheme(Root().ActualTheme());
        dialog.Title(box_value(L"Rename " + std::to_wstring(items->size()) + L" items"));
        dialog.PrimaryButtonText(L"Rename");
        dialog.CloseButtonText(L"Cancel");
        dialog.DefaultButton(ContentDialogButton::Primary);

        StackPanel panel;
        panel.Spacing(12);
        panel.Width(500);

        // Mode chips, like the search box's (on: accent fill and text).
        auto chip = [](wchar_t const* text) {
            Button b;
            b.Style(app_resource<Style>(L"DoraQuietButton"));
            b.Content(box_value(text));
            b.Height(28);
            b.FontSize(12);
            b.Padding(ThicknessHelper::FromLengths(8, 0, 8, 0));
            b.CornerRadius(CornerRadiusHelper::FromUniformRadius(7));
            return b;
        };
        auto replace_chip = chip(L"Replace text");
        auto number_chip = chip(L"Number them");
        // After the fields in tab order: the dialog focuses the first field when it opens.
        replace_chip.TabIndex(20);
        number_chip.TabIndex(21);
        StackPanel chips;
        chips.Orientation(Orientation::Horizontal);
        chips.Spacing(4);
        chips.Children().Append(replace_chip);
        chips.Children().Append(number_chip);
        panel.Children().Append(chips);

        auto field = [](wchar_t const* placeholder) {
            TextBox box;
            box.PlaceholderText(placeholder);
            box.CornerRadius(CornerRadiusHelper::FromUniformRadius(9));
            return box;
        };
        // Label column (110) and fields, as in the design.
        auto form = [](std::vector<std::pair<wchar_t const*, FrameworkElement>> const& rows) {
            Grid grid;
            grid.RowSpacing(8);
            grid.ColumnSpacing(12);
            ColumnDefinition labels;
            labels.Width(GridLengthHelper::FromPixels(110));
            ColumnDefinition fields;
            fields.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
            grid.ColumnDefinitions().Append(labels);
            grid.ColumnDefinitions().Append(fields);
            for (std::int32_t i = 0; i < static_cast<std::int32_t>(rows.size()); ++i)
            {
                grid.RowDefinitions().Append(RowDefinition{});
                TextBlock label;
                label.Text(rows[i].first);
                label.VerticalAlignment(VerticalAlignment::Center);
                label.Foreground(dora_brush(L"DoraMutedBrush"));
                Grid::SetRow(label, i);
                Grid::SetRow(rows[i].second, i);
                Grid::SetColumn(rows[i].second, 1);
                grid.Children().Append(label);
                grid.Children().Append(rows[i].second);
            }
            return grid;
        };

        // Replace text
        auto find_box = field(L"");
        auto with_box = field(L"");
        StackPanel replace_panel;
        replace_panel.Spacing(8);
        replace_panel.Children().Append(form({ { L"Find", find_box }, { L"Replace with", with_box } }));
        StackPanel options;
        options.Orientation(Orientation::Horizontal);
        options.Spacing(16);
        auto option = [&](wchar_t const* text) {
            CheckBox box;
            box.Content(box_value(text));
            box.MinWidth(0);
            options.Children().Append(box);
            return box;
        };
        auto match_case = option(L"Match case");
        auto regex = option(L"Regular expression");
        auto include_ext = option(L"Include extension");
        find_box.TabIndex(1);
        with_box.TabIndex(2);
        match_case.TabIndex(3);
        regex.TabIndex(4);
        include_ext.TabIndex(5);
        replace_panel.Children().Append(options);
        TextBlock pattern_error;
        pattern_error.Text(L"That pattern isn't valid");
        pattern_error.FontSize(12);
        pattern_error.Foreground(dora_brush(L"DoraDangerBrush"));
        pattern_error.Margin(ThicknessHelper::FromLengths(122, 0, 0, 0));
        pattern_error.Visibility(Visibility::Collapsed);
        replace_panel.Children().Append(pattern_error);
        panel.Children().Append(replace_panel);

        // Number them
        auto name_box = field(L"Holiday {n}");
        auto start_box = field(L"");
        start_box.Text(L"1");
        start_box.Width(80);
        start_box.HorizontalAlignment(HorizontalAlignment::Left);
        name_box.TabIndex(1);
        start_box.TabIndex(2);
        StackPanel number_panel;
        number_panel.Spacing(8);
        number_panel.Children().Append(form({ { L"Name", name_box }, { L"Start at", start_box } }));
        TextBlock number_note;
        number_note.Text(L"{n} is where the number goes; without it the number goes at the end. Extensions stay.");
        number_note.FontSize(12);
        number_note.TextWrapping(TextWrapping::Wrap);
        number_note.Foreground(dora_brush(L"DoraFaintBrush"));
        number_note.Margin(ThicknessHelper::FromLengths(122, 0, 0, 0));
        number_panel.Children().Append(number_note);
        panel.Children().Append(number_panel);

        // The preview: old -> new, problems at the right.
        StackPanel rows;
        ScrollViewer rows_scroll;
        rows_scroll.MaxHeight(240);
        rows_scroll.Content(rows);
        Border rows_border;
        rows_border.BorderThickness(ThicknessHelper::FromUniformLength(1));
        rows_border.BorderBrush(dora_brush(L"DoraOverlayBorderBrush"));
        rows_border.CornerRadius(CornerRadiusHelper::FromUniformRadius(9));
        rows_border.Padding(ThicknessHelper::FromLengths(0, 4, 0, 4));
        rows_border.Child(rows_scroll);
        panel.Children().Append(rows_border);
        TextBlock summary;
        summary.FontSize(12);
        summary.Foreground(dora_brush(L"DoraFaintBrush"));
        panel.Children().Append(summary);
        dialog.Content(panel);

        std::int32_t saved_mode = 0;
        try
        {
            if (auto v = Windows::Storage::ApplicationData::Current().LocalSettings().Values().TryLookup(L"batchRenameMode"))
                saved_mode = std::clamp(unbox_value<std::int32_t>(v), 0, 1);
        }
        catch (...)
        {
        }
        auto mode = std::make_shared<std::int32_t>(saved_mode);
        auto last = std::make_shared<core::RenamePreviewResult>();
        auto refresh = std::make_shared<std::function<void()>>();
        *refresh = [=]() {
            const bool numbering = *mode == 1;
            replace_panel.Visibility(numbering ? Visibility::Collapsed : Visibility::Visible);
            number_panel.Visibility(numbering ? Visibility::Visible : Visibility::Collapsed);
            for (auto const& [button, on] : { std::pair{ replace_chip, !numbering }, std::pair{ number_chip, numbering } })
            {
                button.Background(dora_brush(on ? L"DoraAccentFillBrush" : L"DoraClearBrush"));
                button.Foreground(dora_brush(on ? L"DoraAccentBrush" : L"DoraMutedBrush"));
            }

            core::RenameRule rule;
            rule.mode = numbering ? core::RenameMode::Number : core::RenameMode::Replace;
            rule.find = find_box.Text();
            rule.replace = with_box.Text();
            rule.match_case = match_case.IsChecked().Value();
            rule.regex = regex.IsChecked().Value();
            rule.include_extension = include_ext.IsChecked().Value();
            rule.pattern = name_box.Text();
            std::int64_t start = 0;
            bool digits = false;
            for (auto c : std::wstring_view{ start_box.Text() })
            {
                if (c < L'0' || c > L'9' || start > 100000000) break;
                start = start * 10 + (c - L'0');
                digits = true;
            }
            rule.start = digits ? start : 1;
            *last = core::preview_renames(*items, rule, *others);
            auto const& result = *last;
            pattern_error.Visibility(!numbering && result.pattern_error ? Visibility::Visible : Visibility::Collapsed);

            rows.Children().Clear();
            constexpr std::size_t shown_rows = 300;
            for (std::size_t i = 0; i < result.rows.size() && i < shown_rows; ++i)
            {
                auto const& r = result.rows[i];
                const bool same = !r.changed();
                Grid line;
                line.Height(30);
                line.Padding(ThicknessHelper::FromLengths(12, 0, 12, 0));
                line.ColumnSpacing(8);
                for (auto width : { GridLengthHelper::FromValueAndType(1, GridUnitType::Star), GridLengthHelper::FromPixels(16),
                                     GridLengthHelper::FromValueAndType(1, GridUnitType::Star), GridLengthHelper::Auto() })
                {
                    ColumnDefinition c;
                    c.Width(width);
                    line.ColumnDefinitions().Append(c);
                }
                auto cell = [&](std::wstring const& text, wchar_t const* brush, std::int32_t column, double size = 14) {
                    TextBlock t;
                    t.Text(text);
                    t.FontSize(size);
                    t.VerticalAlignment(VerticalAlignment::Center);
                    t.TextTrimming(TextTrimming::CharacterEllipsis);
                    t.Foreground(dora_brush(brush));
                    Grid::SetColumn(t, column);
                    line.Children().Append(t);
                };
                cell(r.old_name, same ? L"DoraFaintBrush" : L"DoraMutedBrush", 0);
                cell(L"\u2192", L"DoraFaintBrush", 1);
                cell(r.new_name, same ? L"DoraFaintBrush" : L"DoraTextBrush", 2);
                if (r.problem != core::RenameProblem::None) cell(rename_problem_text(r.problem), L"DoraDangerBrush", 3, 12);
                rows.Children().Append(line);
            }
            if (result.rows.size() > shown_rows)
            {
                TextBlock more;
                more.Text(L"and " + std::to_wstring(result.rows.size() - shown_rows) + L" more");
                more.FontSize(12);
                more.Padding(ThicknessHelper::FromLengths(12, 6, 12, 6));
                more.Foreground(dora_brush(L"DoraFaintBrush"));
                rows.Children().Append(more);
            }
            std::wstring text = std::to_wstring(result.changes) + L" of " + std::to_wstring(result.rows.size()) + L" will change";
            if (result.problems) text += L" \u00B7 " + std::to_wstring(result.problems) + (result.problems == 1 ? L" problem" : L" problems");
            summary.Text(text);
            dialog.IsPrimaryButtonEnabled(result.changes > 0 && result.problems == 0 && !result.pattern_error);
        };
        replace_chip.Click([mode, refresh, find_box](auto&&, auto&&) {
            *mode = 0;
            (*refresh)();
            find_box.Focus(FocusState::Programmatic);
        });
        number_chip.Click([mode, refresh, name_box](auto&&, auto&&) {
            *mode = 1;
            (*refresh)();
            name_box.Focus(FocusState::Programmatic);
        });
        for (auto const& box : { find_box, with_box, name_box, start_box })
            box.TextChanged([refresh](auto&&, auto&&) { (*refresh)(); });
        for (auto const& box : { match_case, regex, include_ext })
        {
            box.Checked([refresh](auto&&, auto&&) { (*refresh)(); });
            box.Unchecked([refresh](auto&&, auto&&) { (*refresh)(); });
        }
        (*refresh)();
        dialog.Opened([mode, find_box, name_box, dispatcher = m_dispatcher](auto&&, auto&&) {
            // After the dialog's own focus handling, or it takes focus back to its first chip.
            dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [mode, find_box, name_box]() {
                if (*mode == 1) name_box.Focus(FocusState::Keyboard);
                else find_box.Focus(FocusState::Keyboard);
            });
        });

        m_dialogOpen = true;
        const auto result = co_await dialog.ShowAsync();
        auto self = weak.get();
        if (!self) co_return;
        self->m_dialogOpen = false;
        try
        {
            Windows::Storage::ApplicationData::Current().LocalSettings().Values().Insert(L"batchRenameMode", box_value(*mode));
        }
        catch (...)
        {
        }
        if (result != ContentDialogResult::Primary || last->changes == 0 || last->problems != 0 || last->pattern_error) co_return;
        self->StopLivePreview(self->P()); // a previewed file can't be renamed while it is open
        app::shell::RenameMany(folder, core::rename_steps(last->rows),
                               [weak, dispatcher = self->m_dispatcher](std::vector<app::shell::RenameFailure> failures) {
                                   if (failures.empty()) return;
                                   std::wstring text;
                                   for (std::size_t i = 0; i < failures.size() && i < 8; ++i)
                                       text += failures[i].name + L": " + failure_reason(failures[i].error) + L"\n";
                                   if (failures.size() > 8) text += L"and " + std::to_wstring(failures.size() - 8) + L" more\n";
                                   dispatcher.TryEnqueue([weak, text]() {
                                       if (auto s = weak.get()) s->ShowProblems(L"Some items weren't renamed", text);
                                   });
                               });
    }

    fire_and_forget MainWindow::OpenSettings()
    {
        auto weak = get_weak();
        ContentDialog dialog;
        dialog.XamlRoot(Root().XamlRoot());
        dialog.RequestedTheme(Root().ActualTheme());
        dialog.Title(box_value(L"Settings"));
        dialog.PrimaryButtonText(L"Save");
        dialog.CloseButtonText(L"Cancel");
        dialog.DefaultButton(ContentDialogButton::Primary);

        // Section labels like the sidebar's PINNED / DRIVES (design system: Dialog).
        auto heading = [](wchar_t const* text) {
            TextBlock t;
            t.Text(text);
            t.FontSize(11);
            t.CharacterSpacing(60);
            t.Foreground(dora_brush(L"DoraFaintBrush"));
            t.Margin(ThicknessHelper::FromLengths(0, 14, 0, 2));
            return t;
        };
        StackPanel panel;
        panel.Spacing(2);
        panel.MinWidth(400);

        panel.Children().Append(heading(L"WHEN DORA STARTS"));
        RadioButtons start;
        for (auto text : { L"Open the tabs from last time", L"Open Home", L"Open This PC", L"Open this folder:" })
        {
            RadioButton r;
            r.Content(box_value(text));
            start.Items().Append(r);
        }
        start.SelectedIndex(m_startMode);
        panel.Children().Append(start);
        TextBox folder;
        folder.Text(m_startFolder);
        folder.PlaceholderText(L"Folder path"); // no example paths in the app: they would be someone's own
        folder.IsEnabled(m_startMode == 3);
        folder.Margin(ThicknessHelper::FromLengths(28, 2, 0, 0));
        folder.CornerRadius(CornerRadiusHelper::FromUniformRadius(9));
        start.SelectionChanged([folder, start](auto&&, auto&&) { folder.IsEnabled(start.SelectedIndex() == 3); });
        panel.Children().Append(folder);

        panel.Children().Append(heading(L"SHOW"));
        auto check = [&](wchar_t const* text, bool value) {
            CheckBox box;
            box.Content(box_value(text));
            box.IsChecked(value);
            panel.Children().Append(box);
            return box;
        };
        auto hidden = check(L"Hidden files", m_showHidden);
        auto system = check(L"Protected system files", m_showSystem);
        auto extensions = check(L"File extensions", m_showExtensions);
        auto sizes = check(L"Folder sizes (this PC's drives)", m_folderSizes);

        panel.Children().Append(heading(L"LOOK"));
        RadioButtons theme;
        for (auto text : { L"Same as Windows", L"Light", L"Dark" })
        {
            RadioButton r;
            r.Content(box_value(text));
            theme.Items().Append(r);
        }
        theme.SelectedIndex(m_theme);
        panel.Children().Append(theme);
        auto mica = check(L"Translucent window background (Mica)", m_mica);

        panel.Children().Append(heading(L"COPYING"));
        auto verify = check(L"Check each copy against the original (slower)", m_verifyCopies);

        ScrollViewer scroll;
        scroll.Content(panel);
        scroll.Height(500);

        // Shortcuts page (design: Dora Split View canvas, "Settings > Shortcuts"): every command by
        // group; click its key to record a new one. Edits go to a copy, kept only on Save.
        auto keymap = std::make_shared<core::Keymap>(m_keymap);
        // The key being recorded: which command, and which of its keys (index == count: a new one).
        struct Recording
        {
            std::wstring id;
            std::size_t index = 0;
        };
        auto recording = std::make_shared<std::optional<Recording>>();
        auto rebuilding = std::make_shared<bool>(false);
        StackPanel keys_panel;
        keys_panel.Spacing(2);
        keys_panel.MinWidth(440);
        static constexpr wchar_t const* hint = L"Click a key to change it, + to add another. Esc cancels, Backspace removes the key.";
        TextBlock note;
        note.FontSize(12);
        note.Foreground(dora_brush(L"DoraFaintBrush"));
        note.TextWrapping(TextWrapping::Wrap);
        note.Text(hint);
        note.Margin(ThicknessHelper::FromLengths(0, 0, 0, 4));
        keys_panel.Children().Append(note);
        std::vector<std::pair<std::wstring, StackPanel>> rows; // each command's chips
        std::wstring group;
        for (auto const& command : m_commands)
        {
            if (command.group != group)
            {
                group = command.group;
                keys_panel.Children().Append(heading(group.c_str()));
            }
            Grid row;
            row.MinHeight(34);
            row.Padding(ThicknessHelper::FromLengths(10, 0, 4, 0));
            row.CornerRadius(CornerRadiusHelper::FromUniformRadius(9));
            ColumnDefinition label_column;
            label_column.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
            ColumnDefinition chip_column;
            chip_column.Width(GridLengthHelper::Auto());
            row.ColumnDefinitions().Append(label_column);
            row.ColumnDefinitions().Append(chip_column);
            TextBlock label;
            label.Text(command.label);
            label.VerticalAlignment(VerticalAlignment::Center);
            label.TextTrimming(TextTrimming::CharacterEllipsis);
            row.Children().Append(label);
            StackPanel keys;
            keys.Orientation(Orientation::Horizontal);
            keys.Spacing(6);
            keys.VerticalAlignment(VerticalAlignment::Center);
            Grid::SetColumn(keys, 1);
            row.Children().Append(keys);
            keys_panel.Children().Append(row);
            rows.emplace_back(command.id, keys);
        }

        // One chip per key, plus "+" to add one (design: Dora Split View canvas, Shortcuts).
        auto rebuild = std::make_shared<std::function<void()>>();
        std::weak_ptr<std::function<void()>> weak_rebuild = rebuild;
        *rebuild = [this, rows, recording, rebuilding, keymap, note, weak_rebuild]() {
            *rebuilding = true;
            for (auto const& [id, keys] : rows)
            {
                keys.Children().Clear();
                auto const& chords = keymap->chords(id);
                for (std::size_t i = 0; i <= chords.size(); ++i)
                {
                    const bool add = i == chords.size();
                    const bool rec = *recording && (*recording)->id == id && (*recording)->index == i;
                    Button chip;
                    chip.Height(28);
                    chip.MinWidth(add ? 28 : 60);
                    chip.Padding(ThicknessHelper::FromLengths(add ? 8 : 10, 0, add ? 8 : 10, 1));
                    chip.FontSize(12);
                    chip.CornerRadius(CornerRadiusHelper::FromUniformRadius(7));
                    chip.BorderThickness(ThicknessHelper::FromUniformLength(1));
                    chip.FocusVisualPrimaryThickness(ThicknessHelper::FromUniformLength(1));
                    chip.FocusVisualSecondaryThickness(ThicknessHelper::FromUniformLength(0));
                    std::wstring text = rec ? L"Press keys…" : add ? (chords.empty() ? L"Not set   +" : L"+") : ChordText(chords[i]);
                    chip.Content(box_value(text));
                    chip.Foreground(dora_brush(rec ? L"DoraAccentBrush" : add ? L"DoraFaintBrush" : L"DoraTextBrush"));
                    chip.Background(dora_brush(rec ? L"DoraAccentFillBrush" : add ? L"DoraClearBrush" : L"DoraRaisedBrush"));
                    chip.BorderBrush(dora_brush(rec ? L"DoraAccentBrush" : add ? L"DoraOutlineBrush" : L"DoraClearBrush"));
                    ToolTipService::SetToolTip(chip, box_value(add ? L"Add a shortcut" : L"Change this shortcut"));
                    chip.Click([recording, weak_rebuild, id, i](auto&&, auto&&) {
                        *recording = Recording{ id, i };
                        if (auto r = weak_rebuild.lock()) (*r)();
                    });
                    if (rec)
                    {
                        // The new chip takes the keyboard once it is on screen.
                        chip.Loaded([](IInspectable const& sender, auto&&) { sender.as<Control>().Focus(FocusState::Programmatic); });
                        // Preview: Enter/Space/Esc never reach the button or the dialog while recording.
                        chip.PreviewKeyDown([this, recording, weak_rebuild, keymap, note, id, i](IInspectable const&, KeyRoutedEventArgs const& args) {
                            const auto vk = static_cast<std::uint32_t>(args.Key());
                            args.Handled(true);
                            switch (vk)
                            {
                            case VK_CONTROL: case VK_SHIFT: case VK_MENU: case VK_LWIN: case VK_RWIN:
                                return; // wait for the actual key
                            default: break;
                            }
                            std::uint32_t modifiers = 0;
                            if (::GetKeyState(VK_CONTROL) < 0) modifiers |= core::KeyChord::Ctrl;
                            if (::GetKeyState(VK_SHIFT) < 0) modifiers |= core::KeyChord::Shift;
                            if (::GetKeyState(VK_MENU) < 0) modifiers |= core::KeyChord::Alt;
                            recording->reset();
                            if (vk == VK_ESCAPE && modifiers == 0) note.Text(hint);
                            else if ((vk == VK_BACK || vk == VK_DELETE) && modifiers == 0)
                            {
                                keymap->assign_at(id, i, std::nullopt);
                                note.Text(L"Key removed.");
                            }
                            else
                            {
                                const core::KeyChord chord{ vk, modifiers };
                                if (auto previous = keymap->assign_at(id, i, chord))
                                {
                                    auto const* other = FindCommand(*previous);
                                    note.Text(ChordText(chord) + L" was used by “" + (other ? other->label : *previous) + L"”; it moved here.");
                                }
                                else note.Text(hint);
                            }
                            if (auto r = weak_rebuild.lock()) (*r)();
                        });
                        chip.LostFocus([this, recording, rebuilding, weak_rebuild, id, i](auto&&, auto&&) {
                            if (*rebuilding || !*recording || (*recording)->id != id || (*recording)->index != i) return;
                            recording->reset(); // clicked elsewhere: stop recording
                            m_dispatcher.TryEnqueue([weak_rebuild]() { if (auto r = weak_rebuild.lock()) (*r)(); });
                        });
                    }
                    keys.Children().Append(chip);
                }
            }
            *rebuilding = false;
        };
        (*rebuild)();
        Button reset;
        reset.Style(app_resource<Style>(L"DoraQuietButton"));
        reset.Content(box_value(L"Reset all shortcuts"));
        reset.Margin(ThicknessHelper::FromLengths(0, 12, 0, 0));
        reset.Click([keymap, recording, rebuild, note](auto&&, auto&&) {
            keymap->reset();
            recording->reset();
            note.Text(L"All shortcuts are back to the defaults.");
            (*rebuild)();
        });
        keys_panel.Children().Append(reset);
        ScrollViewer keys_scroll;
        keys_scroll.Content(keys_panel);
        keys_scroll.Height(500);
        keys_scroll.Visibility(Visibility::Collapsed);

        // General | Shortcuts (quiet pills, like the tabs).
        StackPanel pages;
        pages.Orientation(Orientation::Horizontal);
        pages.Spacing(4);
        pages.Margin(ThicknessHelper::FromLengths(0, 0, 0, 8));
        auto make_page_button = [](wchar_t const* text) {
            Button b;
            b.Style(app_resource<Style>(L"DoraQuietButton"));
            b.Content(box_value(text));
            return b;
        };
        auto general_button = make_page_button(L"General");
        auto keys_button = make_page_button(L"Shortcuts");
        auto show_page = [general_button, keys_button, scroll, keys_scroll](bool keys) {
            scroll.Visibility(keys ? Visibility::Collapsed : Visibility::Visible);
            keys_scroll.Visibility(keys ? Visibility::Visible : Visibility::Collapsed);
            general_button.Background(dora_brush(keys ? L"DoraClearBrush" : L"DoraPressedBrush"));
            general_button.Foreground(dora_brush(keys ? L"DoraMutedBrush" : L"DoraTextBrush"));
            keys_button.Background(dora_brush(keys ? L"DoraPressedBrush" : L"DoraClearBrush"));
            keys_button.Foreground(dora_brush(keys ? L"DoraTextBrush" : L"DoraMutedBrush"));
        };
        general_button.Click([show_page](auto&&, auto&&) { show_page(false); });
        keys_button.Click([show_page](auto&&, auto&&) { show_page(true); });
        pages.Children().Append(general_button);
        pages.Children().Append(keys_button);
        show_page(false);

        StackPanel content;
        content.Children().Append(pages);
        content.Children().Append(scroll);
        content.Children().Append(keys_scroll);
        dialog.Content(content);

        m_dialogOpen = true;
        const auto result = co_await dialog.ShowAsync();
        auto self = weak.get();
        if (!self) co_return;
        self->m_dialogOpen = false;
        if (result != ContentDialogResult::Primary) co_return;
        self->m_keymap = *keymap;
        try
        {
            Windows::Storage::ApplicationData::Current().LocalSettings().Values().Insert(
                L"shortcuts", box_value(hstring{ self->m_keymap.serialize_changes() }));
        }
        catch (...)
        {
        }
        self->ApplyKeyTexts();
        self->m_startMode = std::max(0, start.SelectedIndex());
        self->m_startFolder = trim_trailing_slash(std::wstring{ folder.Text() });
        self->m_theme = std::max(0, theme.SelectedIndex());
        self->m_mica = mica.IsChecked().Value();
        self->m_verifyCopies = verify.IsChecked().Value();
        if (const bool on = sizes.IsChecked().Value(); on != self->m_folderSizes)
        {
            self->m_folderSizes = on;
            for (auto const& t : self->m_tabs)
            {
                t->sizes_stop.request_stop();
                if (on && t->loaded) self->StartFolderSizes(t);
            }
        }
        self->ApplyViewOptions(hidden.IsChecked().Value(), system.IsChecked().Value(), extensions.IsChecked().Value()); // saves too
        self->SaveSettings();
        self->ApplyTheme();
    }


    // ---- columns -------------------------------------------------------------------------------

    namespace
    {
        struct OptionalColumn
        {
            std::int32_t bit;
            std::int32_t grid_column;
            double width; // without the 16 px gap
            wchar_t const* label;
        };
        constexpr OptionalColumn optional_columns[]{
            { 1, 2, 150, L"Date created" },
            { 2, 3, 150, L"Type" },
            { 4, 4, 56, L"Extension" },
            { 8, 5, 56, L"Attributes" },
        };
    }

    void MainWindow::ApplyColumns()
    {
        ++m_columnsVersion;
        std::int32_t shown = m_columns;
        auto apply = [&](Grid const& grid, bool header) {
            if (!grid || grid.ColumnDefinitions().Size() < 7) return;
            for (auto const& col : optional_columns)
            {
                const bool on = (shown & col.bit) != 0;
                grid.ColumnDefinitions().GetAt(col.grid_column).Width(GridLengthHelper::FromPixels(on ? col.width + 16 : 0));
            }
            for (auto const& child : grid.Children())
            {
                const auto column = Grid::GetColumn(child.as<FrameworkElement>());
                for (auto const& col : optional_columns)
                {
                    if (col.grid_column == column && Grid::GetColumnSpan(child.as<FrameworkElement>()) == 1)
                        child.Visibility((shown & col.bit) ? Visibility::Visible : Visibility::Collapsed);
                }
            }
            if (!header) grid.Tag(box_value(m_columnsVersion));
        };
        // Narrow splits show Name, Modified and Size only.
        for (auto& [id, pane] : m_panes)
        {
            shown = pane->narrow ? 0 : m_columns;
            apply(pane->ColumnHeader, true);
            // Rows on screen now; others get it as they are (re)used (OnContainerContentChanging).
            if (auto panel = pane->FileList.ItemsPanelRoot())
            {
                for (auto const& child : panel.Children())
                {
                    if (auto item = child.try_as<ListViewItem>()) apply(item.ContentTemplateRoot().try_as<Grid>(), false);
                }
            }
        }
    }

    void MainWindow::OnContainerContentChanging(ListViewBase const& sender, ContainerContentChangingEventArgs const& args)
    {
        if (args.InRecycleQueue()) return;
        // A reused container takes on its new item's look: only the row picked up for a drag is see-through.
        args.ItemContainer().Opacity(m_liftedIndex >= 0 && static_cast<std::int32_t>(args.ItemIndex()) == m_liftedIndex &&
                                             PaneOfElement(sender) == &P()
                                         ? 0.6
                                         : 1.0);
        auto* pane = PaneOfElement(sender);
        if (!pane || pane->appliedMode != view_details) return; // columns exist in the details view only
        const std::int32_t shown = pane && pane->narrow ? 0 : m_columns;
        auto grid = args.ItemContainer().ContentTemplateRoot().try_as<Grid>();
        if (!grid || grid.ColumnDefinitions().Size() < 7) return;
        if (auto tag = grid.Tag(); tag && unbox_value<std::uint32_t>(tag) == m_columnsVersion) return; // already current
        for (auto const& col : optional_columns)
        {
            const bool on = (shown & col.bit) != 0;
            grid.ColumnDefinitions().GetAt(col.grid_column).Width(GridLengthHelper::FromPixels(on ? col.width + 16 : 0));
        }
        for (auto const& child : grid.Children())
        {
            auto element = child.as<FrameworkElement>();
            const auto column = Grid::GetColumn(element);
            for (auto const& col : optional_columns)
            {
                if (col.grid_column == column && Grid::GetColumnSpan(element) == 1)
                    child.Visibility((shown & col.bit) ? Visibility::Visible : Visibility::Collapsed);
            }
        }
        grid.Tag(box_value(m_columnsVersion));
    }

    void MainWindow::BuildColumnsMenu(IVector<MenuFlyoutItemBase> const& items)
    {
        for (auto const& col : optional_columns)
        {
            ToggleMenuFlyoutItem item;
            item.Text(col.label);
            item.IsChecked((m_columns & col.bit) != 0);
            const auto bit = col.bit;
            item.Click([weak = get_weak(), bit](IInspectable const& sender, auto&&) {
                auto self = weak.get();
                if (!self) return;
                const bool on = sender.as<ToggleMenuFlyoutItem>().IsChecked();
                self->m_columns = on ? (self->m_columns | bit) : (self->m_columns & ~bit);
                self->SaveSettings();
                self->ApplyColumns();
                for (auto const& [toggle, b] : self->m_columnToggles) toggle.IsChecked((self->m_columns & b) != 0);
            });
            m_columnToggles.push_back({ item, bit });
            items.Append(item);
        }
    }

    // ---- views: details, columns and icons ------------------------------------------------------
    //
    // One scale (design system: ViewControl): Details, Columns, then the icon zoom levels. The
    // footer chip shows where the view is on it; Ctrl+wheel, the view panel and Ctrl+= / Ctrl+-
    // move along it. The view is the same in every split.

    namespace
    {
        constexpr double columns_item_width = 280, columns_item_height = 32;

        struct TileSize
        {
            double width, height;   // the tile (ItemsWrapGrid item size)
            std::uint32_t picture;  // thumbnail edge asked for, in view pixels
        };
        TileSize tile_size(std::int32_t zoom)
        {
            const auto picture = static_cast<std::uint32_t>(96.0 * zoom / 100.0 + 0.5);
            // Room around the picture for the padding and two lines of name (see TileTemplate).
            return { std::max(96.0, picture + 36.0), picture + 54.0, picture };
        }

        ItemsPanelTemplate wrap_panel(bool vertical, double width, double height)
        {
            wchar_t xaml[320];
            std::swprintf(xaml, std::size(xaml),
                          L"<ItemsPanelTemplate xmlns=\"http://schemas.microsoft.com/winfx/2006/xaml/presentation\">"
                          L"<ItemsWrapGrid Orientation=\"%s\" ItemWidth=\"%.0f\" ItemHeight=\"%.0f\" /></ItemsPanelTemplate>",
                          vertical ? L"Vertical" : L"Horizontal", width, height);
            return Markup::XamlReader::Load(xaml).as<ItemsPanelTemplate>();
        }
    }

    Windows::Foundation::Point MainWindow::ScrollOffset()
    {
        auto scroller = ListScroller();
        if (!scroller) return { 0, 0 };
        return { static_cast<float>(scroller.HorizontalOffset()), static_cast<float>(scroller.VerticalOffset()) };
    }

    MainWindow::ItemLayout MainWindow::Layout()
    {
        ItemLayout layout{ List().ActualWidth(), row_height, 0, 0, 1, false };
        if (ViewMode() == view_details) return layout;
        layout.tiles = true;
        if (ViewMode() == view_columns)
        {
            layout.column_major = true;
            layout.width = columns_item_width;
            layout.height = columns_item_height;
        }
        else
        {
            const auto tile = tile_size(IconZoom());
            layout.width = tile.width;
            layout.height = tile.height;
        }
        if (auto panel = List().ItemsPanelRoot())
        {
            const auto offset = ScrollOffset();
            const auto origin = panel.TransformToVisual(List()).TransformPoint({ 0, 0 });
            layout.origin_x = origin.X + offset.X; // content coordinates, like the marquee's
            layout.origin_y = origin.Y + offset.Y;
            layout.columns = std::max(1, static_cast<std::int32_t>(panel.ActualWidth() / layout.width));
            if (layout.column_major)
            {
                // Items per column: what fits in the list's height (the panel is as tall as the view).
                const double height = std::max(panel.ActualHeight(), List().ActualHeight() - origin.Y);
                layout.rows = std::max(1, static_cast<std::int32_t>(height / layout.height));
            }
        }
        return layout;
    }

    void MainWindow::ApplyPaneTemplate(Pane& pane, bool force)
    {
        const std::int32_t mode = pane.tab ? pane.tab->view_mode : m_viewMode;
        const std::int32_t zoom = pane.tab ? pane.tab->icon_zoom : m_iconZoom;
        if (!force && pane.appliedMode == mode && (mode != view_icons || pane.appliedZoom == zoom)) return;
        pane.appliedMode = mode;
        pane.appliedZoom = zoom;
        auto resources = Root().Resources();
        const auto tile = tile_size(zoom);
        const double scale = Root().XamlRoot() ? Root().XamlRoot().RasterizationScale() : 1.0;
        auto list = pane.FileList;
        auto& source = pane.source;
        const bool columns = mode == view_columns;
        if (mode == view_details)
        {
            list.ItemsPanel(resources.Lookup(box_value(L"DetailsPanel")).as<ItemsPanelTemplate>());
            list.ItemContainerStyle(m_detailsStyle);
            list.ItemTemplate(m_detailsTemplate);
            source->SetThumbnailSize(0);
        }
        else if (columns)
        {
            list.ItemsPanel(wrap_panel(true, columns_item_width, columns_item_height));
            list.ItemContainerStyle(resources.Lookup(box_value(L"ColumnsItemStyle")).as<Style>());
            list.ItemTemplate(resources.Lookup(box_value(L"ColumnsTemplate")).as<DataTemplate>());
            source->SetThumbnailSize(0);
        }
        else
        {
            list.ItemsPanel(wrap_panel(false, tile.width, tile.height));
            list.ItemContainerStyle(resources.Lookup(box_value(L"TileItemStyle")).as<Style>());
            list.ItemTemplate(resources.Lookup(box_value(L"TileTemplate")).as<DataTemplate>());
            source->SetThumbnailSize(static_cast<std::uint32_t>(tile.picture * scale));
        }
        // Columns scroll sideways; the others down.
        ScrollViewer::SetHorizontalScrollMode(list, columns ? ScrollMode::Enabled : ScrollMode::Disabled);
        ScrollViewer::SetHorizontalScrollBarVisibility(list, columns ? ScrollBarVisibility::Auto : ScrollBarVisibility::Disabled);
        ScrollViewer::SetVerticalScrollMode(list, columns ? ScrollMode::Disabled : ScrollMode::Enabled);
        ScrollViewer::SetVerticalScrollBarVisibility(list, columns ? ScrollBarVisibility::Disabled : ScrollBarVisibility::Auto);
        pane.ColumnHeader.Visibility(mode == view_details ? Visibility::Visible : Visibility::Collapsed); // others: ... > Sort by
        pane.scroller = nullptr; // the list's scroll viewer is found again for the new panel
    }

    void MainWindow::ApplyView()
    {
        for (auto& [id, pane] : m_panes) ApplyPaneTemplate(*pane, true);
        UpdateViewControls();
        ApplyDetailsPanel();
        if (m_active) m_source->Reset(VisibleEntries(*m_active), m_active->path); // fresh items for the new template
        UpdateCounts();
        for (auto& [id, pane] : m_panes)
        {
            if (id != m_pane) RefreshPane(*pane);
        }
    }

    std::int32_t MainWindow::ViewMode() const
    {
        return m_active ? m_active->view_mode : m_viewMode;
    }

    std::int32_t MainWindow::IconZoom() const
    {
        return m_active ? m_active->icon_zoom : m_iconZoom;
    }

    namespace
    {
        // The folders' own views, shared by every window of this process; kept in
        // LocalFolder\folder-views.txt.
        struct FolderViewStore
        {
            core::FolderViews views;
            std::wstring file;
            bool loaded = false;
        };

        FolderViewStore& folder_view_store()
        {
            static FolderViewStore store;
            if (!store.loaded)
            {
                store.loaded = true;
                try
                {
                    store.file = std::wstring{ Windows::Storage::ApplicationData::Current().LocalFolder().Path() } + L"\\folder-views.txt";
                    store.views.load_file(store.file);
                }
                catch (...)
                {
                }
            }
            return store;
        }

        void save_folder_views()
        {
            auto& store = folder_view_store();
            if (!store.file.empty()) store.views.save_file(store.file);
        }
    }

    void MainWindow::ApplyFolderView(TabState& tab)
    {
        if (auto view = folder_view_store().views.find(tab.path))
        {
            tab.view_mode = std::clamp(view->mode, 0, 2);
            tab.icon_zoom = zoom_levels[nearest_zoom_index(view->zoom)];
            tab.sort = view->sort;
        }
        else
        {
            tab.view_mode = m_viewMode;
            tab.icon_zoom = m_iconZoom;
            tab.sort = m_defaultSort;
        }
    }

    void MainWindow::RememberFolderView()
    {
        if (!m_active || m_active->path.empty()) return;
        auto& tab = *m_active;
        core::FolderView view{ tab.view_mode, tab.icon_zoom, tab.sort };
        // Back to exactly the view all folders use: nothing of its own to keep.
        if (view == core::FolderView{ m_viewMode, m_iconZoom, m_defaultSort }) folder_view_store().views.forget(tab.path);
        else folder_view_store().views.remember(tab.path, view);
        save_folder_views();
        UpdateViewControls();
    }

    void MainWindow::ResetFolderView()
    {
        if (!m_active) return;
        folder_view_store().views.forget(m_active->path);
        save_folder_views();
        const auto old_sort = m_active->sort;
        ApplyFolderView(*m_active);
        if (old_sort.key != m_active->sort.key || old_sort.ascending != m_active->sort.ascending) ResortAsync(m_active);
        UpdateSortArrows();
        ApplyView();
    }

    void MainWindow::UseViewForAll()
    {
        if (!m_active) return;
        m_viewMode = m_active->view_mode;
        m_iconZoom = m_active->icon_zoom;
        m_defaultSort = m_active->sort;
        folder_view_store().views.clear();
        save_folder_views();
        SaveSettings();
        // Every open tab now shows its folder this way.
        for (auto const& tab : m_tabs)
        {
            const bool resort = tab->sort.key != m_defaultSort.key || tab->sort.ascending != m_defaultSort.ascending;
            ApplyFolderView(*tab);
            if (resort && tab->loaded) ResortAsync(tab);
        }
        UpdateSortArrows();
        ApplyView();
    }

    void MainWindow::OnViewResetClick(IInspectable const&, RoutedEventArgs const&) { ResetFolderView(); }
    void MainWindow::OnViewForAllClick(IInspectable const&, RoutedEventArgs const&) { UseViewForAll(); }

    std::int32_t MainWindow::ViewLevel() const
    {
        if (ViewMode() != view_icons) return ViewMode();
        return 2 + nearest_zoom_index(IconZoom());
    }

    void MainWindow::SetViewLevel(std::int32_t level)
    {
        level = std::clamp(level, 0, level_count - 1);
        if (!m_active || level == ViewLevel()) return;
        if (level < 2) m_active->view_mode = level;
        else
        {
            m_active->view_mode = view_icons;
            m_active->icon_zoom = zoom_levels[level - 2];
        }
        RememberFolderView();
        ApplyView();
    }

    void MainWindow::ZoomBy(std::int32_t steps)
    {
        SetViewLevel(ViewLevel() + steps);
    }

    void MainWindow::SetViewMode(std::int32_t mode, bool focus_list)
    {
        mode = std::clamp(mode, 0, 2);
        if (!m_active || mode == ViewMode()) return;
        m_active->view_mode = mode; // Icons comes back at its last zoom
        RememberFolderView();
        ApplyView();
        if (focus_list) FocusList();
    }

    void MainWindow::UpdateViewControls()
    {
        wchar_t const* names[]{ L"Details", L"Columns", L"Icons" };
        const bool panel_open = ViewFlyout().IsOpen();
        auto muted = dora_brush(L"DoraMutedBrush");
        auto accent = dora_brush(L"DoraAccentBrush");
        for (auto& [id, pane] : m_panes)
        {
            // Each split's chip: the view of the folder it shows.
            const std::int32_t pane_mode = std::clamp(pane->tab ? pane->tab->view_mode : m_viewMode, 0, 2);
            const auto pane_zoom = std::to_wstring(pane->tab ? pane->tab->icon_zoom : m_iconZoom) + L"%";
            pane->ViewChipIcons.Visibility(pane_mode == view_icons ? Visibility::Visible : Visibility::Collapsed);
            pane->ViewChipColumns.Visibility(pane_mode == view_columns ? Visibility::Visible : Visibility::Collapsed);
            pane->ViewChipDetails.Visibility(pane_mode == view_details ? Visibility::Visible : Visibility::Collapsed);
            pane->ViewChipText.Text(pane_mode == view_icons ? pane_zoom : std::wstring{ names[pane_mode] });
            // While its panel is open the chip wears the accent (the chip's "on" look).
            const bool on = panel_open && m_viewChipOpen == pane->ViewButton;
            pane->ViewButton.Background(on ? dora_brush(L"DoraAccentFillBrush") : dora_brush(L"DoraClearBrush"));
            pane->ViewButton.Foreground(on ? accent : muted);
            for (auto const& path : { pane->ViewChipIcons, pane->ViewChipColumns, pane->ViewChipDetails }) path.Stroke(on ? accent : muted);
            ToolTipService::SetToolTip(pane->ViewButton, box_value(L"View: " + std::wstring{ names[pane_mode] } +
                                                                   (pane_mode == view_icons ? L" " + pane_zoom : L"") +
                                                                   L" (Ctrl + mouse wheel)"));
        }
        if (m_scoped) return; // inside WithPane: the panel and menus belong to the active split

        // The panel and the menus: the active folder's view.
        const std::int32_t mode = std::clamp(ViewMode(), 0, 2);
        const auto zoom_text = std::to_wstring(IconZoom()) + L"%";
        const bool own = m_active && folder_view_store().views.find(m_active->path).has_value();
        ViewScopeText().Text(own ? L"This folder only" : L"Same as all folders");
        ViewResetButton().Visibility(own ? Visibility::Visible : Visibility::Collapsed);
        ViewForAllButton().Visibility(own ? Visibility::Visible : Visibility::Collapsed);
        ViewDetailsItem().IsChecked(mode == view_details);
        ViewColumnsItem().IsChecked(mode == view_columns);
        ViewIconsItem().IsChecked(mode == view_icons);
        ZoomInItem().IsEnabled(ViewLevel() < level_count - 1);
        ZoomOutItem().IsEnabled(ViewLevel() > 0);

        // The panel: header, the current mode, the slider.
        ViewValueText().Text(mode == view_icons ? L"Icons · " + zoom_text : std::wstring{ names[mode] });
        ViewModeIconsZoom().Text(mode == view_icons ? zoom_text : L"");
        struct ModeRow { Button button; Microsoft::UI::Xaml::Shapes::Path path; std::int32_t mode; };
        for (auto const& row : { ModeRow{ ViewModeIcons(), ViewModeIconsPath(), view_icons },
                                 ModeRow{ ViewModeColumns(), ViewModeColumnsPath(), view_columns },
                                 ModeRow{ ViewModeDetails(), ViewModeDetailsPath(), view_details } })
        {
            const bool current = row.mode == mode;
            row.button.Background(current ? dora_brush(L"DoraAccentFillBrush") : dora_brush(L"DoraClearBrush"));
            row.button.Foreground(current ? accent : dora_brush(L"DoraTextBrush"));
            row.path.Stroke(current ? accent : muted);
        }
        m_updatingView = true;
        ViewSlider().Maximum(level_count - 1);
        ViewSlider().Value(ViewLevel());
        m_updatingView = false;
    }

    void MainWindow::OnListWheel(IInspectable const& sender, PointerRoutedEventArgs const& args)
    {
        if ((args.KeyModifiers() & Windows::System::VirtualKeyModifiers::Control) != Windows::System::VirtualKeyModifiers::Control) return;
        const auto delta = args.GetCurrentPoint(sender.as<UIElement>()).Properties().MouseWheelDelta();
        if (delta == 0) return;
        args.Handled(true);
        EnsureActivePane(sender);
        WheelZoom(delta);
    }

    void MainWindow::WheelZoom(std::int32_t delta)
    {
        // One stop per notch (precision touchpads send smaller deltas: gather them up).
        static std::int32_t pending = 0;
        pending += delta;
        const auto steps = pending / WHEEL_DELTA;
        if (steps == 0) return;
        pending -= steps * WHEEL_DELTA;
        ZoomBy(steps); // wheel up (away from you) = bigger
    }

    void MainWindow::OnViewModeClick(IInspectable const& sender, RoutedEventArgs const&)
    {
        // From the view panel: stay in it (it stays open); from the menu: back to the list.
        SetViewMode(std::stoi(std::wstring{ unbox_value<hstring>(sender.as<FrameworkElement>().Tag()) }),
                    !sender.try_as<Button>());
    }

    void MainWindow::OnZoomInClick(IInspectable const&, RoutedEventArgs const&) { ZoomBy(1); }
    void MainWindow::OnZoomOutClick(IInspectable const&, RoutedEventArgs const&) { ZoomBy(-1); }

    void MainWindow::OnViewFlyoutOpened(IInspectable const&, IInspectable const&)
    {
        UpdateViewControls();
    }

    void MainWindow::OnViewFlyoutClosed(IInspectable const&, IInspectable const&)
    {
        UpdateViewControls();
        m_viewChipOpen = nullptr;
    }

    void MainWindow::OnViewSliderChanged(IInspectable const&, Primitives::RangeBaseValueChangedEventArgs const& args)
    {
        if (m_updatingView) return;
        SetViewLevel(static_cast<std::int32_t>(std::lround(args.NewValue())));
    }

    void MainWindow::OnSortMenuClick(IInspectable const& sender, RoutedEventArgs const&)
    {
        const auto key = std::stoi(std::wstring{ unbox_value<hstring>(sender.as<FrameworkElement>().Tag()) });
        SetSort(static_cast<core::SortKey>(key));
    }

    // ---- splits ---------------------------------------------------------------------------------
    //
    // The content area holds up to four splits (panes) laid out by m_layout, each with its own
    // tabs, header, list and footer, made from PaneTemplate. The active split (m_pane) is what the
    // sidebar, keys and menus act on: List(), FileList(), PathBox()... return its parts. A click
    // into a split, F6, or files dragged onto it make it active; its card gets a soft outline.
    // Design: the "Dora Split View" canvas in Claude Design.

    ListView MainWindow::List()
    {
        return P().FileList;
    }

    Pane* MainWindow::PaneById(std::uint32_t id)
    {
        auto it = m_panes.find(id);
        return it == m_panes.end() ? nullptr : it->second.get();
    }

    Pane* MainWindow::PaneOfElement(IInspectable const& element)
    {
        for (auto node = element.try_as<DependencyObject>(); node; node = Media::VisualTreeHelper::GetParent(node))
        {
            for (auto& [id, pane] : m_panes)
            {
                if (pane->root == node) return pane.get();
            }
        }
        return nullptr;
    }

    Pane* MainWindow::PaneShowing(TabState const& tab)
    {
        auto* pane = PaneById(tab.pane);
        return pane && pane->tab.get() == &tab ? pane : nullptr;
    }

    Pane& MainWindow::CreatePane(std::uint32_t id)
    {
        auto owned = std::make_unique<Pane>();
        Pane& pane = *owned;
        pane.id = id;
        pane.root = Root().Resources().Lookup(box_value(L"PaneTemplate")).as<DataTemplate>().LoadContent().as<Grid>();
#define DORA_PANE_FIND(type, name) pane.name = pane.root.FindName(L"" #name).as<type>();
        DORA_PANE_PARTS(DORA_PANE_FIND)
#undef DORA_PANE_FIND

        // Colours that differ between the active split and the others (UpdatePaneLooks). Set
        // before the controls apply their templates, so the templates pick these brushes up.
        pane.tabBack = Media::SolidColorBrush{};
        pane.tabFore = Media::SolidColorBrush{};
        pane.selection = Media::SolidColorBrush{};
        pane.selectionHover = Media::SolidColorBrush{};
        pane.check = Media::SolidColorBrush{};
        pane.heading = Media::SolidColorBrush{};
        auto tab_resources = pane.Tabs.Resources();
        tab_resources.Insert(box_value(L"TabViewItemHeaderBackgroundSelected"), pane.tabBack);
        tab_resources.Insert(box_value(L"TabViewItemHeaderForegroundSelected"), pane.tabFore);
        auto list_resources = pane.FileList.Resources();
        list_resources.Insert(box_value(L"ListViewItemBackgroundSelected"), pane.selection);
        list_resources.Insert(box_value(L"ListViewItemBackgroundSelectedPointerOver"), pane.selectionHover);
        list_resources.Insert(box_value(L"ListViewItemBackgroundSelectedPressed"), pane.selectionHover);
        list_resources.Insert(box_value(L"DoraPaneCheckBrush"), pane.check);

        pane.source = make_self<app::FileListSource>(m_hiDpiIcons);
        pane.source->SetShowExtensions(m_showExtensions);
        pane.source->SetCutPaths(m_cutPaths);
        pane.FileList.ItemsSource(pane.source.as<Windows::Foundation::Collections::IObservableVector<IInspectable>>());

        // Tabs. Handlers look the split up by id: a closed split's elements may still raise events.
        pane.Tabs.AddTabButtonClick([this, id](auto&&, auto&&) {
            SwitchPane(id, false);
            AddTab(known_folder(FOLDERID_Profile), {}, true);
        });
        pane.Tabs.TabCloseRequested({ this, &MainWindow::OnTabCloseRequested });
        pane.Tabs.SelectionChanged([this, id](IInspectable const&, SelectionChangedEventArgs const&) {
            auto* p = PaneById(id);
            if (!p) return;
            auto tab = TabFor(p->Tabs.SelectedItem());
            if (!tab || tab->pane != id) return;
            if (id == m_pane) ActivateTab(tab);
            else ShowTabInPane(*p, tab);
        });
        pane.Tabs.TabItemsChanged({ this, &MainWindow::OnTabItemsChanged });
        pane.Tabs.Loaded([](IInspectable const& sender, auto&&) {
            // New tabs should appear at once with their name: TabView's list fades new items in by
            // default, which made the name show up after the folder content.
            std::vector<DependencyObject> stack{ sender.as<DependencyObject>() };
            while (!stack.empty())
            {
                auto node = stack.back();
                stack.pop_back();
                if (auto list = node.try_as<ListView>())
                {
                    list.ItemContainerTransitions(Media::Animation::TransitionCollection{});
                    return;
                }
                const auto count = Media::VisualTreeHelper::GetChildrenCount(node);
                for (std::int32_t i = 0; i < count; ++i) stack.push_back(Media::VisualTreeHelper::GetChild(node, i));
            }
        });
        // Dragging a tab: to another split's tab strip, or onto a split's card to make a new split.
        pane.Tabs.TabDragStarting([this](TabView const&, TabViewTabDragStartingEventArgs const& args) {
            m_draggedTab = TabFor(args.Tab());
            if (m_draggedTab) Log(L"tabdrag\tstart\t%s\n", m_draggedTab->path.c_str());
            args.Data().SetText(L"dora-tab");
            args.Data().RequestedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move);
        });
        pane.Tabs.TabDragCompleted([this](auto&&, auto&&) {
            m_draggedTab = nullptr;
            for (auto& [pid, p] : m_panes) p->SplitZone.Visibility(Visibility::Collapsed);
        });
        pane.Tabs.TabStripDragOver([this, id](IInspectable const&, DragEventArgs const& args) {
            if (m_draggedTab && m_draggedTab->pane != id)
                args.AcceptedOperation(Windows::ApplicationModel::DataTransfer::DataPackageOperation::Move);
        });
        pane.Tabs.TabStripDrop([this, id](IInspectable const&, DragEventArgs const& args) {
            auto* p = PaneById(id);
            if (!p || !m_draggedTab || m_draggedTab->pane == id) return;
            // Where on the strip: before the first tab whose middle is right of the pointer.
            const double x = args.GetPosition(p->Tabs).X;
            std::int32_t index = -1;
            auto items = p->Tabs.TabItems();
            for (std::uint32_t i = 0; i < items.Size(); ++i)
            {
                auto item = items.GetAt(i).as<FrameworkElement>();
                const double left = item.TransformToVisual(p->Tabs).TransformPoint({ 0, 0 }).X;
                if (left + item.ActualWidth() / 2 > x)
                {
                    index = static_cast<std::int32_t>(i);
                    break;
                }
            }
            // After the drag has fully finished: TabView still updates its own list while it ends.
            m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low,
                                    [weak = get_weak(), tab = std::exchange(m_draggedTab, nullptr), id, index]() {
                                        if (auto self = weak.get()) self->MoveTabToPane(tab, id, index);
                                    });
        });
        pane.Tabs.SizeChanged([this](auto&&, auto&&) { UpdateCaptionRegions(); });

        // Header
        pane.BackButton.Click({ this, &MainWindow::OnBackClick });
        pane.ForwardButton.Click({ this, &MainWindow::OnForwardClick });
        pane.PathArea.Tapped({ this, &MainWindow::OnPathAreaTapped });
        pane.PathArea.PointerEntered({ this, &MainWindow::OnPathAreaPointerEntered });
        pane.PathArea.PointerExited({ this, &MainWindow::OnPathAreaPointerExited });
        pane.PathBox.PreviewKeyDown({ this, &MainWindow::OnPathBoxKeyDown });
        pane.PathBox.LostFocus({ this, &MainWindow::OnPathBoxLostFocus });
        pane.PathBox.TextChanged({ this, &MainWindow::OnPathTextChanged });
        pane.PathBox.QuerySubmitted({ this, &MainWindow::OnPathQuerySubmitted });
        pane.FilterBox.TextChanged({ this, &MainWindow::OnFilterTextChanged });
        pane.FilterBox.PreviewKeyDown({ this, &MainWindow::OnFilterKeyDown });
        pane.FilterBox.GotFocus({ this, &MainWindow::OnFilterGotFocus });
        pane.FilterBox.LostFocus({ this, &MainWindow::OnFilterLostFocus });
        pane.SubfoldersToggle.Click({ this, &MainWindow::OnSubfoldersToggled });
        pane.ContentsToggle.Click({ this, &MainWindow::OnContentsToggled });
        pane.SearchArea.Tapped([this, id](auto&&, auto&&) {
            if (auto* p = PaneById(id); p && p->FilterBox.FocusState() == FocusState::Unfocused)
            {
                SwitchPane(id, false);
                p->FilterBox.Focus(FocusState::Programmatic);
            }
        });
        auto show_menu = [this](MenuFlyout const& menu, IInspectable const& sender) {
            EnsureActivePane(sender);
            Primitives::FlyoutShowOptions options;
            options.Placement(Primitives::FlyoutPlacementMode::BottomEdgeAlignedRight);
            menu.ShowAt(sender.as<DependencyObject>(), options);
        };
        pane.NewButton.Click([this, show_menu](IInspectable const& sender, auto&&) { show_menu(NewMenu(), sender); });
        pane.MoreButton.Click([this, show_menu](IInspectable const& sender, auto&&) { show_menu(ViewMenu(), sender); });
        pane.DetailsToggle.Click([this](IInspectable const& sender, auto&&) {
            EnsureActivePane(sender);
            ToggleDetailsPanel();
        });
        HookDetailsGrip(pane);
        pane.DetailsPreview.PointerWheelChanged([this, id = pane.id](IInspectable const&, PointerRoutedEventArgs const& args) {
            auto* p = PaneById(id);
            if (!p || !p->preview) return;
            const auto props = args.GetCurrentPoint(nullptr).Properties();
            if (p->preview->ForwardWheel(props.MouseWheelDelta(), props.IsHorizontalMouseWheel())) args.Handled(true);
        });
        pane.ViewButton.Click([this](IInspectable const& sender, auto&&) {
            EnsureActivePane(sender);
            m_viewChipOpen = sender.as<Button>();
            Primitives::FlyoutShowOptions options;
            options.Placement(Primitives::FlyoutPlacementMode::TopEdgeAlignedRight);
            ViewFlyout().ShowAt(sender.as<DependencyObject>(), options);
        });

        // Column labels
        pane.NameHeader.Click({ this, &MainWindow::OnNameHeaderClick });
        pane.ModifiedHeader.Click({ this, &MainWindow::OnModifiedHeaderClick });
        pane.CreatedHeader.Click({ this, &MainWindow::OnCreatedHeaderClick });
        pane.TypeHeader.Click({ this, &MainWindow::OnTypeHeaderClick });
        pane.ExtensionHeader.Click({ this, &MainWindow::OnTypeHeaderClick });
        pane.AttributesHeader.Click({ this, &MainWindow::OnAttributesHeaderClick });
        pane.SizeHeader.Click({ this, &MainWindow::OnSizeHeaderClick });
        {
            MenuFlyout header_menu; // right-click the column labels to choose columns
            BuildColumnsMenu(header_menu.Items());
            pane.ColumnHeader.ContextFlyout(header_menu);
        }

        // The list
        auto list = pane.FileList;
        list.DoubleTapped({ this, &MainWindow::OnFileListDoubleTapped });
        list.SelectionChanged({ this, &MainWindow::OnFileListSelectionChanged });
        list.ContextRequested({ this, &MainWindow::OnFileListContextRequested });
        list.DragEnter({ this, &MainWindow::OnListDragEnter });
        list.DragOver({ this, &MainWindow::OnListDragOver });
        list.Drop({ this, &MainWindow::OnListDrop });
        list.ContainerContentChanging({ this, &MainWindow::OnContainerContentChanging });
        // handledEventsToo: the rows handle pointer input themselves.
        list.AddHandler(UIElement::PointerPressedEvent(), box_value(PointerEventHandler{ this, &MainWindow::OnListPointerPressed }), true);
        list.AddHandler(UIElement::PointerMovedEvent(), box_value(PointerEventHandler{ this, &MainWindow::OnListPointerMoved }), true);
        list.AddHandler(UIElement::PointerReleasedEvent(), box_value(PointerEventHandler{ this, &MainWindow::OnListPointerReleased }), true);
        list.PointerCaptureLost([this](auto&&, auto&&) { if (m_marqueeActive) EndMarquee(); });
        // Ctrl+wheel: view and zoom (the list's scroller does not scroll while Ctrl is down).
        list.AddHandler(UIElement::PointerWheelChangedEvent(), box_value(PointerEventHandler{ this, &MainWindow::OnListWheel }), true);
        // Preview (before the list): the list would otherwise turn Enter into "select only the
        // focused row" before we open the selection.
        list.PreviewKeyDown({ this, &MainWindow::OnFileListKeyDown });
        list.GotFocus([this](auto&&, auto&&) { UpdateFocusVisual(); });
        list.DragLeave([this](auto&&, auto&&) {
            DragHoverEnd();
            HideDropHighlight();
        });
        list.LostFocus([this](auto&&, auto&&) {
            m_dispatcher.TryEnqueue([weak = get_weak()]() { if (auto self = weak.get()) self->UpdateFocusVisual(); });
        });
        pane.RenameBox.KeyDown({ this, &MainWindow::OnRenameKeyDown });
        pane.RenameBox.LostFocus({ this, &MainWindow::OnRenameLostFocus });
        pane.RenameBox.TextChanged([this](auto&&, auto&&) { if (m_renameIndex >= 0) FitRenameBox(); });
        pane.FocusSink.KeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
            // Empty folder: only going up makes sense.
            const auto key = args.Key();
            const bool modifiers = ::GetKeyState(VK_SHIFT) < 0 || ::GetKeyState(VK_CONTROL) < 0 || ::GetKeyState(VK_MENU) < 0;
            if (!modifiers && (key == Windows::System::VirtualKey::Back || key == Windows::System::VirtualKey::Left))
            {
                GoUp();
                args.Handled(true);
            }
        });

        // Any click in a split makes it the active one (handledEventsToo: buttons and rows handle
        // their clicks themselves); so does moving into it with the keyboard (Tab).
        pane.root.AddHandler(UIElement::PointerPressedEvent(),
                             box_value(PointerEventHandler([this](IInspectable const& sender, PointerRoutedEventArgs const&) { EnsureActivePane(sender); })),
                             true);
        pane.root.GotFocus([this](IInspectable const& sender, RoutedEventArgs const& args) {
            if (auto control = args.OriginalSource().try_as<Control>(); control && control.FocusState() == FocusState::Keyboard)
                EnsureActivePane(sender);
        });

        // Dropping a dragged tab on the card: a new split on that side, or into this split.
        // handledEventsToo: the list marks drag events over it handled.
        pane.Card.AddHandler(UIElement::DragOverEvent(),
                             box_value(DragEventHandler([this, id](IInspectable const&, DragEventArgs const& args) {
                                 if (auto* p = PaneById(id)) OnPaneDragOver(*p, args);
                             })),
                             true);
        pane.Card.AddHandler(UIElement::DropEvent(),
                             box_value(DragEventHandler([this, id](IInspectable const&, DragEventArgs const& args) {
                                 if (auto* p = PaneById(id)) OnPaneDrop(*p, args);
                             })),
                             true);
        pane.Card.DragLeave([this, id](auto&&, auto&&) {
            if (auto* p = PaneById(id)) p->SplitZone.Visibility(Visibility::Collapsed);
        });
        pane.Card.SizeChanged([this, id](auto&&, auto&&) {
            if (auto* p = PaneById(id)) UpdatePaneWidth(*p);
        });

        if (!m_commands.empty()) ApplyKeyTexts(pane);
        m_panes[id] = std::move(owned);
        return pane;
    }

    void MainWindow::RebuildLayout()
    {
        // Take every split out of the old arrangement first: an element has one parent.
        for (auto& [id, pane] : m_panes)
        {
            if (pane->holder)
            {
                std::uint32_t index = 0;
                if (pane->holder.Children().IndexOf(pane->root, index)) pane->holder.Children().RemoveAt(index);
                pane->holder = nullptr;
            }
        }
        SplitHost().Children().Clear();
        auto top = BuildLayoutNode(m_layout.root());
        SplitHost().Children().Append(top);
        if (m_layout.root().leaf())
        {
            if (auto* pane = PaneById(m_layout.root().pane)) pane->holder = SplitHost();
        }
        UpdatePaneLooks();
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
            if (auto self = weak.get()) self->UpdateCaptionRegions();
        });
    }

    UIElement MainWindow::BuildLayoutNode(core::SplitNode& node)
    {
        if (node.leaf())
        {
            auto* pane = PaneById(node.pane);
            return pane ? pane->root.as<UIElement>() : Grid{}.as<UIElement>();
        }
        Grid grid;
        const bool horizontal = node.horizontal;
        auto set_sizes = [grid, horizontal](double ratio) {
            auto first = GridLengthHelper::FromValueAndType(ratio, GridUnitType::Star);
            auto second = GridLengthHelper::FromValueAndType(1.0 - ratio, GridUnitType::Star);
            if (horizontal)
            {
                grid.ColumnDefinitions().GetAt(0).Width(first);
                grid.ColumnDefinitions().GetAt(2).Width(second);
            }
            else
            {
                grid.RowDefinitions().GetAt(0).Height(first);
                grid.RowDefinitions().GetAt(2).Height(second);
            }
        };
        for (int i = 0; i < 3; ++i)
        {
            if (horizontal)
            {
                ColumnDefinition column;
                column.Width(i == 1 ? GridLengthHelper::FromPixels(8) : GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
                grid.ColumnDefinitions().Append(column);
            }
            else
            {
                RowDefinition row;
                row.Height(i == 1 ? GridLengthHelper::FromPixels(8) : GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
                grid.RowDefinitions().Append(row);
            }
        }
        set_sizes(node.ratio);

        core::SplitNode* children[]{ node.first.get(), node.second.get() };
        for (int i = 0; i < 2; ++i)
        {
            auto element = BuildLayoutNode(*children[i]).as<FrameworkElement>();
            if (horizontal) Grid::SetColumn(element, i * 2);
            else Grid::SetRow(element, i * 2);
            grid.Children().Append(element);
            if (children[i]->leaf())
            {
                if (auto* pane = PaneById(children[i]->pane)) pane->holder = grid;
            }
        }

        // The gap between them: drag it to resize. A thin line shows while the pointer is on it.
        Border splitter;
        splitter.Background(Media::SolidColorBrush{ Microsoft::UI::Colors::Transparent() });
        if (horizontal) Grid::SetColumn(splitter, 1);
        else Grid::SetRow(splitter, 1);
        Border line;
        line.Background(app_resource<Media::Brush>(L"DoraDividerBrush"));
        line.Opacity(0);
        line.CornerRadius(CornerRadiusHelper::FromUniformRadius(1));
        if (horizontal)
        {
            line.Width(2);
            line.Margin(ThicknessHelper::FromLengths(0, 48, 0, 8));
        }
        else
        {
            line.Height(2);
            line.Margin(ThicknessHelper::FromLengths(8, 0, 8, 0));
        }
        splitter.Child(line);
        try
        {
            using Microsoft::UI::Input::InputSystemCursor;
            using Microsoft::UI::Input::InputSystemCursorShape;
            splitter.as<IUIElementProtected>().ProtectedCursor(
                InputSystemCursor::Create(horizontal ? InputSystemCursorShape::SizeWestEast : InputSystemCursorShape::SizeNorthSouth));
        }
        catch (...)
        {
        }
        auto dragging = std::make_shared<bool>(false);
        core::SplitNode* target = &node;
        splitter.PointerEntered([line](auto&&, auto&&) { line.Opacity(0.8); });
        splitter.PointerExited([line, dragging](auto&&, auto&&) { if (!*dragging) line.Opacity(0); });
        splitter.PointerPressed([dragging](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            if (sender.as<UIElement>().CapturePointer(args.Pointer())) *dragging = true;
            args.Handled(true);
        });
        splitter.PointerMoved([grid, horizontal, dragging, target, set_sizes](IInspectable const&, PointerRoutedEventArgs const& args) {
            if (!*dragging) return;
            const auto point = args.GetCurrentPoint(grid).Position();
            const double total = (horizontal ? grid.ActualWidth() : grid.ActualHeight()) - 8;
            if (total <= 0) return;
            const double ratio = std::clamp(((horizontal ? point.X : point.Y) - 4) / total, 0.15, 0.85);
            target->ratio = ratio;
            set_sizes(ratio);
        });
        auto end_drag = [this, dragging, line](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            if (!*dragging) return;
            *dragging = false;
            sender.as<UIElement>().ReleasePointerCapture(args.Pointer());
            line.Opacity(0);
            SaveSession();
            UpdateCaptionRegions();
        };
        splitter.PointerReleased(end_drag);
        splitter.PointerCaptureLost([dragging, line](auto&&, auto&&) {
            *dragging = false;
            line.Opacity(0);
        });
        grid.Children().Append(splitter);
        return grid;
    }

    void MainWindow::SwitchPane(std::uint32_t id, bool focus)
    {
        if (id == m_pane || !PaneById(id)) return;
        EndMarquee();
        HidePathBox();
        if (m_renameIndex >= 0) EndRename(true);
        if (m_active) m_active->first_visible = FirstVisibleIndex();
        m_pane = id;
        auto& pane = P();
        m_active = pane.tab;
        m_source = pane.source;
        UpdatePaneLooks();
        if (m_active)
        {
            UpdateHeader(); // the window title follows the active split
            UpdateViewControls();
        }
        if (focus) FocusList();
        SaveSession();
    }

    void MainWindow::EnsureActivePane(IInspectable const& sender)
    {
        if (m_scoped) return;
        if (auto* pane = PaneOfElement(sender); pane && pane->id != m_pane) SwitchPane(pane->id, false);
    }

    void MainWindow::ShowTabInPane(Pane& pane, TabPtr const& tab)
    {
        if (!tab) return;
        if (pane.id == m_pane)
        {
            ActivateTab(tab);
            return;
        }
        if (pane.tab == tab) return;
        if (tab->item && pane.Tabs.SelectedItem() != tab->item)
        {
            pane.Tabs.SelectedItem(tab->item); // -> SelectionChanged -> here again
            if (pane.tab == tab) return;
        }
        WithPane(pane, [&]() {
            if (m_active) m_active->first_visible = FirstVisibleIndex();
            m_active = tab;
            pane.tab = tab;
            HidePathBox();
            ShowActiveTab();
            if (tab->generation == 0) StartLoad(tab);
        });
        SaveSession();
    }

    void MainWindow::RefreshPane(Pane& pane)
    {
        if (!pane.tab) return;
        WithPane(pane, [&]() { ShowActiveTab(); });
    }

    void MainWindow::SplitActive(core::SplitSide side, TabPtr moving)
    {
        if (m_layout.count() >= core::SplitLayout::max_panes) return;
        const auto from = m_active;
        const auto id = m_layout.split(m_pane, side);
        if (!id) return;
        CreatePane(*id);
        RebuildLayout();
        ApplyView();
        ApplyColumns();
        if (moving)
        {
            MoveTabToPane(moving, *id); // it becomes the new split's tab, and the split the active one
            return;
        }
        // A new split shows the folder of the one it was split from.
        SwitchPane(*id, false);
        auto tab = AddTab(from ? from->path : known_folder(FOLDERID_Profile), from ? from->sort : core::SortOrder{}, true, -1,
                          static_cast<std::int32_t>(*id));
        if (from)
        {
            tab->back = from->back;
            tab->forward = from->forward;
            UpdateHeader();
        }
        SaveSession();
    }

    void MainWindow::MoveTabToPane(TabPtr const& tab, std::uint32_t pane_id, std::int32_t index)
    {
        if (!tab) return;
        auto* from = PaneById(tab->pane);
        auto* to = PaneById(pane_id);
        if (!from || !to || from == to) return;
        const bool was_shown = from->tab == tab;
        if (was_shown) from->tab = nullptr;
        if (tab == m_active) m_active = nullptr;
        tab->pane = pane_id;
        std::uint32_t old_index = 0;
        if (from->Tabs.TabItems().IndexOf(tab->item, old_index)) from->Tabs.TabItems().RemoveAt(old_index);
        auto items = to->Tabs.TabItems();
        if (index >= 0 && static_cast<std::uint32_t>(index) < items.Size()) items.InsertAt(static_cast<std::uint32_t>(index), tab->item);
        else items.Append(tab->item);

        if (from->Tabs.TabItems().Size() == 0) ClosePane(from->id, false);
        else if (was_shown)
        {
            auto next = TabFor(from->Tabs.SelectedItem());
            if (!next) next = TabFor(from->Tabs.TabItems().GetAt(0));
            if (next) ShowTabInPane(*from, next);
        }
        ActivateTab(tab); // shown in its new split, which becomes the active one
        SaveSession();
    }

    void MainWindow::ClosePane(std::uint32_t id, bool keep_tabs)
    {
        if (m_layout.count() <= 1) return;
        auto* pane = PaneById(id);
        if (!pane) return;
        const auto ids = m_layout.panes();
        const auto it = std::find(ids.begin(), ids.end(), id);
        if (it == ids.end()) return;
        const std::uint32_t neighbour = (it + 1 != ids.end()) ? *(it + 1) : *(it - 1);
        auto* target = PaneById(neighbour);

        // Its tabs go to the neighbour ("Close split"), or are closed with it (its last tab closed).
        std::vector<TabPtr> tabs;
        for (auto const& t : m_tabs)
        {
            if (t->pane == id) tabs.push_back(t);
        }
        for (auto const& t : tabs)
        {
            std::uint32_t index = 0;
            if (pane->Tabs.TabItems().IndexOf(t->item, index)) pane->Tabs.TabItems().RemoveAt(index);
            if (keep_tabs && target)
            {
                t->pane = neighbour;
                target->Tabs.TabItems().Append(t->item);
            }
            else
            {
                t->stop.request_stop();
                t->watcher.reset();
                m_tabs.erase(std::remove(m_tabs.begin(), m_tabs.end(), t), m_tabs.end());
            }
        }

        const bool was_active = id == m_pane;
        if (pane->holder)
        {
            std::uint32_t index = 0;
            if (pane->holder.Children().IndexOf(pane->root, index)) pane->holder.Children().RemoveAt(index);
        }
        m_layout.remove(id);
        m_panes.erase(id);
        if (was_active)
        {
            m_pane = neighbour;
            m_active = P().tab;
            m_source = P().source;
        }
        RebuildLayout();
        if (was_active && m_active)
        {
            UpdateHeader();
            FocusList();
        }
        SaveSession();
    }

    void MainWindow::NextSplit()
    {
        const auto ids = m_layout.panes();
        if (ids.size() <= 1)
        {
            SplitActive(core::SplitSide::Right); // one split: F6 makes a second one
            return;
        }
        auto it = std::find(ids.begin(), ids.end(), m_pane);
        const auto next = (it == ids.end() || it + 1 == ids.end()) ? ids.front() : *(it + 1);
        SwitchPane(next);
    }

    void MainWindow::OnSplitRightClick(IInspectable const&, RoutedEventArgs const&) { SplitActive(core::SplitSide::Right); }
    void MainWindow::OnSplitDownClick(IInspectable const&, RoutedEventArgs const&) { SplitActive(core::SplitSide::Bottom); }
    void MainWindow::OnNextSplitClick(IInspectable const&, RoutedEventArgs const&) { NextSplit(); }
    void MainWindow::OnCloseSplitClick(IInspectable const&, RoutedEventArgs const&) { ClosePane(m_pane, true); }

    void MainWindow::UpdatePaneLooks()
    {
        auto color = [](wchar_t const* key) { return app_resource<Media::SolidColorBrush>(key).Color(); };
        const bool several = m_panes.size() > 1;
        for (auto& [id, pane] : m_panes)
        {
            const bool active = id == m_pane || !several;
            pane->tabBack.Color(color(active ? L"DoraSurfaceBrush" : L"DoraTabHoverBrush")); // active: the card's own colour, so they read as one
            pane->tabFore.Color(color(active ? L"DoraTextBrush" : L"DoraMutedBrush"));
            pane->selection.Color(color(active ? L"DoraSelectionBrush" : L"DoraPressedStrongBrush"));
            pane->selectionHover.Color(color(active ? L"DoraSelectionHoverBrush" : L"DoraPressedStrongBrush"));
            pane->check.Color(color(active ? L"DoraAccentBrush" : L"DoraDisabledBrush"));
            pane->heading.Color(color(active ? L"DoraTextBrush" : L"DoraMutedBrush"));
            pane->Card.BorderBrush(app_resource<Media::Brush>(several && id == m_pane ? L"DoraSplitOutlineBrush" : L"DoraClearBrush"));
        }
        // Split > Next / Close only mean something with several splits; at most four.
        if (SplitMenu())
        {
            NextSplitItem().IsEnabled(several);
            CloseSplitItem().IsEnabled(several);
            const bool room = m_layout.count() < core::SplitLayout::max_panes;
            SplitRightItem().IsEnabled(room);
            SplitDownItem().IsEnabled(room);
        }
    }

    void MainWindow::UpdatePaneWidth(Pane& pane)
    {
        const double card_width = pane.Card.ActualWidth();
        if (card_width <= 0) return;
        if (const bool shown = m_detailsPanel && card_width >= min_list_width + min_details_width; shown != pane.detailsShown) ApplyDetailsPanel();
        const double panel = DetailsWidthFor(card_width);
        if (pane.detailsShown && pane.DetailsPanel.Width() != panel) pane.DetailsPanel.Width(panel);
        const double width = card_width - (pane.detailsShown ? panel : 0); // what the list has
        UpdateSearchWidth(pane);
        pane.TimingText.Visibility(width < 560 ? Visibility::Collapsed : Visibility::Visible); // free space: only with room to spare
        const bool narrow = width < 760;
        const bool very_narrow = width < 560;
        if (narrow != pane.narrow || very_narrow != pane.veryNarrow)
        {
            pane.narrow = narrow;
            pane.veryNarrow = very_narrow;
            ApplyColumns();
            if (pane.tab) WithPane(pane, [&]() { UpdateHeader(); }); // fewer parent folders when narrow
        }
    }

    void MainWindow::UpdateCaptionRegions()
    {
        if (!m_hwnd || !Root().XamlRoot()) return;
        try
        {
            const double scale = Root().XamlRoot().RasterizationScale();
            std::vector<Windows::Graphics::RectInt32> rects;
            auto add = [&](FrameworkElement const& element) {
                if (!element || element.ActualWidth() <= 0 || element.ActualHeight() <= 0) return;
                const auto origin = element.TransformToVisual(Root()).TransformPoint({ 0, 0 });
                rects.push_back({ static_cast<std::int32_t>(origin.X * scale), static_cast<std::int32_t>(origin.Y * scale),
                                  static_cast<std::int32_t>(element.ActualWidth() * scale),
                                  static_cast<std::int32_t>(element.ActualHeight() * scale) });
            };
            add(LogoArea());
            const double host_width = SplitHost().ActualWidth();
            for (auto& [id, pane] : m_panes)
            {
                if (!pane->root.XamlRoot()) continue;
                const auto origin = pane->root.TransformToVisual(SplitHost()).TransformPoint({ 0, 0 });
                const bool top = origin.Y < 1;
                const bool right = origin.X + pane->root.ActualWidth() > host_width - 1;
                // The top-right split's tabs stay clear of the caption buttons (min/max/close).
                pane->Tabs.Margin(ThicknessHelper::FromLengths(0, 0, top && right ? std::max(0.0, m_captionInset - 8) : 0, 0));
                if (top) add(pane->DragRegion);
            }
            Microsoft::UI::Input::InputNonClientPointerSource::GetForWindowId(AppWindow().Id())
                .SetRegionRects(Microsoft::UI::Input::NonClientRegionKind::Caption, rects);
        }
        catch (...)
        {
        }
    }

    std::optional<core::SplitSide> MainWindow::SplitSideAt(Pane& pane, Windows::Foundation::Point point)
    {
        if (m_layout.count() >= core::SplitLayout::max_panes) return std::nullopt;
        const double width = pane.Card.ActualWidth();
        const double height = pane.Card.ActualHeight();
        if (width <= 0 || height <= 0) return std::nullopt;
        const double dx = point.X / width - 0.5;
        const double dy = point.Y / height - 0.5;
        // The middle of another split: move the tab there (no new split).
        if (m_draggedTab && m_draggedTab->pane != pane.id && std::abs(dx) < 0.2 && std::abs(dy) < 0.2) return std::nullopt;
        if (std::abs(dx) >= std::abs(dy)) return dx < 0 ? core::SplitSide::Left : core::SplitSide::Right;
        return dy < 0 ? core::SplitSide::Top : core::SplitSide::Bottom;
    }

    void MainWindow::OnPaneDragOver(Pane& pane, DragEventArgs const& args)
    {
        if (!m_draggedTab) return;
        using Op = Windows::ApplicationModel::DataTransfer::DataPackageOperation;
        // A split's only tab cannot split its own split.
        if (m_draggedTab->pane == pane.id && pane.Tabs.TabItems().Size() <= 1)
        {
            args.AcceptedOperation(Op::None);
            pane.SplitZone.Visibility(Visibility::Collapsed);
            return;
        }
        const auto side = SplitSideAt(pane, args.GetPosition(pane.Card));
        if (!side && m_draggedTab->pane == pane.id)
        {
            args.AcceptedOperation(Op::None); // already here, and no room for another split
            pane.SplitZone.Visibility(Visibility::Collapsed);
            return;
        }
        args.AcceptedOperation(Op::Move);
        args.DragUIOverride().IsGlyphVisible(false);
        args.DragUIOverride().IsCaptionVisible(false);
        const double half_w = pane.Card.ActualWidth() / 2;
        const double half_h = pane.Card.ActualHeight() / 2;
        Thickness margin = ThicknessHelper::FromUniformLength(8);
        wchar_t const* text = L"Move here";
        if (side)
        {
            switch (*side)
            {
            case core::SplitSide::Left: margin.Right = half_w + 4; text = L"Split left"; break;
            case core::SplitSide::Right: margin.Left = half_w + 4; text = L"Split right"; break;
            case core::SplitSide::Top: margin.Bottom = half_h + 4; text = L"Split up"; break;
            case core::SplitSide::Bottom: margin.Top = half_h + 4; text = L"Split down"; break;
            }
        }
        pane.SplitZone.Margin(margin);
        pane.SplitZoneText.Text(text);
        pane.SplitZone.Visibility(Visibility::Visible);
        for (auto& [id, other] : m_panes)
        {
            if (other.get() != &pane) other->SplitZone.Visibility(Visibility::Collapsed);
        }
    }

    void MainWindow::OnPaneDrop(Pane& pane, DragEventArgs const& args)
    {
        pane.SplitZone.Visibility(Visibility::Collapsed);
        auto tab = std::exchange(m_draggedTab, nullptr);
        if (!tab) return;
        if (tab->pane == pane.id && pane.Tabs.TabItems().Size() <= 1) return;
        const auto side = SplitSideAt(pane, args.GetPosition(pane.Card));
        // After the drag has fully finished: TabView still updates its own list while it ends.
        m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low,
                                [weak = get_weak(), tab, side, id = pane.id]() {
                                    auto self = weak.get();
                                    if (!self || !self->PaneById(id)) return;
                                    if (side)
                                    {
                                        self->SwitchPane(id, false);
                                        self->SplitActive(*side, tab);
                                    }
                                    else if (tab->pane != id) self->MoveTabToPane(tab, id);
                                });
    }

    // ---- commands and their keys -----------------------------------------------------------------
    //
    // Every keyboard command is listed once here with its default keys. The keys are the person's
    // to change (Settings > Shortcuts; saved as differences in LocalSettings "shortcuts"), and the
    // menus show whatever they currently are. One window-wide handler (OnWindowKeyDown) runs them.

    void MainWindow::BuildCommands()
    {
        using C = core::KeyChord;
        constexpr std::uint32_t ctrl = C::Ctrl, shift = C::Shift, alt = C::Alt;
        core::Keymap::Bindings defaults;
        auto add = [&](wchar_t const* id, wchar_t const* label, wchar_t const* group, bool in_list,
                       std::vector<C> chords, std::function<void(MainWindow&)> run) {
            m_commands.push_back({ id, label, group, in_list, [this, run]() { run(*this); } });
            defaults[id] = std::move(chords);
        };
        auto key = [](std::uint32_t vk, std::uint32_t mods = 0) { return C{ vk, mods }; };

        add(L"nav.back", L"Back", L"NAVIGATION", false, { key(VK_LEFT, alt) }, [](MainWindow& w) { w.GoBack(); });
        add(L"nav.forward", L"Forward", L"NAVIGATION", false, { key(VK_RIGHT, alt) }, [](MainWindow& w) { w.ForwardOrMenu(); });
        add(L"nav.up", L"Up one folder", L"NAVIGATION", false, { key(VK_UP, alt) }, [](MainWindow& w) { w.GoUp(); });
        add(L"nav.refresh", L"Refresh", L"NAVIGATION", false, { key(VK_F5) }, [](MainWindow& w) { if (w.m_active) w.StartLoad(w.m_active); });
        add(L"nav.path", L"Type a path", L"NAVIGATION", false, { key('L', ctrl), key('D', alt), key(VK_F4) }, [](MainWindow& w) { w.ShowPathBox(); });
        add(L"nav.find", L"Search", L"NAVIGATION", false, { key('F', ctrl), key('E', ctrl) }, [](MainWindow& w) {
            w.FilterBox().Focus(FocusState::Programmatic);
            w.FilterBox().SelectAll();
        });
        add(L"nav.contents", L"Search inside files", L"NAVIGATION", false, {}, [](MainWindow& w) {
            if (!w.m_active) return;
            w.ContentsToggle().IsChecked(true);
            w.OnSearchChip(true); // searches at once when there is text, else waits for it
            w.FilterBox().Focus(FocusState::Programmatic);
            w.FilterBox().SelectAll();
        });

        add(L"tab.new", L"New tab", L"TABS", false, { key('T', ctrl) }, [](MainWindow& w) { w.AddTab(known_folder(FOLDERID_Profile), {}, true); });
        add(L"tab.close", L"Close tab", L"TABS", false, { key('W', ctrl), key(VK_F4, ctrl) }, [](MainWindow& w) { w.CloseTab(w.m_active); });
        add(L"tab.reopen", L"Reopen closed tab", L"TABS", false, { key('T', ctrl | shift) }, [](MainWindow& w) { w.ReopenClosedTab(); });
        add(L"tab.next", L"Next tab", L"TABS", false, { key(VK_TAB, ctrl) }, [](MainWindow& w) {
            const auto count = static_cast<std::int32_t>(w.Tabs().TabItems().Size());
            if (count > 0) w.SelectTabAt((w.Tabs().SelectedIndex() + 1) % count);
        });
        add(L"tab.previous", L"Previous tab", L"TABS", false, { key(VK_TAB, ctrl | shift) }, [](MainWindow& w) {
            const auto count = static_cast<std::int32_t>(w.Tabs().TabItems().Size());
            if (count > 0) w.SelectTabAt((w.Tabs().SelectedIndex() - 1 + count) % count);
        });
        static constexpr wchar_t const* tab_ids[]{ L"tab.1", L"tab.2", L"tab.3", L"tab.4", L"tab.5", L"tab.6", L"tab.7", L"tab.8" };
        static constexpr wchar_t const* tab_labels[]{ L"Go to tab 1", L"Go to tab 2", L"Go to tab 3", L"Go to tab 4",
                                                      L"Go to tab 5", L"Go to tab 6", L"Go to tab 7", L"Go to tab 8" };
        for (std::int32_t i = 0; i < 8; ++i)
            add(tab_ids[i], tab_labels[i], L"TABS", false, { key('1' + i, ctrl) }, [i](MainWindow& w) { w.SelectTabAt(i); });
        add(L"tab.last", L"Go to the last tab", L"TABS", false, { key('9', ctrl) }, [](MainWindow& w) {
            w.SelectTabAt(static_cast<std::int32_t>(w.Tabs().TabItems().Size()) - 1);
        });

        add(L"split.right", L"Split right", L"SPLITS", false, { key(VK_OEM_5, ctrl) }, [](MainWindow& w) { w.SplitActive(core::SplitSide::Right); });
        add(L"split.down", L"Split down", L"SPLITS", false, { key(VK_OEM_5, ctrl | shift) }, [](MainWindow& w) { w.SplitActive(core::SplitSide::Bottom); });
        add(L"split.next", L"Next split", L"SPLITS", false, { key(VK_F6) }, [](MainWindow& w) { w.NextSplit(); });
        add(L"split.close", L"Close split", L"SPLITS", false, {}, [](MainWindow& w) { w.ClosePane(w.m_pane, true); });

        add(L"file.copy", L"Copy", L"FILES", false, { key('C', ctrl) }, [](MainWindow& w) { w.CopySelection(false); });
        add(L"file.cut", L"Cut", L"FILES", false, { key('X', ctrl) }, [](MainWindow& w) { w.CopySelection(true); });
        add(L"file.paste", L"Paste", L"FILES", false, { key('V', ctrl) }, [](MainWindow& w) { w.PasteHere(); });
        add(L"file.delete", L"Delete", L"FILES", true, { key(VK_DELETE) }, [](MainWindow& w) { w.DeleteSelection(false); });
        add(L"file.deletePermanently", L"Delete permanently", L"FILES", true, { key(VK_DELETE, shift) }, [](MainWindow& w) { w.DeleteSelection(true); });
        add(L"file.rename", L"Rename", L"FILES", true, { key(VK_F2) }, [](MainWindow& w) {
            // Several items: the batch rename dialog; one: in place.
            if (w.SelectedCount() > 1 && !w.InPlace()) w.OpenBatchRename();
            else if (w.List().SelectedRanges().Size() > 0) w.BeginRename(w.List().SelectedIndex());
        });
        add(L"file.newFolder", L"New folder", L"FILES", false, { key('N', ctrl | shift) }, [](MainWindow& w) { w.CreateNewItem(true); });
        add(L"file.newTextFile", L"New text document", L"FILES", false, {}, [](MainWindow& w) { w.CreateNewItem(false); });
        add(L"file.undo", L"Undo", L"FILES", false, { key('Z', ctrl) }, [](MainWindow& w) {
            w.StopLivePreview(w.P());
            app::shell::Undo(w.m_hwnd);
        });
        add(L"file.redo", L"Redo", L"FILES", false, { key('Y', ctrl), key('Z', ctrl | shift) }, [](MainWindow& w) { app::shell::Redo(w.m_hwnd); });
        add(L"file.copyPath", L"Copy path", L"FILES", true, { key('C', ctrl | shift) }, [](MainWindow& w) { w.CopyPaths(false); });
        add(L"file.openWith", L"Open with (files) / Properties (folders)", L"FILES", true, { key(VK_RETURN, alt) }, [](MainWindow& w) {
            const auto picked = w.SelectedEntries();
            if (picked.size() == 1 && !picked.front().is_directory() && w.m_active && !w.InPlace())
                app::shell::OpenWith(w.m_hwnd, join(w.m_active->path, picked.front().name));
            else
                w.ShowProperties();
        });

        add(L"folder.terminal", L"Open in Terminal", L"FOLDER", false, {}, [](MainWindow& w) {
            if (w.m_active && !w.InPlace() && !w.m_active->path.empty()) app::shell::OpenTerminal(w.m_active->path);
        });

        add(L"view.details", L"Details view", L"VIEW", false, { key('6', ctrl | shift) }, [](MainWindow& w) { w.SetViewMode(0); });
        add(L"view.columns", L"Columns view", L"VIEW", false, { key('5', ctrl | shift) }, [](MainWindow& w) { w.SetViewMode(1); });
        add(L"view.icons", L"Icons view", L"VIEW", false, { key('3', ctrl | shift) }, [](MainWindow& w) { w.SetViewMode(2); });
        add(L"view.bigger", L"Bigger (zoom in)", L"VIEW", false, { key(VK_OEM_PLUS, ctrl), key(VK_ADD, ctrl) }, [](MainWindow& w) { w.ZoomBy(1); });
        add(L"view.smaller", L"Smaller (zoom out)", L"VIEW", false, { key(VK_OEM_MINUS, ctrl), key(VK_SUBTRACT, ctrl) }, [](MainWindow& w) { w.ZoomBy(-1); });
        add(L"view.detailsPanel", L"Details panel", L"VIEW", false, { key('P', alt | shift) }, [](MainWindow& w) { w.ToggleDetailsPanel(); });
        add(L"view.resetFolder", L"Reset this folder's view", L"VIEW", false, {}, [](MainWindow& w) { w.ResetFolderView(); });
        add(L"view.forAll", L"Use this view for all folders", L"VIEW", false, {}, [](MainWindow& w) { w.UseViewForAll(); });
        add(L"view.hidden", L"Show hidden files", L"VIEW", false, {}, [](MainWindow& w) {
            w.ApplyViewOptions(!w.m_showHidden, w.m_showSystem, w.m_showExtensions);
        });
        add(L"view.system", L"Show protected system files", L"VIEW", false, {}, [](MainWindow& w) {
            w.ApplyViewOptions(w.m_showHidden, !w.m_showSystem, w.m_showExtensions);
        });
        add(L"view.extensions", L"Show file extensions", L"VIEW", false, {}, [](MainWindow& w) {
            w.ApplyViewOptions(w.m_showHidden, w.m_showSystem, !w.m_showExtensions);
        });
        add(L"app.palette", L"Command palette", L"VIEW", false, { key('P', ctrl | shift) }, [](MainWindow& w) { w.TogglePalette(); });
        add(L"app.settings", L"Settings", L"VIEW", false, { key(VK_OEM_COMMA, ctrl) }, [](MainWindow& w) { w.OpenSettings(); });

        m_keymap = core::Keymap{ std::move(defaults) };
        try
        {
            if (auto saved = Windows::Storage::ApplicationData::Current().LocalSettings().Values().TryLookup(L"shortcuts"))
                m_keymap.apply_changes(unbox_value<hstring>(saved).c_str());
            if (auto saved = Windows::Storage::ApplicationData::Current().LocalSettings().Values().TryLookup(L"paletteRecent"))
            {
                const std::wstring text{ unbox_value<hstring>(saved) };
                for (std::size_t start = 0; start < text.size();)
                {
                    auto end = text.find(L';', start);
                    if (end == std::wstring::npos) end = text.size();
                    if (end > start) m_paletteRecent.push_back(text.substr(start, end - start));
                    start = end + 1;
                }
            }
        }
        catch (...)
        {
        }
    }

    MainWindow::Command const* MainWindow::FindCommand(std::wstring_view id) const
    {
        for (auto const& command : m_commands)
        {
            if (command.id == id) return &command;
        }
        return nullptr;
    }

    void MainWindow::OnWindowKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        if (m_dialogOpen) return; // keys belong to the dialog (e.g. recording a shortcut)
        const auto vk = static_cast<std::uint32_t>(args.Key());
        switch (vk)
        {
        case VK_CONTROL: case VK_SHIFT: case VK_MENU: case VK_LWIN: case VK_RWIN:
        case VK_LCONTROL: case VK_RCONTROL: case VK_LSHIFT: case VK_RSHIFT: case VK_LMENU: case VK_RMENU:
            return;
        default: break;
        }
        std::uint32_t modifiers = 0;
        if (::GetKeyState(VK_CONTROL) < 0) modifiers |= core::KeyChord::Ctrl;
        if (::GetKeyState(VK_SHIFT) < 0) modifiers |= core::KeyChord::Shift;
        if (::GetKeyState(VK_MENU) < 0) modifiers |= core::KeyChord::Alt;
        const auto id = m_keymap.command_for({ vk, modifiers });
        if (!id) return;
        auto const* command = FindCommand(*id);
        if (!command) return;

        // Where the keyboard is: a file list (or an empty folder's focus holder), or a text field.
        auto focused = Input::FocusManager::GetFocusedElement(Root().XamlRoot()).try_as<DependencyObject>();
        bool in_list = false;
        for (auto node = focused; node && !in_list; node = Media::VisualTreeHelper::GetParent(node))
        {
            for (auto& [pane_id, pane] : m_panes)
            {
                if (node == pane->FileList || node == pane->FocusSink)
                {
                    in_list = true;
                    break;
                }
            }
        }
        const bool typing = focused && (focused.try_as<TextBox>() || focused.try_as<AutoSuggestBox>());
        if (command->in_list && !in_list) return; // e.g. Ctrl+C in the path box copies text
        if (typing)
        {
            // Keys a text field needs for itself stay with it.
            const bool plain = (modifiers & (core::KeyChord::Ctrl | core::KeyChord::Alt)) == 0 && !(vk >= VK_F1 && vk <= VK_F24);
            const bool editing = modifiers == core::KeyChord::Ctrl &&
                                 (vk == 'A' || vk == 'C' || vk == 'V' || vk == 'X' || vk == 'Z' || vk == 'Y' || vk == VK_LEFT ||
                                  vk == VK_RIGHT || vk == VK_BACK || vk == VK_DELETE || vk == VK_HOME || vk == VK_END);
            const bool text_redo = modifiers == (core::KeyChord::Ctrl | core::KeyChord::Shift) && vk == 'Z';
            if (text_redo) return;
            if (plain || editing) return;
        }
        args.Handled(true);
        command->run();
    }

    void MainWindow::ForwardOrMenu()
    {
        // In the list with something selected, Alt+Right opens the item menu (feedback.md);
        // anywhere else it is Forward (mouse button 5 is Forward too).
        auto focused = Input::FocusManager::GetFocusedElement(List().XamlRoot()).try_as<DependencyObject>();
        bool in_list = false;
        for (auto node = focused; node; node = Media::VisualTreeHelper::GetParent(node))
        {
            if (node == List())
            {
                in_list = true;
                break;
            }
        }
        if (in_list && List().SelectedRanges().Size() > 0) ShowDoraMenuAtSelection();
        else GoForward();
    }

    std::wstring MainWindow::ChordText(core::KeyChord chord) const
    {
        std::wstring text;
        if (chord.modifiers & core::KeyChord::Ctrl) text += L"Ctrl+";
        if (chord.modifiers & core::KeyChord::Shift) text += L"Shift+";
        if (chord.modifiers & core::KeyChord::Alt) text += L"Alt+";
        const auto vk = chord.key;
        switch (vk)
        {
        case VK_LEFT: return text + L"Left";
        case VK_RIGHT: return text + L"Right";
        case VK_UP: return text + L"Up";
        case VK_DOWN: return text + L"Down";
        case VK_RETURN: return text + L"Enter";
        case VK_ESCAPE: return text + L"Esc";
        case VK_SPACE: return text + L"Space";
        case VK_TAB: return text + L"Tab";
        case VK_BACK: return text + L"Backspace";
        case VK_DELETE: return text + L"Del";
        case VK_INSERT: return text + L"Ins";
        case VK_HOME: return text + L"Home";
        case VK_END: return text + L"End";
        case VK_PRIOR: return text + L"PgUp";
        case VK_NEXT: return text + L"PgDn";
        default: break;
        }
        if (vk >= VK_F1 && vk <= VK_F24) return text + L"F" + std::to_wstring(vk - VK_F1 + 1);
        if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return text + static_cast<wchar_t>(vk);
        if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return text + L"Num " + std::to_wstring(vk - VK_NUMPAD0);
        // Punctuation: what this keyboard layout prints on the key ("\", ",", "ő"...).
        if (const auto ch = static_cast<wchar_t>(::MapVirtualKeyW(vk, MAPVK_VK_TO_CHAR) & 0x7FFF); ch > L' ')
            return text + static_cast<wchar_t>(::towupper(ch));
        wchar_t name[64]{};
        if (::GetKeyNameTextW(static_cast<LONG>(::MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) << 16), name, 64) > 0) return text + name;
        return text + L"Key " + std::to_wstring(vk);
    }

    std::wstring MainWindow::KeysText(wchar_t const* id) const
    {
        auto const& chords = m_keymap.chords(id);
        return chords.empty() ? std::wstring{} : ChordText(chords.front());
    }

    void MainWindow::ApplyKeyTexts()
    {
        auto set = [&](MenuFlyoutItem const& item, wchar_t const* id) { item.KeyboardAcceleratorTextOverride(KeysText(id)); };
        ViewDetailsItem().KeyboardAcceleratorTextOverride(KeysText(L"view.details"));
        ViewColumnsItem().KeyboardAcceleratorTextOverride(KeysText(L"view.columns"));
        ViewIconsItem().KeyboardAcceleratorTextOverride(KeysText(L"view.icons"));
        ZoomInItem().KeyboardAcceleratorTextOverride(KeysText(L"view.bigger"));
        ZoomOutItem().KeyboardAcceleratorTextOverride(KeysText(L"view.smaller"));
        DetailsPanelItem().KeyboardAcceleratorTextOverride(KeysText(L"view.detailsPanel"));
        set(SettingsItem(), L"app.settings");
        set(NewFolderItem(), L"file.newFolder");
        set(SplitRightItem(), L"split.right");
        set(SplitDownItem(), L"split.down");
        set(NextSplitItem(), L"split.next");
        set(CloseSplitItem(), L"split.close");
        for (auto& [id, pane] : m_panes) ApplyKeyTexts(*pane);
    }

    void MainWindow::ApplyKeyTexts(Pane& pane)
    {
        auto tip = [&](wchar_t const* text, wchar_t const* id) {
            const auto keys = KeysText(id);
            return box_value(keys.empty() ? std::wstring{ text } : std::wstring{ text } + L" (" + keys + L")");
        };
        ToolTipService::SetToolTip(pane.BackButton, tip(L"Back", L"nav.back"));
        ToolTipService::SetToolTip(pane.ForwardButton, tip(L"Forward", L"nav.forward"));
        ToolTipService::SetToolTip(pane.PathArea, tip(L"Click to type a path", L"nav.path"));
        const auto find = KeysText(L"nav.find");
        pane.FilterBox.PlaceholderText(find.empty() ? L"Search" : L"Search   " + find);
    }

    // ---- command palette (design system: CommandPalette) -------------------------------------------
    //
    // Every command from BuildCommands (so the same labels and keys as Settings > Shortcuts), plus
    // Windows Terminal's profiles. Opens at the top centre; the chosen command runs once it has
    // closed and the keys are back where they were.

    void MainWindow::TogglePalette()
    {
        if (PaletteFlyout().IsOpen())
        {
            PaletteFlyout().Hide();
            return;
        }
        if (m_dialogOpen) return;
        m_paletteReturn = Input::FocusManager::GetFocusedElement(Root().XamlRoot()).try_as<Control>();
        m_palettePending = nullptr;
        m_paletteEntries.clear();
        auto group_title = [](std::wstring text) {
            for (std::size_t i = 1; i < text.size(); ++i) text[i] = static_cast<wchar_t>(::towlower(text[i]));
            return text;
        };
        for (auto const& command : m_commands)
        {
            if (command.id == L"app.palette") continue;
            std::wstring label = command.label;
            // Toggles say what they will do now.
            if ((command.id == L"view.hidden" && m_showHidden) || (command.id == L"view.system" && m_showSystem) ||
                (command.id == L"view.extensions" && m_showExtensions))
                label.replace(0, 4, L"Hide");
            m_paletteEntries.push_back({ command.id, std::move(label), group_title(command.group), KeysText(command.id.c_str()), command.run });
        }
        if (m_active && !InPlace() && !m_active->path.empty())
        {
            if (const auto profiles = app::shell::TerminalProfiles(); profiles.size() > 1)
            {
                for (auto const& profile : profiles)
                {
                    m_paletteEntries.push_back({ L"terminal:" + profile.guid, L"Open in Terminal: " + profile.name, L"Folder", {},
                                                 [weak = get_weak(), guid = profile.guid]() {
                                                     auto self = weak.get();
                                                     if (self && self->m_active && !self->InPlace())
                                                         app::shell::OpenTerminal(self->m_active->path, guid);
                                                 } });
                }
            }
        }
        PaletteBox().Text(L"");
        FillPalette();
        const double window_width = Root().ActualWidth();
        PalettePanel().Width(std::clamp(window_width - 48, 200.0, 560.0));
        Primitives::FlyoutShowOptions options;
        options.Position(Windows::Foundation::Point{ static_cast<float>(window_width / 2), 64.0f });
        options.Placement(Primitives::FlyoutPlacementMode::Bottom);
        PaletteFlyout().ShowAt(Root(), options);
    }

    void MainWindow::OnPaletteOpened(IInspectable const&, IInspectable const&)
    {
        PaletteBox().Focus(FocusState::Programmatic);
    }

    void MainWindow::OnPaletteClosed(IInspectable const&, IInspectable const&)
    {
        auto run = std::exchange(m_palettePending, nullptr);
        if (auto back = std::exchange(m_paletteReturn, nullptr)) back.Focus(FocusState::Programmatic);
        if (run)
        {
            m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak(), run]() {
                if (weak.get()) run();
            });
        }
    }

    void MainWindow::OnPaletteTextChanged(IInspectable const&, TextChangedEventArgs const&) { FillPalette(); }

    void MainWindow::FillPalette()
    {
        const std::wstring query{ PaletteBox().Text() };
        const bool typed = query.find_first_not_of(L' ') != std::wstring::npos;
        struct Hit
        {
            std::size_t index;
            int score;
            std::vector<std::size_t> positions;
        };
        std::vector<Hit> hits;
        for (std::size_t i = 0; i < m_paletteEntries.size(); ++i)
        {
            auto const& entry = m_paletteEntries[i];
            if (!typed)
            {
                // Nothing typed: the commands used last first, then the rest in Settings order.
                const auto recent = std::find(m_paletteRecent.begin(), m_paletteRecent.end(), entry.id);
                hits.push_back({ i, recent == m_paletteRecent.end() ? 0 : 1000 - static_cast<int>(recent - m_paletteRecent.begin()), {} });
            }
            else if (auto match = core::command_match(entry.label, query))
                hits.push_back({ i, match->score, std::move(match->positions) });
            else if (auto by_group = core::command_match(entry.group + L" " + entry.label, query))
                hits.push_back({ i, by_group->score - 400, {} });
        }
        std::stable_sort(hits.begin(), hits.end(), [](Hit const& a, Hit const& b) { return a.score > b.score; });

        auto rows = PaletteRows().Children();
        rows.Clear();
        m_paletteShown.clear();
        m_paletteIndex = -1;
        for (auto const& hit : hits)
        {
            auto const& entry = m_paletteEntries[hit.index];
            const int row_index = static_cast<int>(m_paletteShown.size());
            m_paletteShown.push_back(hit.index);

            Border row;
            row.Height(32);
            row.CornerRadius(CornerRadiusHelper::FromUniformRadius(7));
            row.Padding(ThicknessHelper::FromLengths(10, 0, 10, 0));
            row.Background(dora_brush(L"DoraClearBrush"));
            Grid grid;
            ColumnDefinition label_column;
            label_column.Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
            ColumnDefinition keys_column;
            keys_column.Width(GridLengthHelper::Auto());
            grid.ColumnDefinitions().Append(label_column);
            grid.ColumnDefinitions().Append(keys_column);

            StackPanel left;
            left.Orientation(Orientation::Horizontal);
            left.Spacing(8);
            left.VerticalAlignment(VerticalAlignment::Center);
            TextBlock label;
            label.Foreground(dora_brush(L"DoraTextBrush"));
            label.TextTrimming(TextTrimming::CharacterEllipsis);
            // The letters that matched in semibold (as in the address suggestions).
            std::wstring piece;
            bool piece_bold = false;
            auto flush = [&]() {
                if (piece.empty()) return;
                Documents::Run run;
                run.Text(piece);
                if (piece_bold) run.FontWeight(Microsoft::UI::Text::FontWeights::SemiBold());
                label.Inlines().Append(run);
                piece.clear();
            };
            std::size_t next_match = 0;
            for (std::size_t c = 0; c < entry.label.size(); ++c)
            {
                const bool matched = next_match < hit.positions.size() && hit.positions[next_match] == c;
                if (matched) ++next_match;
                if (matched != piece_bold)
                {
                    flush();
                    piece_bold = matched;
                }
                piece.push_back(entry.label[c]);
            }
            flush();
            left.Children().Append(label);
            TextBlock group;
            group.Text(entry.group);
            group.FontSize(12);
            group.Foreground(dora_brush(L"DoraFaintBrush"));
            group.VerticalAlignment(VerticalAlignment::Center);
            left.Children().Append(group);
            grid.Children().Append(left);

            TextBlock keys;
            keys.Text(entry.keys);
            keys.FontSize(12);
            keys.Foreground(dora_brush(L"DoraFaintBrush"));
            keys.VerticalAlignment(VerticalAlignment::Center);
            keys.Margin(ThicknessHelper::FromLengths(24, 0, 0, 0));
            Grid::SetColumn(keys, 1);
            grid.Children().Append(keys);
            row.Child(grid);

            row.PointerEntered([weak = get_weak(), row_index](auto&&, auto&&) {
                if (auto self = weak.get()) self->HighlightPaletteRow(row_index, false);
            });
            row.Tapped([weak = get_weak(), row_index](auto&&, auto&&) {
                if (auto self = weak.get()) self->RunPaletteRow(row_index);
            });
            rows.Append(row);
        }
        PaletteEmpty().Visibility(hits.empty() ? Visibility::Visible : Visibility::Collapsed);
        PaletteScroll().Visibility(hits.empty() ? Visibility::Collapsed : Visibility::Visible);
        PaletteScroll().ChangeView(nullptr, 0.0, nullptr, true);
        HighlightPaletteRow(hits.empty() ? -1 : 0, false);
    }

    void MainWindow::HighlightPaletteRow(int index, bool scroll)
    {
        auto rows = PaletteRows().Children();
        const int count = static_cast<int>(rows.Size());
        if (m_paletteIndex >= 0 && m_paletteIndex < count) rows.GetAt(m_paletteIndex).as<Border>().Background(dora_brush(L"DoraClearBrush"));
        m_paletteIndex = index;
        if (index < 0 || index >= count) return;
        rows.GetAt(index).as<Border>().Background(dora_brush(L"DoraOverlayHoverBrush"));
        if (!scroll) return;
        // Rows are 32 px with 2 px between them.
        auto viewer = PaletteScroll();
        const double top = index * 34.0, bottom = top + 32.0;
        const double offset = viewer.VerticalOffset(), height = viewer.ViewportHeight();
        if (top < offset) viewer.ChangeView(nullptr, top, nullptr, true);
        else if (bottom > offset + height) viewer.ChangeView(nullptr, bottom - height, nullptr, true);
    }

    void MainWindow::RunPaletteRow(int index)
    {
        if (index < 0 || index >= static_cast<int>(m_paletteShown.size())) return;
        auto const& entry = m_paletteEntries[m_paletteShown[index]];
        m_palettePending = entry.run;
        std::erase(m_paletteRecent, entry.id);
        m_paletteRecent.insert(m_paletteRecent.begin(), entry.id);
        if (m_paletteRecent.size() > 12) m_paletteRecent.resize(12);
        try
        {
            std::wstring text;
            for (auto const& id : m_paletteRecent) text += (text.empty() ? L"" : L";") + id;
            Windows::Storage::ApplicationData::Current().LocalSettings().Values().Insert(L"paletteRecent", box_value(text));
        }
        catch (...)
        {
        }
        PaletteFlyout().Hide();
    }

    void MainWindow::OnPaletteKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        using Windows::System::VirtualKey;
        const int count = static_cast<int>(m_paletteShown.size());
        switch (args.Key())
        {
        case VirtualKey::Down:
            if (count) HighlightPaletteRow((m_paletteIndex + 1) % count, true);
            break;
        case VirtualKey::Up:
            if (count) HighlightPaletteRow((m_paletteIndex - 1 + count) % count, true);
            break;
        case VirtualKey::PageDown:
            if (count) HighlightPaletteRow(std::min(m_paletteIndex + 10, count - 1), true);
            break;
        case VirtualKey::PageUp:
            if (count) HighlightPaletteRow(std::max(m_paletteIndex - 10, 0), true);
            break;
        case VirtualKey::Enter:
            RunPaletteRow(m_paletteIndex);
            break;
        case VirtualKey::Escape:
            PaletteFlyout().Hide();
            break;
        default:
        {
            // The palette's own keys close it again (the window's key handler does not see keys here).
            std::uint32_t modifiers = 0;
            if (::GetKeyState(VK_CONTROL) < 0) modifiers |= core::KeyChord::Ctrl;
            if (::GetKeyState(VK_SHIFT) < 0) modifiers |= core::KeyChord::Shift;
            if (::GetKeyState(VK_MENU) < 0) modifiers |= core::KeyChord::Alt;
            if (modifiers & (core::KeyChord::Ctrl | core::KeyChord::Alt))
            {
                if (auto id = m_keymap.command_for({ static_cast<std::uint32_t>(args.Key()), modifiers }); id && *id == L"app.palette")
                {
                    PaletteFlyout().Hide();
                    break;
                }
            }
            return; // typing
        }
        }
        args.Handled(true);
    }
}
