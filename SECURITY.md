# Security

## Reporting a vulnerability

Report it privately. Never report a vulnerability in a public issue, a
pull request, a discussion, or anywhere else in public.

Use **Report a vulnerability** on the repository's **Security** tab
(<https://github.com/pnut-labs/pnut-os/security/advisories/new>). Only you
and the maintainers see the report. If the button is ever missing, open
an issue that says only that you have a security report and asks for a
private way to send it, with no details in it.

Problems in the NuttX forks, [pnut-labs/nuttx](https://github.com/pnut-labs/nuttx)
and [pnut-labs/nuttx-apps](https://github.com/pnut-labs/nuttx-apps), as
pnut-os builds them, are reported here too.

## What to include

- The part: a program, a service, an interface, an app, a tool, the
  build.
- The commit or the firmware it was found in, and the target (`sim`,
  `qemu` or `tdeck-max`).
- What an attacker can do, and from where: over Wi-Fi, mobile data, SMS,
  LoRa, USB, a memory card, or from an app on the phone.
- How to make it happen, in the simulator or a unit test if you can.
- Made-up data only. Remove phone numbers, names, messages, network
  names, positions and keys from logs and pictures.

## What happens next

pnut-os is a small project. The maintainers read each report, may ask you
questions in private, and work on a fix. The fix and an advisory are
published once the fix is ready. Tell us if you want to be credited, and
under what name.
