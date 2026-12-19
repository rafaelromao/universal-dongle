// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// Zephyr glue for the OS signal: runs the actions os_signal.h asks for with
// the GATT client, one at a time per connection, and reports their results
// back. The rules, the retry budget and the value mapping are in os_signal.h
// and run on a host compiler in the tests; nothing decided here.
//
// It uses its own per-connection GATT parameters (like battery_gatt.cc) and
// never the discovery manager the HID setup uses: that manager serves one
// discovery at a time, so holding it for a third step would make every other
// keyboard's HID discovery wait for this one.
//
// Threads: the verdict callback and the retry timers run on the system
// workqueue, GATT results on the Bluetooth receive context and the HID-ready
// hook on the system workqueue as well. One recursive mutex serializes them.

#include "os_signal_gatt.h"

#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "os_signal.h"
#include "usb_host_os.h"

LOG_MODULE_REGISTER(os_signal, LOG_LEVEL_INF);

// The rules carry their own copy of the numbers so they build without Zephyr;
// these make the build fail if a copy ever drifts from the stack's.
static_assert(os_signal::kAttUnlikely == BT_ATT_ERR_UNLIKELY, "ATT error code");
static_assert(os_signal::kAttValueNotAllowed == BT_ATT_ERR_VALUE_NOT_ALLOWED, "ATT error code");
static_assert(os_signal::kAttInvalidAttributeLength == BT_ATT_ERR_INVALID_ATTRIBUTE_LEN, "ATT error code");
static_assert(os_signal::kAttWriteNotPermitted == BT_ATT_ERR_WRITE_NOT_PERMITTED, "ATT error code");
static_assert(os_signal::kChrcWrite == BT_GATT_CHRC_WRITE, "GATT property bit");

namespace {

using namespace os_signal;

// these macros don't work in C++ when used directly ("taking address of temporary array")
const struct bt_uuid_128 service_uuid = BT_UUID_INIT_128(OS_SIGNAL_SERVICE_UUID_BYTES);
const struct bt_uuid_128 characteristic_uuid = BT_UUID_INIT_128(OS_SIGNAL_CHARACTERISTIC_UUID_BYTES);

// One per connection index. GATT parameters must stay valid while their
// operation runs.
struct Slot {
    Link link;
    struct bt_conn* conn;
    struct bt_gatt_discover_params discover;
    struct bt_gatt_write_params write;
    uint8_t value;  // the byte `write` points at
};
Slot slots[CONFIG_BT_MAX_CONN];
struct k_work_delayable retries[CONFIG_BT_MAX_CONN];

// The verdict in the keyboards' numbering, guarded by `signal_mutex`.
uint8_t current_wire = kWireUnknown;

// Serializes the links: the verdict callback, the retry timers, GATT results
// and the HID-ready and disconnection hooks come from different threads.
// Recursive for its owner, so a GATT call that fails synchronously can report
// back at once.
K_MUTEX_DEFINE(signal_mutex);

struct Locked {
    Locked() { k_mutex_lock(&signal_mutex, K_FOREVER); }
    ~Locked() { k_mutex_unlock(&signal_mutex); }
};

void run(uint8_t idx, Action action);

// The connection a callback belongs to, or -1 for a link that has gone.
int index_of(struct bt_conn* conn) {
    if (!conn) {
        return -1;
    }
    uint8_t idx = bt_conn_index(conn);
    return idx < CONFIG_BT_MAX_CONN && slots[idx].conn == conn ? idx : -1;
}

uint8_t on_service(struct bt_conn* conn, const struct bt_gatt_attr* attr, struct bt_gatt_discover_params*) {
    Locked locked;
    int idx = index_of(conn);
    if (idx < 0) {
        return BT_GATT_ITER_STOP;
    }
    if (attr) {
        const auto* service = static_cast<const struct bt_gatt_service_val*>(attr->user_data);
        slots[idx].link.service_found(attr->handle, service->end_handle);
        return BT_GATT_ITER_CONTINUE;
    }
    run(idx, slots[idx].link.service_done());
    if (slots[idx].link.unsupported()) {
        LOG_DBG("conn %d: no OS signal service", idx);
    }
    return BT_GATT_ITER_STOP;
}

uint8_t on_characteristic(struct bt_conn* conn, const struct bt_gatt_attr* attr, struct bt_gatt_discover_params*) {
    Locked locked;
    int idx = index_of(conn);
    if (idx < 0) {
        return BT_GATT_ITER_STOP;
    }
    if (attr) {
        const auto* chrc = static_cast<const struct bt_gatt_chrc*>(attr->user_data);
        slots[idx].link.characteristic_found(chrc->value_handle, chrc->properties);
        return BT_GATT_ITER_CONTINUE;
    }
    run(idx, slots[idx].link.characteristic_done());
    if (slots[idx].link.unsupported()) {
        LOG_DBG("conn %d: OS signal service without a writable characteristic", idx);
    }
    return BT_GATT_ITER_STOP;
}

void on_write(struct bt_conn* conn, uint8_t err, struct bt_gatt_write_params*) {
    Locked locked;
    int idx = index_of(conn);
    if (idx < 0) {
        return;
    }
    if (err == 0) {
        LOG_INF("conn %d: OS signal %u written", idx, slots[idx].value);
    } else {
        LOG_INF("conn %d: OS signal %u refused (ATT error 0x%02x)", idx, slots[idx].value, err);
    }
    run(idx, slots[idx].link.write_done(err));
    if (slots[idx].link.gave_up()) {
        LOG_WRN("conn %d: OS signal given up after %u attempts; written again on the next change or reconnect", idx,
                (unsigned)Retry::kMaxAttempts);
    } else if (slots[idx].link.refused()) {
        LOG_WRN("conn %d: OS signal refused for good; written again after a reconnect", idx);
    }
}

// Starts one action. A GATT call that fails at once (a full ATT queue, -EBUSY,
// the link gone) is reported back as the failure of that step, which yields
// the next action: a wait, or nothing once the budget is spent.
void run(uint8_t idx, Action action) {
    Slot& s = slots[idx];
    while (action.op != Op::NONE && s.conn) {
        if (action.op != Op::WAIT) {
            // Whatever the timer was for is superseded.
            k_work_cancel_delayable(&retries[idx]);
        }
        int err = 0;
        switch (action.op) {
            case Op::DISCOVER_SERVICE:
            case Op::DISCOVER_CHARACTERISTIC: {
                const bool service = action.op == Op::DISCOVER_SERVICE;
                memset(&s.discover, 0, sizeof(s.discover));
                s.discover.uuid = service ? &service_uuid.uuid : &characteristic_uuid.uuid;
                s.discover.func = service ? on_service : on_characteristic;
                s.discover.start_handle = action.start;
                s.discover.end_handle = action.end;
                s.discover.type = service ? BT_GATT_DISCOVER_PRIMARY : BT_GATT_DISCOVER_CHARACTERISTIC;
                err = bt_gatt_discover(s.conn, &s.discover);
                break;
            }
            case Op::WRITE:
                // One line per attempt, then one for its result (on_write).
                LOG_INF("conn %d: OS signal %u: writing to handle 0x%04x", idx, action.value, action.handle);
                s.value = action.value;
                memset(&s.write, 0, sizeof(s.write));
                s.write.func = on_write;
                s.write.handle = action.handle;
                s.write.offset = 0;
                s.write.data = &s.value;
                s.write.length = 1;
                err = bt_gatt_write(s.conn, &s.write);
                break;
            case Op::WAIT:
                LOG_INF("conn %d: OS signal retried in %u ms", idx, (unsigned)action.delay_ms);
                k_work_reschedule(&retries[idx], K_MSEC(action.delay_ms));
                return;
            case Op::NONE:
                return;
        }
        if (err) {
            LOG_WRN("conn %d: OS signal GATT step failed: %d", idx, err);
            action = s.link.start_failed(err != -ENOTCONN);
            continue;
        }
        return;
    }
}

void retry_work_fn(struct k_work* work) {
    const uint8_t idx = k_work_delayable_from_work(work) - retries;
    Locked locked;
    run(idx, slots[idx].link.retry_timer());
}

// The verdict changed or was first read: every keyboard that has the service
// is told, unknown included.
void apply(enum host_os os) {
    Locked locked;
    const uint8_t wire = wire_value(os);
    if (wire != current_wire) {
        LOG_INF("host OS %s -> signal %u", host_os_name(os), wire);
    }
    current_wire = wire;
    for (uint8_t idx = 0; idx < CONFIG_BT_MAX_CONN; idx++) {
        run(idx, slots[idx].link.verdict_changed(wire));
    }
}

// Always on the system workqueue, never with a lock of the observer held.
void on_verdict(enum host_os os) {
    apply(os);
}

}  // namespace

void os_signal_init() {
    for (uint8_t idx = 0; idx < CONFIG_BT_MAX_CONN; idx++) {
        k_work_init_delayable(&retries[idx], retry_work_fn);
    }
    usb_host_os_set_callback(on_verdict);
    // Only changes after the registration are reported; take the current one.
    apply(usb_host_os_get());
}

void os_signal_start(struct bt_conn* conn) {
    if (!conn) {
        return;
    }
    const uint8_t idx = bt_conn_index(conn);
    if (idx >= CONFIG_BT_MAX_CONN) {
        return;
    }
    Locked locked;
    struct bt_conn_info info;
    if (slots[idx].link.active() || bt_conn_get_info(conn, &info) || info.state != BT_CONN_STATE_CONNECTED) {
        return;
    }
    struct bt_conn* ref = bt_conn_ref(conn);
    if (!ref) {
        return;
    }
    slots[idx].conn = ref;
    run(idx, slots[idx].link.start(current_wire));
}

void os_signal_disconnected(struct bt_conn* conn) {
    const uint8_t idx = bt_conn_index(conn);
    if (idx >= CONFIG_BT_MAX_CONN) {
        return;
    }
    Locked locked;
    slots[idx].link.disconnected();
    k_work_cancel_delayable(&retries[idx]);
    if (slots[idx].conn == conn) {
        bt_conn_unref(slots[idx].conn);
        slots[idx].conn = nullptr;
    }
}
