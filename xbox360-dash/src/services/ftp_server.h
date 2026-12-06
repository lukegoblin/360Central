#ifndef C360_SERVICES_FTP_SERVER_H
#define C360_SERVICES_FTP_SERVER_H

#include "core/config.h"

#include <string>
#include <vector>

namespace c360 {

struct FtpVirtualMount {
    std::string name;        // Virtual root name exposed under "/" (e.g. "Hdd1", "Usb0", "HddX")
    std::string local_root;  // Physical mounted root (e.g. "Hdd1:" or host test path)
    bool read_only;

    FtpVirtualMount() : read_only(false) {}
    FtpVirtualMount(const std::string& n, const std::string& r, bool ro = false)
        : name(n), local_root(r), read_only(ro) {}
};

struct FtpServerConfig {
    int port;                // Default 21 (0 = ephemeral OS-assigned port for tests)
    std::string bind_ip;     // "" or "0.0.0.0" for INADDR_ANY; "127.0.0.1" for local test harness
    std::string username;    // Default "xboxftp"
    std::string password;    // Default "xboxftp"
    bool allow_anonymous;

    FtpServerConfig();
};

// Built-in RFC 959 FTP Server running on a background thread.
// Supports both Passive (PASV) and Active (PORT) transfers across Hdd1, Usb0, Usb1, HddX, etc.
// Designed for 100% compatibility with 360Central Desktop's FTPTarget (library scan, GOD/ROM upload, delete).
class FtpServer {
public:
    FtpServer();
    ~FtpServer();

    // Builds virtual mounts from MountedDriveInfo (strips trailing ':' so "Hdd1:" -> "/Hdd1")
    void SetMountsFromDrives(const std::vector<MountedDriveInfo>& drives);
    // Explicitly sets virtual mounts (used for custom layouts or host unit tests)
    void SetVirtualMounts(const std::vector<FtpVirtualMount>& mounts);

    bool Start(const FtpServerConfig& cfg);
    void Stop();

    bool IsRunning() const { return running_; }
    int BoundPort() const { return bound_port_; }
    int ActiveClients() const { return active_clients_; }
    u64 TotalBytesTransferred() const { return total_bytes_; }
    const std::string& LastError() const { return last_error_; }

    // Virtual path resolver exposed for unit testing:
    // Maps "/Usb0/Apps/Salvia" -> physical path + read_only flag.
    bool ResolveVirtualPath(
        const std::string& virtual_path,
        std::string& out_local_path,
        bool& out_is_vroot,
        bool& out_read_only
    ) const;

    static std::string NormalizeVirtualPath(const std::string& cwd, const std::string& arg);

private:
    FtpServerConfig config_;
    std::vector<FtpVirtualMount> mounts_;

    volatile bool running_;
    volatile bool stop_requested_;
    int bound_port_;
    volatile int active_clients_;
    u64 total_bytes_;
    std::string last_error_;

    s64 listen_sock_;
    void* accept_thread_;
    void* state_mutex_;
    std::vector<s64> active_client_socks_;

    void AcceptLoop();
    void HandleClient(s64 client_sock);

#if defined(_XBOX) || defined(_WIN32)
    static unsigned long __stdcall AcceptThreadProc(void* param);
    static unsigned long __stdcall ClientThreadProc(void* param);
#else
    static void* AcceptThreadProc(void* param);
    static void* ClientThreadProc(void* param);
#endif

    // Non-copyable
    FtpServer(const FtpServer&);
    FtpServer& operator=(const FtpServer&);
};

} // namespace c360

#endif // C360_SERVICES_FTP_SERVER_H
