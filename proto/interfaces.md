<!-- SPDX-License-Identifier: Apache-2.0 -->

# Interfaces

Every interface has a number, given in its `.proto` file with
`option (pnut.iface)`, and never reused (RFC 0023). This is the list.

| Number | Interface | File |
|---|---|---|
| 1 | `pnut.Settings`, every setting (RFC 0025) | `proto/pnut/settings.proto` |
| 2 | `pnut.Services`, the services' states and which task is which (RFC 0006) | `proto/pnut/services.proto` |
| 3 | `pnut.Time`, the clock and the time zone (RFC 0028) | `proto/pnut/time.proto` |
| 4 | `pnut.Board`, the device's description (RFC 0024) | `proto/pnut/board.proto` |
| 5 | `pnut.Telephony`, the modem, the network and calls (RFC 0030) | `proto/pnut/telephony.proto` |
| 6 | `pnut.Messages`, the device's text messages (RFC 0029) | `proto/pnut/messages.proto` |
| 7 | `pnut.Log`, the kept log and the crash reports (RFC 0026) | `proto/pnut/log.proto` |
| 8 | `pnut.Wifi`, the Wi-Fi radio (RFC 0031) | `proto/pnut/wifi.proto` |
| 9 | `pnut.Haptics`, the vibration motor (RFC 0033) | `proto/pnut/haptics.proto` |
| 10 | `pnut.Audio`, the speaker (RFC 0032) | `proto/pnut/audio.proto` |
| 11 | `pnut.Radio`, the low-power packet radios (RFC 0034) | `proto/pnut/radio.proto` |
| 12 | `pnut.Location`, the GNSS receiver (RFC 0035) | `proto/pnut/location.proto` |
| 13 | `pnut.Motion`, the motion sensors (RFC 0036) | `proto/pnut/motion.proto` |
| 14 | `pnut.Ui`, the system UI's interface for apps (RFC 0037) | `proto/pnut/ui.proto` |
| 15 | `pnut.Power`, the device's restart (RFC 0007) | `proto/pnut/power.proto` |
| 16 | `pnut.Notifications`, the notifications posted, the owner's answers, the alerts (RFC 0020) | `proto/pnut/notifications.proto` |
| 17 | `pnut.Alarms`, Time's alarms for apps (RFC 0007, RFC 0037; before their RFC) | `proto/pnut/alarms.proto` |
| 18 | `pnut.Contacts`, the address book and the call history (RFC 0038) | `proto/pnut/contacts.proto` |
| 19 | `pnut.Mesh`, the mesh layer: nodes, channels, the owner's identities (RFC 0039) | `proto/pnut/mesh.proto` |
| 20 | `pnut.MeshProvider`, between the mesh layer and a mesh's provider (RFC 0039) | `proto/pnut/mesh_provider.proto` |
| 65000 | `pnut.test.Echo`, libpnut's tests | `tests/proto/pnut/test/echo.proto` |

Numbers from 65000 are for tests.
