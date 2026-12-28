# Media handoff: access to an image while SCSI runs

With the media handoff, a computer can read and write a removable-media image
on the SD card while the ZuluSCSI keeps emulating SCSI drives. The media is in
one place at a time: the SCSI host has it, or the computer has it. Each move
looks like an eject and an insert, so neither side works from stale data.

It works over USB, and on boards with a Wi-Fi chip also over the network.
Everything is off by default.

- [Requirements](#requirements)
- [Settings](#settings)
- [Using it over USB](#using-it-over-usb)
- [Commands](#commands)
- [When the SCSI host wants the media](#when-the-scsi-host-wants-the-media)
- [Over Wi-Fi](#over-wi-fi)
- [Security](#security)

## Requirements

- An RP2040 or RP2350 based board, except the ZuluSCSI Blaster, which does not
  have enough RAM for it. It has not been tried on the ZuluSCSI Wide.
- For Wi-Fi: the `ZuluSCSI_Pico_2_DaynaPORT` firmware on a board with a Wi-Fi
  chip, and no SCSI network device (`NEx.img`) on the card.
- The image is a removable-media type: Zip (`ZP`), removable disk (`RE`),
  magneto-optical (`MO`) or floppy (`FD`). Fixed disks have no way to tell the
  host that their content changed.
- 512-byte sectors, and the image file in one piece on the SD card. Images
  that the ZuluSCSI created itself, or that were copied to an empty card,
  normally are.

## Settings

In the `[SCSI]` section of `zuluscsi.ini`. They are read at startup.

| Setting | Default | Effect |
| --- | --- | --- |
| `USBMediaHandoff` | 0 | 1 turns the handoff on. |
| `USBMediaHandoffQuietTime` | 500 | Milliseconds without SCSI commands to the drive before a take is carried out, so that it does not land in the middle of a load or save. 0 to 60000, 0 = do not wait. |
| `USBMediaHandoffTakeTimeout` | 5000 | Milliseconds a take waits for that pause before it is refused as `scsi-busy`. 0 to 600000. |
| `USBMediaHandoffHoldTimeout` | 0 | Milliseconds a SCSI command that needs the media waits while the computer has it. 0 = refuse the command at once. 0 to 3600000. |
| `USBMediaHandoffHoldReadyCheck` | 0 | 1 makes TEST UNIT READY wait too. Needs `USBMediaHandoffHoldTimeout`. |

Wi-Fi settings, which also need `USBMediaHandoff = 1`, `WiFiSSID` and
`WiFiPassword`:

| Setting | Default | Effect |
| --- | --- | --- |
| `WiFiMediaHandoff` | 0 | 1 turns the network side on. |
| `WiFiMediaHandoffKey` | none | Secret that a client has to know. At most 63 characters. Set one: see [Security](#security). |
| `WiFiMediaHandoffKeyPlain` | 1 | 0 accepts only the HMAC answer, not the key itself as plain text. |
| `WiFiMediaHandoffHostname` | `zuluscsi` | mDNS name, here `zuluscsi.local`. |
| `WiFiMediaHandoffPort` | 4321 | TCP port. |
| `WiFiMediaHandoffIP` | DHCP | Fixed IPv4 address, with `WiFiMediaHandoffNetmask` (default 255.255.255.0) and `WiFiMediaHandoffGateway`. |
| `WiFiFirmwareUpdate` | 0 | 1 allows a firmware update over Wi-Fi. Also needs `WiFiMediaHandoffKey`. |

## Using it over USB

Each image that can take part appears as a USB drive without media, next to
the USB serial port. Commands go over the serial port (any speed except 1200,
DTR on):

1. Send `@take 4` to get the image on SCSI ID 4. The SCSI host sees an ejected
   drive, and the media appears in the USB drive.
2. Read and write the USB drive.
3. Eject the drive on the computer, or flush and close it and send `@give 4`.
   The SCSI host sees the media inserted again.

With `EnableUnitAttention = 1` the SCSI host is told that the medium may have
changed. With 0 it gets no such notice, and a host that keeps a directory in
memory has to read it again.

## Commands

A command is one line that starts with `@` and ends with CR or LF. It has to
arrive in one go; an unfinished line is dropped after 2 seconds. Replies are
lines that start with `@`. On the serial port they are part of the log, so each
has a time prefix like `[36101ms] ` and other log lines can come in between.
Replies are lists of `key=value`: ignore keys you do not know. The values of
`image=`, `name=` and `folder=` run to the end of the line and can contain
spaces.

| Command | Reply | Meaning |
| --- | --- | --- |
| `@status` | `@LUN ...` for each drive, then `@OK status ...` | Lists the drives and who has the media |
| `@take [id]` | `@OK take id= sectors= ro=` | The media goes to the computer |
| `@give [id]` | `@OK give id=` | The media goes back to the SCSI host |
| `@images <id>` | `@IMG id= n= size= ro= current= dir= name=` for each image, then `@OK images id= count= folder=` | Lists the images the drive can hold |
| `@load <id> <n>` or `@load <id> name=<file>` | `@OK load id= n= size= ro= name=` | Puts another image in the drive |

`id` is the SCSI ID. `@take` and `@give` need it only with more than one drive.

```
@LUN lun=0 id=4 owner=scsi sectors=196608 ro=0 scsi_rd_kbs=584 scsi_wr_kbs=0 image=ZP4.img
@LUN lun=1 id=5 owner=scsi unavailable=not-contiguous scsi_rd_kbs=0 scsi_wr_kbs=0 image=RE5.img
```

- `owner` is `scsi`, `usb` or `net` (a network client).
- `ro=1`: the image is read-only.
- `unavailable`: why `@take` would be refused.
- `scsi_rd_kbs`, `scsi_wr_kbs`: rate of the SCSI host's reads and writes in its
  latest operation, in kB/s, 0 if not measured.

`@OK status` has the handoff settings, `platform=` with the build environment
of the firmware, `wifi=` (`off`, `joining`, `no-ip` or `<ip>:<port>`), `git=`
and `build=`.

`@give` answers `forced=1` if the computer was still reading or writing after 5
seconds and the media was given back anyway.

Errors look like `@ERR take id=4 reason=scsi-busy`:

| Reason | Meaning |
| --- | --- |
| `disabled` | The handoff is off, or no drive takes part |
| `bad-id`, `no-such-lun`, `bad-argument` | Missing or wrong ID or argument |
| `no-card`, `no-image` | No SD card, or no image for that ID |
| `sector-size`, `not-contiguous` | The image cannot be handed over, see [Requirements](#requirements) |
| `scsi-busy` | The SCSI host kept using the drive. The media stays with it; try again later |
| `io-error` | The SD card reported an error |
| `write-failed` | `@give`: some data did not reach the SD card. The media stays with USB. Write the data again, or send `@give` again to hand it back as it is |
| `usb-owns`, `net-owns` | The other side, USB or the network client, has the media |
| `not-removable`, `no-image-folder`, `no-such-image` | `@images`, `@load`: no image to choose, or none with that number or name |
| `load-failed` | `@load`: the image could not be opened. The drive is empty now |

Events can come at any time:

| Event | Meaning |
| --- | --- |
| `@EVENT take id= source=usb-load`, `@EVENT give id= source=usb-eject` | The computer loaded or ejected the USB drive; the matching `@OK` follows |
| `@EVENT revoke id= reason=` | The media was taken away, for example because the card was removed or another image was loaded |
| `@EVENT io-error id= count=` | An SD card read or write failed; `count` is the total |
| `@EVENT write-failed id=` | The USB drive was ejected although an earlier write had failed |
| `@EVENT write-lost id= sectors=` | After a revoke: data that was not on the card yet is lost |
| `@EVENT scsi-wait id= cmd= timeout_ms=` | A SCSI command waits for the media: give it back |
| `@EVENT scsi-wait-end id= result= ms=` | The wait has ended: `given`, `timeout` or `bus-reset` |
| `@EVENT scsi-host-gone` | The SCSI host did not answer after a wait, so the bus was reset |

## When the SCSI host wants the media

Normally a command that needs the media while the computer has it is refused
with NOT READY, MEDIUM NOT PRESENT. Some hosts cannot handle that answer and
hang, for example while booting.

With `USBMediaHandoffHoldTimeout` set, the command waits instead and
`@EVENT scsi-wait` is sent. When the media is given back, the command goes on
and the host notices only the delay. While a command waits, the SCSI bus is
busy, so no other drive on it can be used. The host must not have a shorter
timeout of its own.

TEST UNIT READY is still answered at once, unless
`USBMediaHandoffHoldReadyCheck = 1`. That is for hosts which check for media
first and skip the drive if there is none.

## Over Wi-Fi

A client connects to TCP port 4321 at `<hostname>.local` (service
`_zuluscsi._tcp`) or at the address in the log. There is one client at a time;
a new connection replaces the old one. The board first sends a greeting:

```
@HELLO zuluscsi-media-handoff version=1 platform=ZuluSCSI_Pico_2_DaynaPORT auth=required nonce=3f9c0a1be47d5520c81e6b2a9d04f7e3 caps=log,logfile,loglist,debug git=1a2b3c4 build=2026-12-24T20:49:16
```

All commands above work here too, with the same replies but no time prefix.
The image data goes over the same connection:

```
> @read 4 0 256
< @DATA read id=4 lba=0 count=256 bytes=131072
< (131072 bytes)
< @OK read id=4 lba=0 count=256 crc32=3027db1a ms=121

> @write 4 1000 16
> (8192 bytes)
< @OK write id=4 lba=1000 count=16 crc32=365025a0 ms=2
```

- `<lba>` counts 512-byte sectors from the start of the image. `<count>` is 1
  to 65535.
- Take the media first; otherwise the reason is `not-taken`. Other reasons are
  `out-of-range`, `read-only` and `io-error`.
- `crc32` covers the data as the board sent or received it. Compare it.
- After `@DATA`, all bytes always follow. If the card fails meanwhile, the rest
  is zeros and the closing line is `@ERR read ... reason=io-error`.
- After `@write`, the board always takes in all the bytes, also when it refuses
  the write. The data is on the card when `@OK write` arrives.

If the connection is lost, the media goes back to the SCSI host after 30
seconds, unless a client connects and uses it again first. Send `@status` after
reconnecting.

More commands for network clients:

| Command | Meaning |
| --- | --- |
| `@auth hmac=<hex>` or `@auth <key>` | Log in, see [Security](#security) |
| `@log [from=<pos>]` | Log text in memory: `@DATA log from= bytes= lost= end=`, the text, `@OK log next= end=`. Continue with `from=<next>` |
| `@loglist` | Log files on the card: `@LOGFILE name= size=` lines |
| `@logfile name=<file> [offset=<n>] [count=<bytes>]` | Reads a log file, and only log files |
| `@debug [0\|1]` | Shows or sets debug logging until the next start |
| `@fwput`, `@fwinstall` | Firmware update, below |
| `@quit` | Closes the connection |

Commands to look into Wi-Fi problems, also on the serial port: `@wifistat`
(counters), `@wifiscan` (networks in range), and `@wifiget`, `@wifiset` and
`@wifirejoin` (settings of the Wi-Fi chip). Do not use them during a transfer.

### Firmware update

With `WiFiFirmwareUpdate = 1` and a key set:

```
> @fwput bytes=835380 crc32=7748bad8
> (835380 bytes: the .bin file)
< @OK fwput bytes=835380 crc32=7748bad8 env=ZuluSCSI_Pico_2_DaynaPORT git=1a2b3c4 ms=2240
> @fwinstall crc32=7748bad8
< @OK fwinstall restart_ms=2000
```

`@fwput` accepts only a file built for the same board with Wi-Fi update
support. `@fwinstall` is refused while media is taken or the SCSI host is
active. It copies the running firmware to `zulufw_prev.bin`, then restarts, and
the bootloader installs the new file.

The new firmware has to confirm that it works: a client connects, or it has had
an address for 2 minutes. If it has not done so in three starts, the bootloader
puts the previous firmware back at the next one. The result is in `@HELLO` and
`@status` as `fwupdate=`: `pending`, `ok`, `failed` or `rolled-back`.

## Security

Without `WiFiMediaHandoffKey`, anyone on the same network can read and
overwrite the images. Set a key of at least 12 random characters.

A client logs in with `@auth hmac=<hex>`: the HMAC-SHA256 of the `nonce=` text
from `@HELLO`, with the key as the HMAC key, as 64 hex digits. In Python:

```python
hmac.new(key.encode(), nonce.encode(), hashlib.sha256).hexdigest()
```

This way the key itself does not cross the network. `WiFiMediaHandoffKeyPlain =
0` turns the plain text form off. After three wrong keys in a row, `@auth` is
locked for 10 seconds.

The connection is not encrypted: image data, log text and firmware files can be
read by others on the same network. Do not make the port reachable from the
internet.
