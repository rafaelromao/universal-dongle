#include "verdict_led_pattern.h"

#include <cassert>
#include <initializer_list>

using namespace verdict_led;

namespace {

// The steps of a pattern as "D800 L400 D300 ..." would be unreadable; compare fields.
void expect(const Pattern& p, uint8_t index, bool on, uint16_t ms) {
    assert(index < p.count);
    assert(p.steps[index].on == on);
    assert(p.steps[index].ms == ms);
}

void linux_is_two_short_flashes() {
    const Pattern p = pattern_for(HOST_OS_LINUX);
    assert(p.count == 5);
    expect(p, 0, false, 800);   // dark lead-in
    expect(p, 1, true, 400);
    expect(p, 2, false, 300);
    expect(p, 3, true, 400);
    expect(p, 4, false, 1000);  // dark lead-out
    assert(p.flashes() == 2);
}

void macos_is_three_short_flashes() {
    const Pattern p = pattern_for(HOST_OS_MACOS);
    assert(p.flashes() == 3);
    expect(p, 0, false, 800);
    expect(p, 1, true, 400);
    expect(p, 2, false, 300);
    expect(p, 3, true, 400);
    expect(p, 4, false, 300);
    expect(p, 5, true, 400);
    expect(p, 6, false, 1000);
    assert(p.count == 7);
}

void unknown_is_one_long_flash() {
    const Pattern p = pattern_for(HOST_OS_UNKNOWN);
    assert(p.count == 3);
    assert(p.flashes() == 1);
    expect(p, 0, false, 800);
    expect(p, 1, true, 1500);
    expect(p, 2, false, 1000);
}

void anything_else_is_the_unknown_code() {
    const Pattern a = pattern_for(static_cast<enum host_os>(99));
    const Pattern b = pattern_for(HOST_OS_UNKNOWN);
    assert(a.count == b.count && a.flashes() == 1);
}

void every_code_starts_and_ends_dark() {
    for (host_os os : { HOST_OS_UNKNOWN, HOST_OS_LINUX, HOST_OS_MACOS }) {
        const Pattern p = pattern_for(os);
        assert(!p.steps[0].on && p.steps[0].ms >= 500);
        assert(!p.steps[p.count - 1].on && p.steps[p.count - 1].ms >= 500);
        assert(p.count <= kMaxSteps);
    }
}

void the_three_codes_differ_by_their_flash_count_or_length() {
    assert(pattern_for(HOST_OS_LINUX).flashes() == 2);
    assert(pattern_for(HOST_OS_MACOS).flashes() == 3);
    assert(pattern_for(HOST_OS_UNKNOWN).flashes() == 1);
    // Unknown's one flash is longer than any of the short ones.
    assert(kLongOnMs > 3 * kShortOnMs);
}

// ---- not to be mistaken for what the LED already does ----

void no_flash_is_as_short_as_a_connection_blink() {
    for (host_os os : { HOST_OS_UNKNOWN, HOST_OS_LINUX, HOST_OS_MACOS }) {
        const Pattern p = pattern_for(os);
        for (uint8_t i = 0; i < p.count; i++) {
            if (p.steps[i].on) {
                assert(p.steps[i].ms >= 4 * kConnectionBlinkMs);
            }
        }
    }
}

void a_code_is_finite_and_short_enough_to_wait_for() {
    for (host_os os : { HOST_OS_UNKNOWN, HOST_OS_LINUX, HOST_OS_MACOS }) {
        const uint32_t total = pattern_for(os).total_ms();
        assert(total < 5000);
        assert(total > 2000);
    }
    assert(pattern_for(HOST_OS_LINUX).total_ms() == 2900);
    assert(pattern_for(HOST_OS_MACOS).total_ms() == 3600);
    assert(pattern_for(HOST_OS_UNKNOWN).total_ms() == 3300);
}

void the_steady_enrollment_light_never_looks_like_a_code() {
    // Enrollment is steady on. A code is never on for more than its one long
    // flash, and is always dark at both ends, so a steady light that comes
    // back after it can only be the enrollment state resuming.
    for (host_os os : { HOST_OS_UNKNOWN, HOST_OS_LINUX, HOST_OS_MACOS }) {
        const Pattern p = pattern_for(os);
        for (uint8_t i = 0; i < p.count; i++) {
            if (p.steps[i].on) {
                assert(p.steps[i].ms <= kLongOnMs);
            }
        }
        assert(!p.steps[0].on && !p.steps[p.count - 1].on);
    }
}

// ---- the player ----

uint32_t play_to_the_end(Player& player, host_os os, uint8_t* flashes) {
    Step step = player.start(os);
    uint32_t total = step.ms;
    *flashes = step.on ? 1 : 0;
    while (player.advance(&step)) {
        total += step.ms;
        *flashes += step.on ? 1 : 0;
    }
    return total;
}

void the_player_walks_the_pattern_and_finishes() {
    for (host_os os : { HOST_OS_UNKNOWN, HOST_OS_LINUX, HOST_OS_MACOS }) {
        Player player;
        assert(!player.active());
        uint8_t flashes = 0;
        const uint32_t total = play_to_the_end(player, os, &flashes);
        assert(total == pattern_for(os).total_ms());
        assert(flashes == pattern_for(os).flashes());
        assert(!player.active());
    }
}

void the_first_step_is_the_dark_lead_in() {
    Player player;
    const Step first = player.start(HOST_OS_MACOS);
    assert(!first.on && first.ms == kLeadInMs);
    assert(player.active());
}

void a_finished_player_stays_finished() {
    Player player;
    uint8_t flashes;
    play_to_the_end(player, HOST_OS_LINUX, &flashes);
    Step step;
    assert(!player.advance(&step));
    assert(!player.advance(&step));
    assert(!player.active());
}

void a_new_verdict_restarts_from_the_dark_lead_in() {
    Player player;
    Step step = player.start(HOST_OS_UNKNOWN);
    assert(player.advance(&step) && step.on && step.ms == kLongOnMs);  // mid-flash
    step = player.start(HOST_OS_MACOS);                                 // the host changed
    assert(!step.on && step.ms == kLeadInMs);
    uint32_t total = step.ms;
    while (player.advance(&step)) {
        total += step.ms;
    }
    assert(total == pattern_for(HOST_OS_MACOS).total_ms());  // the whole new code, none of the old
}

void a_player_can_play_again_after_finishing() {
    Player player;
    uint8_t flashes;
    play_to_the_end(player, HOST_OS_LINUX, &flashes);
    assert(play_to_the_end(player, HOST_OS_MACOS, &flashes) == 3600 && flashes == 3);
}

}  // namespace

int main() {
    linux_is_two_short_flashes();
    macos_is_three_short_flashes();
    unknown_is_one_long_flash();
    anything_else_is_the_unknown_code();
    every_code_starts_and_ends_dark();
    the_three_codes_differ_by_their_flash_count_or_length();
    no_flash_is_as_short_as_a_connection_blink();
    a_code_is_finite_and_short_enough_to_wait_for();
    the_steady_enrollment_light_never_looks_like_a_code();
    the_player_walks_the_pattern_and_finishes();
    the_first_step_is_the_dark_lead_in();
    a_finished_player_stays_finished();
    a_new_verdict_restarts_from_the_dark_lead_in();
    a_player_can_play_again_after_finishing();
    return 0;
}
