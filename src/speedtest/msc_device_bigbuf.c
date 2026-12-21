// Speed test of the USB media handoff: TinyUSB's mass storage class with a
// larger transfer buffer. Empty unless the build defines
// ZULUSCSI_MSC_EP_BUFSIZE (for example -DZULUSCSI_MSC_EP_BUFSIZE=16384).
//
// The arduino-pico core ships this class precompiled in libpico.a, with the
// 4 kB buffer of its include/tusb_config.h (set without #ifndef). Compiled
// here, the same source defines every symbol of that archive member, so the
// linker takes this copy and leaves the archive's out.
//
// A USB transfer is split into steps of this size. Each step reads or writes
// the card and then waits for the USB host, one after the other; with 4 kB
// steps about 2 to 3 ms of every 5.4 to 6.2 ms step was not spent on the wire.
#ifdef ZULUSCSI_MSC_EP_BUFSIZE

#include "tusb_option.h"

#undef CFG_TUD_MSC_EP_BUFSIZE
#define CFG_TUD_MSC_EP_BUFSIZE ZULUSCSI_MSC_EP_BUFSIZE

#include "class/msc/msc_device.c"

#endif
