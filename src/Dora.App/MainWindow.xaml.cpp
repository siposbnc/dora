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
        if (text.empty() || swscanf_s(text.c_str(), L"%ld,%ld,%ld,%ld,%d", &r.left, &r.top, &r.right, &r.bottom, &maximized) != 5) return;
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
    }

    void MainWindow::ShowRestored()
    {
        if (m_startMaximized && m_hwnd) ::ShowWindow(m_hwnd, SW_MAXIMIZE);
    }

    void MainWindow::InitializeComponent()
    {
        MainWindowT::InitializeComponent();

        ConfigureWindow();
        // New tabs should appear at once with their name: TabView's list fades new items in by
        // default, which made the name show up after the folder content.
        Tabs().Loaded([this](auto&&, auto&&) {
            std::vector<DependencyObject> stack{ Tabs() };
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
        // 32 px source icons on scaled displays (downscaled crisply), 16 px at 100%.
        HWND hwnd{};
        m_inner.as<::IWindowNative>()->get_WindowHandle(&hwnd);
        for (auto& source : m_sources) source = make_self<app::FileListSource>(hwnd && ::GetDpiForWindow(hwnd) > 96);
        m_source = m_sources[0];
        FileList().ItemsSource(m_sources[0].as<Windows::Foundation::Collections::IObservableVector<IInspectable>>());
        FileList2().ItemsSource(m_sources[1].as<Windows::Foundation::Collections::IObservableVector<IInspectable>>());

        LoadSettings();
        ApplyTheme();
        ApplyColumns();
        m_detailsTemplate = FileList().ItemTemplate();
        m_detailsStyle = FileList().ItemContainerStyle();
        ApplyView();
        {
            // Views like Explorer: Ctrl+Shift+2/3/4 = large/medium/small icons, Ctrl+Shift+6 = details.
            using Windows::System::VirtualKey;
            const std::pair<VirtualKey, std::int32_t> views[]{
                { VirtualKey::Number2, 3 }, { VirtualKey::Number3, 2 }, { VirtualKey::Number4, 1 }, { VirtualKey::Number6, 0 } };
            for (auto const& [key, mode] : views)
            {
                Input::KeyboardAccelerator accelerator;
                accelerator.Key(key);
                accelerator.Modifiers(Windows::System::VirtualKeyModifiers::Control | Windows::System::VirtualKeyModifiers::Shift);
                accelerator.Invoked([this, mode](auto&&, Input::KeyboardAcceleratorInvokedEventArgs const& args) {
                    SetViewMode(mode);
                    args.Handled(true);
                });
                Root().KeyboardAccelerators().Append(accelerator);
            }
        }
        {
            // Choose columns: right-click the column labels, or ... > Columns.
            MenuFlyout header_menu;
            BuildColumnsMenu(header_menu.Items());
            ColumnHeader().ContextFlyout(header_menu);
            MenuFlyoutSubItem columns;
            columns.Text(L"Columns");
            BuildColumnsMenu(columns.Items());
            ViewMenu().Items().InsertAt(3, columns);
        }
        Root().ActualThemeChanged([this](auto&&, auto&&) { ApplyTheme(); }); // Windows switched light/dark
        {
            Input::KeyboardAccelerator settings;
            settings.Key(static_cast<Windows::System::VirtualKey>(188)); // ","
            settings.Modifiers(Windows::System::VirtualKeyModifiers::Control);
            settings.Invoked([this](auto&&, Input::KeyboardAcceleratorInvokedEventArgs const& args) {
                OpenSettings();
                args.Handled(true);
            });
            Root().KeyboardAccelerators().Append(settings);
        }
        BuildPlaces();
        PinDropZone().DragEnter([this](IInspectable const&, DragEventArgs const& args) { FetchDragSources(args.DataView()); });
        LoadDrivesAsync();

        // Both panes' lists. handledEventsToo: the rows handle pointer input themselves.
        for (auto const& list : { FileList(), FileList2() })
        {
            list.AddHandler(UIElement::PointerPressedEvent(), box_value(PointerEventHandler{ this, &MainWindow::OnListPointerPressed }), true);
            list.AddHandler(UIElement::PointerMovedEvent(), box_value(PointerEventHandler{ this, &MainWindow::OnListPointerMoved }), true);
            list.AddHandler(UIElement::PointerReleasedEvent(), box_value(PointerEventHandler{ this, &MainWindow::OnListPointerReleased }), true);
            list.PointerCaptureLost([this](auto&&, auto&&) { if (m_marqueeActive) EndMarquee(); });
            // Preview (before the list): the list would otherwise turn Enter into "select only the
            // focused row" before we open the selection.
            list.PreviewKeyDown({ this, &MainWindow::OnFileListKeyDown });
            list.GotFocus([this](IInspectable const& sender, auto&&) {
                // Tab into the other pane makes it active (focus moving there by itself, e.g. when
                // the active list's rows are replaced, does not).
                if (IsOtherList(sender) && (::GetKeyState(VK_TAB) & 0x8000)) SwitchPane(1 - m_pane);
                UpdateFocusVisual();
            });
            list.DragLeave([this](auto&&, auto&&) {
                DragHoverEnd();
                HideDropHighlight();
            });
            list.LostFocus([this](auto&&, auto&&) {
                m_dispatcher.TryEnqueue([weak = get_weak()]() { if (auto self = weak.get()) self->UpdateFocusVisual(); });
            });
        }
        FocusSink().KeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
            // Empty folder: only going up makes sense.
            const auto key = args.Key();
            const bool modifiers = ::GetKeyState(VK_SHIFT) < 0 || ::GetKeyState(VK_CONTROL) < 0 || ::GetKeyState(VK_MENU) < 0;
            if (!modifiers && (key == Windows::System::VirtualKey::Back || key == Windows::System::VirtualKey::Left))
            {
                GoUp();
                args.Handled(true);
            }
        });
        {
            // F6: two panes (if not yet), then switch between them.
            Input::KeyboardAccelerator f6;
            f6.Key(Windows::System::VirtualKey::F6);
            f6.Invoked([this](auto&&, Input::KeyboardAcceleratorInvokedEventArgs const& args) {
                if (!m_dual) EnableTwoPanes();
                else SwitchPane(1 - m_pane);
                args.Handled(true);
            });
            Root().KeyboardAccelerators().Append(f6);
        }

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
        bool two_panes = false;
        try
        {
            auto two = Windows::Storage::ApplicationData::Current().LocalSettings().Values().TryLookup(L"twoPanes");
            two_panes = m_useSession && two && unbox_value<bool>(two);
        }
        catch (...)
        {
        }
        if (two_panes)
        {
            // Once the window is up and the restored tab is current.
            m_dispatcher.TryEnqueue(Microsoft::UI::Dispatching::DispatcherQueuePriority::Low, [weak = get_weak()]() {
                if (auto self = weak.get()) self->EnableTwoPanes();
            });
        }
    }

    void MainWindow::ConfigureWindow()
    {
        ExtendsContentIntoTitleBar(true);
        SetTitleBar(DragRegion()); // only the empty strip after the tabs drags the window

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

        // Keep tabs out from under the caption buttons.
        const double scale = dpi / 96.0;
        TitleBar().Padding(ThicknessHelper::FromLengths(16, 0, title_bar.RightInset() / scale, 0));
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
        PinHint().Visibility(m_pins.empty() ? Visibility::Visible : Visibility::Collapsed);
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
        PinHint().Visibility(m_pins.empty() ? Visibility::Visible : Visibility::Collapsed);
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
            bar.Fill(d.used > 0.9 ? app_resource<Media::Brush>(L"DoraWarnBrush") : accent);
            track.Children().Append(bar);
            Grid::SetRow(track, 1);
            Grid::SetColumnSpan(track, 2);

            content.Children().Append(label);
            content.Children().Append(free);
            content.Children().Append(track);

            auto button = make_quiet_button(content);
            button.Height(48);
            button.Padding(ThicknessHelper::FromLengths(10, 6, 10, 6));
            button.HorizontalContentAlignment(HorizontalAlignment::Stretch);
            const std::wstring root = d.root;
            button.Click([self, root](auto&&, auto&&) { self->Navigate(root); });
            self->AttachDropTarget(button, [root]() { return root; });
            self->DrivesPanel().Children().Append(button);
        }
    }

    // ---- tabs --------------------------------------------------------------------------------

    MainWindow::TabPtr MainWindow::AddTab(std::wstring path, core::SortOrder sort, bool select, std::int32_t insert_at)
    {
        auto tab = std::make_shared<TabState>();
        tab->id = m_nextTabId++;
        tab->path = trim_trailing_slash(std::move(path));
        tab->sort = sort;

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
        // Header: a small spinner (only while a slow load is running) and the folder name, which is
        // shown right away, before anything has loaded.
        StackPanel header;
        header.Orientation(Orientation::Horizontal);
        header.Spacing(8);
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
        header.Children().Append(ring);
        header.Children().Append(text);
        item.Header(header);
        tab->header_text = text;
        tab->header_ring = ring;
        HookCloseButtonHover(item);

        tab->item = item;
        m_tabs.push_back(tab);
        // Drop on a tab: into that tab's folder. Hover a moment: the tab opens, to drop deeper inside.
        AttachDropTarget(
            item, [weak_tab = std::weak_ptr<TabState>(tab)]() { auto t = weak_tab.lock(); return t ? t->path : std::wstring{}; },
            [weak = get_weak(), weak_tab = std::weak_ptr<TabState>(tab)]() {
                auto self = weak.get();
                if (auto t = weak_tab.lock(); self && t && t != self->m_active) self->Tabs().SelectedItem(t->item);
            });
        UpdateTabHeader(*tab);

        auto items = Tabs().TabItems();
        if (insert_at >= 0 && static_cast<std::uint32_t>(insert_at) < items.Size()) items.InsertAt(static_cast<std::uint32_t>(insert_at), item);
        else items.Append(item);

        if (select) Tabs().SelectedItem(item); // -> OnTabSelectionChanged -> ActivateTab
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
        m_nextActive = nullptr;
        ReleasePaneOf(tab); // two panes: a pane showing it gets another tab
        auto items = Tabs().TabItems();
        std::uint32_t index = 0;
        const bool found = items.IndexOf(tab->item, index);
        m_closed.push_front({ index, tab->path, tab->back, tab->forward, tab->sort });
        if (m_closed.size() > max_closed_tabs) m_closed.pop_back();
        const bool was_active = tab == m_active;
        if (tab->busy_timer) tab->busy_timer.Stop();
        tab->watcher.reset();
        m_tabs.erase(std::remove(m_tabs.begin(), m_tabs.end(), tab), m_tabs.end());
        if (found) items.RemoveAt(index);

        if (was_active && m_nextActive)
        {
            auto next = std::exchange(m_nextActive, nullptr);
            m_active = nullptr; // the closed tab must not count as current
            if (next->item) Tabs().SelectedItem(next->item);
            if (m_active != next) ActivateTab(next);
        }
        else if (was_active && items.Size() > 0)
        {
            // Removing the selected item may or may not make TabView select a neighbour (and raise
            // SelectionChanged). Either way, make sure the tab that ends up selected is the active one.
            auto next = TabFor(Tabs().SelectedItem());
            if (!next)
            {
                SelectTabAt(static_cast<std::int32_t>(std::min(index, items.Size() - 1)));
                next = TabFor(Tabs().SelectedItem());
            }
            if (next && next != m_active) ActivateTab(next);
        }
        SaveSession();
    }

    void MainWindow::CloseOtherTabs(TabPtr const& keep, bool only_to_the_right)
    {
        auto items = Tabs().TabItems();
        std::uint32_t keep_index = 0;
        if (!items.IndexOf(keep->item, keep_index)) return;
        std::vector<TabPtr> doomed;
        for (std::uint32_t i = 0; i < items.Size(); ++i)
        {
            if (i == keep_index || (only_to_the_right && i < keep_index)) continue;
            if (auto t = TabFor(items.GetAt(i))) doomed.push_back(t);
        }
        Tabs().SelectedItem(keep->item);
        for (auto const& t : doomed) CloseTab(t);
    }

    void MainWindow::DuplicateTab(TabPtr const& tab)
    {
        std::uint32_t index = 0;
        Tabs().TabItems().IndexOf(tab->item, index);
        auto copy = AddTab(tab->path, tab->sort, true, static_cast<std::int32_t>(index + 1));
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
        if (!tab || tab == m_active) return;
        if (m_dual && tab == m_paneTabs[1 - m_pane])
        {
            SwitchPane(1 - m_pane); // already on screen in the other pane
            return;
        }
        if (m_active) m_active->first_visible = FirstVisibleIndex();
        m_active = tab;
        m_paneTabs[m_pane] = tab;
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
    }

    void MainWindow::SetBusy(TabState& tab, bool busy)
    {
        tab.busy = busy;
        tab.header_ring.IsActive(busy);
        tab.header_ring.Visibility(busy ? Visibility::Visible : Visibility::Collapsed);
        if (m_active.get() == &tab)
        {
            const bool nothing_yet = !tab.entries || tab.entries->empty();
            LoadingPanel().Visibility(busy && nothing_yet ? Visibility::Visible : Visibility::Collapsed);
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
        add(L"Close tab", L"Ctrl+W", [](MainWindow& w, TabPtr const& t) { w.CloseTab(t); });
        add(L"Close other tabs", nullptr, [](MainWindow& w, TabPtr const& t) { w.CloseOtherTabs(t, false); });
        add(L"Close tabs to the right", nullptr, [](MainWindow& w, TabPtr const& t) { w.CloseOtherTabs(t, true); });
        menu.Items().Append(MenuFlyoutSeparator{});
        add(L"Reopen closed tab", L"Ctrl+Shift+T", [](MainWindow& w, TabPtr const&) { w.ReopenClosedTab(); });
        return menu;
    }

    void MainWindow::RestoreSession(std::wstring const& extra_path)
    {
        m_restoring = true;
        if (auto session = core::load_session_file(m_sessionFile); session && !session->tabs.empty())
        {
            for (auto const& t : session->tabs) AddTab(t.path, t.sort, false);
            if (extra_path.empty()) SelectTabAt(static_cast<std::int32_t>(session->active));
        }
        if (!extra_path.empty()) AddTab(extra_path, m_startSort, true);
        if (m_tabs.empty()) AddTab(known_folder(FOLDERID_Profile), m_startSort, true);
        m_restoring = false;
        SaveSession();
    }

    void MainWindow::SaveSession()
    {
        if (!m_useSession || m_restoring) return;
        core::Session session;
        auto items = Tabs().TabItems();
        for (std::uint32_t i = 0; i < items.Size(); ++i)
        {
            if (auto t = TabFor(items.GetAt(i))) session.tabs.push_back({ t->path, t->sort });
        }
        const auto selected = Tabs().SelectedIndex();
        session.active = selected < 0 ? 0 : static_cast<std::size_t>(selected);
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
        FilterBox().Text(L"");
        tab.path = std::move(path);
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
        tab->timing = L"Loading…";
        if (tab == m_active) TimingText().Text(tab->timing);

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
        if (tab == m_active) LoadingText().Text(network ? L"Connecting to " + network_host(tab->path) + L"…" : L"Loading…");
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
            self->ShowMessage(L"Nothing found for \u201C" + search + L"\u201D here or below.");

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

        if (tab->error != 0) tab->timing.clear();
        else
        {
            wchar_t timing[160];
            std::swprintf(timing, std::size(timing), L"listed in %.0f ms · sorted %.0f ms · on screen %.0f ms",
                          ms(enumerated - start), ms(sorted - enumerated), ms(shown - start));
            tab->timing = free_text.empty() ? std::wstring{ timing } : free_text + L"  ·  " + timing;
        }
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
            if (m_dual && tab == m_paneTabs[1 - m_pane]) RefreshOtherPane();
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
            if (m_dual && tab == m_paneTabs[1 - m_pane]) RefreshOtherPane(); // on screen in the other pane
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
        FilterBox().Text(tab.search.empty() ? tab.filter : tab.search);
        SubfoldersToggle().IsChecked(!tab.search.empty());
        m_source->SetShowExtensions(m_showExtensions);
        m_source->Reset(VisibleEntries(tab), tab.path);
        UpdateHeader();
        UpdateSortArrows();
        UpdateCounts();
        TimingText().Text(tab.timing);
        List().Opacity(tab.stale ? 0.4 : 1.0);
        SetBusy(tab, tab.busy); // refresh the "Loading…" panel for this tab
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
        wchar_t timing[96];
        std::swprintf(timing, std::size(timing), L"sorted in %.0f ms · on screen %.0f ms", ms(done - start),
                      ms(clock::now() - start));
        tab->timing = tab->free_text.empty() ? std::wstring{ timing } : tab->free_text + L"  ·  " + timing;
        if (tab == self->m_active) self->TimingText().Text(tab->timing);
        self->Log(L"sort\titems=%zu\tsort_ms=%.1f\ttotal_ms=%.1f\n", sorted->size(), ms(done - start),
                  ms(clock::now() - start));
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

        Title(segments.back().first + L" - Dora");

        auto crumbs = Breadcrumb().Children();
        crumbs.Clear();
        auto faint = app_resource<Media::Brush>(L"DoraFaintBrush");
        auto divider = app_resource<Media::Brush>(L"DoraDividerBrush");

        // Show at most the last three ancestors; the full path is one Ctrl+L away.
        const std::size_t first = segments.size() > 4 ? segments.size() - 4 : 0;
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
                    if (!e->is_directory())
                    {
                        ++selected_files;
                        bytes += e->size;
                    }
                }
            }
        }
        // Folder sizes are not known (yet), so only show a size when files are part of the selection.
        std::wstring selection;
        if (selected) selection = group_digits(selected) + L" selected";
        if (selected_files) selection += L" · " + core::format_size(bytes);
        SelectionText().Text(selection);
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
            if (m_viewMode != 0) break;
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

    void MainWindow::OnFileListSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&)
    {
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
            add(items, L"Open with…", L"\uE7AC", L"Alt+Enter", [first_path](MainWindow& w) { app::shell::OpenWith(w.m_hwnd, first_path); });
        items.Append(MenuFlyoutSeparator{});
        add(items, L"Cut", L"\uE8C6", L"Ctrl+X", [](MainWindow& w) { w.CopySelection(true); });
        add(items, L"Copy", L"\uE8C8", L"Ctrl+C", [](MainWindow& w) { w.CopySelection(false); });
        add(items, L"Delete", L"\uE74D", L"Del", [](MainWindow& w) { w.DeleteSelection(false); });
        if (single)
            add(items, L"Rename", L"\uE8AC", L"F2", [](MainWindow& w) { w.BeginRename(w.List().SelectedIndex()); });
        items.Append(MenuFlyoutSeparator{});
        add(items, L"Copy path", L"\uE71B", L"Ctrl+Shift+C", [](MainWindow& w) { w.CopyPaths(false); });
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
        add(more.Items(), L"Delete permanently", nullptr, L"Shift+Del", [](MainWindow& w) { w.DeleteSelection(true); });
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
        add(items, L"New folder", L"\uE8F4", L"Ctrl+Shift+N", [](MainWindow& w) { w.CreateNewItem(true); });
        if (app::shell::CanPaste()) add(items, L"Paste", L"\uE77F", L"Ctrl+V", [](MainWindow& w) { w.PasteHere(); });
        items.Append(MenuFlyoutSeparator{});
        add(items, L"Open in Terminal", L"\uE756", nullptr, [folder](MainWindow&) { app::shell::OpenTerminal(folder); });
        add(items, L"Copy path", L"\uE71B", nullptr, [folder](MainWindow&) {
            Windows::ApplicationModel::DataTransfer::DataPackage package;
            package.SetText(folder);
            Windows::ApplicationModel::DataTransfer::Clipboard::SetContent(package);
        });

        MenuFlyoutSubItem more;
        more.Text(L"More");
        add(more.Items(), L"New text document", nullptr, nullptr, [](MainWindow& w) { w.CreateNewItem(false); });
        if (!IsPinned(folder)) add(more.Items(), L"Pin this folder", nullptr, nullptr, [folder](MainWindow& w) { w.SetPinned(folder, true); });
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
        if (auto names = SelectedNames(); !names.empty()) app::shell::CopyToClipboard(m_hwnd, m_active->path, names, cut);
    }

    void MainWindow::PasteHere()
    {
        if (m_active && !InPlace() && app::shell::CanPaste()) app::shell::PasteInto(m_hwnd, m_active->path);
    }

    void MainWindow::DeleteSelection(bool permanent)
    {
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
        if (m_scroller) return m_scroller;
        std::vector<DependencyObject> stack{ List() };
        while (!stack.empty())
        {
            auto node = stack.back();
            stack.pop_back();
            if (auto scroller = node.try_as<ScrollViewer>()) return m_scroller = scroller;
            const auto count = Media::VisualTreeHelper::GetChildrenCount(node);
            for (std::int32_t i = 0; i < count; ++i) stack.push_back(Media::VisualTreeHelper::GetChild(node, i));
        }
        return nullptr;
    }

    void MainWindow::OnListPointerPressed(IInspectable const& sender, PointerRoutedEventArgs const& args)
    {
        if (IsOtherList(sender)) SwitchPane(1 - m_pane); // a click in the other pane makes it the active one
        const auto point = args.GetCurrentPoint(List());
        if (!point.Properties().IsLeftButtonPressed()) return;
        // Not when the press is on a row's checkmark, the scrollbar, or the header.
        for (auto node = args.OriginalSource().try_as<DependencyObject>(); node && node != List();
             node = Media::VisualTreeHelper::GetParent(node))
        {
            if (node.try_as<Button>() || node.try_as<Primitives::ScrollBar>()) return;
        }
        auto scroller = ListScroller();
        const double offset = scroller ? scroller.VerticalOffset() : 0.0;
        m_marqueeArmed = true;
        m_marqueeActive = false;
        m_marqueeLast = point.Position();
        m_marqueeStart = { point.Position().X, static_cast<float>(point.Position().Y + offset) };
        m_marqueeAdditive = (args.KeyModifiers() & Windows::System::VirtualKeyModifiers::Control) == Windows::System::VirtualKeyModifiers::Control;
        m_marqueeRange = { -1, -1 };
        m_pressPoint = point;

        // Pressed on a row? Holding still for a moment picks it up for a file drag.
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
            auto scroller = ListScroller();
            const double offset = scroller ? scroller.VerticalOffset() : 0.0;
            const double dx = m_marqueeLast.X - m_marqueeStart.X;
            const double dy = m_marqueeLast.Y + offset - m_marqueeStart.Y;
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
                    // Near the top/bottom edge: scroll, faster the further out the pointer is.
                    const double height = self->List().ActualHeight();
                    const double y = self->m_marqueeLast.Y;
                    double step = 0;
                    if (y < 24) step = -std::min(60.0, 24 - y + 6);
                    else if (y > height - 24) step = std::min(60.0, y - (height - 24) + 6);
                    if (step == 0) return;
                    if (auto scroller = self->ListScroller())
                    {
                        scroller.ChangeView(nullptr, scroller.VerticalOffset() + step, nullptr, true);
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
        auto scroller = ListScroller();
        const double offset = scroller ? scroller.VerticalOffset() : 0.0;
        const double top_content = std::min<double>(m_marqueeStart.Y, m_marqueeLast.Y + offset);
        const double bottom_content = std::max<double>(m_marqueeStart.Y, m_marqueeLast.Y + offset);
        const double left = std::min<double>(m_marqueeStart.X, m_marqueeLast.X);
        const double right = std::max<double>(m_marqueeStart.X, m_marqueeLast.X);

        // Draw it (viewport coordinates; clipped to the list area by the overlay canvas).
        const double top_view = std::max(0.0, top_content - offset);
        const double bottom_view = std::min(List().ActualHeight(), bottom_content - offset);
        Canvas::SetLeft(Marquee(), left);
        Canvas::SetTop(Marquee(), top_view);
        Marquee().Width(std::max(1.0, right - left));
        Marquee().Height(std::max(1.0, bottom_view - top_view));

        // Rows it touches.
        const auto count = static_cast<std::int32_t>(m_source->Size());
        if (count == 0) return;
        if (const auto layout = Layout(); layout.tiles)
        {
            // Icon views: the block of tiles under the rectangle (rows r0..r1, columns c0..c1).
            const auto r0 = static_cast<std::int32_t>(std::max(0.0, top_content - layout.origin_y) / layout.height);
            const auto r1 = static_cast<std::int32_t>(std::max(0.0, bottom_content - layout.origin_y) / layout.height);
            const auto c0 = std::clamp(static_cast<std::int32_t>(std::max(0.0, left - layout.origin_x) / layout.width), 0, layout.columns - 1);
            const auto c1 = std::clamp(static_cast<std::int32_t>(std::max(0.0, right - layout.origin_x) / layout.width), 0, layout.columns - 1);
            const std::pair<std::int32_t, std::int32_t> key{ r0 * 4096 + c0, r1 * 4096 + c1 };
            if (key == m_marqueeRange) return;
            m_marqueeRange = key;
            List().DeselectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ 0, static_cast<std::uint32_t>(count) });
            for (auto const& [a, b] : m_marqueeBase)
                List().SelectRange(Microsoft::UI::Xaml::Data::ItemIndexRange{ a, static_cast<std::uint32_t>(b - a + 1) });
            for (auto r = r0; r <= r1; ++r)
            {
                const auto first_index = r * layout.columns + c0;
                if (first_index >= count) break;
                const auto last_index = std::min(r * layout.columns + c1, count - 1);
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
        auto scroller = ListScroller();
        const auto layout = Layout();
        const double y = list_point.Y + (scroller ? scroller.VerticalOffset() : 0.0) - layout.origin_y;
        const double x = list_point.X - layout.origin_x;
        if (y < 0 || (layout.tiles && x < 0)) return -1;
        const auto row = static_cast<std::int32_t>(y / layout.height);
        const auto column = layout.tiles ? static_cast<std::int32_t>(x / layout.width) : 0;
        if (column >= layout.columns) return -1;
        const auto index = row * layout.columns + column;
        return index < static_cast<std::int32_t>(m_source->Size()) ? index : -1;
    }

    void MainWindow::SetPressedRowLifted(bool lifted)
    {
        if (m_pressIndex < 0) return;
        if (auto container = List().ContainerFromIndex(m_pressIndex).try_as<UIElement>()) container.Opacity(lifted ? 0.6 : 1.0);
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

    void MainWindow::OnListDragEnter(IInspectable const&, DragEventArgs const& args)
    {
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
        if (IsOtherList(sender))
        {
            OtherPaneDragOver(args);
            return;
        }
        OtherDropOutline().Visibility(Visibility::Collapsed);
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
        if (IsOtherList(sender))
        {
            // Into the folder the other pane shows.
            if (auto tab = m_paneTabs[1 - m_pane])
            {
                const auto plan = PlanDropTo(tab->path, args.Modifiers());
                if (plan.valid) DropAsync(args, plan);
            }
            return;
        }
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
        // Windows' own engine: progress, conflicts and undo like Explorer. Live updates show the result.
        app::shell::TransferPaths(self->m_hwnd, paths, plan.target, plan.move);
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
        if (index < 0 || !m_dragPrep || !m_pressPoint) return;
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
                Canvas::SetLeft(highlight, layout.origin_x + (row % layout.columns) * layout.width + 3);
                Canvas::SetTop(highlight, layout.origin_y + (row / layout.columns) * layout.height - offset + 3);
                highlight.Width(layout.width - 6);
                highlight.Height(layout.height - 6);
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
        OtherDropOutline().Visibility(Visibility::Collapsed);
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
        // With "Subfolders" on, typing only edits the query; Enter runs the search.
        if (SubfoldersToggle().IsChecked().Value()) return;
        if (!m_active->search.empty()) return;
        if (text == m_active->filter) return;
        m_active->filter = std::move(text);
        ApplyFilter();
    }

    // The search area shows a 1 px accent edge while its box has the keys (design system: TextField).
    void MainWindow::OnFilterGotFocus(IInspectable const&, RoutedEventArgs const&)
    {
        SearchArea().BorderBrush(Application::Current().Resources().Lookup(box_value(L"DoraAccentBrush")).as<Media::Brush>());
    }

    void MainWindow::OnFilterLostFocus(IInspectable const&, RoutedEventArgs const&)
    {
        SearchArea().BorderBrush(Application::Current().Resources().Lookup(box_value(L"DoraClearBrush")).as<Media::Brush>());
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
            if (SubfoldersToggle().IsChecked().Value())
            {
                std::wstring pattern{ FilterBox().Text() };
                if (!pattern.empty()) StartSearch(std::move(pattern));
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

    void MainWindow::OnSubfoldersToggled(IInspectable const&, RoutedEventArgs const&)
    {
        if (!m_active) return;
        const bool on = SubfoldersToggle().IsChecked().Value();
        std::wstring text{ FilterBox().Text() };
        if (on)
        {
            // Switch from filtering to searching below this folder.
            m_active->filter.clear();
            ApplyFilter();
            if (!text.empty()) StartSearch(std::move(text));
            else FilterBox().Focus(FocusState::Programmatic);
        }
        else
        {
            if (!m_active->search.empty()) EndSearch();
            m_active->filter = std::move(text);
            ApplyFilter();
        }
    }

    void MainWindow::StartSearch(std::wstring pattern)
    {
        if (!m_active) return;
        if (InPlace())
        {
            // Nothing below these to search: filter what is shown instead.
            SubfoldersToggle().IsChecked(false);
            m_active->filter = std::move(pattern);
            ApplyFilter();
            return;
        }
        m_active->watcher.reset(); // results do not live-update
        m_active->search = std::move(pattern);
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
        SubfoldersToggle().IsChecked(false);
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
        m_source->SetShowExtensions(m_showExtensions);
        if (relist)
        {
            // Hidden/system files change what is listed: reload open tabs (others reload when shown).
            for (auto const& tab : m_tabs)
            {
                if (tab == m_active) StartLoad(tab);
                else tab->generation = 0;
            }
        }
        else ApplyFilter(); // only the names' look changed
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
            m_viewMode = std::clamp(read_int(L"view", 0), 0, 3);
            m_startMode = std::clamp(read_int(L"startMode", 0), 0, 3);
            if (auto v = values.TryLookup(L"startFolder")) m_startFolder = std::wstring{ unbox_value<hstring>(v) };
        }
        catch (...)
        {
        }
        ShowHiddenItem().IsChecked(m_showHidden);
        ShowSystemItem().IsChecked(m_showSystem);
        ShowExtensionsItem().IsChecked(m_showExtensions);
        m_source->SetShowExtensions(m_showExtensions);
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
            values.Insert(L"view", box_value(m_viewMode));
            values.Insert(L"startMode", box_value(m_startMode));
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
            auto scroller = self->ListScroller();
            const double offset = scroller ? scroller.VerticalOffset() : 0.0;
            auto box = self->RenameBox();
            if (const auto layout = self->Layout(); layout.tiles)
            {
                // Over the tile's name.
                const double tile_left = layout.origin_x + (index % layout.columns) * layout.width;
                const double tile_top = layout.origin_y + (index / layout.columns) * layout.height - offset;
                Canvas::SetLeft(box, tile_left - 10);
                Canvas::SetTop(box, tile_top + layout.height - 40);
                box.Width(layout.width + 20);
            }
            else
            {
                Canvas::SetLeft(box, 64);
                Canvas::SetTop(box, index * row_height - offset + 2);
                box.Width(std::max(160.0, self->List().ActualWidth() - 64 - 300));
            }
            box.Text(name);
            box.Visibility(Visibility::Visible);
            box.Focus(FocusState::Programmatic);
            // Select the name without its extension, so typing keeps ".docx" (folders: everything).
            const auto ext = is_folder ? std::wstring_view{} : core::extension_of(name);
            box.Select(0, static_cast<std::int32_t>(name.size() - ext.size()));
        });
    }

    void MainWindow::EndRename(bool commit)
    {
        if (m_renameIndex < 0) return;
        const auto folder = m_renameFolder, old_name = m_renameOld;
        std::wstring new_name{ RenameBox().Text() };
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
        if (List().SelectedRanges().Size() > 0) BeginRename(List().SelectedIndex());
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
            if (tab == m_active) StartLoad(tab, true);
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
        if (!first_target.empty()) add(L"Copy path", L"\uE71B", L"Ctrl+Shift+C", [](MainWindow& w) { w.CopyPaths(false); });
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
            // Floating surfaces (menus, tooltips, suggestion lists) and dialogs; see App.xaml.
            { L"DoraOverlayBrush", 0xFF202025, 0xFFFFFFFF },
            { L"DoraOverlayBorderBrush", 0xFF33333B, 0xFFDCDCE3 },
            { L"DoraOverlayHoverBrush", 0xFF2B2B32, 0xFFEFEFF4 },
            { L"DoraOverlayPressedBrush", 0xFF323239, 0xFFE6E6ED },
            { L"DoraAccentHoverBrush", 0xFFB0A2FF, 0xFF5B47D6 },
            { L"DoraAccentPressedBrush", 0xFF8A78F5, 0xFF4F3CC4 },
            { L"DoraOnAccentBrush", 0xFF141416, 0xFFFFFFFF },
            { L"DoraSmokeBrush", 0x73000000, 0x33141416 },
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
        folder.PlaceholderText(L"D:\\Projects");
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

        ScrollViewer scroll;
        scroll.Content(panel);
        dialog.Content(scroll);

        const auto result = co_await dialog.ShowAsync();
        auto self = weak.get();
        if (!self || result != ContentDialogResult::Primary) co_return;
        self->m_startMode = std::max(0, start.SelectedIndex());
        self->m_startFolder = trim_trailing_slash(std::wstring{ folder.Text() });
        self->m_theme = std::max(0, theme.SelectedIndex());
        self->m_mica = mica.IsChecked().Value();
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
        const auto shown = m_dual ? 0 : m_columns; // two panes are narrow: Name, Modified, Size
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
        apply(ColumnHeader(), true);
        // Rows on screen now; others get it as they are (re)used (OnContainerContentChanging).
        for (auto const& list : { FileList(), FileList2() })
        {
            if (auto panel = list.ItemsPanelRoot())
            {
                for (auto const& child : panel.Children())
                {
                    if (auto item = child.try_as<ListViewItem>()) apply(item.ContentTemplateRoot().try_as<Grid>(), false);
                }
            }
        }
    }

    void MainWindow::OnContainerContentChanging(ListViewBase const&, ContainerContentChangingEventArgs const& args)
    {
        if (args.InRecycleQueue() || m_viewMode != 0) return; // columns exist in the details view only
        auto grid = args.ItemContainer().ContentTemplateRoot().try_as<Grid>();
        if (!grid || grid.ColumnDefinitions().Size() < 7) return;
        if (auto tag = grid.Tag(); tag && unbox_value<std::uint32_t>(tag) == m_columnsVersion) return; // already current
        for (auto const& col : optional_columns)
        {
            const bool on = ((m_dual ? 0 : m_columns) & col.bit) != 0;
            grid.ColumnDefinitions().GetAt(col.grid_column).Width(GridLengthHelper::FromPixels(on ? col.width + 16 : 0));
        }
        for (auto const& child : grid.Children())
        {
            auto element = child.as<FrameworkElement>();
            const auto column = Grid::GetColumn(element);
            for (auto const& col : optional_columns)
            {
                if (col.grid_column == column && Grid::GetColumnSpan(element) == 1)
                    child.Visibility(((m_dual ? 0 : m_columns) & col.bit) ? Visibility::Visible : Visibility::Collapsed);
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

    // ---- views: details and icons ----------------------------------------------------------------

    namespace
    {
        struct TileSize
        {
            double width, height;   // the tile (ItemsWrapGrid item size, see the XAML)
            std::uint32_t picture;  // thumbnail edge asked for, in view pixels
        };
        constexpr TileSize tile_sizes[]{
            { 0, 0, 0 },        // details
            { 100, 112, 64 },   // small icons
            { 132, 150, 96 },   // medium icons
            { 188, 212, 160 },  // large icons
        };
    }

    MainWindow::ItemLayout MainWindow::Layout()
    {
        ItemLayout layout{ List().ActualWidth(), row_height, 0, 0, 1, false };
        if (m_viewMode <= 0 || m_viewMode > 3) return layout;
        layout.tiles = true;
        layout.width = tile_sizes[m_viewMode].width;
        layout.height = tile_sizes[m_viewMode].height;
        if (auto panel = List().ItemsPanelRoot())
        {
            auto scroller = ListScroller();
            const double offset = scroller ? scroller.VerticalOffset() : 0.0;
            const auto origin = panel.TransformToVisual(List()).TransformPoint({ 0, 0 });
            layout.origin_x = origin.X;
            layout.origin_y = origin.Y + offset; // content coordinates, like the marquee's
            layout.columns = std::max(1, static_cast<std::int32_t>(panel.ActualWidth() / layout.width));
        }
        return layout;
    }

    void MainWindow::ApplyView()
    {
        auto resources = Root().Resources();
        for (std::int32_t p = 0; p < 2; ++p)
        {
            auto list = p == 0 ? FileList() : FileList2();
            if (m_viewMode == 0)
            {
                list.ItemsPanel(resources.Lookup(box_value(L"DetailsPanel")).as<ItemsPanelTemplate>());
                list.ItemContainerStyle(m_detailsStyle);
                list.ItemTemplate(m_detailsTemplate);
                m_sources[p]->SetThumbnailSize(0);
            }
            else
            {
                wchar_t const* panels[]{ L"", L"SmallTilesPanel", L"MediumTilesPanel", L"LargeTilesPanel" };
                list.ItemsPanel(resources.Lookup(box_value(panels[m_viewMode])).as<ItemsPanelTemplate>());
                list.ItemContainerStyle(resources.Lookup(box_value(L"TileItemStyle")).as<Style>());
                list.ItemTemplate(resources.Lookup(box_value(L"TileTemplate")).as<DataTemplate>());
                const double scale = Root().XamlRoot() ? Root().XamlRoot().RasterizationScale() : 1.0;
                m_sources[p]->SetThumbnailSize(static_cast<std::uint32_t>(tile_sizes[m_viewMode].picture * scale));
            }
        }
        ColumnHeader().Visibility(m_viewMode == 0 ? Visibility::Visible : Visibility::Collapsed); // icons: ... > Sort by
        m_scroller = nullptr; // the list's scroll viewer is found again for the new panel
        ViewDetailsItem().IsChecked(m_viewMode == 0);
        ViewSmallItem().IsChecked(m_viewMode == 1);
        ViewMediumItem().IsChecked(m_viewMode == 2);
        ViewLargeItem().IsChecked(m_viewMode == 3);
        if (m_active) m_source->Reset(VisibleEntries(*m_active), m_active->path); // fresh items for the new template
        RefreshOtherPane();
        UpdateCounts();
    }

    void MainWindow::SetViewMode(std::int32_t mode)
    {
        mode = std::clamp(mode, 0, 3);
        if (mode == m_viewMode) return;
        m_viewMode = mode;
        SaveSettings();
        ApplyView();
        FocusList();
    }

    void MainWindow::OnViewModeClick(IInspectable const& sender, RoutedEventArgs const&)
    {
        SetViewMode(std::stoi(std::wstring{ unbox_value<hstring>(sender.as<FrameworkElement>().Tag()) }));
    }

    void MainWindow::OnSortMenuClick(IInspectable const& sender, RoutedEventArgs const&)
    {
        const auto key = std::stoi(std::wstring{ unbox_value<hstring>(sender.as<FrameworkElement>().Tag()) });
        SetSort(static_cast<core::SortKey>(key));
    }

    // ---- two panes -----------------------------------------------------------------------------
    //
    // Each pane is a list control with its own items source, showing one tab. The active pane is
    // the one everything acts on (List(), m_source, m_active); the header, search box and footer
    // belong to it. Clicking into the other pane or F6 makes that one active.

    ListView MainWindow::List()
    {
        return m_pane == 0 ? FileList() : FileList2();
    }

    void MainWindow::ArrangePanes()
    {
        const std::int32_t a = m_pane, o = 1 - m_pane;
        auto columns = Card().ColumnDefinitions();
        columns.GetAt(a).Width(GridLengthHelper::FromValueAndType(1, GridUnitType::Star));
        columns.GetAt(o).Width(m_dual ? GridLengthHelper::FromValueAndType(1, GridUnitType::Star) : GridLengthHelper::FromPixels(0));
        (a == 0 ? FileList() : FileList2()).Visibility(Visibility::Visible);
        (o == 0 ? FileList() : FileList2()).Visibility(m_dual ? Visibility::Visible : Visibility::Collapsed);

        // Overlays and column labels follow the active pane.
        for (FrameworkElement element : { MarqueeLayer().as<FrameworkElement>(), FocusSink().as<FrameworkElement>(),
                                          LoadingPanel().as<FrameworkElement>(), ListMessage().as<FrameworkElement>(),
                                          ColumnHeader().as<FrameworkElement>() })
        {
            Grid::SetColumn(element, a);
        }
        for (FrameworkElement element : { OtherPaneLabel().as<FrameworkElement>(), OtherMessage().as<FrameworkElement>(),
                                          OtherDropOutline().as<FrameworkElement>() })
        {
            Grid::SetColumn(element, o);
        }
        OtherPaneLabel().Visibility(m_dual ? Visibility::Visible : Visibility::Collapsed);
        PaneDivider().Visibility(m_dual ? Visibility::Visible : Visibility::Collapsed);
        if (!m_dual) OtherMessage().Visibility(Visibility::Collapsed);
        TwoPanesItem().IsChecked(m_dual);
        ApplyColumns(); // half-width panes: Name, Modified and Size only
    }

    void MainWindow::RefreshOtherPane()
    {
        if (!m_dual) return;
        const std::int32_t o = 1 - m_pane;
        auto tab = m_paneTabs[o];
        if (!tab) return;
        auto& source = m_sources[o];
        source->SetPlaceItems(tab->place_items);
        source->SetCloud(tab->cloud);
        source->SetShowExtensions(m_showExtensions);
        source->Reset(FilteredEntries(*tab), tab->path);
        std::wstring message;
        if (tab->error != 0) message = error_text(tab->error);
        else if (tab->loaded && tab->entries && tab->entries->empty()) message = L"This folder is empty.";
        else if (!tab->loaded) message = L"Loading…";
        OtherMessage().Text(message);
        OtherMessage().Visibility(message.empty() ? Visibility::Collapsed : Visibility::Visible);
        OtherPaneLabel().Text(app::places::is_virtual(tab->path) ? app::places::title_of(tab->path) : tab->path);
    }

    void MainWindow::SwitchPane(std::int32_t pane)
    {
        if (!m_dual || pane == m_pane || pane < 0 || pane > 1 || !m_paneTabs[pane]) return;
        EndMarquee();
        HidePathBox();
        if (m_renameIndex >= 0) EndRename(true);
        if (m_active) m_active->first_visible = FirstVisibleIndex();
        m_pane = pane;
        m_source = m_sources[pane];
        m_active = m_paneTabs[pane];
        m_scroller = nullptr;
        if (m_active->item) Tabs().SelectedItem(m_active->item); // the strip follows (ActivateTab sees it is current)
        ArrangePanes();
        RefreshOtherPane(); // the pane we left: its label and message
        // The header, search box and footer now describe this pane. Its rows are already on screen.
        auto& tab = *m_active;
        FilterBox().Text(tab.search.empty() ? tab.filter : tab.search);
        SubfoldersToggle().IsChecked(!tab.search.empty());
        UpdateHeader();
        UpdateSortArrows();
        UpdateCounts();
        TimingText().Text(tab.timing);
        if (tab.error != 0) ShowMessage(error_text(tab.error));
        else ShowMessage(tab.loaded && tab.entries && tab.entries->empty() ? L"This folder is empty." : L"");
        SetBusy(tab, tab.busy);
        FocusList();
        SaveSession();
    }

    void MainWindow::EnableTwoPanes()
    {
        if (m_dual || !m_active) return;
        // The other pane shows the next tab, or a copy of this one if it is the only tab.
        TabPtr other;
        for (auto const& tab : m_tabs)
        {
            if (tab != m_active)
            {
                other = tab;
                break;
            }
        }
        if (!other) other = AddTab(m_active->path, m_active->sort, false);
        if (!other) return;
        const std::int32_t o = 1 - m_pane;
        m_paneTabs[m_pane] = m_active;
        m_paneTabs[o] = other;
        m_dual = true;
        ArrangePanes();
        if (other->generation == 0) StartLoad(other);
        RefreshOtherPane();
        SaveDual();
    }

    void MainWindow::DisableTwoPanes()
    {
        if (!m_dual) return;
        const std::int32_t o = 1 - m_pane;
        m_dual = false;
        m_paneTabs[o] = nullptr;
        m_sources[o]->Reset(std::make_shared<const app::EntryList>(), L"");
        OtherDropOutline().Visibility(Visibility::Collapsed);
        ArrangePanes();
        SaveDual();
    }

    void MainWindow::SaveDual()
    {
        try
        {
            Windows::Storage::ApplicationData::Current().LocalSettings().Values().Insert(L"twoPanes", box_value(m_dual));
        }
        catch (...)
        {
        }
    }

    void MainWindow::OnTwoPanesClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_dual) DisableTwoPanes();
        else EnableTwoPanes();
    }

    // Before a tab goes away: a pane showing it gets another tab (or two panes become one).
    void MainWindow::ReleasePaneOf(TabPtr const& tab)
    {
        if (!m_dual || (tab != m_paneTabs[0] && tab != m_paneTabs[1])) return;
        TabPtr spare;
        for (auto const& t : m_tabs)
        {
            if (t != tab && t != m_paneTabs[0] && t != m_paneTabs[1])
            {
                spare = t;
                break;
            }
        }
        const std::int32_t o = 1 - m_pane;
        if (tab == m_paneTabs[o])
        {
            if (spare)
            {
                m_paneTabs[o] = spare;
                if (spare->generation == 0) StartLoad(spare);
                RefreshOtherPane();
            }
            else DisableTwoPanes();
        }
        else if (!spare)
        {
            // The active pane's tab is closing and no tab is free for it: one pane, showing the
            // other pane's tab (CloseTab activates it next).
            DisableTwoPanes();
        }
        else m_nextActive = spare; // CloseTab activates this one, not the other pane's tab
    }

    bool MainWindow::IsOtherList(IInspectable const& sender)
    {
        return m_dual && sender && sender != List().as<IInspectable>();
    }

    void MainWindow::OtherPaneDragOver(DragEventArgs const& args)
    {
        using Op = Windows::ApplicationModel::DataTransfer::DataPackageOperation;
        auto tab = m_paneTabs[1 - m_pane];
        if (!tab || !args.DataView().Contains(Windows::ApplicationModel::DataTransfer::StandardDataFormats::StorageItems()))
        {
            args.AcceptedOperation(Op::None);
            return;
        }
        // Into the folder that pane shows (rows there are not targets: predictable copy/move
        // between the panes).
        const auto plan = PlanDropTo(tab->path, args.Modifiers());
        HideDropHighlight();
        if (!plan.valid)
        {
            args.AcceptedOperation(Op::None);
            ApplyDragLook(args, true);
            args.DragUIOverride().IsGlyphVisible(false);
            OtherDropOutline().Visibility(Visibility::Collapsed);
            return;
        }
        args.AcceptedOperation(plan.move ? Op::Move : Op::Copy);
        ApplyDragLook(args, plan.move);
        OtherDropOutline().Visibility(Visibility::Visible);
    }
}
