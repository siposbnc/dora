#pragma once

#include "MainWindow.g.h"
#include "FileItem.h"
#include "FileListSource.h"

#include "dora/core/sort.h"

#include <cstdio>

namespace winrt::Dora::implementation
{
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
        void OnPathBoxKeyDown(IInspectable const&, Microsoft::UI::Xaml::Input::KeyRoutedEventArgs const&);
        void OnPathBoxLostFocus(IInspectable const&, Microsoft::UI::Xaml::RoutedEventArgs const&);
        void OnBackAccelerator(Microsoft::UI::Xaml::Input::KeyboardAccelerator const&, Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs const&);
        void OnForwardAccelerator(Microsoft::UI::Xaml::Input::KeyboardAccelerator const&, Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs const&);
        void OnUpAccelerator(Microsoft::UI::Xaml::Input::KeyboardAccelerator const&, Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs const&);
        void OnRefreshAccelerator(Microsoft::UI::Xaml::Input::KeyboardAccelerator const&, Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs const&);
        void OnEditPathAccelerator(Microsoft::UI::Xaml::Input::KeyboardAccelerator const&, Microsoft::UI::Xaml::Input::KeyboardAcceleratorInvokedEventArgs const&);

    private:
        using clock = std::chrono::steady_clock;

        void ConfigureWindow();
        void BuildPlaces();
        fire_and_forget LoadDrivesAsync();

        void Navigate(std::wstring path, bool record_history = true);
        fire_and_forget LoadAsync(std::wstring path, std::uint64_t generation);
        fire_and_forget ResortAsync();
        void ApplySnapshot(::dora::app::EntrySnapshot snapshot, bool complete);
        void SetSort(::dora::core::SortKey key);
        void UpdateSortArrows();
        void UpdateHeader();
        void UpdateCounts();
        void ShowMessage(std::wstring const& text);
        void OpenSelected();
        void GoUp();
        void ShowPathBox();
        void HidePathBox();
        void Log(wchar_t const* format, ...);

        Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher{ nullptr };
        com_ptr<::dora::app::FileListSource> m_source;

        std::wstring m_path;
        std::vector<std::wstring> m_back;
        std::vector<std::wstring> m_forward;
        ::dora::core::SortOrder m_sort{};
        std::stop_source m_loadStop;
        std::uint64_t m_generation = 0;
        clock::time_point m_navigateStart{};
        bool m_firstShown = false;
        bool m_exitAfterLoad = false;
        FILE* m_log = nullptr;
    };
}

namespace winrt::Dora::factory_implementation
{
    struct MainWindow : MainWindowT<MainWindow, implementation::MainWindow>
    {
    };
}
