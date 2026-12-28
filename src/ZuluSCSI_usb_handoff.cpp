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

#include "ZuluSCSI_usb_handoff.h"

#ifdef PLATFORM_HAS_USB_MEDIA_HANDOFF

#include <SdFat.h>
#include <minIni.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_msc.h"
#include "ZuluSCSI_disk.h"
#include "ZuluSCSI_gap_layout.h"
#include "ZuluSCSI_control_api.h"
#include "ZuluSCSI_wifi_handoff.h"
#include "scsiPhy.h"

extern SdFs SD;
extern bool g_sdcard_present;

#define HANDOFF_SECTOR_SIZE 512

// A give waits until USB has been idle this long, so that it does not cut
// into a transfer the USB host is still in the middle of.
#define HANDOFF_GIVE_QUIET_MS 300

// After this long the give goes ahead even if USB is still busy.
#define HANDOFF_GIVE_TIMEOUT_MS 5000

// A take waits until the SCSI host has sent no command to the drive for this
// long. A host that is in the middle of loading or saving sends its commands
// in quick succession, and some hosts cannot cope with a read or write that
// is refused in the middle of that: an Ensoniq EPS leaves the bus hanging
// until the watchdog reset. The same host leaves at most 16 ms between the
// commands of one operation, and starts the next operation with TEST UNIT
// READY, where a refusal is handled.
// Default of the setting USBMediaHandoffQuietTime. 0 turns the wait off.
#define HANDOFF_TAKE_QUIET_MS 500

// After this long without such a pause the take is given up.
// Default of the setting USBMediaHandoffTakeTimeout.
#define HANDOFF_TAKE_TIMEOUT_MS 5000

// Largest values the two settings accept
#define HANDOFF_TAKE_QUIET_MAX_MS 60000
#define HANDOFF_TAKE_TIMEOUT_MAX_MS 600000

// Largest value of the setting USBMediaHandoffHoldTimeout. Its default, 0,
// leaves the hold off: a media access command is refused at once while USB
// has the media.
#define HANDOFF_HOLD_TIMEOUT_MAX_MS 3600000

// How long the handshake of a command is watched after its hold ended, see
// scsiPhyWatchHost(). Longer than any one command of the samplers.
#define HANDOFF_HOST_WATCH_MS 60000

// Default of the setting USBMediaHandoffHoldReadyCheck: whether TEST UNIT
// READY is held like a media access command. Off, it is answered at once
// with NOT READY, MEDIUM NOT PRESENT. A test build can turn it on with
// -DHANDOFF_HOLD_READY_CHECK_DEFAULT=1, so the card needs no change.
#ifndef HANDOFF_HOLD_READY_CHECK_DEFAULT
#define HANDOFF_HOLD_READY_CHECK_DEFAULT 0
#endif

// A serial command line is abandoned if its characters stop arriving.
#define HANDOFF_LINE_TIMEOUT_MS 2000

// Size of the buffer that collects USB writes before they go to the SD card,
// in sectors. 32 sectors is 16 kB, four of the 4 kB steps a USB transfer is
// made of.
#define HANDOFF_WB_SECTORS 32

// Buffered data is written to the card at the latest this long after the
// last USB write added to it.
#define HANDOFF_WB_IDLE_MS 20

enum handoff_request_t : uint8_t
{
    HANDOFF_REQ_NONE = 0,
    HANDOFF_REQ_TAKE,
    HANDOFF_REQ_GIVE
};

enum handoff_source_t : uint8_t
{
    HANDOFF_SRC_SERIAL = 0,
    HANDOFF_SRC_USB,
    HANDOFF_SRC_NET     // the Wi-Fi media handoff's network client
};

struct handoff_lun_t
{
    uint8_t scsi_id;

    // What the USB callbacks work from. bgn_sector, sector_count and writable
    // are only written while usb_owns is false, and usb_owns is written last
    // on take and first on give. A USB callback runs to completion before the
    // main program continues, so it never sees a half-updated set.
    volatile bool usb_owns;

    // The network client of the Wi-Fi media handoff has the media instead of
    // USB. Like usb_owns, the SCSI host has lost it (img.usb_hold), but the
    // USB host sees no media. Only used by the main program.
    bool net_owns;

    uint32_t bgn_sector;
    uint32_t sector_count;
    bool writable;

    // Set on take, cleared when the USB host has been told about new media.
    volatile bool media_changed;

    // Time of the last USB read or write.
    volatile uint32_t last_io_ms;

    // Counted in the USB callbacks, reported from the main loop.
    volatile uint32_t io_errors;
    uint32_t io_errors_reported;

    // Buffered data could not be written to the card, after the USB host had
    // already been told that its write succeeded. write_error_unreported is
    // passed on to the host with its next command, write_failed to the
    // serial side with the reply to "@give".
    volatile bool write_error_unreported;
    volatile bool write_failed;

    // Since the last take: sectors written to the card, in how many SD card
    // writes, and how many of those were done from a USB callback because
    // the main loop had not got to it.
    volatile uint32_t stat_sectors;
    volatile uint32_t stat_writes;
    volatile uint32_t stat_writes_callback;

    // Request waiting for the main loop. Written by the serial parser and by
    // the USB START STOP callback.
    volatile handoff_request_t request;
    volatile handoff_source_t request_source;

    // When the main loop first saw the waiting request, and which request
    // that was. Only used by the main loop.
    uint32_t request_time_ms;
    handoff_request_t request_timed;

    // Counts the SCSI host's operations on this drive: runs of commands
    // with pauses shorter than g_operation_gap_ms between them.
    uint32_t scsi_operation;

    // Data moved by the SCSI host's read commands [0] and write commands [1]
    // and the time those commands took, summed over the most recent
    // operation that had such commands. Reported by "@status".
    struct
    {
        uint64_t bytes;
        uint64_t us;
        uint32_t operation;
    } scsi_rate[2];
};

// The setting is on: '@' command lines are carried out. "@images" and
// "@load" need no more than this.
static bool g_commands_enabled;

// The USB storage interface is registered and at least one drive takes part.
static bool g_handoff_active;
static uint8_t g_handoff_lun_count;

// For every SCSI ID: the SCSI host has a command to it in progress, and when
// the last one ended. Only used by the main loop.
static struct
{
    bool active;
    bool seen;
    uint32_t last_ms;
} g_scsi_ids[S2S_MAX_TARGETS];

// The two take settings, and the pause that separates two operations of
// the SCSI host: the quiet time, or its default when the wait is off.
static uint32_t g_take_quiet_ms = HANDOFF_TAKE_QUIET_MS;
static uint32_t g_take_timeout_ms = HANDOFF_TAKE_TIMEOUT_MS;
static uint32_t g_operation_gap_ms = HANDOFF_TAKE_QUIET_MS;

// How long a media access command of the SCSI host is held while USB has the
// media, waiting for a give, before it is refused. 0: refused at once.
static uint32_t g_hold_timeout_ms = 0;

// Whether TEST UNIT READY is held too (USBMediaHandoffHoldReadyCheck). Some
// hosts ask it first and take "medium not present" as no drive at all: an
// Ensoniq EPS-16 Plus restarting while USB has its boot disk goes on to the
// other IDs and stops at "trying to find OS".
static bool g_hold_ready_check = false;
static handoff_lun_t g_handoff_luns[S2S_MAX_TARGETS];

// Write-behind buffer: one run of consecutive sectors that USB has written
// and that is not on the SD card yet. A USB write only copies into it, so
// the next step of the transfer can start right away, and the main loop
// writes it to the card while that step is on the wire.
//
// Only touched with the storage lock held: inside a USB callback, or between
// platform_msc_lock_set(true) and (false) in the main program. The two never
// run at the same time, see wb_flush_from_main().
static struct
{
    uint8_t lun;
    uint32_t lba;            // first buffered sector, counted from the image start
    uint32_t count;          // buffered sectors, 0 when empty
    uint32_t chunk;          // sectors added by the last write
    uint32_t last_append_ms;
} g_wb;

static uint8_t g_wb_buf[HANDOFF_WB_SECTORS * HANDOFF_SECTOR_SIZE] __attribute__((aligned(4)));

// The read or write command of the SCSI host that is being timed. There is
// one at most, as the bus carries one command at a time. Only used by the
// main program.
static struct
{
    bool active;
    bool write;
    uint8_t lun;
    uint32_t bytes;
    uint32_t start_us;
} g_scsi_transfer;

// "@images" waiting for the main loop: the SCSI ID, or -1.
static int8_t g_images_request = -1;
static handoff_source_t g_images_source;

// Where the command line being carried out came from
static handoff_source_t g_command_source = HANDOFF_SRC_SERIAL;

// The reply being logged answers a command of the network client, so it goes
// to that client as well as to the log. "@EVENT" lines go there anyway.
static bool g_reply_net;

struct ReplyScope
{
    bool saved;
    explicit ReplyScope(bool net) : saved(g_reply_net) { g_reply_net = net; }
    ~ReplyScope() { g_reply_net = saved; }
};

// "@load" waiting for the main loop. The image is given by its number in the
// listing or by its name; once found, name and path are the image's.
static struct
{
    bool pending;
    bool resolved;
    handoff_source_t source;
    uint8_t id;
    int n;
    uint64_t size;
    uint32_t time_ms;
    char name[MAX_FILE_PATH];
    char path[MAX_FILE_PATH];
} g_load;

// Serial command line being received. The longest is "@load <id> name="
// followed by a file name.
static char g_handoff_line[MAX_FILE_PATH + 32];
static uint16_t g_handoff_line_len;
static bool g_handoff_line_active;
static uint32_t g_handoff_line_time_ms;

static handoff_lun_t *find_lun(int scsi_id)
{
    for (int i = 0; i < g_handoff_lun_count; i++)
    {
        if (g_handoff_luns[i].scsi_id == scsi_id)
        {
            return &g_handoff_luns[i];
        }
    }
    return nullptr;
}

static bool type_can_hand_off(S2S_CFG_TYPE type)
{
    switch (type)
    {
        case S2S_CFG_REMOVABLE:
        case S2S_CFG_MO:
        case S2S_CFG_ZIP100:
        case S2S_CFG_FLOPPY_14MB:
            return true;

        // Fixed disks have no way to tell the host that the media changed.
        // CD-ROM and tape images are not laid out as plain sectors.
        default:
            return false;
    }
}

// Work out which SD card sectors the image occupies. Returns nullptr if the
// image can be handed to USB, otherwise the reason it cannot.
static const char *resolve_image(image_config_t &img, uint32_t *bgn_sector, uint32_t *sector_count)
{
    if (!g_sdcard_present)
    {
        return "no-card";
    }

    if (!img.file.isOpen() || !type_can_hand_off((S2S_CFG_TYPE)img.deviceType))
    {
        return "no-image";
    }

    if (img.bytesPerSector != HANDOFF_SECTOR_SIZE)
    {
        return "sector-size";
    }

    // USB reads and writes card sectors directly, without the file system in
    // between, so the image has to be one plain run of sectors.
    uint32_t bgn = 0;
    uint32_t end = 0;
    uint8_t align_mode = 0;
    if (!img.file.linearSdMapping(&bgn, &align_mode) ||
        align_mode != ALIGN_UNALIGNED_OFF ||
        !img.file.contiguousRange(&bgn, &end) ||
        end < bgn)
    {
        return "not-contiguous";
    }

    uint64_t sectors = (uint64_t)end - bgn + 1;
    uint64_t size_sectors = img.file.size() / HANDOFF_SECTOR_SIZE;
    if (size_sectors < sectors)
    {
        sectors = size_sectors;
    }

    if (sectors == 0)
    {
        return "no-image";
    }

    *bgn_sector = bgn;
    *sector_count = (uint32_t)sectors;
    return nullptr;
}

/*****************************************/
/* Write-behind buffer                   */
/*****************************************/

// Write the buffered sectors to the SD card. The storage lock must be held.
// Returns false if the write failed. The data is dropped in that case and
// the failure is remembered for the host, unless it is the host's current
// command on reporting_lun that will fail because of it.
static bool wb_flush(bool from_callback, uint8_t reporting_lun)
{
    uint32_t count = g_wb.count;
    if (count == 0)
    {
        return true;
    }
    g_wb.count = 0;

    handoff_lun_t &l = g_handoff_luns[g_wb.lun];
    if (!l.usb_owns)
    {
        // Should not happen: the buffer is written or dropped before USB
        // loses the media. Never write to an image USB does not own.
        return true;
    }

    // A SCSI transfer of another device may have its stream callback
    // installed. It must not be called for this write.
    platform_sd_callback_suspend(true);
    LED_ON();
    bool ok = SD.card()->writeSectors(l.bgn_sector + g_wb.lba, g_wb_buf, count);
    LED_OFF();
    platform_sd_callback_suspend(false);

    l.last_io_ms = millis();
    l.stat_sectors += count;
    l.stat_writes++;
    if (from_callback)
    {
        l.stat_writes_callback++;
    }

    if (!ok)
    {
        l.io_errors++;
        l.write_failed = true;
        if (g_wb.lun != reporting_lun)
        {
            l.write_error_unreported = true;
        }
    }
    return ok;
}

// The same from the main program. Taking the storage lock keeps the USB
// timer interrupt from running a storage callback meanwhile, so the buffer
// cannot change under the write.
static bool wb_flush_from_main()
{
    if (g_wb.count == 0)
    {
        return true;
    }

    platform_msc_lock_set(true);
    bool ok = wb_flush(false, 0xFF);
    platform_msc_lock_set(false);
    return ok;
}

// Forget buffered data of a LUN that USB is losing without a give.
// Returns the number of sectors that were lost.
static uint32_t wb_drop_from_main(uint8_t lun)
{
    if (g_wb.count == 0 || g_wb.lun != lun)
    {
        return 0;
    }

    platform_msc_lock_set(true);
    uint32_t lost = (g_wb.lun == lun) ? g_wb.count : 0;
    if (lost)
    {
        g_wb.count = 0;
    }
    platform_msc_lock_set(false);
    return lost;
}

/*****************************************/
/* Take, give and revoke (main program)  */
/*****************************************/

static void do_take(handoff_lun_t &lun)
{
    int id = lun.scsi_id;
    image_config_t &img = scsiDiskGetImageConfig(id);
    bool to_net = (lun.request_source == HANDOFF_SRC_NET);
    ReplyScope reply(to_net);

    uint32_t bgn = 0;
    uint32_t count = 0;
    const char *reason = resolve_image(img, &bgn, &count);
    if (reason)
    {
        logmsg("@ERR take id=", id, " reason=", reason);
        return;
    }

    // One host away from the SCSI side at a time: USB or the network client
    if (to_net ? lun.usb_owns : lun.net_owns)
    {
        logmsg("@ERR take id=", id, " reason=", to_net ? "usb-owns" : "net-owns");
        return;
    }

#ifdef PLATFORM_HAS_SD_WRITE_BUFFERING
    // The last write of a SCSI command can still be on its way to the card.
    // Finish it before anyone else reads the image. If it fails, the SCSI
    // host gets a deferred error, see scsiDiskCheckDeferredErrors().
    if (!img.usb_hold && !SD.card()->syncDevice())
    {
        logmsg("@ERR take id=", id, " reason=io-error");
        return;
    }
#endif

    if (to_net)
    {
        if (!img.usb_hold)
        {
            img.ejected = true;
            img.usb_hold = true;
            scsiDiskPrefetchInvalidate(id);

            lun.bgn_sector = bgn;
            lun.sector_count = count;
            lun.writable = img.file.isWritable();
            lun.last_io_ms = millis();
            lun.stat_sectors = 0;
            lun.stat_writes = 0;
            lun.stat_writes_callback = 0;
        }
        lun.net_owns = true;
        logmsg("@OK take id=", id, " sectors=", (int)lun.sector_count, " ro=", lun.writable ? 0 : 1);
        return;
    }

    if (!img.usb_hold)
    {
        // The SCSI host loses the media first. From here on its media access
        // commands are refused, and nothing reinserts until USB gives it back.
        img.ejected = true;
        img.usb_hold = true;
        scsiDiskPrefetchInvalidate(id);

        lun.bgn_sector = bgn;
        lun.sector_count = count;
        lun.writable = img.file.isWritable();
        lun.last_io_ms = millis();
        lun.write_error_unreported = false;
        lun.write_failed = false;
        lun.stat_sectors = 0;
        lun.stat_writes = 0;
        lun.stat_writes_callback = 0;
        lun.media_changed = true;
        lun.usb_owns = true;
    }
    else if (!lun.usb_owns)
    {
        // The USB host ejected and now wants the media again before the give
        // was carried out.
        lun.media_changed = true;
        lun.usb_owns = true;
    }

    if (lun.request_source == HANDOFF_SRC_USB)
    {
        logmsg("@EVENT take id=", id, " source=usb-load");
    }
    logmsg("@OK take id=", id, " sectors=", (int)lun.sector_count, " ro=", lun.writable ? 0 : 1);
}

static void do_give(handoff_lun_t &lun, bool forced)
{
    int id = lun.scsi_id;
    image_config_t &img = scsiDiskGetImageConfig(id);
    ReplyScope reply(lun.request_source == HANDOFF_SRC_NET);

    // Everything USB wrote has to be on the card before the SCSI host gets
    // the media back.
    wb_flush_from_main();

    bool write_failed = lun.write_failed;
    lun.write_failed = false;
    lun.write_error_unreported = false;

    if (lun.stat_writes > 0)
    {
        logmsg("USB media handoff: SCSI ID ", id, ", ", (int)lun.stat_sectors, " sectors written in ",
               (int)lun.stat_writes, " SD card writes, ", (int)lun.stat_writes_callback, " of them from USB callbacks",
               lun.net_owns ? " (over the network)" : "");
        lun.stat_sectors = 0;
        lun.stat_writes = 0;
        lun.stat_writes_callback = 0;
    }

    if (write_failed && lun.usb_owns && lun.request_source == HANDOFF_SRC_SERIAL)
    {
        // Some of what USB wrote did not reach the card. The media stays
        // with USB, so that the data can be written again. The next "@give"
        // goes through.
        logmsg("@ERR give id=", id, " reason=write-failed");
        return;
    }

    // USB or the network client loses the media first.
    lun.usb_owns = false;
    lun.net_owns = false;

    if (img.usb_hold)
    {
        img.usb_hold = false;
        scsiDiskPrefetchInvalidate(id);
        scsiDiskCloseTray(img);
    }

    if (lun.request_source == HANDOFF_SRC_USB)
    {
        logmsg("@EVENT give id=", id, " source=usb-eject");
    }

    if (write_failed)
    {
        // Only reached when the USB host ejected: it has let go of the media
        // already, so it goes back despite the failed write.
        logmsg("@EVENT write-failed id=", id);
    }

    if (forced)
    {
        logmsg("@OK give id=", id, " forced=1");
    }
    else
    {
        logmsg("@OK give id=", id);
    }
}

static void revoke_lun(handoff_lun_t &lun, const char *reason)
{
    image_config_t &img = scsiDiskGetImageConfig(lun.scsi_id);
    bool had_media = lun.usb_owns || lun.net_owns || img.usb_hold;

    lun.usb_owns = false;
    lun.net_owns = false;
    lun.request = HANDOFF_REQ_NONE;
    lun.request_timed = HANDOFF_REQ_NONE;
    img.usb_hold = false;

    // The sectors this data was meant for no longer belong to the image USB
    // was given, so it cannot be written anymore.
    uint32_t lost = wb_drop_from_main((uint8_t)(&lun - g_handoff_luns));

    if (had_media)
    {
        logmsg("@EVENT revoke id=", (int)lun.scsi_id, " reason=", reason);
    }

    if (lost)
    {
        logmsg("@EVENT write-lost id=", (int)lun.scsi_id, " sectors=", (int)lost);
    }
}

void usbHandoffRevoke(int scsi_id)
{
    if (!g_handoff_active) return;

    handoff_lun_t *lun = find_lun(scsi_id);
    if (lun)
    {
        revoke_lun(*lun, "image-changed");
    }
}

void usbHandoffRevokeAll()
{
    if (!g_handoff_active) return;

    for (int i = 0; i < g_handoff_lun_count; i++)
    {
        revoke_lun(g_handoff_luns[i], "images-closed");
    }
}

// Read a time setting in milliseconds. A value outside 0..max_ms is not
// used; the default applies and the log says so.
static uint32_t read_time_setting(const char *key, long default_ms, long max_ms)
{
    long value = ini_getl("SCSI", key, default_ms, CONFIGFILE);
    if (value < 0 || value > max_ms)
    {
        logmsg("USB media handoff: ", key, " = ", (int)value, " is outside 0 to ", (int)max_ms,
               " ms, using ", (int)default_ms);
        value = default_ms;
    }
    return (uint32_t)value;
}

void usbHandoffInit()
{
    if (g_handoff_active)
    {
        return;
    }

    if (!ini_getbool("SCSI", "USBMediaHandoff", false, CONFIGFILE))
    {
        return;
    }

    g_commands_enabled = true;

    g_take_quiet_ms = read_time_setting("USBMediaHandoffQuietTime", HANDOFF_TAKE_QUIET_MS, HANDOFF_TAKE_QUIET_MAX_MS);
    g_take_timeout_ms = read_time_setting("USBMediaHandoffTakeTimeout", HANDOFF_TAKE_TIMEOUT_MS, HANDOFF_TAKE_TIMEOUT_MAX_MS);
    g_operation_gap_ms = g_take_quiet_ms ? g_take_quiet_ms : HANDOFF_TAKE_QUIET_MS;
    g_hold_timeout_ms = read_time_setting("USBMediaHandoffHoldTimeout", 0, HANDOFF_HOLD_TIMEOUT_MAX_MS);
    g_hold_ready_check = ini_getbool("SCSI", "USBMediaHandoffHoldReadyCheck",
                                     HANDOFF_HOLD_READY_CHECK_DEFAULT, CONFIGFILE);

    g_handoff_lun_count = 0;

    for (int id = 0; id < S2S_MAX_TARGETS; id++)
    {
        image_config_t &img = scsiDiskGetImageConfig(id);
        if (!img.file.isOpen() || !type_can_hand_off((S2S_CFG_TYPE)img.deviceType))
        {
            continue;
        }

        uint32_t bgn = 0;
        uint32_t count = 0;
        const char *reason = resolve_image(img, &bgn, &count);
        if (reason)
        {
            logmsg("USB media handoff: SCSI ID ", id, " cannot be handed to USB as it is now (", reason, ")");
        }
        else
        {
            logmsg("USB media handoff: SCSI ID ", id, " is USB LUN ", (int)g_handoff_lun_count,
                   ", ", (int)count, " sectors");
        }

        g_handoff_luns[g_handoff_lun_count].scsi_id = id;
        g_handoff_lun_count++;
    }

    if (g_handoff_lun_count == 0)
    {
        logmsg("USB media handoff: no removable-media images found, not started."
               " Serial commands: @images <id>, @load <id> <n>|name=<file>");
        return;
    }

    if (!platform_msc_handoff_begin(g_handoff_lun_count))
    {
        logmsg("USB media handoff: could not register the USB storage interface");
        g_handoff_lun_count = 0;
        return;
    }

    g_handoff_active = true;
    logmsg("USB media handoff started with ", (int)g_handoff_lun_count,
           " LUN(s). Serial commands: @status, @take [id], @give [id], @images <id>,"
           " @load <id> <n>|name=<file>");
    logmsg("USB media handoff: a take waits for ", (int)g_take_quiet_ms,
           " ms without SCSI commands to the drive, for at most ", (int)g_take_timeout_ms, " ms");
    if (g_hold_timeout_ms)
    {
        logmsg("USB media handoff: while USB has the media, a SCSI command that needs it waits for a give,"
               " for at most ", (int)g_hold_timeout_ms, " ms");
        if (g_hold_ready_check)
        {
            logmsg("USB media handoff: TEST UNIT READY waits too (USBMediaHandoffHoldReadyCheck)");
        }
    }

    // The same images over Wi-Fi, if WiFiMediaHandoff is set
    wifiHandoffInit();
}

// True when the SCSI host has sent this ID no command for the quiet time of
// a take, or none at all yet.
static bool scsi_id_quiet(int scsi_id, uint32_t now)
{
    return !g_scsi_ids[scsi_id].seen ||
           (uint32_t)(now - g_scsi_ids[scsi_id].last_ms) >= g_take_quiet_ms;
}

/*****************************************/
/* Image list and image change           */
/*****************************************/

// One pass over the images available to a SCSI ID. With list set, every
// image is reported. Otherwise the image with the number want_n, or with
// the name want_name when want_n is 0, is looked up.
struct image_scan_t
{
    int id;
    bool list;
    const char *current;
    int want_n;
    const char *want_name;

    bool found;
    int n;
    uint64_t size;
    char name[MAX_FILE_PATH];
    char path[MAX_FILE_PATH];
};

// The log prints 64-bit values in hexadecimal only
static const char *size_str(uint64_t value, char *buf, size_t buflen)
{
    char *p = buf + buflen - 1;
    *p = '\0';
    do
    {
        *--p = (char)('0' + value % 10);
        value /= 10;
    } while (value != 0 && p > buf);
    return p;
}

static void image_scan_cb(int idx, const char *filename, const char *full_path,
                          uint64_t size, bool is_dir, void *userdata)
{
    image_scan_t &scan = *(image_scan_t*)userdata;
    int n = idx + 1;

    if (scan.list)
    {
        int attrib = SD.attrib(full_path);
        bool readonly = attrib >= 0 && (attrib & FS_ATTRIB_READ_ONLY);
        bool current = scan.current[0] != '\0' && strcasecmp(filename, scan.current) == 0;
        char sizebuf[24];
        logmsg("@IMG id=", scan.id, " n=", n,
               " size=", size_str(size, sizebuf, sizeof(sizebuf)),
               " ro=", readonly ? 1 : 0, " current=", current ? 1 : 0,
               " dir=", is_dir ? 1 : 0, " name=", filename);
    }
    else if (!scan.found &&
             (scan.want_n ? (n == scan.want_n) : (strcasecmp(filename, scan.want_name) == 0)))
    {
        scan.found = true;
        scan.n = n;
        scan.size = size;
        strncpy(scan.name, filename, sizeof(scan.name) - 1);
        scan.name[sizeof(scan.name) - 1] = '\0';
        strncpy(scan.path, full_path, sizeof(scan.path) - 1);
        scan.path[sizeof(scan.path) - 1] = '\0';
    }
}

// Whether the images of this SCSI ID can be listed and changed. Returns
// nullptr and the image folder if so, otherwise the reason why not.
static const char *image_folder(int id, char *folder, size_t buflen)
{
    if (!g_sdcard_present)
    {
        return "no-card";
    }

    if (!controlIsRemovableDevice((uint8_t)id))
    {
        return "not-removable";
    }

    if (!controlGetImageDirectory((uint8_t)id, folder, buflen))
    {
        return "no-image-folder";
    }
    return nullptr;
}

static void do_images(int id)
{
    char folder[MAX_FILE_PATH];
    const char *reason = image_folder(id, folder, sizeof(folder));
    if (reason)
    {
        logmsg("@ERR images id=", id, " reason=", reason);
        return;
    }

    char current[MAX_FILE_PATH];
    controlGetMediaStatus((uint8_t)id, current, sizeof(current), nullptr);

    image_scan_t scan = {};
    scan.id = id;
    scan.list = true;
    scan.current = current;
    int count = controlListImages((uint8_t)id, image_scan_cb, &scan);

    logmsg("@OK images id=", id, " count=", count, " folder=", folder);
}

// Carry out "@images" and "@load". Called with the SCSI bus free.
static void images_poll()
{
    if (g_images_request >= 0)
    {
        int id = g_images_request;
        g_images_request = -1;
        ReplyScope reply(g_images_source == HANDOFF_SRC_NET);
        do_images(id);
    }

    if (!g_load.pending)
    {
        return;
    }

    ReplyScope reply(g_load.source == HANDOFF_SRC_NET);
    int id = g_load.id;
    image_config_t &img = scsiDiskGetImageConfig(id);
    uint32_t now = millis();

    if (!g_load.resolved)
    {
        // Find the image first, so that a wrong number or name is answered
        // without the wait below.
        char folder[MAX_FILE_PATH];
        const char *reason = image_folder(id, folder, sizeof(folder));

        image_scan_t scan = {};
        if (!reason)
        {
            scan.id = id;
            scan.want_n = g_load.n;
            scan.want_name = g_load.name;
            controlListImages((uint8_t)id, image_scan_cb, &scan);
            if (!scan.found)
            {
                reason = "no-such-image";
            }
        }

        if (reason)
        {
            g_load.pending = false;
            logmsg("@ERR load id=", id, " reason=", reason);
            return;
        }

        g_load.n = scan.n;
        g_load.size = scan.size;
        memcpy(g_load.name, scan.name, sizeof(g_load.name));
        memcpy(g_load.path, scan.path, sizeof(g_load.path));
        g_load.resolved = true;
        g_load.time_ms = now;
    }

    handoff_lun_t *lun = find_lun(id);
    if (img.usb_hold)
    {
        // Loading another image would take this one away from the USB host
        g_load.pending = false;
        logmsg("@ERR load id=", id, " reason=", (lun && lun->net_owns) ? "net-owns" : "usb-owns");
        return;
    }

    if (lun && lun->request != HANDOFF_REQ_NONE)
    {
        // A take or give of this drive goes first
        return;
    }

    // Like a take, the change waits for a pause in the SCSI host's commands
    // to this drive, so that the image is not swapped under a load or save.
    if (!scsi_id_quiet(id, now))
    {
        if ((uint32_t)(now - g_load.time_ms) >= g_take_timeout_ms)
        {
            g_load.pending = false;
            logmsg("@ERR load id=", id, " reason=scsi-busy");
        }
        return;
    }

    g_load.pending = false;
    scsiDiskPrefetchInvalidate((uint8_t)id);

    if (!controlLoadImage((uint8_t)id, g_load.path))
    {
        // The previous image is closed by now: the drive has no image
        logmsg("@ERR load id=", id, " reason=load-failed");
        return;
    }

    // The image change leaves the drive ejected until the SCSI host's next
    // TEST UNIT READY, which is answered with NOT READY once. Here the new
    // media is ready at once, as after a give.
    controlInsertMedia((uint8_t)id);

    char sizebuf[24];
    logmsg("@OK load id=", id, " n=", g_load.n,
           " size=", size_str(g_load.size, sizebuf, sizeof(sizebuf)),
           " ro=", img.file.isWritable() ? 0 : 1, " name=", g_load.name);
}

void usbHandoffScsiTransferStart(int scsi_id, uint32_t bytes, bool write)
{
    g_scsi_transfer.active = false;
    if (!g_handoff_active) return;

    handoff_lun_t *lun = find_lun(scsi_id);
    if (lun)
    {
        g_scsi_transfer.lun = (uint8_t)(lun - g_handoff_luns);
        g_scsi_transfer.write = write;
        g_scsi_transfer.bytes = bytes;
        g_scsi_transfer.start_us = micros();
        g_scsi_transfer.active = true;
    }
}

// Close the timing of the SCSI host's read or write command once its data
// phase is over. Only a command that ends well is counted.
static void scsi_transfer_check()
{
    if (!g_scsi_transfer.active || scsiDev.phase == DATA_IN || scsiDev.phase == DATA_OUT)
    {
        return;
    }
    g_scsi_transfer.active = false;

    if (scsiDev.phase != STATUS || scsiDev.status != GOOD)
    {
        return;
    }

    handoff_lun_t &lun = g_handoff_luns[g_scsi_transfer.lun];
    auto &rate = lun.scsi_rate[g_scsi_transfer.write ? 1 : 0];
    if (rate.operation != lun.scsi_operation)
    {
        // First such command of a new operation
        rate.operation = lun.scsi_operation;
        rate.bytes = 0;
        rate.us = 0;
    }
    rate.bytes += g_scsi_transfer.bytes;
    rate.us += (uint32_t)(micros() - g_scsi_transfer.start_us);
}

void usbHandoffScsiCommand(int scsi_id)
{
    if (!g_commands_enabled) return;

    if (scsi_id >= 0 && scsi_id < S2S_MAX_TARGETS && !g_scsi_ids[scsi_id].active)
    {
        // First pass of this command. After a pause it starts a new
        // operation of the SCSI host.
        handoff_lun_t *lun = find_lun(scsi_id);
        if (lun && (!g_scsi_ids[scsi_id].seen ||
                    (uint32_t)(millis() - g_scsi_ids[scsi_id].last_ms) >= g_operation_gap_ms))
        {
            lun->scsi_operation++;
        }
        g_scsi_ids[scsi_id].active = true;
    }

    scsi_transfer_check();
}

// Carry out a waiting take or give of this LUN once its conditions are met.
// With allow_take false a take is left waiting, untimed, for a later call.
static void poll_request(handoff_lun_t &lun, image_config_t &img, bool allow_take)
{
    handoff_request_t request = lun.request;
    if (request == HANDOFF_REQ_NONE)
    {
        lun.request_timed = HANDOFF_REQ_NONE;
        return;
    }

    if (request == HANDOFF_REQ_TAKE && !allow_take)
    {
        return;
    }

    uint32_t now = millis();
    if (lun.request_timed != request)
    {
        lun.request_time_ms = now;
        lun.request_timed = request;
    }
    uint32_t waited = (uint32_t)(now - lun.request_time_ms);

    if (request == HANDOFF_REQ_TAKE)
    {
        // Only taking the media away from the SCSI host has to wait
        // for it to pause. If it is away already, nothing changes
        // for that host.
        bool quiet = img.usb_hold || scsi_id_quiet(lun.scsi_id, now);

        if (quiet)
        {
            lun.request = HANDOFF_REQ_NONE;
            lun.request_timed = HANDOFF_REQ_NONE;
            do_take(lun);
        }
        else if (waited >= g_take_timeout_ms)
        {
            lun.request = HANDOFF_REQ_NONE;
            lun.request_timed = HANDOFF_REQ_NONE;
            ReplyScope reply(lun.request_source == HANDOFF_SRC_NET);
            logmsg("@ERR take id=", (int)lun.scsi_id, " reason=scsi-busy");
        }
    }
    else
    {
        bool quiet = !lun.usb_owns ||
                     (uint32_t)(now - lun.last_io_ms) >= HANDOFF_GIVE_QUIET_MS;

        if (quiet || waited >= HANDOFF_GIVE_TIMEOUT_MS)
        {
            lun.request = HANDOFF_REQ_NONE;
            lun.request_timed = HANDOFF_REQ_NONE;
            do_give(lun, !quiet);
        }
    }
}

// Keep USB storage transfers moving: write buffered USB data to the card and
// run the USB stack.
static void poll_usb_transfer(bool usb_has_media)
{
    // Write buffered USB data to the card once no further step fits in the
    // buffer, or when nothing has been added for a while. The USB host is
    // sending the next step meanwhile.
    if (g_wb.count > 0)
    {
        bool full = g_wb.count + g_wb.chunk > HANDOFF_WB_SECTORS;
        bool idle = (uint32_t)(millis() - g_wb.last_append_ms) >= HANDOFF_WB_IDLE_MS;
        if (full || idle)
        {
            wb_flush_from_main();
        }
    }

    // A storage transfer is a chain of 4 kB steps, each started by the USB
    // stack when the previous one has finished. Run the stack on every pass
    // while a transfer is possible, so that a step does not sit waiting for
    // the once-per-millisecond timer. Only while USB has media: the SCSI
    // side keeps its usual timing the rest of the time.
    if (usb_has_media)
    {
        platform_msc_handoff_task();
    }
}

void usbHandoffPoll()
{
    if (!g_commands_enabled) return;

    if (scsiPhyHostWatchFired())
    {
        logmsg("USB media handoff: the SCSI host did not answer the command held for USB,"
               " bus reset to free the bus (host switched off during the hold?)");
        logmsg("@EVENT scsi-host-gone");
    }

    // The bus is free: a command that was being timed did not end with a
    // status, so it is dropped.
    scsi_transfer_check();

    // This runs with the bus free, so a command noted by
    // usbHandoffScsiCommand() has just ended.
    for (int id = 0; id < S2S_MAX_TARGETS; id++)
    {
        if (g_scsi_ids[id].active)
        {
            g_scsi_ids[id].active = false;
            g_scsi_ids[id].seen = true;
            g_scsi_ids[id].last_ms = millis();
        }
    }

    bool usb_has_media = false;

    for (int i = 0; i < g_handoff_lun_count; i++)
    {
        handoff_lun_t &lun = g_handoff_luns[i];
        image_config_t &img = scsiDiskGetImageConfig(lun.scsi_id);

        if (lun.usb_owns)
        {
            usb_has_media = true;
        }

        // The image USB owns must still be the ejected, held image it was
        // given. Anything else means some code path changed it without going
        // through usbHandoffRevoke().
        if (lun.usb_owns || lun.net_owns)
        {
            if (!g_sdcard_present)
            {
                revoke_lun(lun, "no-card");
            }
            else if (!img.file.isOpen() || !img.usb_hold || !img.ejected)
            {
                revoke_lun(lun, "image-state");
            }
        }

        if (lun.io_errors != lun.io_errors_reported)
        {
            lun.io_errors_reported = lun.io_errors;
            logmsg("@EVENT io-error id=", (int)lun.scsi_id, " count=", (int)lun.io_errors_reported);
        }

        poll_request(lun, img, true);
    }

    images_poll();
    poll_usb_transfer(usb_has_media);

    // The network client's commands and data
    wifiHandoffPoll(false);
}

/*****************************************/
/* Holding a SCSI command for a give     */
/*****************************************/

bool usbHandoffHoldReadyCheck(int scsi_id)
{
    if (!g_hold_ready_check) return false;
    return usbHandoffHoldCommand(scsi_id, 0x00);
}

bool usbHandoffHoldCommand(int scsi_id, uint8_t opcode)
{
    if (!g_handoff_active || g_hold_timeout_ms == 0) return false;

    handoff_lun_t *lun = find_lun(scsi_id);
    if (!lun) return false;
    image_config_t &img = scsiDiskGetImageConfig(scsi_id);

    // The SCSI host has sent the command and waits for the next phase. It
    // is not answered until USB gives the media back, the host resets the
    // bus, or the hold time runs out. Meanwhile only what a give needs runs
    // here: serial commands, USB transfers and the give itself. Takes,
    // "@images" and "@load" wait until the bus is free again.
    logmsg("@EVENT scsi-wait id=", scsi_id, " cmd=", opcode, " timeout_ms=", (int)g_hold_timeout_ms);

    uint32_t start = millis();
    const char *result;
    while (true)
    {
        platform_reset_watchdog();
        platform_poll();

        if (scsiDev.resetFlag)
        {
            result = "bus-reset";
            break;
        }

        bool usb_has_media = false;
        for (int i = 0; i < g_handoff_lun_count; i++)
        {
            handoff_lun_t &other = g_handoff_luns[i];
            poll_request(other, scsiDiskGetImageConfig(other.scsi_id), false);
            if (other.usb_owns)
            {
                usb_has_media = true;
            }
        }

        if (!img.usb_hold)
        {
            result = "given";
            break;
        }

        if ((uint32_t)(millis() - start) >= g_hold_timeout_ms)
        {
            result = "timeout";
            break;
        }

        poll_usb_transfer(usb_has_media);

        // A give can also come from the network client
        wifiHandoffPoll(true);
    }

    logmsg("@EVENT scsi-wait-end id=", scsi_id, " result=", result,
           " ms=", (int)(uint32_t)(millis() - start));

    // Send the reply to the give and the event above before the command goes
    // on. A host switched off during the hold never acknowledges the status
    // byte, and the board then waits on the bus with nothing else running
    // until the bus is reset (at the latest by the watchdog, after 15 s):
    // without this the PC got "@OK give" only then, or lost it. At most
    // 250 ms for USB, when the PC does not take the data.
    wifiHandoffPoll(true);
    platform_flush_usb_log();
    wifiHandoffPoll(true);

    // The host may have been switched off during the hold: then the command
    // never ends and the bus stays busy. Have the bus reset if the host does
    // not answer it (see scsiPhyWatchHost()).
    if (!scsiDev.resetFlag)
    {
        scsiPhyWatchHost(HANDOFF_HOST_WATCH_MS);
    }

    return !img.usb_hold && !scsiDev.resetFlag;
}

/*****************************************/
/* Serial command lines                  */
/*****************************************/

static void serial_status()
{
    for (int i = 0; i < g_handoff_lun_count; i++)
    {
        handoff_lun_t &lun = g_handoff_luns[i];
        image_config_t &img = scsiDiskGetImageConfig(lun.scsi_id);

        uint32_t bgn = 0;
        uint32_t count = 0;
        const char *reason = nullptr;
        bool writable = lun.writable;
        if (lun.usb_owns || lun.net_owns)
        {
            count = lun.sector_count;
        }
        else
        {
            reason = resolve_image(img, &bgn, &count);
            writable = img.file.isWritable();
        }

        // Name of the image file, empty if there is none
        char image[MAX_FILE_PATH];
        controlGetMediaStatus(lun.scsi_id, image, sizeof(image), nullptr);

        // Bytes per microsecond times 1000 is kB/s. 0 until measured.
        int read_kbs = lun.scsi_rate[0].us ? (int)(lun.scsi_rate[0].bytes * 1000 / lun.scsi_rate[0].us) : 0;
        int write_kbs = lun.scsi_rate[1].us ? (int)(lun.scsi_rate[1].bytes * 1000 / lun.scsi_rate[1].us) : 0;

        if (reason)
        {
            logmsg("@LUN lun=", i, " id=", (int)lun.scsi_id, " owner=scsi unavailable=", reason,
                   " scsi_rd_kbs=", read_kbs, " scsi_wr_kbs=", write_kbs, " image=", image);
        }
        else
        {
            logmsg("@LUN lun=", i, " id=", (int)lun.scsi_id,
                   " owner=", lun.usb_owns ? "usb" : (lun.net_owns ? "net" : "scsi"),
                   " sectors=", (int)count, " ro=", writable ? 0 : 1,
                   " scsi_rd_kbs=", read_kbs, " scsi_wr_kbs=", write_kbs, " image=", image);
        }
    }
    logmsg("@OK status luns=", (int)g_handoff_lun_count,
           " take_quiet_ms=", (int)g_take_quiet_ms, " take_timeout_ms=", (int)g_take_timeout_ms,
           " hold_timeout_ms=", (int)g_hold_timeout_ms,
           " hold_ready_check=", g_hold_ready_check ? 1 : 0,
           " platform=", FIRMWARE_NAME_PREFIX,
           " wifi=", wifiHandoffStatus(),
           " git=", g_log_build_git_rev, " build=", g_log_build_timestamp,
           " log_end=", (int)log_get_buffer_len(), wifiFwStatusField());
}

// Parse the optional SCSI ID argument. Returns the LUN, or nullptr after
// having reported the error.
static handoff_lun_t *serial_get_lun(const char *command, const char *arg)
{
    while (*arg == ' ') arg++;

    if (*arg == '\0')
    {
        if (g_handoff_lun_count == 1)
        {
            return &g_handoff_luns[0];
        }
        logmsg("@ERR ", command, " reason=bad-id");
        return nullptr;
    }

    char *end = nullptr;
    long id = strtol(arg, &end, 10);
    while (*end == ' ') end++;
    if (end == arg || *end != '\0' || id < 0 || id >= S2S_MAX_TARGETS)
    {
        logmsg("@ERR ", command, " reason=bad-id");
        return nullptr;
    }

    handoff_lun_t *lun = find_lun((int)id);
    if (!lun)
    {
        logmsg("@ERR ", command, " id=", (int)id, " reason=no-such-lun");
    }
    return lun;
}

// "@images <id>" and "@load <id> <n>" or "@load <id> name=<file name>".
// Both are carried out by usbHandoffPoll() when the SCSI bus is free.
static void serial_images_or_load(const char *command, const char *arg, bool is_load)
{
    while (*arg == ' ') arg++;

    char *end = nullptr;
    long id = strtol(arg, &end, 10);
    if (end == arg || (*end != '\0' && *end != ' ') || id < 0 || id >= S2S_MAX_TARGETS)
    {
        logmsg("@ERR ", command, " reason=bad-id");
        return;
    }
    while (*end == ' ') end++;

    if (!is_load)
    {
        if (*end != '\0')
        {
            logmsg("@ERR ", command, " reason=bad-id");
            return;
        }
        g_images_source = g_command_source;
        g_images_request = (int8_t)id;
        return;
    }

    long n = 0;
    const char *name = "";
    if (strncasecmp(end, "name=", 5) == 0)
    {
        name = end + 5;
    }
    else
    {
        char *rest = nullptr;
        n = strtol(end, &rest, 10);
        while (*rest == ' ') rest++;
        if (*rest != '\0')
        {
            n = 0;
        }
    }

    if ((n < 1 && name[0] == '\0') || strlen(name) >= sizeof(g_load.name))
    {
        logmsg("@ERR ", command, " id=", (int)id, " reason=bad-argument");
        return;
    }

    // A newer "@load" replaces one that has not been carried out yet
    g_load.pending = false;
    g_load.resolved = false;
    g_load.id = (uint8_t)id;
    g_load.n = (int)n;
    g_load.source = g_command_source;
    strcpy(g_load.name, name);
    g_load.pending = true;
}

static void serial_execute(char *line)
{
    // Split the command word from its argument
    char *arg = line;
    while (*arg != '\0' && *arg != ' ') arg++;
    if (*arg == ' ')
    {
        *arg++ = '\0';
    }

    bool is_status = (strcasecmp(line, "@status") == 0);
    bool is_take = (strcasecmp(line, "@take") == 0);
    bool is_give = (strcasecmp(line, "@give") == 0);
    bool is_images = (strcasecmp(line, "@images") == 0);
    bool is_load = (strcasecmp(line, "@load") == 0);

    if (strcasecmp(line, "@wifiscan") == 0)
    {
        wifiHandoffScanCommand();
        return;
    }
    if (strcasecmp(line, "@wifistat") == 0)
    {
        wifiHandoffStatCommand();
        return;
    }
    if (strcasecmp(line, "@wifiget") == 0 || strcasecmp(line, "@wifiset") == 0)
    {
        wifiHandoffIovarCommand(strcasecmp(line, "@wifiset") == 0, arg);
        return;
    }
    if (strcasecmp(line, "@wifirejoin") == 0)
    {
        wifiHandoffRejoinCommand();
        return;
    }

    if (!is_status && !is_take && !is_give && !is_images && !is_load)
    {
        logmsg("@ERR unknown-command, use @status, @take [id], @give [id], @images <id>"
               " or @load <id> <n>|name=<file>");
        return;
    }

    if (!g_commands_enabled)
    {
        logmsg("@ERR ", line + 1, " reason=disabled");
        return;
    }

    if (is_images || is_load)
    {
        serial_images_or_load(line + 1, arg, is_load);
        return;
    }

    if (!g_handoff_active)
    {
        logmsg("@ERR ", line + 1, " reason=disabled");
        return;
    }

    if (is_status)
    {
        serial_status();
        return;
    }

    handoff_lun_t *lun = serial_get_lun(line + 1, arg);
    if (lun)
    {
        // Carried out by usbHandoffPoll() when the SCSI bus is free. A newer
        // request replaces one that has not been carried out yet, and its
        // waiting time starts again.
        lun->request_source = g_command_source;
        lun->request_timed = HANDOFF_REQ_NONE;
        lun->request = is_take ? HANDOFF_REQ_TAKE : HANDOFF_REQ_GIVE;
    }
}

bool usbHandoffSerialInput(char c)
{
    uint32_t now = millis();
    if (g_handoff_line_active && (uint32_t)(now - g_handoff_line_time_ms) > HANDOFF_LINE_TIMEOUT_MS)
    {
        // A line that was started but never finished must not swallow the
        // menu keys typed later.
        g_handoff_line_active = false;
    }
    g_handoff_line_time_ms = now;

    if (!g_handoff_line_active)
    {
        if (c != '@')
        {
            return false;
        }

        g_handoff_line_active = true;
        g_handoff_line_len = 0;
    }

    if (c == '\r' || c == '\n')
    {
        g_handoff_line[g_handoff_line_len] = '\0';
        g_handoff_line_active = false;
        serial_execute(g_handoff_line);
    }
    else if (g_handoff_line_len < sizeof(g_handoff_line) - 1)
    {
        g_handoff_line[g_handoff_line_len++] = c;
    }
    else
    {
        // Too long to be one of our commands, drop the rest of the line
        g_handoff_line_len = 0;
        g_handoff_line[g_handoff_line_len++] = '?';
    }

    return true;
}

bool usbHandoffSerialLineOpen()
{
    return g_handoff_line_active;
}

/*****************************************/
/* Network side (Wi-Fi media handoff)    */
/*****************************************/

void usbHandoffNetCommand(char *line)
{
    g_command_source = HANDOFF_SRC_NET;
    {
        ReplyScope reply(true);
        serial_execute(line);
    }
    g_command_source = HANDOFF_SRC_SERIAL;
}

bool usbHandoffReplyToNet()
{
    return g_reply_net;
}

const char *usbHandoffNetCheck(int scsi_id, uint32_t lba, uint32_t count, bool write)
{
    if (!g_handoff_active) return "disabled";

    handoff_lun_t *lun = find_lun(scsi_id);
    if (!lun) return "no-such-lun";
    if (!lun->net_owns) return "not-taken";
    if (count == 0 || lba >= lun->sector_count || count > lun->sector_count - lba) return "out-of-range";
    if (write && !lun->writable) return "read-only";
    return nullptr;
}

const char *usbHandoffNetTransfer(int scsi_id, uint32_t lba, uint32_t count, uint8_t *buf, bool write)
{
    // Checked again for every piece: the media can be revoked meanwhile
    const char *reason = usbHandoffNetCheck(scsi_id, lba, count, write);
    if (reason) return reason;

    handoff_lun_t &lun = *find_lun(scsi_id);

    // The storage lock keeps the USB interrupt from using the card at the
    // same time, as for the write-behind buffer.
    platform_msc_lock_set(true);
    platform_sd_callback_suspend(true);
    LED_ON();
    bool ok = write ? SD.card()->writeSectors(lun.bgn_sector + lba, buf, count)
                    : SD.card()->readSectors(lun.bgn_sector + lba, buf, count);
    LED_OFF();
    platform_sd_callback_suspend(false);
    platform_msc_lock_set(false);

    lun.last_io_ms = millis();
    if (write)
    {
        lun.stat_sectors += count;
        lun.stat_writes++;
    }
    if (!ok)
    {
        lun.io_errors++;
        return "io-error";
    }
    return nullptr;
}

const char *usbHandoffRestartBlocker(uint32_t quiet_ms)
{
    uint32_t now = millis();
    for (int i = 0; i < g_handoff_lun_count; i++)
    {
        const handoff_lun_t &lun = g_handoff_luns[i];
        if (lun.usb_owns || lun.net_owns || lun.request != HANDOFF_REQ_NONE)
        {
            return "media-taken";
        }
    }
    for (int id = 0; id < S2S_MAX_TARGETS; id++)
    {
        if (g_scsi_ids[id].active ||
            (g_scsi_ids[id].seen && (uint32_t)(now - g_scsi_ids[id].last_ms) < quiet_ms))
        {
            return "scsi-busy";
        }
    }
    return nullptr;
}

bool usbHandoffNetOwnsAny()
{
    for (int i = 0; i < g_handoff_lun_count; i++)
    {
        if (g_handoff_luns[i].net_owns) return true;
    }
    return false;
}

void usbHandoffNetRelease(const char *reason)
{
    for (int i = 0; i < g_handoff_lun_count; i++)
    {
        handoff_lun_t &lun = g_handoff_luns[i];
        if (lun.net_owns && lun.request != HANDOFF_REQ_GIVE)
        {
            logmsg("@EVENT net-release id=", (int)lun.scsi_id, " reason=", reason);
            lun.request_source = HANDOFF_SRC_NET;
            lun.request_timed = HANDOFF_REQ_NONE;
            lun.request = HANDOFF_REQ_GIVE;
        }
    }
}

/*****************************************/
/* USB mass storage callback backends    */
/*****************************************/

bool usbHandoffActive()
{
    return g_handoff_active;
}

uint8_t usbHandoffLunCount()
{
    return g_handoff_lun_count;
}

bool usbHandoffUnitReady(uint8_t lun, bool *media_changed)
{
    *media_changed = false;
    if (lun >= g_handoff_lun_count) return false;

    handoff_lun_t &l = g_handoff_luns[lun];
    if (!l.usb_owns) return false;

    if (l.media_changed)
    {
        l.media_changed = false;
        *media_changed = true;
    }
    return true;
}

void usbHandoffCapacity(uint8_t lun, uint32_t *block_count, uint16_t *block_size)
{
    *block_size = HANDOFF_SECTOR_SIZE;
    *block_count = 0;

    if (lun < g_handoff_lun_count && g_handoff_luns[lun].usb_owns)
    {
        *block_count = g_handoff_luns[lun].sector_count;
    }
}

bool usbHandoffWritable(uint8_t lun)
{
    return lun < g_handoff_lun_count &&
           g_handoff_luns[lun].usb_owns &&
           g_handoff_luns[lun].writable;
}

// Check a transfer request against the media USB owns. Returns the first SD
// card sector of the transfer and the sector count.
static bool check_transfer(uint8_t lun, uint32_t lba, uint32_t offset, uint32_t bufsize,
                           uint32_t *sd_sector, uint32_t *sectors)
{
    if (lun >= g_handoff_lun_count) return false;

    handoff_lun_t &l = g_handoff_luns[lun];
    if (!l.usb_owns) return false;

    if (offset != 0 || bufsize == 0 || (bufsize % HANDOFF_SECTOR_SIZE) != 0) return false;

    uint32_t count = bufsize / HANDOFF_SECTOR_SIZE;
    if (lba >= l.sector_count || count > l.sector_count - lba) return false;

    *sd_sector = l.bgn_sector + lba;
    *sectors = count;
    return true;
}

int32_t usbHandoffRead(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer, uint32_t bufsize)
{
    uint32_t sd_sector = 0;
    uint32_t sectors = 0;
    if (!check_transfer(lun, lba, offset, bufsize, &sd_sector, &sectors))
    {
        return -1;
    }

    handoff_lun_t &l = g_handoff_luns[lun];

    // What the host reads must include what it has just written
    if (g_wb.count > 0 && g_wb.lun == lun && !wb_flush(true, lun))
    {
        return -1;
    }

    // A SCSI transfer of another device may have its stream callback
    // installed. It must not be called for this transfer.
    platform_sd_callback_suspend(true);
    LED_ON();
    bool ok = SD.card()->readSectors(sd_sector, (uint8_t*)buffer, sectors);
    LED_OFF();
    platform_sd_callback_suspend(false);

    l.last_io_ms = millis();
    if (!ok)
    {
        l.io_errors++;
        return -1;
    }
    return (int32_t)bufsize;
}

int32_t usbHandoffWrite(uint8_t lun, uint32_t lba, uint32_t offset, const uint8_t *buffer, uint32_t bufsize)
{
    uint32_t sd_sector = 0;
    uint32_t sectors = 0;
    if (!check_transfer(lun, lba, offset, bufsize, &sd_sector, &sectors))
    {
        return -1;
    }

    handoff_lun_t &l = g_handoff_luns[lun];
    if (!l.writable)
    {
        return -1;
    }

    if (l.write_error_unreported)
    {
        // An earlier write, already acknowledged, did not reach the card.
        // Fail this one so that the host learns about it.
        l.write_error_unreported = false;
        return -1;
    }

    // The buffer holds one run of consecutive sectors. Anything that does
    // not continue it, or does not fit, goes to the card first.
    if (g_wb.count > 0 &&
        (g_wb.lun != lun || lba != g_wb.lba + g_wb.count || g_wb.count + sectors > HANDOFF_WB_SECTORS))
    {
        if (!wb_flush(true, lun))
        {
            return -1;
        }
    }

    if (sectors > HANDOFF_WB_SECTORS)
    {
        // Larger than the buffer: write it directly
        platform_sd_callback_suspend(true);
        LED_ON();
        bool ok = SD.card()->writeSectors(sd_sector, buffer, sectors);
        LED_OFF();
        platform_sd_callback_suspend(false);

        l.last_io_ms = millis();
        l.stat_sectors += sectors;
        l.stat_writes++;
        l.stat_writes_callback++;
        if (!ok)
        {
            l.io_errors++;
            return -1;
        }
        return (int32_t)bufsize;
    }

    if (g_wb.count == 0)
    {
        g_wb.lun = lun;
        g_wb.lba = lba;
    }
    memcpy(g_wb_buf + g_wb.count * HANDOFF_SECTOR_SIZE, buffer, bufsize);
    g_wb.count += sectors;
    g_wb.chunk = sectors;
    g_wb.last_append_ms = millis();
    l.last_io_ms = g_wb.last_append_ms;
    return (int32_t)bufsize;
}

bool usbHandoffHasMedia(uint8_t lun)
{
    return lun < g_handoff_lun_count && g_handoff_luns[lun].usb_owns;
}

bool usbHandoffTakeWriteError(uint8_t lun)
{
    if (lun >= g_handoff_lun_count || !g_handoff_luns[lun].write_error_unreported)
    {
        return false;
    }

    g_handoff_luns[lun].write_error_unreported = false;
    return true;
}

bool usbHandoffSync(uint8_t lun)
{
    if (g_wb.count > 0 && g_wb.lun == lun)
    {
        return wb_flush(true, lun);
    }
    return true;
}

bool usbHandoffStartStop(uint8_t lun, bool start, bool load_eject)
{
    if (lun >= g_handoff_lun_count || !load_eject) return true;

    handoff_lun_t &l = g_handoff_luns[lun];
    if (start)
    {
        // Load: the USB host asks for the media
        if (!l.usb_owns)
        {
            l.request_source = HANDOFF_SRC_USB;
            l.request = HANDOFF_REQ_TAKE;
        }
    }
    else if (l.usb_owns)
    {
        // What the host wrote goes to the card before it lets go of the
        // media. If that fails the eject fails, and the media stays.
        if (g_wb.count > 0 && g_wb.lun == lun && !wb_flush(true, lun))
        {
            return false;
        }

        // Eject: USB stops using the media at once, the main loop gives it
        // back to the SCSI host.
        l.usb_owns = false;
        l.request_source = HANDOFF_SRC_USB;
        l.request = HANDOFF_REQ_GIVE;
    }

    return true;
}

#endif // PLATFORM_HAS_USB_MEDIA_HANDOFF
