# Prototype firmware binaries

Built firmware of the USB media handoff prototype for **ZuluSCSI RP2040**
boards (PlatformIO environment `ZuluSCSI_RP2040`), kept here so the tested
build does not depend on the `.pio` build folder.

| File | Use | SHA-256 |
|---|---|---|
| `ZuluSCSI_RP2040_handoff-prototype.bin` | SD card update | `f68f45fdacb774e9ac7f7fee1e74292764f2e953517246788f1730ed02f2ee86` |
| `ZuluSCSI_RP2040_handoff-prototype.uf2` | USB bootloader (BOOTSEL) | `43b040bb66bbe2a8792b35755404414b95f88dfe818827841e7e95f8a839b93e` |

- Built 2026-12-14 20:41 from commit `aad6748`, without local changes. The
  firmware reports itself as
  `2026.11.24-release 2026-12-14T20:41:11 git:aad6748`.
- The `.uf2` is the build installed on the test board, a ZuluSCSI Mini
  RP2040. Tested the same day with an Ensoniq ASR-10 (field report
  "Mini RP2040 with the current build" in
  [../06-field-reports.md](../06-field-reports.md)): the boot, a sampler
  switched on while USB has the media with `USBMediaHandoffHoldTimeout`,
  and the Ensoniq app's link, boot and hold tests. The `.bin` comes from
  the same build but was not installed.
- The classic Ensoniq EPS has not been used with it. The last build tested
  with the EPS is the one of 2026-11-28 17:08, whose files are in commit
  `1285fee`.
- RP2350 boards need their own build (`ZuluSCSI_Pico_2_DaynaPORT` for the
  Pico Slim tested on 2026-12-14); it is not kept here. Build it from the
  same commit.
- Which build each report in
  [../06-field-reports.md](../06-field-reports.md) used: the first two the
  build of 02:12 (files in commit `25d685e`), the third the build of 14:52
  (files in commit `a7d13f8`), the fourth the build of 16:09 (files in
  commit `43b6514`), the fifth the build of 17:08 (files in commit
  `1285fee`), the sixth and the seventh the build of 2026-12-04 19:12
  (files in commit `3357cc7`). The reports of 2026-12-14 name
  their builds; the one on the Mini RP2040 used this build.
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
  - built 2026-12-04 19:12, in commit `3357cc7`: `@images <id>` lists the
    images a removable drive can hold and `@load` switches between them;
    `@status` reports each drive's image name.
  - this build: the setting `USBMediaHandoffHoldTimeout` (a command that
    needs the media waits for a give instead of being refused, with
    `@EVENT scsi-wait`), `hold_timeout_ms` in `@status`, and the serial
    port keeps reading commands after a USB bus reset.

## Installing

- **SD card**: copy the `.bin` to the root of the card and power the board
  on. The bootloader installs it. This replaces the main firmware and keeps
  the bootloader already on the board.
- **USB**: hold BOOTSEL while plugging the board in, or send `u` then `y` on
  the serial console of a recent firmware, and copy the `.uf2` to the drive
  that appears. This replaces the bootloader as well.

Not for other boards. To go back, install an official release the same way.
