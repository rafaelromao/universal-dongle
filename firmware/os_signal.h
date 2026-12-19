// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// The OS signal: tells every BLE keyboard which operating system the dongle's
// USB host runs, so a keyboard behind the dongle can pick the right layer.
// Free of Zephyr headers; the rules run on a host compiler in the tests
// (firmware/test_os_signal.cc). os_signal_gatt.cc executes what they ask for.
//
// Wire protocol, version 1, defined by the keyboard side
// (rafaelromao/zmk-os-detection, "Behind a receiver: the signal"):
//
//   service         a559f391-f76f-470c-a6de-210f097cec9e
//   characteristic  7a6c1df8-25a8-484a-b459-8fde245f5868
//   write           with response, exactly one byte, the value of the module's
//                   enum zmk_os: 0 unknown, 1 macOS, 2 Linux
//
// The keyboard refuses a write before it has put the dongle in one of its
// profiles with ATT error 0x0E (Unlikely Error), and refuses any other length
// or value; a keyboard without the module has no such service and is left
// alone. Nothing here has been run against a real keyboard yet.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "usb_host_os_classify.h"

// The 128-bit UUIDs as the little-endian bytes BT_UUID_INIT_128() takes, which
// is the reverse of the order they are written in above.
#define OS_SIGNAL_SERVICE_UUID_BYTES                                                                    \
    0x9e, 0xec, 0x7c, 0x09, 0x0f, 0x21, 0xde, 0xa6, 0x0c, 0x47, 0x6f, 0xf7, 0x91, 0xf3, 0x59, 0xa5
#define OS_SIGNAL_CHARACTERISTIC_UUID_BYTES                                                             \
    0x68, 0x58, 0x5f, 0x24, 0xde, 0x8f, 0x59, 0xb4, 0x4a, 0x48, 0xa8, 0x25, 0xf8, 0x1d, 0x6c, 0x7a

namespace os_signal {

constexpr uint8_t kServiceUuid[16] = { OS_SIGNAL_SERVICE_UUID_BYTES };
constexpr uint8_t kCharacteristicUuid[16] = { OS_SIGNAL_CHARACTERISTIC_UUID_BYTES };

// ATT error codes (Core spec, Vol 3 Part F) and the GATT property bit this
// file needs; spelled out so the rules do not need Zephyr's headers.
constexpr uint8_t kAttInvalidHandle = 0x01;
constexpr uint8_t kAttWriteNotPermitted = 0x03;
constexpr uint8_t kAttRequestNotSupported = 0x06;
constexpr uint8_t kAttInvalidOffset = 0x07;
constexpr uint8_t kAttAttributeNotFound = 0x0A;
constexpr uint8_t kAttInvalidAttributeLength = 0x0D;
constexpr uint8_t kAttUnlikely = 0x0E;
constexpr uint8_t kAttValueNotAllowed = 0x13;
constexpr uint8_t kChrcWrite = 0x08;

// The values of the keyboard module's enum zmk_os. The dongle's own enum
// host_os is numbered differently (LINUX = 1, MACOS = 2), so this is the one
// place that translates; never send a host_os value as it is.
constexpr uint8_t kWireUnknown = 0;
constexpr uint8_t kWireMacos = 1;
constexpr uint8_t kWireLinux = 2;

inline uint8_t wire_value(enum host_os os) {
    switch (os) {
        case HOST_OS_MACOS:
            return kWireMacos;
        case HOST_OS_LINUX:
            return kWireLinux;
        case HOST_OS_UNKNOWN:
        default:
            return kWireUnknown;
    }
}

// The reverse, for what a keyboard would report back. False for a value the
// protocol does not define.
inline bool from_wire(uint8_t wire, enum host_os* os) {
    switch (wire) {
        case kWireUnknown:
            *os = HOST_OS_UNKNOWN;
            return true;
        case kWireMacos:
            *os = HOST_OS_MACOS;
            return true;
        case kWireLinux:
            *os = HOST_OS_LINUX;
            return true;
        default:
            return false;
    }
}

// Errors that no amount of waiting fixes: the keyboard speaks another version
// of the protocol, or the attribute is not what we think it is. Everything
// else (the 0x0E before the keyboard has assigned the dongle to a profile, an
// encryption that is not up yet, no resources) may pass, so it is retried.
inline bool att_error_is_permanent(uint8_t err) {
    switch (err) {
        case kAttInvalidHandle:
        case kAttWriteNotPermitted:
        case kAttRequestNotSupported:
        case kAttInvalidOffset:
        case kAttAttributeNotFound:
        case kAttInvalidAttributeLength:
        case kAttValueNotAllowed:
            return true;
        default:
            return false;
    }
}

// How long and how often to try again. A first attempt that fails is retried
// after kDelaysMs[0], the next after kDelaysMs[1], and so on; the attempt
// after the last delay is the final one. 6 attempts, 15.5 s in all.
class Retry {
public:
    static constexpr uint8_t kMaxAttempts = 6;
    static constexpr uint32_t kGiveUp = 0;

    uint8_t attempts() const { return attempts_; }

    // An attempt failed. Returns the delay in ms before the next attempt, or
    // kGiveUp when the budget is spent.
    uint32_t failed() {
        if (attempts_ < kMaxAttempts) {
            attempts_++;
        }
        return attempts_ >= kMaxAttempts ? kGiveUp : kDelaysMs[attempts_ - 1];
    }

    void reset() { attempts_ = 0; }

    static constexpr uint32_t kDelaysMs[kMaxAttempts - 1] = { 500, 1000, 2000, 4000, 8000 };

private:
    uint8_t attempts_ = 0;
};

enum class Op : uint8_t {
    NONE,                      // nothing to do now
    DISCOVER_SERVICE,          // primary service kServiceUuid over [start, end]
    DISCOVER_CHARACTERISTIC,   // characteristic kCharacteristicUuid over [start, end]
    WRITE,                     // write `value` to `handle`, with response
    WAIT,                      // do nothing for `delay_ms`, then call retry_timer()
};

struct Action {
    Op op = Op::NONE;
    uint16_t start = 0;
    uint16_t end = 0;
    uint16_t handle = 0;
    uint8_t value = 0;
    uint32_t delay_ms = 0;
};

// One connection's journey: find the service, find the characteristic, write
// the verdict now and whenever it changes. One action is in flight at a time;
// the caller serializes calls. Events in, the next action out.
class Link {
public:
    // The connection is encrypted and HID is set up. `wire` is the current
    // verdict. Does nothing if this link is already running.
    Action start(uint8_t wire) {
        if (state_ != State::NEW && state_ != State::DEAD) {
            return {};
        }
        *this = Link{};
        desired_ = wire;
        state_ = State::SERVICE;
        return discover_service();
    }

    // The verdict changed (including to unknown). Written again as soon as
    // nothing else is in flight. A new value gets a fresh set of attempts in
    // every state: were a change that arrives while a write or a discovery is
    // in flight charged to the old budget, a failure of the last attempt would
    // give up with the new value never sent.
    Action verdict_changed(uint8_t wire) {
        if (wire != desired_) {
            retry_.reset();
        }
        desired_ = wire;
        switch (state_) {
            case State::READY:
                if (desired_ == written_ && written_valid_) {
                    return {};
                }
                return begin_write();
            case State::WAITING:
            case State::GAVE_UP:
                retry_.reset();
                return handle_ ? begin_write() : restart_discovery();
            default:
                // Searching or writing: the write that follows uses `desired_`.
                return {};
        }
    }

    // --- discovery results, in the order the stack reports them ---

    void service_found(uint16_t start, uint16_t end) {
        if (state_ == State::SERVICE && !service_end_) {
            service_start_ = start;
            service_end_ = end;
        }
    }

    // The service search is over (the stack reports "no more" the same way
    // when there was none).
    Action service_done() {
        if (state_ != State::SERVICE) {
            return {};
        }
        if (!service_end_) {
            state_ = State::UNSUPPORTED;  // a keyboard without the module, a mouse, ...
            return {};
        }
        state_ = State::CHARACTERISTIC;
        Action a;
        a.op = Op::DISCOVER_CHARACTERISTIC;
        a.start = service_start_;
        a.end = service_end_;
        return a;
    }

    void characteristic_found(uint16_t value_handle, uint8_t properties) {
        if (state_ == State::CHARACTERISTIC && !handle_ && (properties & kChrcWrite)) {
            handle_ = value_handle;
        }
    }

    Action characteristic_done() {
        if (state_ != State::CHARACTERISTIC) {
            return {};
        }
        if (!handle_) {
            state_ = State::UNSUPPORTED;
            return {};
        }
        retry_.reset();
        return begin_write();
    }

    // The write finished: the ATT error (0 on success).
    Action write_done(uint8_t err) {
        if (state_ != State::WRITING) {
            return {};
        }
        if (err == 0) {
            written_ = in_flight_;
            written_valid_ = true;
            retry_.reset();
            state_ = State::READY;
            // The verdict moved while the write was in flight.
            return desired_ == written_ ? Action{} : begin_write();
        }
        if (att_error_is_permanent(err)) {
            state_ = State::REFUSED;
            return {};
        }
        return wait_or_give_up();
    }

    // The stack refused to start a discovery or a write at all (-ENOMEM, an
    // ATT queue that is full, ...). `connected` is false when the link is gone.
    Action start_failed(bool connected) {
        if (!connected) {
            state_ = State::DEAD;
            return {};
        }
        switch (state_) {
            case State::SERVICE:
            case State::CHARACTERISTIC:
            case State::WRITING:
                return wait_or_give_up();
            default:
                return {};
        }
    }

    // The delay asked for by a WAIT action has passed.
    Action retry_timer() {
        if (state_ != State::WAITING) {
            return {};  // superseded by a verdict change in the meantime
        }
        return handle_ ? begin_write() : restart_discovery();
    }

    void disconnected() { state_ = State::DEAD; }

    // The keyboard has no signal service (or no writable characteristic).
    bool unsupported() const { return state_ == State::UNSUPPORTED; }
    // Ready, and the keyboard has accepted the current verdict.
    bool in_sync() const { return state_ == State::READY && written_valid_ && written_ == desired_; }
    bool gave_up() const { return state_ == State::GAVE_UP; }
    bool refused() const { return state_ == State::REFUSED; }
    bool dead() const { return state_ == State::DEAD; }
    bool active() const { return state_ != State::NEW && state_ != State::DEAD; }
    const Retry& retry() const { return retry_; }

private:
    enum class State : uint8_t {
        NEW,
        SERVICE,         // looking for the service
        CHARACTERISTIC,  // looking for the characteristic
        WRITING,         // a write is in flight
        READY,           // handle known, nothing in flight
        WAITING,         // a retry is due after a delay
        GAVE_UP,         // the retry budget is spent; a verdict change or reconnect starts over
        REFUSED,         // the keyboard refused for good; only a reconnect starts over
        UNSUPPORTED,     // no signal service here
        DEAD,
    };

    Action discover_service() {
        service_start_ = 0;
        service_end_ = 0;
        Action a;
        a.op = Op::DISCOVER_SERVICE;
        a.start = 0x0001;
        a.end = 0xFFFF;
        return a;
    }

    Action restart_discovery() {
        state_ = State::SERVICE;
        handle_ = 0;
        return discover_service();
    }

    Action begin_write() {
        state_ = State::WRITING;
        in_flight_ = desired_;
        Action a;
        a.op = Op::WRITE;
        a.handle = handle_;
        a.value = in_flight_;
        return a;
    }

    Action wait_or_give_up() {
        const uint32_t delay = retry_.failed();
        if (delay == Retry::kGiveUp) {
            state_ = State::GAVE_UP;
            return {};
        }
        state_ = State::WAITING;
        Action a;
        a.op = Op::WAIT;
        a.delay_ms = delay;
        return a;
    }

    State state_ = State::NEW;
    Retry retry_;
    uint8_t desired_ = kWireUnknown;
    uint8_t in_flight_ = kWireUnknown;
    uint8_t written_ = kWireUnknown;
    bool written_valid_ = false;
    uint16_t service_start_ = 0;
    uint16_t service_end_ = 0;
    uint16_t handle_ = 0;
};

}  // namespace os_signal
