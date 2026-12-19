#include "companion.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <filesystem>
#include <fstream>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <set>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

#include <sodium.h>

#include "json.h"

extern "C" {
#include "p2pp/identity.h"
#include "p2pp/log.h"
}

namespace {

using peeria::json::quote;

long long nowUnix()
{
    return static_cast<long long>(std::time(nullptr));
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string hexEncode(const uint8_t *data, size_t len)
{
    static const char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(hex[data[i] >> 4]);
        out.push_back(hex[data[i] & 0x0F]);
    }
    return out;
}

bool parseHexBytes(const std::string &hex, uint8_t *out, size_t bytes)
{
    if (hex.size() != bytes * 2)
        return false;
    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < bytes; ++i) {
        int hi = nibble(hex[i * 2]);
        int lo = nibble(hex[i * 2 + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out[i] = static_cast<uint8_t>((hi << 4) | lo);
    }
    return true;
}

bool isHex64(const std::string &s)
{
    if (s.size() != 64)
        return false;
    for (char c : s) {
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')))
            return false;
    }
    return true;
}

std::string sshKeyFingerprint(const std::string &normalized_key)
{
    if (sodium_init() < 0)
        return std::string();
    uint8_t hash[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(hash,
                       reinterpret_cast<const unsigned char *>(normalized_key.data()),
                       normalized_key.size());
    return hexEncode(hash, sizeof(hash));
}

std::string readFileLimited(const std::string &path, size_t max_bytes = 1024 * 1024)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return std::string();
    std::string data;
    data.resize(max_bytes);
    f.read(&data[0], static_cast<std::streamsize>(max_bytes));
    data.resize(static_cast<size_t>(f.gcount()));
    return data;
}

std::string readFileTail(const std::string &path, size_t max_bytes = 4096)
{
    std::string data = readFileLimited(path, 64 * 1024);
    if (data.size() <= max_bytes)
        return data;
    return data.substr(data.size() - max_bytes);
}

bool writeFileAtomic(const std::string &path, const std::string &content,
                     mode_t mode, std::string &error)
{
    std::string tmp = path + ".tmp." + std::to_string(static_cast<long long>(getpid()));
    int fd = open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) {
        error = "cannot write " + path + ": " + std::strerror(errno);
        return false;
    }
    size_t written = 0;
    while (written < content.size()) {
        ssize_t n = write(fd, content.data() + written, content.size() - written);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            error = "cannot write " + path + ": " + std::strerror(errno);
            close(fd);
            unlink(tmp.c_str());
            return false;
        }
        written += static_cast<size_t>(n);
    }
    fchmod(fd, mode);
    if (fsync(fd) != 0) {
        /* best effort */
    }
    close(fd);
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        error = "cannot replace " + path + ": " + std::strerror(errno);
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

bool fileExists(const std::string &path)
{
    struct stat st;
    return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

std::string resolveExecutable(const std::string &name)
{
    if (name.empty())
        return std::string();
    if (name.find('/') != std::string::npos) {
        if (access(name.c_str(), X_OK) == 0)
            return name;
        return std::string();
    }
    const char *path_env = std::getenv("PATH");
    std::string path = path_env ? path_env : "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin";
    std::stringstream ss(path);
    std::string dir;
    while (std::getline(ss, dir, ':')) {
        if (dir.empty())
            continue;
        std::string candidate = dir + "/" + name;
        if (access(candidate.c_str(), X_OK) == 0)
            return candidate;
    }
    return std::string();
}

std::string findExecutable(const std::string &preferred,
                           const std::vector<std::string> &candidates)
{
    if (!preferred.empty())
        return resolveExecutable(preferred);
    for (const std::string &c : candidates) {
        if (access(c.c_str(), X_OK) == 0)
            return c;
    }
    return std::string();
}

bool runCommand(const std::vector<std::string> &args, std::string &output,
                int &exit_code)
{
    output.clear();
    exit_code = -1;
    if (args.empty())
        return false;

    int pipefd[2];
    if (pipe(pipefd) != 0)
        return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return false;
    }
    if (pid == 0) {
        close(pipefd[0]);
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        if (pipefd[1] > STDERR_FILENO)
            close(pipefd[1]);
        std::vector<char *> argv;
        argv.reserve(args.size() + 1);
        for (const std::string &a : args)
            argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        execv(args[0].c_str(), argv.data());
        _exit(127);
    }
    close(pipefd[1]);
    char buf[512];
    for (;;) {
        ssize_t n = read(pipefd[0], buf, sizeof(buf));
        if (n > 0) {
            output.append(buf, static_cast<size_t>(n));
        } else if (n == 0) {
            break;
        } else if (errno == EINTR) {
            continue;
        } else {
            break;
        }
    }
    close(pipefd[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    return exit_code == 0;
}

int base64Value(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool base64Decode(const std::string &in, std::string &out)
{
    out.clear();
    if (in.empty() || in.size() % 4 != 0)
        return false;
    for (size_t i = 0; i < in.size(); i += 4) {
        int a = base64Value(in[i]);
        int b = base64Value(in[i + 1]);
        int c = in[i + 2] == '=' ? -2 : base64Value(in[i + 2]);
        int d = in[i + 3] == '=' ? -2 : base64Value(in[i + 3]);
        if (a < 0 || b < 0 || c == -1 || d == -1)
            return false;
        if (c == -2 && d != -2)
            return false;
        out.push_back(static_cast<char>((a << 2) | (b >> 4)));
        if (c >= 0) {
            out.push_back(static_cast<char>(((b & 0x0F) << 4) | (c >> 2)));
            if (d >= 0)
                out.push_back(static_cast<char>(((c & 0x03) << 6) | d));
        }
    }
    return true;
}

bool normalizeSshPublicKey(const std::string &raw, std::string &normalized)
{
    if (raw.empty() || raw.size() > 1024)
        return false;
    if (raw.find('\n') != std::string::npos || raw.find('\r') != std::string::npos ||
        raw.find('\0') != std::string::npos)
        return false;
    std::istringstream ss(raw);
    std::string type, b64;
    if (!(ss >> type >> b64))
        return false;
    if (type != "ssh-ed25519")
        return false;
    std::string rest;
    std::getline(ss, rest); /* optional comment: ignored */
    if (b64.empty() || b64.size() > 256)
        return false;
    std::string blob;
    if (!base64Decode(b64, blob) || blob.size() != 51)
        return false;
    auto read_u32 = [&](size_t off) -> uint32_t {
        return (static_cast<uint32_t>(static_cast<unsigned char>(blob[off])) << 24) |
               (static_cast<uint32_t>(static_cast<unsigned char>(blob[off + 1])) << 16) |
               (static_cast<uint32_t>(static_cast<unsigned char>(blob[off + 2])) << 8) |
               static_cast<uint32_t>(static_cast<unsigned char>(blob[off + 3]));
    };
    if (read_u32(0) != 11 || blob.compare(4, 11, "ssh-ed25519") != 0 ||
        read_u32(15) != 32)
        return false;
    normalized = "ssh-ed25519 " + b64;
    return true;
}

bool normalizeCapabilities(const std::string &raw, std::string &normalized,
                           std::string &error)
{
    static const std::set<std::string> allowed = {
        "tunnel", "mailbox", "mirror", "seed", "events"
    };
    std::set<std::string> caps;
    std::stringstream ss(raw);
    std::string item;
    while (std::getline(ss, item, ',')) {
        item = trim(item);
        if (item.empty())
            continue;
        if (!allowed.count(item)) {
            error = "unknown companion capability: " + item;
            return false;
        }
        caps.insert(item);
    }
    if (!caps.count("tunnel")) {
        error = "companion grant must include the 'tunnel' capability";
        return false;
    }
    normalized.clear();
    for (const std::string &c : caps) {
        if (!normalized.empty())
            normalized.push_back(',');
        normalized += c;
    }
    return true;
}

std::string canonicalGrant(const std::string &parent_pk,
                           const std::string &node_pk,
                           const std::string &capabilities,
                           long long issued_at,
                           long long expires_at,
                           const std::string &nonce,
                           const std::string &ssh_public_key)
{
    std::ostringstream out;
    out << "peeria-companion-grant-v1\n"
        << "parent_pk=" << parent_pk << "\n"
        << "node_pk=" << node_pk << "\n"
        << "capabilities=" << capabilities << "\n"
        << "issued_at=" << issued_at << "\n"
        << "expires_at=" << expires_at << "\n"
        << "nonce=" << nonce << "\n"
        << "ssh_public_key=" << ssh_public_key << "\n";
    return out.str();
}

bool probeTcp(const std::string &host, int port, int timeout_ms)
{
    struct sockaddr_in sa;
    std::memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(static_cast<uint16_t>(port));
    if (inet_pton(AF_INET, host.c_str(), &sa.sin_addr) != 1)
        return false;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        return false;
    int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int rc = connect(fd, reinterpret_cast<struct sockaddr *>(&sa), sizeof(sa));
    if (rc == 0) {
        close(fd);
        return true;
    }
    if (errno != EINPROGRESS) {
        close(fd);
        return false;
    }
    struct pollfd pfd;
    pfd.fd = fd;
    pfd.events = POLLOUT;
    pfd.revents = 0;
    do {
        rc = poll(&pfd, 1, timeout_ms);
    } while (rc < 0 && errno == EINTR);
    bool ok = false;
    if (rc > 0) {
        int err = 0;
        socklen_t len = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &len) == 0 && err == 0)
            ok = true;
    }
    close(fd);
    return ok;
}

std::string findHelperPath(const std::string &sshd_bin, const std::string &name)
{
    const std::string standard = "/usr/lib/openssh/" + name;
    if (access(standard.c_str(), X_OK) == 0)
        return standard;
    std::error_code ec;
    std::filesystem::path p = std::filesystem::absolute(sshd_bin, ec);
    if (!ec) {
        // Typical layout: <prefix>/usr/sbin/sshd + <prefix>/usr/lib/openssh/<name>
        std::filesystem::path prefix = p.parent_path().parent_path();
        std::filesystem::path candidate = prefix / "lib" / "openssh" / name;
        if (access(candidate.c_str(), X_OK) == 0)
            return candidate.string();
        candidate = p.parent_path() / name;
        if (access(candidate.c_str(), X_OK) == 0)
            return candidate.string();
    }
    return std::string();
}

std::string currentUserName()
{
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_name && pw->pw_name[0])
        return pw->pw_name;
    const char *env = std::getenv("USER");
    return (env && env[0]) ? env : "peeria";
}

void collectChildPids(pid_t pid, std::vector<pid_t> &out)
{
    std::string path = "/proc/" + std::to_string(static_cast<long long>(pid)) +
                       "/task/" + std::to_string(static_cast<long long>(pid)) +
                       "/children";
    std::ifstream f(path);
    long long child = 0;
    while (f >> child) {
        if (child <= 0 || child == pid)
            continue;
        out.push_back(static_cast<pid_t>(child));
        collectChildPids(static_cast<pid_t>(child), out);
    }
}

} // namespace

Companion::Companion(const ServerConfig &cfg, const std::string &node_pk_hex)
    : m_cfg(cfg), m_node_pk_hex(lower(node_pk_hex)), m_ssh_user(currentUserName())
{
    if (sodium_init() < 0)
        m_last_error = "libsodium initialization failed";
}

Companion::~Companion()
{
    stop();
}

std::string Companion::companionDir() const
{
    return m_cfg.data_dir + "/companion";
}

std::string Companion::hostKeyPath() const
{
    return companionDir() + "/host_ed25519_key";
}

std::string Companion::authorizedKeysPath() const
{
    return companionDir() + "/authorized_keys";
}

std::string Companion::sshdConfigPath() const
{
    return companionDir() + "/sshd_config";
}

std::string Companion::pairingPath() const
{
    return companionDir() + "/pairing.conf";
}

std::string Companion::sshdLogPath() const
{
    return companionDir() + "/sshd.log";
}

bool Companion::ensureHostKeyLocked(std::string &error)
{
    const std::string key = hostKeyPath();
    const std::string pub = key + ".pub";
    if (!fileExists(key) || !fileExists(pub)) {
        if (m_ssh_keygen_bin.empty()) {
            error = "ssh-keygen not found; install openssh-client";
            return false;
        }
        std::string out;
        int code = 0;
        bool ok = runCommand({m_ssh_keygen_bin, "-q", "-t", "ed25519",
                              "-N", "", "-C", "peeria-node-host", "-f", key},
                             out, code);
        if (!ok || !fileExists(key) || !fileExists(pub)) {
            error = "failed to generate companion SSH host key: " + trim(out);
            return false;
        }
    }
    chmod(key.c_str(), 0600);
    chmod(pub.c_str(), 0644);

    if (m_host_fingerprint.empty() && !m_ssh_keygen_bin.empty()) {
        std::string out;
        int code = 0;
        if (runCommand({m_ssh_keygen_bin, "-lf", pub}, out, code) && code == 0) {
            std::istringstream ss(out);
            std::string bits, fp;
            if (ss >> bits >> fp)
                m_host_fingerprint = fp;
        }
    }
    return true;
}

bool Companion::loadPairingLocked()
{
    m_parent_pk_hex.clear();
    m_ssh_public_keys.clear();
    m_capabilities = "tunnel";
    m_paired_at = 0;
    m_expires_at = 0;
    const std::string path = pairingPath();
    std::ifstream f(path);
    if (!f)
        return true;
    std::string line;
    std::vector<std::string> ssh_raws;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string key = trim(line.substr(0, eq));
        const std::string val = trim(line.substr(eq + 1));
        if (key == "parent_pk")
            m_parent_pk_hex = lower(val);
        else if (key == "ssh_public_key")
            ssh_raws.push_back(val);
        else if (key == "capabilities")
            m_capabilities = val;
        else if (key == "paired_at")
            m_paired_at = std::strtoll(val.c_str(), nullptr, 10);
        else if (key == "expires_at")
            m_expires_at = std::strtoll(val.c_str(), nullptr, 10);
    }
    if (m_parent_pk_hex.empty()) {
        return true;
    }
    if (!isHex64(m_parent_pk_hex)) {
        m_parent_pk_hex.clear();
        m_ssh_public_keys.clear();
        m_last_error = "invalid persisted companion pairing";
        return false;
    }
    for (const std::string &raw : ssh_raws) {
        std::string normalized;
        if (!normalizeSshPublicKey(raw, normalized))
            continue;
        if (std::find(m_ssh_public_keys.begin(), m_ssh_public_keys.end(), normalized) ==
            m_ssh_public_keys.end())
            m_ssh_public_keys.push_back(normalized);
    }
    if (m_ssh_public_keys.empty()) {
        m_parent_pk_hex.clear();
        m_last_error = "invalid persisted companion pairing";
        return false;
    }
    std::string caps;
    std::string caps_err;
    if (normalizeCapabilities(m_capabilities, caps, caps_err))
        m_capabilities = caps;
    else
        m_capabilities = "tunnel";

    if (m_expires_at > 0 && m_expires_at < nowUnix()) {
        m_parent_pk_hex.clear();
        m_ssh_public_keys.clear();
        m_capabilities = "tunnel";
        m_paired_at = 0;
        m_expires_at = 0;
        m_last_error = "companion pairing grant expired";
    }
    return true;
}

bool Companion::savePairingLocked(std::string &error) const
{
    const std::string path = pairingPath();
    if (m_parent_pk_hex.empty()) {
        unlink(path.c_str());
        return true;
    }
    std::ostringstream out;
    out << "version=1\n"
        << "parent_pk=" << m_parent_pk_hex << "\n";
    for (const std::string &key : m_ssh_public_keys)
        out << "ssh_public_key=" << key << "\n";
    out << "capabilities=" << m_capabilities << "\n"
        << "paired_at=" << m_paired_at << "\n"
        << "expires_at=" << m_expires_at << "\n";
    return writeFileAtomic(path, out.str(), 0600, error);
}

bool Companion::writeAuthorizedKeysLocked(std::string &error) const
{
    std::string content;
    if (!m_parent_pk_hex.empty()) {
        const std::string opts =
            "restrict,port-forwarding,permitlisten=\"0.0.0.0:" +
            std::to_string(m_cfg.tunnel_port) +
            "\",permitopen=\"127.0.0.1:" +
            std::to_string(m_cfg.http_port) + "\" ";
        for (const std::string &key : m_ssh_public_keys) {
            content += opts + key + " peeria-parent\n";
        }
    }
    return writeFileAtomic(authorizedKeysPath(), content, 0600, error);
}

bool Companion::writeSshdConfigLocked(std::string &error) const
{
    std::ostringstream out;
    out << "Port " << m_cfg.ssh_port << "\n"
        << "ListenAddress " << m_cfg.ssh_bind << "\n"
        << "HostKey " << hostKeyPath() << "\n"
        << "PidFile " << companionDir() << "/sshd.pid\n"
        << "AuthorizedKeysFile " << authorizedKeysPath() << "\n"
        << "PubkeyAuthentication yes\n"
        << "PasswordAuthentication no\n"
        << "KbdInteractiveAuthentication no\n"
        << "PermitEmptyPasswords no\n"
        << "PermitRootLogin no\n"
        << "UsePAM no\n"
        << "UseDNS no\n"
        << "StrictModes no\n"
        << "PrintMotd no\n"
        << "PermitTTY no\n"
        << "AllowAgentForwarding no\n"
        << "X11Forwarding no\n"
        << "AllowStreamLocalForwarding no\n"
        << "AllowTcpForwarding yes\n"
        << "GatewayPorts clientspecified\n"
        << "ForceCommand /bin/false\n"
        << "ClientAliveInterval "
        << std::max(5, m_cfg.ssh_idle_timeout / 3) << "\n"
        << "ClientAliveCountMax 3\n"
        << "LoginGraceTime 20\n"
        << "MaxStartups 10:30:60\n"
        << "MaxSessions " << m_cfg.ssh_max_sessions << "\n"
        << "LogLevel VERBOSE\n";
    if (!m_sshd_session_path.empty() &&
        m_sshd_session_path != "/usr/lib/openssh/sshd-session")
        out << "SshdSessionPath " << m_sshd_session_path << "\n";
    if (!m_sshd_auth_path.empty() &&
        m_sshd_auth_path != "/usr/lib/openssh/sshd-auth")
        out << "SshdAuthPath " << m_sshd_auth_path << "\n";
    return writeFileAtomic(sshdConfigPath(), out.str(), 0600, error);
}

bool Companion::sshdAliveLocked()
{
    if (m_sshd_pid <= 0)
        return false;
    int status = 0;
    pid_t r = waitpid(m_sshd_pid, &status, WNOHANG);
    if (r == 0)
        return true;
    if (r == m_sshd_pid) {
        m_last_error = "sshd exited unexpectedly";
    } else if (r < 0 && errno == ECHILD) {
        m_last_error = "sshd process disappeared";
    }
    m_sshd_pid = -1;
    return false;
}

bool Companion::startSshdLocked(std::string &error)
{
    if (sshdAliveLocked())
        return true;
    if (m_sshd_bin.empty()) {
        error = "sshd binary not found; install openssh-server or pass --sshd-bin";
        return false;
    }
    if (!fileExists(sshdConfigPath())) {
        error = "sshd configuration missing";
        return false;
    }
    unlink(sshdLogPath().c_str());
    pid_t pid = fork();
    if (pid < 0) {
        error = std::string("fork failed: ") + std::strerror(errno);
        return false;
    }
    if (pid == 0) {
        setsid();
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > STDERR_FILENO)
                close(devnull);
        }
        int logfd = open(sshdLogPath().c_str(), O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (logfd >= 0) {
            dup2(logfd, STDOUT_FILENO);
            dup2(logfd, STDERR_FILENO);
            if (logfd > STDERR_FILENO)
                close(logfd);
        }
        execl(m_sshd_bin.c_str(), m_sshd_bin.c_str(), "-D", "-e", "-f",
              sshdConfigPath().c_str(), static_cast<char *>(nullptr));
        _exit(127);
    }
    m_sshd_pid = pid;

    std::string probe_host = m_cfg.ssh_bind;
    if (probe_host == "0.0.0.0" || probe_host.empty() || probe_host == "::")
        probe_host = "127.0.0.1";

    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(3500);
    bool listening = false;
    while (std::chrono::steady_clock::now() < deadline) {
        int status = 0;
        pid_t r = waitpid(m_sshd_pid, &status, WNOHANG);
        if (r == m_sshd_pid) {
            m_sshd_pid = -1;
            error = "sshd exited during startup: " + trim(readFileTail(sshdLogPath()));
            m_last_error = error;
            return false;
        }
        if (probeTcp(probe_host, m_cfg.ssh_port, 100)) {
            listening = true;
            break;
        }
        usleep(50 * 1000);
    }
    if (!listening) {
        error = "sshd did not listen on " + probe_host + ":" +
                std::to_string(m_cfg.ssh_port) + ": " +
                trim(readFileTail(sshdLogPath()));
        m_last_error = error;
        stopSshdLocked();
        return false;
    }
    m_last_error.clear();
    return true;
}

void Companion::stopSshdLocked()
{
    if (m_sshd_pid <= 0) {
        m_sshd_pid = -1;
        return;
    }
    pid_t pid = m_sshd_pid;
    /* OpenSSH sessions may detach into their own session/process group.
       Collect the whole descendant tree before terminating so unpairing
       revokes active parent tunnels immediately. */
    std::vector<pid_t> descendants;
    collectChildPids(pid, descendants);
    for (pid_t child : descendants)
        kill(child, SIGTERM);
    kill(-pid, SIGTERM);
    kill(pid, SIGTERM);
    for (int i = 0; i < 50; ++i) {
        int status = 0;
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid || (r < 0 && errno == ECHILD))
            break;
        usleep(100 * 1000);
    }
    int status = 0;
    bool still_running = (waitpid(pid, &status, WNOHANG) == 0);
    for (pid_t child : descendants)
        kill(child, SIGKILL);
    kill(-pid, SIGKILL);
    if (still_running) {
        kill(pid, SIGKILL);
        waitpid(pid, &status, 0);
    }
    m_sshd_pid = -1;
}

bool Companion::restartSshdLocked(std::string &error)
{
    stopSshdLocked();
    return startSshdLocked(error);
}

bool Companion::start(std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cfg.companion_enabled)
        return true;

    std::error_code ec;
    std::filesystem::create_directories(companionDir(), ec);
    if (ec) {
        error = "cannot create companion directory: " + ec.message();
        return false;
    }
    chmod(companionDir().c_str(), 0700);

    m_sshd_bin = findExecutable(m_cfg.sshd_bin, {
        "/usr/sbin/sshd", "/usr/local/sbin/sshd", "/sbin/sshd"
    });
    if (m_sshd_bin.empty()) {
        error = "companion mode requires OpenSSH server (sshd); install openssh-server or pass --sshd-bin";
        return false;
    }
    m_ssh_keygen_bin = findExecutable("", {
        "/usr/bin/ssh-keygen", "/bin/ssh-keygen", "/usr/local/bin/ssh-keygen"
    });
    if (m_ssh_keygen_bin.empty()) {
        error = "companion mode requires ssh-keygen; install openssh-client";
        return false;
    }

    m_sshd_session_path = findHelperPath(m_sshd_bin, "sshd-session");
    m_sshd_auth_path = findHelperPath(m_sshd_bin, "sshd-auth");

    if (!ensureHostKeyLocked(error))
        return false;
    loadPairingLocked();
    if (!writeSshdConfigLocked(error))
        return false;
    if (!writeAuthorizedKeysLocked(error))
        return false;
    if (!startSshdLocked(error))
        return false;

    m_last_error.clear();
    m_started = true;
    P2PP_INFO("companion gateway started: ssh %s:%d, tunnel port %d",
              m_cfg.public_host.c_str(), m_cfg.ssh_port, m_cfg.tunnel_port);
    return true;
}

void Companion::stop()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cfg.companion_enabled)
        return;
    stopSshdLocked();
    m_started = false;
}

std::string Companion::sshTunnelCommandLocked() const
{
    std::ostringstream out;
    out << "ssh -N -T -o ExitOnForwardFailure=yes -o ServerAliveInterval=15 "
        << "-o ServerAliveCountMax=3 -o IdentitiesOnly=yes -i <PRIVATE_KEY> "
        << "-p " << m_cfg.ssh_port
        << " -R 0.0.0.0:" << m_cfg.tunnel_port
        << ":127.0.0.1:<LOCAL_P2P_PORT> "
        << m_ssh_user << "@" << m_cfg.public_host;
    return out.str();
}

std::string Companion::statusJson() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    Companion *self = const_cast<Companion *>(this);
    bool running = self->sshdAliveLocked();
    bool paired = !m_parent_pk_hex.empty();
    bool expired = paired && m_expires_at > 0 && m_expires_at < nowUnix();

    std::ostringstream out;
    out << "{\"enabled\":" << (m_cfg.companion_enabled ? "true" : "false")
        << ",\"paired\":" << (paired ? "true" : "false")
        << ",\"expired\":" << (expired ? "true" : "false")
        << ",\"parent_pk\":" << quote(m_parent_pk_hex)
        << ",\"capabilities\":[";
    std::stringstream caps(m_capabilities);
    std::string c;
    bool first_cap = true;
    while (paired && std::getline(caps, c, ',')) {
        if (c.empty()) continue;
        if (!first_cap) out << ",";
        first_cap = false;
        out << quote(c);
    }
    out << "]"
        << ",\"paired_at\":" << m_paired_at
        << ",\"expires_at\":" << m_expires_at
        << ",\"devices\":[";
    bool first_dev = true;
    for (const std::string &key : m_ssh_public_keys) {
        if (!first_dev) out << ",";
        first_dev = false;
        out << "{\"fingerprint\":" << quote(sshKeyFingerprint(key))
            << ",\"label\":\"peeria-parent\"}";
    }
    out << "]"
        << ",\"limits\":{\"max_sessions\":" << m_cfg.ssh_max_sessions
        << ",\"idle_timeout_seconds\":" << m_cfg.ssh_idle_timeout
        << "}"
        << ",\"ssh\":{\"bind\":" << quote(m_cfg.ssh_bind)
        << ",\"port\":" << m_cfg.ssh_port
        << ",\"host\":" << quote(m_cfg.public_host)
        << ",\"user\":" << quote(m_ssh_user)
        << ",\"host_key_fingerprint\":" << quote(m_host_fingerprint)
        << ",\"running\":" << (running ? "true" : "false")
        << ",\"pid\":" << (running ? static_cast<long long>(m_sshd_pid) : 0)
        << ",\"last_error\":" << quote(m_last_error)
        << "}"
        << ",\"tunnel\":{\"host\":" << quote(m_cfg.public_host)
        << ",\"port\":" << m_cfg.tunnel_port
        << ",\"permitlisten\":" << quote("0.0.0.0:" + std::to_string(m_cfg.tunnel_port))
        << "}"
        << ",\"control\":{\"protocol\":\"signed-v1\",\"path_prefix\":\"/api/companion/control/\""
        << ",\"permitopen\":" << quote("127.0.0.1:" + std::to_string(m_cfg.http_port))
        << ",\"target_host\":\"127.0.0.1\",\"target_port\":" << m_cfg.http_port
        << "}"
        << ",\"ssh_tunnel_command\":" << quote(sshTunnelCommandLocked())
        << "}";
    return out.str();
}

bool Companion::pairStart(std::string &response_json, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled (start p2ppd with --companion)";
        return false;
    }
    if (!sshdAliveLocked()) {
        if (!startSshdLocked(error))
            return false;
    }
    uint8_t nonce_bytes[16];
    randombytes_buf(nonce_bytes, sizeof(nonce_bytes));
    m_pending_nonce = hexEncode(nonce_bytes, sizeof(nonce_bytes));
    m_pending_expires_at = nowUnix() + 600;

    std::ostringstream out;
    out << "{\"ok\":true,\"pairing\":{"
        << "\"version\":1"
        << ",\"node_pk\":" << quote(m_node_pk_hex)
        << ",\"nonce\":" << quote(m_pending_nonce)
        << ",\"issued_at\":" << nowUnix()
        << ",\"nonce_expires_at\":" << m_pending_expires_at
        << ",\"capabilities\":[\"mailbox\",\"mirror\",\"tunnel\"]"
        << ",\"canonical_format\":\"peeria-companion-grant-v1\""
        << ",\"canonical_fields\":[\"parent_pk\",\"node_pk\",\"capabilities\","
           "\"issued_at\",\"expires_at\",\"nonce\",\"ssh_public_key\"]"
        << ",\"ssh\":{\"host\":" << quote(m_cfg.public_host)
        << ",\"port\":" << m_cfg.ssh_port
        << ",\"user\":" << quote(m_ssh_user)
        << ",\"host_key_fingerprint\":" << quote(m_host_fingerprint)
        << "}"
        << ",\"tunnel\":{\"host\":" << quote(m_cfg.public_host)
        << ",\"port\":" << m_cfg.tunnel_port
        << ",\"permitlisten\":" << quote("0.0.0.0:" + std::to_string(m_cfg.tunnel_port))
        << "}"
        << ",\"control\":{\"protocol\":\"signed-v1\",\"path_prefix\":\"/api/companion/control/\""
        << ",\"permitopen\":" << quote("127.0.0.1:" + std::to_string(m_cfg.http_port))
        << ",\"target_host\":\"127.0.0.1\",\"target_port\":" << m_cfg.http_port
        << "}}}";
    response_json = out.str();
    return true;
}

bool Companion::completePairing(const peeria::json::Value &body, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled (start p2ppd with --companion)";
        return false;
    }

    const std::string parent_pk = lower(trim(body.getString("parent_pk", "")));
    const std::string node_pk = lower(trim(body.getString("node_pk", "")));
    const std::string nonce = lower(trim(body.getString("nonce", "")));
    const std::string caps_raw = body.getString("capabilities", "tunnel");
    const std::string ssh_raw = body.getString("ssh_public_key",
                                               body.getString("ssh_key", ""));
    const std::string sig_hex = lower(trim(body.getString("signature",
                                                          body.getString("sig", ""))));
    const long long issued_at = body.getInt("issued_at", 0);
    const long long expires_at = body.getInt("expires_at", 0);

    if (!isHex64(parent_pk)) {
        error = "parent_pk must be 64 lowercase hexadecimal characters";
        return false;
    }
    if (node_pk != m_node_pk_hex) {
        error = "node_pk does not match this node";
        return false;
    }
    if (m_pending_nonce.empty() || nonce != m_pending_nonce) {
        error = "pairing nonce is missing, invalid, or already used";
        return false;
    }
    const long long now = nowUnix();
    if (now > m_pending_expires_at) {
        m_pending_nonce.clear();
        error = "pairing nonce expired; start pairing again";
        return false;
    }
    if (issued_at <= 0 || issued_at > now + 300) {
        error = "invalid issued_at timestamp";
        return false;
    }
    if (expires_at <= now) {
        error = "grant expires_at must be in the future";
        return false;
    }
    if (expires_at > now + 366LL * 86400) {
        error = "grant expires_at is too far in the future";
        return false;
    }

    std::string caps;
    if (!normalizeCapabilities(caps_raw, caps, error))
        return false;
    std::string ssh_key;
    if (!normalizeSshPublicKey(ssh_raw, ssh_key)) {
        error = "ssh_public_key must be a single valid ssh-ed25519 public key line";
        return false;
    }
    uint8_t sig[64];
    if (!parseHexBytes(sig_hex, sig, sizeof(sig))) {
        error = "signature must be 128 hexadecimal characters (64-byte Ed25519)";
        return false;
    }
    if (!m_parent_pk_hex.empty() && m_parent_pk_hex != parent_pk) {
        error = "node is already paired with another parent; unpair first";
        return false;
    }

    const std::string canonical = canonicalGrant(parent_pk, node_pk, caps,
                                                 issued_at, expires_at,
                                                 nonce, ssh_key);
    uint8_t parent_pk_bin[32];
    parseHexBytes(parent_pk, parent_pk_bin, sizeof(parent_pk_bin));
    if (crypto_sign_verify_detached(sig,
                                    reinterpret_cast<const unsigned char *>(canonical.data()),
                                    canonical.size(), parent_pk_bin) != 0) {
        error = "invalid parent Ed25519 signature over companion grant";
        return false;
    }

    if (m_parent_pk_hex.empty())
        m_ssh_public_keys.clear();
    m_parent_pk_hex = parent_pk;
    if (std::find(m_ssh_public_keys.begin(), m_ssh_public_keys.end(), ssh_key) ==
        m_ssh_public_keys.end()) {
        if (m_ssh_public_keys.size() >= 16) {
            error = "maximum number of companion device keys reached (16)";
            return false;
        }
        m_ssh_public_keys.push_back(ssh_key);
    }
    m_capabilities = caps;
    m_paired_at = issued_at;
    m_expires_at = expires_at;
    m_pending_nonce.clear();
    m_pending_expires_at = 0;

    if (!savePairingLocked(error))
        return false;
    if (!writeAuthorizedKeysLocked(error))
        return false;
    if (!sshdAliveLocked()) {
        if (!startSshdLocked(error))
            return false;
    }
    m_last_error.clear();
    P2PP_INFO("companion paired with parent %s (%zu device key(s))",
              parent_pk.substr(0, 8).c_str(), m_ssh_public_keys.size());
    return true;
}

bool Companion::revokeDeviceKey(const std::string &key_or_fingerprint,
                                bool &removed, std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    removed = false;
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled";
        return false;
    }
    const std::string selector = trim(key_or_fingerprint);
    const std::string selector_lower = lower(selector);
    auto it = m_ssh_public_keys.end();
    if (isHex64(selector_lower)) {
        for (auto candidate = m_ssh_public_keys.begin();
             candidate != m_ssh_public_keys.end(); ++candidate) {
            if (sshKeyFingerprint(*candidate) == selector_lower) {
                it = candidate;
                break;
            }
        }
    } else {
        std::string normalized;
        if (!normalizeSshPublicKey(selector, normalized)) {
            error = "provide a valid ssh-ed25519 public key line or 64-hex SHA-256 fingerprint";
            return false;
        }
        it = std::find(m_ssh_public_keys.begin(), m_ssh_public_keys.end(), normalized);
    }
    if (it == m_ssh_public_keys.end()) {
        error = "device key not found";
        return false;
    }
    if (m_ssh_public_keys.size() <= 1) {
        error = "cannot revoke the last device key; unpair to revoke all access";
        return false;
    }
    m_ssh_public_keys.erase(it);
    removed = true;
    if (!savePairingLocked(error))
        return false;
    if (!writeAuthorizedKeysLocked(error))
        return false;
    if (sshdAliveLocked() || m_started) {
        if (!restartSshdLocked(error))
            return false;
    }
    P2PP_INFO("companion device key revoked (%zu remaining)",
              m_ssh_public_keys.size());
    return true;
}

std::string Companion::parentPkHex() const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_parent_pk_hex.empty())
        return std::string();
    if (m_expires_at > 0 && m_expires_at < nowUnix())
        return std::string();
    return m_parent_pk_hex;
}

bool Companion::isPaired() const
{
    return !parentPkHex().empty();
}

bool Companion::hasCapability(const std::string &capability) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_parent_pk_hex.empty())
        return false;
    if (m_expires_at > 0 && m_expires_at < nowUnix())
        return false;
    std::stringstream ss(m_capabilities);
    std::string item;
    while (std::getline(ss, item, ',')) {
        if (trim(item) == capability)
            return true;
    }
    return false;
}

bool Companion::verifyControlRequest(const std::string &method,
                                     const std::string &path,
                                     const std::string &timestamp,
                                     const std::string &nonce,
                                     const std::string &signature_hex,
                                     const std::string &body,
                                     const std::string &device_cert_token,
                                     const std::string &root_chain_csv,
                                     std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled";
        return false;
    }
    if (m_parent_pk_hex.empty()) {
        error = "companion node is not paired with a parent";
        return false;
    }
    if (m_expires_at > 0 && m_expires_at < nowUnix()) {
        error = "parent pairing grant expired";
        return false;
    }
    bool has_mailbox = false;
    {
        std::stringstream ss(m_capabilities);
        std::string item;
        while (std::getline(ss, item, ',')) {
            if (trim(item) == "mailbox")
                has_mailbox = true;
        }
    }
    if (!has_mailbox) {
        error = "paired parent grant does not include the mailbox capability";
        return false;
    }

    char *end = nullptr;
    const long long ts = std::strtoll(timestamp.c_str(), &end, 10);
    if (timestamp.empty() || !end || *end != '\0') {
        error = "invalid X-Peeria-Timestamp header";
        return false;
    }
    const long long now = nowUnix();
    if (ts < now - 300 || ts > now + 300) {
        error = "control request timestamp outside allowed window";
        return false;
    }
    if (nonce.size() < 16 || nonce.size() > 128) {
        error = "invalid X-Peeria-Nonce header";
        return false;
    }
    for (unsigned char c : nonce) {
        if (!std::isxdigit(c)) {
            error = "X-Peeria-Nonce must be hexadecimal";
            return false;
        }
    }
    for (auto it = m_control_nonces.begin(); it != m_control_nonces.end();) {
        if (it->second < now - 600)
            it = m_control_nonces.erase(it);
        else
            ++it;
    }
    if (m_control_nonces.count(nonce)) {
        error = "replayed control request nonce";
        return false;
    }
    std::string sig_hex = lower(trim(signature_hex));
    uint8_t sig[64];
    if (!parseHexBytes(sig_hex, sig, sizeof(sig))) {
        error = "invalid X-Peeria-Signature header";
        return false;
    }

    if (sodium_init() < 0) {
        error = "libsodium initialization failed";
        return false;
    }
    uint8_t body_hash[crypto_hash_sha256_BYTES];
    crypto_hash_sha256(body_hash,
                       reinterpret_cast<const unsigned char *>(body.data()),
                       body.size());
    const std::string body_hash_hex = hexEncode(body_hash, sizeof(body_hash));
    uint8_t parent_pk_bin[32];
    parseHexBytes(m_parent_pk_hex, parent_pk_bin, sizeof(parent_pk_bin));
    if (!device_cert_token.empty()) {
        p2pp_device_cert_t cert;
        const char *reason = nullptr;
        if (p2pp_device_cert_from_token(device_cert_token.c_str(), &cert) != 0 ||
            !p2pp_device_cert_verify(&cert, static_cast<uint64_t>(now),
                                     P2PP_CLOCK_SKEW_SECONDS, &reason)) {
            error = reason ? reason : "invalid device certificate";
            return false;
        }
        if (!p2pp_device_cert_has_capability(&cert, "control")) {
            error = "device certificate lacks the control capability";
            return false;
        }
        const std::string chain_csv = trim(root_chain_csv);
        if (chain_csv.empty()) {
            if (memcmp(cert.root_pk, parent_pk_bin, 32) != 0) {
                error = "device certificate is not bound to the paired parent (missing root chain)";
                return false;
            }
        } else {
            std::vector<const char *> ptrs;
            std::vector<std::string> token_storage;
            size_t pos = 0;
            while (pos <= chain_csv.size() && token_storage.size() < P2PP_MAX_ROOT_CHAIN) {
                size_t comma = chain_csv.find(',', pos);
                std::string token = comma == std::string::npos
                                        ? chain_csv.substr(pos)
                                        : chain_csv.substr(pos, comma - pos);
                if (!token.empty()) token_storage.push_back(token);
                if (comma == std::string::npos) break;
                pos = comma + 1;
            }
            for (const std::string &tok : token_storage)
                ptrs.push_back(tok.c_str());
            if (ptrs.empty()) {
                error = "invalid root chain header";
                return false;
            }
            p2pp_root_chain_t chain;
            if (p2pp_root_chain_from_tokens(parent_pk_bin, 0, ptrs.data(),
                                            ptrs.size(),
                                            static_cast<uint64_t>(now),
                                            P2PP_CLOCK_SKEW_SECONDS, &chain,
                                            &reason) != 0) {
                error = reason ? reason : "invalid control request root chain";
                return false;
            }
            uint8_t cur_pk[32];
            char cur_alg[16];
            if (p2pp_root_chain_current(&chain, static_cast<uint64_t>(now),
                                        P2PP_CLOCK_SKEW_SECONDS, cur_pk,
                                        cur_alg, nullptr, &reason) != 0 ||
                memcmp(cur_pk, cert.root_pk, 32) != 0 ||
                strcmp(cur_alg, cert.root_alg) != 0) {
                error = reason ? reason
                               : "root chain does not authorize device certificate";
                return false;
            }
        }
        std::ostringstream canonical;
        canonical << "peeria-companion-control-v2\n"
                  << "method=" << method << "\n"
                  << "path=" << path << "\n"
                  << "timestamp=" << ts << "\n"
                  << "nonce=" << nonce << "\n"
                  << "body_sha256=" << body_hash_hex << "\n"
                  << "device_cert=" << trim(device_cert_token) << "\n"
                  << "root_chain=" << chain_csv << "\n";
        const std::string msg = canonical.str();
        if (crypto_sign_verify_detached(
                sig, reinterpret_cast<const unsigned char *>(msg.data()),
                msg.size(), cert.device_pk) != 0) {
            error = "invalid device control request signature";
            return false;
        }
    } else {
        std::ostringstream canonical;
        canonical << "peeria-companion-control-v1\n"
                  << "method=" << method << "\n"
                  << "path=" << path << "\n"
                  << "timestamp=" << ts << "\n"
                  << "nonce=" << nonce << "\n"
                  << "body_sha256=" << body_hash_hex << "\n";
        const std::string msg = canonical.str();
        if (crypto_sign_verify_detached(
                sig, reinterpret_cast<const unsigned char *>(msg.data()),
                msg.size(), parent_pk_bin) != 0) {
            error = "invalid control request signature";
            return false;
        }
    }
    /* Bound the replay cache even for an authenticated parent that sends many
       unique requests inside the 10-minute window (evict oldest first). */
    constexpr size_t kMaxControlNonces = 4096;
    while (m_control_nonces.size() >= kMaxControlNonces) {
        auto oldest = m_control_nonces.begin();
        for (auto it = m_control_nonces.begin(); it != m_control_nonces.end(); ++it) {
            if (it->second < oldest->second)
                oldest = it;
        }
        m_control_nonces.erase(oldest);
    }
    m_control_nonces[nonce] = now;
    return true;
}

bool Companion::unpair(std::string &error)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (!m_cfg.companion_enabled) {
        error = "companion mode is not enabled";
        return false;
    }
    m_parent_pk_hex.clear();
    m_ssh_public_keys.clear();
    m_capabilities = "tunnel";
    m_paired_at = 0;
    m_expires_at = 0;
    m_pending_nonce.clear();
    m_pending_expires_at = 0;
    m_control_nonces.clear();
    unlink(pairingPath().c_str());
    std::string write_error;
    if (!writeAuthorizedKeysLocked(write_error))
        m_last_error = write_error;
    /* Restart sshd so existing parent sessions are terminated immediately. */
    if (sshdAliveLocked() || m_started) {
        if (!restartSshdLocked(write_error) && m_last_error.empty())
            m_last_error = write_error;
    }
    P2PP_INFO("companion unpair complete");
    return true;
}
