// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// Observes which operating system the dongle's USB host runs, from the shape
// of the string-descriptor reads it makes while enumerating the dongle
// (firmware/patches/0003-usb-host-os-observer.patch hooks it into main.cc).
//
// Observation only: nothing here changes what the host is told, and nothing is
// sent to any keyboard yet. The verdict is logged and available below.
#pragma once

#include <zephyr/usb/usbd.h>

#include "usb_host_os_classify.h"

#ifdef __cplusplus
extern "C" {
#endif

// The current verdict. HOST_OS_UNKNOWN until a host has enumerated and gone
// quiet, when its reads fit neither rule, and after the bus lost power.
// Safe from any thread.
enum host_os usb_host_os_get(void);

// Registers a listener, called when the verdict changes, always from the
// system workqueue and never with a lock held. Keep it short; it delays other
// system work. Up to 4 listeners are kept (the OS signal writer, the status
// LED's flash code, ...): registering one that is already registered changes
// nothing, and a second listener does not replace the first. Only changes
// after registration are reported, so read usb_host_os_get() once after
// registering. Pass NULL to remove them all.
void usb_host_os_set_callback(void (*callback)(enum host_os os));

// Fed every message main.cc's usbd_msg_cb receives. Logs bus resets and VBUS
// changes with a timestamp, and clears the verdict when VBUS is removed.
void usb_host_os_usbd_msg(enum usbd_msg_type type);

#ifdef __cplusplus
}
#endif
