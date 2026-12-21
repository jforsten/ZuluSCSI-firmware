// Speed test of the Wi-Fi media handoff: lwIP settings with larger TCP
// windows. Used only when the build adds -Isrc/speedtest, which puts this file
// in front of the arduino-pico core's include/lwipopts.h. That file sets the
// window and the send buffer to 8 segments without #ifndef, so a -D flag
// cannot change them.
//
// With 8 segments (11.7 kB) both directions ran at about 1.05 MB/s, which
// is what 11.7 kB per round trip gives at about 11 ms.
#pragma once

#include_next "lwipopts.h"

#ifndef ZULUSCSI_LWIP_TCP_SEGS
#define ZULUSCSI_LWIP_TCP_SEGS 16
#endif

#undef TCP_WND
#define TCP_WND (ZULUSCSI_LWIP_TCP_SEGS * TCP_MSS)

#undef TCP_SND_BUF
#define TCP_SND_BUF (ZULUSCSI_LWIP_TCP_SEGS * TCP_MSS)

// lwIP's own formula, as in the core's file; it has to fit MEMP_NUM_TCP_SEG
#undef TCP_SND_QUEUELEN
#define TCP_SND_QUEUELEN ((4 * (TCP_SND_BUF) + (TCP_MSS - 1)) / (TCP_MSS))

#undef MEMP_NUM_TCP_SEG
#define MEMP_NUM_TCP_SEG TCP_SND_QUEUELEN

// Sent data is copied into lwIP's heap (TCP_WRITE_FLAG_COPY) until it is
// acknowledged, so the heap has to hold the whole send buffer plus headers
// and the other traffic: 16 kB in the core's file.
#undef MEM_SIZE
#define MEM_SIZE (TCP_SND_BUF + 8192)
