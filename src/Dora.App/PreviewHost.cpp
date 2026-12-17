#include "pch.h"
#include "PreviewHost.h"

#include <commctrl.h>
#include <shlwapi.h>
#include <shobjidl.h>

#include <deque>
#include <map>
#include <thread>

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "comctl32.lib")

using winrt::com_ptr;

namespace dora::app
{
    namespace
    {
        constexpr wchar_t host_class[] = L"DoraPreviewHost";
        constexpr wchar_t preview_handler_id[] = L"{8895b1c6-b41f-4c1c-a562-0d564250836f}";

        LRESULT CALLBACK host_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam)
        {
            // A click in the preview activates it (so it can take the keyboard: arrows, Page Down).
            // Refusing activation would hand it to whatever window is next, often another app.
            if (message == WM_MOUSEACTIVATE) return MA_ACTIVATE;
            if (message == WM_ERASEBKGND)
            {
                RECT client{};
                ::GetClientRect(window, &client);
                const auto color = static_cast<COLORREF>(::GetWindowLongPtrW(window, GWLP_USERDATA));
                HBRUSH brush = ::CreateSolidBrush(color);
                ::FillRect(reinterpret_cast<HDC>(wparam), &client, brush);
                ::DeleteObject(brush);
                return 1;
            }
            return ::DefWindowProcW(window, message, wparam, lparam);
        }

        void register_class()
        {
            static const bool registered = [] {
                WNDCLASSEXW wc{ sizeof(wc) };
                wc.lpfnWndProc = host_proc;
                wc.hInstance = ::GetModuleHandleW(nullptr);
                wc.lpszClassName = host_class;
                wc.hCursor = ::LoadCursorW(nullptr, IDC_ARROW);
                return ::RegisterClassExW(&wc) != 0;
            }();
            (void)registered;
        }

        std::wstring extension_of(std::wstring_view name)
        {
            const auto dot = name.find_last_of(L'.');
            const auto slash = name.find_last_of(L'\\');
            if (dot == std::wstring_view::npos || (slash != std::wstring_view::npos && dot < slash)) return {};
            return std::wstring{ name.substr(dot) };
        }

        // The preview handler registered for a file type, if any.
        std::optional<CLSID> handler_for(std::wstring const& extension)
        {
            if (extension.empty()) return std::nullopt;
            wchar_t text[64]{};
            DWORD length = ARRAYSIZE(text);
            if (FAILED(::AssocQueryStringW(ASSOCF_INIT_DEFAULTTOSTAR | ASSOCF_NOTRUNCATE, ASSOCSTR_SHELLEXTENSION, extension.c_str(),
                                           preview_handler_id, text, &length)))
                return std::nullopt;
            CLSID clsid{};
            if (FAILED(::CLSIDFromString(text, &clsid))) return std::nullopt;
            return clsid;
        }
    }

    // The preview thread: creates, sizes and unloads handlers. Commands are queued; only the
    // newest Load matters, so quick selection changes do not line up previews.
    struct PreviewHost::Worker : std::enable_shared_from_this<Worker>
    {
        enum class Kind { Load, Resize, Unload, Quit };
        struct Command
        {
            Kind kind;
            std::wstring path;
            std::uint64_t generation = 0;
            COLORREF background = 0, text = 0;
        };

        HWND window = nullptr;
        std::function<void(std::uint64_t, bool)> shown;
        std::mutex mutex;
        std::deque<Command> queue;
        RECT size{}; // the host window's client size (guarded by mutex)
        HANDLE wake = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
        HANDLE finished = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);

        ~Worker()
        {
            ::CloseHandle(wake);
            ::CloseHandle(finished);
        }

        void post(Command command)
        {
            {
                std::scoped_lock lock{ mutex };
                if (command.kind == Kind::Load || command.kind == Kind::Unload)
                {
                    std::erase_if(queue, [](Command const& c) { return c.kind == Kind::Load || c.kind == Kind::Unload; });
                }
                else if (command.kind == Kind::Resize)
                {
                    std::erase_if(queue, [](Command const& c) { return c.kind == Kind::Resize; });
                }
                queue.push_back(std::move(command));
            }
            ::SetEvent(wake);
        }

        void set_size(LONG width, LONG height)
        {
            std::scoped_lock lock{ mutex };
            size = RECT{ 0, 0, width, height };
        }

        void start()
        {
            std::thread([self = shared_from_this()] { self->run(); }).detach();
        }

        void run()
        {
            if (FAILED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
            {
                ::SetEvent(finished);
                return;
            }
            com_ptr<IPreviewHandler> current;
            bool quit = false;
            while (!quit)
            {
                ::MsgWaitForMultipleObjectsEx(1, &wake, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
                MSG msg{};
                while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                {
                    ::TranslateMessage(&msg);
                    ::DispatchMessageW(&msg);
                }
                std::deque<Command> work;
                RECT rect{};
                {
                    std::scoped_lock lock{ mutex };
                    work.swap(queue);
                    rect = size;
                }
                for (auto& command : work)
                {
                    switch (command.kind)
                    {
                    case Kind::Quit:
                        quit = true;
                        [[fallthrough]];
                    case Kind::Unload:
                        if (current) current->Unload();
                        current = nullptr;
                        break;
                    case Kind::Resize:
                        if (current) current->SetRect(&rect);
                        break;
                    case Kind::Load:
                    {
                        if (current) current->Unload();
                        current = load(command, rect);
                        if (shown) shown(command.generation, current != nullptr);
                        break;
                    }
                    }
                    if (quit) break;
                }
            }
            current = nullptr;
            ::CoUninitialize();
            ::SetEvent(finished);
        }

        com_ptr<IPreviewHandler> load(Command const& command, RECT const& rect)
        {
            const auto clsid = handler_for(extension_of(command.path));
            if (!clsid) return nullptr;
            com_ptr<IPreviewHandler> handler;
            // Out of process only (prevhost.exe): a crash there leaves Dora running.
            if (FAILED(::CoCreateInstance(*clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(handler.put())))) return nullptr;

            bool initialised = false;
            if (auto with_file = handler.try_as<IInitializeWithFile>())
                initialised = SUCCEEDED(with_file->Initialize(command.path.c_str(), STGM_READ));
            if (!initialised)
            {
                if (auto with_item = handler.try_as<IInitializeWithItem>())
                {
                    com_ptr<IShellItem> item;
                    if (SUCCEEDED(::SHCreateItemFromParsingName(command.path.c_str(), nullptr, IID_PPV_ARGS(item.put()))))
                        initialised = SUCCEEDED(with_item->Initialize(item.get(), STGM_READ));
                }
            }
            if (!initialised)
            {
                if (auto with_stream = handler.try_as<IInitializeWithStream>())
                {
                    com_ptr<IStream> stream;
                    if (SUCCEEDED(::SHCreateStreamOnFileEx(command.path.c_str(), STGM_READ | STGM_SHARE_DENY_NONE, 0, FALSE, nullptr,
                                                           stream.put())))
                        initialised = SUCCEEDED(with_stream->Initialize(stream.get(), STGM_READ));
                }
            }
            if (!initialised) return nullptr;

            if (auto visuals = handler.try_as<IPreviewHandlerVisuals>())
            {
                visuals->SetBackgroundColor(command.background);
                visuals->SetTextColor(command.text);
            }
            if (FAILED(handler->SetWindow(window, &rect)) || FAILED(handler->DoPreview()))
            {
                handler->Unload();
                return nullptr;
            }
            handler->SetRect(&rect); // some handlers only lay out on SetRect
            return handler;
        }
    };

    PreviewHost::PreviewHost(HWND parent, std::function<void(std::uint64_t, bool)> shown)
    {
        register_class();
        // An owned popup, not a child window: WinUI takes all mouse input over its own window,
        // child windows included, so a child preview could never be clicked or scrolled. The popup
        // stays above Dora, follows it (FollowParent), and Dora's frame keeps its active look
        // while the preview has the keyboard.
        m_parent = parent;
        m_window = ::CreateWindowExW(WS_EX_TOOLWINDOW, host_class, L"", WS_POPUP | WS_CLIPCHILDREN, 0, 0, 0, 0, parent,
                                     nullptr, ::GetModuleHandleW(nullptr), nullptr);
        ::SetWindowSubclass(parent, &PreviewHost::FollowParent, reinterpret_cast<UINT_PTR>(this), reinterpret_cast<DWORD_PTR>(this));
        m_worker = std::make_shared<Worker>();
        m_worker->window = m_window;
        m_worker->shown = std::move(shown);
        m_worker->start();
    }

    PreviewHost::~PreviewHost()
    {
        m_worker->post({ Worker::Kind::Quit });
        // A handler stuck in a call keeps its thread; it is left behind rather than waited for.
        ::RemoveWindowSubclass(m_parent, &PreviewHost::FollowParent, reinterpret_cast<UINT_PTR>(this));
        ::WaitForSingleObject(m_worker->finished, 1500);
        if (m_window) ::DestroyWindow(m_window);
    }

    bool PreviewHost::CanPreview(std::wstring_view name)
    {
        static std::map<std::wstring, bool> known; // UI thread only
        auto extension = extension_of(name);
        if (extension.empty()) return false;
        ::CharLowerBuffW(extension.data(), static_cast<DWORD>(extension.size()));
        if (auto it = known.find(extension); it != known.end()) return it->second;
        const bool can = handler_for(extension).has_value();
        known.emplace(std::move(extension), can);
        return can;
    }

    std::uint64_t PreviewHost::Show(std::wstring path, RECT bounds, COLORREF background, COLORREF text, int corner)
    {
        static std::uint64_t next = 0;
        m_generation = ++next;
        m_revealed = 0;
        m_corner = corner;
        ::ShowWindow(m_window, SW_HIDE);
        ::SetWindowLongPtrW(m_window, GWLP_USERDATA, static_cast<LONG_PTR>(background));
        m_bounds = RECT{};
        Move(bounds);
        m_worker->post({ Worker::Kind::Load, std::move(path), m_generation, background, text });
        return m_generation;
    }

    void PreviewHost::Reveal(std::uint64_t generation)
    {
        if (generation != m_generation) return;
        m_revealed = generation;
        Place();
    }

    void PreviewHost::Move(RECT bounds)
    {
        if (::EqualRect(&bounds, &m_bounds)) return;
        const bool resized = bounds.right - bounds.left != m_bounds.right - m_bounds.left ||
                             bounds.bottom - bounds.top != m_bounds.bottom - m_bounds.top;
        m_bounds = bounds;
        const LONG width = std::max<LONG>(0, bounds.right - bounds.left);
        const LONG height = std::max<LONG>(0, bounds.bottom - bounds.top);
        if (resized)
        {
            // Rounded like the preview block it covers.
            HRGN region = m_corner > 0 ? ::CreateRoundRectRgn(0, 0, width + 1, height + 1, m_corner * 2, m_corner * 2) : nullptr;
            ::SetWindowRgn(m_window, region, FALSE); // the window owns the region now
        }
        m_worker->set_size(width, height);
        Place();
        if (resized && m_generation) m_worker->post({ Worker::Kind::Resize });
    }

    bool PreviewHost::ForwardWheel(int delta, bool horizontal)
    {
        if (!m_generation || m_revealed != m_generation || m_hidden) return false;
        POINT cursor{};
        if (!::GetCursorPos(&cursor)) return false;
        HWND target = ::WindowFromPoint(cursor);
        if (!target || !::IsChild(m_window, target)) return false;
        WPARAM keys = 0;
        if (::GetKeyState(VK_CONTROL) < 0) keys |= MK_CONTROL;
        if (::GetKeyState(VK_SHIFT) < 0) keys |= MK_SHIFT;
        ::PostMessageW(target, horizontal ? WM_MOUSEHWHEEL : WM_MOUSEWHEEL,
                       MAKEWPARAM(keys, static_cast<WORD>(static_cast<short>(delta))), MAKELPARAM(cursor.x, cursor.y));
        return true;
    }

    void PreviewHost::SetHidden(bool hidden)
    {
        if (hidden == m_hidden) return;
        m_hidden = hidden;
        Place();
    }

    void PreviewHost::Clear()
    {
        if (!m_generation) return;
        m_generation = 0;
        m_revealed = 0;
        ::ShowWindow(m_window, SW_HIDE);
        m_worker->post({ Worker::Kind::Unload });
    }

    void PreviewHost::Place()
    {
        const bool visible = m_generation && m_revealed == m_generation && !m_hidden && m_bounds.right > m_bounds.left &&
                             m_bounds.bottom > m_bounds.top && !::IsIconic(m_parent);
        // At the preview block's place on screen (bounds are in the parent's client pixels).
        POINT origin{ m_bounds.left, m_bounds.top };
        ::ClientToScreen(m_parent, &origin);
        ::SetWindowPos(m_window, nullptr, origin.x, origin.y, m_bounds.right - m_bounds.left, m_bounds.bottom - m_bounds.top,
                       SWP_NOACTIVATE | SWP_NOZORDER | SWP_NOOWNERZORDER | (visible ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    }

    LRESULT CALLBACK PreviewHost::FollowParent(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR, DWORD_PTR data)
    {
        // The window moved or was resized: the preview moves with it at once (the panel's own
        // layout changes come through Move).
        auto* self = reinterpret_cast<PreviewHost*>(data);
        if (message == WM_WINDOWPOSCHANGED || message == WM_SIZE)
        {
            if (self->m_generation) self->Place();
        }
        else if (message == WM_NCACTIVATE && !wparam && reinterpret_cast<HWND>(lparam) == self->m_window)
        {
            return ::DefSubclassProc(window, message, TRUE, lparam); // focus went into the preview: still "active"
        }
        return ::DefSubclassProc(window, message, wparam, lparam);
    }
}
