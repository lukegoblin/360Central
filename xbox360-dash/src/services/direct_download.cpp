#include "direct_download.h"
#ifdef C360_HAS_CURL
#include "services/title_updates.h"
#include <curl/curl.h>
#endif

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>

#ifdef _XBOX
#include <xtl.h>
#include <winsockx.h>
typedef SOCKET c360_dl_sock_t;
#define C360_DL_INVALID_SOCK INVALID_SOCKET
#define C360_DL_CLOSESOCK(s) closesocket(s)
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET c360_dl_sock_t;
#define C360_DL_INVALID_SOCK INVALID_SOCKET
#define C360_DL_CLOSESOCK(s) closesocket(s)
#else
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
typedef int c360_dl_sock_t;
#define C360_DL_INVALID_SOCK (-1)
#define C360_DL_CLOSESOCK(s) close(s)
#endif

#ifdef C360_USE_MBEDTLS
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#endif

namespace c360 {

namespace {

static bool IsDirectlyPlayableRetroExt(const std::string& ext_lower) {
    static const char* kPlayableExts[] = {
        ".nes", ".unf", ".fds",
        ".sfc", ".smc", ".fig",
        ".z64", ".n64", ".v64",
        ".gb", ".gbc", ".gba",
        ".nds", ".vb",
        ".md", ".gen", ".smd", ".sms", ".gg", ".32x", ".sg",
        ".pce", ".a26", ".a52", ".a78", ".lnx", ".j64",
        ".ngp", ".ngc", ".ws", ".wsc", ".col", ".vec", ".int",
        ".zip", ".chd", ".pbp", ".cso", ".bin", ".cue", ".img",
        ".dsk", ".tap", ".tzx", ".prg", ".d64", ".adf", ".rom", ".mx1", ".mx2"
    };
    const size_t n = sizeof(kPlayableExts) / sizeof(kPlayableExts[0]);
    for (size_t i = 0; i < n; ++i) {
        if (ext_lower == kPlayableExts[i]) return true;
    }
    return false;
}

static std::string UrlEncodePathSegment(const std::string& s) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(s.size() + 16);
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(s[i]);
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~' || c == '/') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

#ifndef C360_HAS_CURL
static bool ParseUrl(
    const std::string& url,
    bool& out_https,
    std::string& out_host,
    int& out_port,
    std::string& out_path
) {
    out_https = false;
    out_host.clear();
    out_port = 80;
    out_path = "/";

    size_t pos = 0;
    if (url.compare(0, 8, "https://") == 0) {
        out_https = true;
        out_port = 443;
        pos = 8;
    } else if (url.compare(0, 7, "http://") == 0) {
        out_https = false;
        out_port = 80;
        pos = 7;
    } else {
        return false;
    }

    size_t slash = url.find('/', pos);
    std::string hostport = (slash == std::string::npos) ? url.substr(pos) : url.substr(pos, slash - pos);
    out_path = (slash == std::string::npos) ? std::string("/") : url.substr(slash);

    size_t colon = hostport.find(':');
    if (colon != std::string::npos) {
        out_host = hostport.substr(0, colon);
        out_port = std::atoi(hostport.substr(colon + 1).c_str());
    } else {
        out_host = hostport;
    }
    return !out_host.empty() && out_port > 0 && out_port <= 65535;
}

static c360_dl_sock_t ConnectTcpHost(const std::string& host, int port, int timeout_ms, std::string& out_err) {
    c360_dl_sock_t sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == C360_DL_INVALID_SOCK) {
        out_err = "Failed to create download socket.";
        return C360_DL_INVALID_SOCK;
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
            C360_DL_CLOSESOCK(sock);
            out_err = "Could not resolve host " + host;
            return C360_DL_INVALID_SOCK;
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
            C360_DL_CLOSESOCK(sock);
            out_err = "DNS lookup failed for " + host;
            return C360_DL_INVALID_SOCK;
        }
        while (dns->iStatus == WSAEINPROGRESS) {
            Sleep(10);
        }
        if (dns->iStatus != 0 || dns->cina == 0) {
            XNetDnsRelease(dns);
            C360_DL_CLOSESOCK(sock);
            out_err = "Could not resolve host " + host;
            return C360_DL_INVALID_SOCK;
        }
        addr.sin_addr = dns->aina[0];
        XNetDnsRelease(dns);
#else
        struct hostent* he = gethostbyname(host.c_str());
        if (!he || !he->h_addr_list || !he->h_addr_list[0]) {
            C360_DL_CLOSESOCK(sock);
            out_err = "Could not resolve host " + host;
            return C360_DL_INVALID_SOCK;
        }
        std::memcpy(&addr.sin_addr, he->h_addr_list[0], sizeof(addr.sin_addr));
#endif
    }
#endif

    if (connect(sock, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) != 0) {
        C360_DL_CLOSESOCK(sock);
        out_err = "Failed to connect to " + host;
        return C360_DL_INVALID_SOCK;
    }
    return sock;
}

static bool ExtractHeaderValue(const std::string& headers, const std::string& key_lower, std::string& out_val) {
    out_val.clear();
    std::istringstream iss(headers);
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line[line.size() - 1] == '\r') line.erase(line.size() - 1);
        size_t colon = line.find(':');
        if (colon == std::string::npos) continue;
        if (ToLowerAscii(TrimAscii(line.substr(0, colon))) == key_lower) {
            out_val = TrimAscii(line.substr(colon + 1));
            return true;
        }
    }
    return false;
}
#endif // !C360_HAS_CURL

#ifdef C360_HAS_CURL
struct DirectCurlStreamCtx {
    std::ofstream* ofs;
    DirectDownloadProgress* prog;
    DirectDownloadProgressFn progress_cb;
    void* user_ctx;
    const volatile bool* cancel_flag;
    u64 max_bytes;
    bool overflow;
    bool cancelled;
    bool write_failed;
    u64 last_cb_bytes;
};

static size_t DirectCurlWriteCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    DirectCurlStreamCtx* ctx = reinterpret_cast<DirectCurlStreamCtx*>(userdata);
    size_t n = size * nmemb;
    if (!ctx || !ctx->ofs || !ctx->prog) return 0;
    if (ctx->cancel_flag && *ctx->cancel_flag) {
        ctx->cancelled = true;
        return 0;
    }
    if (ctx->prog->bytes_done + static_cast<u64>(n) > ctx->max_bytes) {
        ctx->overflow = true;
        return 0;
    }
    ctx->ofs->write(ptr, static_cast<std::streamsize>(n));
    if (!ctx->ofs->good()) {
        ctx->write_failed = true;
        return 0;
    }
    ctx->prog->bytes_done += static_cast<u64>(n);
    if (ctx->progress_cb && (ctx->prog->bytes_done - ctx->last_cb_bytes >= 65536ULL)) {
        ctx->last_cb_bytes = ctx->prog->bytes_done;
        ctx->progress_cb(*ctx->prog, ctx->user_ctx);
    }
    return n;
}

static int DirectCurlSockOptCb(void* userdata, curl_socket_t fd, curlsocktype purpose) {
    (void)userdata;
    (void)purpose;
    const int rcv = 255 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
    return CURL_SOCKOPT_OK;
}
#endif

} // namespace

DownloadGateDecision CheckStandaloneEligibility(
    const std::string& console_key,
    const std::string& filename,
    u64 size_bytes
) {
    // First apply the shared heavy-file gate (Xbox 360 ISO, OG Xbox ISO, .7z/.rar, >= 150 MB)
    DownloadGateDecision gate = EvaluateDownloadGate(console_key, filename, size_bytes, false);
    if (gate.requires_pc) {
        return gate;
    }

    std::string ck = ToLowerAscii(TrimAscii(console_key));
    if (ck == "xbox360" || ck == "xbla" || ck == "xbox" || ck == "xbox_og") {
        gate.requires_pc = true;
        gate.can_save_wishlist = true;
        gate.reason = "Xbox 360 & Original Xbox downloads require a Windows/macOS PC running 360Central for packaging/conversion. Save to PC Wishlist instead.";
        return gate;
    }

    std::string ext = GetExtensionLower(filename);
    if (ext.empty() || !IsDirectlyPlayableRetroExt(ext)) {
        gate.requires_pc = true;
        gate.can_save_wishlist = true;
        gate.reason = "This file format (" + (ext.empty() ? std::string("unknown") : ext) +
            ") requires a Windows/macOS PC Companion to unpack or convert. Save to PC Wishlist instead.";
        return gate;
    }

    gate.requires_pc = false;
    gate.can_save_wishlist = false;
    gate.reason.clear();
    return gate;
}

static std::string ResolveSalviaRomSubfolder(
    const std::string& console_key_lower,
    const std::vector<ConsoleDefinition>* consoles
) {
    if (consoles) {
        for (size_t i = 0; i < consoles->size(); ++i) {
            if (ToLowerAscii((*consoles)[i].key) == console_key_lower && !(*consoles)[i].folder.empty()) {
                return (*consoles)[i].folder;
            }
        }
    }
    if (console_key_lower == "ps1") return "psx";
    if (console_key_lower == "sega_cd") return "megacd";
    if (console_key_lower == "pce_cd") return "pcecd";
    if (console_key_lower == "megadrive" || console_key_lower == "genesis") return "Genesis";
    if (console_key_lower == "gamegear") return "gg";
    if (console_key_lower == "mastersystem") return "sms";
    if (console_key_lower == "arcade") return "fbneo";
    if (console_key_lower == "neo_geo_cd") return "fbneo/neocd";
    return console_key_lower.empty() ? std::string("other") : console_key_lower;
}

std::string BuildStandaloneRomDestination(
    const std::string& dest_drive,
    const TxbmConfig& txbm,
    const std::string& console_key,
    const std::string& filename,
    const std::vector<ConsoleDefinition>* consoles
) {
    std::string ck = ToLowerAscii(TrimAscii(console_key));
    std::string folder = ResolveSalviaRomSubfolder(ck, consoles);

    std::string base_name = BaseName(filename);
    std::string drive_lo = ToLowerAscii(dest_drive);
    // Internal Xbox 360 FATX (Hdd1:) enforces a strict 42-char filename limit!
    if (drive_lo.find("hdd") == 0) {
        base_name = SanitizeFatxName(base_name);
    } else {
        // Strip unsafe filesystem characters while preserving full FAT32 filename length
        std::string clean;
        for (size_t i = 0; i < base_name.size(); ++i) {
            unsigned char ch = static_cast<unsigned char>(base_name[i]);
            if (ch < 32 || ch > 126 || ch == '<' || ch == '>' || ch == ':' ||
                ch == '"' || ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
                clean.push_back('_');
            } else {
                clean.push_back(static_cast<char>(ch));
            }
        }
        base_name = clean.empty() ? std::string("rom.bin") : clean;
    }

    std::string roms_root = JoinPath(dest_drive, txbm.roms_path);
    std::string sys_dir = JoinPath(roms_root, folder);
    return JoinPath(sys_dir, base_name);
}

std::string BuildArchiveDownloadUrl(
    const std::string& identifier,
    const std::string& filename,
    const std::string& custom_base_url
) {
    std::string base = TrimAscii(custom_base_url);
    if (base.empty()) {
        base = "https://archive.org/download";
    }
    while (!base.empty() && base[base.size() - 1] == '/') {
        base.erase(base.size() - 1);
    }
    return base + "/" + UrlEncodePathSegment(identifier) + "/" + UrlEncodePathSegment(filename);
}

DirectRetroDownloader::DirectRetroDownloader() : cancel_requested_(false) {}

bool DirectRetroDownloader::HasNativeTlsSupport() {
#if defined(C360_USE_MBEDTLS) || defined(C360_HAS_CURL)
    return true;
#else
    return false;
#endif
}

bool DirectRetroDownloader::StreamHttpUrlToFile(
    const std::string& url,
    const std::string& part_path,
    u64 max_bytes,
    DirectDownloadProgress& prog,
    DirectDownloadProgressFn progress_cb,
    void* user_ctx,
    int redirect_depth
) {
#ifdef C360_HAS_CURL
    (void)redirect_depth;
    InitHttpSubsystem();
    std::string parent_dir = DirName(part_path);
    if (!parent_dir.empty()) EnsureDir(parent_dir);

    std::ofstream ofs(part_path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        prog.error = "Cannot create destination file: " + part_path;
        return false;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        ofs.close();
        DeleteFilePath(part_path);
        prog.error = "curl_easy_init() failed";
        return false;
    }

    DirectCurlStreamCtx ctx;
    ctx.ofs = &ofs;
    ctx.prog = &prog;
    ctx.progress_cb = progress_cb;
    ctx.user_ctx = user_ctx;
    ctx.cancel_flag = &cancel_requested_;
    ctx.max_bytes = max_bytes;
    ctx.overflow = false;
    ctx.cancelled = false;
    ctx.write_failed = false;
    ctx.last_cb_bytes = 0ULL;

    char err_buf[CURL_ERROR_SIZE];
    err_buf[0] = '\0';

    prog.bytes_done = 0;
    prog.stage = "Downloading...";
    if (progress_cb) progress_cb(prog, user_ctx);

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "360Central-Xbox360/0.12");
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_1_1);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, 15000L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 25L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 0L);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 0L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, DirectCurlWriteCb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    curl_easy_setopt(curl, CURLOPT_SOCKOPTFUNCTION, DirectCurlSockOptCb);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, err_buf);

    CURLcode res = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    curl_easy_cleanup(curl);

    ofs.flush();
    ofs.close();

    if (ctx.cancelled) {
        DeleteFilePath(part_path);
        prog.error = "Download cancelled.";
        return false;
    }
    if (ctx.overflow) {
        DeleteFilePath(part_path);
        prog.error = "File exceeds standalone 150 MB safety limit; save to PC Wishlist instead.";
        return false;
    }
    if (ctx.write_failed) {
        DeleteFilePath(part_path);
        prog.error = "Disk write failed (check free space on destination drive).";
        return false;
    }
    if (res != CURLE_OK) {
        DeleteFilePath(part_path);
        prog.error = err_buf[0] ? std::string(err_buf) : std::string(curl_easy_strerror(res));
        return false;
    }
    if (http_code < 200 || http_code >= 300 || prog.bytes_done == 0) {
        DeleteFilePath(part_path);
        char code_buf[64];
        C360_SNPRINTF(code_buf, sizeof(code_buf), "Download failed (HTTP %ld).", http_code);
        prog.error = code_buf;
        return false;
    }
    return true;
#else
    if (redirect_depth > 4) {
        prog.error = "Too many HTTP redirects while downloading ROM.";
        return false;
    }

    bool is_https = false;
    std::string host;
    int port = 80;
    std::string path;
    if (!ParseUrl(url, is_https, host, port, path)) {
        prog.error = "Invalid download URL: " + url;
        return false;
    }

#ifndef C360_USE_MBEDTLS
    if (is_https) {
        prog.error = "Native HTTPS requires an mbedTLS-enabled XDK build (or pair a Windows/macOS PC Companion).";
        return false;
    }
#endif

    std::string conn_err;
    c360_dl_sock_t sock = ConnectTcpHost(host, port, 15000, conn_err);
    if (sock == C360_DL_INVALID_SOCK) {
        prog.error = conn_err;
        return false;
    }

    std::ostringstream req;
    req << "GET " << path << " HTTP/1.1\r\n";
    req << "Host: " << host;
    if ((is_https && port != 443) || (!is_https && port != 80)) {
        req << ":" << port;
    }
    req << "\r\n";
    req << "User-Agent: 360Central-Xbox360/1.0\r\n";
    req << "Accept: */*\r\n";
    req << "Connection: close\r\n\r\n";
    std::string req_str = req.str();

#ifdef C360_USE_MBEDTLS
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context entropy;
    mbedtls_ctr_drbg_context ctr_drbg;
    mbedtls_net_context net_ctx;
    bool tls_active = false;
    if (is_https) {
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&conf);
        mbedtls_entropy_init(&entropy);
        mbedtls_ctr_drbg_init(&ctr_drbg);
        net_ctx.fd = static_cast<int>(sock);
        const char* pers = "360central_dl";
        mbedtls_ctr_drbg_seed(&ctr_drbg, mbedtls_entropy_func, &entropy,
                              reinterpret_cast<const unsigned char*>(pers), std::strlen(pers));
        mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT,
                                    MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
        mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_OPTIONAL);
        mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &ctr_drbg);
        mbedtls_ssl_setup(&ssl, &conf);
        mbedtls_ssl_set_hostname(&ssl, host.c_str());
        mbedtls_ssl_set_bio(&ssl, &net_ctx, mbedtls_net_send, mbedtls_net_recv, NULL);
        if (mbedtls_ssl_handshake(&ssl) != 0) {
            mbedtls_ssl_free(&ssl);
            mbedtls_ssl_config_free(&conf);
            mbedtls_ctr_drbg_free(&ctr_drbg);
            mbedtls_entropy_free(&entropy);
            C360_DL_CLOSESOCK(sock);
            prog.error = "TLS handshake failed for " + host;
            return false;
        }
        tls_active = true;
    }
#endif

    // Send HTTP request
    size_t sent = 0;
    while (sent < req_str.size()) {
        int n = 0;
#ifdef C360_USE_MBEDTLS
        if (tls_active) {
            n = mbedtls_ssl_write(&ssl,
                                  reinterpret_cast<const unsigned char*>(req_str.data() + sent),
                                  req_str.size() - sent);
        } else
#endif
        {
            n = send(sock, req_str.data() + sent, static_cast<int>(req_str.size() - sent), 0);
        }
        if (n <= 0) {
#ifdef C360_USE_MBEDTLS
            if (tls_active) {
                mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
                mbedtls_ctr_drbg_free(&ctr_drbg); mbedtls_entropy_free(&entropy);
            }
#endif
            C360_DL_CLOSESOCK(sock);
            prog.error = "Failed to transmit HTTP download request.";
            return false;
        }
        sent += static_cast<size_t>(n);
    }

    // Read response header block cleanly
    std::string header_buf;
    std::string initial_body;
    char chunk[16384];
    size_t hdr_end = std::string::npos;
    while (hdr_end == std::string::npos && header_buf.size() < 32768) {
        int n = 0;
#ifdef C360_USE_MBEDTLS
        if (tls_active) {
            n = mbedtls_ssl_read(&ssl, reinterpret_cast<unsigned char*>(chunk), sizeof(chunk));
        } else
#endif
        {
            n = recv(sock, chunk, sizeof(chunk), 0);
        }
        if (n <= 0) break;
        header_buf.append(chunk, static_cast<size_t>(n));
        hdr_end = header_buf.find("\r\n\r\n");
    }

    if (hdr_end == std::string::npos) {
#ifdef C360_USE_MBEDTLS
        if (tls_active) {
            mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
            mbedtls_ctr_drbg_free(&ctr_drbg); mbedtls_entropy_free(&entropy);
        }
#endif
        C360_DL_CLOSESOCK(sock);
        prog.error = "Malformed HTTP response from server.";
        return false;
    }

    std::string headers = header_buf.substr(0, hdr_end);
    initial_body = header_buf.substr(hdr_end + 4);

    int status_code = 0;
    size_t sp1 = headers.find(' ');
    if (sp1 != std::string::npos) {
        status_code = std::atoi(headers.c_str() + sp1 + 1);
    }

    // Follow 301 / 302 / 303 / 307 / 308 redirects
    if (status_code == 301 || status_code == 302 || status_code == 303 ||
        status_code == 307 || status_code == 308) {
        std::string loc;
        ExtractHeaderValue(headers, "location", loc);
#ifdef C360_USE_MBEDTLS
        if (tls_active) {
            mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
            mbedtls_ctr_drbg_free(&ctr_drbg); mbedtls_entropy_free(&entropy);
        }
#endif
        C360_DL_CLOSESOCK(sock);
        if (loc.empty()) {
            prog.error = "Redirect missing Location header.";
            return false;
        }
        if (loc[0] == '/') {
            std::ostringstream abs;
            abs << (is_https ? "https://" : "http://") << host;
            if ((is_https && port != 443) || (!is_https && port != 80)) abs << ":" << port;
            abs << loc;
            loc = abs.str();
        }
        return StreamHttpUrlToFile(loc, part_path, max_bytes, prog, progress_cb, user_ctx, redirect_depth + 1);
    }

    if (status_code < 200 || status_code >= 300) {
#ifdef C360_USE_MBEDTLS
        if (tls_active) {
            mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
            mbedtls_ctr_drbg_free(&ctr_drbg); mbedtls_entropy_free(&entropy);
        }
#endif
        C360_DL_CLOSESOCK(sock);
        char ebuf[64];
        C360_SNPRINTF(ebuf, sizeof(ebuf), "HTTP server returned status %d", status_code);
        prog.error = ebuf;
        return false;
    }

    // Enforce strict < 150 MB standalone ceiling on Content-Length too
    std::string cl_str;
    if (ExtractHeaderValue(headers, "content-length", cl_str) && !cl_str.empty()) {
        u64 cl = 0;
        for (size_t i = 0; i < cl_str.size() && std::isdigit(static_cast<unsigned char>(cl_str[i])); ++i) {
            cl = cl * 10ULL + static_cast<u64>(cl_str[i] - '0');
        }
        prog.bytes_total = cl;
        if (cl >= max_bytes) {
#ifdef C360_USE_MBEDTLS
            if (tls_active) {
                mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
                mbedtls_ctr_drbg_free(&ctr_drbg); mbedtls_entropy_free(&entropy);
            }
#endif
            C360_DL_CLOSESOCK(sock);
            prog.error = "File exceeds 150 MB standalone limit — pair a Windows/macOS PC Companion or save to PC Wishlist.";
            return false;
        }
    }

    EnsureDir(DirName(part_path));
    std::ofstream ofs(part_path.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
#ifdef C360_USE_MBEDTLS
        if (tls_active) {
            mbedtls_ssl_free(&ssl); mbedtls_ssl_config_free(&conf);
            mbedtls_ctr_drbg_free(&ctr_drbg); mbedtls_entropy_free(&entropy);
        }
#endif
        C360_DL_CLOSESOCK(sock);
        prog.error = "Unable to open destination file: " + part_path;
        return false;
    }

    prog.stage = "Downloading ROM...";
    prog.bytes_done = 0;
    bool ok = true;

    if (!initial_body.empty()) {
        if (initial_body.size() >= max_bytes) {
            prog.error = "Stream exceeded 150 MB standalone limit.";
            ok = false;
        } else {
            ofs.write(initial_body.data(), static_cast<std::streamsize>(initial_body.size()));
            prog.bytes_done += static_cast<u64>(initial_body.size());
            if (progress_cb) progress_cb(prog, user_ctx);
        }
    }

    // Stream remaining bytes using a 64 KB stack-light heap buffer
    std::vector<char> io_buf(65536);
    while (ok) {
        if (cancel_requested_) {
            prog.cancelled = true;
            prog.error = "Download cancelled by user.";
            ok = false;
            break;
        }
        int n = 0;
#ifdef C360_USE_MBEDTLS
        if (tls_active) {
            n = mbedtls_ssl_read(&ssl, reinterpret_cast<unsigned char*>(&io_buf[0]), io_buf.size());
        } else
#endif
        {
            n = recv(sock, &io_buf[0], static_cast<int>(io_buf.size()), 0);
        }
        if (n < 0) {
            prog.error = "Network read interrupted during download.";
            ok = false;
            break;
        }
        if (n == 0) break;

        prog.bytes_done += static_cast<u64>(n);
        if (prog.bytes_done >= max_bytes) {
            prog.error = "Stream exceeded 150 MB standalone limit — pair PC Companion.";
            ok = false;
            break;
        }
        ofs.write(&io_buf[0], static_cast<std::streamsize>(n));
        if (!ofs.good()) {
            prog.error = "Disk write failed while saving ROM (check free space).";
            ok = false;
            break;
        }
        if (progress_cb) progress_cb(prog, user_ctx);
        if (prog.bytes_total > 0 && prog.bytes_done >= prog.bytes_total) break;
    }

    ofs.flush();
    ofs.close();

#ifdef C360_USE_MBEDTLS
    if (tls_active) {
        mbedtls_ssl_close_notify(&ssl);
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&conf);
        mbedtls_ctr_drbg_free(&ctr_drbg);
        mbedtls_entropy_free(&entropy);
    }
#endif
    C360_DL_CLOSESOCK(sock);

    if (!ok || prog.bytes_done == 0) {
        DeleteFilePath(part_path);
        if (prog.error.empty()) prog.error = "Server returned an empty file.";
        return false;
    }
    if (prog.bytes_total > 0 && prog.bytes_done < prog.bytes_total) {
        DeleteFilePath(part_path);
        prog.error = "Incomplete download received from server.";
        return false;
    }
    return true;
#endif // C360_HAS_CURL
}

bool DirectRetroDownloader::DownloadRom(
    const DirectDownloadRequest& req,
    const TxbmConfig& txbm,
    DirectDownloadProgress& out_result,
    DirectDownloadProgressFn progress_cb,
    void* user_ctx,
    const std::string& custom_archive_base,
    const std::vector<ConsoleDefinition>* consoles
) {
    cancel_requested_ = false;
    out_result = DirectDownloadProgress();
    out_result.running = true;
    out_result.filename = BaseName(req.filename);
    out_result.bytes_total = req.expected_size_bytes;

    // 1. Strict standalone eligibility gate (< 150 MB, directly playable retro ROM only)
    DownloadGateDecision gate = CheckStandaloneEligibility(
        req.console_key, req.filename, req.expected_size_bytes
    );
    if (gate.requires_pc) {
        out_result.running = false;
        out_result.ok = false;
        out_result.error = gate.reason;
        return false;
    }

    // 2. Resolve URL & destination path (with FATX 42-char sanitization on Hdd1:)
    std::string url = TrimAscii(req.url);
    if (url.empty()) {
        if (req.identifier.empty() || req.filename.empty()) {
            out_result.running = false;
            out_result.error = "Missing download URL or Internet Archive identifier.";
            return false;
        }
        url = BuildArchiveDownloadUrl(req.identifier, req.filename, custom_archive_base);
    }

    std::string dest_drive = !req.dest_drive.empty() ? req.dest_drive : txbm.source_drive;
    std::string final_path = BuildStandaloneRomDestination(dest_drive, txbm, req.console_key, req.filename, consoles);
    // Keep temp .part filename within FATX 42-char limit on internal Hdd*: drives
    std::string final_parent = DirName(final_path);
    std::string final_base = BaseName(final_path);
    if (ToLowerAscii(dest_drive).compare(0, 3, "hdd") == 0 && final_base.size() > 36) {
        final_base = final_base.substr(0, 36);
    }
    std::string part_path = JoinPath(final_parent, final_base + ".part");
    out_result.dest_path = final_path;

    // 3. Stream directly to disk with atomic rename on completion
    bool ok = StreamHttpUrlToFile(url, part_path, kDirectDownloadMaxBytes, out_result, progress_cb, user_ctx, 0);
    if (!ok) {
        out_result.running = false;
        out_result.ok = false;
        return false;
    }

    if (FileExists(final_path)) DeleteFilePath(final_path);
#if defined(_XBOX) || defined(_WIN32)
    bool moved = (MoveFileA(part_path.c_str(), final_path.c_str()) != 0);
#else
    bool moved = (std::rename(part_path.c_str(), final_path.c_str()) == 0);
#endif
    if (!moved) {
        DeleteFilePath(part_path);
        out_result.running = false;
        out_result.ok = false;
        out_result.error = "Failed to finalize downloaded ROM file.";
        return false;
    }

    out_result.running = false;
    out_result.ok = true;
    out_result.stage = "Saved to " + final_path;
    if (progress_cb) progress_cb(out_result, user_ctx);
    return true;
}

} // namespace c360
