#include "companion_client.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#if defined(_XBOX)
#include <xtl.h>
#include <winsockx.h>
typedef SOCKET c360_csock_t;
#define C360_CSOCK_INVALID INVALID_SOCKET
#define C360_CSOCK_CLOSE(s) closesocket(s)
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET c360_csock_t;
#define C360_CSOCK_INVALID INVALID_SOCKET
#define C360_CSOCK_CLOSE(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#ifdef __XSDK__
#include <poll.h>
#include "xsdk/net.h"
#else
#include <sys/select.h>
#endif
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int c360_csock_t;
#define C360_CSOCK_INVALID (-1)
#define C360_CSOCK_CLOSE(s) ::close(s)
#endif

namespace c360 {

namespace {

static size_t FindMatchingBraceComp(const std::string& text, size_t open_pos) {
    int depth = 0;
    bool in_str = false;
    for (size_t i = open_pos; i < text.size(); ++i) {
        char c = text[i];
        if (in_str) {
            if (c == '\\' && i + 1 < text.size()) ++i;
            else if (c == '"') in_str = false;
        } else {
            if (c == '"') in_str = true;
            else if (c == '{') ++depth;
            else if (c == '}') {
                --depth;
                if (depth == 0) return i;
            }
        }
    }
    return std::string::npos;
}

static size_t FindMatchingBracketComp(const std::string& text, size_t open_pos) {
    int depth = 0;
    bool in_str = false;
    for (size_t i = open_pos; i < text.size(); ++i) {
        char c = text[i];
        if (in_str) {
            if (c == '\\' && i + 1 < text.size()) ++i;
            else if (c == '"') in_str = false;
        } else {
            if (c == '"') in_str = true;
            else if (c == '[') ++depth;
            else if (c == ']') {
                --depth;
                if (depth == 0) return i;
            }
        }
    }
    return std::string::npos;
}

static void SetCompSocketTimeout(c360_csock_t s, int timeout_ms) {
#if defined(_XBOX) || defined(_WIN32)
    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#endif
}

static bool EndsWithLower(const std::string& s, const char* suffix) {
    std::string lo = ToLowerAscii(s);
    std::string sf(suffix);
    return lo.size() >= sf.size() && lo.compare(lo.size() - sf.size(), sf.size(), sf) == 0;
}

static void ExtractObjectBlocksFromArray(
    const std::string& json_text,
    const char* array_key,
    std::vector<std::string>& out_blocks
) {
    out_blocks.clear();
    size_t start_search = 0;
    if (array_key && array_key[0] != '\0') {
        std::string pat = std::string("\"") + array_key + "\"";
        size_t kp = json_text.find(pat);
        if (kp == std::string::npos) return;
        start_search = kp + pat.size();
    }
    size_t arr_open = json_text.find('[', start_search);
    if (arr_open == std::string::npos) return;
    size_t arr_close = FindMatchingBracketComp(json_text, arr_open);
    if (arr_close == std::string::npos) return;

    size_t cur = arr_open + 1;
    while (cur < arr_close) {
        size_t obj_open = json_text.find('{', cur);
        if (obj_open == std::string::npos || obj_open >= arr_close) break;
        size_t obj_close = FindMatchingBraceComp(json_text, obj_open);
        if (obj_close == std::string::npos || obj_close > arr_close) break;
        out_blocks.push_back(json_text.substr(obj_open, obj_close - obj_open + 1));
        cur = obj_close + 1;
    }
}

} // namespace

// ============ Heavy-File Capability Gate ============

DownloadGateDecision EvaluateDownloadGate(
    const std::string& console_key,
    const std::string& filename,
    u64 size_bytes,
    bool companion_connected
) {
    DownloadGateDecision dec;
    if (companion_connected) {
        dec.requires_pc = false;
        dec.can_save_wishlist = false;
        dec.reason = "PC/Mac Companion connected — downloading & pushing directly over LAN.";
        return dec;
    }

    std::string ck = ToLowerAscii(TrimAscii(console_key));
    bool is_iso = EndsWithLower(filename, ".iso") || EndsWithLower(filename, ".iso.gz") ||
                  EndsWithLower(filename, ".xiso");
    bool is_heavy_archive = EndsWithLower(filename, ".7z") || EndsWithLower(filename, ".rar");

    if (ck == "xbox360" || (is_iso && ck == "auto")) {
        dec.requires_pc = true;
        dec.can_save_wishlist = true;
        dec.reason = "Connect a Windows or macOS PC running 360Central to download & convert Xbox 360 games to GOD.";
        return dec;
    }
    if (ck == "xbox_og" || EndsWithLower(filename, ".xiso")) {
        dec.requires_pc = true;
        dec.can_save_wishlist = true;
        dec.reason = "Original Xbox ISO extraction requires a Windows or macOS PC running 360Central.";
        return dec;
    }
    if (is_heavy_archive) {
        dec.requires_pc = true;
        dec.can_save_wishlist = true;
        dec.reason = "Compressed .7z/.rar archives require a Windows or macOS PC Companion for extraction.";
        return dec;
    }
    if (size_bytes >= kStandaloneMaxBytes) {
        dec.requires_pc = true;
        dec.can_save_wishlist = true;
        dec.reason = "Large files (>= 150 MB) require a Windows or macOS PC Companion for staging & conversion.";
        return dec;
    }

    dec.requires_pc = false;
    dec.can_save_wishlist = true;
    dec.reason = "Lightweight retro ROM eligible for standalone download.";
    return dec;
}

// ============ Offline PC Wishlist (pending_pc_queue.json) ============

bool LoadPendingWishlist(const std::string& dash_dir, std::vector<PendingWishlistItem>& out_items) {
    out_items.clear();
    if (dash_dir.empty()) return false;
    std::string path = JoinPath(dash_dir, kWishlistFilename);
    if (!FileExists(path)) return true;

    std::ifstream ifs(path.c_str(), std::ios::in | std::ios::binary);
    if (!ifs.is_open()) return false;
    std::ostringstream ss;
    ss << ifs.rdbuf();

    std::vector<std::string> blocks;
    ExtractObjectBlocksFromArray(ss.str(), "items", blocks);
    for (size_t i = 0; i < blocks.size(); ++i) {
        PendingWishlistItem it;
        ExtractJsonStringField(blocks[i], "id", it.id);
        ExtractJsonStringField(blocks[i], "identifier", it.identifier);
        ExtractJsonStringField(blocks[i], "filename", it.filename);
        ExtractJsonStringField(blocks[i], "title", it.title);
        ExtractJsonStringField(blocks[i], "console", it.console_key);
        ExtractJsonU64Field(blocks[i], "size_bytes", it.size_bytes);
        ExtractJsonStringField(blocks[i], "reason", it.reason);
        ExtractJsonU64Field(blocks[i], "added_unix", it.added_unix);
        if (!it.identifier.empty() && !it.filename.empty()) {
            out_items.push_back(it);
        }
    }
    return true;
}

bool SavePendingWishlist(const std::string& dash_dir, const std::vector<PendingWishlistItem>& items) {
    if (dash_dir.empty()) return false;
    EnsureDir(dash_dir);

    std::ostringstream ss;
    ss << "{\n  \"version\": 1,\n  \"items\": [\n";
    for (size_t i = 0; i < items.size(); ++i) {
        const PendingWishlistItem& it = items[i];
        ss << "    {\n";
        ss << "      \"id\": \"" << EscapeJsonString(it.id) << "\",\n";
        ss << "      \"identifier\": \"" << EscapeJsonString(it.identifier) << "\",\n";
        ss << "      \"filename\": \"" << EscapeJsonString(it.filename) << "\",\n";
        ss << "      \"title\": \"" << EscapeJsonString(it.title) << "\",\n";
        ss << "      \"console\": \"" << EscapeJsonString(it.console_key) << "\",\n";
        ss << "      \"size_bytes\": " << static_cast<unsigned long long>(it.size_bytes) << ",\n";
        ss << "      \"reason\": \"" << EscapeJsonString(it.reason) << "\",\n";
        ss << "      \"added_unix\": " << static_cast<unsigned long long>(it.added_unix) << "\n";
        ss << "    }" << (i + 1 < items.size() ? "," : "") << "\n";
    }
    ss << "  ]\n}\n";
    return AtomicWriteTextFile(JoinPath(dash_dir, kWishlistFilename), ss.str());
}

bool AddPendingWishlistItem(const std::string& dash_dir, const PendingWishlistItem& item) {
    std::vector<PendingWishlistItem> cur;
    LoadPendingWishlist(dash_dir, cur);
    for (size_t i = 0; i < cur.size(); ++i) {
        if (cur[i].identifier == item.identifier && cur[i].filename == item.filename) {
            return true; // Deduplicate
        }
    }
    PendingWishlistItem copy = item;
    if (copy.id.empty()) {
        char idbuf[32];
        C360_SNPRINTF(idbuf, sizeof(idbuf), "wl_%u", static_cast<unsigned int>(cur.size() + 1));
        copy.id = idbuf;
    }
    if (copy.added_unix == 0) copy.added_unix = CurrentUnixTimestamp();
    cur.push_back(copy);
    return SavePendingWishlist(dash_dir, cur);
}

bool ClearPendingWishlist(const std::string& dash_dir) {
    if (dash_dir.empty()) return false;
    std::string path = JoinPath(dash_dir, kWishlistFilename);
    return DeleteFilePath(path);
}

// ============ CompanionClient ============

CompanionClient::CompanionClient() : http_port_(kCompanionDefaultHttpPort) {}

void CompanionClient::Configure(const std::string& host_ip, int http_port, const std::string& bearer_token) {
    host_ip_ = TrimAscii(host_ip);
    http_port_ = (http_port > 0 && http_port <= 65535) ? http_port : kCompanionDefaultHttpPort;
    token_ = TrimAscii(bearer_token);
}

void CompanionClient::ClearPairing() {
    host_ip_.clear();
    token_.clear();
    last_status_ = CompanionStatus();
}

static void SendDiscoverProbeTo(c360_csock_t sock, const std::string& ip_str, int udp_port) {
    if (ip_str.empty()) return;
    sockaddr_in dst;
    std::memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons(static_cast<u16>(udp_port));
#ifdef __XSDK__
    if (inet_pton(AF_INET, ip_str.c_str(), &dst.sin_addr) != 1) return;
#else
    unsigned long addr = inet_addr(ip_str.c_str());
    if (addr == INADDR_NONE && ip_str != "255.255.255.255") return;
    dst.sin_addr.s_addr = (ip_str == "255.255.255.255") ? htonl(INADDR_BROADCAST) : addr;
#endif
    const size_t magic_len = std::strlen(kCompanionDiscoverV1);
    sendto(sock, kCompanionDiscoverV1, static_cast<int>(magic_len), 0,
           reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
}

static std::string DeriveSubnetBroadcast24(const std::string& ip_str) {
    size_t last_dot = ip_str.rfind('.');
    if (last_dot == std::string::npos || last_dot < 5) return "";
    if (ip_str.compare(0, 4, "127.") == 0 || ip_str.compare(0, 2, "0.") == 0) return "";
    return ip_str.substr(0, last_dot) + ".255";
}

bool CompanionClient::ProbeHostHttp(
    const std::string& host_ip,
    int http_port,
    DiscoveredCompanionHost& out_host
) {
    std::string ip = TrimAscii(host_ip);
    if (ip.empty()) return false;
    int port = (http_port > 0 && http_port <= 65535) ? http_port : kCompanionDefaultHttpPort;

    CompanionClient probe;
    probe.Configure(ip, port, "");
    int status_code = 0;
    std::string resp_body, err;
    if (!probe.SendJsonRequest("GET", "/api/companion/discover", "", false, resp_body, status_code, err, 2500)) {
        return false;
    }
    if (status_code < 200 || status_code >= 300) return false;
    std::string proto;
    if (!ExtractJsonStringField(resp_body, "protocol", proto) || proto != "360CENTRAL_COMPANION_V1") {
        return false;
    }
    out_host = DiscoveredCompanionHost();
    ExtractJsonStringField(resp_body, "name", out_host.name);
    ExtractJsonStringField(resp_body, "os", out_host.os_name);
    ExtractJsonStringField(resp_body, "host_ip", out_host.host_ip);
    ExtractJsonIntField(resp_body, "http_port", out_host.http_port);
    ExtractJsonBoolField(resp_body, "ai_enabled", out_host.ai_enabled);
    ExtractJsonStringField(resp_body, "ai_model", out_host.ai_model);
    ExtractJsonStringField(resp_body, "version", out_host.version);
    if (out_host.host_ip.empty() || out_host.host_ip == "127.0.0.1") out_host.host_ip = ip;
    if (out_host.http_port <= 0) out_host.http_port = port;
    return true;
}

static void ParseAndAppendDiscoveredHost(
    const std::string& txt,
    u32 sender_ip_host_order,
    const std::string& broadcast_ip,
    std::vector<DiscoveredCompanionHost>& out_hosts
) {
    std::string proto;
    if (!ExtractJsonStringField(txt, "protocol", proto) || proto != "360CENTRAL_COMPANION_V1") {
        return;
    }

    DiscoveredCompanionHost h;
    ExtractJsonStringField(txt, "name", h.name);
    ExtractJsonStringField(txt, "os", h.os_name);
    ExtractJsonStringField(txt, "host_ip", h.host_ip);
    ExtractJsonIntField(txt, "http_port", h.http_port);
    ExtractJsonBoolField(txt, "ai_enabled", h.ai_enabled);
    ExtractJsonStringField(txt, "ai_model", h.ai_model);
    ExtractJsonStringField(txt, "version", h.version);

    char ip_buf[32];
    C360_SNPRINTF(ip_buf, sizeof(ip_buf), "%u.%u.%u.%u",
                  (sender_ip_host_order >> 24) & 0xFFu,
                  (sender_ip_host_order >> 16) & 0xFFu,
                  (sender_ip_host_order >> 8) & 0xFFu,
                  sender_ip_host_order & 0xFFu);
    if (h.host_ip.empty() || h.host_ip == "127.0.0.1" || broadcast_ip == "127.0.0.1") {
        h.host_ip = ip_buf;
    }
    if (h.http_port <= 0) h.http_port = kCompanionDefaultHttpPort;

    for (size_t j = 0; j < out_hosts.size(); ++j) {
        if (out_hosts[j].host_ip == h.host_ip && out_hosts[j].http_port == h.http_port) {
            return;
        }
    }
    out_hosts.push_back(h);
}

#ifdef __XSDK__
// Fast parallel non-blocking TCP /24 subnet sweep on port 36001 (used ONLY when UDP broadcast is blocked)
static void SweepLocalSubnetHttp(
    int http_port,
    std::vector<DiscoveredCompanionHost>& out_hosts
) {
    struct in_addr my_ip;
    std::memset(&my_ip, 0, sizeof(my_ip));
    if (xsdk_net_address(&my_ip) != 0 || my_ip.s_addr == 0) return;

    u32 my_h = ntohl(my_ip.s_addr);
    u32 a = (my_h >> 24) & 0xFFu;
    u32 b = (my_h >> 16) & 0xFFu;
    u32 c = (my_h >> 8) & 0xFFu;
    u32 self_d = my_h & 0xFFu;
    if (a == 0 || a == 127 || (a == 169 && b == 254)) return;

    int port = (http_port > 0 && http_port <= 65535) ? http_port : kCompanionDefaultHttpPort;
    const int kBatch = 20;

    for (int start = 1; start <= 254 && out_hosts.empty(); start += kBatch) {
        int fds[20];
        int hosts_d[20];
        struct pollfd pfds[20];
        int n = 0;

        for (int d = start; d < start + kBatch && d <= 254; ++d) {
            if (static_cast<u32>(d) == self_d) continue;
            int s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (s < 0) break;
            int flags = fcntl(s, F_GETFL, 0);
            if (flags < 0) flags = 0;
            fcntl(s, F_SETFL, flags | O_NONBLOCK);

            sockaddr_in dst;
            std::memset(&dst, 0, sizeof(dst));
            dst.sin_family = AF_INET;
            dst.sin_port = htons(static_cast<u16>(port));
            dst.sin_addr.s_addr = htonl((a << 24) | (b << 16) | (c << 8) | static_cast<u32>(d));

            int rc = connect(s, reinterpret_cast<sockaddr*>(&dst), sizeof(dst));
            if (rc == 0) {
                // Immediate connect on LAN!
                ::close(s);
                char cand_ip[32];
                C360_SNPRINTF(cand_ip, sizeof(cand_ip), "%u.%u.%u.%d", a, b, c, d);
                DiscoveredCompanionHost found;
                if (CompanionClient::ProbeHostHttp(cand_ip, port, found)) {
                    out_hosts.push_back(found);
                }
                continue;
            }
            if (errno != EINPROGRESS && errno != EWOULDBLOCK) {
                ::close(s);
                continue;
            }
            fds[n] = s;
            hosts_d[n] = d;
            pfds[n].fd = s;
            pfds[n].events = POLLOUT;
            pfds[n].revents = 0;
            ++n;
        }

        if (n > 0) {
            int ready = poll(pfds, static_cast<unsigned int>(n), 130);
            std::vector<std::string> open_candidates;
            if (ready > 0) {
                for (int i = 0; i < n; ++i) {
                    if (pfds[i].revents & POLLOUT) {
                        int so_err = 0;
                        socklen_t elen = sizeof(so_err);
                        if (getsockopt(fds[i], SOL_SOCKET, SO_ERROR, &so_err, &elen) == 0 && so_err == 0) {
                            char cand_ip[32];
                            C360_SNPRINTF(cand_ip, sizeof(cand_ip), "%u.%u.%u.%d", a, b, c, hosts_d[i]);
                            open_candidates.push_back(cand_ip);
                        }
                    }
                }
            }
            for (int i = 0; i < n; ++i) {
                ::close(fds[i]);
            }
            for (size_t k = 0; k < open_candidates.size(); ++k) {
                DiscoveredCompanionHost found;
                if (CompanionClient::ProbeHostHttp(open_candidates[k], port, found)) {
                    bool dup = false;
                    for (size_t j = 0; j < out_hosts.size(); ++j) {
                        if (out_hosts[j].host_ip == found.host_ip && out_hosts[j].http_port == found.http_port) {
                            dup = true;
                            break;
                        }
                    }
                    if (!dup) out_hosts.push_back(found);
                }
            }
        }
    }
}
#endif

bool CompanionClient::DiscoverHostsOnLan(
    std::vector<DiscoveredCompanionHost>& out_hosts,
    int udp_port,
    int timeout_ms,
    const std::string& broadcast_ip,
    const std::string& hint_host_ip,
    int hint_http_port,
    bool allow_tcp_sweep
) {
    out_hosts.clear();

    c360_csock_t sock = socket(AF_INET, SOCK_DGRAM, 0);
#ifdef __XSDK__
    if (sock == C360_CSOCK_INVALID) {
        EnsureXsdkInsecureSocketsReady(false);
        sock = socket(AF_INET, SOCK_DGRAM, 0);
    }
#endif
    if (sock != C360_CSOCK_INVALID) {
        int bcast = 1;
        setsockopt(sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&bcast), sizeof(bcast));
        SetCompSocketTimeout(sock, timeout_ms > 100 ? timeout_ms : 250);

        // Bind ephemeral local port so embedded/Xbox stacks always route UDP replies back cleanly
        sockaddr_in local_addr;
        std::memset(&local_addr, 0, sizeof(local_addr));
        local_addr.sin_family = AF_INET;
        local_addr.sin_port = 0;
        local_addr.sin_addr.s_addr = htonl(INADDR_ANY);
        bind(sock, reinterpret_cast<sockaddr*>(&local_addr), sizeof(local_addr));

        // Build target list: limited broadcast + subnet-directed broadcast (/24) + optional hint unicast
        std::vector<std::string> targets;
        targets.push_back(broadcast_ip);
#ifdef __XSDK__
        struct in_addr my_ip;
        std::memset(&my_ip, 0, sizeof(my_ip));
        if (xsdk_net_address(&my_ip) == 0 && my_ip.s_addr != 0) {
            u32 h = ntohl(my_ip.s_addr);
            char sb[32];
            C360_SNPRINTF(sb, sizeof(sb), "%u.%u.%u.255",
                          (h >> 24) & 0xFFu, (h >> 16) & 0xFFu, (h >> 8) & 0xFFu);
            if (std::string(sb) != broadcast_ip) targets.push_back(sb);
        }
#endif
        std::string hint_clean = TrimAscii(hint_host_ip);
        if (!hint_clean.empty()) {
            std::string hint_bcast = DeriveSubnetBroadcast24(hint_clean);
            if (!hint_bcast.empty() && hint_bcast != broadcast_ip) {
                bool dup_t = false;
                for (size_t k = 0; k < targets.size(); ++k) if (targets[k] == hint_bcast) dup_t = true;
                if (!dup_t) targets.push_back(hint_bcast);
            }
            if (hint_clean != broadcast_ip) targets.push_back(hint_clean);
        }

        // Send up to 2 quick bursts (at t=0 and t=~300ms if no replies yet) for Wi-Fi reliability
        int per_burst_ms = (timeout_ms > 300) ? (timeout_ms / 2) : timeout_ms;
        if (per_burst_ms < 220) per_burst_ms = 220;

        char buf[2048];
        for (int burst = 0; burst < 2; ++burst) {
            for (size_t ti = 0; ti < targets.size(); ++ti) {
                SendDiscoverProbeTo(sock, targets[ti], udp_port);
            }

            for (int attempt = 0; attempt < 8; ++attempt) {
                int slice_ms = (attempt == 0) ? per_burst_ms : 120;
#ifdef __XSDK__
                struct pollfd pfd;
                pfd.fd = sock;
                pfd.events = POLLIN;
                pfd.revents = 0;
                int ready = poll(&pfd, 1, slice_ms);
#else
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(sock, &rfds);
                struct timeval tv;
                tv.tv_sec = slice_ms / 1000;
                tv.tv_usec = (slice_ms % 1000) * 1000;

                int ready = select(static_cast<int>(sock) + 1, &rfds, NULL, NULL, &tv);
#endif
                if (ready <= 0) break;

                sockaddr_in from;
                std::memset(&from, 0, sizeof(from));
#if defined(_XBOX) || defined(_WIN32)
                int from_len = sizeof(from);
#else
                socklen_t from_len = sizeof(from);
#endif
                int got = recvfrom(sock, buf, sizeof(buf) - 1, 0,
                                   reinterpret_cast<sockaddr*>(&from), &from_len);
                if (got <= 0) break;
                buf[got] = '\0';

                std::string txt(buf, static_cast<size_t>(got));
                ParseAndAppendDiscoveredHost(txt, ntohl(from.sin_addr.s_addr), broadcast_ip, out_hosts);
            }

            if (!out_hosts.empty()) break;
        }
        C360_CSOCK_CLOSE(sock);
    }

    // Layer 2: Direct HTTP probe fallback to hint IP when router/firewall drops UDP broadcast
    if (out_hosts.empty() && !hint_host_ip.empty()) {
        DiscoveredCompanionHost direct;
        if (ProbeHostHttp(hint_host_ip, hint_http_port, direct)) {
            out_hosts.push_back(direct);
        }
    }

    // Layer 3: Passive UDP beacon catch on port 36000 (catches PC's 2s outbound LAN broadcast
    // even when Windows Firewall blocks unsolicited inbound UDP probes from the Xbox 360)
    if (out_hosts.empty() && broadcast_ip != "127.0.0.1" && udp_port > 0) {
        c360_csock_t bsock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (bsock != C360_CSOCK_INVALID) {
            int reuse = 1;
            setsockopt(bsock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));
            sockaddr_in baddr;
            std::memset(&baddr, 0, sizeof(baddr));
            baddr.sin_family = AF_INET;
            baddr.sin_port = htons(static_cast<u16>(udp_port));
            baddr.sin_addr.s_addr = htonl(INADDR_ANY);
            if (bind(bsock, reinterpret_cast<sockaddr*>(&baddr), sizeof(baddr)) == 0) {
                int listen_ms = (timeout_ms >= 900) ? 2100 : timeout_ms;
                char buf[2048];
#ifdef __XSDK__
                struct pollfd pfd;
                pfd.fd = bsock;
                pfd.events = POLLIN;
                pfd.revents = 0;
                int ready = poll(&pfd, 1, listen_ms);
#else
                fd_set rfds;
                FD_ZERO(&rfds);
                FD_SET(bsock, &rfds);
                struct timeval tv;
                tv.tv_sec = listen_ms / 1000;
                tv.tv_usec = (listen_ms % 1000) * 1000;
                int ready = select(static_cast<int>(bsock) + 1, &rfds, NULL, NULL, &tv);
#endif
                if (ready > 0) {
                    sockaddr_in from;
                    std::memset(&from, 0, sizeof(from));
#if defined(_XBOX) || defined(_WIN32)
                    int from_len = sizeof(from);
#else
                    socklen_t from_len = sizeof(from);
#endif
                    int got = recvfrom(bsock, buf, sizeof(buf) - 1, 0,
                                       reinterpret_cast<sockaddr*>(&from), &from_len);
                    if (got > 0) {
                        buf[got] = '\0';
                        ParseAndAppendDiscoveredHost(
                            std::string(buf, static_cast<size_t>(got)),
                            ntohl(from.sin_addr.s_addr), broadcast_ip, out_hosts
                        );
                    }
                }
            }
            C360_CSOCK_CLOSE(bsock);
        }
    }

    // Layer 4: Fast parallel non-blocking TCP /24 subnet sweep on port 36001 (works even when
    // Wi-Fi AP isolation or strict firewalls block 100% of UDP broadcast packets)
#ifdef __XSDK__
    if (out_hosts.empty() && allow_tcp_sweep && broadcast_ip != "127.0.0.1") {
        SweepLocalSubnetHttp(hint_http_port > 0 ? hint_http_port : kCompanionDefaultHttpPort, out_hosts);
    }
#else
    (void)allow_tcp_sweep;
#endif
    return !out_hosts.empty();
}

bool CompanionClient::SendJsonRequest(
    const std::string& method,
    const std::string& path,
    const std::string& json_body,
    bool include_auth,
    std::string& out_response_json,
    int& out_status_code,
    std::string& out_error,
    int timeout_ms
) const {
    out_response_json.clear();
    out_status_code = 0;
    out_error.clear();

    if (host_ip_.empty()) {
        out_error = "No PC Companion host configured.";
        return false;
    }

#ifdef __XSDK__
    struct in_addr comp_in;
    if (inet_pton(AF_INET, host_ip_.c_str(), &comp_in) != 1) {
        out_error = "Invalid Companion IPv4 address: " + host_ip_;
        return false;
    }
    unsigned long ip_be = static_cast<unsigned long>(comp_in.s_addr);
#else
    unsigned long ip_be = inet_addr(host_ip_.c_str());
    if (ip_be == INADDR_NONE) {
        out_error = "Invalid Companion IPv4 address: " + host_ip_;
        return false;
    }
#endif

    c360_csock_t sock = socket(AF_INET, SOCK_STREAM, 0);
#ifdef __XSDK__
    if (sock == C360_CSOCK_INVALID) {
        EnsureXsdkInsecureSocketsReady(false);
        sock = socket(AF_INET, SOCK_STREAM, 0);
    }
#endif
    if (sock == C360_CSOCK_INVALID) {
        out_error = "socket() failed";
        return false;
    }
    SetCompSocketTimeout(sock, timeout_ms);

    sockaddr_in addr;
    std::memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<u16>(http_port_));
    addr.sin_addr.s_addr = static_cast<u32>(ip_be);

    if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        C360_CSOCK_CLOSE(sock);
        out_error = "Could not reach PC Companion at " + host_ip_;
        return false;
    }

    std::ostringstream req;
    req << method << " " << path << " HTTP/1.1\r\n";
    req << "Host: " << host_ip_ << ":" << http_port_ << "\r\n";
    req << "User-Agent: 360Central-Xbox360/0.5\r\n";
    if (include_auth && !token_.empty()) {
        req << "Authorization: Bearer " << token_ << "\r\n";
    }
    if (!json_body.empty() || method == "POST") {
        req << "Content-Type: application/json\r\n";
        req << "Content-Length: " << json_body.size() << "\r\n";
    }
    req << "Connection: close\r\n\r\n";
    req << json_body;
    std::string req_str = req.str();

    size_t sent_tot = 0;
    while (sent_tot < req_str.size()) {
        int s = send(sock, req_str.c_str() + sent_tot, static_cast<int>(req_str.size() - sent_tot), 0);
        if (s <= 0) {
            C360_CSOCK_CLOSE(sock);
            out_error = "Send to PC Companion failed.";
            return false;
        }
        sent_tot += static_cast<size_t>(s);
    }

    std::string raw;
    char chunk[4096];
    for (;;) {
        int got = recv(sock, chunk, sizeof(chunk), 0);
        if (got <= 0) break;
        raw.append(chunk, static_cast<size_t>(got));
        if (raw.size() > 4 * 1024 * 1024) break;
    }
    C360_CSOCK_CLOSE(sock);

    size_t sep = raw.find("\r\n\r\n");
    if (sep == std::string::npos) {
        out_error = "Malformed HTTP response from PC Companion.";
        return false;
    }

    std::string hdr = raw.substr(0, sep);
    size_t sp1 = hdr.find(' ');
    if (sp1 != std::string::npos) {
        out_status_code = std::atoi(hdr.c_str() + sp1 + 1);
    }
    out_response_json = raw.substr(sep + 4);

    if (out_status_code < 200 || out_status_code >= 300) {
        std::string api_err;
        if (ExtractJsonStringField(out_response_json, "error", api_err) && !api_err.empty()) {
            out_error = api_err;
        } else {
            char ebuf[96];
            C360_SNPRINTF(ebuf, sizeof(ebuf), "PC Companion HTTP %d", out_status_code);
            out_error = ebuf;
        }
        return false;
    }
    return true;
}

bool CompanionClient::PairWithPin(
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
) {
    host_ip_ = TrimAscii(host_ip);
    http_port_ = (http_port > 0) ? http_port : kCompanionDefaultHttpPort;

    std::ostringstream body;
    body << "{";
    body << "\"pin\":\"" << EscapeJsonString(TrimAscii(pin_6_digits)) << "\",";
    body << "\"console_name\":\"" << EscapeJsonString(console_name) << "\",";
    body << "\"console_ip\":\"" << EscapeJsonString(console_ip) << "\",";
    body << "\"ftp_port\":" << ftp_port << ",";
    body << "\"ftp_user\":\"" << EscapeJsonString(ftp_user) << "\",";
    body << "\"ftp_pass\":\"" << EscapeJsonString(ftp_pass) << "\",";
    body << "\"ftp_device\":\"" << EscapeJsonString(ftp_device) << "\",";
    body << "\"auto_configure_ftp\":true";
    body << "}";

    std::string resp;
    int code = 0;
    if (!SendJsonRequest("POST", "/api/companion/pair", body.str(), false, resp, code, out_error, 10000)) {
        return false;
    }

    std::string tok;
    if (!ExtractJsonStringField(resp, "token", tok) || tok.empty()) {
        out_error = "Pairing succeeded but no token was returned.";
        return false;
    }
    token_ = tok;

    last_status_ = CompanionStatus();
    last_status_.connected = true;
    ExtractJsonStringField(resp, "host_name", last_status_.host_name);
    ExtractJsonStringField(resp, "os", last_status_.os_name);
    ExtractJsonStringField(resp, "version", last_status_.version);
    ExtractJsonBoolField(resp, "ai_enabled", last_status_.ai_enabled);
    ExtractJsonStringField(resp, "ai_model", last_status_.ai_model);
    last_status_.badge_text = "PC Connected · " + (last_status_.os_name.empty() ? std::string("PC") : last_status_.os_name);
    return true;
}

bool CompanionClient::FetchStatus(CompanionStatus& out_status, std::string& out_error) {
    out_status = CompanionStatus();
    std::string resp;
    int code = 0;
    if (!SendJsonRequest("GET", "/api/companion/status", "", true, resp, code, out_error, 6000)) {
        last_status_.connected = false;
        last_status_.badge_text = "PC Offline";
        return false;
    }

    out_status.connected = true;
    ExtractJsonStringField(resp, "host_name", out_status.host_name);
    ExtractJsonStringField(resp, "os", out_status.os_name);
    ExtractJsonStringField(resp, "version", out_status.version);
    ExtractJsonBoolField(resp, "ai_enabled", out_status.ai_enabled);
    ExtractJsonStringField(resp, "ai_model", out_status.ai_model);
    ExtractJsonIntField(resp, "active_queue_count", out_status.active_queue_count);
    ExtractJsonIntField(resp, "queued_count", out_status.queued_count);
    ExtractJsonBoolField(resp, "queue_paused", out_status.queue_paused);
    ExtractJsonBoolField(resp, "xbox_ftp_connected", out_status.xbox_ftp_connected);
    out_status.badge_text = "PC Connected · " + (out_status.os_name.empty() ? std::string("PC") : out_status.os_name);
    last_status_ = out_status;
    return true;
}

bool CompanionClient::SearchDiscover(
    const std::string& query,
    const std::string& console_key,
    std::vector<CompanionDiscoverItem>& out_items,
    std::string& out_error,
    int limit
) {
    out_items.clear();
    std::ostringstream body;
    body << "{\"mode\":\"search\",\"query\":\"" << EscapeJsonString(query)
         << "\",\"console\":\"" << EscapeJsonString(console_key.empty() ? std::string("all") : console_key)
         << "\",\"limit\":" << limit << "}";

    std::string resp;
    int code = 0;
    if (!SendJsonRequest("POST", "/api/companion/discover/search", body.str(), true, resp, code, out_error, 15000)) {
        return false;
    }

    std::vector<std::string> blocks;
    ExtractObjectBlocksFromArray(resp, "items", blocks);
    if (blocks.empty()) ExtractObjectBlocksFromArray(resp, "results", blocks);

    for (size_t i = 0; i < blocks.size(); ++i) {
        CompanionDiscoverItem it;
        ExtractJsonStringField(blocks[i], "identifier", it.identifier);
        ExtractJsonStringField(blocks[i], "title", it.title);
        ExtractJsonStringField(blocks[i], "console", it.console_key);
        ExtractJsonU64Field(blocks[i], "size", it.size_bytes);
        if (it.title.empty()) it.title = it.identifier;
        it.is_file_entry = false;
        if (!it.identifier.empty()) out_items.push_back(it);
    }
    return true;
}

bool CompanionClient::ListDiscoverItemFiles(
    const std::string& identifier,
    const std::string& console_key,
    const std::string& query,
    std::vector<CompanionDiscoverItem>& out_files,
    std::string& out_error,
    int limit
) {
    out_files.clear();
    std::ostringstream body;
    body << "{\"mode\":\"files\",\"identifier\":\"" << EscapeJsonString(identifier)
         << "\",\"console\":\"" << EscapeJsonString(console_key.empty() ? std::string("all") : console_key)
         << "\",\"query\":\"" << EscapeJsonString(query)
         << "\",\"limit\":" << limit << "}";

    std::string resp;
    int code = 0;
    if (!SendJsonRequest("POST", "/api/companion/discover/search", body.str(), true, resp, code, out_error, 15000)) {
        return false;
    }

    std::vector<std::string> blocks;
    ExtractObjectBlocksFromArray(resp, "files", blocks);
    for (size_t i = 0; i < blocks.size(); ++i) {
        CompanionDiscoverItem it;
        it.identifier = identifier;
        it.is_file_entry = true;
        if (!ExtractJsonStringField(blocks[i], "name", it.filename)) {
            ExtractJsonStringField(blocks[i], "filename", it.filename);
        }
        ExtractJsonStringField(blocks[i], "console", it.console_key);
        ExtractJsonU64Field(blocks[i], "size", it.size_bytes);
        ExtractJsonBoolField(blocks[i], "is_archive_pack", it.is_archive_pack);
        it.title = BaseName(it.filename);
        if (!it.filename.empty()) out_files.push_back(it);
    }
    return true;
}

bool CompanionClient::BrowseDiscoverArchivePack(
    const std::string& identifier,
    const std::string& archive_filename,
    const std::string& console_key,
    const std::string& query,
    std::vector<CompanionDiscoverItem>& out_files,
    std::string& out_error,
    int limit
) {
    out_files.clear();
    std::ostringstream body;
    body << "{\"mode\":\"archive\",\"identifier\":\"" << EscapeJsonString(identifier)
         << "\",\"archive\":\"" << EscapeJsonString(archive_filename)
         << "\",\"console\":\"" << EscapeJsonString(console_key.empty() ? std::string("all") : console_key)
         << "\",\"query\":\"" << EscapeJsonString(query)
         << "\",\"limit\":" << limit << "}";

    std::string resp;
    int code = 0;
    if (!SendJsonRequest("POST", "/api/companion/discover/search", body.str(), true, resp, code, out_error, 20000)) {
        return false;
    }

    std::vector<std::string> blocks;
    ExtractObjectBlocksFromArray(resp, "files", blocks);
    for (size_t i = 0; i < blocks.size(); ++i) {
        CompanionDiscoverItem it;
        it.identifier = identifier;
        it.is_file_entry = true;
        it.is_archive_pack = false;
        if (!ExtractJsonStringField(blocks[i], "download_filename", it.filename)) {
            if (!ExtractJsonStringField(blocks[i], "name", it.filename)) {
            ExtractJsonStringField(blocks[i], "filename", it.filename);
        }
        }
        ExtractJsonStringField(blocks[i], "console", it.console_key);
        ExtractJsonU64Field(blocks[i], "size", it.size_bytes);
        if (!ExtractJsonStringField(blocks[i], "display_name", it.title) || it.title.empty()) {
            it.title = BaseName(it.filename);
        }
        if (!it.filename.empty()) out_files.push_back(it);
    }
    return true;
}

bool CompanionClient::EnqueueDownload(
    const std::string& identifier,
    const std::string& filename,
    const std::string& console_key,
    const std::string& title,
    std::string& out_batch_id,
    std::string& out_error
) {
    out_batch_id.clear();
    std::ostringstream body;
    body << "{\"target_paired_console\":true,\"items\":[{";
    body << "\"identifier\":\"" << EscapeJsonString(identifier) << "\",";
    body << "\"filename\":\"" << EscapeJsonString(filename) << "\",";
    body << "\"console\":\"" << EscapeJsonString(console_key.empty() ? std::string("auto") : console_key) << "\",";
    body << "\"item_title\":\"" << EscapeJsonString(title) << "\"";
    body << "}]}";

    std::string resp;
    int code = 0;
    if (!SendJsonRequest("POST", "/api/companion/queue/add", body.str(), true, resp, code, out_error, 12000)) {
        return false;
    }
    ExtractJsonStringField(resp, "batch_id", out_batch_id);
    return true;
}

bool CompanionClient::FetchQueue(CompanionQueueSnapshot& out_snap, std::string& out_error) {
    out_snap = CompanionQueueSnapshot();
    std::string resp;
    int code = 0;
    if (!SendJsonRequest("GET", "/api/companion/queue", "", true, resp, code, out_error, 8000)) {
        return false;
    }
    ExtractJsonBoolField(resp, "paused", out_snap.paused);
    ExtractJsonIntField(resp, "active", out_snap.active_count);
    ExtractJsonIntField(resp, "queued", out_snap.queued_count);
    ExtractJsonIntField(resp, "completed", out_snap.completed_count);
    ExtractJsonIntField(resp, "error", out_snap.error_count);

    std::vector<std::string> blocks;
    ExtractObjectBlocksFromArray(resp, "items", blocks);
    for (size_t i = 0; i < blocks.size(); ++i) {
        CompanionQueueItem qi;
        ExtractJsonStringField(blocks[i], "id", qi.id);
        ExtractJsonStringField(blocks[i], "display_name", qi.display_name);
        ExtractJsonStringField(blocks[i], "console_name", qi.console_name);
        ExtractJsonStringField(blocks[i], "status", qi.status);
        ExtractJsonStringField(blocks[i], "stage", qi.stage);
        ExtractJsonU64Field(blocks[i], "bytes_done", qi.bytes_done);
        ExtractJsonU64Field(blocks[i], "bytes_total", qi.bytes_total);
        ExtractJsonStringField(blocks[i], "error", qi.error);
        out_snap.items.push_back(qi);
    }
    return true;
}

bool CompanionClient::PauseQueue(std::string& out_error) {
    std::string resp;
    int code = 0;
    return SendJsonRequest("POST", "/api/companion/queue/pause", "{}", true, resp, code, out_error, 8000);
}

bool CompanionClient::ResumeQueue(std::string& out_error) {
    std::string resp;
    int code = 0;
    return SendJsonRequest("POST", "/api/companion/queue/resume", "{}", true, resp, code, out_error, 8000);
}

bool CompanionClient::StartAiPrompt(const std::string& prompt, std::string& out_run_id, std::string& out_error) {
    out_run_id.clear();
    std::ostringstream body;
    body << "{\"prompt\":\"" << EscapeJsonString(prompt) << "\"}";

    std::string resp;
    int code = 0;
    if (!SendJsonRequest("POST", "/api/companion/ai/run", body.str(), true, resp, code, out_error, 12000)) {
        return false;
    }
    return ExtractJsonStringField(resp, "run_id", out_run_id) && !out_run_id.empty();
}

bool CompanionClient::PollAiRun(const std::string& run_id, CompanionAiRunState& out_state, std::string& out_error) {
    out_state = CompanionAiRunState();
    out_state.run_id = run_id;
    std::string resp;
    int code = 0;
    if (!SendJsonRequest("GET", "/api/companion/ai/status/" + run_id, "", true, resp, code, out_error, 8000)) {
        return false;
    }
    ExtractJsonStringField(resp, "status", out_state.status);
    ExtractJsonStringField(resp, "stage", out_state.stage);
    ExtractJsonStringField(resp, "reply", out_state.reply);
    ExtractJsonStringField(resp, "error", out_state.error);
    ExtractJsonIntField(resp, "download_batches", out_state.download_batches);
    return true;
}

bool CompanionClient::SyncWishlistToPc(
    const std::string& dash_dir,
    bool auto_start,
    int& out_synced_count,
    std::string& out_batch_id,
    std::string& out_error
) {
    out_synced_count = 0;
    out_batch_id.clear();

    std::vector<PendingWishlistItem> pending;
    LoadPendingWishlist(dash_dir, pending);
    if (pending.empty()) return true;

    std::ostringstream body;
    body << "{\"auto_start\":" << (auto_start ? "true" : "false") << ",\"items\":[";
    for (size_t i = 0; i < pending.size(); ++i) {
        if (i > 0) body << ",";
        body << "{\"identifier\":\"" << EscapeJsonString(pending[i].identifier)
             << "\",\"filename\":\"" << EscapeJsonString(pending[i].filename)
             << "\",\"title\":\"" << EscapeJsonString(pending[i].title)
             << "\",\"console\":\"" << EscapeJsonString(pending[i].console_key) << "\"}";
    }
    body << "]}";

    std::string resp;
    int code = 0;
    if (!SendJsonRequest("POST", "/api/companion/sync-wishlist", body.str(), true, resp, code, out_error, 15000)) {
        return false;
    }
    ExtractJsonIntField(resp, "synced_count", out_synced_count);
    ExtractJsonStringField(resp, "batch_id", out_batch_id);
    if (out_synced_count > 0) {
        ClearPendingWishlist(dash_dir);
    }
    return true;
}

bool CompanionClient::SyncStreamReceiverConfig(
    bool audio_enabled,
    bool video_enabled,
    std::string& out_host_ip,
    int& out_audio_port,
    int& out_video_port,
    std::string& out_error
) {
    out_host_ip = host_ip_;
    out_audio_port = 36002;
    out_video_port = 36003;

    std::ostringstream body;
    body << "{\"audio_enabled\":" << (audio_enabled ? "true" : "false")
         << ",\"video_enabled\":" << (video_enabled ? "true" : "false") << "}";

    std::string resp;
    int code = 0;
    if (!SendJsonRequest("POST", "/api/companion/stream/config", body.str(), true, resp, code, out_error, 8000)) {
        return false;
    }
    ExtractJsonStringField(resp, "host_ip", out_host_ip);
    ExtractJsonIntField(resp, "audio_port", out_audio_port);
    ExtractJsonIntField(resp, "video_port", out_video_port);
    return true;
}

} // namespace c360
