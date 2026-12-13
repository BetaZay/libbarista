// SPDX-License-Identifier: GPL-2.0-only
// Adapted Barista's pixel conversion tests for libbarista on 2026-12-13. See NOTICE.md.

#include "pixels.hpp"

#include <array>
#include <cstddef>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
    using barista::detail::convert_video;
    using barista::detail::valid_video;
    using std::size_t;
    using std::uint8_t;

    constexpr size_t width = 864;
    constexpr size_t height = 480;
    constexpr size_t u = width * height;
    constexpr size_t v = u + u / 4;

    void check(bool ok, const char* reason)
    {
        if (!ok)
            throw std::runtime_error(reason);
    }

    void reject(barista_video_frame frame)
    {
        check(!valid_video(frame) && convert_video(frame).empty(), "accepted invalid video frame");
    }

    void test_visible_edge()
    {
        // Each visible row ends in red/green. Replicate green into the coded margin.
        constexpr size_t visible = 854;
        constexpr size_t stride = visible * 4 + 17;
        std::vector<uint8_t> rgba((height - 1) * stride + visible * 4, 255);
        std::vector<uint8_t> rgb(visible * height * 3);
        for (size_t y = 0; y < height; ++y)
        {
            for (size_t x = 0; x < visible; ++x)
            {
                auto* p = rgba.data() + y * stride + x * 4;
                auto* q = rgb.data() + (y * visible + x) * 3;
                p[0] = q[0] = x % 2 ? 0 : 255;
                p[1] = q[1] = x % 2 ? 255 : 0;
                p[2] = q[2] = 0;
                p[3] = static_cast<uint8_t>(y);
            }
        }
        barista_video_frame frame{BARISTA_RGBA32, visible, height, rgba.data(), rgba.size(), stride};
        const auto converted = convert_video(frame);
        check(converted.size() == BARISTA_I420_BYTES, "invalid output size");
        check(converted == convert_video({BARISTA_RGB24, visible, height, rgb.data(), rgb.size(), 0}),
              "alpha or row padding affected pixels");
        for (size_t x = 0; x < width; ++x)
            check(converted[x] == (x >= visible || x % 2 ? 144 : 82), "visible luma or replicated edge");
        check(converted[u + 426] == 72 && converted[v + 426] == 137, "last visible chroma pair");
        for (size_t x = visible / 2; x < width / 2; ++x)
            check(converted[u + x] == 54 && converted[v + x] == 34, "replicated chroma");
        --frame.size;
        reject(frame);
    }

    void test_coded_and_scaled()
    {
        // A caller providing all 864 columns owns the last ten, too.
        std::vector<uint8_t> rgb(width * height * 3);
        for (size_t y = 0; y < height; ++y)
            for (size_t x = 854; x < width; ++x)
                rgb[(y * width + x) * 3 + 2] = 255;
        const auto coded = convert_video({BARISTA_RGB24, width, height, rgb.data(), rgb.size(), width * 3});
        check(coded.size() == BARISTA_I420_BYTES && coded[853] == 16 && coded[854] == 41 &&
              coded[u + 427] == 240 && coded[v + 427] == 110, "coded blue edge changed");

        constexpr std::array<uint8_t, 12> pixels{255, 0, 0, 0, 255, 0, 0, 0, 255, 255, 255, 255};
        const auto scaled = convert_video({BARISTA_RGB24, 2, 2, pixels.data(), pixels.size(), 0});
        constexpr size_t center = width * (height / 2) + width / 2;
        check(scaled.size() == BARISTA_I420_BYTES && scaled[center - width - 1] == 82 &&
              scaled[center - width] == 144 && scaled[center - 1] == 41 && scaled[center] == 235,
              "scaled RGB quadrants");
    }

    void test_layout()
    {
        std::vector<uint8_t> yuv(BARISTA_I420_BYTES, 16);
        yuv[u] = 64;
        yuv[v] = 192;
        yuv.back() = 240;
        barista_video_frame frame{BARISTA_I420, width, height, yuv.data(), yuv.size(), 0};
        check(convert_video(frame) == yuv, "I420 plane order or size");
        frame.stride = width;
        check(valid_video(frame), "tight I420 stride rejected");
        frame.stride = width + 1;
        reject(frame);
        reject({BARISTA_I420, 854, height, yuv.data(), yuv.size(), 0});
        reject({BARISTA_I420, width, height, yuv.data(), yuv.size() - 1, 0});
        reject({BARISTA_I420, width, height, yuv.data(), yuv.size() + 1, 0});
        reject({BARISTA_RGB24, 1, 1, nullptr, 3, 0});
        reject({BARISTA_RGB24, 0, 1, yuv.data(), yuv.size(), 0});
        reject({BARISTA_RGB24, 1, 0, yuv.data(), yuv.size(), 0});
        reject({BARISTA_RGB24, 8193, 1, yuv.data(), yuv.size(), 0});
        reject({BARISTA_RGB24, 1, 8193, yuv.data(), yuv.size(), 0});
        reject({BARISTA_RGB24, 2, 2, yuv.data(), yuv.size(), 5});
        reject({BARISTA_RGBA32, 1, 1, yuv.data(), 3, 0});
        reject({BARISTA_RGBA32, 1, 2, yuv.data(), 8, std::numeric_limits<size_t>::max()});
        reject({0, 1, 1, yuv.data(), yuv.size(), 0});
    }
}

int main()
try
{
    test_visible_edge();
    test_coded_and_scaled();
    test_layout();
}
catch (const std::exception& e)
{
    std::cerr << e.what() << '\n';
    return 1;
}
