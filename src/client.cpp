#include <barista/barista.h>
#include "pixels.hpp"
#include "transport.hpp"
#include "wire.hpp"

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    using Bytes = std::vector<uint8_t>;
    using barista::detail::Connection;
    namespace wire = barista::wire;
    constexpr size_t MaxAudioBytes = 4800 * 4;
    constexpr uint32_t BaseCapabilities = BARISTA_CAP_VIDEO | BARISTA_CAP_AUDIO | BARISTA_CAP_INPUT |
        BARISTA_CAP_MOTION | BARISTA_CAP_RUMBLE | BARISTA_CAP_KEYBOARD;

    struct Picture
    {
        uint32_t format = 0, width = 0, height = 0;
        Bytes pixels;

        explicit Picture(const barista_video_frame& src) : format(src.format), width(src.width), height(src.height)
        {
            if (format == BARISTA_I420)
            {
                pixels.assign(src.data, src.data + BARISTA_I420_BYTES);
                return;
            }
            const size_t row = width * (format == BARISTA_RGB24 ? 3u : 4u);
            const size_t stride = src.stride ? src.stride : row;
            if (stride == row)
                pixels.assign(src.data, src.data + row * height);
            else
            {
                pixels.resize(row * height);
                for (size_t y = 0; y < height; ++y)
                    std::memcpy(pixels.data() + y * row, src.data + y * stride, row);
            }
        }

        Bytes Convert()
        {
            if (format == BARISTA_I420) return std::move(pixels);
            return barista::detail::convert_video({format, width, height, pixels.data(), pixels.size(), 0});
        }
    };

    struct Command
    {
        wire::Type type;
        uint32_t id;
        Bytes payload;

        bool Send(Connection& socket) const { return wire::Send(socket, type, id, 0, payload); }
    };

    // Keep one request and its eventual result until the app polls it. A cancel
    // sent before the first write replaces the queued request locally.
    template<class Result, uint32_t Cancelled, wire::Type CancelType>
    struct Request
    {
        uint32_t id = 0;
        std::optional<Command> command;
        bool cancelling = false;
        std::optional<Result> result;

        void Finish(const Result& value)
        {
            result = value;
            id = 0;
            command.reset();
            cancelling = false;
        }

        void Abort()
        {
            if (!id) return;
            Result reply{};
            reply.id = id;
            reply.outcome = Cancelled;
            Finish(reply);
        }

        barista_status Start(Command value)
        {
            if (id || result) return BARISTA_BUSY;
            id = value.id;
            command.emplace(std::move(value));
            return BARISTA_OK;
        }

        barista_status Cancel(uint32_t target)
        {
            if (!target) return BARISTA_INVALID_ARGUMENT;
            if (id != target) return BARISTA_NO_DATA;
            if (cancelling) return BARISTA_OK;
            if (command) Abort();
            else
            {
                cancelling = true;
                command.emplace(Command{CancelType, id, {}});
            }
            return BARISTA_OK;
        }

        barista_status Poll(Result* out)
        {
            if (!result) return BARISTA_NO_DATA;
            *out = *result;
            result.reset();
            return BARISTA_OK;
        }
    };
}

struct barista_session
{
    std::string endpoint;
    std::atomic_bool stopping{false};
    std::mutex mutex;
    std::condition_variable wake;
    std::thread worker;
    Connection* connection = nullptr;
    barista_stats stats{};
    bool dirty = true, rumble = false;
    uint64_t mediaEpoch = 0;
    std::optional<Picture> pending;
    Bytes audio;
    std::optional<barista_input> input;
    Clock::time_point received;
    Request<barista_keyboard_result, BARISTA_KEYBOARD_CANCELLED, wire::KeyboardCancel> keyboard;
    Request<barista_nfc_result, BARISTA_NFC_CANCELLED, wire::NfcCancel> nfc;
    uint32_t keyboardLimit = 0;

    explicit barista_session(std::string path) : endpoint(std::move(path))
    {
        stats.active = 1;
        audio.reserve(MaxAudioBytes);
        worker = std::thread([this] { Run(); });
    }

    ~barista_session()
    {
        {
            std::lock_guard lock(mutex);
            stopping = true;
            if (connection) connection->shutdown();
        }
        wake.notify_all();
        worker.join();
    }

    void ClearMedia()
    {
        ++mediaEpoch;
        pending.reset();
        audio.clear();
        rumble = false;
    }

    bool Handle(std::span<const uint8_t> record)
    {
        if (record.size() < wire::Header || wire::Get(record.data()) != wire::Magic) return false;
        const uint32_t type = wire::Get(record.data() + 4);
        const uint32_t id = wire::Get(record.data() + 8);
        if (wire::Get(record.data() + 12) != 0) return false;
        const auto payload = record.subspan(wire::Header);
        if (type == wire::Input)
        {
            barista_input report{};
            if (!wire::DecodeInput(payload, report)) return false;
            const auto now = Clock::now();
            report.received_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
            std::lock_guard lock(mutex);
            report.revision = stats.revision;
            ++stats.input_reports;
            input = report;
            received = now;
            return true;
        }
        std::lock_guard lock(mutex);
        if (type == wire::Reject)
        {
            stats.rejected = 1;
            return false;
        }
        if (type == wire::NfcCapabilities && id == 0 && payload.size() == 4)
        {
            if (wire::Get(payload.data()) & 1) stats.capabilities |= BARISTA_CAP_NFC;
            else stats.capabilities &= ~uint32_t(BARISTA_CAP_NFC);
            return true;
        }
        if (type == wire::KeyboardReply && id && id == keyboard.id)
        {
            barista_keyboard_result reply{};
            reply.id = id;
            if (!wire::DecodeKeyboard(payload, keyboardLimit, reply)) return false;
            keyboard.Finish(reply);
            return true;
        }
        if (type == wire::NfcReply && id && id == nfc.id)
        {
            barista_nfc_result reply{};
            reply.id = id;
            if (!wire::DecodeNfc(payload, reply)) return false;
            nfc.Finish(reply);
            return true;
        }
        return false;
    }

    void Read(Connection& socket) noexcept
    {
        try
        {
            std::array<uint8_t, wire::Header + wire::Chunk> record;
            size_t size = 0;
            while (!stopping && socket.receive(record, size) && size <= record.size())
                if (!Handle(std::span(record).first(size))) break;
        }
        catch (...) {} // Transport failure and malformed replies end this connection.
        {
            std::lock_guard lock(mutex);
            stats.connected = stats.capabilities = 0;
        }
        socket.shutdown();
        wake.notify_all();
    }

    void Write(Connection& socket)
    {
        auto heartbeat = Clock::now();
        uint32_t frameId = 0;
        Bytes pcm, video;
        pcm.reserve(MaxAudioBytes);
        size_t offset = 0;
        uint64_t epoch = 0;
        while (!stopping)
        {
            std::optional<Picture> picture;
            std::optional<Command> text, scan;
            bool announce;
            uint8_t active, vibrating;
            {
                std::unique_lock lock(mutex);
                wake.wait_until(lock, heartbeat, [&] {
                    return stopping || !stats.connected || dirty || keyboard.command || nfc.command ||
                           pending || !video.empty() || !audio.empty();
                });
                if (stopping || !stats.connected) break;
                announce = dirty || Clock::now() >= heartbeat;
                active = static_cast<uint8_t>(stats.active);
                vibrating = static_cast<uint8_t>(rumble);
                dirty = false;
                text = std::exchange(keyboard.command, std::nullopt);
                scan = std::exchange(nfc.command, std::nullopt);
                pcm.swap(audio);
                if (epoch != mediaEpoch)
                {
                    video.clear();
                    epoch = mediaEpoch;
                }
                if (video.empty() && pending)
                    picture = std::exchange(pending, std::nullopt);
            }

            // No locks across conversion or I/O. Revisit control and PCM between
            // video chunks so a full picture cannot monopolize the writer.
            if (announce)
            {
                if (!wire::Send(socket, wire::Active, wire::MotionCapability, wire::NfcCapability, {&active, 1}) ||
                    !wire::Send(socket, wire::Rumble, 0, 0, {&vibrating, 1})) return;
                heartbeat = Clock::now() + 100ms;
            }
            if ((text && !text->Send(socket)) || (scan && !scan->Send(socket))) return;
            for (size_t pos = 0; pos < pcm.size(); pos += wire::Chunk)
                if (!wire::Send(socket, wire::Pcm, 0, 0,
                    std::span(pcm).subspan(pos, std::min(wire::Chunk, pcm.size() - pos)))) return;
            pcm.clear();

            if (picture)
            {
                video = picture->Convert();
                if (video.size() != BARISTA_I420_BYTES) return;
                offset = 0;
                ++frameId;
            }
            if (video.empty()) continue;
            const size_t count = std::min(wire::Chunk, video.size() - offset);
            if (!wire::Send(socket, wire::Video, frameId, static_cast<uint32_t>(offset),
                            std::span(video).subspan(offset, count))) return;
            offset += count;
            if (offset == video.size())
            {
                video.clear();
                std::lock_guard lock(mutex);
                ++stats.frames_sent;
            }
        }
    }

    void Serve(Connection& socket)
    {
        {
            std::lock_guard lock(mutex);
            if (stopping) return;
            connection = &socket;
            ++stats.revision;
            stats.connected = 1;
            stats.rejected = 0;
            stats.capabilities = BaseCapabilities;
            dirty = true;
        }
        std::thread reader;
        try
        {
            reader = std::thread([&] { Read(socket); });
            Write(socket);
        }
        catch (...) {} // Always wake and join the reader before destroying the transport.
        socket.shutdown();
        if (reader.joinable()) reader.join();
        std::lock_guard lock(mutex);
        connection = nullptr;
        stats.connected = stats.capabilities = 0;
        ClearMedia();
        input.reset();
        keyboard.Abort();
        nfc.Abort();
    }

    void Run() noexcept
    {
        while (!stopping)
        {
            try
            {
                auto socket = barista::detail::connect_transport(endpoint, stopping);
                if (socket) Serve(*socket);
            }
            catch (...) {} // Discovery can fail while the service is restarting.
            std::unique_lock lock(mutex);
            wake.wait_for(lock, 500ms, [&] { return stopping.load(); });
        }
    }
};

extern "C" {

uint32_t barista_abi_version(void) { return BARISTA_ABI_VERSION; }

const char* barista_status_string(barista_status status)
{
    switch (status)
    {
        case BARISTA_OK: return "OK";
        case BARISTA_REPLACED: return "Accepted, replacing older queued media";
        case BARISTA_INVALID_ARGUMENT: return "Invalid argument";
        case BARISTA_ABI_MISMATCH: return "Incompatible libbarista ABI";
        case BARISTA_DISCONNECTED: return "Disconnected";
        case BARISTA_INACTIVE: return "Session inactive";
        case BARISTA_BUSY: return "Busy";
        case BARISTA_NO_DATA: return "No data";
        case BARISTA_UNSUPPORTED: return "Feature unavailable";
        case BARISTA_ERROR: return "Internal error";
        default: return "Unknown status";
    }
}

barista_status barista_open(uint32_t abi, const char* endpoint, barista_session** out)
{
    if (!out) return BARISTA_INVALID_ARGUMENT;
    *out = nullptr;
    if (abi != BARISTA_ABI_VERSION) return BARISTA_ABI_MISMATCH;
    if (!endpoint) endpoint = "";
    if (!barista::detail::valid_endpoint(endpoint)) return BARISTA_INVALID_ARGUMENT;
    try
    {
        *out = new barista_session(endpoint);
        return BARISTA_OK;
    }
    catch (...) { return BARISTA_ERROR; }
}

void barista_close(barista_session* s) { delete s; }

int barista_connected(barista_session* s)
{
    if (!s) return 0;
    std::lock_guard lock(s->mutex);
    return s->stats.connected != 0;
}

uint32_t barista_capabilities(barista_session* s)
{
    if (!s) return 0;
    std::lock_guard lock(s->mutex);
    return s->stats.capabilities;
}

barista_status barista_get_stats(barista_session* s, barista_stats* out)
{
    if (!s || !out) return BARISTA_INVALID_ARGUMENT;
    std::lock_guard lock(s->mutex);
    *out = s->stats;
    return BARISTA_OK;
}

barista_status barista_set_active(barista_session* s, int active)
{
    if (!s || (active != 0 && active != 1)) return BARISTA_INVALID_ARGUMENT;
    std::lock_guard lock(s->mutex);
    if (s->stats.active == static_cast<uint32_t>(active)) return BARISTA_OK;
    s->stats.active = static_cast<uint32_t>(active);
    if (!active) s->ClearMedia();
    s->dirty = true;
    s->wake.notify_one();
    return BARISTA_OK;
}

barista_status barista_set_rumble(barista_session* s, int enabled)
{
    if (!s || (enabled != 0 && enabled != 1)) return BARISTA_INVALID_ARGUMENT;
    std::lock_guard lock(s->mutex);
    if (!s->stats.connected) return BARISTA_DISCONNECTED;
    if (!s->stats.active) return BARISTA_INACTIVE;
    if (s->rumble != (enabled != 0))
    {
        s->rumble = enabled != 0;
        s->dirty = true;
        s->wake.notify_one();
    }
    return BARISTA_OK;
}

barista_status barista_submit_video(barista_session* s, const barista_video_frame* frame)
{
    if (!s || !frame || !barista::detail::valid_video(*frame)) return BARISTA_INVALID_ARGUMENT;
    try
    {
        uint64_t epoch;
        {
            std::unique_lock lock(s->mutex, std::try_to_lock);
            if (!lock) return BARISTA_BUSY;
            if (!s->stats.connected) return BARISTA_DISCONNECTED;
            if (!s->stats.active) return BARISTA_INACTIVE;
            epoch = s->mediaEpoch;
        }
        std::optional<Picture> next(std::in_place, *frame);
        std::unique_lock lock(s->mutex, std::try_to_lock);
        if (!lock) return BARISTA_BUSY;
        if (!s->stats.connected) return BARISTA_DISCONNECTED;
        if (!s->stats.active) return BARISTA_INACTIVE;
        if (s->mediaEpoch != epoch) return BARISTA_BUSY;
        s->pending.swap(next);
        if (next) ++s->stats.frames_replaced;
        s->wake.notify_one();
        return next ? BARISTA_REPLACED : BARISTA_OK;
    }
    catch (...) { return BARISTA_ERROR; }
}

barista_status barista_submit_audio(barista_session* s, const int16_t* samples, size_t frames)
{
    if (!s || !samples || frames == 0 || frames > 4800) return BARISTA_INVALID_ARGUMENT;
    std::unique_lock lock(s->mutex, std::try_to_lock);
    if (!lock) return BARISTA_BUSY;
    if (!s->stats.connected) return BARISTA_DISCONNECTED;
    if (!s->stats.active) return BARISTA_INACTIVE;
    const size_t bytes = frames * 4;
    const size_t drop = s->audio.size() > MaxAudioBytes - bytes ? s->audio.size() + bytes - MaxAudioBytes : 0;
    if (drop)
    {
        s->audio.erase(s->audio.begin(), s->audio.begin() + drop);
        s->stats.audio_frames_dropped += drop / 4;
    }
    // Both PCM buffers are reserved to full capacity before the first swap.
    const auto start = s->audio.size();
    s->audio.resize(start + bytes);
    if constexpr (std::endian::native == std::endian::little)
        std::memcpy(s->audio.data() + start, samples, bytes);
    else
        for (size_t i = 0; i < frames * 2; ++i)
        {
            const auto value = static_cast<uint16_t>(samples[i]);
            s->audio[start + 2 * i] = static_cast<uint8_t>(value);
            s->audio[start + 2 * i + 1] = static_cast<uint8_t>(value >> 8);
        }
    s->wake.notify_one();
    return drop ? BARISTA_REPLACED : BARISTA_OK;
}

barista_status barista_read_input(barista_session* s, barista_input* out)
{
    if (!s || !out) return BARISTA_INVALID_ARGUMENT;
    std::lock_guard lock(s->mutex);
    if (!s->stats.connected) return BARISTA_DISCONNECTED;
    if (!s->input || Clock::now() - s->received >= 500ms) return BARISTA_NO_DATA;
    *out = *s->input;
    return BARISTA_OK;
}

barista_status barista_request_keyboard(barista_session* s, uint32_t id, const char* title,
                                        const char* initial, uint32_t limit, int password)
{
    if (!s || !id || !title || !initial || !limit || limit > 1024 || (password != 0 && password != 1))
        return BARISTA_INVALID_ARGUMENT;
    try
    {
        std::string_view caption(title), text(initial);
        if (caption.size() > 256 || text.size() > 4096 || !wire::ValidText(caption, 256) ||
            !wire::ValidText(text, limit)) return BARISTA_INVALID_ARGUMENT;
        Bytes data(12 + caption.size() + text.size());
        wire::Put(data.data(), limit);
        wire::Put(data.data() + 4, static_cast<uint32_t>(password));
        wire::Put(data.data() + 8, static_cast<uint32_t>(caption.size()));
        std::memcpy(data.data() + 12, title, caption.size());
        std::memcpy(data.data() + 12 + caption.size(), initial, text.size());
        std::lock_guard lock(s->mutex);
        if (!s->stats.connected) return BARISTA_DISCONNECTED;
        const auto status = s->keyboard.Start({wire::KeyboardOpen, id, std::move(data)});
        if (status == BARISTA_OK)
        {
            s->keyboardLimit = limit;
            s->wake.notify_one();
        }
        return status;
    }
    catch (...) { return BARISTA_ERROR; }
}

barista_status barista_scan_nfc(barista_session* s, uint32_t id, uint32_t timeout_ms)
{
    if (!s || !id || timeout_ms < 1000 || timeout_ms > 60000) return BARISTA_INVALID_ARGUMENT;
    try
    {
        Bytes data(4);
        wire::Put(data.data(), timeout_ms);
        std::lock_guard lock(s->mutex);
        if (!s->stats.connected) return BARISTA_DISCONNECTED;
        if (!(s->stats.capabilities & BARISTA_CAP_NFC)) return BARISTA_UNSUPPORTED;
        const auto status = s->nfc.Start({wire::NfcScan, id, std::move(data)});
        if (status == BARISTA_OK) s->wake.notify_one();
        return status;
    }
    catch (...) { return BARISTA_ERROR; }
}

barista_status barista_cancel_keyboard(barista_session* s, uint32_t id)
{
    if (!s) return BARISTA_INVALID_ARGUMENT;
    std::lock_guard lock(s->mutex);
    const auto status = s->keyboard.Cancel(id);
    s->wake.notify_one();
    return status;
}

barista_status barista_cancel_nfc(barista_session* s, uint32_t id)
{
    if (!s) return BARISTA_INVALID_ARGUMENT;
    std::lock_guard lock(s->mutex);
    const auto status = s->nfc.Cancel(id);
    s->wake.notify_one();
    return status;
}

barista_status barista_poll_keyboard(barista_session* s, barista_keyboard_result* out)
{
    if (!s || !out) return BARISTA_INVALID_ARGUMENT;
    std::lock_guard lock(s->mutex);
    return s->keyboard.Poll(out);
}

barista_status barista_poll_nfc(barista_session* s, barista_nfc_result* out)
{
    if (!s || !out) return BARISTA_INVALID_ARGUMENT;
    std::lock_guard lock(s->mutex);
    return s->nfc.Poll(out);
}

} // extern "C"
