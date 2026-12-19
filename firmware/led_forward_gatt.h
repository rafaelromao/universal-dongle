// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
#pragma once

// Hooks the firmware's main.cc calls (firmware/patches/0005-keyboard-led-forwarding.patch).
// Forwards the USB host's keyboard-LED output report to every BLE keyboard
// that has an LED output report, with the HID-over-GATT client's write
// without response. The rules (latest state wins, one write in flight per
// report, retry with a delay when the stack is busy) are in led_forward.h.

#include <stddef.h>
#include <stdint.h>

struct bt_hogp;

// After bt_enable(): the HID-over-GATT objects main.cc owns, one per
// connection index.
void led_forward_init(struct bt_hogp* hogps, size_t count);

// HID Remapper's engine finished an output report for a keyboard (the nRF
// build's queue_out_report). Main thread; never blocks.
void led_forward_queue(uint16_t interface, uint8_t report_id, const uint8_t* data, uint8_t len);

// A keyboard's report descriptor was just parsed (main thread, before the
// engine next runs): find which of its output reports hold LEDs and write each
// the host's state once.
void led_forward_descriptor_parsed(uint8_t conn_idx);

// The keyboard disconnected.
void led_forward_disconnected(uint8_t conn_idx);
