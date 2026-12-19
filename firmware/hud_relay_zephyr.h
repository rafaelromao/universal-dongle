// SPDX-License-Identifier: MIT
#pragma once
struct bt_conn;
void hud_relay_init();
void hud_relay_start(struct bt_conn* conn);
void hud_relay_disconnect(struct bt_conn* conn);
void hud_relay_usb(bool available);
