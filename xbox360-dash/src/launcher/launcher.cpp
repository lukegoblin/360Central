#include "launcher.h"

#include <fstream>
#include <sstream>

#ifdef _XBOX
#include <xtl.h>

// Resolve XamLoaderLaunchTitleEx (xam.xex ordinal 421) dynamically via xboxkrnl.lib
// so stock Microsoft XDK installs link cleanly without extra homebrew import libraries.
extern "C" {
    LONG WINAPI XexGetModuleHandle(LPCSTR module_name, PHANDLE out_handle);
    LONG WINAPI XexGetProcedureAddress(HANDLE module_handle, DWORD ordinal, PVOID out_address);
}

typedef VOID (WINAPI *PFN_XamLoaderLaunchTitleEx)(
    LPCSTR szLaunchPath,
    LPCSTR szMountPath,
    LPCSTR szCmdLine,
    DWORD  dwFlags
);

static bool InvokeXamLaunchTitleEx(const char* launch_path, const char* mount_path) {
    HANDLE h_xam = NULL;
    if (XexGetModuleHandle("xam.xex", &h_xam) != 0 || !h_xam) {
        return false;
    }
    PFN_XamLoaderLaunchTitleEx fn = NULL;
    if (XexGetProcedureAddress(h_xam, 421, &fn) != 0 || !fn) {
        return false;
    }
    fn(launch_path, mount_path, NULL, 0);
    return true;
}
#endif

namespace c360 {

std::string MapDrivePathToKernelDevice(const std::string& xbox_path) {
    std::string norm = NormalizeSlashes(xbox_path);
    struct PrefixMap {
        const char* drive;
        const char* device;
    };
    static const PrefixMap kMap[] = {
        { "hdd1:",  "\\Device\\Harddisk0\\Partition1" },
        { "hddx:",  "\\Device\\Harddisk0\\Partition2" },
        { "usb0:",  "\\Device\\Mass0" },
        { "usb1:",  "\\Device\\Mass1" },
        { "usb2:",  "\\Device\\Mass2" },
        { "intmu:", "\\Device\\BuiltInMuSfc" },
    };

    std::string low = ToLowerAscii(norm);
    const size_t n = sizeof(kMap) / sizeof(kMap[0]);
    for (size_t i = 0; i < n; ++i) {
        std::string pfx(kMap[i].drive);
        if (low.compare(0, pfx.size(), pfx) == 0) {
            return std::string(kMap[i].device) + norm.substr(pfx.size());
        }
    }
    return norm;
}

bool WriteSalviaHandoffFile(
    const LibraryItem& rom_item,
    const TxbmConfig& txbm,
    const std::string& return_xex_path,
    std::string& out_handoff_path
) {
    std::string base_drive = rom_item.drive_root.empty() ? txbm.source_drive : rom_item.drive_root;
    std::string salvia_dir = JoinPath(base_drive, txbm.salvia_path);
    EnsureDir(salvia_dir);

    out_handoff_path = JoinPath(salvia_dir, "salvia_handoff.json");
    std::ofstream ofs(out_handoff_path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) return false;

    u64 ts = CurrentUnixTimestamp();
    ofs << "{\n";
    ofs << "  \"version\": 1,\n";
    ofs << "  \"console_key\": \"" << EscapeJsonString(rom_item.console_key) << "\",\n";
    ofs << "  \"core\": \"\",\n";
    ofs << "  \"rom_path\": \"" << EscapeJsonString(NormalizeSlashes(rom_item.launch_path)) << "\",\n";
    ofs << "  \"return_xex\": \"" << EscapeJsonString(NormalizeSlashes(return_xex_path)) << "\",\n";
    ofs << "  \"return_item_id\": \"" << EscapeJsonString(rom_item.id) << "\",\n";
    ofs << "  \"timestamp_utc\": " << static_cast<unsigned long long>(ts) << ",\n";
    ofs << "  \"auto_consume\": true\n";
    ofs << "}\n";
    return ofs.good();
}

LaunchResult LaunchLibraryItem(
    const LibraryItem& item,
    const TxbmConfig& txbm,
    const std::string& self_xex_path,
    bool dry_run
) {
    LaunchResult res;

    if (item.launch_kind == LAUNCH_SALVIA_ROM) {
        std::string handoff_path;
        if (!WriteSalviaHandoffFile(item, txbm, self_xex_path, handoff_path)) {
            res.ok = false;
            res.message = "Failed to write Apps/Salvia/salvia_handoff.json";
            return res;
        }
        res.handoff_file = handoff_path;

        std::string base_drive = item.drive_root.empty() ? txbm.source_drive : item.drive_root;
        std::string salvia_xex = JoinPath(JoinPath(base_drive, txbm.salvia_path), "Salvia.xex");
        res.resolved_target = salvia_xex;

        if (!dry_run && !FileExists(salvia_xex)) {
            res.ok = false;
            res.message = "Salvia.xex not found at " + salvia_xex;
            return res;
        }

        res.ok = true;
        res.message = "Handing off to Salvia 360: " + item.title;
#ifdef _XBOX
        if (!dry_run) {
            XLaunchNewImage(salvia_xex.c_str(), 0);
        }
#endif
        return res;
    }

    std::string target = NormalizeSlashes(item.launch_path);
    res.resolved_target = target;

    if (!dry_run && !FileExists(target)) {
        res.ok = false;
        res.message = "Title executable/container not found: " + target;
        return res;
    }

    if (item.launch_kind == LAUNCH_STFS_GOD || item.launch_kind == LAUNCH_STFS_XBLA) {
        std::string kernel_path = MapDrivePathToKernelDevice(target);
        std::string mount_dir = DirName(kernel_path);
        res.resolved_target = kernel_path;
        res.ok = true;
        res.message = std::string("Launching STFS ") +
                      (item.launch_kind == LAUNCH_STFS_XBLA ? "XBLA" : "GOD") +
                      ": " + item.title;
#ifdef _XBOX
        if (!dry_run) {
            // Launch STFS container through XAM loader (standard RGH/BadUpdate GOD/XBLA boot path)
            InvokeXamLaunchTitleEx(kernel_path.c_str(), mount_dir.c_str());
            // Fallback if XAM call returns unexpectedly
            XLaunchNewImage(target.c_str(), 0);
        }
#endif
        return res;
    }

    if (item.launch_kind == LAUNCH_XBE_OG) {
        res.ok = true;
        res.message = "Launching Original Xbox title: " + item.title;
#ifdef _XBOX
        if (!dry_run) {
            if (!DirExists("HddX:\\Compatibility")) {
                OutputDebugStringA("[360Central] Notice: HddX:\\Compatibility not detected; OG Xbox title may require hacked compatibility files.\n");
            }
            XLaunchNewImage(target.c_str(), 0);
        }
#endif
        return res;
    }

    // LAUNCH_XEX_DIRECT (loose default.xex or Homebrew .xex)
    res.ok = true;
    res.message = "Launching XEX: " + item.title;
#ifdef _XBOX
    if (!dry_run) {
        XLaunchNewImage(target.c_str(), 0);
    }
#endif
    return res;
}

} // namespace c360
