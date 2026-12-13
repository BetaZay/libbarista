// SPDX-License-Identifier: GPL-2.0-only

// Linux only. Run a private software loopback with no reader or radio.
#include <barista/barista.hpp>
#include <barista/engine.hpp>

#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <unistd.h>

namespace
{
    int Loopback(const std::string& endpoint)
    {
        using namespace std::chrono_literals;
        barista::Engine engine;
        std::string error;
        if (!engine.start(endpoint, error))
        {
            std::fprintf(stderr, "%s\n", error.c_str());
            return 1;
        }

        barista::GamePad pad;
        if (pad.Open(endpoint.c_str()) != BARISTA_OK) return 2;
        std::array<uint8_t, 128> report{};
        report[2] = 0x80;
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (std::chrono::steady_clock::now() < deadline)
        {
            if (engine.connected()) engine.submit_input(report);
            barista_input input{};
            if (pad.ReadInput(input) == BARISTA_OK && input.buttons == 0x8000)
            {
                std::puts("Loopback received the simulated GamePad report.");
                return 0;
            }
            std::this_thread::sleep_for(10ms);
        }
        return 3;
    }
}

int main()
{
    char directory[] = "/tmp/libbarista-loopback-XXXXXX";
    if (!::mkdtemp(directory)) return 1;
    const int status = Loopback(std::string(directory) + "/media.sock");
    ::rmdir(directory);
    return status;
}
