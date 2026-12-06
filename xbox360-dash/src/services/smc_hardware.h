#ifndef C360_SERVICES_SMC_HARDWARE_H
#define C360_SERVICES_SMC_HARDWARE_H

#include "core/config.h"

#include <string>

namespace c360 {

// Safe fan bounds so console thermal protection can never be defeated (fan can never be set to 0%)
static const int kSmcMinSafeFanPercent = 35;
static const int kSmcMaxFanPercent     = 100;
static const int kSmcMinTargetTempC    = 45;
static const int kSmcMaxTargetTempC    = 80;

struct HardwareTelemetry {
    float cpu_temp_c;
    float gpu_temp_c;
    float edram_temp_c;
    float case_temp_c;
    u32 ram_total_mb;
    u32 ram_free_mb;
    std::string ip_address;
    int active_fan_percent;     // Current applied fan speed % (0 = SMC hardware auto)
    bool manual_fan_override;
    bool sensors_valid;

    HardwareTelemetry();
};

struct FanPolicy {
    bool manual_override;
    int manual_percent;         // Clamped [35..100]
    int target_cpu_c;           // Clamped [45..80]
    int target_gpu_c;           // Clamped [45..80]
    int target_edram_c;         // Clamped [45..80]

    FanPolicy();
};

class SmcHardwareMonitor {
public:
    SmcHardwareMonitor();

    // Clamps and applies fan policy (syncs from DashboardSettings)
    void SetFanPolicy(const FanPolicy& policy);
    const FanPolicy& GetFanPolicy() const { return policy_; }

    // Queries SMC temperatures, memory status, and LAN IPv4 address, then steps fan controller
    // safe to call once per ~60 frames (1 Hz) from main loop.
    HardwareTelemetry Poll();

    // Pure calculation helper: computes target-temperature curve fan % for given temps & policy
    static int ComputeTargetCurveFanPercent(
        const HardwareTelemetry& temps,
        const FanPolicy& policy,
        int prev_fan_percent
    );

    // Safe clamping helpers
    static int ClampSafeFanPercent(int percent);
    static int ClampTargetTempC(int temp_c);

    // Direct hardware fan apply (enforces kSmcMinSafeFanPercent when manual=true)
    bool ApplyFanSpeedPercent(int percent, bool manual_mode);

    // Hands fan control back to the Xbox 360 hardware SMC auto curve (quiet stock behavior)
    bool RestoreSystemAutoFan();

    // Last polled telemetry snapshot
    const HardwareTelemetry& Latest() const { return latest_; }

private:
    FanPolicy policy_;
    HardwareTelemetry latest_;
    int applied_fan_percent_;

    bool ReadSmcTemperatures(HardwareTelemetry& out_t);
    void ReadMemoryAndNetwork(HardwareTelemetry& out_t);
};

} // namespace c360

#endif // C360_SERVICES_SMC_HARDWARE_H
