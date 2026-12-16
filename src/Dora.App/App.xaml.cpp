#include "pch.h"
#include "App.xaml.h"
#include "MainWindow.xaml.h"
#include "Diagnostics.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml;

namespace winrt::Dora::implementation
{
    App::App()
    {
        ::dora::app::diag::Install();
        // XAML ends the process with a fail-fast after this, which no exception filter sees:
        // write the crash dump here.
        UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e) {
            ::dora::app::diag::WriteDump(std::wstring{ e.Message() });
        });
#if defined _DEBUG && !defined DISABLE_XAML_GENERATED_BREAK_ON_UNHANDLED_EXCEPTION
        UnhandledException([](IInspectable const&, UnhandledExceptionEventArgs const& e) {
            if (IsDebuggerPresent())
            {
                [[maybe_unused]] auto message = e.Message();
                __debugbreak();
            }
        });
#endif
    }

    void App::OnLaunched(LaunchActivatedEventArgs const&)
    {
        m_window = make<MainWindow>();
        m_window.Activate();
        get_self<MainWindow>(m_window.as<winrt::Dora::MainWindow>())->ShowRestored(); // maximized again if it was
        ::dora::app::diag::Reinstall(); // after XAML has set up its own handlers
    }
}
