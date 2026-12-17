// SPDX-License-Identifier: MIT
#pragma once

// Per-connection battery discovery: GATT events in, the next GATT action out,
// results in the registry. Plain C++, so the host tests drive exactly the
// sequence the firmware runs; battery_gatt.cc only executes the actions with
// Zephyr's GATT client and reports their results back.
//
// After HID-over-GATT is ready: read the GAP Device Name, find every Battery
// Service, walk each one's attributes for Battery Level characteristics and
// their descriptors, then per characteristic read its presentation format and
// user description, read the level and subscribe to notifications. Errors end
// the step they happen in; what was found so far is kept. One action is in
// flight at a time.

#include "battery_telemetry.h"

namespace battery {

constexpr uint16_t kUuidBatteryService = 0x180F;
constexpr uint16_t kUuidBatteryLevel = 0x2A19;
constexpr uint16_t kUuidDeviceName = 0x2A00;
constexpr uint16_t kUuidChrc = 0x2803;
constexpr uint16_t kUuidCud = 0x2901;
constexpr uint16_t kUuidCcc = 0x2902;
constexpr uint16_t kUuidCpf = 0x2904;

enum class Op : uint8_t {
    NONE,                 // nothing to do now
    READ_NAME,            // read by type kUuidDeviceName over [start, end]
    DISCOVER_SERVICES,    // primary services of type kUuidBatteryService over [start, end]
    DISCOVER_ATTRIBUTES,  // every attribute over [start, end]
    READ,                 // read `handle`
    SUBSCRIBE,            // enable notifications of value `handle` through `ccc`
};

struct Action {
    Op op = Op::NONE;
    uint16_t start = 0;
    uint16_t end = 0;
    uint16_t handle = 0;
    uint16_t ccc = 0;
};

// `Store` is a Telemetry<Lock>: every registry access goes through its lock.
template <typename Store>
class Discovery {
public:
    Discovery(Store& store, uint8_t conn) : store_(store), conn_(conn) {}

    // The link is encrypted and HID is set up: register the device and begin.
    Action start(uint32_t id, int64_t now) {
        s_ = State{};
        store_.with([&](Registry& r) { r.connect(conn_, id, now); });
        s_.stage = Stage::NAME;
        return Action{ Op::READ_NAME, 0x0001, 0xFFFF };
    }

    // The Device Name read finished; `data` is null when it failed.
    Action name_read(const void* data, size_t len) {
        if (s_.stage != Stage::NAME) {
            return {};
        }
        if (data && len) {
            store_.with([&](Registry& r) { r.set_name(conn_, static_cast<const char*>(data), len); });
        }
        s_.stage = Stage::SERVICES;
        return Action{ Op::DISCOVER_SERVICES, 0x0001, 0xFFFF };
    }

    void service_found(uint16_t start, uint16_t end) {
        if (s_.stage == Stage::SERVICES && s_.service_count < kMaxSources) {
            s_.services[s_.service_count++] = Range{ start, end };
        }
    }

    Action services_done() {
        if (s_.stage != Stage::SERVICES) {
            return {};
        }
        return next_service();
    }

    Action services_failed() { return services_done(); }

    // One attribute of the service being walked, by its 16-bit type (0 for a
    // 128-bit type).
    void attribute_found(uint16_t handle, uint16_t uuid) {
        if (s_.stage != Stage::ATTRIBUTES) {
            return;
        }
        Characteristic* c = s_.current >= 0 ? &s_.chars[s_.current] : nullptr;
        switch (uuid) {
            case kUuidChrc:
                s_.current = -1;  // the next characteristic begins
                break;
            case kUuidBatteryLevel:
                s_.current = -1;
                if (s_.char_count < kMaxSources) {
                    s_.chars[s_.char_count] = Characteristic{};
                    s_.chars[s_.char_count].value = handle;
                    s_.current = s_.char_count++;
                }
                break;
            case kUuidCcc:
                if (c) c->ccc = handle;
                break;
            case kUuidCpf:
                if (c) c->cpf = handle;
                break;
            case kUuidCud:
                if (c) c->cud = handle;
                break;
            default:
                break;
        }
    }

    Action attributes_done() {
        if (s_.stage != Stage::ATTRIBUTES) {
            return {};
        }
        return next_service();
    }

    Action attributes_failed() { return attributes_done(); }

    // A read finished: `err` is the ATT error (0 on success).
    Action read_done(uint16_t handle, uint8_t err, const void* data, size_t len, int64_t now = 0) {
        if (handle != s_.awaiting || (s_.stage != Stage::CHARACTERISTICS && s_.stage != Stage::POLLING)) {
            return {};
        }
        s_.awaiting = 0;
        const uint8_t* bytes = static_cast<const uint8_t*>(data);
        const bool ok = err == 0 && bytes != nullptr;
        if (s_.stage == Stage::POLLING) {
            if (ok) {
                store_.with([&](Registry& r) { r.update_level(conn_, handle, bytes, len, now); });
            }
            s_.stage = Stage::IDLE;
            return {};
        }
        switch (s_.step) {
            case Step::FORMAT:
                // format, exponent, unit (2), name space, description (2)
                if (ok && len >= 7) {
                    s_.meta.has_format = true;
                    s_.meta.name_space = bytes[4];
                    s_.meta.description = bytes[5] | (bytes[6] << 8);
                }
                s_.step = Step::LABEL;
                break;
            case Step::LABEL:
                if (ok) {
                    s_.label_len = copy_text(s_.label, kLabelMax, static_cast<const char*>(data), len);
                }
                s_.step = Step::ADD;
                break;
            case Step::LEVEL:
                if (ok) {
                    store_.with([&](Registry& r) { r.update_level(conn_, handle, bytes, len, now); });
                }
                s_.step = Step::SUBSCRIBE;
                break;
            default:
                return {};
        }
        return next_step();
    }

    // The CCC write finished: `err` is the ATT error (0 on success).
    Action subscribed(uint16_t value_handle, uint8_t err) {
        if (s_.stage != Stage::CHARACTERISTICS || s_.step != Step::SUBSCRIBED || value_handle != s_.awaiting) {
            return {};
        }
        s_.awaiting = 0;
        store_.with([&](Registry& r) { r.subscription(conn_, value_handle, err == 0); });
        s_.step = Step::NEXT;
        return next_step();
    }

    void notified(uint16_t value_handle, const void* data, size_t len, int64_t now) {
        if (s_.stage != Stage::DEAD && data) {
            store_.with([&](Registry& r) {
                r.update_level(conn_, value_handle, static_cast<const uint8_t*>(data), len, now);
            });
        }
    }

    // Reads one polled source when it is due and nothing else is in flight.
    Action poll(int64_t now) {
        if (s_.stage != Stage::IDLE) {
            return {};
        }
        uint16_t due[kMaxSources];
        uint8_t n = store_.with([&](Registry& r) {
            uint8_t count = r.poll_targets(conn_, now, due);
            if (count) {
                r.polled_now(conn_, due[0], now);
            }
            return count;
        });
        if (n == 0) {
            return {};
        }
        s_.stage = Stage::POLLING;
        s_.awaiting = due[0];
        return Action{ Op::READ, 0, 0, due[0] };
    }

    void disconnected(int64_t now) {
        if (s_.stage != Stage::NEW && s_.stage != Stage::DEAD) {
            store_.with([&](Registry& r) { r.disconnect(conn_, now); });
        }
        s_.stage = Stage::DEAD;
        s_.awaiting = 0;
    }

    // Discovery finished; only polls and notifications remain.
    bool idle() const { return s_.stage == Stage::IDLE; }
    // A link is being discovered or is set up.
    bool active() const { return s_.stage != Stage::NEW && s_.stage != Stage::DEAD; }

private:
    enum class Stage : uint8_t { NEW, NAME, SERVICES, ATTRIBUTES, CHARACTERISTICS, IDLE, POLLING, DEAD };
    enum class Step : uint8_t { FORMAT, LABEL, ADD, LEVEL, SUBSCRIBE, SUBSCRIBED, NEXT };

    struct Range {
        uint16_t start;
        uint16_t end;
    };

    struct Characteristic {
        uint16_t value = 0;
        uint16_t ccc = 0;
        uint16_t cpf = 0;
        uint16_t cud = 0;
    };

    // Walks the next service's attributes, or moves on to the
    // characteristics once all are walked or the device's sources are full.
    Action next_service() {
        while (s_.next_service < s_.service_count && s_.char_count < kMaxSources) {
            const Range s = s_.services[s_.next_service++];
            if (s.end > s.start) {
                s_.stage = Stage::ATTRIBUTES;
                s_.current = -1;
                return Action{ Op::DISCOVER_ATTRIBUTES, static_cast<uint16_t>(s.start + 1), s.end };
            }
        }
        s_.stage = Stage::CHARACTERISTICS;
        s_.next_char = 0;
        s_.step = Step::FORMAT;
        return next_step();
    }

    Action read(uint16_t handle) {
        s_.awaiting = handle;
        return Action{ Op::READ, 0, 0, handle };
    }

    // The next action for the characteristics, or the end of discovery.
    Action next_step() {
        while (s_.next_char < s_.char_count) {
            const Characteristic& c = s_.chars[s_.next_char];
            switch (s_.step) {
                case Step::FORMAT:
                    if (c.cpf) return read(c.cpf);
                    s_.step = Step::LABEL;
                    break;
                case Step::LABEL:
                    if (c.cud) return read(c.cud);
                    s_.step = Step::ADD;
                    break;
                case Step::ADD: {
                    Metadata meta = s_.meta;
                    meta.label = s_.label;
                    meta.label_len = s_.label_len;
                    store_.with([&](Registry& r) { r.add_source(conn_, c.value, meta); });
                    s_.step = Step::LEVEL;
                    break;
                }
                case Step::LEVEL:
                    return read(c.value);
                case Step::SUBSCRIBE:
                    if (c.ccc) {
                        s_.step = Step::SUBSCRIBED;
                        s_.awaiting = c.value;
                        return Action{ Op::SUBSCRIBE, 0, 0, c.value, c.ccc };
                    }
                    store_.with([&](Registry& r) { r.subscription(conn_, c.value, false); });
                    s_.step = Step::NEXT;
                    break;
                case Step::SUBSCRIBED:
                    return {};  // waiting for subscribed()
                case Step::NEXT:
                    s_.next_char++;
                    s_.step = Step::FORMAT;
                    s_.meta = Metadata{};
                    s_.label_len = 0;
                    break;
            }
        }
        store_.with([&](Registry& r) { r.discovery_done(conn_); });
        s_.stage = Stage::IDLE;
        return {};
    }

    Store& store_;
    const uint8_t conn_;

    // Everything one connection's discovery knows; reset by start().
    struct State {
        Stage stage = Stage::NEW;
        Range services[kMaxSources] = {};
        uint8_t service_count = 0;
        uint8_t next_service = 0;
        Characteristic chars[kMaxSources] = {};
        uint8_t char_count = 0;
        int8_t current = -1;
        uint8_t next_char = 0;
        Step step = Step::FORMAT;
        uint16_t awaiting = 0;
        Metadata meta;
        char label[kLabelMax] = {};
        uint8_t label_len = 0;
    } s_;
};

}  // namespace battery
