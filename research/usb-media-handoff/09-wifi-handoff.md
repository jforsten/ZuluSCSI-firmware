# Wi-Fi media handoff: the images over Wi-Fi

The USB media handoff's commands and the image data over one TCP connection,
for boards with a Wi-Fi chip. A program on the network can take a
removable-media image away from the SCSI host, read and write its sectors,
and give it back. It needs neither the serial port nor the USB cable, so it
also works with a board that only has power.

Prototype on the branch `feature/wifi-handoff`, built for the Pico 2 W
(`ZuluSCSI_Pico_2_DaynaPORT`). Written for whoever adds Wi-Fi to a disk tool,
and for whoever changes the firmware. The feasibility study before it is
[08-wifi-access-feasibility.md](08-wifi-access-feasibility.md); the serial
protocol it extends is [03-pc-tool-protocol.md](03-pc-tool-protocol.md).

## Settings

In the `[SCSI]` section of `zuluscsi.ini`. Without `WiFiMediaHandoff = 1`
nothing changes.

```ini
[SCSI]
USBMediaHandoff = 1               ; needed: the Wi-Fi side is part of the handoff
WiFiMediaHandoff = 1              ; turns the Wi-Fi side on
WiFiSSID = MyNetwork              ; the same settings as for DaynaPORT
WiFiPassword = secret
;WiFiSecurity = WPA3              ; only if the network is not WPA2 or WPA2/WPA3

;WiFiMediaHandoffIP = 192.168.1.60       ; fixed address; without it, DHCP
;WiFiMediaHandoffNetmask = 255.255.255.0 ; with a fixed address (default shown)
;WiFiMediaHandoffGateway = 192.168.1.1   ; with a fixed address, optional
;WiFiMediaHandoffPort = 4321             ; TCP port (default shown)
;WiFiMediaHandoffHostname = zuluscsi     ; mDNS name: zuluscsi.local (default shown)
;WiFiMediaHandoffKey = some-secret       ; if set, clients must send it first
```

- The chip only uses 2.4 GHz networks.
- The other `USBMediaHandoff*` settings apply as well: the take waits for a
  pause in the SCSI host's commands, and `USBMediaHandoffHoldTimeout` holds a
  SCSI command while the network client has the media, as it does for USB.
- The Wi-Fi carries either this or a SCSI network device: with an `NEx.img`
  on the card the Wi-Fi side does not start, and the log says why.
- `WiFiPassword` and `WiFiMediaHandoffKey` are not written to the log.

At start the log shows, for example:

```
Wi-Fi media handoff: address from DHCP, port 4321, host name zuluscsi.local, no key
Connecting to Wi-Fi SSID "MyNetwork" with WPA/WPA2 PSK
Successfully connected to Wi-Fi SSID "MyNetwork" with signal strength -62dBm
Wi-Fi media handoff: listening on 192.168.0.207 port 4321
@EVENT wifi-up ip=192.168.0.207 port=4321
```

## Finding the board

- **mDNS**: the board answers to `<hostname>.local` (default
  `zuluscsi.local`) and announces the service `_zuluscsi._tcp` with the port
  and a TXT item `proto=zuluscsi-media-handoff`. Windows 10 and later,
  macOS and most Linux systems resolve `.local` names.
- **Fixed address**: `WiFiMediaHandoffIP`.
- **Serial port or log**: `@status` ends with `wifi=<ip>:<port>`, and the
  `@EVENT wifi-up` line has the address.

`wifi=` in `@status` is `off` (setting not on, or not started), `joining`
(no association yet), `no-ip` (associated, no address yet) or `<ip>:<port>`.

## Why one TCP connection with the serial commands

- **No serial port in standalone use**: the connection has to carry control
  and data both.
- **The same commands as the serial port**: a tool that already speaks the
  serial protocol only needs another transport for its command lines. The
  replies are the same lines, without the `[1234ms] ` time prefix.
- **Sector access, not files**: the Ensoniq tools read and write raw sectors.
  `@read` and `@write` do the same that the USB disk does, on the same image,
  under the same take and give.
- **A length on every binary transfer**: the data is never parsed for line
  ends, so it can hold any bytes. Every transfer ends with a text line with
  the CRC-32 of its data.
- Considered and not taken: HTTP (good for whole-image backup, awkward for
  sector editing and events), NBD and iSCSI (need a second channel for take
  and give; Windows has no NBD client), SMB and WebDAV (files, not sectors;
  too large). See [08-wifi-access-feasibility.md](08-wifi-access-feasibility.md).

## Protocol

TCP, port 4321 by default. One client at a time: a new connection replaces
the old one, which is closed. Lines are ASCII and end with LF; a CR before
the LF is ignored. A line may be up to 292 characters.

### Greeting

The board sends one line as soon as the connection is up:

```
@HELLO zuluscsi-media-handoff version=1 platform=ZuluSCSI_Pico_2_DaynaPORT auth=none
```

`auth=required` means `WiFiMediaHandoffKey` is set. Then only `@auth` and
`@quit` are carried out until the key has been sent, other commands answer
`@ERR <command> reason=auth-required`, and no events are sent.

### Commands

| Command | Reply | Notes |
|---|---|---|
| `@auth <key>` | `@OK auth` or `@ERR auth reason=bad-key` | The key travels as plain text. |
| `@status` | `@LUN ...` lines, `@OK status ...` | As on the serial port. `owner=net` while the network client has the drive. |
| `@take <id>` | `@OK take id= sectors= ro=` | As on the serial port: waits for a pause in the SCSI host's commands. `@ERR take id= reason=usb-owns` if USB has the drive. |
| `@give <id>` | `@OK give id=` | Gives back media of USB too, as the serial port can. |
| `@images <id>`, `@load <id> ...` | as on the serial port | |
| `@wifiscan` | `@WIFI channel= rssi= secure= ssid=` lines, `@OK wifiscan count=` | Networks in range, strongest ten. Drops the Wi-Fi link for about a second, so over Wi-Fi the reply may not arrive; meant for the serial port. |
| `@wifistat` | `@OK wifistat frames= ... link=` | Counters for finding out why a transfer is slow: frames received, send failures, buffer use, main loop gaps. |
| `@read <id> <lba> <count>` | `@DATA read id= lba= count= bytes=`, then `bytes` bytes of data, then `@OK read id= lba= count= crc32= ms=` | See below. |
| `@write <id> <lba> <count>` followed at once by `count` × 512 bytes | `@OK write id= lba= count= crc32= ms=` | See below. |
| `@quit` | `@OK quit`, then the board closes the connection | |

`<id>` is the SCSI ID, `<lba>` the first sector counted from the start of the
image, `<count>` the number of 512-byte sectors, 1 to 65535. The drive has
to have been taken over this connection, or by an earlier network client.

### Reading

```
> @read 4 0 256
< @DATA read id=4 lba=0 count=256 bytes=131072
< (131072 bytes)
< @OK read id=4 lba=0 count=256 crc32=3027db1a ms=121
```

- An error found before the data starts is answered with
  `@ERR read id= reason=` and no data: `not-taken`, `out-of-range`,
  `no-such-lun`, `auth-required`, `bad-argument`.
- Once `@DATA` has been sent, all `bytes` follow, whatever happens. If the
  card fails meanwhile, the rest is zeros and the closing line is
  `@ERR read id= lba= count= reason=io-error`: the data is then not valid.
- `crc32` is the CRC-32 of the data as sent, the same as Python's
  `zlib.crc32`, in hex. Compare it.
- No other line comes between `@DATA` and the closing line. Events that occur
  meanwhile follow after the data.

### Writing

```
> @write 4 1000 16
> (8192 bytes)
< @OK write id=4 lba=1000 count=16 crc32=365025a0 ms=2
```

- The data follows the command line at once, without waiting for a reply.
- The board always reads all `count` × 512 bytes, also when it refuses the
  write, and then answers `@ERR write id= lba= count= reason=`, for example
  `not-taken`, `read-only`, `out-of-range` or `io-error`. Nothing is written
  after the first error.
- If the command line itself cannot be parsed, the board answers
  `@ERR write reason=bad-argument` and closes the connection, as it cannot
  tell the data that follows from commands.
- `crc32` is that of the data the board received. If it differs from the
  CRC of what was sent, write the piece again.
- The data is on the card when `@OK write` arrives: there is no write buffer
  on this path.

Pieces of 128 kB (256 sectors) per command work well. Several commands may
be sent without waiting for each reply; they are carried out in order.

### Events

`@EVENT` lines go to the client whenever they occur, as on the serial port:
`scsi-wait`, `scsi-wait-end`, `take source=usb-load`, `revoke`, `io-error`,
`wifi-up`, `wifi-down`, and these:

| Event | Meaning |
|---|---|
| `@EVENT net-client-lost reason= release_ms=30000` | (Log and serial port; the client is gone.) The client went away while it had media. `reason=` is `closed`, `quit`, `reset`, `aborted` or `error`. |
| `@EVENT net-release id= reason=client-lost` | 30 s later, no client has come back: the media goes back to the SCSI host. |
| `@EVENT lines-dropped count=` | Text lines were lost because the client did not read. |

Replies to commands from the serial port are not sent to the network client,
and the other way round; events go to both.

### When the connection breaks

- The board notices a client that vanished without closing (Wi-Fi lost, PC
  asleep) by TCP keepalive: after 10 s of silence it probes every 3 s, and
  gives up after 3 unanswered probes.
- Media the client had stays away from the SCSI host for another 30 s, so
  that a client that reconnects can carry on. Then it is given back. A write
  that was cut short is not completed; sectors written before the break are
  on the card.
- A client that reconnects should send `@status` first and look for
  `owner=net`.

## Example

`tools/wifi_handoff.py` is a client and test program; its `Client` class can
be used from other programs. Python 3, standard library only.

```
python tools/wifi_handoff.py zuluscsi.local status
python tools/wifi_handoff.py zuluscsi.local backup 0 asr_boot_disk.img
python tools/wifi_handoff.py zuluscsi.local test 4 --speed
```

## Tested

2026-12-15, the Pico Slim (Pico 2 W) with the build of 09:13 from this
branch, on USB power and the home Wi-Fi (2.4 GHz, channel 9, -64 dBm), DHCP.
PC: Windows 11 on the same network. No SCSI host.

| What | Result |
|---|---|
| Join, DHCP, `@EVENT wifi-up`, `wifi=` in `@status`, `zuluscsi.local` | yes |
| `tools/wifi_handoff.py test 4 --speed` on the pattern image (ID 4) | **pass**: whole image read and checked twice, 0 wrong; marker runs written, given, taken, read back, 0 wrong; restored the same way |
| Read, whole image (96 MB) | 784 and 802 kB/s (USB on the same board: about 870) |
| Write, whole image | 292 kB/s (USB: 676). Single 1 MB runs between 111 and 465 kB/s |
| `@take 4` from the serial port while the network client has it | `@ERR take id=4 reason=net-owns` |
| `@take 4` over the network while USB has it | `@ERR take id=4 reason=usb-owns` |
| `@status` from the serial port meanwhile | `owner=net` |
| A second connection | replaces the first (which is reset); the drive stays with the network side |
| Client gone without `@quit` | `@EVENT net-client-lost`, then 30.1 s later `@EVENT net-release id=4 reason=client-lost` and `@OK give id=4` |

Not tested yet: with a SCSI host (the hold while the network client has the
media, a take during SCSI activity), `WiFiMediaHandoffKey`, a fixed address,
the Wi-Fi going away during a transfer, the image change (`@load`) over the
network, other access points.

### Found while testing

- **Joining sometimes takes several attempts.** In the first three of seven
  starts the chip answered "SSID not found" (and twice "connection failed")
  and joined only after 8 to 50 s, though a scan right then showed the
  network at -62 dBm; the firmware's existing retry got through each time.
  The last four joined at the first attempt, 3 s after the start. Cause not
  known.
- **Write speed depends on the Wi-Fi.** The board loses no frames and every
  send succeeds (`@wifistat`), but frames lost on the way to it cost the PC
  a retransmission timeout each. lwIP's TCP window is 8 segments, fixed in
  the core's `lwipopts.h`; a larger one would help, and would cost RAM.
- **Anything on the network can connect.** A device at the router's address
  connected to port 4321 and closed again within 10 ms, probably a device
  scan. Without `WiFiMediaHandoffKey`, any device on the network can take and
  write the images: set a key on any network that is not your own.

## Firmware

- `src/ZuluSCSI_wifi_handoff.cpp`: the network interface, the TCP server and
  the protocol. lwIP from the arduino-pico core, compiled with the firmware;
  runs from the main loop, without an operating system, like the rest.
- `src/ZuluSCSI_usb_handoff.cpp`: a third owner, `net`, next to the SCSI
  host and USB. The take, the give, the hold and the image change work for
  it as for USB. Network reads and writes go straight to the card with the
  storage lock held, as the USB write buffer does.
- `lib/ZuluSCSI_platform_RP2MCU/ZuluSCSI_platform_network.cpp`: hooks that
  pass received frames and link changes to the IP stack instead of the
  DaynaPORT queue.
- `src/ZuluSCSI_log.cpp`: a line hook, used to send the handoff's `@` lines
  to the client.
- The build flag `ZULUSCSI_WIFI_HANDOFF`, so far only in
  `ZuluSCSI_Pico_2_DaynaPORT`. Static RAM: 482,228 of 524,288 bytes, against
  381,632 without it. The difference is mostly lwIP's packet pool (37 kB),
  its heap (16 kB), the receive buffer (16 kB) and the sector buffer (8 kB).
- **Wi-Fi power saving is turned off** when the link comes up. With it, the
  chip sleeps between beacons and the access point holds the board's data
  meanwhile: writes ran at 8 kB/s and ping took up to 0.8 s.
- **Received data leaves lwIP at once**, into a 16 kB buffer of its own, so
  that the TCP window opens again while a piece goes to the card. Left in
  lwIP, it closed the window and writes ran at about 130 kB/s.
- Not built for the Pico W (RP2040): it has about 76 kB free, and lwIP's pool
  size is fixed in the core's `lwipopts.h`.
