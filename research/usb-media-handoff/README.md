# USB media handoff for ZuluSCSI RP2040 and RP2350 boards

Notes, tools and firmware for a prototype that lets a PC edit a disk image on
a ZuluSCSI's SD card over USB while the board keeps emulating SCSI drives.
The image is emulated as a removable drive, and the "disk" is in one place at
a time: with the SCSI host, or with the PC.

The firmware change lives on the branch `feature/usb-media-handoff` of this
repository. It is a prototype. Boards tested: a ZuluSCSI Mini RP2040 and a
ZuluSCSI Pico Slim (RP2350). SCSI hosts tested: a classic Ensoniq EPS
(2026-11-28) and an ASR-10 (2026-12-04 and 2026-12-14, with both boards);
see [06-field-reports.md](06-field-reports.md). With these samplers the
handoff works when three rules are kept:

- `EnableUnitAttention = 0` in `zuluscsi.ini`. With 1 the EPS does not boot.
- Take the media only while the sampler is idle. The firmware backs this
  up: a take waits until the sampler has paused, and is refused with
  `scsi-busy` if it does not. Tested during a load and a save.
- Do not switch the sampler on while the PC has the media. With the setting
  `USBMediaHandoffHoldTimeout` the firmware covers this: the sampler waits,
  the PC tool is told with `@EVENT scsi-wait`, and the sampler boots once
  the media is given back. Tested on the ASR-10 with both boards; without
  the setting (the default) the sampler hangs until it is switched off and
  on.

The reason for all three is the same and is described in
[03-pc-tool-protocol.md](03-pc-tool-protocol.md), "What the SCSI host sees".

## Where to start

| You want to | Read |
|---|---|
| Add ZuluSCSI support to a disk tool | [04-app-integration.md](04-app-integration.md), then [03-pc-tool-protocol.md](03-pc-tool-protocol.md) |
| Run the test with the sampler | [05-sampler-test.md](05-sampler-test.md) |
| Report what you found | [06-field-reports.md](06-field-reports.md) |
| Understand why it is built this way | [01-findings.md](01-findings.md) |
| Understand or change the firmware | [02-prototype-design.md](02-prototype-design.md) |
| Install the firmware | [firmware/README.md](firmware/README.md) |
| Use it on an RP2350 board (Pico 2, Wide) | [07-rp2350-port.md](07-rp2350-port.md): ported, built, and tested on a Pico 2 W board with an ASR-10, including SCSI and USB on two images at once; not on the Blaster |
| Know whether the images could be reached over Wi-Fi instead of USB | [08-wifi-access-feasibility.md](08-wifi-access-feasibility.md): a study, not built |
| Reach the images over Wi-Fi | [09-wifi-handoff.md](09-wifi-handoff.md): prototype on the branch `feature/wifi-handoff`, Pico 2 W only, tested with an ASR-10 |
| Know how fast the handoff can get | [10-handoff-speed.md](10-handoff-speed.md): where a job's time goes, and two buffer experiments that did not help much |
| Read the log or update the firmware over Wi-Fi | [11-wifi-log-and-update-plan.md](11-wifi-log-and-update-plan.md): on the branch `feature/wifi-handoff`, Pico 2 W only, tested with an EPS-16 Plus |

## Files

| File | Content |
|---|---|
| `01-findings.md` | Why USB access during emulation does not work in stock firmware, and which designs were considered |
| `02-prototype-design.md` | What the firmware does, its limits, measured speeds, and the log of bench tests |
| `03-pc-tool-protocol.md` | The serial commands and replies, exactly, and how to open the disk |
| `04-app-integration.md` | What a disk tool has to build on top of that protocol |
| `05-sampler-test.md` | Test procedure with a SCSI host attached |
| `06-field-reports.md` | Findings from use outside the bench, added by whoever makes them |
| `07-rp2350-port.md` | The port to RP2350 boards: why their SD card library needed hooks, the patched library in `lib/SDIO_RP2350`, build results, and what is left to find out with the board |
| `08-wifi-access-feasibility.md` | Study, not implemented: reading and writing the images over Wi-Fi on Pico W boards, with the same take and give |
| `09-wifi-handoff.md` | The Wi-Fi media handoff prototype: settings, the TCP protocol (commands and sector data), test results |
| `10-handoff-speed.md` | Speed study: a job's time, the TCP window and USB buffer test builds (`src/speedtest/`), measured results |
| `11-wifi-log-and-update-plan.md` | The log and a firmware update over Wi-Fi: the plan, the commands as built, the key, and the test results |
| `firmware/` | The tested firmware build |
| `tools/handoff.py` | Send one command (`status`, `take`, `give`) and print the reply |
| `tools/handoff_console.py` | Keep the serial port open, record the log to a file, send commands |
| `tools/find_device.py` | Find the board's serial port and drive letter on Windows |
| `tools/test_image.py` | Patterned test image, raw read and write checks, checksum of a disk |
| `tools/wifi_handoff.py` | Client for the Wi-Fi media handoff: commands, sector read and write, backup, pattern test |
| `tools/wifi_pipe_read.py`, `tools/wifi_pipe_write.py` | Wi-Fi speed runs with several reads or writes queued |

The tools need Python 3 with `pyserial`.

## Who maintains what

- Files `01` to `05`, `07`, `firmware/` and `tools/` describe the firmware and are
  kept in step with it. If one of them is wrong, say so in
  `06-field-reports.md` and leave the file as it is, so that the correction
  is checked against the firmware source before it is made.
- `06-field-reports.md` is for everyone who uses the prototype.
