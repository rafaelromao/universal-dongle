// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// Zephyr glue for the host OS flash code: plays verdict_led_pattern.h's steps
// on the onboard status LED, one k_work_delayable step at a time, from the
// system workqueue. It never blocks the USB thread or the callback that
// reports the verdict (that only records it and schedules the work), and it
// takes the LED only for the length of the code: main.cc's own LED work leaves
// the pin alone while verdict_led_busy() is true, and `restore` hands the LED
// back, so the connection blink or the steady enrollment light picks up
// exactly where its mode says.

#include "verdict_led.h"

#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>

#include "usb_host_os.h"
#include "verdict_led_pattern.h"

LOG_MODULE_REGISTER(verdict_led, LOG_LEVEL_INF);

namespace {

using namespace verdict_led;

constexpr atomic_val_t kNoVerdict = -1;

const struct gpio_dt_spec* led = nullptr;
void (*restore_led)(void) = nullptr;

// Only step_fn touches the player and the pin, and it runs on the system
// workqueue; everything else only sets `pending` and schedules it.
Player player;
atomic_t pending = ATOMIC_INIT(kNoVerdict);  // a verdict not shown yet
atomic_t busy = ATOMIC_INIT(0);              // a code has the LED

void step_fn(struct k_work*);
K_WORK_DELAYABLE_DEFINE(step_work, step_fn);

void step_fn(struct k_work*) {
    Step step;
    const atomic_val_t verdict = atomic_set(&pending, kNoVerdict);
    if (verdict != kNoVerdict) {
        // A verdict (the first one, or a change): start its code from the
        // dark lead-in, replacing one that is still playing.
        const enum host_os os = static_cast<enum host_os>(verdict);
        step = player.start(os);
        atomic_set(&busy, 1);
        LOG_INF("host OS %s: flash code of %u flash(es)", host_os_name(os),
                (unsigned)pattern_for(os).flashes());
    } else if (!player.advance(&step)) {
        // The code is over and the LED is dark: hand it back.
        atomic_set(&busy, 0);
        if (restore_led) {
            restore_led();
        }
        return;
    }
    gpio_pin_set_dt(led, step.on ? 1 : 0);
    k_work_reschedule(&step_work, K_MSEC(step.ms));
}

// Registered with the observer: the system workqueue, no lock held.
void on_verdict(enum host_os os) {
    atomic_set(&pending, static_cast<atomic_val_t>(os));
    k_work_reschedule(&step_work, K_NO_WAIT);
}

}  // namespace

void verdict_led_init(const struct gpio_dt_spec* status_led, void (*restore)(void)) {
    if (!status_led || !status_led->port || !device_is_ready(status_led->port)) {
        return;  // no LED to use: nothing is registered, nothing is ever shown
    }
    led = status_led;
    restore_led = restore;
    usb_host_os_set_callback(on_verdict);
    // Only changes after the registration are reported; show the current one.
    on_verdict(usb_host_os_get());
}

bool verdict_led_busy(void) {
    return atomic_get(&busy) != 0;
}
