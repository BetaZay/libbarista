# License and attribution

Copyright © 2026 libbarista contributors. Upstream work remains copyright of its respective authors.

You may use, copy, modify and redistribute libbarista under the [GNU General Public License version 2 only](LICENSE) (`GPL-2.0-only`). The software comes without warranty, including any implied warranty of merchantability or fitness for a particular purpose.

## Upstream code and changes

On December 13, 2026, the libbarista contributors adapted [Barista revision `b41ece5`](https://github.com/BetaZay/Barista/tree/b41ece5e2b7221bd3d8889267d785b12f964fd1c) for an independent SDK. The files `src/gamepad_motion.h` and `src/keyboard_text.h` come unchanged from `core/api`. The private MUG1 codec, controller decoding, RGB conversion, Linux socket behavior, Windows service discovery, authenticated media stream and associated tests adapt the corresponding Barista client and protocol code. These adaptations use a C ABI, bounded client queues and separate receive and transmit paths. The project retains Barista's [GPL version 2 license text](LICENSE).

Touch coordinates use the report layout and calibration constants used by [Cemu's Barista integration](https://github.com/BetaZay/Cemu/blob/e930e7b/src/Common/BaristaAppHook.cpp). The NFC client follows Barista's AppHook generation, tag and save validation rules. The optional Linux engine target compiles the server implementation from the chosen Barista checkout and installs its corresponding sources and license under `share/doc/libbarista/engine-source`.
