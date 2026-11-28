# Prototype firmware binaries

Built firmware of the USB media handoff prototype for **ZuluSCSI RP2040**
boards (PlatformIO environment `ZuluSCSI_RP2040`), kept here so the tested
build does not depend on the `.pio` build folder.

| File | Use | SHA-256 |
|---|---|---|
| `ZuluSCSI_RP2040_handoff-prototype.bin` | SD card update | `ef3aefad51a02838bb475113d27bfa9b4d6b249c7c4b066467d124face10cf69` |
| `ZuluSCSI_RP2040_handoff-prototype.uf2` | USB bootloader (BOOTSEL) | `9208982d48ebebaecbeee1c75766e69d8efbe560b7efb39a74bc2526e0dda44b` |

- Built 2026-11-28 14:52 from the source in the commit that carries these
  files. The firmware reports itself as
  `2026.11.24-release 2026-11-28T14:52:00 git:b785dc2-dirty`, because it was
  built before that commit existed. `b785dc2` was a local commit that was
  redone before publishing, so that hash is not in the repository; go by
  the build time.
- The `.uf2` is the build installed on the test board. It has been checked
  over USB and with an Ensoniq EPS, including what it adds (see the last
  two entries of "Test status" in
  [../02-prototype-design.md](../02-prototype-design.md)). The `.bin` comes
  from the same build but was not installed.
- The first two reports with the Ensoniq EPS in
  [../06-field-reports.md](../06-field-reports.md) used the build before
  this one (`2026-11-28T02:12:46 git:48fce31-dirty`). Its files are in the
  history of this folder, in commit `25d685e`. The third report used this
  build.
- History of the builds kept here:
  - `a0a0d24`, tested 2026-11-27: first prototype.
  - `a003760`: services the USB stack on every main-loop pass while USB has
    the media. Reads about 16% faster.
  - `48fce31`: buffers USB writes and writes them to the SD card from the
    main loop. Writes about 27% faster.
  - built 02:12, in commit `25d685e`: refuses SCSI commands that need the
    medium while USB has it. **Earlier builds do not**, so they must not be
    used with a SCSI host that might read or write during a handoff.
  - this build: `@take` waits until the SCSI host has sent the drive no
    command for 0.5 s, and answers `@ERR take ... reason=scsi-busy` if that
    does not happen within 5 s.

## Installing

- **SD card**: copy the `.bin` to the root of the card and power the board
  on. The bootloader installs it. This replaces the main firmware and keeps
  the bootloader already on the board.
- **USB**: hold BOOTSEL while plugging the board in, or send `u` then `y` on
  the serial console of a recent firmware, and copy the `.uf2` to the drive
  that appears. This replaces the bootloader as well.

Not for other boards. To go back, install an official release the same way.
