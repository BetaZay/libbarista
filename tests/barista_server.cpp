// Optional compatibility test. Only the client uses libbarista. The server
// is built from the specified Barista checkout and never starts the radio.
#include <barista/barista.h>
#include <api/app_hook.h>
#include <api/nfc_reader.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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
        std::optional<uint32_t> try_start_nfc_scan(uint16_t timeout) override
        {
            if (timeout != 1500) return std::nullopt;
            return 7;
        }

        NfcScanStatus nfc_scan() const override
        {
            NfcScanStatus result;
            result.generation = 7;
            result.state = NfcScanState::Found;
            result.tag.emplace().pages.assign(Ntag215Bytes, 0xab);
            return result;
        }

        void cancel_nfc_scan(uint32_t) override {}
        bool start_nfc_write(uint32_t, std::span<const uint8_t>, std::span<const uint8_t>) override
        {
            return false;
        }
    };

    void run(const std::string& path)
    {
        TestReader reader;
        AppHook server(reader);
        std::string error;
        if (!server.start(path, error)) throw std::runtime_error(error);

        barista_session* client = nullptr;
        require(barista_open(BARISTA_ABI_VERSION, path.c_str(), &client) == BARISTA_OK, "open client");
        std::unique_ptr<barista_session, decltype(&barista_close)> lifetime(client, barista_close);
        await([&] { return server.connected() && barista_connected(client) &&
                           (barista_capabilities(client) & BARISTA_CAP_NFC); }, "AppHook handshake");

        std::vector<uint8_t> rgb(854 * 480 * 3);
        for (size_t i = 0; i < rgb.size(); ++i) rgb[i] = static_cast<uint8_t>(i % 251);
        const auto reference = AppHook::rgb_to_i420(rgb, 854, 480);
        const barista_video_frame frame{BARISTA_RGB24, 854, 480, rgb.data(), rgb.size(), 0};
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

        require(barista_scan_nfc(client, 2, 1500) == BARISTA_OK, "scan NFC");
        barista_nfc_result tag{};
        await([&] { return barista_poll_nfc(client, &tag) == BARISTA_OK; }, "read NFC");
        require(tag.id == 2 && tag.generation == 7 && tag.outcome == BARISTA_NFC_FOUND &&
                std::ranges::all_of(tag.pages, [](uint8_t byte) { return byte == 0xab; }),
                "NFC scan mismatch");

        require(barista_set_active(client, 0) == BARISTA_OK, "set inactive");
        await([&] {
            server.read_video(received, active);
            return !active && !server.read_rumble();
        }, "stop streaming and rumble");
        lifetime.reset();
        await([&] { return !server.connected(); }, "disconnect");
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
