/*
 * Copyright (c) 2023 joshua stein <jcs@jcs.org>
 * Copyright (c) 2026 Eric Helgeson <eric@bluescsi.com>
 *
 * Permission to use, copy, modify, and distribute this software for any
 * purpose with or without fee is hereby granted, provided that the above
 * copyright notice and this permission notice appear in all copies.
 *
 * THE SOFTWARE IS PROVIDED "AS IS" AND THE AUTHOR DISCLAIMS ALL WARRANTIES
 * WITH REGARD TO THIS SOFTWARE INCLUDING ALL IMPLIED WARRANTIES OF
 * MERCHANTABILITY AND FITNESS. IN NO EVENT SHALL THE AUTHOR BE LIABLE FOR
 * ANY SPECIAL, DIRECT, INDIRECT, OR CONSEQUENTIAL DAMAGES OR ANY DAMAGES
 * WHATSOEVER RESULTING FROM LOSS OF USE, DATA OR PROFITS, WHETHER IN AN
 * ACTION OF CONTRACT, NEGLIGENCE OR OTHER TORTIOUS ACTION, ARISING OUT OF
 * OR IN CONNECTION WITH THE USE OR PERFORMANCE OF THIS SOFTWARE.
 */

#pragma once

#ifdef ZULUSCSI_NETWORK

#include <stdint.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif

bool platform_network_supported();
void platform_network_poll();
bool platform_network_init(char *mac);
void platform_network_add_multicast_address(uint8_t *mac);
bool platform_network_wifi_join(char *ssid, char *password, bool reconnect);
int platform_network_wifi_start_scan();
int platform_network_wifi_scan_finished();
void platform_network_wifi_dump_scan_list();
int platform_network_wifi_rssi();
char * platform_network_wifi_ssid();
char * platform_network_wifi_bssid();
// WIFI_NETWORK_FLAG_* bits describing the current association
uint8_t platform_network_wifi_flags();
int platform_network_wifi_channel();
int platform_network_send(uint8_t *buf, size_t len);
// Test if the communication between the network device and the ZuluIDE works
bool platform_network_iface_check();
// Tears down the interface, mainly used to turn off the LED on the RM2 Pico 1W/2W
void platform_network_deinit();

// Hooks for firmware code that runs its own IP stack on the Wi-Fi interface
// instead of passing the frames to a SCSI network device (the Wi-Fi media
// handoff). frame: called for every received Ethernet frame, from
// platform_network_poll(); return true if the frame was taken, false to
// pass it to the SCSI network device as usual. link: called when the Wi-Fi
// association goes up (true) or down (false). Either may be NULL.
typedef bool (*platform_network_frame_hook_t)(const uint8_t *frame, size_t len);
typedef void (*platform_network_link_hook_t)(bool up);
void platform_network_set_hooks(platform_network_frame_hook_t frame, platform_network_link_hook_t link);

// MAC address of the Wi-Fi interface, 6 bytes
const uint8_t *platform_network_mac();
# ifdef __cplusplus
}
# endif

#endif // ZULUSCSI_NETWORK