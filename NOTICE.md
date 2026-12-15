# License and attribution

Copyright © 2026 libbarista contributors. Upstream work remains copyright of its respective authors.

You may use, copy, modify and redistribute libbarista under the [GNU General Public License version 2 only](LICENSE) (`GPL-2.0-only`). The software comes without warranty, including any implied warranty of merchantability or fitness for a particular purpose.

## Upstream code and changes

On December 13, 2026, the libbarista contributors adapted [Barista revision `b41ece5`](https://github.com/ProjectBarista/Barista/tree/b41ece5e2b7221bd3d8889267d785b12f964fd1c) for an independent SDK. The files `gamepad_motion.h`, `keyboard_text.h` and `nfc.h` in `include/barista/engine/api` come from `core/api`. The `nfc_reader.h` include now points to its sibling `nfc.h` and `keyboard.h` collects the keyboard data types from `app_hook.h`. The private MUG1 codec, controller decoding, RGB conversion, Linux socket behavior, Windows service discovery, authenticated media stream and associated tests adapt the corresponding Barista client and protocol code. These adaptations use a C ABI, bounded client queues and separate receive and transmit paths. The project retains Barista's [GPL version 2 license text](LICENSE).

Touch coordinates use the report layout and calibration constants used by [Cemu's Barista integration](https://github.com/ProjectBarista/Cortado/blob/e4898fb4866f0126932620f3133b01facb11a0ed/src/Common/BaristaAppHook.cpp). The NFC client follows Barista's AppHook generation, tag and save validation rules. The Linux engine in `engine/engine.cpp` and `engine/nfc_session.hpp` adapts the server portions of `core/api/app_hook.cpp`, `app_hook_wire.h` and `app_hook_nfc.h` at the same revision. The SDK replaces the dual-purpose AppHook class with a server-only `barista::Engine`, shares the wire codec, lock reader and pixel conversion with the SDK client, and publishes metadata and artwork atomically. Tests in `tests/barista_server.cpp` and `tests/engine_protocol.cpp` adapt cases from Barista's `app_hook_tests.cpp`, `app_hook_nfc_tests.cpp` and `keyboard_ipc_tests.cpp`.
