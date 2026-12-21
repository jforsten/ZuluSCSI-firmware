# Handoff speed: where the time goes, and two buffer experiments

2026-12-21. The question was whether the handoff could be made faster, so
that a disk job keeps the drive away from the sampler for less time. This is
a study of the code, followed by two test builds measured on the Pico Slim
(Pico 2 W). Neither build is adopted: the buffers turned out not to be the
limit.

## A job's time

| Step | Wi-Fi | USB |
|---|---|---|
| Reaching the board | `zuluscsi.local` lookup (not measured), then a TCP connection and `@HELLO`: one round trip, ping 4 to 14 ms | Windows shows the drive 0.44 to 0.77 s after `@take` |
| `@take` | At once if the sampler sent no command for 0.5 s (`USBMediaHandoffQuietTime`), otherwise 0.5 s after its last one; 1.2 to 3.6 s seen during loads | the same |
| The data | about 1.0 to 1.3 MB/s, below | 750 to 810 kB/s reading, 630 to 680 kB/s writing |
| `@give` | at once | after 300 ms without USB transfers (`HANDOFF_GIVE_QUIET_MS`) |

With an idle sampler the fixed part is tens of milliseconds. In the app's
11 Wi-Fi jobs on the ASR-10, `@OK give` came 0.1 to 0.9 s after `@OK take`,
nearly all of it data. So the gain has to come from the transfer speed.

## The two guesses

- **Wi-Fi: the TCP window.** The arduino-pico core's `include/lwipopts.h`
  sets the receive window and the send buffer to 8 segments, 11,680 bytes.
  TCP moves at most one window per round trip; 1.05 MB/s is 11.7 kB per
  11 ms, and the pings during transfers were 4 to 33 ms. Reads and writes
  also ran at the same speed, as a shared limit would make them.
- **USB: the 4 kB storage buffer.** The core's `include/tusb_config.h` sets
  `CFG_TUD_MSC_EP_BUFSIZE` to 4 kB, so a USB transfer goes in 4 kB steps,
  each reading or writing the card and then waiting for the PC. Measured
  earlier: 5.4 ms per step reading and 6.2 ms writing, of which about
  3.4 ms is the data on the wire at full speed.

## The test builds

Both are switched on by build flags only; a normal build is unchanged. The
files are in `src/speedtest/`.

- **W16**, `src/speedtest/lwipopts.h`: included before the core's file
  (`-Isrc/speedtest`), it includes that file with `#include_next` and
  replaces the window and the send buffer with 16 segments (23,360 bytes),
  `TCP_SND_QUEUELEN` and `MEMP_NUM_TCP_SEG` with lwIP's formula for that,
  and the lwIP heap with the send buffer plus 8 kB (sent data is copied
  there until acknowledged). The core's values have no `#ifndef`, so a `-D`
  flag does not reach them. lwIP is compiled with the firmware
  (`libFrameworkArduino.a`), so the change applies.
- **U16k**, `src/speedtest/msc_device_bigbuf.c`: TinyUSB's mass storage class
  comes precompiled in the core's `libpico.a`. This file compiles the same
  source (`class/msc/msc_device.c` from the core's TinyUSB) with
  `CFG_TUD_MSC_EP_BUFSIZE` set to `ZULUSCSI_MSC_EP_BUFSIZE`. It defines every
  symbol of that archive member, so the linker leaves the archive's copy out.

Built in separate folders, so the normal build is not touched:

```
PLATFORMIO_BUILD_DIR=<folder> PLATFORMIO_BUILD_FLAGS="-Isrc/speedtest -DZULUSCSI_LWIP_TCP_SEGS=16" pio run -e ZuluSCSI_Pico_2_DaynaPORT
PLATFORMIO_BUILD_DIR=<folder> PLATFORMIO_BUILD_FLAGS="-DZULUSCSI_MSC_EP_BUFSIZE=16384" pio run -e ZuluSCSI_Pico_2_DaynaPORT
```

Checked in the map files: in W16 the lwIP heap (`ram_heap`) is 31.6 kB
instead of 16 kB and the TCP segment pool doubled; in U16k `_mscd_epbuf` is
16 kB and comes from `msc_device_bigbuf.c.o`. On the running board,
`@wifistat` reports `rcv_wnd=23360 snd_buf=23360` for W16 and 11680 for
b8ca1d2. Static RAM: 485,352 bytes (b8ca1d2), 501,032 (W16), 497,640
(U16k), of 524,288.

## Results

The Slim on the EPS-16 Plus (idle, on its pages), powered from the PC's USB,
Wi-Fi at -60 to -63 dBm, link rate 65 to 72 Mbit/s, the PC on the same
network. Reads from ID 4, a read-only 175 MB CD image; writes to ID 1, a
96 MB test image (`ZP1_handoff_test.img`, number pattern) made for this.
Each pair was measured back to back with the same image and tool. kB/s as
the tools print it, 1 kB = 1,024 bytes.

| What | b8ca1d2 | Test build | Change |
|---|---|---|---|
| Wi-Fi read, 3 commands queued, 32 MB | 1,146 kB/s | 1,292 (W16) | +13% |
| Wi-Fi read, one at a time, 32 MB | 1,062 | 1,187 (W16) | +12% |
| Wi-Fi read, one at a time, whole 175 MB (`wifi_handoff.py backup`) | 1,054 | 1,129 (W16) | +7% |
| Wi-Fi write, 4 commands queued, 32 MB (as the app writes) | 1,118 | 1,120 (W16) | none |
| Wi-Fi write, one at a time, 32 MB | 1,008 | 1,055 (W16) | +5% |
| Wi-Fi write, one at a time, whole 96 MB | 1,034 | | |
| USB read, whole 175 MB (`test_image.py hash` on the drive letter) | 246 s, 730 kB/s | 245 s (U16k) | none |

Every read matched (same SHA-256 over USB and Wi-Fi, and the board's CRC-32
per piece); `wifi_handoff.py test 1` passed on both builds after the writes.
Queued runs: `tools/wifi_pipe_read.py`, `tools/wifi_pipe_write.py`.

## What it shows

- **Neither buffer is the main limit.** The doubled TCP window gives reads
  about 12% and writes nearly nothing, for 16 kB of RAM. The fourfold USB
  buffer gives nothing.
- **The board is the limit at about 1.1 MB/s.** One pass of the main loop
  moves at most 16 kB (`WIFI_HANDOFF_STEP_BYTES`); `@wifistat` showed passes
  of up to 6 to 9 ms while reading. Writes go to the card in 8 kB pieces,
  synchronously, and the Wi-Fi chip is not served meanwhile; the longest
  gap seen was 205 ms, a card write. Faster would mean overlapping the card
  and the network (for example a card write by DMA while the chip is
  served), not bigger buffers.
- **USB has a different limit**, not found. The step size is ruled out. A
  suspect is the handling of each 64-byte packet in the USB driver; not
  measured.
- **The client can still gain.** Queuing reads gives about 8% over waiting
  for each (`wifi_handoff.py` waits; the app's reads not checked). Queued
  writes already give about 11% over single ones, and the app queues 4.
  Sending `@give` right behind the last `@write` saves a round trip. Using
  the address from `@status wifi=` instead of looking up `zuluscsi.local`
  for every job saves the lookup.
- **Left as it is:** the 0.5 s quiet time of a take protects samplers that
  cannot take a refusal in the middle of an operation, and costs nothing
  when the sampler is idle. The 300 ms of a USB give could be shorter, for
  0.2 s per job.

Not done: the CPU's share (CRC-32 is a byte-wise table loop, estimated a
few percent at 1 MB/s), the effect of `Debug = 1` on the speed, and the cost
of the feature to the SCSI side while nothing is handed off.

## SD card dropout during the tests

About 20 s after a reflash to b8ca1d2, during a Wi-Fi read of ID 4, the
Slim's card stopped answering: `SdioCard::readSector failed even after
retry` at SD sector 0x168370, inside the CD image, then `SD card removed,
trying to reinit`. The reinit kept timing out and all drives reported
`unavailable=no-card` for about 2.5 minutes; the EPS-16 Plus lost its
drives. A reboot (the same firmware flashed again) brought the card back at
once. Before and after, the whole image read without errors on all three
builds, so the build is not the likely cause. The card reports a generic
maker (MID 0x9F, "SD64G") and runs at 78 MHz; the earlier dropouts on the
Apple charger (09) may be the same thing. Not solved.
