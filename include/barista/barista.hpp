#pragma once
#include <barista/barista.h>
#include <utility>

namespace barista
{
    // Move-only C++17 owner. All calls use the C ABI and return its status codes.
    class GamePad
    {
    public:
        GamePad() noexcept = default;
        ~GamePad() { Close(); }
        GamePad(const GamePad&) = delete;
        GamePad& operator=(const GamePad&) = delete;
        GamePad(GamePad&& other) noexcept : handle_(std::exchange(other.handle_, nullptr)) {}
        GamePad& operator=(GamePad&& other) noexcept
        {
            if (this != &other)
            {
                Close();
                handle_ = std::exchange(other.handle_, nullptr);
            }
            return *this;
        }

        [[nodiscard]] barista_status Open(const char* endpoint = nullptr)
        {
            if (handle_) return BARISTA_BUSY;
            return barista_open(BARISTA_ABI_VERSION, endpoint, &handle_);
        }
        void Close() noexcept { barista_close(std::exchange(handle_, nullptr)); }
        barista_session* NativeHandle() const noexcept { return handle_; }
        bool Connected() const { return barista_connected(handle_) != 0; }
        uint32_t Capabilities() const { return barista_capabilities(handle_); }
        barista_status Stats(barista_stats& out) const { return barista_get_stats(handle_, &out); }
        barista_status SetActive(bool active) { return barista_set_active(handle_, active); }
        barista_status SetRumble(bool enabled) { return barista_set_rumble(handle_, enabled); }
        barista_status SubmitVideo(const barista_video_frame& frame) { return barista_submit_video(handle_, &frame); }
        barista_status SubmitAudio(const int16_t* stereo, size_t frames) { return barista_submit_audio(handle_, stereo, frames); }
        barista_status ReadInput(barista_input& out) const { return barista_read_input(handle_, &out); }
        barista_status RequestKeyboard(uint32_t id, const char* title, const char* initial = "",
                                       uint32_t maxCharacters = 256, bool password = false)
        {
            return barista_request_keyboard(handle_, id, title, initial, maxCharacters, password);
        }
        barista_status CancelKeyboard(uint32_t id) { return barista_cancel_keyboard(handle_, id); }
        barista_status PollKeyboard(barista_keyboard_result& out) { return barista_poll_keyboard(handle_, &out); }
        barista_status ScanNfc(uint32_t id, uint32_t timeoutMs = 5000) { return barista_scan_nfc(handle_, id, timeoutMs); }
        barista_status CancelNfc(uint32_t id) { return barista_cancel_nfc(handle_, id); }
        barista_status PollNfc(barista_nfc_result& out) { return barista_poll_nfc(handle_, &out); }

    private:
        barista_session* handle_ = nullptr;
    };
}
