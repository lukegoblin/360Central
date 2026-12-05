#ifndef C360_SERVICES_SYSTEM_LINK_H
#define C360_SERVICES_SYSTEM_LINK_H

#include "core/config.h"
#include "services/launch_ini.h"

#include <string>
#include <vector>

namespace c360 {

static const int kXlinkKaiDefaultUdpPort = 34522;
static const int kLinkDefaultDataPort    = 3071;

struct SystemLinkReadiness {
    bool ping_patch_enabled;
    bool live_block_enabled;
    bool xlink_engine_found;
    std::string xlink_host_ip;
    int xlink_port;
    std::string xlink_engine_name;
    std::string summary;

    SystemLinkReadiness()
        : ping_patch_enabled(false),
          live_block_enabled(true),
          xlink_engine_found(false),
          xlink_port(kXlinkKaiDefaultUdpPort) {}
};

struct SystemLinkRoom {
    std::string room_id;
    std::string name;
    std::string host_gamertag;
    u32 title_id;
    int players_current;
    int players_max;
    int ping_ms;
    bool password_protected;
    std::string backend; // "LiNK" or "XLink Kai"

    SystemLinkRoom()
        : title_id(0),
          players_current(0),
          players_max(16),
          ping_ms(0),
          password_protected(false),
          backend("LiNK") {}
};

// Inspects DashLaunch launch.ini (pingpatch + liveblock) for System Link readiness
SystemLinkReadiness EvaluateSystemLinkReadiness(const LaunchIniDocument* launch_ini);

// Probes LAN for a running XLink Kai Engine relay (UDP port 34522 by default)
bool DiscoverXlinkKaiEngine(
    SystemLinkReadiness& in_out_status,
    int udp_port = kXlinkKaiDefaultUdpPort,
    int timeout_ms = 600,
    const std::string& broadcast_ip = "255.255.255.255"
);

// Queries active XboxUnity LiNK / System Link rooms for a given TitleID (or all active rooms if title_id == 0)
bool QuerySystemLinkRooms(
    u32 title_id,
    std::vector<SystemLinkRoom>& out_rooms,
    std::string& out_error,
    const std::string& custom_base_url = ""
);

} // namespace c360

#endif // C360_SERVICES_SYSTEM_LINK_H
