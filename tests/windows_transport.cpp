// SPDX-License-Identifier: GPL-2.0-only
// Adapted Barista's Windows stream tests for libbarista on 2026-12-13. See NOTICE.md.

// Only service discovery is replaced. Exercise BMH1 over an actual TCP socket.
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>

#include <barista/barista.h>
#include "transport.hpp"
#include "windows_discovery.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <future>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
    using namespace barista::detail;
    using namespace std::chrono_literals;
    using Digest = std::array<std::uint8_t, 32>;
    using Bytes = std::vector<std::uint8_t>;
    constexpr std::size_t maxRecord = 16400;
    windows::Endpoint fixture;

    void require(bool ok, const char* reason)
    {
        if (!ok)
            throw std::runtime_error(reason);
    }

    struct Socket
    {
        SOCKET fd;
        explicit Socket(SOCKET value) : fd(value) { require(fd != INVALID_SOCKET, "fixture socket failed"); }
        Socket(const Socket&) = delete;
        Socket& operator=(const Socket&) = delete;
        ~Socket() { closesocket(fd); }
    };

    void send_all(SOCKET fd, std::span<const std::uint8_t> data)
    {
        while (!data.empty())
        {
            int n = send(fd, reinterpret_cast<const char*>(data.data()), static_cast<int>(data.size()), 0);
            require(n > 0, "fixture write failed");
            data = data.subspan(n);
        }
    }

    void read_all(SOCKET fd, std::span<std::uint8_t> data)
    {
        while (!data.empty())
        {
            int n = recv(fd, reinterpret_cast<char*>(data.data()), static_cast<int>(data.size()), 0);
            require(n > 0, "fixture read failed");
            data = data.subspan(n);
        }
    }

    Digest proof(std::string_view role, const Digest& client, const Digest& server)
    {
        Bytes message(role.begin(), role.end());
        message.insert(message.end(), client.begin(), client.end());
        message.insert(message.end(), server.begin(), server.end());
        Digest result{};
        require(BCryptHash(BCRYPT_HMAC_SHA256_ALG_HANDLE, fixture.key.data(), 32,
                           message.data(), static_cast<ULONG>(message.size()), result.data(), 32) == 0,
                "fixture HMAC failed");
        return result;
    }

    enum class Scenario { Success, BadProof, Rejected, Cancel };

    Socket accept_peer(SOCKET listener)
    {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(listener, &readable);
        timeval limit{3, 0};
        require(select(0, &readable, nullptr, nullptr, &limit) == 1, "client failed to connect");
        return Socket(accept(listener, nullptr, nullptr));
    }

    void handshake(const Socket& peer, Scenario scenario)
    {
        const DWORD timeout = 2500;
        setsockopt(peer.fd, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeout), sizeof(timeout));
        std::array<std::uint8_t, 4> magic{};
        Digest client{}, server{}, supplied{};
        server.fill(0x92);
        read_all(peer.fd, magic);
        require(magic == std::array<std::uint8_t, 4>{'B','M','H','1'}, "handshake magic");
        read_all(peer.fd, client);
        if (scenario == Scenario::Cancel)
            return;
        send_all(peer.fd, server);
        auto host = proof("host", client, server);
        if (scenario == Scenario::BadProof)
            host[31] ^= 1;
        send_all(peer.fd, host);
        if (scenario == Scenario::BadProof)
            return;
        read_all(peer.fd, supplied);
        require(supplied == proof("app", client, server), "incorrect client proof");
        send_all(peer.fd, std::array<std::uint8_t, 1>{std::uint8_t(scenario == Scenario::Success)});
    }

    void session(SOCKET listener, Scenario scenario, auto test)
    {
        std::atomic_bool stopping{false};
        auto pending = std::async(std::launch::async, [&] { return connect_transport("barista://local", stopping); });
        auto peer = accept_peer(listener);
        handshake(peer, scenario);
        if (scenario == Scenario::Cancel)
        {
            stopping = true;
            require(pending.wait_for(1s) == std::future_status::ready && !pending.get(), "handshake cancellation");
            return;
        }
        if (scenario == Scenario::BadProof)
        {
            require(!pending.get(), "invalid server proof accepted");
            return;
        }
        auto connection = pending.get();
        if (scenario == Scenario::Rejected)
        {
            require(!connection, "server rejection ignored");
            return;
        }
        require(connection != nullptr, "handshake failed");
        test(*connection, peer.fd);
    }

    Bytes framed(std::size_t size)
    {
        Bytes bytes(4 + size);
        bytes[0] = static_cast<std::uint8_t>(size);
        bytes[1] = static_cast<std::uint8_t>(size >> 8);
        std::copy_n("MUG1", 4, bytes.begin() + 4);
        bytes[8] = 1;
        for (std::size_t i = 20; i < bytes.size(); ++i)
            bytes[i] = static_cast<std::uint8_t>(i);
        return bytes;
    }

    void duplex(Connection& connection, SOCKET peer)
    {
        auto message = framed(144);
        message[8] = 5;
        std::array<std::uint8_t, maxRecord> buffer;
        std::size_t size = 0;
        auto input = std::async(std::launch::async, [&] { return connection.receive(buffer, size); });
        // Exceed the partial-record timeout with no bytes at all.
        std::this_thread::sleep_for(1600ms);
        send_all(peer, std::span(message).first(2));
        auto video = framed(maxRecord);
        auto record = std::span(video).subspan(4);
        require(!connection.send(record.first(15)), "short record accepted");
        require(connection.send(record), "partial input blocked a video send");
        Bytes received(video.size());
        read_all(peer, received);
        require(received == video, "video record corrupted");
        send_all(peer, std::span(message).subspan(2, 45));
        std::this_thread::sleep_for(5ms);
        send_all(peer, std::span(message).subspan(47));
        require(input.get() && size == 144 && std::equal(message.begin() + 4, message.end(), buffer.begin()),
                "fragmented input corrupted or idle reader timed out");

        // Stop draining video, then require reverse traffic before we resume.
        auto output = std::async(std::launch::async, [&] {
            std::size_t count = 0;
            while (connection.send(record))
                ++count;
            return count;
        });
        std::this_thread::sleep_for(70ms);
        send_all(peer, message);
        auto reverse = std::async(std::launch::async, [&] { return connection.receive(buffer, size); });
        const bool ready = reverse.wait_for(800ms) == std::future_status::ready;
        if (!ready)
            connection.shutdown();
        require(ready && reverse.get() && size == 144 && buffer[143] == message.back(), "input starved by video");
        send_all(peer, std::span(message).first(1));
        auto partial = std::async(std::launch::async, [&] { return connection.receive(buffer, size); });
        std::this_thread::sleep_for(25ms);
        const bool sending = output.wait_for(0ms) == std::future_status::timeout;
        connection.shutdown();
        connection.shutdown();
        require(sending && output.wait_for(800ms) == std::future_status::ready && output.get() > 0,
                "writer did not stop while backpressured");
        require(partial.wait_for(800ms) == std::future_status::ready && !partial.get() && size == 0,
                "reader did not stop on partial header");
    }

    std::uint32_t word(const std::uint8_t* data)
    {
        return std::uint32_t(data[0]) | std::uint32_t(data[1]) << 8 |
               std::uint32_t(data[2]) << 16 | std::uint32_t(data[3]) << 24;
    }

    Bytes command(SOCKET fd, std::uint32_t type, std::uint32_t id)
    {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (std::chrono::steady_clock::now() < deadline)
        {
            std::array<std::uint8_t, 4> header{};
            read_all(fd, header);
            const auto length = word(header.data());
            require(length >= 16 && length <= maxRecord, "invalid command size");
            Bytes record(length);
            read_all(fd, record);
            require(std::equal(record.begin(), record.begin() + 4, "MUG1"), "invalid command magic");
            const auto actual = word(record.data() + 4);
            if (actual == 3 || actual == 7)
                continue; // Activity or rumble heartbeat.
            require(actual == type && word(record.data() + 8) == id && !word(record.data() + 12),
                    "wrong public command order, ID or offset");
            return Bytes(record.begin() + 16, record.end());
        }
        throw std::runtime_error("public command timed out");
    }

    void reply(SOCKET fd, std::uint8_t type, std::uint8_t id, const Bytes& payload)
    {
        auto packet = framed(16 + payload.size());
        packet[8] = type;
        packet[12] = id;
        std::copy(payload.begin(), payload.end(), packet.begin() + 20);
        send_all(fd, packet);
    }

    void await_result(auto ready, const char* reason)
    {
        const auto deadline = std::chrono::steady_clock::now() + 2s;
        while (!ready())
        {
            require(std::chrono::steady_clock::now() < deadline, reason);
            std::this_thread::sleep_for(2ms);
        }
    }

    void public_keyboard(barista_session* client, SOCKET fd)
    {
        require(barista_request_keyboard(client, 41, "A", "", 1, 0) == BARISTA_OK, "keyboard A refused");
        const auto first = command(fd, 8, 41);
        require(first.size() == 13 && first.back() == 'A', "missing keyboard A");
        require(barista_cancel_keyboard(client, 41) == BARISTA_OK, "keyboard A cancellation refused");
        require(barista_request_keyboard(client, 42, "B", "", 8, 0) == BARISTA_OK, "keyboard B refused");
        require(command(fd, 9, 41).empty(), "cancel should have no payload");
        const auto second = command(fd, 8, 42);
        require(second.size() == 13 && second.back() == 'B', "missing replacement keyboard");

        // The new submission can arrive before acknowledgement of the old cancellation.
        reply(fd, 10, 42, {0, 0, 0, 0, 'o', 'k'});
        reply(fd, 10, 41, {1, 0, 0, 0});
        barista_keyboard_result result{};
        auto poll = [&] { return barista_poll_keyboard(client, &result) == BARISTA_OK; };
        await_result(poll, "missing keyboard B reply");
        require(result.id == 42 && result.outcome == BARISTA_KEYBOARD_SUBMITTED &&
                std::string_view(result.text) == "ok", "incorrect replacement reply");
        await_result(poll, "missing keyboard A cancellation");
        require(result.id == 41 && result.outcome == BARISTA_KEYBOARD_CANCELLED && !result.text[0],
                "incorrect cancellation reply");
        require(barista_poll_keyboard(client, &result) == BARISTA_NO_DATA, "duplicate keyboard reply");
    }

    void public_nfc(barista_session* client, SOCKET fd)
    {
        reply(fd, 11, 0, {3, 0, 0, 0});
        constexpr auto caps = BARISTA_CAP_NFC | BARISTA_CAP_NFC_WRITE;
        await_result([&] { return (barista_capabilities(client) & caps) == caps; }, "missing NFC capabilities");
        require(barista_scan_nfc(client, 51, 1500) == BARISTA_OK, "NFC scan refused");
        const auto request = command(fd, 12, 51);
        require(request.size() == 4 && word(request.data()) == 1500, "NFC scan timeout mismatch");

        Bytes pages(BARISTA_NFC_BYTES);
        constexpr std::uint8_t marker[]{0xf1, 0x10, 0xff, 0xee};
        std::copy_n(marker, 4, pages.begin() + 12);
        Bytes found{0, 0, 0, 0, 17, 0, 0, 0};
        found.insert(found.end(), pages.begin(), pages.end());
        reply(fd, 15, 51, found);
        barista_nfc_result scan{};
        await_result([&] { return barista_poll_nfc(client, &scan) == BARISTA_OK; }, "missing NFC scan result");
        require(scan.id == 51 && scan.outcome == BARISTA_NFC_FOUND && scan.generation == 17 &&
                std::equal(pages.begin(), pages.end(), scan.pages), "incorrect scan data");

        auto replacement = pages;
        replacement[128] = 0x5a;
        require(barista_write_nfc(client, 52, &scan, replacement.data(), replacement.size()) == BARISTA_OK,
                "NFC write refused");
        const auto write = command(fd, 13, 52);
        require(write.size() == 4 + 2 * pages.size() && word(write.data()) == 17 &&
                std::equal(pages.begin(), pages.end(), write.begin() + 4) &&
                std::equal(replacement.begin(), replacement.end(), write.begin() + 4 + pages.size()),
                "incorrect generation, expected pages or desired pages");
        Bytes verified{1, 0, 0, 0, 18, 0, 0, 0};
        verified.insert(verified.end(), replacement.begin(), replacement.end());
        reply(fd, 15, 52, verified);
        barista_nfc_result written{};
        await_result([&] { return barista_poll_nfc(client, &written) == BARISTA_OK; }, "missing NFC write result");
        require(written.id == 52 && written.outcome == BARISTA_NFC_WRITTEN && written.generation == 18 &&
                std::equal(replacement.begin(), replacement.end(), written.pages), "incorrect verified write data");
    }

    void public_session(SOCKET listener)
    {
        using Clock = std::chrono::steady_clock;
        barista_session* raw = nullptr;
        require(barista_open(BARISTA_ABI_VERSION, nullptr, &raw) == BARISTA_OK && raw, "barista_open failed");
        std::unique_ptr<barista_session, decltype(&barista_close)> client(raw, barista_close);
        auto peer = accept_peer(listener);
        handshake(peer, Scenario::Success);

        auto input = framed(144);
        input[8] = 5;
        send_all(peer.fd, input);
        barista_input report{};
        const auto deadline = Clock::now() + 2s;
        while (barista_read_input(raw, &report) != BARISTA_OK && Clock::now() < deadline)
            std::this_thread::sleep_for(2ms);
        require(barista_connected(raw) && report.revision &&
                std::equal(input.begin() + 20, input.end(), report.raw), "public input report mismatch");

        const std::int16_t stereo[]{1, -2, 3, -4};
        barista_status status = BARISTA_BUSY;
        while (status == BARISTA_BUSY && Clock::now() < deadline)
        {
            status = barista_submit_audio(raw, stereo, 2);
            if (status == BARISTA_BUSY)
                std::this_thread::sleep_for(2ms);
        }
        require(status == BARISTA_OK, "public PCM submission failed");
        bool heard = false;
        while (!heard && Clock::now() < deadline)
        {
            std::array<std::uint8_t, 4> header{};
            read_all(peer.fd, header);
            require((header[0] == 17 || header[0] == 24) && !header[1] && !header[2] && !header[3],
                    "unexpected public record size");
            Bytes record(header[0]);
            read_all(peer.fd, record);
            require(std::equal(record.begin(), record.begin() + 4, "MUG1"), "public record magic");
            if (record[4] == 3)
                require(word(record.data() + 12) == 0x3143464e, "missing NFC1 announcement");
            if (record[4] == 3 || record[4] == 7)
                continue; // Activity and rumble announcements precede media.
            constexpr std::uint8_t samples[]{1, 0, 254, 255, 3, 0, 252, 255};
            require(record[4] == 4 && record.size() == 24 &&
                    std::equal(record.begin() + 16, record.end(), samples), "public PCM bytes mismatch");
            heard = true;
        }
        require(heard, "public PCM did not arrive");
        public_keyboard(raw, peer.fd);
        public_nfc(raw, peer.fd);
        const auto start = Clock::now();
        client.reset();
        require(Clock::now() - start < 1s, "barista_close stalled on an idle peer");
    }

    void run()
    {
        require(valid_endpoint("") && valid_endpoint("barista://local") &&
                !valid_endpoint("barista://other") && !valid_endpoint("localhost"), "endpoint validation");
        Socket listener(socket(AF_INET, SOCK_STREAM, IPPROTO_TCP));
        sockaddr_in local{};
        local.sin_family = AF_INET;
        local.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        const int window = 32768;
        require(setsockopt(listener.fd, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&window), sizeof(window)) == 0,
                "cannot configure fixture window");
        require(bind(listener.fd, reinterpret_cast<sockaddr*>(&local), sizeof(local)) == 0 &&
                listen(listener.fd, 1) == 0, "cannot listen on loopback");
        int n = sizeof(local);
        require(getsockname(listener.fd, reinterpret_cast<sockaddr*>(&local), &n) == 0, "cannot get fixture port");
        fixture.port = ntohs(local.sin_port);
        fixture.key.fill(0x73);
        for (auto scenario : {Scenario::BadProof, Scenario::Rejected, Scenario::Cancel})
            session(listener.fd, scenario, [](Connection&, SOCKET) {});
        session(listener.fd, Scenario::Success, duplex);
        public_session(listener.fd);
        for (auto length : {15, 16401, 16})
        {
            session(listener.fd, Scenario::Success, [length](Connection& connection, SOCKET peer) {
                auto bad = framed(length);
                bad[4] = 'X';
                send_all(peer, std::span(bad).first(length == 16 ? 20 : 4));
                std::array<std::uint8_t, maxRecord> buffer;
                std::size_t size = 1;
                require(!connection.receive(buffer, size) && !size, "malformed record accepted");
            });
        }
    }
}

namespace barista::detail::windows
{
    bool discover(Endpoint& endpoint, const std::atomic_bool&)
    {
        endpoint = fixture;
        return true;
    }
}

int main()
{
    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa))
        return 1;
    try
    {
        run();
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        WSACleanup();
        return 1;
    }
    WSACleanup();
    return 0;
}
