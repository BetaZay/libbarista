// SPDX-License-Identifier: GPL-2.0-only

#include <barista/engine.hpp>

namespace barista
{
    Engine::Engine() : hook_(true) {}
    Engine::Engine(api::NfcReader& reader) : hook_(reader) {}

    bool Engine::start(const std::string& path, std::string& error)
    {
        return hook_.start(path, error);
    }

    void Engine::stop()
    {
        hook_.stop();
    }

    bool Engine::connected() const
    {
        return hook_.connected();
    }

    Engine::ConnectedAppInfo Engine::connected_app() const
    {
        return hook_.connected_app();
    }

    uint64_t Engine::connection_revision() const
    {
        return hook_.connection_revision();
    }

    bool Engine::set_idle_frame(std::span<const uint8_t> i420)
    {
        return hook_.set_idle_frame(i420);
    }

    uint64_t Engine::idle_revision() const
    {
        return hook_.idle_revision();
    }

    bool Engine::read_video(std::span<uint8_t> i420, bool& active)
    {
        return hook_.read_video(i420, active);
    }

    void Engine::read_pcm(std::span<uint8_t> s16le)
    {
        hook_.read_pcm(s16le);
    }

    bool Engine::read_rumble() const
    {
        return hook_.read_rumble();
    }

    std::vector<uint8_t> Engine::rgb_to_i420(std::span<const uint8_t> rgb, unsigned width, unsigned height)
    {
        return api::AppHook::rgb_to_i420(rgb, width, height);
    }

    void Engine::submit_input(std::span<const uint8_t> report)
    {
        hook_.submit_input(report);
    }

    void Engine::submit_input(std::span<const uint8_t> report, const GamePadMotion& motion)
    {
        hook_.submit_input(report, motion);
    }

    bool Engine::read_keyboard_command(api::KeyboardCommand& command)
    {
        return hook_.read_keyboard_command(command);
    }

    bool Engine::submit_keyboard_result(const api::KeyboardResult& result, uint64_t connectionRevision)
    {
        return hook_.submit_keyboard_result(result, connectionRevision);
    }
}
