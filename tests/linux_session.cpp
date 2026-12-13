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

    void check_requests(Server& server, barista_session* client)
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

        require(!(barista_capabilities(client) & BARISTA_CAP_NFC), "NFC advertised too early");
        server.reply(11, 0, {3, 0, 0, 0});
        await([&] { return barista_capabilities(client) & BARISTA_CAP_NFC; }, "missing NFC capability");
        require(barista_scan_nfc(client, 18, 3000) == BARISTA_OK, "start NFC scan");
        const auto scan = server.next(12);
        require(scan.size() == 20 && get(scan, 8) == 18 && !get(scan, 12) && get(scan, 16) == 3000,
                "invalid NFC scan");
        Bytes response(8 + BARISTA_NFC_BYTES);
        put(response, 4, 42);
        response.back() = 0x5a;
        server.reply(15, 18, response);
        barista_nfc_result tag{};
        await([&] { return barista_poll_nfc(client, &tag) == BARISTA_OK; }, "NFC reply");
        require(tag.id == 18 && tag.outcome == BARISTA_NFC_FOUND && tag.generation == 42 &&
                tag.pages[BARISTA_NFC_BYTES - 1] == 0x5a, "invalid NFC result");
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
        check_requests(server, client);
        require(barista_request_keyboard(client, 20, "Name", "", 8, 0) == BARISTA_OK, "open before reconnect");
        server.next(8);
        require(barista_request_keyboard(client, 21, "", "", 8, 0) == BARISTA_BUSY, "two pending keyboards");
        require(barista_scan_nfc(client, 22, 1000) == BARISTA_OK, "second scan");
        server.next(12);
        require(barista_cancel_nfc(client, 22) == BARISTA_OK, "cancel scan");
        require(get(server.next(14), 8) == 22, "cancel ID");
        server.reply(15, 22, {5, 0, 0, 0, 1, 0, 0, 0});
        barista_nfc_result cancelled{};
        await([&] { return barista_poll_nfc(client, &cancelled) == BARISTA_OK; }, "cancelled scan");
        require(cancelled.outcome == BARISTA_NFC_CANCELLED && cancelled.id == 22, "wrong cancel result");
        server.accept_client(); // Close the first peer and wait for automatic reconnect.
        barista_keyboard_result ended{};
        require(barista_poll_keyboard(client, &ended) == BARISTA_OK && ended.id == 20 &&
                ended.outcome == BARISTA_KEYBOARD_CANCELLED, "pending keyboard survived disconnect");
        require(barista_connected(client) && !(barista_capabilities(client) & BARISTA_CAP_NFC) &&
                barista_read_input(client, &input) == BARISTA_NO_DATA, "stale session data");
        report.resize(128);
        report[1] = 0x35;
        server.reply(5, 0, report);
        await([&] { return barista_read_input(client, &input) == BARISTA_OK; }, "legacy input missing");
        require(input.revision != first_revision && input.sequence == 0x1235, "stale revision or input");
        await([&] { return barista_read_input(client, &input) == BARISTA_NO_DATA; }, "input did not expire");
        require(barista_connected(client), "idle reader lost its connection");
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
