# libbarista

Connect a desktop app to a Wii U GamePad through [Barista](https://github.com/BetaZay/Barista). The SDK handles service discovery, reconnects, video conversion, audio buffering and input decoding. It exposes a C99 interface and a move-only C++17 wrapper. The library itself builds with C++20.

Version 0.1.0 is the first development release. Apps link to `Barista::barista`. The private transport speaks the AppHook protocol used by the existing engine. Barista owns pairing and the Wi-Fi adapter. The SDK needs no custom hardware, driver or additional server.

| Platform | First release |
| --- | --- |
| Linux | Connects to the local user's Barista session over a Unix socket. An explicit absolute socket path is also supported. |
| Windows | Uses the installed Barista service to discover and authenticate the loopback connection. The current service still uses its Linux guest. |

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

* **Lifecycle.** A session starts active. Use `barista_set_active` to pause media and clear rumble. Auto-reconnect preserves the desired active state, drops stale media and input, resets capabilities and cancels pending requests. The connection revision increments on reconnect. Stop calling the session before closing, moving or destroying its owner.
* **Discovery.** Use a null endpoint, an empty string or `barista://local`. Linux uses `/run/barista/media-<uid>.sock` by default and checks the socket owner and peer credentials. Windows checks the service pipe server PID and authenticates with the service-provided key. A connected transport does not guarantee that a physical GamePad is sending reports.
* **Input.** Poll `barista_read_input` for buttons, sticks, touch, acceleration, angular velocity and the original 128 bytes. Compare revision and sequence to recognize new samples. Samples expire after 500 ms. Motion falls back to nominal conversion if the engine omits its calibrated extension. No device calibration is changed.
* **Video.** Submit top-down RGB24 or RGBA32 with a byte stride or zero for tight packing. Alpha is ignored. Native 854×480 surfaces retain all visible pixels and extend their last column into the ten padded columns. Other dimensions from 1 to 8192 per axis scale to 864×480. Tight I420 accepts exactly 622,080 bytes in Y, U, V order at 864×480 and skips conversion.
* **Audio.** Submit 1 to 4,800 stereo frames of interleaved signed 16-bit PCM at 48 kHz. The queue keeps the newest 100 ms. Each stereo frame contains two samples.
* **Latency.** Media submission copies the caller's data and uses a nonblocking queue lock. Conversion and transport I/O run on a worker. An independent reader continues receiving input during blocked sends. The writer services PCM and controls between picture chunks. A single pending picture can be replaced while another is in flight.
* **Return codes.** `BARISTA_OK` and `BARISTA_REPLACED` both mean accepted. `BARISTA_BUSY` on media means no copy was queued. Skip the frame or retry later. Check `barista_get_stats` for progress, replacement counts, PCM drops and engine rejection. Counters are cumulative across connections. Output values are meaningful after a successful read.
* **Keyboard and NFC.** Use nonzero request IDs, then poll for the result. Only one outstanding request per feature is allowed until its reply is consumed. Keyboard titles allow 256 UTF-8 bytes and initial text allows 4,096 bytes and up to 1,024 Unicode scalars. NFC reads a 540-byte NTAG215 image only when `BARISTA_CAP_NFC` appears. This version does not expose tag writes.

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

The standard tests use local fixtures and no Wi-Fi adapter. On Linux, add `-DBARISTA_SOURCE_DIR=/absolute/path/to/Barista` to compile an optional integration test against a Barista checkout. It creates an isolated server and synthetic NFC reader and compares received frames with Barista's converter. No running engine is required.

## Scope and licensing

This SDK is a separate project. Existing Cemu and Azahar integrations continue using their current code until migrated. Shared-memory media and a guest-free Windows radio backend are future work. See [NOTICE.md](NOTICE.md) for upstream attribution and [LICENSE](LICENSE) for the GPL version 2 license.
