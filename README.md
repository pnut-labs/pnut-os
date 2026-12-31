# pnut-os

An operating system for small phones, built on Apache NuttX. It runs on
the LilyGo T-Deck Max (an ESP32-S3, a 240 × 320 e-paper screen, a
keyboard, an LTE modem, Wi-Fi, LoRa and GNSS), and in NuttX's simulator
and Espressif's QEMU. It is written from its design, the RFCs in
[pnut-labs/design](https://github.com/pnut-labs/design), which say what
each part does and why.

- **Docs:** <https://pnut-labs.github.io/docs/>: how it is built and
  tested, how its programs talk, the interfaces, the traps.
- **Work:** the [issues](https://github.com/pnut-labs/pnut-os/issues).
- **Taking part:** [CONTRIBUTING.md](CONTRIBUTING.md). AI coding agents,
  and people working with one: [AGENTS.md](AGENTS.md). Security
  problems: [SECURITY.md](SECURITY.md).

## What is in it

**Services,** in a few programs that NxInit starts
(`etc/init.d/pnut.rc`, `etc/pnut/programs`; RFC 0007):

| Program | Services |
|---|---|
| `pnut_system` | Board, Service states, Settings, Time and alarms, Power, the log, Notifications, the firmware's confirmation after an update |
| `pnut_telephony` | Telephony: the modem, the SIM, calls, SMS, mobile data |
| `pnut_network` | Network, Wi-Fi |
| `pnut_data` | Messages, Contacts and the call history, Storage (memory cards) |
| `pnut_media` | Haptics; Audio: the built-in sounds, a stream of MP3 over http://, the volumes |
| `pnut_radios` | Radio (LoRa) |
| `pnut_mesh` | the mesh layer, between Messages and the LoRa meshes (RFC 0039): being built |
| `pnut_meshcore` | the MeshCore mesh on the LoRa radio, for the mesh layer: being built |
| `pnut_sensors` | Location (GNSS), Motion |
| `pnut_ui` | the system UI, Input |

**The system UI** (RFC 0019) draws on the e-paper screen with LVGL:
Home, Menu, Settings, the notifications, the SIM PIN, and every app's
screens, which apps describe in its templates.

**Native apps** (RFC 0037), each a program of its own that the system UI
starts: Messages, Phone (with Contacts), Calendar, Reminders, Notes,
Clock, Files, Calculator, Radio (internet radio), Weather, Twofold and
Chess, in `src/apps/`.

**The shell's commands** for developers, in `src/commands/` (RFC 0012).

The system UI and the apps are built for the T-Deck Max. The `sim` and
`qemu` targets build the system and data programs and the shell's
commands, without a screen; the system UI's tests draw it on the
computer. `sim` builds the radios program and the two of the mesh too,
with a simulated LoRa radio: copies of the simulator started in one
folder hear each other.

**Planned:** WebAssembly apps. RFC 0008 (the runtime), RFC 0009
(packages) and RFC 0021 (the SDK) are accepted; none of it is built yet.

## Getting the tree

NuttX and nuttx-apps are submodules, the forks
[pnut-labs/nuttx](https://github.com/pnut-labs/nuttx) and
[pnut-labs/nuttx-apps](https://github.com/pnut-labs/nuttx-apps), pinned
to the commits pnut-os is tested with:

```sh
git clone --recursive https://github.com/pnut-labs/pnut-os.git
```

After a pull that moves them, run `git submodule update`. `make <target>`
warns when they differ from the commits pnut-os records.

## What you need

| For | You need |
|---|---|
| every target | GNU make; kconfig-frontends; Python 3.11 or later with kconfiglib; genromfs and xxd; protoc and Python's protobuf; curl, unzip and the network: the build fetches nanopb, and nuttx-apps fetches libsodium and, for `sim` and `tdeck-max`, Mbed TLS, each pinned and checked against its SHA-256 |
| `sim` | gcc, zlib's headers |
| `qemu`, `tdeck-max` | Espressif's toolchain `xtensa-esp-elf` 14.2 (GCC 15 does not build the ESP HAL); esptool; for `make qemu run`, Espressif's QEMU, which has the `esp32s3` machine |
| `tdeck-max` | the system UI's Python packages (below); CMake (and Ninja, if there) and MCUboot's `imgtool` (`pip install imgtool`); the network while it builds, for minimp3, LVGL, the IMU's firmware and MCUboot's sources, each pinned |
| `make test`, `make screens` | Python 3.11 or later; protoc and Python's protobuf; cmocka, libsodium and Mbed TLS; the system UI's Python packages; curl and the network the first time (LVGL, nanopb, minimp3, each pinned and checked). Not the submodules (`test_uc8253`, the e-paper driver's, runs only where `nuttx` is checked out; CI's unit job does not run it) |
| `make style` | the submodules checked out: `nxstyle` is built from `nuttx` |
| `tools/device/` | pyserial |

On Debian or Ubuntu:

```sh
apt install kconfig-frontends python3-kconfiglib genromfs xxd curl unzip \
  protobuf-compiler python3-protobuf zlib1g-dev libcmocka-dev \
  libsodium-dev libmbedtls-dev
```

The system UI's fonts and icons are made with freetype-py and PyMuPDF,
pinned in `tools/requirements.txt`, by the Python that `UI_PYTHON` names
(`PYTHON` by default). A venv outside the tree works:

```sh
python3 -m venv "$HOME/.cache/pnut-ui"
"$HOME/.cache/pnut-ui/bin/pip" install -r tools/requirements.txt
make test UI_PYTHON="$HOME/.cache/pnut-ui/bin/python3"
```

ESP-IDF's Python environment has a kconfiglib of its own that cannot read
NuttX's Kconfig. When it comes first on the `PATH`, name another Python:
`make tdeck-max PYTHON=/usr/bin/python3`.

## Building

| Command | Does |
|---|---|
| `make <target>` | configures NuttX for the target, and builds it |
| `make <target> run` | builds it, then runs it: `sim` on the computer (`poweroff` leaves), `qemu` in QEMU (Ctrl-A X leaves) |
| `make <target> flash` | builds it, then writes it to the device |
| `make test` | the unit tests on the computer, the system UI's screens compared with `tests/screens`, the tools' tests, the translations checked |
| `make <target> test` | builds it, then runs the tests inside it: `sim` runs libpnut's and the system program's tests in the simulator, then has two copies of it hear each other over the simulated LoRa radio, and talk over MeshCore, about two minutes |
| `make screens` | writes the screens the UI's tests draw into `tests/screens`; look at them before committing |
| `make gen` | generates the interfaces' code from `proto/` into `build/gen` (every build does it when they change) |
| `make style` | checks the C code with NuttX's `nxstyle` |
| `make tdeck-max ram-check` | builds it, then checks that no object of `src/` keeps more than 1024 bytes of statics in the internal RAM; `make ram-check` checks the last build |
| `make po`, `make packs` | writes newly marked strings into the catalogues in `po/`; builds the language packs |
| `make clean` | removes the build |

| Target | Is |
|---|---|
| `sim` | NuttX's simulator, `sim:nsh` |
| `qemu` | the ESP32-S3 in Espressif's QEMU, `esp32s3-devkit:qemu_debug` |
| `tdeck-max` | the LilyGo T-Deck Max, `lilygo-tdeck-max:full`, flashed over USB (`ESPTOOL_PORT`, `/dev/ttyACM0` by default) |

One target is configured at a time; building another configures afresh.
Always build through this Makefile: an image built by NuttX's own make
lacks pnut-os's `/etc`, and starts none of its programs.

More on the docs site: [Building](https://pnut-labs.github.io/docs/getting-started/building/),
[Flashing](https://pnut-labs.github.io/docs/getting-started/flashing/)
(the flash's layout, an update by hand),
[the shell](https://pnut-labs.github.io/docs/getting-started/shell/),
[adb over Wi-Fi](https://pnut-labs.github.io/docs/getting-started/adb/),
[Testing](https://pnut-labs.github.io/docs/testing/) and
[Languages](https://pnut-labs.github.io/docs/system-ui/languages/).

## Where things are

| Path | What |
|---|---|
| `src/lib/` | the service library, `libpnut` (RFC 0023) |
| `src/<program>/` | the programs above: `system`, `telephony`, `network`, `data`, `media`, `radios`, `mesh`, `meshcore`, `sensors`, `ui`; `boot`, the boot screen |
| `src/apps/` | the native apps, one folder each |
| `src/commands/` | the shell's commands |
| `proto/` | the interfaces, one `.proto` file each; their numbers in `proto/interfaces.md` |
| `etc/` | laid over the board's `/etc`: what NxInit starts, and which services each program runs |
| `configs/<target>/` | a target: the board's configuration, pnut-os's options, the device's description, and its settings' defaults where it has them (`sim`) |
| `po/` | the translations |
| `tests/` | the unit tests, the screens' images, the tools' tests |
| `tools/` | the build's tools: the interfaces' generator, `/etc` and `/usr` staged, the fonts and icons made; `tools/lora-air.py` shows and sends packets on the simulated LoRa radio's air; `tools/device/` talks to the phone's serial console |
| `nuttx/`, `apps/` | the submodules |

## License

[Apache-2.0](LICENSE), like NuttX. The system UI's fonts keep their own
licences, named in `src/ui/theme/fonts/README.md`. The design documents
are CC-BY-4.0, in [pnut-labs/design](https://github.com/pnut-labs/design).
