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

#include "ZuluSCSI_wifi_update.h"

#ifdef HAS_WIFI_MEDIA_HANDOFF

#include <Arduino.h>
#include <SdFat.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <hardware/regs/addressmap.h>
#include "ZuluSCSI.h"
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_platform.h"

#if __has_include("ZuluSCSI_build_info_generated.h")
#include "ZuluSCSI_build_info_generated.h"
#endif
#ifndef ZULU_BUILD_GIT_REV
#define ZULU_BUILD_GIT_REV "unknown"
#endif
#ifndef ZULU_BUILD_TIMESTAMP
#define ZULU_BUILD_TIMESTAMP "unknown"
#endif

extern SdFs SD;

// Defined in ZuluSCSI_wifi_handoff.cpp
uint32_t wifiCrc32Update(uint32_t crc, const uint8_t *data, uint32_t len);

// The end of the firmware in flash, from the linker script
extern "C" char __flash_binary_end;

#define WIFI_FW_INSTALL_NAME FIRMWARE_NAME_PREFIX "_wifi.bin"

/*****************************************/
/* Build mark                            */
/*****************************************/

// The build mark: "@fwput" accepts a firmware only if its main part carries
// a mark for this board, with wifiupdate=1. Its first word must not appear
// anywhere else in the firmware as plain text, so the search below looks for
// it with every byte one higher.
extern "C" const char g_wifi_fw_mark[];
__attribute__((used)) const char g_wifi_fw_mark[] =
    "ZULUFWID1 env=" FIRMWARE_NAME_PREFIX " wifiupdate=1 git=" ZULU_BUILD_GIT_REV
    " build=" ZULU_BUILD_TIMESTAMP;
static const char k_mark_start_plus1[] = "[VMVGXJE2!";

/*****************************************/
/* SHA-256 and HMAC-SHA256               */
/*****************************************/

struct sha256_ctx
{
    uint32_t h[8];
    uint8_t block[64];
    uint32_t block_len;
    uint64_t total;
};

static const uint32_t k_sha256[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static inline uint32_t ror32(uint32_t x, int n)
{
    return (x >> n) | (x << (32 - n));
}

static void sha256_block(sha256_ctx *c, const uint8_t *p)
{
    uint32_t w[64];
    for (int i = 0; i < 16; i++)
    {
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    }
    for (int i = 16; i < 64; i++)
    {
        uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }

    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (int i = 0; i < 64; i++)
    {
        uint32_t s1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + k_sha256[i] + w[i];
        uint32_t s0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = s0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = cc; cc = b; b = a; a = t1 + t2;
    }
    c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d;
    c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void sha256_init(sha256_ctx *c)
{
    static const uint32_t h0[8] = {
        0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
    };
    memcpy(c->h, h0, sizeof(h0));
    c->block_len = 0;
    c->total = 0;
}

static void sha256_update(sha256_ctx *c, const uint8_t *data, size_t len)
{
    c->total += len;
    while (len > 0)
    {
        uint32_t n = 64 - c->block_len;
        if (n > len) n = len;
        memcpy(c->block + c->block_len, data, n);
        c->block_len += n;
        data += n;
        len -= n;
        if (c->block_len == 64)
        {
            sha256_block(c, c->block);
            c->block_len = 0;
        }
    }
}

static void sha256_final(sha256_ctx *c, uint8_t out[32])
{
    uint64_t bits = c->total * 8;
    uint8_t pad = 0x80;
    sha256_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->block_len != 56)
    {
        sha256_update(c, &zero, 1);
    }
    uint8_t len_be[8];
    for (int i = 0; i < 8; i++)
    {
        len_be[i] = (uint8_t)(bits >> (56 - 8 * i));
    }
    sha256_update(c, len_be, 8);
    for (int i = 0; i < 8; i++)
    {
        out[i * 4] = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)c->h[i];
    }
}

void wifiHmacSha256Hex(const char *key, const char *msg, char out[65])
{
    uint8_t k[64] = { 0 };
    size_t key_len = strlen(key);
    sha256_ctx c;
    if (key_len > sizeof(k))
    {
        sha256_init(&c);
        sha256_update(&c, (const uint8_t *)key, key_len);
        sha256_final(&c, k);
    }
    else
    {
        memcpy(k, key, key_len);
    }

    uint8_t pad[64];
    uint8_t inner[32];
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x36;
    sha256_init(&c);
    sha256_update(&c, pad, sizeof(pad));
    sha256_update(&c, (const uint8_t *)msg, strlen(msg));
    sha256_final(&c, inner);

    uint8_t mac[32];
    for (int i = 0; i < 64; i++) pad[i] = k[i] ^ 0x5c;
    sha256_init(&c);
    sha256_update(&c, pad, sizeof(pad));
    sha256_update(&c, inner, sizeof(inner));
    sha256_final(&c, mac);

    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 32; i++)
    {
        out[i * 2] = hex[mac[i] >> 4];
        out[i * 2 + 1] = hex[mac[i] & 15];
    }
    out[64] = '\0';
    memset(k, 0, sizeof(k));
    memset(pad, 0, sizeof(pad));
}

bool wifiSecretEquals(const char *a, const char *b)
{
    size_t len_a = strlen(a);
    size_t len_b = strlen(b);
    size_t n = (len_a > len_b) ? len_a : len_b;
    uint8_t diff = (len_a != len_b) ? 1 : 0;
    for (size_t i = 0; i < n; i++)
    {
        uint8_t ca = (i < len_a) ? (uint8_t)a[i] : 0;
        uint8_t cb = (i < len_b) ? (uint8_t)b[i] : 0;
        diff |= ca ^ cb;
    }
    return diff == 0;
}

/*****************************************/
/* Files on the card                     */
/*****************************************/

// A firmware file or package in the root that the bootloader or the start-up
// update would take before ours: "other-firmware name=<file>", or nullptr
static const char *find_other_firmware()
{
    static char reason[MAX_FILE_PATH + 32];
    char name[MAX_FILE_PATH + 1];
    const char *found = nullptr;

    FsFile root = SD.open("/", O_RDONLY);
    FsFile f;
    while (root.isOpen() && f.openNext(&root, O_RDONLY))
    {
        bool is_dir = f.isDir();
        int len = (int)f.getName(name, sizeof(name));
        f.close();
        if (is_dir || len <= 0) continue;

        // The bootloader's rule (find_firmware_image()) and the package's
        // (firmware_update())
        bool bin = len >= (int)sizeof(FIRMWARE_NAME_PREFIX) + 3 &&
                   strncasecmp(name, FIRMWARE_NAME_PREFIX, sizeof(FIRMWARE_NAME_PREFIX) - 1) == 0 &&
                   strncasecmp(name + len - 3, "bin", 3) == 0;
        bool package = strncasecmp(name, FIRMWARE_PREFIX, sizeof(FIRMWARE_PREFIX) - 1) == 0;
        if (bin || package)
        {
            snprintf(reason, sizeof(reason), "other-firmware name=%s", name);
            found = reason;
            break;
        }
    }
    root.close();
    return found;
}

// Value of "key=" in the lines of text, or "" if missing
static void state_value(const char *text, const char *key, char *out, size_t out_size)
{
    out[0] = '\0';
    size_t key_len = strlen(key);
    const char *line = text;
    while (*line)
    {
        if (strncmp(line, key, key_len) == 0 && line[key_len] == '=')
        {
            const char *v = line + key_len + 1;
            size_t n = 0;
            while (v[n] != '\0' && v[n] != '\n' && v[n] != '\r' && n < out_size - 1)
            {
                out[n] = v[n];
                n++;
            }
            out[n] = '\0';
            return;
        }
        const char *next = strchr(line, '\n');
        if (!next) break;
        line = next + 1;
    }
}

/*****************************************/
/* Result of an earlier install          */
/*****************************************/

static const char *g_result; // nullptr: no update since the start

static void remove_install_files()
{
    SD.remove(WIFI_FW_STATE_FILE);
    SD.remove(WIFI_FW_PREV_FILE);
}

void wifiFwStartupCheck()
{
    // Keeps the build mark in the firmware
    (void)*(volatile const char *)g_wifi_fw_mark;

    if (!g_sdcard_present)
    {
        return;
    }

    if (SD.exists(WIFI_FW_TMP_FILE))
    {
        SD.remove(WIFI_FW_TMP_FILE);
        logmsg("Wi-Fi firmware update: removed an unfinished ", WIFI_FW_TMP_FILE);
    }

    FsFile f = SD.open(WIFI_FW_STATE_FILE, O_RDONLY);
    if (!f.isOpen())
    {
        return;
    }
    char text[256];
    int n = f.read(text, sizeof(text) - 1);
    f.close();
    text[(n > 0) ? n : 0] = '\0';

    char state[16], git[48], build[32];
    state_value(text, "state", state, sizeof(state));
    state_value(text, "git", git, sizeof(git));
    state_value(text, "build", build, sizeof(build));

    if (strcmp(state, "rolledback") == 0)
    {
        g_result = "rolled-back";
        logmsg("Wi-Fi firmware update: firmware ", git, " did not confirm a good start,"
               " the bootloader put the previous firmware back");
        remove_install_files();
    }
    else if (strcmp(state, "pending") == 0 &&
             strcmp(git, g_log_build_git_rev) == 0 && strcmp(build, g_log_build_timestamp) == 0)
    {
        // Confirmed by the first client, or after a while with Wi-Fi up
        g_result = "pending";
        logmsg("Wi-Fi firmware update: firmware ", git, " installed, waiting for Wi-Fi to confirm it");
    }
    else if (strcmp(state, "pending") == 0)
    {
        g_result = "failed";
        logmsg("Wi-Fi firmware update: firmware ", git, " ", build, " was not installed,"
               " still running ", g_log_build_git_rev, " ", g_log_build_timestamp);
        remove_install_files();
    }
    else
    {
        remove_install_files();
    }
}

void wifiFwConfirm()
{
    if (g_result != nullptr && strcmp(g_result, "pending") == 0)
    {
        remove_install_files();
        g_result = "ok";
        logmsg("Wi-Fi firmware update: confirmed, the previous firmware is no longer kept");
    }
}

const char *wifiFwStatusField()
{
    static char field[32];
    if (g_result == nullptr)
    {
        return "";
    }
    snprintf(field, sizeof(field), " fwupdate=%s", g_result);
    return field;
}

/*****************************************/
/* "@fwput"                              */
/*****************************************/

static struct
{
    bool open;              // zulufw.tmp is open, for writing or reading back
    uint32_t size;
    uint32_t pos;
    const char *error;
    uint8_t vectors[8];     // first bytes of the main part
    uint32_t match;         // bytes of the mark's first word matched
    bool in_mark;
    bool mark_done;
    char mark[128];
    uint32_t mark_len;
    uint32_t client_crc;
    uint32_t verify_pos;
    uint32_t verify_crc;
} g_put;
static FsFile g_put_file;

// The file checked by the last "@fwput", until it is installed
static struct
{
    bool valid;
    uint32_t size;
    uint32_t crc;
    char env[48];
    char git[48];
    char build[32];
} g_ready;

void wifiFwPutAbort()
{
    if (g_put.open)
    {
        g_put_file.close();
        g_put.open = false;
    }
    if (g_sdcard_present)
    {
        SD.remove(WIFI_FW_TMP_FILE);
    }
}

const char *wifiFwPutBegin(uint32_t bytes)
{
    wifiFwPutAbort();
    g_ready.valid = false;
    memset(&g_put, 0, sizeof(g_put));

    if (bytes <= PLATFORM_BOOTLOADER_SIZE + sizeof(g_put.vectors) || bytes > PLATFORM_FLASH_TOTAL_SIZE)
    {
        return "bad-size";
    }
    if (!g_sdcard_present)
    {
        return "no-card";
    }
    const char *other = find_other_firmware();
    if (other)
    {
        return other;
    }

    g_put_file = SD.open(WIFI_FW_TMP_FILE, O_WRONLY | O_CREAT | O_TRUNC);
    if (!g_put_file.isOpen())
    {
        return "sd-write";
    }
    // Contiguous space if the card has it; without, the writes find out
    g_put_file.preAllocate(bytes);

    g_put.open = true;
    g_put.size = bytes;
    return nullptr;
}

// Look for the build mark, one byte at a time
static void mark_scan(uint8_t c)
{
    if (g_put.mark_done)
    {
        return;
    }

    if (g_put.in_mark)
    {
        if (c == 0 || g_put.mark_len == sizeof(g_put.mark) - 1)
        {
            g_put.mark[g_put.mark_len] = '\0';
            g_put.mark_done = true;
            g_put.in_mark = false;
        }
        else
        {
            g_put.mark[g_put.mark_len++] = (char)c;
        }
        return;
    }

    if ((int)c + 1 == (int)(uint8_t)k_mark_start_plus1[g_put.match])
    {
        g_put.match++;
        if (k_mark_start_plus1[g_put.match] == '\0')
        {
            g_put.in_mark = true;
            g_put.mark_len = 0;
            g_put.match = 0;
        }
    }
    else
    {
        // The first word has no repeated start, so only its first letter can
        // begin a new match
        g_put.match = ((int)c + 1 == (int)(uint8_t)k_mark_start_plus1[0]) ? 1 : 0;
    }
}

void wifiFwPutData(const uint8_t *data, uint32_t len)
{
    if (!g_put.open)
    {
        return;
    }

    for (uint32_t i = 0; i < len; i++)
    {
        uint32_t pos = g_put.pos + i;
        if (pos < PLATFORM_BOOTLOADER_SIZE) continue;
        if (pos < PLATFORM_BOOTLOADER_SIZE + sizeof(g_put.vectors))
        {
            g_put.vectors[pos - PLATFORM_BOOTLOADER_SIZE] = data[i];
        }
        mark_scan(data[i]);
    }

    if (!g_put.error && g_put_file.write(data, len) != len)
    {
        g_put.error = "sd-write";
    }
    g_put.pos += len;
}

const char *wifiFwPutEnd(uint32_t client_crc, uint32_t received_crc)
{
    if (!g_put.open)
    {
        return "sd-write";
    }
    if (!g_put.error && !g_put_file.sync())
    {
        g_put.error = "sd-write";
    }
    if (g_put.error)
    {
        const char *error = g_put.error;
        wifiFwPutAbort();
        return error;
    }
    if (received_crc != client_crc)
    {
        wifiFwPutAbort();
        return "crc";
    }

    g_put_file.close();
    g_put_file = SD.open(WIFI_FW_TMP_FILE, O_RDONLY);
    if (!g_put_file.isOpen() || g_put_file.size() != g_put.size)
    {
        g_put.open = true;
        wifiFwPutAbort();
        return "sd-read";
    }
    g_put.client_crc = client_crc;
    g_put.verify_pos = 0;
    g_put.verify_crc = 0;
    return nullptr;
}

bool wifiFwVerifyStep(uint8_t *buf, uint32_t buf_size)
{
    if (!g_put.open || g_put.error)
    {
        return true;
    }

    uint32_t n = g_put.size - g_put.verify_pos;
    if (n > buf_size) n = buf_size;
    int got = g_put_file.read(buf, n);
    if (got != (int)n)
    {
        g_put.error = "sd-read";
        return true;
    }
    g_put.verify_crc = wifiCrc32Update(g_put.verify_crc, buf, n);
    g_put.verify_pos += n;
    return g_put.verify_pos == g_put.size;
}

// "key=value" of the build mark
static bool mark_field(const char *key, char *out, size_t out_size)
{
    size_t key_len = strlen(key);
    const char *p = g_put.mark;
    while (*p)
    {
        while (*p == ' ') p++;
        const char *end = p;
        while (*end && *end != ' ') end++;
        if ((size_t)(end - p) > key_len && strncmp(p, key, key_len) == 0 && p[key_len] == '=')
        {
            size_t n = end - p - key_len - 1;
            if (n >= out_size) n = out_size - 1;
            memcpy(out, p + key_len + 1, n);
            out[n] = '\0';
            return true;
        }
        p = end;
    }
    out[0] = '\0';
    return false;
}

const char *wifiFwPutResult(const char **env, const char **git)
{
    const char *reason = g_put.error;
    if (g_put.open)
    {
        g_put_file.close();
        g_put.open = false;
    }

    char e[sizeof(g_ready.env)], w[8], g[sizeof(g_ready.git)], b[sizeof(g_ready.build)];
    if (!reason && g_put.verify_crc != g_put.client_crc)
    {
        reason = "crc";
    }
    if (!reason && (g_put.vectors[3] != 0x20 || g_put.vectors[7] != 0x10))
    {
        // The bootloader's test of the first page (platform_rewrite_flash_page())
        reason = "bad-image";
    }
    if (!reason && (!g_put.mark_done || !mark_field("env", e, sizeof(e))))
    {
        reason = "no-mark";
    }
    if (!reason && strcmp(e, FIRMWARE_NAME_PREFIX) != 0)
    {
        reason = "wrong-board";
    }
    if (!reason && (!mark_field("wifiupdate", w, sizeof(w)) || strcmp(w, "1") != 0))
    {
        reason = "no-wifi-update";
    }

    if (reason)
    {
        SD.remove(WIFI_FW_TMP_FILE);
        return reason;
    }

    mark_field("git", g, sizeof(g));
    mark_field("build", b, sizeof(b));
    g_ready.valid = true;
    g_ready.size = g_put.size;
    g_ready.crc = g_put.client_crc;
    strlcpy(g_ready.env, e, sizeof(g_ready.env));
    strlcpy(g_ready.git, g[0] ? g : "unknown", sizeof(g_ready.git));
    strlcpy(g_ready.build, b[0] ? b : "unknown", sizeof(g_ready.build));
    *env = g_ready.env;
    *git = g_ready.git;
    logmsg("Wi-Fi firmware update: received and checked firmware ", g_ready.git, " ", g_ready.build,
           ", ", (int)g_ready.size, " bytes");
    return nullptr;
}

/*****************************************/
/* "@fwinstall"                          */
/*****************************************/

const char *wifiFwInstallCheck(uint32_t crc)
{
    if (!g_ready.valid || !g_sdcard_present)
    {
        return "no-file";
    }
    FsFile f = SD.open(WIFI_FW_TMP_FILE, O_RDONLY);
    bool same = f.isOpen() && f.size() == g_ready.size;
    f.close();
    if (!same)
    {
        g_ready.valid = false;
        return "no-file";
    }
    if (crc != g_ready.crc)
    {
        return "crc";
    }
    return find_other_firmware();
}

static struct
{
    bool open;
    bool checking;
    uint32_t size;
    uint32_t pos;
    uint32_t crc;
    uint32_t check_crc;
    const char *error;
} g_bak;
static FsFile g_bak_file;

const char *wifiFwBackupBegin()
{
    if (g_bak.open)
    {
        g_bak_file.close();
    }
    memset(&g_bak, 0, sizeof(g_bak));

    uint32_t size = (uint32_t)&__flash_binary_end - XIP_BASE;
    if (size <= PLATFORM_BOOTLOADER_SIZE || size > PLATFORM_FLASH_TOTAL_SIZE)
    {
        logmsg("Wi-Fi firmware update: the running firmware's size is not plausible: ", (int)size);
        return "backup-size";
    }

    SD.remove(WIFI_FW_PREV_FILE);
    g_bak_file = SD.open(WIFI_FW_PREV_FILE, O_WRONLY | O_CREAT | O_TRUNC);
    if (!g_bak_file.isOpen())
    {
        return "sd-write";
    }
    g_bak_file.preAllocate(size);
    g_bak.open = true;
    g_bak.size = size;
    return nullptr;
}

const char *wifiFwBackupError()
{
    return g_bak.error ? g_bak.error : "sd-write";
}

void wifiFwBackupCancel()
{
    if (g_bak.open)
    {
        g_bak_file.close();
        g_bak.open = false;
    }
    SD.remove(WIFI_FW_PREV_FILE);
}

static int backup_fail(const char *error)
{
    g_bak.error = error;
    g_bak_file.close();
    g_bak.open = false;
    SD.remove(WIFI_FW_PREV_FILE);
    return -1;
}

int wifiFwBackupStep(uint8_t *buf, uint32_t buf_size)
{
    if (!g_bak.open)
    {
        return -1;
    }

    uint32_t n = g_bak.size - g_bak.pos;
    if (n > buf_size) n = buf_size;

    if (!g_bak.checking)
    {
        // The firmware as it is in flash, bootloader area included, which is
        // the layout of a .bin file
        memcpy(buf, (const void *)(XIP_BASE + g_bak.pos), n);
        g_bak.crc = wifiCrc32Update(g_bak.crc, buf, n);
        if (g_bak_file.write(buf, n) != n)
        {
            return backup_fail("sd-write");
        }
        g_bak.pos += n;
        if (g_bak.pos == g_bak.size)
        {
            g_bak_file.close();
            g_bak_file = SD.open(WIFI_FW_PREV_FILE, O_RDONLY);
            if (!g_bak_file.isOpen())
            {
                return backup_fail("sd-read");
            }
            g_bak.checking = true;
            g_bak.pos = 0;
        }
        return 0;
    }

    if (g_bak_file.read(buf, n) != (int)n)
    {
        return backup_fail("sd-read");
    }
    g_bak.check_crc = wifiCrc32Update(g_bak.check_crc, buf, n);
    g_bak.pos += n;
    if (g_bak.pos < g_bak.size)
    {
        return 0;
    }

    g_bak_file.close();
    g_bak.open = false;
    if (g_bak.check_crc != g_bak.crc)
    {
        return backup_fail("backup-crc");
    }
    logmsg("Wi-Fi firmware update: copied the running firmware to ", WIFI_FW_PREV_FILE,
           ", ", (int)g_bak.size, " bytes");
    return 1;
}

const char *wifiFwInstallFinish()
{
    // The state file first: with it, a power cut at any later point still
    // leaves the bootloader a way back
    FsFile f = SD.open(WIFI_FW_STATE_FILE, O_WRONLY | O_CREAT | O_TRUNC);
    if (!f.isOpen())
    {
        return "sd-write";
    }
    char text[256];
    int len = snprintf(text, sizeof(text), "state=pending\ntries=0\ngit=%s\nbuild=%s\nprev=%s\n",
                       g_ready.git, g_ready.build, g_log_build_git_rev);
    bool written = (f.write(text, len) == (size_t)len) && f.sync();
    f.close();
    if (!written)
    {
        SD.remove(WIFI_FW_STATE_FILE);
        return "sd-write";
    }

    if (!SD.rename(WIFI_FW_TMP_FILE, WIFI_FW_INSTALL_NAME))
    {
        SD.remove(WIFI_FW_STATE_FILE);
        return "sd-write";
    }

    g_ready.valid = false;
    logmsg("Wi-Fi firmware update: ", WIFI_FW_INSTALL_NAME, " is ready for the bootloader,"
           " restarting to install firmware ", g_ready.git);
    return nullptr;
}

#endif // HAS_WIFI_MEDIA_HANDOFF
