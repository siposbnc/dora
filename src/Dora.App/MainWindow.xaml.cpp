#include "pch.h"
#include "MainWindow.xaml.h"
#if __has_include("MainWindow.g.cpp")
#include "MainWindow.g.cpp"
#endif

#include "dora/core/enumerate.h"
#include "dora/core/format.h"

#include <cstdarg>
#include <cwchar>

using namespace winrt;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Input;
namespace core = ::dora::core;
namespace app = ::dora::app;

namespace winrt::Dora::implementation
{
    namespace
    {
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

        std::wstring join(std::wstring const& dir, std::wstring const& name)
        {
            if (!dir.empty() && dir.back() == L'\\') return dir + name;
            return dir + L"\\" + name;
        }

        std::wstring error_text(std::uint32_t error)
        {
            switch (error)
            {
            case ERROR_ACCESS_DENIED: return L"You don't have permission to open this folder.";
            case ERROR_PATH_NOT_FOUND:
            case ERROR_FILE_NOT_FOUND: return L"This folder doesn't exist any more.";
            case ERROR_BAD_NETPATH:
            case ERROR_NETWORK_UNREACHABLE: return L"The network location isn't answering.";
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

        Button make_quiet_button(UIElement const& content)
        {
            Button button;
            button.Style(Application::Current().Resources().Lookup(box_value(L"DoraQuietButton")).as<Style>());
            button.HorizontalAlignment(HorizontalAlignment::Stretch);
            button.Content(content);
            return button;
        }
    }

    MainWindow::MainWindow()
    {
        m_dispatcher = Microsoft::UI::Dispatching::DispatcherQueue::GetForCurrentThread();

        try
        {
            const std::wstring log_path =
                std::wstring{ Windows::Storage::ApplicationData::Current().LocalFolder().Path() } + L"\\perf.log";
            _wfopen_s(&m_log, log_path.c_str(), L"a, ccs=UTF-8");
        }
        catch (...)
        {
            m_log = nullptr; // no package identity (e.g. unpackaged debug run): no log file
        }

        Closed([this](auto&&, auto&&) {
            m_loadStop.request_stop();
            if (m_log) std::fclose(m_log);
            m_log = nullptr;
        });
    }

    void MainWindow::InitializeComponent()
    {
        MainWindowT::InitializeComponent();

        ConfigureWindow();
        m_source = make_self<app::FileListSource>();
        FileList().ItemsSource(m_source.as<Windows::Foundation::Collections::IObservableVector<IInspectable>>());

        BuildPlaces();
        LoadDrivesAsync();

        // Command line: dora.exe [path] [--exit-after-load]
        std::wstring start;
        int argc = 0;
        if (auto argv = ::CommandLineToArgvW(::GetCommandLineW(), &argc))
        {
            for (int i = 1; i < argc; ++i)
            {
                const std::wstring_view arg{ argv[i] };
                if (arg == L"--exit-after-load") m_exitAfterLoad = true;
                else if (arg == L"--sort=size") m_sort = { core::SortKey::Size, false, true };
                else if (arg == L"--sort=modified") m_sort = { core::SortKey::Modified, false, true };
                else if (arg == L"--sort=name") m_sort = { core::SortKey::Name, true, true };
                else if (!arg.starts_with(L"--")) start = arg;
            }
            ::LocalFree(argv);
        }
        if (start.empty()) start = known_folder(FOLDERID_Profile);
        UpdateSortArrows();
        Navigate(trim_trailing_slash(start));
    }

    void MainWindow::ConfigureWindow()
    {
        ExtendsContentIntoTitleBar(true);
        SetTitleBar(TitleBar());

        auto title_bar = AppWindow().TitleBar();
        title_bar.PreferredHeightOption(Microsoft::UI::Windowing::TitleBarHeightOption::Tall);
        title_bar.ButtonBackgroundColor(Microsoft::UI::Colors::Transparent());
        title_bar.ButtonInactiveBackgroundColor(Microsoft::UI::Colors::Transparent());
        title_bar.ButtonForegroundColor(Microsoft::UI::ColorHelper::FromArgb(255, 0x9C, 0x9C, 0xA6));
        title_bar.ButtonHoverBackgroundColor(Microsoft::UI::ColorHelper::FromArgb(255, 0x26, 0x26, 0x2B));
        title_bar.ButtonHoverForegroundColor(Microsoft::UI::ColorHelper::FromArgb(255, 0xEC, 0xEC, 0xEE));
        title_bar.ButtonPressedBackgroundColor(Microsoft::UI::ColorHelper::FromArgb(255, 0x2C, 0x2C, 0x32));

        HWND hwnd{};
        m_inner.as<::IWindowNative>()->get_WindowHandle(&hwnd);
        const UINT dpi = hwnd ? ::GetDpiForWindow(hwnd) : 96;
        AppWindow().Resize({ ::MulDiv(1360, static_cast<int>(dpi), 96), ::MulDiv(860, static_cast<int>(dpi), 96) });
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

            StackPanel content;
            content.Orientation(Orientation::Horizontal);
            content.Spacing(12);
            FontIcon icon;
            icon.Glyph(place.glyph);
            icon.FontSize(16);
            TextBlock label;
            label.Text(place.label);
            content.Children().Append(icon);
            content.Children().Append(label);

            auto button = make_quiet_button(content);
            button.Click([this, path](auto&&, auto&&) { Navigate(path); });
            PlacesPanel().Children().Append(button);
        }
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

        auto faint = Application::Current().Resources().Lookup(box_value(L"DoraFaintBrush")).as<Media::Brush>();
        auto accent = Application::Current().Resources().Lookup(box_value(L"DoraAccentBrush")).as<Media::Brush>();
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
            track.Background(Media::SolidColorBrush{ Microsoft::UI::ColorHelper::FromArgb(255, 0x2A, 0x2A, 0x30) });
            Microsoft::UI::Xaml::Shapes::Rectangle bar;
            bar.Height(2);
            bar.Width(150 * d.used);
            bar.HorizontalAlignment(HorizontalAlignment::Left);
            bar.Fill(d.used > 0.9 ? Media::Brush{ Media::SolidColorBrush{ Microsoft::UI::ColorHelper::FromArgb(255, 0xF2, 0xA6, 0x5A) } }
                                  : accent);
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
            self->DrivesPanel().Children().Append(button);
        }
    }

    void MainWindow::Navigate(std::wstring path, bool record_history)
    {
        HidePathBox();
        path = trim_trailing_slash(std::move(path));
        if (record_history && !m_path.empty() && path != m_path)
        {
            m_back.push_back(m_path);
            m_forward.clear();
        }
        m_path = std::move(path);
        UpdateHeader();

        m_loadStop.request_stop();
        m_loadStop = std::stop_source{};
        LoadAsync(m_path, ++m_generation);
    }

    fire_and_forget MainWindow::LoadAsync(std::wstring path, std::uint64_t generation)
    {
        auto weak = get_weak();
        auto dispatcher = m_dispatcher;
        const auto stop = m_loadStop.get_token();
        const auto order = m_sort;
        const auto start = clock::now();
        m_navigateStart = start;
        m_firstShown = false;
        TimingText().Text(L"Loading…");

        co_await resume_background();

        app::EntryList all;
        all.reserve(256);
        auto last_publish = start;
        bool published = false;
        core::EnumerateOptions options;
        auto publish_partial = [&] {
            auto partial = std::make_shared<app::EntryList>(all);
            core::sort_entries(*partial, order);
            dispatcher.TryEnqueue([weak, generation, partial]() {
                if (auto self = weak.get(); self && self->m_generation == generation) self->ApplySnapshot(partial, false);
            });
        };
        int batches = 0;
        int partials = 0;
        double first_batch_ms = 0;
        double last_batch_ms = 0;
        const auto result = core::enumerate_directory(path, options, stop, [&](std::span<const core::FileEntry> batch) {
            all.insert(all.end(), batch.begin(), batch.end());
            const auto now = clock::now();
            if (++batches == 1) first_batch_ms = ms(now - start);
            last_batch_ms = ms(now - start);
            // The first batch goes on screen at once. After that, intermediate updates are only
            // worth their cost (copy + sort) when the location is slow, e.g. a network share:
            // for a local folder the complete, sorted list follows within milliseconds anyway.
            if (!published)
            {
                published = true;
                last_publish = now;
                ++partials;
                publish_partial();
            }
            else if (now - start > std::chrono::milliseconds(500) && now - last_publish > std::chrono::milliseconds(750))
            {
                last_publish = now;
                ++partials;
                publish_partial();
            }
        });
        Log(L"enum\t%s\tbatches=%d\tpartials=%d\tfirst_batch_ms=%.1f\tlast_batch_ms=%.1f\tthread_prio=%d\n", path.c_str(),
            batches, partials, first_batch_ms, last_batch_ms, ::GetThreadPriority(::GetCurrentThread()));
        const auto enumerated = clock::now();
        if (result.cancelled) co_return;

        core::sort_entries(all, order);
        const auto sorted = clock::now();
        auto snapshot = std::make_shared<const app::EntryList>(std::move(all));

        co_await wil::resume_foreground(dispatcher);
        auto self = weak.get();
        if (!self || self->m_generation != generation) co_return;

        self->ApplySnapshot(snapshot, true);
        const auto shown = clock::now();

        if (result.error != 0 && snapshot->empty())
        {
            self->ShowMessage(error_text(result.error));
            self->TimingText().Text(L"");
        }
        else
        {
            wchar_t timing[160];
            std::swprintf(timing, std::size(timing), L"listed in %.0f ms · sorted %.0f ms · on screen %.0f ms",
                          ms(enumerated - start), ms(sorted - enumerated), ms(shown - start));
            self->TimingText().Text(timing);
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

    void MainWindow::ApplySnapshot(app::EntrySnapshot snapshot, bool complete)
    {
        const bool empty = snapshot->empty();
        m_source->Reset(std::move(snapshot));
        if (!m_firstShown)
        {
            m_firstShown = true;
            // Keyboard focus belongs in the list after every navigation (type-ahead, arrows, Enter).
            if (PathBox().Visibility() == Visibility::Collapsed) FileList().Focus(FocusState::Programmatic);
            Log(L"first\t%s\tfirst_ms=%.1f\n", m_path.c_str(), ms(clock::now() - m_navigateStart));
        }
        ShowMessage(complete && empty ? L"This folder is empty." : L"");
        UpdateCounts();
    }

    fire_and_forget MainWindow::ResortAsync()
    {
        auto weak = get_weak();
        auto dispatcher = m_dispatcher;
        const auto order = m_sort;
        const auto generation = m_generation;
        auto current = m_source->Entries();
        const auto start = clock::now();

        co_await resume_background();
        auto sorted = std::make_shared<app::EntryList>(*current);
        core::sort_entries(*sorted, order);
        const auto done = clock::now();

        co_await wil::resume_foreground(dispatcher);
        auto self = weak.get();
        if (!self || self->m_generation != generation) co_return;
        self->ApplySnapshot(sorted, true);
        wchar_t timing[96];
        std::swprintf(timing, std::size(timing), L"sorted in %.0f ms · on screen %.0f ms", ms(done - start),
                      ms(clock::now() - start));
        self->TimingText().Text(timing);
        self->Log(L"sort\titems=%zu\tsort_ms=%.1f\ttotal_ms=%.1f\n", sorted->size(), ms(done - start),
                  ms(clock::now() - start));
    }

    void MainWindow::SetSort(core::SortKey key)
    {
        if (m_sort.key == key) m_sort.ascending = !m_sort.ascending;
        else
        {
            m_sort.key = key;
            // Newest / largest first is what people want when they switch to these columns.
            m_sort.ascending = key == core::SortKey::Name || key == core::SortKey::Type;
        }
        UpdateSortArrows();
        ResortAsync();
    }

    void MainWindow::UpdateSortArrows()
    {
        auto const& text = Application::Current().Resources().Lookup(box_value(L"DoraTextBrush")).as<Media::Brush>();
        auto const& muted = Application::Current().Resources().Lookup(box_value(L"DoraFaintBrush")).as<Media::Brush>();
        const wchar_t* glyph = m_sort.ascending ? L"\uE70E" : L"\uE70D"; // ChevronUp / ChevronDown
        const std::pair<FontIcon, core::SortKey> arrows[]{
            { NameArrow(), core::SortKey::Name },
            { ModifiedArrow(), core::SortKey::Modified },
            { SizeArrow(), core::SortKey::Size },
        };
        const std::pair<Button, core::SortKey> headers[]{
            { NameHeader(), core::SortKey::Name },
            { ModifiedHeader(), core::SortKey::Modified },
            { SizeHeader(), core::SortKey::Size },
        };
        for (auto const& [arrow, key] : arrows)
        {
            arrow.Visibility(key == m_sort.key ? Visibility::Visible : Visibility::Collapsed);
            arrow.Glyph(glyph);
        }
        for (auto const& [header, key] : headers) header.Foreground(key == m_sort.key ? text : muted);
    }

    void MainWindow::UpdateHeader()
    {
        BackButton().IsEnabled(!m_back.empty());
        ForwardButton().IsEnabled(!m_forward.empty());

        // Split into (label, path) segments. "D:\Projects\harbor" -> D:, Projects, harbor.
        std::vector<std::pair<std::wstring, std::wstring>> segments;
        std::wstring prefix;
        std::size_t pos = 0;
        if (m_path.starts_with(L"\\\\"))
        {
            const auto server_end = m_path.find(L'\\', 2);
            const auto share_end = server_end == std::wstring::npos ? std::wstring::npos : m_path.find(L'\\', server_end + 1);
            prefix = m_path.substr(0, share_end);
            segments.emplace_back(prefix.substr(2), prefix);
            pos = share_end == std::wstring::npos ? m_path.size() : share_end + 1;
        }
        else if (m_path.size() >= 2 && m_path[1] == L':')
        {
            prefix = m_path.substr(0, 2) + L"\\";
            segments.emplace_back(m_path.substr(0, 2), prefix);
            pos = 3;
        }
        while (pos < m_path.size())
        {
            auto next = m_path.find(L'\\', pos);
            if (next == std::wstring::npos) next = m_path.size();
            const auto part = m_path.substr(pos, next - pos);
            if (!part.empty()) segments.emplace_back(part, m_path.substr(0, next));
            pos = next + 1;
        }
        if (segments.empty()) segments.emplace_back(m_path, m_path);

        TabTitle().Text(segments.back().first);
        Title(segments.back().first + L" - Dora");

        auto crumbs = Breadcrumb().Children();
        crumbs.Clear();
        auto faint = Application::Current().Resources().Lookup(box_value(L"DoraFaintBrush")).as<Media::Brush>();
        auto divider = Application::Current().Resources().Lookup(box_value(L"DoraDividerBrush")).as<Media::Brush>();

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
            button.Style(Application::Current().Resources().Lookup(box_value(L"DoraQuietButton")).as<Style>());
            button.Foreground(faint);
            button.Padding(ThicknessHelper::FromLengths(6, 0, 6, 0));
            button.Content(label);
            const std::wstring target = segments[i].second;
            button.Click([this, target](auto&&, auto&&) { Navigate(target); });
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
        heading.Tapped([this](auto&&, auto&&) { ShowPathBox(); });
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
        std::uint64_t bytes = 0;
        for (auto const& range : FileList().SelectedRanges())
        {
            for (auto i = range.FirstIndex(); i <= range.LastIndex(); ++i)
            {
                if (auto e = m_source->EntryAt(static_cast<std::uint32_t>(i)))
                {
                    ++selected;
                    bytes += e->size;
                }
            }
        }
        SelectionText().Text(selected ? group_digits(selected) + L" selected · " + core::format_size(bytes) : L"");
    }

    void MainWindow::ShowMessage(std::wstring const& text)
    {
        ListMessage().Text(text);
        ListMessage().Visibility(text.empty() ? Visibility::Collapsed : Visibility::Visible);
    }

    void MainWindow::OpenSelected()
    {
        std::vector<core::FileEntry const*> picked;
        for (auto const& range : FileList().SelectedRanges())
        {
            for (auto i = range.FirstIndex(); i <= range.LastIndex() && picked.size() < 16; ++i)
            {
                if (auto e = m_source->EntryAt(static_cast<std::uint32_t>(i))) picked.push_back(e);
            }
        }
        if (picked.empty()) return;

        if (picked.size() == 1 && picked.front()->is_directory())
        {
            Navigate(join(m_path, picked.front()->name));
            return;
        }
        for (auto const* e : picked)
        {
            if (e->is_directory()) continue;
            const std::wstring full = join(m_path, e->name);
            SHELLEXECUTEINFOW info{ sizeof(info) };
            info.fMask = SEE_MASK_ASYNCOK | SEE_MASK_FLAG_NO_UI;
            info.lpVerb = nullptr; // default verb
            info.lpFile = full.c_str();
            info.nShow = SW_SHOWNORMAL;
            ::ShellExecuteExW(&info);
        }
    }

    void MainWindow::GoUp()
    {
        const auto parent = parent_of(m_path);
        if (parent != m_path) Navigate(parent);
    }

    void MainWindow::ShowPathBox()
    {
        Breadcrumb().Visibility(Visibility::Collapsed);
        PathBox().Visibility(Visibility::Visible);
        PathBox().Text(m_path);
        PathBox().SelectAll();
        PathBox().Focus(FocusState::Programmatic);
    }

    void MainWindow::HidePathBox()
    {
        PathBox().Visibility(Visibility::Collapsed);
        Breadcrumb().Visibility(Visibility::Visible);
    }

    void MainWindow::Log(wchar_t const* format, ...)
    {
        if (!m_log) return;
        va_list args;
        va_start(args, format);
        std::vfwprintf(m_log, format, args);
        va_end(args);
        std::fflush(m_log);
    }

    // ---- event handlers -------------------------------------------------------------------

    void MainWindow::OnBackClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_back.empty()) return;
        m_forward.push_back(m_path);
        auto target = m_back.back();
        m_back.pop_back();
        Navigate(std::move(target), false);
    }

    void MainWindow::OnForwardClick(IInspectable const&, RoutedEventArgs const&)
    {
        if (m_forward.empty()) return;
        m_back.push_back(m_path);
        auto target = m_forward.back();
        m_forward.pop_back();
        Navigate(std::move(target), false);
    }

    void MainWindow::OnNameHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Name); }
    void MainWindow::OnModifiedHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Modified); }
    void MainWindow::OnSizeHeaderClick(IInspectable const&, RoutedEventArgs const&) { SetSort(core::SortKey::Size); }

    void MainWindow::OnFileListDoubleTapped(IInspectable const&, DoubleTappedRoutedEventArgs const&) { OpenSelected(); }

    void MainWindow::OnFileListKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        switch (args.Key())
        {
        case Windows::System::VirtualKey::Enter:
            OpenSelected();
            args.Handled(true);
            break;
        case Windows::System::VirtualKey::Back: // Backspace goes up a folder (decided in docs/MVP.md)
            GoUp();
            args.Handled(true);
            break;
        default: break;
        }
    }

    void MainWindow::OnFileListSelectionChanged(IInspectable const&, SelectionChangedEventArgs const&) { UpdateCounts(); }

    void MainWindow::OnPathBoxKeyDown(IInspectable const&, KeyRoutedEventArgs const& args)
    {
        if (args.Key() == Windows::System::VirtualKey::Escape)
        {
            HidePathBox();
            FileList().Focus(FocusState::Programmatic);
            args.Handled(true);
            return;
        }
        if (args.Key() != Windows::System::VirtualKey::Enter) return;
        args.Handled(true);

        std::wstring typed{ PathBox().Text() };
        // Trim whitespace and surrounding quotes, as pasted from "Copy as path".
        while (!typed.empty() && (typed.back() == L' ' || typed.back() == L'"')) typed.pop_back();
        while (!typed.empty() && (typed.front() == L' ' || typed.front() == L'"')) typed.erase(0, 1);
        wchar_t expanded[32768];
        if (::ExpandEnvironmentStringsW(typed.c_str(), expanded, static_cast<DWORD>(std::size(expanded)))) typed = expanded;

        const DWORD attributes = ::GetFileAttributesW(core::to_extended_length_path(typed).c_str());
        if (attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY))
        {
            Navigate(typed);
            FileList().Focus(FocusState::Programmatic);
        }
        else
        {
            ::MessageBeep(MB_ICONWARNING);
        }
    }

    void MainWindow::OnPathBoxLostFocus(IInspectable const&, RoutedEventArgs const&) { HidePathBox(); }

    void MainWindow::OnBackAccelerator(KeyboardAccelerator const&, KeyboardAcceleratorInvokedEventArgs const& args)
    {
        OnBackClick(nullptr, nullptr);
        args.Handled(true);
    }

    void MainWindow::OnForwardAccelerator(KeyboardAccelerator const&, KeyboardAcceleratorInvokedEventArgs const& args)
    {
        OnForwardClick(nullptr, nullptr);
        args.Handled(true);
    }

    void MainWindow::OnUpAccelerator(KeyboardAccelerator const&, KeyboardAcceleratorInvokedEventArgs const& args)
    {
        GoUp();
        args.Handled(true);
    }

    void MainWindow::OnRefreshAccelerator(KeyboardAccelerator const&, KeyboardAcceleratorInvokedEventArgs const& args)
    {
        Navigate(m_path, false);
        args.Handled(true);
    }

    void MainWindow::OnEditPathAccelerator(KeyboardAccelerator const&, KeyboardAcceleratorInvokedEventArgs const& args)
    {
        ShowPathBox();
        args.Handled(true);
    }
}
