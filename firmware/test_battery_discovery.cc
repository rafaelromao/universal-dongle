// Host tests for the per-connection battery discovery sequencer: GATT events
// in, the next GATT action out, results in the registry.
#include "battery_discovery.h"

#include <cassert>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

using namespace battery;

namespace {

struct StdLock {
    std::mutex mutex;
    struct Guard {
        explicit Guard(StdLock& lock) : guard(lock.mutex) {}
        std::lock_guard<std::mutex> guard;
    };
};

using Store = Telemetry<StdLock>;

struct Attr {
    uint16_t handle;
    uint16_t uuid;
};

const uint8_t kCpfMain[7] = { 0x04, 0x00, 0xAD, 0x27, 0x01, 0x06, 0x01 };
const uint8_t kCpfAux[7] = { 0x04, 0x00, 0xAD, 0x27, 0x01, 0x08, 0x01 };

void expect(const Action& a, Op op, uint16_t handle = 0) {
    assert(a.op == op);
    if (handle) {
        assert(a.handle == handle);
    }
}

Device device(Store& store, uint8_t slot) {
    return store.with([&](Registry& r) { return r.slot(slot); });
}

std::string label(const Source& s) { return std::string(s.label, s.label_len); }

Action walk(Discovery<Store>& d, const std::vector<Attr>& attrs) {
    for (const Attr& a : attrs) {
        d.attribute_found(a.handle, a.uuid);
    }
    return d.attributes_done();
}

// A ZMK split central: its own Battery Service ("main") and the proxy service
// with one level per peripheral, each with CCC, presentation format and user
// description.
void split_keyboard() {
    Store store;
    Discovery<Store> d(store, 2);
    Action a = d.start(0xABCD, 1000);
    expect(a, Op::READ_NAME);
    assert(a.start == 0x0001 && a.end == 0xFFFF);

    a = d.name_read("Example Split", 13);
    expect(a, Op::DISCOVER_SERVICES);
    assert(a.start == 0x0001 && a.end == 0xFFFF);
    d.service_found(0x0010, 0x0014);
    d.service_found(0x0030, 0x003A);
    a = d.services_done();
    expect(a, Op::DISCOVER_ATTRIBUTES);
    assert(a.start == 0x0011 && a.end == 0x0014);

    a = walk(d, { { 0x11, kUuidChrc }, { 0x12, kUuidBatteryLevel }, { 0x13, kUuidCcc }, { 0x14, kUuidCpf } });
    expect(a, Op::DISCOVER_ATTRIBUTES);
    assert(a.start == 0x0031 && a.end == 0x003A);
    a = walk(d, { { 0x31, kUuidChrc }, { 0x32, kUuidBatteryLevel }, { 0x33, kUuidCcc }, { 0x34, kUuidCpf },
                  { 0x35, kUuidCud }, { 0x36, kUuidChrc }, { 0x37, kUuidBatteryLevel }, { 0x38, kUuidCcc },
                  { 0x39, kUuidCpf }, { 0x3A, kUuidCud } });

    // Source 1: format, level, subscription.
    expect(a, Op::READ, 0x14);
    a = d.read_done(0x14, 0, kCpfMain, sizeof(kCpfMain));
    expect(a, Op::READ, 0x12);
    const uint8_t ninety = 90;
    a = d.read_done(0x12, 0, &ninety, 1);
    expect(a, Op::SUBSCRIBE, 0x12);
    assert(a.ccc == 0x13);
    a = d.subscribed(0x12, 0);

    // Source 2 also has a user description.
    expect(a, Op::READ, 0x34);
    a = d.read_done(0x34, 0, kCpfAux, sizeof(kCpfAux));
    expect(a, Op::READ, 0x35);
    a = d.read_done(0x35, 0, "Peripheral 0", 12);
    expect(a, Op::READ, 0x32);
    const uint8_t seventy = 70;
    a = d.read_done(0x32, 0, &seventy, 1);
    expect(a, Op::SUBSCRIBE, 0x32);
    a = d.subscribed(0x32, 0);

    expect(a, Op::READ, 0x39);
    a = d.read_done(0x39, 0, kCpfAux, sizeof(kCpfAux));
    expect(a, Op::READ, 0x3A);
    a = d.read_done(0x3A, 0, "Peripheral 1", 12);
    expect(a, Op::READ, 0x37);
    const uint8_t zero = 0;
    a = d.read_done(0x37, 0, &zero, 1);  // the peer reports 0%; validity cannot be inferred
    expect(a, Op::SUBSCRIBE, 0x37);
    a = d.subscribed(0x37, 0);
    expect(a, Op::NONE);
    assert(d.idle());

    Device dev = device(store, 0);
    assert(dev.connected && dev.discovered && dev.id == 0xABCD);
    assert(std::string(dev.name, dev.name_len) == "Example Split");
    assert(dev.source_count == 3);
    assert(Registry::kind(dev, 0) == SourceKind::CENTRAL && dev.sources[0].level == 90);
    assert(Registry::kind(dev, 1) == SourceKind::PERIPHERAL && label(dev.sources[1]) == "Peripheral 0");
    assert(dev.sources[1].level == 70 && dev.sources[1].notifying);
    assert(dev.sources[2].level == 0);

    // Notifications keep the registry current.
    const uint8_t sixty_nine = 69;
    d.notified(0x32, &sixty_nine, 1, 5000);
    assert(device(store, 0).sources[1].level == 69);
    d.notified(0x99, &sixty_nine, 1, 5000);  // not ours: ignored
}

void device_without_battery_service() {
    Store store;
    Discovery<Store> d(store, 0);
    d.start(1, 0);
    // The name read fails: the device is listed without a name.
    expect(d.name_read(nullptr, 0), Op::DISCOVER_SERVICES);
    expect(d.services_done(), Op::NONE);
    assert(d.idle());
    Device dev = device(store, 0);
    assert(dev.connected && dev.discovered && dev.source_count == 0 && dev.name_len == 0);
}

void errors_end_steps_without_losing_what_was_found() {
    Store store;
    Discovery<Store> d(store, 1);
    d.start(1, 0);
    d.name_read("Kbd", 3);
    d.service_found(0x20, 0x26);
    expect(d.services_done(), Op::DISCOVER_ATTRIBUTES);
    // A Battery Level without notifications and with a CPF that fails to read,
    // then one whose level read fails.
    Action a = walk(d, { { 0x21, kUuidChrc }, { 0x22, kUuidBatteryLevel }, { 0x23, kUuidCpf },
                         { 0x24, kUuidChrc }, { 0x25, kUuidBatteryLevel }, { 0x26, kUuidCcc } });
    expect(a, Op::READ, 0x23);
    a = d.read_done(0x23, 0x0E, nullptr, 0);  // ATT error
    expect(a, Op::READ, 0x22);
    const uint8_t fifty = 50;
    a = d.read_done(0x22, 0, &fifty, 1);
    // No CCC: nothing to subscribe, so it is polled.
    expect(a, Op::READ, 0x25);
    a = d.read_done(0x25, 0x02, nullptr, 0);
    expect(a, Op::SUBSCRIBE, 0x25);
    a = d.subscribed(0x25, 0x03);  // subscription refused: polled too
    expect(a, Op::NONE);
    Device dev = device(store, 0);
    assert(dev.source_count == 2);
    assert(!dev.sources[0].format.has_format && dev.sources[0].level == 50 && dev.sources[0].polled);
    assert(dev.sources[1].level == kUnknownLevel && dev.sources[1].polled && !dev.sources[1].notifying);

    // A failed service discovery ends discovery with what is known.
    Store other;
    Discovery<Store> e(other, 1);
    e.start(2, 0);
    e.name_read("X", 1);
    e.service_found(0x20, 0x26);
    expect(e.services_failed(), Op::DISCOVER_ATTRIBUTES);  // the one found is still walked
    expect(e.attributes_failed(), Op::NONE);
    assert(device(other, 0).discovered && device(other, 0).source_count == 0);
}

void disconnect_mid_discovery() {
    Store store;
    Discovery<Store> d(store, 3);
    d.start(1, 0);
    d.name_read("Kbd", 3);
    d.service_found(0x20, 0x24);
    d.services_done();
    Action a = walk(d, { { 0x21, kUuidChrc }, { 0x22, kUuidBatteryLevel }, { 0x23, kUuidCcc }, { 0x24, kUuidCpf } });
    expect(a, Op::READ, 0x24);
    d.read_done(0x24, 0, kCpfMain, sizeof(kCpfMain));
    d.disconnected(2000);
    // Late callbacks for the dead link issue nothing and change nothing.
    const uint8_t level = 10;
    expect(d.read_done(0x22, 0, &level, 1), Op::NONE);
    expect(d.subscribed(0x22, 0), Op::NONE);
    expect(d.poll(10 * kPollIntervalMs), Op::NONE);
    d.notified(0x22, &level, 1, 3000);
    Device dev = device(store, 0);
    assert(!dev.connected);
    assert(dev.source_count == 1 && dev.sources[0].level == kUnknownLevel);
    // Reconnecting starts over cleanly.
    expect(d.start(1, 5000), Op::READ_NAME);
    assert(device(store, 0).connected);
}

void bounded_services_and_sources() {
    Store store;
    Discovery<Store> d(store, 0);
    d.start(1, 0);
    d.name_read("Many", 4);
    // More Battery Services than a device may keep sources: the first ones
    // are walked, the first service with three levels and the next with two.
    for (uint16_t i = 0; i < kMaxSources + 2; i++) {
        d.service_found(0x100 + 0x10 * i, 0x100 + 0x10 * i + 6);
    }
    Action a = d.services_done();
    int walked = 0;
    while (a.op == Op::DISCOVER_ATTRIBUTES) {
        walked++;
        uint16_t s = a.start;
        a = walk(d, { { s, kUuidChrc }, { uint16_t(s + 1), kUuidBatteryLevel },
                      { uint16_t(s + 2), kUuidChrc }, { uint16_t(s + 3), kUuidBatteryLevel },
                      { uint16_t(s + 4), kUuidChrc }, { uint16_t(s + 5), kUuidBatteryLevel } });
    }
    // Walking stops once the device's sources are full.
    assert(walked == 2);
    int reads = 0;
    while (a.op == Op::READ || a.op == Op::SUBSCRIBE) {
        if (a.op == Op::READ) {
            reads++;
            const uint8_t level = 33;
            a = d.read_done(a.handle, 0, &level, 1);
        } else {
            a = d.subscribed(a.handle, 0);
        }
    }
    expect(a, Op::NONE);
    assert(reads == kMaxSources);
    assert(device(store, 0).source_count == kMaxSources);
}

void polls_sources_without_notifications() {
    Store store;
    Discovery<Store> d(store, 0);
    d.start(1, 0);
    d.name_read("Poll", 4);
    d.service_found(0x20, 0x22);
    d.services_done();
    Action a = walk(d, { { 0x21, kUuidChrc }, { 0x22, kUuidBatteryLevel } });
    // During discovery a poll does not interleave.
    expect(d.poll(kPollIntervalMs * 2), Op::NONE);
    const uint8_t level = 77;
    expect(a, Op::READ, 0x22);
    expect(d.read_done(0x22, 0, &level, 1, 1000), Op::NONE);
    assert(device(store, 0).sources[0].polled);

    expect(d.poll(1000 + kPollIntervalMs - 1), Op::NONE);
    a = d.poll(1000 + kPollIntervalMs);
    expect(a, Op::READ, 0x22);
    // Only one read in flight.
    expect(d.poll(1000 + kPollIntervalMs + 5), Op::NONE);
    const uint8_t lower = 76;
    expect(d.read_done(0x22, 0, &lower, 1, 1000 + kPollIntervalMs + 10), Op::NONE);
    assert(device(store, 0).sources[0].level == 76);
    // A failed poll is retried on the next interval, not at once.
    a = d.poll(1000 + 2 * kPollIntervalMs + 10);
    expect(a, Op::READ, 0x22);
    expect(d.read_done(0x22, 0x0E, nullptr, 0, 1000 + 2 * kPollIntervalMs + 20), Op::NONE);
    expect(d.poll(1000 + 2 * kPollIntervalMs + 30), Op::NONE);
}

}  // namespace

int main() {
    split_keyboard();
    device_without_battery_service();
    errors_end_steps_without_losing_what_was_found();
    disconnect_mid_discovery();
    bounded_services_and_sources();
    polls_sources_without_notifications();
}
