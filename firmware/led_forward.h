// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// Keyboard LED forwarding: the lock-indicator (LED) output report the USB host
// writes to the dongle is sent on to every connected BLE keyboard that has an
// LED output report. This is the queue between HID Remapper's engine, which
// hands over a finished report whenever it changes (queue_out_report), and the
// Bluetooth writes that deliver it. Free of Zephyr headers; the rules run on a
// host compiler in the tests (firmware/test_led_forward.cc), and
// led_forward_gatt.cc executes what they ask for.
//
// The rules, in short:
//   - Only a report the keyboard's parsed output descriptor declares LEDs in
//     (HID usage page 0x08) is forwarded; a gamepad's rumble report is not.
//   - Latest wins: a report waiting for its turn is replaced by a newer one, so
//     a burst of toggles ends in the final state and never in a stale one.
//   - One write in flight per report (the HID-over-GATT client allows no more);
//     a write the stack cannot take yet (-EBUSY, no buffers) is tried again
//     after a short delay, a bounded number of times.
//   - A newly connected keyboard is written the host's state once, explicitly:
//     the engine only reports changes against an all-zero baseline, so with no
//     LED lit on the host it would never say so and the keyboard would keep
//     whatever it showed for the previous host. That first write is all zeros;
//     the engine's own report (if any LED is lit) replaces it before it is sent
//     or follows it straight away.
//
// Carries the real host LED bits (Num, Caps, Scroll, Compose, Kana, including
// the codes a ZMK keymap's indicator listener decodes). It is a different
// channel from the OS signal (os_signal.h) and cannot collide with it. Feature
// reports are not forwarded. Nothing here has been run against a keyboard yet.
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace led_forward {

// HID usage page of the LED indicators (Num Lock, Caps Lock, ...).
constexpr uint16_t kLedUsagePage = 0x0008;

inline bool is_led_usage(uint32_t usage) {
    return (usage >> 16) == kLedUsagePage;
}

// True if any usage of one output report is an LED. `usages` is a map keyed by
// the 32-bit usage (page << 16 | id), as upstream's their_out_usages[..][id].
template <typename UsageMap>
bool report_has_leds(const UsageMap& usages) {
    for (const auto& entry : usages) {
        if (is_led_usage(entry.first)) {
            return true;
        }
    }
    return false;
}

// How the stack answered a write.
enum class Result : uint8_t {
    OK,    // written (the write-complete callback)
    BUSY,  // not now: -EBUSY (the previous write of this report is not done), no buffer, ...
    GONE,  // never: the link, the HOGP object or the report no longer exists
};

constexpr uint8_t kMaxAttempts = 50;  // 50 x 20 ms: a second of a busy stack, then drop
constexpr uint32_t kRetryDelayMs = 20;
constexpr uint32_t kNothingPending = 0xFFFFFFFFu;

template <size_t kConns, size_t kSlotsPerConn, size_t kMaxLen>
class Queue {
public:
    static constexpr size_t kSlots = kConns * kSlotsPerConn;

    struct Write {
        uint8_t conn = 0;
        uint8_t report_id = 0;
        uint8_t len = 0;
        uint8_t data[kMaxLen] = {};
    };

    // The keyboard `conn` has an LED output report `report_id` of `len` bytes
    // (not counting the report ID). Registers it and queues the first write,
    // all zeros. False if it cannot be tracked (no free slot, or too long).
    bool accept(uint8_t conn, uint8_t report_id, uint8_t len) {
        if (conn >= kConns || len == 0 || len > kMaxLen) {
            return false;
        }
        Slot* s = find(conn, report_id);
        if (!s) {
            s = free_slot();
        }
        if (!s) {
            return false;
        }
        *s = Slot{};
        s->used = true;
        s->conn = conn;
        s->report_id = report_id;
        s->len = len;
        s->pending = true;
        return true;
    }

    // The engine's report for a report accepted earlier: the whole report, as
    // it should now be. Replaces one that was waiting. False if the report is
    // not one that was accepted (not an LED report, or the keyboard is gone)
    // or has the wrong size.
    bool set(uint8_t conn, uint8_t report_id, const uint8_t* data, uint8_t len) {
        Slot* s = find(conn, report_id);
        if (!s || len != s->len) {
            return false;
        }
        memcpy(s->data, data, len);
        s->pending = true;
        s->attempts = 0;
        s->not_before = 0;  // a new state is not held back by an older one's retry delay
        return true;
    }

    // The keyboard is gone, or its descriptor is being parsed again: forget
    // everything about it, including a write that was in flight.
    void forget(uint8_t conn) {
        for (Slot& s : slots_) {
            if (s.used && s.conn == conn) {
                s = Slot{};
            }
        }
    }

    // The next write that can go out at `now_ms`: pending, not already in
    // flight, and past any retry delay. Marks it in flight.
    bool take(int64_t now_ms, Write* out) {
        for (Slot& s : slots_) {
            if (s.used && s.pending && !s.in_flight && s.not_before <= now_ms) {
                s.pending = false;
                s.in_flight = true;
                out->conn = s.conn;
                out->report_id = s.report_id;
                out->len = s.len;
                memcpy(out->data, s.data, s.len);
                return true;
            }
        }
        return false;
    }

    // The stack's answer for a write handed out by take(). Unknown reports
    // (the keyboard was forgotten meanwhile) are ignored.
    void done(uint8_t conn, uint8_t report_id, Result result, int64_t now_ms) {
        Slot* s = find(conn, report_id);
        if (!s || !s->in_flight) {
            return;
        }
        s->in_flight = false;
        switch (result) {
            case Result::OK:
                s->attempts = 0;
                break;
            case Result::BUSY:
                // The same state, unless a newer one replaced it meanwhile.
                s->pending = true;
                if (++s->attempts >= kMaxAttempts) {
                    s->pending = false;  // the next change of this report starts afresh
                    s->attempts = 0;
                    dropped_++;
                } else {
                    s->not_before = now_ms + kRetryDelayMs;
                }
                break;
            case Result::GONE:
                *s = Slot{};
                break;
        }
    }

    // Milliseconds until something can be written: 0 now, kNothingPending if
    // nothing waits (a write in flight finishes by itself and asks again).
    uint32_t next_wait_ms(int64_t now_ms) const {
        uint32_t wait = kNothingPending;
        for (const Slot& s : slots_) {
            if (s.used && s.pending && !s.in_flight) {
                const uint32_t w = s.not_before <= now_ms ? 0 : static_cast<uint32_t>(s.not_before - now_ms);
                if (w < wait) {
                    wait = w;
                }
            }
        }
        return wait;
    }

    bool tracks(uint8_t conn, uint8_t report_id) const {
        for (const Slot& s : slots_) {
            if (s.used && s.conn == conn && s.report_id == report_id) {
                return true;
            }
        }
        return false;
    }

    // Updates given up on after kMaxAttempts busy answers.
    uint32_t dropped() const { return dropped_; }

private:
    struct Slot {
        bool used = false;
        bool pending = false;
        bool in_flight = false;
        uint8_t conn = 0;
        uint8_t report_id = 0;
        uint8_t len = 0;
        uint8_t attempts = 0;
        int64_t not_before = 0;
        uint8_t data[kMaxLen] = {};
    };

    Slot* find(uint8_t conn, uint8_t report_id) {
        for (Slot& s : slots_) {
            if (s.used && s.conn == conn && s.report_id == report_id) {
                return &s;
            }
        }
        return nullptr;
    }

    Slot* free_slot() {
        for (Slot& s : slots_) {
            if (!s.used) {
                return &s;
            }
        }
        return nullptr;
    }

    Slot slots_[kSlots] = {};
    uint32_t dropped_ = 0;
};

}  // namespace led_forward
