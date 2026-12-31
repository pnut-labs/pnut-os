# Contributing to pnut-os

Thank you for helping. This page holds the rules, and the way a change
gets in. Where to start, and what help is wanted, is on the docs site's
[How to help](https://pnut-labs.github.io/docs/contributing/) page. The
working rules for code, the same for people and AI agents, are in
[AGENTS.md](AGENTS.md).

## Before you start

- **A small fix** (a typo, a clear bug with a clear fix): open a pull
  request.
- **Anything larger:** open an [issue](https://github.com/pnut-labs/pnut-os/issues)
  first. Say what you want to change and why, and wait for an answer
  before you write much code. Someone may be on it already, or the design
  may say otherwise.
- **A change within what an accepted RFC says:** an issue is enough.
- **A new service, interface or setting the owner sees** needs an RFC,
  or an amendment of one, in
  [pnut-labs/design](https://github.com/pnut-labs/design): copy its
  template and open a pull request there. The code follows once it is
  accepted.
- **A change to NuttX** (the kernel, a driver, the board) goes to the fork,
  [pnut-labs/nuttx](https://github.com/pnut-labs/nuttx) or
  [pnut-labs/nuttx-apps](https://github.com/pnut-labs/nuttx-apps), one
  change per pull request. The forks have no issues of their own: report
  their problems here.

## Rules

- **Made-up data only.** Code, tests, comments, docs, commit messages,
  issues, pull requests and screenshots never hold a real phone number,
  IMEI, ICCID, PIN, person's name, message, Wi-Fi network name or
  passphrase, position, key or private URL. Use made-up ones; an
  example app's id is under `org.example`.
- **Personal data stays out** of logs, issues and screenshots. Logs, shell
  output, modem answers and pictures of the screen can show other
  people's numbers, names, messages, networks and where the phone was.
  Replace them with made-up values before you post.
- **Licence.** pnut-os is under [Apache-2.0](LICENSE). What you contribute
  is under Apache-2.0 too, as section 5 of the licence says. There is no
  CLA. Keep the copyright lines a file has. A new source file (C, a
  Makefile, a script, a `.proto`) starts with the header the others of
  its kind have: its path, the line `SPDX-License-Identifier: Apache-2.0`,
  and a copyright line naming the contributor, the person who opens the
  pull request.
- **Files from elsewhere** (a font, a sound, a library) come under a
  licence compatible with Apache-2.0, for example MIT, BSD, ISC,
  Apache-2.0, zlib, the SIL Open Font License for fonts, or public
  domain; GPL or LGPL only with the maintainer's yes. Unsure whether a
  licence is compatible: ask in an issue. They keep their own licence
  and notices: the system UI's fonts list theirs in
  `src/ui/theme/fonts/README.md`.
- **AI-assisted contributions are welcome,** on these terms:
  - The person who opens the pull request is responsible for every line
    in it: they have read it, understand it, and can answer questions
    about it.
  - Contributors' commits made with an AI tool end with
    `Assisted-by: <tool>:<model>`, the form the NuttX forks use (such as
    `Assisted-by: Claude:claude-opus-5-5`), and so does the pull
    request's description, which becomes the commit message on `master`.
    The maintainers' own commits name the tool with `Co-Authored-By:`.
  - Translations a tool wrote are welcome: say in the pull request that
    they are machine-written, so that a native speaker can check them.
  - Run the checks yourself (below), and say in the pull request what
    you ran.

## Making a change

1. Fork the repository and branch from `master`.
2. Build and test as the [README](README.md) says.
3. Write the test with the code. A fix comes with a test that fails
   without it. The tests use fakes of the services the code talks to; see
   [Testing](https://pnut-labs.github.io/docs/testing/).
4. Run `make style` and `make test`. A change to what the system UI draws
   also runs `make screens`: look at each image it changed, and commit
   them. A change to libpnut, the system program, Radio, Messages,
   Contacts or the mesh's two programs also runs `make sim test`. CI
   builds every target, the device's too: run `make tdeck-max` yourself
   only if you have its toolchain.
5. A new or changed string on screen is translated in every catalogue
   under `po/` (Polish and French today), or `make test` fails. See
   [Languages](https://pnut-labs.github.io/docs/system-ui/languages/).
   Machine-written translations are said to be so in the pull request.
6. Write the commit message as the log does. The subject names the part,
   then says what changed: `Unit tests: each source compiled once, not
   once per test`. The body says what and why, and how it was tested.
7. A change of behaviour also changes the docs: a pull request in
   [pnut-labs/docs](https://github.com/pnut-labs/docs), merged after this
   one.

## Pull requests

- **One topic** per pull request.
- **CI must pass:** every target builds, the tests pass on the computer
  and in the simulator, and the style check passes.
- **The description** says what changes and why, how it was tested (the
  commands, the target, on a phone or not), which screens changed, and
  the issue or RFC it belongs to. The template lists it.
- **An automated reviewer may comment.** Answer its comments as you would
  a person's: fix, or say why not.
- **During review,** please don't force-push a branch under review; add
  commits.
- **Maintainers squash-merge:** the pull request becomes one commit on
  `master`, its title the subject and its description the body. Write
  them as a commit message.

## Reporting bugs

Open an [issue](https://github.com/pnut-labs/pnut-os/issues/new/choose)
with the bug template. Say what happened, what you expected, how to make
it happen, and on what: the target, the commit, built how. Add the log
lines that matter (`logs warning`, `logs crashes`, `dmesg` on the phone),
with personal data removed.

## Security

Do not report a vulnerability in a public issue. See
[SECURITY.md](SECURITY.md).

## Where to ask

- About the code: open an [issue](https://github.com/pnut-labs/pnut-os/issues).
- About the design, or an idea before it is a proposal: the design
  repository's [Discussions](https://github.com/pnut-labs/design/discussions).
