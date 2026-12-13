// SPDX-License-Identifier: GPL-2.0-only

#include "windows_discovery.hpp"

#include <algorithm>
#include <vector>

namespace
{
    std::vector<std::string> calls;
    const std::string success = R"({"ok":true,"result":{"port":4721,"token":")" +
                                std::string(64, 'a') + "\"}}\n";
    std::string first;

    bool reply(std::string_view request, std::string& result, const std::atomic_bool&)
    {
        calls.emplace_back(request);
        result = calls.size() == 1 ? first : success;
        return !result.empty();
    }
}

int main()
{
    using namespace barista::detail::windows;
    const std::string media = "{\"method\":\"GetMediaSession\",\"args\":[]}\n";
    const std::string legacy = "{\"method\":\"GetAppHook\",\"args\":[]}\n";
    Endpoint endpoint;
    std::atomic_bool stopping{};
    first = success;
    if (!discover(endpoint, stopping, reply) || calls != std::vector{media} || endpoint.port != 4721 ||
        !std::ranges::all_of(endpoint.key, [](auto byte) { return byte == 0xaa; })) return 1;

    calls.clear();
    first = R"({"ok":false,"error":"Unknown Windows backend method."})";
    endpoint = {};
    if (!discover(endpoint, stopping, reply) || calls != std::vector{media, legacy} || endpoint.port != 4721) return 2;

    for (const auto* failure : {"", "invalid JSON", R"({"ok":false,"error":"Account denied."})",
                                R"({"ok":true,"result":{"port":0,"token":"invalid"}})"})
    {
        calls.clear();
        first = failure;
        if (discover(endpoint, stopping, reply) || calls != std::vector{media}) return 3;
    }
    stopping = true;
    calls.clear();
    if (discover(endpoint, stopping, reply) || !calls.empty()) return 4;
}
