// Host tests for the battery registry and its USB telemetry protocol, compiled
// from the same header the firmware uses.
#include "battery_telemetry.h"

#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>

using namespace battery;

namespace {

struct StdLock {
    std::mutex mutex;
    struct Guard {
        explicit Guard(StdLock& lock) : guard(lock.mutex) {}
        std::lock_guard<std::mutex> guard;
    };
};

using Report = std::array<uint8_t, kReportSize>;
using Dongle = Telemetry<StdLock>;

uint8_t sequence = 0;

Report ask(Dongle& dongle, uint8_t command, uint8_t a0 = 0, uint8_t a1 = 0, int64_t now = 0) {
    Report request{};
    request[0] = 'U';
    request[1] = 'D';
    request[2] = kProtocolVersion;
    request[3] = command;
    request[4] = ++sequence;
    request[5] = a0;
    request[6] = a1;
    dongle.set_report(request.data(), request.size(), now);
    Report response{};
    assert(dongle.get_report(response.data(), response.size()) == kReportSize);
    assert(response[0] == 'U' && response[1] == 'D');
    assert(response[2] == kProtocolVersion);
    assert(response[3] == command);
    assert(response[4] == sequence);
    return response;
}

uint8_t status(const Report& r) { return r[5]; }
uint32_t u32(const uint8_t* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24); }
uint16_t u16(const uint8_t* p) { return p[0] | (p[1] << 8); }
uint32_t generation(const Report& r) { return u32(&r[6]); }
const uint8_t* payload(const Report& r) { return &r[kHeaderSize]; }

const uint8_t kAddrA[7] = { 1, 0x11, 0x22, 0x33, 0x44, 0x55, 0xC6 };

void tracer_bullet() {
    Dongle dongle;
    dongle.with([](Registry& r) {
        int slot = r.connect(3, device_id(kAddrA[0], kAddrA + 1), 1000);
        assert(slot == 0);
        r.set_name(3, "Prisma", 6);
        assert(r.add_source(3, 0x0010, Metadata{}) == 0);
    });

    Report info = ask(dongle, kCommandInfo, 0, 0, 2000);
    assert(status(info) == kStatusOk);
    assert(payload(info)[0] == kMaxDevices);
    assert(payload(info)[1] == kMaxSources);
    assert(u16(payload(info) + 2) == 0x0001);  // slot 0 in use

    Report device = ask(dongle, kCommandDevice, 0, 0, 2000);
    assert(status(device) == kStatusOk);
    const uint8_t* d = payload(device);
    assert(d[0] == 0);
    assert(d[1] & kDeviceConnected);
    assert(u32(d + 2) == device_id(kAddrA[0], kAddrA + 1));
    assert(d[6] == 1);  // one source
    assert(d[12] == 6 && std::memcmp(d + 13, "Prisma", 6) == 0);

    // Before any reading the level is unknown, never zero.
    Report source = ask(dongle, kCommandSource, 0, 0, 2000);
    assert(status(source) == kStatusOk);
    assert(payload(source)[3] == kUnknownLevel);
    assert(!(payload(source)[4] & kSourceValid));

    const uint8_t level = 87;
    dongle.with([&](Registry& r) { assert(r.update_level(3, 0x0010, &level, 1, 5000)); });
    source = ask(dongle, kCommandSource, 0, 0, 7000);
    const uint8_t* s = payload(source);
    assert(s[0] == 0 && s[1] == 0);
    assert(s[2] == uint8_t(SourceKind::UNSPECIFIED));
    assert(s[3] == 87);
    assert(s[4] & kSourceValid);
    assert(!(s[4] & kSourceStale));
    assert(u16(s + 5) == 0x0010);
    assert(u32(s + 10) == 2);  // seconds since the reading
    assert(generation(source) != generation(info));
}

Metadata format(uint16_t description, const char* label = nullptr) {
    Metadata m;
    m.has_format = true;
    m.name_space = kSigNamespace;
    m.description = description;
    m.label = label;
    m.label_len = label ? std::strlen(label) : 0;
    return m;
}

Report source_report(Dongle& dongle, uint8_t slot, uint8_t index) {
    Report r = ask(dongle, kCommandSource, slot, index);
    assert(status(r) == kStatusOk);
    return r;
}

SourceKind kind_of(Dongle& dongle, uint8_t slot, uint8_t index) {
    return SourceKind(payload(source_report(dongle, slot, index))[2]);
}

std::string label_of(Dongle& dongle, uint8_t slot, uint8_t index) {
    Report r = source_report(dongle, slot, index);
    return std::string(reinterpret_cast<const char*>(payload(r) + 15), payload(r)[14]);
}

void source_identification() {
    Dongle dongle;
    const uint8_t zero = 0, seventy = 70;
    dongle.with([&](Registry& r) {
        // A ZMK split central: its own Battery Service ("main") and the proxy
        // service with one "auxiliary" level per peripheral.
        r.connect(0, 1, 0);
        assert(r.add_source(0, 0x20, format(kDescriptionMain)) == 0);
        assert(r.add_source(0, 0x30, format(kDescriptionAuxiliary, "Peripheral 0")) == 1);
        assert(r.add_source(0, 0x34, format(kDescriptionAuxiliary, "Peripheral 1")) == 2);
        // A device that states its sides.
        r.connect(1, 2, 0);
        r.add_source(1, 0x40, format(kDescriptionLeft));
        r.add_source(1, 0x44, format(kDescriptionRight));
        // A standalone keyboard, and a device without any presentation format.
        r.connect(2, 3, 0);
        r.add_source(2, 0x50, format(kDescriptionMain));
        r.connect(3, 4, 0);
        r.add_source(3, 0x60, Metadata{});
        Metadata other = format(kDescriptionLeft, "Other namespace");
        other.name_space = 0x02;
        r.add_source(3, 0x64, other);

        // Zero is a valid standard Battery Level, even for an auxiliary source.
        assert(r.update_level(0, 0x30, &zero, 1, 0));
        assert(r.update_level(0, 0x34, &seventy, 1, 0));
        // A genuine zero from a device's own battery is a reading.
        assert(r.update_level(2, 0x50, &zero, 1, 0));
    });

    assert(kind_of(dongle, 0, 0) == SourceKind::CENTRAL);
    assert(kind_of(dongle, 0, 1) == SourceKind::PERIPHERAL);
    assert(kind_of(dongle, 0, 2) == SourceKind::PERIPHERAL);
    assert(label_of(dongle, 0, 0).empty());
    assert(label_of(dongle, 0, 1) == "Peripheral 0");
    assert(kind_of(dongle, 1, 0) == SourceKind::LEFT);
    assert(kind_of(dongle, 1, 1) == SourceKind::RIGHT);
    assert(kind_of(dongle, 2, 0) == SourceKind::UNSPECIFIED);
    assert(kind_of(dongle, 3, 0) == SourceKind::UNSPECIFIED);
    assert(kind_of(dongle, 3, 1) == SourceKind::UNSPECIFIED);
    assert(label_of(dongle, 3, 1) == "Other namespace");

    Report r = source_report(dongle, 0, 1);
    assert(payload(r)[3] == 0 && (payload(r)[4] & kSourceValid));
    r = source_report(dongle, 0, 2);
    assert(payload(r)[3] == 70 && (payload(r)[4] & kSourceValid));
    assert(payload(r)[7] == kSigNamespace && u16(payload(r) + 8) == kDescriptionAuxiliary);
    r = source_report(dongle, 2, 0);
    assert(payload(r)[3] == 0 && (payload(r)[4] & kSourceValid));
}

void several_services_up_to_the_cap() {
    Dongle dongle;
    const uint8_t level = 40;
    dongle.with([&](Registry& r) {
        r.connect(5, 9, 0);
        for (uint16_t i = 0; i < kMaxSources; i++) {
            assert(r.add_source(5, 0x100 + i, Metadata{}) == i);
        }
        uint32_t before = r.generation();
        assert(r.add_source(5, 0x200, Metadata{}) == -1);
        assert(r.generation() == before);
        // The same characteristic discovered twice is one source.
        assert(r.add_source(5, 0x101, Metadata{}) == 1);
        assert(!r.update_level(5, 0x200, &level, 1, 0));
        assert(r.update_level(5, 0x100 + kMaxSources - 1, &level, 1, 0));
    });
    Report device = ask(dongle, kCommandDevice, 0);
    assert(payload(device)[6] == kMaxSources);
    assert(payload(source_report(dongle, 0, kMaxSources - 1))[3] == 40);
    assert(payload(source_report(dongle, 0, 0))[3] == kUnknownLevel);
}

void readings_over_time() {
    Dongle dongle;
    const uint8_t fifty = 50, forty_nine = 49, too_high = 101, max = 255;
    uint32_t after_first = 0;
    dongle.with([&](Registry& r) {
        r.connect(0, 1, 0);
        r.add_source(0, 0x20, Metadata{});
        assert(r.update_level(0, 0x20, &fifty, 1, 1000));
        after_first = r.generation();

        // A repeated value refreshes the reading's age but is not a change.
        assert(r.update_level(0, 0x20, &fifty, 1, 61'000));
        assert(r.generation() == after_first);

        // Malformed values are ignored and keep the previous reading.
        assert(!r.update_level(0, 0x20, &too_high, 1, 62'000));
        assert(!r.update_level(0, 0x20, &max, 1, 62'000));
        assert(!r.update_level(0, 0x20, &fifty, 0, 62'000));
        assert(r.generation() == after_first);
    });
    Report r = source_report(dongle, 0, 0);
    assert(payload(r)[3] == 50);
    assert(u32(payload(r) + 10) == 0);  // asked at time 0 < reading time: never negative
    r = ask(dongle, kCommandSource, 0, 0, 71'000);
    assert(u32(payload(r) + 10) == 10);

    // A different value is a change. Extra bytes are malformed for Battery Level.
    const uint8_t longer[2] = { 48, 0xAA };
    dongle.with([&](Registry& reg) {
        assert(reg.update_level(0, 0x20, &forty_nine, 1, 72'000));
        assert(reg.generation() != after_first);
        assert(!reg.update_level(0, 0x20, longer, 2, 73'000));
    });
    assert(payload(source_report(dongle, 0, 0))[3] == 49);

    // Readings for a connection or characteristic the registry does not know
    // are dropped.
    dongle.with([&](Registry& reg) {
        assert(!reg.update_level(7, 0x20, &fifty, 1, 0));
        assert(!reg.update_level(0, 0x99, &fifty, 1, 0));
    });
}

std::string name_of(Dongle& dongle, uint8_t slot) {
    Report r = ask(dongle, kCommandDevice, slot);
    assert(status(r) == kStatusOk);
    return std::string(reinterpret_cast<const char*>(payload(r) + 13), payload(r)[12]);
}

void devices_without_battery_or_name() {
    Dongle dongle;
    dongle.with([](Registry& r) {
        r.connect(0, 1, 0);
        r.discovery_done(0);
        // 34 bytes whose cut at 32 would split the two-byte "é" (bytes 31-32).
        const char* long_name = "Keyboard with a long name, acceé!";
        assert(std::strlen(long_name) == 34);
        r.connect(1, 2, 0);
        r.set_name(1, long_name, std::strlen(long_name));
        const char padded[8] = { 'Z', 'e', 'n', 0, 0, 0, 0, 0 };
        r.connect(2, 3, 0);
        r.set_name(2, padded, sizeof(padded));
    });
    Report d = ask(dongle, kCommandDevice, 0);
    assert(payload(d)[6] == 0);
    assert(payload(d)[1] & kDeviceDiscovered);
    assert(name_of(dongle, 0).empty());
    assert(name_of(dongle, 1) == "Keyboard with a long name, acce");
    assert(name_of(dongle, 2) == "Zen");
    assert(!(payload(ask(dongle, kCommandDevice, 1))[1] & kDeviceDiscovered));
}

void disconnect_and_reconnect() {
    Dongle dongle;
    const uint8_t sixty = 60, fifty_nine = 59, thirty = 30;
    dongle.with([&](Registry& r) {
        r.connect(4, 77, 0);
        r.add_source(4, 0x20, format(kDescriptionMain));
        r.add_source(4, 0x30, format(kDescriptionAuxiliary, "Peripheral 0"));
        r.add_source(4, 0x34, format(kDescriptionAuxiliary, "Peripheral 1"));
        r.update_level(4, 0x20, &sixty, 1, 1000);
        r.update_level(4, 0x30, &thirty, 1, 1000);
        r.discovery_done(4);
        r.disconnect(4, 2000);
        // A reading after the link went away does not land anywhere.
        assert(!r.update_level(4, 0x20, &fifty_nine, 1, 2500));
    });

    // Disconnected devices keep their last levels, marked stale.
    Report d = ask(dongle, kCommandDevice, 0, 0, 5000);
    assert(!(payload(d)[1] & kDeviceConnected));
    assert(u32(payload(d) + 8) == 3);
    Report s = ask(dongle, kCommandSource, 0, 0, 5000);
    assert(payload(s)[3] == 60);
    assert((payload(s)[4] & kSourceValid) && (payload(s)[4] & kSourceStale));
    assert(payload(source_report(dongle, 0, 2))[3] == kUnknownLevel);
    assert(!(payload(source_report(dongle, 0, 2))[4] & kSourceStale));

    // The same keyboard comes back on another connection: same slot and id.
    // Old values stay (stale) until they are read again; a source the
    // keyboard no longer has is dropped once discovery ends.
    dongle.with([&](Registry& r) {
        assert(r.connect(1, 77, 9000) == 0);
        assert(r.add_source(1, 0x20, format(kDescriptionMain)) == 0);
        assert(r.add_source(1, 0x30, format(kDescriptionAuxiliary, "Peripheral 0")) == 1);
    });
    s = source_report(dongle, 0, 0);
    assert(payload(s)[3] == 60 && (payload(s)[4] & kSourceStale));
    dongle.with([&](Registry& r) {
        r.update_level(1, 0x20, &fifty_nine, 1, 9500);
        r.discovery_done(1);
    });
    d = ask(dongle, kCommandDevice, 0, 0, 10'000);
    assert(payload(d)[1] & kDeviceConnected);
    assert(payload(d)[6] == 2);
    s = source_report(dongle, 0, 0);
    assert(payload(s)[3] == 59 && !(payload(s)[4] & kSourceStale));
    s = source_report(dongle, 0, 1);
    assert(payload(s)[3] == 30 && (payload(s)[4] & kSourceStale));  // not read again yet
    assert(status(ask(dongle, kCommandSource, 0, 2)) == kStatusNotFound);
}

void capacity() {
    Dongle dongle;
    dongle.with([](Registry& r) {
        // Eight connections plus four recently disconnected keyboards.
        for (uint8_t i = 0; i < kMaxDevices; i++) {
            assert(r.connect(i % 8, 100 + i, 1000 + i) == i);
            if (i < 4 || i >= 8) {
                r.disconnect(i % 8, 2000 + i);
            }
        }
        // Devices 0-3 and 8-11 are disconnected; reconnect 0-3 elsewhere so
        // 8-11 are the only stale ones, 8 the least recently seen.
        for (uint8_t i = 0; i < 4; i++) {
            assert(r.connect(i, 100 + i, 3000) == i);
        }
        r.disconnect(5, 3500);  // device 5 is the newest disconnection
        assert(r.connect(5, 200, 4000) == 8);
        assert(r.slot(8).id == 200);
    });
    // Every slot taken by a connected device: nothing is evicted.
    Dongle full;
    full.with([](Registry& r) {
        for (uint8_t i = 0; i < kMaxDevices; i++) {
            assert(r.connect(i, 300 + i, 0) == i);
        }
        uint32_t before = r.generation();
        assert(r.connect(20, 999, 1) == -1);
        assert(r.generation() == before);
    });
    Report info = ask(full, kCommandInfo);
    assert(u16(payload(info) + 2) == (1u << kMaxDevices) - 1);
}

void clearing_bonds_forgets_devices() {
    Dongle dongle;
    dongle.with([](Registry& r) {
        r.connect(0, 1, 0);
        r.connect(1, 2, 0);
        r.disconnect(1, 10);
        r.forget_all();
    });
    // The disconnected one is gone at once; the connected one stays until its
    // link drops, which clearing the bonds causes.
    assert(u16(payload(ask(dongle, kCommandInfo)) + 2) == 0x0001);
    dongle.with([](Registry& r) { r.disconnect(0, 20); });
    assert(u16(payload(ask(dongle, kCommandInfo)) + 2) == 0);
    assert(status(ask(dongle, kCommandDevice, 0)) == kStatusNotFound);
    // A device that pairs again afterwards is kept as usual.
    dongle.with([](Registry& r) {
        r.connect(0, 1, 30);
        r.disconnect(0, 40);
    });
    assert(u16(payload(ask(dongle, kCommandInfo)) + 2) == 0x0001);
}

void boot_id_marks_a_restart() {
    Dongle first, second;
    first.with([](Registry& r) { r.set_boot_id(0x11223344); });
    second.with([](Registry& r) { r.set_boot_id(0x55667788); });
    Report a = ask(first, kCommandInfo), b = ask(second, kCommandInfo);
    assert(u32(payload(a) + 4) == 0x11223344);
    assert(u32(payload(b) + 4) == 0x55667788);
    // A fresh registry is empty: nothing survives a restart.
    assert(u16(payload(a) + 2) == 0);
}

Report raw(Dongle& dongle, const uint8_t* request, size_t len) {
    dongle.set_report(request, len, 0);
    Report response{};
    assert(dongle.get_report(response.data(), response.size()) == kReportSize);
    return response;
}

void invalid_requests() {
    Dongle dongle;
    Report r{};
    // Nothing asked yet.
    assert(dongle.get_report(r.data(), r.size()) == kReportSize);
    assert(r[0] == 'U' && r[1] == 'D' && r[2] == kProtocolVersion);
    assert(status(r) == kStatusNoRequest);
    // A short read gets what fits.
    uint8_t small[4] = {};
    assert(dongle.get_report(small, sizeof(small)) == sizeof(small));

    Report good{};
    good[0] = 'U';
    good[1] = 'D';
    good[2] = kProtocolVersion;
    good[3] = kCommandInfo;
    good[4] = 42;

    for (size_t len : { size_t(0), size_t(7), kReportSize - 1 }) {
        r = raw(dongle, good.data(), len);
        assert(status(r) == kStatusBadRequest);
        assert(r[3] == 0 && r[4] == 0);
        for (size_t i = kHeaderSize; i < kReportSize; i++) assert(r[i] == 0);
    }
    std::array<uint8_t, kReportSize + 1> longer{};
    std::memcpy(longer.data(), good.data(), kReportSize);
    assert(status(raw(dongle, longer.data(), longer.size())) == kStatusBadRequest);

    Report wrong = good;
    wrong[1] = 'X';
    assert(status(raw(dongle, wrong.data(), wrong.size())) == kStatusBadRequest);

    wrong = good;
    wrong[2] = kProtocolVersion + 1;
    r = raw(dongle, wrong.data(), wrong.size());
    assert(status(r) == kStatusUnsupportedVersion);
    assert(r[2] == kProtocolVersion && r[4] == 42);  // the host learns what we speak

    wrong = good;
    wrong[3] = 0;
    assert(status(raw(dongle, wrong.data(), wrong.size())) == kStatusUnknownCommand);
    wrong[3] = 0xFF;
    r = raw(dongle, wrong.data(), wrong.size());
    assert(status(r) == kStatusUnknownCommand && r[3] == 0xFF);

    dongle.with([](Registry& reg) {
        reg.connect(0, 1, 0);
        reg.add_source(0, 0x20, Metadata{});
    });
    assert(status(ask(dongle, kCommandDevice, 1)) == kStatusNotFound);
    assert(status(ask(dongle, kCommandDevice, kMaxDevices)) == kStatusNotFound);
    assert(status(ask(dongle, kCommandDevice, 0xFF)) == kStatusNotFound);
    assert(status(ask(dongle, kCommandSource, 0, 1)) == kStatusNotFound);
    assert(status(ask(dongle, kCommandSource, 0, kMaxSources)) == kStatusNotFound);
    assert(status(ask(dongle, kCommandSource, 0xFF, 0)) == kStatusNotFound);
    r = ask(dongle, kCommandSource, 1, 0);
    for (size_t i = kHeaderSize; i < kReportSize; i++) assert(r[i] == 0);

    // The largest records still fit the report.
    static_assert(13 + kNameMax <= kPayloadSize, "device record fits");
    static_assert(15 + kLabelMax <= kPayloadSize, "source record fits");
}

void polling_only_without_notifications() {
    Registry r;
    uint16_t due[kMaxSources];
    const uint8_t level = 80;
    r.connect(0, 1, 0);
    r.add_source(0, 0x20, Metadata{});
    r.add_source(0, 0x30, Metadata{});
    r.subscription(0, 0x20, true);
    r.subscription(0, 0x30, false);
    r.update_level(0, 0x20, &level, 1, 1000);
    r.update_level(0, 0x30, &level, 1, 1000);
    assert(r.poll_targets(0, 1000, due) == 0);
    assert(r.poll_targets(0, 1000 + kPollIntervalMs - 1, due) == 0);
    assert(r.poll_targets(0, 1000 + kPollIntervalMs, due) == 1 && due[0] == 0x30);
    // A poll that has been sent but not answered yet is not repeated at once.
    r.polled_now(0, 0x30, 1000 + kPollIntervalMs);
    assert(r.poll_targets(0, 1000 + kPollIntervalMs + 1, due) == 0);
    r.disconnect(0, 2000);
    assert(r.poll_targets(0, 10 * kPollIntervalMs, due) == 0);
    // Flags reach the host.
    r.connect(0, 1, 3000);
    r.add_source(0, 0x30, Metadata{});
    r.subscription(0, 0x30, false);
    r.discovery_done(0);  // 0x20 was not found again
    uint8_t request[kReportSize] = { 'U', 'D', kProtocolVersion, kCommandSource, 1, 0, 0 };
    uint8_t out[kReportSize];
    handle_request(r, request, kReportSize, 4000, out);
    assert(out[kHeaderSize + 4] & kSourcePolled);
    assert(!(out[kHeaderSize + 4] & kSourceNotifying));
}

void concurrent_updates_and_reads() {
    Dongle dongle;
    dongle.with([](Registry& r) {
        r.connect(0, 1, 0);
        r.add_source(0, 0x20, format(kDescriptionMain));
        r.add_source(0, 0x30, format(kDescriptionAuxiliary, "Peripheral 0"));
    });
    std::atomic<bool> done{ false };
    std::thread bluetooth([&] {
        for (int i = 0; i < 20000; i++) {
            const uint8_t level = i % 100 + 1;
            dongle.with([&](Registry& r) {
                if (i % 1000 == 999) {
                    r.disconnect(0, i);
                    r.connect(0, 1, i);
                    r.add_source(0, 0x20, format(kDescriptionMain));
                    r.add_source(0, 0x30, format(kDescriptionAuxiliary, "Peripheral 0"));
                }
                r.update_level(0, 0x20, &level, 1, i);
                r.update_level(0, 0x30, &level, 1, i);
            });
        }
        done = true;
    });
    uint8_t seq = 0;
    int reads = 0;
    while (!done || reads < 1000) {
        Report request{};
        request[0] = 'U';
        request[1] = 'D';
        request[2] = kProtocolVersion;
        request[3] = kCommandSource;
        request[4] = ++seq;
        request[6] = 1;
        dongle.set_report(request.data(), request.size(), 0);
        Report r{};
        dongle.get_report(r.data(), r.size());
        // Every record is whole: its own fields agree with each other.
        if (status(r) == kStatusOk) {
            const uint8_t* s = payload(r);
            assert(s[1] == 1);
            assert(s[2] == uint8_t(SourceKind::PERIPHERAL));
            assert(s[14] == 12 && std::memcmp(s + 15, "Peripheral 0", 12) == 0);
            assert((s[3] == kUnknownLevel) == !(s[4] & kSourceValid));
            assert(s[3] == kUnknownLevel || (s[3] >= 1 && s[3] <= 100));
        } else {
            assert(status(r) == kStatusNotFound);
        }
        reads++;
    }
    bluetooth.join();
}

// A fixed scenario whose responses are committed byte for byte. The host CLI
// tests decode the same file, so the two sides cannot drift apart.
void golden(const char* path) {
    Dongle dongle;
    const uint8_t eighty_five = 85, sixty_two = 62, forty = 40;
    const uint8_t split_addr[6] = { 0x01, 0x02, 0x03, 0x04, 0x05, 0xC0 };
    const uint8_t board_addr[6] = { 0x11, 0x12, 0x13, 0x14, 0x15, 0xC1 };
    const uint8_t mouse_addr[6] = { 0x21, 0x22, 0x23, 0x24, 0x25, 0xC2 };
    dongle.with([&](Registry& r) {
        r.set_boot_id(0xA1B2C3D4);
        // A split keyboard, connected: its own battery and one proxied half.
        r.connect(0, device_id(1, split_addr), 10'000);
        r.set_name(0, "Example Split", 13);
        r.add_source(0, 0x0012, format(kDescriptionMain));
        r.add_source(0, 0x0031, format(kDescriptionAuxiliary, "Peripheral 0"));
        r.subscription(0, 0x0012, true);
        r.subscription(0, 0x0031, true);
        r.update_level(0, 0x0012, &eighty_five, 1, 20'000);
        r.update_level(0, 0x0031, &sixty_two, 1, 30'000);
        r.discovery_done(0);
        // A standalone keyboard that went away, without notifications.
        r.connect(1, device_id(1, board_addr), 11'000);
        r.set_name(1, "Example Board", 13);
        r.add_source(1, 0x0020, Metadata{});
        r.subscription(1, 0x0020, false);
        r.update_level(1, 0x0020, &forty, 1, 12'000);
        r.discovery_done(1);
        r.disconnect(1, 40'000);
        // A connected device without battery telemetry.
        r.connect(2, device_id(0, mouse_addr), 15'000);
        r.set_name(2, "Mouse", 5);
        r.discovery_done(2);
    });

    struct Ask {
        const char* label;
        uint8_t command, a0, a1;
    };
    const Ask asks[] = {
        { "info", kCommandInfo, 0, 0 },
        { "device-0", kCommandDevice, 0, 0 },
        { "device-1", kCommandDevice, 1, 0 },
        { "device-2", kCommandDevice, 2, 0 },
        { "device-3", kCommandDevice, 3, 0 },
        { "source-0-0", kCommandSource, 0, 0 },
        { "source-0-1", kCommandSource, 0, 1 },
        { "source-1-0", kCommandSource, 1, 0 },
    };
    std::string text;
    uint8_t seq = 0x40;
    for (const Ask& a : asks) {
        Report request{};
        request[0] = 'U';
        request[1] = 'D';
        request[2] = kProtocolVersion;
        request[3] = a.command;
        request[4] = seq++;
        request[5] = a.a0;
        request[6] = a.a1;
        dongle.set_report(request.data(), request.size(), 100'000);
        Report r{};
        dongle.get_report(r.data(), r.size());
        text += a.label;
        text += ' ';
        static const char* hex = "0123456789abcdef";
        for (uint8_t b : r) {
            text += hex[b >> 4];
            text += hex[b & 15];
        }
        text += '\n';
    }

    if (std::getenv("UPDATE_GOLDEN")) {
        std::ofstream(path) << text;
        return;
    }
    std::ifstream in(path);
    std::stringstream expected;
    expected << in.rdbuf();
    if (expected.str() != text) {
        std::fprintf(stderr, "golden mismatch; expected:\n%s\nactual:\n%s", expected.str().c_str(), text.c_str());
        std::abort();
    }
}

// HID Remapper's configuration interface descriptor at the pinned revision
// (firmware/src/our_descriptor.cc, config_report_descriptor).
const uint8_t kUpstreamConfigDescriptor[] = {
    0x06, 0x00, 0xFF, 0x09, 0x20, 0xA1, 0x01, 0x09, 0x20, 0x85, 100, 0x75, 0x08, 0x95, 32, 0xB1, 0x02, 0xC0,
    0x09, 0x21, 0xA1, 0x01, 0x09, 0x21, 0x85, 101, 0x75, 0x08, 0x95, 0x3F, 0x81, 0x02, 0xC0,
};

void descriptor_only_appends_the_telemetry_report() {
    uint8_t out[128];
    const size_t n = sizeof(kUpstreamConfigDescriptor);
    size_t len = compose_descriptor(kUpstreamConfigDescriptor, n, out, sizeof(out));
    assert(len == n + sizeof(kDescriptorCollection));
    // Reports 100 and 101, and the 0xFF00/0x20 collection the configurator
    // selects, are untouched.
    assert(std::memcmp(out, kUpstreamConfigDescriptor, n) == 0);
    const uint8_t* added = out + n;
    // Usage Page (0xFF00), Usage (0x22), Collection (Application), Usage (0x22),
    // Report ID (102), Report Size (8), Report Count (63), Feature, End.
    const uint8_t expected[] = { 0x06, 0x00, 0xFF, 0x09, 0x22, 0xA1, 0x01, 0x09, 0x22, 0x85, 102,
                                 0x75, 0x08, 0x95, 63, 0xB1, 0x02, 0xC0 };
    assert(sizeof(expected) == sizeof(kDescriptorCollection));
    assert(std::memcmp(added, expected, sizeof(expected)) == 0);
    assert(kReportId != 100 && kReportId != 101);
    // Too little room: nothing is written.
    assert(compose_descriptor(kUpstreamConfigDescriptor, n, out, n) == 0);
}

}  // namespace

int main(int argc, char** argv) {
    descriptor_only_appends_the_telemetry_report();
    assert(argc == 2);
    golden(argv[1]);
    tracer_bullet();
    source_identification();
    several_services_up_to_the_cap();
    readings_over_time();
    devices_without_battery_or_name();
    disconnect_and_reconnect();
    capacity();
    clearing_bonds_forgets_devices();
    boot_id_marks_a_restart();
    invalid_requests();
    polling_only_without_notifications();
    concurrent_updates_and_reads();
}
