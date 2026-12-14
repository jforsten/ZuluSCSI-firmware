# Can the handoff give access to the images over Wi-Fi as well as USB?

Feasibility study, 2026-12-15. Research only: no builds, no hardware. Nothing
in it is implemented.
Tags: **[code]** = checked in this repository or in the arduino-pico core under
`~/.platformio/packages/framework-arduinopico`; **[web]** = from a web source;
**[inferred]** = my estimate, to be measured.

## Verdict

**Yes, on the Pico W and Pico 2 W builds**, including the Pico Slim used in
the tests (a Pico 2 W). The
work is about one to two weeks for a working prototype. None of the pieces
needed are missing:
- **Wi-Fi chip already running:** the DaynaPORT builds drive the wireless chip
  next to SCSI and the SD card.
- **TCP/IP code available:** the core already compiles lwIP into the build.
  lwIP is the small TCP/IP stack the Pico boards use; the firmware simply
  never calls it.
- **Sector access ready:** the handoff already reads and writes an image as raw
  sectors in a way that doesn't depend on USB.

**Recommended scope for a first version:**
- Wi-Fi image access is a separate mode that cannot run at the same time as a
  DaynaPORT network drive.
- It is off by default, as the hold setting is.
- It uses one TCP port with the same `@` commands as the serial port, plus
  binary sector read and write commands.

The Ensoniq setup in the tests has no network drive, so it loses nothing from
this limit.

## 1. How the Wi-Fi code works today

- **No IP stack on the board** [code]: the board forwards raw Ethernet frames
  between the Wi-Fi chip and the SCSI host, and the host's own TCP/IP software
  does everything else. `platformio.ini:72-75` sets `PICO_CYW43_ARCH_POLL=1`,
  `CYW43_LWIP=0` and `CYW43_USE_OTP_MAC=0`.
  - Every received frame goes into the SCSI network queue
    (`cyw43_cb_process_ethernet` → `scsiNetworkEnqueue`,
    `ZuluSCSI_platform_network.cpp:626-629`).
  - Frames to send go out through `cyw43_send_ethernet` (`:416-423`).
- **lwIP compiled but not linked** [code]: lwIP's code (`tcp.c.o`, `ip4`,
  `dhcp`, `etharp` and so on) is in the build's `libFrameworkArduino.a`. The
  only lwIP function linked into the `ZuluSCSI_Pico_2_DaynaPORT` firmware is
  `pbuf_copy_partial`, which the core's lwIP wrapper pulls in.
  - The core's lwIP settings (`include/lwipopts.h`) run lwIP without an
    operating system (`NO_SYS=1`).
  - Defaults: 16 KB of lwIP memory, 24 network buffers, a TCP window of 8
    packets.
  - The core's locking wrapper (`cores/rp2040/lwip_wrap.cpp`) is already
    built in.
- **One MAC address** [code + inferred]: the board connects to the router as an
  ordinary client, and in that mode a Wi-Fi client has a single MAC address.
  DaynaPORT therefore gives the SCSI host the Wi-Fi chip's own MAC
  (`:161-183`, a Dayna MAC). An IP stack on the board would have to share that
  MAC with the host. That needs:
  - its own IP address, with the hook above sending each frame to the board or
    the host by IP address;
  - ARP and broadcast frames copied to both;
  - care with DHCP, because two clients with one MAC normally get the same
    lease, so the board would need a static IP or its own client ID.

  The alternative is the chip's second interface, the access point. The board
  would run its own small hotspot with a DHCP server, alongside its client
  connection, on the same channel. Both are possible but add complexity. Hence
  the advice above: not at the same time as DaynaPORT in the first version.
- **Upstream's WebUI is a different thing** [code]:
  `lib/ZuluSCSI_WebUI_RP2MCU` (in the RP2040 and Blaster builds, behind
  `ZULUCONTROL_FIRMWARE`) talks over I2C to a separate Wi-Fi companion board.
  It only lists, loads and ejects images, with messages of at most 512 bytes
  (`ZuluSCSI_WebUI_I2CServer.h:40-80`). It moves no image data, and the user's
  boards don't have the companion.

## 2. Which boards, and memory

| Build | Wi-Fi chip | Handoff | Free RAM (heap) now [code: firmware.elf] | Fits? |
|---|---|---|---|---|
| `ZuluSCSI_Pico_2_DaynaPORT` (the Pico Slim) | yes | yes | 142 KB | **yes**: lwIP with its default settings is about 60 KB [inferred] |
| `ZuluSCSI_Pico_DaynaPORT` (Pico W, RP2040) | yes | yes | 76 KB | **tight**: needs smaller lwIP buffers (about 25-30 KB), which means editing the core's `lwipopts.h` |
| `ZuluSCSI_Blaster` | yes (`ZULUSCSI_RM2`) | **no** (`ZuluSCSI_platform.h:342`) | 510,284 of 520 KB already used | no, not without freeing memory first |
| RP2040 (the Mini), Pico, Pico 2, BS2, Wide | no | yes | | not possible |

**Flash** [inferred]: an IPv4, TCP and DHCP subset of lwIP is roughly
40-60 KB of code, which fits easily in 2 or 4 MB.

**Hardware resources** [code + hardware]: the DaynaPORT builds already run the
SCSI, SD card and Wi-Fi PIO programs at the same time. The Slim proved it on
2026-12-15: the handoff build started its Wi-Fi with `NE6.img` on the card.
lwIP needs no extra PIO state machine or DMA channel.

## 3. How the app would read and write over Wi-Fi

The Ensoniq app today:
- sends `@status`, `@take`, `@give`, `@images` and `@load` on the serial port;
- reads and writes raw sectors through the USB drive (EpsLin-style).

| Option | Fit |
|---|---|
| **Own TCP protocol**: the same `@` lines plus `@read <lun> <lba> <n>` and `@write …`, with binary data and a CRC | **Recommended.** It matches the app's two paths, `@` commands and sector access, on one connection. On the board it calls the same sector functions as USB. Smallest code. |
| NBD (a standard network block-device protocol) | Simple framing, a 28-byte request and 16-byte reply, but it still needs a separate control channel for take and give. Windows has no NBD client. A possible later option for Linux and macOS users. |
| HTTP range GET / PUT | Good for backing up or restoring a whole image with a browser or curl. Worth adding later; awkward for sector-level editing. |
| iSCSI | Windows has a built-in client, so the image would appear as a disk. The board-side code is large (login negotiation and PDUs), and Windows can't read the Ensoniq file system anyway. Not worth it here. |
| SMB, WebDAV | Too heavy for this RAM, and they share files, not sectors. |

**Ownership** [code]:
- The sector functions (`usbHandoffRead` and `usbHandoffWrite`,
  `ZuluSCSI_usb_handoff.cpp:1466-1560`) check only `l.usb_owns`.
- The fix is to turn that flag into an owner field with three values:
  scsi, usb or net. `@status` would show `owner=net`.
- Take, give, the hold (`usbHandoffHoldCommand`) and the write buffer
  (`g_wb`) all keep working.
- The rule stays: only one host has an image at a time.

## 4. Speed

| What | Speed | Source |
|---|---|---|
| Pico W raw TCP | about 10 Mbit/s (≈1.2 MB/s) at best | [web]: an Arduino test on nexp.tistory.com; an iperf figure cited in a CircuitPython issue |
| Wi-Fi image access on the board | probably **300-800 kB/s** | [inferred]: one loop does the Wi-Fi chip work, TCP and the SD writes in turn. To measure. |
| USB (Slim, measured) | 676 kB/s write, about 870 kB/s read | [hardware] |

So Wi-Fi is likely the same speed as USB or slower, not faster.

DaynaPORT speeds reported on forums (30-80 KB/s) are limited by the old Macs'
SCSI, not by Wi-Fi, and don't apply here [web].

## 5. The main loop, and security

- **Wi-Fi is not serviced during SCSI transfers** [code]: the firmware runs one
  loop, and the Wi-Fi work happens in it (`cyw43_arch_poll()`, called from
  `platform_network_poll()`, `src/ZuluSCSI.cpp:2497`).
  - Disk transfers call `platform_poll()`, not the network poll. The Wi-Fi
    chip and TCP wait during a long SCSI transfer, and TCP resends, so that's
    acceptable.
  - The hold loop (`usbHandoffHoldCommand`) would need to call the network
    poll, or a give sent over Wi-Fi can't arrive during a hold.
  - Each Wi-Fi transfer step must be short (for example 8-16 KB per loop
    turn), so that SCSI on the other drives stays responsive.
- **Security**:
  - Wi-Fi credentials already exist in the ini (`WiFiSSID`, `WiFiPassword`,
    `WiFiSecurity`).
  - A service that can write to images must not be open by default. It needs
    an ini switch, off by default, plus a shared key in the ini and a
    challenge-response login, an HMAC from a hash library the core already
    includes (libbearssl).
  - The connection would not be encrypted. TLS costs about 30 KB or more of
    RAM: not in the first version.

## 6. Plan, effort and risks

1. **About 2-3 days: status and image list.** An ini switch (for example
   `WiFiImageAccess=1` plus a key). The board joins the Wi-Fi network with
   lwIP and a static IP or DHCP, and listens on one TCP port. Commands:
   `@status` and `@images`. Refused when a network drive (`NE*.img`) is
   configured.
2. **About 3-5 days: take, give and sectors.** The owner field becomes
   scsi/usb/net; then `@take` and `@give`, binary `@read` and `@write`, the
   network poll in the hold loop, and a cap on each transfer step. Test with a
   Python client on the Slim: write, verify, and run alongside SCSI (as on
   2026-12-14).
3. **About 2-3 days: the app.** A transport switch (serial plus USB drive, or
   TCP), reconnecting, and finding the board (mDNS: `LEAmDNS` and
   `SimpleMDNS` are in the core, or a fixed IP).
4. **Later:** HTTP backup and restore of whole images; running alongside
   DaynaPORT (sharing the MAC, or the access point); the Pico W (RP2040)
   with smaller buffers.

**Biggest risks:**
- RAM on the RP2040 Pico W.
- lwIP's settings are fixed when the core is compiled. Changing them means a
  forked core or a local copy of the settings file.
- Speed may disappoint compared with USB.
- Wi-Fi drops in the middle of a write, while the board owns the image. The
  board would need a timeout that gives the image back, and must not leave a
  partly written sector run.
- Interaction with the code that recovers the Wi-Fi connection
  (`:332-345`, the keepalive at `:384-411`).

**To test on hardware first:**
- real TCP throughput with SD writes on the Slim;
- whether SCSI timing on the other drives stays clean during Wi-Fi transfers;
- free heap after lwIP starts;
- behaviour when the access point drops the connection.

## Sources
- [nexp.tistory.com: Pico W Wi-Fi throughput about 10 Mbps under Arduino](https://nexp.tistory.com/3901)
- [CircuitPython issue citing about 10 Mbit/s with iperf on the Pico W](https://github.com/adafruit/circuitpython/issues/9837)
- [FreeRTOS forum: tuning the lwIP HTTP server on the Pico W](https://forums.freertos.org/t/tuning-lwip-http-server-httpd-on-raspberry-pi-pico-w/18987)
- [tinkerdifferent: BlueSCSI v2 DaynaPORT Wi-Fi speeds](https://tinkerdifferent.com/threads/bluescsi-v2-daynaport-wifi.2857/post-24634)
- [daynaport-amiga driver notes](https://github.com/RobSmithDev/daynaport-amiga)
