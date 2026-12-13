// SPDX-License-Identifier: GPL-2.0-only

#include <barista/barista.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <poll.h>
#include <stdexcept>
#include <string>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>
#include <unistd.h>
#include <vector>

namespace
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    using Bytes = std::vector<uint8_t>;

    void require(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    template<class Predicate>
    void await(Predicate ready, const char* message)
    {
        const auto deadline = Clock::now() + 3s;
        while (!ready())
        {
            require(Clock::now() < deadline, message);
            std::this_thread::sleep_for(2ms);
        }
    }

    // An independent server checks the wire representation, not private SDK helpers.
    uint32_t get(const Bytes& bytes, size_t offset)
    {
        uint32_t value = 0;
        for (int i = 0; i < 4; ++i) value |= uint32_t(bytes.at(offset + i)) << (8 * i);
        return value;
    }

    void put(Bytes& bytes, size_t offset, uint32_t value)
    {
        for (int i = 0; i < 4; ++i) bytes.at(offset + i) = static_cast<uint8_t>(value >> (8 * i));
    }

    struct Server
    {
        char directory[64] = "/tmp/libbarista-XXXXXX";
        std::string path;
        int listener = -1, peer = -1;

        void start()
        {
            require(::mkdtemp(directory) != nullptr, "temporary socket directory");
            path = std::string(directory) + "/media.sock";
            sockaddr_un address{};
            address.sun_family = AF_UNIX;
            std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
            listener = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
            require(listener >= 0 && ::bind(listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) == 0 &&
                    ::listen(listener, 1) == 0, "start fake server");
        }

        ~Server()
        {
            if (peer >= 0) ::close(peer);
            if (listener >= 0) ::close(listener);
            if (!path.empty())
            {
                ::unlink(path.c_str());
                ::rmdir(directory);
            }
        }

        void accept_client()
        {
            if (peer >= 0) ::close(peer);
            peer = -1;
            await([&] {
                peer = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
                return peer >= 0;
            }, "client did not connect");
            const auto active = next(3);
            require(active.size() == 17 && active[16] == 1 &&
                    get(active, 8) == 0x31554d49 && get(active, 12) == 0x3143464e,
                    "expected active IMU1 and NFC1 announcements");
        }

        Bytes next(uint32_t type)
        {
            Bytes record(16 + 16384);
            const auto deadline = Clock::now() + 3s;
            for (;;)
            {
                pollfd event{peer, POLLIN, 0};
                require(Clock::now() < deadline && ::poll(&event, 1, 3000) == 1, "record timeout");
                const auto n = ::recv(peer, record.data(), record.size(), MSG_TRUNC);
                require(n >= 16 && static_cast<size_t>(n) <= record.size() &&
                        get(record, 0) == 0x3147554d, "invalid MUG1 record");
                const auto actual = get(record, 4);
                if (actual == type)
                {
                    record.resize(static_cast<size_t>(n));
                    return record;
                }
                require(actual == 3 || actual == 7, "unexpected record type");
            }
        }

        void reply(uint32_t type, uint32_t id, const Bytes& payload)
        {
            Bytes record(16);
            put(record, 0, 0x3147554d);
            put(record, 4, type);
            put(record, 8, id);
            record.insert(record.end(), payload.begin(), payload.end());
            require(::send(peer, record.data(), record.size(), MSG_NOSIGNAL) == static_cast<ssize_t>(record.size()),
                    "server send failed");
        }
    };

    void check_media(Server& server, barista_session* client)
    {
        const int16_t audio[]{0x1234, -2, 0, 1};
        await([&] { return barista_submit_audio(client, audio, 2) == BARISTA_OK; }, "submit audio");
        const auto pcm = server.next(4);
        require(Bytes(pcm.begin() + 16, pcm.end()) == Bytes{0x34, 0x12, 0xfe, 0xff, 0, 0, 1, 0},
                "wrong PCM bytes");

        Bytes pixels(BARISTA_I420_BYTES);
        for (size_t i = 0; i < pixels.size(); ++i) pixels[i] = static_cast<uint8_t>(i % 251);
        barista_video_frame frame{BARISTA_I420, 864, 480, pixels.data(), pixels.size(), 0};
        await([&] { return barista_submit_video(client, &frame) == BARISTA_OK; }, "submit video");
        uint32_t id = 0;
        for (size_t offset = 0; offset < pixels.size(); offset += 16384)
        {
            const auto chunk = server.next(1);
            if (!offset) id = get(chunk, 8);
            require(get(chunk, 8) == id && get(chunk, 12) == offset &&
                    chunk.size() == 16 + std::min<size_t>(16384, pixels.size() - offset) &&
                    std::equal(chunk.begin() + 16, chunk.end(), pixels.begin() + offset),
                    "invalid video chunk, ID, or offset");
        }
    }

    void check_keyboard(Server& server, barista_session* client)
    {
        require(barista_request_keyboard(client, 17, "Name", "abc", 10, 1) == BARISTA_OK, "request keyboard");
        const auto request = server.next(8);
        require(get(request, 8) == 17 && get(request, 12) == 0 && get(request, 16) == 10 &&
                get(request, 20) == 1 && get(request, 24) == 4 &&
                std::string(request.begin() + 28, request.end()) == "Nameabc", "keyboard payload");
        server.reply(10, 17, {0, 0, 0, 0, 'O', 'K'});
        barista_keyboard_result keyboard{};
        await([&] { return barista_poll_keyboard(client, &keyboard) == BARISTA_OK; }, "keyboard reply");
        require(keyboard.id == 17 && keyboard.outcome == BARISTA_KEYBOARD_SUBMITTED &&
                std::strcmp(keyboard.text, "OK") == 0, "invalid keyboard result");
    }

    void offer_writes(Server& server, barista_session* client)
    {
        server.reply(11, 0, {3, 0, 0, 0});
        constexpr uint32_t flags = BARISTA_CAP_NFC | BARISTA_CAP_NFC_WRITE;
        await([&] { return (barista_capabilities(client) & flags) == flags; }, "missing NFC write capability");
    }

    barista_nfc_result nfc_reply(Server& server, barista_session* client, uint32_t id, uint32_t outcome,
                                 uint32_t generation, const Bytes& pages = {})
    {
        Bytes response(8);
        put(response, 0, outcome);
        put(response, 4, generation);
        response.insert(response.end(), pages.begin(), pages.end());
        server.reply(15, id, response);
        barista_nfc_result result{};
        await([&] { return barista_poll_nfc(client, &result) == BARISTA_OK; }, "NFC reply");
        require(result.id == id, "wrong NFC reply ID");
        barista_nfc_result extra{};
        require(barista_poll_nfc(client, &extra) == BARISTA_NO_DATA, "NFC reply delivered twice");
        return result;
    }

    barista_nfc_result scan_tag(Server& server, barista_session* client, uint32_t id, uint32_t generation,
                                const Bytes& pages, const barista_nfc_result* previous = nullptr)
    {
        const auto status = previous ? barista_check_nfc(client, id, previous, 3000)
                                     : barista_scan_nfc(client, id, 3000);
        require(status == BARISTA_OK, "start NFC scan or presence check");
        const auto scan = server.next(12);
        require(scan.size() == 20 && get(scan, 8) == id && !get(scan, 12) && get(scan, 16) == 3000,
                "invalid NFC scan");
        const auto result = nfc_reply(server, client, id, 0, generation, pages);
        require(result.outcome == BARISTA_NFC_FOUND && result.generation == generation &&
                std::equal(pages.begin(), pages.end(), result.pages), "invalid NFC scan result");
        return result;
    }

    void expect_write(Server& server, barista_session* client, uint32_t id,
                      const barista_nfc_result& scanned, const Bytes& replacement)
    {
        auto source = scanned;
        auto desired = replacement;
        require(barista_write_nfc(client, id, &source, desired.data(), desired.size()) == BARISTA_OK,
                "submit verified NFC save");
        // The SDK must have taken ownership of both images before returning.
        source.pages[0] ^= 0xff;
        desired.back() ^= 0xff;
        const auto write = server.next(13);
        require(write.size() == 20 + 2 * BARISTA_NFC_BYTES && get(write, 8) == id && !get(write, 12) &&
                get(write, 16) == scanned.generation &&
                std::equal(write.begin() + 20, write.begin() + 20 + BARISTA_NFC_BYTES, scanned.pages) &&
                std::equal(write.begin() + 20 + BARISTA_NFC_BYTES, write.end(), replacement.begin()),
                "invalid NFC write header, generation, original image or replacement");
    }

    barista_nfc_result check_nfc(Server& server, barista_session* client)
    {
        // Synthetic NTAG215 with a seven-byte UID and amiibo capability container.
        Bytes pages{0x04, 0x11, 0x22, 0xbf, 0x33, 0x44, 0x55, 0x66, 0x44, 0x48, 0, 0,
                    0xf1, 0x10, 0xff, 0xee};
        pages.resize(BARISTA_NFC_BYTES);
        pages[91] = 2;
        pages.back() = 0x5a;
        auto saved = pages;
        for (size_t index : {17, 18, 20, 51, 128, 519}) saved[index] = static_cast<uint8_t>(index + 1);
        constexpr uint32_t generation = 0x12345678;
        const auto save = [&](uint32_t id, const barista_nfc_result& original, const Bytes& desired) {
            return barista_write_nfc(client, id, &original, desired.data(), desired.size());
        };

        require(!(barista_capabilities(client) & (BARISTA_CAP_NFC | BARISTA_CAP_NFC_WRITE)), "NFC advertised too early");
        server.reply(11, 0, {1, 0, 0, 0});
        await([&] { return barista_capabilities(client) & BARISTA_CAP_NFC; }, "missing NFC capability");
        const auto first = scan_tag(server, client, 18, generation, pages);
        require(!(barista_capabilities(client) & BARISTA_CAP_NFC_WRITE) &&
                save(23, first, saved) == BARISTA_UNSUPPORTED, "write to read-only peer");
        offer_writes(server, client);
        const auto tag = scan_tag(server, client, 24, generation + 1, pages, &first);
        require(save(25, first, saved) == BARISTA_STALE, "check did not supersede previous generation");
        require(barista_write_nfc(client, 26, &tag, saved.data(), saved.size() - 1) == BARISTA_INVALID_ARGUMENT,
                "truncated replacement accepted");
        auto altered = tag;
        altered.pages[128] ^= 1;
        require(save(27, altered, saved) == BARISTA_STALE, "tampered source accepted");
        altered = tag;
        ++altered.generation;
        require(save(28, altered, saved) == BARISTA_STALE, "tampered generation accepted");
        for (size_t index : {0, 12, 16, 19, 52, 84, 127, 520, 539})
        {
            auto invalid = saved;
            invalid[index] ^= 1;
            require(save(29, tag, invalid) == BARISTA_INVALID_ARGUMENT, "write to protected tag data");
        }

        expect_write(server, client, 30, tag, saved);
        require(barista_scan_nfc(client, 31, 3000) == BARISTA_BUSY, "scan preempted a pending write");
        const auto written = nfc_reply(server, client, 30, 1, generation + 2, saved);
        require(written.outcome == BARISTA_NFC_WRITTEN && written.generation == generation + 2 &&
                std::equal(saved.begin(), saved.end(), written.pages), "invalid verified save result");
        require(save(32, tag, saved) == BARISTA_STALE, "old scan survived a verified save");

        // An already-submitted save can still be verified after cancellation.
        expect_write(server, client, 33, written, pages);
        require(barista_cancel_nfc(client, 33) == BARISTA_OK, "cancel sent write");
        const auto cancel = server.next(14);
        require(cancel.size() == 16 && get(cancel, 8) == 33 && !get(cancel, 12), "invalid write cancellation");
        barista_nfc_result pending{};
        require(barista_poll_nfc(client, &pending) == BARISTA_NO_DATA, "cancel guessed the write outcome");
        const auto restored = nfc_reply(server, client, 33, 1, generation + 3, pages);
        require(restored.outcome == BARISTA_NFC_WRITTEN && restored.generation == generation + 3 &&
                std::equal(pages.begin(), pages.end(), restored.pages), "lost post-cancel verification");

        auto other = pages;
        other[7] ^= 1;
        other[8] ^= 1;
        require(barista_check_nfc(client, 34, &restored, 1000) == BARISTA_OK, "check written tag");
        const auto check = server.next(12);
        require(check.size() == 20 && get(check, 8) == 34 && !get(check, 12) && get(check, 16) == 1000,
                "presence check did not use scan protocol");
        require(nfc_reply(server, client, 34, 0, generation + 4, other).outcome == BARISTA_NFC_CHANGED,
                "different UID reported as the original tag");
        require(save(35, restored, saved) == BARISTA_STALE, "changed tag retained write access");

        const auto retry = scan_tag(server, client, 36, generation + 5, pages);
        expect_write(server, client, 37, retry, saved);
        require(nfc_reply(server, client, 37, 4, generation + 6).outcome == BARISTA_NFC_FAILED,
                "write failure not reported");
        require(barista_scan_nfc(client, 22, 1000) == BARISTA_OK, "rescan after failed write");
        server.next(12);
        require(barista_cancel_nfc(client, 22) == BARISTA_OK, "cancel scan");
        require(get(server.next(14), 8) == 22, "cancel ID");
        require(nfc_reply(server, client, 22, 5, generation + 7).outcome == BARISTA_NFC_CANCELLED,
                "wrong cancel result");
        const auto fresh = scan_tag(server, client, 38, generation + 8, pages);
        expect_write(server, client, 39, fresh, saved);
        auto bad_readback = saved;
        bad_readback[519] ^= 1;
        require(nfc_reply(server, client, 39, 1, generation + 9, bad_readback).outcome == BARISTA_NFC_UNCONFIRMED,
                "mismatched readback reported as verified");
        require(save(40, fresh, saved) == BARISTA_STALE, "unconfirmed save allowed a blind retry");
        return scan_tag(server, client, 41, generation + 10, pages);
    }

    void run()
    {
        Server server;
        server.start();
        barista_session* client = nullptr;
        require(barista_open(BARISTA_ABI_VERSION, "relative.sock", &client) == BARISTA_INVALID_ARGUMENT,
                "relative socket path accepted");
        require(barista_open(BARISTA_ABI_VERSION, server.path.c_str(), &client) == BARISTA_OK, "open client");
        std::unique_ptr<barista_session, decltype(&barista_close)> lifetime(client, barista_close);
        server.accept_client();

        Bytes report(152);
        report[0] = 0x12;
        report[1] = 0x34;
        report[2] = 0x80;
        report[80] = 0x40;
        put(report, 132, std::bit_cast<uint32_t>(1.25f));
        put(report, 148, std::bit_cast<uint32_t>(-5.5f));
        server.reply(5, 0, report);
        barista_input input{};
        await([&] { return barista_read_input(client, &input) == BARISTA_OK; }, "input missing");
        require(input.sequence == 0x1234 && input.buttons == 0x408000 && input.raw[80] == 0x40 &&
                input.acceleration_g[1] == 1.25f && input.gyro_dps[2] == -5.5f, "invalid motion report");
        const auto first_revision = input.revision;

        check_media(server, client);
        require(barista_scan_nfc(client, 19, 1000) == BARISTA_UNSUPPORTED, "scan without capability");
        require(barista_request_keyboard(client, 7, "Title", "\xc0\x80", 3, 0) == BARISTA_INVALID_ARGUMENT,
                "overlong UTF-8 accepted");
        require(barista_request_keyboard(client, 8, "Title", "abcd", 3, 0) == BARISTA_INVALID_ARGUMENT,
                "too many keyboard characters");
        check_keyboard(server, client);
        const auto last = check_nfc(server, client);
        require(barista_request_keyboard(client, 20, "Name", "", 8, 0) == BARISTA_OK, "open before reconnect");
        server.next(8);
        require(barista_request_keyboard(client, 20, "", "", 8, 0) == BARISTA_BUSY, "duplicate keyboard ID");
        server.accept_client(); // Close the first peer and wait for automatic reconnect.
        barista_keyboard_result ended{};
        require(barista_poll_keyboard(client, &ended) == BARISTA_OK && ended.id == 20 &&
                ended.outcome == BARISTA_KEYBOARD_CANCELLED, "pending keyboard survived disconnect");
        require(barista_connected(client) && !(barista_capabilities(client) & (BARISTA_CAP_NFC | BARISTA_CAP_NFC_WRITE)) &&
                barista_read_input(client, &input) == BARISTA_NO_DATA, "stale session data");
        offer_writes(server, client);
        Bytes replacement(last.pages, last.pages + BARISTA_NFC_BYTES);
        replacement[18]++;
        require(barista_write_nfc(client, 42, &last, replacement.data(), replacement.size()) == BARISTA_STALE,
                "prior connection's scan authorized a write");
        report.resize(128);
        report[1] = 0x35;
        server.reply(5, 0, report);
        await([&] { return barista_read_input(client, &input) == BARISTA_OK; }, "legacy input missing");
        require(input.revision != first_revision && input.sequence == 0x1235, "stale revision or input");
        await([&] { return barista_read_input(client, &input) == BARISTA_NO_DATA; }, "input did not expire");
        require(barista_connected(client), "idle reader lost its connection");

        // A lost response might mean the save already reached the physical reader.
        // Never replay it or report a cancellation on the replacement connection.
        const auto rescanned = scan_tag(server, client, 43, 100, replacement);
        replacement[128] ^= 1;
        expect_write(server, client, 44, rescanned, replacement);
        server.accept_client();
        barista_nfc_result lost{};
        require(barista_poll_nfc(client, &lost) == BARISTA_OK && lost.id == 44 &&
                lost.outcome == BARISTA_NFC_UNCONFIRMED, "lost write not reported as unconfirmed");
        server.reply(6, 0, {'B', 'u', 's', 'y'});
        barista_connection_info info{};
        await([&] {
            return barista_get_connection_info(client, &info) == BARISTA_OK &&
                   !info.connected && std::strcmp(info.rejection_reason, "Busy") == 0;
        }, "server rejection missing");
        require(info.endpoint_available && info.endpoint == server.path && info.last_input_ms_ago == -1,
                "bad connection details after rejection");
        Bytes logo(BARISTA_I420_BYTES, 67);
        const barista_video_frame art{BARISTA_I420, 864, 480, logo.data(), logo.size(), 0};
        require(barista_set_idle_frame(client, &art) == BARISTA_OK, "cache idle art while disconnected");
        for (int pass = 0; pass < 2; ++pass)
        {
            require(barista_reconnect(client) == BARISTA_OK, "manual reconnect");
            server.accept_client();
            for (size_t offset = 0; offset < logo.size(); offset += 16384)
            {
                const auto chunk = server.next(2);
                require(get(chunk, 12) == offset && chunk.size() == 16 + std::min<size_t>(16384, logo.size() - offset) &&
                        std::equal(chunk.begin() + 16, chunk.end(), logo.begin() + offset), "idle replay mismatch");
            }
        }
        require(barista_get_connection_info(client, &info) == BARISTA_OK && !info.rejection_reason[0] &&
                info.connected && info.idle_revision == 1, "stale rejection after reconnect");
        lifetime.reset(); // The server is still connected and the reader is blocked.
    }
}

int main()
{
    try
    {
        run();
        return 0;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "linux_session: %s\n", error.what());
        return 1;
    }
}
