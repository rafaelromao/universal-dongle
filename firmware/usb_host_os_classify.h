// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// What the dongle's USB host reads while it enumerates the dongle, and how
// that becomes a guess at the host's operating system. Free of Zephyr headers
// so the rules run on a host compiler (firmware/test_usb_host_os.cc).
//
// The rule is the USB one from the zmk-os-detection module
// (rafaelromao/keyboards, modules/rafaelromao/zmk-os-detection/src/
// os_detection_internal.h, MIT), whose signatures follow
// cormoran/zmk-feature-os-detection (MIT):
//
//   macOS  reads a string descriptor twice: a 2-byte probe for the length
//          byte, then a re-read at that length.
//   Linux  reads every string straight into a 255-byte buffer, no probe.
//
// Windows is not told apart from Linux, as in the module. Nothing here has
// been run against a real host yet.
#pragma once

#include <stdbool.h>
#include <stdint.h>

// Deliberately not zmk's `enum zmk_os`: this is the dongle's own small type.
enum host_os {
    HOST_OS_UNKNOWN = 0,
    HOST_OS_LINUX,
    HOST_OS_MACOS,
};

static inline const char* host_os_name(enum host_os os) {
    switch (os) {
        case HOST_OS_LINUX:
            return "linux";
        case HOST_OS_MACOS:
            return "macos";
        default:
            return "unknown";
    }
}

// GET_DESCRIPTOR(STRING) requests of one enumeration, split by the length
// the host asked for.
struct usb_host_os_stats {
    uint16_t string_probe;  // wLength == 2: a header probe
    uint16_t string_full;   // wLength == 255: the whole buffer, unprompted
    uint16_t string_other;  // anything else: a re-read at the advertised size
};

// Same decision order as zmk_os_classify_usb(). The probe carries the signal,
// so it is checked first and its absence is what the Linux rule requires: a
// host that probes and also asks for 255 somewhere must not fall to Linux.
static inline enum host_os usb_host_os_classify(const struct usb_host_os_stats* s) {
    if (s->string_probe > 0 && s->string_other > 0) {
        return HOST_OS_MACOS;
    }
    if (s->string_full > 0 && s->string_probe == 0) {
        return HOST_OS_LINUX;
    }
    return HOST_OS_UNKNOWN;
}

static inline void usb_host_os_stats_count(struct usb_host_os_stats* s, uint16_t wlength) {
    // Saturate rather than wrap: a wrapped counter could read as "none seen".
    uint16_t* counter = (wlength == 2) ? &s->string_probe : (wlength == 255) ? &s->string_full : &s->string_other;
    if (*counter != UINT16_MAX) {
        (*counter)++;
    }
}

// Quiet time after which the counts belong to a previous host. Matches the
// module's CONFIG_ZMK_OS_DETECTION_USB_STALE_MS: one enumeration's reads
// arrive in a burst (the module's usbmon captures: within 20 ms), a switch of
// computers is seconds away.
#define USB_HOST_OS_STALE_MS 500
// Quiet time after the last request before the counts are read. Matches
// CONFIG_ZMK_OS_DETECTION_USB_SETTLE_MS.
#define USB_HOST_OS_SETTLE_MS 200

// One observer's whole state. The caller serializes access; the Zephyr glue
// does that with a spinlock.
struct usb_host_os_state {
    struct usb_host_os_stats stats;
    int64_t last_request_ms;
    bool seen_request;  // last_request_ms is meaningful
    // The bus lost power since the last request. Set by a message callback that
    // must not touch the counts itself (it runs on another thread than the one
    // counting); the next request restarts them.
    bool bus_down;
    enum host_os verdict;
};

// A string-descriptor request arrived. Counts that belong to an older host
// are dropped first: by a long enough silence, or by the bus having gone down.
static inline void usb_host_os_state_request(struct usb_host_os_state* st, int64_t now_ms, uint16_t wlength) {
    if (st->bus_down || !st->seen_request || now_ms - st->last_request_ms > USB_HOST_OS_STALE_MS) {
        st->stats.string_probe = 0;
        st->stats.string_full = 0;
        st->stats.string_other = 0;
    }
    st->bus_down = false;
    st->seen_request = true;
    st->last_request_ms = now_ms;
    usb_host_os_stats_count(&st->stats, wlength);
}

// The counts have gone quiet: read them. A bus that went down has no host.
static inline enum host_os usb_host_os_state_settle(struct usb_host_os_state* st) {
    st->verdict = st->bus_down ? HOST_OS_UNKNOWN : usb_host_os_classify(&st->stats);
    return st->verdict;
}

// 5 V went away: the host that was there is gone. Only the verdict is cleared
// here; the counts are left for the next request to restart.
static inline void usb_host_os_state_vbus_removed(struct usb_host_os_state* st) {
    st->bus_down = true;
    st->verdict = HOST_OS_UNKNOWN;
}
