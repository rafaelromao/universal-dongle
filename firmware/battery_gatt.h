// SPDX-License-Identifier: MIT
#pragma once

// Hooks the firmware's main.cc calls (firmware/patches/0002-battery-telemetry.patch).
// Bluetooth work runs on Zephyr's own threads; USB feature reports only copy
// one record under a spinlock. None of it touches the HID input path.

#include <stdint.h>

struct bt_conn;

// After bt_enable(): pick this boot's id and start the poll timer.
void battery_gatt_init();
// HID-over-GATT of this connection is ready (system workqueue).
void battery_gatt_start(struct bt_conn* conn);
void battery_gatt_disconnected(struct bt_conn* conn);
// All bonds were removed.
void battery_gatt_bonds_cleared();

// The configuration interface's report descriptor with the telemetry report
// appended. Falls back to `upstream` if it does not fit.
const uint8_t* battery_gatt_config_descriptor(const uint8_t* upstream, uint32_t len, uint32_t* out_len);

bool battery_gatt_is_report(uint8_t report_id);
// SET_REPORT data without the report ID byte.
void battery_gatt_set_report(const uint8_t* data, uint16_t len);
// GET_REPORT into `data` (report ID first, `len` bytes of room). Returns the length.
int battery_gatt_get_report(uint8_t* data, uint16_t len);
