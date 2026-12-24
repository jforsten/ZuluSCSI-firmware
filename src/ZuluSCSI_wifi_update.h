/**
 * Copyright (c) 2026 Juha Forsten
 *
 * ZuluSCSI™ firmware is licensed under the GPL version 3 or any later version.
 *
 * https://www.gnu.org/licenses/gpl-3.0.html
 * ----
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 **/

// The rarely run parts of the Wi-Fi media handoff, kept in flash rather than
// RAM (see rp23xx-template.ld): the key's HMAC check and the firmware update
// over Wi-Fi ("@fwput", "@fwinstall"). The protocol is in
// research/usb-media-handoff/11-wifi-log-and-update-plan.md.
//
// Files on the card:
//   zulufw.tmp       a firmware being received or checked; deleted at start
//   <BUILD_ENV>_wifi.bin   the checked firmware, for the bootloader to install
//   zulufw_prev.bin  a copy of the firmware that ran before the install
//   zulufw.txt       the install's state, read by the bootloader too:
//                    "state=pending|rolledback", "tries=<n>", "git=<new>",
//                    "prev=<old>", one per line

#pragma once

#include <stdint.h>
#include <stddef.h>
#include "ZuluSCSI_wifi_handoff.h"

#ifdef HAS_WIFI_MEDIA_HANDOFF

#define WIFI_FW_TMP_FILE "zulufw.tmp"
#define WIFI_FW_PREV_FILE "zulufw_prev.bin"
#define WIFI_FW_STATE_FILE "zulufw.txt"

// HMAC-SHA256 of msg with key, as 64 lowercase hex digits and a null
void wifiHmacSha256Hex(const char *key, const char *msg, char out[65]);

// Comparison of two strings that takes the same time wherever they differ
bool wifiSecretEquals(const char *a, const char *b);

// At start, with the card mounted: delete a left-over zulufw.tmp and settle
// what an earlier install left in zulufw.txt
void wifiFwStartupCheck();

// A client has connected over Wi-Fi: a firmware installed over Wi-Fi works
// well enough, and the bootloader no longer needs to put the old one back
void wifiFwConfirm();

// " fwupdate=<result>" for "@HELLO" and "@status", or "" with no update since
// the start. Results: pending (installed, no client yet), ok, failed (the
// new firmware is not running), rolled-back (the bootloader put the old
// firmware back)
const char *wifiFwStatusField();

/* "@fwput": the board receives the file, writes it to zulufw.tmp and checks it */

// Before the data: nullptr if it can be taken in, else the reason.
// "bad-size", "no-card", "other-firmware name=<file>", "card-full", "sd-write".
const char *wifiFwPutBegin(uint32_t bytes);

// The next piece of the data, in order
void wifiFwPutData(const uint8_t *data, uint32_t len);

// All data received, its CRC as received: close the file and start reading
// it back. nullptr to go on with wifiFwVerifyStep(), else the reason.
const char *wifiFwPutEnd(uint32_t client_crc, uint32_t received_crc);

// Read back up to buf_size bytes into buf. True when the whole file is read.
bool wifiFwVerifyStep(uint8_t *buf, uint32_t buf_size);

// After the read-back: nullptr if the file is good, with its env and git
// revision from the build mark; else the reason ("crc", "sd-read",
// "bad-image", "no-mark", "wrong-board", "no-wifi-update")
const char *wifiFwPutResult(const char **env, const char **git);

// Give up a "@fwput": close and delete zulufw.tmp
void wifiFwPutAbort();

/* "@fwinstall": copy the running firmware aside, then hand the new one to the bootloader */

// Can the file from "@fwput" be installed: nullptr, else "no-file", "crc"
// or "other-firmware name=<file>"
const char *wifiFwInstallCheck(uint32_t crc);

// Start copying the running firmware to zulufw_prev.bin. nullptr or the
// reason ("card-full", "sd-write").
const char *wifiFwBackupBegin();

// Copy or check the next piece, through buf. 0: more to do, 1: done and
// checked, -1: failed (wifiFwBackupError() says why)
int wifiFwBackupStep(uint8_t *buf, uint32_t buf_size);
const char *wifiFwBackupError();

// The client went away during the copy: close and delete zulufw_prev.bin
void wifiFwBackupCancel();

// Rename zulufw.tmp for the bootloader and write zulufw.txt. nullptr, or
// the reason ("sd-write").
const char *wifiFwInstallFinish();

#endif
