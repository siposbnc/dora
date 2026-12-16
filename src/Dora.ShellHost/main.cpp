// Dora.ShellHost.exe: makes thumbnails for Dora in a separate process.
//
// Thumbnail providers are third-party code (codecs, CAD viewers, PDF readers...) loaded into
// whichever process asks for a thumbnail. A buggy one crashing or hanging here costs one
// thumbnail; Dora notices (broken pipe / timeout), restarts this host and carries on.
//
// Reads requests from stdin and answers on stdout; see protocol.h. Exits when stdin closes.

#include "protocol.h"

#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <vector>

using namespace dora::shellhost;

namespace
{
    bool read_exact(HANDLE h, void* buffer, DWORD size)
    {
        auto* p = static_cast<std::uint8_t*>(buffer);
        while (size > 0)
        {
            DWORD got = 0;
            if (!::ReadFile(h, p, size, &got, nullptr) || got == 0) return false;
            p += got;
            size -= got;
        }
        return true;
    }

    bool write_exact(HANDLE h, void const* buffer, DWORD size)
    {
        auto const* p = static_cast<std::uint8_t const*>(buffer);
        while (size > 0)
        {
            DWORD put = 0;
            if (!::WriteFile(h, p, size, &put, nullptr) || put == 0) return false;
            p += put;
            size -= put;
        }
        return true;
    }

    // The thumbnail (or, for files without one, the icon) as premultiplied top-down BGRA.
    HRESULT make_thumbnail(wchar_t const* path, std::uint32_t size, std::vector<std::uint8_t>& pixels, std::uint32_t& width,
                           std::uint32_t& height)
    {
        IShellItemImageFactory* factory = nullptr;
        HRESULT hr = ::SHCreateItemFromParsingName(path, nullptr, IID_PPV_ARGS(&factory));
        if (FAILED(hr)) return hr;
        HBITMAP bitmap = nullptr;
        const SIZE wanted{ static_cast<LONG>(size), static_cast<LONG>(size) };
        hr = factory->GetImage(wanted, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &bitmap);
        factory->Release();
        if (FAILED(hr)) return hr;

        BITMAP info{};
        ::GetObjectW(bitmap, sizeof(info), &info);
        width = static_cast<std::uint32_t>(info.bmWidth);
        height = static_cast<std::uint32_t>(info.bmHeight);
        if (width == 0 || height == 0 || width > 4096 || height > 4096)
        {
            ::DeleteObject(bitmap);
            return E_UNEXPECTED;
        }
        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(bmi.bmiHeader);
        bmi.bmiHeader.biWidth = static_cast<LONG>(width);
        bmi.bmiHeader.biHeight = -static_cast<LONG>(height); // top-down
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        pixels.resize(static_cast<std::size_t>(width) * height * 4);
        HDC dc = ::GetDC(nullptr);
        const int lines = ::GetDIBits(dc, bitmap, 0, height, pixels.data(), &bmi, DIB_RGB_COLORS);
        ::ReleaseDC(nullptr, dc);
        ::DeleteObject(bitmap);
        if (lines != static_cast<int>(height)) return E_FAIL;

        // Photos usually come without alpha (all 0): make them opaque. Images with alpha come
        // straight (not premultiplied) from the shell; premultiply for the XAML bitmap.
        bool any_alpha = false;
        for (std::size_t i = 3; i < pixels.size(); i += 4)
        {
            if (pixels[i] != 0)
            {
                any_alpha = true;
                break;
            }
        }
        for (std::size_t i = 0; i < pixels.size(); i += 4)
        {
            if (!any_alpha)
            {
                pixels[i + 3] = 255;
                continue;
            }
            const unsigned a = pixels[i + 3];
            pixels[i + 0] = static_cast<std::uint8_t>(pixels[i + 0] * a / 255);
            pixels[i + 1] = static_cast<std::uint8_t>(pixels[i + 1] * a / 255);
            pixels[i + 2] = static_cast<std::uint8_t>(pixels[i + 2] * a / 255);
        }
        return S_OK;
    }
}

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    // Never show error dialogs for a provider that misbehaves; just die and be restarted.
    ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    if (FAILED(::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return 1;

    HANDLE in = ::GetStdHandle(STD_INPUT_HANDLE);
    HANDLE out = ::GetStdHandle(STD_OUTPUT_HANDLE);
    std::vector<wchar_t> path;
    std::vector<std::uint8_t> pixels;
    for (;;)
    {
        ThumbRequest request{};
        if (!read_exact(in, &request, sizeof(request))) break;
        if (request.path_chars == 0 || request.path_chars > max_path_chars) break;
        path.assign(request.path_chars + 1, L'\0');
        if (!read_exact(in, path.data(), request.path_chars * sizeof(wchar_t))) break;

        ThumbReply reply{ request.id, 0, 0, 0 };
        const std::uint32_t size = request.size == 0 || request.size > max_size ? 256 : request.size;
        reply.status = make_thumbnail(path.data(), size, pixels, reply.width, reply.height);
        if (FAILED(reply.status)) reply.width = reply.height = 0;
        if (!write_exact(out, &reply, sizeof(reply))) break;
        if (SUCCEEDED(reply.status) && !write_exact(out, pixels.data(), static_cast<DWORD>(pixels.size()))) break;
    }
    ::CoUninitialize();
    return 0;
}
