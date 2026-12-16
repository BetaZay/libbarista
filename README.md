# libbarista

Connect a desktop app to a Wii U GamePad through [Barista](https://github.com/ProjectBarista/Barista). The SDK handles service discovery, reconnects, video conversion, audio buffering and input decoding. It exposes a C99 interface and a move-only C++17 wrapper. The library itself builds with C++20.

Version 0.3.1 includes a standalone Linux media server and the client SDK. Both use the same private MUG1 protocol, including support for existing Barista installations. The C client ABI remains at version 1. Rebuild C++ engine consumers against the new headers and static library.

Apps link to `Barista::barista`. A Linux host serving a GamePad session links to `Barista::engine`. Barista owns pairing, the Wi-Fi adapter and physical device access.

| Platform | Connection |
| --- | --- |
| Linux | Connects to the local user's Barista session over a Unix socket. An explicit absolute socket path is also supported. |
| Windows | Uses the installed Barista service to discover and authenticate the loopback connection. Discovery tries `GetMediaSession` and falls back to `GetAppHook` when an older service reports an unknown method. |

The app can be a native Windows process. Running the radio directly on Windows without the guest remains separate work in Barista. No emulator source changes are needed to build or test this repo.

## Use the SDK

Point `CMAKE_PREFIX_PATH` at an extracted SDK or installation prefix. In your app's CMake project, add the following after creating your target.

```cmake
find_package(Barista CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Barista::barista)
```

On Windows, put `bin/barista.dll` beside the executable or on its DLL search path. On Linux, make the installed `libbarista.so.1` available to the runtime loader. The [examples](examples/CMakeLists.txt) build as an independent CMake project.

```cpp
#include <barista/barista.hpp>
#include <chrono>
#include <cstdio>
#include <thread>

int main()
{
    barista::GamePad pad;
    const auto status = pad.Open();
    if (status != BARISTA_OK) return 1;
    // In an app, perform this check on each update instead of sleeping.
    for (int attempt = 0; attempt < 500; ++attempt)
    {
        barista_input input{};
        if (pad.ReadInput(input) == BARISTA_OK)
        {
            std::printf("Buttons 0x%06x\n", unsigned(input.buttons));
            return 0;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return 2;
}
```

`Open` returns before the connection is ready. See the [C input reader](examples/input.c) for a bounded wait and the [C++ video example](examples/video.cpp) for a reusable RGB surface. Run the examples one at a time with a running Barista session. Both support `--version` without connecting.

## API behavior

The [C header](include/barista/barista.h) defines every status code, data layout and function. The [C++ header](include/barista/barista.hpp) calls the same exported symbols. C callers pass `BARISTA_ABI_VERSION` to `barista_open`. Mixing incompatible ABI versions fails before a session starts.

* **Lifecycle.** A session starts active. Use `barista_set_active` to pause media and clear rumble. Automatic or manual reconnect with `barista_reconnect` preserves the desired active state and idle art, drops stale media and input, resets capabilities and invalidates previous scans. The connection revision increments on reconnect. Stop calling the session before closing, moving or destroying its owner.
* **Discovery.** Use a null endpoint, an empty string or `barista://local`. Linux uses `/run/barista/media-<uid>.sock` by default and checks the socket owner and peer credentials. Windows checks the service pipe server PID and authenticates with the service-provided key. A connected transport does not guarantee that a physical GamePad is sending reports.
* **Input.** Poll `barista_read_input` for buttons, sticks, touch, acceleration, angular velocity and the original 128 bytes. Compare revision and sequence to recognize new samples. Samples expire after 500 ms. Motion falls back to nominal conversion if the engine omits its calibrated extension. No device calibration is changed.
* **Video.** Submit top-down RGB24 or RGBA32 with a byte stride or zero for tight packing. Alpha is ignored. Native 854×480 surfaces retain all visible pixels and extend their last column into the ten padded columns. Other dimensions from 1 to 8192 per axis scale to 864×480. Tight I420 accepts exactly 622,080 bytes in Y, U, V order at 864×480 and skips conversion.
* **Audio.** Submit 1 to 4,800 stereo frames of interleaved signed 16-bit PCM at 48 kHz. The queue keeps the newest 100 ms. Each stereo frame contains two samples.
* **Latency.** Media submission copies the caller's data and uses a nonblocking queue lock. Conversion and transport I/O run on a worker. An independent reader continues receiving input during blocked sends. The writer services PCM and controls between picture chunks. A single pending picture can be replaced while another is in flight.
* **Return codes.** `BARISTA_OK` and `BARISTA_REPLACED` both mean accepted. `BARISTA_BUSY` on media means no copy was queued. Skip the frame or retry later. Check `barista_get_stats` for progress, replacement counts, PCM drops and engine rejection. Counters are cumulative across connections. Output values are meaningful after a successful read.
* **Input callbacks.** Register `barista_set_input_callback` for every report, including its motion, sequence, local monotonic timestamp and connection revision. Copy the sample if you need to keep it. The receive thread calls your callback outside the session lock. Keep it brief. Unregister with a null callback before releasing the context. Close the session from another thread.
* **Idle art.** `barista_set_idle_frame` accepts the video formats above and converts once on the calling thread. Set it even before connecting. Barista displays it while inactive and falls back to its own picture on disconnect. Use `barista_idle_revision` to track changes and `barista_convert_i420` for standalone conversion.
* **Diagnostics.** `barista_get_connection_info` includes the resolved endpoint, availability, last input age in milliseconds, audio chunks sent, idle revision and the engine's last rejection message. On Linux, `barista_get_app_info` reads the socket owner's live lock metadata without changing it. Windows service discovery has no equivalent lock file and returns `BARISTA_UNSUPPORTED` for that query.
* **Keyboard.** Give each prompt a unique nonzero ID. Cancel the old ID and open its replacement immediately. Poll results in completion order and match IDs. The limit of 16 includes unread replies. Disconnect cancels outstanding prompts. Titles allow 256 UTF-8 bytes. Initial text allows 4,096 bytes and up to 1,024 Unicode scalars.

## NFC reads, presence checks and verified saves

The GamePad's built-in reader runs through the same media session on Linux and Windows. Check the capability bits again after reconnecting. A peer that omits the NFC advertisement or only advertises reading cannot accept a save. The SDK never switches to another reader or retries a write automatically.

1. Wait for `BARISTA_CAP_NFC`. Call `barista_scan_nfc` with a fresh nonzero ID and a discovery timeout of 1,000 to 60,000 ms. Poll `barista_poll_nfc` until a result is available. Each session allows one NFC request, including its unread reply.
2. Keep the complete `BARISTA_NFC_FOUND` result unchanged. It contains all 540 bytes of the NTAG215 image. To check presence, pass it to `barista_check_nfc` with a new ID. A different seven-byte UID returns `BARISTA_NFC_CHANGED`. A successful check replaces the prior scan.
3. With `BARISTA_CAP_NFC_WRITE`, pass the latest verified result and a separate, valid 540-byte amiibo save to `barista_write_nfc`. Keep the tag in place. Only bytes 17–18, 20–51 and 128–519 may differ, matching Barista's save policy. The caller supplies a correctly encoded save. The SDK does not generate game data or cryptographic fields.
4. `BARISTA_OK` means queued. Only a polled `BARISTA_NFC_WRITTEN` confirms a save. The engine checks the original tag, performs the save and reads it back. The SDK checks the next generation and all 540 returned bytes. Use that verified result for another save.

Cancellation before dispatch is local. After dispatch, `barista_cancel_nfc` asks the engine to cancel. A save already underway can finish successfully. Keep polling. A lost write reply, expired write deadline or mismatched readback yields `BARISTA_NFC_UNCONFIRMED`. Rescan before deciding what to do. A previous result cannot authorize a write after reconnection, a new scan or an unsuccessful operation.

The [NFC example](examples/nfc.cpp) has two explicit modes. `barista-nfc --read original.bin` creates a new backup without overwriting an existing file. **`barista-nfc --save original.bin updated.bin` requests a real physical save.** It first checks that the fresh scan matches the entire original file. Running the example with `--version` never opens a session.

## Optional Linux engine

Linux SDK builds include `Barista::engine` by default. This static C++20 library builds entirely from this repository. Include `<barista/engine.hpp>` and create a `barista::Engine`. The [server interface](engine/barista/engine.hpp) supplies raw input and calibrated motion, reads video, PCM and rumble, manages fallback artwork and serves keyboard requests. Supply an `api::NfcReader` that outlives the engine to serve NFC requests. The default constructor advertises no reader.

Start the engine with an absolute path in a directory controlled by the host. Only one app can connect at a time. The host can inspect `connected_app()` and call `Engine::read_app_lock(path, info)` to look up a live owner and remove a stale lock. Client metadata lookups are read-only. Pass the original keyboard command’s connection revision when replying, so text cannot reach a replacement client.

```cmake
find_package(Barista CONFIG REQUIRED COMPONENTS engine)
target_link_libraries(my_host PRIVATE Barista::engine)
```

To embed the SDK as a source dependency on Linux, set `BARISTA_BUILD_ENGINE` before adding the directory. Embedded builds omit packaging, tests and examples.

```cmake
set(BARISTA_BUILD_ENGINE ON)
add_subdirectory(dependencies/libbarista EXCLUDE_FROM_ALL)
target_link_libraries(my_host PRIVATE Barista::engine)
```

Both platforms expose the [C++20 motion, NFC and keyboard types](include/barista/engine/api) under `<barista/engine/api/>` through the client target. Include `<barista/engine/api/nfc_reader.h>` when implementing a reader.

The [loopback example](examples/engine.cpp) uses both targets on a private temporary socket with simulated input. Normal client applications need only `Barista::barista`.

## Build and test

Use CMake 3.20 or newer with a C++20 compiler. On Windows use Visual Studio 2022 with Desktop development with C++ and a recent Windows SDK including C++/WinRT. On Linux use GCC or Clang with POSIX threads.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release --parallel
ctest --test-dir build -C Release --output-on-failure
cmake --install build --config Release --prefix ./out/sdk
cmake -S examples -B build-consumer "-DCMAKE_PREFIX_PATH=$PWD/out/sdk"
cmake --build build-consumer --config Release
```

These commands use PowerShell or Bash. In Command Prompt, replace `$PWD` with `%CD%`. Add `-DBUILD_SHARED_LIBS=OFF` for a static build. To create a ZIP on Windows or a tarball on Linux, run `cpack -C Release` from the build directory.

The standard tests use local fixtures without a Wi-Fi adapter. The Linux suite includes a real socket, SDK client and engine, a synthetic NFC reader, verified writes, keyboard cancellation, competing connections and legacy protocol records. Set `-DBARISTA_BUILD_ENGINE=OFF` for a client-only Linux build. Optionally pass `-DBARISTA_SOURCE_DIR=/absolute/path/to/Barista` to compare test writes against Barista’s hardware-side NFC save checks. Only the test needs this path.

## Project scope

Pairing, adapter setup, radio streaming and the guest-free Windows backend belong to Barista. SDK tests and examples can run independently of emulator sources.

## License

Starting with version 0.3.1, libbarista uses the [BSD Zero Clause License](LICENSE) (`0BSD`). You can use, modify, statically or dynamically link, and redistribute the SDK in open source or commercial applications. The SDK requires neither attribution nor disclosure of your application's source code.

See [NOTICE.md](NOTICE.md) for source credits and the licensing history of earlier versions.
