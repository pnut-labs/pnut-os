# pnut-os

An operating system for small phones, built on Apache NuttX: the system's
services, the app runtime and the system UI, with apps as WebAssembly
packages. It is written from its design, in
[pnut-labs/design](https://github.com/pnut-labs/design): the RFCs there say
what the system does and why.

The work has just started. The tree builds NuttX's configurations for the
simulator, QEMU and the LilyGo T-Deck Max, and the first pieces of
pnut-os: the service library, `libpnut`, and the system program with its
first services, Board's description of the device, Service states,
Settings and Time, tested on the computer
and in the simulator. On the T-Deck Max, the system program also keeps
the log's warnings and errors, and crash reports, in `/var/lib/log`, and
powers the device off when the battery runs low.

## Getting the tree

NuttX and nuttx-apps are submodules, pinned to the commits pnut-os is
tested with:

```sh
git clone --recursive https://github.com/pnut-labs/pnut-os.git
```

After a pull that moves them, run `git submodule update`. `make <target>`
warns when they differ from the commits pnut-os records.

## What you need

| For | Tools |
|---|---|
| every target | GNU make; kconfig-frontends; Python 3.11 or later (for its TOML reader) with the kconfiglib module. On Debian or Ubuntu: `apt install kconfig-frontends python3-kconfiglib`. ESP-IDF's Python environment has a kconfiglib of its own that cannot read NuttX's Kconfig: when it comes first on the `PATH`, name another Python, as in `make tdeck-max PYTHON=/usr/bin/python3`. genromfs and xxd, for the image's `/etc`. protoc and Python's protobuf module, for the interfaces' code (`apt install protobuf-compiler python3-protobuf`); curl, which fetches nanopb, checked against its pinned checksum, and minimp3 (CC0, the Radio's MP3 decoder: one header at a pinned commit, from GitHub or jsDelivr's copy, checked likewise) (nuttx-apps fetches libsodium, and checks it the same way) |
| `sim` | gcc, zlib's headers |
| `qemu`, `tdeck-max` | Espressif's toolchain `xtensa-esp-elf` 14.2 (GCC 15 does not build the ESP HAL); esptool; Espressif's QEMU, which has the `esp32s3` machine |
| `tdeck-max` | the network while it builds: NuttX downloads the IMU's firmware image, Bosch's `BHI260AP.fw` (BSD-3-Clause), at a pinned commit and checks its SHA-256. It is kept in the NuttX tree until `make clean` or a build for another target removes it. MCUboot (Apache-2.0): CMake (and Ninja, if there) to build it, from MCUboot's and Espressif's sources, which NuttX clones at pinned commits and keeps in its tree until `make clean`; and MCUboot's `imgtool` (`pip install imgtool`), which makes the firmware's image for it. nuttx-apps fetches MCUboot's library, at a newer commit of its own, for the system program's confirm |
| `make test` | cmocka and libsodium (`apt install libcmocka-dev libsodium-dev`), or `CMOCKA_CFLAGS` and `CMOCKA_LIBS` naming cmocka |

## Building

| Command | Does |
|---|---|
| `make <target>` | configures NuttX for the target, and builds it |
| `make <target> run` | builds it, then runs it: `sim` on the computer (`poweroff` leaves), `qemu` in QEMU (Ctrl-A X leaves) |
| `make <target> flash` | builds it, then writes it to the device |
| `make test` | runs the unit tests, on the computer |
| `make gen` | generates the interfaces' code from their `.proto` files into `build/gen` (every build does it when they change) |
| `make <target> test` | builds it, then runs the tests inside it: `sim` runs libpnut's unit tests in the simulator |
| `make style` | checks pnut-os's C code with NuttX's `nxstyle` |
| `make tdeck-max ram-check` | builds it, then checks that no object of pnut-os's (`src/`) keeps more than 1024 bytes of statics (`.bss`, `.data`) in the device's internal RAM, which a flat build keeps there all the time, out of the kernel's heap (#180): a program's state goes on its heap, a table never written is `const` (flash). `make ram-check` checks the last build's map |
| `make clean` | removes the build |

| Target | Is |
|---|---|
| `sim` | NuttX's simulator, `sim:nsh` |
| `qemu` | the ESP32-S3 in Espressif's QEMU, `esp32s3-devkit:qemu_debug` |
| `tdeck-max` | the LilyGo T-Deck Max, `lilygo-tdeck-max:full`, flashed over USB (`ESPTOOL_PORT`, `/dev/ttyACM0` by default) |

The boards live in [pnut-labs/nuttx](https://github.com/pnut-labs/nuttx).

How a build goes:

1. `apps/external` is made a link to `src/`, so nuttx-apps builds pnut-os's
   code with its own.
2. NuttX is configured with the board's configuration that
   `configs/<target>/target.mk` names.
3. `configs/<target>/fragment.config`, pnut-os's options, is merged over it
   with NuttX's `tools/merge_config.py`. Every option in it must reach the
   final configuration: one that is misspelt, or whose dependencies are not
   met, stops the build.
4. pnut-os's `/etc` is staged in `build/etc`: `etc/`; the target's
   description, `configs/<target>/board.toml`, checked against
   `pnut.BoardDescription` and compiled into `pnut/board.pb` (RFC 0024);
   and its settings' defaults, `configs/<target>/defaults.toml`, checked
   against the settings' schemas and compiled into `pnut/defaults.pb`
   (RFC 0025); any owner may be given a module's log level there,
   `log.level`.
5. NuttX builds the image. The board's `/etc` gets `build/etc` laid over
   it (`ETC_OVERLAY`, which the Makefile hands every make of NuttX's):
   NxInit, NuttX's first task, reads `etc/init.d/pnut.rc`, which runs the
   board's own `init.rc`, then starts pnut-os's programs (RFC 0006). Built
   by running NuttX's make directly, the image lacks pnut.rc, and NxInit,
   which is configured to read it, starts nothing.

6. A target's `AFTER_BUILD`, if its `target.mk` gives one: the T-Deck
   Max's builds MCUboot (`make -C nuttx bootloader`).

One target is configured at a time; building another configures afresh.

### The T-Deck Max's flash

MCUboot starts the firmware from the first of two slots (RFC 0013).
`make tdeck-max flash` writes MCUboot, and the firmware into the first
slot, confirmed: the image is padded to the slot's 4 MB, which esptool
compresses. The rest of the flash is not written, so the system
partition keeps its files.

| From | Size | What |
|---|---|---|
| `0x0` | 128 KB | MCUboot |
| `0x20000` | 4 MB | the first slot: the firmware that runs |
| `0x420000` | 4 MB | the second slot: an update, or the previous firmware |
| `0x820000` | 256 KB | free: MCUboot swaps the slots by moving their sectors, with no scratch area |
| `0x860000` | 64 KB | the device's data (RFC 0010), not used yet |
| `0x870000` | 2 MB | the system partition, littlefs, at `/var/lib` |
| `0xa70000` | 5.6 MB | free: for the package store (RFC 0009) |

A firmware in the second slot that is marked for a trial is started at
the next start: MCUboot swaps the slots, so the previous firmware is
kept in the second. The system program confirms the new one once every
program in `etc/pnut/programs` that NxInit has has stayed ready for 10 s
(`PNUT_STATES_READY_HOLD`); if the device starts again before that,
MCUboot swaps them back. A swap takes about 70 s for a 1.5 MB firmware,
and MCUboot shows it on the screen: "Installing the update" (or
"Undoing the update") and a bar of ten blocks (`ESP32S3_MCUBOOT_PROGRESS`,
the board's `bootloader/progress.c` in the NuttX fork). Until Packages
installs updates, a trial is made by hand, from a build's `nuttx/nuttx.hex`:

```sh
imgtool sign --pad --align 4 -v 0 -s auto -H 32 --pad-header \
  -S 0x400000 -M 1024 nuttx.hex trial.bin
esptool -p /dev/ttyACM0 write-flash 0x420000 trial.bin
```

as `tools/esp32s3/Config.mk` signs, but without `--confirm`; `--pad`
puts the mark for a trial at the end of the slot.

## adb over Wi-Fi

On the T-Deck Max, adbd listens on port 5555 from the start, reached
once Wi-Fi is joined (RFC 0012). A computer gets in only once its key is
let in, on the device:

1. On the computer: `adb connect <device>:5555`. It shows the device
   "unauthorized"; the device keeps the computer's key waiting, and logs
   its fingerprint.
2. On the device's shell: `adbkeys` lists the keys waiting, each with its
   fingerprint. Compare it with the computer's, which `md5sum` prints
   without the colons:
   `cut -d' ' -f1 ~/.android/adbkey.pub | base64 -d | md5sum`.
3. `adbkeys allow <n>` lets that one in. On the computer:
   `adb disconnect <device>:5555`, then `adb connect <device>:5555`.

`adbkeys forget` lets none in any more. Until the system UI asks on the
screen, this is the only way in.

adbd's port is reached from Wi-Fi only: Network (RFC 0015) has NuttX's
packet filter drop connections to it from any other link, mobile data's
included. For now adbd starts at boot; RFC 0012's Developer option, off
after each restart, and the screen's prompt come with the system UI.

## Languages

English is built in. One more language may sit beside it in internal
memory, as a pack copied in from outside (RFC 0017, #88); nothing
installs packs yet. `make packs` builds them in `build/packs/<code>/`:
a `name` file (the language's name in itself) and
`LC_MESSAGES/pnut-ui.mo` and `LC_MESSAGES/org.pnut.messages.mo`, about
9 KB for Polish, and `LC_MESSAGES/pnut.mo` (2.5 KB), the library's days'
and months' names (`pnut/daynames.h`), which the system UI and the apps
read whatever their own domain.
On the device a pack goes in `/var/lib/locale/<code>/`,
the same layout, one pack at a time, copied in by hand (adb's push is
the way meant; so far it was tried with the shell's `mkdir` and `cp`
from a copy staged in a test image's `/etc`). Then Settings › Language
lists it; choosing it asks to restart, and the device starts in it. A
missing or broken pack, or a string a catalogue lacks, shows the
English. Should a second pack be copied in, Settings lists each one, in
the order of their codes.

Each program checks the pack chosen as its loop is made, every
catalogue in it read whole, since its translations are printf formats
and NuttX's gettext trusts the sizes inside. A catalogue malformed
(shorter than its header, no strings, a table or a string past its
end, its originals out of order) or a translation taking other printf
arguments than its English (each form of a plural, as many as the
header gives, those of its first original, the key gettext finds it
by: the code's `NG_()` gives the same to both its strings, which
`tools/i18n.py` makes sure of) refuses the whole pack: the program
runs in English and logs "The language chosen is refused", and
Settings does not offer that pack. A format is read as the device's printf reads it
(`src/lib/language.c`, and `tools/i18n.py` at build time): each
argument's class (an int, a long, a long long, a size, a double, a
pointer, a string, a `*` width's int) must be the English's, in order;
and a conversion that printf does not know (`%n`, `%y`, a `%` after a
flag or a width: only `%%` is text), a format ending inside a
conversion, `%pB` and `%pV`, a numbered argument (`%1$s`), or a width
or precision past 254 (printf would pad an integer, or write a
double's digits, forever) refuses the pack even where the English has
it. Nothing in a pack says which
of its keys the code asks for as plurals: a plural keyed as a
singular passes, and gettext then counts a plural form on into the
next strings of the file. So a plural is checked again as it is
used (`pnut_language_ngettext()`, behind `NG_()`), the English shown
where what gettext finds takes other arguments, and a catalogue must
end in a NUL.

NSH cuts a line at 64 characters: when copying on the device's shell,
`cd` into the folder first so that each command fits.

## Layout

| Path | What |
|---|---|
| `nuttx/`, `apps/` | submodules: [pnut-labs/nuttx](https://github.com/pnut-labs/nuttx), [pnut-labs/nuttx-apps](https://github.com/pnut-labs/nuttx-apps) |
| `configs/<target>/` | a target: `target.mk` (the board's configuration, how to run or flash it), `fragment.config` (pnut-os's options), `board.toml` (the device's description, RFC 0024), and `defaults.toml` (its settings' defaults, if it changes any) |
| `etc/` | laid over the board's `/etc` in the image (RFC 0010): `init.d/pnut.rc`, NxInit's configuration (RFC 0006); `pnut/programs`, which services each program runs (RFC 0007) |
| `src/` | what NuttX builds into the firmware; `apps/external` links here |
| `src/lib/` | the service library, `libpnut` (RFC 0023): the event loop, timers, workers, modules, fixed pools, logging; services and clients on local sockets; topics, on uORB; telling NxInit a program is ready; typed settings, kept in a struct and up to date, a program's over one connection (RFC 0025); each module's log level, a setting `log.level` of the owner named as it (RFC 0026); time zones, every zone of the tz database by name with its current rule (RFC 0028); the language a program uses (RFC 0017), English or the pack in the slot as `/var/lib/locale/language` names it, read as the program's loop is made and set as `LANG` for gettext (`language.c`); a client of plain HTTP for worker threads (`http.c`, `pnut/http.h`: a GET of an http:// URL, https:// refused, through getaddrinfo, with timeouts to connect and for each byte, up to 3 redirects, HTTP/1.0, 1.1 and SHOUTcast's ICY, the body by its length, chunked or until the server closes, cancelled from another thread through an eventfd every wait polls, since a socket closed by another thread wakes no one on NuttX; it logs nothing); the interfaces' generated code |
| `src/system/` | the system program, `pnut_system` (RFC 0007), with Board (RFC 0024), so far the device's description, read from `/etc` and served whole, every unit unprovisioned, its parts and their control lines (a modem's supply and power key), and airplane mode, a setting of Board's, announced on the `airplane_mode` topic (RFC 0030); Service states (RFC 0006: the services' states, which task is which program, and a command typed in a developer's shell told as the shell's), Settings (RFC 0025), up to 256 settings in each owner and no limit for all of them together but memory (`PNUT_SETTINGS_PER_OWNER`), which checks who calls, and lets a command typed in the developer's shell do what the system UI may (RFC 0012), and keeps secrets sealed (XChaCha20-Poly1305, libsodium) under a key of its own in `secrets.key` beside the settings' files, read back by the program that runs their owner alone (RFC 0031); Time (RFC 0028): the clock from the sources' readings or the owner's time, the zone from its settings or the network's offset, the last good time kept across a power loss, and the sleep clock's rate, so far the device's from Board's description, announced on the `sleep_rate` topic; Time's alarms (`pnut.Alarms` on `alarms`, before their RFC): up to 32 per app, each an instant, a timer's or a wall time in the phone's zone (on a date, on weekdays, or once), that rings or notifies, kept in `/var/lib/alarms` and on one timer, armed two minutes early, then to the second, and again at each step of the clock or change of the zone; up to 15 minutes late one still goes off, older is missed; one that went off by a clock that was ahead comes again when the clock is put back; one that rings starts Haptics' alarm effect, for 10 minutes unanswered, then snoozes up to 3 times; each told to the program's poster, which posts for the alarm's app through Notifications: Clock's "Snoozed until" and "Missed alarm", and a notify alarm's notification (Calendar's reminders, Reminders' due alerts: on its channel, titled with its label, opened starting the app with the action `alarm` and the alarm's id; one more than 15 minutes late posted quietly) and on the `alarm` topic for the ringing screen, which List backs with what rings, is snoozed or was missed; and Power, so far the battery's level and whether it charges on the `battery` topic for the system UI (at the first reading, then at each change), and its power-off at a low battery, at the voltage Board's description gives, after the other programs have stopped (each finishing in order: the modem powered down), read through the battery's gauge and charger the description names, and handing the kernel the sleep clock's rate (`BOARDIOC_SLEEP_RATE`); Notifications (RFC 0020): the notifications posted, kept one file each in `PNUT_NOTIFICATIONS_DIR` through restarts (one whose file cannot be written kept for this run only, the failure logged once while that file's writes fail), a service posting for the app that handles its events and an app for itself, a channel from the app's manifest; the owner asked the first time an app posts (its notifications held until the answer: Allow, Allow quietly, Don't allow), the answers and the owner's channels' levels kept as Notifications' settings, in slots; Don't allow, answered, written to Settings or found there at the start, removes the app's notifications, ongoing ones too, and keeps its history lines; a level from the channel, Quiet at most for an app allowed quietly, Silent under Do not disturb (`notifications.dnd`); a vibration through Haptics for a Normal or Urgent one, once in 5 s, none while the owner types; a quiet post placed among the others by the time it carries; 16 for an app and 64 in all, the oldest that is not ongoing going to the history (for the 64, a Silent one first, then a Quiet one), a post refused as no room when all are ongoing (logged once while refusals go on); a 7-day history of 200, an app's cancel with `forget` taking its group out of it; only the system UI and the developer's shell reading what was posted, the `notifications` topic with counts (posted, apps waiting, posts held) and the last arrival, never a title or a text; and the device's restart through `pnut.Power`, the system UI's alone (RFC 0037: a change of language), answered first, then the other programs stopped as for the power-off, then `BOARDIOC_RESET` |
| `src/commands/` | the shell's commands (RFC 0012): `settings`, which lists, reads, changes and resets settings (`settings list <owner>`, `get <owner> <key>`, `set <owner> <key> <value>`, `reset <owner> [<key>]`); `telephony`, the modem's and the network's state, the SIM's PIN (`telephony pin <PIN>`, `puk <PUK> <PIN>`) and an AT command passed through (`telephony at <command> [<ms>]`); `messages`, the messages store's conversations, a conversation's messages, a message sent, read or deleted (`messages show <conversation>`, `send <transport> <peer> <text>`, `read`, `delete`); `logs`, the log kept in files across restarts, by level and service (`logs [<level>] [<service>]`), and the crash reports (`logs crashes`, `logs crash <name>`); `wifi`, Wi-Fi's state, the networks in reach, a network joined with its passphrase (a known one with its own), left, the known networks and one forgotten (`wifi scan`, `join <name> [<passphrase>]`, `leave`, `known`, `forget <name> [open]`); `adbkeys`, the computers adb lets in, each with its key's fingerprint, and those waiting (`adbkeys allow <n>`, `clear`, `forget`); `haptics`, what vibrates, a named effect, a pattern of steps and a stop (`haptics effect <name> [<use>]`, `pattern <ms>:<strength> ...`, `stop [<use>]`); `alarm`, Time's alarms listed, set, removed, stopped, snoozed and tried (`alarm add <app> <id> <HH:MM>|+<s> [days= date= notify snooze= label=]`, `remove <app> <id>|all`, `stop`, `snooze <app> <id>`, `test [<s>]`); `radio`, the LoRa radio's state, the packets heard on a channel and one packet sent (`radio listen <MHz> <kHz> <sf> [cr= sync= pre= duty=<ms>:<ms> time=]`, `send <MHz> <kHz> <sf> <text> [power=]`); `location`, the GNSS receiver's state, a position at an accuracy within a time, and positions followed (`location now [<m>] [<s>] [approximate]`, `follow <s> [<for s>]`); `motion`, what the motion sensors can tell and tell now, and their changes and the gestures as they come (`motion watch [<for s>]`); `keys`, keys pressed as the keyboard's driver gives them, for tests (`keys w alt+enter f2`, `text <word>`, a key held 0.6 s: `hold+alt+bs`, Home); `screen`, the framebuffer's frame as a PBM picture in base64; `notify`, the notifications posted, the history, one posted (or why not: "no room" when all are ongoing), dismissed or all cleared, the apps waiting for the owner's answer and an answer (`notify history|clear|asks`, `post <app> <channel> <title> <text>`, `dismiss <id>`, `answer <app> allow|quietly|deny|ask`); `uidemo`, an app from the developer's shell showing one of the system UI's templates with made-up content and printing what the owner does (`uidemo list|detail|empty|confirm|busy|conversation|form|choice|editor|reader|month`; `form` opens each picker from its row and replaces the row with the answer; `editor` reads back each text the Editor sends up, printing its size, and shows it read-only on Done, whose Edit types again; `month` answers each day the grid moves to with made-up marks and events); `contacts`, the address book and the call history: every contact, one shown whole, added or deleted, a number matched, the newest calls and one or all forgotten (`contacts show <id>`, `add <name> [<number>...]`, `delete <id>`, `match <number>`, `calls [<n>]`, `forget <call>\|all`); `radiobench`, with the Radio app's library (`PNUT_APP_NETRADIO`), its network and decoder measured before its screens and before Audio has an output: the directory's most voted stations and a search (`radiobench list`, `search <words>`: each its number, bitrate and name), and a station's stream (`play <n|url> [seconds]`, 20 s unless given) read and decoded on a thread of 24 KB of stack, its samples thrown away, printing once a second and at the end the bytes received a second, frames decoded, rate and channels, each frame's decoding (average and longest, in µs), the real-time factor (decoding's share of one core), a 2-second buffer's level and underruns as if a speaker played it (play starting once it is full, reading waiting while it is), the heap used; Ctrl-C stops it |
| `src/network/` | the network program, `pnut_network`, with Network (RFC 0015), so far connectivity: the link in use, Wi-Fi when joined with an address and a router, else mobile data, said on the `network` topic (and whether it costs money); NuttX's default route through it, and its name server for name lookups; and the local ports (adb's) kept to the local links (Wi-Fi), by NuttX's packet filter. And Wi-Fi (RFC 0031): the radio up and down with the `wifi.enabled` setting, a scan, a join and an address by DHCP, the link watched, its state on the `wifi` topic (with DHCP's router and name servers); the known networks, up to 16, last used first, kept in Wi-Fi's settings with their passphrases as secrets, and joined on their own while Wi-Fi is on (the one joined last if in reach, else the strongest; one whose joins fail tried less and less often, up to every 8 minutes; one the owner's join failed not until the owner joins it again); the scan, a join, a leave, the known networks and forgetting one through `pnut.Wifi`; the system UI and the developer's shell may call it |
| `src/telephony/` | the telephony program, `pnut_telephony` (RFC 0030), step 1: the modem, its UART and lines from Board's description; powered up, and down in order (`AT+CPOF`, then the rail once it stops answering), also as the program stops; its UART multiplexed with 27.010 from the start, by a multiplexer of its own on the loop; its settings set again at each start; its state, the SIM, registration, operator and signal on the `telephony` topic and from `pnut.Telephony`; the network's time on `network_time`; the SIM's PIN taken from the system UI and the developer's shell; airplane mode as Board announces it; restarts of the modem's own followed, three an hour at most; step 3, calls, one at a time: `Dial`, `Answer`, `HangUp` (which declines a call ringing here), `Mute` and `SendTones` for the system UI, the Phone app (`org.pnut.phone`) and the developer's shell, and `CallInfo`, the other end's number, also for the data program, where Contacts keeps the call history; each call on the `call` topic, with no number: its id, its state (incoming, dialling, ringing there, answered, ended, kept until the next call), its direction, whether muted, when it began, was answered and ended, and why it ended; followed from the modem's list of calls (`AT+CLCC`), read each second while one is under way and at once after a command or a line about a call; no SIM, network or airplane check before dialling, so that an emergency number always reaches the modem, which decides; while another call is under way `Dial` answers `IN_CALL`, an emergency number's too, so the caller hangs up and waits for the end first (which side does it is the owner's choice, phone.md P4); a hang-up that did not end the call tried again on the next `HangUp` (`ATH` after an `AT+CHUP` the modem took); a dialled call `AT+CLCC` has not listed 5 s after `ATD`'s answer failed, and hung up in case the modem is only slow; an unmute the modem refused outside a call sent once the next call is answered; a number ending in `#` (a code) refused until codes come; a second call left alone until the first ends; where a call wants the speaker, and gives it back, only logged until Audio's Route exists; step 4, mobile data: with the `data` setting on (off by default) and the modem registered, channel 2 dials the default bearer (`ATD*99***1#`, the access point set first if the `apn` setting names one) while the AT channel is held, never while a call is under way, and a call's command given meanwhile gives the dial up (no failure counted) until the call ends; then carries PPP to NuttX's pppd on a thread of its own, through a raw pseudo-terminal; the link gets a host-only netmask, and Network routes traffic through it when it is the link in use; a failure hangs up and tries again after 30 s, doubling to 10 minutes; its state on the topic (off, connecting, on, failed), with the link's address and name servers for Network |
| `src/data/` | the data program, `pnut_data` (RFC 0007): Messages (RFC 0029), the device's store of text messages, in files appended to, and the Messages app's notifications (RFC 0020): one for each conversation with unread messages, taken back once it is read, a delivery's with an alert; "Couldn't send" and "A message could not be kept" of their own; a call that finds 8 in flight waits; when Notifications is reached, or back, the newest unread conversations posted again quietly with their newest message's time, at most 16 less the notices it has up; a send that fails while Notifications is away told quietly once it is back, with the time it failed; a conversation gone takes its history lines with it; and Storage's first part (RFC 0011): the card in each slot Board's description gives, mounted at `/media/sd<n>` as the program starts, FAT only and never formatted, announced on the `storage` topic; Storage writes nothing on a card; and Contacts (RFC 0038), the address book and the call history: a file for each contact in 32 folders with an index each, numbers matched by their last 9 digits (and, for Dial, contacts found by the digits typed so far), the calls of the last 90 days in a file for each month |
| `src/media/` | the media program, `pnut_media` (RFC 0007): Haptics (RFC 0033), the vibration motor Board's description names, opened through NuttX's force-feedback driver; named effects (tick, click, double click, notification, ring, alarm, success, error), the short ones from a DRV2605's own library, the others as steps of a level, and callers' patterns of up to 16 steps and 5 s; one vibration at a time, by use (app, interface, notification, ring, alarm): a higher one stops a lower, a lower one asked meanwhile is dropped; an app's at most one a second; the settings `haptics.strength` (weak, medium, strong) and `haptics.interface` (off); what plays on the `haptics` topic; `pnut.Haptics`, whose uses no one checks yet |
| `src/radios/` | the radios program, `pnut_radios` (RFC 0007): Radio (RFC 0034), the LoRa radio Board's description names, through NuttX's SX126x driver listening in the background; one caller at a time opens it with a LoRa configuration and a way of listening (always, or the chip's duty cycle), and gets the packets heard as a stream with credit (the 8 newest kept for a slow reader); every send checked against the region's band plan (EU868: the channel wholly in a sub-band, the power at the antenna by the antenna's gain, the air time per sub-band over the last hour, counted by the SX126x's formula), then sent on a worker; the region from the `radio.region` setting (`auto`: the plan of the radio's band), the antenna from `radio.lora.antenna` through Board's antenna line; airplane mode closes the radio; its state on the `radio` topic; `pnut.Radio`, whose callers no permission checks yet |
| `src/sensors/` | the sensors program, `pnut_sensors` (RFC 0007): Location (RFC 0035), the GNSS receiver Board's description names, over u-blox's UBX (`ubx.c`: frames, NAV-PVT, CFG-VALSET, MGA-INI, MGA-DBD); on only while a caller waits for a position or follows them, and 5 s after; at each start it is configured once it speaks (NAV-PVT, acknowledged aiding, AssistNow Autonomous), then given the time when the clock came from a network or the satellites, the last position strayed by its age, and the orbit data it dumped before it was switched off, kept with the last fix in `/var/lib/location/state`; what the driver kept from before is dropped; a Current answered from a recent fix without switching on, or when the time runs out with the best known; positions rounded to 0.05 degrees unless precise; the `location` topic (on, fix, satellites, never where), and the satellites' time on `gnss_time` for Time; `pnut.Location`, whose callers no permission checks yet. And Motion (RFC 0036), the BHI260AP sensor hub's virtual sensors through NuttX's uORB topics, each open only while wanted, the first opened on a worker (it uploads the hub's firmware): still or moving from the hub's stationary and motion detectors, and the facing (up, down, upright, on its side) from three accelerometer readings when the device became still or its angle changed, the accelerometer off again, on the `motion` topic; today's steps from the hub's count, held in the hub for a minute unless followed, kept in `/var/lib/motion/steps` (saved every 10 minutes while they change and as Motion stops), the hub's own restart told by its count going down, and started again at local midnight by Time's offset; the activity (still, walking, running, on a bicycle, in a vehicle); the gestures picked up and lifted to be looked at on the `gestures` topic, for the system UI; the settings `motion.steps` (steps and activity), `motion.wake` (the gestures) and `motion.face_down` (the system UI's); `pnut.Motion`, whose `motion.activity` permission no one checks yet |
| `src/ui/` | the ui program, `pnut_ui` (RFC 0007): the system UI (RFC 0019) on LVGL 9.2, 1 bit, on its event loop, its screens stacked, Home at the foot: Home (the date, the big clock, six shortcuts), Menu in two pages of tiles and its two folders, and for each app not built yet a screen that says so, "Not available yet"; Settings, so far Notifications and Focus modes (below), Language (English and the pack in the slot, each by its own name, the one in use ticked; the other chosen, "Restart in Polski" confirms, the choice is written and Power asked to restart; refused or unanswered, the choice put back), Wi-Fi (its switch, the network joined, the networks in reach from a scan, redrawn at most every 5 s while it goes on; a known or open network joined at once, a new one through the join screen, its password only ever in the field's buffer and the request, both wiped; Scan again, Leave and Forget, Forget asking first) and Cellular (mobile data, the access point, the modem; the network, the signal and the SIM to read); the SIM PIN screen over any screen while the SIM asks for its PIN or PUK (the letter keys' digits on the Q20 keyboard; a PUK then a new PIN; the codes only in its buffers and the requests, wiped; Skip until the SIM asks anew); an alarm ringing (Clock-Ringing, `ring.c`), the system UI's own full screen over any other (`full.c`, for the call screens to reuse), from Time's `alarm` topic and its List: the newest that rings, its label in capitals, the time it went off and the date; any key or tap snoozes it while a snooze is left, Enter or the middle softkey held a second stops it, a timer's left softkey, +1 min, has Time ring it again in a minute (a Snooze of one minute, three at most, then gone), any other key or tap stops it (its middle softkey Stop), nothing taken until the glass has shown it for half a second, nor by the screen beneath once it goes until the glass shows that for half a second; Home refused, an app's first screen and the SIM PIN put beneath it until it ends; Time vibrates while it rings, no sound until Audio; other programs' settings read and set through Settings' own calls, read again when the settings topic tells of a change (`setting.c`); the header follows the signal, Wi-Fi, the time and the battery from their topics; the screen Board's description names, mapped, drawn when the redraw rule says (keys gathered for half a second, other changes at once, an app's own changes gathered for a second and its screen drawn at most every two unless it asks `now` or `quiet`; a full refresh after five partial ones, at a change of screen, never while typing, and on switching apps, even to a screen that opens in a text field, going Home, and back from an app that leaves, crashes or is closed), only what differs sent; and Input (RFC 0027), a module of it, the only reader of the keyboard, the function keys and the touch screen Board's description names: RFC 0019's key map (`keymap.c`), held keys repeated after half a second, 20 times a second, the keys already waiting on the keyboards read first whenever a held key's timer comes due (a key let go while the loop was busy is let go, never taken as held); its strings in English, marked for gettext and translated in its domain `pnut-ui` (`text.h`: `_()`, `N_()` for tables, `NG_()` plurals, `C_()` and `NC_()` in a context, as the dates' names and patterns), the compiler checking each format against the English; its fonts (IBM Plex, `theme/fonts`, with the packs' „ ‚ € and narrow no-break space) and icons (`theme/icons`, the owner's design) made at build time in `build/ui`. And apps (RFC 0037, steps 1 and 2): `pnut.Ui` served on `ui`, an app named by Service states' Who (a service with a manifest in `/etc/apps`, started by the system UI from its Menu or Home tile, or a program typed in a developer's shell under the id it gives, never an app's, its place and crashes never kept); up to four at once (the open one, one kept warm, one opening, one stopping; `host.c`): the UI's own Busy "Opening <app>…" after 0.7 s, an Open owed within 10 s (Service states' Start waited as long, and one not answered by then stopped as at that deadline), a tile whose start fails (at once, refused by Service states later, or not answered by the Open's deadline) saying "Couldn't open <app>" in its place, with Close, until the next key or tap, Home (Alt and Backspace held, outside a text field) keeping the open app warm, a warm app brought back with Shown, the open app told Hidden when it goes behind (kept warm, or its screen under one of the system UI's own: the centre, the SIM PIN, any other; not its own sheets, options or Busy, nor a banner) and Shown when its screen is on top again, Stop's deadline of 3 s, an app's slot kept until its task has exited (Service states' services topic: an app whose task exits before it opens has crashed; one whose tile is pressed while its old task exits, or with no slot free, shows "Opening <app>…" at once and starts as soon as it can; past Stop's deadline the slot is free for other apps, but the same app starts only once the topic, or Service states' Get where the topic may have missed it, says its old task is gone: stopped, restarting, or for Get a service it does not know), its resume token kept until it gives another, leaves or crashes, "Waiting for <app>…" after 3 s of an answer owed and "<app> isn't responding" (Wait, Close) after 10, an app that reads no event for 3 s closed, three crashes in a row disabling it until "Try again"; its events down Open's stream as its credit allows; its screens in the templates List, Detail, Empty, Busy and Conversation (catalogue level 2: bubbles with their marks and times, older ones a page above, the composer's typed text submitted or echoed live), Form and Choice (level 3, step 3: a Form's rows typed in place, switched, or opening the app's pickers; one of several with its radios), the Editor (level 4: a text of up to 32 KB in LVGL's text area, written down after its Show and read back in chunks of 3 KB with Text and ReadText, typed with Enter a new line and Find held with W A S D moving the cursor, sent up after a pause in typing, on Done and before Back, an option, Hidden or Stop; read-only in whole-line pages, Space and Shift+Space turning them), Readout (level 4, #142: the calculator's and the dialler's; the history's lines, a typed line whose letter keys type what the Q20 prints on them, with no Alt, Alt and Backspace tapped clearing it, submitted with the row focused (Enter, or the middle softkey's key F2, held half a second submits it held; with a row the app marks focused, as Dial marks a row that would call an emergency number, only so, the other rows as ever, until the next edit) and echoed live, its digits alone drawn in threes when the app asks (PH1's "601 234 5"), a large line and a small one under it, the app's rows, a hint and touch keys; the primary action as an icon), Month (level 4, Cal-Month: a month's grid from Monday, the app's dots and bars under its days, today underlined, the day focused moved by A and D, W and S, Space and Shift+Space or a tap, its events under the grid; the app told each move, one unanswered at most, and answering with the month's marks and the day's events; a date picker over the whole screen without them), Grid (level 5: rows by columns of square cells, up to 8 by 8, each up to 4 characters, empty, plain, bold or inverted, under a status line, for a board's game; W A S D and a swipe sent to the app as moves, one unanswered at most, the last made meanwhile told once the app answers with the grid, of which only the cells that changed are drawn again; a tap on a cell sent as that cell; an option's letter typed on the board chooses it), and the sheets Confirm, Busy, Choice and Number, and Time and Date over the whole screen (a day's grid, a year's months, twelve years), drawn as the canvas's boards; a List's row of its own action (Enter and the middle softkey run it, sent as Middle, E and a tap open it), with a box ticked in place (Rem-Today) or a call's arrow in or out (Phone-Recent); the views an app declares for a screen, its title marked ▾, their menu under the title from a tap on it or Options › View (Cat-List-View), the one chosen sent to the app; command letters in its options; outside a text field a digit key, or Alt and a letter key on the Q20, types the pickers' digits; and Notifications' side (RFC 0020, `notif.c`, `scr_notif.c`): the header's indicator (the apps of the newest notifications Quiet and above, three at most, and a moon under Do not disturb) and a banner over its title row for a Normal or Urgent arrival (the app's icon, the sender, the text; arrivals gathered into one banner at most every 5 s, several as "N new"; an Urgent one at once with a full refresh; none while the owner types (Notifications told so: nothing vibrates), shown once the field is left if that notification is still there; dropped if its app came on screen meanwhile or it is gone; its line read once more when a read is refused, dropped if that fails too; gone at the owner's next key or tap once the glass has shown it; an app's words drawn as the templates draw them, a private one's public text after a lock, "Private notification" without one); the centre, Alt+N outside a text field or a tap on the header (a heading per app, the app of the newest first; each row its initials or the app's icon, title, text and time, none if the clock was not set; Open starts the app with Welcome's reason NOTIFIED and the notification's action (while its old task exits, as soon as it can, "Opening <app>…" over the centre meanwhile), or, running, sends it Notified (a warm one brought back, or the open one under the centre, told Shown first); the notification dismissed and the centre gone once the app's screen is on top; if the app cannot be opened, the notification stays and the centre says "Couldn't open <app>" (in place of a tile's screen that says so) until Open is tried again, the centre is left or the notification is gone, and says nothing, nor logs a warning, when the owner stopped it: on the UI's Busy, with Home, or by opening another app; X dismisses one; Options: its second action, Clear all, History), the history (the dismissed ones, newest first, read only, older ones read as the focus nears the end); and an app asked before it notifies, a sheet over the screen (Proto-Perm-Notif: "<App> wants to notify you", about its channel's kind; Allow Y, Allow quietly U, Don't allow N, never steering letters), never while the owner types, nor over the SIM PIN or an alarm ringing (asked once it goes), the next app waiting after; Back answers nothing and the app is asked again only once it posts after the Back (the topic's count of held posts moves), the sheet taking no key for half a second after it appears; Settings › Notifications (the apps, each its channels and the owner's answer; an app's permission and its channels, each its importance, one of Silent, Quiet, Normal and Urgent; a change not taken says "Not saved: Settings did not take it", the old value kept) and Focus modes (Do not disturb, `notifications.dnd`) |
| `src/apps/` | the native apps (RFC 0037), each a program of its own, which the system UI starts through Service states when the owner opens it; its manifest from `manifest.toml` in `/etc/apps/<id>.manifest`: `messages/`, Messages, `pnut_msgapp` (the service `org.pnut.messages`), step 2: the inbox (a List of the conversations, newest first, read whole when shown: the number's last two digits for a lead, the newest text, its time), a thread (a Conversation of the messages, six a page, older ones above; the owner's with their marks; the composer counting an SMS as Msg-Spec does, `53/70`; what is typed sent by SMS to the thread's peer; the reply being typed kept for its thread from the composer's live echoes and given back, counted, whenever that thread is shown again, after the centre, the SIM PIN or Home and back, or for a notification of it, until it is sent, the conversation is deleted or another thread is opened), Mark read, Delete conversation and Delete message asked first; its place kept while it is behind; opened from one of its notifications, that conversation (Welcome's NOTIFIED, or the event Notified, with its action `open`); while it is behind (Hidden), a message arriving in the open thread shown but not marked read, the thread read and marked on Shown; its strings translated in its own domain, `org.pnut.messages`; `common/edtext.c`, an app's side of the Editor's text: written down after its Show in chunks of 3 KB (Text), read back after each Edited (ReadText), a newer one taking the place of a reading not done; `calculator/`, Calculator, `pnut_calcapp` (the service `org.pnut.calculator`), from Menu's Tools: one Readout (CA1), the sum typed with the letter keys' printed digits and signs or the touch row, what it comes to shown large as it is typed once it holds an operator, Enter calculating it (`calc.c`: × and ÷ before + and −, brackets, percent the shop's way, binary floating point to 12 significant digits, both separators read, the language's written), the sum and its result up into a history of six lines and the result carried on into the line, the next sum calculated with its value, not its 12 digits, while the line starts with it (1 ÷ 3, then × 3, is 1); a sum with no result leaves the large line empty and says why under it (Can’t calculate this, A bracket is missing, Can’t divide by 0, Too large, Too long); Options › Clear history, asked first; the line and the history kept in its resume token while it is behind, gone once it is left; its strings in its own domain, `org.pnut.calculator`; `netradio/`, the Radio app's library before its screens (`org.pnut.netradio`, `PNUT_APP_NETRADIO`, built into nuttx-apps' library for now): the Radio Browser directory's client (`netradio_dir.c`, for a worker thread, on `pnut/http.h`, its name `pnut-radio/0.1` and nothing else about the owner): a server from `all.api.radio-browser.info`'s list, the seed's pick, else `de1.api.radio-browser.info`; the most voted stations, or those whose name has the words, MP3 over http:// at 128 kbps at most and working, 50 at most, each its uuid, name (96 bytes), URL (`url_resolved`, else `url`; 256 bytes, longer left out), tags, country and bitrate; read as the answer comes by a reader of an array of flat objects (`netradio_json.c`: one key and one value held, nested values and other elements skipped, escapes and surrogate pairs undone, cut at a whole character), the stations read before an answer breaks off kept; the MP3 decoder (`netradio_mp3.c`), minimp3 (RFC 0032) layer III alone, in plain C, at -O2, fed a stream's bytes as they come and giving 16-bit samples a frame at a time, its state, input (16 KB) and samples on the heap (27 KB), minimp3's 16.6 KB of stack its caller's (`NETRADIO_MP3_STACK`, 24 KB, for a decoding thread); frames decoded only while more than 4 KB wait, so that minimp3 always has the next frame's header and never starts over, junk dropped but for the last 2308 bytes, where a frame may begin |
| `proto/` | the interfaces, their topics and their settings (RFC 0023, RFC 0025): one `.proto` file each, their numbers in `proto/interfaces.md`; pnut-os's own in `proto/pnut/`: its options, and `pnut.Error`, an error answer's detail |
| `src/tests/` | the unit tests, built as programs for the simulator |
| `po/` | the language packs' catalogues (RFC 0017, #88): `po/<domain>/<language>.po` for the domains `pnut-ui`, `org.pnut.messages` and `pnut` (the library's names of days and months), and `po/languages`, each pack's code and its name in itself; `make po` writes in the strings marked since, `make packs` builds the packs in `build/packs/<language>/`, and `make test` fails for a string without a translation, one no longer marked, or one whose printf arguments differ from the English |
| `tests/unit/` | the unit tests, with cmocka; `test_ui_langs` draws the system UI in each pack's language (`tests/screens/<language>-*.png`), through a gettext of its own that reads the packs as NuttX's does (`fake_gettext.c`) |
| `tests/screens/` | the system UI's screens as its tests draw them, compared by `make test` |
| `tests/proto/` | interfaces for the tests |
| `tools/` | the build's own tools: `configure-target.sh` configures NuttX for a target; `sim-test.py` runs programs in the simulator; `protoc-gen-pnut`, protoc's plugin for the interfaces' clients, servers, topics, settings and references, run with nanopb's by `generate.sh`; `stage-etc.sh` stages `/etc`, with `board-description`, which compiles a target's `board.toml`, `settings-defaults`, which compiles its `defaults.toml`, and `app-manifest`, which compiles each built-in app's `manifest.toml`; `gen-zones` writes the time zones' table from the tz database, kept in the source; `screens.py` compares the system UI's screens, as its tests draw them, with the images kept in `tests/screens` (`make screens` keeps new ones); `mkfont.py` and `mkicons.py` make the system UI's fonts and icons, with the packages of `requirements.txt` (`make ... UI_PYTHON=`); `i18n.py` finds the strings marked in C, keeps the catalogues up to date with them, checks them, and compiles them into GNU gettext's `.mo` (no gettext tools needed); `ram_statics.py`, which `make ram-check` runs, reads the device build's map (`nuttx/nuttx.map`) for each object of pnut-os's statics in the ESP32-S3's internal RAM (`dram0_0_seg`), and fails for one over 1024 bytes, naming them |
| `tools/device/` | for working with the device over its USB serial console, with pyserial (on Debian or Ubuntu: `apt install python3-serial`): `nsh.py` runs shell commands and prints their output, stopping at the first that does not finish in time (its exit status does not tell whether a command succeeded on the device); `uiscreen.py` presses keys (`keys ...`) and saves what the screen shows as a PNG, none when a command printed a `keys:` or `nsh:` error |

As the code arrives:

| Path | What |
|---|---|
| `src/<program>/` | the system's other programs and their services |
| `proto/` | the interfaces, topics and schemas, as `.proto` files |
| `sdk/` | the SDK for app developers |
| `docs/` | reference documentation |

## Contributing

- **C11 in NuttX's style,** checked by `make style`; every file carries an
  SPDX license line.
- **Commit messages name the part they touch,** as NuttX's do:
  `system/settings: ...`.
- **Changes go through pull requests** to `master`, squashed into one
  commit; the checks must pass.

## License

[Apache 2.0](LICENSE), like NuttX. The design documents are CC BY 4.0, in
their own repository.
