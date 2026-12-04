# Prototype firmware binaries

Built firmware of the USB media handoff prototype for **ZuluSCSI RP2040**
boards (PlatformIO environment `ZuluSCSI_RP2040`), kept here so the tested
build does not depend on the `.pio` build folder.

| File | Use | SHA-256 |
|---|---|---|
| `ZuluSCSI_RP2040_handoff-prototype.bin` | SD card update | `916513121895301cb1fcedd572945745a33567ea89f723a65f78d3e568ec1480` |
| `ZuluSCSI_RP2040_handoff-prototype.uf2` | USB bootloader (BOOTSEL) | `52e5162afd24901855f6c395212ef3d6219923009f8202976551e0cc372017a9` |

- Built 2026-12-04 19:12 from commit `356fbda`. The firmware reports
  itself as `2026.11.24-release 2026-12-04T19:12:35 git:356fbda`.
- The `.uf2` is the build installed on the test board. It adds the
  commands `@images` and `@load`, which have been checked over USB only
  (see the last entry of "Test status" in
  [../02-prototype-design.md](../02-prototype-design.md)) and, the same
  day, with an Ensoniq ASR-10: image changes with `@load`, loads from both
  drives, and a save refused on a read-only image (sixth report in
  [../06-field-reports.md](../06-field-reports.md)). The app session
  reported that the Ensoniq app's own take and give rounds on the ASR-10
  passed with this build (seventh report, a summary without logs). **The
  sampler tests of [../05-sampler-test.md](../05-sampler-test.md) have not
  been repeated with this build**, and the classic Ensoniq EPS has not
  been used with it. The last build tested that way is the one of
  2026-11-28 17:08, whose files are in commit `1285fee`.
  The `.bin` comes from the same build as the `.uf2` but was not
  installed.
- Which build each report in
  [../06-field-reports.md](../06-field-reports.md) used: the first two the
  build of 02:12 (files in commit `25d685e`), the third the build of 14:52
  (files in commit `a7d13f8`), the fourth the build of 16:09 (files in
  commit `43b6514`), the fifth the build of 17:08 (files in commit
  `1285fee`), the sixth and the seventh this build.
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
  - built 2026-11-28 17:08, in commit `1285fee`: the two times of the take
    wait are the settings `USBMediaHandoffQuietTime` and
    `USBMediaHandoffTakeTimeout`, and `@status` reports them
    (`take_quiet_ms`, `take_timeout_ms`). It reports itself as
    `2026-11-28T17:08:56 git:43b6514-dirty`.
  - this build: `@images <id>` lists the images a removable drive can
    hold and `@load` switches between them; `@status` reports each
    drive's image name.

## Installing

- **SD card**: copy the `.bin` to the root of the card and power the board
  on. The bootloader installs it. This replaces the main firmware and keeps
  the bootloader already on the board.
- **USB**: hold BOOTSEL while plugging the board in, or send `u` then `y` on
  the serial console of a recent firmware, and copy the `.uf2` to the drive
  that appears. This replaces the bootloader as well.

Not for other boards. To go back, install an official release the same way.
