#include "smc_hardware.h"

#include <cstdio>
#include <cstring>

#ifdef _XBOX
#include <xtl.h>
#include <winsockx.h>

extern "C" {
    VOID WINAPI HalSendSMCMessage(PVOID input, PVOID output);
}
#endif

namespace c360 {

HardwareTelemetry::HardwareTelemetry()
    : cpu_temp_c(0.0f),
      gpu_temp_c(0.0f),
      edram_temp_c(0.0f),
      case_temp_c(0.0f),
      ram_total_mb(512),
      ram_free_mb(384),
      ip_address("0.0.0.0"),
      active_fan_percent(50),
      manual_fan_override(false),
      sensors_valid(false) {}

FanPolicy::FanPolicy()
    : manual_override(false),
      manual_percent(55),
      target_cpu_c(65),
      target_gpu_c(65),
      target_edram_c(65) {}

SmcHardwareMonitor::SmcHardwareMonitor()
    : applied_fan_percent_(50) {}

int SmcHardwareMonitor::ClampSafeFanPercent(int percent) {
    if (percent < kSmcMinSafeFanPercent) return kSmcMinSafeFanPercent;
    if (percent > kSmcMaxFanPercent)     return kSmcMaxFanPercent;
    return percent;
}

int SmcHardwareMonitor::ClampTargetTempC(int temp_c) {
    if (temp_c < kSmcMinTargetTempC) return kSmcMinTargetTempC;
    if (temp_c > kSmcMaxTargetTempC) return kSmcMaxTargetTempC;
    return temp_c;
}

void SmcHardwareMonitor::SetFanPolicy(const FanPolicy& policy) {
    policy_.manual_override = policy.manual_override;
    policy_.manual_percent  = ClampSafeFanPercent(policy.manual_percent);
    policy_.target_cpu_c    = ClampTargetTempC(policy.target_cpu_c);
    policy_.target_gpu_c    = ClampTargetTempC(policy.target_gpu_c);
    policy_.target_edram_c  = ClampTargetTempC(policy.target_edram_c);

    if (policy_.manual_override) {
        ApplyFanSpeedPercent(policy_.manual_percent, true);
    }
}

int SmcHardwareMonitor::ComputeTargetCurveFanPercent(
    const HardwareTelemetry& temps,
    const FanPolicy& policy,
    int prev_fan_percent
) {
    if (policy.manual_override) {
        return ClampSafeFanPercent(policy.manual_percent);
    }

    int cur = ClampSafeFanPercent(prev_fan_percent);
    if (!temps.sensors_valid) {
        return cur;
    }

    float over_cpu   = temps.cpu_temp_c   - static_cast<float>(ClampTargetTempC(policy.target_cpu_c));
    float over_gpu   = temps.gpu_temp_c   - static_cast<float>(ClampTargetTempC(policy.target_gpu_c));
    float over_edram = temps.edram_temp_c - static_cast<float>(ClampTargetTempC(policy.target_edram_c));

    float max_over = over_cpu;
    if (over_gpu   > max_over) max_over = over_gpu;
    if (over_edram > max_over) max_over = over_edram;

    // Emergency thermal guard above 82C -> immediate 100% fan
    if (temps.cpu_temp_c >= 82.0f || temps.gpu_temp_c >= 82.0f || temps.edram_temp_c >= 82.0f) {
        return kSmcMaxFanPercent;
    }

    // Proportional step with hysteresis band (-2.5C to +0.5C holds steady to avoid fan hunting)
    if (max_over >= 6.0f) {
        cur += 10;
    } else if (max_over >= 2.5f) {
        cur += 5;
    } else if (max_over >= 0.5f) {
        cur += 2;
    } else if (max_over <= -5.0f) {
        cur -= 3;
    } else if (max_over <= -2.5f) {
        cur -= 1;
    }

    return ClampSafeFanPercent(cur);
}

bool SmcHardwareMonitor::ReadSmcTemperatures(HardwareTelemetry& out_t) {
#ifdef _XBOX
    u8 tx[16];
    u8 rx[16];
    std::memset(tx, 0, sizeof(tx));
    std::memset(rx, 0, sizeof(rx));
    tx[0] = 0x07; // SMC Query Temperatures

    HalSendSMCMessage(tx, rx);

    // 8.8 fixed-point little-endian readings: low byte = fraction/256, high byte = integer C
    out_t.cpu_temp_c   = static_cast<float>(static_cast<u16>(rx[2]) | (static_cast<u16>(rx[3]) << 8)) / 256.0f;
    out_t.gpu_temp_c   = static_cast<float>(static_cast<u16>(rx[4]) | (static_cast<u16>(rx[5]) << 8)) / 256.0f;
    out_t.edram_temp_c = static_cast<float>(static_cast<u16>(rx[6]) | (static_cast<u16>(rx[7]) << 8)) / 256.0f;
    out_t.case_temp_c  = static_cast<float>(static_cast<u16>(rx[8]) | (static_cast<u16>(rx[9]) << 8)) / 256.0f;

    out_t.sensors_valid = (out_t.cpu_temp_c > 5.0f && out_t.cpu_temp_c < 115.0f);
    return out_t.sensors_valid;
#else
    // Deterministic simulated readings for Win32/POSIX preview & automated tests
    out_t.cpu_temp_c   = 54.5f;
    out_t.gpu_temp_c   = 52.0f;
    out_t.edram_temp_c = 49.5f;
    out_t.case_temp_c  = 35.5f;
    out_t.sensors_valid = true;
    return true;
#endif
}

void SmcHardwareMonitor::ReadMemoryAndNetwork(HardwareTelemetry& out_t) {
#ifdef _XBOX
    MEMORYSTATUS ms;
    std::memset(&ms, 0, sizeof(ms));
    ms.dwLength = sizeof(ms);
    GlobalMemoryStatus(&ms);
    out_t.ram_total_mb = static_cast<u32>(ms.dwTotalPhys / (1024 * 1024));
    out_t.ram_free_mb  = static_cast<u32>(ms.dwAvailPhys / (1024 * 1024));

    XNADDR xn;
    std::memset(&xn, 0, sizeof(xn));
    DWORD status = XNetGetTitleXnAddr(&xn);
    if (status != XNET_GET_XNADDR_PENDING && status != XNET_GET_XNADDR_NONE && xn.ina.s_addr != 0) {
        u32 ip = xn.ina.s_addr;
        // Xbox 360 is big-endian; ina.S_un.S_un_b gives network-order octets directly
        char ip_buf[32];
        C360_SNPRINTF(
            ip_buf, sizeof(ip_buf), "%u.%u.%u.%u",
            static_cast<unsigned int>(xn.ina.S_un.S_un_b.s_b1),
            static_cast<unsigned int>(xn.ina.S_un.S_un_b.s_b2),
            static_cast<unsigned int>(xn.ina.S_un.S_un_b.s_b3),
            static_cast<unsigned int>(xn.ina.S_un.S_un_b.s_b4)
        );
        (void)ip;
        out_t.ip_address = ip_buf;
    } else {
        out_t.ip_address = "No Link";
    }
#else
    out_t.ram_total_mb = 512;
    out_t.ram_free_mb  = 392;
    out_t.ip_address   = "127.0.0.1";
#endif
}

bool SmcHardwareMonitor::ApplyFanSpeedPercent(int percent, bool manual_mode) {
    int safe_pct = ClampSafeFanPercent(percent);
    applied_fan_percent_ = safe_pct;

#ifdef _XBOX
    u8 tx[16];
    std::memset(tx, 0, sizeof(tx));
    // Primary CPU/chassis fan (0x89)
    tx[0] = 0x89;
    tx[1] = manual_mode ? static_cast<u8>(safe_pct | 0x80) : static_cast<u8>(safe_pct | 0x80);
    HalSendSMCMessage(tx, NULL);

    // Secondary GPU fan (0x94) for dual-fan Xenon/Zephyr/Falcon/Jasper motherboards
    std::memset(tx, 0, sizeof(tx));
    tx[0] = 0x94;
    tx[1] = static_cast<u8>(safe_pct | 0x80);
    HalSendSMCMessage(tx, NULL);
    (void)manual_mode;
#else
    (void)manual_mode;
#endif
    return true;
}

HardwareTelemetry SmcHardwareMonitor::Poll() {
    HardwareTelemetry t;
    ReadSmcTemperatures(t);
    ReadMemoryAndNetwork(t);

    int next_fan = ComputeTargetCurveFanPercent(t, policy_, applied_fan_percent_);
    if (next_fan != applied_fan_percent_ || policy_.manual_override) {
        ApplyFanSpeedPercent(next_fan, policy_.manual_override);
    }

    t.active_fan_percent  = applied_fan_percent_;
    t.manual_fan_override = policy_.manual_override;
    latest_ = t;
    return latest_;
}

} // namespace c360
