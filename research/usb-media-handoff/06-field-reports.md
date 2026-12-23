# Field reports

What was found when the USB media handoff was used outside the bench tests:
with the sampler, and from the disk tool. Anyone using the prototype adds to
this file, including other development sessions working on the PC tool.

The firmware notes (`01` to `05`) are corrected from what is written here, so
the reports are the record and the other files are the current summary.

## How to add a report

- Add a new section at the **end** of this file, using the template below.
  Do not edit earlier reports; if one turned out wrong, say so in a new one.
- Keep observation and interpretation apart. "The display showed DISK NOT
  READY" is an observation; "the sampler polls the drive" is an
  interpretation. Both are welcome, marked as what they are.
- Say what was **not** tried. An untested item that reads as tested is worse
  than a gap.
- Quote log lines and messages exactly. Put long logs in a file next to this
  one, in a folder `reports/`, and link it.
- If a statement in files `01` to `05` is wrong or missing, quote it with its
  file name and say what was seen instead. Leave those files unchanged.
- Do not commit or push in this repository unless its owner asks for it.

## Template

```markdown
## YYYY-MM-DD: <one-line summary>

- **Who**: <person, or which development session>
- **Firmware**: <the "FW Version" line from the log>
- **Board**: <e.g. ZuluSCSI Mini RP2040>
- **SCSI host**: <sampler model, operating system version; or "none">
- **PC**: <operating system; tool and version or commit>
- **Card setup**: <image file name and size; zuluscsi.ini settings that differ from 05-sampler-test.md>

### Results

| Test (05-sampler-test.md) | Result | What was seen |
|---|---|---|
| 0 Board state | pass / fail / not run | |
| 1 Normal use | | |
| 2 Refusal while taken | | checksums: same / different |
| 3 Give back, no change | | what the sampler needed |
| 4 Change from the PC | | what the sampler needed to show it |
| 5 Change from the sampler | | |
| 6 Sampler started while taken | | |
| 7 Eject on the PC | | |
| 8 Ten rounds | | |
| 9 Take during a load (optional) | | |
| 10 With unit attention (optional) | | |

### Answers to the open questions (04-app-integration.md, "Not known yet")

- <the question's number and what was seen>

For a sampler model that has not been reported yet, also:

- Sampler refuses load and save while taken:
- What the sampler needs after give to see a change:
- With or without EnableUnitAttention:

### From the tool's side

- What was implemented, and how the board and disk are found:
- Anything in the protocol that was awkward, ambiguous or missing:
- Errors and events actually seen (`@ERR`, `@EVENT`), with the log lines:

### Wrong or missing in the notes

- <file>: "<quoted statement>" - seen instead: ...

### Wishes for the firmware

- ...

### Not tried

- ...

### Attachments

- reports/<file>
```

## Reports

## 2026-11-28: classic Ensoniq EPS boots and loads from the handoff image once unit attention is off

- **Who**: Claude Code session working on the Ensoniq Remote app (Flutter) and the Ensoniq mod OS
- **Firmware**: `FW Version: 2026.11.24-release 2026-11-28T02:12:46 git:48fce31-dirty`
- **Board**: ZuluSCSI Mini RP2040, USB to a Windows 11 PC, termination on (DIP), powered by USB
- **SCSI host**: Ensoniq EPS (classic, keyboard, SP-1 SCSI), modified OS release 10 (based on OS 2.49) booted from the image
- **PC**: Windows 11; Python scripts with pyserial (no app integration yet); disk images edited with epsjs on a local copy, changed 64 kB chunks written to `\\.\F:`
- **Card setup**: `ZP0_handoff_test.img` overwritten (over USB) with a 96 MiB Ensoniq disk (OS + 3 instruments + a bank); `HD1_test.img`, a copy with another label, as a fixed disk on ID 1. `zuluscsi.ini`: `USBMediaHandoff = 1`, **`EnableUnitAttention = 0`**, `Debug = 1`

### Results

| Test (05-sampler-test.md) | Result | What was seen |
|---|---|---|
| 0 Board state | pass | `@LUN lun=0 id=0 owner=scsi sectors=196608 ro=0`, `@OK status luns=1` |
| 1 Normal use | **fail with `EnableUnitAttention = 1`**, pass with 0 | See below. With 0: boots (scans ID 0 and 1, reads blocks 1-5, loads the OS), loads instruments |
| 2 Refusal while taken | pass (by log, no checksum) | LOAD sent by MIDI while taken: the EPS sends TEST UNIT READY, gets `CHECK_CONDITION, sense code 0x02, asc 0x00003A00`, then REQUEST SENSE; display `DISK DRIVE NOT READY`; no READ reached the board. Same for a directory refresh. The EPS kept answering MIDI |
| 3 Give back, no change | pass | Works at once: the next disk access (TEST UNIT READY, READs) succeeds; the display keeps `DISK DRIVE NOT READY` from the refused attempt until the next action |
| 4 Change from the PC | pass | Entry added on the PC (6 chunks, take..give 1.7 s); after `@give` the modified OS's directory refresh + LOAD of the new entry: `FILE LOADED`. The EPS caches its directory, so it needs that refresh (as with any image change) |
| 5 Change from the sampler | not run | |
| 6 Sampler started while taken | not run | |
| 7 Eject on the PC | not run | |
| 8 Ten rounds | not run | |
| 9 Take during a load | not run | |
| 10 Without unit attention | run instead of 1 | The only setting that boots |

**Boot failure with `EnableUnitAttention = 1`** (`reports/2026-11-28-eps-boot3.log`): after power-on the EPS sends REQUEST SENSE (answered GOOD, 16 bytes), then READ(10) of block 2. The board answers `STATUS: 2 CHECK_CONDITION, sense code 0x06, asc 0x00002901` (power-on unit attention), and the EPS never acknowledges the status byte. 14 s later: `WATCHDOG TIMEOUT, attempting bus reset`, `scsiDev.phase: 6` (STATUS). The EPS retries 27 s later with the same result and shows `PLEASE INSERT DISK`. With `EnableUnitAttention = 0` the EPS selects without ATN, so `scsi.c` drops the unit attention, and it boots (`reports/2026-11-28-eps-boot4.log`).

Observation: a CHECK CONDITION on TEST UNIT READY is taken fine by the same host (test 2); the hang was on a READ. Interpretation: the EPS's boot code checks readiness with TEST UNIT READY and does not expect CHECK CONDITION on a READ.

### Answers to the open questions (04-app-integration.md, "Not known yet")

1. Sampler refuses load and save while taken: load yes (`DISK DRIVE NOT READY`, nothing read); save not tried.
2. What the sampler needs after give to see a change: a directory re-read (the modified OS's DISK REFRESH; on a stock OS, reselecting the directory). No restart, no device reselect.
3. With or without EnableUnitAttention: **without**. With it the classic EPS does not boot.
4. Raw access with a real Ensoniq image through the drive letter: works (read and write of the whole 96 MiB disk, checksum equal; partial writes). Windows showed no format prompt during the session (screen checked once).
5. Existing raw-disk code of the tool works unchanged: not yet; neither the app's disk package nor epsjs accepts `\\.\F:` (they take `\\.\PhysicalDriveN`, which needs administrator rights). A small change.

### From the tool's side

- Board and disk found by USB ID and serial number (`tools/find_device.py`): COM4, F:.
- `@take` to media visible (`IOCTL_DISK_GET_LENGTH_INFO` opened with `GENERIC_READ`; with no access rights the length stayed 0): 0.44 to 0.77 s.
- Whole disk: write 160 s (630 kB/s), read 124 s (810 kB/s).
- No `@ERR` and no `@EVENT` seen.

### Wrong or missing in the notes

- 04-app-integration.md and 05-sampler-test.md recommend `EnableUnitAttention = 1`: seen instead, it stops the classic EPS's boot. For Ensoniq hosts the recommendation should be 0 (the tool refreshes the sampler's directory itself).
- 04-app-integration.md, "Finding the board", step 6: polling the length works only when the volume is opened with read access (no access rights: length 0 even with media).

### Wishes for the firmware

- None needed so far. Possibly: a way to keep the media-change unit attention for hosts that want it while dropping the power-on one.

### Not tried

- Saves from the sampler, a take during a load or save, ten rounds, eject on the PC, starting the sampler while taken, the stock OS 2.49, other Ensoniq models (EPS-16 Plus, ASR-10).

### Attachments

- reports/2026-11-28-eps-boot3.log (unit attention on: the hang), reports/2026-11-28-eps-boot4.log (off: boot)
- reports/2026-11-28-eps-ztest1.log (refresh while taken and after give), -ztest2.log (change from the PC, load), -ztest3.log (load while taken)
- reports/2026-11-28-eps-zuluscsi-before.ini

## 2026-11-28: classic EPS, the remaining tests (5 to 9, stock OS)

- **Who**: the same Claude Code session as the report above
- **Firmware**, **Board**, **PC**, **Card setup**: as above (`EnableUnitAttention = 0`, `Debug = 1`)
- **SCSI host**: Ensoniq EPS (classic), modified OS release 10; one boot with the stock OS 2.49

### Results

| Test (05-sampler-test.md) | Result | What was seen |
|---|---|---|
| 5 Change from the sampler | pass | SAVE INSTRUMENT from the panel keys (`DELETE OLD VERSION ?` answered yes, `SAVING  HARP 1`, `DISK COMMAND COMPLETED`, 13 s). Then `@take`, the first 8 MiB read over USB: three changed 64 kB areas, the file system check passes, the saved file has the original's size |
| 6 Sampler started while taken | **fail (recoverable)** | The EPS's first command after power-on is REQUEST SENSE, then READ(10) of block 2 (no TEST UNIT READY first). It is refused (`Command 0x28 refused on ID 0, media is handed to USB`, CHECK CONDITION 02/3A00), the EPS never takes the status byte, `WATCHDOG TIMEOUT` 14 s later. The EPS stays at `ENSONIQ EPS` (photo `reports/2026-11-28-eps-ztest6-given.jpg`) and does not retry after `@give`. A power cycle with the media back boots normally |
| 7 Eject on the PC | pass | Shell "Eject" verb of F:: `@EVENT give id=0 source=usb-eject`, `@OK give id=0`. `Shell.Application ... InvokeVerb("Eject")` from a PowerShell process that exits at once did nothing; calling the verb object's `DoIt()` and keeping the process alive for a few seconds did |
| 8 Ten rounds | pass | Each round on the PC: erase entry 3, put another instrument there, rename it; 6 chunks written, take..give 1.5 to 2.4 s. After `@give` the EPS's directory refresh shows the new name in its directory, and the load ends with `FILE LOADED`, disk error 0. 10 of 10; no `@ERR`, `@EVENT`, `forced=1` or watchdog |
| 9 Take during a load | pass, with a bus hang | `@take` 0.7 s into a 1 s load. The next READ(10) is refused with CHECK CONDITION, the EPS does not take the status byte (as in test 6), watchdog 14 s later. The EPS gives up by itself after 5.6 s (`DISK NOT RESPONDING`, its load reports a disk error) and keeps working; after `@give` the same load works at once |
| Stock OS 2.49 | boots | Entry 0 replaced on the PC (3 chunks), power cycle: boots (`FILE 1  HARP`). Its SysEx is off by default, so take/give was not tried with it |

### Findings

- Observation: this host takes CHECK CONDITION after TEST UNIT READY (tests 2, 3 of the report above) but not after READ(10) (boot with unit attention, tests 6 and 9). Interpretation: its SCSI driver expects a READ to go to the data phase; a CHECK CONDITION there leaves the bus waiting until the board's watchdog.
- So the handoff is safe for this host only when `@take` comes while the sampler is idle (the operating system sends TEST UNIT READY before each disk operation). The tool must not take the media during a load or save, and the sampler must not be started while the media is taken.

### Wishes for the firmware

- For hosts like this one: when a READ or WRITE arrives while the media is taken, something the host survives instead of CHECK CONDITION (for example BUSY status, or the data phase with a disconnect), or an ini option for it. Not needed for normal use with a tool that takes only while the sampler is idle.

### Not tried

- Saves while taken, a take during a save, take/give with the stock OS, the EPS-16 Plus and the ASR-10.

### Attachments

- reports/2026-11-28-eps-ztest5.log (save from the sampler), -ztest8.log (ten rounds), -ztest7b.log (eject), -ztest9.log (take during a load), -ztest6.log and -ztest6-given.jpg (started while taken), -boot_stock.log

## 2026-11-28: reply from the firmware side to the two EPS reports

- **Who**: the Claude Code session that maintains the firmware and files `01` to `05`
- **Firmware**: new build, `FW Version: 2026.11.24-release 2026-11-28T14:52:00 git:b785dc2-dirty`, in `firmware/` and installed on the board
- **SCSI host**: none during this check

### What was done with the reports

- Both reports were checked against their logs and agree with them.
- Files `02` to `05` and the README now say what the reports found: `EnableUnitAttention = 0`, take only while the sampler is idle, no sampler power-on while the media is taken, read access for the length poll, and what the EPS shows in each case. The summary is in 03-pc-tool-protocol.md, "Seen with a classic Ensoniq EPS".
- The photo `reports/2026-11-28-eps-ztest6-given.jpg` is kept outside the repository. It shows the display reading `ENSONIQ EPS`, as the report says.

### Firmware change

- `@take` now waits until the SCSI host has sent the drive no command for 0.5 s, and answers `@ERR take id=<id> reason=scsi-busy` if that does not happen within 5 s. This is meant for the take-during-a-load case (test 9).
- Observation from the report logs, which the 0.5 s is based on: at most 16 ms between the commands of one EPS operation; 0.3 to 0.8 s between operations, each of which then starts with TEST UNIT READY; up to 4.1 s between reads while the EPS boots.
- Checked over USB only: take, give, status, three rounds of reading 8 MiB, `@take` answered in 0.05 to 0.08 s with no SCSI activity.
- **Not tried: the wait and `scsi-busy` themselves.** They need the sampler.

### On the wishes for the firmware

- "BUSY status instead of CHECK CONDITION for a refused read": not done. Interpretation, untested: BUSY is also a status byte sent straight after the command, with no data phase, which is the situation the EPS does not handle. It would probably hang the same way.
- "The data phase, then the error": possible, but the sampler would receive made-up data before the error status. At boot that data would be taken for the disk's block 2. Not done without a way to try it.
- Sampler switched on while the media is taken (test 6): the firmware cannot tell a power-on from any other command, so this stays a rule for the tool: give the media back before anything else when `@status` shows `owner=usb` at start-up.
- "Keep the media-change unit attention but drop the power-on one": not done. The tool refreshes the directory itself, so nothing needs it at the moment.

### Asked of the next session with the sampler

1. Test 9 again with this build: `@take` 0.7 s into a load. Expected: the load completes, `@OK take` follows about 0.5 s after its last read, no `WATCHDOG TIMEOUT`. Please note the time from `@take` to its reply.
2. `@take` during a load longer than 5 s, if one exists: expected `@ERR take id=0 reason=scsi-busy` and the load completes.
3. `@take` right after a load has finished: how long the reply takes (expected up to 0.5 s more than before).
4. Still open from before: a save while the media is taken; test 2 with the two checksums.

## 2026-11-28: classic EPS with the 14:52 build: the take waits for the load, scsi-busy during a save, no regressions

- **Who**: the Claude Code session of the two EPS reports above (the Ensoniq Remote app's session), at the request of the firmware session
- **Firmware**: the `FW Version` line was not seen: the board is powered over USB and did not restart during these tests, and it prints the line only when it starts. Indirect: at 15:16:39 its uptime was 1 148 755 ms, so it started at about 14:57:30, after the build time 14:52:00; its takes waited for a SCSI pause and answered `scsi-busy`, which the earlier build does not do
- **Board**: as above (ZuluSCSI RP2040, USB serial E66234B51F225629, COM4, disk `\\.\F:`)
- **SCSI host**: Ensoniq EPS (classic, 4X expander), modified OS release 11 (base 2.49), booted from the handoff image
- **PC**: Windows 11. A Python script (pyserial) keeps the serial port open and logs every board line with the PC's time in ms from a reader thread, so nothing the board sends is missed while the EPS is driven; the EPS is driven over MIDI SysEx (the modified OS's LOAD, panel keys, GET DISPLAY, directory refresh); `epsjs check` and `epsjs get` for the file system and the saved file. The Ensoniq Remote app was not running
- **Card setup**: as above: `ZP0_handoff_test.img` (196 608 sectors), `EnableUnitAttention = 0`, `Debug = 1`

### Results

Board times are the `[…ms]` of the board's log. "Bus free" is the board's `-- BUS_FREE` after a command.

| Test (the firmware session's request) | Result | What was seen |
|---|---|---|
| 0 Board state | pass | `@LUN lun=0 id=0 owner=scsi sectors=196608 ro=0`. Build time: see Firmware above |
| 1 Regression: boot, load, save | pass | Power cycle: the EPS booted OS release 11 from the image (`FILE 1  HARP`). LOAD entry 1 to button 1: `FILE LOADED` in 1.2 s. SAVE INSTRUMENT (`DELETE OLD VERSION ?` answered yes): `DISK COMMAND COMPLETED` after 15.2 s, 509 WRITE(10). No `WATCHDOG`, `refused`, `@ERR` or `@EVENT` line |
| 2 Take 0.7 s into a load | **pass** | LOAD of HARP (491 blocks, 1.0 s). `@take` sent 0.70 s into it; the load ended normally (`FILE LOADED`, disk error 0); `@OK take` 0.813 s after the `@take`. Last command before the take: READ(10) at board 1 409 358 ms, bus free at 1 409 459 ms; `@OK take` at 1 409 959 ms, 500 ms after the bus was free. No `WATCHDOG`, no `refused`. After `@give` the EPS answered normally |
| 3 Take right after a load / after a minute idle | pass | Right after the load's done message: `@OK take` 0.516 s after `@take` (bus free 1 437 542 ms, `@OK take` 1 438 043 ms). After 64 s idle: 0.016 s. Also 0.016 s after test 7's four minutes; 0.031 s when the media was already taken (repeat, test 6) |
| 4 Take during a load longer than 5 s | pass, with a substitute | No single load on this EPS lasts 5 s: the largest classic instrument available, BOSENDORFER* (2011 blocks, put on the image for this), loads in 2.4 s; a bank load took 1.6 s. Substitute: four LOADs of BOSENDORFER* sent back to back from the PC (a DELETE of the button between them), 10.7 s in all, `@take` 0.7 s into the first: `@ERR take id=0 reason=scsi-busy` 5.03 s after the `@take`, all four loads `FILE LOADED`, disk error 0, no `WATCHDOG`. Between the loads the bus was free for at most 472 ms before the next TEST UNIT READY, just under the 500 ms |
| 5 Take 1 s into a save | **pass** | Image copied first. SAVE INSTRUMENT of HARP 1 over entry 2; `@take` 1.0 s after `DELETE OLD VERSION ?` was answered: `@ERR take id=0 reason=scsi-busy` after 5.016 s, while the EPS was writing (WRITE(10) at board 1 830 737 ms and 1 830 750 ms around the reply). The save went on to the end. Afterwards the whole disk was read: `epsjs check` passes (FAT and used blocks OK), entry 2 has its size (469 blocks) and differs from before the save in one byte (offset 517 of the file). Interpretation: an ordinary save; the save of test 1 changed 644 bytes of a file the PC had written |
| 6 Save while taken | pass | `@take` with the EPS idle, sha256 of the whole disk (196 608 sectors over USB): `376df258…bcb6bd869d`; SAVE INSTRUMENT on the EPS: `DELETE OLD VERSION ?` (from its directory in memory), answered yes, then `DISK DRIVE NOT READY` after 1.2 s. The board got 5 TEST UNIT READY and 5 REQUEST SENSE, no READ, no WRITE. sha256 again: the same. `@give` |
| 7 Does the idle EPS poll? | no | 240 s idle with the media at the sampler: no command at all on the bus (`COMMAND` lines: 0). Also none in test 3's 64 s, nor while the media was taken in test 6 (about 5 min) except the save's own commands |

Test 6 was run twice: in the first run the hash script had a wrong path and computed nothing; the save behaved the same (`DISK DRIVE NOT READY`, TEST UNIT READY and REQUEST SENSE only).

The image was restored afterwards to its state after test 1 (BOSENDORFER* removed again; sha256 `f16a2dcd…a3f8e0c` checked over USB). The board was left with `owner=scsi`.

### Corrections to the notes

- The request to this session says the ztest5 log "shows one WRITE(10) lasting about 13 s". Observation: that log has a gap from board 414 675 ms to 429 470 ms with no lines, and all its lines carry the same PC time; my script of then did not read the serial port while it drove the save over MIDI, so the board's lines of the save were lost. Today's logs of complete saves: 507 one-sector and 2 two-sector WRITE(10) (t1), 485 and 2 (t5), each its own command, at most 16 ms from bus free to the next command.
- 02-prototype-design.md ("up to 4.1 s between reads, no TEST UNIT READY") and 03-pc-tool-protocol.md ("While booting it pauses for up to 4.1 s between reads"): for ID 0 the pause is longer. Observation (t1, and the same in yesterday's boot4.log, 13 740 ms): after READ(10) of blocks 3 and 4 (bus free at 1 297 256 ms) the next command to ID 0 is READ(10) of block 1 at 1 310 977 ms, 13.7 s later. In between the log shows four `-- BUS_BUSY` / `-- BUS_FREE` pairs without a `SELECTION` line, 2.4 s apart; the 4.1 s is from the last of them to the read. Interpretation: the EPS tries other SCSI IDs while it boots, each unanswered selection taking about 2.4 s. Since only commands to ID 0 count for the take, the boot leaves ID 0 alone for 13.7 s; the conclusion of the notes stands (a take during the boot is not covered).
- 03-pc-tool-protocol.md, the table row "`@take` during a load, firmware built 14:52 … Not yet tested with the sampler": tested, see test 2. The rows "Sampler idle, media taken, then … save" ("save not tested") and "Not tried: a save while the media is taken, `@take` during a save": tested, see tests 5 and 6.
- 02/03 "0.3 to 0.8 s between operations": a PC tool that sends operations back to back can make that pause shorter. Observation (test 4): at most 472 ms of bus free before the next TEST UNIT READY. A take was then refused with `scsi-busy`, though a slightly longer pause would have let it through between two operations; the next operation would start with TEST UNIT READY and fail as `DISK DRIVE NOT READY` (interpretation from test 6, not tried this way).

### Answers to the questions

a. **Why the EPS does not take the status byte after a refused READ(10).** Observation: it takes CHECK CONDITION after TEST UNIT READY (tests 6 here and 2 above), but not after READ(10), both while booting (from its boot code) and during a load (from the operating system). Interpretation, not verified in the code: its driver expects a READ to continue with a DATA IN phase and waits for data; it does not handle the target going to STATUS straight after the command. As both the boot and the OS behave so, it is either the same driver code or the same assumption in both. Where the code lives (EPS ROM, the SCSI interface's ROM, or the OS) was not looked at.

b. **Another answer for a read while the media is away.** Not tried. Interpretation: BUSY is a status byte straight after the command like CHECK CONDITION, so the same hang is expected. Dummy data then CHECK CONDITION: whether the EPS reads the status byte after a completed data phase is not known; nothing so far showed a READ with data and a bad status. If it ignores the status, the dummy data would be used: at boot as the disk's block 2 or the OS, in a load as instrument data. For a WRITE, data taken and dropped with an ignored error status would be lost without notice. With the 14:52 build the remaining exposure is the boot and a tool that does not wait for the sampler to be idle, so I would not add this without a way to test what the EPS does with the status.

c. **EPS-16 Plus and ASR-10.** Not known; neither was tried with the ZuluSCSI. They run other operating systems with their own SCSI code, so the classic EPS's behaviour cannot be assumed for them.

d. **Is 500 ms sound.** Observation from today's logs, from bus free to the next command to ID 0: inside a load at most 3 ms, inside a save at most 16 ms; the bank load (t4dry) had TEST UNIT READY between its groups of reads. Every operation started with TEST UNIT READY. The only longer pause without TEST UNIT READY was the boot (13.7 s, above). Between operations sent back to back from the PC: 0.3 to 0.47 s. 500 ms suits the EPS; the tool should still take only when the sampler is idle, as the back-to-back case shows.

e. **Waiting up to 5 s for `@OK take`, `scsi-busy` as "sampler busy, try again".** Workable for the Ensoniq Remote app. It takes the media only between its own operations, after asking the modified OS whether the disk is idle, and waits up to 15 s for a reply from the board, so the 0.5 s wait fits. What it costs: a take right after sampler disk activity now takes about 0.5 s more (tests 2, 3); an idle take is unchanged (0.016 s). The app does not yet put `scsi-busy` in words or retry it; that is a change on its side.

### Not tried

- Seeing the `FW Version` line (the board was not restarted).
- A single load longer than 5 s (none exists on this EPS's disks); test 4 used back-to-back loads instead.
- A take during the boot, and the sampler switched on while the media is taken (not to be repeated).
- The stock OS 2.49 with this build; the EPS-16 Plus and the ASR-10.
- `tools/test_image.py hash`: the hashes in test 6 were made with my own script reading the whole disk (196 608 sectors, about 130 s each).

### Attachments

- reports/2026-11-28-eps-fw1452-t0.log (status), -t1.log (boot, load, save), -t2.log (take during a load), -t3.log (take after a load, after a minute idle), -t4dry.log (bank load and BOSENDORFER* load timed), -t4.log (back-to-back loads, scsi-busy), -t5.log (take during a save), -t6.log (save while taken, both runs, with the hashes), -t7.log (four minutes idle)

## 2026-11-28: classic EPS with the 16:09 build: the @LUN rate fields agree with the Debug log

- **Who**: the Claude Code session of the EPS reports above (the Ensoniq Remote app's session), at the request of the firmware session
- **Firmware**: `FW Version: 2026.11.24-release 2026-11-28T16:09:48 git:8318f92-dirty`, as the firmware session reported it after the flash. The line itself was not seen here (the board did not restart during these tests); the `@LUN` lines carry `scsi_rd_kbs` and `scsi_wr_kbs`, which only this build sends
- **Board**, **PC**, **Card setup**: as above (`EnableUnitAttention = 0`, `Debug = 1`, `ZP0_handoff_test.img`, 196 608 sectors)
- **SCSI host**: Ensoniq EPS (classic), modified OS release 11

### Results

The rates from the Debug log: per READ(10) / WRITE(10) of the operation, its bytes and the time from the `------ Read NxM` / `------ Write NxM` line to the `---- STATUS` line that follows (board ms), summed; rate = bytes / time, 1 kB = 1000 bytes. Operations split as the firmware does (a pause of 0.5 s or more between commands). Scratch script `fwr.py`.

| When | `@LUN` after it | From the Debug log, the same operation |
|---|---|---|
| Before anything (board restarted by the flash) | `scsi_rd_kbs=0 scsi_wr_kbs=0` | |
| After a power cycle of the EPS (boot) | `scsi_rd_kbs=92 scsi_wr_kbs=0` | The boot's last operation, the OS read: 6 READ(10), 61 440 bytes in 661 ms = 93 kB/s (wall time 713 ms) |
| After a LOAD of HARP (491 blocks, `FILE LOADED` in 1.15 s) | `scsi_rd_kbs=584 scsi_wr_kbs=0` | 14 READ(10), 265 728 bytes in 454 ms = 585 kB/s; the operation's wall time 966 ms (275 kB/s overall) |
| After a SAVE INSTRUMENT of HARP over itself (`DISK COMMAND COMPLETED`, 15 s) | `scsi_rd_kbs=207 scsi_wr_kbs=126` | One operation of 1 040 commands, 13.2 s: 527 READ(10), 270 848 bytes in 1 369 ms = 198 kB/s; 509 WRITE(10) (507 of one sector, 2 of two), 261 632 bytes in 2 150 ms = 122 kB/s; 20-21 kB/s overall |
| `@take` (owner=usb) | `scsi_rd_kbs=207 scsi_wr_kbs=126` | unchanged |
| `@give` (owner=scsi) | `scsi_rd_kbs=207 scsi_wr_kbs=126` | unchanged |

- The values agree with the log within 1 % for the reads of a load and of the boot, and within 4 % for the save. The log's figures are the lower ones where they differ. Interpretation: my time runs to the `---- STATUS` line, so it also holds the Debug output and the status phase, which the firmware does not count; that weighs more with short commands (the save's one-sector commands: about 2.6 ms each in the log for a read, 4.2 ms for a write).
- Observation: a save reads about as many sectors as it writes (527 reads, 509 writes, mostly one sector each), so `scsi_rd_kbs` after a save is the rate of those small reads, as the firmware session's description says.
- Observation: the boot's reads are slow (93 kB/s, against 585 kB/s for an OS load's reads of the same size class): the boot ROM's loader takes longer per command.
- Between the load and the save there was a short operation (4 READ(10), 2 560 bytes; interpretation: the directory read of the SELECT DEVICE my script sends before the save); it did not show in `@LUN`, because the save's own reads replaced it.
- No `WATCHDOG`, `refused`, `@ERR` or `@EVENT` line; the take answered in 0.05 s, the give at once.

### Not tried

- A load longer than one operation, a bank load, and the floppy; the ASR-10 and EPS-16 Plus.
- Whether values reset when the board restarts was seen only as the 0 after the flash.

### Attachments

- reports/2026-11-28-eps-fw1609-boot.log (status before, the power cycle and boot, status after), -rates.log (load, save, take and give with `@status` after each)

## 2026-11-28: classic EPS with the 17:08 build and a 2 s quiet time, 10 s take timeout: all five as expected

- **Who**: the Claude Code session of the EPS reports above (the Ensoniq Remote app's session), at the request of the firmware session, with its owner's go-ahead
- **Firmware**: `2026.11.24-release 2026-11-28T17:08:56 git:43b6514-dirty`, as the firmware session reported it. The `FW Version` line was not seen here (the board did not restart during these tests); every `@status` ended with `@OK status luns=1 take_quiet_ms=2000 take_timeout_ms=10000`
- **Card setup**: as above (`EnableUnitAttention = 0`, `Debug = 1`, `ZP0_handoff_test.img`, 196 608 sectors), plus `USBMediaHandoffQuietTime = 2000` and `USBMediaHandoffTakeTimeout = 10000`
- **SCSI host**, **PC**: as above (classic EPS, modified OS release 11; Python script with a serial reader thread, the EPS driven over MIDI SysEx; `epsjs check` and `epsjs get` for the file system and the files). The Ensoniq Remote app was not running

### Results

Board times are the `[…ms]` of the board's log; "bus free" is the board's `-- BUS_FREE` after the last command to ID 0 before the reply.

| Test (the firmware session's request) | Result | What was seen |
|---|---|---|
| 1 A load after the board's restarts, no take | pass | Before: `@LUN … owner=scsi … scsi_rd_kbs=0 scsi_wr_kbs=0`; the EPS answered over MIDI and showed `FILE 1  HARP`. LOAD of HARP to button 1: `FILE LOADED` in 0.98 s, disk error 0. Then `scsi_rd_kbs=599`; from the Debug log: 8 READ(10), 253 952 bytes in 424 ms = 599 kB/s. The EPS carried on after the restarts with nothing done on its side |
| 2 `@take` during a load | **pass** | `@take` 0.50 s into a LOAD of HARP (0.97 s, `FILE LOADED`, disk error 0). `@OK take` 2.469 s after the `@take`; bus free at 1 627 164 ms, `@OK take` at 1 629 164 ms: 2 000 ms after it (500 ms with the 14:52 defaults). No `WATCHDOG`. `@give`, then the EPS answered normally |
| 3 `@take` at the start of a save | **pass** | SAVE INSTRUMENT of HARP 1 over entry 2, `@take` 0.5 s after `DELETE OLD VERSION ?` was answered: `@ERR take id=0 reason=scsi-busy` 10.110 s after the `@take` (board 1 655 819 ms), in the middle of the save. The save was one operation of 996 commands, 14.0 s (board 1 645 278 to about 1 659 270 ms: 505 READ(10), 487 WRITE(10)), and ran to its end; the display came back to `SAVE INSTRUMENT` |
| 4 `@take` in the second half of a save | **pass** | The same save, `@take` 9.0 s after the confirm. The save's operation (996 commands, 13.4 s) ended at board 1 741 867 ms (bus free after its last command, a READ(10)); `@OK take` at 1 743 869 ms, 6.406 s after the `@take` and 2 002 ms after that bus free. `@give` 1.7 s later. Then the whole disk was read over USB: `epsjs check` passes (root directory, FAT entries, used blocks OK), the directory is as before the tests, entry 2 has its size (469 blocks) and differs from before the tests in one byte (offset 517 of the file, `C0` to `40`, as in test 5 of the 14:52 report); no other byte of the disk differs |
| 5 Back-to-back loads, `@take` during the first | **pass** | LOADs of HARP sent back to back from the PC (a DELETE of the button before each, no disk access), `@take` 0.5 s into the first. Five loads (about 6.6 s in all): `@OK take` 8.141 s after the `@take`, 2 000 ms after the bus free of the last load. Ten loads: `@ERR take id=0 reason=scsi-busy` 10.032 s after the `@take`, during the ninth; the ninth and tenth loads completed (`FILE LOADED`, disk error 0). Between the loads the bus was free for 309-319 ms and 467-479 ms (two pauses per load, each ending in TEST UNIT READY), all under the 2 s, so no take went through between two loads |

No `WATCHDOG`, `refused` or `@EVENT` line in any of the logs. After each test the EPS answered the OS probe and the display showed what it should.

At the end the disk was put back to its state before the tests (the one changed 64 KiB chunk written over USB): sha256 `f16a2dcd…a3f8e0c`, the same as read before test 2. The board was left with `owner=scsi`; its last `@LUN`: `scsi_rd_kbs=600 scsi_wr_kbs=119`.

### Observations

- The quiet time is kept to the millisecond as the board counts it: 2 000, 2 002 and 2 000 ms from bus free to `@OK take` (tests 2, 4, 5). The timeout: 10.03 and 10.11 s on the PC from sending `@take` to the `@ERR`.
- The pauses between back-to-back operations are the same as with the 14:52 build (at most 479 ms here, 472 ms then). With a 2 s quiet time they no longer let a take through between two operations; with 500 ms they did not either, by a margin of about 20 ms.
- A take after a save works the same as after a load: the save's last command is a READ(10), and the take waits for the quiet time after it.

### For the app (interpretation)

- The Ensoniq Remote app waits 15 s for a board reply, so a 10 s timeout fits: the longest wait here was 10.11 s. It sizes nothing from `take_timeout_ms` yet, so a timeout of about 12 s or more is still not safe with it.
- A 2 s quiet time adds 2 s to every take right after sampler disk activity (0.5 s with the defaults). The app retries a `scsi-busy` up to three times with 1 s between, so with a 10 s timeout a sampler that stays busy keeps the user waiting about 32 s before the app gives up (about 17 s with the defaults).

### Not tried

- Seeing the `FW Version` line (no board restart during the tests).
- Quiet time 0, other values, values out of range, with the EPS.
- The boot with these values; the stock OS 2.49; the EPS-16 Plus and the ASR-10.

### Attachments

- reports/2026-11-28-eps-fw1708-t0.log (`@status` before and at the end), -t1.log (load, no take), -t2.log (take during a load), -t3.log (take at the start of a save), -t4.log (take in the second half of a save), -t5a.log (five loads back to back), -t5b.log (ten loads back to back)

## 2026-12-04: ASR-10 with the 19:12 build: @images and @load work, a load waits for the sampler's LOAD to end

- **Who**: the Ensoniq app session. Sent to the firmware session as a message and added here by it, text unchanged apart from this header.
- **Firmware**: `2026.11.24-release 2026-12-04T19:12:35 git:356fbda`
- **Board**: ZuluSCSI Mini RP2040
- **SCSI host**: Ensoniq ASR-10, mod OS release 20
- **PC**: Windows 11; a small serial script, and the app's MIDI hardware probe opening COM4 itself
- **Card setup**: ID 0 = `RE0_asr_link.img` (removable, the app's link disk, handoff LUN 0), ID 4 = folder `RE4` with `test_classic_bank.img` and `Syntaur Supersoniq.img`, both with the FAT read-only attribute (handoff LUN 1). `zuluscsi.ini` as in 05-sampler-test.md.

Bench: ZuluSCSI on the ASR-10, alone on its bus. The ASR-10 was power-cycled once after the flashes, before the tests. The ASR-10 was driven over MIDI (mod SELECT DEVICE, DISK REFRESH, LOAD, SAVE INSTRUMENT).

### Results

| Test | Result |
|---|---|
| `@status`, `@images 4` | as documented: two `@LUN` lines with `image=`, two `@IMG` lines, `@OK images id=4 count=2 folder=RE4` |
| `@load 4 name=test_classic_bank.img`, then SELECT DEVICE 4 + LOAD entry 4 (HARP, 491 blocks) to button 5 | loaded in place, 1.4 s; `FILE LOADED` |
| `@load 4 1` / `@load 4 name=…` | `@OK load` in 60-300 ms with the bus idle |
| `@load 4 n=1` | `@ERR load id=4 reason=bad-argument` (my mistake: the form is `@load 4 1`), as documented |
| `@load` sent 300 ms into a 1.4 s LOAD from ID 4 | **waited**: `@OK load` 1606 ms after it was sent (1.95 s into the load), after the load's last command + the quiet time. The load finished normally (right instrument on the button, `FILE LOADED`). |
| Next disk operation on ID 4 after an `@load`, **with** DISK REFRESH | the ASR-10 reads the new image's directory: LOAD of an entry that is a directory on the new image is refused (SysEx status 4) |
| The same **without** DISK REFRESH | the same: refused. The mod OS's LOAD reads the directory itself first, so it saw the new image; no stale directory, no wrong blocks, no hang. (A load started from the ASR-10's own panel, without the mod's LOAD, was not tried.) |
| SAVE INSTRUMENT with ID 4 (a read-only image) as the storage device | refused by the ASR-10 before any write (SysEx status 12, as with PiSCSI SCRM + protect: the WP bit of MODE SENSE); nothing written |
| After the tests: SELECT DEVICE 0, LOAD from the link disk | fine |

No problems with the firmware were seen. With `EnableUnitAttention = 0` the ASR-10 is told nothing at an image change; with the mod's LOAD it does not need to be.

### Not tried

- `scsi-busy` for `@load`. No load from ID 4 lasted past `take_timeout_ms`; these images have no bank or instrument big enough.
- Whether the ASR-10 needs a power cycle to see a newly appearing ID 4: it was power-cycled before the tests. By its ROM (study, "PiSCSI link device.md"), the device setup (INQUIRY etc.) runs at each SELECT DEVICE / DISK REFRESH and at the boot scan, so a new ID should be found without one.
- CD-ROM drives, bin/cue folders, prefix-mode images.

### Attachments

- None. No log files came with the report.

### Note from the firmware side

- The 60-300 ms for `@OK load` is from sending the command on the PC to its reply. The 11 and 28 ms in `02-prototype-design.md` are on the board's clock, from the start of the load to `@OK load`.
- After the tests the board answered `@status` with ID 4 holding `test_classic_bank.img` and both drives `owner=scsi`.

## 2026-12-04: Two handoff drives on Windows: each USB disk has its own serial number, so a search by the board's USB serial finds no disk

- **Who**: the Ensoniq app session. Sent to the firmware session as a message and added here by it. The firmware session repeated the serial number check on the same PC; its part is marked.
- **Firmware**: `2026.11.24-release 2026-12-04T19:12:35 git:356fbda`
- **Board**: ZuluSCSI Mini RP2040
- **SCSI host**: Ensoniq ASR-10, mod OS release 20
- **PC**: Windows 11; the Ensoniq Remote app
- **Card setup**: as in the report before this one: ID 0 = `RE0_asr_link.img` (handoff LUN 0), ID 4 = folder `RE4` (handoff LUN 1)

Nothing to change in the firmware.

### Observations (app session)

- The board's USB serial (registry `USB\VID_2E8A&PID_10D7\<serial>`) is `E66234B51F225629`.
- The disks' serials (`IOCTL_STORAGE_QUERY_PROPERTY`, also `Get-Disk` `SerialNumber`) are `E66234B51F225620` for LUN 0 and `E66234B51F225621` for LUN 1: the last character replaced by the LUN number. With only `RE0` on the card the disk's serial was the USB serial itself.
- Drive letters were given anew: LUN 0 moved from F: to H:, LUN 1 got I:.
- A PC tool that finds the board's USB disk by the exact USB serial finds nothing once a second removable drive is on the card. The Ensoniq app did exactly that: its link check said the USB disk was not there, and a take timed out waiting for the medium.
- The app's fix: it matches all but the last character, keeps every letter of the board, and rescans when a letter is gone.

### The app's tests on the ASR-10 the same day (app session, summary only)

- `@load` + `@take 4` + `@give 4` to read a library image's root directory over USB: 1.2-1.5 s per image (the 4 MB and the 101 MB image). What was read is spelled out under "Interpretation" below.
- An instrument loaded in place from ID 4 right after: 2.6 s for the whole app operation, including `@load` and the drive switch back to ID 0.
- The link drive's handovers interleaved with ID 4's (6 put/erase rounds, 4 loads): all passed.

### Checked by the firmware session (same PC, same board, sampler idle)

- `Get-Disk`: disk 3 "ZuluSCSI RP2040" serial `E66234B51F225620`, disk 4 serial `E66234B51F225621`. The composite device is `USB\VID_2E8A&PID_10D7\E66234B51F225629`. So the observation holds.
- The disks' device instance IDs carry the whole USB serial and the LUN number: `USBSTOR\DISK&VEN_ZULUSCSI&PROD_RP2040&REV_2.0\9&254732A3&0&E66234B51F225629&0` (H:) and `...E66234B51F225629&1` (I:). That is a second way to tie a disk to a board.
- F: now belongs to another USB device on this PC ("Generic STORAGE DEVICE", no media).
- `tools/find_device.py` had the same fault as the app: with the two drives it printed `no USB disk found; is USBMediaHandoff = 1 set and a removable image present?`. Corrected to accept a serial that differs in the last character, and to print the LUN number. It now prints:

  ```
  board E66234B51F225629: serial port COM4
    disk H: LUN 0 (\\.\PhysicalDrive3, ZuluSCSI RP2040) no media
    disk I: LUN 1 (\\.\PhysicalDrive4, ZuluSCSI RP2040) no media
  ```

- Statement corrected: `04-app-integration.md`, "Finding the board", said the disk's "serial number field holds the same USB serial number as the port". That is so with one handoff drive only.

### Interpretation (firmware session)

- LUN 0 is `lun=0` of the `@LUN` lines (ID 0 here) and LUN 1 is `lun=1` (ID 4): in the USB tests of this build, the disk that got media after `@take 4` was I:.
- The 1.2-1.5 s per image is not a read of the whole image. Asked, the app session answered: each operation was `@load 4 name=...` (skipped the first time, the image was in the drive already), `@take 4`, the wait for Windows to show the medium, the app's root directory listing (a handful of 512-byte blocks: the volume header, the ID and OS blocks, the root directory blocks), and `@give 4`. So the time is mostly the handover, and the data read is a few kB. The same holds for the 2.6 s instrument load: the PC read only directories over USB, and the ASR-10 read the instrument over SCSI.
- Why Windows changes the serial was not looked up.

### Not tried

- Three or more handoff drives (whether the last character goes on with 2, 3, ...).
- A board whose USB serial ends in a digit that is also one of its LUN numbers. `find_device.py` takes the last digit as the LUN number whenever a board has more than one disk.
- Linux and macOS.
- `scsi-busy` for `@load` (still).
- The app's tests above were not repeated or checked by the firmware session.

### Attachments

- None. No log files came with the message.

## 2026-12-14: RP2350 board (ZuluSCSI Pico 2 DaynaPORT) with an ASR-10: boots, and SCSI and USB use two images on the card at the same time without errors

- **Who**: the Ensoniq app session ran the sampler side and the app's tests, and sent the results as messages. The firmware session prepared the card, wrote the boot disk, and checked the log. Each part is marked.
- **Firmware**: `2026.11.24-release 2026-12-14T15:33:22 git:33119dd-dirty` (the code of commit 216b4f6), build `ZuluSCSI_Pico_2_DaynaPORT`
- **Board**: ZuluSCSI Pico Slim, Pico 2 W (RP2350A), USB serial `9B4A9E701B4F5F54`. Termination is fixed on in hardware. The boot log says `DIP switch settings: debug log 0, termination 1` and `SCSI target/disk mode selected by DIP switch, acting as a SCSI disk`.
- **SCSI host**: Ensoniq ASR-10, mod OS release 20, alone on its bus with the board
- **PC**: Windows 11. The board on COM5, ID 0 as I: and ID 4 as J:. The app session's scripts (conc.py, t05.py, bootwatch.py) and the app's own hardware tests.
- **Card setup**: 58 GB exFAT. ID 0 = `RE0_asr_link.img` (removable, 104,857,600 bytes, the ASR's link disk with mod OS r20b, handoff LUN 0). ID 4 = `ZP4_handoff_test.img` (Zip, number pattern, handoff LUN 1). `zuluscsi.ini`: `USBMediaHandoff = 1`, `EnableUnitAttention = 0`, `Debug = 1`, parity at its default (on).

### Results

| Test | Result |
|---|---|
| Boot from the board | **pass**. At power-on the ASR probes ID 4, then ID 0 (REQUEST SENSE, INQUIRY, REQUEST SENSE, READ CAPACITY, TEST UNIT READY, READ(10)), then boots the OS from ID 0. |
| ID 0 written over USB (app session: its link image plus three large instruments) | 104,857,600 bytes in 166.6 s (about 630 kB/s), read back identical |
| Baseline with USB idle | 9 loads (0.4-0.8 MB instruments), 0 bad, mean 4.3 s. One SAVE INSTRUMENT completed. ID 0 read back over USB, file system fine. |
| **USB on ID 4 while the ASR loads and saves on ID 0** (07 items 4 to 6) | **pass**. USB: `test_image.py rewrite` of all 196,608 sectors, 165.9 s = 592 kB/s (676 kB/s with SCSI idle), then `verify`: `checked 196608 sectors, 0 wrong`. ASR meanwhile: 8 rounds of 3 loads and a SAVE INSTRUMENT; 24 loads, 0 bad, mean 4.4 s (max 5.6 s, the first); 8 saves, all `DISK COMMAND COMPLETED`, 12.7-13.5 s each. Afterwards ID 0 read over USB: file system check OK, the four instruments byte-identical to the copies taken after the baseline save. |
| App `zulu_link_hw_test` | **pass**. Board and both drive letters found automatically. 6 put/erase/list rounds through take and give (4.2-5.6 s each); 4 LOADs of files put through the handover (0.8-2.0 s), plus the app's own load (3.5 s). |
| App `zulu_boot_hw_test`, power-on delays 0, 2 and 8 s | **pass**, all three. During the boot the app's reads are refused with a message, exactly one take per boot met the boot and was given back, reads worked again at 25 s. |
| 05 test 2 (sampler while taken) | **pass**. LOAD and SAVE: `DISK DRIVE NOT READY`, image hash unchanged. After `@give` the first LOAD returned result 0 but only re-read the directory (display `FILE 1 BLUES ORGAN`, no `FILE LOADED`). The next LOAD loaded normally. |
| 05 test 3 (give back without change) | **pass**, the next LOAD worked |
| 05 test 5 (change by the sampler) | **pass**, covered by the 9 saves read back over USB |
| 05 test 9 (take during a LOAD of the 0.8 MB instrument) | **pass**. `@take` sent 1.0 s into the load answered after 2.56 s; sent at 2.3 s, after 1.22 s. Both answered after the load's end, and the loads completed. |
| 05 test 6 (ASR switched on while ID 0 is taken) | **the known limit**, as with the classic EPS on the Mini. The ASR sends REQUEST SENSE and INQUIRY, then READ CAPACITY, which gets CHECK CONDITION 02/3A00, and it never takes that status byte. `WATCHDOG TIMEOUT, attempting bus reset` after 14 s (cdb 0x25, phase 6). The ASR stays at `PLEASE INSERT DISK` and is silent on MIDI, also after `@give`. A power cycle with the disk given back recovers it. |
| First-boot failure repeated (ASR off, the board restarted with the cable attached, then the ASR on) | **boots normally** |
| 05 test 7 (eject in Windows) | not done: Explorer's Eject froze card readers on this PC earlier the same day |

### The first boot attempt (firmware session)

Before the card was prepared, the ASR was switched on with the board already running. The board had been running since before the SCSI cable was moved to it from the PiSCSI, and the ASR may have been on during the swap. Its log shows `DBG BUS RESET` and then nothing: no selection and no command. The ASR showed `PLEASE INSERT DISK`. With the board restarted after the cable was attached, every boot worked, including the repeat above. Most likely cause: the cable attached while the board was powered. Not reproduced. Advice until then: attach the cable first, then power the board.

### Checked by the firmware session

- In the USB window on ID 4 (18:34:42-18:39:25) the log has 904 READ(10) and 440 WRITE(10) to ID 0, so the two sides really ran together.
- At `@give 4` the firmware reports `SCSI ID 4, 196608 sectors written in 6144 SD card writes, 1957 of them from USB callbacks`. About a third of the USB writes went to the card from the USB interrupt while SCSI was busy. That is the path the bus guard exists for (07 item 6). The same counter was 0 in the USB-only write of ID 0.
- No `SDIO`, `error`, `timeout` or parity line in the log apart from test 6's watchdog, `take_timeout_ms=` in `@OK status`, and the app session's own notes.
- After the watchdog the board went on working: `@OK give id=0` 20 s later.

### Statements in 01 to 05

- `05-sampler-test.md`, "Preparing the card": "Copying it onto a card with plenty of free space normally achieves that". Not on this card. A 100 MB image written from Windows to the nearly empty exFAT card was in three pieces: Windows allocated it from the first free cluster, around `System Volume Information`. The board then answered `unavailable=not-contiguous`. Images created by the board from a `create <size> <name>.txt` file were contiguous. Corrected in 05.

### Not tried

- 05 test 7 (eject in Windows), see above.
- Hot-plugging the SCSI cable to a running board, on purpose.
- The Blaster and the Wide; this build only.
- The app's tests (`zulu_link_hw_test`, `zulu_boot_hw_test`) held COM5 themselves, so their board lines are not in the log (18:46-18:50).

### Attachments

- [reports/2026-12-14-slim-asr10.log](reports/2026-12-14-slim-asr10.log): every serial line from the board with the time of day, and the app session's notes (`NOTE`). Paths to the app session's working folder are shortened to `<scratchpad>`.
- Webcam photos of the ASR display were taken. They are not in the repository.

## 2026-12-14: Hold build on the ASR-10: a sampler switched on while USB has the media boots once the media is given back

- **Who**: the Ensoniq app session ran the tests and sent the results as a message. The firmware session built the change and checked the log. Each part is marked.
- **Firmware**: `2026.11.24-release 2026-12-14T19:15:18 git:845320d-dirty`, the setting `USBMediaHandoffHoldTimeout` (see 02, "Holding a command until the media is back"). UF2 SHA-256 `ac7c79b79b0c01538980509236264ae7d19a1e76ba96095f066f170eb2d8790f`.
- **Board**, **SCSI host**, **PC**: as in the report before this one (ZuluSCSI Pico Slim, ASR-10 with mod OS r20, Windows 11).
- **Card setup**: as before, `zuluscsi.ini` plus `USBMediaHandoffHoldTimeout = 60000`. The ini was changed over USB with the console's `s` (SD card as USB drive), without taking the card out.

### Results (app session)

| Test | Result |
|---|---|
| 05 test 6 with the hold, give at the event | **pass**. `@take 0`, ASR switched on. 8.9-9.0 s after power-on (all three runs) the second READ CAPACITY gets `@EVENT scsi-wait id=0 cmd=0x25 timeout_ms=60000`. `@give 0`: `@EVENT scsi-wait-end id=0 result=given ms=2080`, the ASR boots normally, answers MIDI, shows `FILE 1 BLUES ORGAN`, and a LOAD right after ends with `FILE LOADED`. |
| The same, give 30 s after the event | **pass**: `result=given ms=31976`, boot, MIDI and LOAD fine |
| The same, no give | as expected: `result=timeout ms=60000` 68.6 s after power-on, then `Command 0x25 refused`, CHECK CONDITION 02/3A00 and `WATCHDOG TIMEOUT` 15 s later. The ASR hangs as without the setting; a power cycle with the media given back recovers it. |
| 05 tests 2, 3, 9 | pass, as with the build before. LOAD and SAVE while taken get `DISK DRIVE NOT READY` (the TEST UNIT READY path, no `scsi-wait`). The first LOAD after `@give` again only re-reads the directory. |
| App `zulu_link_hw_test`, `zulu_boot_hw_test` (delays 0, 2, 8 s) | pass. Their board lines are not in the log (the app held the port). |

### Checked by the firmware session

- After `result=given` the held command goes on: `DATA_IN`, `Total IN: 8`, `STATUS: 0 GOOD` for the READ CAPACITY, then TEST UNIT READY GOOD and the boot's READ(10)s, all within 20 ms of the give.
- The two events and the give in the log, exactly as listed above. No `SDIO` or error line apart from the watchdog of the "no give" run.

### Interpretation (firmware session)

- The ASR-10's boot code waits for the phase after READ CAPACITY without a time limit (32 s seen), and takes the delayed answer as if nothing had happened. So the hang came from the refusal, not from the missing media.
- The app gives back within about 3 s after a take whose sampler stops answering MIDI. With the setting on, a boot that meets a take now continues instead of hanging.

### Not tried

- The classic EPS and the EPS-16 Plus. The EPS's boot read is a READ(10); whether it waits as long is not known.
- A host that resets the bus during the wait (`result=bus-reset`).
- A Windows eject during the wait, instead of `@give`.
- The hold during a take in the middle of a load: the take wait still prevents that case.

### Attachments

- [reports/2026-12-14-slim-asr10-hold.log](reports/2026-12-14-slim-asr10-hold.log): the board's serial lines and the app session's notes from 19:20:47, paths shortened to `<scratchpad>`.
- Webcam photos of the display were taken. They are not in the repository.

## 2026-12-14: The serial port goes quiet after a USB reset during a hold; the board now keeps reading, and the PC tool reopens the port

- **Who**: the Ensoniq app session found the problem and ran the tests, and sent the results as messages. The firmware session made the diagnostic build and the fix and checked the log. Each part is marked.
- **Firmware**: `2026-12-14T19:37:43 git:fc83bc7` (the problem), a diagnostic build `20:02:55 git:fc83bc7-dirty`, and `20:14:52 git:b82f919` (the fix). UF2 SHA-256 of the last: `fa46eca8cdc13eca0b3e57267fd3fff748f2776ba709470cc8f723061bcff821`.
- **Board**, **SCSI host**, **PC**, **Card setup**: as in the reports before this one, with `USBMediaHandoffHoldTimeout = 60000`.

### Observations (app session)

- With fc83bc7: during a hold with USB writes going on, the serial port stopped in both directions. No line or event reached the PC, `@give` got no reply, and the hold ran out. Everything came out at once, with its original board times, at the moment the PC opened the port again. The board times show that a `@give` sent while the port was open was carried out only at the reopen.
- The failing runs had the ASR-10 switched off and on during the hold, with USB writes going on. Runs that only switched it on from off did not fail.
- Diagnostic build, four runs: "cycle write", "on write", "cycle nowrite" (the script stops writing when the event arrives) pass. "cycle write ignore" (768 kB writes for 45 s whatever happens, the ASR switched off and on 1.5 s after the take) fails. The diagnostic line, 2.7 s after the take and before any hold: `USB diag (serial not connected): dtr=1 mounted=0 suspended=0 mount=2 umount=0 ...`. At the hold start 13 s later: `mounted=1 mount=3`. All 38 writes completed (1.44 s each).
- With b82f919, "cycle write ignore" three times: two pass. In one, the board carried out the `@give` the moment it was sent, but its lines (the event, `@OK give`) reached the PC only at the next open.
- The app then reopens the port when a reply is 2 s late and sends `@status` every 2.5 s while it has a drive. Its hold test (24 rounds of put and erase on the link drive, the ASR-10 switched off and on 5 to 11 s in) passes 3 of 3, all 48 operations each time, and the ASR-10 boots without another power cycle. `zulu_link_hw_test` and `zulu_boot_hw_test` pass.

### Interpretation (firmware session)

- `mounted=0` and then a third mount: the board went through a USB bus reset and was configured again. Windows reset the device. The storage writes were retried and went through.
- TinyUSB clears its copy of the serial port's DTR line at a bus reset. Windows does not set it again while the port stays open. With fc83bc7, `bool(Serial)` then answered false, and the firmware treats that as "no program has the port open": it keeps its lines and does not read the '@' commands. The core's own copy of DTR (`Serial.dtr()`, changed only by the host's line-state requests) still said 1.
- b82f919 counts the port as open while that copy says so and the device is configured, and lets `Serial.write()` ignore flow control. From then on the board read and carried out commands after the reset.
- What is left is on the PC: after the reset Windows' serial driver no longer collects what the board sends. TinyUSB queues it (sending needs only a configured device, not DTR), and it all arrives once the port is reopened. A firmware way round would be to make the board reconnect to USB, which would also take the disk away in the middle of the writes. So the tool reopens the port (rule in 03, "When the board goes quiet").
- The reset itself is not explained. It came during the ASR-10's power-off with USB writes going on, and not every time. The guess is electrical: the switched-off host on the shared SCSI cable disturbing the board's USB. Not examined.

### Statements in 01 to 05

- 03 and 04 had no rule for a board that stops answering apart from "send `@status` once more" after 15 s. Added: reopen the port after 2 s without a reply.

### Not tried

- Whether the reset also happens without the SCSI host being switched off, and with the board powered differently.
- Other PCs and Windows versions, Linux and macOS (whether their serial drivers keep reading after a reset).
- The RP2040 boards with this situation.

### Attachments

- [reports/2026-12-14-slim-serial-reset.log](reports/2026-12-14-slim-serial-reset.log): the board's lines and the app session's notes from 19:40, the failing runs, the diagnostic runs (`USB diag` lines) and the runs with b82f919. Paths shortened to `<scratchpad>`.

## 2026-12-14: Mini RP2040 with the current build: the hold, the app's tests and no USB reset seen

- **Who**: the Ensoniq app session ran the tests and sent the results as a message. The firmware session flashed the board, set up the ini and checked the log. Each part is marked.
- **Firmware**: `2026.11.24-release 2026-12-14T20:41:11 git:aad6748`, the build now in [firmware/](firmware/README.md). It has the same handoff code as the Pico Slim's `b82f919`.
- **Board**: ZuluSCSI Mini RP2040, USB serial `E66234B51F225629`, COM4. Flashed from the 2026-12-04 build with the console (`u`, `y`).
- **SCSI host**: Ensoniq ASR-10, mod OS r20, alone on its bus with the Mini
- **PC**: Windows 11; the app session's scripts and the Ensoniq app (branch with the hold support and the reopen rule)
- **Card setup**: 29 GB FAT32. Handoff drives `RE0_asr_link.img` (ID 0), `RE2_link.img` (ID 2), `CDR-4_AS_Archive.iso` (ID 4, read-only), `RE5_e16_link.img` (ID 5). `zuluscsi.ini`: `USBMediaHandoff = 1`, `EnableUnitAttention = 0`, `Debug = 1`, `EnableParity = 0`, and `USBMediaHandoffHoldTimeout = 60000`, added by the firmware session through the console's SD-card mode (`s`), without taking the card out.

### Results (app session)

| Test | Result |
|---|---|
| Boot | The ASR-10 probes IDs 5, 4, 2, 0 and boots the first disk with its OS. `RE2_link.img` had one, so it booted from ID 2. The app session wrote its link image (Link_r20b plus three large instruments, sha256 `71d42e00…4e7f`) to ID 0 and ID 2 over USB, 166 s each, read back identical, and used ID 2 as the link. Boot: `FILE 1 BLUES ORGAN`. |
| 05 test 6 with the hold, give at once | **pass**: `@EVENT scsi-wait id=2 cmd=0x25` 9.1 s after power-on, `result=given ms=2056`, boot and LOAD fine |
| The same, give after 30 s | **pass**: `result=given ms=32011`, boot and LOAD fine |
| App `zulu_hold_hw_test` (24 rounds of put 0.8 MB and erase on ID 2, the ASR-10 switched off and on mid-run) | **pass**, 2 of 2: all 48 operations, one give-back gap of about 9 s per run. The app's board check shows the hold as on. |
| App `zulu_link_hw_test`, `zulu_boot_hw_test` (delays 0, 2, 8 s) | **pass** |
| "cycle write ignore" (USB writes for 45 s, the ASR-10 switched off and on during them), 3 runs | **pass**: the event arrived live 14.2-14.5 s after the power cycle started, `@give` answered in 0.35-0.36 s after about 32 s more of writes. The slowest write 1.35-1.53 s. No sign of the USB reset seen with the Pico Slim. |

### Checked by the firmware session

- The log has the five holds with `result=given` (2056, 32011, 32187, 32007, 31820 ms) and no `WATCHDOG`, `@ERR`, SD or error line.
- `@status` before the tests: four drives `owner=scsi`, `hold_timeout_ms=60000`.

### Interpretation (firmware session)

- The hold works the same on the RP2040, as expected from the shared code.
- No USB reset in three runs on the Mini, against about one in four on the Pico Slim. Too few runs to say the Mini does not get it. Both boards take power from the SCSI bus; whether the difference comes from their power circuits is not known.

### Not tried

- The classic EPS and the EPS-16 Plus with this build.
- The other images on the card (ID 4 CD image, ID 5) in the tests.

### Attachments

- [reports/2026-12-14-mini-asr10-hold.log](reports/2026-12-14-mini-asr10-hold.log): the board's lines and the app session's notes from 20:47, paths shortened to `<scratchpad>`.

## 2026-12-21: EPS-16 Plus restarting while USB has its boot disk; TEST UNIT READY held with a new setting

- **Who**: the Ensoniq app session found the problem and ran the tests, and sent the results as messages. The firmware session read the code, made the setting and the test builds, flashed the boards and checked the traces. Each part is marked.
- **Firmware**: the problem with `b8ca1d2`. Test builds `2026-12-21T22:12:09 git:cf7cae2-dirty` (Pico Slim, `ZuluSCSI_Pico_2_DaynaPORT`, UF2 SHA-256 `9137abf1f017724924824a7fc41b242e1ff96aaf570de6c6b370149850234ea4`) and the same code for the Mini RP2040 (`ZuluSCSI_RP2040`, `d776799b954365d212ca1c02a22d7b6bf1e9517554aa6104158bfd31bfadf225`). Both built with `-DHANDOFF_HOLD_READY_CHECK_DEFAULT=1`, so the setting was on without a card change; in normal builds its default is 0. Then the release `2026-12-21T23:03:05 git:1f322f7` (normal build, the setting from the ini), see "With the release build" below.
- **Board and SCSI host**: Pico Slim on the EPS-16 Plus (mod r25, link disk ID 5, `RE5_link.img`; the EPS-16 Plus boots from the highest ID first). Mini RP2040 on the classic EPS (mod r20, link disk ID 0).
- **Card setup**: `USBMediaHandoffHoldTimeout = 60000`, `Debug = 1`.

### Observations (app session)

- With `b8ca1d2`: the app took ID 5 for 48 puts and erases of one file (about 1 s each) and sent the mod's REBOOT over MIDI 2 s in. The run went on without a pause and without `scsi-wait`; afterwards the EPS-16 Plus showed "trying to find OS" and needed a power cycle. The same test on the classic EPS with the Mini passed: a `scsi-wait`, a give, the classic booted.

### Interpretation (firmware session)

- On a drive USB has, `scsiDiskRefuseMediaAccess()` let TEST UNIT READY through, and `doTestUnitReady()` answered it at once with NOT READY, MEDIUM NOT PRESENT, as the drive counts as ejected. INQUIRY and REQUEST SENSE are answered before that check. Only the other commands were held. The EPS-16 Plus checks readiness before reading, took the answer as no drive and went on to the other IDs.
- New setting `USBMediaHandoffHoldReadyCheck` (see 02, "Holding a command until the media is back"): with it, TEST UNIT READY is held as well, and after the give answered as usual.

### Results (app session)

| Test | Result |
|---|---|
| EPS-16 Plus, the same REBOOT test | **pass**: TEST UNIT READY on ID 5, `@EVENT scsi-wait id=5 cmd=0x00`, `result=given ms=1232`; the EPS-16 Plus read ID 5 and booted r25. All 48 operations OK. A second run with the same result (1238 ms). |
| EPS-16 Plus switched on at its own switch during a take (90 rounds) | **pass**: `scsi-wait id=5 cmd=0x00`, `result=given ms=672`, booted, all 180 operations OK |
| EPS-16 Plus idle during a take of about 65 s, the user working its panel | **pass**: the panel acted normally. The trace has no SCSI selection during the take: an idle EPS-16 Plus sends no commands, so nothing is held. 120 operations OK. |
| Classic EPS on the Mini, the app's boot test and the REBOOT hold test | **pass**. The classic sends REQUEST SENSE and then READ(10) without TEST UNIT READY: `scsi-wait id=0 cmd=0x28`, given after 894 ms. So the new setting changes nothing there. |

### Checked by the firmware session

- The trace of the first run: TEST UNIT READY at 58966 ms, held, `Device close tray on ID 5` at the give, then reads of ID 5 and the EPS-16 Plus's scan of the other IDs.
- `@status` after each flash: `hold_timeout_ms=60000 hold_ready_check=1`, all drives `owner=scsi`.

### The serial output after a give (explained)

- In every run, what the board logged after a give reached the PC only at the app's next command: 0.6 s after an earlier give in each run, then 6.4 s three times on the Slim and 18.4 s on the Mini. Lines near the start of each delay were missing, the first one cut off.
- A diagnostic build (`-DZULUSCSI_USB_LOG_DIAG`, not committed) logged why the board did not send. It saw DTR go to 0 (`Serial.dtr()`, changed only by the PC's SET_CONTROL_LINE_STATE) 36-42 ms after each `@OK give`. Its send buffer was full, and there was no USB bus reset (no mount, unmount or suspend). So the PC had closed the port, and the board kept its lines until it was opened again, as designed.
- The cause, found by the app session in its code: the app closes COM5 after every give and opens it again for the next take. The reopen's `PurgeComm` threw away what Windows had already buffered, which explains the missing lines. The board's log buffer dropped nothing.
- No risk to the hold: the port is open while the app has a drive, and `@status` every 2.5 s keeps lines flowing then. The `scsi-wait` lines were on time in every run.

### With the release build

- Firmware `1f322f7`, built for the five environments the app bundles (`ZuluSCSI_RP2040`, `ZuluSCSI_Pico`, `ZuluSCSI_Pico_DaynaPORT`, `ZuluSCSI_Pico_2`, `ZuluSCSI_Pico_2_DaynaPORT`). The Pico Slim got `ZuluSCSI_Pico_2_DaynaPORT_handoff.uf2` (SHA-256 `0e9fcf98b3b9f7dce5cbed56822acdfe41eedd1fb39f404232895d4a7bf2b885`), the Mini `ZuluSCSI_RP2040_handoff.uf2` (`593349e58b51d8d0456907e88a9f25c7758a26cc7b36e682221b0b1a760d9067`).
- Card setup (firmware session): `USBMediaHandoffHoldReadyCheck = 1` added under `USBMediaHandoffHoldTimeout = 60000` in `[SCSI]` on both cards, in the console's SD card mode; nothing else changed. After the flash, `@status` showed `hold_ready_check=1` on both, which in a normal build comes from the ini.

| Test (app session) | Result |
|---|---|
| EPS-16 Plus, the REBOOT test over USB | **pass** |
| Classic EPS on the Mini, the REBOOT test | **pass** |
| EPS-16 Plus, the REBOOT test with take and give over Wi-Fi (`zuluscsi://wifi@<board>/5`, no key) | **pass**: `@EVENT scsi-wait id=5 cmd=0x00` reached the network client, its `@give` ended the wait (`result=given ms=418`); a 6.2 s pause, then the EPS-16 Plus booted r25. All 48 operations OK, 26 s in total (35 s over USB). |

- The app writes the setting in its card setup, reports `hold_ready_check` in its link check, and bundles the `1f322f7` builds (app pull requests 216 and 217).

### Not tried

- The ASR-10 with this setting.
- A take that is never given while the EPS-16 Plus restarts, and the EPS-16 Plus switched off during a held TEST UNIT READY. Both need someone at the EPS-16 Plus; the first is expected to hang it until a power cycle, as without the setting, only after the hold time.
- A load or save started on the sampler during a take with the setting on (expected to wait for the give).

### Attachments

- [reports/2026-12-21-e16-tur-hold.log](reports/2026-12-21-e16-tur-hold.log): the board's lines with the PC's receive times, EPS-16 Plus, from the give before the take to the retake after the boot.
- [reports/2026-12-21-eps-tur-hold.log](reports/2026-12-21-eps-tur-hold.log): the same for the classic EPS on the Mini.

## 2026-12-22: EPS-16 Plus switched off during a hold; the give reply and a bus freed for the restart

- **Who**: the Ensoniq app session ran the tests (the EPS-16 Plus switched with a remote-controlled plug, later runs without the user) and found both problems; the firmware session read the code, made the two changes and the builds, and flashed the board. Each part is marked.
- **Firmware**: the problems with the release `1f322f7`. Test builds of the Pico Slim (`ZuluSCSI_Pico_2_DaynaPORT`, normal builds, the ready check from the ini): `2026-12-22T00:09:25 git:92927cb-dirty` with the flush after a hold (UF2 SHA-256 `dd197b2b257737ceb0f415ae5ce51e1684077647cbe4bfacdaae427136708aea`), then `2026-12-22T00:18:03 git:92927cb-dirty` with the host watch as well (`4a78c2df8569c76d43162c127b0f4241dc9c5e92804914ae8b59a20def90e150`). Then the release `b5acf95` on both boards: Pico Slim `ZuluSCSI_Pico_2_DaynaPORT_handoff.uf2` (`8ad2629ecb05c57e0de5f70ceb72c631a7a2fa8d145aa24cc210320d825db7a4`), Mini RP2040 `ZuluSCSI_RP2040_handoff.uf2` (`54923d376e5cdad4629eedc95bbb1414e1b7a97e374f32dc8a29f123fdda7ffc`).
- **Board, SCSI host, card setup**: as in the report before this one: Pico Slim, EPS-16 Plus mod r25 with link disk ID 5, `USBMediaHandoffHoldTimeout = 60000`, `USBMediaHandoffHoldReadyCheck = 1`, `Debug = 1`. For the last two tests the Mini RP2040 on the classic EPS (mod r20, link disk ID 0), the same settings.

### Observations (app session), with `1f322f7`

- No give (take, REBOOT, the app stopped with the disk taken): `scsi-wait id=5 cmd=0x00`, `result=timeout ms=60000`, the EPS-16 Plus at PLEASE INSERT DISK. The next app start gave the disk back; after a power cycle the EPS-16 Plus booted. As expected.
- The EPS-16 Plus switched off during the hold, the give 3 s later, on again 30 s after: the give ended the hold (`ms=25970`), but the app's `@give` got no readable reply within 15 s. Only pieces of lines came, 1-3 s late.
- The same with the plug, on again 1 s after the give: `@OK give` arrived, but `WATCHDOG TIMEOUT, attempting bus reset` came 14.3 s after the give, and the EPS-16 Plus, switched on meanwhile, stopped at PLEASE INSERT DISK. On again 20 s after the give, it booted.

### Interpretation (firmware session)

- After the give the held TEST UNIT READY goes on: the board sends the status byte and waits for ACK in a loop that only a bus reset ends (`scsiPhy.cpp`). With the host off no ACK comes, and the main loop does not run: no serial commands, and the log goes out only from the watchdog interrupt, about once a second once the loop has been stuck for a second. The replies logged at the give, before that, were sent or not depending on timing; the app's reopen of the port after 2 s without a reply (`PurgeComm`) then dropped what had arrived.
- The board stays stuck until the watchdog's bus reset after 15 s. The EPS-16 Plus does not reset the bus at power-on: switched on before that, it found BSY asserted and gave up.
- Two changes (02, "Holding a command until the media is back"): the board sends what is waiting for the PC when a hold ends, before the command goes on; and `scsiPhyWatchHost()` resets the bus itself when the host has not answered the handshake for 1 s, and logs `@EVENT scsi-host-gone`.

### Results (app session)

| Test | Result |
|---|---|
| Flush only: plug off during the hold, give 3 s later, on 20 s after the give | **pass**: `@OK give` and `scsi-wait-end` at once (the app's give returned in 0.023 s), boot fine |
| Flush only: `zulu_hold` with the soft REBOOT, over USB and over Wi-Fi | **pass**, 48 of 48 operations each |
| Both changes: plug off during the hold, give 3 s later, on 1 s after the give (the case that failed) | **pass**: `@OK give` at once; MESSAGE IN and BUS FREE 1.0 s after the give; no watchdog reset; the EPS-16 Plus booted |
| Both changes: the same, on 20 s after the give | **pass** |
| Both changes: the same over Wi-Fi, one network connection kept open | **pass**: `@EVENT scsi-host-gone` 1.0 s after `@OK give`, the EPS-16 Plus booted |
| Both changes: `zulu_hold` with the soft REBOOT, over USB and over Wi-Fi | **pass**, 48 of 48 each, no `scsi-host-gone` and no watchdog line |
| Release `b5acf95`, classic EPS on the Mini: `zulu_hold` with the soft REBOOT | **pass**: `scsi-wait id=0 cmd=0x28`, given after 446 ms, 48 of 48, the classic booted. No `scsi-host-gone` and no watchdog line: the watch stays quiet with a held READ(10) and its data phase. |
| Release `b5acf95`, classic EPS on the Mini: READ(10) held, plug off, give 3 s later, on 0.8 s after the give | **pass**: `@OK give` at once (the app's give took 0.013 s); the classic booted and answered 23 s after power-on |
| Release `b5acf95`, classic EPS on the Mini: the same with the serial port kept open through the give, plug on 6.8 s after the give | **pass**: `@OK give` and `scsi-wait-end` at 420153 ms, then the bus reset and `@EVENT scsi-host-gone` at 421163-421164 ms, 1.0 s after the give with the classic still off. The held READ(10) was before its data phase (the boot's first read of block 2). The classic booted and answered 23 s after power-on. |

- Classic, checked by the firmware session: the board's lines from 0.1 s to 8.4 s after the give are lost (the classic's boot output while the port was closed). At 8.4 s after the give the classic was already reading ID 2 and ID 0, and the log goes on to 19 s after the give without a watchdog line, so the bus was freed well before the watchdog's 15 s. Whether by the watch or by the classic resetting the bus at power-on is not in the remaining lines; the next run, with the port kept open, shows the watch freeing the bus 1.0 s after the give, before the classic was switched on.
- Over USB the `scsi-host-gone` line was not seen: the app closes the port after a give, and the EPS-16 Plus's boot output filled the 16 kB log buffer before the next open.
- The app now waits 20 s for a give reply before reopening the port, and then asks `@status` (app session, branch `zulu-give-stuck-bus`).

### Not tried

- The ASR-10 with these builds.
- A host that answers slowly on purpose; none of the samplers does.

### Attachments

- [reports/2026-12-22-e16-host-watch-usb.log](reports/2026-12-22-e16-host-watch-usb.log): the board's lines with the PC's receive times, from the give to 20 s after, the case that failed before (plug on 1 s after the give), over USB.
- [reports/2026-12-22-e16-host-gone-wifi.log](reports/2026-12-22-e16-host-gone-wifi.log): the app session's test output of the same case over Wi-Fi, with the network lines.
- [reports/2026-12-22-eps-host-watch.log](reports/2026-12-22-eps-host-watch.log): the board's lines from the give to 20 s after, classic EPS with the release, plug on 0.8 s after the give.
- [reports/2026-12-22-eps-host-gone-usb.log](reports/2026-12-22-eps-host-gone-usb.log): the app session's test output and the board's lines, classic EPS with the release, the port kept open through the give.


## 2026-12-22: ASR-10 with the release b5acf95: the hold and the app's restart tests pass; the ready check does not come into play; the boot scans every ID before it loads

- **Who**: the Ensoniq app session ran the tests and sent the results as a message; the firmware session checked the board's lines in the logs. Each part is marked.
- **Firmware**: the release `b5acf95` on the Pico Slim (`ZuluSCSI_Pico_2_DaynaPORT_handoff.uf2`, SHA-256 as in the report before this one).
- **Board**: ZuluSCSI Pico Slim (Pico 2 W), over USB.
- **SCSI host**: ASR-10 with mod OS r23 (base 3.53, build "2026-12-21 r23").
- **PC**: Windows 11, the Ensoniq app's hardware tests `zulu_boot_hw_test` and `zulu_hold_hw_test`.
- **Card setup**: `RE0_asr_link.img` (100 MB, ASR OS r23 in entry 0) at ID 0, `ZP1_handoff_test.img` at ID 1, `RE2_E16TEST.img` at ID 2, `CDR-4_AS_Archive.iso` at ID 4 (read-only). The EPS-16 Plus link disk `RE5_link.img` was moved out of the way for these tests. `USBMediaHandoffHoldTimeout = 60000`, `USBMediaHandoffHoldReadyCheck = 1` (`hold_ready_check=1` in `@status`), `Debug = 1`.
- **Boot-order run** (07:41-07:50): `RE7_boottest.img` at ID 7 as well, a copy of `RE0_asr_link.img` with the stock OS 3.53 installed in its entry 0 by the app (take and give of ID 7). ID 0 kept the mod OS r23.

### Results (app session)

| Test | Result | What was seen |
|---|---|---|
| `zulu_boot`: the link read once a second through a soft REBOOT | **pass** | 10 reads, 8 refused by the app with "The sampler does not answer over MIDI" while the ASR restarted; reads worked again about 20 s after the restart, link check OK. Nothing was held: the app takes the disk only after the sampler answers. |
| `zulu_hold`: puts and erases of entry 6 (`SADOWSKY.efe`) through a soft REBOOT | **pass** | 48 of 48 operations. `[305964ms] @EVENT scsi-wait id=0 cmd=0x25 timeout_ms=60000`, then `[307464ms] @EVENT scsi-wait-end id=0 result=given ms=1500`; the ASR booted r23. No `scsi-host-gone`, no watchdog line. |
| Boot order with an OS at ID 7: soft REBOOT from r23 | ASR at ID 7's OS | The ASR came back to its Load page but answered no SysEx. Stock 3.53 has SYS-EX off by default, so this points to the stock OS from ID 7. |
| Boot order with an OS at ID 7: plug cycle, serial log | **ID 7 first** | Selections: ID 7 19 times, ID 0 7, ID 1 6, ID 2 7, ID 4 7. Blocks read: ID 7 393 (the OS), ID 0 3, ID 1 1, ID 2 3, ID 4 3. |
| Restore: `RE7_boottest.img` moved out of the way, plug cycle | as expected | The ASR boots mod r23 from ID 0 again. |

- The first copy of `RE7_boottest.img` was cut short when the PC went to sleep. `@status` then showed `id=7 unavailable=not-contiguous`, and the board refused to hand that image to USB (02, the `not-contiguous` reason). A second copy, made with Windows `Copy-Item`, was contiguous.

### Checked by the firmware session

- During the take in `zulu_hold`, the ASR's boot goes through the IDs from the highest down: 4, 2, 1, then 0. For each ID: REQUEST SENSE, INQUIRY, REQUEST SENSE, READ CAPACITY, TEST UNIT READY, then one or two READ(10)s. IDs 4, 2 and 1 are not taken and are answered GOOD.
- On the taken ID 0, READ CAPACITY comes before TEST UNIT READY. The board holds the READ CAPACITY, so the ASR sends no TEST UNIT READY to ID 0 during the hold. There is no `scsi-wait … cmd=0x00` in either log. With the ASR-10, `USBMediaHandoffHoldReadyCheck` changes nothing.
- After the give, the held READ CAPACITY completes, and the boot's READ(10)s on ID 0 follow within 35 ms (`[307495ms]` onwards).
- No `@ERR`, no `Command … refused`, no bus reset and no `WATCHDOG` line in either log.
- Boot-order log (plug cycle, 9 s of board output): the ASR first goes through every ID from the highest down, 7, 4, 2, 1, 0, with the same commands per ID as above. It reads blocks 2 to 4 of each disk (only block 2 of ID 1, the test pattern image). Only then does it go back to ID 7, for 12 more selections, and reads the OS from there. The selection counts agree with the app session's.

### Interpretation

- The host watch (`scsiPhyWatchHost`) stayed quiet with a live ASR-10. It has now been seen quiet on all three samplers with a held command, and has fired only with the host switched off.
- Boot order: the ASR scans every ID first, highest down, and then loads the OS from the highest ID whose disk has an OS in entry 0. With an OS at ID 7 and at ID 0, it loaded from ID 7.
- Earlier, while the tests were being set up, the app session saw one more case. With `RE5_link.img` (EPS-16 Plus mod OS r25 in entry 0) at ID 5, the ASR stopped at PLEASE INSERT DISK. With that disk removed and the ASR OS at ID 0, it booted r23 from ID 0, past ID 4, ID 2 and ID 1, which have no OS. So another model's OS at a higher ID stops the boot; the ASR does not fall back to a lower ID. The EPS-16 Plus link disk at ID 5 and the ASR's at ID 0 cannot both be on the bus when the ASR boots.
- The ASR's own steps are in the app session's study note "SCSI boot order.md" (jforsten/ensoniq_study pull request 156).

### Not tried

- An ASR-10 switched off during a hold (the case of the report before this one).
- The hold over Wi-Fi with the ASR-10.
- The Mini RP2040 with the ASR-10.
- The boot order with an ASR OS at a higher ID and another model's OS at a lower ID.

### Attachments

- [reports/2026-12-22-asr-zulu-boot.log](reports/2026-12-22-asr-zulu-boot.log): the app's `zulu_boot` test output with the board's lines, paths shortened to `<app>`.
- [reports/2026-12-22-asr-zulu-hold.log](reports/2026-12-22-asr-zulu-hold.log): the app's `zulu_hold` test output with the board's lines, paths shortened to `<app>`.
- [reports/2026-12-22-asr-boot-id7.log](reports/2026-12-22-asr-boot-id7.log): the board's raw serial output during the plug cycle with an OS at ID 7 (`Debug = 1`, no ini lines).
- Photos of the ASR's display were taken. They are not in the repository.
