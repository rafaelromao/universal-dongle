// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
#pragma once

// Hooks the firmware's main.cc calls (firmware/patches/0004-os-signal-writer.patch).
// Writes the USB host's OS, as observed by usb_host_os.h, to every BLE
// keyboard that has the OS signal service (see os_signal.h for the protocol).
// Its GATT requests are its own and never use the discovery manager the HID
// setup uses, so a keyboard without the service, or a slow one, cannot hold
// up the HID discovery of another.

struct bt_conn;

// After bt_enable(): follow the host OS verdict.
void os_signal_init();
// HID-over-GATT of this connection is ready (system workqueue): look for the
// service and write the verdict.
void os_signal_start(struct bt_conn* conn);
void os_signal_disconnected(struct bt_conn* conn);
