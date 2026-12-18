// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// Zephyr glue for keyboard LED forwarding: runs the writes led_forward.h's
// queue hands out with the HID-over-GATT client and reports the stack's
// answers back. What to forward, in which order and when to try again is
// decided in led_forward.h and runs on a host compiler in the tests.
//
// Threads: queue_out_report arrives on the main thread, the writes are made on
// the system workqueue, and the write-complete callback and the disconnection
// come from the Bluetooth threads. One spinlock guards the queue and is never
// held across a Bluetooth call.

#include "led_forward_gatt.h"

#include <errno.h>
#include <stddef.h>

#include <bluetooth/services/hogp.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>

#include "globals.h"
#include "led_forward.h"
#include "platform.h"

LOG_MODULE_REGISTER(led_forward, LOG_LEVEL_INF);

namespace {

using namespace led_forward;

// An LED report is one byte, a few keyboards have two or three. Up to three
// output reports of each connection are tracked.
using LedQueue = Queue<CONFIG_BT_MAX_CONN, 3, 20>;
using LedWrite = LedQueue::Write;

LedQueue led_queue;
struct k_spinlock queue_lock;
struct bt_hogp* hogps = nullptr;
size_t hogp_count = 0;

void pump_fn(struct k_work*);
K_WORK_DELAYABLE_DEFINE(pump_work, pump_fn);

void finish(uint8_t conn, uint8_t report_id, Result result) {
    const int64_t now = k_uptime_get();
    k_spinlock_key_t key = k_spin_lock(&queue_lock);
    led_queue.done(conn, report_id, result, now);
    k_spin_unlock(&queue_lock, key);
}

// The write reached the keyboard's link (write without response: this is all
// the acknowledgement there is).
void on_written(struct bt_hogp* hogp, struct bt_hogp_rep_info* rep, uint8_t) {
    const ptrdiff_t conn = hogps ? hogp - hogps : -1;
    if (conn >= 0 && static_cast<size_t>(conn) < hogp_count) {
        LOG_INF("conn %d: LED report %u sent", static_cast<int>(conn), bt_hogp_rep_id(rep));
        finish(static_cast<uint8_t>(conn), bt_hogp_rep_id(rep), Result::OK);
    }
    k_work_reschedule(&pump_work, K_NO_WAIT);
}

void submit(const LedWrite& w) {
    struct bt_hogp* hogp = (hogps && w.conn < hogp_count) ? &hogps[w.conn] : nullptr;
    struct bt_hogp_rep_info* rep = nullptr;
    if (hogp && bt_hogp_ready_check(hogp)) {
        rep = bt_hogp_rep_find(hogp, BT_HIDS_REPORT_TYPE_OUTPUT, w.report_id);
    }
    if (!rep) {
        LOG_INF("conn %u: LED report %u: keyboard or report is gone, dropped", w.conn, w.report_id);
        finish(w.conn, w.report_id, Result::GONE);
        return;
    }
    // One line per attempt, then one for its result (on_written, or below).
    LOG_INF("conn %u: LED report %u: writing %u byte(s), first 0x%02x", w.conn, w.report_id, w.len, w.data[0]);
    const int err = bt_hogp_rep_write_wo_rsp(hogp, rep, w.data, w.len, on_written);
    if (err == 0) {
        return;  // in flight until on_written
    }
    // A write already in flight (-EBUSY) or no buffer for it (-ENOMEM) passes;
    // anything else (not connected, not an output report) does not.
    const bool busy = err == -EBUSY || err == -ENOMEM || err == -EAGAIN;
    LOG_INF("conn %u: LED report %u: write returned %d, %s", w.conn, w.report_id, err,
            busy ? "trying again" : "dropped");
    finish(w.conn, w.report_id, busy ? Result::BUSY : Result::GONE);
}

// Writes whatever is due and asks to be called again when the next retry is.
void pump_fn(struct k_work*) {
    for (;;) {
        LedWrite w;
        k_spinlock_key_t key = k_spin_lock(&queue_lock);
        const bool got = led_queue.take(k_uptime_get(), &w);
        k_spin_unlock(&queue_lock, key);
        if (!got) {
            break;
        }
        submit(w);
    }
    k_spinlock_key_t key = k_spin_lock(&queue_lock);
    const uint32_t wait = led_queue.next_wait_ms(k_uptime_get());
    k_spin_unlock(&queue_lock, key);
    if (wait != kNothingPending) {
        k_work_reschedule(&pump_work, K_MSEC(wait));
    }
}

}  // namespace

void led_forward_init(struct bt_hogp* objects, size_t count) {
    hogps = objects;
    hogp_count = count < CONFIG_BT_MAX_CONN ? count : CONFIG_BT_MAX_CONN;
}

void led_forward_queue(uint16_t interface, uint8_t report_id, const uint8_t* data, uint8_t len) {
    // A keyboard's interface is its connection index in the high byte; the
    // dongle's own side (OUR_OUT_INTERFACE) is not a connection.
    const uint16_t conn = interface >> 8;
    if (conn >= CONFIG_BT_MAX_CONN) {
        return;
    }
    k_spinlock_key_t key = k_spin_lock(&queue_lock);
    const bool accepted = led_queue.set(conn, report_id, data, len);
    k_spin_unlock(&queue_lock, key);
    if (accepted) {
        k_work_reschedule(&pump_work, K_NO_WAIT);
    }
    // Otherwise not an LED report of a keyboard that is connected: not forwarded.
}

void led_forward_descriptor_parsed(uint8_t conn_idx) {
    if (conn_idx >= CONFIG_BT_MAX_CONN) {
        return;
    }
    const uint16_t interface = static_cast<uint16_t>(conn_idx) << 8;

    // Which output reports declare LEDs, and how long each is. Read under the
    // lock the engine takes for these tables, and released before the queue is touched.
    struct Found {
        uint8_t report_id;
        uint8_t len;
    } found[8];
    size_t n = 0;
    my_mutex_enter(MutexId::THEIR_USAGES);
    const auto reports = their_out_usages.find(interface);
    if (reports != their_out_usages.end()) {
        for (const auto& report : reports->second) {
            if (n == sizeof(found) / sizeof(found[0]) || !report_has_leds(report.second)) {
                continue;
            }
            const auto size = out_report_sizes.find((static_cast<uint32_t>(interface) << 16) | report.first);
            if (size != out_report_sizes.end()) {
                found[n++] = { report.first, size->second };
            }
        }
    }
    my_mutex_exit(MutexId::THEIR_USAGES);

    // A new descriptor: the last one's reports are void.
    k_spinlock_key_t key = k_spin_lock(&queue_lock);
    led_queue.forget(conn_idx);
    bool accepted[8] = {};
    for (size_t i = 0; i < n; i++) {
        accepted[i] = led_queue.accept(conn_idx, found[i].report_id, found[i].len);
    }
    k_spin_unlock(&queue_lock, key);

    for (size_t i = 0; i < n; i++) {
        if (accepted[i]) {
            LOG_INF("conn %u: LED report %u (%u byte(s)): forwarding the host's LEDs", conn_idx, found[i].report_id,
                    found[i].len);
        } else {
            LOG_WRN("conn %u: LED report %u (%u byte(s)) cannot be tracked, not forwarded", conn_idx,
                    found[i].report_id, found[i].len);
        }
    }
    if (n) {
        // The host's state, written explicitly: the engine only reports changes.
        k_work_reschedule(&pump_work, K_NO_WAIT);
    }
}

void led_forward_disconnected(uint8_t conn_idx) {
    k_spinlock_key_t key = k_spin_lock(&queue_lock);
    led_queue.forget(conn_idx);
    k_spin_unlock(&queue_lock, key);
}
