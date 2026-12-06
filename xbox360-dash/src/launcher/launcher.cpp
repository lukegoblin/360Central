#include "launcher.h"
#include "launcher/multi_disc.h"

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
#elif defined(__XSDK__)
#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/present.h"
#include "xsdk/xam.h"

typedef void (*PFN_XamLoaderLaunchTitleEx)(
    const char* launch_path,
    const char* mount_path,
    const char* cmd_line,
    uint32_t    flags
);

static bool InvokeXamLaunchTitleEx(const char* launch_path, const char* mount_path) {
    HANDLE h_xam = 0;
    if (XexGetModuleHandle("xam.xex", &h_xam) != 0 || !h_xam) {
        return false;
    }
    void* proc = NULL;
    if (!NT_SUCCESS(XexGetProcedureAddress(h_xam, 421, &proc)) || !proc) {
        return false;
    }
    xsdk_present_close();
    xsdk_gpu_close();
    PFN_XamLoaderLaunchTitleEx fn = reinterpret_cast<PFN_XamLoaderLaunchTitleEx>(proc);
    fn(launch_path, mount_path, NULL, 0);
    return true;
}
#endif

namespace c360 {

std::string MapDrivePathToKernelDevice(const std::string& xbox_path) {
    std::string norm = NormalizeXboxSlashes(xbox_path);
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

LaunchResult LaunchLibraryItem(
    const LibraryItem& item,
    const TxbmConfig& txbm,
    const std::string& self_xex_path,
    const std::vector<ConsoleDefinition>& consoles,
    const SalviaBackendInfo* salvia_backend,
    bool salvia_auto_resume,
    bool dry_run
) {
    LaunchResult res;

    if (item.launch_kind == LAUNCH_SALVIA_ROM) {
        SalviaBackendInfo local_backend;
        const SalviaBackendInfo* backend = salvia_backend;
        if (!backend) {
            std::vector<MountedDriveInfo> fallback_drives;
            MountedDriveInfo d;
            d.mount_name = item.drive_root.empty() ? txbm.source_drive : item.drive_root;
            d.available = !d.mount_name.empty();
            if (d.available) fallback_drives.push_back(d);
            local_backend = DetectSalviaBackend(fallback_drives, txbm, d.mount_name);
            backend = &local_backend;
        }

        // For multi-disc retro games (PS1 / Sega CD / 3DO / Amiga), generate or reuse .m3u playlist
        LibraryItem effective_rom = item;
        if (item.disc_paths.size() >= 2) {
            std::string m3u_path;
            if (EnsureRetroM3uPlaylist(item, m3u_path)) {
                effective_rom.launch_path = m3u_path;
            } else {
                effective_rom.launch_path = ResolveActiveDiscLaunchPath(item);
            }
        }

        // Resolve the native Salvia 360 per-core .xex (e.g. xbox64.xex for N64, Snes9x2010.xex for SNES)
        // directly from Apps/Salvia/config/<console>.cfg + Salvia v1.1.2 defaults so games boot straight
        // into gameplay via Salvia's built-in loadGameAtStart() XGetLaunchData() hook with zero menu!
        std::string core_xex = ResolveSalviaCoreXexForConsole(
            backend->salvia_dir, effective_rom.console_key, consoles
        );
        std::string salvia_xex = !core_xex.empty() ? core_xex : backend->salvia_xex_path;
        if (salvia_xex.empty()) {
            std::string base_drive = item.drive_root.empty() ? txbm.source_drive : item.drive_root;
            salvia_xex = JoinPath(JoinPath(base_drive, txbm.salvia_path), "default.xex");
        }
        res.resolved_target = salvia_xex;

        if (!dry_run && (backend->status == SALVIA_STATUS_MISSING || !FileExists(salvia_xex))) {
            res.ok = false;
            res.message = "Salvia core executable not found at " + salvia_xex + " (install Salvia 360 in Drive Builder)";
            return res;
        }

        SalviaHandoffPayload payload;
        std::string handoff_path;
        if (!WriteSalviaHandoff(
                effective_rom, txbm, consoles, *backend, self_xex_path,
                salvia_auto_resume, payload, handoff_path)) {
            res.ok = false;
            res.message = "Failed to write Apps/Salvia/salvia_handoff.json";
            return res;
        }
        res.handoff_file = handoff_path;
        res.salvia_core = !core_xex.empty() ? StripExtension(BaseName(core_xex)) : payload.core;

        // Format ROM path for Salvia's loadGameAtStart(): "game:\roms\..." when inside Apps/Salvia,
        // or "Hdd:\..." / "Usb0:\..." matching Salvia's Launcher::initDrives() mounts.
        std::string salvia_rom_arg = FormatRomPathForSalvia(effective_rom.launch_path, backend->salvia_dir);
        bool native_core_boot = !core_xex.empty();

        if (native_core_boot || backend->status == SALVIA_STATUS_DIRECT_BOOT) {
            res.salvia_direct_boot = true;
            res.salvia_stock_fallback = false;
            res.message = "Direct-booting in Salvia 360" +
                          (res.salvia_core.empty() ? std::string("") : (" [" + res.salvia_core + "]")) +
                          ": " + item.title;
        } else {
            // Graceful fallback when only generic default.xex/Salvia.xex is present without core .xex files
            res.salvia_direct_boot = false;
            res.salvia_stock_fallback = true;
            res.message = "Launching Salvia 360 Menu (core .xex not found for " + item.console_name + "): " +
                          item.title;
        }

        res.ok = true;
#ifdef _XBOX
        if (!dry_run) {
            if (native_core_boot && !salvia_rom_arg.empty() && salvia_rom_arg.size() + 1 <= 1024) {
                // Salvia's loadGameAtStart() reads XGetLaunchData() as a NUL-terminated ROM path string!
                XSetLaunchData(
                    const_cast<char*>(salvia_rom_arg.c_str()),
                    static_cast<DWORD>(salvia_rom_arg.size() + 1)
                );
            }
            XLaunchNewImage(salvia_xex.c_str(), 0);
        }
#elif defined(__XSDK__)
        if (!dry_run) {
            std::string kernel_salvia = MapDrivePathToKernelDevice(salvia_xex);
            if (native_core_boot && !salvia_rom_arg.empty() &&
                salvia_rom_arg.size() + 1 <= XSDK_LAUNCH_DATA_MAX_BYTES) {
                // Stock Salvia 360 cores (xbox64.xex, Snes9x2010.xex, pcsxr-360.xex, etc.) read
                // XGetLaunchData() as a NUL-terminated C string path and boot the ROM immediately!
                xsdk_launch(kernel_salvia.c_str(), salvia_rom_arg.c_str(), salvia_rom_arg.size() + 1);
            } else {
                std::string ld = SerializeSalviaHandoffJson(payload);
                const void* ld_ptr = (ld.size() <= XSDK_LAUNCH_DATA_MAX_BYTES) ? ld.data() : NULL;
                size_t ld_len = (ld.size() <= XSDK_LAUNCH_DATA_MAX_BYTES) ? ld.size() : 0;
                xsdk_launch(kernel_salvia.c_str(), ld_ptr, ld_len);
            }
        }
#endif
        return res;
    }

    // Prepare DashLaunch / swap.xex multi.ini when launching a multi-disc Xbox 360 game
    if (item.category == CAT_XBOX360 && item.disc_paths.size() >= 2) {
        std::vector<MountedDriveInfo> empty_drives;
        std::string swap_ini, swap_note;
        PrepareXbox360MultiDiscSwap(item, txbm, empty_drives, swap_ini, swap_note);
    }

    std::string target = NormalizeSlashes(ResolveActiveDiscLaunchPath(item));
    res.resolved_target = target;

    if (!dry_run && !FileExists(target)) {
        res.ok = false;
        res.message = "Title executable/container not found: " + target;
        return res;
    }

    if (item.launch_kind == LAUNCH_STFS_GOD || item.launch_kind == LAUNCH_STFS_XBLA) {
        std::string kernel_path = MapDrivePathToKernelDevice(target);
        std::string mount_dir = NormalizeXboxSlashes(DirName(kernel_path));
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
#elif defined(__XSDK__)
        if (!dry_run) {
            InvokeXamLaunchTitleEx(kernel_path.c_str(), mount_dir.c_str());
            xsdk_launch(kernel_path.c_str(), NULL, 0);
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
#elif defined(__XSDK__)
        if (!dry_run) {
            if (!DirExists("HddX:/Compatibility")) {
                xsdk_log_write("[360Central] Notice: HddX:/Compatibility not detected; OG Xbox title may require hacked compatibility files.");
            }
            std::string kernel_og = MapDrivePathToKernelDevice(target);
            xsdk_launch(kernel_og.c_str(), NULL, 0);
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
#elif defined(__XSDK__)
    if (!dry_run) {
        std::string kernel_xex = MapDrivePathToKernelDevice(target);
        xsdk_launch(kernel_xex.c_str(), NULL, 0);
    }
#endif
    return res;
}

} // namespace c360
