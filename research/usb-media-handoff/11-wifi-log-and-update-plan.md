# Log and firmware update over Wi-Fi: findings and plan

A plan. Written 2026-12-23 at the user's request, for the user to decide
on, for the Ensoniq app session (the client side), and for whoever builds
it. Based on `feature/wifi-handoff` at `32eeee6`.

Status 2026-12-24: the user has answered the open questions (see
"Answers" at the end). Step 1, the log commands, is written and builds;
it has not run on a board yet. "Step 1 as built" below gives the final
wording, which differs from Part 1 in a few places. Steps 2 to 5 are not
started.

Why: the Pico Slim now runs on the EPS-16 Plus from SCSI termination power,
with no USB cable. Only the Wi-Fi handoff (TCP port 4321) reaches it. Today
its full log and a firmware update both need the USB cable or the SD card
taken out.

In short:

- **Log**: two new network commands. One reads the log the board keeps in
  memory, the other reads the log files on the card. One more switches
  debug logging on and off until the next start. About 2 days of work,
  little risk.
- **Firmware update**: the client sends the `.bin`; the board checks it,
  writes it to the card and restarts. The installer already on the board
  (the bootloader) puts it into flash. About 3 to 4 days of work. The risk
  is a new firmware that starts but has no working Wi-Fi: then only USB or
  the card can bring the board back. The plan guards against that with a
  check of the file, and offers an automatic way back as a later step.
- **Before both**: test the key (`WiFiMediaHandoffKey`), which has never
  been tried, and stop sending it as plain text.

## What exists today

### The log

- The board keeps the last 16 kB of log text in RAM (`LOGBUFSIZE`, a ring
  in `ZuluSCSI_log.cpp`). The ring lives in RAM that a restart does not
  clear: after a watchdog restart or a crash it still holds the text from
  before, together with the bootloader's lines.
- `log_get_buffer(&pos, &available)` reads it from any position. It counts
  every byte ever logged, so a reader can resume where it stopped. When the
  reader has fallen more than 16 kB behind, it skips forward to the next
  line start.
- The log goes to `zululog.txt` on the card. With `Debug = 0` that happens
  at most once a second; with `Debug = 1` after every SCSI command. At start the
  previous file becomes `zululog_prev.txt` (setting `LogRotate`). After a
  crash the ring is written to `zuluerr.txt`.
- Over Wi-Fi the client gets only the `@` lines today: the replies to its
  own commands and all events. They come through a hook at the end of each
  `logmsg()` (`log_set_line_hook`). Debug lines (`dbgmsg()`) never go
  through that hook.
- **What the log may contain**: the Wi-Fi network name (SSID), the board's
  IP and MAC addresses, the image file names, and with `Debug = 1` every
  SCSI command. The Wi-Fi password and `WiFiMediaHandoffKey` are written
  only as "is set" or "is empty" (`log_gets_password`). `zuluscsi.ini`
  holds the password in plain text, so it must never be readable over the
  network.

### The firmware update from the card

- The first 128 kB of flash hold a small installer, the bootloader. It runs
  at every start, including a restart from software. On the Slim it is
  104,756 of 131,072 bytes.
- It looks in the card's root for a file whose name starts with the build's
  name (`ZuluSCSI_Pico_2_DaynaPORT`) and ends in `.bin`, and takes the first
  one it finds. It writes the main firmware page by page (4 kB). It checks
  each page after writing it, and checks that the image starts like
  firmware: one byte each of the first two entries of its vector table.
  It never rewrites itself.
- On success it deletes the file. On failure it renames it to `.bad`. If
  the power goes during the writing, the file is still there, and the next
  start tries again from the beginning. So a power cut while flashing does
  not lose the board, as long as the card stays in.
- What it does not check: which board or build the file was made for,
  other than by the file name. A file named right but built without Wi-Fi
  would be installed, and the board could then no longer be reached over
  Wi-Fi.
- The main firmware has a second way in: a `ZuluSCSI-FW*.zip` package in
  the root. It unpacks the matching `.bin`, checks its CRC, deletes the
  package and restarts (`firmware_update()`, then `spin_for_reboot()`). That
  restart already does what a Wi-Fi update needs: it closes the images,
  saves the log, flushes the card and restarts through the watchdog.
- The Slim's firmware `.bin` is 822,620 bytes. The bootloader takes up to
  1 MB.
- **Not tried on the Slim**: no update from the card has been done on this
  board yet, by us or reported by others. All installs so far went through
  USB and a `.uf2` file.

### The network side

- One TCP client at a time. Text lines, plus binary data framed by a
  `@DATA ... bytes=<n>` line before it and an `@OK ... crc32=<hex>` line
  after it (`@read`). `@write` sends its bytes right after the command line.
- Replies of the network-only commands are queued (`txt_send`). They do not
  go through the log, so sending them never logs anything.
- 4 kB for queued text, 8 kB buffer for SD data (`g_buf`), 11,680 bytes of
  TCP send buffer (lwIP `TCP_SND_BUF`).
- Measured over Wi-Fi: 1.0 to 1.3 MB/s for image data (10-handoff-speed.md).
- `@HELLO` gives `version=1`, `platform=` and `auth=`. Neither `@HELLO` nor
  `@status` gives the firmware's version or git revision.
- Clients are told to ignore `key=value` fields they do not know
  (03-pc-tool-protocol.md). So new fields can be added at the end of a line
  without a new protocol version.
- With `WiFiMediaHandoffKey` set, only `@auth <key>` and `@quit` work until
  the key has been sent. The key travels as plain text, and this has never
  been tested (09-wifi-handoff.md, "Tested"). A wrong key gets an answer at
  once and the connection stays open, so there is no limit on guesses.
- RAM: 486,056 of 524,288 bytes are used by fixed data in the release
  `b5acf95` build, so about 38 kB are free.

## Part 1: the log over Wi-Fi

### Proposed commands

All three work over Wi-Fi only, and need the key if one is set. The
replies are queued text and are not logged, so reading the log cannot fill
the log.

**`@log [from=<pos>]`**: read the log in RAM.

```
@log from=0
@DATA log from=1532 bytes=11204 lost=1532 end=16736
<11204 bytes of log text>
@OK log next=12736 end=16736
```

- `from` is a byte count since the start (default: the oldest text still
  in RAM). `lost` says how much was overwritten before it could be read.
  `end` is how far the log has come.
- One reply sends at most what fits into the TCP send buffer at that
  moment (about 11 kB). The board copies the text in one go, so the log
  cannot overwrite it while it is being sent. The client repeats with
  `from=<next>` until `next` equals `end`.
- No CRC: the bytes come from RAM, and TCP checks them on the way.
- Live view: the client asks again every second or so with the last
  `next`. During a burst (a sampler starting up with `Debug = 1` fills
  16 kB in a few seconds) text can be lost; `lost` shows how much, and the
  file on the card has it all.

**`@logfile name=<file> [offset=<n>] [count=<bytes>]`**: read a log file
from the card.

```
@logfile name=zululog.txt offset=0 count=65536
@DATA logfile name=zululog.txt offset=0 bytes=65536 size=231877
<65536 bytes>
@OK logfile name=zululog.txt offset=0 bytes=65536 crc32=1c2b3a4d ms=71
```

- Only these names: `zululog.txt`, `zululog_prev.txt`, `zuluerr.txt`, and
  the files in `zuluscsi_log/`. Anything else gets
  `@ERR logfile reason=not-allowed`, so `zuluscsi.ini` (with the password)
  and the images stay out of reach.
- The same steps as `@read`: 8 kB from the card at a time, between SCSI
  commands.
- This is the way to the log from before a crash or a watchdog restart:
  `zululog_prev.txt` and `zuluerr.txt`.

**`@debug [0|1]`**: switch debug logging on or off until the next start or
card change; without an argument, just tell.

```
@debug 1
@OK debug value=1 ini=0
```

- `ini` is what `zuluscsi.ini` says, which comes back at the next start.
  Debug logging is not saved.

`@status` gets one more field at the end: `log_end=<n>`.

### Cost and risk

- RAM: no new buffer. The text goes straight from the ring into lwIP's send
  buffer, and the file reads use the existing 8 kB buffer. Under 200 bytes.
- `Debug = 1` itself: every SCSI command adds about ten log lines and a
  write of `zululog.txt`. All sampler tests so far ran with `Debug = 1`
  without trouble, but its cost to transfer speed has not been measured.
- Reading the log during an image transfer slows that transfer. The board
  does one thing at a time per connection, so a `@log` waits until a
  running `@read` or `@write` has finished.
- Not proposed: the board sending new log text on its own (a "follow"
  mode). It would lose a little less text in bursts, but unasked binary
  data between replies would break clients that send a command and wait
  for its reply. It could be added later as an option per connection.
- Not proposed: a bigger RAM log. 32 kB instead of 16 kB would cost 16 of
  the 38 kB that are free.

## Part 2: firmware update over Wi-Fi

### The idea

The client sends the `.bin`; the board checks it and writes it to the card
under a temporary name. Only on a separate command does the board give the
file the name the bootloader looks for, and restart. The bootloader
installs it, and the client then reads the new version from `@HELLO`.

### Proposed commands

**`@fwput bytes=<n> crc32=<hex>`**, followed at once by the `n` bytes of
the `.bin` (as with `@write`).

```
@fwput bytes=822620 crc32=8ad2629e
<822620 bytes>
@OK fwput bytes=822620 crc32=8ad2629e env=ZuluSCSI_Pico_2_DaynaPORT git=1a2b3c4 ms=2210
```

- The board writes to `zulufw.tmp`. Neither the bootloader nor the start-up
  check looks at that name: it does not start with "zuluscsi" or end in
  `.bin`.
- The space is reserved first (`preAllocate`), so a full card is found at
  once. The data that follows is still taken in and dropped, as with
  `@write`, so the connection stays usable.
- While the data comes in, the board works out the CRC and checks the
  image:
  1. The size is between 128 kB and 1 MB.
  2. The start of the vector table after the bootloader looks like the
     bootloader expects (the same test the bootloader makes).
  3. **The build mark.** Each build gets one new constant text, for example
     `ZULUFWID1 env=ZuluSCSI_Pico_2_DaynaPORT wifiupdate=1 git=1a2b3c4`.
     The board searches the main part of the file for it, and refuses a
     file without the mark, with a different `env`, or without
     `wifiupdate=1`. This keeps out a file for another board, and a build
     without the Wi-Fi handoff that would cut the board off.
- At the end the board reads the file back from the card and checks its
  CRC against the client's. Only then does it answer `@OK fwput`.
- Errors: `@ERR fwput reason=<r>` with `disabled`, `auth-required`,
  `bad-size`, `card-full`, `sd-write`, `crc`, `bad-image`, `no-mark`,
  `wrong-board`, `no-wifi-update`, or
  `other-firmware name=<file>`. The last one means a firmware file or
  package is already in the card's root (see below). The temporary file is
  deleted after any error.

**`@fwinstall crc32=<hex>`**: install the file sent with `@fwput` and
restart.

```
@fwinstall crc32=8ad2629e
@OK fwinstall restart_ms=1000
```

- Refused (`@ERR fwinstall reason=<r>`) with `no-file`, `crc` (the file on
  the card no longer matches), `media-taken` (USB or the network owns an
  image), `hold` (a SCSI command is being held), or `scsi-busy` (the SCSI
  host sent a command in the last 2 s, like the take's quiet time).
- Then: rename `zulufw.tmp` to `ZuluSCSI_Pico_2_DaynaPORT_wifi.bin`, write
  `zulufw.txt` with the git revision from the mark, answer, close the
  connection, and restart through the existing clean restart path
  (`spin_for_reboot`).
- After the restart the main firmware compares its own revision with
  `zulufw.txt`, deletes that file, and reports the result.

**`@HELLO` and `@status` get new fields** at the end, with the protocol
staying at `version=1`:

```
@HELLO zuluscsi-media-handoff version=1 platform=ZuluSCSI_Pico_2_DaynaPORT auth=required caps=log,logfile,debug,fw git=1a2b3c4 build=2026-12-23T10:00:00 fwupdate=ok
```

- `caps` lists the new commands. Without it, the firmware is older than
  this plan, and the app hides the log and update buttons.
- `fwupdate` is `ok` (the revision now running is the one installed),
  `failed` (another revision is running, or a `.bad` file was left), or
  missing (no update since the last start).
- The same `git`, `build` and `fwupdate` fields at the end of `@OK status`,
  so a USB client sees them too.

### Settings

```ini
WiFiFirmwareUpdate = 1   ; default 0: @fwput and @fwinstall answer reason=disabled
```

The proposal: allow the update only with `WiFiMediaHandoffKey` set as well.
Without a key, anyone on the same network could install any firmware.

### Safety, step by step

| Moment of a power cut, or an error | What happens | Way back |
|---|---|---|
| During `@fwput` | `zulufw.tmp` is incomplete; nothing else changes. Deleted at the next start. | none needed |
| After `@fwput`, before `@fwinstall` | The checked file waits; the bootloader ignores it. Deleted at the next start. | none needed |
| During the rename | One of the two names exists. With the new name, the next start installs the file, which was already checked. | none needed |
| While the bootloader writes the flash | Main firmware half written; the file is still on the card; the next start tries again. | automatic, if the card stays in |
| After the writing, before the file is deleted | The next start writes the same file again, then deletes it. | none needed |
| The new firmware starts, but has no working Wi-Fi or crashes | Not detected by the bootloader. | USB or the card only; Step 5 adds an automatic one |

- **The sampler during the restart.** The board leaves the SCSI bus while
  the bootloader writes, probably several seconds (the time to erase and
  write about 170 flash blocks of 4 kB; to be measured). On the EPS-16 Plus the Slim gets its
  power from the sampler, so the sampler has to stay on. An idle EPS-16
  Plus sends no SCSI commands; what it does when a load comes during those
  seconds is not known. So the app should ask for an idle sampler, and the
  board refuses while the SCSI host is busy.
- **Switched off during the writing.** The next time the sampler is
  switched on, the bootloader writes again before the board answers on
  SCSI, and the sampler may then fail to find its system disk. Switching it
  off and on once more after about half a minute should work. This needs a
  test.
- **Old files in the root.** The bootloader takes the first matching
  `.bin`; a read-only one it cannot delete, so it would install it at every
  start. A `ZuluSCSI-FW*.zip` package would be unpacked after the install
  and replace it. So `@fwput` refuses while such a file exists, with its
  name. `.bad` files and files for other boards do not matter.
- **The first time.** The firmware that runs now (`b5acf95`) has no
  `@fwput`. The first build with it has to be installed through USB or the
  card, like before.

## Part 3: the key first

`WiFiMediaHandoffKey` is the only protection, and it has never been tried.
It also goes over the air as plain text: on a WPA2 home network, anyone
who knows the Wi-Fi password can read it from the traffic.

Proposed, before the update commands exist:

1. Test the key as it is: commands refused before `@auth`, a wrong key,
   the right key, events and `@` lines kept back before `@auth`.
2. Stop sending the key itself. `@HELLO` gets a random `nonce=<hex>`; the
   client answers `@auth hmac=<hex>`, an HMAC-SHA256 of the nonce with the
   key. The RP2350 computes SHA-256 in hardware (the Pico SDK's
   `pico_sha256`). `@auth <key>` keeps working for older clients unless
   `WiFiMediaHandoffKeyPlain = 0`.
3. Make guessing slow. Today a wrong key is answered at once and the
   connection stays open, so a device on the network can try keys as fast
   as it likes. Proposed, for `@auth <key>` and `@auth hmac=` alike:
   - After a wrong key the board waits 1 second before it answers:
     `@ERR auth reason=bad-key tries-left=<n>`. The wait is a timer in the
     connection's state, not a pause: the SCSI side keeps running, and
     lines that arrive in the meantime wait their turn.
   - After the third wrong key on a connection the answer is
     `tries-left=0` and the board closes the connection.
   - For 10 seconds after such a close, `@auth` on any connection is
     answered `@ERR auth reason=locked seconds=<n>` without checking the
     key. Reconnecting therefore does not give fresh tries at once: at
     most 3 tries every 13 seconds or so.
   - Each wrong key is logged as today, with the client's address added;
     the key the client sent is not logged.
   - The right key is answered at once, as today. The app never sees the
     limit unless its stored key is wrong.
   This slows guessing to about 20,000 tries a day, so the key still needs
   to be long: the setup notes should recommend at least 12 random
   characters.
4. The firmware file itself stays unsigned: whoever has the key can
   install any firmware that carries the right mark. That seems enough for
   a device on a home network; signing would need a key pair and a
   bootloader that checks it.

## The steps in order

| Step | What | Size | Risk | Needs the sampler |
|---|---|---|---|---|
| 0 | Install a `.bin` on the Slim from the card, with the USB cable in (copy it in console `s` mode, power off and on). Measure how long the bootloader writes. | an hour, no code | low: USB is the way back | no |
| 1 | `@log`, `@logfile`, `@loglist`, `@debug`, `caps`, `git`, `build`. Written and built 2026-12-24, not run yet | about 2 days | low | only for the debug-volume test |
| 2 | The key: test it, then the HMAC exchange and the limit on wrong keys | about 1 day | low | no |
| 3 | `@fwput` with the build mark and all its checks, no install yet | about 2 days | low: nothing is installed | no |
| 4 | `@fwinstall`, `zulufw.txt`, `fwupdate=` | about 1 day | medium: the first real installs | yes, for the restart under a running sampler |
| 5 (optional) | Way back: before an install the main firmware copies itself to `zulufw_prev.bin`; the bootloader installs it again when the new firmware has not confirmed a good start within three starts | about 2 days | medium: the bootloader changes, so this needs one install through USB | yes |

Steps 1 and 2 are independent of the rest and are useful on their own.
Step 4 should only be built once Step 0 has shown that the bootloader works
on this board.

## Tests

Without a sampler, on the bench with the Slim on USB (USB as the way back,
and its serial port to watch):

- `@log`: from 0, from the middle, from a point that has been overwritten
  (`lost`), and while lines are being logged; a slow client.
- `@logfile`: each allowed file, offsets past the end, a forbidden name
  (`zuluscsi.ini`, an image, `../`), a file of several MB.
- `@debug 1` and `@debug 0`, and that the next start goes back to the ini.
- The key: the four cases of Part 3, with the old and the new client.
- Wrong keys: the 1-second wait (and that the SCSI side is not held up
  by it), `tries-left` counting down, the close after the third, `locked`
  on a new connection within 10 seconds, and the right key working again
  after them.
- `@fwput`: a good file; a wrong CRC; a file cut short; the plain Pico 2
  build (no Wi-Fi); a file for the RP2040; a file from before the mark;
  a full card (a small test card); another `.bin` in the root; the
  connection dropped half way.
- `@fwinstall`: a good install, then `fwupdate=ok`, and the new `git` in
  `@HELLO`; USB power pulled while the bootloader writes, then the retry;
  `media-taken` and `scsi-busy` refusals.

With a sampler:

- `Debug = 1` and `@log` polled every second while the sampler starts and
  loads: how much is `lost`, and whether loads and transfers stay as fast.
- `@fwinstall` with an idle EPS-16 Plus on termination power only, then a
  load from the sampler. The same with the classic EPS and the ASR-10.
- The sampler switched off while the bootloader writes, then switched on.

## What the app needs

- Read `caps` from `@HELLO`. Show the log and update functions only when
  they are listed.
- **Log view**: repeat `@log from=<next>` about once a second while the
  view is open, and show `lost` as a gap. A "save" button that fetches
  `zululog.txt` with `@logfile` in 64 kB pieces, and `zululog_prev.txt`
  and `zuluerr.txt` after a crash or watchdog restart. A debug switch that
  sends `@debug 1|0` and says that it lasts until the next start.
- **Update**: the `.bin` from the app's firmware bundle for the board's
  `platform`. Send `@fwput` with its size and CRC-32. On `@OK`, show the
  `git` it reports and ask the user to keep the sampler idle and switched
  on. Then `@fwinstall`, wait about 30 s, reconnect, and check `git` and
  `fwupdate=ok` in `@HELLO`. Explain each `reason=` of the errors in words.
- The key, with the HMAC answer once Step 2 is done. On
  `reason=bad-key` the app should not retry by itself: it shows
  `tries-left` and asks for the key. On `reason=locked` it waits the
  given seconds.
- The app's firmware bundle will need the build mark in the files, so
  bundles made before Step 3 cannot be sent over Wi-Fi.

## Step 1 as built

Written 2026-12-24 in `src/ZuluSCSI_wifi_handoff.cpp`, `src/ZuluSCSI_log.cpp`
and the `@status` line of `src/ZuluSCSI_usb_handoff.cpp`. Builds for
`ZuluSCSI_Pico_2_DaynaPORT` (RAM 489,040 of 524,288 bytes, 3 kB more than
`b5acf95`) and `ZuluSCSI_RP2040`, with no new warnings. Not run on a board:
the Slim is in use, and nothing is flashed until the user is at the PC.

Differences from Part 1:

- `@log` sends at most 8 kB per reply (the existing `g_buf`), not the TCP
  send buffer. The text is copied into `g_buf` at once and sent from there.
- `@log` with `from` past the end (a position from before a power cycle,
  which starts the log anew) gets `@ERR log reason=past-end end=<n>`; the
  client then asks again without `from`.
- `@logfile` errors name the file: `@ERR logfile name=<file>
  reason=<r>`, with `not-allowed`, `no-card`, `not-found`, `sd-read`, or
  `out-of-range size=<n>` for an offset past the end. Without `count`, the
  rest of the file is sent. A read error during the transfer is reported
  as for `@read`: the promised bytes come as zeros, and the closing line is
  `@ERR logfile name= offset= bytes= reason=sd-read`.
- New `@loglist`: one `@LOGFILE name=<file> size=<n>` line per file
  `@logfile` may read, then `@OK loglist count=<n> more=0|1`. At most 40
  files of `zuluscsi_log/` are listed (`more=1` if there are others); the
  app cannot otherwise know the numbered names there.
- `@debug` lasts until the next start. A card change keeps it unless the
  ini sets `Debug`. A change is logged as a plain line.
- `caps=log,logfile,loglist,debug` for now; `fw` comes with Step 3.
- `@OK status` gets `git=`, `build=` and `log_end=` at the end, over the
  serial port too.
- A bad argument to any of them gets `@ERR <command> reason=bad-argument`;
  without the key, `reason=auth-required` as for the other commands.

## Answers (2026-12-24)

Given by the user through the Ensoniq app session. The limit on wrong
keys (Part 3, item 3) was asked for by the user directly in the firmware
session.

1. The update needs `WiFiMediaHandoffKey` set plus
   `WiFiFirmwareUpdate = 1`: yes.
2. Step 5, the automatic way back, is part of the first version. The first
   build with `@fwput` has to go on through USB or the card anyway, so one
   USB visit covers the bootloader change too.
3. Step 0: yes, but only when the user is at the PC with USB connected.
4. The sampler on but idle during the restart: fine. The app asks the user
   first.
5. The log commands work over Wi-Fi only, not the serial port.

Also asked: as few installs on the Slim as possible, as it normally has no
USB. Build and test as much as possible on the bench, then install once.

## Open questions (as asked on 2026-12-23)

1. Is it acceptable that the update needs `WiFiMediaHandoffKey` set, plus
   `WiFiFirmwareUpdate = 1`?
2. Should Step 5 (an automatic way back) be part of the first version, or
   only if a bad install happens in practice? It costs one install through
   USB, because the bootloader changes.
3. May Step 0 be done now: copy the current `.bin` to the Slim's card and
   power it off and on with the USB cable in? This is a firmware install,
   though of the same version.
4. During the restart the sampler stays on but must be idle. Is that fine
   for how the EPS-16 Plus is used, or should the board wait for the
   sampler to be quiet for longer than 2 s?
5. Should the log commands also work over the USB serial port? There the
   whole log already streams, so the proposal is Wi-Fi only.
