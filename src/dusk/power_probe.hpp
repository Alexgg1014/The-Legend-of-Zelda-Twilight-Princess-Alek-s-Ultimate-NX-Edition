#pragma once
// aleks2 (720p60 step 14): the console's power draw, for the performance tour, so two clock settings compare in
// battery as well as in frame rate. The battery's fuel gauge (MAX17050, I2C) is read by a background thread every
// 250 ms: average current and average cell voltage. A tour zone takes the difference of the running sums over its
// measurement window. Switch only; elsewhere available() is false and the sums stay 0.
#include <cstdint>

namespace dusk::power_probe {

struct Sums {
    std::uint64_t samples = 0;
    std::int64_t dischargeMicroWatts = 0;  // sum over samples of the discharge power (positive = drawing from battery)
    std::int64_t microAmps = 0;            // sum of the current, signed as the gauge (negative = discharging)
    std::int64_t microVolts = 0;           // sum of the cell voltage
    std::uint64_t chargingSamples = 0;     // samples with current flowing into the battery (on the charger)
};

// Starts the sampling thread once (later calls do nothing). Safe to call every tour.
void start();
// Whether the gauge answered (false until the first good read, or on other platforms).
bool available();
Sums sums();

}  // namespace dusk::power_probe
