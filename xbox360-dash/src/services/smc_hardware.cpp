#include "smc_hardware.h"

#include <cstdio>
#include <cstring>

#ifdef _XBOX
#include <xtl.h>
#include <winsockx.h>

extern "C" {
    VOID WINAPI HalSendSMCMessage(PVOID input, PVOID output);
}
#elif defined(__XSDK__)
#include <arpa/inet.h>
#include "xsdk/kernel.h"
#include "xsdk/net.h"

typedef void (*PFN_HalSendSMCMessage)(void* input, void* output);

static PFN_HalSendSMCMessage ResolveSmcSend() {
    static bool s_checked = false;
    static PFN_HalSendSMCMessage s_fn = NULL;
    if (!s_checked) {
        s_checked = true;
        HANDLE krnl = 0;
        if (XexGetModuleHandle("xboxkrnl.exe", &krnl) == 0 && krnl != 0) {
            void* proc = NULL;
            if (NT_SUCCESS(XexGetProcedureAddress(krnl, 41, &proc)) && proc != NULL) {
                s_fn = reinterpret_cast<PFN_HalSendSMCMessage>(proc);
            }
        }
    }
    return s_fn;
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
      target_cpu_c(75),
      target_gpu_c(75),
      target_edram_c(75) {}

SmcHardwareMonitor::SmcHardwareMonitor()
    : applied_fan_percent_(0) {}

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
    bool was_manual = policy_.manual_override;
    policy_.manual_override = policy.manual_override;
    policy_.manual_percent  = ClampSafeFanPercent(policy.manual_percent);
    policy_.target_cpu_c    = ClampTargetTempC(policy.target_cpu_c);
    policy_.target_gpu_c    = ClampTargetTempC(policy.target_gpu_c);
    policy_.target_edram_c  = ClampTargetTempC(policy.target_edram_c);

    if (policy_.manual_override) {
        ApplyFanSpeedPercent(policy_.manual_percent, true);
    } else if (was_manual) {
        RestoreSystemAutoFan();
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
#if defined(_XBOX) || defined(__XSDK__)
    u8 tx[16];
    u8 rx[16];
    std::memset(tx, 0, sizeof(tx));
    std::memset(rx, 0, sizeof(rx));
    tx[0] = 0x07; // SMC Query Temperatures

#ifdef _XBOX
    HalSendSMCMessage(tx, rx);
#else
    PFN_HalSendSMCMessage smc_send = ResolveSmcSend();
    if (!smc_send) {
        out_t.sensors_valid = false;
        return false;
    }
    smc_send(tx, rx);
#endif

    // Xbox 360 SMC 0x07 response: rx[0] = 0x07 echo, followed by four 16-bit little-endian 8.8 fixed-point temps:
    // CPU = rx[1..2], GPU = rx[3..4], eDRAM = rx[5..6], Case/Motherboard = rx[7..8]
    out_t.cpu_temp_c   = static_cast<float>(static_cast<u16>(rx[1]) | (static_cast<u16>(rx[2]) << 8)) / 256.0f;
    out_t.gpu_temp_c   = static_cast<float>(static_cast<u16>(rx[3]) | (static_cast<u16>(rx[4]) << 8)) / 256.0f;
    out_t.edram_temp_c = static_cast<float>(static_cast<u16>(rx[5]) | (static_cast<u16>(rx[6]) << 8)) / 256.0f;
    out_t.case_temp_c  = static_cast<float>(static_cast<u16>(rx[7]) | (static_cast<u16>(rx[8]) << 8)) / 256.0f;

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
#elif defined(__XSDK__)
    MM_QUERY_STATISTICS_RESULT stats;
    std::memset(&stats, 0, sizeof(stats));
    stats.size = sizeof(stats);
    if (NT_SUCCESS(MmQueryStatistics(&stats))) {
        out_t.ram_total_mb = static_cast<u32>((static_cast<u64>(stats.total_physical_pages) * 4096ULL) / (1024ULL * 1024ULL));
        out_t.ram_free_mb  = static_cast<u32>((static_cast<u64>(stats.title.available_pages) * 4096ULL) / (1024ULL * 1024ULL));
    } else {
        out_t.ram_total_mb = 512;
        out_t.ram_free_mb  = 256;
    }

    struct in_addr addr;
    std::memset(&addr, 0, sizeof(addr));
    if (xsdk_net_address(&addr) == 0 && addr.s_addr != 0) {
        char ip_buf[32];
        if (inet_ntop(AF_INET, &addr, ip_buf, sizeof(ip_buf))) {
            out_t.ip_address = ip_buf;
        } else {
            out_t.ip_address = "No Link";
        }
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

#if defined(_XBOX) || defined(__XSDK__)
    u8 tx[16];
    std::memset(tx, 0, sizeof(tx));
    // Primary CPU/chassis fan (0x89)
    tx[0] = 0x89;
    tx[1] = static_cast<u8>(safe_pct | 0x80);
#ifdef _XBOX
    HalSendSMCMessage(tx, NULL);
#else
    PFN_HalSendSMCMessage smc_send = ResolveSmcSend();
    if (!smc_send) {
        (void)manual_mode;
        return false;
    }
    smc_send(tx, NULL);
#endif

    // Secondary GPU fan (0x94) for dual-fan Xenon/Zephyr/Falcon/Jasper motherboards
    std::memset(tx, 0, sizeof(tx));
    tx[0] = 0x94;
    tx[1] = static_cast<u8>(safe_pct | 0x80);
#ifdef _XBOX
    HalSendSMCMessage(tx, NULL);
#else
    smc_send(tx, NULL);
#endif
    (void)manual_mode;
#else
    (void)manual_mode;
#endif
    return true;
}

bool SmcHardwareMonitor::RestoreSystemAutoFan() {
    applied_fan_percent_ = 0; // 0 = Xbox 360 hardware SMC auto control
#if defined(_XBOX) || defined(__XSDK__)
    u8 tx[16];
    std::memset(tx, 0, sizeof(tx));
    tx[0] = 0x89;
    tx[1] = 0x00; // < 0x80 returns control to the stock Xbox 360 SMC thermal curve
#ifdef _XBOX
    HalSendSMCMessage(tx, NULL);
#else
    PFN_HalSendSMCMessage smc_send = ResolveSmcSend();
    if (!smc_send) return false;
    smc_send(tx, NULL);
#endif
    std::memset(tx, 0, sizeof(tx));
    tx[0] = 0x94;
    tx[1] = 0x00;
#ifdef _XBOX
    HalSendSMCMessage(tx, NULL);
#else
    smc_send(tx, NULL);
#endif
#endif
    return true;
}

HardwareTelemetry SmcHardwareMonitor::Poll() {
    HardwareTelemetry t;
    ReadSmcTemperatures(t);
    ReadMemoryAndNetwork(t);

    // IMPORTANT: Never override the Xbox 360's quiet built-in SMC hardware fan controller
    // unless the user explicitly enabled manual fan override in Hardware Settings.
    // (Forcing aggressive software target temps causes Xbox 360 Slims idling at ~72C to ramp to 100%!)
    if (policy_.manual_override) {
        int want_fan = ClampSafeFanPercent(policy_.manual_percent);
        if (want_fan != applied_fan_percent_) {
            ApplyFanSpeedPercent(want_fan, true);
        }
    }

    t.active_fan_percent  = policy_.manual_override ? applied_fan_percent_ : 0;
    t.manual_fan_override = policy_.manual_override;
    latest_ = t;
    return latest_;
}

} // namespace c360
