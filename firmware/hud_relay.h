// SPDX-License-Identifier: MIT
#pragma once

#include <stddef.h>
#include <stdint.h>

namespace hud {
constexpr size_t kMaxFrame = 10;
constexpr int64_t kSourceTimeoutMs = 6500;

inline uint8_t crc8(const uint8_t* bytes, size_t length) {
    uint8_t crc = 0;
    while (length--) {
        crc ^= *bytes++;
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc << 1) ^ ((crc & 0x80) ? 7 : 0);
        }
    }
    return crc;
}

inline bool valid(const uint8_t* bytes, size_t len) {
    return bytes && (len == 8 || len == 10) && bytes[0] == 0xa5 && bytes[1] == 0x5a &&
           bytes[2] == 1 && bytes[4] == len - 6 &&
           ((bytes[3] == 1 && len == 10) || (bytes[3] == 2 && len == 8 && bytes[6] <= 1)) &&
           bytes[len - 1] == crc8(bytes + 2, len - 3);
}

// Caller serializes access. Number only active subscribers, never BLE peers with
// ordinary HOGP alone. More than one subscriber is deliberately ambiguous.
class Source {
public:
    void update(uint32_t active, int64_t now) {
        if (active != active_) {
            active_ = active;
            deadline_ = now;
        }
    }

    bool accept(unsigned idx, const uint8_t* bytes, size_t len, int64_t now) {
        if (idx >= 32 || active_ != (uint32_t{1} << idx) || !valid(bytes, len)) {
            return false;
        }
        if (bytes[3] == 1) {
            deadline_ = now + kSourceTimeoutMs;
        }
        return now < deadline_;
    }

    bool expired(int64_t now) const { return now >= deadline_; }

private:
    uint32_t active_ = 0;
    int64_t deadline_ = 0;
};
}  // namespace hud
