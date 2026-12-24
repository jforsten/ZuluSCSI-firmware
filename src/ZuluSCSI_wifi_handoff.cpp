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
#include <SdFat.h>
#include "ZuluSCSI.h"
#include "ZuluSCSI_config.h"
#include "ZuluSCSI_log.h"
#include "ZuluSCSI_disk.h"
#include "ZuluSCSI_usb_handoff.h"
#include "ZuluSCSI_wifi_update.h"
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
#include <pico/rand.h>
}

#define WIFI_HANDOFF_DEFAULT_PORT 4321
#define WIFI_HANDOFF_PROTOCOL_VERSION 1

// Commands added after version 1, listed in "@HELLO caps=". "fw" is added
// only when a firmware update is allowed (WiFiFirmwareUpdate and a key).
#define WIFI_HANDOFF_CAPS "log,logfile,loglist,debug"

// Wrong keys: the answer comes this much later, and after this many in a
// row (on any connection) "@auth" is refused for a while without a check
#define WIFI_HANDOFF_AUTH_DELAY_MS 1000
#define WIFI_HANDOFF_AUTH_TRIES 3
#define WIFI_HANDOFF_AUTH_LOCK_MS 10000

// "@fwinstall": the SCSI host must have sent no command for this long
#define WIFI_HANDOFF_INSTALL_QUIET_MS 2000

// "@fwinstall": the restart waits for the answer to reach the client, at
// most this long
#define WIFI_HANDOFF_RESTART_WAIT_MS 2000

// A firmware installed over Wi-Fi counts as working once a client connects,
// or once it has had an address this long since the start
#define WIFI_HANDOFF_FW_CONFIRM_MS 120000

// Most entries of zuluscsi_log/ that "@loglist" lists
#define WIFI_HANDOFF_LOGLIST_MAX 40

extern SdFs SD;

// Set to restart through the clean restart path (ZuluSCSI.cpp)
extern bool g_rebooting;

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
static bool g_key_plain = true;     // "@auth <key>" accepted, not only the HMAC answer
static bool g_fw_update_enabled;    // WiFiFirmwareUpdate

// Wrong keys in a row, on any connection, and the lock after too many
static uint32_t g_auth_fails;
static bool g_auth_locked;
static uint32_t g_auth_lock_ms;

// wifiHandoffPoll() was called from the loop that holds a SCSI command
static bool g_in_hold;

// "@fwinstall" answered: restart once the answer has gone
static bool g_restart_pending;
static uint32_t g_restart_ms;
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
    SESSION_LOG_DATA,     // sending the text of "@log", all of it in g_buf
    SESSION_FILE_DATA,    // sending the data of "@logfile"
    SESSION_AUTH_WAIT,    // a wrong key: the answer waits
    SESSION_FWPUT_DATA,   // receiving the data of "@fwput"
    SESSION_FW_VERIFY,    // "@fwput": reading the file back
    SESSION_FW_BACKUP,    // "@fwinstall": copying the running firmware aside
};

static struct
{
    struct tcp_pcb *pcb;   // nullptr: no client
    struct pbuf *rx;       // received, not yet moved to g_rx: waits for room
    bool remote_closed;
    bool close_requested;
    bool authed;
    const char *close_reason;
    char nonce[33];         // "@HELLO nonce=": the challenge of the HMAC answer
    uint32_t auth_reply_ms; // SESSION_AUTH_WAIT: when to answer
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

    // "@log" and "@logfile" in progress
    uint32_t offset;        // log position or file offset of the first byte
    uint32_t total;         // bytes promised in the "@DATA" line
    uint32_t filled;        // "@logfile": bytes read from the file
    uint32_t log_end;       // "@log": end of the log when the text was copied

    // "@fwput" and "@fwinstall"
    uint32_t fw_crc;        // the CRC the client gave
} g_s;

// The file of "@logfile"
static FsFile g_logf;
static char g_logf_name[48];

// Text for the client, sent whenever no binary data is in progress
static char g_txt[WIFI_HANDOFF_TXT_SIZE];
static uint32_t g_txt_len;
static uint32_t g_txt_dropped;

// The client was lost while it had media: the media goes back to the SCSI
// host WIFI_HANDOFF_RELEASE_MS after g_lost_ms, unless a client sends a
// command other than the log commands before that (cancel_release()). A
// client that only reads the log does not hold the media up.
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

// The Wi-Fi chip's own state, read every WIFI_HANDOFF_CHIP_CHECK_MS. An ioctl
// lets received frames in while it waits for the answer, so it is only made
// from wifiHandoffPoll() itself, never from inside a command.
#define WIFI_HANDOFF_CHIP_CHECK_MS 5000
#define WIFI_IOCTL_GET_RATE (12 << 1)   // WLC_GET_RATE, in 500 kbit/s units
#define WIFI_IOCTL_GET_PM (85 << 1)     // WLC_GET_PM, 0 = no power saving
static struct
{
    uint32_t last_ms;
    int pm;             // -1 until read
    int rssi;
    int rate_kbps;
    uint32_t pm_fixes;  // times power saving was found on and turned off again
    uint32_t link_ups;  // associations since start
    int ampdu_rx;       // -1 until read
    uint32_t auto_rejoins;
    uint32_t last_auto_rejoin_ms;
    // Counters at the last check, for the per-period log line
    uint32_t frames;
    uint32_t frame_bytes;
    uint32_t tx_frames;
} g_chip = { 0, -1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 0 };

// "@wifiget <iovar>" / "@wifiset <iovar> <value>", carried out by wifiHandoffPoll()
static struct
{
    bool pending;
    bool set;
    bool to_net;
    char name[32];
    uint32_t value;
} g_iovar;

// Chip settings applied while the chip is down, at start and by
// "@wifirejoin" (some, such as ampdu_rx, are only taken then). "@wifiset"
// adds to the list.
//
// ampdu_rx 0: no receive aggregation (A-MPDU). With it on, writes to the
// board slid into a stall after 1-2 MB (5-35 kB/s, pings to the board up to
// 1.8 s with 13 % lost); with it off they ran at about 940 kB/s, pings
// 7-33 ms. Measured on the Pico 2 W at -65 to -68 dBm, A/B on the same AP.
#define WIFI_HANDOFF_CHIP_VARS 6
static struct
{
    char name[32];
    uint32_t value;
} g_chip_vars[WIFI_HANDOFF_CHIP_VARS] = { { "ampdu_rx", 0 } };
static int g_chip_var_count = 1;
static int chip_apply_vars(bool to_net, int *applied);

// "@wifirejoin" asked, and whether the network client asked for it
static bool g_rejoin_pending;
static bool g_rejoin_to_net;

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

// For ZuluSCSI_wifi_update.cpp
uint32_t wifiCrc32Update(uint32_t crc, const uint8_t *data, uint32_t len)
{
    return crc_update(crc, data, len);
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
        g_chip.link_ups++;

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
    // Room for the longest line: "@HELLO" with nonce=, caps=, git=, build=
    // and fwupdate= is about 230 characters
    char line[WIFI_HANDOFF_LINE_MAX + 224];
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
    // A firmware transfer or install the client did not see through
    if (g_s.state == SESSION_FWPUT_DATA || g_s.state == SESSION_FW_VERIFY)
    {
        wifiFwPutAbort();
    }
    else if (g_s.state == SESSION_FW_BACKUP)
    {
        wifiFwBackupCancel();
    }

    if (g_s.rx)
    {
        pbuf_free(g_s.rx);
    }
    memset(&g_s, 0, sizeof(g_s));
    g_logf.close();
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
        // A release already counting down keeps its time: a client that
        // came and went meanwhile did not use the media
        if (!g_lost_pending)
        {
            g_lost_pending = true;
            g_lost_ms = millis();
        }
        uint32_t elapsed = (uint32_t)(millis() - g_lost_ms);
        uint32_t left = (elapsed < WIFI_HANDOFF_RELEASE_MS) ? WIFI_HANDOFF_RELEASE_MS - elapsed : 0;
        logmsg("@EVENT net-client-lost reason=", reason, " release_ms=", (int)left);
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
        // Media it had goes back like that of any lost client, unless the
        // new client uses it
        client_lost("replaced");
    }

    session_forget();
    g_s.pcb = pcb;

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

    // A client got through: a firmware installed over Wi-Fi works
    wifiFwConfirm();

    if (g_key[0])
    {
        snprintf(g_s.nonce, sizeof(g_s.nonce), "%08lx%08lx%08lx%08lx",
                 (unsigned long)get_rand_32(), (unsigned long)get_rand_32(),
                 (unsigned long)get_rand_32(), (unsigned long)get_rand_32());
        txt_sendf("@HELLO zuluscsi-media-handoff version=%d platform=%s auth=required nonce=%s"
                  " caps=%s%s git=%s build=%s%s",
                  WIFI_HANDOFF_PROTOCOL_VERSION, FIRMWARE_NAME_PREFIX, g_s.nonce,
                  WIFI_HANDOFF_CAPS, g_fw_update_enabled ? ",fw" : "",
                  g_log_build_git_rev, g_log_build_timestamp, wifiFwStatusField());
    }
    else
    {
        txt_sendf("@HELLO zuluscsi-media-handoff version=%d platform=%s auth=none caps=%s git=%s build=%s%s",
                  WIFI_HANDOFF_PROTOCOL_VERSION, FIRMWARE_NAME_PREFIX,
                  WIFI_HANDOFF_CAPS, g_log_build_git_rev, g_log_build_timestamp, wifiFwStatusField());
    }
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

// A whole decimal number
static bool parse_u32(const char *text, uint32_t *value)
{
    if (*text < '0' || *text > '9') return false;
    char *end = nullptr;
    unsigned long v = strtoul(text, &end, 10);
    if (*end != '\0') return false;
    *value = (uint32_t)v;
    return true;
}

static void start_stream(session_state_t state, uint32_t offset, uint32_t total)
{
    start_transfer(state, 0, 0, 0, nullptr);
    g_s.offset = offset;
    g_s.total = total;
    g_s.filled = 0;
}

// "@log [from=<pos>]": log text from RAM, at most g_buf's size per reply.
// The text is copied at once, so the log cannot overwrite it while it goes
// out. The replies go straight to the client and are not logged.
static void log_command(char *arg)
{
    uint32_t end = log_get_buffer_len();
    uint32_t oldest = log_get_oldest();
    uint32_t from = oldest;

    char *save = nullptr;
    for (char *w = strtok_r(arg, " ", &save); w != nullptr; w = strtok_r(nullptr, " ", &save))
    {
        if (strncasecmp(w, "from=", 5) != 0 || !parse_u32(w + 5, &from))
        {
            txt_send("@ERR log reason=bad-argument", 28);
            return;
        }
    }

    if (from > end)
    {
        // A position from before a power cycle, which starts the log anew
        txt_sendf("@ERR log reason=past-end end=%u", (unsigned)end);
        return;
    }

    uint32_t lost = (from < oldest) ? oldest - from : 0;
    uint32_t start = from + lost;
    uint32_t n = log_copy(start, (char *)g_buf, sizeof(g_buf));
    txt_sendf("@DATA log from=%u bytes=%u lost=%u end=%u",
              (unsigned)start, (unsigned)n, (unsigned)lost, (unsigned)end);
    start_stream(SESSION_LOG_DATA, start, n);
    g_s.buf_len = n;
    g_s.filled = n;
    g_s.log_end = end;
}

// Log files the client may read: never the config file (it holds the Wi-Fi
// password) or the images
static bool logfile_allowed(const char *name)
{
    if (strcasecmp(name, LOGFILE) == 0 || strcasecmp(name, LOGFILEPREV) == 0 ||
        strcasecmp(name, CRASHFILE) == 0)
    {
        return true;
    }

    size_t dir_len = strlen(LOGFILEDIR);
    if (strncasecmp(name, LOGFILEDIR, dir_len) != 0 || name[dir_len] != '/')
    {
        return false;
    }
    const char *file = name + dir_len + 1;
    if (file[0] == '\0' || file[0] == '.')
    {
        return false;
    }
    for (const char *p = file; *p; p++)
    {
        if (*p == '/' || *p == '\\' || *p == ':') return false;
    }
    size_t len = strlen(file);
    return len > 4 && strcasecmp(file + len - 4, ".txt") == 0;
}

// "@logfile name=<file> [offset=<n>] [count=<bytes>]": read a log file from
// the card, in the same steps as "@read"
static void logfile_command(char *arg)
{
    char name[sizeof(g_logf_name)] = "";
    uint32_t offset = 0;
    uint32_t count = 0xFFFFFFFF;

    char *save = nullptr;
    for (char *w = strtok_r(arg, " ", &save); w != nullptr; w = strtok_r(nullptr, " ", &save))
    {
        bool ok;
        if (strncasecmp(w, "name=", 5) == 0)
        {
            ok = strlcpy(name, w + 5, sizeof(name)) < sizeof(name);
        }
        else if (strncasecmp(w, "offset=", 7) == 0)
        {
            ok = parse_u32(w + 7, &offset);
        }
        else if (strncasecmp(w, "count=", 6) == 0)
        {
            ok = parse_u32(w + 6, &count);
        }
        else
        {
            ok = false;
        }

        if (!ok)
        {
            txt_send("@ERR logfile reason=bad-argument", 32);
            return;
        }
    }

    const char *path = (name[0] == '/') ? name + 1 : name;
    if (path[0] == '\0')
    {
        txt_send("@ERR logfile reason=bad-argument", 32);
        return;
    }
    if (!logfile_allowed(path))
    {
        txt_sendf("@ERR logfile name=%s reason=not-allowed", path);
        return;
    }
    if (!g_sdcard_present)
    {
        txt_sendf("@ERR logfile name=%s reason=no-card", path);
        return;
    }

    g_logf = SD.open(path, O_RDONLY);
    if (!g_logf.isOpen() || g_logf.isDir())
    {
        g_logf.close();
        txt_sendf("@ERR logfile name=%s reason=not-found", path);
        return;
    }

    uint64_t size64 = g_logf.size();
    uint32_t size = (size64 > 0xFFFFFFFFu) ? 0xFFFFFFFFu : (uint32_t)size64;
    if (offset > size)
    {
        g_logf.close();
        txt_sendf("@ERR logfile name=%s reason=out-of-range size=%u", path, (unsigned)size);
        return;
    }
    if (!g_logf.seekSet(offset))
    {
        g_logf.close();
        txt_sendf("@ERR logfile name=%s reason=sd-read", path);
        return;
    }

    uint32_t bytes = size - offset;
    if (bytes > count) bytes = count;
    strlcpy(g_logf_name, path, sizeof(g_logf_name));
    txt_sendf("@DATA logfile name=%s offset=%u bytes=%u size=%u",
              path, (unsigned)offset, (unsigned)bytes, (unsigned)size);
    start_stream(SESSION_FILE_DATA, offset, bytes);
}

// "@loglist": the log files on the card that "@logfile" may read
static void loglist_command()
{
    if (!g_sdcard_present)
    {
        txt_send("@ERR loglist reason=no-card", 27);
        return;
    }

    int count = 0;
    static const char *const fixed[] = { LOGFILE, LOGFILEPREV, CRASHFILE };
    for (const char *name : fixed)
    {
        FsFile f = SD.open(name, O_RDONLY);
        if (f.isOpen() && !f.isDir())
        {
            txt_sendf("@LOGFILE name=%s size=%u", name, (unsigned)f.size());
            count++;
        }
        f.close();
    }

    bool more = false;
    FsFile dir = SD.open(LOGFILEDIR, O_RDONLY);
    if (dir.isOpen() && dir.isDir())
    {
        int listed = 0;
        FsFile f;
        while (f.openNext(&dir, O_RDONLY))
        {
            char file[32];
            char path[sizeof(g_logf_name)];
            bool is_dir = f.isDir();
            size_t name_len = f.getName(file, sizeof(file));
            uint32_t size = (uint32_t)f.size();
            f.close();
            if (is_dir || name_len == 0) continue;
            snprintf(path, sizeof(path), "%s/%s", LOGFILEDIR, file);
            if (!logfile_allowed(path)) continue;

            if (listed == WIFI_HANDOFF_LOGLIST_MAX)
            {
                more = true;
                break;
            }
            txt_sendf("@LOGFILE name=%s size=%u", path, (unsigned)size);
            listed++;
            count++;
        }
    }
    dir.close();
    txt_sendf("@OK loglist count=%d more=%d", count, more ? 1 : 0);
}

// "@debug [0|1]": debug logging on or off until the next start
static void debug_command(const char *arg)
{
    if (arg[0] != '\0')
    {
        if ((arg[0] != '0' && arg[0] != '1') || arg[1] != '\0')
        {
            txt_send("@ERR debug reason=bad-argument", 30);
            return;
        }

        bool on = (arg[0] == '1');
        if (on != g_log_debug)
        {
            g_log_debug = on;
            logmsg("Wi-Fi media handoff: debug logging turned ", on ? "on" : "off",
                   " by the client, until the next start");
        }
    }

    txt_sendf("@OK debug value=%d ini=%d", g_log_debug ? 1 : 0,
              ini_getbool("SCSI", "Debug", 0, CONFIGFILE) ? 1 : 0);
}

static void client_address(char *addr, size_t size)
{
    addr[0] = '\0';
    if (g_s.pcb)
    {
        ip4addr_ntoa_r(ip_2_ip4(&g_s.pcb->remote_ip), addr, size);
    }
}

// "@auth <key>" or "@auth hmac=<hex>". The HMAC answer is HMAC-SHA256 of the
// "@HELLO nonce=" text, with the key, in hex.
static void auth_command(const char *arg)
{
    if (!g_key[0] || g_s.authed)
    {
        g_s.authed = true;
        txt_send("@OK auth", 8);
        return;
    }

    if (g_auth_locked)
    {
        uint32_t elapsed = (uint32_t)(millis() - g_auth_lock_ms);
        if (elapsed < WIFI_HANDOFF_AUTH_LOCK_MS)
        {
            uint32_t seconds = (WIFI_HANDOFF_AUTH_LOCK_MS - elapsed + 999) / 1000;
            txt_sendf("@ERR auth reason=locked seconds=%u", (unsigned)seconds);
            return;
        }
        g_auth_locked = false;
    }

    bool ok;
    if (strncasecmp(arg, "hmac=", 5) == 0)
    {
        char answer[65];
        size_t n = strlen(arg + 5);
        if (n >= sizeof(answer)) n = sizeof(answer) - 1;
        for (size_t i = 0; i < n; i++)
        {
            char c = arg[5 + i];
            answer[i] = (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
        }
        answer[n] = '\0';

        char expected[65];
        wifiHmacSha256Hex(g_key, g_s.nonce, expected);
        ok = wifiSecretEquals(answer, expected);
        memset(expected, 0, sizeof(expected));
    }
    else if (!g_key_plain)
    {
        txt_send("@ERR auth reason=plain-disabled", 31);
        return;
    }
    else
    {
        ok = wifiSecretEquals(arg, g_key);
    }

    if (ok)
    {
        g_auth_fails = 0;
        g_s.authed = true;
        txt_send("@OK auth", 8);
        return;
    }

    g_auth_fails++;
    char addr[IP4ADDR_STRLEN_MAX];
    client_address(addr, sizeof(addr));
    logmsg("Wi-Fi media handoff: wrong key from ", addr, " (", (int)g_auth_fails, " in a row)");
    if (g_auth_fails >= WIFI_HANDOFF_AUTH_TRIES)
    {
        g_auth_fails = 0;
        g_auth_locked = true;
        g_auth_lock_ms = millis();
        logmsg("Wi-Fi media handoff: ", (int)WIFI_HANDOFF_AUTH_TRIES, " wrong keys, \"@auth\" refused for ",
               (int)(WIFI_HANDOFF_AUTH_LOCK_MS / 1000), " s");
    }
    // Answered by session_poll() a second later; lines that come meanwhile wait
    g_s.state = SESSION_AUTH_WAIT;
    g_s.auth_reply_ms = millis() + WIFI_HANDOFF_AUTH_DELAY_MS;
}

// The wrong key's answer, once its time has come. True if it was sent.
static bool auth_wait_step()
{
    if ((int32_t)(millis() - g_s.auth_reply_ms) < 0)
    {
        return false;
    }

    uint32_t left = g_auth_locked ? 0 : WIFI_HANDOFF_AUTH_TRIES - g_auth_fails;
    txt_sendf("@ERR auth reason=bad-key tries-left=%u", (unsigned)left);
    g_s.state = SESSION_LINE;
    if (left == 0)
    {
        g_s.close_requested = true;
        g_s.close_reason = "wrong-keys";
    }
    return true;
}

// Why a firmware update is not allowed at all, or nullptr
static const char *fw_update_refusal()
{
    if (!g_fw_update_enabled) return "disabled";
    if (!g_key[0]) return "no-key";
    return nullptr;
}

// A hex number, as "crc32=" gives it
static bool parse_hex32(const char *text, uint32_t *value)
{
    if (*text == '\0') return false;
    char *end = nullptr;
    unsigned long v = strtoul(text, &end, 16);
    if (*end != '\0') return false;
    *value = (uint32_t)v;
    return true;
}

// "@fwput bytes=<n> crc32=<hex>", followed by the n bytes of the .bin
static void fwput_command(char *arg, bool allowed)
{
    uint32_t bytes = 0;
    uint32_t crc = 0;
    bool have_bytes = false;
    bool have_crc = false;
    bool bad = false;
    char *save = nullptr;
    for (char *w = strtok_r(arg, " ", &save); w != nullptr && !bad; w = strtok_r(nullptr, " ", &save))
    {
        if (strncasecmp(w, "bytes=", 6) == 0 && parse_u32(w + 6, &bytes)) have_bytes = true;
        else if (strncasecmp(w, "crc32=", 6) == 0 && parse_hex32(w + 6, &crc)) have_crc = true;
        else bad = true;
    }
    if (bad || !have_bytes || !have_crc || bytes == 0)
    {
        // The data that follows cannot be told apart from commands
        txt_send("@ERR fwput reason=bad-argument", 30);
        g_s.close_requested = true;
        return;
    }

    const char *reason = allowed ? fw_update_refusal() : "auth-required";
    if (!reason)
    {
        reason = wifiFwPutBegin(bytes);
        if (reason && strcmp(reason, "bad-size") == 0)
        {
            // Too much to take in and drop
            txt_send("@ERR fwput reason=bad-size", 26);
            g_s.close_requested = true;
            return;
        }
    }

    // Like "@write": the data comes anyway; on error it is received and
    // dropped, and the answer comes at its end
    start_stream(SESSION_FWPUT_DATA, 0, bytes);
    g_s.error = reason;
    g_s.fw_crc = crc;
}

// "@fwinstall crc32=<hex>": install the file sent with "@fwput" and restart
static void fwinstall_command(char *arg)
{
    uint32_t crc = 0;
    if (strncasecmp(arg, "crc32=", 6) != 0 || !parse_hex32(arg + 6, &crc))
    {
        txt_send("@ERR fwinstall reason=bad-argument", 34);
        return;
    }

    const char *reason = fw_update_refusal();
    if (!reason && g_in_hold) reason = "hold";
    if (!reason) reason = wifiFwInstallCheck(crc);
    if (!reason) reason = usbHandoffRestartBlocker(WIFI_HANDOFF_INSTALL_QUIET_MS);
    if (!reason) reason = wifiFwBackupBegin();
    if (reason)
    {
        txt_sendf("@ERR fwinstall reason=%s", reason);
        return;
    }

    logmsg("Wi-Fi firmware update: install asked by the client, copying the running firmware aside");
    start_stream(SESSION_FW_BACKUP, 0, 0);
    g_s.fw_crc = crc;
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

    // Any command but the log commands, from a client that may use it,
    // keeps the media of a lost client with the network
    if (allowed && g_lost_pending &&
        strcasecmp(command, "auth") != 0 && strcasecmp(command, "quit") != 0 &&
        strcasecmp(command, "log") != 0 && strcasecmp(command, "logfile") != 0 &&
        strcasecmp(command, "loglist") != 0 && strcasecmp(command, "debug") != 0)
    {
        g_lost_pending = false;
        logmsg("Wi-Fi media handoff: the new client's @", command, " keeps the media with the network");
    }

    if (strcasecmp(command, "auth") == 0)
    {
        auth_command(arg);
        return;
    }

    if (strcasecmp(command, "quit") == 0)
    {
        txt_send("@OK quit", 8);
        g_s.close_requested = true;
        return;
    }

    if (strcasecmp(command, "fwput") == 0)
    {
        fwput_command(arg, allowed);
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

    // The log commands work over Wi-Fi only
    if (strcasecmp(command, "log") == 0)
    {
        log_command(arg);
        return;
    }
    if (strcasecmp(command, "logfile") == 0)
    {
        logfile_command(arg);
        return;
    }
    if (strcasecmp(command, "loglist") == 0)
    {
        loglist_command();
        return;
    }
    if (strcasecmp(command, "debug") == 0)
    {
        debug_command(arg);
        return;
    }
    if (strcasecmp(command, "fwinstall") == 0)
    {
        fwinstall_command(arg);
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

// Take in more data of "@fwput". True if something was done.
static bool fwput_step(uint32_t *budget)
{
    bool progress = false;
    while (g_s.bytes_done < g_s.total && g_rx_len > 0 && *budget > 0)
    {
        uint32_t n = g_s.total - g_s.bytes_done;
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

        if (g_s.buf_pos == sizeof(g_buf) || g_s.bytes_done == g_s.total)
        {
            g_s.crc = crc_update(g_s.crc, g_buf, g_s.buf_pos);
            if (!g_s.error)
            {
                wifiFwPutData(g_buf, g_s.buf_pos);
            }
            g_s.buf_pos = 0;
        }
    }

    if (g_s.bytes_done == g_s.total)
    {
        if (!g_s.error)
        {
            g_s.error = wifiFwPutEnd(g_s.fw_crc, g_s.crc);
        }
        if (g_s.error)
        {
            txt_sendf("@ERR fwput reason=%s", g_s.error);
            g_s.state = SESSION_LINE;
        }
        else
        {
            g_s.state = SESSION_FW_VERIFY;
        }
        progress = true;
    }
    return progress;
}

// "@fwput": read the file back from the card and check it
static bool fw_verify_step(uint32_t *budget)
{
    *budget = (*budget > sizeof(g_buf)) ? *budget - sizeof(g_buf) : 0;
    if (!wifiFwVerifyStep(g_buf, sizeof(g_buf)))
    {
        return true;
    }

    const char *env = "";
    const char *git = "";
    const char *reason = wifiFwPutResult(&env, &git);
    if (reason)
    {
        txt_sendf("@ERR fwput reason=%s", reason);
    }
    else
    {
        txt_sendf("@OK fwput bytes=%u crc32=%08x env=%s git=%s ms=%u",
                  (unsigned)g_s.total, (unsigned)g_s.fw_crc, env, git,
                  (unsigned)(millis() - g_s.start_ms));
    }
    g_s.state = SESSION_LINE;
    return true;
}

// "@fwinstall": copy the running firmware aside, then hand the new one to
// the bootloader and restart
static bool fw_backup_step(uint32_t *budget)
{
    *budget = (*budget > sizeof(g_buf)) ? *budget - sizeof(g_buf) : 0;
    int result = wifiFwBackupStep(g_buf, sizeof(g_buf));
    if (result == 0)
    {
        return true;
    }

    g_s.state = SESSION_LINE;
    if (result < 0)
    {
        txt_sendf("@ERR fwinstall reason=%s", wifiFwBackupError());
        return true;
    }

    // The copy took a moment: the SCSI host may have become busy meanwhile
    const char *reason = g_in_hold ? "hold" : usbHandoffRestartBlocker(WIFI_HANDOFF_INSTALL_QUIET_MS);
    if (!reason)
    {
        reason = wifiFwInstallFinish();
    }
    if (reason)
    {
        txt_sendf("@ERR fwinstall reason=%s", reason);
        return true;
    }

    txt_sendf("@OK fwinstall restart_ms=%u", (unsigned)WIFI_HANDOFF_RESTART_WAIT_MS);
    g_restart_pending = true;
    g_restart_ms = millis();
    g_s.close_requested = true;
    g_s.close_reason = "restart";
    return true;
}

static void finish_stream()
{
    if (g_s.state == SESSION_LOG_DATA)
    {
        txt_sendf("@OK log next=%u end=%u", (unsigned)(g_s.offset + g_s.total), (unsigned)g_s.log_end);
    }
    else
    {
        g_logf.close();
        uint32_t ms = (uint32_t)(millis() - g_s.start_ms);
        if (g_s.error)
        {
            txt_sendf("@ERR logfile name=%s offset=%u bytes=%u reason=%s",
                      g_logf_name, (unsigned)g_s.offset, (unsigned)g_s.total, g_s.error);
        }
        else
        {
            txt_sendf("@OK logfile name=%s offset=%u bytes=%u crc32=%08x ms=%u",
                      g_logf_name, (unsigned)g_s.offset, (unsigned)g_s.total,
                      (unsigned)g_s.crc, (unsigned)ms);
        }
    }
    g_s.state = SESSION_LINE;
}

// Send more of "@log" or "@logfile". True if something was done.
static bool stream_step(uint32_t *budget)
{
    // The "@DATA" line goes out before the first byte of data
    if (g_s.bytes_done == 0 && !txt_flush())
    {
        return false;
    }

    bool progress = false;
    while (g_s.bytes_done < g_s.total && *budget > 0)
    {
        if (g_s.buf_pos == g_s.buf_len)
        {
            // Only "@logfile" gets here: "@log" has all of its text in g_buf
            uint32_t n = g_s.total - g_s.filled;
            if (n > sizeof(g_buf)) n = sizeof(g_buf);
            int got = g_logf.read(g_buf, n);
            if (got < 0) got = 0;
            if ((uint32_t)got < n)
            {
                // The promised bytes are sent anyway, as zeros, so that the
                // client stays in step; the closing line reports the error.
                memset(g_buf + got, 0, n - got);
                if (!g_s.error) g_s.error = "sd-read";
            }
            g_s.crc = crc_update(g_s.crc, g_buf, n);
            g_s.filled += n;
            g_s.buf_pos = 0;
            g_s.buf_len = n;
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
        bool more = (g_s.bytes_done + n < g_s.total);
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

    if (g_s.bytes_done == g_s.total)
    {
        finish_stream();
        progress = true;
    }
    return progress;
}

// Binary data is going out: text waits until it has all gone
static bool sending_data()
{
    return g_s.state == SESSION_READ_DATA || g_s.state == SESSION_LOG_DATA ||
           g_s.state == SESSION_FILE_DATA;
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
        else if (g_s.state == SESSION_LOG_DATA || g_s.state == SESSION_FILE_DATA)
        {
            progress = stream_step(&budget);
        }
        else if (g_s.state == SESSION_AUTH_WAIT)
        {
            progress = auth_wait_step();
        }
        else if (g_s.state == SESSION_FWPUT_DATA)
        {
            progress = fwput_step(&budget);
        }
        else if (g_s.state == SESSION_FW_VERIFY)
        {
            progress = fw_verify_step(&budget);
        }
        else if (g_s.state == SESSION_FW_BACKUP)
        {
            progress = fw_backup_step(&budget);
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

    if (!sending_data())
    {
        txt_flush();
    }
    tcp_output(g_s.pcb);

    bool idle = (g_s.state == SESSION_LINE && g_txt_len == 0);
    if (g_s.close_requested && idle)
    {
        session_close(g_s.close_reason ? g_s.close_reason : "quit");
        return;
    }

    if (g_s.remote_closed)
    {
        // Nothing more can arrive. Commands that came before the close are
        // carried out first; a line without its end and a write whose data
        // was cut short are dropped.
        bool line_waiting = rx_find_newline() >= 0;
        bool write_cut = (g_s.state == SESSION_WRITE_DATA || g_s.state == SESSION_FWPUT_DATA) &&
                         g_rx_len == 0 && g_s.rx == nullptr;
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
    g_key_plain = ini_getbool("SCSI", "WiFiMediaHandoffKeyPlain", 1, CONFIGFILE);
    g_fw_update_enabled = ini_getbool("SCSI", "WiFiFirmwareUpdate", 0, CONFIGFILE);
    if (g_fw_update_enabled)
    {
        logmsg(g_key[0] ? "Wi-Fi media handoff: firmware update over Wi-Fi allowed (WiFiFirmwareUpdate)"
                        : "Wi-Fi media handoff: WiFiFirmwareUpdate is set, but an update over Wi-Fi"
                          " also needs WiFiMediaHandoffKey");
    }
    wifiFwStartupCheck();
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

    // The chip settings that are only taken while it is down, before the join
    int applied;
    if (chip_apply_vars(false, &applied) != 0)
    {
        logmsg("Wi-Fi media handoff: could not apply the Wi-Fi chip settings");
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
           " pm=", g_chip.pm, " pm_fixes=", (int)g_chip.pm_fixes,
           " rssi=", g_chip.rssi, " rate_kbps=", g_chip.rate_kbps,
           " link_ups=", (int)g_chip.link_ups,
           " ampdu_rx=", g_chip.ampdu_rx, " auto_rejoins=", (int)g_chip.auto_rejoins,
           " link=", wifiHandoffStatus());
    g_stat.rx_max = 0;
    g_stat.poll_gap_max = 0;
    g_stat.step_max = 0;
}

// Diagnostic: read or change one of the Wi-Fi chip's settings ("iovars",
// such as roam_off, ampdu_rx or ampdu_ba_wsize) without building new
// firmware. The answer comes from wifiHandoffPoll().
void wifiHandoffIovarCommand(bool set, const char *arg)
{
    const char *command = set ? "wifiset" : "wifiget";
    if (!g_running)
    {
        logmsg("@ERR ", command, " reason=disabled");
        return;
    }
    if (g_iovar.pending)
    {
        logmsg("@ERR ", command, " reason=busy");
        return;
    }

    char name[sizeof(g_iovar.name)];
    size_t n = 0;
    while (arg[n] != '\0' && arg[n] != ' ' && n < sizeof(name) - 1)
    {
        name[n] = arg[n];
        n++;
    }
    name[n] = '\0';
    const char *rest = arg + n;
    while (*rest == ' ') rest++;

    char *end = nullptr;
    long value = set ? strtol(rest, &end, 0) : 0;
    if (n == 0 || (arg[n] != '\0' && arg[n] != ' ') ||
        (set && (end == rest || *end != '\0')))
    {
        logmsg("@ERR ", command, " reason=bad-argument");
        return;
    }

    strcpy(g_iovar.name, name);
    g_iovar.set = set;
    g_iovar.value = (uint32_t)value;
    g_iovar.to_net = usbHandoffReplyToNet();
    g_iovar.pending = true;
}

// Diagnostic "@wifirejoin": leave the network, take the chip down, apply the
// "@wifiset" settings, bring it up and join again. Carried out by
// wifiHandoffPoll(); a client stays connected if the address stays the same.
void wifiHandoffRejoinCommand()
{
    if (!g_running)
    {
        logmsg("@ERR wifirejoin reason=disabled");
        return;
    }
    if (g_rejoin_pending || g_scan_pending)
    {
        logmsg("@ERR wifirejoin reason=busy");
        return;
    }
    g_rejoin_to_net = usbHandoffReplyToNet();
    g_rejoin_pending = true;
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int chip_get_u32(uint32_t ioctl, uint32_t *value)
{
    uint8_t buf[4] = { 0 };
    int ret = cyw43_ioctl(&cyw43_state, ioctl, sizeof(buf), buf, CYW43_ITF_STA);
    *value = get_le32(buf);
    return ret;
}

// ret 0 means the chip answered; the driver does not say whether it accepted
// the setting, so a "@wifiset" is checked with a "@wifiget".
static int chip_iovar(bool set, const char *name, uint32_t *value)
{
    uint8_t buf[sizeof(g_iovar.name) + 4];
    size_t len = strlen(name) + 1;
    memcpy(buf, name, len);
    uint32_t v = set ? *value : 0;
    buf[len] = v & 0xFF;
    buf[len + 1] = (v >> 8) & 0xFF;
    buf[len + 2] = (v >> 16) & 0xFF;
    buf[len + 3] = (v >> 24) & 0xFF;
    int ret = cyw43_ioctl(&cyw43_state, set ? CYW43_IOCTL_SET_VAR : CYW43_IOCTL_GET_VAR,
                          len + 4, buf, CYW43_ITF_STA);
    if (!set)
    {
        *value = get_le32(buf);
    }
    return ret;
}

static void iovar_poll()
{
    if (!g_iovar.pending)
    {
        return;
    }
    g_iovar.pending = false;

    uint32_t value = g_iovar.value;
    int ret = chip_iovar(g_iovar.set, g_iovar.name, &value);
    char line[96];
    if (ret != 0)
    {
        snprintf(line, sizeof(line), "@ERR %s name=%s reason=chip ret=%d",
                 g_iovar.set ? "wifiset" : "wifiget", g_iovar.name, ret);
    }
    else
    {
        snprintf(line, sizeof(line), "@OK %s name=%s value=%ld",
                 g_iovar.set ? "wifiset" : "wifiget", g_iovar.name, (long)(int32_t)value);

        // Remember a setting for "@wifirejoin"
        if (g_iovar.set)
        {
            int i = 0;
            while (i < g_chip_var_count && strcmp(g_chip_vars[i].name, g_iovar.name) != 0) i++;
            if (i < WIFI_HANDOFF_CHIP_VARS)
            {
                strcpy(g_chip_vars[i].name, g_iovar.name);
                g_chip_vars[i].value = g_iovar.value;
                if (i == g_chip_var_count) g_chip_var_count++;
            }
        }
    }
    logmsg(line);
    if (g_iovar.to_net)
    {
        txt_send(line, strlen(line));
    }
}

#define WIFI_IOCTL_SET_UP ((2 << 1) | 1)    // WLC_UP
#define WIFI_IOCTL_SET_DOWN ((3 << 1) | 1)  // WLC_DOWN

// Take the chip down, write the settings of g_chip_vars, bring it up again
// and turn power saving off. Reports each setting as the chip has it, as
// "@WIFIVAR" lines; returns 0 if the chip went down and up.
static int chip_apply_vars(bool to_net, int *applied)
{
    uint8_t none[4] = { 0 };
    int ret = cyw43_ioctl(&cyw43_state, WIFI_IOCTL_SET_DOWN, 0, none, CYW43_ITF_STA);
    *applied = 0;
    for (int i = 0; i < g_chip_var_count && ret == 0; i++)
    {
        uint32_t value = g_chip_vars[i].value;
        if (chip_iovar(true, g_chip_vars[i].name, &value) == 0)
        {
            (*applied)++;
        }
    }
    int ret_up = cyw43_ioctl(&cyw43_state, WIFI_IOCTL_SET_UP, 0, none, CYW43_ITF_STA);
    cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM);

    char line[96];
    for (int i = 0; i < g_chip_var_count; i++)
    {
        uint32_t value = 0;
        chip_iovar(false, g_chip_vars[i].name, &value);
        snprintf(line, sizeof(line), "@WIFIVAR name=%s value=%ld", g_chip_vars[i].name, (long)(int32_t)value);
        logmsg(line);
        if (to_net) txt_send(line, strlen(line));
    }
    return (ret != 0) ? ret : ret_up;
}

static void rejoin_poll()
{
    if (!g_rejoin_pending)
    {
        return;
    }
    g_rejoin_pending = false;

    logmsg("Wi-Fi media handoff: leaving the network to apply ", g_chip_var_count, " chip setting(s)");
    link_hook(false);
    cyw43_wifi_leave(&cyw43_state, CYW43_ITF_STA);

    int applied;
    int ret = chip_apply_vars(g_rejoin_to_net, &applied);
    char line[96];
    if (ret != 0)
    {
        snprintf(line, sizeof(line), "@ERR wifirejoin reason=chip ret=%d", ret);
    }
    else
    {
        snprintf(line, sizeof(line), "@OK wifirejoin applied=%d", applied);
    }
    logmsg(line);
    if (g_rejoin_to_net) txt_send(line, strlen(line));

    platform_network_wifi_join(scsiDev.boardCfg.wifiSSID, scsiDev.boardCfg.wifiPassword, false);
}

// Every few seconds: read the chip's power saving, signal and speed, turn
// power saving off again if something turned it on, and while a client is
// connected log what came and went, so a slow transfer can be followed on
// the serial port.
static void chip_poll()
{
    uint32_t now = millis();
    if ((uint32_t)(now - g_chip.last_ms) < WIFI_HANDOFF_CHIP_CHECK_MS ||
        !netif_is_link_up(&g_netif))
    {
        return;
    }
    uint32_t period = g_chip.last_ms ? (uint32_t)(now - g_chip.last_ms) : 0;
    g_chip.last_ms = now;

    uint32_t value;
    if (chip_get_u32(WIFI_IOCTL_GET_PM, &value) == 0)
    {
        g_chip.pm = (int)value;
        if (value != 0)
        {
            g_chip.pm_fixes++;
            logmsg("Wi-Fi media handoff: power saving was on again (PM ", (int)value, "), turning it off");
            cyw43_wifi_pm(&cyw43_state, CYW43_NONE_PM);
        }
    }
    // Something that restarts the chip's interface (a "@wifiscan" does)
    // may undo the settings: rejoin to apply them again, at most once a minute
    for (int i = 0; i < g_chip_var_count; i++)
    {
        if (strcmp(g_chip_vars[i].name, "ampdu_rx") != 0) continue;
        if (chip_iovar(false, "ampdu_rx", &value) == 0)
        {
            g_chip.ampdu_rx = (int)value;
            if (value != g_chip_vars[i].value && !g_rejoin_pending && !g_scan_pending &&
                (g_chip.last_auto_rejoin_ms == 0 || (uint32_t)(now - g_chip.last_auto_rejoin_ms) > 60000))
            {
                g_chip.last_auto_rejoin_ms = now;
                g_chip.auto_rejoins++;
                logmsg("Wi-Fi media handoff: ampdu_rx is ", (int)value, ", rejoining to set it to ",
                       (int)g_chip_vars[i].value);
                g_rejoin_to_net = false;
                g_rejoin_pending = true;
            }
        }
    }

    int32_t rssi;
    if (cyw43_wifi_get_rssi(&cyw43_state, &rssi) == 0)
    {
        g_chip.rssi = rssi;
    }
    if (chip_get_u32(WIFI_IOCTL_GET_RATE, &value) == 0)
    {
        g_chip.rate_kbps = (int)(value * 500);
    }

    uint32_t frames = g_stat.frames - g_chip.frames;
    uint32_t bytes = g_stat.frame_bytes - g_chip.frame_bytes;
    uint32_t tx = g_stat.tx_frames - g_chip.tx_frames;
    g_chip.frames = g_stat.frames;
    g_chip.frame_bytes = g_stat.frame_bytes;
    g_chip.tx_frames = g_stat.tx_frames;

    if (g_s.pcb != nullptr && period > 0 && (frames > 50 || tx > 50))
    {
        logmsg("Wi-Fi media handoff: ", (int)period, " ms: rx ", (int)frames, " frames ",
               (int)(bytes / 1024), " kB, tx ", (int)tx, " frames; pm=", g_chip.pm,
               " rssi=", g_chip.rssi, " rate_kbps=", g_chip.rate_kbps);
    }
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

    g_in_hold = from_hold;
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

    // A firmware installed over Wi-Fi that has kept an address this long
    // works, even if no client has come yet
    if (have_ip && millis() >= WIFI_HANDOFF_FW_CONFIRM_MS)
    {
        wifiFwConfirm();
    }

    session_poll();

    // "@fwinstall" answered: restart once the answer has gone, through the
    // clean restart path (images closed, log saved, card flushed)
    if (g_restart_pending && !from_hold)
    {
        uint32_t elapsed = (uint32_t)(millis() - g_restart_ms);
        if ((g_s.pcb == nullptr && elapsed >= 300) || elapsed >= WIFI_HANDOFF_RESTART_WAIT_MS)
        {
            g_restart_pending = false;
            if (g_s.pcb)
            {
                session_close("restart");
            }
            logmsg("Wi-Fi firmware update: restarting for the bootloader to install the new firmware");
            g_rebooting = true;
        }
    }

    uint32_t step = (uint32_t)(millis() - now);
    if (step > g_stat.step_max) g_stat.step_max = step;
    scan_poll();
    iovar_poll();
    rejoin_poll();
    chip_poll();

    // Also with a client connected: one that only reads the log
    if (g_lost_pending &&
        (uint32_t)(millis() - g_lost_ms) >= WIFI_HANDOFF_RELEASE_MS)
    {
        g_lost_pending = false;
        usbHandoffNetRelease("client-lost");
    }
}

#endif // HAS_WIFI_MEDIA_HANDOFF
