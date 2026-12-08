// aleks2 (720p60 step 14): see power_probe.hpp.
#include "dusk/power_probe.hpp"

#include <atomic>

#ifdef __SWITCH__
#include <switch.h>

#include "dusk/logging.h"
#endif

namespace dusk::power_probe {
namespace {
std::atomic<bool> g_started{false};
std::atomic<bool> g_available{false};
std::atomic<std::uint64_t> g_samples{0};
std::atomic<std::int64_t> g_dischargeUw{0};
std::atomic<std::int64_t> g_ua{0};
std::atomic<std::int64_t> g_uv{0};
std::atomic<std::uint64_t> g_charging{0};

#ifdef __SWITCH__
constexpr borealis::Log Log{"dusk::power"};

// MAX17050 registers (datasheet): AvgCurrent 0x0B (signed, 1.5625 uV / (Rsense x CGain) per LSB; the Switch's sense
// resistor is 5 mOhm and its board current gain 2, as in Hekate's and Status Monitor's max17050.h, so 156.25 uA per
// LSB; positive = charging), AvgVCell 0x19 (78.125 uV per LSB). 720p60 step 17: builds 720p60-20 to -23 left the gain
// out and reported current and power twice too high.
constexpr std::uint8_t kAvgCurrent = 0x0B;
constexpr std::uint8_t kAvgVCell = 0x19;

bool read_reg(I2cSession& s, std::uint8_t reg, std::uint16_t& out) {
    if (R_FAILED(i2csessionSendAuto(&s, &reg, sizeof reg, I2cTransactionOption_All))) {
        return false;
    }
    std::uint16_t value = 0;
    if (R_FAILED(i2csessionReceiveAuto(&s, &value, sizeof value, I2cTransactionOption_All))) {
        return false;
    }
    out = value;
    return true;
}

void sample_loop(void*) {
    if (R_FAILED(i2cInitialize())) {
        Log.warn("power probe: i2c unavailable; no power figures in the tour");
        return;
    }
    I2cSession s{};
    if (R_FAILED(i2cOpenSession(&s, I2cDevice_Max17050))) {
        Log.warn("power probe: cannot open the fuel gauge; no power figures in the tour");
        i2cExit();
        return;
    }
    bool logged = false;
    while (true) {
        std::uint16_t rawI = 0, rawV = 0;
        if (read_reg(s, kAvgCurrent, rawI) && read_reg(s, kAvgVCell, rawV)) {
            const std::int64_t ua = static_cast<std::int64_t>(static_cast<std::int16_t>(rawI)) * 15625 / 100;
            const std::int64_t uv = static_cast<std::int64_t>(rawV) * 78125 / 1000;
            const std::int64_t dischargeUw = ua < 0 ? (-ua) * uv / 1000000 : 0;
            g_ua.fetch_add(ua, std::memory_order_relaxed);
            g_uv.fetch_add(uv, std::memory_order_relaxed);
            g_dischargeUw.fetch_add(dischargeUw, std::memory_order_relaxed);
            if (ua > 0) {
                g_charging.fetch_add(1, std::memory_order_relaxed);
            }
            g_samples.fetch_add(1, std::memory_order_release);
            g_available.store(true, std::memory_order_relaxed);
            if (!logged) {
                logged = true;
                Log.info("power probe: fuel gauge read: {:.0f} mA at {:.3f} V", static_cast<double>(ua) / 1000.0,
                         static_cast<double>(uv) / 1e6);
            }
        }
        svcSleepThread(250'000'000);
    }
}
Thread g_thread;
#endif
}  // namespace

void start() {
#ifdef __SWITCH__
    if (g_started.exchange(true)) {
        return;
    }
    // Runs for the session: a read every 250 ms, a few microseconds each. A libnx thread, not std::thread: step 14's
    // first build crashed in ~thread (std::terminate) on Run Performance Tour. Low priority, off the game's core, like
    // the log flusher (logging.cpp).
    if (R_FAILED(threadCreate(&g_thread, sample_loop, nullptr, nullptr, 32 * 1024, 0x3B, -2))) {
        Log.warn("power probe: cannot create its thread; no power figures in the tour");
        return;
    }
    if (R_FAILED(threadStart(&g_thread))) {
        threadClose(&g_thread);
        Log.warn("power probe: cannot start its thread; no power figures in the tour");
    }
#endif
}

bool available() { return g_available.load(std::memory_order_relaxed); }

Sums sums() {
    Sums s;
    s.samples = g_samples.load(std::memory_order_acquire);
    s.dischargeMicroWatts = g_dischargeUw.load(std::memory_order_relaxed);
    s.microAmps = g_ua.load(std::memory_order_relaxed);
    s.microVolts = g_uv.load(std::memory_order_relaxed);
    s.chargingSamples = g_charging.load(std::memory_order_relaxed);
    return s;
}

}  // namespace dusk::power_probe
