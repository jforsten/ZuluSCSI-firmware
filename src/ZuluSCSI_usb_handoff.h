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

// USB media handoff: lets a PC edit a removable-media image over USB while
// SCSI emulation keeps running. The media is in one place at a time: either
// the SCSI host has it, or the USB host has it. Moving it looks like an eject
// and an insert to each host.
//
// Enabled with USBMediaHandoff = 1 in the [SCSI] section of the config file.
// See research/usb-media-handoff/ for the reasoning and the serial protocol.

#pragma once

#include <stdint.h>
#include "ZuluSCSI_platform.h"

#ifdef PLATFORM_HAS_USB_MEDIA_HANDOFF

/* Called from the main program, never from an interrupt */

// Read the setting, find the images that can take part and register the USB
// storage interface. Call once after the images have been opened.
void usbHandoffInit();

// Carry out pending take, give, image list and image change requests and
// check that the images USB owns are still the ones it was given. Call from the main loop, only while
// the SCSI bus is free.
void usbHandoffPoll();

// The SCSI host has a command to this SCSI ID in progress. Call from the
// main loop while the bus is not free. A take and an image change wait for
// a pause in these commands, so that they do not land in the middle of a
// load or save.
void usbHandoffScsiCommand(int scsi_id);

// A read or write command of the SCSI host to this SCSI ID starts moving
// this many bytes. The time until its data phase ends is measured, and
// "@status" reports the resulting rate. Call before the transfer starts;
// usbHandoffScsiCommand() and usbHandoffPoll() notice its end.
void usbHandoffScsiTransferStart(int scsi_id, uint32_t bytes, bool write);

// The SCSI host sent a command that needs the media while USB has it. With
// the setting USBMediaHandoffHoldTimeout, the command is held: the host is
// left waiting after the command, "@EVENT scsi-wait" goes to the PC, and the
// call returns when the media is given back, the host resets the bus or the
// time runs out. Returns true if the media is back and the command can be
// carried out; false if it is to be refused, which is also the answer when
// the setting is off. Some hosts cannot cope with the refusal at all: an
// Ensoniq sampler switched on while USB has the media hangs until power-off.
bool usbHandoffHoldCommand(int scsi_id, uint8_t opcode);

// TEST UNIT READY while USB has the media. With the setting
// USBMediaHandoffHoldReadyCheck (and USBMediaHandoffHoldTimeout) it is held
// like the commands above; true if the media came back meanwhile. Either
// way the command is then answered as usual: ready if the media is back,
// NOT READY, MEDIUM NOT PRESENT if not.
bool usbHandoffHoldReadyCheck(int scsi_id);

// Feed one character from the USB serial port. Returns true if the character
// belonged to an '@' command line and must not be handled as a menu key.
bool usbHandoffSerialInput(char c);

// True while an '@' command line has been started and not yet ended. The
// caller then passes on the characters that have arrived already without
// waiting for its next poll, so that a slow main loop cannot make the line
// time out halfway and leave its rest to the menu keys.
bool usbHandoffSerialLineOpen();

// Take the media away from USB without giving it back to the SCSI host,
// because the image is about to be closed or replaced.
void usbHandoffRevoke(int scsi_id);
void usbHandoffRevokeAll();

/* Backends for the USB mass storage callbacks. These run inside the USB
   stack, possibly in an interrupt, and must not log or use the file system. */

bool usbHandoffActive();
uint8_t usbHandoffLunCount();

// True if USB owns the media of this LUN. *media_changed is set once after
// each take, so that the USB host can be told that new media arrived.
bool usbHandoffUnitReady(uint8_t lun, bool *media_changed);
void usbHandoffCapacity(uint8_t lun, uint32_t *block_count, uint16_t *block_size);
bool usbHandoffWritable(uint8_t lun);

// Return the number of bytes transferred, or -1 on error.
// Writes are collected in a buffer and reach the SD card a little later:
// when the buffer is full, when the host reads, ejects or sends SYNCHRONIZE
// CACHE, on "@give", or after a few milliseconds without further writes.
int32_t usbHandoffRead(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize);
int32_t usbHandoffWrite(uint8_t lun, uint32_t lba, uint32_t offset, const uint8_t *buffer, uint32_t bufsize);

// True if USB owns the media of this LUN.
bool usbHandoffHasMedia(uint8_t lun);

// True, once, if buffered data could not be written to the card after the
// host had been told that its write succeeded.
bool usbHandoffTakeWriteError(uint8_t lun);

// Write buffered data of this LUN to the card now. False if that failed.
bool usbHandoffSync(uint8_t lun);

// The USB host sent START STOP UNIT. False if an eject could not be carried
// out because buffered data could not be written to the card.
bool usbHandoffStartStop(uint8_t lun, bool start, bool load_eject);

/* Network side, used by the Wi-Fi media handoff (ZuluSCSI_wifi_handoff.cpp).
   Main program only. The network client is a third place the media can be,
   next to the SCSI host and USB: "owner=net" in "@status". */

// Carry out an '@' command line of the network client, as if it had come
// from the serial port. Its replies are logged as usual, and
// usbHandoffReplyToNet() is true while they are.
void usbHandoffNetCommand(char *line);

// True while the line being logged answers a command of the network client
bool usbHandoffReplyToNet();

// Check a transfer of the network client: nullptr if allowed, otherwise the
// reason ("no-such-lun", "not-taken", "out-of-range", "read-only").
const char *usbHandoffNetCheck(int scsi_id, uint32_t lba, uint32_t count, bool write);

// Read or write sectors of an image the network client has taken, lba
// counted from the start of the image. nullptr on success, else the reason.
const char *usbHandoffNetTransfer(int scsi_id, uint32_t lba, uint32_t count, uint8_t *buf, bool write);

// True if the network client has any media
bool usbHandoffNetOwnsAny();

// Why the board should not restart for a firmware install now, or nullptr:
// "media-taken" (USB or the network has an image, or a take or give is
// waiting) or "scsi-busy" (a SCSI command runs, or one ended less than
// quiet_ms ago)
const char *usbHandoffRestartBlocker(uint32_t quiet_ms);

// Give everything the network client has back to the SCSI host, because the
// client is gone. Carried out by usbHandoffPoll().
void usbHandoffNetRelease(const char *reason);

#else

// Platforms without the feature: everything is a no-op so that callers do
// not need their own #ifdefs.
static inline void usbHandoffInit() {}
static inline void usbHandoffPoll() {}
static inline void usbHandoffScsiCommand(int scsi_id) { (void)scsi_id; }
static inline void usbHandoffScsiTransferStart(int scsi_id, uint32_t bytes, bool write) { (void)scsi_id; (void)bytes; (void)write; }
static inline bool usbHandoffHoldCommand(int scsi_id, uint8_t opcode) { (void)scsi_id; (void)opcode; return false; }
static inline bool usbHandoffHoldReadyCheck(int scsi_id) { (void)scsi_id; return false; }
static inline bool usbHandoffSerialInput(char c) { (void)c; return false; }
static inline bool usbHandoffSerialLineOpen() { return false; }
static inline void usbHandoffRevoke(int scsi_id) { (void)scsi_id; }
static inline void usbHandoffRevokeAll() {}
static inline bool usbHandoffActive() { return false; }

#endif
