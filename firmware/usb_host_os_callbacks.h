// SPDX-License-Identifier: MIT
// Copyright (c) 2026 Rafael Romão
//
// The observer's verdict listeners: a few function pointers, none twice.
// Free of Zephyr headers so the rules run on a host compiler in the tests
// (firmware/test_usb_host_os.cc); usb_host_os.cc guards one with its lock.
//
// The observer first had one listener. The OS signal writer, and then the
// status-LED flash code, each want the verdict, and a second registration must
// not silently replace the first, so usb_host_os_set_callback() now keeps up
// to kMax of them.
#pragma once

#include <stddef.h>

#include "usb_host_os_classify.h"

typedef void (*usb_host_os_callback_t)(enum host_os os);

struct usb_host_os_callback_list {
    static constexpr size_t kMax = 4;
    usb_host_os_callback_t slots[kMax] = {};
};

// Adds `callback`. False if there was no room. Adding one that is already
// there is a success and changes nothing.
static inline bool usb_host_os_callbacks_add(usb_host_os_callback_list* list, usb_host_os_callback_t callback) {
    for (size_t i = 0; i < usb_host_os_callback_list::kMax; i++) {
        if (list->slots[i] == callback) {
            return true;
        }
    }
    for (size_t i = 0; i < usb_host_os_callback_list::kMax; i++) {
        if (list->slots[i] == nullptr) {
            list->slots[i] = callback;
            return true;
        }
    }
    return false;
}

static inline void usb_host_os_callbacks_clear(usb_host_os_callback_list* list) {
    for (size_t i = 0; i < usb_host_os_callback_list::kMax; i++) {
        list->slots[i] = nullptr;
    }
}

// Calls every listener, in the order they were added. The list is passed by
// value: a copy taken under the caller's lock, called without it.
static inline void usb_host_os_callbacks_call(usb_host_os_callback_list list, enum host_os os) {
    for (size_t i = 0; i < usb_host_os_callback_list::kMax; i++) {
        if (list.slots[i] != nullptr) {
            list.slots[i](os);
        }
    }
}
