# USB media handoff: protocol for a PC tool

What a PC program has to do, in order, to read and write an image through a
ZuluSCSI running the handoff prototype. Written for whoever adds this to a
disk tool (for example an EpsLin-based one). The firmware side is described in
[02-prototype-design.md](02-prototype-design.md).

Everything here was either read from the firmware source, observed in the
bench tests on Windows 11 (2026-11-27), or seen with a classic Ensoniq EPS
attached (2026-11-28, [06-field-reports.md](06-field-reports.md)). Items that
were not tested are marked.

## Overview

The board is one USB device with two interfaces on the same cable:

- a **serial port**, used for control (`@take`, `@give`, `@status`, and
  `@images` and `@load` to change which image a drive holds),
- a **removable disk** per participating image, used for the data.

The disk has no media until the tool asks for it over the serial port. While
the tool has the media, the SCSI host sees an ejected drive.

```
serial:  @take ──► "@OK take"          ...            @give ──► "@OK give"
disk:    (no media)  ─► media appears ─► read/write ─► flush, close ─► (no media)
SCSI:    has media   ─► drive ejected ───────────────────────────────► media back
```

## Finding the device

| What | Value |
|---|---|
| USB vendor / product ID | `2E8A` / `10D7` |
| Product string | `ZuluSCSI RP2040` |
| Serial interface | interface 0, name `Pico Serial` (Windows: "USB Serial Device (COMn)") |
| Disk | vendor `ZuluSCSI`, product `RP2040` (Windows: "ZuluSCSI RP2040 USB Device") |

Check the product ID or product string before sending anything. Other
Raspberry Pi based devices share the vendor ID.

Each drive that takes part is its own USB disk (LUN); the LUN number is
`lun` on the `@LUN` lines. To tie a disk to a board, compare serial numbers,
with one catch on Windows:

- With one disk, Windows reports the board's USB serial number as the disk's
  serial number.
- With more than one, Windows reports each disk's serial as the USB serial
  with its last character replaced by the LUN number. Seen with two disks:
  board `E66234B51F225629`, disks `E66234B51F225620` and
  `E66234B51F225621`. A search for the exact USB serial then finds no disk.
- So compare all but the last character. The disk's device instance ID is
  another way: it ends in `<USB serial>&<LUN number>`.
- Drive letters are not fixed. They changed when the second disk appeared.

Not tested with three or more disks, nor on Linux and macOS.

Stock firmware older than the handoff prototype may report a different ID
(the 2023 release showed `2E8A:00C0`, "RaspberryPi Pico") and does not
understand the commands below.

## Serial port

- Any baud rate **except 1200**. According to the USB core's source, 1200
  baud with DTR low reboots the board into its USB bootloader (not tried on
  the prototype firmware). The tests used 115200.
- **DTR must be asserted.** The firmware sends nothing while DTR is low. Most
  serial libraries assert it when the port is opened.
- The port also carries the firmware log. Replies are ordinary log lines, so
  they have a time prefix and can be mixed with unrelated lines:

  ```
  [36101ms] @OK status luns=1
  ```

  To parse: split the stream into lines, strip the `[<n>ms] ` prefix, and keep
  only lines whose remaining text starts with `@`. Other log lines can contain
  an `@` further in (the start-up message lists the commands, for example).
- Before sending a command, discard input that is already waiting.

### Sending a command

- A command is one line that starts with `@` and ends with CR or LF.
- At most 291 characters (31 in firmware built before
  `2026-12-04T19:12:35`). Command words are not case sensitive.
- Send the whole line in one go. A line that stops arriving for 2 seconds is
  dropped.
- A newer `@take` or `@give` for the same drive replaces one that has not
  been carried out yet.

### Commands and replies

`id` is the SCSI ID of the drive. It can be left out when the board has
exactly one participating drive.

| Command | Reply on success | Meaning |
|---|---|---|
| `@status` | one `@LUN ...` line per drive, then `@OK status luns=<n> take_quiet_ms=<n> take_timeout_ms=<n> hold_timeout_ms=<n> hold_ready_check=<0/1> platform=<env>` | List drives and who has the media |
| `@take [id]` | `@OK take id=<id> sectors=<n> ro=<0\|1>` | Media goes to USB |
| `@give [id]` | `@OK give id=<id>` | Media goes back to the SCSI host |
| `@images <id>` | one `@IMG ...` line per image, then `@OK images id=<id> count=<n> folder=<folder>` | List the images that drive can hold |
| `@load <id> <n>` or `@load <id> name=<file name>` | `@OK load id=<id> n=<n> size=<bytes> ro=<0\|1> name=<file name>` | Put another image into that drive |

The last two are described under "Changing a drive's image" below.

`@LUN` lines:

```
@LUN lun=0 id=0 owner=scsi sectors=196608 ro=0
@LUN lun=0 id=0 owner=usb sectors=196608 ro=0
@LUN lun=1 id=4 owner=scsi unavailable=not-contiguous
```

- `lun` is the USB LUN, counted in SCSI ID order. Each LUN is a separate disk
  on the PC.
- `sectors` is the size in 512 byte sectors.
- `ro=1` means the image is read-only; writes over USB will fail.
- `unavailable=<reason>` means `@take` would fail for that reason.

Read the line as `key=value` pairs and ignore keys you do not know. The
firmware built `2026-11-28T16:09:48` and later adds two at the end of every
`@LUN` line:

```
@LUN lun=0 id=0 owner=scsi sectors=196608 ro=0 scsi_rd_kbs=584 scsi_wr_kbs=0
```

- `scsi_rd_kbs`, `scsi_wr_kbs`: the measured rate, in kB/s (1 kB = 1000
  bytes), of the SCSI host's read and write commands to that drive.
  - Each command counts with its bytes and with the time from the start of
    its handling on the board to the end of its data phase. SD card access
    is inside that time; the time between commands is not.
  - The figure is the sum over the host's most recent operation that had
    such commands. An operation is a run of commands to the drive with
    pauses under 0.5 s between them. After a load, `scsi_rd_kbs` is the rate
    of that load.
  - 0 means nothing has been measured since the board started. A take or
    give does not reset the values.
  - Only commands that end with GOOD status count.
  - This is the rate inside commands. The host's overall throughput, bytes
    of an operation divided by its duration, is lower. A host that moves one
    sector per command (an EPS save) gets a low figure here as well.

  Seen with a classic Ensoniq EPS, each within 4 % of the figure worked out
  from the Debug log of the same operation:

  | After | `scsi_rd_kbs` | `scsi_wr_kbs` | Overall, for comparison |
  |---|---|---|---|
  | Board start | 0 | 0 | |
  | The sampler's boot | 92 | 0 | |
  | A load (491 blocks in 127-sector reads) | 584 | 0 | 275 kB/s |
  | A save (527 reads and 509 writes, one sector each) | 207 | 126 | about 20 kB/s |

  The values did not change across `@take` and `@give`.

The firmware built `2026-12-04T19:12:35` and later ends every `@LUN` line
with the name of the image file that drive holds:

```
@LUN lun=1 id=4 owner=scsi sectors=197204 ro=1 scsi_rd_kbs=0 scsi_wr_kbs=0 image=Syntaur Supersoniq.img
```

- `image` is the last key and its value is the rest of the line. A file
  name can contain spaces, so do not split this value at spaces. It is
  empty when the drive has no image.

The `@OK status` line also carries the two times of the take wait described
below, as set on the board (firmware built `2026-11-28T17:08:56` and
later; older builds send only `luns=<n>`). A tool should
wait for the reply to `@take` for at least `take_timeout_ms` plus a few
seconds.

`@take` waits for a pause in the SCSI host's commands to that drive: it is
carried out when the host has sent the drive nothing for 0.5 s. A host that
is loading or saving sends its commands in quick succession, so the take
does not land in the middle of that. If no such pause comes within 5 s, the
answer is `@ERR take id=<id> reason=scsi-busy` and the media stays with the
SCSI host. This is in the firmware built `2026-11-28T14:52:00` and later;
the build before it took the media at once.

The 0.5 s and the 5 s are defaults. Both can be set in `zuluscsi.ini`, in
the `[SCSI]` section, in milliseconds; the board reads them when it starts:

```ini
USBMediaHandoffQuietTime = 500     ; pause the take waits for, 0 to 60000
USBMediaHandoffTakeTimeout = 5000  ; how long it waits for that pause, 0 to 600000
USBMediaHandoffHoldTimeout = 0     ; see "When the SCSI host wants the media", 0 to 3600000
USBMediaHandoffHoldReadyCheck = 0  ; 1 = TEST UNIT READY is held as well, see the same section
```

- `USBMediaHandoffQuietTime = 0` turns the wait off: the take is carried
  out at once, as in the build of 02:12.
- Raise the quiet time for a host that pauses for longer than 0.5 s in the
  middle of one operation without checking readiness afterwards. Find the
  longest such pause in a log made with `Debug = 1` and go above it.
- Raise the timeout to let a take wait out a long operation instead of
  answering `scsi-busy`. A save on a classic EPS takes about 15 s.
- A value outside the range is not used; the default applies and the log
  says so.

Measured with an Ensoniq EPS and the default times, from sending `@take` to its reply: 0.02 to
0.06 s with the sampler idle; 0.5 s right after a load; 0.8 s when sent
0.7 s into a one-second load, the `@OK take` coming exactly 500 ms after
the load's last command. Sent during a save or during four loads in a row:
`scsi-busy` after 5.0 s, and the sampler's operation finished undisturbed.

With `USBMediaHandoffQuietTime = 2000` and `USBMediaHandoffTakeTimeout =
10000` on the same sampler: `@OK take` 2.5 s after a `@take` sent 0.5 s
into a load, 2,000 ms after the load's last command. Sent 0.5 s into a
14-second save: `scsi-busy` after 10.1 s. Sent 9 s into the save: the take
waits the save out, `@OK take` after 6.4 s, 2,002 ms after the save's last
command, and the saved file is intact. Five loads in a row with `@take`
during the first: `@OK take` after 8.1 s; ten loads: `scsi-busy` after
10.0 s.

Both commands can be repeated safely: `@take` when USB already has the media
and `@give` when the SCSI host already has it both answer `@OK`.

`@OK give id=<id> forced=1` means USB was still reading or writing after 5
seconds and the firmware went ahead anyway. Treat it as a warning that data
may not have been complete.

`@give` writes everything that is still buffered in the firmware to the SD
card before the media goes back (see "Reading and writing"). The line before
`@OK give` in the log reports how much was written since `@take`; it is
information only and does not start with `@`.

### Changing a drive's image

In the firmware built `2026-12-04T19:12:35` and later. A removable drive
can have several images to choose from, like a drive with several disks.
The firmware finds them in one of two places:

- a folder in the root of the card whose name starts with the drive type
  and the SCSI ID, for example `RE4` or `RE4_library` for a removable disk
  on ID 4 (`ZP`, `MO`, `FD`, `CD` and `TP` work the same way). At start
  the board puts in the image whose name comes first in the alphabet;
- or files in the root of the card whose names start with those three
  characters, for example `RE0_a.img` and `RE0_b.img`. Not tested with
  more than one such file.

Both commands need the SCSI ID; it cannot be left out. They work for every
removable drive, also for one that does not take part in the handoff (a
CD-ROM drive, or a drive whose image is fragmented).

**`@images <id>`** lists the images:

```
@IMG id=4 n=1 size=4194304 ro=1 current=0 dir=0 name=test_classic_bank.img
@IMG id=4 n=2 size=100968448 ro=1 current=1 dir=0 name=Syntaur Supersoniq.img
@OK images id=4 count=2 folder=RE4
```

- `n` counts from 1 in the order the files have in the card's directory,
  which is not the alphabetical order. It stays the same as long as the
  content of the folder is not changed.
- `size` is in bytes.
- `ro=1`: the file has the read-only attribute. The firmware then opens it
  read-only and the SCSI host cannot write to it. This is the way to
  protect an image.
- `current=1`: this is the image in the drive. It stays 1 while USB has
  the drive's media.
- `dir=1`: the entry is a folder with a `.cue` file and its `.bin` files
  (CD-ROM drives). `size` is then the sum of the files in it. Not tested.
- `name` is the last key and its value is the rest of the line. It is the
  file name without the folder, and it can contain spaces.
- On the `@OK` line `folder` is last and also runs to the end of the line:
  the folder's name as the firmware uses it, or `/` when the images are
  files in the root.
- `count` is the number of images. If fewer `@IMG` lines arrived, some
  were lost on the way (the log buffer holds 16 kB); ask again.

**`@load <id> <n>`** or **`@load <id> name=<file name>`** puts another
image into the drive:

```
@load 4 1                              @OK load id=4 n=1 size=4194304 ro=1 name=test_classic_bank.img
@load 4 name=Syntaur Supersoniq.img    @OK load id=4 n=2 size=100968448 ro=1 name=Syntaur Supersoniq.img
```

- `n` is the number from `@images`. `name=` takes the rest of the line as
  the file name, without the folder; upper and lower case are not
  distinguished. Prefer the name: a number picks another image once the
  folder's content has changed.
- In the reply, `size` is in bytes and `ro=1` means the image was opened
  read-only.
- The firmware writes several ordinary log lines before the `@OK` line
  (`Control: loading ...`, `Switching to next image ...`).
- The load waits the way `@take` does: until the SCSI host has sent that
  drive no command for the quiet time, and for at most the take timeout,
  after which the answer is `reason=scsi-busy` and the image stays. The
  image is looked up before the wait, so a wrong number or name is
  answered at once. Wait for the reply for at least `take_timeout_ms` plus
  a few seconds. Seen once with an ASR-10: a `@load` sent 300 ms into a
  load of 1.4 s was answered after 1.6 s, and the sampler's load completed.
  The `scsi-busy` answer was not tested.
- A newer `@load` replaces one that is still waiting.
- While USB has that drive's media the load is refused with
  `reason=usb-owns`. Give the media back first.
- For the SCSI host the new image is in the drive at once, as after
  `@give`: with `EnableUnitAttention = 1` its next command gets UNIT
  ATTENTION, "medium may have changed", once; with 0 it is told nothing.
  (The firmware's own image change, from the `m` menu of the serial
  console, behaves differently: it leaves the drive empty until the host's
  next TEST UNIT READY and answers that one with NOT READY.) A host that
  keeps a directory in memory has to read it again.
- On the USB side nothing changes by itself. The drive's `@LUN` line shows
  the new image, and the next `@take` hands over the new image, if it is
  in one piece on the card.
- After `reason=load-failed` the drive has no image: the previous one was
  closed before the new one failed to open. Load another one.

Measured with an idle SCSI bus: `@OK load` 11 ms after the load started
for a 4 MB image, 28 ms for a 101 MB image, on the board's clock; 60 to
300 ms from sending the command to its reply on the PC. After each load
the drive was taken and read in full over USB, and the checksum was that
of the image file.

Seen with an Ensoniq ASR-10 running a modified OS (2026-12-04, sixth
report in [06-field-reports.md](06-field-reports.md)): after an `@load`
its next load over MIDI reads the new image's directory by itself, so
nothing stale is used; a save to an image with the read-only attribute is
refused by the sampler before it writes. Not tried: a load started from
the sampler's own panel after an image change.

### Errors

```
@ERR take id=0 reason=not-contiguous
@ERR take reason=bad-id
@ERR load id=4 reason=no-such-image
@ERR unknown-command, use @status, @take [id], @give [id], @images <id> or @load <id> <n>|name=<file>
```

| Reason | Meaning |
|---|---|
| `disabled` | `USBMediaHandoff` is not set, or, for `@status`, `@take` and `@give`, no drive takes part |
| `bad-id` | The ID is missing (and there is more than one drive) or not a number. `@images` and `@load` always need the ID |
| `no-such-lun` | That SCSI ID is not a participating drive |
| `no-card` | No SD card |
| `no-image` | No image is open for that ID, or it is not a removable-media type |
| `sector-size` | The image does not use 512 byte sectors |
| `not-contiguous` | The image file is fragmented on the SD card (or is a ROM, copy-on-write or gapped image) |
| `scsi-busy` | Only for `@take`: the SCSI host kept sending commands to the drive for 5 s. It is loading or saving, or it polls the drive more often than every 0.5 s. The media stays with the SCSI host. Try again when the host is idle. |
| `write-failed` | Only for `@give`: some data written since `@take` did not reach the SD card. **The media stays with USB.** Write the data again, or send `@give` again to hand the media back as it is. |
| `not-removable` | `@images`, `@load`: that SCSI ID is not a removable drive, or has no drive at all |
| `no-image-folder` | `@images`, `@load`: the drive has no place to look for other images |
| `bad-argument` | `@load`: neither an image number nor `name=` follows the ID |
| `no-such-image` | `@load`: no image has that number or name |
| `usb-owns` | `@load`: USB has that drive's media |
| `load-failed` | `@load`: the image could not be opened. The drive is left without an image |

`scsi-busy` is also the answer of a `@load` that found no pause, and
`no-card` of `@images` and `@load` without an SD card.

### Unsolicited lines

These can arrive at any time and are not replies to a command:

| Line | Meaning |
|---|---|
| `@EVENT give id=<id> source=usb-eject` | The PC ejected the disk; followed by `@OK give id=<id>` |
| `@EVENT take id=<id> source=usb-load` | The PC sent a load command; followed by `@OK take ...` |
| `@EVENT revoke id=<id> reason=<r>` | The firmware took the media away from USB. Stop using the disk. Reasons: `image-changed` (another image was loaded for that ID), `images-closed`, `no-card` (SD card removed), `image-state` (the image is no longer in the state it was handed over in). Not triggered in the tests. |
| `@EVENT io-error id=<id> count=<n>` | An SD card read or write for USB failed; `n` is the running total |
| `@EVENT write-failed id=<id>` | The PC ejected the disk although an earlier write had not reached the SD card. The media went back anyway. |
| `@EVENT write-lost id=<id> sectors=<n>` | Follows a revoke: `n` sectors that were written but not yet on the SD card were dropped |
| `@EVENT scsi-wait id=<id> cmd=<opcode> timeout_ms=<ms>` | Only with `USBMediaHandoffHoldTimeout`: the SCSI host sent a command that needs the media (for example `0x25` READ CAPACITY, or `0x00` TEST UNIT READY with `USBMediaHandoffHoldReadyCheck = 1`) while USB has it, and is kept waiting. Give the media back to let it go on. |
| `@EVENT scsi-wait-end id=<id> result=<r> ms=<n>` | The wait has ended after `n` ms. `given`: the media came back and the command was carried out. `timeout`: it was refused. `bus-reset`: the host reset the bus. |
| `@EVENT scsi-host-gone` | The host did not answer the command that went on after a wait, for 1 s (switched off during the wait). The board reset the bus itself, so the host finds it free when it is switched on. Nothing to do; firmware before 2026-12-22 does not send it. |

### When the SCSI host wants the media

Normally a command that needs the media while USB has it is refused at once
with NOT READY, MEDIUM NOT PRESENT. Some hosts cannot take that answer: an
Ensoniq EPS or ASR-10 switched on while USB has the media hangs until it is
switched off and on again.

With `USBMediaHandoffHoldTimeout` set to a time in milliseconds, the board
keeps the host waiting instead, for at most that long, and reports
`@EVENT scsi-wait`. `@status` reports the setting as `hold_timeout_ms`, 0
when it is off; firmware older than the setting leaves the field out.
`hold_ready_check=1` says that TEST UNIT READY is held too
(`USBMediaHandoffHoldReadyCheck`); firmware older than that setting leaves
the field out.

`platform=` at the end of the `@OK status` line names the PlatformIO build
environment the firmware was built for, for example
`platform=ZuluSCSI_Pico_2_DaynaPORT`. It is the same name an SD card
firmware update file has to start with. Firmware before `platform=` was
added leaves it out. A tool that sees it should finish what it is doing and
`@give` the media; the host's command then goes on and the host does not
notice anything but the delay. If the time runs out, the command is refused
as without the setting.

- TEST UNIT READY is answered at once as before. A sampler that starts its
  operations with it (an Ensoniq load or save) still sees
  `DISK DRIVE NOT READY` and goes on working; no `scsi-wait` follows.
- Unless `USBMediaHandoffHoldReadyCheck = 1`: then TEST UNIT READY waits
  as well (`scsi-wait ... cmd=0x00`), and is answered "ready" after the
  give. The EPS-16 Plus needs this to boot from a drive USB has, as it
  checks readiness before reading. A load or save started on the sampler
  then waits for the give too, instead of failing at once.
- While the host waits, the serial commands and the USB disk keep working.
  `@take`, `@images` and `@load` are carried out after the wait.
- The SCSI bus is busy for the whole wait: no other drive on the bus can be
  used meanwhile.
- The host waits only if its driver has no timeout of its own. The ASR-10
  booting waited 32 s and went on normally.
- If the host is switched off during the wait, the board still sends
  `@OK give` and `scsi-wait-end` at once, and frees the bus 1 s later
  (`@EVENT scsi-host-gone`). Firmware before 2026-12-22 could not answer
  serial commands until the host was back or 15 s had passed, and could
  lose the give reply. A tool should not take a missing give reply as a
  failed give: wait about 20 s, then ask `@status` (`owner=scsi` means the
  give was carried out).

### When the board goes quiet: reopen the port

Windows can reset the board's USB connection while it is in use. It was seen
on a ZuluSCSI Pico Slim when the SCSI host on the bus was switched off during
USB writes (field report 2026-12-14, the serial port after a USB reset). The
USB disk carries on: Windows retries the writes and they go through. The
serial port does not fully recover:

- Firmware before `b82f919` stops reading commands and sending lines until
  the port is opened again.
- From `b82f919` on the board goes on reading and carrying out commands. But
  Windows stopped collecting what the board sends: replies and events wait
  in the board until the port is opened again. Nothing is lost; they all
  arrive, in order, after the reopen.

So a tool should:

1. Wait about 2 s for a reply (for `@take` and `@load`: `take_timeout_ms`
   plus 2 s). Normal replies take 0.06 to 0.4 s. If none comes, close the
   port, open it again, and go on waiting for the same reply. Do not send
   the command again: it has most likely been carried out already. If still
   unsure afterwards, ask with `@status`.
2. While it has a drive, send `@status` every 2 to 3 s and treat a missing
   reply the same way. That brings an `@EVENT scsi-wait` in within seconds,
   well inside a typical `hold_timeout_ms`.

Reopening is harmless: the board then sends what it had not sent yet, and
on the first open after its start the log since the start.

### Timing

- Commands are carried out between SCSI commands. With an idle SCSI bus the
  reply came within a second in the tests. During a long SCSI transfer on
  another drive it can take as long as that transfer. Use a timeout of 15
  seconds or more.
- `@take` waits until the SCSI host has sent the drive no command for
  500 ms, at most 5 s (both adjustable, see "Commands and replies"). With
  an idle host it is immediate.
- `@give` waits until USB has done no read or write for 300 ms, at most 5 s.
- `@status` answered in about 0.3 s while a USB read was running.

## The disk

### States

| Media owner | What the PC sees |
|---|---|
| SCSI | Removable disk without media. Reading fails ("not ready"). On Windows the volume can still be opened; its length is then reported as 0. |
| USB | Disk with media, 512 byte sectors, `sectors` from the `@OK take` reply. |

After `@OK take` the operating system needs a moment to notice the media. In
the tests on Windows it was there within 3 seconds (0.44 to 0.77 s in the EPS
session). Poll until the disk reports a size, or retry opening it, rather
than using a fixed delay.

On Windows, ask for the size (`IOCTL_DISK_GET_LENGTH_INFO`) on a handle
opened with **read access**. A handle opened with no access rights reports
length 0 even when the media is there.

### Opening it

- **Windows**: `\\.\F:` (the disk's drive letter) can be opened for raw
  reading and writing **without administrator rights**, as long as Windows
  does not recognise a file system on it. `\\.\PhysicalDriveN` needs
  administrator rights.
  - With no partition table on the disk, sector N of `\\.\F:` is sector N of
    the image. This was verified. If sector 0 ever looks like a partition
    table, the drive letter would start at the first partition instead; that
    case was not tested.
  - Explorer may offer to format the disk because it sees no file system.
    Decline. (Not seen in the session with a real Ensoniq image; the screen
    was checked once.)
  - Tested with a real Ensoniq image: the whole 96 MiB disk written and read
    back with equal checksum, and partial writes.
- **Linux / macOS** (not tested): the whole-disk device, e.g. `/dev/sdX`.

### Reading and writing

- Whole 512 byte sectors only, at sector-aligned offsets, inside the size
  given by `@OK take`. Open the device unbuffered.
- Measured speed (USB full speed): about 750 kB/s reading with the board
  directly on the PC; hubs in between cost some of that. Writing is about
  660 kB/s.
  Write only the sectors that changed.
- Before giving the media back: flush (`FlushFileBuffers` / `fsync`) and
  **close the device**. Nothing the operating system still holds reaches the
  card after `@give`.
- **Writes are buffered in the firmware.** A write is acknowledged to the PC
  when it is in the firmware's 16 kB buffer, and reaches the SD card up to
  20 ms later. `@give`, an eject, a read from the drive and the SCSI command
  SYNCHRONIZE CACHE all write the buffer out first, so the sequence in this
  document needs no extra step. What it changes:
  - If the SD card rejects the data, the write that carried it has already
    succeeded. The failure shows up on a **later** write (it fails with an
    I/O error) or as `@ERR give ... reason=write-failed`. A tool must treat
    either as "data written since `@take` may be incomplete".
  - Do not cut power to the board right after a write. Send `@give` first.

### Eject from the PC

Ejecting the disk in the operating system gives the media back, the same as
`@give`. "Eject" in Windows Explorer does this (tested, also with the EPS
attached). Other ways of removing a device, and other operating systems, were
not tested. A tool should use `@give` and not rely on eject.

From a script, the shell's "Eject" verb only works if the process stays alive
for a few seconds afterwards; `InvokeVerb("Eject")` from a PowerShell process
that exits at once did nothing.

## Complete sequence

1. Find the serial port and the disk by USB ID. Open the serial port (not at
   1200 baud).
2. Send `@status`. Check that the drive is listed and not `unavailable`.
3. Send `@take`. Wait for `@OK take` and note `sectors` and `ro`. On `@ERR`,
   stop and report the reason. `reason=scsi-busy` means the SCSI host is
   using the drive; nothing was changed, and the take can be tried again
   later.
4. Wait until the disk reports media, then open it raw.
5. Read and write sectors.
6. Flush and close the disk.
7. Send `@give`. Wait for `@OK give`. If the reply has `forced=1`, warn.
   On `@ERR give ... reason=write-failed` the media is still with USB: go
   back to step 4 and write the data again, or report the failure and send
   `@give` once more.
8. Close the serial port.

If `@EVENT revoke` arrives during steps 4 to 6, or a read or write fails,
close the disk and go back to step 2.

Keep the time between steps 3 and 7 short. The SCSI host has no disk during
that time.

## What the SCSI host sees

- During the handoff: the drive answers, but every command that needs the
  medium (read, write, read capacity, format, verify and so on) is refused
  with NOT READY, medium not present.
- After `@give`: with `EnableUnitAttention = 1` the next command gets UNIT
  ATTENTION, "medium may have changed", once. With `EnableUnitAttention = 0`
  the host is told nothing; its next command simply works.
- `@take` does not ask the host. If the host is in the middle of loading or
  saving, it is the same as pulling the disk out. Take the media only while
  the host is idle. The firmware helps by waiting for a 0.5 s pause in the
  host's commands (see "Commands and replies"), but a host can pause for
  longer than that in the middle of something: the EPS does while it boots.

### Seen with a classic Ensoniq EPS

From the reports of 2026-11-28 in
[06-field-reports.md](06-field-reports.md). OS: a modified release based on
2.49, and one boot with stock 2.49. Other Ensoniq models were not tried.

The EPS starts every disk operation from its panel or over MIDI with TEST
UNIT READY. It handles a refusal there well. It does **not** handle a
refusal of a READ(10): when the board answers a read with CHECK CONDITION
and no data, the EPS never takes the status byte, and the bus hangs until
the board's watchdog resets it 14 seconds later. Everything below follows
from that.

| Situation | What happens |
|---|---|
| Sampler idle, media taken, then load, save or directory read | TEST UNIT READY is refused, display `DISK DRIVE NOT READY`, nothing is read or written. The sampler keeps working. For a save the checksum of the whole disk was the same before and after. |
| After `@give` | The next disk operation works at once. The display keeps `DISK DRIVE NOT READY` until then. |
| Content changed on the PC | The EPS keeps its directory in memory. It shows the change after the directory is read again; no restart, no reselecting of the device. |
| Content changed on the sampler (save) | Visible on the PC after the next `@take`. |
| `@take` during a load, firmware built 02:12 | The next read is refused and the bus hangs for 14 s. The EPS gives up after 5.6 s with `DISK NOT RESPONDING` and keeps working; after `@give` the load works. |
| `@take` during a load, firmware built 14:52 | The take waits. The load completes normally, `@OK take` follows 500 ms after its last command. No hang. |
| `@take` during a save, firmware built 14:52 | `@ERR take ... reason=scsi-busy` after 5 s. The save runs to its end; the file system check passes afterwards. (A save is about 500 single-sector writes over 15 s.) |
| `@take` while the sampler boots | Not covered by the wait, and not tried: see the pauses below. Expected to hang like a power-on with the media taken. |
| Sampler switched on while the media is taken | Its first disk command is a READ(10) without TEST UNIT READY. The bus hangs, the EPS stays at `ENSONIQ EPS` and does not try again after `@give`. It has to be switched off and on with the media back. |
| `EnableUnitAttention = 1` | The same hang at every boot, because the unit attention after power-on is also a CHECK CONDITION on that first read. The EPS shows `PLEASE INSERT DISK`. This happens without any handoff. **Use `EnableUnitAttention = 0`.** |

Pauses between commands to the drive, from the logs:

- Inside one operation: at most 3 ms in a load, at most 16 ms in a save.
- Between operations: 0.3 to 0.8 s, each followed by a new TEST UNIT READY.
  When a PC tool sends loads back to back, at most 0.47 s.
- While booting: 13.7 s between two reads of the drive, with no TEST UNIT
  READY. The EPS tries the other SCSI IDs in that time, and commands to
  other IDs do not count for the take.
- Idle: the EPS sends nothing at all (four minutes watched).

The 0.5 s that `@take` waits for is chosen from these numbers: it covers an
operation in progress, and it does not cover the boot. It is also close to
the pause between back-to-back operations, so a take can get in between two
of them. That is harmless: the next operation starts with TEST UNIT READY
and is refused cleanly.

Not tried: take and give with the stock OS, a take during the boot,
EPS-16 Plus, ASR-10.

## Reference implementation

- [tools/handoff.py](tools/handoff.py): sends one command and waits for the
  reply, with the line parsing described above.
- [tools/test_image.py](tools/test_image.py): raw sector reads and writes on
  the disk (`verify`, `mark`, `unmark`), used for the bench tests, and a
  read-only checksum (`hash`) that works on any image.
- [tools/find_device.py](tools/find_device.py): finds the serial port and the
  drive letters of a board on Windows, with the LUN number of each.
- [tools/handoff_console.py](tools/handoff_console.py): keeps the serial port
  open, records the log to a file and sends commands; for test sessions.

What a disk tool has to build on top of this protocol is described in
[04-app-integration.md](04-app-integration.md).

Example session on Windows, as run in the tests:

```
handoff.py COM4 status          @LUN lun=0 id=0 owner=scsi sectors=196608 ro=0
                                @OK status luns=1
handoff.py COM4 take            @OK take id=0 sectors=196608 ro=0
test_image.py verify \\.\F:     checked 196608 sectors, 0 wrong
handoff.py COM4 give            @OK give id=0
```
