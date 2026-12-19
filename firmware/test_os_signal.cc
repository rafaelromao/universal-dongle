#include "os_signal.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>

using namespace os_signal;

namespace {

// ---- the one translation: host_os -> the keyboard module's enum zmk_os ----

// zmk-os-detection's enum zmk_os (include/zmk_os_detection/os_detection.h):
// ZMK_OS_UNKNOWN = 0, ZMK_OS_MACOS, ZMK_OS_LINUX.
void wire_value_pins_every_value() {
    assert(wire_value(HOST_OS_UNKNOWN) == 0);
    assert(wire_value(HOST_OS_MACOS) == 1);
    assert(wire_value(HOST_OS_LINUX) == 2);
    // The enums are numbered differently: sending host_os raw would swap them.
    assert(static_cast<int>(HOST_OS_LINUX) == 1);
    assert(static_cast<int>(HOST_OS_MACOS) == 2);
    assert(wire_value(HOST_OS_LINUX) != static_cast<uint8_t>(HOST_OS_LINUX));
    assert(wire_value(HOST_OS_MACOS) != static_cast<uint8_t>(HOST_OS_MACOS));
    // Anything out of range is "unknown", never a stray value on the wire.
    assert(wire_value(static_cast<enum host_os>(77)) == 0);
}

void from_wire_pins_every_value_the_other_way() {
    host_os os = HOST_OS_LINUX;
    assert(from_wire(0, &os) && os == HOST_OS_UNKNOWN);
    assert(from_wire(1, &os) && os == HOST_OS_MACOS);
    assert(from_wire(2, &os) && os == HOST_OS_LINUX);
    os = HOST_OS_MACOS;
    assert(!from_wire(3, &os) && os == HOST_OS_MACOS);  // untouched on refusal
    assert(!from_wire(255, &os));
}

void the_mapping_round_trips() {
    for (host_os os : { HOST_OS_UNKNOWN, HOST_OS_LINUX, HOST_OS_MACOS }) {
        host_os back = HOST_OS_UNKNOWN;
        assert(from_wire(wire_value(os), &back));
        assert(back == os);
    }
}

// ---- the protocol's UUIDs ----

void uuid_text(const uint8_t (&bytes)[16], char (&out)[37]) {
    // Wire order is little-endian: the text is the bytes reversed.
    int n = 0;
    for (int i = 15; i >= 0; i--) {
        n += std::snprintf(out + n, sizeof(out) - n, "%02x", bytes[i]);
        if (i == 12 || i == 10 || i == 8 || i == 6) {
            out[n++] = '-';
        }
    }
    out[n] = 0;
}

void the_uuids_are_the_protocols() {
    char text[37];
    uuid_text(kServiceUuid, text);
    assert(std::strcmp(text, "a559f391-f76f-470c-a6de-210f097cec9e") == 0);
    uuid_text(kCharacteristicUuid, text);
    assert(std::strcmp(text, "7a6c1df8-25a8-484a-b459-8fde245f5868") == 0);
}

// ---- the retry budget ----

void retry_counts_attempts_and_gives_up() {
    Retry r;
    assert(r.attempts() == 0);
    assert(r.failed() == 500);
    assert(r.failed() == 1000);
    assert(r.failed() == 2000);
    assert(r.failed() == 4000);
    assert(r.failed() == 8000);
    assert(r.attempts() == 5);
    assert(r.failed() == Retry::kGiveUp);  // the 6th attempt failed too
    assert(r.attempts() == Retry::kMaxAttempts);
    // Stays given up, does not wrap around.
    assert(r.failed() == Retry::kGiveUp);
    assert(r.attempts() == Retry::kMaxAttempts);
}

void retry_reset_starts_over() {
    Retry r;
    r.failed();
    r.failed();
    r.reset();
    assert(r.attempts() == 0);
    assert(r.failed() == 500);
}

void total_wait_is_bounded() {
    Retry r;
    uint32_t total = 0;
    for (uint32_t d = r.failed(); d != Retry::kGiveUp; d = r.failed()) {
        total += d;
    }
    assert(total == 15500);
}

void permanent_and_transient_errors() {
    assert(!att_error_is_permanent(kAttUnlikely));  // no profile yet: the case to wait out
    assert(!att_error_is_permanent(0x05));          // insufficient authentication
    assert(!att_error_is_permanent(0x0F));          // insufficient encryption
    assert(!att_error_is_permanent(0x11));          // insufficient resources
    assert(att_error_is_permanent(kAttInvalidAttributeLength));
    assert(att_error_is_permanent(kAttValueNotAllowed));
    assert(att_error_is_permanent(kAttInvalidOffset));
    assert(att_error_is_permanent(kAttWriteNotPermitted));
    assert(att_error_is_permanent(kAttInvalidHandle));
    assert(att_error_is_permanent(kAttAttributeNotFound));
    assert(att_error_is_permanent(kAttRequestNotSupported));
}

// ---- one connection's state machine ----

constexpr uint16_t kSvcStart = 0x0030;
constexpr uint16_t kSvcEnd = 0x0035;
constexpr uint16_t kValueHandle = 0x0032;

// Drives a Link the way os_signal_gatt.cc does and records what it was asked.
struct Harness {
    Link link;
    Action last;

    Action take(Action a) {
        last = a;
        return a;
    }
    // Start, find the service and the characteristic.
    Action connect(uint8_t wire) {
        Action a = take(link.start(wire));
        assert(a.op == Op::DISCOVER_SERVICE);
        assert(a.start == 0x0001 && a.end == 0xFFFF);
        link.service_found(kSvcStart, kSvcEnd);
        a = take(link.service_done());
        assert(a.op == Op::DISCOVER_CHARACTERISTIC);
        assert(a.start == kSvcStart && a.end == kSvcEnd);
        link.characteristic_found(kValueHandle, kChrcWrite | 0x04);
        return take(link.characteristic_done());
    }
};

void writes_the_verdict_after_discovery() {
    Harness h;
    Action a = h.connect(kWireLinux);
    assert(a.op == Op::WRITE && a.handle == kValueHandle && a.value == kWireLinux);
    assert(!h.link.in_sync());
    assert(h.link.write_done(0).op == Op::NONE);
    assert(h.link.in_sync());
}

void an_unknown_verdict_is_written_too() {
    Harness h;
    Action a = h.connect(kWireUnknown);
    assert(a.op == Op::WRITE && a.value == kWireUnknown);
}

void a_keyboard_without_the_service_is_left_alone() {
    Link link;
    assert(link.start(kWireLinux).op == Op::DISCOVER_SERVICE);
    assert(link.service_done().op == Op::NONE);
    assert(link.unsupported());
    // Nothing the dongle later learns reaches it.
    assert(link.verdict_changed(kWireMacos).op == Op::NONE);
    assert(link.retry_timer().op == Op::NONE);
    assert(link.write_done(0).op == Op::NONE);
    assert(link.unsupported());
}

void a_service_without_a_writable_characteristic_is_unsupported() {
    Link link;
    link.start(kWireLinux);
    link.service_found(kSvcStart, kSvcEnd);
    assert(link.service_done().op == Op::DISCOVER_CHARACTERISTIC);
    link.characteristic_found(kValueHandle, 0x02);  // read only
    assert(link.characteristic_done().op == Op::NONE);
    assert(link.unsupported());

    Link none;
    none.start(kWireLinux);
    none.service_found(kSvcStart, kSvcEnd);
    none.service_done();
    assert(none.characteristic_done().op == Op::NONE);  // none found at all
    assert(none.unsupported());
}

void the_first_service_and_first_writable_characteristic_win() {
    Link link;
    link.start(kWireMacos);
    link.service_found(0x0010, 0x0014);
    link.service_found(0x0040, 0x0044);
    Action a = link.service_done();
    assert(a.start == 0x0010 && a.end == 0x0014);
    link.characteristic_found(0x0011, 0x02);  // not writable
    link.characteristic_found(0x0012, kChrcWrite);
    link.characteristic_found(0x0013, kChrcWrite);
    a = link.characteristic_done();
    assert(a.op == Op::WRITE && a.handle == 0x0012 && a.value == kWireMacos);
}

void a_verdict_change_writes_again() {
    Harness h;
    h.connect(kWireLinux);
    h.link.write_done(0);
    Action a = h.link.verdict_changed(kWireMacos);
    assert(a.op == Op::WRITE && a.value == kWireMacos && a.handle == kValueHandle);
    assert(!h.link.in_sync());
    assert(h.link.write_done(0).op == Op::NONE);
    assert(h.link.in_sync());
    // To unknown as well.
    a = h.link.verdict_changed(kWireUnknown);
    assert(a.op == Op::WRITE && a.value == kWireUnknown);
}

void an_unchanged_verdict_is_not_written_again() {
    Harness h;
    h.connect(kWireLinux);
    h.link.write_done(0);
    assert(h.link.verdict_changed(kWireLinux).op == Op::NONE);
}

void a_change_during_discovery_is_what_gets_written() {
    Link link;
    link.start(kWireLinux);
    assert(link.verdict_changed(kWireMacos).op == Op::NONE);
    link.service_found(kSvcStart, kSvcEnd);
    link.service_done();
    assert(link.verdict_changed(kWireUnknown).op == Op::NONE);
    link.characteristic_found(kValueHandle, kChrcWrite);
    Action a = link.characteristic_done();
    assert(a.op == Op::WRITE && a.value == kWireUnknown);
}

void a_change_during_a_write_is_written_after_it() {
    Harness h;
    Action a = h.connect(kWireLinux);
    assert(a.value == kWireLinux);
    assert(h.link.verdict_changed(kWireMacos).op == Op::NONE);  // one write at a time
    a = h.link.write_done(0);
    assert(a.op == Op::WRITE && a.value == kWireMacos);
    assert(h.link.write_done(0).op == Op::NONE);
    assert(h.link.in_sync());
}

void a_change_back_during_a_write_is_not_written_twice() {
    Harness h;
    h.connect(kWireLinux);
    h.link.verdict_changed(kWireMacos);
    h.link.verdict_changed(kWireLinux);  // back before the first write finished
    assert(h.link.write_done(0).op == Op::NONE);
    assert(h.link.in_sync());
}

void a_refusal_before_the_profile_exists_is_retried_with_a_delay() {
    Harness h;
    h.connect(kWireLinux);
    Action a = h.link.write_done(kAttUnlikely);
    assert(a.op == Op::WAIT && a.delay_ms == 500);
    assert(!h.link.in_sync());
    a = h.link.retry_timer();
    assert(a.op == Op::WRITE && a.value == kWireLinux && a.handle == kValueHandle);
    a = h.link.write_done(kAttUnlikely);
    assert(a.op == Op::WAIT && a.delay_ms == 1000);
    a = h.link.retry_timer();
    assert(a.op == Op::WRITE);
    assert(h.link.write_done(0).op == Op::NONE);  // the keyboard assigned the profile
    assert(h.link.in_sync());
    assert(h.link.retry().attempts() == 0);  // the budget is whole again
}

void the_retry_writes_the_latest_verdict() {
    Harness h;
    h.connect(kWireLinux);
    assert(h.link.write_done(kAttUnlikely).op == Op::WAIT);
    Action a = h.link.retry_timer();
    assert(a.op == Op::WRITE && a.value == kWireLinux);
    // The verdict changes while the retried write is in flight and is refused again:
    // the next attempt carries the new value, not the one that was refused.
    assert(h.link.verdict_changed(kWireMacos).op == Op::NONE);
    a = h.link.write_done(kAttUnlikely);
    assert(a.op == Op::WAIT);
    a = h.link.retry_timer();
    assert(a.op == Op::WRITE && a.value == kWireMacos);
}

// Refuse the write until only the last attempt of the budget is left in flight.
void refuse_until_the_last_attempt(Harness& h) {
    for (uint8_t i = 1; i < Retry::kMaxAttempts; i++) {
        assert(h.link.write_done(kAttUnlikely).op == Op::WAIT);
        assert(h.link.retry_timer().op == Op::WRITE);
    }
}

void a_change_during_the_last_attempt_is_not_lost() {
    Harness h;
    h.connect(kWireLinux);
    refuse_until_the_last_attempt(h);
    assert(h.link.verdict_changed(kWireMacos).op == Op::NONE);  // one write at a time
    Action a = h.link.write_done(kAttUnlikely);
    assert(!h.link.gave_up());
    assert(a.op == Op::WAIT && a.delay_ms == 500);  // a new value, a new budget
    a = h.link.retry_timer();
    assert(a.op == Op::WRITE && a.value == kWireMacos);
    assert(h.link.write_done(0).op == Op::NONE);
    assert(h.link.in_sync());
}

void a_change_during_the_last_discovery_attempt_is_not_lost() {
    Link link;
    link.start(kWireLinux);
    for (uint8_t i = 1; i < Retry::kMaxAttempts; i++) {
        assert(link.start_failed(true).op == Op::WAIT);
        assert(link.retry_timer().op == Op::DISCOVER_SERVICE);
    }
    assert(link.verdict_changed(kWireMacos).op == Op::NONE);
    Action a = link.start_failed(true);
    assert(!link.gave_up());
    assert(a.op == Op::WAIT && a.delay_ms == 500);
}

void the_same_verdict_again_does_not_refill_the_budget() {
    Harness h;
    h.connect(kWireLinux);
    refuse_until_the_last_attempt(h);
    assert(h.link.verdict_changed(kWireLinux).op == Op::NONE);
    assert(h.link.write_done(kAttUnlikely).op == Op::NONE);
    assert(h.link.gave_up());
}

void a_verdict_change_while_waiting_writes_at_once_with_a_fresh_budget() {
    Harness h;
    h.connect(kWireLinux);
    h.link.write_done(kAttUnlikely);
    h.link.retry_timer();
    h.link.write_done(kAttUnlikely);
    h.link.retry_timer();
    assert(h.link.write_done(kAttUnlikely).op == Op::WAIT);
    assert(h.link.retry().attempts() == 3);
    Action a = h.link.verdict_changed(kWireMacos);
    assert(a.op == Op::WRITE && a.value == kWireMacos);
    assert(h.link.retry().attempts() == 0);
    // The timer that was pending is now stale.
    assert(h.link.retry_timer().op == Op::NONE);
    assert(h.link.write_done(0).op == Op::NONE);
    assert(h.link.in_sync());
}

void it_gives_up_after_the_budget_and_stays_quiet() {
    Harness h;
    h.connect(kWireLinux);
    int writes = 1;
    Action a = h.link.write_done(kAttUnlikely);
    while (a.op == Op::WAIT) {
        a = h.link.retry_timer();
        assert(a.op == Op::WRITE);
        writes++;
        a = h.link.write_done(kAttUnlikely);
    }
    assert(writes == Retry::kMaxAttempts);
    assert(a.op == Op::NONE);
    assert(h.link.gave_up());
    assert(h.link.retry_timer().op == Op::NONE);
    assert(h.link.write_done(kAttUnlikely).op == Op::NONE);
}

void a_verdict_change_after_giving_up_starts_over() {
    Harness h;
    h.connect(kWireLinux);
    Action a = h.link.write_done(kAttUnlikely);
    while (a.op == Op::WAIT) {
        h.link.retry_timer();
        a = h.link.write_done(kAttUnlikely);
    }
    assert(h.link.gave_up());
    a = h.link.verdict_changed(kWireMacos);
    assert(a.op == Op::WRITE && a.value == kWireMacos && a.handle == kValueHandle);
    assert(h.link.retry().attempts() == 0);
    assert(h.link.write_done(0).op == Op::NONE);
    assert(h.link.in_sync());
}

void a_permanent_refusal_is_not_retried_and_not_restarted_by_a_change() {
    for (uint8_t err : { kAttInvalidAttributeLength, kAttValueNotAllowed, kAttWriteNotPermitted }) {
        Harness h;
        h.connect(kWireLinux);
        assert(h.link.write_done(err).op == Op::NONE);
        assert(h.link.refused());
        assert(h.link.verdict_changed(kWireMacos).op == Op::NONE);
        assert(h.link.retry_timer().op == Op::NONE);
    }
}

void a_reconnect_starts_over_after_a_refusal() {
    Harness h;
    h.connect(kWireLinux);
    h.link.write_done(kAttValueNotAllowed);
    assert(h.link.refused());
    assert(h.link.start(kWireLinux).op == Op::NONE);  // still the same connection
    h.link.disconnected();
    assert(h.link.start(kWireMacos).op == Op::DISCOVER_SERVICE);
    assert(!h.link.refused());
}

void a_busy_stack_is_waited_out_during_every_step() {
    // The stack refuses to start the service search.
    Link link;
    assert(link.start(kWireLinux).op == Op::DISCOVER_SERVICE);
    Action a = link.start_failed(true);
    assert(a.op == Op::WAIT && a.delay_ms == 500);
    assert(link.retry_timer().op == Op::DISCOVER_SERVICE);
    // ... and then the characteristic search.
    link.service_found(kSvcStart, kSvcEnd);
    assert(link.service_done().op == Op::DISCOVER_CHARACTERISTIC);
    a = link.start_failed(true);
    assert(a.op == Op::WAIT && a.delay_ms == 1000);
    // After a failed characteristic search the retry begins at the service again.
    assert(link.retry_timer().op == Op::DISCOVER_SERVICE);
    link.service_found(kSvcStart, kSvcEnd);
    link.service_done();
    link.characteristic_found(kValueHandle, kChrcWrite);
    a = link.characteristic_done();
    assert(a.op == Op::WRITE);
    // ... and the write itself.
    a = link.start_failed(true);
    assert(a.op == Op::WAIT);
    a = link.retry_timer();
    assert(a.op == Op::WRITE && a.handle == kValueHandle);
    assert(link.write_done(0).op == Op::NONE);
    assert(link.in_sync());
}

void a_stack_that_stays_busy_ends_in_giving_up() {
    Link link;
    link.start(kWireLinux);
    Action a = link.start_failed(true);
    int waits = 0;
    while (a.op == Op::WAIT) {
        waits++;
        assert(link.retry_timer().op == Op::DISCOVER_SERVICE);
        a = link.start_failed(true);
    }
    assert(waits == Retry::kMaxAttempts - 1);
    assert(link.gave_up());
    // A verdict change starts the search again.
    assert(link.verdict_changed(kWireMacos).op == Op::DISCOVER_SERVICE);
}

void losing_the_connection_ends_everything() {
    Harness h;
    h.connect(kWireLinux);
    assert(h.link.start_failed(false).op == Op::NONE);
    assert(h.link.dead());
    assert(h.link.verdict_changed(kWireMacos).op == Op::NONE);
    assert(h.link.retry_timer().op == Op::NONE);
    assert(h.link.write_done(0).op == Op::NONE);
    assert(h.link.service_done().op == Op::NONE);
    assert(h.link.characteristic_done().op == Op::NONE);

    Harness g;
    g.connect(kWireLinux);
    g.link.write_done(kAttUnlikely);
    g.link.disconnected();
    assert(g.link.retry_timer().op == Op::NONE);  // the timer fires after the link is gone
    assert(!g.link.active());
}

void a_reconnect_writes_the_verdict_again() {
    Harness h;
    h.connect(kWireLinux);
    h.link.write_done(0);
    assert(h.link.in_sync());
    h.link.disconnected();
    Action a = h.connect(kWireLinux);  // the same verdict: written again on every connect
    assert(a.op == Op::WRITE && a.value == kWireLinux);
}

void a_start_while_running_does_nothing() {
    Link link;
    assert(link.start(kWireLinux).op == Op::DISCOVER_SERVICE);
    assert(link.start(kWireMacos).op == Op::NONE);
    link.service_found(kSvcStart, kSvcEnd);
    link.service_done();
    link.characteristic_found(kValueHandle, kChrcWrite);
    assert(link.characteristic_done().value == kWireLinux);  // the first start's verdict stands
}

void late_results_after_the_step_are_ignored() {
    Link link;
    link.start(kWireLinux);
    link.service_found(kSvcStart, kSvcEnd);
    assert(link.service_done().op == Op::DISCOVER_CHARACTERISTIC);
    assert(link.service_done().op == Op::NONE);  // a second "done" does nothing
    link.service_found(0x0100, 0x0105);          // nor does a stray result
    link.characteristic_found(kValueHandle, kChrcWrite);
    assert(link.characteristic_done().op == Op::WRITE);
    assert(link.characteristic_done().op == Op::NONE);
}

}  // namespace

int main() {
    wire_value_pins_every_value();
    from_wire_pins_every_value_the_other_way();
    the_mapping_round_trips();
    the_uuids_are_the_protocols();
    retry_counts_attempts_and_gives_up();
    retry_reset_starts_over();
    total_wait_is_bounded();
    permanent_and_transient_errors();
    writes_the_verdict_after_discovery();
    an_unknown_verdict_is_written_too();
    a_keyboard_without_the_service_is_left_alone();
    a_service_without_a_writable_characteristic_is_unsupported();
    the_first_service_and_first_writable_characteristic_win();
    a_verdict_change_writes_again();
    an_unchanged_verdict_is_not_written_again();
    a_change_during_discovery_is_what_gets_written();
    a_change_during_a_write_is_written_after_it();
    a_change_back_during_a_write_is_not_written_twice();
    a_refusal_before_the_profile_exists_is_retried_with_a_delay();
    the_retry_writes_the_latest_verdict();
    a_change_during_the_last_attempt_is_not_lost();
    a_change_during_the_last_discovery_attempt_is_not_lost();
    the_same_verdict_again_does_not_refill_the_budget();
    a_verdict_change_while_waiting_writes_at_once_with_a_fresh_budget();
    it_gives_up_after_the_budget_and_stays_quiet();
    a_verdict_change_after_giving_up_starts_over();
    a_permanent_refusal_is_not_retried_and_not_restarted_by_a_change();
    a_reconnect_starts_over_after_a_refusal();
    a_busy_stack_is_waited_out_during_every_step();
    a_stack_that_stays_busy_ends_in_giving_up();
    losing_the_connection_ends_everything();
    a_reconnect_writes_the_verdict_again();
    a_start_while_running_does_nothing();
    late_results_after_the_step_are_ignored();
    return 0;
}
