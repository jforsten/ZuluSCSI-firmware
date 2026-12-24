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

// Wi-Fi media handoff: the USB media handoff's commands and the image data
// over one TCP connection, for boards with a Wi-Fi chip (Pico W, Pico 2 W).
// A network client can take a removable-media image away from the SCSI host,
// read and write its sectors, and give it back, without the serial port.
//
// Enabled with WiFiMediaHandoff = 1 next to USBMediaHandoff = 1 in the [SCSI]
// section of the config file, with WiFiSSID and WiFiPassword. The protocol is
// in research/usb-media-handoff/09-wifi-handoff.md.

#pragma once

#include <stdint.h>
#include "ZuluSCSI_platform.h"

#if defined(PLATFORM_HAS_USB_MEDIA_HANDOFF) && defined(ZULUSCSI_WIFI_HANDOFF) && defined(ZULUSCSI_NETWORK)

#define HAS_WIFI_MEDIA_HANDOFF

// Read the settings, join the Wi-Fi network and start listening. Called by
// usbHandoffInit() once the handoff has started.
void wifiHandoffInit();

// Run the network side: lwIP timers, the client's commands and data. Called
// by usbHandoffPoll() with the SCSI bus free, and with from_hold set from the
// loop that holds a SCSI command for a give, where the Wi-Fi chip is not
// otherwise serviced.
void wifiHandoffPoll(bool from_hold);

// True once the Wi-Fi side has been started. The Wi-Fi chip must then not be
// shut down when the images are reloaded.
bool wifiHandoffRunning();

// True if the setting asks for the Wi-Fi side, whether or not it runs
bool wifiHandoffConfigured();

// For "@status": "off", "joining", "no-ip" or "<ip>:<port>"
const char *wifiHandoffStatus();

// For "@status": " fwupdate=<result>" after a firmware update over Wi-Fi,
// else "" (ZuluSCSI_wifi_update.cpp)
const char *wifiFwStatusField();

// "@wifiscan": list the Wi-Fi networks in range. Answered a few seconds
// later with "@WIFI" lines and "@OK wifiscan count=<n>".
void wifiHandoffScanCommand();

// "@wifistat": counters of the network side, for finding out why a transfer
// is slow. Maxima are reset by each call.
void wifiHandoffStatCommand();

// Diagnostic "@wifiget <iovar>" (set = false) and "@wifiset <iovar> <value>"
// (set = true): read or change one of the Wi-Fi chip's settings. Answered
// with "@OK wifiget|wifiset name=<iovar> value=<n>".
void wifiHandoffIovarCommand(bool set, const char *arg);

// Diagnostic "@wifirejoin": leave the network, take the chip down, apply the
// "@wifiset" settings again (some are only taken while down), bring it up
// and join. Answered with "@WIFIVAR" lines and "@OK wifirejoin applied=<n>".
void wifiHandoffRejoinCommand();

#else

static inline void wifiHandoffInit() {}
static inline void wifiHandoffPoll(bool from_hold) { (void)from_hold; }
static inline bool wifiHandoffRunning() { return false; }
static inline bool wifiHandoffConfigured() { return false; }
static inline const char *wifiHandoffStatus() { return "off"; }
static inline const char *wifiFwStatusField() { return ""; }
static inline void wifiHandoffScanCommand() {}
static inline void wifiHandoffStatCommand() {}
static inline void wifiHandoffIovarCommand(bool set, const char *arg) { (void)set; (void)arg; }
static inline void wifiHandoffRejoinCommand() {}

#endif
