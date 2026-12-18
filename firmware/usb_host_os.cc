// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// Zephyr glue for the USB host OS observer. The rules and the state machine
// are in usb_host_os_classify.h and run on a host compiler in the tests; this
// file only feeds them requests and time, and reports what they decide.
//
// Threads: the string requests arrive on the USB device thread (the wrapper
// below), usbd_msg_cb runs on the system workqueue (CONFIG_USBD_MSG_DEFERRED_MODE,
// the default) and the verdict is read on the system workqueue too. One
// spinlock guards the state. The message callback never restarts the counts;
// that is left to the next request, on the thread that counts.

#include "usb_host_os.h"

#include "usb_host_os_callbacks.h"

#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/usb/usb_ch9.h>
#include <zephyr/usb/usbd.h>

LOG_MODULE_REGISTER(usb_host_os, LOG_LEVEL_INF);

namespace {

struct k_spinlock lock;
struct usb_host_os_state state;  // zero: no request seen, verdict unknown
enum host_os notified = HOST_OS_UNKNOWN;
usb_host_os_callback_list callbacks;
int64_t last_bus_event_ms = -1;

void settle_handler(struct k_work*);
K_WORK_DELAYABLE_DEFINE(settle_work, settle_handler);

// The counts have gone quiet, or the bus went down: decide and report.
void settle_handler(struct k_work*) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    const struct usb_host_os_stats stats = state.stats;
    const bool bus_down = state.bus_down;
    const enum host_os verdict = usb_host_os_state_settle(&state);
    const bool changed = verdict != notified;
    notified = verdict;
    const usb_host_os_callback_list listeners = callbacks;
    k_spin_unlock(&lock, key);

    if (bus_down) {
        LOG_INF("usb host os: bus down -> %s", host_os_name(verdict));
    } else {
        LOG_INF("usb host os: probe=%u full=%u other=%u -> %s", stats.string_probe, stats.string_full,
                stats.string_other, host_os_name(verdict));
    }
    if (changed) {
        usb_host_os_callbacks_call(listeners, verdict);
    }
}

// A string-descriptor request, on the USB device thread.
void note_string_request(uint16_t wlength) {
    const int64_t now = k_uptime_get();
    k_spinlock_key_t key = k_spin_lock(&lock);
    usb_host_os_state_request(&state, now, wlength);
    k_spin_unlock(&lock, key);
    k_work_reschedule(&settle_work, K_MSEC(USB_HOST_OS_SETTLE_MS));
}

}  // namespace

extern "C" {

// Zephyr's device_next stack answers GET_DESCRIPTOR(STRING) in the static
// sreq_get_desc_str() (usbd_ch9.c), which looks the string up with
// usbd_get_descriptor() (usbd_desc.c). That is a call across translation
// units, so the linker can wrap it: -Wl,--wrap=usbd_get_descriptor, set in
// firmware-bluetooth/CMakeLists.txt. The function has no length argument; the
// host's wLength is in the setup packet the stack parsed into the context.
struct usbd_desc_node* __real_usbd_get_descriptor(struct usbd_context* const uds_ctx, const uint8_t type,
                                                  const uint8_t idx);

struct usbd_desc_node* __wrap_usbd_get_descriptor(struct usbd_context* const uds_ctx, const uint8_t type,
                                                  const uint8_t idx) {
    if (type == USB_DESC_STRING) {
        const struct usb_setup_packet* setup = &uds_ctx->ch9_data.setup;
        if (setup->bRequest == USB_SREQ_GET_DESCRIPTOR && usb_reqtype_is_to_host(setup)) {
            note_string_request(setup->wLength);
        }
    }
    // Observation only: the host is answered exactly as without this file.
    return __real_usbd_get_descriptor(uds_ctx, type, idx);
}

enum host_os usb_host_os_get(void) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    const enum host_os verdict = state.verdict;
    k_spin_unlock(&lock, key);
    return verdict;
}

void usb_host_os_set_callback(void (*cb)(enum host_os os)) {
    k_spinlock_key_t key = k_spin_lock(&lock);
    bool added = true;
    if (cb == nullptr) {
        usb_host_os_callbacks_clear(&callbacks);
    } else {
        added = usb_host_os_callbacks_add(&callbacks, cb);
    }
    k_spin_unlock(&lock, key);
    if (!added) {
        LOG_WRN("usb host os: no room for another verdict listener");
    }
}

void usb_host_os_usbd_msg(enum usbd_msg_type type) {
    if (type != USBD_MSG_VBUS_READY && type != USBD_MSG_VBUS_REMOVED && type != USBD_MSG_RESET) {
        return;
    }

    const int64_t now = k_uptime_get();
    k_spinlock_key_t key = k_spin_lock(&lock);
    const int64_t since = (last_bus_event_ms < 0) ? -1 : now - last_bus_event_ms;
    last_bus_event_ms = now;
    if (type == USBD_MSG_VBUS_REMOVED) {
        usb_host_os_state_vbus_removed(&state);
    }
    k_spin_unlock(&lock, key);

    // Printed so the user can see what a monitor's USB switch does on the bus:
    // 5 V dropped (VBUS removed) or only a bus reset.
    if (since < 0) {
        LOG_INF("usb bus: %s at %u ms (first bus event)", usbd_msg_type_string(type), (unsigned int)now);
    } else {
        LOG_INF("usb bus: %s at %u ms (+%u ms since the last bus event)", usbd_msg_type_string(type),
                (unsigned int)now, (unsigned int)since);
    }

    if (type == USBD_MSG_VBUS_REMOVED) {
        // Report UNKNOWN through the same path (and thread) as every verdict.
        k_work_reschedule(&settle_work, K_NO_WAIT);
    }
}

}  // extern "C"
