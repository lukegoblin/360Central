#ifndef C360_SERVICES_COMPANION_CLIENT_H
#define C360_SERVICES_COMPANION_CLIENT_H

#include "core/config.h"

#include <string>
#include <vector>

namespace c360 {

static const int kCompanionUdpPort            = 36000;
static const int kCompanionDefaultHttpPort    = 36001;
static const char* const kCompanionDiscoverV1 = "360CENTRAL_DISCOVER_V1";
static const char* const kWishlistFilename    = "pending_pc_queue.json";
static const u64 kStandaloneMaxBytes          = 150ULL * 1024ULL * 1024ULL; // 150 MB

struct DiscoveredCompanionHost {
    std::string name;
    std::string os_name;      // "Windows" or "macOS"
    std::string host_ip;
    int http_port;
    bool ai_enabled;
    std::string ai_model;
    std::string version;

    DiscoveredCompanionHost() : http_port(kCompanionDefaultHttpPort), ai_enabled(false) {}
};

struct CompanionStatus {
    bool connected;
    std::string host_name;
    std::string os_name;
    std::string version;
    bool ai_enabled;
    std::string ai_model;
    int active_queue_count;
    int queued_count;
    bool queue_paused;
    bool xbox_ftp_connected;
    std::string badge_text;   // e.g. "PC Connected · macOS"

    CompanionStatus()
        : connected(false),
          ai_enabled(false),
          active_queue_count(0),
          queued_count(0),
          queue_paused(false),
          xbox_ftp_connected(false) {}
};

struct CompanionDiscoverItem {
    std::string identifier;
    std::string title;
    std::string filename;
    std::string console_key;
    u64 size_bytes;
    bool is_archive_pack;
    bool is_file_entry;

    CompanionDiscoverItem() : size_bytes(0), is_archive_pack(false), is_file_entry(false) {}
};

struct CompanionQueueItem {
    std::string id;
    std::string display_name;
    std::string console_name;
    std::string status;
    std::string stage;
    u64 bytes_done;
    u64 bytes_total;
    std::string error;

    CompanionQueueItem() : bytes_done(0), bytes_total(0) {}
};

struct CompanionQueueSnapshot {
    bool paused;
    int active_count;
    int queued_count;
    int completed_count;
    int error_count;
    std::vector<CompanionQueueItem> items;

    CompanionQueueSnapshot()
        : paused(false), active_count(0), queued_count(0), completed_count(0), error_count(0) {}
};

struct CompanionAiRunState {
    std::string run_id;
    std::string status;       // "running", "completed", "error", "cancelled"
    std::string stage;
    std::string reply;
    std::string error;
    int download_batches;

    CompanionAiRunState() : download_batches(0) {}
};

struct DownloadGateDecision {
    bool requires_pc;
    bool can_save_wishlist;
    std::string reason;

    DownloadGateDecision() : requires_pc(false), can_save_wishlist(false) {}
};

struct PendingWishlistItem {
    std::string id;
    std::string identifier;
    std::string filename;
    std::string title;
    std::string console_key;
    u64 size_bytes;
    std::string reason;
    u64 added_unix;

    PendingWishlistItem() : size_bytes(0), added_unix(0) {}
};

// Pure heavy-file gating rule for on-console vs PC Companion downloads:
// Gates Xbox 360 ISO, Original Xbox ISO, .7z/.rar, and >= 150 MB files when no PC Companion is paired.
DownloadGateDecision EvaluateDownloadGate(
    const std::string& console_key,
    const std::string& filename,
    u64 size_bytes,
    bool companion_connected
);

// Offline PC Wishlist persistence (Apps/360Central/pending_pc_queue.json)
bool LoadPendingWishlist(const std::string& dash_dir, std::vector<PendingWishlistItem>& out_items);
bool SavePendingWishlist(const std::string& dash_dir, const std::vector<PendingWishlistItem>& items);
bool AddPendingWishlistItem(const std::string& dash_dir, const PendingWishlistItem& item);
bool ClearPendingWishlist(const std::string& dash_dir);

// Console-side Windows/macOS PC Companion LAN client
class CompanionClient {
public:
    CompanionClient();

    void Configure(const std::string& host_ip, int http_port, const std::string& bearer_token);
    void ClearPairing();

    bool IsConfigured() const { return !host_ip_.empty() && !token_.empty(); }
    const std::string& HostIp() const { return host_ip_; }
    int HttpPort() const { return http_port_; }
    const std::string& Token() const { return token_; }
    const CompanionStatus& LastStatus() const { return last_status_; }

    // Broadcasts UDP '360CENTRAL_DISCOVER_V1' on LAN (limited + subnet-directed + optional unicast +
    // passive UDP beacon catch + HTTP hint probe + optional parallel non-blocking TCP /24 port 36001 sweep)
    static bool DiscoverHostsOnLan(
        std::vector<DiscoveredCompanionHost>& out_hosts,
        int udp_port = kCompanionUdpPort,
        int timeout_ms = 1100,
        const std::string& broadcast_ip = "255.255.255.255",
        const std::string& hint_host_ip = "",
        int hint_http_port = kCompanionDefaultHttpPort,
        bool allow_tcp_sweep = true
    );

    // Direct TCP HTTP probe fallback (/api/companion/discover) when router blocks UDP broadcast
    static bool ProbeHostHttp(
        const std::string& host_ip,
        int http_port,
        DiscoveredCompanionHost& out_host
    );

    // Pairs with a Windows/macOS 360Central Companion via 6-digit PIN
    bool PairWithPin(
        const std::string& host_ip,
        int http_port,
        const std::string& pin_6_digits,
        const std::string& console_name,
        const std::string& console_ip,
        int ftp_port,
        const std::string& ftp_user,
        const std::string& ftp_pass,
        const std::string& ftp_device,
        std::string& out_error
    );

    bool FetchStatus(CompanionStatus& out_status, std::string& out_error);

    bool SearchDiscover(
        const std::string& query,
        const std::string& console_key,
        std::vector<CompanionDiscoverItem>& out_items,
        std::string& out_error,
        int limit = 20
    );

    bool ListDiscoverItemFiles(
        const std::string& identifier,
        const std::string& console_key,
        const std::string& query,
        std::vector<CompanionDiscoverItem>& out_files,
        std::string& out_error,
        int limit = 30
    );

    bool BrowseDiscoverArchivePack(
        const std::string& identifier,
        const std::string& archive_filename,
        const std::string& console_key,
        const std::string& query,
        std::vector<CompanionDiscoverItem>& out_files,
        std::string& out_error,
        int limit = 30
    );

    bool EnqueueDownload(
        const std::string& identifier,
        const std::string& filename,
        const std::string& console_key,
        const std::string& title,
        std::string& out_batch_id,
        std::string& out_error
    );

    bool FetchQueue(CompanionQueueSnapshot& out_snap, std::string& out_error);
    bool PauseQueue(std::string& out_error);
    bool ResumeQueue(std::string& out_error);

    bool StartAiPrompt(const std::string& prompt, std::string& out_run_id, std::string& out_error);
    bool PollAiRun(const std::string& run_id, CompanionAiRunState& out_state, std::string& out_error);

    // Pushes Apps/360Central/pending_pc_queue.json to paired PC/Mac and clears local wishlist on success
    bool SyncWishlistToPc(
        const std::string& dash_dir,
        bool auto_start,
        int& out_synced_count,
        std::string& out_batch_id,
        std::string& out_error
    );

    // Syncs Xbox 360 streaming config with PC Companion and auto-starts PC UDP/TCP receiver
    bool SyncStreamReceiverConfig(
        bool audio_enabled,
        bool video_enabled,
        std::string& out_host_ip,
        int& out_audio_port,
        int& out_video_port,
        std::string& out_error
    );

private:
    std::string host_ip_;
    int http_port_;
    std::string token_;
    CompanionStatus last_status_;

    bool SendJsonRequest(
        const std::string& method,
        const std::string& path,
        const std::string& json_body,
        bool include_auth,
        std::string& out_response_json,
        int& out_status_code,
        std::string& out_error,
        int timeout_ms = 12000
    ) const;
};

} // namespace c360

#endif // C360_SERVICES_COMPANION_CLIENT_H
