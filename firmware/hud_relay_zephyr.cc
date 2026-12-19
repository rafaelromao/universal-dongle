// SPDX-License-Identifier: MIT
#include "hud_relay.h"
#include "hud_relay_zephyr.h"

#include <string.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/device.h>
#include <zephyr/drivers/uart.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

namespace {
const device* const port = DEVICE_DT_GET(DT_NODELABEL(hud_cdc));
const bt_uuid_128 service = BT_UUID_INIT_128(
    BT_UUID_128_ENCODE(0xd1f0a7c2, 0x6b3e, 0x4f8a, 0x9c21, 0x5e7b4a0d9f31));
const bt_uuid_128 signal = BT_UUID_INIT_128(
    BT_UUID_128_ENCODE(0xd1f0a7c3, 0x6b3e, 0x4f8a, 0x9c21, 0x5e7b4a0d9f31));

struct Link {
    bt_conn* conn;
    bool ready;
    bt_gatt_discover_params discover;
    bt_gatt_subscribe_params sub;
    uint16_t end;
};
Link links[CONFIG_BT_MAX_CONN];
BUILD_ASSERT(CONFIG_BT_MAX_CONN <= 32);
K_MUTEX_DEFINE(link_mutex);
struct Lock {
    Lock() { k_mutex_lock(&link_mutex, K_FOREVER); }
    ~Lock() { k_mutex_unlock(&link_mutex); }
};
struct Frame {
    uint8_t data[hud::kMaxFrame];
    uint8_t len;
};
K_MSGQ_DEFINE(frames, sizeof(Frame), 32, 4);
hud::Source source;
uint32_t eligible;
uint32_t reset_epoch;
bool dtr;
bool live;
atomic_t usb_available;
atomic_t usb_epoch;

Link* link(bt_conn* conn) {
    auto& entry = links[bt_conn_index(conn)];
    return entry.conn == conn ? &entry : nullptr;
}

void reset_stream() {
    k_msgq_purge(&frames);
    live = false;
    ++reset_epoch;
}

void update_peer(unsigned idx, bool active) {
    const auto updated = active ? eligible | BIT(idx) : eligible & ~BIT(idx);
    if (updated != eligible) {
        eligible = updated;
        source.update(eligible, k_uptime_get());
        reset_stream();
    }
}

uint8_t notify(bt_conn* conn, bt_gatt_subscribe_params*, const void* data, uint16_t len) {
    if (!conn) {
        return BT_GATT_ITER_STOP;
    }
    Lock lock;
    auto* l = link(conn);
    if (!l) {
        return BT_GATT_ITER_STOP;
    }
    const auto idx = bt_conn_index(conn);
    if (!data) {
        l->ready = false;
        // Discovery identified this source. Retain its eligibility until
        // disconnect, since a still-connected source cannot be disambiguated.
        reset_stream();
        return BT_GATT_ITER_STOP;
    }
    if (!l->ready) {
        return BT_GATT_ITER_CONTINUE;
    }
    auto bytes = static_cast<const uint8_t*>(data);
    if (!dtr || !source.accept(idx, bytes, len, k_uptime_get()) || (!live && bytes[3] != 1)) {
        return BT_GATT_ITER_CONTINUE;
    }
    Frame frame{};
    frame.len = len;
    memcpy(frame.data, bytes, len);
    if (k_msgq_put(&frames, &frame, K_NO_WAIT)) {
        reset_stream();
    } else {
        live = true;
    }
    return BT_GATT_ITER_CONTINUE;
}

void subscribed_cb(bt_conn* conn, uint8_t err, bt_gatt_subscribe_params*) {
    Lock lock;
    if (conn) {
        if (auto* l = link(conn)) {
            l->ready = !err;
        }
    }
}

uint8_t discover_cb(bt_conn* conn, const bt_gatt_attr* attr, bt_gatt_discover_params* params) {
    Lock lock;
    Link* l = link(conn);
    if (!l || !attr) {
        return BT_GATT_ITER_STOP;
    }
    const auto next = attr->handle + 1U;
    switch (params->type) {
    case BT_GATT_DISCOVER_PRIMARY:
        l->end = static_cast<const bt_gatt_service_val*>(attr->user_data)->end_handle;
        update_peer(bt_conn_index(conn), true);
        if (next > l->end) {
            return BT_GATT_ITER_STOP;
        }
        params->uuid = &signal.uuid;
        params->type = BT_GATT_DISCOVER_CHARACTERISTIC;
        break;
    case BT_GATT_DISCOVER_CHARACTERISTIC: {
        const auto* chrc = static_cast<const bt_gatt_chrc*>(attr->user_data);
        if (!(chrc->properties & BT_GATT_CHRC_NOTIFY) || chrc->value_handle >= l->end) {
            return BT_GATT_ITER_STOP;
        }
        l->sub.value_handle = chrc->value_handle;
        params->uuid = nullptr;
        params->type = BT_GATT_DISCOVER_ATTRIBUTE;
        break;
    }
    case BT_GATT_DISCOVER_ATTRIBUTE:
        // The CCC must belong to our characteristic. Do not search past
        // another characteristic declaration in an extended service.
        if (!bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CHRC)) {
            return BT_GATT_ITER_STOP;
        }
        if (bt_uuid_cmp(attr->uuid, BT_UUID_GATT_CCC)) {
            return BT_GATT_ITER_CONTINUE;
        }
        l->sub.ccc_handle = attr->handle;
        l->sub.notify = notify;
        l->sub.subscribe = subscribed_cb;
        l->sub.value = BT_GATT_CCC_NOTIFY;
        l->sub.min_security = BT_SECURITY_L2;
        atomic_set_bit(l->sub.flags, BT_GATT_SUBSCRIBE_FLAG_VOLATILE);
        bt_gatt_subscribe(conn, &l->sub);
        return BT_GATT_ITER_STOP;
    default:
        return BT_GATT_ITER_STOP;
    }
    params->start_handle = params->type == BT_GATT_DISCOVER_ATTRIBUTE ? l->sub.value_handle + 1 : next;
    params->end_handle = l->end;
    bt_gatt_discover(conn, params);
    return BT_GATT_ITER_STOP;
}

// CDC transmission runs on a dedicated preemptible thread, not the BLE RX,
// USB, or remapping work queues. The fixed queue never blocks a producer.
struct TxState {
    k_spinlock lock;
    Frame frame;
    unsigned offset;
    bool active;
} tx{};
K_SEM_DEFINE(tx_done, 0, 1);

void tx_irq(const device* dev, void*) {
    uart_irq_update(dev);
    if (!uart_irq_tx_ready(dev)) {
        return;
    }
    auto key = k_spin_lock(&tx.lock);
    if (tx.active) {
        int written = uart_fifo_fill(dev, tx.frame.data + tx.offset, tx.frame.len - tx.offset);
        if (written > 0) {
            tx.offset += written;
        }
        if (tx.offset == tx.frame.len) {
            tx.active = false;
            k_sem_give(&tx_done);
        }
    }
    if (!tx.active) {
        uart_irq_tx_disable(dev);
    }
    k_spin_unlock(&tx.lock, key);
}

bool write(Frame const& f) {
    k_sem_reset(&tx_done);
    auto key = k_spin_lock(&tx.lock);
    tx.frame = f;
    tx.offset = 0;
    tx.active = true;
    uart_irq_tx_enable(port);
    k_spin_unlock(&tx.lock, key);
    if (!k_sem_take(&tx_done, K_MSEC(250))) {
        return true;
    }
    key = k_spin_lock(&tx.lock);
    const bool completed = tx.offset == f.len;
    tx.active = false;
    uart_irq_tx_disable(port);
    k_spin_unlock(&tx.lock, key);
    return completed;
}

void stream(void*, void*, void*) {
    bool held[256]{};
    uint32_t observed = 0;
    bool touched = false;
    atomic_val_t observed_usb = 0;
    while (true) {
        uint32_t ready = 0;
        if (atomic_get(&usb_available)) {
            uart_line_ctrl_get(port, UART_LINE_CTRL_DTR, &ready);
        }
        const auto usb = atomic_get(&usb_epoch);
        Frame f;
        bool pending, reset;
        {
            Lock lock;
            if (static_cast<bool>(ready) != dtr || usb != observed_usb ||
                (live && source.expired(k_uptime_get()))) {
                dtr = ready;
                observed_usb = usb;
                reset_stream();
            }
            reset = observed != reset_epoch;
            observed = reset_epoch;
            pending = dtr && !reset && k_msgq_get(&frames, &f, K_NO_WAIT) == 0;
        }
        bool flushed = true;
        if (reset && ready && touched) {
            for (unsigned p = 0; p < 256; ++p) {
                if (held[p]) {
                    Frame release{{0xa5, 0x5a, 1, 2, 2, uint8_t(p), 0, 0}, 8};
                    release.data[7] = hud::crc8(release.data + 2, 5);
                    if (!write(release)) {
                        flushed = false;
                        break;
                    }
                    held[p] = false;
                }
            }
            Frame base{{0xa5, 0x5a, 1, 1, 4, 0, 0, 0, 0, 0}, 10};
            base.data[9] = hud::crc8(base.data + 2, 7);
            flushed = flushed && write(base);
        }
        if (reset && !flushed) {
            Lock lock;
            reset_stream();
            continue;
        }
        if (reset && ready) {
            memset(held, 0, sizeof(held));
            touched = false;
        }
        if (pending) {
            const bool sent = write(f);
            touched = true;
            if (f.data[3] == 2 && (sent || f.data[6])) {
                held[f.data[5]] = f.data[6];
            }
            if (!sent) {
                Lock lock;
                reset_stream();
            }
        } else {
            k_sleep(K_MSEC(5));
        }
    }
}
K_THREAD_STACK_DEFINE(stack, 1536);
k_thread thread;
}  // namespace

void hud_relay_init() {
    if (device_is_ready(port) && !uart_irq_callback_user_data_set(port, tx_irq, nullptr)) {
        k_thread_create(&thread, stack, K_THREAD_STACK_SIZEOF(stack), stream, nullptr, nullptr,
                        nullptr, K_PRIO_PREEMPT(10), 0, K_NO_WAIT);
    }
}

void hud_relay_start(bt_conn* conn) {
    auto& l = links[bt_conn_index(conn)];
    {
        Lock lock;
        if (l.conn || bt_conn_get_security(conn) < BT_SECURITY_L2) {
            return;
        }
        memset(&l.discover, 0, sizeof(l.discover));
        memset(&l.sub, 0, sizeof(l.sub));
        l.ready = false;
        l.conn = conn;
        l.end = BT_ATT_LAST_ATTRIBUTE_HANDLE;
        l.discover.uuid = &service.uuid;
        l.discover.func = discover_cb;
        l.discover.start_handle = BT_ATT_FIRST_ATTRIBUTE_HANDLE;
        l.discover.end_handle = l.end;
        l.discover.type = BT_GATT_DISCOVER_PRIMARY;
        bt_conn_ref(conn);
    }
    // Queue allocation may wait when called from outside the Bluetooth RX
    // thread. Do not hold the link lock while it does, or a callback cannot
    // complete the earlier operation which would free that queue entry.
    bt_gatt_discover(conn, &l.discover);
    bt_conn_unref(conn);
}

void hud_relay_disconnect(bt_conn* conn) {
    Lock lock;
    if (auto* l = link(conn)) {
        update_peer(bt_conn_index(conn), false);
        // Keep the volatile parameters intact until Zephyr frees and
        // reuses this connection index.
        l->conn = nullptr;
    }
}

void hud_relay_usb(bool available) {
    atomic_set(&usb_available, available);
    atomic_inc(&usb_epoch);
}
