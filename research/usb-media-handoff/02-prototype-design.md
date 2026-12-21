# USB media handoff: prototype design

Companion to [01-findings.md](01-findings.md). Describes what the prototype on
branch `feature/usb-media-handoff` does and how to use it from a PC.

Status: prototype. See "Test status" at the end for what has been verified.

## Idea

A removable-media image (Zip, removable disk, MO, floppy type) is always in
exactly one of two places:

| Owner | SCSI host sees | USB host sees |
|---|---|---|
| SCSI (default at boot) | drive with media | removable drive, no media |
| USB | drive, NOT READY / medium not present | removable drive with media |

Moving the media is a normal eject and insert as far as each host can tell.
There is never concurrent access to the image, so there is nothing to keep
consistent between the two hosts.

SCSI emulation keeps running the whole time. Other SCSI devices on the same
ZuluSCSI are unaffected.

## Enabling

`zuluscsi.ini`:

```ini
[SCSI]
USBMediaHandoff = 1
EnableUnitAttention = 0
```

Optional, with their defaults:

```ini
USBMediaHandoffQuietTime = 500     ; ms without SCSI commands before a take is carried out, 0 = no wait
USBMediaHandoffTakeTimeout = 5000  ; ms a take waits for that before it answers scsi-busy
USBMediaHandoffHoldTimeout = 0     ; ms a SCSI command that needs the media waits for a give, 0 = refused at once
USBMediaHandoffHoldReadyCheck = 0  ; 1 = TEST UNIT READY waits too (only with the hold timeout above 0)
```

`EnableUnitAttention = 1` would tell the SCSI host about the media change
with a UNIT ATTENTION on its next command. A classic Ensoniq EPS does not
boot with that setting (see "Test status", 2026-11-28 with the EPS), so 0 is
the setting to use with it.

An image takes part when all of these hold:

- device type is Zip 100, removable, MO or floppy (e.g. file name prefix `ZP`),
- sector size is 512 bytes,
- the image is one contiguous block on the SD card and not a ROM,
  copy-on-write or gapped (AS/400) image. A fragmented image file is refused;
  copy the file to a freshly formatted card to make it contiguous.

Each participating image becomes one USB LUN, numbered in SCSI ID order. The
LUN list is fixed at boot.

## Control from the PC

This section is a summary. The full procedure for a PC tool, with exact reply
formats, timing and how to open the disk, is in
[03-pc-tool-protocol.md](03-pc-tool-protocol.md).

### Serial commands

The USB serial port (same cable, composite device) accepts line commands that
start with `@`. Lines end with CR or LF. Replies are written through the
normal log, so each reply is a complete line with the usual `[1234ms] ` prefix;
look for the `@` token.

| Command | Meaning | Replies |
|---|---|---|
| `@status` | List LUNs | one `@LUN lun=0 id=5 owner=scsi sectors=196608 ro=0` per LUN, then `@OK status luns=1` |
| `@take [id]` | Give the media of SCSI ID `id` to USB | `@OK take id=5 sectors=196608 ro=0` or `@ERR take id=5 reason=...` |
| `@give [id]` | Give it back to the SCSI host | `@OK give id=5` or `@ERR give ...` |
| `@images <id>` | List the images a removable drive can hold | one `@IMG id=4 n=1 size=... ro=1 current=0 dir=0 name=...` per image, then `@OK images id=4 count=2 folder=RE4` |
| `@load <id> <n>` or `@load <id> name=<file>` | Put another image into the drive | `@OK load id=4 n=1 size=... ro=1 name=...` or `@ERR load id=4 reason=...` |

`id` may be left out when there is exactly one LUN, except for `@images` and
`@load`.

Requests are carried out between SCSI commands (bus free), so a reply can take
as long as the current SCSI command. `@give` additionally waits until USB has
done no read or write for 300 ms (at most 5 s, then it proceeds anyway and says
so with `forced=1`). `@take` waits until the SCSI host has sent the drive no
command for 500 ms (at most 5 s, then it fails with `reason=scsi-busy`); see
"Waiting for the SCSI host to pause".

Unsolicited lines:

- `@EVENT give id=5 source=usb-eject` when the PC ejected the drive,
- `@EVENT take id=5 source=usb-load` when the PC sent a load command,
- `@EVENT revoke id=5 reason=...` when the firmware took the media away from
  USB because the image changed underneath (image switched, SD card removed).

Reasons for `@ERR`: `disabled`, `no-such-lun`, `bad-id`, `no-image`,
`not-contiguous`, `sector-size`, `no-card`, `scsi-busy` (take and load),
`write-failed` (give only), and for `@images` and `@load`: `not-removable`,
`no-image-folder`, `bad-argument`, `no-such-image`, `usb-owns`,
`load-failed`.

### Image list and image change

`@images` and `@load` put the firmware's media control interface
(`lib/ZuluSCSI_Control`, the one behind the `m` menu of the serial console)
on the command lines, so that a program can switch images.

- Both are carried out from `usbHandoffPoll()`, with the bus free: they
  read the card's directory, and a load reopens the image.
- A load waits for the same pause as a take. For that, the time of the
  host's last command is kept for every SCSI ID, not only for the drives
  that take part in the handoff, and the take uses the same record.
- A load is refused while USB has the drive's media. Without that it would
  go through `scsiDiskOpenHDDImage()`, which revokes the media.
- After the load the media is inserted at once (`controlInsertMedia()`), as
  after a give. `switchNextImage()` alone leaves the drive ejected until
  the host's next TEST UNIT READY, which then fails once; an Ensoniq shows
  that as an error.
- Both work with `USBMediaHandoff = 1` even when no drive takes part in the
  handoff and the USB storage interface is not registered.

### From the USB side

- Ejecting the drive on the PC (SCSI START STOP UNIT with LoEj, start = 0)
  gives the media back to the SCSI host. Which user action sends this depends
  on the OS; test it before relying on it.
- A load command (LoEj, start = 1, e.g. Linux `eject -t`) requests the media.

### Recommended tool sequence

1. Open the COM port, send `@take`, wait for `@OK take`.
2. Wait for the USB disk to report media (capacity becomes non-zero).
3. Open the raw device, write, flush, close.
4. Send `@give`, wait for `@OK give`.

A Python helper that does steps 1, 2 and 4 is in [tools/handoff.py](tools/handoff.py).

## How it is made safe

### Ownership

`image_config_t::usb_hold` is set while USB owns the media. `ejected` is set
with it. `scsiDiskCloseTray()` does nothing while `usb_hold` is set, which
covers every automatic reinsert path (status poll, INQUIRY, START UNIT, eject
button, media menu). The handoff does not call `doPerformEject()`, because
that would switch to the next image on a multi-image device.

The ejected state by itself only makes TEST UNIT READY fail. Reads and
writes of a disk type device would still be served, so a SCSI host that
loads or saves without checking readiness first would get at the image
while USB has it. `scsiDiskRefuseMediaAccess()` closes that: `scsi.c` calls
it for every command before the device handlers, and while `usb_hold` is
set it answers NOT READY / MEDIUM NOT PRESENT to everything except a fixed
list of commands that do not touch the medium (TEST UNIT READY, MODE
SENSE/SELECT, START STOP UNIT, PREVENT ALLOW MEDIUM REMOVAL, diagnostics,
READ/WRITE BUFFER, LOG SENSE, the Iomega sense command; INQUIRY and REQUEST
SENSE are answered earlier). The list names what is allowed, so a command
nobody thought of is refused. This check was missing in the first three
commits of the branch.

### Waiting for the SCSI host to pause

The refusal above keeps the data safe, but a host has to cope with being
refused. The Ensoniq EPS does when the refused command is TEST UNIT READY,
which starts each of its disk operations. It does not when a READ(10) is
refused: it leaves the status byte untaken, and the bus hangs until the
watchdog reset 14 s later. A take in the middle of a load produces exactly
that.

So a take is held back until the host has paused. The main loop calls
`usbHandoffScsiCommand()` with the target's SCSI ID on every pass in which
a command is in progress, and `usbHandoffPoll()`, which only runs with the
bus free, turns that into the time the drive's last command ended. A take
is carried out when that is at least the quiet time ago (500 ms unless
`USBMediaHandoffQuietTime` says otherwise). If the host does not pause
within the timeout (5 s, `USBMediaHandoffTakeTimeout`), the take is dropped
with `@ERR take ... reason=scsi-busy`. Both settings are read once, in
`usbHandoffInit()`; `@status` reports them.

- Every command to that SCSI ID counts, not only reads and writes: a take
  between a successful TEST UNIT READY and the read that follows it would
  hang the bus just the same. Commands to other IDs do not count.
- The 500 ms come from the EPS logs: at most 16 ms between the commands of
  one operation, 0.3 to 0.8 s between operations (each then starting with
  TEST UNIT READY).
- Not covered: a host that pauses for longer in the middle of something.
  The EPS does while booting: 13.7 s between two reads of the drive, with
  no TEST UNIT READY, while it tries the other SCSI IDs. A take during its
  boot still hangs the bus.
- A host that polls the drive more often than the quiet time never lets a
  take through. No such host has been tried; the quiet time would have to
  be set below its polling interval, or to 0.
- With the quiet time at 0 the wait is off. The rate measurement below
  then still separates operations by the default 500 ms.
- A take that finds the media away from the SCSI host already (repeated
  `@take`) does not wait.

### Holding a command until the media is back

The wait above does not help a host that is switched on while USB has the
media: its first commands come before anything can be given back. An
Ensoniq sampler then reads without TEST UNIT READY first (the EPS a
READ(10), the ASR-10 a READ CAPACITY), cannot take the refusal, and hangs
until it is switched off and on.

With `USBMediaHandoffHoldTimeout` above 0 such a command is not refused.
`scsiDiskRefuseMediaAccess()` calls `usbHandoffHoldCommand()` first, which:

- sends `@EVENT scsi-wait id=<id> cmd=<opcode> timeout_ms=<ms>`;
- leaves the host waiting after the command phase: no REQ, BSY held. The
  Ensoniq samplers wait for the next phase without a time limit;
- runs a small loop meanwhile: the watchdog, `platform_poll()` (so serial
  commands arrive), gives of any drive (`poll_request()` with takes left
  waiting), and the USB transfers (`poll_usb_transfer()`). `@take`,
  `@images` and `@load` wait until the bus is free again;
- ends with `@EVENT scsi-wait-end id=<id> result=<r> ms=<held>`:
  `given` (the command then runs normally), `timeout` (refused as before),
  or `bus-reset` (the host reset the bus);
- then sends what is waiting for the PC (one network poll,
  `platform_flush_usb_log()` for at most 250 ms, another network poll)
  before the command goes on, so `@OK give` and the event above are on
  their way whatever happens on the bus next;
- and starts `scsiPhyWatchHost()` for the rest of the command.

A host switched off during the hold never answers the rest of the command.
The board then waits on the handshake (REQ for the status byte, with no
ACK) until the bus is reset, and the main loop does not run meanwhile: no
serial commands, no log sent. The watchdog's bus reset comes only after
15 s, and the EPS-16 Plus does not reset the bus when it is switched on: it
finds the bus busy and stops at PLEASE INSERT DISK. `scsiPhyWatchHost()`
(in `scsiPhy.cpp`) samples the handshake every 100 ms until the bus is free,
for at most 60 s. After 10 samples in a row with the board waiting on the
host -- REQ asserted and no ACK, or ACK still asserted after REQ was
released -- it sets `scsiDev.resetFlag`, as an RST from the host would. The
bus is free 1 s after the give, and `usbHandoffPoll()` logs
`@EVENT scsi-host-gone`. A live host answers within microseconds, and the
board's own waits (SD card) have neither line asserted, so normal commands
do not trip it (tested 2026-12-22, see 06).

Only commands that would be refused are held. TEST UNIT READY and the other
commands on the allowed list answer as before, so an operation the sampler
starts with TEST UNIT READY still gets `DISK DRIVE NOT READY` at once.

With `USBMediaHandoffHoldReadyCheck = 1` as well, TEST UNIT READY is held
too (`cmd=0x00` in the event). After a give `doTestUnitReady()` answers it
as usual, so the host sees the drive ready; after a timeout or a bus reset
it gets NOT READY, MEDIUM NOT PRESENT as before. The EPS-16 Plus needs it:
restarting, or switched on, it sends TEST UNIT READY to its boot disk
first, takes "medium not present" for no drive, tries the other IDs and
stops at "trying to find OS". The classic EPS and the ASR-10 read first and
do not need it.

The cost: a load or save started on the sampler while USB has its disk
waits for the give (up to the hold timeout, with the sampler's panel busy)
instead of failing at once with `DISK DRIVE NOT READY`. An idle EPS-16 Plus
sends no SCSI commands at all, so a take alone does not block it. Hosts
that poll TEST UNIT READY while idle (computers watching for a disk change)
would be held on every poll, which is why the default is 0.

The default is 0: refused at once, as before the setting existed. Tested on
an ASR-10 with the RP2350 board (field report 2026-12-14, the hold build).

### Measured SCSI transfer rate

`@status` reports, per drive, the rate of the SCSI host's read and write
commands (`scsi_rd_kbs`, `scsi_wr_kbs`). Stock firmware has no such
measurement: `scsiDev.hostSpeedKBs` only holds the nominal rate of a
negotiated synchronous mode.

- `scsiDiskStartRead()` and `scsiDiskStartWrite()` call
  `usbHandoffScsiTransferStart()` with the byte count once the transfer is
  set up, which notes the time in microseconds.
- The main-loop hooks (`usbHandoffScsiCommand()` while a command is in
  progress, `usbHandoffPoll()` with the bus free) see the phase leave DATA
  IN or DATA OUT and add bytes and time to the drive's totals, if the
  command reached the status phase with GOOD status. The phase changes one
  step per main-loop pass, so the end is seen in the pass in which it
  happens.
- The totals belong to one operation of the host, in the sense of the
  section above (commands with pauses under the quiet time). The
  first read of a new operation clears the read totals, the first write the
  write totals.
- Not covered: the verify variants of write, and commands of other device
  types that do not go through these two functions.

On the USB side the callbacks use a snapshot taken at `@take`: first SD
sector, sector count, writable flag. They never touch the `ImageBackingStore`
object or SdFat, only `SD.card()->readSectors()/writeSectors()`. Ownership is a
single flag written last on take and first on give.

If the image is replaced or closed while USB owns it
(`scsiDiskOpenHDDImage()`, `scsiDiskCloseSDCardImages()`,
`image_config_t::clear()`, SD card removed), the handoff is revoked first. The
main loop also checks the invariants every pass.

### SD card bus

USB callbacks run inside `tud_task()`, which the core calls from a 1 kHz timer
interrupt and from `Serial` calls. They can therefore run at almost any point
of the main loop. Two additions to the RP2040 SD driver (`sd_card_sdio.cpp`)
make that safe; both are inactive unless the handoff is enabled:

1. **Bus guard.** Every `SdioCard` operation takes `USB.mutex` for its
   duration. The timer interrupt skips `tud_task()` while the mutex is held,
   and `Serial` calls made from inside an SD operation return without doing
   anything. So a USB callback can only start between SD operations. The
   existing "USB busy" check (`platform_msc_lock_get()`) also reports true
   during an SD operation.
2. **Stream callback suspend.** While a USB callback does its SD I/O, the
   global SCSI stream callback is not called.

Each SD operation is self-contained in this driver (multi-block transfers are
stopped before the call returns), so interleaving whole operations is safe.

### Buffered writes

A USB write does not go to the SD card directly. It is copied into a 16 kB
buffer (`g_wb` in `ZuluSCSI_usb_handoff.cpp`) and acknowledged, and the
buffer is written to the card:

- by the main loop, when no further 4 kB step fits or nothing has been added
  for 20 ms;
- inside the USB callback, when a write does not continue the buffered run,
  when the host reads from that drive, ejects it or sends SYNCHRONIZE CACHE;
- by `@give`, before the media goes back.

The buffer is only touched with the storage lock held: inside a USB callback,
or in the main program between `platform_msc_lock_set(true)` and `(false)`.
That lock holds `USB.mutex`, so the timer interrupt cannot run a storage
callback during a main-loop write, and the buffer cannot change under it.

Consequences:

- The host is told a write succeeded before the data is on the card. If the
  card write then fails, the data is dropped and the failure is reported
  late: the host's next write or TEST UNIT READY on that drive fails
  (MEDIUM ERROR, write error), `@EVENT io-error` is logged, and the next
  `@give` answers `@ERR give ... reason=write-failed` and leaves the media
  with USB so it can be written again. An eject from the host fails instead
  if its flush fails.
- If the handoff is revoked, buffered data is lost
  (`@EVENT write-lost id=<id> sectors=<n>`).
- These failure paths are implemented but could not be exercised: no card
  write failed during the tests.

### What the SCSI side notices

- A USB read or write blocks the main loop for the duration of one SD
  operation (one USB chunk, a few ms; a slow card can stall longer on writes).
  A SCSI command to another device that arrives in that time waits.
- While any SD operation runs, USB is not serviced. During long uninterrupted
  SD activity USB slows down but is not starved, because operations are short.

## Transfer speed

A storage transfer runs in 4 kB steps (`CFG_TUD_MSC_EP_BUFSIZE`, fixed in the
precompiled framework library). Each step is started by `tud_task()` once the
previous one has finished, and does its SD card access before (read) or after
(write) the USB part, not at the same time.

The USB core calls `tud_task()` from a timer once per millisecond, so each
step waited up to a millisecond for the next tick. `usbHandoffPoll()` now
calls `platform_msc_handoff_task()` on every main-loop pass while USB has
the media, which runs `tud_task()` directly. It is not called while the SCSI
side has the media, so the SCSI path keeps its timing.

Sequential read of 8 MB, Windows 11, 64 kB requests:

| Firmware | Connection | Serial port closed | Serial port open |
|---|---|---|---|
| `a0a0d24` (timer only) | through two USB 2.0 hubs | 640 kB/s | 686 kB/s |
| `a0a0d24` (timer only) | directly on the PC | 650 kB/s | 798 kB/s |
| with `platform_msc_handoff_task()` | directly on the PC | 756 kB/s | 798 kB/s |

With the serial port open the firmware's own serial polling also runs
`tud_task()`, which is why that column was already faster.

Writing was limited by the SD card write that followed every 4 kB step.
With the write buffer (see "Buffered writes") the card write happens in the
main loop while the host is already sending the next step.

Sequential write of 8 MB, same setup, board directly on the PC
(`tools/test_image.py rewrite`, which writes the data that is already there):

| Firmware | Serial port closed | Serial port open |
|---|---|---|
| `a003760` (card write in every step) | 521 kB/s | 498 kB/s |
| with the write buffer | 662 kB/s | 615 kB/s |

A temporary build with an adjustable threshold gave 662 to 665 kB/s whether
the buffer was written after 4, 8, 12 or 16 kB. The card write is therefore
fully hidden and the USB transfer itself is the limit now: about 6.2 ms per
4 kB step going out, against about 5.4 ms coming in. The firmware counts its
card writes: 16,384 sectors went out in 512 writes of 16 kB, none of them
from inside a USB callback.

The earlier, rougher write figure of about 540 kB/s came from the 1 MB
marker test.

What is left, not done:

- The open-port figure for reads is still a little higher, so calling the
  task from more places in the main loop would gain a few percent. For
  writes an open serial port costs a little.
- Reading the next step from the card while the current one is on the wire
  (read-ahead). Not measured.
- A larger step size needs a rebuilt framework library.
- The remaining gap for writes is in the USB device driver (how fast it
  takes packets from the host), not in this code.
- Hubs between the board and the PC cost about 14% once the firmware is no
  longer the limit.

## Files touched

| File | Change |
|---|---|
| `src/ZuluSCSI_usb_handoff.{h,cpp}` | New. State, take/give/revoke, USB callback backends, write buffer, serial command parser, image list and image change. |
| `src/ZuluSCSI.cpp` | Start the handoff after images are opened; poll at bus free; note commands in progress; revoke on card removal. |
| `src/ZuluSCSI_disk.{h,cpp}` | `usb_hold` flag; guard in `scsiDiskCloseTray()`; revoke hooks; `scsiDiskRefuseMediaAccess()`. |
| `lib/SCSI2SD/src/firmware/scsi.c`, `disk.h` | Call `scsiDiskRefuseMediaAccess()` before the device command handlers. |
| `src/ZuluSCSI_settings.cpp`, `zuluscsi.ini` | `USBMediaHandoff` setting. |
| `lib/ZuluSCSI_platform_RP2MCU/ZuluSCSI_platform_msc.cpp` | Register storage at boot without blocking; route callbacks to the handoff. |
| `lib/ZuluSCSI_platform_RP2MCU/sd_card_sdio.cpp` | Bus guard and stream callback suspend. |
| `lib/ZuluSCSI_platform_RP2MCU/ZuluSCSI_platform.{h,cpp}` | Feature define, hook declarations, serial input routing. |

## Known limitations

- RP2040 PIO SDIO driver only. RP2350 (`SDIO_RP2350` library), SPI SD and GD32
  are not covered; the feature is compiled out there.
- The LUN list is fixed at boot. An image that becomes eligible later needs a
  restart.
- Registering the storage interface at boot reconnects USB once, which adds
  about half a second to start-up when a PC is attached.
- A host that locked the tray (PREVENT MEDIUM REMOVAL) is not asked; `@take`
  removes the media regardless.
- `@take` during a mounted, in-use disk on the SCSI host is the same as
  pulling a Zip disk out. The host should not be loading or saving.
- A host that cannot take CHECK CONDITION as the answer to a read hangs the
  bus when a read is refused, until the watchdog resets it after 14 s. The
  classic Ensoniq EPS is such a host. It only sends a read without checking
  readiness first when it boots or is in the middle of an operation, so the
  media must not be taken then. The wait in `@take` is meant to keep a take
  out of an operation; it does not help while the host boots, or when the
  host is switched on with the media already taken.
- USB is full-speed (12 Mbit/s), so about 1 MB/s is the ceiling. Measured:
  about 755 kB/s reading and 660 kB/s writing. See "Transfer speed" above.
- The handoff module is also linked into the bootloader image, because the
  USB storage callbacks reference it. It adds about 8 kB there; the bootloader
  is 125,088 bytes of its 131,072 byte limit. If that headroom is needed, the
  module has to be kept out of the bootloader link.
- The write buffer takes 16 kB of RAM whether the feature is enabled or not
  (static RAM use 205,296 of 270,336 bytes on `ZuluSCSI_RP2040` with the
  build of 2026-12-04).
- `@images` reports through the log, whose buffer holds 16 kB. A folder
  with so many images that their lines do not fit loses some of them; the
  `count` in the reply tells.
- `@load` leaves the drive without an image when the new image cannot be
  opened, because the old one is closed first.
- Up to 16 kB of written data is only in RAM for up to 20 ms. It is lost if
  the board loses power in that time.

## Test plan

Bench (USB only, no SCSI host needed):

1. Boot with handoff enabled. Serial port and an empty removable drive appear.
2. `@status` lists the LUN with `owner=scsi`.
3. `@take`: drive reports media and the right capacity.
4. Read the whole image over USB and compare with the file on the card.
5. Write a pattern to a few sectors, read back, `@give`, `@take`, read again.
6. Eject on the PC: `@EVENT give` appears.
7. Pull the SD card while USB owns the media: `@EVENT revoke`, no crash.

With the sampler:

8. Boot the sampler from the Zip image; normal use while `owner=scsi`.
9. `@take` while idle: sampler reports no disk.
10. Edit the image, `@give`: sampler sees the changed content (note whether
    the storage device must be re-selected).
11. Copy large data over USB to a second image while the sampler loads from
    the first: no load errors.

## Building and flashing

PlatformIO, from the repository root:

```
pio run -e ZuluSCSI_RP2040
```

The image is `.pio/build/ZuluSCSI_RP2040/firmware.uf2`. Put the board into
its UF2 bootloader (serial console `u` then `y`, or hold BOOTSEL while
plugging in) and copy the file to the drive that appears.

Alternatively, update from the SD card: copy
`.pio/build/ZuluSCSI_RP2040/firmware.bin` to the card's root under a name
that starts with `ZuluSCSI_RP2040` and ends with `.bin`. The board's
bootloader installs it at the next power-on. This replaces the main firmware
only; the bootloader already on the board stays.

The build that was tested is kept in [firmware/](firmware/README.md), with
checksums.

## Test card

`tools/test_image.py create <path>` writes a 100 MB Zip image in which every
sector holds its own number, and `verify` checks a file or a raw USB drive
against that pattern. It is not an Ensoniq disk.

## Test status

2026-11-27:

- Test SD card prepared (32 GB FAT32): `zuluscsi.ini` with
  `USBMediaHandoff = 1` and, at that time, `EnableUnitAttention = 1`,
  `ZP0_handoff_test.img` (SCSI ID 0, one contiguous extent, pattern
  verified on the card) and the prototype firmware as an SD update file.
  The board it belongs to ran stock firmware 23.09.06 before.

- Builds without errors or new warnings for `ZuluSCSI_RP2040`
  (flash 442,208 bytes, RAM 187,416 bytes). The handoff functions are present
  in the linked firmware.
- `ZuluSCSI_Pico_2` (RP2350, feature compiled out) still builds, and contains
  none of the handoff code.
- GD32 builds, tried on 2026-11-28: `ZuluSCSIv1_0` and `ZuluSCSIv1_0_mini`
  build (feature compiled out). Until then they did not compile, because
  `ZuluSCSI_disk.cpp` included the handoff header inside an RP2-only block.
  `ZuluSCSIv1_1_plus` does not link, with or without this branch: its
  bootloader is 776 bytes over the 32 kB limit on `main` at `24f1578`
  (792 bytes with the branch). No GD32 build was run on hardware.
- Installed on a ZuluSCSI Mini RP2040 through the SD card update (from stock
  23.09.06, keeping that bootloader). It boots, reports USB ID 2E8A:10D7
  "ZuluSCSI RP2040" with a serial port and one storage drive.
- Bench tests on Windows 11, USB only, no SCSI host attached. Passed:
  - Test plan 1 to 3: drive appears empty; `@status` shows `owner=scsi`;
    `@take` makes the media appear with 512 byte sectors.
  - Test plan 4: the whole image (196,608 sectors) read over USB matches the
    pattern, twice, at about 650 kB/s. The second pass was done after all the
    other steps, so nothing wrote to the image during the session.
  - `@give` makes the drive report no media; a read in that state is refused.
  - `@status` answered in about 0.3 s while a USB read was running.
  - Test plan 6: "Eject" in Windows produced `@EVENT give id=0
    source=usb-eject` and the media went back to the SCSI side.
  - No `io-error` or `revoke` events in the log.
  - Test plan 5 (write): 2,068 sectors in five runs (first sector, 16
    sectors, across sector 65536, 1 MB, last sector) written over USB at about
    540 kB/s with `tools/test_image.py mark`. After `@give` and `@take` a full
    read showed the marker data in exactly those sectors and every other
    sector unchanged. `unmark` then restored the pattern, and another full
    read after a give/take cycle matched the original image.
- Windows notes: the raw volume `\\.\F:` (drive letter of the USB disk) can be
  read and written without administrator rights while it holds no file system
  Windows recognises; `\\.\PhysicalDriveN` needs them.
- The write test was checked by reading back over USB only. The image file
  was not compared independently in a card reader afterwards.
- Not tested yet: pulling the SD card (7),
  everything with a SCSI host (8 to 11), fragmented images, more than one
  LUN, other operating systems.

2026-11-28, firmware with `platform_msc_handoff_task()`:

- Installed through the USB bootloader (`u`, `y` on the serial console, then
  the `.uf2`). This also replaced the 2023 bootloader with the one from this
  build. The board boots and reports `git:a0a0d24-dirty`, built 00:58.
- `@status`, `@take`, `@give` work as before.
- Whole image read over USB matches the pattern, at 751 kB/s.
- Read speed figures are in "Transfer speed" above.
- `@status` answered in about 0.3 s while a USB read was running.
- No `io-error` or `revoke` events in the log.
- Write test repeated (same 2,068 sectors as test plan 5): markers verified
  by a full read after a give/take cycle, pattern restored and verified by
  another full read. Write speed 538 kB/s with the serial port closed and
  505 kB/s with it open (two-second samples), so unchanged from the first
  build: the faster servicing does not help writes.
- "Eject" in Windows again produced `@EVENT give id=0 source=usb-eject`.

2026-11-28, firmware with the write buffer (built 01:30):

- Installed through the USB bootloader. Boots, `@status`, `@take`, `@give`
  work as before.
- Write test: markers written, part of them read back at once (the read has
  to see buffered data), markers written again and `@give` sent right away
  (the give has to flush); a full read after `@take` showed the markers in
  exactly the right sectors and everything else unchanged.
- Pattern restored and the drive ejected from Windows right away (the eject
  has to flush); a full read after `@take` matched the original image.
- 8 MB written twice at 659 and 667 kB/s; the written regions verified after
  a give/take cycle. Full read at 754 kB/s.
- `@status` answered in about 0.3 s while a USB write was running.
- No `io-error`, `write-failed`, `write-lost` or `revoke` events.
- Not exercised: the write failure paths, since no card write failed.

2026-11-28, firmware with `scsiDiskRefuseMediaAccess()` (built 02:12):

- The refusal of SCSI media commands while USB has the media **has not been
  tested**: it needs a SCSI host. Checked by reading the code only. This is
  the first thing to verify with the sampler: with the media taken, a load
  and a save on the sampler must both fail without touching the image.
- USB side re-checked after the change: 4 MB written at 664 kB/s, `@give`
  and `@take`, whole image read back correct at 754 kB/s, eject from Windows
  gives the media back. No error events.

2026-11-28, the same firmware with a classic Ensoniq EPS (SCSI ID 0 as a
Zip drive holding a 96 MiB Ensoniq disk, a fixed disk on ID 1; modified OS
based on 2.49; done by the session that develops the PC tool, reports and
logs in [06-field-reports.md](06-field-reports.md)):

- Test plan 8: the EPS boots from the image and loads and saves, with
  `EnableUnitAttention = 0`. Also boots with the stock OS 2.49.
- Test plan 9: with the media taken, a load and a directory read stop at
  TEST UNIT READY (NOT READY, medium not present), the EPS shows `DISK DRIVE
  NOT READY` and no read reaches the board. So the refusal added in the
  02:12 build was exercised for READ(10) only in the two cases below.
- Test plan 10: a change written from the PC is there after `@give` and a
  directory re-read; ten rounds in a row without an error. A save from the
  sampler is visible on the PC after the next `@take`.
- Eject from Windows gives the media back to the EPS.
- **The EPS cannot take CHECK CONDITION as the answer to a READ(10).** It
  does not take the status byte, and the board waits in the status phase
  until `WATCHDOG TIMEOUT, attempting bus reset` 14 s later. Seen three
  times:
  - at boot with `EnableUnitAttention = 1`, on the power-on unit attention.
    This is stock behaviour and has nothing to do with the handoff;
  - when the EPS is switched on while USB has the media (its first disk
    command is a READ(10), refused by `scsiDiskRefuseMediaAccess()`). The
    EPS does not try again after `@give`;
  - when `@take` comes during a load. The EPS gives up after 5.6 s and
    works again after `@give`.
- Whole image over USB: written in 160 s (630 kB/s), read in 124 s
  (810 kB/s). `@take` to media visible on Windows: 0.44 to 0.77 s.
- No `@ERR` and no `@EVENT` other than the eject.
- Not tested: a save while the media is taken, `@take` during a save, take
  and give with the stock OS, test plan 11, other sampler models. The image
  was not checksummed around the refusal test.

2026-11-28, firmware in which `@take` waits for the SCSI host to pause
(built 14:52):

- Builds for `ZuluSCSI_RP2040` (flash 443,920 bytes, static RAM 203,980
  bytes) and for `ZuluSCSI_Pico_2`, where the feature is compiled out.
- Installed through the USB bootloader. Reports
  `2026-11-28T14:52:00 git:b785dc2-dirty`.
- USB only, no SCSI command arriving during the check: `@status`, `@take`,
  `@give` and their repeats answer as before. Three rounds of take, read
  the first 8 MiB twice, give: same checksum every time, 811 kB/s. `@take`
  answered in 0.05 to 0.08 s, `@give` in 0.33 s.
- The wait itself and `reason=scsi-busy` were not exercised in this check;
  see the next entry.

2026-11-28, the same build with the classic EPS (third report in
[06-field-reports.md](06-field-reports.md), logs
`reports/2026-11-28-eps-fw1452-*.log`). The `FW Version` line was not seen
in that session; the board's uptime and its behaviour identify the build.

- Boot, load and save as before (a save is 509 WRITE(10) commands in
  15 s). No watchdog, refusal, `@ERR` or `@EVENT` line.
- `@take` 0.7 s into a 1.0 s load: the load completes, `@OK take` at board
  time 1,409,959 ms, exactly 500 ms after the bus went free at 1,409,459.
- `@take` right after a load: 0.52 s. After a minute idle: 0.02 s. With the
  media already taken: 0.03 s.
- `@take` during four loads sent back to back (10.7 s): `@ERR take id=0
  reason=scsi-busy` after 5.03 s, all loads complete. The bus was free for
  at most 472 ms between them.
- `@take` 1 s into a save: `scsi-busy` after 5.02 s while the EPS was
  writing. The save completed; the file system check of the whole disk
  passes and the saved file has its size.
- Save on the sampler while the media is taken: 5 TEST UNIT READY and 5
  REQUEST SENSE reach the board, no read, no write; `DISK DRIVE NOT READY`.
  SHA-256 of all 196,608 sectors equal before and after.
- The idle EPS sends no command to the drive (240 s watched).
- Not tested: a take during the EPS's boot, the stock OS with this build,
  other sampler models.

2026-11-28, firmware that reports the SCSI transfer rate (built 16:09):

- Builds for `ZuluSCSI_RP2040` (flash 444,376 bytes, static RAM 204,408
  bytes) and for `ZuluSCSI_Pico_2`, where the feature is compiled out.
- Installed through the USB bootloader. Reports
  `2026-11-28T16:09:48 git:8318f92-dirty`.
- USB only: `@status` shows `scsi_rd_kbs=0 scsi_wr_kbs=0` after the start.
  Three rounds of take, read the first 8 MiB twice, give: same checksum
  every time, 811 kB/s; the USB reads leave the two values at 0.
- With the classic EPS (fourth report in
  [06-field-reports.md](06-field-reports.md), logs
  `reports/2026-11-28-eps-fw1609-*.log`), the reported value against the
  figure worked out from the Debug log of the same operation:
  - after the EPS's boot: read 92 against 93 kB/s;
  - after a load: read 584 against 585 kB/s (14 reads, 265,728 bytes in
    454 ms; 275 kB/s over the operation's 966 ms);
  - after a save: read 207 against 198, write 126 against 122 kB/s (527
    reads and 509 writes, almost all of one sector).
  The log's figures include the Debug output and the status phase, which
  the firmware does not count; that explains why they are the lower ones.
- The values stay unchanged across `@take` and `@give`. No watchdog,
  refusal or error line.
- Not tested: an operation longer than a few seconds, a bank load, other
  sampler models, more than one drive.

2026-11-28, firmware with the take wait's times as settings (built 17:08):

- Builds for `ZuluSCSI_RP2040` (flash 444,984 bytes, static RAM 204,408
  bytes) and for `ZuluSCSI_Pico_2`, where the feature is compiled out.
- Installed through the USB bootloader. Reports
  `2026-11-28T17:08:56 git:43b6514-dirty`.
- USB only, with neither setting in the card's `zuluscsi.ini`: `@status`
  ends with `@OK status luns=1 take_quiet_ms=500 take_timeout_ms=5000`.
  Three rounds of take, read the first 8 MiB twice, give: same checksum
  every time, 811 kB/s; `@OK take` after 0.05 s, `@OK give` after 0.3 s.
- The card's `zuluscsi.ini` was then changed over USB, without taking the
  card out: `s` and `y` on the serial console restart the board as a card
  reader, the card appears as a drive, and ejecting that drive lets the
  board start normally with the new settings. The handoff starts as usual
  after that. The EPS was attached and idle; SCSI emulation does not run
  while the board is a card reader.
- `USBMediaHandoffQuietTime = 70000` and `USBMediaHandoffTakeTimeout = -1`:
  each gives a log line (`... is outside 0 to 60000 ms, using 500`), and
  `@status` shows the defaults.
- `USBMediaHandoffQuietTime = 2000` and `USBMediaHandoffTakeTimeout =
  10000`: the start-up log says `a take waits for 2000 ms without SCSI
  commands to the drive, for at most 10000 ms`, and `@status` ends with
  `take_quiet_ms=2000 take_timeout_ms=10000`. Three rounds of take, read,
  give as above, same checksum; `@OK take` after 0.05 s with a silent host.
- With the classic EPS and 2000 / 10000 ms (fifth EPS report in
  [06-field-reports.md](06-field-reports.md), logs
  `reports/2026-11-28-eps-fw1708-*.log`):
  - The EPS carried on after the board's three restarts (the flash and
    two card reader cycles) with nothing done on its side; a load works.
  - Take 0.5 s into a load: the load completes, `@OK take` 2,000 ms after
    the bus went free.
  - Take 0.5 s into a save of 14 s: `scsi-busy` after 10.1 s, the save
    completes.
  - Take 9 s into such a save: the save completes, `@OK take` 2,002 ms
    after its last command, 6.4 s after the `@take`. The file system
    check passes and the saved file is as after an undisturbed save. This
    is the first take that waited out a save.
  - Loads sent back to back, with pauses of 0.31 to 0.48 s between them:
    after five loads `@OK take` 2,000 ms after the last one; with ten,
    `scsi-busy` after 10.0 s and all loads complete.
  - No watchdog, refusal or event line.
- Not tested: a quiet time of 0; other values with a SCSI host; the EPS's
  boot with this build.

2026-12-04, firmware with `@images` and `@load` (commit `356fbda`, built
19:12):

- Builds for `ZuluSCSI_RP2040` (flash 447,016 bytes, static RAM 205,296
  bytes, bootloader image 125,088 of 131,072 bytes) and for
  `ZuluSCSI_Pico_2`, where the feature is compiled out.
- Installed through the USB bootloader. Reports
  `2026-12-04T19:12:35 git:356fbda`.
- Card: `RE0_asr_link.img` in the root as before, and a new folder `RE4`
  with two copies that have the read-only attribute,
  `test_classic_bank.img` (4,194,304 bytes) and `Syntaur Supersoniq.img`
  (100,968,448 bytes). The folder was put there through the card reader
  mode; that mode was left with `x` and `y` on the serial console after
  dismounting the volume in Windows.
- The board starts with two LUNs. ID 4 holds `Syntaur Supersoniq.img`, the
  first of the two in the alphabet.
- `@status`: both `@LUN` lines end with `image=<name>`, the second with the
  name that has a space in it.
- `@images 4`: two `@IMG` lines in the card's directory order (the 4 MB
  image first), `ro=1` on both, `current=1` on the mounted one,
  `@OK images id=4 count=2 folder=RE4`. `@images 0`: the one image,
  `folder=/`.
- `@load 4 1`, `@load 4 name=syntaur supersoniq.img` (lower case) and
  `@LOAD 4 2`: `@OK load` with the right number, size and name each time,
  11 ms after the load started for the small image and 28 ms for the large
  one. `@status` and `@images` show the new image afterwards.
- After a load of each image, `@take 4` and a full read over USB: sha256
  equal to that of the source file on the PC, for both images (8,192 and
  197,204 sectors). `@take` answers with the new image's sector count and
  `ro=1`.
- `@load 4 2` while USB has the media of ID 4: `@ERR load id=4
  reason=usb-owns`, and the media stays with USB.
- Error replies as designed: `bad-id` for `@images` without ID, with ID 99
  and with text after the ID; `not-removable` for an ID without a drive;
  `bad-argument` for `@load 0`; `no-such-image` for a number and a name
  that do not exist. A line of 300 characters is answered with
  `unknown-command`.
- The build flashed first (18:28, not kept) had the line length counter in
  one byte while the line buffer had grown to 292; fixed before the commit.
  That is the only difference between the two builds. Most of the checks
  above were run on the first one. On the committed build: the start with
  two LUNs, `@status`, `@images 4`, the 300-character line, `@load 4 1`
  and `@load 4 name=Syntaur Supersoniq.img`. The log of both is
  `reports/2026-12-04-images-load-usb.log`.
- The ASR-10 was attached, switched on and idle throughout, and was not
  exercised. ID 4 did not exist when it started.
- With the ASR-10 (mod OS release 20) afterwards, the same day and build
  (sixth report in [06-field-reports.md](06-field-reports.md); no log
  files came with it):
  - After `@load`, a LOAD from ID 4 over MIDI loads from the new image.
  - `@load` sent 300 ms into a LOAD of 1.4 s from ID 4 waits: `@OK load`
    1,606 ms after it was sent, and the LOAD completes normally.
  - The sampler's next operation after an image change reads the new
    image's directory, with and without a DISK REFRESH from the app,
    because the mod OS's LOAD reads the directory first. A load from the
    sampler's own panel was not tried.
  - A save to ID 4, whose images are read-only, is refused by the sampler
    before any write.
- With two handoff drives, Windows gives each USB disk its own serial
  number: the board's USB serial with the last character replaced by the
  LUN number (`E66234B51F225620` and `...21` for board `...29`). Reported
  by the app session and checked on the PC (seventh report in
  [06-field-reports.md](06-field-reports.md)). `tools/find_device.py`
  found no disk because of it and was corrected; it now prints the LUN
  number of each drive letter.
- The app session also reported, in summary and without logs, that the
  Ensoniq app's own rounds on the ASR-10 passed with this build: `@load`,
  `@take 4` and `@give 4` to read an image's root directory over USB
  (1.2-1.5 s for the whole round, a few kB read), a load from ID 4
  right after, and handovers of ID 0 mixed with those of ID 4. Not
  repeated here.
- Not tested: `scsi-busy` for a load (no operation on these images lasts
  past the timeout); a load from the sampler's panel after an image
  change; whether the ASR-10 finds a newly added ID without a power cycle;
  `load-failed`; CD-ROM drives and bin/cue folders; several images in the
  root; the two commands with no drive taking part in the handoff; the
  change to the serial input (the rest of a line taken in one pass) under
  a stalled main loop.

Update this section as steps are verified.
