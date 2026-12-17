#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

namespace dora::app
{
    // Shows a file with Windows' own preview handler (PDF, Word, Excel, fonts...), as Explorer's
    // preview pane does, in a borderless popup laid over the details panel's preview area.
    //
    // Reliability: handlers are created out of process only (in Windows' prevhost.exe), so one
    // that crashes cannot take Dora down; and they are driven from a thread of their own, so one
    // that hangs cannot freeze the window. A handler that cannot run out of process is not used
    // (the panel shows the thumbnail instead).
    //
    // Used from the UI thread; `shown` is called on the preview thread.
    class PreviewHost
    {
    public:
        // shown(generation, ok): a Show finished; ok = the preview is up.
        PreviewHost(HWND parent, std::function<void(std::uint64_t, bool)> shown);
        ~PreviewHost();
        PreviewHost(PreviewHost const&) = delete;
        PreviewHost& operator=(PreviewHost const&) = delete;

        // A preview handler is registered for this file's type.
        static bool CanPreview(std::wstring_view name);

        // Starts previewing `path` in `bounds` (parent client pixels), hidden until it is ready
        // (Reveal). Returns its generation; `shown` reports for it.
        std::uint64_t Show(std::wstring path, RECT bounds, COLORREF background, COLORREF text, int corner);
        void Reveal(std::uint64_t generation); // after `shown` said ok: make it visible
        void Move(RECT bounds);                // follow the preview area
        void SetHidden(bool hidden);           // e.g. while a menu or dialog is over it
        // The mouse wheel over the preview reaches Dora's own window (the handler's windows share
        // its input), so Dora hands it on to the preview window under the pointer. False when
        // the pointer is not over a shown preview.
        bool ForwardWheel(int delta, bool horizontal);
        void Clear();                          // stop previewing
        bool Active() const { return m_generation != 0; }

    private:
        struct Worker;
        void Place();
        static LRESULT CALLBACK FollowParent(HWND window, UINT message, WPARAM wparam, LPARAM lparam, UINT_PTR id, DWORD_PTR data);
        HWND m_parent = nullptr;
        HWND m_window = nullptr;
        std::shared_ptr<Worker> m_worker;
        std::uint64_t m_generation = 0; // the preview being shown or loaded (0: none)
        std::uint64_t m_revealed = 0;
        RECT m_bounds{};
        bool m_hidden = false;
        int m_corner = 0;
    };
}
