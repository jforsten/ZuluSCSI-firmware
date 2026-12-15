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

// The board runs its own IP stack (lwIP, from the arduino-pico core) on the
// Wi-Fi interface and serves one TCP client at a time. The client speaks
// the serial port's '@' commands, plus "@read" and "@write" for sector data
// in binary. Everything runs from the main loop, like the rest of the
// firmware: received frames reach lwIP from platform_network_poll(), and the
// client's commands and data are handled in wifiHandoffPoll().
//
// The Wi-Fi interface carries either this or a SCSI network device
// (DaynaPORT), not both: they would have to share one MAC address.

#include "ZuluSCSI_wifi_handoff.h"

#ifdef HAS_WIFI_MEDIA_HANDOFF

#include <Arduino.h>
#include <minIni.h>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <scsi.h>
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_disk.h"
#include "ZuluSCSI_usb_handoff.h"
#include "ZuluSCSI_platform_network.h"
#include <network.h>

extern "C" {
#include <lwip/init.h>
#include <lwip/netif.h>
#include <lwip/ip.h>
#include <lwip/etharp.h>
#include <lwip/dhcp.h>
#include <lwip/tcp.h>
#include <lwip/timeouts.h>
#include <lwip/apps/mdns.h>
#include <netif/ethernet.h>
#include <cyw43.h>
}

#define WIFI_HANDOFF_DEFAULT_PORT 4321
#define WIFI_HANDOFF_PROTOCOL_VERSION 1

// Sectors per SD card read or write of "@read" and "@write": 8 kB
#define WIFI_HANDOFF_BUF_SECTORS 16
#define WIFI_HANDOFF_SECTOR_SIZE 512

// Largest sector count of one "@read" or "@write"
#define WIFI_HANDOFF_MAX_COUNT 65535

// Data moved per pass of the main loop, so that the SCSI host is served in
// between
#define WIFI_HANDOFF_STEP_BYTES 16384

// When the client is gone while it has media, the media goes back to the
// SCSI host this long later, unless a client has connected again meanwhile.
#define WIFI_HANDOFF_RELEASE_MS 30000

// TCP keepalive, so that a client that vanished without closing the
// connection (Wi-Fi lost, PC asleep) is noticed: first probe after 10 s of
// silence, then every 3 s, given up after 3 unanswered probes.
#define WIFI_HANDOFF_KEEPALIVE_IDLE_MS 10000
#define WIFI_HANDOFF_KEEPALIVE_INTVL_MS 3000
#define WIFI_HANDOFF_KEEPALIVE_CNT 3

// Text lines waiting for room in the TCP send buffer
#define WIFI_HANDOFF_TXT_SIZE 4096

// Received data is moved out of lwIP into this buffer at once, so that the
// TCP window opens again right away. Left in lwIP until used, data closed
// the window while each piece went to the card, and the client waited a
// round trip per piece: writes ran at about 130 kB/s.
#define WIFI_HANDOFF_RX_SIZE 16384

// Longest command line: "@load <id> name=" and a file name
#define WIFI_HANDOFF_LINE_MAX (MAX_FILE_PATH + 32)

static bool g_running;
static struct netif g_netif;
static bool g_dhcp;
static bool g_ip_reported;
static uint16_t g_port = WIFI_HANDOFF_DEFAULT_PORT;
static char g_key[64];
static char g_hostname[33] = "zuluscsi";
static struct tcp_pcb *g_listen_pcb;

// Frame being sent: lwIP hands over one pbuf (LWIP_NETIF_TX_SINGLE_PBUF), but
// copy anyway in case a chain comes.
static uint8_t g_tx_frame[1536] __attribute__((aligned(4)));

// Sector buffer of "@read" and "@write"
static uint8_t g_buf[WIFI_HANDOFF_BUF_SECTORS * WIFI_HANDOFF_SECTOR_SIZE] __attribute__((aligned(4)));

static uint32_t g_crc_table[256];

// Received data not yet used: g_rx_len bytes from g_rx_head, wrapping
static uint8_t g_rx[WIFI_HANDOFF_RX_SIZE];
static uint32_t g_rx_head;
static uint32_t g_rx_len;

enum session_state_t : uint8_t
{
    SESSION_LINE = 0,     // waiting for a command line
    SESSION_READ_DATA,    // sending the data of "@read"
    SESSION_WRITE_DATA,   // receiving the data of "@write"
};

static struct
{
    struct tcp_pcb *pcb;   // nullptr: no client
    struct pbuf *rx;       // received, not yet moved to g_rx: waits for room
    bool remote_closed;
    bool close_requested;
    bool authed;
    session_state_t state;

    // "@read" and "@write" in progress
    uint8_t id;
    uint32_t lba;
    uint32_t count;
    uint32_t sectors_done;  // read from or written to the card
    uint32_t bytes_done;    // sent or received over the network
    uint32_t buf_pos;       // read: bytes of g_buf sent; write: bytes of g_buf filled
    uint32_t buf_len;       // read: bytes in g_buf
    uint32_t crc;
    const char *error;      // first error; the transfer still runs to its end
    uint32_t start_ms;
} g_s;

// Text for the client, sent whenever no binary data is in progress
static char g_txt[WIFI_HANDOFF_TXT_SIZE];
static uint32_t g_txt_len;
static uint32_t g_txt_dropped;

// The client was lost while it had media
static bool g_lost_pending;
static uint32_t g_lost_ms;

// Counters for "@wifistat"
static struct
{
    uint32_t frames;
    uint32_t frame_bytes;
    uint32_t tx_frames;
    uint32_t tx_fail;
    int tx_last_err;
    uint32_t alloc_fail;
    uint32_t input_err;
    uint32_t rx_max;        // most received bytes waiting to be used
    uint32_t poll_gap_max;  // longest time between two wifiHandoffPoll() calls, ms
    uint32_t step_max;      // longest session_poll(), ms
    uint32_t last_poll_ms;
} g_stat;

// "@wifiscan" in progress, and whether the network client asked for it
static bool g_scan_pending;
static bool g_scan_to_net;

/*****************************************/
/* CRC-32 (IEEE 802.3, as zlib.crc32)    */
/*****************************************/

static void crc_init()
{
    for (uint32_t i = 0; i < 256; i++)
    {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
        {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        g_crc_table[i] = c;
    }
}

// Running value starts at 0, as zlib.crc32(data, value)
static uint32_t crc_update(uint32_t crc, const uint8_t *data, uint32_t len)
{
    crc = ~crc;
    while (len--)
    {
        crc = g_crc_table[(crc ^ *data++) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

/*****************************************/
/* Network interface                     */
/*****************************************/

static err_t netif_linkoutput(struct netif *netif, struct pbuf *p)
{
    (void)netif;
    if (p->tot_len > sizeof(g_tx_frame))
    {
        return ERR_IF;
    }

    const void *frame = p->payload;
    if (p->next != nullptr)
    {
        pbuf_copy_partial(p, g_tx_frame, p->tot_len, 0);
        frame = g_tx_frame;
    }

    int ret = cyw43_send_ethernet(&cyw43_state, CYW43_ITF_STA, p->tot_len, frame, false);
    g_stat.tx_frames++;
    if (ret != 0)
    {
        g_stat.tx_fail++;
        g_stat.tx_last_err = ret;
    }
    return (ret == 0) ? ERR_OK : ERR_IF;
}

// Multicast groups (mDNS) have to be let through by the Wi-Fi chip
static err_t netif_igmp_filter(struct netif *netif, const ip4_addr_t *group, enum netif_mac_filter_action action)
{
    (void)netif;
    uint8_t mac[6] = { 0x01, 0x00, 0x5e,
                       (uint8_t)(ip4_addr2(group) & 0x7f), ip4_addr3(group), ip4_addr4(group) };
    cyw43_wifi_update_multicast_filter(&cyw43_state, mac, action == NETIF_ADD_MAC_FILTER);
    return ERR_OK;
}

static err_t netif_setup(struct netif *netif)
{
    netif->name[0] = 'w';
    netif->name[1] = 'l';
    netif->output = etharp_output;
    netif->linkoutput = netif_linkoutput;
    netif->mtu = 1500;
    netif->hwaddr_len = 6;
    memcpy(netif->hwaddr, platform_network_mac(), 6);
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET | NETIF_FLAG_IGMP;
    netif_set_hostname(netif, g_hostname);
    netif_set_igmp_mac_filter(netif, netif_igmp_filter);
    return ERR_OK;
}

// Every received frame comes here instead of going to a SCSI network device
static bool frame_hook(const uint8_t *frame, size_t len)
{
    if (len > 0xFFFF)
    {
        return true;
    }

    g_stat.frames++;
    g_stat.frame_bytes += len;
    struct pbuf *p = pbuf_alloc(PBUF_RAW, (u16_t)len, PBUF_POOL);
    if (p != nullptr)
    {
        pbuf_take(p, frame, (u16_t)len);
        if (g_netif.input(p, &g_netif) != ERR_OK)
        {
            g_stat.input_err++;
            pbuf_free(p);
        }
    }
    else
    {
        g_stat.alloc_fail++;
    }
    return true;
}

static void link_hook(bool up)
{
    if (up)
    {
        // No power saving: with it the chip sleeps between beacons, and the
        // access point holds data for the board meanwhile. Measured on the
        // Pico 2 W: writes to the board ran at 8 kB/s, ping took up to 0.8 s.
        // The board has bus or USB power, so nothing is gained by saving.
        int ret = cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM);
        if (ret != 0)
        {
            logmsg("Wi-Fi media handoff: could not turn off Wi-Fi power saving: ", ret);
        }

        netif_set_link_up(&g_netif);

        // The mDNS group, now that the chip accepts filter changes
        ip4_addr_t mdns_group;
        IP4_ADDR(&mdns_group, 224, 0, 0, 251);
        netif_igmp_filter(&g_netif, &mdns_group, NETIF_ADD_MAC_FILTER);
    }
    else
    {
        netif_set_link_down(&g_netif);
    }
}

static void mdns_txt(struct mdns_service *service, void *userdata)
{
    (void)userdata;
    static const char txt[] = "proto=zuluscsi-media-handoff";
    mdns_resp_add_service_txtitem(service, txt, sizeof(txt) - 1);
}

/*****************************************/
/* Text to the client                    */
/*****************************************/

static void txt_send(const char *text, size_t len)
{
    if (g_s.pcb == nullptr)
    {
        return;
    }

    if (g_txt_len + len + 1 > sizeof(g_txt))
    {
        g_txt_dropped++;
        return;
    }
    memcpy(g_txt + g_txt_len, text, len);
    g_txt_len += len;
    g_txt[g_txt_len++] = '\n';
}

static void txt_sendf(const char *format, ...) __attribute__((format(printf, 1, 2)));
static void txt_sendf(const char *format, ...)
{
    char line[WIFI_HANDOFF_LINE_MAX + 64];
    va_list ap;
    va_start(ap, format);
    int len = vsnprintf(line, sizeof(line), format, ap);
    va_end(ap);
    if (len < 0) return;
    if (len >= (int)sizeof(line)) len = sizeof(line) - 1;
    txt_send(line, len);
}

// Send as much waiting text as the TCP send buffer takes. True when all of
// it has gone.
static bool txt_flush()
{
    if (g_s.pcb == nullptr)
    {
        g_txt_len = 0;
        return true;
    }

    if (g_txt_dropped)
    {
        uint32_t dropped = g_txt_dropped;
        g_txt_dropped = 0;
        txt_sendf("@EVENT lines-dropped count=%u", (unsigned)dropped);
    }

    while (g_txt_len > 0)
    {
        uint32_t space = tcp_sndbuf(g_s.pcb);
        if (space == 0 || tcp_sndqueuelen(g_s.pcb) >= TCP_SND_QUEUELEN - 1)
        {
            return false;
        }

        uint32_t n = (g_txt_len < space) ? g_txt_len : space;
        if (tcp_write(g_s.pcb, g_txt, (u16_t)n, TCP_WRITE_FLAG_COPY) != ERR_OK)
        {
            return false;
        }
        memmove(g_txt, g_txt + n, g_txt_len - n);
        g_txt_len -= n;
    }
    return true;
}

// The handoff's '@' lines: replies to this client's commands, and all events
static void log_hook(const char *msg, size_t len)
{
    if (g_s.pcb == nullptr || (g_key[0] && !g_s.authed))
    {
        return;
    }

    if (len == 0 || msg[0] != '@')
    {
        return;
    }

    if (strncmp(msg, "@EVENT", 6) == 0 || usbHandoffReplyToNet())
    {
        txt_send(msg, len);
    }
}

/*****************************************/
/* Client connection                     */
/*****************************************/

// Move received data from lwIP to g_rx as far as it fits, and open the TCP
// window for that much
static void rx_pull()
{
    while (g_s.rx != nullptr && g_rx_len < sizeof(g_rx))
    {
        uint32_t n = sizeof(g_rx) - g_rx_len;
        if (n > g_s.rx->tot_len) n = g_s.rx->tot_len;

        uint32_t tail = (g_rx_head + g_rx_len) % sizeof(g_rx);
        uint32_t first = sizeof(g_rx) - tail;
        if (first > n) first = n;
        pbuf_copy_partial(g_s.rx, g_rx + tail, (u16_t)first, 0);
        if (n > first)
        {
            pbuf_copy_partial(g_s.rx, g_rx, (u16_t)(n - first), (u16_t)first);
        }
        g_rx_len += n;
        if (g_rx_len > g_stat.rx_max) g_stat.rx_max = g_rx_len;

        g_s.rx = pbuf_free_header(g_s.rx, (u16_t)n);
        if (g_s.pcb)
        {
            tcp_recved(g_s.pcb, (u16_t)n);
        }
    }
}

// Copy n bytes from the start of the received data
static void rx_copy(void *dst, uint32_t n)
{
    uint32_t first = sizeof(g_rx) - g_rx_head;
    if (first > n) first = n;
    memcpy(dst, g_rx + g_rx_head, first);
    if (n > first)
    {
        memcpy((uint8_t *)dst + first, g_rx, n - first);
    }
}

// Offset of the first line end in the received data, or -1
static int rx_find_newline()
{
    for (uint32_t i = 0; i < g_rx_len; i++)
    {
        if (g_rx[(g_rx_head + i) % sizeof(g_rx)] == '\n') return (int)i;
    }
    return -1;
}

// Use up n bytes of the received data
static void rx_consume(uint32_t n)
{
    g_rx_head = (g_rx_head + n) % sizeof(g_rx);
    g_rx_len -= n;
    rx_pull();
}

static void session_forget()
{
    if (g_s.rx)
    {
        pbuf_free(g_s.rx);
    }
    memset(&g_s, 0, sizeof(g_s));
    g_rx_head = 0;
    g_rx_len = 0;
    g_txt_len = 0;
    g_txt_dropped = 0;
}

// The client is gone. Media it had goes back to the SCSI host a while later,
// unless a client comes back.
static void client_lost(const char *reason)
{
    logmsg("Wi-Fi media handoff: client disconnected (", reason, ")");
    if (usbHandoffNetOwnsAny())
    {
        logmsg("@EVENT net-client-lost reason=", reason, " release_ms=", (int)WIFI_HANDOFF_RELEASE_MS);
        g_lost_pending = true;
        g_lost_ms = millis();
    }
}

static void session_close(const char *reason)
{
    struct tcp_pcb *pcb = g_s.pcb;
    if (pcb)
    {
        tcp_arg(pcb, nullptr);
        tcp_recv(pcb, nullptr);
        tcp_err(pcb, nullptr);
        if (tcp_close(pcb) != ERR_OK)
        {
            tcp_abort(pcb);
        }
    }
    session_forget();
    client_lost(reason);
}

static err_t on_recv(void *arg, struct tcp_pcb *pcb, struct pbuf *p, err_t err)
{
    (void)arg;
    if (pcb != g_s.pcb)
    {
        if (p) pbuf_free(p);
        return ERR_OK;
    }

    if (p == nullptr)
    {
        // The client closed its side. What it sent before is still handled.
        g_s.remote_closed = true;
        return ERR_OK;
    }

    if (err != ERR_OK)
    {
        pbuf_free(p);
        return err;
    }

    // Kept until used: the TCP window stays closed for data not handled yet
    if (g_s.rx)
    {
        pbuf_cat(g_s.rx, p);
    }
    else
    {
        g_s.rx = p;
    }
    rx_pull();
    return ERR_OK;
}

static void on_err(void *arg, err_t err)
{
    (void)arg;
    // lwIP has freed the connection already
    g_s.pcb = nullptr;
    session_forget();
    client_lost(err == ERR_ABRT ? "aborted" : (err == ERR_RST ? "reset" : "error"));
}

static err_t on_accept(void *arg, struct tcp_pcb *pcb, err_t err)
{
    (void)arg;
    if (err != ERR_OK || pcb == nullptr)
    {
        return ERR_VAL;
    }

    if (g_s.pcb)
    {
        // One client at a time. The newer one wins, as the older one is
        // most likely a connection whose client went away.
        struct tcp_pcb *old = g_s.pcb;
        tcp_arg(old, nullptr);
        tcp_recv(old, nullptr);
        tcp_err(old, nullptr);
        tcp_abort(old);
        session_forget();
        logmsg("Wi-Fi media handoff: client replaced by a new connection");
    }

    session_forget();
    g_s.pcb = pcb;
    g_lost_pending = false;

    tcp_arg(pcb, nullptr);
    tcp_recv(pcb, on_recv);
    tcp_err(pcb, on_err);
    tcp_nagle_disable(pcb);
    ip_set_option(pcb, SOF_KEEPALIVE);
    pcb->keep_idle = WIFI_HANDOFF_KEEPALIVE_IDLE_MS;
    pcb->keep_intvl = WIFI_HANDOFF_KEEPALIVE_INTVL_MS;
    pcb->keep_cnt = WIFI_HANDOFF_KEEPALIVE_CNT;

    char addr[IP4ADDR_STRLEN_MAX];
    ip4addr_ntoa_r(ip_2_ip4(&pcb->remote_ip), addr, sizeof(addr));
    logmsg("Wi-Fi media handoff: client ", addr, " connected");

    txt_sendf("@HELLO zuluscsi-media-handoff version=%d platform=%s auth=%s",
              WIFI_HANDOFF_PROTOCOL_VERSION, FIRMWARE_NAME_PREFIX, g_key[0] ? "required" : "none");
    return ERR_OK;
}

/*****************************************/
/* Commands                              */
/*****************************************/

// "<id> <lba> <count>" of "@read" and "@write"
static bool parse_transfer(const char *arg, uint8_t *id, uint32_t *lba, uint32_t *count)
{
    char *end = nullptr;
    long v_id = strtol(arg, &end, 10);
    if (end == arg) return false;
    const char *p = end;
    unsigned long v_lba = strtoul(p, &end, 10);
    if (end == p) return false;
    p = end;
    unsigned long v_count = strtoul(p, &end, 10);
    if (end == p) return false;
    while (*end == ' ') end++;
    if (*end != '\0') return false;

    if (v_id < 0 || v_id >= S2S_MAX_TARGETS || v_count == 0 || v_count > WIFI_HANDOFF_MAX_COUNT)
    {
        return false;
    }
    *id = (uint8_t)v_id;
    *lba = (uint32_t)v_lba;
    *count = (uint32_t)v_count;
    return true;
}

static void start_transfer(session_state_t state, uint8_t id, uint32_t lba, uint32_t count, const char *error)
{
    g_s.state = state;
    g_s.id = id;
    g_s.lba = lba;
    g_s.count = count;
    g_s.sectors_done = 0;
    g_s.bytes_done = 0;
    g_s.buf_pos = 0;
    g_s.buf_len = 0;
    g_s.crc = 0;
    g_s.error = error;
    g_s.start_ms = millis();
}

static void execute_line(char *line)
{
    if (line[0] != '@')
    {
        txt_send("@ERR unknown-command", 20);
        return;
    }

    // Command word and argument
    char *arg = line;
    while (*arg != '\0' && *arg != ' ') arg++;
    char saved = *arg;
    *arg = '\0';
    char command[16];
    strlcpy(command, line + 1, sizeof(command));
    *arg = saved;
    while (*arg == ' ') arg++;

    bool allowed = !g_key[0] || g_s.authed;

    if (strcasecmp(command, "auth") == 0)
    {
        if (!g_key[0] || strcmp(arg, g_key) == 0)
        {
            g_s.authed = true;
            txt_send("@OK auth", 8);
        }
        else
        {
            logmsg("Wi-Fi media handoff: wrong key from the client");
            txt_send("@ERR auth reason=bad-key", 24);
        }
        return;
    }

    if (strcasecmp(command, "quit") == 0)
    {
        txt_send("@OK quit", 8);
        g_s.close_requested = true;
        return;
    }

    bool is_read = (strcasecmp(command, "read") == 0);
    bool is_write = (strcasecmp(command, "write") == 0);
    if (is_read || is_write)
    {
        uint8_t id = 0;
        uint32_t lba = 0;
        uint32_t count = 0;
        if (!parse_transfer(arg, &id, &lba, &count))
        {
            txt_sendf("@ERR %s reason=bad-argument", command);
            if (is_write)
            {
                // The data that follows cannot be told apart from commands
                g_s.close_requested = true;
            }
            return;
        }

        const char *reason = allowed ? usbHandoffNetCheck(id, lba, count, is_write) : "auth-required";
        if (is_read)
        {
            if (reason)
            {
                txt_sendf("@ERR read id=%d reason=%s", id, reason);
                return;
            }
            txt_sendf("@DATA read id=%d lba=%u count=%u bytes=%u",
                      id, (unsigned)lba, (unsigned)count, (unsigned)(count * WIFI_HANDOFF_SECTOR_SIZE));
            start_transfer(SESSION_READ_DATA, id, lba, count, nullptr);
        }
        else
        {
            // The data comes anyway; it is received and dropped on error
            start_transfer(SESSION_WRITE_DATA, id, lba, count, reason);
        }
        return;
    }

    if (!allowed)
    {
        txt_sendf("@ERR %s reason=auth-required", command);
        return;
    }

    // Everything else is a command of the serial port
    usbHandoffNetCommand(line);
}

// Handle one complete command line, if one has arrived
static bool line_step()
{
    if (g_rx_len == 0)
    {
        return false;
    }

    int pos = rx_find_newline();
    if (pos < 0)
    {
        if (g_rx_len > WIFI_HANDOFF_LINE_MAX)
        {
            rx_consume(g_rx_len);
            txt_send("@ERR line-too-long", 18);
            return true;
        }
        return false;
    }

    char line[WIFI_HANDOFF_LINE_MAX + 1];
    uint32_t len = pos;
    if (len > WIFI_HANDOFF_LINE_MAX) len = WIFI_HANDOFF_LINE_MAX;
    rx_copy(line, len);
    line[len] = '\0';
    rx_consume(pos + 1);

    while (len > 0 && (line[len - 1] == '\r' || line[len - 1] == ' '))
    {
        line[--len] = '\0';
    }
    if (len > 0)
    {
        execute_line(line);
    }
    return true;
}

static void finish_transfer(bool write)
{
    uint32_t ms = (uint32_t)(millis() - g_s.start_ms);
    if (g_s.error)
    {
        txt_sendf("@ERR %s id=%d lba=%u count=%u reason=%s",
                  write ? "write" : "read", g_s.id, (unsigned)g_s.lba, (unsigned)g_s.count, g_s.error);
    }
    else
    {
        txt_sendf("@OK %s id=%d lba=%u count=%u crc32=%08x ms=%u",
                  write ? "write" : "read", g_s.id, (unsigned)g_s.lba, (unsigned)g_s.count,
                  (unsigned)g_s.crc, (unsigned)ms);
    }
    g_s.state = SESSION_LINE;
}

// Send more data of "@read". True if something was done.
static bool read_step(uint32_t *budget)
{
    // The "@DATA" line goes out before the first byte of data
    if (g_s.bytes_done == 0 && g_s.buf_len == 0 && !txt_flush())
    {
        return false;
    }

    bool progress = false;
    uint32_t total = g_s.count * WIFI_HANDOFF_SECTOR_SIZE;
    while (g_s.bytes_done < total && *budget > 0)
    {
        if (g_s.buf_pos == g_s.buf_len)
        {
            uint32_t n = g_s.count - g_s.sectors_done;
            if (n > WIFI_HANDOFF_BUF_SECTORS) n = WIFI_HANDOFF_BUF_SECTORS;
            const char *reason = usbHandoffNetTransfer(g_s.id, g_s.lba + g_s.sectors_done, n, g_buf, false);
            if (reason)
            {
                // The promised bytes are sent anyway, as zeros, so that the
                // client stays in step; the closing line reports the error.
                memset(g_buf, 0, n * WIFI_HANDOFF_SECTOR_SIZE);
                if (!g_s.error) g_s.error = reason;
            }
            g_s.crc = crc_update(g_s.crc, g_buf, n * WIFI_HANDOFF_SECTOR_SIZE);
            g_s.sectors_done += n;
            g_s.buf_pos = 0;
            g_s.buf_len = n * WIFI_HANDOFF_SECTOR_SIZE;
            progress = true;
        }

        uint32_t space = tcp_sndbuf(g_s.pcb);
        if (space == 0 || tcp_sndqueuelen(g_s.pcb) >= TCP_SND_QUEUELEN - 1)
        {
            break;
        }
        uint32_t n = g_s.buf_len - g_s.buf_pos;
        if (n > space) n = space;
        if (n > *budget) n = *budget;
        bool more = (g_s.bytes_done + n < total);
        if (tcp_write(g_s.pcb, g_buf + g_s.buf_pos, (u16_t)n,
                      TCP_WRITE_FLAG_COPY | (more ? TCP_WRITE_FLAG_MORE : 0)) != ERR_OK)
        {
            break;
        }
        g_s.buf_pos += n;
        g_s.bytes_done += n;
        *budget -= n;
        progress = true;
    }

    if (g_s.bytes_done == total)
    {
        finish_transfer(false);
        progress = true;
    }
    return progress;
}

// Take in more data of "@write". True if something was done.
static bool write_step(uint32_t *budget)
{
    bool progress = false;
    uint32_t total = g_s.count * WIFI_HANDOFF_SECTOR_SIZE;
    while (g_s.bytes_done < total && g_rx_len > 0 && *budget > 0)
    {
        uint32_t n = total - g_s.bytes_done;
        uint32_t room = sizeof(g_buf) - g_s.buf_pos;
        if (n > room) n = room;
        if (n > g_rx_len) n = g_rx_len;
        if (n > *budget) n = *budget;

        rx_copy(g_buf + g_s.buf_pos, n);
        rx_consume(n);
        g_s.buf_pos += n;
        g_s.bytes_done += n;
        *budget -= n;
        progress = true;

        if (g_s.buf_pos == sizeof(g_buf) || g_s.bytes_done == total)
        {
            uint32_t sectors = g_s.buf_pos / WIFI_HANDOFF_SECTOR_SIZE;
            g_s.crc = crc_update(g_s.crc, g_buf, g_s.buf_pos);
            if (!g_s.error)
            {
                g_s.error = usbHandoffNetTransfer(g_s.id, g_s.lba + g_s.sectors_done, sectors, g_buf, true);
            }
            g_s.sectors_done += sectors;
            g_s.buf_pos = 0;
        }
    }

    if (g_s.bytes_done == total)
    {
        finish_transfer(true);
        progress = true;
    }
    return progress;
}

static void session_poll()
{
    if (g_s.pcb == nullptr)
    {
        return;
    }

    uint32_t budget = WIFI_HANDOFF_STEP_BYTES;
    for (int i = 0; i < 64 && g_s.pcb != nullptr; i++)
    {
        bool progress;
        if (g_s.state == SESSION_READ_DATA)
        {
            progress = read_step(&budget);
        }
        else if (g_s.state == SESSION_WRITE_DATA)
        {
            progress = write_step(&budget);
        }
        else
        {
            txt_flush();
            progress = !g_s.close_requested && line_step();
        }

        if (!progress || budget == 0)
        {
            break;
        }
    }

    if (g_s.pcb == nullptr)
    {
        return;
    }

    if (g_s.state != SESSION_READ_DATA)
    {
        txt_flush();
    }
    tcp_output(g_s.pcb);

    bool idle = (g_s.state == SESSION_LINE && g_txt_len == 0);
    if (g_s.close_requested && idle)
    {
        session_close("quit");
        return;
    }

    if (g_s.remote_closed)
    {
        // Nothing more can arrive. Commands that came before the close are
        // carried out first; a line without its end and a write whose data
        // was cut short are dropped.
        bool line_waiting = rx_find_newline() >= 0;
        bool write_cut = g_s.state == SESSION_WRITE_DATA && g_rx_len == 0 && g_s.rx == nullptr;
        if ((idle && !line_waiting) || write_cut)
        {
            session_close("closed");
        }
    }
}

/*****************************************/
/* Settings and start                    */
/*****************************************/

bool wifiHandoffConfigured()
{
    return ini_getbool("SCSI", "WiFiMediaHandoff", false, CONFIGFILE);
}

static bool read_address(const char *key, ip4_addr_t *addr, const char *fallback)
{
    char tmp[32];
    ini_gets("SCSI", key, fallback, tmp, sizeof(tmp), CONFIGFILE);
    if (tmp[0] == '\0')
    {
        ip4_addr_set_zero(addr);
        return false;
    }
    if (!ip4addr_aton(tmp, addr))
    {
        logmsg("Wi-Fi media handoff: ", key, " = \"", tmp, "\" is not an IPv4 address, ignored");
        ip4_addr_set_zero(addr);
        return false;
    }
    return true;
}

void wifiHandoffInit()
{
    if (g_running || !wifiHandoffConfigured())
    {
        return;
    }

    if (!platform_network_supported())
    {
        logmsg("Wi-Fi media handoff: this board has no Wi-Fi chip, not started");
        return;
    }

    if (scsiDiskCheckAnyNetworkDevicesConfigured())
    {
        logmsg("Wi-Fi media handoff: a SCSI network device (NEx.img) uses the Wi-Fi, not started");
        return;
    }

    if (scsiDev.boardCfg.wifiSSID[0] == '\0')
    {
        logmsg("Wi-Fi media handoff: WiFiSSID is not set in ", CONFIGFILE, ", not started");
        return;
    }

    long port = ini_getl("SCSI", "WiFiMediaHandoffPort", WIFI_HANDOFF_DEFAULT_PORT, CONFIGFILE);
    if (port < 1 || port > 65535)
    {
        logmsg("Wi-Fi media handoff: WiFiMediaHandoffPort = ", (int)port, " is not a port, using ",
               (int)WIFI_HANDOFF_DEFAULT_PORT);
        port = WIFI_HANDOFF_DEFAULT_PORT;
    }
    g_port = (uint16_t)port;
    ini_gets("SCSI", "WiFiMediaHandoffKey", "", g_key, sizeof(g_key), CONFIGFILE);
    ini_gets("SCSI", "WiFiMediaHandoffHostname", "zuluscsi", g_hostname, sizeof(g_hostname), CONFIGFILE);
    if (g_hostname[0] == '\0') strlcpy(g_hostname, "zuluscsi", sizeof(g_hostname));

    ip4_addr_t ip, netmask, gateway;
    g_dhcp = !read_address("WiFiMediaHandoffIP", &ip, "");
    if (!g_dhcp)
    {
        read_address("WiFiMediaHandoffNetmask", &netmask, "255.255.255.0");
        read_address("WiFiMediaHandoffGateway", &gateway, "");
    }
    else
    {
        ip4_addr_set_zero(&netmask);
        ip4_addr_set_zero(&gateway);
    }

    if (!platform_network_init(scsiDev.boardCfg.wifiMACAddress))
    {
        logmsg("Wi-Fi media handoff: cannot reach the Wi-Fi chip, not started");
        return;
    }

    crc_init();
    lwip_init();

    if (!netif_add(&g_netif, &ip, &netmask, &gateway, nullptr, netif_setup, ethernet_input))
    {
        logmsg("Wi-Fi media handoff: could not set up the network interface");
        return;
    }
    netif_set_default(&g_netif);
    netif_set_up(&g_netif);
    platform_network_set_hooks(frame_hook, link_hook);

    if (g_dhcp)
    {
        dhcp_start(&g_netif);
    }

    mdns_resp_init();
    mdns_resp_add_netif(&g_netif, g_hostname);
    mdns_resp_add_service(&g_netif, g_hostname, "_zuluscsi", DNSSD_PROTO_TCP, g_port, mdns_txt, nullptr);

    struct tcp_pcb *pcb = tcp_new_ip_type(IPADDR_TYPE_V4);
    if (pcb == nullptr || tcp_bind(pcb, IP4_ADDR_ANY, g_port) != ERR_OK)
    {
        logmsg("Wi-Fi media handoff: cannot listen on port ", (int)g_port);
        if (pcb) tcp_close(pcb);
        return;
    }
    g_listen_pcb = tcp_listen_with_backlog(pcb, 1);
    tcp_accept(g_listen_pcb, on_accept);

    log_set_line_hook(log_hook);
    g_running = true;

    if (g_dhcp)
    {
        logmsg("Wi-Fi media handoff: address from DHCP, port ", (int)g_port, ", host name ", g_hostname, ".local",
               g_key[0] ? ", key required" : ", no key");
    }
    else
    {
        char addr[IP4ADDR_STRLEN_MAX];
        ip4addr_ntoa_r(&ip, addr, sizeof(addr));
        logmsg("Wi-Fi media handoff: address ", addr, ", port ", (int)g_port, ", host name ", g_hostname, ".local",
               g_key[0] ? ", key required" : ", no key");
    }

    platform_network_wifi_join(scsiDev.boardCfg.wifiSSID, scsiDev.boardCfg.wifiPassword, false);
}

/*****************************************/
/* Main loop                             */
/*****************************************/

bool wifiHandoffRunning()
{
    return g_running;
}

void wifiHandoffStatCommand()
{
    struct tcp_pcb *pcb = g_s.pcb;
    logmsg("@OK wifistat frames=", (int)g_stat.frames, " bytes=", (int)g_stat.frame_bytes,
           " alloc_fail=", (int)g_stat.alloc_fail, " input_err=", (int)g_stat.input_err,
           " tx_frames=", (int)g_stat.tx_frames, " tx_fail=", (int)g_stat.tx_fail, " tx_err=", g_stat.tx_last_err,
           " rx_max=", (int)g_stat.rx_max, " poll_gap_max_ms=", (int)g_stat.poll_gap_max,
           " step_max_ms=", (int)g_stat.step_max,
           " rcv_wnd=", pcb ? (int)pcb->rcv_wnd : -1, " snd_buf=", pcb ? (int)tcp_sndbuf(pcb) : -1,
           " ooseq=", (pcb && pcb->ooseq) ? 1 : 0, " rto=", pcb ? (int)pcb->rto : -1,
           " link=", wifiHandoffStatus());
    g_stat.rx_max = 0;
    g_stat.poll_gap_max = 0;
    g_stat.step_max = 0;
}

void wifiHandoffScanCommand()
{
    if (!g_running)
    {
        logmsg("@ERR wifiscan reason=disabled");
        return;
    }
    if (g_scan_pending)
    {
        logmsg("@ERR wifiscan reason=busy");
        return;
    }
    if (platform_network_wifi_start_scan() != 0)
    {
        logmsg("@ERR wifiscan reason=scan-failed");
        return;
    }
    g_scan_to_net = usbHandoffReplyToNet();
    g_scan_pending = true;
}

// A line of the "@wifiscan" answer: to the log, and to the client if it asked
static void scan_reply(const char *line)
{
    logmsg(line);
    if (g_scan_to_net)
    {
        txt_send(line, strlen(line));
    }
}

static void scan_poll()
{
    if (!g_scan_pending || !platform_network_wifi_scan_finished())
    {
        return;
    }
    g_scan_pending = false;

    int count = 0;
    char line[128];
    for (int i = 0; i < WIFI_NETWORK_LIST_ENTRY_COUNT; i++)
    {
        const wifi_network_entry &e = wifi_network_list[i];
        if (e.ssid[0] == '\0') continue;
        char ssid[sizeof(e.ssid) + 1];
        memcpy(ssid, e.ssid, sizeof(e.ssid));
        ssid[sizeof(e.ssid)] = '\0';
        snprintf(line, sizeof(line), "@WIFI channel=%d rssi=%d secure=%d ssid=%s",
                 e.channel, e.rssi, (e.flags & WIFI_NETWORK_FLAG_AUTH) ? 1 : 0, ssid);
        scan_reply(line);
        count++;
    }
    snprintf(line, sizeof(line), "@OK wifiscan count=%d", count);
    scan_reply(line);
}

const char *wifiHandoffStatus()
{
    static char status[32];
    if (!g_running)
    {
        return "off";
    }
    if (!netif_is_link_up(&g_netif))
    {
        return "joining";
    }
    if (ip4_addr_isany_val(*netif_ip4_addr(&g_netif)))
    {
        return "no-ip";
    }

    char addr[IP4ADDR_STRLEN_MAX];
    ip4addr_ntoa_r(netif_ip4_addr(&g_netif), addr, sizeof(addr));
    snprintf(status, sizeof(status), "%s:%u", addr, (unsigned)g_port);
    return status;
}

void wifiHandoffPoll(bool from_hold)
{
    if (!g_running)
    {
        return;
    }

    if (from_hold)
    {
        // The main loop normally does this
        platform_network_poll();
    }

    uint32_t now = millis();
    if (g_stat.last_poll_ms && (uint32_t)(now - g_stat.last_poll_ms) > g_stat.poll_gap_max)
    {
        g_stat.poll_gap_max = now - g_stat.last_poll_ms;
    }
    g_stat.last_poll_ms = now;

    sys_check_timeouts();

    // Report the address once it is known, and when it is lost
    bool have_ip = netif_is_link_up(&g_netif) && !ip4_addr_isany_val(*netif_ip4_addr(&g_netif));
    if (have_ip && !g_ip_reported)
    {
        g_ip_reported = true;
        char addr[IP4ADDR_STRLEN_MAX];
        ip4addr_ntoa_r(netif_ip4_addr(&g_netif), addr, sizeof(addr));
        logmsg("Wi-Fi media handoff: listening on ", addr, " port ", (int)g_port);
        logmsg("@EVENT wifi-up ip=", addr, " port=", (int)g_port);
        mdns_resp_announce(&g_netif);
    }
    else if (!have_ip && g_ip_reported)
    {
        g_ip_reported = false;
        logmsg("@EVENT wifi-down");
    }

    session_poll();
    uint32_t step = (uint32_t)(millis() - now);
    if (step > g_stat.step_max) g_stat.step_max = step;
    scan_poll();

    if (g_lost_pending && g_s.pcb == nullptr &&
        (uint32_t)(millis() - g_lost_ms) >= WIFI_HANDOFF_RELEASE_MS)
    {
        g_lost_pending = false;
        usbHandoffNetRelease("client-lost");
    }
}

#endif // HAS_WIFI_MEDIA_HANDOFF
