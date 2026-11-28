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
