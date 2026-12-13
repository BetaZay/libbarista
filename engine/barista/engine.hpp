// SPDX-License-Identifier: GPL-2.0-only

#pragma once

#include <barista/engine/api/gamepad_motion.h>
#include <barista/engine/api/keyboard.h>
#include <barista/engine/api/nfc_reader.h>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace barista::api
{
    inline constexpr std::size_t Width = 864, Height = 480;
    inline constexpr std::size_t FrameBytes = Width * Height * 3 / 2;
}

namespace barista
{
    // Linux media server. The host supplies GamePad input and consumes the
    // connector's media. An optional NFC reader must outlive the engine.
    class Engine
    {
    public:
        struct ConnectedAppInfo
        {
            bool connected = false;
            uint32_t pid = 0;
            uint32_t uid = 0;
            std::string name;
            std::string idle_logo;
            uint64_t connected_at = 0;
            uint64_t last_seen = 0;
        };

        Engine();
        explicit Engine(api::NfcReader& reader);
        ~Engine();
        Engine(const Engine&) = delete;
        Engine& operator=(const Engine&) = delete;

        bool start(const std::string& path, std::string& error);
        void stop();
        bool connected() const;
        ConnectedAppInfo connected_app() const;
        static bool read_app_lock(const std::string& socket_path, ConnectedAppInfo& info);
        uint64_t connection_revision() const;

        // Video is a complete 864x480 I420 picture. The connector's idle art
        // takes precedence over this fallback while the connector is present.
        bool set_idle_frame(std::span<const uint8_t> i420);
        uint64_t idle_revision() const;
        bool read_video(std::span<uint8_t> i420, bool& active);
        void read_pcm(std::span<uint8_t> s16le);
        bool read_rumble() const;
        static std::vector<uint8_t> rgb_to_i420(std::span<const uint8_t> rgb, unsigned width, unsigned height);

        void submit_input(std::span<const uint8_t> report);
        void submit_input(std::span<const uint8_t> report, const GamePadMotion& motion);

        // Pass the revision from the original command when submitting its reply.
        bool read_keyboard_command(api::KeyboardCommand& command);
        bool submit_keyboard_result(const api::KeyboardResult& result, uint64_t connectionRevision);

    private:
        class Impl;
        std::unique_ptr<Impl> m_impl;
    };
}
