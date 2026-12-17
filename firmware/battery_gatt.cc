// SPDX-License-Identifier: MIT
//
// Zephyr glue for battery telemetry: runs the actions battery_discovery.h asks
// for with the GATT client, one at a time per connection, and reports their
// results back. It uses its own per-connection GATT parameters, never the
// discovery manager the HID setup uses, so it cannot block HID discovery of
// another keyboard.

#include "battery_gatt.h"

#include <string.h>

#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/crypto.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>

#include "battery_discovery.h"

LOG_MODULE_REGISTER(battery, LOG_LEVEL_INF);

namespace {

using namespace battery;

struct SpinLock {
    struct k_spinlock lock = {};
    struct Guard {
        explicit Guard(SpinLock& l) : owner(l), key(k_spin_lock(&l.lock)) {}
        ~Guard() { k_spin_unlock(&owner.lock, key); }
        SpinLock& owner;
        k_spinlock_key_t key;
    };
};

using Store = Telemetry<SpinLock>;
Store store;

// these macros don't work in C++ when used directly ("taking address of temporary array")
const struct bt_uuid_16 uuid_bas = BT_UUID_INIT_16(BT_UUID_BAS_VAL);
const struct bt_uuid_16 uuid_device_name = BT_UUID_INIT_16(BT_UUID_GAP_DEVICE_NAME_VAL);

#define BATTERY_DISCOVERY(i, _) Discovery<Store>(store, i)
Discovery<Store> links[CONFIG_BT_MAX_CONN] = { LISTIFY(CONFIG_BT_MAX_CONN, BATTERY_DISCOVERY, (, )) };

// GATT parameters must stay valid while their operation runs.
struct Gatt {
    struct bt_conn* conn;
    struct bt_gatt_discover_params discover;
    struct bt_gatt_read_params read;
    struct bt_gatt_subscribe_params subscribe[kMaxSources];
    uint8_t subscriptions;
};
Gatt gatt[CONFIG_BT_MAX_CONN];

// Serializes the sequencers: GATT callbacks, the HID-ready work, the poll
// timer and disconnection come from different threads. Recursive for its
// owner, so a GATT call that fails synchronously can report back at once.
K_MUTEX_DEFINE(links_mutex);

struct Locked {
    Locked() { k_mutex_lock(&links_mutex, K_FOREVER); }
    ~Locked() { k_mutex_unlock(&links_mutex); }
};

void run(uint8_t idx, Action action);

// The connection a callback belongs to, or -1 for a link that has gone.
int index_of(struct bt_conn* conn) {
    uint8_t idx = bt_conn_index(conn);
    return idx < CONFIG_BT_MAX_CONN && gatt[idx].conn == conn ? idx : -1;
}

uint8_t on_name(struct bt_conn* conn, uint8_t err, struct bt_gatt_read_params*, const void* data, uint16_t length) {
    int idx = index_of(conn);
    if (idx >= 0) {
        Action next;
        {
            Locked locked;
            next = links[idx].name_read(err ? nullptr : data, err ? 0 : length);
        }
        run(idx, next);
    }
    return BT_GATT_ITER_STOP;
}

uint8_t on_service(struct bt_conn* conn, const struct bt_gatt_attr* attr, struct bt_gatt_discover_params*) {
    int idx = index_of(conn);
    if (idx < 0) {
        return BT_GATT_ITER_STOP;
    }
    if (attr) {
        const auto* service = static_cast<const struct bt_gatt_service_val*>(attr->user_data);
        Locked locked;
        links[idx].service_found(attr->handle, service->end_handle);
        return BT_GATT_ITER_CONTINUE;
    }
    Action next;
    {
        Locked locked;
        next = links[idx].services_done();
    }
    run(idx, next);
    return BT_GATT_ITER_STOP;
}

uint8_t on_attribute(struct bt_conn* conn, const struct bt_gatt_attr* attr, struct bt_gatt_discover_params*) {
    int idx = index_of(conn);
    if (idx < 0) {
        return BT_GATT_ITER_STOP;
    }
    if (attr) {
        uint16_t uuid = attr->uuid->type == BT_UUID_TYPE_16 ? BT_UUID_16(attr->uuid)->val : 0;
        Locked locked;
        links[idx].attribute_found(attr->handle, uuid);
        return BT_GATT_ITER_CONTINUE;
    }
    Action next;
    {
        Locked locked;
        next = links[idx].attributes_done();
    }
    run(idx, next);
    return BT_GATT_ITER_STOP;
}

uint8_t on_read(struct bt_conn* conn, uint8_t err, struct bt_gatt_read_params* params, const void* data, uint16_t length) {
    int idx = index_of(conn);
    if (idx >= 0) {
        Action next;
        {
            Locked locked;
            next = links[idx].read_done(params->single.handle, err, data, data ? length : 0, k_uptime_get());
        }
        run(idx, next);
    }
    return BT_GATT_ITER_STOP;
}

uint8_t on_notify(struct bt_conn* conn, struct bt_gatt_subscribe_params* params, const void* data, uint16_t length) {
    if (!data) {
        return BT_GATT_ITER_STOP;  // unsubscribed, e.g. on disconnection
    }
    int idx = index_of(conn);
    if (idx >= 0) {
        Locked locked;
        links[idx].notified(params->value_handle, data, length, k_uptime_get());
    }
    return BT_GATT_ITER_CONTINUE;
}

void on_subscribed(struct bt_conn* conn, uint8_t err, struct bt_gatt_subscribe_params* params) {
    int idx = index_of(conn);
    if (idx >= 0) {
        Action next;
        {
            Locked locked;
            next = links[idx].subscribed(params->value_handle, err);
        }
        run(idx, next);
    }
}

// Starts one action. A GATT call that fails at once is reported back as the
// failure of that step, which yields the next action.
void run(uint8_t idx, Action action) {
    Gatt& g = gatt[idx];
    while (action.op != Op::NONE && g.conn) {
        int err = 0;
        switch (action.op) {
            case Op::READ_NAME:
                memset(&g.read, 0, sizeof(g.read));
                g.read.func = on_name;
                g.read.handle_count = 0;
                g.read.by_uuid.start_handle = action.start;
                g.read.by_uuid.end_handle = action.end;
                g.read.by_uuid.uuid = &uuid_device_name.uuid;
                err = bt_gatt_read(g.conn, &g.read);
                if (err) {
                    Locked locked;
                    action = links[idx].name_read(nullptr, 0);
                    continue;
                }
                break;
            case Op::DISCOVER_SERVICES:
            case Op::DISCOVER_ATTRIBUTES: {
                const bool services = action.op == Op::DISCOVER_SERVICES;
                memset(&g.discover, 0, sizeof(g.discover));
                g.discover.uuid = services ? &uuid_bas.uuid : nullptr;
                g.discover.func = services ? on_service : on_attribute;
                g.discover.start_handle = action.start;
                g.discover.end_handle = action.end;
                g.discover.type = services ? BT_GATT_DISCOVER_PRIMARY : BT_GATT_DISCOVER_ATTRIBUTE;
                err = bt_gatt_discover(g.conn, &g.discover);
                if (err) {
                    Locked locked;
                    action = services ? links[idx].services_failed() : links[idx].attributes_failed();
                    continue;
                }
                break;
            }
            case Op::READ:
                memset(&g.read, 0, sizeof(g.read));
                g.read.func = on_read;
                g.read.handle_count = 1;
                g.read.single.handle = action.handle;
                g.read.single.offset = 0;
                err = bt_gatt_read(g.conn, &g.read);
                if (err) {
                    Locked locked;
                    action = links[idx].read_done(action.handle, BT_ATT_ERR_UNLIKELY, nullptr, 0, k_uptime_get());
                    continue;
                }
                break;
            case Op::SUBSCRIBE: {
                if (g.subscriptions >= kMaxSources) {
                    err = -ENOMEM;
                } else {
                    struct bt_gatt_subscribe_params* sub = &g.subscribe[g.subscriptions];
                    memset(sub, 0, sizeof(*sub));
                    sub->notify = on_notify;
                    sub->subscribe = on_subscribed;
                    sub->value_handle = action.handle;
                    sub->ccc_handle = action.ccc;
                    sub->value = BT_GATT_CCC_NOTIFY;
                    // Removed by the stack when the link drops, bonded or not.
                    atomic_set_bit(sub->flags, BT_GATT_SUBSCRIBE_FLAG_VOLATILE);
                    err = bt_gatt_subscribe(g.conn, sub);
                    if (!err) {
                        g.subscriptions++;
                    }
                }
                if (err) {
                    Locked locked;
                    action = links[idx].subscribed(action.handle, err == -EALREADY ? 0 : BT_ATT_ERR_UNLIKELY);
                    continue;
                }
                break;
            }
            case Op::NONE:
                break;
        }
        if (err) {
            LOG_WRN("battery GATT step failed: %d", err);
        }
        return;
    }
}

void poll_work_fn(struct k_work* work);
K_WORK_DELAYABLE_DEFINE(poll_work, poll_work_fn);
const k_timeout_t POLL_TICK = K_SECONDS(60);

void poll_work_fn(struct k_work*) {
    for (uint8_t idx = 0; idx < CONFIG_BT_MAX_CONN; idx++) {
        Action next;
        {
            Locked locked;
            next = links[idx].poll(k_uptime_get());
        }
        run(idx, next);
    }
    k_work_reschedule(&poll_work, POLL_TICK);
}

}  // namespace

void battery_gatt_init() {
    uint32_t boot_id = 0;
    if (bt_rand(&boot_id, sizeof(boot_id))) {
        boot_id = k_cycle_get_32();
    }
    store.with([&](Registry& r) { r.set_boot_id(boot_id); });
    k_work_reschedule(&poll_work, POLL_TICK);
}

void battery_gatt_start(struct bt_conn* conn) {
    uint8_t idx = bt_conn_index(conn);
    if (idx >= CONFIG_BT_MAX_CONN) {
        return;
    }
    const bt_addr_le_t* addr = bt_conn_get_dst(conn);
    Action first;
    {
        Locked locked;
        if (links[idx].active()) {
            return;  // already set up for this link
        }
        if (gatt[idx].conn) {
            bt_conn_unref(gatt[idx].conn);
        }
        gatt[idx].conn = bt_conn_ref(conn);
        gatt[idx].subscriptions = 0;
        first = links[idx].start(device_id(addr->type, addr->a.val), k_uptime_get());
    }
    run(idx, first);
}

void battery_gatt_disconnected(struct bt_conn* conn) {
    uint8_t idx = bt_conn_index(conn);
    if (idx >= CONFIG_BT_MAX_CONN) {
        return;
    }
    Locked locked;
    links[idx].disconnected(k_uptime_get());
    if (gatt[idx].conn == conn) {
        bt_conn_unref(gatt[idx].conn);
        gatt[idx].conn = nullptr;
    }
}

void battery_gatt_bonds_cleared() {
    store.with([](Registry& r) { r.forget_all(); });
}

const uint8_t* battery_gatt_config_descriptor(const uint8_t* upstream, uint32_t len, uint32_t* out_len) {
    static uint8_t descriptor[128];
    size_t n = compose_descriptor(upstream, len, descriptor, sizeof(descriptor));
    if (n == 0) {
        LOG_ERR("configuration descriptor too long for battery telemetry");
        *out_len = len;
        return upstream;
    }
    *out_len = n;
    return descriptor;
}

bool battery_gatt_is_report(uint8_t report_id) {
    return report_id == kReportId;
}

void battery_gatt_set_report(const uint8_t* data, uint16_t len) {
    store.set_report(data, len, k_uptime_get());
}

int battery_gatt_get_report(uint8_t* data, uint16_t len) {
    if (len < 1) {
        return 0;
    }
    data[0] = kReportId;
    return 1 + store.get_report(data + 1, len - 1);
}
