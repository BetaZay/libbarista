// SPDX-License-Identifier: GPL-2.0-only
// Adapted from Barista core/api/app_hook_nfc.h (b41ece5). See NOTICE.md.

#pragma once

#include "wire.hpp"
#include <barista/engine/api/nfc_reader.h>
#include <chrono>
#include <functional>
#include <utility>

namespace barista::wire
{
using api::NfcReader;
using api::NfcScanState;
using api::NfcWriteSupported;
using api::Ntag215Bytes;
enum class NfcOutcome : uint32_t
{
    Found = BARISTA_NFC_FOUND, Written = BARISTA_NFC_WRITTEN, NoTag = BARISTA_NFC_NO_TAG,
    Busy = BARISTA_NFC_BUSY, Failed = BARISTA_NFC_FAILED, Cancelled = BARISTA_NFC_CANCELLED
};

// Owns NFC requests and verified tag generations for one authenticated socket.
class NfcSession
{
    using Clock = std::chrono::steady_clock;
    using Send = std::function<bool(Type, uint32_t, std::span<const uint8_t>)>;
    struct Request
    {
        uint32_t id, generation;
        bool writing;
        Clock::time_point deadline;
    };
    NfcReader* reader;
    Send send;
    bool offered = false;
    std::optional<Request> pending;
    std::optional<uint32_t> verified;
    Clock::time_point nextCheck{};

    bool reply(uint32_t id, uint32_t generation, NfcOutcome outcome, std::span<const uint8_t> pages = {})
    {
        std::array<uint8_t, 8 + Ntag215Bytes> data;
        Put(data.data(), static_cast<uint32_t>(outcome));
        Put(data.data() + 4, generation);
        std::copy(pages.begin(), pages.end(), data.begin() + 8);
        return send(NfcReply, id, std::span(data).first(8 + pages.size()));
    }

public:
    NfcSession(NfcReader* reader, Send send) : reader(reader), send(std::move(send)) {}
    ~NfcSession() { if (pending) reader->cancel_nfc_scan(pending->generation); }
    NfcSession(const NfcSession&) = delete;
    NfcSession& operator=(const NfcSession&) = delete;

    bool offer()
    {
        if (offered) return true;
        offered = true;
        std::array<uint8_t, 4> flags{};
        Put(flags.data(), reader ? (NfcWriteSupported ? 3u : 1u) : 0u);
        return send(NfcCapabilities, 0, flags);
    }

    bool command(uint32_t type, uint32_t id, uint32_t offset, std::span<const uint8_t> data)
    {
        if (!offered || !reader || !id || offset) return false;
        if (type == NfcCancel)
        {
            if (!data.empty()) return false;
            if (!pending || pending->id != id) return true;
            const auto request = *pending;
            reader->cancel_nfc_scan(request.generation);
            // Once the physical write was submitted it must settle and be verified.
            if (request.writing) return true;
            pending.reset();
            return reply(id, request.generation, NfcOutcome::Cancelled);
        }
        if (type != NfcScan && type != NfcWrite) return false;
        const bool writing = type == NfcWrite;
        if (data.size() != (writing ? 4 + 2 * Ntag215Bytes : 4)) return false;
        const auto value = Get(data.data());
        if (!writing && (value < 1000 || value > 60000)) return false;
        if (pending)
            return pending->id != id && reply(id, 0, NfcOutcome::Busy);

        uint32_t generation;
        auto deadline = Clock::now();
        if (writing)
        {
            if (!NfcWriteSupported || verified != value ||
                !reader->start_nfc_write(value, data.subspan(4, Ntag215Bytes), data.subspan(4 + Ntag215Bytes)))
                return reply(id, 0, NfcOutcome::Failed);
            generation = value + 1u;
            deadline += std::chrono::seconds(55);
        }
        else
        {
            const auto started = reader->try_start_nfc_scan(static_cast<uint16_t>(value));
            if (!started) return reply(id, 0, NfcOutcome::Busy);
            generation = *started;
            deadline += std::chrono::milliseconds(value) + std::chrono::seconds(12);
        }
        verified.reset();
        pending = Request{id, generation, writing, deadline};
        nextCheck = {};
        return true;
    }

    bool poll()
    {
        if (!pending) return true;
        const auto now = Clock::now();
        if (now < nextCheck) return true;
        nextCheck = now + std::chrono::milliseconds(25);
        const auto request = *pending;
        const auto status = reader->nfc_scan();
        auto outcome = NfcOutcome::Failed;
        std::span<const uint8_t> pages;
        if (now >= request.deadline)
            reader->cancel_nfc_scan(request.generation);
        else if (status.generation == request.generation - 1u)
            return true; // Accepted; the worker has not started this generation yet.
        else if (status.generation == request.generation)
        {
            if (status.state == NfcScanState::Scanning || status.state == NfcScanState::Writing)
                return true;
            if (status.state == (request.writing ? NfcScanState::Written : NfcScanState::Found) &&
                status.tag && status.tag->pages.size() == Ntag215Bytes)
            {
                verified = request.generation;
                pages = status.tag->pages;
                outcome = request.writing ? NfcOutcome::Written : NfcOutcome::Found;
            }
            else if (status.state == NfcScanState::Cancelled)
                outcome = NfcOutcome::Cancelled;
            else if (!request.writing && status.state == NfcScanState::NotFound)
                outcome = NfcOutcome::NoTag;
        }
        pending.reset();
        return reply(request.id, request.generation, outcome, pages);
    }
};
}
