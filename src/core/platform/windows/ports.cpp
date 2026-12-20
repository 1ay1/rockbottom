// platform/windows/ports.cpp — sockets with owning pids, from the TCP/UDP tables.
//
// GetExtendedTcpTable / GetExtendedUdpTable with the OWNER_PID classes return
// every socket on the machine with its owning pid — no per-process handle walk
// and no privilege needed, which is a better position than Linux's /proc/N/fd
// scan (where other users' sockets are invisible unprivileged). Same output
// shape as the other backends: the per-pid port list (TCP listeners + bound
// UDP) and the capped connection table, established first.

#include "win_util.hpp"

#include <ws2tcpip.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>

#include <algorithm>

namespace rockbottom {

namespace {

const char* tcp_state_name(DWORD s) {
    switch (s) {
        case MIB_TCP_STATE_CLOSED:     return "CLOSED";
        case MIB_TCP_STATE_LISTEN:     return "LISTEN";
        case MIB_TCP_STATE_SYN_SENT:   return "SYN_SENT";
        case MIB_TCP_STATE_SYN_RCVD:   return "SYN_RECV";
        case MIB_TCP_STATE_ESTAB:      return "ESTABLISHED";
        case MIB_TCP_STATE_FIN_WAIT1:  return "FIN_WAIT1";
        case MIB_TCP_STATE_FIN_WAIT2:  return "FIN_WAIT2";
        case MIB_TCP_STATE_CLOSE_WAIT: return "CLOSE_WAIT";
        case MIB_TCP_STATE_CLOSING:    return "CLOSING";
        case MIB_TCP_STATE_LAST_ACK:   return "LAST_ACK";
        case MIB_TCP_STATE_TIME_WAIT:  return "TIME_WAIT";
        case MIB_TCP_STATE_DELETE_TCB: return "CLOSED";
        default:                       return "?";
    }
}

std::uint16_t port_of(DWORD p) {
    const auto v = static_cast<std::uint16_t>(p & 0xffff);
    return static_cast<std::uint16_t>((v >> 8) | (v << 8));   // network -> host
}

std::string ep4(DWORD addr, DWORD port) {
    if (addr == 0) return "*:" + std::to_string(port_of(port));
    IN_ADDR a{};
    a.S_un.S_addr = addr;
    char ip[INET_ADDRSTRLEN] = {};
    ::inet_ntop(AF_INET, &a, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(port_of(port));
}

std::string ep6(const UCHAR (&addr)[16], DWORD port) {
    bool any = true;
    for (UCHAR b : addr) if (b) { any = false; break; }
    if (any) return "*:" + std::to_string(port_of(port));
    IN6_ADDR a{};
    std::memcpy(&a, addr, 16);
    char ip[INET6_ADDRSTRLEN] = {};
    ::inet_ntop(AF_INET6, &a, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(port_of(port));
}

// Fetch one extended table into `buf`, growing as the OS asks.
template <class Fn>
bool fetch(std::vector<std::byte>& buf, Fn&& call) {
    if (buf.size() < 16 * 1024) buf.resize(16 * 1024);
    for (int attempt = 0; attempt < 6; ++attempt) {
        DWORD size = static_cast<DWORD>(buf.size());
        const DWORD rc = call(buf.data(), &size);
        if (rc == NO_ERROR) return true;
        if (rc != ERROR_INSUFFICIENT_BUFFER) return false;
        buf.resize(static_cast<std::size_t>(size) + size / 4 + 1024);
    }
    return false;
}

}  // namespace

void Sampler::sample_ports() {
    pid_ports_.clear();
    connections_.clear();
    std::vector<std::byte> buf;

    auto add_port = [&](int pid, std::uint16_t p) {
        if (pid > 0 && p) pid_ports_[pid].push_back(p);
    };

    for (const ULONG af : {static_cast<ULONG>(AF_INET), static_cast<ULONG>(AF_INET6)}) {
        const bool v6 = af == AF_INET6;
        if (fetch(buf, [&](void* p, DWORD* sz) {
                return ::GetExtendedTcpTable(p, sz, FALSE, af, TCP_TABLE_OWNER_PID_ALL, 0); })) {
            if (!v6) {
                const auto* t = reinterpret_cast<const MIB_TCPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < t->dwNumEntries; ++i) {
                    const auto& r = t->table[i];
                    const int pid = static_cast<int>(r.dwOwningPid);
                    if (r.dwState == MIB_TCP_STATE_LISTEN) add_port(pid, port_of(r.dwLocalPort));
                    Connection c;
                    c.proto = "tcp";
                    c.laddr = ep4(r.dwLocalAddr, r.dwLocalPort);
                    c.raddr = r.dwState == MIB_TCP_STATE_LISTEN ? "*" : ep4(r.dwRemoteAddr, r.dwRemotePort);
                    c.state = tcp_state_name(r.dwState);
                    c.pid = pid;
                    connections_.push_back(std::move(c));
                }
            } else {
                const auto* t = reinterpret_cast<const MIB_TCP6TABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < t->dwNumEntries; ++i) {
                    const auto& r = t->table[i];
                    const int pid = static_cast<int>(r.dwOwningPid);
                    if (r.dwState == MIB_TCP_STATE_LISTEN) add_port(pid, port_of(r.dwLocalPort));
                    Connection c;
                    c.proto = "tcp6";
                    c.laddr = ep6(r.ucLocalAddr, r.dwLocalPort);
                    c.raddr = r.dwState == MIB_TCP_STATE_LISTEN ? "*" : ep6(r.ucRemoteAddr, r.dwRemotePort);
                    c.state = tcp_state_name(r.dwState);
                    c.pid = pid;
                    connections_.push_back(std::move(c));
                }
            }
        }
        if (fetch(buf, [&](void* p, DWORD* sz) {
                return ::GetExtendedUdpTable(p, sz, FALSE, af, UDP_TABLE_OWNER_PID, 0); })) {
            if (!v6) {
                const auto* t = reinterpret_cast<const MIB_UDPTABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < t->dwNumEntries; ++i) {
                    const auto& r = t->table[i];
                    const int pid = static_cast<int>(r.dwOwningPid);
                    add_port(pid, port_of(r.dwLocalPort));
                    Connection c;
                    c.proto = "udp";
                    c.laddr = ep4(r.dwLocalAddr, r.dwLocalPort);
                    c.raddr = "*";
                    c.pid = pid;
                    connections_.push_back(std::move(c));
                }
            } else {
                const auto* t = reinterpret_cast<const MIB_UDP6TABLE_OWNER_PID*>(buf.data());
                for (DWORD i = 0; i < t->dwNumEntries; ++i) {
                    const auto& r = t->table[i];
                    const int pid = static_cast<int>(r.dwOwningPid);
                    add_port(pid, port_of(r.dwLocalPort));
                    Connection c;
                    c.proto = "udp6";
                    c.laddr = ep6(r.ucLocalAddr, r.dwLocalPort);
                    c.raddr = "*";
                    c.pid = pid;
                    connections_.push_back(std::move(c));
                }
            }
        }
    }

    for (auto& [pid, ports] : pid_ports_) {
        std::sort(ports.begin(), ports.end());
        ports.erase(std::unique(ports.begin(), ports.end()), ports.end());
    }

    std::stable_sort(connections_.begin(), connections_.end(),
                     [](const Connection& a, const Connection& b) {
                         auto rank = [](const std::string& s) {
                             return s == "ESTABLISHED" ? 0 : s == "LISTEN" ? 1 : 2;
                         };
                         return rank(a.state) < rank(b.state);
                     });
    conns_established_ = conns_listening_ = 0;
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
