// collectors/ports.cpp — which process is bound to which port.
//
// Two-phase join, the same trick `ss -p` / `lsof -i` use:
//   1. /proc/net/{tcp,tcp6,udp,udp6} lists sockets: local port (hex) +
//      the socket's INODE. We keep listeners (TCP state 0A = LISTEN) and
//      all bound UDP sockets.
//   2. /proc/<pid>/fd/* are symlinks; open sockets read "socket:[inode]".
//      Matching inodes joins port → pid.
//
// Phase 2 requires walking every process's fd table, which is only
// readable for your own processes without root — same limitation ss has.
//
// That walk is a readlink for every descriptor of every process: the dearest
// thing rb did, and it did it every 1.5 s. But who holds a socket changes in
// few ways, and each can be seen without it:
//   • a socket nobody was known to hold: someone opened it. They are looked
//     for among those who hold sockets already, then the new processes, then
//     the rest, and no further than where the last one turns up.
//   • a new process: it has what its parent had when it forked. Only a child
//     of a holder is looked through.
//   • a process that ended, or a socket that closed: forgotten, no looking.
// What that misses (a descriptor passed over a socket, one of two holders
// closing theirs) is put right by looking through a few processes more at
// every scan, in turn, which gets around to everyone in a minute and a half.
// And only LISTENING sockets are followed like this all the time; the open
// connections, which come and go by the second in a browser, only while their
// table is on screen (Sampler::set_want_connections).

#include "../../sampler.hpp"
#include "procfs.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <dirent.h>
#include <cstring>
#include <string>
#include <string_view>
#include <tuple>
#include <atomic>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <unistd.h>
#include <utility>
#include <vector>
#include <unordered_map>
#include <unordered_set>

namespace rockbottom {

namespace {

// TCP state hex code (/proc/net/tcp `st` column) → the familiar name.
const char* tcp_state_name(const std::string& st) {
    static const struct { const char* code; const char* name; } kMap[] = {
        {"01","ESTABLISHED"},{"02","SYN_SENT"},{"03","SYN_RECV"},
        {"04","FIN_WAIT1"},{"05","FIN_WAIT2"},{"06","TIME_WAIT"},
        {"07","CLOSE"},{"08","CLOSE_WAIT"},{"09","LAST_ACK"},
        {"0A","LISTEN"},{"0B","CLOSING"},
    };
    for (auto& m : kMap) if (st == m.code) return m.name;
    return "?";
}

// Decode a /proc/net hex endpoint "0100007F:1F90" (or a v6 32-hex-digit addr)
// into "ip:port". Little-endian byte order for the v4 address, as the kernel
// writes it. A zero address renders as "*".
std::string decode_endpoint(const std::string& hex, bool v6) {
    auto colon = hex.rfind(':');
    if (colon == std::string::npos) return "*";
    std::string a = hex.substr(0, colon);
    unsigned port = static_cast<unsigned>(std::strtoul(hex.substr(colon + 1).c_str(), nullptr, 16));
    std::string host;
    if (!v6 && a.size() == 8) {
        unsigned long v = std::strtoul(a.c_str(), nullptr, 16);
        unsigned b0 = v & 0xff, b1 = (v >> 8) & 0xff, b2 = (v >> 16) & 0xff, b3 = (v >> 24) & 0xff;
        if (v == 0) host = "*";
        else { char t[24]; std::snprintf(t, sizeof t, "%u.%u.%u.%u", b0, b1, b2, b3); host = t; }
    } else {
        bool allzero = a.find_first_not_of('0') == std::string::npos;
        host = allzero ? "*" : "[v6]";   // full v6 pretty-print is overkill for the table
    }
    return host + ":" + std::to_string(port);
}

// One socket row parsed from /proc/net/{tcp,udp}[6].
struct SockRow {
    std::uint16_t lport = 0;
    std::string   proto, laddr, raddr, state;
    bool          listener = false;
    bool          ours = true;    // made by this user (or we are root): its holder can be found
};

// Parse a /proc/net table into inode → SockRow. `is_tcp` selects state parsing
// (UDP has no meaningful state); `proto` labels the rows. The columns:
//   sl  local  remote  st  tx:rx  tr:when  retrnsmt  uid  timeout  inode ...
void parse_net_table(const char* path, bool is_tcp, bool v6, const char* proto, unsigned me,
                     std::string& text, std::unordered_map<std::uint64_t, SockRow>& out) {
    if (!sys::slurp_into(path, text)) return;
    std::size_t at = text.find('\n');   // header
    while (at != std::string::npos && at + 1 < text.size()) {
        const std::size_t end = std::min(text.find('\n', at + 1), text.size());
        std::string_view line(text.data() + at + 1, end - at - 1);
        at = end;
        std::array<std::string_view, 10> col{};
        std::size_t n = 0;
        for (std::size_t i = 0; i < line.size() && n < col.size();) {
            while (i < line.size() && line[i] == ' ') ++i;
            const std::size_t from = i;
            while (i < line.size() && line[i] != ' ') ++i;
            if (i > from) col[n++] = line.substr(from, i - from);
        }
        if (n < col.size()) continue;
        const std::string local(col[1]), rem(col[2]), st(col[3]);
        const std::uint64_t inode = std::strtoull(std::string(col[9]).c_str(), nullptr, 10);
        if (!inode) continue;

        auto colon = local.rfind(':');
        if (colon == std::string::npos) continue;
        auto port = static_cast<std::uint16_t>(
            std::strtoul(local.substr(colon + 1).c_str(), nullptr, 16));
        if (!port) continue;

        // A UDP socket with a peer is a conversation, as a TCP one is, and
        // not a port someone can be reached on.
        const bool peer = rem.find_first_not_of("0:") != std::string::npos;
        SockRow r;
        r.lport = port;
        r.proto = proto;
        r.laddr = decode_endpoint(local, v6);
        r.raddr = is_tcp || peer ? decode_endpoint(rem, v6) : "*";
        r.state = is_tcp ? tcp_state_name(st) : "";
        r.listener = is_tcp ? (st == "0A") : !peer;
        r.ours = me == 0 || std::strtoul(std::string(col[7]).c_str(), nullptr, 10) == me;
        out.emplace(inode, std::move(r));
    }
}

constexpr std::size_t kRounds = 60;   // scans in which everyone is looked through once, a few at a time

// ── the kernel's own socket lists (sock_diag) ───────────────────────────────
//
// /proc/net/tcp is printed by walking the table of ALL connections, which the
// kernel sizes by the machine's memory: a quarter of a million buckets on a
// 32 GB desktop, gone through (twice, with tcp6) to find the two dozen sockets
// there are. That is milliseconds, every scan, to learn who LISTENS, which is
// in a small table of its own. Asked over netlink with a state to match, the
// kernel reads only that one. It is what `ss` does.
//
// The few structures are spelled out here, as the kernel's ABI has them, so
// that building needs no kernel headers.
namespace diag {

struct Header { std::uint32_t len; std::uint16_t type, flags; std::uint32_t seq, pid; };          // nlmsghdr
struct SockId { std::uint16_t sport, dport; std::uint32_t src[4], dst[4], iface, cookie[2]; };    // inet_diag_sockid
struct Request { std::uint8_t family, protocol, ext, pad; std::uint32_t states; SockId id; };     // inet_diag_req_v2
struct Message {                                                                                 // inet_diag_msg
    std::uint8_t family, state, timer, retrans;
    SockId id;
    std::uint32_t expires, rqueue, wqueue, uid, inode;
};
struct Address { unsigned short family, pad; std::uint32_t pid, groups; };                        // sockaddr_nl

constexpr int kNetlink = 16 /* AF_NETLINK */, kSockDiag = 4 /* NETLINK_SOCK_DIAG */;
constexpr std::uint16_t kByFamily = 20, kDone = 3, kError = 2, kDump = 0x1 | 0x100 | 0x200;       // REQUEST | ROOT | MATCH
constexpr std::uint8_t kTcp = 6, kUdp = 17;
constexpr int kEstablished = 1, kClosed = 7, kListen = 10;

const char* state_name(int st) {
    static constexpr const char* kNames[] = {"?", "ESTABLISHED", "SYN_SENT", "SYN_RECV", "FIN_WAIT1", "FIN_WAIT2",
                                             "TIME_WAIT", "CLOSE", "CLOSE_WAIT", "LAST_ACK", "LISTEN", "CLOSING"};
    return st >= 1 && st <= 11 ? kNames[st] : "?";
}

// "ip:port" as decode_endpoint gives it: "*" for no address, v6 not spelled out.
std::string endpoint(bool v6, const std::uint32_t addr[4], std::uint16_t port_be) {
    const unsigned port = static_cast<unsigned>((port_be & 0xff) << 8 | port_be >> 8);
    std::string host = "*";
    if (v6) {
        if (addr[0] | addr[1] | addr[2] | addr[3]) host = "[v6]";
    } else if (addr[0]) {
        const auto* b = reinterpret_cast<const unsigned char*>(addr);
        char t[24];
        std::snprintf(t, sizeof t, "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
        host = t;
    }
    return host + ":" + std::to_string(port);
}

// The sockets of one family and protocol that are in one of `states`, into
// `out`. False if the kernel can't be asked this way (no such module, a
// sandbox): then nothing was added, and /proc is read instead.
bool list(int fd, bool v6, bool tcp, std::uint32_t states, unsigned me, std::unordered_map<std::uint64_t, SockRow>& out) {
    struct { Header h; Request r; } ask{};
    ask.h.len = sizeof ask;
    ask.h.type = kByFamily;
    ask.h.flags = kDump;
    ask.h.seq = 1;
    ask.r.family = static_cast<std::uint8_t>(v6 ? AF_INET6 : AF_INET);
    ask.r.protocol = tcp ? kTcp : kUdp;
    ask.r.states = states;
    Address kernel{};
    kernel.family = static_cast<unsigned short>(kNetlink);
    if (::sendto(fd, &ask, sizeof ask, 0, reinterpret_cast<const sockaddr*>(&kernel), sizeof kernel) != static_cast<ssize_t>(sizeof ask)) return false;

    std::vector<std::pair<std::uint64_t, SockRow>> got;
    alignas(Header) char buf[16384];
    for (;;) {
        ssize_t n;
        do { n = ::recv(fd, buf, sizeof buf, 0); } while (n < 0 && errno == EINTR);
        if (n <= 0) return false;
        for (std::size_t at = 0; at + sizeof(Header) <= static_cast<std::size_t>(n);) {
            Header h;
            std::memcpy(&h, buf + at, sizeof h);
            if (h.len < sizeof h || at + h.len > static_cast<std::size_t>(n)) return false;
            if (h.type == kError) return false;
            if (h.type == kDone) {
                for (auto& [inode, row] : got) out.emplace(inode, std::move(row));
                return true;
            }
            if (h.type == kByFamily && h.len >= sizeof h + sizeof(Message)) {
                Message m;
                std::memcpy(&m, buf + at + sizeof h, sizeof m);
                const unsigned port = static_cast<unsigned>((m.id.sport & 0xff) << 8 | m.id.sport >> 8);
                if (m.inode && port) {
                    // A UDP socket with a peer is "established" to the kernel
                    // too: a conversation, not a port someone can be reached on.
                    const bool peer = !tcp && m.state == kEstablished;
                    SockRow r;
                    r.lport = static_cast<std::uint16_t>(port);
                    r.proto = tcp ? (v6 ? "tcp6" : "tcp") : (v6 ? "udp6" : "udp");
                    r.laddr = endpoint(v6, m.id.src, m.id.sport);
                    r.raddr = tcp || peer ? endpoint(v6, m.id.dst, m.id.dport) : "*";
                    r.state = tcp ? state_name(m.state) : "";
                    r.listener = tcp ? m.state == kListen : !peer;
                    r.ours = me == 0 || m.uid == me;
                    got.emplace_back(m.inode, std::move(r));
                }
            }
            at += (h.len + 3u) & ~3u;
        }
    }
}

}  // namespace diag

// Every socket that matters, by inode: all of them, or only those someone can
// be reached on.
void list_sockets(bool all, unsigned me, std::string& text, std::unordered_map<std::uint64_t, SockRow>& rows) {
    static std::atomic<bool> no_diag{false};
    int fd = no_diag.load(std::memory_order_relaxed) ? -1 : ::socket(diag::kNetlink, SOCK_DGRAM | SOCK_CLOEXEC, diag::kSockDiag);
    if (fd >= 0) {   // a kernel that doesn't answer must not hold the sample up
        const timeval wait{1, 0};
        (void)::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
    }
    const std::uint32_t tcp_states = all ? ~0u : 1u << diag::kListen, udp_states = all ? ~0u : 1u << diag::kClosed;
    struct Table { const char* path; bool tcp, v6; const char* proto; };
    for (const Table t : {Table{"/proc/net/tcp", true, false, "tcp"}, Table{"/proc/net/tcp6", true, true, "tcp6"},
                          Table{"/proc/net/udp", false, false, "udp"}, Table{"/proc/net/udp6", false, true, "udp6"}}) {
        if (fd >= 0 && diag::list(fd, t.v6, t.tcp, t.tcp ? tcp_states : udp_states, me, rows)) continue;
        if (fd >= 0) {   // not this way, then: an answer half read would be taken for the next one's
            ::close(fd);
            fd = -1;
            no_diag.store(true, std::memory_order_relaxed);
        }
        parse_net_table(t.path, t.tcp, t.v6, t.proto, me, text, rows);
    }
    if (fd >= 0) ::close(fd);
}

}  // namespace

void Sampler::sample_ports() {
    pid_ports_.clear();
    connections_.clear();
    conns_established_ = conns_listening_ = conns_total_ = 0;

    // Phase 1: socket inode → full socket row (addrs + state).
    static const unsigned me = static_cast<unsigned>(::geteuid());
    const bool all = want_conns_.load(std::memory_order_relaxed);
    std::unordered_map<std::uint64_t, SockRow> rows;
    list_sockets(all, me, file_buf_, rows);
    const auto wanted = [&](std::uint64_t inode) {
        const auto it = rows.find(inode);
        return it != rows.end() && (all || it->second.listener);
    };

    // The processes, as the walk over them last found them.
    std::vector<int> pids;
    pids.reserve(prev_proc_.size());
    for (const auto& [pid, p] : prev_proc_) pids.push_back(pid);
    if (pids.empty()) {   // not walked yet: ask /proc ourselves
        if (DIR* proc = ::opendir("/proc")) {
            for (dirent* e; (e = ::readdir(proc)) != nullptr;) {
                if (e->d_name[0] < '0' || e->d_name[0] > '9') continue;
                char* pend = nullptr;
                const long pidl = std::strtol(e->d_name, &pend, 10);
                if (pend != e->d_name && *pend == '\0' && pidl > 0 && pidl <= INT_MAX) pids.push_back(static_cast<int>(pidl));
            }
            ::closedir(proc);
        }
    }
    std::sort(pids.begin(), pids.end());

    // The first time, everyone is looked through.
    const bool everyone = prev_proc_.empty() || ports_full_at_.time_since_epoch().count() == 0;

    // Forget the processes that ended and the sockets that closed.
    if (everyone) {
        pid_socks_.clear();
        socks_unowned_.clear();
    } else {
        for (auto it = pid_socks_.begin(); it != pid_socks_.end();) {
            const auto p = prev_proc_.find(it->first);
            const auto seen = ports_seen_.find(it->first);
            const bool same = p != prev_proc_.end() && seen != ports_seen_.end() && seen->second == p->second.starttime;
            if (same) std::erase_if(it->second, [&](std::uint64_t inode) { return !wanted(inode); });
            it = same && !it->second.empty() ? std::next(it) : pid_socks_.erase(it);
        }
        std::erase_if(socks_unowned_, [&](std::uint64_t inode) { return !wanted(inode); });
    }

    // The sockets whose holder isn't known. One made by another user is held
    // by a process we may not look into, so nothing short of looking through
    // everyone (it may have been handed on) is worth it for those.
    std::unordered_set<std::uint64_t> unknown;
    {
        std::unordered_set<std::uint64_t> held;
        for (const auto& [pid, socks] : pid_socks_) held.insert(socks.begin(), socks.end());
        for (const auto& [inode, r] : rows)
            if ((all || r.listener) && (everyone || r.ours) && !held.contains(inode) && !socks_unowned_.contains(inode)) unknown.insert(inode);
    }

    // Phase 2: look through a process's descriptors for the sockets that
    // matter. The names are read relative to the directory, so the kernel
    // doesn't look /proc/<pid>/fd up again for each.
    std::unordered_set<int> looked;
    std::vector<std::uint64_t> found;
    char buf[64];
    const auto look = [&](int pid) {
        if (!looked.insert(pid).second) return;
        const auto pv = prev_proc_.find(pid);
        // A fd table we were refused last time stays refused for the life of
        // that process; don't pay the EACCES again.
        if (pv != prev_proc_.end() && pv->second.fd_denied) return;
        char path[32];
        std::snprintf(path, sizeof path, "/proc/%d/fd", pid);
        DIR* fds = ::opendir(path);
        if (!fds) {   // not ours — same visibility rule as ss/lsof
            if (errno == EACCES && pv != prev_proc_.end()) pv->second.fd_denied = true;
            pid_socks_.erase(pid);
            return;
        }
        const int dir = ::dirfd(fds);
        found.clear();
        for (dirent* fe; (fe = ::readdir(fds)) != nullptr;) {
            if (fe->d_name[0] == '.') continue;
            const ssize_t n = ::readlinkat(dir, fe->d_name, buf, sizeof buf - 1);
            if (n <= 10 || std::memcmp(buf, "socket:[", 8) != 0) continue;
            buf[n] = 0;
            const std::uint64_t inode = std::strtoull(buf + 8, nullptr, 10);
            if (!wanted(inode)) continue;
            // A process can hold the SAME socket through several fds (dup, fork
            // inheritance): once per (pid, inode), not per fd.
            if (std::find(found.begin(), found.end(), inode) == found.end()) found.push_back(inode);
            unknown.erase(inode);
        }
        ::closedir(fds);
        if (found.empty()) pid_socks_.erase(pid);
        else pid_socks_[pid] = found;
    };

    if (everyone) {
        for (const int pid : pids) look(pid);
        ports_full_at_ = std::chrono::steady_clock::now();
        socks_unowned_.insert(unknown.begin(), unknown.end());
    } else {
        // New since the last scan. A child of a holder may hold what its
        // parent did, and so may one whose parent is gone already.
        std::vector<int> fresh;
        for (const int pid : pids) {
            const auto seen = ports_seen_.find(pid);
            if (seen == ports_seen_.end() || seen->second != prev_proc_.at(pid).starttime) fresh.push_back(pid);
        }
        // And where a new one holds something, so may the parent it has it from.
        const auto family = [&] {
            for (bool more = !fresh.empty(); more;) {
                more = false;
                for (const int pid : fresh) {
                    const int parent = prev_proc_.at(pid).ppid;
                    const bool there = prev_proc_.contains(parent);
                    if (!looked.contains(pid) && (pid_socks_.contains(parent) || !there)) {
                        look(pid);
                        more |= pid_socks_.contains(pid);
                    }
                    if (there && !looked.contains(parent) && pid_socks_.contains(pid)) {
                        look(parent);
                        more |= pid_socks_.contains(parent);
                    }
                }
            }
        };
        family();
        if (!unknown.empty()) {
            std::vector<int> holders;
            for (const auto& [pid, socks] : pid_socks_) holders.push_back(pid);
            std::sort(holders.begin(), holders.end());
            for (const auto* some : {&holders, &fresh, &pids})
                for (const int pid : *some) {
                    if (unknown.empty()) break;
                    look(pid);
                }
            socks_unowned_.insert(unknown.begin(), unknown.end());   // looked everywhere we may
            family();
        }
        // And the next few in turn, whatever is known of them.
        auto next = std::upper_bound(pids.begin(), pids.end(), ports_turn_);
        for (std::size_t k = 0, some = pids.size() / kRounds + 1; k < some && !pids.empty(); ++k, ++next) {
            if (next == pids.end()) next = pids.begin();
            look(ports_turn_ = *next);
        }
    }
    ports_seen_.clear();
    for (const auto& [pid, p] : prev_proc_) ports_seen_.emplace(pid, p.starttime);

    for (const auto& [pid, socks] : pid_socks_) {
        std::vector<std::uint16_t> ports;
        for (const std::uint64_t inode : socks) {
            const auto it = rows.find(inode);
            if (it == rows.end()) continue;
            const SockRow& r = it->second;
            Connection c;
            c.proto = r.proto; c.laddr = r.laddr; c.raddr = r.raddr;
            c.state = r.state; c.pid = pid;
            connections_.push_back(std::move(c));
            // ports column: listeners + bound UDP.
            if (r.listener) ports.push_back(r.lport);
        }
        if (ports.empty()) continue;
        std::sort(ports.begin(), ports.end());
        ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
        pid_ports_[pid] = std::move(ports);
    }

    // Established first, then listeners, then the rest; and within those in an
    // order that is the same from one scan to the next.
    std::sort(connections_.begin(), connections_.end(),
              [](const Connection& a, const Connection& b) {
                  auto rank = [](const std::string& s) {
                      return s == "ESTABLISHED" ? 0 : s == "LISTEN" ? 1 : 2;
                  };
                  if (const int ra = rank(a.state), rb = rank(b.state); ra != rb) return ra < rb;
                  return std::tie(a.pid, a.proto, a.laddr, a.raddr) < std::tie(b.pid, b.proto, b.laddr, b.raddr);
              });

    // Count the REAL totals, then cap. Order matters: the sort above puts the
    // rows the pane shows first at the front, so truncating here costs the
    // user nothing visible, while the counts still describe the whole machine.
    // Without this a busy server (100k+ sockets, TIME_WAIT churn) would have
    // that entire vector deep-copied into a fresh Snapshot every single tick.
    for (const Connection& c : connections_) {
        if (c.state == "ESTABLISHED") ++conns_established_;
        else if (c.state == "LISTEN") ++conns_listening_;
    }
    conns_total_ = static_cast<int>(connections_.size());
    if (connections_.size() > kMaxConnections) {
        connections_.resize(kMaxConnections);
        connections_.shrink_to_fit();
    }
}

}  // namespace rockbottom
