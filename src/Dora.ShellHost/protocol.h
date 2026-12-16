#pragma once

// Wire format between Dora and Dora.ShellHost.exe (the host's stdin / stdout, binary).
//
//   request:  ThumbRequest, then path_chars wide characters (no terminator)
//   response: ThumbReply, then width * height * 4 bytes of premultiplied BGRA (top-down) when
//             status == 0
//
// One request is answered before the next is read, so the stream needs no framing beyond this.

#include <cstdint>

namespace dora::shellhost
{
    struct ThumbRequest
    {
        std::uint32_t id;
        std::uint32_t size;       // wanted edge length in pixels (the result fits in size x size)
        std::uint32_t path_chars;
    };

    struct ThumbReply
    {
        std::uint32_t id;
        std::int32_t status;      // 0 = ok, else an HRESULT
        std::uint32_t width;
        std::uint32_t height;
    };

    inline constexpr std::uint32_t max_path_chars = 32768;
    inline constexpr std::uint32_t max_size = 1024;
}
