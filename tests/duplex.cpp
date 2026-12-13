// SPDX-License-Identifier: GPL-2.0-only

#include <barista/barista.hpp>
#include "transport.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace
{
    using namespace std::chrono_literals;

    void require(bool condition, const char* message)
    {
        if (!condition) throw std::runtime_error(message);
    }

    template<class Predicate>
    void await(Predicate ready, const char* reason)
    {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!ready())
        {
            require(std::chrono::steady_clock::now() < deadline, reason);
            std::this_thread::sleep_for(1ms);
        }
    }

    template<class Submit>
    void submit(Submit call, barista_status expected, const char* reason)
    {
        barista_status status = BARISTA_BUSY;
        await([&] { return (status = call()) != BARISTA_BUSY; }, reason);
        require(status == expected, reason);
    }

    struct Peer
    {
        std::mutex mutex;
        std::condition_variable changed;
        bool stopped = false, timed_out = false;
        bool stall_video = true, writing = false, reading = false;
        bool input_pending = false, active = false, rumble = false, pcm = false;
        std::vector<uint8_t> frames;
    } peer;

    class MemoryConnection final : public barista::detail::Connection
    {
    public:
        bool send(std::span<const uint8_t> record) override
        {
            if (record.size() < 17) return false;
            std::unique_lock lock(peer.mutex);
            if (peer.stopped) return false;
            const auto type = record[4];
            if (type == 1)
            {
                // Block the first chunk until explicitly released. A timeout
                // turns a stuck public call into a test failure instead of a hang.
                if (peer.stall_video)
                {
                    peer.writing = true;
                    if (!peer.changed.wait_for(lock, 6s, [] { return peer.stopped || !peer.stall_video; }))
                        peer.timed_out = true;
                    peer.writing = false;
                    if (peer.stopped || peer.timed_out) return false;
                }
                const uint32_t offset = record[12] | uint32_t(record[13]) << 8 |
                                        uint32_t(record[14]) << 16 | uint32_t(record[15]) << 24;
                if (offset + record.size() - 16 == BARISTA_I420_BYTES)
                    peer.frames.push_back(record.back());
            }
            if (type == 3 && record[16] == 1) peer.active = true;
            if (type == 7 && record[16] == 1) peer.rumble = true;
            if (type == 4 && record.size() == 20 && record[16] == 0x34 && record[17] == 0x12 &&
                record[18] == 0xfe && record[19] == 0xff) peer.pcm = true;
            return true;
        }

        bool receive(std::span<uint8_t> buffer, size_t& size) override
        {
            std::unique_lock lock(peer.mutex);
            peer.reading = true;
            if (!peer.changed.wait_for(lock, 6s, [] { return peer.stopped || peer.input_pending; }))
                peer.timed_out = true;
            peer.reading = false;
            if (peer.stopped || peer.timed_out || buffer.size() < 144) return false;
            peer.input_pending = false;
            size = 16 + 128;
            std::fill_n(buffer.begin(), size, uint8_t{0});
            const uint8_t header[]{'M', 'U', 'G', '1', 5};
            std::copy_n(header, sizeof(header), buffer.begin());
            buffer[16] = 0x12;
            buffer[17] = 0x34;
            buffer[18] = 0x80;
            return true;
        }

        void shutdown() noexcept override
        {
            std::lock_guard lock(peer.mutex);
            peer.stopped = true;
            peer.changed.notify_all();
        }
    };

    void run()
    {
        barista::GamePad owner;
        require(owner.Open("memory") == BARISTA_OK, "open");
        require(owner.Open("memory") == BARISTA_BUSY, "duplicate open");
        barista::GamePad lifetime(std::move(owner));
        auto* session = lifetime.NativeHandle();
        require(session && !owner.NativeHandle(), "move ownership");
        await([&] {
            if (!barista_connected(session)) return false;
            std::lock_guard lock(peer.mutex);
            return peer.active;
        }, "default active announcement");

        std::vector<uint8_t> pixels(BARISTA_I420_BYTES);
        const barista_video_frame frame{BARISTA_I420, 864, 480, pixels.data(), pixels.size(), 0};
        const auto picture = [&](uint8_t value, barista_status expected) {
            std::fill(pixels.begin(), pixels.end(), value);
            submit([&] { return barista_submit_video(session, &frame); }, expected, "submit video");
        };
        const auto both_blocked = [] {
            std::lock_guard lock(peer.mutex);
            return peer.writing && peer.reading;
        };
        struct Samples
        {
            barista::GamePad* pad;
            std::atomic_bool delivered{false};
        } samples{&lifetime};
        require(lifetime.SetInputCallback([](const barista_input* sample, void* user) {
            auto& state = *static_cast<Samples*>(user);
            barista_input latest{};
            // The callback can read the sample and unregister itself.
            state.delivered = state.pad->ReadInput(latest) == BARISTA_OK &&
                sample->sequence == 0x1234 && latest.received_ns == sample->received_ns &&
                latest.revision == sample->revision && state.pad->SetInputCallback(nullptr) == BARISTA_OK;
        }, &samples) == BARISTA_OK, "register input callback");
        picture(1, BARISTA_OK);
        await(both_blocked, "reader and writer did not overlap");
        {
            std::lock_guard lock(peer.mutex);
            peer.input_pending = true;
            peer.changed.notify_all();
        }
        barista_input input{};
        await([&] { return barista_read_input(session, &input) == BARISTA_OK; }, "input stalled behind video");
        require(input.sequence == 0x1234 && input.buttons == 0x8000, "input corrupted");
        await([&] { return samples.delivered.load(); }, "callback blocked behind video or session lock");

        picture(2, BARISTA_OK);
        picture(3, BARISTA_REPLACED);
        std::fill(pixels.begin(), pixels.end(), uint8_t{0xff});
        const int16_t audio[]{0x1234, -2};
        submit([&] { return barista_submit_audio(session, audio, 1); }, BARISTA_OK, "submit audio");
        submit([&] { return barista_set_rumble(session, 1); }, BARISTA_OK, "set rumble");
        {
            std::lock_guard lock(peer.mutex);
            require(peer.writing && !peer.timed_out, "a public call waited for the writer");
            peer.stall_video = false;
            peer.changed.notify_all();
        }
        await([] {
            std::lock_guard lock(peer.mutex);
            return peer.frames.size() >= 2 && peer.rumble && peer.pcm;
        }, "video, rumble or PCM did not drain");
        {
            std::lock_guard lock(peer.mutex);
            require(peer.frames == std::vector<uint8_t>{1, 3}, "wrong pending frame or retained caller buffer");
            peer.stall_video = true;
        }
        picture(4, BARISTA_OK);
        await(both_blocked, "close requires both I/O directions blocked");
        barista_stats stats{};
        require(lifetime.Stats(stats) == BARISTA_OK && stats.frames_sent == 2 && stats.frames_replaced == 1 &&
                stats.input_reports == 1 && stats.revision == 1, "incorrect activity counters");
        barista_connection_info details{};
        require(lifetime.ConnectionInfo(details) == BARISTA_OK && details.revision == 1 &&
                details.connected && details.audio_chunks_sent == 1 && details.last_input_ms_ago >= 0,
                "incorrect connection diagnostics");
        const std::vector<int16_t> full(4800 * 2, 0);
        submit([&] { return lifetime.SubmitAudio(full.data(), 4800); }, BARISTA_OK, "full PCM queue");
        submit([&] { return lifetime.SubmitAudio(audio, 1); }, BARISTA_REPLACED, "PCM queue overflow");
        require(lifetime.Stats(stats) == BARISTA_OK && stats.audio_frames_dropped == 1, "PCM drop counter");
        lifetime.Close();
        std::lock_guard lock(peer.mutex);
        require(peer.stopped && !peer.timed_out && !peer.reading && !peer.writing, "close did not wake both operations");
    }
}

namespace barista::detail
{
    bool valid_endpoint(std::string_view endpoint) noexcept
    {
        return endpoint == "memory";
    }

    std::unique_ptr<Connection> connect_transport(const std::string&, const std::atomic_bool&)
    {
        return std::make_unique<MemoryConnection>();
    }
}

int main()
try
{
    run();
}
catch (const std::exception& error)
{
    std::fprintf(stderr, "duplex: %s\n", error.what());
    return 1;
}
