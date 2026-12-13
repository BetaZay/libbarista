// SPDX-License-Identifier: GPL-2.0-only

#include <barista/barista.hpp>
#include <chrono>
#include <cstdio>
#include <string_view>
#include <thread>
#include <vector>

int main(int argc, char** argv)
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    if (argc == 2 && std::string_view(argv[1]) == "--version")
    {
        std::printf("libbarista ABI %u\n", unsigned(barista_abi_version()));
        return barista_abi_version() == BARISTA_ABI_VERSION ? 0 : 1;
    }
    barista::GamePad pad;
    const auto status = pad.Open(argc > 1 ? argv[1] : nullptr);
    if (status != BARISTA_OK)
    {
        std::fprintf(stderr, "%s\n", barista_status_string(status));
        return 1;
    }
    const auto deadline = Clock::now() + 5s;
    while (!pad.Connected() && Clock::now() < deadline)
        std::this_thread::sleep_for(10ms);
    if (!pad.Connected())
    {
        std::fprintf(stderr, "Barista did not connect within five seconds.\n");
        return 2;
    }

    // Generate a test pattern locally. Reuse the same RGB storage after each submission.
    constexpr unsigned width = 854, height = 480;
    std::vector<uint8_t> rgb(width * height * 3);
    const barista_video_frame frame{BARISTA_RGB24, width, height, rgb.data(), rgb.size(), 0};
    for (unsigned n = 0; n < 180; ++n)
    {
        const auto next = Clock::now() + 16667us;
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
            {
                auto* p = rgb.data() + (y * width + x) * 3;
                p[0] = static_cast<uint8_t>(x * 255 / width);
                p[1] = static_cast<uint8_t>(y * 255 / height);
                p[2] = (x + 6 * n) % width < 40 ? 255 : 64;
            }
        const auto result = pad.SubmitVideo(frame);
        if (result < 0 && result != BARISTA_BUSY)
        {
            std::fprintf(stderr, "%s\n", barista_status_string(result));
            return 3;
        }
        std::this_thread::sleep_until(next);
    }
    barista_stats stats{};
    pad.Stats(stats);
    std::printf("%llu frames sent, %llu replaced\n",
                static_cast<unsigned long long>(stats.frames_sent),
                static_cast<unsigned long long>(stats.frames_replaced));
    return stats.frames_sent ? 0 : 4;
}
