// SPDX-License-Identifier: MIT
#include "hud_relay.h"

#include <assert.h>

int main() {
    uint8_t layers[] = {0xa5, 0x5a, 1, 1, 4, 2, 0, 0, 0, 0xf7};
    uint8_t press[] = {0xa5, 0x5a, 1, 2, 2, 15, 1, 0x59};
    layers[9] = hud::crc8(layers + 2, 7);
    press[7] = hud::crc8(press + 2, 5);
    assert(hud::valid(layers, sizeof(layers)));
    assert(hud::valid(press, sizeof(press)));
    assert(!hud::valid(nullptr, sizeof(layers)));
    assert(!hud::valid(layers, 9));
    layers[9] ^= 1;
    assert(!hud::valid(layers, sizeof(layers)));
    layers[9] ^= 1;
    press[3] = 3;  // Legacy key snapshots are never forwarded.
    press[7] = hud::crc8(press + 2, 5);
    assert(!hud::valid(press, sizeof(press)));
    press[3] = 2;
    press[6] = 2;  // Unsupported position state.
    press[7] = hud::crc8(press + 2, 5);
    assert(!hud::valid(press, sizeof(press)));
    press[6] = 1;
    press[7] = hud::crc8(press + 2, 5);

    hud::Source source;
    assert(!source.accept(1, layers, sizeof(layers), 0));
    source.update(2, 10);
    assert(!source.accept(1, press, sizeof(press), 10));
    assert(!source.accept(0, layers, sizeof(layers), 10));
    assert(source.accept(1, layers, sizeof(layers), 10));
    assert(source.accept(1, press, sizeof(press), 11));
    assert(!source.expired(10 + hud::kSourceTimeoutMs - 1));
    assert(source.expired(10 + hud::kSourceTimeoutMs));
    assert(!source.accept(1, press, sizeof(press), 10 + hud::kSourceTimeoutMs));
    assert(source.accept(1, layers, sizeof(layers), 10 + hud::kSourceTimeoutMs));
    source.update(3, 7000);
    assert(!source.accept(1, layers, sizeof(layers), 7001));
    assert(!source.accept(0, layers, sizeof(layers), 7001));
    source.update(1, 7002);
    assert(!source.accept(0, press, sizeof(press), 7003));
    assert(source.accept(0, layers, sizeof(layers), 7004));
    source.update(0, 7100);
    assert(!source.accept(0, press, sizeof(press), 7101));
}
