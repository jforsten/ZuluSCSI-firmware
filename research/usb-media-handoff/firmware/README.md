# Prototype firmware binaries

Built firmware of the USB media handoff prototype for **ZuluSCSI RP2040**
boards (PlatformIO environment `ZuluSCSI_RP2040`), kept here so the tested
build does not depend on the `.pio` build folder.

| File | Use | SHA-256 |
|---|---|---|
| `ZuluSCSI_RP2040_handoff-prototype.bin` | SD card update | `b35daac5ebb9cc87f4129b56d8c3b39cb186b3e59830481e3d89f25bf19896a6` |
| `ZuluSCSI_RP2040_handoff-prototype.uf2` | USB bootloader (BOOTSEL) | `d9274b1c019767b119e37cbdec27ca95883d19284486f21d613d68570bcb4713` |

- Built 2026-11-28 17:08 from the source in the commit that carries these
  files. The firmware reports itself as
  `2026.11.24-release 2026-11-28T17:08:56 git:43b6514-dirty`, because it was
  built before that commit existed (`43b6514` is the commit before it).
- The `.uf2` is the build installed on the test board. It has been checked
  over USB only, with the default settings, with values out of range and
  with 2000 and 10000 ms; **the wait itself has not been tested with other
  values than the defaults, and this build not with a SCSI host** (see the
  last entry of "Test status" in
  [../02-prototype-design.md](../02-prototype-design.md)). The
  build before it, in commit `43b6514`, is the last one tested with an
  Ensoniq EPS; with the default settings the two should behave alike. The
  `.bin` comes from the same build but was not installed.
- Which build each report in
  [../06-field-reports.md](../06-field-reports.md) used: the first two the
  build of 02:12 (files in commit `25d685e`), the third the build of 14:52
  (files in commit `a7d13f8`), the fourth the build of 16:09 (files in
  commit `43b6514`).
- History of the builds kept here:
  - `a0a0d24`, tested 2026-11-27: first prototype.
  - `a003760`: services the USB stack on every main-loop pass while USB has
    the media. Reads about 16% faster.
  - `48fce31`: buffers USB writes and writes them to the SD card from the
    main loop. Writes about 27% faster.
  - built 02:12, in commit `25d685e`: refuses SCSI commands that need the
    medium while USB has it. **Earlier builds do not**, so they must not be
    used with a SCSI host that might read or write during a handoff.
  - built 14:52, in commit `a7d13f8`: `@take` waits until the SCSI host has
    sent the drive no command for 0.5 s, and answers `@ERR take ...
    reason=scsi-busy` if that does not happen within 5 s. It reports itself
    as `2026-11-28T14:52:00 git:b785dc2-dirty`; that hash is not in the
    repository, go by the build time.
  - built 16:09, in commit `43b6514`: `@status` reports the measured rate
    of the SCSI host's reads and writes (`scsi_rd_kbs`, `scsi_wr_kbs`).
  - this build: the two times of the take wait are the settings
    `USBMediaHandoffQuietTime` and `USBMediaHandoffTakeTimeout`, and
    `@status` reports them (`take_quiet_ms`, `take_timeout_ms`).

## Installing

- **SD card**: copy the `.bin` to the root of the card and power the board
  on. The bootloader installs it. This replaces the main firmware and keeps
  the bootloader already on the board.
- **USB**: hold BOOTSEL while plugging the board in, or send `u` then `y` on
  the serial console of a recent firmware, and copy the `.uf2` to the drive
  that appears. This replaces the bootloader as well.

Not for other boards. To go back, install an official release the same way.
