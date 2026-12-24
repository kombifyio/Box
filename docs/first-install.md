# First install over USB

How an empty board becomes a working kombify Box in one go: a browser writes one
image that already carries the person's Wi-Fi and a single-use link ticket, the
board restarts, joins the Wi-Fi, links itself to the account and answers. Any
program that can write ESP32 flash over USB can do the same.

## Files of a release

Per board, next to the update files, a release on
[kombifyio/Box](https://github.com/kombifyio/Box/releases) carries:

- `box-first-install-<board>.bin`: everything from flash address 0 in one file.
  Bootloader, partition table, empty settings, and the application in the first
  slot. Bytes nothing needs are `0xFF`.
- `box-first-install-<board>.json`: its manifest.

A browser cannot read GitHub release files from another website. The same files
are therefore on `https://assets.kombify.io/box/releases/v<version>/` (never
changed after publication) and
`https://assets.kombify.io/box/releases/latest/<board>.json` names the newest
release of a board.

```json
{
  "schema": "kombify.box_first_install.v1",
  "board": "waveshare-esp32s3-touch-lcd-1.85",
  "chip": "esp32s3",
  "version": "0.80.0",
  "source_sha": "<commit>",
  "flash_size": 16777216,
  "image": { "url": "box-first-install-<board>.bin", "size": 0, "sha256": "" },
  "setup": { "offset": 77824, "size": 4096, "format": 1 },
  "app": { "offset": 131072, "size": 0, "sha256": "", "md5": "" }
}
```

`image.url` is relative to the manifest. Check `image.sha256` before writing.
`app.md5` is there because the chip's own loader can compute an MD5 over its
flash: it shows that the application arrived complete, nothing more.

## Which board is it?

The USB identity names only the chip, and two boards share one chip. While the
chip is in its loader, the installer asks the board's I2C bus which parts answer:

| Board | Chip | SDA, SCL | Answers at |
| --- | --- | --- | --- |
| `waveshare-esp32s3-touch-lcd-1.85` | ESP32-S3 | 11, 10 | `0x20` and `0x18` |
| `waveshare-esp32s3-rlcd-4.2` | ESP32-S3 | 13, 14 | `0x70` and `0x18` |
| `waveshare-esp32c6-touch-amoled-1.8` | ESP32-C6 | 8, 7 | `0x34` and `0x18` |

An installer that finds none of these writes nothing.

## The setup record

`kbx_setup` is a 4 KiB data partition (subtype `0x40`) at `0x13000`. The
installer places the record at its start before writing the image:

| Offset | Size | Content |
| --- | --- | --- |
| 0 | 4 | `KBXS` (`0x5358424B`, little-endian like every number here) |
| 4 | 4 | format, `1` |
| 8 | 4 | length of the JSON, 1024 at most |
| 12 | 4 | CRC-32 (zlib) of the JSON |
| 16 | length | `{"ssid":"…","password":"…","ticket":"kee_…"}` |
| `0xFFC` | 4 | boot counter, left at `0xFFFFFFFF` |

The ticket is the one of `KBX cloud enroll` ([cdc-protocol](cdc-protocol.md)):
valid once, for ten minutes, for this one device and account. Request it right
before writing. An open Wi-Fi has an empty password.

What the board does with it (`kbx_core/first_setup.c`):

1. It checks the length and the CRC. An erased partition means there is nothing
   to set up; a damaged or unknown record is erased. A record it could not read
   for the moment (flash read error, no memory) stays for the next boot.
2. It stores the Wi-Fi unless one is stored already, turns the wake word on and
   selects the kombify Cloud voice service.
3. Once online it redeems the ticket. After a network error it tries again, first
   after 10 seconds, later once a minute.
4. It erases the record 90 seconds after linking, after 15 minutes without a
   link, when the ticket is refused, or after the sixth boot that found it. Until
   then a board that loses power continues where it was.

The Wi-Fi password and the ticket are never logged. They lie in the flash
unencrypted until the record is erased, as the stored Wi-Fi does afterwards.

Over USB the running board also answers on its console, so an installer can show
progress and correct a mistyped password: `KBX hw?`, `KBX wifi?`,
`KBX wifi <ssid>|<password>`, `KBX cloud?` and `KBX cloud enroll <ticket>`.
`KBX wifi?` says `connected to <name>` only when the password given last works.

## Two networks

The board keeps two Wi-Fi networks and one that waits. It starts with the one
that worked last and goes to the other after two failed tries, so a board that
moves between two places, or whose Wi-Fi disappears, comes back by itself. A
network from `KBX wifi` replaces a kept one only after the board has joined it.
A new password can therefore be handed over before the router changes: the board
stays on the old one and moves over once the old one stops working. An image
from before the second network reads the one that worked last, and an update
keeps the network a board has.

A linked board also takes a new Wi-Fi from its owner without a cable. The board
makes its own key pair and reports the public key at its check-in. The owner types
the new Wi-Fi in kombify Cloud, the browser seals it to that key, and the board
receives the sealed text in the answer to a check-in while the old Wi-Fi still
works. It then waits like a network from `KBX wifi`. The board reports only
`waiting`, `joined` or `failed`. Its log never contains the password, and the name
only in the answer to `KBX wifi?` (`firmware/components/kbx_core/wifi_handover.c`).

## Boards that already run

The partition table changes only with a first install. An update over Wi-Fi keeps
the table a board has; without a `kbx_setup` partition the firmware skips this
step.
