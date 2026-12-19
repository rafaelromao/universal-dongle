#include "usb_host_os_classify.h"
#include "usb_host_os_callbacks.h"

#include <cassert>
#include <cstring>
#include <initializer_list>

namespace {

// One enumeration: each request `gap_ms` after the previous one, then the
// settle step the Zephyr glue runs 200 ms after the last request.
struct Host {
    usb_host_os_state state{};
    int64_t now = 1000;

    void request(uint16_t wlength, int64_t gap_ms = 3) {
        now += gap_ms;
        usb_host_os_state_request(&state, now, wlength);
    }
    host_os settle() {
        now += USB_HOST_OS_SETTLE_MS;
        return usb_host_os_state_settle(&state);
    }
};

void macos_probes_then_rereads() {
    Host h;
    // language ID, manufacturer, product, serial: a 2-byte probe, then the
    // length the probe reported.
    for (uint16_t length : {4, 18, 46, 18}) {
        h.request(2);
        h.request(length);
    }
    assert(h.state.stats.string_probe == 4);
    assert(h.state.stats.string_full == 0);
    assert(h.state.stats.string_other == 4);
    assert(h.settle() == HOST_OS_MACOS);
    assert(h.state.verdict == HOST_OS_MACOS);
}

void linux_reads_everything_at_255() {
    Host h;
    for (int i = 0; i < 4; i++) {
        h.request(255);
    }
    assert(h.state.stats.string_full == 4);
    assert(h.state.stats.string_probe == 0);
    assert(h.settle() == HOST_OS_LINUX);
}

void no_string_requests_is_unknown() {
    Host h;
    assert(h.settle() == HOST_OS_UNKNOWN);
    assert(h.state.verdict == HOST_OS_UNKNOWN);
    assert(h.state.stats.string_probe == 0 && h.state.stats.string_full == 0 && h.state.stats.string_other == 0);
}

void a_stale_gap_restarts_the_counts() {
    Host h;
    h.request(2);
    h.request(4);
    assert(h.settle() == HOST_OS_MACOS);

    // The monitor switches to a Linux machine seconds later. Without the gap
    // rule the macOS probe would still be counted and Linux could never win.
    h.request(255, 3000);
    assert(h.state.stats.string_probe == 0);
    assert(h.state.stats.string_other == 0);
    assert(h.state.stats.string_full == 1);
    h.request(255);
    assert(h.settle() == HOST_OS_LINUX);

    // And back, the other way round.
    h.request(2, 3000);
    h.request(18);
    assert(h.state.stats.string_full == 0);
    assert(h.settle() == HOST_OS_MACOS);
}

void the_gap_is_measured_from_the_previous_request() {
    Host h;
    h.request(2);
    // Exactly the stale time still belongs to the same enumeration; one
    // millisecond more does not.
    h.request(18, USB_HOST_OS_STALE_MS);
    assert(h.state.stats.string_probe == 1 && h.state.stats.string_other == 1);
    h.request(255, USB_HOST_OS_STALE_MS + 1);
    assert(h.state.stats.string_probe == 0 && h.state.stats.string_other == 0);
    assert(h.state.stats.string_full == 1);
}

void a_burst_split_across_settle_windows_keeps_its_counts() {
    // Several settle windows can fire inside one enumeration; the counts must
    // survive them, or one machine yields two verdicts that disagree.
    Host h;
    h.request(2);
    h.request(18);
    assert(h.settle() == HOST_OS_MACOS);
    h.now -= USB_HOST_OS_SETTLE_MS - 10;  // the next read follows soon after
    h.request(2);
    h.request(46);
    assert(h.state.stats.string_probe == 2);
    assert(h.settle() == HOST_OS_MACOS);
}

void vbus_removed_clears_the_verdict_and_the_next_host_starts_clean() {
    Host h;
    h.request(2);
    h.request(18);
    assert(h.settle() == HOST_OS_MACOS);

    usb_host_os_state_vbus_removed(&h.state);
    assert(h.state.verdict == HOST_OS_UNKNOWN);
    // The counts are not touched by the message callback ...
    assert(h.state.stats.string_probe == 1);
    // ... and a settle that fires before any new request has nothing to report.
    assert(usb_host_os_state_settle(&h.state) == HOST_OS_UNKNOWN);

    // A new host that starts within the stale time still must not inherit the
    // old host's probe.
    h.request(255, 10);
    assert(h.state.stats.string_probe == 0 && h.state.stats.string_other == 0);
    assert(h.state.stats.string_full == 1);
    assert(!h.state.bus_down);
    assert(h.settle() == HOST_OS_LINUX);
}

void the_rules_match_the_zmk_module() {
    usb_host_os_stats s{};
    assert(usb_host_os_classify(&s) == HOST_OS_UNKNOWN);

    s = {1, 0, 1};  // probe + re-read
    assert(usb_host_os_classify(&s) == HOST_OS_MACOS);

    s = {1, 5, 1};  // probes and also asks for 255 somewhere: still macOS
    assert(usb_host_os_classify(&s) == HOST_OS_MACOS);

    s = {1, 5, 0};  // a host that probes must not fall through to Linux
    assert(usb_host_os_classify(&s) == HOST_OS_UNKNOWN);

    s = {1, 0, 0};  // a probe alone
    assert(usb_host_os_classify(&s) == HOST_OS_UNKNOWN);

    s = {0, 0, 3};  // reads at odd lengths only
    assert(usb_host_os_classify(&s) == HOST_OS_UNKNOWN);

    s = {0, 1, 0};
    assert(usb_host_os_classify(&s) == HOST_OS_LINUX);

    s = {0, 3, 2};  // no probe, so Linux even with other lengths
    assert(usb_host_os_classify(&s) == HOST_OS_LINUX);
}

void counts_saturate_instead_of_wrapping() {
    usb_host_os_stats s{};
    s.string_probe = UINT16_MAX;
    usb_host_os_stats_count(&s, 2);
    assert(s.string_probe == UINT16_MAX);
}

void names() {
    assert(std::strcmp(host_os_name(HOST_OS_LINUX), "linux") == 0);
    assert(std::strcmp(host_os_name(HOST_OS_MACOS), "macos") == 0);
    assert(std::strcmp(host_os_name(HOST_OS_UNKNOWN), "unknown") == 0);
}

// ---- the verdict listeners ----

int calls_a = 0, calls_b = 0, calls_c = 0, calls_d = 0, calls_e = 0;
enum host_os last_a = HOST_OS_UNKNOWN;
void listener_a(enum host_os os) { calls_a++; last_a = os; }
void listener_b(enum host_os) { calls_b++; }
void listener_c(enum host_os) { calls_c++; }
void listener_d(enum host_os) { calls_d++; }
void listener_e(enum host_os) { calls_e++; }

void listeners_do_not_replace_each_other() {
    usb_host_os_callback_list list;
    assert(usb_host_os_callbacks_add(&list, listener_a));
    assert(usb_host_os_callbacks_add(&list, listener_b));
    calls_a = calls_b = 0;
    usb_host_os_callbacks_call(list, HOST_OS_MACOS);
    assert(calls_a == 1 && calls_b == 1);
    assert(last_a == HOST_OS_MACOS);
}

void the_same_listener_is_not_added_twice() {
    usb_host_os_callback_list list;
    assert(usb_host_os_callbacks_add(&list, listener_a));
    assert(usb_host_os_callbacks_add(&list, listener_a));
    calls_a = 0;
    usb_host_os_callbacks_call(list, HOST_OS_LINUX);
    assert(calls_a == 1);
}

void there_is_room_for_four_and_a_fifth_is_refused() {
    usb_host_os_callback_list list;
    assert(usb_host_os_callbacks_add(&list, listener_a));
    assert(usb_host_os_callbacks_add(&list, listener_b));
    assert(usb_host_os_callbacks_add(&list, listener_c));
    assert(usb_host_os_callbacks_add(&list, listener_d));
    assert(!usb_host_os_callbacks_add(&list, listener_e));
    assert(usb_host_os_callbacks_add(&list, listener_d));  // already there: still a success
    calls_a = calls_b = calls_c = calls_d = calls_e = 0;
    usb_host_os_callbacks_call(list, HOST_OS_UNKNOWN);
    assert(calls_a == 1 && calls_b == 1 && calls_c == 1 && calls_d == 1 && calls_e == 0);
}

void clearing_removes_them_all_and_leaves_room() {
    usb_host_os_callback_list list;
    usb_host_os_callbacks_add(&list, listener_a);
    usb_host_os_callbacks_add(&list, listener_b);
    usb_host_os_callbacks_clear(&list);
    calls_a = calls_b = 0;
    usb_host_os_callbacks_call(list, HOST_OS_LINUX);
    assert(calls_a == 0 && calls_b == 0);
    for (auto cb : { listener_a, listener_b, listener_c, listener_d }) {
        assert(usb_host_os_callbacks_add(&list, cb));
    }
}

void a_list_is_called_from_a_copy() {
    // usb_host_os.cc copies the list under its lock and calls the copy
    // without it, so a listener may register another without a deadlock.
    usb_host_os_callback_list list;
    usb_host_os_callbacks_add(&list, listener_a);
    usb_host_os_callback_list copy = list;
    usb_host_os_callbacks_add(&list, listener_b);
    calls_a = calls_b = 0;
    usb_host_os_callbacks_call(copy, HOST_OS_LINUX);
    assert(calls_a == 1 && calls_b == 0);
}

}  // namespace

int main() {
    macos_probes_then_rereads();
    linux_reads_everything_at_255();
    no_string_requests_is_unknown();
    a_stale_gap_restarts_the_counts();
    the_gap_is_measured_from_the_previous_request();
    a_burst_split_across_settle_windows_keeps_its_counts();
    vbus_removed_clears_the_verdict_and_the_next_host_starts_clean();
    the_rules_match_the_zmk_module();
    counts_saturate_instead_of_wrapping();
    names();
    listeners_do_not_replace_each_other();
    the_same_listener_is_not_added_twice();
    there_is_room_for_four_and_a_fifth_is_refused();
    clearing_removes_them_all_and_leaves_room();
    a_list_is_called_from_a_copy();
    return 0;
}
