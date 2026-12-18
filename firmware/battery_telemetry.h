// SPDX-License-Identifier: MIT
#pragma once

// Battery registry and USB telemetry protocol. Plain C++ with no Zephyr
// dependency, so the host tests compile exactly what the firmware runs. The
// Bluetooth glue (battery_gatt.cc) feeds the registry; USB feature reports on
// the configuration interface read it. Everything here is RAM only.

#include <cstddef>
#include <cstdint>
#include <cstring>

namespace battery {

// Registry bounds. Every concurrently connected device (CONFIG_BT_MAX_CONN, 8)
// always gets a slot; the rest keep recently disconnected devices as stale.
constexpr uint8_t kMaxDevices = 12;
constexpr uint8_t kMaxSources = 4;  // Battery Level characteristics per device
constexpr uint8_t kNameMax = 32;
constexpr uint8_t kLabelMax = 32;
constexpr uint8_t kUnknownLevel = 0xFF;
constexpr uint32_t kUnknownAge = 0xFFFFFFFF;
// Battery Level characteristics without notifications are read again this
// often while connected. Batteries change slowly; this keeps radio use low.
constexpr int64_t kPollIntervalMs = 15 * 60 * 1000;

// USB protocol: one vendor-defined feature report on the configuration
// interface, next to HID Remapper's own report IDs 100 and 101.
constexpr uint8_t kReportId = 102;
constexpr size_t kReportSize = 63;  // excluding the report ID byte
constexpr uint8_t kProtocolVersion = 1;  // major: incompatible changes only
constexpr uint8_t kProtocolMinor = 0;    // additive changes
constexpr size_t kHeaderSize = 10;
constexpr size_t kPayloadSize = kReportSize - kHeaderSize;

constexpr uint8_t kCommandInfo = 1;
constexpr uint8_t kCommandDevice = 2;
constexpr uint8_t kCommandSource = 3;

constexpr uint8_t kStatusOk = 0;
constexpr uint8_t kStatusNoRequest = 1;
constexpr uint8_t kStatusBadRequest = 2;
constexpr uint8_t kStatusUnsupportedVersion = 3;
constexpr uint8_t kStatusUnknownCommand = 4;
constexpr uint8_t kStatusNotFound = 5;

constexpr uint8_t kDeviceConnected = 1 << 0;
constexpr uint8_t kDeviceDiscovered = 1 << 1;

constexpr uint8_t kSourceValid = 1 << 0;
constexpr uint8_t kSourceStale = 1 << 1;
constexpr uint8_t kSourceNotifying = 1 << 2;
constexpr uint8_t kSourcePolled = 1 << 3;

enum class SourceKind : uint8_t {
    UNSPECIFIED = 0,
    CENTRAL = 1,
    PERIPHERAL = 2,
    LEFT = 3,
    RIGHT = 4,
};

// Characteristic Presentation Format description values in the Bluetooth SIG
// namespace (Assigned Numbers, GATT Namespace Descriptors).
constexpr uint8_t kSigNamespace = 0x01;
constexpr uint16_t kDescriptionMain = 0x0106;
constexpr uint16_t kDescriptionAuxiliary = 0x0108;
constexpr uint16_t kDescriptionLeft = 0x010D;
constexpr uint16_t kDescriptionRight = 0x010E;

// What the standard descriptors of one Battery Level characteristic say.
struct Metadata {
    bool has_format = false;
    uint8_t name_space = 0;
    uint16_t description = 0;
    const char* label = nullptr;  // Characteristic User Description, not terminated
    size_t label_len = 0;
};

// Stable identifier derived from the BLE identity address (32-bit FNV-1a), so
// the address itself is never exposed to the host.
inline uint32_t device_id(uint8_t type, const uint8_t addr[6]) {
    uint32_t hash = 2166136261u;
    auto mix = [&](uint8_t byte) {
        hash ^= byte;
        hash *= 16777619u;
    };
    mix(type);
    for (int i = 0; i < 6; i++) {
        mix(addr[i]);
    }
    return hash;
}

// Copies at most `max` bytes without splitting a UTF-8 sequence or keeping
// trailing NULs. Returns the number of bytes copied.
inline uint8_t copy_text(char* dst, size_t max, const char* src, size_t len) {
    while (len > 0 && src[len - 1] == '\0') {
        len--;
    }
    if (len > max) {
        len = max;
        while (len > 0 && (static_cast<uint8_t>(src[len]) & 0xC0) == 0x80) {
            len--;
        }
    }
    std::memcpy(dst, src, len);
    return static_cast<uint8_t>(len);
}

struct Source {
    uint16_t value_handle = 0;
    Metadata format;  // its label is copied below; the pointer is not kept
    uint8_t label_len = 0;
    char label[kLabelMax] = {};
    uint8_t level = kUnknownLevel;
    int64_t updated_ms = 0;
    int64_t poll_sent_ms = 0;
    bool pending = false;  // kept from before a reconnect, not read again yet
    bool found = true;     // seen by the current connection's discovery
    bool notifying = false;
    bool polled = false;
};

struct Device {
    bool used = false;
    bool connected = false;
    bool discovered = false;
    bool forget = false;  // drop on disconnect: its bond was removed
    int8_t conn = -1;
    uint32_t id = 0;
    uint8_t name_len = 0;
    char name[kNameMax] = {};
    int64_t changed_ms = 0;  // last connect or disconnect
    uint8_t source_count = 0;
    Source sources[kMaxSources];

    bool stale(const Source& s) const { return s.level != kUnknownLevel && (!connected || s.pending); }
};

// Callers serialize access (see Telemetry). Times are milliseconds of uptime.
class Registry {
public:
    // A connection with a known identity. A device seen before gets its slot
    // back, keeping its last readings (stale) until they are read again.
    // Returns the slot, or -1 when every slot holds a connected device.
    int connect(uint8_t conn, uint32_t id, int64_t now) {
        drop_connection(conn, now);
        int slot = find_id(id);
        if (slot < 0) {
            slot = free_slot();
        }
        if (slot < 0) {
            return -1;
        }
        Device& d = devices_[slot];
        if (!d.used || d.id != id) {
            d = Device{};
            d.used = true;
            d.id = id;
        }
        d.connected = true;
        d.discovered = false;
        d.conn = static_cast<int8_t>(conn);
        d.changed_ms = now;
        for (uint8_t i = 0; i < d.source_count; i++) {
            d.sources[i].pending = true;
            d.sources[i].found = false;
            d.sources[i].notifying = false;
            d.sources[i].polled = false;
        }
        changed();
        return slot;
    }

    void set_name(uint8_t conn, const char* name, size_t len) {
        Device* d = by_conn(conn);
        if (!d) {
            return;
        }
        char text[kNameMax];
        uint8_t n = copy_text(text, kNameMax, name, len);
        if (n != d->name_len || std::memcmp(text, d->name, n) != 0) {
            std::memcpy(d->name, text, n);
            d->name_len = n;
            changed();
        }
    }

    // A Battery Level characteristic. Returns its index, or -1 when the device
    // has no room left.
    int add_source(uint8_t conn, uint16_t value_handle, const Metadata& meta) {
        Device* d = by_conn(conn);
        if (!d) {
            return -1;
        }
        int index = find_source(*d, value_handle);
        if (index < 0) {
            if (d->source_count < kMaxSources) {
                index = d->source_count++;
            } else {
                for (uint8_t i = 0; i < d->source_count; i++) {
                    if (!d->sources[i].found) {
                        index = i;
                        break;
                    }
                }
            }
            if (index < 0) {
                return -1;
            }
            d->sources[index] = Source{};
            d->sources[index].value_handle = value_handle;
        }
        Source& s = d->sources[index];
        char label[kLabelMax];
        uint8_t label_len = copy_text(label, kLabelMax, meta.label ? meta.label : "", meta.label ? meta.label_len : 0);
        if (s.pending && (s.format.has_format != meta.has_format ||
                          s.format.name_space != meta.name_space ||
                          s.format.description != meta.description ||
                          s.label_len != label_len ||
                          std::memcmp(s.label, label, label_len) != 0)) {
            s.level = kUnknownLevel;
            s.updated_ms = 0;
            s.poll_sent_ms = 0;
        }
        s.found = true;
        s.format = meta;
        s.format.label = nullptr;
        s.format.label_len = 0;
        s.label_len = label_len;
        std::memcpy(s.label, label, label_len);
        changed();
        return index;
    }

    // A read or notification of a Battery Level value. Returns whether it was
    // accepted.
    bool update_level(uint8_t conn, uint16_t value_handle, const uint8_t* data, size_t len, int64_t now) {
        Source* s = source(conn, value_handle);
        if (!s || !data || len != 1 || data[0] > 100) {
            return false;
        }
        uint8_t level = data[0];
        // A repeated value only refreshes the reading's age.
        if (level != s->level || s->pending) {
            s->level = level;
            s->pending = false;
            changed();
        }
        s->updated_ms = now;
        return true;
    }

    // Whether notifications were enabled for a source. Sources without them
    // are polled.
    void subscription(uint8_t conn, uint16_t value_handle, bool notifying) {
        Source* s = source(conn, value_handle);
        if (s) {
            s->notifying = notifying;
            s->polled = !notifying;
            changed();
        }
    }

    // Value handles of the connection's polled sources due for a read.
    // `out` has room for kMaxSources. Returns how many.
    uint8_t poll_targets(uint8_t conn, int64_t now, uint16_t* out) {
        Device* d = by_conn(conn);
        uint8_t n = 0;
        for (uint8_t i = 0; d && i < d->source_count; i++) {
            const Source& s = d->sources[i];
            int64_t last = s.updated_ms > s.poll_sent_ms ? s.updated_ms : s.poll_sent_ms;
            if (s.polled && now - last >= kPollIntervalMs) {
                out[n++] = s.value_handle;
            }
        }
        return n;
    }

    void polled_now(uint8_t conn, uint16_t value_handle, int64_t now) {
        Source* s = source(conn, value_handle);
        if (s) {
            s->poll_sent_ms = now;
        }
    }

    // Discovery has found everything it will: sources of a previous
    // connection that were not found again are dropped.
    void discovery_done(uint8_t conn) {
        Device* d = by_conn(conn);
        if (!d) {
            return;
        }
        uint8_t kept = 0;
        for (uint8_t i = 0; i < d->source_count; i++) {
            if (d->sources[i].found) {
                d->sources[kept++] = d->sources[i];
            }
        }
        d->source_count = kept;
        d->discovered = true;
        changed();
    }

    void disconnect(uint8_t conn, int64_t now) { drop_connection(conn, now); }

    // All bonds were removed: forget what is not connected now, and the rest
    // as soon as it disconnects.
    void forget_all() {
        for (auto& d : devices_) {
            if (d.used && !d.connected) {
                d = Device{};
            } else if (d.used) {
                d.forget = true;
            }
        }
        changed();
    }

    void set_boot_id(uint32_t id) { boot_id_ = id; }
    uint32_t boot_id() const { return boot_id_; }
    uint32_t generation() const { return generation_; }
    const Device& slot(uint8_t i) const { return devices_[i]; }

    // Only standard metadata decides: a presentation format that says left or
    // right, "auxiliary" for a proxied battery, and "main" for the device's own
    // battery when it also proxies others. Anything else is unspecified.
    static SourceKind kind(const Device& d, uint8_t index) {
        const Source& s = d.sources[index];
        if (described_as(s, kDescriptionLeft)) {
            return SourceKind::LEFT;
        }
        if (described_as(s, kDescriptionRight)) {
            return SourceKind::RIGHT;
        }
        if (described_as(s, kDescriptionAuxiliary)) {
            return SourceKind::PERIPHERAL;
        }
        if (described_as(s, kDescriptionMain)) {
            for (uint8_t i = 0; i < d.source_count; i++) {
                if (described_as(d.sources[i], kDescriptionAuxiliary)) {
                    return SourceKind::CENTRAL;
                }
            }
        }
        return SourceKind::UNSPECIFIED;
    }

private:
    static bool described_as(const Source& s, uint16_t description) {
        return s.format.has_format && s.format.name_space == kSigNamespace && s.format.description == description;
    }

    void drop_connection(uint8_t conn, int64_t now) {
        for (auto& d : devices_) {
            if (d.used && d.connected && d.conn == conn) {
                if (d.forget) {
                    d = Device{};
                } else {
                    d.connected = false;
                    d.conn = -1;
                    d.changed_ms = now;
                    for (uint8_t i = 0; i < d.source_count; i++) {
                        d.sources[i].notifying = false;
                        d.sources[i].polled = false;
                    }
                }
                changed();
            }
        }
    }

    int find_id(uint32_t id) const {
        for (int i = 0; i < kMaxDevices; i++) {
            if (devices_[i].used && devices_[i].id == id) {
                return i;
            }
        }
        return -1;
    }

    // An unused slot, else the least recently seen disconnected device.
    int free_slot() const {
        int oldest = -1;
        for (int i = 0; i < kMaxDevices; i++) {
            const Device& d = devices_[i];
            if (!d.used) {
                return i;
            }
            if (!d.connected && (oldest < 0 || d.changed_ms < devices_[oldest].changed_ms)) {
                oldest = i;
            }
        }
        return oldest;
    }

    static int find_source(const Device& d, uint16_t value_handle) {
        for (uint8_t i = 0; i < d.source_count; i++) {
            if (d.sources[i].value_handle == value_handle) {
                return i;
            }
        }
        return -1;
    }

    Device* by_conn(uint8_t conn) {
        for (auto& d : devices_) {
            if (d.used && d.connected && d.conn == conn) {
                return &d;
            }
        }
        return nullptr;
    }

    Source* source(uint8_t conn, uint16_t value_handle) {
        Device* d = by_conn(conn);
        int i = d ? find_source(*d, value_handle) : -1;
        return i < 0 ? nullptr : &d->sources[i];
    }

    void changed() { generation_++; }

    Device devices_[kMaxDevices];
    uint32_t generation_ = 0;
    uint32_t boot_id_ = 0;
};

namespace detail {

inline void put16(uint8_t* p, uint16_t v) {
    p[0] = v & 0xFF;
    p[1] = v >> 8;
}

inline void put32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; i++) {
        p[i] = (v >> (8 * i)) & 0xFF;
    }
}

inline uint32_t seconds_since(int64_t then, int64_t now) {
    return now > then ? static_cast<uint32_t>((now - then) / 1000) : 0;
}

}  // namespace detail

// Builds the response to one host request of `len` bytes (the report without
// its ID). `out` has kReportSize bytes. See docs/telemetry-protocol.md.
inline void handle_request(const Registry& reg, const uint8_t* req, size_t len, int64_t now, uint8_t* out) {
    using namespace detail;
    std::memset(out, 0, kReportSize);
    out[0] = 'U';
    out[1] = 'D';
    out[2] = kProtocolVersion;
    put32(out + 6, reg.generation());
    uint8_t& status = out[5];
    if (len != kReportSize || req[0] != 'U' || req[1] != 'D') {
        status = kStatusBadRequest;
        return;
    }
    const uint8_t command = req[3];
    const uint8_t a0 = req[5];
    const uint8_t a1 = req[6];
    out[3] = command;
    out[4] = req[4];
    if (req[2] != kProtocolVersion) {
        status = kStatusUnsupportedVersion;
        return;
    }
    uint8_t* p = out + kHeaderSize;

    switch (command) {
        case kCommandInfo: {
            p[0] = kMaxDevices;
            p[1] = kMaxSources;
            uint16_t mask = 0;
            for (uint8_t i = 0; i < kMaxDevices; i++) {
                if (reg.slot(i).used) {
                    mask |= 1u << i;
                }
            }
            put16(p + 2, mask);
            put32(p + 4, reg.boot_id());
            p[8] = kProtocolMinor;
            status = kStatusOk;
            return;
        }
        case kCommandDevice: {
            if (a0 >= kMaxDevices || !reg.slot(a0).used) {
                status = kStatusNotFound;
                return;
            }
            const Device& d = reg.slot(a0);
            p[0] = a0;
            p[1] = (d.connected ? kDeviceConnected : 0) | (d.discovered ? kDeviceDiscovered : 0);
            put32(p + 2, d.id);
            p[6] = d.source_count;
            put32(p + 8, seconds_since(d.changed_ms, now));
            p[12] = d.name_len;
            std::memcpy(p + 13, d.name, d.name_len);
            status = kStatusOk;
            return;
        }
        case kCommandSource: {
            if (a0 >= kMaxDevices || !reg.slot(a0).used || a1 >= reg.slot(a0).source_count) {
                status = kStatusNotFound;
                return;
            }
            const Device& d = reg.slot(a0);
            const Source& s = d.sources[a1];
            const bool valid = s.level != kUnknownLevel;
            p[0] = a0;
            p[1] = a1;
            p[2] = static_cast<uint8_t>(Registry::kind(d, a1));
            p[3] = s.level;
            p[4] = (valid ? kSourceValid : 0) | (d.stale(s) ? kSourceStale : 0) |
                   (s.notifying ? kSourceNotifying : 0) | (s.polled ? kSourcePolled : 0);
            put16(p + 5, s.value_handle);
            p[7] = s.format.has_format ? s.format.name_space : 0;
            put16(p + 8, s.format.has_format ? s.format.description : 0);
            put32(p + 10, valid ? seconds_since(s.updated_ms, now) : kUnknownAge);
            p[14] = s.label_len;
            std::memcpy(p + 15, s.label, s.label_len);
            status = kStatusOk;
            return;
        }
        default:
            status = kStatusUnknownCommand;
            return;
    }
}

// The telemetry feature report, as a top-level collection of its own appended
// to HID Remapper's configuration interface descriptor. The configurator
// selects that interface by its 0xFF00/0x20 collection, which stays first and
// unchanged.
constexpr uint8_t kDescriptorCollection[] = {
    0x06, 0x00, 0xFF,        // Usage Page (Vendor Defined 0xFF00)
    0x09, 0x22,              // Usage (0x22)
    0xA1, 0x01,              // Collection (Application)
    0x09, 0x22,              //   Usage (0x22)
    0x85, kReportId,         //   Report ID (102)
    0x75, 0x08,              //   Report Size (8)
    0x95, kReportSize,       //   Report Count (63)
    0xB1, 0x02,              //   Feature (Data,Var,Abs)
    0xC0,                    // End Collection
};

// Writes the upstream descriptor followed by the telemetry collection into
// `out`. Returns the total length, or 0 when `cap` is too small.
inline size_t compose_descriptor(const uint8_t* upstream, size_t len, uint8_t* out, size_t cap) {
    if (len + sizeof(kDescriptorCollection) > cap) {
        return 0;
    }
    std::memcpy(out, upstream, len);
    std::memcpy(out + len, kDescriptorCollection, sizeof(kDescriptorCollection));
    return len + sizeof(kDescriptorCollection);
}

// The registry with its lock, and the last protocol response. The firmware
// instantiates it with a Zephyr spinlock; the host tests with std::mutex.
// `Lock::Guard` must lock in its constructor and unlock in its destructor.
// Critical sections only copy one record.
template <typename Lock>
class Telemetry {
public:
    Telemetry() { no_request(); }

    template <typename Fn>
    auto with(Fn fn) {
        typename Lock::Guard guard(lock_);
        return fn(registry_);
    }

    // SET_REPORT: answer at once, so the next GET_REPORT returns one snapshot.
    void set_report(const uint8_t* data, size_t len, int64_t now) {
        typename Lock::Guard guard(lock_);
        handle_request(registry_, data, len, now, response_);
    }

    // GET_REPORT: copies the last response into `out`. Returns its length.
    size_t get_report(uint8_t* out, size_t cap) {
        typename Lock::Guard guard(lock_);
        size_t n = cap < kReportSize ? cap : kReportSize;
        std::memcpy(out, response_, n);
        return n;
    }

private:
    void no_request() {
        std::memset(response_, 0, kReportSize);
        response_[0] = 'U';
        response_[1] = 'D';
        response_[2] = kProtocolVersion;
        response_[5] = kStatusNoRequest;
    }

    Lock lock_;
    Registry registry_;
    uint8_t response_[kReportSize];
};

}  // namespace battery
