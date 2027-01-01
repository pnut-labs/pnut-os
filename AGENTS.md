# AGENTS.md

How to work in this repository: for AI coding agents, and for the people
who work with them or without them. The rules here hold for everyone;
[CONTRIBUTING.md](CONTRIBUTING.md) says how a change gets in.

## The project

pnut-os is an operating system for small phones, built on Apache NuttX,
for the LilyGo T-Deck Max (ESP32-S3, e-paper screen, keyboard, LTE modem,
Wi-Fi, LoRa, GNSS). Services run as modules in a few programs; the
system UI draws every screen; native apps describe theirs in its
templates. Every part is written from an RFC in
[pnut-labs/design](https://github.com/pnut-labs/design).

## Start here

New to the code, read in this order:

1. This file, whole, then [CONTRIBUTING.md](CONTRIBUTING.md).
2. On the docs site: the Home page, `traps/` and `testing/`.
3. The pages and the RFC of the part your task touches (the table
   below), and that part's code and tests.
4. Before you change anything, get the tools of the README's "What you
   need", the system UI's Python packages among them (`UI_PYTHON`), and
   the submodules (`git submodule update --init`: `make style` and every
   target need them). Then run `make test` once (about 45 minutes, and
   the network the first time) on the tree as it is, so that a failure
   afterwards is known to be yours. If it fails already, read "What the
   tests need" on `testing/` (the space in `/tmp`, the length of the
   clone's path), and tell the person you work for.

Then check the [Ask first](#ask-first) list against your task.

## What to read

The docs site is <https://pnut-labs.github.io/docs/>; the paths below are
under it. The whole site, listed for language models:
<https://pnut-labs.github.io/docs/llms.txt>.

| Task | Read |
|---|---|
| Any change | `traps/`, `testing/` |
| Building, running, flashing | `getting-started/building/`, `getting-started/flashing/` |
| A service or a program | `architecture/programs/`, `architecture/loop/`, `architecture/ipc/`, the service's page under `subsystems/`, and its RFC |
| An interface, a topic, a setting | `architecture/generated/`, `architecture/topics-settings/`, `interfaces/` |
| Logging | `architecture/logging/` |
| A new program, a large struct | `architecture/memory/` |
| An app | `apps/tutorial/` (Your first app), `apps/` (Writing an app), `system-ui/apps/`, `system-ui/templates/` |
| The system UI | `system-ui/screens/`, `system-ui/input/`, `system-ui/epaper/` |
| A string shown on screen | `system-ui/languages/` |
| A font, a font pack | `system-ui/fonts/` (Fonts), `system-ui/theme/`, `src/ui/theme/fonts/README.md` |
| The shell, the phone | `getting-started/shell/` |
| The docs themselves | `writing/` |
| Taking part | `contributing/` |
| Why a part is as it is | the RFCs: <https://github.com/pnut-labs/design/tree/master/rfcs> |

## Repository map

| Path | What |
|---|---|
| `src/lib/` | `libpnut`, the service library: the event loop, services and clients, topics, settings, the log, time zones, measures in the owner's units, safe file writes, an HTTP client and the fetch helper on it, a JSON reader, a count of a text as SMS, an MP3 decoder, cryptography and sealed key files, LoRa nodes' ids and the links to them, whether a name can be read and whether two are the same; its headers in `src/lib/include/pnut/` |
| `src/system/` | `pnut_system`: it mounts `/usr` first; Board, Service states, Settings, Time and alarms, Power, the log, Notifications; the firmware's confirmation after an update |
| `src/telephony/` | `pnut_telephony`: the modem, the SIM, calls, SMS, mobile data |
| `src/network/` | `pnut_network`: Network, Wi-Fi |
| `src/data/` | `pnut_data`: Messages, Contacts and the call history, Storage |
| `src/media/` | `pnut_media`: Haptics; Audio, the speaker: the built-in sounds, a stream of MP3, the volumes |
| `src/radios/`, `src/sensors/` | `pnut_radios`: Radio (LoRa), and the simulator's stand-in for the LoRa radio (`sim_*.c`); `pnut_sensors`: Location and Motion |
| `src/mesh/`, `src/meshcore/` | `pnut_mesh`: the mesh layer, between Messages and the meshes' providers: the nodes, the channels, the owner's identities; `pnut_meshcore`, the program `org.pnut.mesh.mc`: the provider that speaks MeshCore on the air through Radio. Being built (RFC 0039) |
| `src/ui/` | `pnut_ui`: the system UI and Input; screens `scr_*.c`, templates `tpl_*.c`, app hosting `host.c`, fonts and icons in `theme/` |
| `src/apps/<name>/` | a native app: its program and `manifest.toml`; `common/` is shared; `netradio/` is the Radio app, internet radio (LoRa is `src/radios/`) |
| `src/boot/` | `pnut_boot`, the boot screen |
| `src/commands/` | the developer shell's commands; one prints a name or a text from outside the phone with `outside_print()` (`outside.h`), never as it came |
| `src/tests/` | builds libpnut's and the system program's tests, from `tests/unit`, as programs for the simulator |
| `proto/pnut/` | the interfaces, one `.proto` each; their numbers in `proto/interfaces.md` |
| `etc/init.d/pnut.rc` | what NxInit starts, and when |
| `etc/pnut/programs` | which services each program runs |
| `configs/<target>/` | `target.mk`, `fragment.config` (pnut-os's NuttX options), `board.toml`; `defaults.toml`, the settings' defaults, where the target has one (`sim`) |
| `po/` | translations: `po/<domain>/<language>.po`, and `po/languages` |
| `tests/unit/` | the unit tests (cmocka) and the shared fakes; test vectors in `vectors/`, each folder's `README.md` with where they come from |
| `tests/screens/` | the system UI's screens as images |
| `tests/tools/` | the tests of the Python tools |
| `tools/` | the build's tools: the generator (`protoc-gen-pnut`, `generate.sh`), `stage-etc.sh` (`/etc`), `stage-usr.sh` (`/usr`, with `gen-sounds`), `app-manifest`, `mkpictures.py` (a Board's pictures, from a drawing in text), `mkfont.py` and `mkicons.py` (the fonts and icons), `i18n.py`, `screens.py`, `ram_statics.py` and others; `lora-air.py`, the simulated LoRa radio's packets seen and sent |
| `tools/device/` | `nsh.py`, `uiscreen.py`: the phone's serial console |
| `nuttx/`, `apps/` | submodules: the forks of NuttX and nuttx-apps |
| `build/` | everything the build makes; never committed |

## Commands

Run them from the repository's root. The README's "What you need" lists
the tools.

| Command | Does | Needs |
|---|---|---|
| `make gen` | the interfaces' C code from `proto/` into `build/gen` | protoc, Python's protobuf; curl and the network once, for nanopb |
| `make test` | every unit test; the screens compared with `tests/screens`; the tools' tests; every translation checked | Python 3.11 or later, protoc and Python's protobuf; cmocka, libsodium, Mbed TLS; `UI_PYTHON` with `tools/requirements.txt`; the network once. Not the submodules (`test_uc8253`, the e-paper driver's, runs only where `nuttx` is checked out; CI's unit job does not run it) |
| One test | `make -C tests/unit "$PWD/build/unit/test_loop" && build/unit/test_loop`, after a `make test`, or after `make gen minimp3` for a test of the programs' code (the system UI's tests need `make lvgl ui-assets` too; those that read a translation, `test_ui_langs`, `test_daynames` and `test_messages` among them, `make packs`) | the same |
| `make screens` | writes the screens the UI's tests draw into `tests/screens` | the same |
| `make style` | NuttX's `nxstyle` on every C file | the submodules checked out: `nxstyle` is built from `nuttx` |
| `make sim run`, `make sim test` | the simulator; its tests inside it | the submodules, the tools every target needs, gcc, zlib's headers |
| `make tdeck-max` | the device's image | the submodules, the tools every target needs, `UI_PYTHON`, Espressif's `xtensa-esp-elf` 14.2, esptool, imgtool, CMake |
| `make tdeck-max ram-check` | builds it, then fails if an object of `src/` keeps more than 1024 bytes of statics in internal RAM | the same; `make ram-check` reads the last build's map |
| `make po`, `make packs` | newly marked strings into every catalogue; the language packs | Python 3 alone |

How the tests run (`testing/` has the detail):

- **On the computer,** with no phone: each unit test is a program of its
  own, `build/unit/test_<name>`, run against the real libpnut loop and
  fake servers. The system UI's tests draw into memory and compare each
  screen with its image in `tests/screens`.
- **`make test` takes about 45 minutes,** the tests one at a time: about
  26 for the system UI's (`make test PART=ui`, with the screens
  compared), 14 for the others (`PART=rest`, with the tools' tests and
  the translations), the rest to compile. CI runs the two parts side by
  side. Build and run the one test you work on while
  you work, and the whole of `make test` before you finish.
- **It needs about 100 MB free in `/tmp`** and a short path to the
  clone, 70 characters at most
  ([#210](https://github.com/pnut-labs/pnut-os/issues/210)). Short of
  space, the screens check fails on a wrong picture, not with an error;
  with a long path it fails with `kept, but no test draws it`, or the
  tests do not compile.
- **The simulator has no screen:** `sim` builds no system UI and no app.
  An app is seen through its two tests: its logic, and its screens,
  whose pictures are kept.
- **CI** runs the builds of `sim`, `qemu` and `tdeck-max`, `make sim
  test`, `make test` and `make style` on every pull request and every
  push to `master`. It does not run `ram-check`.

## Conventions

- **C11 in NuttX's style,** checked by `make style`. A new source file
  (C, a Makefile, a script, a `.proto`) starts with the header the others
  of its kind have: its path, the line
  `SPDX-License-Identifier: Apache-2.0`, and a copyright line naming the
  contributor, the person who opens the pull request. Comments say why,
  in plain words.
- **Generated code is never edited.** `build/gen` comes from the `.proto`
  files and `tools/protoc-gen-pnut`; `build/ui` from `src/ui/theme`.
  Change the source.
- **A `.proto` file's comments are published** as the docs site's
  Interfaces pages. Write them for a reader, with made-up examples. An
  interface's number, in `proto/interfaces.md`, is never reused.
- **Tests use fakes,** not mocks: a test runs the real libpnut loop and
  talks to fake servers of the interfaces its code calls. A test is seen
  to fail before it is trusted: break the rule it checks, watch it fail,
  put it back.
- **Screens are images.** A change to what the UI draws runs
  `make screens`; look at every image it changed and commit them. The
  pull request shows them.
- **Strings** shown to the owner are marked (`_()`, `N_()`, `NG_()`,
  `C_()`), written into the catalogues with `make po`, and translated in
  every one (Polish and French today): `make test` fails otherwise. An
  app's name, the reasons for its permissions, and its notification
  channels' names and descriptions, in its `manifest.toml`, are strings of
  its own catalogue with no mark: the system shows them in the phone's
  language wherever it speaks of the app. An agent may write the
  translations; the pull request then says they are machine-written, so
  that a native speaker can check them.
- **Within 200 ms,** an app answers an event that needs a new screen. A
  loop's handler that runs past its budget is logged; slow work (a file
  read or written) goes to a job on a worker thread.
- **Internal RAM runs out first.** A program's state goes on its heap
  (`calloc()` at its start), a table never written is `const`. Run
  `make tdeck-max ram-check` for a new program or a large struct.
- **Read the traps page** before touching the device, the modem, files on
  flash, or network code.
- **Behaviour changes come with docs:** a pull request in
  [pnut-labs/docs](https://github.com/pnut-labs/docs), merged after the
  one here.

## Hard rules

They come from the docs site (`writing/`, `testing/`, `traps/`,
`architecture/logging/`, `getting-started/shell/`, the Telephony page),
the RFCs and CONTRIBUTING.md; this list gathers them.

- **Made-up data only,** in code, tests, comments, docs, commit messages,
  issues, pull requests and screenshots: no real phone number, IMEI,
  ICCID, PIN, person's name, message text, Wi-Fi network name or
  passphrase, position, key or private URL. An example app's id is under
  `org.example`. Authorship is apart: a file's copyright line and a
  commit's author are real (CONTRIBUTING.md, Licence).
- **Logging** (as `architecture/logging/` states it): no passphrase, PIN
  or key at any level; no phone number, message text or position above
  debug.
- **No secrets in files:** no keys, tokens, passphrases or PINs in the
  tree, its tests or its history.
- **On a real phone,** tests and scripts never dial, answer or send (an
  SMS, a LoRa packet), and never call an emergency number. Telephony is
  tested against the fake modem (`tests/unit/test_call.c`,
  `test_telephony.c`). A test on a phone uses made-up apps and messages,
  never the owner's real data, and deletes nothing; it never sends a PIN
  not known to be right: three wrong ones block the SIM.
- **The modem's stored settings** are never changed by hand, by tests or
  by tools: no `AT+ICF` (it cut the link until a power cycle), no
  `AT+CNMP` or `AT+CNBP` experiments. Telephony sets what it needs itself.
- **Some shell commands act for real:** `messages send` and `messages
  again` send, `radio send` and `mesh advert` transmit, `mesh identity
  new` makes the owner another node, whom others have to add again;
  `telephony at` reaches the modem; `contacts`, `messages` and `location`
  print the owner's data. On a phone in use, keep to made-up data and to
  commands that only read.
- **Design first.** A new service, interface or setting the owner sees
  needs an accepted RFC, or an amendment, in pnut-labs/design first. A
  change within what an accepted RFC says needs an issue only, and a
  small fix a pull request alone (CONTRIBUTING.md).
- **Files from elsewhere** come under a licence compatible with
  Apache-2.0, for example MIT, BSD, ISC, Apache-2.0, zlib, the SIL Open
  Font License for fonts, or public domain; GPL or LGPL only with the
  maintainer's yes. Unsure whether a licence is compatible: ask in an
  issue (CONTRIBUTING.md). For a font, see [Fonts](#fonts).
- **NuttX changes go to the forks,**
  [pnut-labs/nuttx](https://github.com/pnut-labs/nuttx) or
  [pnut-labs/nuttx-apps](https://github.com/pnut-labs/nuttx-apps): one
  change per pull request, named after the part it touches
  (`drivers/lcd/uc8253: ...`), then a pnut-os pull request moves the
  submodule. Offering a change to Apache NuttX is not assumed
  ([RFC 0003](https://github.com/pnut-labs/design/blob/master/rfcs/0003-repositories.md#offering-changes-upstream)):
  an agent never offers one; a person may, under NuttX's rules, when
  they have reviewed it, can explain it, and take responsibility for it.
- **Never** commit `build/` or push to `master`. Please don't force-push
  a branch under review; add commits.

## Ask first

Ask the person you work for before you:

- **Flash a phone, or use one.** Flashing keeps the files on the system
  partition (`getting-started/flashing/`): settings, logs and messages
  survive it.
- **Settle a choice the docs and RFCs leave open.** Ask; do not decide
  it in the code.
- **Open an issue or a pull request in their name.** Publishing for
  someone is theirs to decide, and the person who opens a pull request
  answers for every line of it (CONTRIBUTING.md).

## Fonts

The rules for adding a font or a font pack. The steps, whole, are on the
docs site's Fonts page, `system-ui/fonts/`.

- **Where they are:** the font files in `src/ui/theme/fonts/`, with
  their licence texts. That folder's `README.md` names every file's
  source (the project, the release and version, the file inside it) and
  its licence; a new file gets its entry there.
- **How they are made:** `tools/mkfont.py` turns each into a 1-bit LVGL
  font at build time, in `build/ui`, never committed. The fonts and
  their sizes are listed in the top-level `Makefile`'s `UI_FONTS`; each
  family's licence in `mkfont.py`'s `LICENCES`, which refuses a font
  without an entry; the packs the owner can choose, in `src/ui/theme.c`
  and `src/ui/theme.h`.
- **Ask first.** A new default changes what every owner sees, and a new
  pack adds a choice to a setting the owner sees: open an issue first,
  where the maintainer can say whether it needs an RFC or an amendment
  (Design first). The default family is chosen with the visual design
  (RFC 0019, Themes and fonts).
- **Licence checks, before the file goes in.** Read the licence whole,
  then check:
  - that the hard rule on files from elsewhere allows it: a licence
    compatible with Apache-2.0, the SIL Open Font License for fonts
    among them; GPL or LGPL only with the maintainer's yes; unsure
    whether a licence is compatible: ask in an issue;
  - a SIL Open Font License's **Reserved Font Names**, in the copyright
    line at its top ("with Reserved Font Name ..."). The build changes
    every font (a new format, a subset of its characters), so a pack is
    not shown under a reserved name without its holder's written
    permission: give the pack another name, and say so in the issue;
  - a licence that asks a changed font to be **renamed** once a glyph is
    added or its design changed: nothing is copied into such a font and
    none of its glyphs is redrawn (what it lacks, the Pnut face of its
    role draws at run time); ask before doing otherwise;
  - **attribution:** the copyright notice and the licence text stay with
    the file, and the `README.md` entry names both;
  - **any doubt:** ask before adding the file.
- **Characters:** a font is cut to `mkfont.py`'s text set and holds
  what it has of it; what a pack's font lacks, the Pnut face of its role
  draws at run time (`fallback=` in `UI_FONTS`). Never copy a glyph from
  one font into another. With the fallback, every pack draws what
  `test_theme_text_glyphs` asks for; a translation's letters are checked
  by hand (the Fonts page, Coverage).
- **Checks:** `make test`, whose theme tests check the fonts as LVGL
  draws them; then `make screens`, since a change to the default font
  redraws most of the kept screens. Look at every changed picture
  (letters cut, descenders clipped, a bold "i" read as "I",
  [#209](https://github.com/pnut-labs/pnut-os/issues/209)), in Polish
  and French too, and commit them. A pack that is not the default shows
  in a kept picture only if a test draws it: check that one does. Then
  `make style`. Every font made goes into the firmware: with the
  toolchain, `make tdeck-max` and compare the image's size before and
  after; without it, CI's build.

## Finishing a change

1. Run `make style` and `make test`. After a UI change, `make screens`,
   and look at the images. After a change to libpnut, the system program,
   Radio, Messages, Contacts or the mesh's two programs, `make sim
   test`. `make test` compiles the system UI and the apps on the computer,
   but not a program's `main.c`, a `Kconfig` or `Makefile`, `pnut.rc` or a
   target's `fragment.config`: only a build of the target does. CI builds
   every target on each pull request, and its build is enough; run `make
   tdeck-max` yourself if you have its toolchain.
2. Commit. The subject names the part, then what changed, as the log
   does: `Unit tests: each source compiled once, not once per test`. The
   body says what and why, and how it was tested. Name the issue it
   closes (`#123`). Contributors' commits made with an AI tool end with
   `Assisted-by: <tool>:<model>`; the maintainers' own commits name the
   tool with `Co-Authored-By:` (CONTRIBUTING.md).
3. Open the pull request: one topic. Say what changes and why, how it was
   tested (the commands, the target, on a phone or not), which screens
   changed, and the RFC and the docs pull request it goes with. It is
   squash-merged: its title and description become the commit on
   `master`, so write them as one, `Assisted-by:` trailer included.
