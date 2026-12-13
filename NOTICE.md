# Attribution

libbarista uses the GNU General Public License version 2 supplied with [Barista](https://github.com/BetaZay/Barista/tree/b41ece5). See [LICENSE](LICENSE). Upstream work belongs to its respective authors.

The initial SDK draws on Barista revision `b41ece5`. The files `src/gamepad_motion.h` and `src/keyboard_text.h` come from `core/api`. The private MUG1 codec, controller decoding, RGB conversion, Linux socket behavior, Windows service discovery, authenticated media stream and associated tests adapt the corresponding Barista client and protocol code for an independent SDK. These adaptations use a C ABI, bounded client queues and separate receive and transmit paths.

Touch coordinates use the report layout and calibration constants used by [Cemu's Barista integration](https://github.com/BetaZay/Cemu/blob/e930e7b/src/Common/BaristaAppHook.cpp). The NFC client follows Barista's AppHook generation, tag and save validation rules. The optional Linux engine target compiles the server implementation from the chosen Barista checkout and installs its corresponding sources and license under `share/doc/libbarista/engine-source`.
