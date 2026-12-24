/**
 * ZuluSCSI™ - Copyright (c) 2022-2025 Rabbit Hole Computing™
 * Copyright (c) 2025-2026 Eric Helgeson <eric@bluescsi.com>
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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details. 
 * 
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
**/

// Simple bootloader that loads new firmware from SD card.

#include <ZuluSCSI_platform.h>
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_log.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <SdFat.h>

#ifdef PLATFORM_BOOTLOADER_SIZE

extern SdFs SD;
extern FsFile g_logfile;

bool find_firmware_image(FsFile &file, char name[MAX_FILE_PATH + 1])
{
    FsFile root;
    root.open("/");

    while (file.openNext(&root, O_READ))
    {
        if (file.isDir()) continue;

        int namelen = file.getName(name, MAX_FILE_PATH);

        if (namelen >= sizeof(FIRMWARE_NAME_PREFIX) + 3 &&
            strncasecmp(name, FIRMWARE_NAME_PREFIX, sizeof(FIRMWARE_NAME_PREFIX) - 1) == 0 &&
            strncasecmp(name + namelen - 3, "bin", 3) == 0)
        {
            root.close();
            logmsg("Found firmware file: ", name);
            return true;
        }

        file.close();
    }

    root.close();
    return false;
}

#ifndef PLATFORM_FLASH_SECTOR_ERASE
bool program_firmware(FsFile &file)
{
    uint32_t filesize = file.size();

    if (filesize <= PLATFORM_BOOTLOADER_SIZE)
    {
        logmsg("Firmware file too small: ", (int)filesize, " bytes, minimum ",
               (int)PLATFORM_BOOTLOADER_SIZE);
        return false;
    }

    uint32_t fwsize = filesize - PLATFORM_BOOTLOADER_SIZE;
    uint32_t num_pages = (fwsize + PLATFORM_FLASH_PAGE_SIZE - 1) / PLATFORM_FLASH_PAGE_SIZE;

    // Make sure the buffer is aligned to word boundary
    static uint32_t buffer32[PLATFORM_FLASH_PAGE_SIZE / 4];
    uint8_t *buffer = (uint8_t*)buffer32;

    if (filesize > PLATFORM_FLASH_TOTAL_SIZE)
    {
        logmsg("Firmware too large: ", (int)filesize, " flash size ", (int)PLATFORM_FLASH_TOTAL_SIZE);
        return false;
    }

    if (!file.seek(PLATFORM_BOOTLOADER_SIZE))
    {
        logmsg("Seek failed");
        return false;
    }

    for (int i = 0; i < num_pages; i++)
    {
        if (i % 2)
            LED_ON();
        else
            LED_OFF();
        
        int bytes_read = file.read(buffer, PLATFORM_FLASH_PAGE_SIZE);
        if (bytes_read <= 0)
        {
            logmsg("Firmware file read failed on page ", i);
            return false;
        }

        if (bytes_read < (int)PLATFORM_FLASH_PAGE_SIZE)
        {
            // Only the final page may be short, elsewhere the tail is stale
            if (i != (int)num_pages - 1)
            {
                logmsg("Short read on page ", i, ", got bytes: ", bytes_read);
                return false;
            }
            memset(buffer + bytes_read, 0xFF, PLATFORM_FLASH_PAGE_SIZE - bytes_read);
        }

        if (!platform_rewrite_flash_page(PLATFORM_BOOTLOADER_SIZE + i * PLATFORM_FLASH_PAGE_SIZE, buffer))
        {
            logmsg("Flash programming failed on page ", i);
            return false;
        }
    }

    return true;
}
#else // PLATFORM_FLASH_SECTOR_ERASE
bool program_firmware(FsFile &file)
{
    if (!platform_firmware_erase(file))
    {
        return false;
    }
    if (!platform_firmware_program(file))
    {
        return false;
    }
    return true;
    
}

#endif // PLATFORM_FLASH_SECTOR_ERASE

// Keep a rejected image, but out of the way so the next boot does not retry it
static void move_bad_firmware_aside(const char *name)
{
    char badname[MAX_FILE_PATH + 5];
    size_t namelen = strlen(name);
    if (namelen > MAX_FILE_PATH) return;

    memcpy(badname, name, namelen);
    memcpy(badname + namelen, ".bad", sizeof(".bad"));

    SD.remove(badname); // rename() will not overwrite an existing file
    if (SD.rename(name, badname))
    {
        logmsg("Renamed rejected firmware to ", badname);
    }
    else if (SD.remove(name))
    {
        logmsg("Removed rejected firmware ", name);
    }
    logmsg("Copy the firmware .zip to the SD card again to retry the update");
}

static bool mountSDCard()
{
  // Check for the common case, FAT filesystem as first partition
  if (SD.begin(SD_CONFIG))
    return true;

  // Do we have any kind of card?
  if (!SD.card() || SD.sdErrorCode() != 0)
    return false;

  // Try to mount the whole card as FAT (without partition table)
  if (static_cast<FsVolume*>(&SD)->begin(SD.card(), true, 0))
    return true;

  // Bootloader cannot do anything without FAT
  return false;
}

#ifdef ZULUSCSI_WIFI_HANDOFF
// The way back after a firmware install over Wi-Fi (ZuluSCSI_wifi_update.h).
// zulufw.txt says "state=pending" until the new firmware confirms that its
// Wi-Fi works. It gets WIFI_FW_MAX_STARTS starts, the install's own
// included; at the next one the firmware copied aside before the install,
// zulufw_prev.bin, is put back.
#define WIFI_FW_STATE_FILE "zulufw.txt"
#define WIFI_FW_PREV_FILE "zulufw_prev.bin"
#define WIFI_FW_MAX_STARTS 3

// The bootloader's stack is only the 4 kB of SCRATCH_Y, and the card's write
// path needs much of it: buffers and file objects here are static, and no
// printf-style formatting is used. (A first version with them on the stack
// and snprintf() hung the board at the first counted start.)
static char g_wifi_fw_old[256];
static char g_wifi_fw_new[320];
static FsFile g_wifi_fw_file;

static int wifi_fw_append(char *text, int len, int size, const char *s)
{
    while (*s && len < size - 1) text[len++] = *s++;
    text[len] = '\0';
    return len;
}

// Write zulufw.txt again with a new state and count, keeping its other lines
static bool wifi_fw_write_state(const char *old_text, const char *state, int tries)
{
    char *text = g_wifi_fw_new;
    const int size = (int)sizeof(g_wifi_fw_new);
    char number[4] = { (char)('0' + (tries / 10) % 10), (char)('0' + tries % 10), 0, 0 };
    int len = 0;
    len = wifi_fw_append(text, len, size, "state=");
    len = wifi_fw_append(text, len, size, state);
    len = wifi_fw_append(text, len, size, "\ntries=");
    len = wifi_fw_append(text, len, size, (tries < 10) ? number + 1 : number);
    len = wifi_fw_append(text, len, size, "\n");
    const char *line = old_text;
    while (*line && len < size - 1)
    {
        const char *end = strchr(line, '\n');
        size_t line_len = end ? (size_t)(end - line + 1) : strlen(line);
        if (strncmp(line, "state=", 6) != 0 && strncmp(line, "tries=", 6) != 0 &&
            len + (int)line_len < size)
        {
            memcpy(text + len, line, line_len);
            len += line_len;
        }
        line += line_len;
    }

    g_wifi_fw_file = SD.open(WIFI_FW_STATE_FILE, O_WRONLY | O_CREAT | O_TRUNC);
    if (!g_wifi_fw_file.isOpen()) return false;
    bool ok = (g_wifi_fw_file.write(text, len) == (size_t)len) && g_wifi_fw_file.sync();
    g_wifi_fw_file.close();
    return ok;
}

static void wifi_fw_rollback_check(bool installed_now)
{
    g_wifi_fw_file = SD.open(WIFI_FW_STATE_FILE, O_RDONLY);
    if (!g_wifi_fw_file.isOpen()) return;
    char *text = g_wifi_fw_old;
    int n = g_wifi_fw_file.read(text, sizeof(g_wifi_fw_old) - 1);
    g_wifi_fw_file.close();
    if (n <= 0) return;
    text[n] = '\0';

    if (strncmp(text, "state=pending", 13) != 0)
    {
        return;
    }
    if (installed_now)
    {
        // The new firmware's first start
        logmsg("Firmware installed over Wi-Fi, it has ", (int)WIFI_FW_MAX_STARTS,
               " starts to confirm that it works");
        return;
    }

    const char *t = strstr(text, "tries=");
    int tries = t ? atoi(t + 6) : 0;
    tries++;
    if (tries < WIFI_FW_MAX_STARTS)
    {
        logmsg("Firmware installed over Wi-Fi has not confirmed yet, start ", tries + 1,
               " of ", (int)WIFI_FW_MAX_STARTS);
        wifi_fw_write_state(text, "pending", tries);
        return;
    }

    logmsg("Firmware installed over Wi-Fi did not confirm in ", (int)WIFI_FW_MAX_STARTS,
           " starts, installing the previous firmware from ", WIFI_FW_PREV_FILE);
    g_wifi_fw_file = SD.open(WIFI_FW_PREV_FILE, O_RDONLY);
    FsFile &prev = g_wifi_fw_file;
    if (!prev.isOpen())
    {
        logmsg("No ", WIFI_FW_PREV_FILE, " on the card, keeping the new firmware");
        wifi_fw_write_state(text, "nobackup", tries);
        return;
    }
    if (program_firmware(prev))
    {
        prev.close();
        logmsg("Previous firmware installed again");
        wifi_fw_write_state(text, "rolledback", tries);
    }
    else
    {
        // zulufw.txt stays pending: the next start tries again
        prev.close();
        logmsg("Installing the previous firmware failed");
        platform_emergency_log_save();
    }
}
#endif // ZULUSCSI_WIFI_HANDOFF

extern "C"
int bootloader_main(void)
{
    platform_init();
    g_log_debug = true;

    logmsg("Bootloader version: " __DATE__ " " __TIME__ " " PLATFORM_NAME);

    if (mountSDCard() || mountSDCard())
    {
        FsFile fwfile;
        char name[MAX_FILE_PATH + 1];
        bool installed = false;
        if (find_firmware_image(fwfile, name))
        {
            if (program_firmware(fwfile))
            {
                installed = true;
                logmsg("Firmware update successful!");
                fwfile.close();
                if (!SD.remove(name))
                {
                    logmsg("Failed to remove firmware file");
                }
            }
            else
            {
                logmsg("Firmware update failed!");
                fwfile.close();
                move_bad_firmware_aside(name);
                platform_emergency_log_save();
            }
            
        }
#ifdef ZULUSCSI_WIFI_HANDOFF
        wifi_fw_rollback_check(installed);
#else
        (void)installed;
#endif
    }
    else
    {
        logmsg("Bootloader SD card init failed");
    }

    logmsg("Bootloader continuing to main firmware");
    platform_boot_to_main_firmware();

    return 0;
}

#endif
