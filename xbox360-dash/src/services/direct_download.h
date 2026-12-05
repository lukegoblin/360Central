#ifndef C360_SERVICES_DIRECT_DOWNLOAD_H
#define C360_SERVICES_DIRECT_DOWNLOAD_H

#include "core/config.h"
#include "services/companion_client.h"

#include <string>
#include <vector>

namespace c360 {

static const u64 kDirectDownloadMaxBytes = kStandaloneMaxBytes; // Strict 150 MB standalone ceiling

struct DirectDownloadRequest {
    std::string url;            // Direct HTTP/HTTPS URL (or built from identifier + filename)
    std::string identifier;     // Internet Archive identifier (optional if url set)
    std::string filename;       // Target ROM filename (e.g. "Super Mario 64 (USA).z64")
    std::string console_key;    // Salvia console key (e.g. "n64", "snes", "gba")
    std::string dest_drive;     // e.g. "Usb0:" or "Hdd1:"
    u64 expected_size_bytes;    // Known size if available (0 if unknown before Content-Length)

    DirectDownloadRequest() : expected_size_bytes(0) {}
};

struct DirectDownloadProgress {
    bool running;
    bool ok;
    bool cancelled;
    u64 bytes_done;
    u64 bytes_total;
    std::string filename;
    std::string dest_path;
    std::string stage;
    std::string error;

    DirectDownloadProgress()
        : running(false), ok(false), cancelled(false), bytes_done(0), bytes_total(0) {}
};

typedef void (*DirectDownloadProgressFn)(const DirectDownloadProgress& progress, void* user_ctx);

// Validates whether a file is safe & eligible for standalone on-console download:
//   - Rejects Xbox 360 ISO, Original Xbox ISO, .7z/.rar, >= 150 MB, and non-retro formats.
//   - Only allows directly playable Salvia retro ROM extensions < 150 MB.
DownloadGateDecision CheckStandaloneEligibility(
    const std::string& console_key,
    const std::string& filename,
    u64 size_bytes
);

// Resolves final ROM path inside Apps/Salvia/roms/<salvia_folder>/, enforcing FATX 42-char
// filename limit automatically when targeting internal Hdd1:.
std::string BuildStandaloneRomDestination(
    const std::string& dest_drive,
    const TxbmConfig& txbm,
    const std::string& console_key,
    const std::string& filename,
    const std::vector<ConsoleDefinition>* consoles = NULL
);

// Builds an Internet Archive download URL (uses custom_base_url if provided for mirrors/tests).
std::string BuildArchiveDownloadUrl(
    const std::string& identifier,
    const std::string& filename,
    const std::string& custom_base_url = ""
);

// Lightweight standalone HTTP/TLS streaming downloader (64 KB buffer, Xenon RAM-safe).
// Supports redirects (up to 4 hops), Content-Length ceiling enforcement, atomic .part -> final rename,
// and optional mbedTLS transport when compiled with C360_USE_MBEDTLS.
class DirectRetroDownloader {
public:
    DirectRetroDownloader();

    // True when compiled with C360_USE_MBEDTLS (for native HTTPS on Xbox 360)
    static bool HasNativeTlsSupport();

    void RequestCancel() { cancel_requested_ = true; }
    void ResetCancel() { cancel_requested_ = false; }

    // Streams a lightweight (< 150 MB) retro ROM straight onto Apps/Salvia/roms/<salvia_folder>/
    bool DownloadRom(
        const DirectDownloadRequest& req,
        const TxbmConfig& txbm,
        DirectDownloadProgress& out_result,
        DirectDownloadProgressFn progress_cb = NULL,
        void* user_ctx = NULL,
        const std::string& custom_archive_base = "",
        const std::vector<ConsoleDefinition>* consoles = NULL
    );

private:
    volatile bool cancel_requested_;

    bool StreamHttpUrlToFile(
        const std::string& url,
        const std::string& part_path,
        u64 max_bytes,
        DirectDownloadProgress& prog,
        DirectDownloadProgressFn progress_cb,
        void* user_ctx,
        int redirect_depth
    );
};

} // namespace c360

#endif // C360_SERVICES_DIRECT_DOWNLOAD_H
