// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
#pragma once

// Hooks the firmware's main.cc calls (firmware/patches/0006-os-verdict-led.patch).
// Shows the host OS verdict on the onboard status LED, for a user with no
// serial adapter: 2 flashes Linux, 3 flashes macOS, 1 long flash unknown (the
// steps are in verdict_led_pattern.h). Diagnostic only; nothing else depends
// on it, and with no usable LED it silently does nothing.

struct gpio_dt_spec;

// After the status LED's pin is configured as an output and bt_enable():
// follow the host OS verdict. `led` is the status LED (NULL, or one whose
// device is not ready, turns the whole feature off). `restore` is called, on
// the system workqueue, when a code is over and the LED is handed back: it must
// make the status LED show its usual state again.
void verdict_led_init(const struct gpio_dt_spec* led, void (*restore)(void));

// True while a code is playing: the status LED's own work must leave the pin
// alone until `restore` is called.
bool verdict_led_busy(void);
