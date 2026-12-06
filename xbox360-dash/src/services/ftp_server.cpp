#include "ftp_server.h"
#include "file_manager.h"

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
typedef SOCKET FtpSocket;
typedef int    FtpSockLen;
static const FtpSocket kInvalidSock = INVALID_SOCKET;
static inline void CloseFtpSocket(FtpSocket s) { if (s != INVALID_SOCKET) closesocket(s); }
#elif defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
typedef SOCKET FtpSocket;
typedef int    FtpSockLen;
static const FtpSocket kInvalidSock = INVALID_SOCKET;
static inline void CloseFtpSocket(FtpSocket s) { if (s != INVALID_SOCKET) closesocket(s); }
#else
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>
#ifdef __XSDK__
#include "xsdk/log.h"
#include "xsdk/net.h"
#include "xsdk/thread.h"
#endif
typedef int       FtpSocket;
typedef socklen_t FtpSockLen;
static const FtpSocket kInvalidSock = -1;
static inline void CloseFtpSocket(FtpSocket s) { if (s >= 0) close(s); }
#endif

namespace c360 {

FtpServerConfig::FtpServerConfig()
    : port(21),
      bind_ip(""),
      username("xboxftp"),
      password("xboxftp"),
      allow_anonymous(false) {}

namespace {

struct ClientThreadArg {
    FtpServer* server;
    s64 sock;
};

static bool EnsureNetworkingInitialized() {
#if defined(_XBOX)
    static bool s_inited = false;
    if (!s_inited) {
        XNetStartupParams xnsp;
        std::memset(&xnsp, 0, sizeof(xnsp));
        xnsp.cfgSizeOfStruct = sizeof(XNetStartupParams);
        // Bypass Xbox Live security layer so standard LAN FTP clients (PC/Mac 360Central) can connect
        xnsp.cfgFlags = XNET_STARTUP_BYPASS_SECURITY;
        XNetStartup(&xnsp);

        WSADATA wsa;
        WSAStartup(MAKEWORD(2, 2), &wsa);
        s_inited = true;
    }
    return true;
#elif defined(_WIN32)
    static bool s_inited = false;
    if (!s_inited) {
        WSADATA wsa;
        if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;
        s_inited = true;
    }
    return true;
#else
    return true;
#endif
}

static bool SendAll(FtpSocket sock, const char* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        int n = static_cast<int>(send(sock, data + sent, static_cast<int>(len - sent), 0));
        if (n <= 0) return false;
        sent += static_cast<size_t>(n);
    }
    return true;
}

static bool SendLine(FtpSocket sock, const std::string& line) {
    std::string msg = line + "\r\n";
    return SendAll(sock, msg.data(), msg.size());
}

static bool RecvCommandLine(FtpSocket sock, std::string& out_line) {
    out_line.clear();
    char ch = 0;
    while (out_line.size() < 2048) {
        int n = static_cast<int>(recv(sock, &ch, 1, 0));
        if (n <= 0) return !out_line.empty();
        if (ch == '\r') continue;
        if (ch == '\n') return true;
        out_line.push_back(ch);
    }
    return true;
}

static std::string ToUpperAscii(const std::string& s) {
    std::string out = s;
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[i])));
    }
    return out;
}

static std::string FormatUnixListLine(const std::string& name, bool is_dir, u64 size_bytes) {
    char buf[256];
    C360_SNPRINTF(
        buf, sizeof(buf),
        "%s 1 xbox xbox %12llu Jan 01 00:00 ",
        is_dir ? "drwxr-xr-x" : "-rw-r--r--",
        static_cast<unsigned long long>(is_dir ? 0ULL : size_bytes)
    );
    return std::string(buf) + name + "\r\n";
}

static bool ParsePortCommand(const std::string& arg, u32& out_ip_net_order, u16& out_port_host) {
    int vals[6] = { 0, 0, 0, 0, 0, 0 };
    int idx = 0;
    size_t start = 0;
    while (idx < 6 && start <= arg.size()) {
        size_t comma = arg.find(',', start);
        std::string tok = (comma == std::string::npos) ? arg.substr(start) : arg.substr(start, comma - start);
        tok = TrimAscii(tok);
        if (tok.empty()) return false;
        int v = std::atoi(tok.c_str());
        if (v < 0 || v > 255) return false;
        vals[idx++] = v;
        if (comma == std::string::npos) break;
        start = comma + 1;
    }
    if (idx != 6) return false;
    u8 ip_bytes[4] = {
        static_cast<u8>(vals[0]),
        static_cast<u8>(vals[1]),
        static_cast<u8>(vals[2]),
        static_cast<u8>(vals[3])
    };
    std::memcpy(&out_ip_net_order, ip_bytes, 4);
    out_port_host = static_cast<u16>((vals[4] << 8) | vals[5]);
    return out_port_host > 0;
}

static u64 ParseU64Decimal(const std::string& s) {
    u64 val = 0ULL;
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    while (i < s.size() && std::isdigit(static_cast<unsigned char>(s[i]))) {
        u64 d = static_cast<u64>(s[i] - '0');
        if (val > (18446744073709551615ULL - d) / 10ULL) break;
        val = val * 10ULL + d;
        ++i;
    }
    return val;
}

class FtpMutexGuard {
public:
    explicit FtpMutexGuard(void* m) : m_(m) {
        if (!m_) return;
#if defined(_XBOX) || defined(_WIN32)
        EnterCriticalSection(static_cast<CRITICAL_SECTION*>(m_));
#else
        pthread_mutex_lock(static_cast<pthread_mutex_t*>(m_));
#endif
    }
    ~FtpMutexGuard() {
        if (!m_) return;
#if defined(_XBOX) || defined(_WIN32)
        LeaveCriticalSection(static_cast<CRITICAL_SECTION*>(m_));
#else
        pthread_mutex_unlock(static_cast<pthread_mutex_t*>(m_));
#endif
    }
private:
    void* m_;
    FtpMutexGuard(const FtpMutexGuard&);
    FtpMutexGuard& operator=(const FtpMutexGuard&);
};

static void FtpSleepMs(int ms) {
#if defined(_XBOX) || defined(_WIN32)
    Sleep(static_cast<DWORD>(ms));
#elif defined(__XSDK__)
    xsdk_thread_sleep(static_cast<uint32_t>(ms));
#else
    usleep(static_cast<useconds_t>(ms * 1000));
#endif
}

} // namespace

FtpServer::FtpServer()
    : running_(false),
      stop_requested_(false),
      bound_port_(0),
      active_clients_(0),
      total_bytes_(0),
      listen_sock_(static_cast<s64>(kInvalidSock)),
      accept_thread_(NULL),
      state_mutex_(NULL) {
#if defined(_XBOX) || defined(_WIN32)
    CRITICAL_SECTION* cs = new CRITICAL_SECTION;
    InitializeCriticalSection(cs);
    state_mutex_ = cs;
#else
    pthread_mutex_t* pm = new pthread_mutex_t;
    pthread_mutex_init(pm, NULL);
    state_mutex_ = pm;
#endif
}

FtpServer::~FtpServer() {
    Stop();
    if (state_mutex_) {
#if defined(_XBOX) || defined(_WIN32)
        CRITICAL_SECTION* cs = static_cast<CRITICAL_SECTION*>(state_mutex_);
        DeleteCriticalSection(cs);
        delete cs;
#else
        pthread_mutex_t* pm = static_cast<pthread_mutex_t*>(state_mutex_);
        pthread_mutex_destroy(pm);
        delete pm;
#endif
        state_mutex_ = NULL;
    }
}

void FtpServer::SetMountsFromDrives(const std::vector<MountedDriveInfo>& drives) {
    FtpMutexGuard g(state_mutex_);
    mounts_.clear();
    for (size_t i = 0; i < drives.size(); ++i) {
        if (!drives[i].available) continue;
        std::string vname = drives[i].mount_name;
        while (!vname.empty() && (vname[vname.size() - 1] == ':' || vname[vname.size() - 1] == '\\' || vname[vname.size() - 1] == '/')) {
            vname.erase(vname.size() - 1);
        }
        // On POSIX host preview where mount_name may be a directory path, expose as Usb0
        if (vname.empty() || vname.find('/') != std::string::npos || vname.find('\\') != std::string::npos) {
            vname = "Usb0";
        }
        bool ro = (ToLowerAscii(vname) == "flash");
        mounts_.push_back(FtpVirtualMount(vname, drives[i].mount_name, ro));
    }
}

void FtpServer::SetVirtualMounts(const std::vector<FtpVirtualMount>& mounts) {
    FtpMutexGuard g(state_mutex_);
    mounts_ = mounts;
}

std::string FtpServer::NormalizeVirtualPath(const std::string& cwd, const std::string& arg) {
    std::string combined;
    std::string clean_arg = arg;
    for (size_t i = 0; i < clean_arg.size(); ++i) {
        if (clean_arg[i] == '\\') clean_arg[i] = '/';
    }

    if (clean_arg.empty()) {
        combined = cwd.empty() ? "/" : cwd;
    } else if (clean_arg[0] == '/') {
        combined = clean_arg;
    } else {
        if (cwd.empty() || cwd == "/") combined = "/" + clean_arg;
        else combined = cwd + "/" + clean_arg;
    }

    std::vector<std::string> segs;
    size_t pos = 0;
    while (pos < combined.size()) {
        size_t slash = combined.find('/', pos);
        if (slash == std::string::npos) slash = combined.size();
        std::string tok = combined.substr(pos, slash - pos);
        pos = slash + 1;
        if (tok.empty() || tok == ".") continue;
        if (tok == "..") {
            if (!segs.empty()) segs.pop_back();
        } else {
            segs.push_back(tok);
        }
    }

    if (segs.empty()) return "/";
    std::string out;
    for (size_t i = 0; i < segs.size(); ++i) {
        out.push_back('/');
        out += segs[i];
    }
    return out;
}

bool FtpServer::ResolveVirtualPath(
    const std::string& virtual_path,
    std::string& out_local_path,
    bool& out_is_vroot,
    bool& out_read_only
) const {
    out_local_path.clear();
    out_is_vroot = false;
    out_read_only = false;

    std::string norm = NormalizeVirtualPath("/", virtual_path);
    if (norm == "/") {
        out_is_vroot = true;
        out_read_only = true;
        return true;
    }

    // First segment after '/' is the virtual mount name (e.g. "Hdd1", "Usb0", "HddX")
    size_t slash2 = norm.find('/', 1);
    std::string dev_seg = (slash2 == std::string::npos) ? norm.substr(1) : norm.substr(1, slash2 - 1);
    std::string rel_seg = (slash2 == std::string::npos) ? "" : norm.substr(slash2 + 1);

    std::string dev_lo = ToLowerAscii(dev_seg);
    FtpMutexGuard g(state_mutex_);
    for (size_t i = 0; i < mounts_.size(); ++i) {
        if (ToLowerAscii(mounts_[i].name) == dev_lo) {
            out_read_only = mounts_[i].read_only;
            out_local_path = rel_seg.empty()
                ? NormalizeSlashes(mounts_[i].local_root)
                : JoinPath(mounts_[i].local_root, rel_seg);
            return true;
        }
    }
    return false;
}

bool FtpServer::Start(const FtpServerConfig& cfg) {
    Stop();
    config_ = cfg;
    last_error_.clear();

    if (!EnsureNetworkingInitialized()) {
        last_error_ = "Network stack initialization failed";
        return false;
    }

#ifdef __XSDK__
    struct in_addr ip_check;
    std::memset(&ip_check, 0, sizeof(ip_check));
    int addr_rc = xsdk_net_address(&ip_check);
    uint32_t link_bits = 0;
    int link_rc = xsdk_net_link(&link_bits);
    if (addr_rc != 0 && addr_rc != EAGAIN && (link_rc != 0 || (link_bits & XSDK_NET_LINK_ACTIVE) == 0)) {
        last_error_ = "No Ethernet/Wi-Fi connection — FTP will auto-start when connected";
        return false;
    }
#endif

    // Try requested port first (default 21); if another plugin/daemon holds port 21, fall back to 2121 / 2122
    int candidate_ports[3];
    int candidate_count = 0;
    candidate_ports[candidate_count++] = config_.port;
    if (config_.port == 21) {
        candidate_ports[candidate_count++] = 2121;
        candidate_ports[candidate_count++] = 2122;
    }

    FtpSocket sock = kInvalidSock;
    int last_bind_err = 0;
    for (int pi = 0; pi < candidate_count; ++pi) {
        int try_port = candidate_ports[pi];
        FtpSocket cand = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#ifdef __XSDK__
        if (cand == kInvalidSock) {
            EnsureXsdkInsecureSocketsReady(false);
            cand = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        }
#endif
        if (cand == kInvalidSock) {
#if !defined(_XBOX) && !defined(_WIN32)
            int serr = errno;
            char ebuf[128];
            C360_SNPRINTF(ebuf, sizeof(ebuf), "socket() failed (errno %d: %s)", serr, std::strerror(serr));
            last_error_ = ebuf;
#ifdef __XSDK__
            xsdk_log_write("360Central FTP: %s", ebuf);
#endif
#else
            last_error_ = "socket() failed — network stack not ready";
#endif
            return false;
        }

        int reuse = 1;
        setsockopt(cand, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

        sockaddr_in addr;
        std::memset(&addr, 0, sizeof(addr));
        addr.sin_family = AF_INET;
        addr.sin_port = htons(static_cast<u16>(try_port));
        if (config_.bind_ip.empty() || config_.bind_ip == "0.0.0.0") {
            addr.sin_addr.s_addr = htonl(INADDR_ANY);
        } else {
#ifdef __XSDK__
            if (inet_pton(AF_INET, config_.bind_ip.c_str(), &addr.sin_addr) != 1) {
                addr.sin_addr.s_addr = htonl(INADDR_ANY);
            }
#else
            addr.sin_addr.s_addr = inet_addr(config_.bind_ip.c_str());
#endif
        }

        bool bound_ok = (bind(cand, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
#ifdef __XSDK__
        // Fallback: if INADDR_ANY bind fails on this console, retry binding directly to the console's LAN IPv4
        if (!bound_ok && addr.sin_addr.s_addr == htonl(INADDR_ANY) && addr_rc == 0 && ip_check.s_addr != 0) {
            addr.sin_addr.s_addr = ip_check.s_addr;
            bound_ok = (bind(cand, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);
        }
#endif
        if (bound_ok) {
            sock = cand;
            break;
        }
#if !defined(_XBOX) && !defined(_WIN32)
        last_bind_err = errno;
#endif
        CloseFtpSocket(cand);
    }

    if (sock == kInvalidSock) {
#if !defined(_XBOX) && !defined(_WIN32)
        char ebuf[160];
        C360_SNPRINTF(ebuf, sizeof(ebuf), "bind() failed on port %d (errno %d: %s)",
                      config_.port, last_bind_err, std::strerror(last_bind_err));
        last_error_ = ebuf;
#ifdef __XSDK__
        xsdk_log_write("360Central FTP: %s", ebuf);
#endif
#else
        (void)last_bind_err;
        last_error_ = "bind() failed on FTP port";
#endif
        return false;
    }

    if (listen(sock, 8) != 0) {
#if !defined(_XBOX) && !defined(_WIN32)
        int lerr = errno;
        char ebuf[128];
        C360_SNPRINTF(ebuf, sizeof(ebuf), "listen() failed (errno %d: %s)", lerr, std::strerror(lerr));
        last_error_ = ebuf;
#ifdef __XSDK__
        xsdk_log_write("360Central FTP: %s", ebuf);
#endif
#else
        last_error_ = "listen() failed";
#endif
        CloseFtpSocket(sock);
        return false;
    }

    sockaddr_in bound;
    FtpSockLen blen = sizeof(bound);
    std::memset(&bound, 0, sizeof(bound));
    if (getsockname(sock, reinterpret_cast<sockaddr*>(&bound), &blen) == 0) {
        bound_port_ = ntohs(bound.sin_port);
    } else {
        bound_port_ = config_.port;
    }

    listen_sock_ = static_cast<s64>(sock);
    stop_requested_ = false;
    running_ = true;

#if defined(_XBOX) || defined(_WIN32)
    HANDLE h = CreateThread(NULL, 65536, AcceptThreadProc, this, 0, NULL);
    if (!h) {
        CloseFtpSocket(sock);
        listen_sock_ = static_cast<s64>(kInvalidSock);
        running_ = false;
        last_error_ = "CreateThread() failed";
        return false;
    }
    accept_thread_ = h;
#else
    pthread_t* th = new pthread_t;
    if (pthread_create(th, NULL, AcceptThreadProc, this) != 0) {
        delete th;
        CloseFtpSocket(sock);
        listen_sock_ = static_cast<s64>(kInvalidSock);
        running_ = false;
        last_error_ = "pthread_create() failed";
        return false;
    }
    accept_thread_ = th;
#endif
    return true;
}

void FtpServer::Stop() {
    stop_requested_ = true;
    FtpSocket ls = static_cast<FtpSocket>(listen_sock_);
    listen_sock_ = static_cast<s64>(kInvalidSock);
    if (ls != kInvalidSock) {
#if !defined(_XBOX) && !defined(_WIN32)
        shutdown(ls, SHUT_RDWR);
#endif
        CloseFtpSocket(ls);
    }

    if (accept_thread_) {
#if defined(_XBOX) || defined(_WIN32)
        WaitForSingleObject(static_cast<HANDLE>(accept_thread_), 3000);
        CloseHandle(static_cast<HANDLE>(accept_thread_));
#else
        pthread_t* th = static_cast<pthread_t*>(accept_thread_);
        pthread_join(*th, NULL);
        delete th;
#endif
        accept_thread_ = NULL;
    }

    // Wake and close any active client control sockets so client threads exit cleanly before teardown
    {
        FtpMutexGuard g(state_mutex_);
        for (size_t i = 0; i < active_client_socks_.size(); ++i) {
            FtpSocket cs = static_cast<FtpSocket>(active_client_socks_[i]);
            if (cs != kInvalidSock) {
#if !defined(_XBOX) && !defined(_WIN32)
                shutdown(cs, SHUT_RDWR);
#else
                shutdown(cs, SD_BOTH);
#endif
            }
        }
    }
    for (int wait_i = 0; wait_i < 150; ++wait_i) {
        int remaining = 0;
        {
            FtpMutexGuard g(state_mutex_);
            remaining = active_clients_;
        }
        if (remaining <= 0) break;
        FtpSleepMs(10);
    }

    running_ = false;
    bound_port_ = 0;
}

#if defined(_XBOX) || defined(_WIN32)
unsigned long __stdcall FtpServer::AcceptThreadProc(void* param) {
    FtpServer* self = static_cast<FtpServer*>(param);
    if (self) self->AcceptLoop();
    return 0;
}

unsigned long __stdcall FtpServer::ClientThreadProc(void* param) {
    ClientThreadArg* arg = static_cast<ClientThreadArg*>(param);
    if (arg) {
        arg->server->HandleClient(arg->sock);
        delete arg;
    }
    return 0;
}
#else
void* FtpServer::AcceptThreadProc(void* param) {
    FtpServer* self = static_cast<FtpServer*>(param);
    if (self) self->AcceptLoop();
    return NULL;
}

void* FtpServer::ClientThreadProc(void* param) {
    ClientThreadArg* arg = static_cast<ClientThreadArg*>(param);
    if (arg) {
        arg->server->HandleClient(arg->sock);
        delete arg;
    }
    return NULL;
}
#endif

void FtpServer::AcceptLoop() {
    while (!stop_requested_) {
        FtpSocket ls = static_cast<FtpSocket>(listen_sock_);
        if (ls == kInvalidSock) break;

        sockaddr_in cli_addr;
        FtpSockLen cli_len = sizeof(cli_addr);
        std::memset(&cli_addr, 0, sizeof(cli_addr));
        FtpSocket cli = accept(ls, reinterpret_cast<sockaddr*>(&cli_addr), &cli_len);
        if (cli == kInvalidSock) {
            if (stop_requested_) break;
            continue;
        }

        // Cap simultaneous FTP clients to protect Xbox 360 memory budget
        int cur_clients = 0;
        {
            FtpMutexGuard g(state_mutex_);
            cur_clients = active_clients_;
        }
        if (cur_clients >= 4) {
            SendLine(cli, "421 Too many simultaneous connections; try again shortly.");
            CloseFtpSocket(cli);
            continue;
        }

        ClientThreadArg* arg = new ClientThreadArg;
        arg->server = this;
        arg->sock = static_cast<s64>(cli);

#if defined(_XBOX) || defined(_WIN32)
        HANDLE h = CreateThread(NULL, 65536, ClientThreadProc, arg, 0, NULL);
        if (h) {
            CloseHandle(h);
        } else {
            CloseFtpSocket(cli);
            delete arg;
        }
#else
        pthread_t th;
        if (pthread_create(&th, NULL, ClientThreadProc, arg) == 0) {
            pthread_detach(th);
        } else {
            CloseFtpSocket(cli);
            delete arg;
        }
#endif
    }
    running_ = false;
}

void FtpServer::HandleClient(s64 client_sock_raw) {
    FtpSocket ctrl = static_cast<FtpSocket>(client_sock_raw);
    {
        FtpMutexGuard g(state_mutex_);
        ++active_clients_;
        active_client_socks_.push_back(client_sock_raw);
    }

    bool authed = false;
    std::string pending_user;
    std::string cwd = "/";
    std::string rename_from_local;
    u64 rest_offset = 0;

    // Data connection state (PASV or PORT)
    FtpSocket pasv_listen = kInvalidSock;
    bool use_active_port = false;
    u32 active_ip_net = 0;
    u16 active_port_host = 0;

    SendLine(ctrl, "220 360Central Xbox 360 FTP Server Ready");

    std::string line;
    while (!stop_requested_ && RecvCommandLine(ctrl, line)) {
        std::string trimmed = TrimAscii(line);
        if (trimmed.empty()) continue;

        size_t sp = trimmed.find(' ');
        std::string cmd = ToUpperAscii(sp == std::string::npos ? trimmed : trimmed.substr(0, sp));
        std::string arg = (sp == std::string::npos) ? "" : TrimAscii(trimmed.substr(sp + 1));

        if (cmd == "QUIT") {
            SendLine(ctrl, "221 Goodbye from 360Central.");
            break;
        } else if (cmd == "NOOP") {
            SendLine(ctrl, "200 NOOP ok.");
            continue;
        } else if (cmd == "SYST") {
            SendLine(ctrl, "215 UNIX Type: L8");
            continue;
        } else if (cmd == "FEAT") {
            static const char kFeat[] = "211-Features:\r\n SIZE\r\n REST STREAM\r\n UTF8\r\n PASV\r\n211 End\r\n";
            SendAll(ctrl, kFeat, sizeof(kFeat) - 1);
            continue;
        } else if (cmd == "OPTS") {
            SendLine(ctrl, "200 OK.");
            continue;
        } else if (cmd == "USER") {
            pending_user = arg;
            if (config_.allow_anonymous && (ToLowerAscii(arg) == "anonymous" || ToLowerAscii(arg) == "ftp")) {
                authed = true;
                SendLine(ctrl, "230 Anonymous login ok.");
            } else {
                SendLine(ctrl, "331 Password required.");
            }
            continue;
        } else if (cmd == "PASS") {
            if (config_.allow_anonymous ||
                (ToLowerAscii(pending_user) == ToLowerAscii(config_.username) && arg == config_.password)) {
                authed = true;
                SendLine(ctrl, "230 User logged in, proceed.");
            } else {
                authed = false;
                SendLine(ctrl, "530 Login incorrect.");
            }
            continue;
        }

        if (!authed) {
            SendLine(ctrl, "530 Please login with USER and PASS.");
            continue;
        }

        if (cmd == "TYPE") {
            SendLine(ctrl, "200 Type set to " + (arg.empty() ? std::string("I") : arg) + ".");
        } else if (cmd == "MODE" || cmd == "STRU") {
            SendLine(ctrl, "200 Command okay.");
        } else if (cmd == "PWD" || cmd == "XPWD") {
            SendLine(ctrl, "257 \"" + cwd + "\" is current directory.");
        } else if (cmd == "CWD" || cmd == "XCWD") {
            std::string next_v = NormalizeVirtualPath(cwd, arg);
            std::string local_p;
            bool is_vr = false, ro = false;
            if (ResolveVirtualPath(next_v, local_p, is_vr, ro) && (is_vr || DirExists(local_p))) {
                cwd = next_v;
                SendLine(ctrl, "250 Directory changed to " + cwd);
            } else {
                SendLine(ctrl, "550 Directory not found.");
            }
        } else if (cmd == "CDUP" || cmd == "XCUP") {
            cwd = NormalizeVirtualPath(cwd, "..");
            SendLine(ctrl, "250 Directory changed to " + cwd);
        } else if (cmd == "REST") {
            rest_offset = ParseU64Decimal(arg);
            SendLine(ctrl, "350 Restart position accepted.");
        } else if (cmd == "SIZE") {
            std::string vpath = NormalizeVirtualPath(cwd, arg);
            std::string local_p;
            bool is_vr = false, ro = false;
            if (ResolveVirtualPath(vpath, local_p, is_vr, ro) && !is_vr && FileExists(local_p)) {
                std::ifstream ifs(local_p.c_str(), std::ios::in | std::ios::binary | std::ios::ate);
                std::streampos pos = ifs.is_open() ? ifs.tellg() : static_cast<std::streampos>(0);
                u64 sz = (ifs.is_open() && pos > 0) ? static_cast<u64>(pos) : 0ULL;
                char buf[64];
                C360_SNPRINTF(buf, sizeof(buf), "213 " C360_PRIu64, static_cast<u64>(sz));
                SendLine(ctrl, buf);
            } else {
                SendLine(ctrl, "550 File not found.");
            }
        } else if (cmd == "MKD" || cmd == "XMKD") {
            std::string vpath = NormalizeVirtualPath(cwd, arg);
            std::string local_p;
            bool is_vr = false, ro = false;
            if (!ResolveVirtualPath(vpath, local_p, is_vr, ro) || is_vr || ro) {
                SendLine(ctrl, "550 Cannot create directory here.");
            } else if (DirExists(local_p)) {
                SendLine(ctrl, "550 Directory already exists.");
            } else if (EnsureDir(local_p)) {
                SendLine(ctrl, "257 \"" + vpath + "\" created.");
            } else {
                SendLine(ctrl, "550 Failed to create directory.");
            }
        } else if (cmd == "RMD" || cmd == "XRMD") {
            std::string vpath = NormalizeVirtualPath(cwd, arg);
            std::string local_p;
            bool is_vr = false, ro = false;
            if (!ResolveVirtualPath(vpath, local_p, is_vr, ro) || is_vr || ro || !DirExists(local_p)) {
                SendLine(ctrl, "550 Directory not found or read-only.");
            } else if (RemoveEmptyDirectory(local_p)) {
                SendLine(ctrl, "250 Directory removed.");
            } else {
                SendLine(ctrl, "550 Directory not empty or removal failed.");
            }
        } else if (cmd == "DELE") {
            std::string vpath = NormalizeVirtualPath(cwd, arg);
            std::string local_p;
            bool is_vr = false, ro = false;
            if (!ResolveVirtualPath(vpath, local_p, is_vr, ro) || is_vr || ro || !FileExists(local_p)) {
                SendLine(ctrl, "550 File not found or is a directory.");
            } else if (DeleteFilePath(local_p)) {
                SendLine(ctrl, "250 File deleted.");
            } else {
                SendLine(ctrl, "550 Delete failed.");
            }
        } else if (cmd == "RNFR") {
            std::string vpath = NormalizeVirtualPath(cwd, arg);
            std::string local_p;
            bool is_vr = false, ro = false;
            if (ResolveVirtualPath(vpath, local_p, is_vr, ro) && !is_vr && !ro &&
                (FileExists(local_p) || DirExists(local_p))) {
                rename_from_local = local_p;
                SendLine(ctrl, "350 Ready for RNTO.");
            } else {
                rename_from_local.clear();
                SendLine(ctrl, "550 Source not found.");
            }
        } else if (cmd == "RNTO") {
            std::string vpath = NormalizeVirtualPath(cwd, arg);
            std::string local_p;
            bool is_vr = false, ro = false;
            if (rename_from_local.empty() || !ResolveVirtualPath(vpath, local_p, is_vr, ro) || is_vr || ro) {
                SendLine(ctrl, "550 Rename target invalid.");
            } else if (RenameOrMovePath(rename_from_local, local_p)) {
                SendLine(ctrl, "250 Rename successful.");
            } else {
                SendLine(ctrl, "550 Rename failed.");
            }
            rename_from_local.clear();
        } else if (cmd == "PASV") {
            if (pasv_listen != kInvalidSock) {
                CloseFtpSocket(pasv_listen);
                pasv_listen = kInvalidSock;
            }
            use_active_port = false;

            FtpSocket ps = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
            if (ps == kInvalidSock) {
                SendLine(ctrl, "425 Cannot open passive socket.");
                continue;
            }

            sockaddr_in ctrl_local;
            FtpSockLen clen = sizeof(ctrl_local);
            std::memset(&ctrl_local, 0, sizeof(ctrl_local));
            getsockname(ctrl, reinterpret_cast<sockaddr*>(&ctrl_local), &clen);

            sockaddr_in paddr;
            std::memset(&paddr, 0, sizeof(paddr));
            paddr.sin_family = AF_INET;
#ifdef __XSDK__
            paddr.sin_addr.s_addr = htonl(INADDR_ANY);
#else
            paddr.sin_addr.s_addr = ctrl_local.sin_addr.s_addr;
#endif
            paddr.sin_port = 0; // Ephemeral port

            if (bind(ps, reinterpret_cast<sockaddr*>(&paddr), sizeof(paddr)) != 0 ||
                listen(ps, 1) != 0) {
                CloseFtpSocket(ps);
                SendLine(ctrl, "425 Passive bind/listen failed.");
                continue;
            }

            FtpSockLen plen = sizeof(paddr);
            getsockname(ps, reinterpret_cast<sockaddr*>(&paddr), &plen);
            u16 pport = ntohs(paddr.sin_port);

            u8 ipb[4];
            std::memcpy(ipb, &ctrl_local.sin_addr.s_addr, 4);
#ifdef __XSDK__
            if (ipb[0] == 0 && ipb[1] == 0 && ipb[2] == 0 && ipb[3] == 0) {
                struct in_addr xip;
                if (xsdk_net_address(&xip) == 0) {
                    std::memcpy(ipb, &xip.s_addr, 4);
                }
            }
#endif
            if (ipb[0] == 0 && ipb[1] == 0 && ipb[2] == 0 && ipb[3] == 0) {
                ipb[0] = 127; ipb[1] = 0; ipb[2] = 0; ipb[3] = 1;
            }

            pasv_listen = ps;
            char resp[128];
            C360_SNPRINTF(
                resp, sizeof(resp),
                "227 Entering Passive Mode (%u,%u,%u,%u,%u,%u).",
                static_cast<unsigned int>(ipb[0]),
                static_cast<unsigned int>(ipb[1]),
                static_cast<unsigned int>(ipb[2]),
                static_cast<unsigned int>(ipb[3]),
                static_cast<unsigned int>((pport >> 8) & 0xFF),
                static_cast<unsigned int>(pport & 0xFF)
            );
            SendLine(ctrl, resp);
        } else if (cmd == "PORT") {
            if (pasv_listen != kInvalidSock) {
                CloseFtpSocket(pasv_listen);
                pasv_listen = kInvalidSock;
            }
            if (ParsePortCommand(arg, active_ip_net, active_port_host)) {
                use_active_port = true;
                SendLine(ctrl, "200 PORT command successful.");
            } else {
                use_active_port = false;
                SendLine(ctrl, "501 Invalid PORT syntax.");
            }
        } else if (cmd == "NLST" || cmd == "LIST" || cmd == "RETR" || cmd == "STOR") {
            // Strip optional flags like "-la" / "-a" passed by some FTP clients to LIST/NLST
            std::string eff_arg = arg;
            if ((cmd == "LIST" || cmd == "NLST") && !eff_arg.empty() && eff_arg[0] == '-') {
                size_t sp2 = eff_arg.find(' ');
                eff_arg = (sp2 == std::string::npos) ? "" : TrimAscii(eff_arg.substr(sp2 + 1));
            }

            std::string vpath = NormalizeVirtualPath(cwd, eff_arg);
            std::string local_p;
            bool is_vr = false, ro = false;
            if (!ResolveVirtualPath(vpath, local_p, is_vr, ro)) {
                SendLine(ctrl, "550 Path not found.");
                continue;
            }

            if (cmd == "RETR" && (is_vr || !FileExists(local_p))) {
                SendLine(ctrl, "550 File not found.");
                continue;
            }
            if (cmd == "STOR" && (is_vr || ro)) {
                SendLine(ctrl, "550 Permission denied (read-only mount).");
                continue;
            }
            if ((cmd == "LIST" || cmd == "NLST") && !is_vr && !DirExists(local_p) && !FileExists(local_p)) {
                SendLine(ctrl, "550 Directory not found.");
                continue;
            }

            // Open data channel (PASV accept or PORT connect)
            FtpSocket data_sock = kInvalidSock;
            if (pasv_listen != kInvalidSock) {
                SendLine(ctrl, "150 Opening binary mode data connection.");
#if defined(_XBOX) || defined(_WIN32)
                DWORD accept_ms = 10000;
                setsockopt(pasv_listen, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&accept_ms), sizeof(accept_ms));
#else
                struct timeval accept_tv;
                accept_tv.tv_sec = 10;
                accept_tv.tv_usec = 0;
                setsockopt(pasv_listen, SOL_SOCKET, SO_RCVTIMEO, &accept_tv, sizeof(accept_tv));
#endif
                sockaddr_in daddr;
                FtpSockLen dlen = sizeof(daddr);
                data_sock = accept(pasv_listen, reinterpret_cast<sockaddr*>(&daddr), &dlen);
                CloseFtpSocket(pasv_listen);
                pasv_listen = kInvalidSock;
            } else if (use_active_port) {
                SendLine(ctrl, "150 Opening binary mode data connection.");
                data_sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
                if (data_sock != kInvalidSock) {
                    sockaddr_in daddr;
                    std::memset(&daddr, 0, sizeof(daddr));
                    daddr.sin_family = AF_INET;
                    daddr.sin_addr.s_addr = active_ip_net;
                    daddr.sin_port = htons(active_port_host);
                    if (connect(data_sock, reinterpret_cast<sockaddr*>(&daddr), sizeof(daddr)) != 0) {
                        CloseFtpSocket(data_sock);
                        data_sock = kInvalidSock;
                    }
                }
                use_active_port = false;
            } else {
                SendLine(ctrl, "425 Use PASV or PORT first.");
                continue;
            }

            if (data_sock == kInvalidSock) {
                SendLine(ctrl, "425 Failed to establish data connection.");
                continue;
            }

            bool xfer_ok = true;
            if (cmd == "NLST" || cmd == "LIST") {
                std::ostringstream payload;
                if (is_vr) {
                    std::vector<FtpVirtualMount> mounts_snap;
                    {
                        FtpMutexGuard g(state_mutex_);
                        mounts_snap = mounts_;
                    }
                    for (size_t i = 0; i < mounts_snap.size(); ++i) {
                        if (cmd == "NLST") {
                            payload << mounts_snap[i].name << "\r\n";
                        } else {
                            payload << FormatUnixListLine(mounts_snap[i].name, true, 0);
                        }
                    }
                } else if (DirExists(local_p)) {
                    std::vector<DirEntry> entries;
                    ListDirectory(local_p, entries);
                    for (size_t i = 0; i < entries.size(); ++i) {
                        if (cmd == "NLST") {
                            payload << entries[i].name << "\r\n";
                        } else {
                            payload << FormatUnixListLine(entries[i].name, entries[i].is_dir, entries[i].size_bytes);
                        }
                    }
                } else if (FileExists(local_p)) {
                    std::ifstream ifs(local_p.c_str(), std::ios::in | std::ios::binary | std::ios::ate);
                    std::streampos pos = ifs.is_open() ? ifs.tellg() : static_cast<std::streampos>(0);
                    u64 sz = (ifs.is_open() && pos > 0) ? static_cast<u64>(pos) : 0ULL;
                    if (cmd == "NLST") {
                        payload << BaseName(local_p) << "\r\n";
                    } else {
                        payload << FormatUnixListLine(BaseName(local_p), false, sz);
                    }
                }
                std::string listing = payload.str();
                if (!listing.empty()) {
                    xfer_ok = SendAll(data_sock, listing.data(), listing.size());
                }
            } else if (cmd == "RETR") {
                std::ifstream ifs(local_p.c_str(), std::ios::in | std::ios::binary);
                if (!ifs.is_open()) {
                    xfer_ok = false;
                } else {
                    if (rest_offset > 0) {
                        ifs.seekg(static_cast<std::streamoff>(rest_offset), std::ios::beg);
                    }
                    std::vector<char> buf(65536);
                    u64 local_bytes = 0ULL;
                    while (ifs.good()) {
                        ifs.read(&buf[0], static_cast<std::streamsize>(buf.size()));
                        std::streamsize got = ifs.gcount();
                        if (got > 0) {
                            if (!SendAll(data_sock, &buf[0], static_cast<size_t>(got))) {
                                xfer_ok = false;
                                break;
                            }
                            local_bytes += static_cast<u64>(got);
                        }
                    }
                    if (local_bytes > 0) {
                        FtpMutexGuard g(state_mutex_);
                        total_bytes_ += local_bytes;
                    }
                }
                rest_offset = 0;
            } else if (cmd == "STOR") {
                std::string parent = DirName(local_p);
                if (!parent.empty()) EnsureDir(parent);
                std::fstream ofs;
                if (rest_offset > 0 && FileExists(local_p)) {
                    ofs.open(local_p.c_str(), std::ios::in | std::ios::out | std::ios::binary);
                    if (ofs.is_open()) {
                        ofs.seekp(static_cast<std::streamoff>(rest_offset), std::ios::beg);
                    }
                } else {
                    ofs.open(local_p.c_str(), std::ios::out | std::ios::binary | std::ios::trunc);
                }
                if (!ofs.is_open()) {
                    xfer_ok = false;
                } else {
                    std::vector<char> buf(65536);
                    u64 local_bytes = 0ULL;
                    for (;;) {
                        int n = static_cast<int>(recv(data_sock, &buf[0], static_cast<int>(buf.size()), 0));
                        if (n < 0) {
                            xfer_ok = false;
                            break;
                        }
                        if (n == 0) break;
                        ofs.write(&buf[0], n);
                        if (!ofs.good()) {
                            xfer_ok = false;
                            break;
                        }
                        local_bytes += static_cast<u64>(n);
                    }
                    ofs.flush();
                    if (!ofs.good()) xfer_ok = false;
                    if (local_bytes > 0) {
                        FtpMutexGuard g(state_mutex_);
                        total_bytes_ += local_bytes;
                    }
                }
                rest_offset = 0;
            }

            CloseFtpSocket(data_sock);
            if (xfer_ok) {
                SendLine(ctrl, "226 Transfer complete.");
            } else {
                SendLine(ctrl, "426 Transfer aborted or I/O error.");
            }
        } else if (cmd == "ABOR") {
            if (pasv_listen != kInvalidSock) {
                CloseFtpSocket(pasv_listen);
                pasv_listen = kInvalidSock;
            }
            use_active_port = false;
            SendLine(ctrl, "226 Abort successful.");
        } else {
            SendLine(ctrl, "502 Command not implemented: " + cmd);
        }
    }

    if (pasv_listen != kInvalidSock) {
        CloseFtpSocket(pasv_listen);
    }
    CloseFtpSocket(ctrl);
    {
        FtpMutexGuard g(state_mutex_);
        for (size_t i = 0; i < active_client_socks_.size(); ++i) {
            if (active_client_socks_[i] == client_sock_raw) {
                active_client_socks_[i] = active_client_socks_.back();
                active_client_socks_.pop_back();
                break;
            }
        }
        --active_clients_;
    }
}

} // namespace c360
