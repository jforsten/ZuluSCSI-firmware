# Adding ZuluSCSI RP2040 support to a disk tool

For whoever adds a ZuluSCSI backend to a tool that reads and writes disk
images sector by sector (the case in mind is an EpsLin-derived Ensoniq tool
that already supports SCSI2SD V6 and PiSCSI). It assumes no knowledge of the
ZuluSCSI firmware.

This file says what to build and what to watch out for. The exact commands,
replies and timings are in [03-pc-tool-protocol.md](03-pc-tool-protocol.md);
read that next. Findings go into [06-field-reports.md](06-field-reports.md).

## Status of what you are building on

- A **prototype** firmware for ZuluSCSI RP2040 boards, on the branch
  `feature/usb-media-handoff`. It is not part of any official release.
- Tested over USB on one ZuluSCSI Mini RP2040 with Windows 11: reads, writes,
  take, give, eject.
- Tested with one SCSI host, a classic Ensoniq EPS, on 2026-11-28 (three
  reports in [06-field-reports.md](06-field-reports.md)): boot, load, save,
  refusal while taken, changes in both directions, ten edit rounds, a take
  during a load and during a save. It works
  under the conditions in "Rules that protect the data". Other Ensoniq
  models were not tried.
- Each statement below is marked when it comes from reading the source or is
  a guess, and not from a test.

## The model

The image is a file on the SD card inside the ZuluSCSI. The board presents it
to the SCSI host as a removable drive (Iomega Zip 100 in the planned setup).
Over the one USB cable the PC gets two things: a serial port and a removable
USB disk.

The media is in one place at a time:

| Media is with | SCSI host sees | PC sees |
|---|---|---|
| SCSI host (the state after power-on) | drive with a disk in it | USB disk without media |
| PC | drive without a disk | USB disk with media: the image, sector for sector |

The PC moves the media with two serial commands: `@take` brings it to the
PC, `@give` returns it. To each side this looks like a disk being removed and
inserted. There is no moment at which both sides can reach the image.

On the USB disk, sector N is sector N of the image file, which is sector N
of the drive the SCSI host sees. Sectors are 512 bytes. There is no partition
table or other wrapping.

### Compared with the two backends the tool has

This is how the three look from here. The tool's own code was not seen when
this was written, so correct the last column where it is wrong.

| | SCSI2SD V6 | PiSCSI | ZuluSCSI handoff |
|---|---|---|---|
| Where the image is | raw sector range on the SD card | file on the Pi | file on the SD card |
| How the PC reaches it | USB disk, raw sectors | over the network | USB disk, raw sectors |
| Access while the SCSI host has the disk | possible, nothing prevents it | image is detached first (assumed) | **not possible**, the USB disk has no media |
| Step before and after access | none | detach / attach (assumed) | `@take` / `@give` on the serial port |
| SCSI host is told the disk changed | no | on attach (assumed) | only with `EnableUnitAttention = 1`, which an Ensoniq EPS cannot use; so in practice no |

In practice: the sector access should be the code path used for SCSI2SD V6
(a raw USB disk), and the take and give steps sit where detach and attach sit
for PiSCSI.

Reported from the tool's side: the raw-disk code of the app's disk package
and of epsjs takes `\\.\PhysicalDriveN`, which needs administrator rights.
It does not yet accept a drive letter path (`\\.\F:`), which does not. That
is the one change the sector access needs.

## What has to be in place on the board

The tool cannot arrange these; it can only check them with `@status` and
tell the user what is missing.

- Firmware: the build in [firmware/](firmware/README.md) or newer from the
  branch. At start-up it logs
  `FW Version: 2026.11.24-release 2026-12-04T19:12:35 git:356fbda`.
  Four earlier builds are also usable: `2026-11-28T17:08:56`, which lacks
  `@images`, `@load` and the `image` key in `@status`;
  `2026-11-28T16:09:48`, which also has
  fixed times for the wait in `@take` and does not report them in
  `@status`; `2026-11-28T14:52:00`, which also lacks the rate fields in
  `@status`; and `2026-11-28T02:12:46`, which also lacks the wait in
  `@take`. Builds older than that do not stop the SCSI host
  from reading and writing during a handoff and must not be used with a
  host.
- `zuluscsi.ini` on the SD card:

  ```ini
  [SCSI]
  USBMediaHandoff = 1
  EnableUnitAttention = 0
  ```

  Two optional settings adjust the take wait described under "Rules that
  protect the data": `USBMediaHandoffQuietTime` (default 500, in ms) and
  `USBMediaHandoffTakeTimeout` (default 5000). The tool can read what the
  board uses from the `@OK status` line (`take_quiet_ms`,
  `take_timeout_ms`) and should size its own wait for the `@take` reply
  from `take_timeout_ms`.

  The ini can be changed without taking the card out. `s` and then `y` on
  the serial console restart the board as a card reader: the SD card
  appears as a drive (FAT32 here, on the letter the handoff drive had).
  Ejecting that drive lets the board start normally with the changed
  file. SCSI emulation does not run in between, so do this only while the
  sampler is idle. Done twice with an idle EPS attached; the EPS carried
  on afterwards with nothing done on its side. The mode can also be left
  from the serial console, with `x` and then `y`, after the volume has
  been dismounted in Windows; done once (2026-12-04).

  `EnableUnitAttention` must be 0 for an Ensoniq EPS (or absent, with no
  system preset that turns it on): with 1 the sampler does not boot from
  the board. The tool cannot read this setting. If the user reports that
  the sampler shows `PLEASE INSERT DISK` at power-on, this is the first
  thing to check.

- The image:
  - a removable type, chosen by the first two letters of the file name:
    `ZP` Zip 100, `RE` removable disk, `MO` magneto-optical, `FD` floppy.
    The third character is the SCSI ID, e.g. `ZP0_ensoniq.img` is a Zip
    drive on ID 0;
  - a `ZP` image should be exactly 100,663,296 bytes (196,608 sectors). The
    firmware accepts other sizes but logs that the drive "may not work
    correctly";
  - 512 byte sectors;
  - stored on the card as one contiguous block. A file copied onto a freshly
    formatted card is contiguous. A fragmented file is reported as
    `unavailable=not-contiguous`.
- The set of drives is fixed when the board starts. A new or renamed image
  needs a power cycle.
- A drive can have several images to choose from, in a folder named after
  the drive type and SCSI ID (`RE4`, for example). `@images <id>` lists
  them and `@load` switches between them without a restart; see "Changing
  a drive's image" in [03-pc-tool-protocol.md](03-pc-tool-protocol.md).
  Give an image the read-only attribute to keep the sampler from writing
  to it. Tested over USB and with an ASR-10 (sixth report in
  [06-field-reports.md](06-field-reports.md)); not with the classic EPS.

## Finding the board

One board is one USB device with a serial interface and one disk for each
drive that takes part. Tested on
Windows 11 with [tools/find_device.py](tools/find_device.py), which needs no
administrator rights and sends nothing to the board:

1. **Serial port**: the port whose USB IDs are vendor `2E8A`, product `10D7`.
   Note its USB serial number (16 hexadecimal digits, e.g.
   `E66234B51F225629`).
2. **Disk**: among drive letters of type "removable", open `\\.\X:` with no
   access rights and send `IOCTL_STORAGE_QUERY_PROPERTY`
   (`StorageDeviceProperty`). The ZuluSCSI disk answers vendor `ZuluSCSI`,
   product `RP2040`. Its serial number field ties the drive letter to a
   serial port when several boards are connected:
   - one disk on the board: the field holds the port's USB serial number;
   - more than one: the last character is replaced by the LUN number (seen
     with two: `E66234B51F225620` and `E66234B51F225621`). The LUN number
     is `lun` of the `@LUN` lines.

   So compare all but the last character. A search for the exact serial
   finds no disk once the card has a second removable drive; the Ensoniq app
   and `find_device.py` both failed that way (seventh report in
   [06-field-reports.md](06-field-reports.md)). This works while the disk
   has no media.
3. `IOCTL_STORAGE_GET_DEVICE_NUMBER` on the same handle gives N of
   `\\.\PhysicalDriveN`, if the tool prefers that path. It needs
   administrator rights; the drive letter does not.

Seen in the tests: serial port `COM4` ("USB Serial Device"), disk
"ZuluSCSI RP2040 USB Device", drive letter `F:`. With two drives: `H:` for
LUN 0 and `I:` for LUN 1. None of these are fixed; keep every letter of the
board and search again when one is gone.

Not tested:

- Three or more participating drives, and a board whose USB serial number
  ends in one of its LUN numbers. If the serial number does not settle which
  letter is which LUN, compare the disk size after `@take` with the
  `sectors` value of the reply.
- Linux and macOS. The serial port should appear as `/dev/ttyACM*` or
  `/dev/cu.usbmodem*` and the disk as a whole-disk device; match them through
  the USB serial number in `/sys` or `ioreg`.

### Is it the right firmware?

The USB IDs are the same for official firmware of the same generation, so
they do not show whether the handoff exists. Ask:

| Reply to `@status` | Meaning |
|---|---|
| `@LUN ...` lines and `@OK status luns=<n>` | Handoff firmware, ready |
| `@ERR status reason=disabled` | Handoff firmware, but the setting is off or no image qualifies |
| No line starting with `@` within the timeout | Not the handoff firmware |

Firmware without the handoff treats every character as a key of its
interactive serial menu. Read from the source, not tested: none of the three
commands contains the confirmation key `y`, so nothing is carried out, and
the firmware answers with its menu text. Two rules follow:

- End each command with **CR** (`\r`). The menu ignores LF, so `@status`
  followed by LF alone would leave the final `s` ("restart as a card
  reader") waiting for a confirmation.
- Never send anything else to this port. In particular never `y`, and never
  open the port at 1200 baud (that asks the board to restart into its USB
  bootloader).

## What the backend does

The complete sequence with every reply is in
[03-pc-tool-protocol.md](03-pc-tool-protocol.md), "Complete sequence". In
terms of a backend with open, read, write and close:

**Open**

1. Find the port and the drive letter.
2. Open the serial port at 115200 baud with DTR asserted. Discard waiting
   input. Keep it open until close.
3. `@status`. Find the drive. If it says `unavailable=<reason>` or the reply
   is an error, stop and tell the user (see "What to tell the user").
4. If it says `owner=usb`, an earlier session did not finish and the media
   is still with the PC. Step 5 is safe to repeat in that state.
5. `@take`. Keep `sectors` and `ro` from the reply.
6. Wait for the media: poll `IOCTL_DISK_GET_LENGTH_INFO` on the drive letter
   until it reports `sectors` × 512 bytes. In the tests this took under 3
   seconds (0.44 to 0.77 s in the EPS session). Without media the volume can
   still be opened, and the length is 0; so check the length, not whether
   the open succeeds. Open the volume with **read access** for this: on a
   handle with no access rights the length stays 0 even with media.
7. Open the disk for raw access.

**Read and write**: whole sectors, see the next section.

**Close**

8. Flush and close the disk handle.
9. `@give`. Wait for `@OK give`.
10. Close the serial port.

Lines that start with `@EVENT` can arrive at any time while the port is
open. Read the port during the whole session, or at least before each write
and before `@give`, and act on `@EVENT revoke` (see "When things go wrong").

Reply parsing in one sentence: split into lines, drop the `[<number>ms] `
prefix, ignore every line that does not then start with `@`.
[tools/handoff.py](tools/handoff.py) is a 60-line reference.

## Raw access on Windows

What the tests did, all without administrator rights:

- Opened `\\.\F:` for reading and writing with ordinary file calls and no
  buffering (Python `open(path, "r+b", buffering=0)`).
- Sought to sector-aligned offsets, read and wrote in 64 kB pieces. Sizes and
  offsets must be multiples of 512.
- Read the whole 96 MB and wrote several megabytes this way, with every
  sector verified afterwards.

Things to know:

- This works because Windows finds no file system it recognises on the disk.
  Tested with the number pattern image and with a real Ensoniq disk (whole
  96 MiB written and read back, checksum equal; partial writes of 64 kB
  pieces).
- If sector 0 of an image ever looked like a PC partition table, the drive
  letter would map to the first partition instead of the whole disk. Not
  tested. `\\.\PhysicalDriveN` always means the whole disk.
- Windows may pop up "You need to format the disk in drive F:". It must be
  declined. The tool cannot suppress it; warn the user once. It did not
  appear in the session with the Ensoniq image (screen checked once).
- No volume lock or dismount was needed in the tests. If writes are refused
  on some system, `FSCTL_LOCK_VOLUME` is the first thing to try (untested).
- Speed is that of USB full speed: about 750 kB/s reading, 660 kB/s writing.
  A whole Zip image takes over two minutes each way. Read and write only the
  sectors that are needed. In the EPS session an edit that changed six 64 kB
  pieces took 1.5 to 2.4 s from take to give.

## Rules that protect the data

1. **Take only while the SCSI host is idle.** `@take` does not ask the host.
   If the host is loading or saving, it is the same as pulling the disk out
   of the drive. On an Ensoniq EPS it is worse than that: the refused read
   hangs the SCSI bus for 14 seconds (see
   [03-pc-tool-protocol.md](03-pc-tool-protocol.md), "Seen with a classic
   Ensoniq EPS"). A tool that also talks to the sampler (MIDI) should wait
   for its own load or save to finish before it takes. Otherwise ask the
   user.

   The firmware built `2026-11-28T14:52:00` adds a safety net: `@take` is
   held back until the sampler has sent the drive no command for 0.5 s, and
   fails with `reason=scsi-busy` after 5 s. Tested with the EPS: a take
   sent during a load waited for the load to end, and a take sent during a
   save got `scsi-busy` while the save finished intact. What it costs: the
   reply to `@take` comes about 0.5 s later when the sampler has just used
   the disk, and up to 5 s later when it ends in `scsi-busy`. It is a net,
   not a replacement for this rule: it does not cover the sampler's boot,
   during which the EPS leaves the drive alone for 13.7 s and then reads
   without checking readiness.
2. **Never leave the media taken while the sampler is switched on or
   restarted.** An EPS that starts without the media hangs at `ENSONIQ EPS`
   and does not recover when the media comes back; it has to be switched off
   and on again. If the tool finds `owner=usb` at start-up, give the media
   back before telling the user anything else. With
   `USBMediaHandoffHoldTimeout` set on the card, the board keeps the sampler
   waiting instead and reports `@EVENT scsi-wait`; giving the media back
   then lets the sampler boot. A tool should give back as soon as it sees
   that event. While it has a drive it should send `@status` every 2 to 3 s
   and reopen the port when a reply does not come within 2 s: after a USB
   reset the board's replies and events only arrive after a reopen (see
   "When the board goes quiet" in the protocol file).
3. **Give back promptly.** The host has no disk between take and give. Do the
   work in one go; do not hold the media while waiting for user input.
4. **Flush and close the disk before `@give`.** Anything the operating system
   has not sent by then never arrives.
5. **A write that succeeded can still fail later.** The firmware acknowledges
   a write when it is in its buffer and writes it to the card up to 20 ms
   afterwards. If the card rejects it, a later write fails, or `@give`
   answers `@ERR give ... reason=write-failed` and the media stays with the
   PC. In both cases treat everything written since `@take` as doubtful:
   write it again, verify by reading back, then `@give` again.
6. **Do not cache across a give.** After `@give` the SCSI host may change the
   disk. Whatever the tool read before must be read again after the next
   `@take`.
7. **Always give back**, also when the tool fails halfway or the user
   cancels. If the tool dies with the media taken, the next start finds
   `owner=usb` in `@status` and should offer to give it back.
8. **Do not power the board off between a write and `@give`.**

## When things go wrong

| What happens | What it means | What to do |
|---|---|---|
| No reply within 2 s | Windows reset the board's USB connection, which stops the replies from reaching the PC until the port is reopened | Close and reopen the port, keep waiting for the same reply; do not resend the command |
| No reply within 15 s, also after a reopen | Board busy with a long SCSI transfer, wrong port, or not the handoff firmware | Send `@status` once more; then report |
| `@ERR take ... reason=<r>` | See the reason table in the protocol file | Report the reason in words; do not retry in a loop |
| `@ERR take ... reason=scsi-busy` | The sampler used the drive for the 5 s the firmware waited. Nothing was changed | Tell the user the sampler is busy; try again when it has finished |
| Media does not appear within 10 s of `@OK take` | Windows has not noticed, or the take was undone | `@status`; if `owner=usb`, keep polling; if `owner=scsi`, start over |
| A read or write fails | SD card error, or the media was revoked | Close the disk, read the serial port for `@EVENT`, `@status`, start over from take |
| `@EVENT revoke id=<id> reason=<r>` | The firmware took the media back: card removed, or another image loaded for that ID | Stop using the disk at once. Unsaved changes are lost. Tell the user |
| `@EVENT io-error id=<id> count=<n>` | An SD card access failed | Treat the session's writes as doubtful |
| `@OK give ... forced=1` | Something was still reading or writing 5 s after `@give` was sent | Warn. Normally this means the disk handle was not closed first |
| `@ERR give ... reason=write-failed` | Data did not reach the card; media is still with the PC | Write again and verify, or tell the user, then `@give` again |
| Serial port disappears | Board unplugged or restarted | After a restart the media is with the SCSI host again; start over |

None of the failure paths could be provoked in the bench tests or in the EPS
session, because no SD card access failed. They are implemented and were
read through, not exercised.

On the sampler's side (classic EPS, see the protocol file for the details):

| What the user sees | What it means | What to do |
|---|---|---|
| `DISK DRIVE NOT READY` | The sampler tried the disk while the PC had it. Harmless | Give the media back; the next attempt works |
| `DISK NOT RESPONDING`, sampler slow for some seconds | The media was taken during a load | Give the media back, wait 15 s, load again |
| Stuck at `ENSONIQ EPS` after power-on | The sampler was started while the PC had the media | Give the media back, then switch the sampler off and on. With `USBMediaHandoffHoldTimeout` set, giving back is enough (tested on an ASR-10) |
| EPS-16 Plus shows "trying to find OS" after a restart or power-on | The PC had its boot disk; it checks readiness first and took "not ready" for no drive | Give the media back, then switch it off and on. With `USBMediaHandoffHoldTimeout` and `USBMediaHandoffHoldReadyCheck = 1` set, giving back is enough (tested 2026-12-21) |
| `PLEASE INSERT DISK` at every power-on | `EnableUnitAttention = 1` on the card | Set it to 0 |

## What to tell the user

- Before take: "Make sure the sampler is not loading or saving, and do not
  switch it on or off now. The disk will be removed from it until the
  changes are written."
- After give, classic EPS: the sampler has to read the directory again to
  see the changes. The modified OS has a DISK REFRESH that the tool can
  trigger itself; on the stock OS the user selects the directory again.
  Nothing else is needed.
- `reason=not-contiguous`: "The image file is fragmented on the SD card.
  Copy it to a freshly formatted card."
- `reason=disabled`: "USBMediaHandoff = 1 is missing in zuluscsi.ini, or the
  card holds no removable-type image (file name starting with ZP, RE, MO or
  FD)."
- `ro=1`: the image file is read-only on the card; writes will fail.

## What the sampler test answered

The questions this file used to list as open, with the answers for a
classic EPS from [06-field-reports.md](06-field-reports.md). The procedure
is in [05-sampler-test.md](05-sampler-test.md).

1. Does the sampler refuse to load and save while the media is taken?
   Yes, for load, directory read and save: `DISK DRIVE NOT READY`, no read
   or write reaches the board. For the save, the checksum of the whole
   disk was the same before and after.
2. What does the sampler need after `@give` to see changed content? A
   directory re-read. No restart, no reselecting of the device.
3. With or without `EnableUnitAttention`? Without. With it the EPS does not
   boot.
4. Does raw access through the drive letter work with a real Ensoniq image?
   Yes.
5. Does the tool's existing raw-disk code work unchanged? Not yet: it has
   to accept a drive letter path.
6. What does `@take` do while the sampler loads or saves (firmware built
   14:52)? During a load it waits and follows 0.5 s after the load. During
   a save it answers `scsi-busy` after 5 s. Neither disturbs the sampler.
7. Does the idle sampler poll the drive? No. Nothing in four minutes.

## Not known yet

1. Take and give with the stock OS 2.49 (only its boot was tried).
2. `@take` while the sampler boots. The wait does not cover it; expected to
   hang the bus as a power-on with the media taken does. Not tried.
3. EPS-16 Plus, ASR-10 and other hosts. Whether they share the EPS's
   problem with a refused read decides whether the three rules apply to
   them. They run their own SCSI code, so the classic EPS's behaviour
   cannot be assumed.
4. Whether any other answer to a read would suit the EPS better while the
   media is away (BUSY, or data followed by an error). Not tried; see the
   replies in [06-field-reports.md](06-field-reports.md).
5. The app does not yet put `scsi-busy` in words or retry it (reported from
   the tool's side).

## Before calling it done

- [ ] The tool finds port and disk by USB identity, not by fixed names
- [ ] It refuses to send anything to a port that does not have ID `2E8A:10D7`
- [ ] Commands end with CR; the port is never opened at 1200 baud
- [ ] `@status` is checked before `@take`, and each `unavailable` reason and
      `@ERR` reason is shown in words
- [ ] It waits for the media by size, with a timeout
- [ ] The disk handle is flushed and closed before `@give`
- [ ] `@give` is sent on every exit path, including errors and cancel
- [ ] A start with `owner=usb` is handled by giving the media back first
- [ ] The tool does not take while a load or save it started itself is
      still running
- [ ] `forced=1`, `write-failed`, `revoke` and `io-error` are handled
- [ ] A change made by the tool is visible on the sampler, and a change made
      on the sampler is visible in the tool after the next take
- [ ] Ten take, edit, give cycles in a row without an error

## Reporting back

Write what you find into [06-field-reports.md](06-field-reports.md), in this
repository. The template is at the top of that file. Wanted in particular:
the items under "Not known yet", anything in these files that turned out to
be wrong, and anything the firmware should do differently to make the tool
simpler or safer.
