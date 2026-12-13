// SPDX-License-Identifier: GPL-2.0-only

// A save is opt-in. It always starts with a fresh scan and checks the caller's
// original image before asking the engine to change a physical amiibo.
#include <barista/barista.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <string_view>
#include <thread>

namespace
{
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    using Image = std::array<uint8_t, BARISTA_NFC_BYTES>;

    bool Load(const char* path, Image& bytes)
    {
        std::ifstream file(path, std::ios::binary);
        return file.read(reinterpret_cast<char*>(bytes.data()), bytes.size()) &&
               file.peek() == std::char_traits<char>::eof() && !file.bad();
    }

    bool SaveNewFile(const char* path, const uint8_t* bytes)
    {
        // Exclusive creation prevents overwriting a backup.
        auto* file = std::fopen(path, "wbx");
        if (!file) return false;
        const auto count = std::fwrite(bytes, 1, BARISTA_NFC_BYTES, file);
        return std::fclose(file) == 0 && count == BARISTA_NFC_BYTES;
    }

    template<class Predicate>
    bool Wait(std::chrono::seconds timeout, Predicate done)
    {
        const auto deadline = Clock::now() + timeout;
        do
        {
            if (done()) return true;
            std::this_thread::sleep_for(10ms);
        } while (Clock::now() < deadline);
        return false;
    }

    int Error(const char* message)
    {
        std::fprintf(stderr, "%s\n", message);
        return 1;
    }
}

int main(int argc, char** argv)
{
    const std::string_view action = argc > 1 ? argv[1] : "";
    if (argc == 2 && action == "--version")
    {
        std::printf("libbarista ABI %u\n", unsigned(barista_abi_version()));
        return barista_abi_version() == BARISTA_ABI_VERSION ? 0 : 1;
    }
    const bool writing = argc == 4 && action == "--save";
    if (!writing && !(argc == 3 && action == "--read"))
        return Error("Use barista-nfc --read original.bin or barista-nfc --save original.bin updated.bin");

    Image expected{}, desired{};
    if (writing && (!Load(argv[2], expected) || !Load(argv[3], desired)))
        return Error("Both input files must be readable 540-byte images.");

    barista::GamePad pad;
    auto status = pad.Open();
    if (status != BARISTA_OK) return Error(barista_status_string(status));
    if (!Wait(5s, [&] { return pad.Capabilities() & BARISTA_CAP_NFC; }))
        return Error("No local Barista session advertised NFC.");
    if (writing && !(pad.Capabilities() & BARISTA_CAP_NFC_WRITE))
        return Error("This session supports reading only.");

    std::puts("Hold the amiibo on the GamePad until the operation finishes.");
    status = pad.ScanNfc(1, 15000);
    if (status != BARISTA_OK) return Error(barista_status_string(status));
    barista_nfc_result scan{};
    if (!Wait(32s, [&] { return pad.PollNfc(scan) == BARISTA_OK; }) || scan.outcome != BARISTA_NFC_FOUND)
        return Error("No complete tag image was received.");
    if (!writing)
    {
        if (!SaveNewFile(argv[2], scan.pages)) return Error("Could not create a new backup file.");
        std::puts("Saved 540 bytes.");
        return 0;
    }

    if (!std::equal(expected.begin(), expected.end(), scan.pages))
        return Error("The tag differs from the original file. No save was requested.");
    status = pad.WriteNfc(2, scan, desired.data(), desired.size());
    if (status != BARISTA_OK) return Error(barista_status_string(status));
    barista_nfc_result result{};
    if (!Wait(68s, [&] { return pad.PollNfc(result) == BARISTA_OK; }) ||
        result.id != 2 || result.outcome != BARISTA_NFC_WRITTEN)
        return Error("Save unverified. Read the tag again before deciding whether to retry.");
    std::puts("Save verified against the full image.");
    return 0;
}
