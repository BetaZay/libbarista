// SPDX-License-Identifier: GPL-2.0-only
// Adapted Barista's AppHook integration tests for libbarista on 2026-12-13. See NOTICE.md.

// Exercise both SDK targets using the real Barista server and a simulated reader.
#include <barista/barista.h>
#include <barista/engine.hpp>
#ifdef BARISTA_CHECK_UPSTREAM_NFC
#include <drh/nfc_protocol.h>
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <unistd.h>

namespace
{
    using namespace std::chrono_literals;
    using namespace barista::api;

    void require(bool success, const char* message)
    {
        if (!success) throw std::runtime_error(message);
    }

    template<class Predicate>
    void await(Predicate ready, const char* message)
    {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!ready())
        {
            require(std::chrono::steady_clock::now() < deadline, message);
            std::this_thread::sleep_for(2ms);
        }
    }

    class TestReader final : public NfcReader
    {
    public:
        static NfcTag initial_tag()
        {
            NfcTag tag;
            tag.uid = {4, 1, 2, 3, 4, 5, 6};
            tag.version = {0, 4, 4, 2, 1, 0, 0x11, 3};
            tag.pages.assign(Ntag215Bytes, 0xab);
            std::copy_n(tag.uid.begin(), 3, tag.pages.begin());
            std::copy_n(tag.uid.begin() + 3, 4, tag.pages.begin() + 4);
            constexpr std::array<uint8_t, 4> marker{0xf1, 0x10, 0xff, 0xee};
            std::copy(marker.begin(), marker.end(), tag.pages.begin() + 12);
            return tag;
        }

        std::optional<uint32_t> try_start_nfc_scan(uint16_t timeout) override
        {
            if (timeout != 1500) return std::nullopt;
            state = NfcScanState::Found;
            return ++generation;
        }

        NfcScanStatus nfc_scan() const override
        {
            NfcScanStatus result;
            result.generation = generation;
            result.state = state;
            result.tag = tag;
            return result;
        }

        void cancel_nfc_scan(uint32_t) override {}
        bool start_nfc_write(uint32_t previous, std::span<const uint8_t> expected,
                             std::span<const uint8_t> desired) override
        {
            // Apply the engine's own protected-page checks to an in-memory image.
            if (previous != generation || !std::ranges::equal(expected, tag.pages) ||
                desired.size() != Ntag215Bytes || !AmiiboId(tag))
                return false;
            for (size_t i = 0; i < desired.size(); ++i)
            {
                const bool protectedByte = i <= 16 || i == 19 || (i >= 52 && i < 128) || i >= 520;
                if (protectedByte && desired[i] != tag.pages[i]) return false;
            }
#ifdef BARISTA_CHECK_UPSTREAM_NFC
            if (!barista::drh::IsAmiiboSave(tag, desired)) return false;
#endif
            tag.pages.assign(desired.begin(), desired.end());
            ++generation;
            state = NfcScanState::Written;
            return true;
        }

    private:
        NfcTag tag = initial_tag();
        uint32_t generation = 6;
        NfcScanState state = NfcScanState::Idle;
    };

    void check_nfc(barista_session* client)
    {
        auto read_result = [&](uint32_t id, uint32_t outcome, uint32_t generation,
                               std::span<const uint8_t> expected) {
            barista_nfc_result result{};
            await([&] { return barista_poll_nfc(client, &result) == BARISTA_OK; }, "NFC reply");
            require(result.id == id && result.outcome == outcome && result.generation == generation &&
                    std::ranges::equal(result.pages, expected), "NFC result mismatch");
            return result;
        };
        require(bool(barista_capabilities(client) & BARISTA_CAP_NFC_WRITE) == NfcWriteSupported,
                "incorrect NFC write capability");
        require(barista_scan_nfc(client, 2, 1500) == BARISTA_OK, "scan NFC");
        auto pages = TestReader::initial_tag().pages;
        const auto scanned = read_result(2, BARISTA_NFC_FOUND, 7, pages);
        if (!NfcWriteSupported) return;

        pages[128] ^= 0x55;
        require(barista_write_nfc(client, 3, &scanned, pages.data(), pages.size()) == BARISTA_OK,
                "write after scan");
        const auto written = read_result(3, BARISTA_NFC_WRITTEN, 8, pages);
        pages[519] ^= 0x7f;
        require(barista_write_nfc(client, 4, &written, pages.data(), pages.size()) == BARISTA_OK,
                "write using verified result");
        read_result(4, BARISTA_NFC_WRITTEN, 9, pages);
        require(barista_scan_nfc(client, 5, 1500) == BARISTA_OK, "rescan after write");
        read_result(5, BARISTA_NFC_FOUND, 10, pages);
    }

    void run(const std::string& path)
    {
        TestReader reader;
        barista::Engine server(reader);
        std::string error;
        if (!server.start(path, error)) throw std::runtime_error(error);
        barista::Engine other;
        require(!other.start(path, error), "second server replaced a live socket");

        barista_session* client = nullptr;
        require(barista_open(BARISTA_ABI_VERSION, path.c_str(), &client) == BARISTA_OK, "open client");
        std::unique_ptr<barista_session, decltype(&barista_close)> lifetime(client, barista_close);
        await([&] { return server.connected() && barista_connected(client) &&
                           (barista_capabilities(client) & BARISTA_CAP_NFC); }, "engine handshake");

        std::vector<uint8_t> rgb(854 * 480 * 3);
        for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = static_cast<uint8_t>(i % 251);
        const auto reference = barista::Engine::rgb_to_i420(rgb, 854, 480);
        const barista_video_frame frame{BARISTA_RGB24, 854, 480, rgb.data(), rgb.size(), 0};
        std::vector<uint8_t> converted(FrameBytes);
        require(barista_convert_i420(&frame, converted.data(), converted.size() - 1) == BARISTA_INVALID_ARGUMENT,
                "undersized conversion buffer accepted");
        require(barista_convert_i420(&frame, converted.data(), converted.size()) == BARISTA_OK &&
                converted == reference, "offline conversion differs from Barista");
        await([&] { return barista_submit_video(client, &frame) == BARISTA_OK; }, "submit RGB");
        std::fill(rgb.begin(), rgb.end(), 0); // The caller may immediately reuse its storage.
        std::vector<uint8_t> received(FrameBytes);
        bool active = false;
        await([&] { return server.read_video(received, active) && active; }, "active frame");
        require(received == reference, "RGB conversion differs from Barista");

        const int16_t samples[]{0x1234, -2};
        await([&] { return barista_submit_audio(client, samples, 1) == BARISTA_OK; }, "submit audio");
        std::array<uint8_t, 4> pcm{};
        await([&] { server.read_pcm(pcm); return pcm[0] != 0; }, "read PCM");
        require(pcm == std::array<uint8_t, 4>{0x34, 0x12, 0xfe, 0xff}, "stereo PCM order");
        require(barista_set_rumble(client, 1) == BARISTA_OK, "rumble on");
        await([&] { return server.read_rumble(); }, "receive rumble");

        std::array<uint8_t, 128> raw{};
        raw[1] = 0x31;
        raw[2] = 0x80;
        barista::GamePadMotion calibrated{};
        calibrated.accelerationG = {1.0f, -0.5f, 0.25f};
        calibrated.angularVelocityDegreesPerSecond = {-8.0f, 90.5f, -20.5f};
        server.submit_input(raw, calibrated);
        barista_input input{};
        await([&] { return barista_read_input(client, &input) == BARISTA_OK; }, "read input");
        require(std::ranges::equal(raw, input.raw) && input.sequence == 0x31 && input.buttons == 0x8000 &&
                std::ranges::equal(calibrated.accelerationG, input.acceleration_g) &&
                std::ranges::equal(calibrated.angularVelocityDegreesPerSecond, input.gyro_dps),
                "calibrated input mismatch");

        require(barista_request_keyboard(client, 1, "Name", "abc", 12, 0) == BARISTA_OK, "open keyboard");
        KeyboardCommand command;
        await([&] { return server.read_keyboard_command(command); }, "receive keyboard request");
        require(!command.cancel && command.request.id == 1 && command.request.title == "Name" &&
                command.request.initialText == "abc" && command.request.maxCharacters == 12,
                "keyboard request mismatch");
        require(server.submit_keyboard_result({1, KeyboardOutcome::Submitted, "Bob"}, command.connectionRevision),
                "submit keyboard reply");
        barista_keyboard_result result{};
        await([&] { return barista_poll_keyboard(client, &result) == BARISTA_OK; }, "read keyboard reply");
        require(result.id == 1 && result.outcome == BARISTA_KEYBOARD_SUBMITTED &&
                std::strcmp(result.text, "Bob") == 0, "keyboard result mismatch");
        const auto revision = command.connectionRevision;
        require(barista_poll_keyboard(client, &result) == BARISTA_NO_DATA, "keyboard reply repeated");
        require(barista_request_keyboard(client, 7, "Secret", "caf\xc3\xa9", 4, 1) == BARISTA_OK, "UTF-8 request");
        await([&] { return server.read_keyboard_command(command); }, "password keyboard");
        require(command.request.password && command.request.initialText == "caf\xc3\xa9", "password or UTF-8 lost");
        require(barista_cancel_keyboard(client, 7) == BARISTA_OK, "cancel request");
        await([&] { return server.read_keyboard_command(command); }, "keyboard cancellation");
        require(command.cancel && command.request.id == 7, "wrong cancellation");
        require(!server.submit_keyboard_result({7, KeyboardOutcome::Cancelled, "secret"}, revision),
                "cancelled keyboard included text");
        require(server.submit_keyboard_result({7, KeyboardOutcome::Cancelled, {}}, revision), "cancel reply");
        await([&] { return barista_poll_keyboard(client, &result) == BARISTA_OK; }, "receive cancellation");
        require(result.outcome == BARISTA_KEYBOARD_CANCELLED && !result.text[0], "cancellation leaked text");
        require(barista_request_keyboard(client, 8, "Name", "", 10, 0) == BARISTA_OK, "busy request");
        await([&] { return server.read_keyboard_command(command); }, "busy keyboard");
        require(server.submit_keyboard_result({8, KeyboardOutcome::Busy, {}}, revision), "busy reply");
        await([&] { return barista_poll_keyboard(client, &result) == BARISTA_OK; }, "receive busy reply");
        require(result.id == 8 && result.outcome == BARISTA_KEYBOARD_BUSY, "wrong busy result");

        check_nfc(client);

        const std::vector<uint8_t> fallback(FrameBytes, 128);
        require(server.set_idle_frame(fallback), "set server idle fallback");
        const auto logo = barista::Engine::rgb_to_i420(rgb, 854, 480); // The caller cleared rgb above.
        const auto before = barista_idle_revision(client);
        const auto serverBefore = server.idle_revision();
        await([&] { return barista_set_idle_frame(client, &frame) == BARISTA_OK; }, "set connector logo");
        std::fill(rgb.begin(), rgb.end(), 255);
        await([&] { return barista_idle_revision(client) > before && server.idle_revision() > serverBefore; },
              "idle revisions did not advance");
        require(server.read_video(received, active) && active && received == reference,
                "idle logo replaced active video");
        barista_app_info info{};
        require(barista_get_app_info(path.c_str(), &info) == BARISTA_OK &&
                info.pid == static_cast<uint32_t>(::getpid()) && info.uid == ::geteuid() &&
                info.connected_at != 0 && info.last_seen >= info.connected_at &&
                info.name == server.connected_app().name && info.idle_logo == path + ".idle.i420",
                "app identity or idle logo metadata mismatch");
        barista::Engine::ConnectedAppInfo owner;
        require(server.read_app_lock(path, owner) && owner.connected && owner.pid == info.pid &&
                owner.name == info.name && owner.idle_logo == info.idle_logo, "server lock lookup");
        barista_session* contender = nullptr;
        require(barista_open(BARISTA_ABI_VERSION, path.c_str(), &contender) == BARISTA_OK, "second client");
        std::unique_ptr<barista_session, decltype(&barista_close)> competing(contender, barista_close);
        barista_connection_info connection{};
        await([&] {
            return barista_get_connection_info(contender, &connection) == BARISTA_OK &&
                   std::string_view(connection.rejection_reason).starts_with("Busy: already connected to");
        }, "second client rejection");
        competing.reset();
        require(server.connected() && server.connection_revision() == revision, "second client displaced first");
        std::this_thread::sleep_for(1100ms);
        require(server.read_video(received, active) && active && received == reference, "paused game frame dropped");

        require(barista_set_active(client, 0) == BARISTA_OK, "set inactive");
        await([&] {
            return server.read_video(received, active) && !active && received == logo && !server.read_rumble();
        }, "show connector logo and stop rumble");
        lifetime.reset();
        await([&] { return !server.connected(); }, "disconnect");
        require(server.read_video(received, active) && !active && received == fallback,
                "server fallback missing after disconnect");
        require(barista_get_app_info(path.c_str(), &info) != BARISTA_OK, "stale app metadata");
        require(!server.read_app_lock(path, owner) && !owner.connected, "stale owner after disconnect");
        require(!server.submit_keyboard_result({9, KeyboardOutcome::Submitted, "old"}, revision),
                "keyboard reply delivered after disconnect");
        require(barista_open(BARISTA_ABI_VERSION, path.c_str(), &client) == BARISTA_OK, "replacement client");
        lifetime.reset(client);
        await([&] { return server.connected(); }, "reconnect");
        require(server.connection_revision() != revision &&
                !server.submit_keyboard_result({9, KeyboardOutcome::Submitted, "old"}, revision),
                "old text passed to replacement client");
        lifetime.reset();
        await([&] { return !server.connected(); }, "replacement disconnect");
        const auto lock = path + ".lock";
        std::ofstream(lock) << "pid=99999999\nlast_seen=1\nidle_logo=" << path << '\n';
        require(!server.read_app_lock(path, owner) && access(lock.c_str(), F_OK) != 0, "stale lock cleanup");
        require(access(path.c_str(), F_OK) == 0, "stale lock metadata removed an unrelated file");
    }
}

int main()
{
    char directory[] = "/tmp/libbarista-server-XXXXXX";
    if (!::mkdtemp(directory)) return 1;
    try
    {
        run(std::string(directory) + "/media.sock");
        return ::rmdir(directory) == 0 ? 0 : 1;
    }
    catch (const std::exception& error)
    {
        std::fprintf(stderr, "barista_server: %s\n", error.what());
        ::rmdir(directory);
        return 1;
    }
}
