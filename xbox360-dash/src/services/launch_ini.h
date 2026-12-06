#ifndef C360_SERVICES_LAUNCH_INI_H
#define C360_SERVICES_LAUNCH_INI_H

#include "core/config.h"

#include <string>
#include <vector>

namespace c360 {

struct LiveSafetyReport {
    bool is_safe;               // True ONLY when liveblock=true, livestrong=true, AND noupdater=true
    bool liveblock_ok;
    bool livestrong_ok;
    bool noupdater_ok;
    std::string badge_text;     // "LIVE BLOCKED" or "LIVE UNBLOCKED!"
    std::string summary;

    LiveSafetyReport()
        : is_safe(false), liveblock_ok(false), livestrong_ok(false), noupdater_ok(false) {}
};

// Comment- and order-preserving DashLaunch launch.ini document & editor.
// Always creates a .bak backup before overwriting an existing launch.ini.
// Enforces perfected Xbox Live anti-ban defaults (liveblock + livestrong + noupdater + signnotice)
// and full Aurora/DashLaunch patch parity (contpatch, xblapatch, licpatch, fakelive, pingpatch, autoswap, xhttp).
class LaunchIniDocument {
public:
    LaunchIniDocument();

    // Locates launch.ini across mounted drives (Hdd1:, Usb0:, Usb1:, Usb2:, IntMu:)
    static std::string FindLaunchIniOnDrives(const std::vector<MountedDriveInfo>& drives);

    bool Load(const std::string& path);
    bool ParseText(const std::string& text);
    std::string Serialize() const;

    // Saves atomically; backs up existing launch.ini -> launch.ini.bak first.
    bool Save(const std::string& path, std::string& out_backup_path) const;

    // Evaluates Xbox Live anti-ban protection status (liveblock + livestrong + noupdater)
    LiveSafetyReport EvaluateLiveSafety() const;

    // 1-click anti-ban hardening: forces liveblock=true, livestrong=true, noupdater=true,
    // signnotice=true, xhttp=true, and enables standard Aurora convenience patches if unset.
    void ApplyHardenedAntiBanDefaults();

    // Generic section/key getters & setters (case-insensitive matching, preserves unknown keys & comments)
    std::string GetValue(const std::string& section, const std::string& key, const std::string& default_val = "") const;
    bool GetBool(const std::string& section, const std::string& key, bool default_val = false) const;
    void SetValue(const std::string& section, const std::string& key, const std::string& value);
    void SetBool(const std::string& section, const std::string& key, bool value);

    // High-level DashLaunch convenience accessors
    std::string DefaultBootPath() const { return GetValue("Paths", "Default", ""); }
    void SetDefaultBootPath(const std::string& path) { SetValue("Paths", "Default", path); }

    std::string GetPlugin(int slot_1_to_5) const;
    void SetPlugin(int slot_1_to_5, const std::string& path);

    // Anti-Ban & System Safety
    bool LiveBlock() const   { return GetBool("Settings", "liveblock", true); }
    bool LiveStrong() const  { return GetBool("Settings", "livestrong", false); }
    bool NoUpdater() const   { return GetBool("Settings", "noupdater", true); }
    bool SignNotice() const  { return GetBool("Settings", "signnotice", true); }
    bool XHttp() const       { return GetBool("Settings", "xhttp", true); }

    // Aurora / DashLaunch Content, XBLA, License, FakeLive, System Link & Multi-Disc Patches
    bool ContPatch() const   { return GetBool("Settings", "contpatch", true); }
    bool XblaPatch() const   { return GetBool("Settings", "xblapatch", true); }
    bool LicPatch() const    { return GetBool("Settings", "licpatch", true); }
    bool FakeLive() const    { return GetBool("Settings", "fakelive", false); }
    bool PingPatch() const   { return GetBool("Settings", "pingpatch", true); }
    bool AutoSwap() const    { return GetBool("Settings", "autoswap", true); }
    bool DevLink() const     { return GetBool("Settings", "devlink", false); }
    bool NxeMini() const     { return GetBool("Settings", "nxemini", true); }
    bool FatalReboot() const { return GetBool("Settings", "fatalreboot", true); }
    bool FatalFreeze() const { return GetBool("Settings", "fatalfreeze", false); }

    void SetLiveBlock(bool v)   { SetBool("Settings", "liveblock", v); }
    void SetLiveStrong(bool v)  { SetBool("Settings", "livestrong", v); }
    void SetNoUpdater(bool v)   { SetBool("Settings", "noupdater", v); }
    void SetSignNotice(bool v)  { SetBool("Settings", "signnotice", v); }
    void SetXHttp(bool v)       { SetBool("Settings", "xhttp", v); }
    void SetContPatch(bool v)   { SetBool("Settings", "contpatch", v); }
    void SetXblaPatch(bool v)   { SetBool("Settings", "xblapatch", v); }
    void SetLicPatch(bool v)    { SetBool("Settings", "licpatch", v); }
    void SetFakeLive(bool v)    { SetBool("Settings", "fakelive", v); }
    void SetPingPatch(bool v)   { SetBool("Settings", "pingpatch", v); }
    void SetAutoSwap(bool v)    { SetBool("Settings", "autoswap", v); }
    void SetDevLink(bool v)     { SetBool("Settings", "devlink", v); }
    void SetNxeMini(bool v)     { SetBool("Settings", "nxemini", v); }
    void SetFatalReboot(bool v) { SetBool("Settings", "fatalreboot", v); }
    void SetFatalFreeze(bool v) { SetBool("Settings", "fatalfreeze", v); }

    const std::string& SourcePath() const { return source_path_; }
    bool LoadedFromDisk() const { return loaded_from_disk_; }

private:
    struct IniLine {
        enum Kind {
            LINE_RAW = 0,
            LINE_SECTION = 1,
            LINE_KV = 2
        };
        Kind kind;
        std::string raw;
        std::string section_lower;
        std::string key;
        std::string key_lower;
        std::string value;

        IniLine() : kind(LINE_RAW) {}
    };

    std::vector<IniLine> lines_;
    std::string source_path_;
    bool loaded_from_disk_;

    static std::string PluginKeyName(int slot_1_to_5);
};

} // namespace c360

#endif // C360_SERVICES_LAUNCH_INI_H
