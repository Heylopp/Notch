// Logic-only test of ble::Detector (spike rejection, 1.5 s consistency, hysteresis). It uses synthetic numbers to test the
// FILTER, it is NOT evidence that your hardware can separate notch contact from the desk -- calibration measures that.
#include "../BleHandoff.h"
#include <cassert>
#include <iostream>
int main() {
    ble::Detector d; ble::Band b; b.valid = true; b.enter = -52; b.leave = -58; b.windowS = 1.5;
    double t = 0; bool early = false;
    for (int i = 0; i < 40; ++i) { t += 0.25; d.push(t, -70 + (i % 4), 1); if (d.isNear(b, t)) early = true; }        // phone on the desk
    assert(!early);
    for (int i = 0; i < 40; ++i) { t += 0.25; d.push(t, (i % 8 == 0) ? -40 : -72, 1); if (d.isNear(b, t)) early = true; } // lone spikes
    assert(!early);
    double arrived = -1, t0 = t;
    for (int i = 0; i < 20; ++i) { t += 0.25; d.push(t, -45 + (i % 5) - 2, 1); if (d.isNear(b, t) && arrived < 0) arrived = t - t0; }
    std::cout << "arrived after " << arrived << " s\n"; assert(arrived >= 1.0 && arrived <= 2.2);
    bool left = false; for (int i = 0; i < 20; ++i) { t += 0.25; d.push(t, -72, 1); if (!d.isNear(b, t)) left = true; } assert(left);
    std::cout << "ble detector tests passed\n";
}
