// SPDX-License-Identifier: GPL-2.0-only
// Adapted from the Linux server in Barista core/api/app_hook.cpp (b41ece5).
// The SDK owns the wire codec and the server. See NOTICE.md.

#include <barista/engine.hpp>
#include "lock.hpp"
#include "nfc_session.hpp"
#include "pixels.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <utility>
#include <cerrno>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace barista
{
using namespace api;
using namespace wire;

namespace
{
using Clock = std::chrono::steady_clock;
constexpr size_t MaxAudioSamples = 4800 * 2; // 100 ms of stereo at 48 kHz.
static_assert(FrameBytes == BARISTA_I420_BYTES);

std::string get_process_name(pid_t pid)
{
    if (pid <= 0) return {};
    std::string comm_path = "/proc/" + std::to_string(pid) + "/comm";
    std::ifstream file(comm_path);
    if (!file) return {};
    std::string name;
    if (std::getline(file, name))
    {
        while (!name.empty() && (name.back() == '\n' || name.back() == '\r' || name.back() == ' '))
            name.pop_back();
        return name;
    }
    return {};
}

// Publish one complete record or image, without following a pre-existing link.
bool publish(const std::string& path, const void* data, size_t size, uid_t owner)
{
    auto tmp = path + ".XXXXXX";
    const int fd = mkostemp(tmp.data(), O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = (geteuid() != 0 || fchown(fd, owner, static_cast<gid_t>(-1)) == 0) &&
              fchmod(fd, 0644) == 0;
    size_t done = 0;
    while (ok && done < size)
    {
        const auto n = write(fd, static_cast<const uint8_t*>(data) + done, size - done);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        done += static_cast<size_t>(n);
    }
    ok = close(fd) == 0 && ok && done == size && rename(tmp.c_str(), path.c_str()) == 0;
    if (!ok) unlink(tmp.c_str());
    return ok;
}

void write_lock_file(const std::string& lock_path, const Engine::ConnectedAppInfo& info, uid_t allowed_uid)
{
    std::ostringstream ss;
    ss << "pid=" << info.pid << "\n";
    ss << "uid=" << info.uid << "\n";
    ss << "app=" << info.name << "\n";
    if (!info.idle_logo.empty())
        ss << "idle_logo=" << info.idle_logo << "\n";
    ss << "connected_at=" << info.connected_at << "\n";
    ss << "last_seen=" << info.last_seen << "\n";
    std::string content = ss.str();
    publish(lock_path, content.data(), content.size(), allowed_uid);
}
}

class Engine::Impl
{
public:
    explicit Impl(NfcReader* reader = nullptr) : reader(reader) {}
    NfcReader* const reader;
    std::atomic_bool stopping{false}, linked{false};
    std::thread worker;
    mutable std::mutex mutex;
    std::vector<uint8_t> video, idle, server_idle;
    std::deque<int16_t> audio;
    std::array<uint8_t, MotionInputBytes> pendingInput{};
    size_t pendingInputSize = 0;
    Clock::time_point heartbeat{};
    bool active = false, rumble = false;
    uint64_t idle_revision = 0, connection_revision = 0;
    std::deque<KeyboardCommand> keyboard_commands;
    std::deque<KeyboardResult> outgoing_results;
    int listener = -1;
    std::string path;
    dev_t socket_dev{};
    ino_t socket_ino{};
    uid_t allowed_uid = geteuid();
    ConnectedAppInfo client_info{};

    bool send_packet(int fd, Type type, uint32_t id, uint32_t offset, std::span<const uint8_t> payload)
    {
        std::array<uint8_t, Header + Chunk> storage;
        const auto packet = EncodeRecord(storage, type, id, offset, payload);
        if (packet.empty()) return false;
        const auto deadline = Clock::now() + std::chrono::milliseconds(100);
        do
        {
            const auto n = send(fd, packet.data(), packet.size(), MSG_DONTWAIT | MSG_NOSIGNAL);
            if (n == static_cast<ssize_t>(packet.size())) return true;
            if (errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) return false;
            pollfd p{fd, POLLOUT, 0}; poll(&p, 1, 2);
        } while (!stopping && Clock::now() < deadline);
        return false;
    }

    int accept_peer(ucred& cred) const
    {
        const int fd = accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (fd < 0) return -1;
        socklen_t size = sizeof(cred);
        if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &size) != 0 || size != sizeof(cred) ||
            (cred.uid != allowed_uid && cred.uid != 0))
        {
            close(fd);
            return -1;
        }
        return fd;
    }

    void reject(int fd, const ConnectedAppInfo& info)
    {
        const auto reason = "Busy: already connected to " + (info.name.empty() ? "another app" : info.name) +
                            " (PID " + std::to_string(info.pid) + ")";
        send_packet(fd, Reject, 0, 0, std::span(reinterpret_cast<const uint8_t*>(reason.data()), reason.size()));
        shutdown(fd, SHUT_WR);
        close(fd);
    }

    void session(int fd, const ucred& cred)
    {
        NfcSession nfc(reader, [&](Type type, uint32_t id, std::span<const uint8_t> data) {
            return send_packet(fd, type, id, 0, data);
        });
        std::vector<uint8_t> assembly;
        uint32_t assembly_id = 0, assembly_type = 0;
        bool peerSupportsMotion = false;
        auto last_received = Clock::now();
        const std::string lock_path = path + ".lock";

        ConnectedAppInfo current{};
        current.connected = true;
        current.pid = cred.pid;
        current.uid = cred.uid;
        current.name = get_process_name(cred.pid);
        if (current.name.empty()) current.name = "PID " + std::to_string(cred.pid);
        current.connected_at = static_cast<uint64_t>(std::time(nullptr));
        current.last_seen = current.connected_at;
        const std::string idle_path = path + ".idle.i420";
        {
            std::lock_guard lock(mutex);
            if (!idle.empty()) current.idle_logo = idle_path;
            client_info = current;
            ++connection_revision;
        }
        write_lock_file(lock_path, current, allowed_uid);
        linked = true;

        while (!stopping)
        {
            // Drain bounded control replies before processing the next batch of video.
            std::deque<KeyboardResult> results;
            {
                std::lock_guard lock(mutex);
                results.swap(outgoing_results);
            }
            bool sent = true;
            for (const auto& result : results)
            {
                std::vector<uint8_t> payload(4 + result.text.size());
                Put(payload.data(), static_cast<uint32_t>(result.outcome));
                std::copy(result.text.begin(), result.text.end(), payload.begin() + 4);
                sent &= send_packet(fd, KeyboardReply, result.id, 0, payload);
                if (!sent) break;
            }
            if (!sent || !nfc.poll()) break;

            std::array<uint8_t, MotionInputBytes> report;
            size_t size;
            {
                std::lock_guard lock(mutex);
                size = std::exchange(pendingInputSize, 0);
                if (size)
                {
                    if (!peerSupportsMotion) size = 128;
                    std::copy_n(pendingInput.begin(), size, report.begin());
                }
            }
            if (size && !send_packet(fd, Input, 0, 0, std::span(report).first(size))) break;
            if (Clock::now() - last_received > std::chrono::seconds(2)) break;

            auto now_sec = static_cast<uint64_t>(std::time(nullptr));
            if (now_sec != current.last_seen)
            {
                current.last_seen = now_sec;
                {
                    std::lock_guard lock(mutex);
                    client_info.last_seen = now_sec;
                }
                write_lock_file(lock_path, current, allowed_uid);
            }

            pollfd poll_fds[2] = {
                {fd, POLLIN, 0},
                {listener, POLLIN, 0}
            };
            poll(poll_fds, 2, 2);
            if ((poll_fds[0].revents & (POLLERR | POLLNVAL)) || ((poll_fds[0].revents & POLLHUP) && !(poll_fds[0].revents & POLLIN))) break;
            if (poll_fds[1].revents & POLLIN)
            {
                ucred peer{};
                const int other = accept_peer(peer);
                if (other >= 0) reject(other, current);
            }

            // Bound each batch so outgoing input cannot starve.
            bool valid = true;
            for (unsigned batch = 0; batch < 64; ++batch)
            {
                std::array<uint8_t, Header + Chunk> packet;
                const auto n = recv(fd, packet.data(), packet.size(), MSG_DONTWAIT | MSG_TRUNC);
                if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) break;
                if (n < static_cast<ssize_t>(Header) || n > static_cast<ssize_t>(packet.size()) || Get(packet.data()) != Magic)
                { valid = false; break; }
                last_received = Clock::now();
                const auto type = Get(packet.data() + 4), id = Get(packet.data() + 8), offset = Get(packet.data() + 12);
                const auto payload = std::span(packet).subspan(Header, n - Header);
                if (type == Video || type == Idle)
                {
                    if (offset == 0) { assembly.clear(); assembly_id = id; assembly_type = type; }
                    if (id != assembly_id || type != assembly_type || offset != assembly.size() ||
                        payload.empty() || offset + payload.size() > FrameBytes) { valid = false; break; }
                    if (offset == 0) assembly.reserve(FrameBytes);
                    assembly.insert(assembly.end(), payload.begin(), payload.end());
                    if (assembly.size() == FrameBytes)
                    {
                        if (type == Idle)
                        {
                            if (publish(idle_path, assembly.data(), assembly.size(), allowed_uid))
                                current.idle_logo = idle_path;
                            write_lock_file(lock_path, current, allowed_uid);
                            std::lock_guard lock(mutex);
                            idle = std::move(assembly);
                            client_info.idle_logo = current.idle_logo;
                            ++idle_revision;
                        }
                        else
                        {
                            std::lock_guard lock(mutex);
                            video.swap(assembly); // Reuse the previous picture for the next upload.
                        }
                        assembly.clear();
                    }
                }
                else if (type == Active && payload.size() == 1 && payload[0] <= 1)
                {
                    peerSupportsMotion = id == MotionCapability;
                    if (offset == NfcCapability && !nfc.offer()) { valid = false; break; }
                    std::lock_guard lock(mutex);
                    active = payload[0]; heartbeat = Clock::now();
                    if (!active) { audio.clear(); video.clear(); }
                }
                else if (type == NfcScan || type == NfcWrite || type == NfcCancel)
                {
                    if (!nfc.command(type, id, offset, payload)) { valid = false; break; }
                }
                else if (type == Pcm && payload.size() % 4 == 0)
                {
                    std::lock_guard lock(mutex);
                    if (active)
                        for (size_t i = 0; i < payload.size(); i += 2)
                            audio.push_back(static_cast<int16_t>(uint16_t(payload[i]) | uint16_t(payload[i + 1]) << 8));
                    while (audio.size() > MaxAudioSamples) audio.pop_front();
                }
                else if (type == Rumble && payload.size() == 1 && payload[0] <= 1)
                {
                    std::lock_guard lock(mutex);
                    rumble = payload[0] != 0;
                }
                else if (type == KeyboardOpen || type == KeyboardCancel)
                {
                    KeyboardCommand command;
                    command.request.id = id;
                    command.cancel = type == KeyboardCancel;
                    if (!id || offset != 0 || (command.cancel && !payload.empty()) ||
                        (!command.cancel && payload.size() < 12)) { valid = false; break; }
                    if (!command.cancel)
                    {
                        const auto titleSize = Get(payload.data() + 8);
                        const auto flags = Get(payload.data() + 4);
                        if (titleSize > payload.size() - 12 || flags > 1) { valid = false; break; }
                        command.request.maxCharacters = Get(payload.data());
                        command.request.password = flags != 0;
                        command.request.title.assign(reinterpret_cast<const char*>(payload.data() + 12), titleSize);
                        command.request.initialText.assign(reinterpret_cast<const char*>(payload.data() + 12 + titleSize), payload.size() - 12 - titleSize);
                        const auto& request = command.request;
                        if (!request.maxCharacters || request.maxCharacters > 1024 || request.title.size() > 256 ||
                            request.initialText.size() > 4096 || !ValidText(request.title, 256) ||
                            !ValidText(request.initialText, request.maxCharacters)) { valid = false; break; }
                    }
                    std::lock_guard lock(mutex);
                    if (keyboard_commands.size() >= 16) { valid = false; break; }
                    command.connectionRevision = connection_revision;
                    keyboard_commands.push_back(std::move(command));
                }
                else { valid = false; break; }
            }
            if (!valid) break;
        }
        close(fd);
        unlink(lock_path.c_str());
        std::lock_guard lock(mutex);
        ++connection_revision;
        keyboard_commands.clear();
        outgoing_results.clear();
        client_info = {};
        audio.clear();
        video.clear();
        pendingInputSize = 0;
        active = rumble = false;
        heartbeat = {};
        linked = false;
    }

    void run()
    {
        while (!stopping)
        {
            pollfd p{listener, POLLIN, 0};
            if (poll(&p, 1, 100) <= 0 || !(p.revents & POLLIN)) continue;
            ucred cred{};
            const int fd = accept_peer(cred);
            if (fd < 0) continue;
            ConnectedAppInfo owner;
            if (Engine::read_app_lock(path, owner))
            {
                reject(fd, owner);
                continue;
            }
            int buf_size = 2 * 1024 * 1024;
            setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &buf_size, sizeof(buf_size));
            setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &buf_size, sizeof(buf_size));
            session(fd, cred);
        }
    }
};

Engine::Engine() : m_impl(std::make_unique<Impl>()) {}
Engine::Engine(NfcReader& reader) : m_impl(std::make_unique<Impl>(&reader)) {}
Engine::~Engine() { stop(); }

bool Engine::start(const std::string& path, std::string& error)
{
    if (m_impl->worker.joinable()) { error = "Engine already started"; return false; }
    if (path.empty() || path.find('\0') != std::string::npos || path.size() >= sizeof(sockaddr_un::sun_path)) { error = "invalid media socket path"; return false; }
    auto& s = *m_impl; s.path = path; s.stopping = false;
    s.allowed_uid = geteuid();
    // Never unlink a pre-existing endpoint: another daemon may own it.
    s.listener = socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    sockaddr_un address{}; address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.c_str(), path.size() + 1);
    if (s.listener < 0 || bind(s.listener, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0)
    {
        error = "media socket bind: " + std::string(std::strerror(errno));
        if (s.listener >= 0) close(s.listener);
        s.listener = -1; return false;
    }
    struct stat info{}; lstat(path.c_str(), &info); s.socket_dev = info.st_dev; s.socket_ino = info.st_ino;
    if (geteuid() == 0)
    {
        const char* uid = std::getenv("BARISTA_CLIENT_UID");
        if (!uid) uid = std::getenv("SUDO_UID");
        if (uid)
        {
            char* end = nullptr; const auto value = std::strtoul(uid, &end, 10);
            if (*uid && end && !*end && value <= UINT32_MAX) s.allowed_uid = static_cast<uid_t>(value);
        }
    }
    if (chown(path.c_str(), s.allowed_uid, static_cast<gid_t>(-1)) != 0 || chmod(path.c_str(), 0600) != 0 || listen(s.listener, 1) != 0)
    { error = "media socket permissions/listen: " + std::string(std::strerror(errno)); stop(); return false; }
    s.worker = std::thread([&s] { s.run(); });
    return true;
}

void Engine::stop()
{
    auto& s = *m_impl; s.stopping = true;
    if (s.worker.joinable()) s.worker.join();
    if (s.listener >= 0)
    {
        close(s.listener); s.listener = -1;
        struct stat info{};
        if (lstat(s.path.c_str(), &info) == 0 && info.st_dev == s.socket_dev && info.st_ino == s.socket_ino)
        {
            unlink((s.path + ".lock").c_str());
            unlink((s.path + ".idle.i420").c_str());
            unlink(s.path.c_str());
        }
        std::lock_guard lock(s.mutex);
        s.idle.clear();
    }
}

bool Engine::connected() const { return m_impl->linked; }

bool Engine::set_idle_frame(std::span<const uint8_t> i420)
{
    if (!i420.empty() && i420.size() != FrameBytes) return false;
    std::lock_guard lock(m_impl->mutex);
    m_impl->server_idle.assign(i420.begin(), i420.end());
    return true;
}

void Engine::submit_input(std::span<const uint8_t> report)
{
    if (report.size() != 128) return;
    std::lock_guard lock(m_impl->mutex);
    std::copy(report.begin(), report.end(), m_impl->pendingInput.begin());
    m_impl->pendingInputSize = report.size();
}

void Engine::submit_input(std::span<const uint8_t> report, const GamePadMotion& motion)
{
    if (report.size() != 128) return;
    const auto bytes = EncodeInput(report.first<128>(), motion);
    std::lock_guard lock(m_impl->mutex);
    m_impl->pendingInput = bytes;
    m_impl->pendingInputSize = bytes.size();
}

bool Engine::read_keyboard_command(KeyboardCommand& command)
{
    std::lock_guard lock(m_impl->mutex);
    if (m_impl->keyboard_commands.empty()) return false;
    command = std::move(m_impl->keyboard_commands.front()); m_impl->keyboard_commands.pop_front();
    return true;
}

bool Engine::submit_keyboard_result(const KeyboardResult& result, uint64_t revision)
{
    std::vector<uint32_t> characters;
    if (!result.id || static_cast<uint32_t>(result.outcome) > 2 || result.text.size() > 4096 ||
        !Utf8Characters(result.text, characters) || characters.size() > 1024 ||
        (result.outcome != KeyboardOutcome::Submitted && !result.text.empty())) return false;
    std::lock_guard lock(m_impl->mutex);
    if (!m_impl->linked || m_impl->connection_revision != revision ||
        m_impl->outgoing_results.size() >= 16) return false;
    m_impl->outgoing_results.push_back(result);
    return true;
}

uint64_t Engine::connection_revision() const
{
    std::lock_guard lock(m_impl->mutex);
    return m_impl->connection_revision;
}

bool Engine::read_rumble() const
{
    std::lock_guard lock(m_impl->mutex);
    return m_impl->linked && m_impl->active && m_impl->rumble &&
        Clock::now() - m_impl->heartbeat < std::chrono::seconds(1);
}

bool Engine::read_video(std::span<uint8_t> i420, bool& active)
{
    if (i420.size() != FrameBytes) return false;
    std::lock_guard lock(m_impl->mutex);
    active = m_impl->linked && m_impl->active && Clock::now() - m_impl->heartbeat < std::chrono::seconds(1);
    const auto& idle = (m_impl->linked && !m_impl->idle.empty()) ? m_impl->idle :
                       (!m_impl->server_idle.empty() ? m_impl->server_idle : m_impl->idle);
    const auto& frame = active && !m_impl->video.empty() ? m_impl->video : idle;
    if (frame.size() != FrameBytes) return false;
    std::copy(frame.begin(), frame.end(), i420.begin()); return true;
}

void Engine::read_pcm(std::span<uint8_t> output)
{
    std::fill(output.begin(), output.end(), 0);
    std::lock_guard lock(m_impl->mutex);
    if (!m_impl->linked || !m_impl->active || Clock::now() - m_impl->heartbeat > std::chrono::seconds(1))
    { m_impl->audio.clear(); return; }
    for (size_t i = 0; i + 3 < output.size() && m_impl->audio.size() >= 2; i += 4)
        for (size_t channel = 0; channel < 2; ++channel)
        {
            uint16_t v = static_cast<uint16_t>(m_impl->audio.front()); m_impl->audio.pop_front();
            output[i + channel * 2] = v; output[i + channel * 2 + 1] = v >> 8;
        }
}

Engine::ConnectedAppInfo Engine::connected_app() const
{
    std::lock_guard lock(m_impl->mutex);
    return m_impl->client_info;
}

uint64_t Engine::idle_revision() const
{
    std::lock_guard lock(m_impl->mutex);
    return m_impl->idle_revision;
}

bool Engine::read_app_lock(const std::string& socket_path, ConnectedAppInfo& info)
{
    info = {};
    if (socket_path.empty() || socket_path.find('\0') != std::string::npos) return false;
    struct stat socket{};
    const auto owner = lstat(socket_path.c_str(), &socket) == 0 && S_ISSOCK(socket.st_mode)
        ? socket.st_uid : geteuid();
    const auto path = socket_path + ".lock";
    struct stat before{};
    if (lstat(path.c_str(), &before) || !S_ISREG(before.st_mode) ||
        (before.st_uid != owner && before.st_uid != 0)) return false;
    barista_app_info record{};
    if (!detail::read_lock(path, record, owner))
    {
        // An atomic refresh may have replaced a stale lock while we read it.
        struct stat after{};
        if (lstat(path.c_str(), &after) == 0 && before.st_dev == after.st_dev && before.st_ino == after.st_ino)
            unlink(path.c_str());
        return false;
    }
    info = {true, record.pid, record.uid, record.name, record.idle_logo, record.connected_at, record.last_seen};
    return true;
}

std::vector<uint8_t> Engine::rgb_to_i420(std::span<const uint8_t> rgb, unsigned width, unsigned height)
{
    if (width > 8192 || height > 8192 || rgb.size() != size_t(width) * height * 3) return {};
    return detail::convert_video({BARISTA_RGB24, width, height, rgb.data(), rgb.size(), 0});
}
}
