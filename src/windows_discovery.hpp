#pragma once

#include <array>
#include <atomic>
#include <cstdint>

namespace barista::detail::windows
{
struct Endpoint
{
    std::uint16_t port{};
    std::array<std::uint8_t, 32> key{};
};

bool discover(Endpoint& endpoint, const std::atomic_bool& stopping);
}
