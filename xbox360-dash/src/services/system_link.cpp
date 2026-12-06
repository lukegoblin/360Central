#include "system_link.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sstream>

#ifdef _XBOX
#include <xtl.h>
#include <winsockx.h>
typedef SOCKET c360_sl_sock_t;
#define C360_SL_INVALID_SOCK INVALID_SOCKET
#define C360_SL_CLOSESOCK(s) closesocket(s)
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET c360_sl_sock_t;
#define C360_SL_INVALID_SOCK INVALID_SOCKET
#define C360_SL_CLOSESOCK(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#ifdef __XSDK__
#include <poll.h>
#else
#include <sys/select.h>
#endif
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int c360_sl_sock_t;
#define C360_SL_INVALID_SOCK (-1)
#define C360_SL_CLOSESOCK(s) close(s)
#endif

namespace c360 {

namespace {

static void ExtractObjectBlocks(
    const std::string& json_text,
    const char* array_key,
    std::vector<std::string>& out_blocks
) {
    out_blocks.clear();
    size_t open_b = std::string::npos;
    if (array_key && array_key[0] != '\0') {
        std::string pat = std::string("\"") + array_key + "\"";
        size_t pos = json_text.find(pat);
        if (pos == std::string::npos) return;
        open_b = json_text.find('[', pos + pat.size());
    } else {
        open_b = json_text.find('[');
    }
    if (open_b == std::string::npos) return;

    int arr_depth = 0;
    int obj_depth = 0;
    bool in_str = false;
    size_t obj_start = std::string::npos;
    for (size_t i = open_b; i < json_text.size(); ++i) {
        char c = json_text[i];
        if (in_str) {
            if (c == '\\' && i + 1 < json_text.size()) ++i;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') {
            in_str = true;
        } else if (c == '[' && obj_depth == 0) {
            ++arr_depth;
        } else if (c == ']' && obj_depth == 0) {
            --arr_depth;
            if (arr_depth <= 0) break;
        } else if (c == '{') {
            if (obj_depth == 0) obj_start = i;
            ++obj_depth;
        } else if (c == '}') {
            --obj_depth;
            if (obj_depth == 0 && obj_start != std::string::npos) {
                out_blocks.push_back(json_text.substr(obj_start, i - obj_start + 1));
                obj_start = std::string::npos;
            }
        }
    }
}

static bool HttpGetText(
    const std::string& host,
    int port,
    const std::string& path,
    std::string& out_body,
    std::string& out_error,
    int timeout_ms
) {
    out_body.clear();
    c360_sl_sock_t sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == C360_SL_INVALID_SOCK) {
        out_error = "Failed to create System Link HTTP socket.";
        return false;
    }

#if defined(_XBOX) || defined(_WIN32)
    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

    struct sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<unsigned short>(port));
#ifdef __XSDK__
    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1) {
        struct addrinfo hints;
        std::memset(&hints, 0, sizeof(hints));
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        struct addrinfo* res = NULL;
        if (getaddrinfo(host.c_str(), NULL, &hints, &res) != 0 || !res) {
            C360_SL_CLOSESOCK(sock);
            out_error = "Could not resolve " + host;
            return false;
        }
        const struct sockaddr_in* resolved = reinterpret_cast<const struct sockaddr_in*>(res->ai_addr);
        addr.sin_addr = resolved->sin_addr;
        freeaddrinfo(res);
    }
#else
    unsigned long ip = inet_addr(host.c_str());
    if (ip != INADDR_NONE) {
        addr.sin_addr.s_addr = ip;
    } else {
#ifdef _XBOX
        XNDNS* dns = NULL;
        if (XNetDnsLookup(host.c_str(), NULL, &dns) != 0 || !dns) {
            C360_SL_CLOSESOCK(sock);
            out_error = "DNS lookup failed for " + host;
            return false;
        }
        while (dns->iStatus == WSAEINPROGRESS) Sleep(10);
        if (dns->iStatus != 0 || dns->cina == 0) {
            XNetDnsRelease(dns);
            C360_SL_CLOSESOCK(sock);
            out_error = "Could not resolve " + host;
            return false;
        }
        addr.sin_addr = dns->aina[0];
        XNetDnsRelease(dns);
#else
        struct hostent* he = gethostbyname(host.c_str());
        if (!he || !he->h_addr_list || !he->h_addr_list[0]) {
            C360_SL_CLOSESOCK(sock);
            out_error = "Could not resolve " + host;
            return false;
        }
        std::memcpy(&addr.sin_addr, he->h_addr_list[0], sizeof(addr.sin_addr));
#endif
    }
#endif

    if (connect(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        C360_SL_CLOSESOCK(sock);
        out_error = "Unable to connect to LiNK directory (" + host + ")";
        return false;
    }

    std::ostringstream req;
    req << "GET " << path << " HTTP/1.1\r\n"
        << "Host: " << host << "\r\n"
        << "User-Agent: 360Central-Xbox360/1.0\r\n"
        << "Accept: application/json\r\n"
        << "Connection: close\r\n\r\n";
    std::string req_str = req.str();
    if (send(sock, req_str.data(), static_cast<int>(req_str.size()), 0) <= 0) {
        C360_SL_CLOSESOCK(sock);
        out_error = "Failed to send LiNK room query.";
        return false;
    }

    std::string raw;
    char buf[4096];
    for (;;) {
        int n = recv(sock, buf, sizeof(buf), 0);
        if (n <= 0) break;
        raw.append(buf, static_cast<size_t>(n));
        if (raw.size() > 512 * 1024) break;
    }
    C360_SL_CLOSESOCK(sock);

    size_t hdr_end = raw.find("\r\n\r\n");
    if (hdr_end == std::string::npos) {
        out_error = "Malformed LiNK HTTP response.";
        return false;
    }
    int code = 0;
    size_t sp = raw.find(' ');
    if (sp != std::string::npos) code = std::atoi(raw.c_str() + sp + 1);
    if (code < 200 || code >= 300) {
        char ebuf[64];
        C360_SNPRINTF(ebuf, sizeof(ebuf), "LiNK server returned HTTP %d", code);
        out_error = ebuf;
        return false;
    }
    out_body = raw.substr(hdr_end + 4);
    return true;
}

} // namespace

SystemLinkReadiness EvaluateSystemLinkReadiness(const LaunchIniDocument* launch_ini) {
    SystemLinkReadiness st;
    if (launch_ini) {
        st.ping_patch_enabled = launch_ini->PingPatch();
        st.live_block_enabled = launch_ini->LiveBlock();
    }
    if (!st.ping_patch_enabled) {
        st.summary = "DashLaunch pingpatch=false (games >30ms will drop!). Press [X] to enable pingpatch.";
    } else {
        st.summary = "DashLaunch pingpatch=true ready for XLink Kai & LiNK System Link.";
    }
    return st;
}

bool DiscoverXlinkKaiEngine(
    SystemLinkReadiness& in_out_status,
    int udp_port,
    int timeout_ms,
    const std::string& broadcast_ip
) {
    in_out_status.xlink_engine_found = false;
    in_out_status.xlink_host_ip.clear();
    in_out_status.xlink_engine_name.clear();

    c360_sl_sock_t sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == C360_SL_INVALID_SOCK) return false;

    int bcast = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast), sizeof(bcast));

    struct sockaddr_in local_addr;
    std::memset(&local_addr, 0, sizeof(local_addr));
    local_addr.sin_family = AF_INET;
    local_addr.sin_port = 0;
    local_addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bind(sock, reinterpret_cast<struct sockaddr*>(&local_addr), sizeof(local_addr));

    struct sockaddr_in dst;
    std::memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<unsigned short>(udp_port > 0 ? udp_port : kXlinkKaiDefaultUdpPort));
#ifdef __XSDK__
    const char* bcast_str = broadcast_ip.empty() ? "255.255.255.255" : broadcast_ip.c_str();
    if (inet_pton(AF_INET, bcast_str, &dst.sin_addr) != 1) {
        dst.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    }
#else
    dst.sin_addr.s_addr = inet_addr(broadcast_ip.empty() ? "255.255.255.255" : broadcast_ip.c_str());
#endif

    // Standard XLink Kai LAN discovery packet
    static const char* kProbe = "KAI_CLIENT_DISCOVER;";
    if (sendto(sock, kProbe, static_cast<int>(std::strlen(kProbe)), 0,
               reinterpret_cast<struct sockaddr*>(&dst), sizeof(dst)) <= 0) {
        C360_SL_CLOSESOCK(sock);
        return false;
    }

#ifdef __XSDK__
    struct pollfd pfd;
    pfd.fd = sock;
    pfd.events = POLLIN;
    pfd.revents = 0;
    int ready = poll(&pfd, 1, timeout_ms);
#else
    fd_set rfds;
    FD_ZERO(&rfds);
    FD_SET(sock, &rfds);
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;

    int ready = select(static_cast<int>(sock) + 1, &rfds, NULL, NULL, &tv);
#endif
    if (ready <= 0) {
        C360_SL_CLOSESOCK(sock);
        return false;
    }

    char buf[1024];
    struct sockaddr_in from;
#if defined(_XBOX) || defined(_WIN32)
    int from_len = sizeof(from);
#else
    socklen_t from_len = sizeof(from);
#endif
    int n = recvfrom(sock, buf, sizeof(buf) - 1, 0,
                     reinterpret_cast<struct sockaddr*>(&from), &from_len);
    C360_SL_CLOSESOCK(sock);
    if (n <= 0) return false;
    buf[n] = '\0';

    std::string reply(buf, static_cast<size_t>(n));
    if (reply.find("KAI_") == std::string::npos && reply.find("xlink") == std::string::npos &&
        reply.find("XLink") == std::string::npos) {
        return false;
    }

    in_out_status.xlink_engine_found = true;
#ifdef __XSDK__
    char ip_buf[32];
    if (inet_ntop(AF_INET, &from.sin_addr, ip_buf, sizeof(ip_buf))) {
        in_out_status.xlink_host_ip = ip_buf;
    } else {
        in_out_status.xlink_host_ip = "0.0.0.0";
    }
#else
    in_out_status.xlink_host_ip = inet_ntoa(from.sin_addr);
#endif
    in_out_status.xlink_port = ntohs(from.sin_port);

    // Extract engine name from JSON or KAI_CLIENT_ENGINE;<name>;<version>
    std::string ename;
    if (!ExtractJsonStringField(reply, "engine_name", ename)) {
        size_t s1 = reply.find(';');
        if (s1 != std::string::npos) {
            size_t s2 = reply.find(';', s1 + 1);
            ename = (s2 != std::string::npos) ? reply.substr(s1 + 1, s2 - s1 - 1) : reply.substr(s1 + 1);
        }
    }
    in_out_status.xlink_engine_name = ename.empty() ? std::string("XLink Kai Engine") : TrimAscii(ename);
    in_out_status.summary = "XLink Kai Relay Online (" + in_out_status.xlink_engine_name + " @ " + in_out_status.xlink_host_ip + ")";
    return true;
}

bool QuerySystemLinkRooms(
    u32 title_id,
    std::vector<SystemLinkRoom>& out_rooms,
    std::string& out_error,
    const std::string& custom_base_url
) {
    out_rooms.clear();
    out_error.clear();

    std::string host = "xboxunity.net";
    int port = 80;
    std::string base_path = "/Resources/Lib/LinkRooms.php";

    if (!custom_base_url.empty()) {
        std::string u = TrimAscii(custom_base_url);
        if (u.compare(0, 7, "http://") == 0) u = u.substr(7);
        size_t slash = u.find('/');
        std::string hp = (slash == std::string::npos) ? u : u.substr(0, slash);
        base_path = (slash == std::string::npos) ? std::string("/link/rooms") : u.substr(slash);
        size_t colon = hp.find(':');
        if (colon != std::string::npos) {
            host = hp.substr(0, colon);
            port = std::atoi(hp.substr(colon + 1).c_str());
        } else {
            host = hp;
        }
    }

    std::string path = base_path;
    if (title_id != 0) {
        char q[48];
        C360_SNPRINTF(q, sizeof(q), "?titleid=%08X", title_id);
        path += q;
    }

    std::string body;
    if (!HttpGetText(host, port, path, body, out_error, 8000)) {
        return false;
    }

    std::vector<std::string> blocks;
    ExtractObjectBlocks(body, "rooms", blocks);
    if (blocks.empty()) ExtractObjectBlocks(body, "Items", blocks);
    if (blocks.empty()) ExtractObjectBlocks(body, "", blocks);

    for (size_t i = 0; i < blocks.size(); ++i) {
        SystemLinkRoom r;
        ExtractJsonStringField(blocks[i], "id", r.room_id);
        if (!ExtractJsonStringField(blocks[i], "name", r.name)) {
            ExtractJsonStringField(blocks[i], "RoomName", r.name);
        }
        if (!ExtractJsonStringField(blocks[i], "host", r.host_gamertag)) {
            ExtractJsonStringField(blocks[i], "Host", r.host_gamertag);
        }
        ExtractJsonIntField(blocks[i], "players", r.players_current);
        ExtractJsonIntField(blocks[i], "max_players", r.players_max);
        ExtractJsonIntField(blocks[i], "ping_ms", r.ping_ms);
        ExtractJsonBoolField(blocks[i], "locked", r.password_protected);
        std::string b;
        if (ExtractJsonStringField(blocks[i], "backend", b) && !b.empty()) {
            r.backend = b;
        }
        r.title_id = title_id;
        if (!r.name.empty()) {
            if (r.room_id.empty()) r.room_id = r.name;
            out_rooms.push_back(r);
        }
    }
    return true;
}

} // namespace c360
