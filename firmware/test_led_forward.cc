#include "led_forward.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <unordered_map>

using namespace led_forward;

namespace {

// Two connections, three reports each, up to 4 bytes: small enough to fill.
using Q = Queue<2, 3, 4>;
using W = Q::Write;

constexpr uint8_t kKeyboardLeds = 1;  // a ZMK keyboard's LED report ID

bool bytes_are(const W& w, std::initializer_list<uint8_t> expected) {
    return w.len == expected.size() && std::memcmp(w.data, expected.begin(), w.len) == 0;
}

// ---- which reports are LED reports ----

void led_usages_are_recognised_by_their_page() {
    assert(is_led_usage(0x00080001));  // Num Lock
    assert(is_led_usage(0x00080002));  // Caps Lock
    assert(is_led_usage(0x00080003));  // Scroll Lock
    assert(is_led_usage(0x00080004));  // Compose
    assert(is_led_usage(0x00080005));  // Kana
    assert(!is_led_usage(0x00010030));  // Generic Desktop X
    assert(!is_led_usage(0x00070004));  // Keyboard A
    assert(!is_led_usage(0xFF000001));  // vendor page: a gamepad's rumble, say
    assert(!is_led_usage(0x00000008));
}

void a_report_has_leds_if_any_usage_is_one() {
    std::unordered_map<uint32_t, int> leds{ { 0x00080001, 0 }, { 0x00080002, 0 } };
    assert(report_has_leds(leds));
    std::unordered_map<uint32_t, int> mixed{ { 0xFF000001, 0 }, { 0x00080005, 0 } };
    assert(report_has_leds(mixed));
    std::unordered_map<uint32_t, int> rumble{ { 0x000F0001, 0 }, { 0xFF000001, 0 } };
    assert(!report_has_leds(rumble));
    std::unordered_map<uint32_t, int> none;
    assert(!report_has_leds(none));
}

// ---- the first write on connect ----

void a_new_keyboard_is_written_the_zero_state_once() {
    Q q;
    W w;
    assert(q.next_wait_ms(0) == kNothingPending);
    assert(q.accept(0, kKeyboardLeds, 1));
    assert(q.next_wait_ms(0) == 0);
    assert(q.take(0, &w));
    assert(w.conn == 0 && w.report_id == kKeyboardLeds && bytes_are(w, { 0x00 }));
    assert(!q.take(0, &w));  // in flight: nothing more for this report
    assert(q.next_wait_ms(0) == kNothingPending);
    q.done(0, kKeyboardLeds, Result::OK, 5);
    assert(!q.take(10, &w));
    assert(q.next_wait_ms(10) == kNothingPending);
}

void the_engines_state_replaces_the_zero_state_when_it_comes_first() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    const uint8_t caps[] = { 0x02 };
    assert(q.set(0, kKeyboardLeds, caps, 1));
    assert(q.take(0, &w));
    assert(bytes_are(w, { 0x02 }));  // one write, the host's real state
    assert(!q.take(0, &w));
}

void the_engines_state_follows_the_zero_state_when_it_comes_second() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    assert(q.take(0, &w));
    assert(bytes_are(w, { 0x00 }));
    const uint8_t caps[] = { 0x02 };
    assert(q.set(0, kKeyboardLeds, caps, 1));
    assert(!q.take(1, &w));  // one write in flight per report
    q.done(0, kKeyboardLeds, Result::OK, 2);
    assert(q.take(2, &w));
    assert(bytes_are(w, { 0x02 }));
    q.done(0, kKeyboardLeds, Result::OK, 3);
    assert(q.next_wait_ms(3) == kNothingPending);
}

// ---- latest wins ----

void a_burst_ends_in_the_final_state() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    q.take(0, &w);  // the zero state is in flight
    for (uint8_t v : { 1, 3, 7, 5, 0x10 }) {  // the vim sync codes, say
        const uint8_t d[] = { v };
        q.set(0, kKeyboardLeds, d, 1);
    }
    q.done(0, kKeyboardLeds, Result::OK, 1);
    assert(q.take(1, &w));
    assert(bytes_are(w, { 0x10 }));
    q.done(0, kKeyboardLeds, Result::OK, 2);
    assert(!q.take(2, &w));  // nothing stale is left behind
}

void multi_byte_reports_are_kept_whole() {
    Q q;
    W w;
    q.accept(0, 2, 3);
    const uint8_t d[] = { 0x05, 0x00, 0x80 };
    assert(q.set(0, 2, d, 3));
    assert(q.take(0, &w));
    assert(bytes_are(w, { 0x05, 0x00, 0x80 }));
}

// ---- reports that are not forwarded ----

void a_report_that_was_not_accepted_is_dropped() {
    Q q;
    W w;
    const uint8_t d[] = { 1 };
    assert(!q.set(0, 9, d, 1));  // e.g. a gamepad's rumble report: never accepted
    assert(!q.take(0, &w));
    assert(!q.tracks(0, 9));
    q.accept(0, kKeyboardLeds, 1);
    assert(!q.set(1, kKeyboardLeds, d, 1));  // the other keyboard has none
    assert(q.tracks(0, kKeyboardLeds) && !q.tracks(1, kKeyboardLeds));
}

void a_report_of_the_wrong_size_is_dropped() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    q.take(0, &w);
    q.done(0, kKeyboardLeds, Result::OK, 0);
    const uint8_t d[] = { 1, 2 };
    assert(!q.set(0, kKeyboardLeds, d, 2));
    assert(!q.take(1, &w));
}

void what_cannot_be_tracked_is_refused() {
    Q q;
    assert(!q.accept(0, 1, 0));   // empty
    assert(!q.accept(0, 1, 5));   // longer than a slot holds
    assert(!q.accept(2, 1, 1));   // no such connection
    // The slots are one pool of kConns x kSlotsPerConn (6 here).
    for (uint8_t id = 1; id <= 3; id++) {
        assert(q.accept(0, id, 1));
        assert(q.accept(1, id, 1));
    }
    assert(!q.accept(0, 4, 1));   // none free
    assert(q.accept(0, 3, 1));    // a report that is already tracked is reused, not added
}

// ---- -EBUSY and friends ----

void a_busy_stack_is_waited_out_with_a_delay() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    const uint8_t d[] = { 0x04 };
    q.set(0, kKeyboardLeds, d, 1);
    assert(q.take(100, &w));
    q.done(0, kKeyboardLeds, Result::BUSY, 100);
    assert(!q.take(100, &w));  // not yet
    assert(q.next_wait_ms(100) == kRetryDelayMs);
    assert(q.next_wait_ms(110) == kRetryDelayMs - 10);
    assert(!q.take(119, &w));
    assert(q.take(120, &w));
    assert(bytes_are(w, { 0x04 }));  // the same state again
    q.done(0, kKeyboardLeds, Result::OK, 125);
    assert(q.next_wait_ms(125) == kNothingPending);
    assert(q.dropped() == 0);
}

void a_new_state_is_not_held_back_by_an_older_ones_delay() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    q.take(0, &w);
    q.done(0, kKeyboardLeds, Result::BUSY, 0);
    const uint8_t d[] = { 0x01 };
    q.set(0, kKeyboardLeds, d, 1);  // at t = 5, before the retry at 20
    assert(q.take(5, &w));
    assert(bytes_are(w, { 0x01 }));
}

void a_busy_answer_does_not_overwrite_a_newer_state() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    const uint8_t a[] = { 0x02 };
    q.set(0, kKeyboardLeds, a, 1);
    q.take(0, &w);  // 0x02 in flight
    const uint8_t b[] = { 0x00 };
    q.set(0, kKeyboardLeds, b, 1);  // the host cleared the LED meanwhile
    q.done(0, kKeyboardLeds, Result::BUSY, 1);
    assert(q.take(1 + kRetryDelayMs, &w));
    assert(bytes_are(w, { 0x00 }));  // the newer state, not the one that bounced
}

void it_gives_up_on_a_stack_that_stays_busy_and_a_change_starts_afresh() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    int64_t now = 0;
    int writes = 0;
    while (q.take(now, &w)) {
        writes++;
        q.done(0, kKeyboardLeds, Result::BUSY, now);
        now += kRetryDelayMs;
    }
    assert(writes == kMaxAttempts);
    assert(q.dropped() == 1);
    assert(q.next_wait_ms(now) == kNothingPending);
    const uint8_t d[] = { 0x02 };
    assert(q.set(0, kKeyboardLeds, d, 1));
    assert(q.take(now, &w));
    assert(bytes_are(w, { 0x02 }));
}

void a_report_that_no_longer_exists_is_forgotten() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    q.take(0, &w);
    q.done(0, kKeyboardLeds, Result::GONE, 0);
    assert(!q.tracks(0, kKeyboardLeds));
    const uint8_t d[] = { 0x01 };
    assert(!q.set(0, kKeyboardLeds, d, 1));
}

// ---- connection lifecycle ----

void forgetting_a_keyboard_drops_everything_of_it_including_what_is_in_flight() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    q.accept(1, kKeyboardLeds, 1);
    q.take(0, &w);  // keyboard 0's is in flight
    q.forget(0);
    assert(!q.tracks(0, kKeyboardLeds) && q.tracks(1, kKeyboardLeds));
    q.done(0, kKeyboardLeds, Result::OK, 1);  // the callback of the old link arrives late: ignored
    assert(q.take(1, &w));
    assert(w.conn == 1);
    assert(!q.take(1, &w));
}

void a_reconnect_is_written_the_zero_state_again() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    const uint8_t d[] = { 0x02 };
    q.set(0, kKeyboardLeds, d, 1);
    q.take(0, &w);
    q.done(0, kKeyboardLeds, Result::OK, 0);
    q.forget(0);
    q.accept(0, kKeyboardLeds, 1);  // the same connection index, a new session
    assert(q.take(1, &w));
    assert(bytes_are(w, { 0x00 }));  // not the old session's 0x02
}

void accepting_again_without_forgetting_starts_the_report_over() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    const uint8_t d[] = { 0x02 };
    q.set(0, kKeyboardLeds, d, 1);
    q.accept(0, kKeyboardLeds, 1);
    assert(q.take(0, &w));
    assert(bytes_are(w, { 0x00 }));
    assert(!q.take(0, &w));  // one slot, not two
}

void keyboards_are_independent() {
    Q q;
    W w;
    q.accept(0, kKeyboardLeds, 1);
    q.accept(1, kKeyboardLeds, 1);
    const uint8_t d[] = { 0x01 };
    q.set(1, kKeyboardLeds, d, 1);
    assert(q.take(0, &w) && w.conn == 0 && bytes_are(w, { 0x00 }));
    assert(q.take(0, &w) && w.conn == 1 && bytes_are(w, { 0x01 }));
    assert(!q.take(0, &w));
    // One keyboard's busy stack does not hold the other's write.
    q.done(0, kKeyboardLeds, Result::BUSY, 0);
    q.done(1, kKeyboardLeds, Result::OK, 0);
    assert(q.next_wait_ms(0) == kRetryDelayMs);
}

}  // namespace

int main() {
    led_usages_are_recognised_by_their_page();
    a_report_has_leds_if_any_usage_is_one();
    a_new_keyboard_is_written_the_zero_state_once();
    the_engines_state_replaces_the_zero_state_when_it_comes_first();
    the_engines_state_follows_the_zero_state_when_it_comes_second();
    a_burst_ends_in_the_final_state();
    multi_byte_reports_are_kept_whole();
    a_report_that_was_not_accepted_is_dropped();
    a_report_of_the_wrong_size_is_dropped();
    what_cannot_be_tracked_is_refused();
    a_busy_stack_is_waited_out_with_a_delay();
    a_new_state_is_not_held_back_by_an_older_ones_delay();
    a_busy_answer_does_not_overwrite_a_newer_state();
    it_gives_up_on_a_stack_that_stays_busy_and_a_change_starts_afresh();
    a_report_that_no_longer_exists_is_forgotten();
    forgetting_a_keyboard_drops_everything_of_it_including_what_is_in_flight();
    a_reconnect_is_written_the_zero_state_again();
    accepting_again_without_forgetting_starts_the_report_over();
    keyboards_are_independent();
    return 0;
}
