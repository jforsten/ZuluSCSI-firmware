# Prototype firmware binaries

Built firmware of the USB media handoff prototype for ZuluSCSI boards with
an RP2040 or RP2350, kept here so the tested builds do not depend on the
`.pio` build folder. One `.uf2` and one `.bin` per PlatformIO build
environment, all built 2026-12-14 21:53 from commit `48bf3d7` without local
changes. They report themselves as
`2026.11.24-release 2026-12-14T21:5x:xx git:48bf3d7` and end `@status` with
`platform=<environment>`.

| Build environment | Boards | `.uf2` SHA-256 | `.bin` SHA-256 | Run on a board |
|---|---|---|---|---|
| `ZuluSCSI_RP2040` | ZuluSCSI RP2040, Mini RP2040 | `a0fd61cc1a0d4eaa0793f2119be3d7418ea2f2c508144710627be91ded0513a5` | `2368b07afc0af5a7ef2e52f0cd69f76fdfe4e8810d52b73af37e3fd9c4d1f95e` | Mini RP2040: boots, `@status` |
| `ZuluSCSI_Pico` | ZuluSCSI Pico with a Pico (RP2040) | `30c6a8cb3e3e5b3a72eaf9fdcf8bab037ffdd25a9250089acd708db34a844589` | `b756b1307cf88b3198cdf611bb3ac55ac21ecaf9a97d7430793f2bd79811a424` | no |
| `ZuluSCSI_Pico_DaynaPORT` | ZuluSCSI Pico with a Pico W | `464a7c7221c10f202d3b29d6fd4bc97ea51baf5370baec84c5d862fc9280fa6e` | `25706f43e8fe1314f2fc298b4ade39b7ed8ea647131410b4d9db5e43f62c237e` | no |
| `ZuluSCSI_Pico_2` | ZuluSCSI Pico with a Pico 2 (RP2350A) | `ab9618fed5ab0634c5635d0943db44709411ed1ccd125ed48abd27832a83af62` | `929ff103e9f30f584a534cd7088439def556ebcf6b6df5162e23b0d88585de59` | Pico Slim (a Pico 2 W, not a Pico 2): boots, `@status`, USB handoff tests pass; console `s` does not work, see below |
| `ZuluSCSI_Pico_2_DaynaPORT` | ZuluSCSI Pico with a Pico 2 W, such as the Pico Slim | `3c93449142193b0e6f40a0ccd6bd86ecede6620463457ac376e91f0310249a47` | `b1c9c0ba55ba6a6f81ddb0352dbe5647042b7d9083bd84c13447381b78b4dab1` | Pico Slim: boots, `@status`; installed from the SD card as well |

File names: `<build environment>_handoff-prototype.uf2` and `.bin`.

- The handoff code is the same as in the builds tested with an Ensoniq
  ASR-10 on 2026-12-14 (field reports of that date in
  [../06-field-reports.md](../06-field-reports.md)): the Pico Slim with
  `b82f919`, the Mini with `aad6748`. This build only adds the `platform=`
  field. The two boards were started with it and answered `@status`; the
  sampler tests were not repeated.
- `ZuluSCSI_Pico_2` ran on the Pico Slim on 2026-12-15. The Slim is a
  Pico 2 W, so this is not a test on a plain Pico 2. Over USB only, no SCSI
  host, on the pattern image at ID 4: `test_image.py verify` 0 wrong
  (117 s), `rewrite` of all 196,608 sectors 671 kB/s, `mark`, give, take,
  `verify --marked` 0 wrong, `unmark`, give, take, `verify` 0 wrong. The
  same figures as the Slim's own build on 2026-12-14.
- **`ZuluSCSI_Pico_2` on a Pico 2 W: the console's `s` (SD card as USB
  drive) only restarts the board.** That build reads GPIO 24 to see whether
  USB power is present (`platform_sense_msc()`). On a W board that pin
  belongs to the wireless chip and reads low, so the board decides no
  computer is attached and starts normally. `EnableUSBMassStorage` would
  fail the same way. On a W board use the DaynaPORT build, which asks the
  wireless chip instead. By the same code, `ZuluSCSI_Pico` on a Pico W
  should behave the same; not tried.
- `ZuluSCSI_Pico` and `ZuluSCSI_Pico_DaynaPORT` have not run on any board.
  They build, and the handoff is compiled into them.
- SD card install, 2026-12-15 on the Pico Slim: the
  `ZuluSCSI_Pico_2_DaynaPORT` build, running, with its own `.bin` copied to
  the card, restarted; the file was gone afterwards and no `.bad` file was
  left, which is what the bootloader does after a successful install. The
  bootloader's own lines are not in the serial log or `zululog.txt`.
- Not here: `ZuluSCSI_BS2` (has the handoff, not asked for), `ZuluSCSI_Wide`
  (has it, no board to try), `ZuluSCSI_Blaster` (the handoff is left out:
  about 13 kB short of RAM), the GD32 boards (no handoff).
- The classic Ensoniq EPS has not been used with any build since
  2026-11-28 17:08 (files in commit `1285fee`).
- Which build each report in
  [../06-field-reports.md](../06-field-reports.md) used: the first two the
  build of 02:12 (files in commit `25d685e`), the third the build of 14:52
  (files in commit `a7d13f8`), the fourth the build of 16:09 (files in
  commit `43b6514`), the fifth the build of 17:08 (files in commit
  `1285fee`), the sixth and the seventh the build of 2026-12-04 19:12
  (files in commit `3357cc7`). The reports of 2026-12-14 name their
  builds; the one on the Mini RP2040 used `aad6748` (files in commit
  `f5ad697`).

History of the RP2040 builds kept here:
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
  - built 2026-12-14 20:41 from `aad6748`, in commit `f5ad697`: the setting
    `USBMediaHandoffHoldTimeout` (a command that needs the media waits for
    a give instead of being refused, with `@EVENT scsi-wait`),
    `hold_timeout_ms` in `@status`, and the serial port keeps reading
    commands after a USB bus reset. Tested on the Mini with an ASR-10.
  - this build: `@status` ends with `platform=<build environment>`. From
    here on the folder holds builds for five environments, not only the
    RP2040.

## Installing

- **USB**: send `u` then `y` on the serial console (all builds here, and
  recent official firmware), or hold BOOTSEL while plugging the board in,
  and copy the `.uf2` to the drive that appears. Its `INFO_UF2.TXT` says
  `Board-ID: RPI-RP2` on an RP2040 and `Board-ID: RP2350` on an RP2350.
  This replaces the bootloader as well.
- **SD card**: copy the `.bin` to the root of the card and power the board
  on. The bootloader installs it and keeps itself. It accepts a file whose
  name starts with its own build environment and ends in `.bin`, without
  regard to case. **That is a prefix match, and the first match wins**: a
  board running `ZuluSCSI_Pico` also accepts
  `ZuluSCSI_Pico_DaynaPORT_….bin` and `ZuluSCSI_Pico_2_….bin` (RP2350
  firmware), and `ZuluSCSI_Pico_2` accepts `ZuluSCSI_Pico_2_DaynaPORT_….bin`.
  Put exactly one firmware file on the card and remove any other
  `ZuluSCSI*.bin` first.

Pick the build for the board, not the chip alone: the build environment is
in the `platform=` field of `@status`, in the USB product string (the board
file's name, for example `ZuluSCSI Pico 2 DaynaPORT`), or in the line
`Platform: …` at the top of the board's log. To go back, install an
official release the same way.
