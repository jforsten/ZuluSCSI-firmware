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

// SD card hooks of the USB media handoff for RP2350 boards, which use the
// SDIO_RP2350 library. On RP2040 the same functions are in sd_card_sdio.cpp.

#include "ZuluSCSI_platform.h"

#if defined(SD_USE_RP2350_SDIO) && defined(PLATFORM_HAS_USB_MEDIA_HANDOFF)

#include <sdio_rp2350.h>

#ifndef SDIO_SDFAT_HAS_ENTER_LEAVE_HOOKS
// Without the hooks a USB storage callback could start an SD card access in
// the middle of one of the main program. Build against lib/SDIO_RP2350.
#error "The USB media handoff needs SDIO_RP2350 with the SDIO_SDFAT_ENTER/LEAVE hooks (lib/SDIO_RP2350)"
#endif

// Installed by platform_msc_handoff_begin(): they hold USB.mutex while the
// main program runs an SD card operation, see ZuluSCSI_platform_msc.cpp.
static bool (*g_sd_guard_enter)(void);
static void (*g_sd_guard_leave)(void);

void platform_sd_set_bus_guard(bool (*enter)(void), void (*leave)(void))
{
    g_sd_guard_leave = leave;
    g_sd_guard_enter = enter;
}

bool platform_sd_bus_guard_enter(void)
{
    return g_sd_guard_enter && g_sd_guard_enter();
}

void platform_sd_bus_guard_leave(void)
{
    // Only called after platform_sd_bus_guard_enter() returned true
    g_sd_guard_leave();
}

// Write buffering as the SCSI side has set it for the write in progress
static volatile bool g_write_buffering;

void platform_set_sd_write_buffering(bool enable)
{
    // In this order: a USB storage callback between the two lines restores
    // the new value, not the old one.
    g_write_buffering = enable;
    rp2350_sdio_sdfat_set_write_buffering(enable);
}

// The SCSI transfer callback needs nothing here on RP2350. The library calls
// it only for card accesses whose buffer is the one the callback was set for,
// and the handoff reads and writes through buffers of its own. On RP2040 the
// driver also calls it from stopTransmission() without that check.
//
// Write buffering has to be off, though. A USB storage callback can run while
// a SCSI write has it on. The callback's own write would then be reported as
// done before it is on the card, and if it failed, the error would go to the
// SCSI device that turned the buffering on.
void platform_sd_callback_suspend(bool suspend)
{
    rp2350_sdio_sdfat_set_write_buffering(!suspend && g_write_buffering);
}

#endif
