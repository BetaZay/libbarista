// SPDX-License-Identifier: GPL-2.0-only
// Adapted Barista's AppHook connection metadata parsing for libbarista on 2026-12-13. See NOTICE.md.

#include "info.hpp"
#include "transport.hpp"
#include <barista/barista.h>

#ifndef _WIN32
#include <array>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <limits>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace barista::detail
{
    std::string effective_endpoint(std::string_view endpoint)
    {
#ifdef _WIN32
        (void)endpoint;
        return "barista://local";
#else
        if (endpoint.empty() || endpoint == "barista://local")
            return "/run/barista/media-" + std::to_string(::geteuid()) + ".sock";
        return std::string(endpoint);
#endif
    }

    bool endpoint_available(const std::string& resolved) noexcept
    {
#ifdef _WIN32
        (void)resolved;
        return false;
#else
        struct stat info{};
        return valid_endpoint(resolved) && ::lstat(resolved.c_str(), &info) == 0 &&
               S_ISSOCK(info.st_mode) && (info.st_uid == ::geteuid() || info.st_uid == 0);
#endif
    }
}

#ifndef _WIN32
namespace
{
    template<class T>
    bool number(std::string_view value, T& out)
    {
        const auto end = value.data() + value.size();
        const auto result = std::from_chars(value.data(), end, out);
        return result.ec == std::errc{} && result.ptr == end;
    }

    template<size_t N>
    bool copy_text(std::string_view value, char (&out)[N])
    {
        if (value.size() >= N) return false;
        std::memcpy(out, value.data(), value.size());
        out[value.size()] = '\0';
        return true;
    }

    bool parse_lock(std::string_view text, barista_app_info& info)
    {
        if (text.find('\0') != std::string_view::npos) return false;
        while (!text.empty())
        {
            const auto newline = text.find('\n');
            auto line = text.substr(0, newline);
            text.remove_prefix(newline == std::string_view::npos ? text.size() : newline + 1);
            while (line.ends_with('\r') || line.ends_with(' ')) line.remove_suffix(1);
            const auto equal = line.find('=');
            if (equal == std::string_view::npos) continue;
            const auto key = line.substr(0, equal);
            const auto value = line.substr(equal + 1);
            if (key == "pid" && !number(value, info.pid)) return false;
            if (key == "uid" && !number(value, info.uid)) return false;
            if (key == "connected_at" && !number(value, info.connected_at)) return false;
            if (key == "last_seen" && !number(value, info.last_seen)) return false;
            if ((key == "app" || key == "name") && !copy_text(value, info.name)) return false;
            if ((key == "idle_logo" || key == "logo") && !copy_text(value, info.idle_logo)) return false;
        }

        // Match AppHook's five-second expiry and liveness check. Only the
        // service owns the lock and idle logo, even when the record is stale.
        if (!info.pid || info.pid > uint32_t(std::numeric_limits<pid_t>::max())) return false;
        const auto now = std::time(nullptr);
        if (info.last_seen && now > 0 && uint64_t(now) > info.last_seen &&
            uint64_t(now) - info.last_seen > 5)
            return false;
        return ::kill(static_cast<pid_t>(info.pid), 0) == 0 || errno == EPERM;
    }

    bool read_lock(const std::string& path, barista_app_info& info)
    {
        // The server publishes each complete record by atomic rename. Read
        // one descriptor and never follow a supplied lock or idle-logo link.
        const int fd = ::open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY);
        if (fd < 0) return false;
        struct stat file{};
        std::array<char, 4096> buffer;
        if (::fstat(fd, &file) != 0 || !S_ISREG(file.st_mode) ||
            (file.st_uid != ::geteuid() && file.st_uid != 0) ||
            file.st_size <= 0 || file.st_size > static_cast<off_t>(buffer.size()))
        {
            ::close(fd);
            return false;
        }
        ssize_t count;
        do
        {
            count = ::read(fd, buffer.data(), buffer.size());
        } while (count < 0 && errno == EINTR);
        ::close(fd);
        return count == file.st_size && parse_lock({buffer.data(), static_cast<size_t>(count)}, info);
    }
}
#endif

extern "C" barista_status barista_get_app_info(const char* endpoint, barista_app_info* out)
{
    if (!out) return BARISTA_INVALID_ARGUMENT;
    *out = {};
#ifdef _WIN32
    (void)endpoint;
    return BARISTA_UNSUPPORTED;
#else
    try
    {
        const std::string_view requested = endpoint ? endpoint : "";
        if (!barista::detail::valid_endpoint(requested)) return BARISTA_INVALID_ARGUMENT;
        barista_app_info info{};
        if (!read_lock(barista::detail::effective_endpoint(requested) + ".lock", info))
            return BARISTA_NO_DATA;
        *out = info;
        return BARISTA_OK;
    }
    catch (...) { return BARISTA_ERROR; }
#endif
}
