<!-- SPDX-License-Identifier: Apache-2.0 -->

# MeshCore test vectors

Packets as MeshCore sends them, with their keys and what becomes of each, for
the tests of the MeshCore provider (RFC 0039). `tests/unit/mc_vectors.c` reads
them.

| File | Holds |
|---|---|
| `meshcore.txt` | the packets, one vector each: adverts, direct messages with their receipts, returned paths, channel texts, wrong or odd ones; and the keys |
| `utf8.txt` | texts, with what MeshCore's two UTF-8 functions answer |

**Everything is made up.** The keys are SHA-256 of labels such as
`pnut-os test vector: node a`; the positions lie in the Atlantic; the channel
is `#pnut-example`. The key of MeshCore's Public channel is not in here.

## Where they come from

[MeshCore](https://github.com/meshcore-dev/MeshCore)'s own code (MIT), commit
`0ec9083` of 2026-12-10, was built on a computer and only run, on a made-up
radio with a made-up clock, and what it sent was written down. None of its code
is in these files. AES, SHA-256 and the check of signatures, which MeshCore
takes from an outside library, were OpenSSL's there; signing and the shared
secret were MeshCore's own.

They were checked by a second program, written from the protocol's facts alone:
it made every vector again from its fields, byte for byte, and read each one
back. The keys, the secrets, the signatures, the texts and the receipts were
checked with libpnut's `pnut/crypto.h` too.

## The format

Plain ASCII, one `name value` a line, with one space between. The longest line
has 413 characters.

- `vector <name>` begins a vector, which goes on to the next `vector` or to
  `end`. At most 20 lines; no name twice, but for `packet` and `meshcore`.
- `end <number>` is a file's last line: how many vectors, or texts, stand
  before it. A file without it was cut short, and the reader refuses it. Whoever
  adds a vector changes the number; no test has it.
- A line that starts with `#` is a comment, an empty line nothing.
- **Bytes** are hexadecimal, in small letters; `-` is none. Texts and names are
  bytes too (UTF-8).
- **Numbers** are decimal: `time`, `type`, `attempt`, `lat`, `lon`, `feature1`,
  `feature2`, `left`, `back-after`. All others but names are bytes.
- **People** are `a`, `b`, `c`, `d` and the repeaters `r1`, `r2`, by their
  `identity-*` vectors, which come first. **Channels** are `1`, `2` and `tag`,
  by `channel-key-*`.

A line of `utf8.txt` is `utf8`, the bytes, and three numbers: whether MeshCore
takes them as a direct message's text and padding (1 or 0), whether they are
UTF-8 up to the first zero (1 or 0), and how many of them MeshCore would keep
as a node's name.

### Kinds

| `kind` | Fields |
|---|---|
| `identity` | `name`, `seed` 32, `secret` 64 (MeshCore's export form), `public` 32. `c`'s first byte is `a`'s |
| `shared` | `own`, `peer`, `shared` 32: from own's secret and peer's public key |
| `channel-key` | `channel`, `tag` (the #name it is made from, or `-`), `key` 16, `channel-hash` 1. `1` and `2` have the same hash |
| `advert` | `from`, `time`, `type`, `flags`, maybe `lat`, `lon`, `feature1`, `feature2`, `asked-name` (as the owner typed it), `name` (as sent), `app` (all after the signature), `signed` (what the signature covers), `signature`, `packet`, `hash` |
| `dm` | `from`, `to`, `time`, `type`, `attempt`, `text`, `plain` (before padding), `packet`, `hash`, `receipt` 4 |
| `path` | a returned path. `from`, `to`, `answers` (the vector it answers), `heard` (that message as `from` heard it), `path-len` 1, `path`, `extra-type` 1, `extra`, `plain`, `receipt` (or `-`), `packet`, `hash`; `path-back` has `route`, the path it is sent along |
| `ack`, `multi-ack` | `from`, `to`, `answers`, `heard`, `route`, `receipt` 4, `tail` 2 (do not compare), `left`, `packet`, `hash` |
| `channel-text` | `channel`, `time`, `sender`, `asked-text`, `body` (name, ": " and text, cut at 160), `plain`, `packet`, `hash` |
| `region` | `region`, `region-key` 16, `code` 2, `same-as`, `packet`, `hash`: for whoever adds regions |
| `heard` | `by`, `why` (the comment, as bytes), `packet`, `want`, `meshcore`: one packet, heard by a fresh `b`. With `want route` also `path-len` 1 and `path` (the route to keep), `receipt` 4 (or `-`: none that `b` waits for), `back` (the packet `b` sends then, or `-`; its last four bytes before the padding are the random `b0 b1 b2 b3`) and `back-after`, in ms |
| `sequence` | the same with several packets, one after another, heard by one `b`; `want` has one word for each |

`hash` is the packet's identity for duplicates, 8 bytes. Random bytes in
MeshCore's packets are `b0`, `b1`, ... here, so that they are the same each time.

### `heard` and `sequence`: the listener

`b` knows the nodes `a` and `c`, has the channels `1`, `2` and `tag`, has heard
no advert, and waits for one receipt, `11223344`.

`want` is what pnut-os's provider does:

| `want` | Means |
|---|---|
| `drop` | nothing: no text, no node, no receipt sent |
| `text` | hand on a direct message, then send its receipt |
| `receipt-only` | a later try of a message it has: only a receipt, that try's own |
| `channel-text` | hand on a channel text |
| `advert` | a node |
| `receipt` | the receipt it waits for |
| `route` | a returned path: keep the route; take the receipt in it, if it is one waited for; send our own path back, if this one came by flood |

`meshcore` is what MeshCore's code did, one line for each thing: to read, not to
compare. Its `receipt-not-ours`, `request` and `command` lines come from the
simulated node, not from MeshCore's companion program.

**pnut-os does otherwise than MeshCore on purpose** in: `odd-dm-command-data`,
`odd-dm-room-post`, `odd-dm-command` (rooms and commands are not in the first
version), `bad-channel-data`, and `seq-two-tries` (RFC 0039: one message, three
receipts).
