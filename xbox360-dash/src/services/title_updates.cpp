#include "title_updates.h"
#include "parsers/stfs_parser.h"
#include "services/file_manager.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#if defined(_XBOX)
#include <xtl.h>
#include <winsockx.h>
typedef SOCKET c360_http_sock_t;
#define C360_HTTP_INVALID_SOCK INVALID_SOCKET
#define C360_HTTP_CLOSE(s) closesocket(s)
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET c360_http_sock_t;
#define C360_HTTP_INVALID_SOCK INVALID_SOCKET
#define C360_HTTP_CLOSE(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#ifdef C360_HAS_CURL
#include <curl/curl.h>
#endif
#ifdef __XSDK__
#include <errno.h>
#include "xsdk/log.h"
#include "xsdk/net.h"
#endif
typedef int c360_http_sock_t;
#define C360_HTTP_INVALID_SOCK (-1)
#define C360_HTTP_CLOSE(s) ::close(s)
#endif

namespace c360 {

namespace {

#ifndef C360_HAS_CURL
static bool ParseHttpUrl(
    const std::string& url,
    std::string& out_host,
    int& out_port,
    std::string& out_path
) {
    out_host.clear();
    out_port = 80;
    out_path = "/";

    std::string rest = url;
    if (ToLowerAscii(rest).compare(0, 7, "http://") == 0) {
        rest = rest.substr(7);
    } else if (ToLowerAscii(rest).compare(0, 8, "https://") == 0) {
        // Standalone raw HTTP client does not perform TLS (Phase 6 adds mbedTLS)
        return false;
    }

    size_t slash = rest.find('/');
    std::string hostport = (slash == std::string::npos) ? rest : rest.substr(0, slash);
    out_path = (slash == std::string::npos) ? std::string("/") : rest.substr(slash);

    size_t colon = hostport.rfind(':');
    if (colon != std::string::npos) {
        out_host = hostport.substr(0, colon);
        out_port = std::atoi(hostport.substr(colon + 1).c_str());
        if (out_port <= 0 || out_port > 65535) out_port = 80;
    } else {
        out_host = hostport;
    }
    return !out_host.empty();
}

static bool ResolveIpv4Address(const std::string& host, u32& out_addr_be) {
#ifdef __XSDK__
    struct in_addr direct_in;
    if (inet_pton(AF_INET, host.c_str(), &direct_in) == 1) {
        out_addr_be = static_cast<u32>(direct_in.s_addr);
        return true;
    }
    struct addrinfo hints;
    std::memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    struct addrinfo* res = NULL;
    if (getaddrinfo(host.c_str(), NULL, &hints, &res) != 0 || !res) {
        return false;
    }
    const struct sockaddr_in* resolved = reinterpret_cast<const struct sockaddr_in*>(res->ai_addr);
    out_addr_be = static_cast<u32>(resolved->sin_addr.s_addr);
    freeaddrinfo(res);
    return true;
#else
    unsigned long direct = inet_addr(host.c_str());
    if (direct != INADDR_NONE) {
        out_addr_be = static_cast<u32>(direct);
        return true;
    }
#ifdef _XBOX
    XNDNS* dns = NULL;
    WSAEVENT ev = WSACreateEvent();
    if (XNetDnsLookup(host.c_str(), ev, &dns) == 0 && dns) {
        for (int wait_i = 0; wait_i < 50 && dns->iStatus == WSAEINPROGRESS; ++wait_i) {
            Sleep(50);
        }
        bool ok = (dns->iStatus == 0 && dns->cina > 0);
        if (ok) {
            out_addr_be = static_cast<u32>(dns->aina[0].s_addr);
        }
        XNetDnsRelease(dns);
        if (ev) WSACloseEvent(ev);
        return ok;
    }
    if (ev) WSACloseEvent(ev);
    return false;
#else
    struct hostent* he = gethostbyname(host.c_str());
    if (!he || !he->h_addr_list || !he->h_addr_list[0]) return false;
    u32 ip = 0;
    std::memcpy(&ip, he->h_addr_list[0], 4);
    out_addr_be = ip;
    return true;
#endif
#endif
}

static void SetSocketTimeouts(c360_http_sock_t sock, int timeout_ms) {
#if defined(_XBOX) || defined(_WIN32)
    DWORD tv = static_cast<DWORD>(timeout_ms);
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#else
    struct timeval tv;
    tv.tv_sec = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&tv), sizeof(tv));
#endif
}

static bool DecodeChunkedBody(const std::vector<u8>& raw, size_t body_offset, std::vector<u8>& out_body) {
    out_body.clear();
    size_t pos = body_offset;
    while (pos < raw.size()) {
        size_t crlf = pos;
        while (crlf + 1 < raw.size() && !(raw[crlf] == '\r' && raw[crlf + 1] == '\n')) {
            ++crlf;
        }
        if (crlf + 1 >= raw.size()) break;
        std::string hex_len(reinterpret_cast<const char*>(&raw[pos]), crlf - pos);
        size_t semi = hex_len.find(';');
        if (semi != std::string::npos) hex_len.resize(semi);
        unsigned long chunk_len = std::strtoul(hex_len.c_str(), NULL, 16);
        pos = crlf + 2;
        if (chunk_len == 0) return true;
        if (pos + chunk_len > raw.size()) return false;
        out_body.insert(out_body.end(), raw.begin() + static_cast<long>(pos),
                        raw.begin() + static_cast<long>(pos + chunk_len));
        pos += chunk_len;
        if (pos + 1 < raw.size() && raw[pos] == '\r' && raw[pos + 1] == '\n') {
            pos += 2;
        }
    }
    return !out_body.empty();
}
#endif // !C360_HAS_CURL

static u32 ParseHexU32(const std::string& hex_str) {
    std::string s = TrimAscii(hex_str);
    if (s.size() >= 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s = s.substr(2);
    }
    if (s.empty()) return 0;
    return static_cast<u32>(std::strtoul(s.c_str(), NULL, 16));
}

static size_t FindMatchingBraceLocal(const std::string& text, size_t open_pos) {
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

static bool IsDisabledSuffix(const std::string& name) {
    std::string lo = ToLowerAscii(name);
    const std::string sfx = ".disabled";
    return lo.size() > sfx.size() && lo.compare(lo.size() - sfx.size(), sfx.size(), sfx) == 0;
}

static bool RemoteTuSortPred(const RemoteTitleUpdate& a, const RemoteTitleUpdate& b) {
    if (a.media_id_match != b.media_id_match) return a.media_id_match > b.media_id_match;
    int va = std::atoi(a.version.c_str());
    int vb = std::atoi(b.version.c_str());
    if (va != vb) return va > vb;
    return a.display_name < b.display_name;
}

static bool InstalledTuSortPred(const InstalledTitleUpdate& a, const InstalledTitleUpdate& b) {
    if (a.enabled != b.enabled) return a.enabled > b.enabled;
    return ToLowerAscii(a.filename) < ToLowerAscii(b.filename);
}

static bool InstalledDlcSortPred(const InstalledDlcItem& a, const InstalledDlcItem& b) {
    return ToLowerAscii(a.display_name) < ToLowerAscii(b.display_name);
}

} // namespace

#ifdef C360_HAS_CURL
struct CurlBodyCapture {
    std::vector<u8>* out;
    size_t max_bytes;
    bool overflow;
};

static size_t C360CurlWriteCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    CurlBodyCapture* cap = reinterpret_cast<CurlBodyCapture*>(userdata);
    size_t n = size * nmemb;
    if (!cap || !cap->out) return 0;
    if (n > cap->max_bytes - cap->out->size()) {
        cap->overflow = true;
        return 0;
    }
    const u8* src = reinterpret_cast<const u8*>(ptr);
    cap->out->insert(cap->out->end(), src, src + n);
    return n;
}

static int C360CurlSockOptCb(void* userdata, curl_socket_t fd, curlsocktype purpose) {
    (void)userdata;
    (void)purpose;
    // XAM caps per-socket SO_RCVBUF at 255 KB (xsdk docs/GUIDE.md)
    const int rcv = 255 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
    return CURL_SOCKOPT_OK;
}
#endif

#ifdef C360_HAS_CURL
static bool g_curl_global_inited = false;
#endif

void InitHttpSubsystem() {
#ifdef C360_HAS_CURL
    if (!g_curl_global_inited) {
        curl_global_init(CURL_GLOBAL_DEFAULT);
        g_curl_global_inited = true;
    }
#endif
}

bool IsNetworkOnline() {
#ifdef __XSDK__
    struct in_addr addr;
    std::memset(&addr, 0, sizeof(addr));
    int addr_rc = xsdk_net_address(&addr);
    if (addr_rc == 0 && addr.s_addr != 0) {
        return true;
    }
    return false;
#else
    return true;
#endif
}

bool HttpGetBytes(
    const std::string& url,
    std::vector<u8>& out_body,
    int* out_status_code,
    std::string* out_error,
    size_t max_bytes,
    int timeout_ms
) {
    out_body.clear();
    if (out_status_code) *out_status_code = 0;

#ifdef C360_HAS_CURL
    // Native HTTP + HTTPS (TLS 1.2) via xenosworks curl-xenon + mbedtls-xenon
    InitHttpSubsystem();

    CURL* curl = curl_easy_init();
    if (!curl) {
        if (out_error) *out_error = "curl_easy_init() failed";
        return false;
    }

    CurlBodyCapture cap;
    cap.out = &out_body;
    cap.max_bytes = max_bytes;
    cap.overflow = false;
    char err_buf[CURL_ERROR_SIZE];
    err_buf[0] = '\0';

    long tout_ms = (timeout_ms > 500) ? static_cast<long>(timeout_ms) : 12000L;
    long conn_ms = (tout_ms < 12000L) ? 12000L : tout_ms;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "360Central-Xbox360/0.7");
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, conn_ms);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, conn_ms + tout_ms);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, C360CurlWriteCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &cap);
    curl_easy_setopt(curl, CURLOPT_SOCKOPTFUNCTION, C360CurlSockOptCb);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, err_buf);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    if (out_status_code) *out_status_code = static_cast<int>(http_code);
    if (cap.overflow) {
        out_body.clear();
        if (out_error) *out_error = "HTTP response exceeded size limit";
        return false;
    }
    if (res != CURLE_OK) {
        out_body.clear();
        std::string emsg = err_buf[0] ? std::string(err_buf) : std::string(curl_easy_strerror(res));
#ifdef __XSDK__
        xsdk_log_write("360Central HTTP fail (%d): %s -> %s", static_cast<int>(res), url.c_str(), emsg.c_str());
#endif
        if (out_error) *out_error = emsg;
        return false;
    }
    if (http_code < 200 || http_code >= 300) {
        out_body.clear();
        if (out_error) {
            char code_buf[64];
            C360_SNPRINTF(code_buf, sizeof(code_buf), "HTTP %ld", http_code);
            *out_error = code_buf;
        }
        return false;
    }
    return true;
#else
    std::string current_url = url;
    for (int redirect = 0; redirect < 4; ++redirect) {
        std::string host, path;
        int port = 80;
        if (!ParseHttpUrl(current_url, host, port, path)) {
            if (out_error) *out_error = "Unsupported or invalid HTTP URL: " + current_url;
            return false;
        }

        u32 ip_be = 0;
        if (!ResolveIpv4Address(host, ip_be)) {
            if (out_error) *out_error = "DNS resolution failed for " + host;
            return false;
        }

        c360_http_sock_t sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (sock == C360_HTTP_INVALID_SOCK) {
            if (out_error) *out_error = "socket() failed";
            return false;
        }
        SetSocketTimeouts(sock, timeout_ms);

        sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u16>(port));
        addr.sin_addr.s_addr = ip_be;

        if (connect(sock, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
            C360_HTTP_CLOSE(sock);
            if (out_error) *out_error = "Connection failed to " + host;
            return false;
        }

        std::ostringstream req;
        req << "GET " << path << " HTTP/1.1\r\n";
        req << "Host: " << host;
        if (port != 80) req << ":" << port;
        req << "\r\n";
        req << "User-Agent: 360Central-Xbox360/0.4\r\n";
        req << "Accept: */*\r\n";
        req << "Connection: close\r\n\r\n";
        std::string req_str = req.str();

        size_t total_sent = 0;
        while (total_sent < req_str.size()) {
            int sent = send(
                sock,
                req_str.c_str() + total_sent,
                static_cast<int>(req_str.size() - total_sent),
                0
            );
            if (sent <= 0) {
                C360_HTTP_CLOSE(sock);
                if (out_error) *out_error = "HTTP send failed";
                return false;
            }
            total_sent += static_cast<size_t>(sent);
        }

        std::vector<u8> raw;
        raw.reserve(16384);
        char chunk[8192];
        for (;;) {
            int got = recv(sock, chunk, sizeof(chunk), 0);
            if (got <= 0) break;
            if (raw.size() + static_cast<size_t>(got) > max_bytes + 16384) {
                C360_HTTP_CLOSE(sock);
                if (out_error) *out_error = "HTTP response exceeded size limit";
                return false;
            }
            raw.insert(raw.end(), reinterpret_cast<const u8*>(chunk),
                       reinterpret_cast<const u8*>(chunk + got));
        }
        C360_HTTP_CLOSE(sock);

        // Locate header terminator "\r\n\r\n"
        size_t hdr_end = std::string::npos;
        for (size_t i = 0; i + 3 < raw.size(); ++i) {
            if (raw[i] == '\r' && raw[i + 1] == '\n' && raw[i + 2] == '\r' && raw[i + 3] == '\n') {
                hdr_end = i;
                break;
            }
        }
        if (hdr_end == std::string::npos) {
            if (out_error) *out_error = "Malformed HTTP response (no header terminator)";
            return false;
        }

        std::string headers(reinterpret_cast<const char*>(&raw[0]), hdr_end);
        int status_code = 0;
        size_t sp1 = headers.find(' ');
        if (sp1 != std::string::npos) {
            status_code = std::atoi(headers.c_str() + sp1 + 1);
        }
        if (out_status_code) *out_status_code = status_code;

        // Follow HTTP 301/302/303/307/308 redirects (HTTP only)
        if (status_code == 301 || status_code == 302 || status_code == 303 ||
            status_code == 307 || status_code == 308) {
            std::string lo_hdr = ToLowerAscii(headers);
            size_t loc_pos = lo_hdr.find("\r\nlocation:");
            if (loc_pos != std::string::npos) {
                size_t val_start = loc_pos + 11;
                size_t val_end = headers.find("\r\n", val_start);
                std::string loc = TrimAscii(headers.substr(
                    val_start,
                    val_end == std::string::npos ? std::string::npos : (val_end - val_start)
                ));
                if (!loc.empty()) {
                    if (loc[0] == '/') {
                        std::ostringstream next_u;
                        next_u << "http://" << host;
                        if (port != 80) next_u << ":" << port;
                        next_u << loc;
                        current_url = next_u.str();
                    } else {
                        current_url = loc;
                    }
                    continue;
                }
            }
        }

        if (status_code < 200 || status_code >= 300) {
            if (out_error) {
                char msg[96];
                C360_SNPRINTF(msg, sizeof(msg), "HTTP error %d from %s", status_code, host.c_str());
                *out_error = msg;
            }
            return false;
        }

        size_t body_off = hdr_end + 4;
        std::string lo_hdr = ToLowerAscii(headers);
        if (lo_hdr.find("transfer-encoding: chunked") != std::string::npos) {
            if (!DecodeChunkedBody(raw, body_off, out_body)) {
                if (out_error) *out_error = "Failed to decode chunked HTTP body";
                return false;
            }
        } else if (body_off <= raw.size()) {
            out_body.assign(raw.begin() + static_cast<long>(body_off), raw.end());
        }
        return true;
    }

    if (out_error) *out_error = "Too many HTTP redirects";
    return false;
#endif
}

bool HttpDownloadToFile(
    const std::string& url,
    const std::string& dest_path,
    int* out_status_code,
    std::string* out_error,
    size_t max_bytes,
    int timeout_ms
) {
    std::vector<u8> body;
    if (!HttpGetBytes(url, body, out_status_code, out_error, max_bytes, timeout_ms)) {
        return false;
    }
    if (body.empty()) {
        if (out_error) *out_error = "Downloaded file is empty";
        return false;
    }

    std::string norm = NormalizeSlashes(dest_path);
    std::string parent = DirName(norm);
    if (!parent.empty()) EnsureDir(parent);

    std::string tmp_base = BaseName(norm);
    if (tmp_base.size() > 36) tmp_base = tmp_base.substr(0, 36);
    std::string tmp_path = parent.empty() ? (tmp_base + ".part") : JoinPath(parent, tmp_base + ".part");
    {
        std::ofstream ofs(tmp_path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            if (out_error) *out_error = "Failed to open temp file for writing: " + tmp_path;
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(&body[0]), static_cast<std::streamsize>(body.size()));
        ofs.flush();
        if (!ofs.good()) {
            ofs.close();
            DeleteFilePath(tmp_path);
            if (out_error) *out_error = "Disk write failed while saving " + norm;
            return false;
        }
    }

    if (FileExists(norm)) DeleteFilePath(norm);
    if (!RenameOrMovePath(tmp_path, norm)) {
        DeleteFilePath(tmp_path);
        if (out_error) *out_error = "Failed to move temp file into place: " + norm;
        return false;
    }
    return true;
}

void ScanInstalledTitleUpdates(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    u32 title_id,
    std::vector<InstalledTitleUpdate>& out_tus
) {
    out_tus.clear();
    if (title_id == 0) return;

    std::string tid_hex = FormatHexU32(title_id);
    for (size_t d = 0; d < drives.size(); ++d) {
        if (!drives[d].available) continue;
        if (ToLowerAscii(drives[d].mount_name) == "hddx:") continue;

        std::string content_root = JoinPath(drives[d].mount_name, txbm.content_path);
        std::string tu_dir = JoinPath(JoinPath(content_root, tid_hex), "000B0000");
        if (!DirExists(tu_dir)) continue;

        std::vector<DirEntry> files;
        if (!ListDirectory(tu_dir, files)) continue;

        for (size_t i = 0; i < files.size(); ++i) {
            if (files[i].is_dir || IsIgnorableDotfile(files[i].name)) continue;

            InstalledTitleUpdate tu;
            tu.filename = files[i].name;
            tu.full_path = files[i].full_path;
            tu.drive_root = drives[d].mount_name;
            tu.title_id = title_id;
            tu.size_bytes = files[i].size_bytes;
            tu.enabled = !IsDisabledSuffix(files[i].name);

            StfsHeaderInfo meta;
            if (ParseStfsFile(files[i].full_path, meta)) {
                if (meta.title_id != 0) tu.title_id = meta.title_id;
                tu.media_id = meta.media_id;
                tu.display_name = !meta.display_name.empty() ? meta.display_name : files[i].name;
            } else {
                tu.display_name = files[i].name;
            }
            out_tus.push_back(tu);
        }
    }
    std::sort(out_tus.begin(), out_tus.end(), InstalledTuSortPred);
}

void ScanInstalledDlc(
    const std::vector<MountedDriveInfo>& drives,
    const TxbmConfig& txbm,
    u32 title_id,
    std::vector<InstalledDlcItem>& out_dlcs
) {
    out_dlcs.clear();
    if (title_id == 0) return;

    std::string tid_hex = FormatHexU32(title_id);
    for (size_t d = 0; d < drives.size(); ++d) {
        if (!drives[d].available) continue;
        if (ToLowerAscii(drives[d].mount_name) == "hddx:") continue;

        std::string content_root = JoinPath(drives[d].mount_name, txbm.content_path);
        std::string dlc_dir = JoinPath(JoinPath(content_root, tid_hex), "00000002");
        if (!DirExists(dlc_dir)) continue;

        std::vector<DirEntry> files;
        if (!ListDirectory(dlc_dir, files)) continue;

        for (size_t i = 0; i < files.size(); ++i) {
            if (files[i].is_dir || IsIgnorableDotfile(files[i].name)) continue;

            InstalledDlcItem dlc;
            dlc.filename = files[i].name;
            dlc.full_path = files[i].full_path;
            dlc.drive_root = drives[d].mount_name;
            dlc.title_id = title_id;
            dlc.size_bytes = files[i].size_bytes;

            StfsHeaderInfo meta;
            if (ParseStfsFile(files[i].full_path, meta) && !meta.display_name.empty()) {
                dlc.display_name = meta.display_name;
            } else {
                dlc.display_name = files[i].name;
            }
            out_dlcs.push_back(dlc);
        }
    }
    std::sort(out_dlcs.begin(), out_dlcs.end(), InstalledDlcSortPred);
}

bool SetTitleUpdateEnabled(
    InstalledTitleUpdate& tu,
    bool enable,
    std::string& out_message
) {
    if (tu.full_path.empty() || !FileExists(tu.full_path)) {
        out_message = "Title Update file not found on disk.";
        return false;
    }

    const std::string sfx = ".disabled";
    std::string new_path = tu.full_path;
    if (enable) {
        if (!IsDisabledSuffix(tu.full_path)) {
            tu.enabled = true;
            out_message = "Title Update already enabled.";
            return true;
        }
        new_path = tu.full_path.substr(0, tu.full_path.size() - sfx.size());
    } else {
        if (IsDisabledSuffix(tu.full_path)) {
            tu.enabled = false;
            out_message = "Title Update already disabled.";
            return true;
        }
        // Respect FATX 42-char filename ceiling on internal Hdd1:
        std::string parent = DirName(tu.full_path);
        std::string base = BaseName(tu.full_path);
        std::string new_base = base + sfx;
        if (ToLowerAscii(tu.drive_root).compare(0, 3, "hdd") == 0 && new_base.size() > 42) {
            new_base = base.substr(0, 42 - sfx.size()) + sfx;
        }
        new_path = JoinPath(parent, new_base);
    }

    if (!RenameOrMovePath(tu.full_path, new_path)) {
        out_message = "Failed to toggle Title Update state.";
        return false;
    }

    tu.full_path = new_path;
    tu.filename = BaseName(new_path);
    tu.enabled = enable;
    out_message = std::string(enable ? "Enabled TU: " : "Disabled TU: ") + tu.display_name;
    return true;
}

bool QueryXboxUnityTitleUpdates(
    u32 title_id,
    u32 media_id,
    std::vector<RemoteTitleUpdate>& out_updates,
    std::string& out_error,
    const std::string& api_base_url
) {
    out_updates.clear();
    out_error.clear();
    if (title_id == 0) {
        out_error = "Title has no Xbox 360 Title ID.";
        return false;
    }

    std::string base = api_base_url;
    while (!base.empty() && base[base.size() - 1] == '/') base.erase(base.size() - 1);
    std::string url = base + "/Resources/Lib/TitleUpdateInfo.php?titleid=" + FormatHexU32(title_id);

    std::vector<u8> body;
    int status = 0;
    if (!HttpGetBytes(url, body, &status, &out_error, 2 * 1024 * 1024, 10000)) {
        return false;
    }
    if (body.empty()) {
        return true; // Valid empty response (no TUs available for this Title ID)
    }

    std::string json_text(reinterpret_cast<const char*>(&body[0]), body.size());
    size_t updates_pos = json_text.find("\"Updates\"");
    size_t arr_open = (updates_pos != std::string::npos)
        ? json_text.find('[', updates_pos)
        : json_text.find('[');
    if (arr_open == std::string::npos) {
        return true; // Valid empty response (no TUs available for this Title ID)
    }

    size_t cur = arr_open + 1;
    while (cur < json_text.size()) {
        size_t obj_open = json_text.find('{', cur);
        size_t arr_close = json_text.find(']', cur);
        if (obj_open == std::string::npos || (arr_close != std::string::npos && arr_close < obj_open)) {
            break;
        }
        size_t obj_close = FindMatchingBraceLocal(json_text, obj_open);
        if (obj_close == std::string::npos) break;

        std::string blk = json_text.substr(obj_open, obj_close - obj_open + 1);
        RemoteTitleUpdate rtu;
        rtu.title_id = title_id;

        if (!ExtractJsonStringField(blk, "TitleUpdateID", rtu.update_id)) {
            int uid_i = 0;
            if (ExtractJsonIntField(blk, "TitleUpdateID", uid_i) && uid_i > 0) {
                char idbuf[32];
                C360_SNPRINTF(idbuf, sizeof(idbuf), "%d", uid_i);
                rtu.update_id = idbuf;
            }
        }
        ExtractJsonStringField(blk, "DisplayName", rtu.display_name);
        ExtractJsonStringField(blk, "FileName", rtu.filename);
        if (!ExtractJsonStringField(blk, "Version", rtu.version)) {
            int vi = 0;
            if (ExtractJsonIntField(blk, "Version", vi)) {
                char vbuf[32];
                C360_SNPRINTF(vbuf, sizeof(vbuf), "%d", vi);
                rtu.version = vbuf;
            }
        }
        std::string mid_str;
        if (ExtractJsonStringField(blk, "MediaID", mid_str)) {
            rtu.media_id = ParseHexU32(mid_str);
        }
        u64 fsz = 0;
        if (ExtractJsonU64Field(blk, "FileSize", fsz)) {
            rtu.size_bytes = fsz;
        } else {
            std::string fsz_s;
            if (ExtractJsonStringField(blk, "FileSize", fsz_s)) {
                rtu.size_bytes = static_cast<u64>(std::strtoul(fsz_s.c_str(), NULL, 10));
            }
        }

        if (rtu.display_name.empty()) {
            rtu.display_name = !rtu.version.empty() ? ("Title Update v" + rtu.version) : rtu.filename;
        }
        if (rtu.filename.empty() && !rtu.update_id.empty()) {
            rtu.filename = "TU_" + FormatHexU32(title_id) + "_" + rtu.update_id;
        }
        rtu.media_id_match = (media_id == 0 || rtu.media_id == 0 || rtu.media_id == media_id);

        if (!rtu.update_id.empty()) {
            out_updates.push_back(rtu);
        }
        cur = obj_close + 1;
    }

    std::sort(out_updates.begin(), out_updates.end(), RemoteTuSortPred);
    return true;
}

bool DownloadAndInstallTitleUpdate(
    const RemoteTitleUpdate& remote_tu,
    const std::string& target_drive,
    const TxbmConfig& txbm,
    std::string& out_installed_path,
    std::string& out_message,
    const std::string& api_base_url
) {
    out_installed_path.clear();
    if (remote_tu.update_id.empty() || remote_tu.title_id == 0) {
        out_message = "Invalid Title Update metadata.";
        return false;
    }

    std::string base = api_base_url;
    while (!base.empty() && base[base.size() - 1] == '/') base.erase(base.size() - 1);
    std::string url = base + "/Resources/Lib/TitleUpdateDownload.php?id=" + remote_tu.update_id;

    std::string tid_hex = FormatHexU32(remote_tu.title_id);
    std::string dest_dir = JoinPath(
        JoinPath(JoinPath(target_drive, txbm.content_path), tid_hex),
        "000B0000"
    );
    EnsureDir(dest_dir);

    std::string fname = remote_tu.filename.empty()
        ? ("tu" + tid_hex + "_" + remote_tu.update_id)
        : remote_tu.filename;
    fname = SanitizeFatxName(fname);
    if (fname.empty()) fname = "tu_" + remote_tu.update_id;

    std::string dest_path = JoinPath(dest_dir, fname);
    int status = 0;
    std::string err;
    if (!HttpDownloadToFile(url, dest_path, &status, &err, 64 * 1024 * 1024, 20000)) {
        out_message = "TU download failed: " + err;
        return false;
    }

    // Validate downloaded binary has an STFS container header (CON / LIVE / PIRS)
    std::ifstream chk(dest_path.c_str(), std::ios::in | std::ios::binary);
    char magic[4] = { 0, 0, 0, 0 };
    if (chk.is_open()) chk.read(magic, 4);
    chk.close();
    bool valid_stfs =
        (std::memcmp(magic, "LIVE", 4) == 0) ||
        (std::memcmp(magic, "PIRS", 4) == 0) ||
        (std::memcmp(magic, "CON ", 4) == 0);
    if (!valid_stfs) {
        DeleteFilePath(dest_path);
        out_message = "Downloaded TU did not contain a valid STFS (LIVE/PIRS/CON) header.";
        return false;
    }

    out_installed_path = dest_path;
    out_message = "Installed " + remote_tu.display_name + " -> 000B0000/" + fname;
    return true;
}

} // namespace c360
