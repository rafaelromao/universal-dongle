// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// The host OS flash code: the dongle's onboard status LED shows the observer's
// verdict, for a user who has no serial adapter to read the log with.
//
//   Linux    2 flashes
//   macOS    3 flashes
//   unknown  1 long flash
//
// Each code is played once per verdict (a change, including to unknown, and
// once at power-up), and is bracketed by darkness: the LED is forced off for
// 800 ms first, flashes, and stays off for 1 s before the usual indication
// (the connection blink, or the steady light of an enrollment window) comes
// back. Free of Zephyr headers; the steps and the player run on a host
// compiler in the tests (firmware/test_verdict_led.cc), and verdict_led.cc
// drives the LED with them.
//
// Timings, chosen so the code cannot be mistaken for what the LED already
// does: the connection blink is 100 ms on, 100 ms off, once per connected
// device, repeated every ~1 s forever; enrollment is steady on. These flashes
// are 4 to 15 times longer than a connection blink's, there are never more
// than 3, they are played once, and a dark lead-in separates them from
// whatever was showing.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "usb_host_os_classify.h"

namespace verdict_led {

constexpr uint16_t kLeadInMs = 800;    // dark, the LED forced off
constexpr uint16_t kShortOnMs = 400;
constexpr uint16_t kShortOffMs = 300;  // between two short flashes
constexpr uint16_t kLongOnMs = 1500;
constexpr uint16_t kLeadOutMs = 1000;  // dark, before the usual indication returns

// What the status LED does by itself (main.cc's led_work_fn), to be told apart from.
constexpr uint16_t kConnectionBlinkMs = 100;

struct Step {
    bool on = false;
    uint16_t ms = 0;
};

constexpr uint8_t kMaxSteps = 8;

struct Pattern {
    Step steps[kMaxSteps];
    uint8_t count = 0;

    uint32_t total_ms() const {
        uint32_t total = 0;
        for (uint8_t i = 0; i < count; i++) {
            total += steps[i].ms;
        }
        return total;
    }

    uint8_t flashes() const {
        uint8_t n = 0;
        for (uint8_t i = 0; i < count; i++) {
            n += steps[i].on ? 1 : 0;
        }
        return n;
    }

    void add(bool on, uint16_t ms) {
        steps[count].on = on;
        steps[count].ms = ms;
        count++;
    }
};

// The steps of one verdict's code. The last step is dark, so the LED ends off.
inline Pattern pattern_for(enum host_os os) {
    Pattern p;
    p.add(false, kLeadInMs);
    uint8_t flashes = 0;
    switch (os) {
        case HOST_OS_LINUX:
            flashes = 2;
            break;
        case HOST_OS_MACOS:
            flashes = 3;
            break;
        case HOST_OS_UNKNOWN:
        default:
            p.add(true, kLongOnMs);
            p.add(false, kLeadOutMs);
            return p;
    }
    for (uint8_t i = 0; i < flashes; i++) {
        p.add(true, kShortOnMs);
        p.add(false, i + 1 < flashes ? kShortOffMs : kLeadOutMs);
    }
    return p;
}

// Plays one pattern a step at a time. Not thread-safe: verdict_led.cc runs it
// only on the system workqueue.
class Player {
public:
    // Begins the code for `os`, replacing one being played, from its first
    // step. Returns that step.
    Step start(enum host_os os) {
        pattern_ = pattern_for(os);
        index_ = 0;
        active_ = true;
        return pattern_.steps[0];
    }

    // The current step's time has elapsed. Stores the next step in `next` and
    // returns true, or returns false when the code is over (and the LED is to
    // be handed back).
    bool advance(Step* next) {
        if (!active_) {
            return false;
        }
        if (++index_ >= pattern_.count) {
            active_ = false;
            return false;
        }
        *next = pattern_.steps[index_];
        return true;
    }

    bool active() const { return active_; }

private:
    Pattern pattern_;
    uint8_t index_ = 0;
    bool active_ = false;
};

}  // namespace verdict_led
