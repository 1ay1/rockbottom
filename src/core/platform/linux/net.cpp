// collectors/net.cpp — /proc/net/dev, byte counters → per-second rates.

#include "../../sampler.hpp"
#include "procfs.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

#include <arpa/inet.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <netpacket/packet.h>
#include <sys/socket.h>

namespace rockbottom {

using namespace procfs;

namespace {

struct Addresses { std::string ip4, mac; };

/// Every interface's first IPv4 address, and its hardware one if it has any.
std::unordered_map<std::string, Addresses> addresses() {
    std::unordered_map<std::string, Addresses> out;
    ifaddrs* all = nullptr;
    if (::getifaddrs(&all) != 0) return out;
    for (const ifaddrs* a = all; a; a = a->ifa_next) {
        if (!a->ifa_addr || !a->ifa_name) continue;
        Addresses& to = out[a->ifa_name];
        if (a->ifa_addr->sa_family == AF_INET && to.ip4.empty()) {
            char text[INET_ADDRSTRLEN] = {};
            if (::inet_ntop(AF_INET, &reinterpret_cast<const sockaddr_in*>(a->ifa_addr)->sin_addr, text, sizeof text)) to.ip4 = text;
        } else if (a->ifa_addr->sa_family == AF_PACKET) {
            const auto& ll = *reinterpret_cast<const sockaddr_ll*>(a->ifa_addr);
            const unsigned char* m = ll.sll_addr;
            if (ll.sll_halen != 6 || std::all_of(m, m + 6, [](unsigned char c) { return c == 0; })) continue;
            char text[18];
            std::snprintf(text, sizeof text, "%02x:%02x:%02x:%02x:%02x:%02x", m[0], m[1], m[2], m[3], m[4], m[5]);
            to.mac = text;
        }
    }
    ::freeifaddrs(all);
    return out;
}

}  // namespace

void Sampler::sample_net(std::vector<NetIface>& nets, double dt) {
    std::string& text = file_buf_;
    (void)netdev_file_.read(text);
    std::unordered_set<std::string> seen;   // ifaces present THIS tick
    // Whether a link is up is asked every few ticks: it is a file per
    // interface, and what moves on it shows in the rates at once anyway.
    const bool ask_links = first_ || slow_tick_ % 3 == 0;
    // Addresses hardly ever change but with a link: then, and now and then.
    bool ask_addresses = first_ || slow_tick_ % 15 == 0;
    for (std::size_t at = 0, lines = 0; at < text.size(); ++lines) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        const std::string_view line(text.data() + at, end - at);
        at = end + 1;
        if (lines < 2) continue;   // two header lines
        auto colon = line.find(':');
        if (colon == std::string_view::npos) continue;
        std::string name = trim(std::string(line.substr(0, colon)));
        seen.insert(name);
        std::array<std::uint64_t, 16> f{};
        (void)sys::line_numbers(line.substr(colon + 1), f);
        std::uint64_t rx = f[0], tx = f[8];
        // /proc/net/dev fields after the colon: rx = bytes,packets,errs,drop,
        // fifo,frame,compressed,multicast; tx = bytes,packets,errs,drop,…
        std::uint64_t rx_errs = f[2], rx_drop = f[3];
        std::uint64_t tx_errs = f[10], tx_drop = f[11];
        std::uint64_t errs = rx_errs + tx_errs;
        std::uint64_t drop = rx_drop + tx_drop;

        NetIface& iface = net_hist_[name];
        iface.name = name;
        // Real link state from sysfs operstate ("up"/"unknown" = carrier),
        // not "ever moved a byte": a downed-but-once-used iface must read as
        // down. "unknown" counts as up — loopback and many virtual ifaces
        // report it while fully functional.
        {
            auto link = net_up_.find(name);
            if (ask_links || link == net_up_.end()) {
                std::string op = trim(first_line(slurp(
                    ("/sys/class/net/" + name + "/operstate").c_str())));
                const int state = op.empty() ? -1 : (op == "up" || op == "unknown") ? 1 : 0;
                ask_addresses |= link == net_up_.end() || link->second != state;
                link = net_up_.insert_or_assign(name, state).first;
            }
            iface.up = link->second < 0 ? (rx || tx || name == "lo")   // sysfs blocked (Termux)
                                        : link->second == 1;
        }
        auto [prx, ptx] = prev_net_.count(name) ? prev_net_[name] : std::pair{rx, tx};
        Bytes drx{rx > prx ? rx - prx : 0}, dtx{tx > ptx ? tx - ptx : 0};
        iface.rx = first_ ? ByteRate{0} : rate(drx, dt);
        iface.tx = first_ ? ByteRate{0} : rate(dtx, dt);
        iface.rx_total = Bytes{rx};
        iface.tx_total = Bytes{tx};
        iface.rx_packets = f[1];
        iface.tx_packets = f[9];
        {
            const auto [pr, pt] = prev_net_pkts_.try_emplace(name, f[1], f[9]).first->second;
            iface.rx_pps = !first_ && dt > 0 && f[1] > pr ? static_cast<double>(f[1] - pr) / dt : 0;
            iface.tx_pps = !first_ && dt > 0 && f[9] > pt ? static_cast<double>(f[9] - pt) / dt : 0;
            prev_net_pkts_[name] = {f[1], f[9]};
        }
        if (ask_addresses || iface.mtu == 0)
            iface.mtu = static_cast<int>(std::strtol(slurp(("/sys/class/net/" + name + "/mtu").c_str()).c_str(), nullptr, 10));
        iface.rx_errs = rx_errs; iface.tx_errs = tx_errs; iface.drops = rx_drop;
        // Error/drop RATE, not lifetime totals: a NIC that logged 50 CRC errors
        // during a boot-time link flap must not alarm forever — only a RISING
        // rate means a live cable/link/driver fault worth surfacing.
        {
            auto [pe, pd] = prev_net_errs_.count(name) ? prev_net_errs_[name]
                                                        : std::pair{errs, drop};
            std::uint64_t de = errs > pe ? errs - pe : 0;
            std::uint64_t dd = drop > pd ? drop - pd : 0;
            iface.err_ps  = (!first_ && dt > 0) ? static_cast<double>(de) / dt : 0;
            iface.drop_ps = (!first_ && dt > 0) ? static_cast<double>(dd) / dt : 0;
            prev_net_errs_[name] = {errs, drop};
        }

        push_hist2(iface.rx_history, iface.tx_history, iface.hist_len,
                   static_cast<float>(iface.rx.per_sec),
                   static_cast<float>(iface.tx.per_sec));

        prev_net_[name] = {rx, tx};
    }

    if (ask_addresses)
        if (const auto known = addresses(); !known.empty())
            for (auto& [name, iface] : net_hist_) {
                const auto it = known.find(name);
                iface.ip4 = it == known.end() ? "" : it->second.ip4;
                iface.mac = it == known.end() ? "" : it->second.mac;
            }

    // Prune interfaces that VANISHED (USB tether unplugged, VPN tun torn
    // down, container veth churn). Without this their history entry kept the
    // last computed rate forever — a dead iface "moving" bytes at its final
    // speed, sorted to the top on that ghost rate — and on veth-churny hosts
    // both maps grew without bound over a long session.
    for (auto it = net_hist_.begin(); it != net_hist_.end(); )
        it = seen.count(it->first) ? std::next(it) : net_hist_.erase(it);
    for (auto it = prev_net_.begin(); it != prev_net_.end(); )
        it = seen.count(it->first) ? std::next(it) : prev_net_.erase(it);
    for (auto it = prev_net_pkts_.begin(); it != prev_net_pkts_.end(); )
        it = seen.count(it->first) ? std::next(it) : prev_net_pkts_.erase(it);
    for (auto it = prev_net_errs_.begin(); it != prev_net_errs_.end(); )
        it = seen.count(it->first) ? std::next(it) : prev_net_errs_.erase(it);
    std::erase_if(net_up_, [&](const auto& kv) { return !seen.contains(kv.first); });

    // Surface only interfaces that have ever moved bytes, busiest first.
    // Loopback earns a row only while it's actually carrying traffic — a
    // dead-silent lo is noise, not signal.
    for (auto& [k, v] : net_hist_) {
        if (!v.rx_total.value && !v.tx_total.value) continue;
        if (k == "lo" && v.rx.per_sec + v.tx.per_sec < 1.0) continue;
        nets.push_back(v);
    }
    std::sort(nets.begin(), nets.end(), [](const NetIface& a, const NetIface& b) {
        const double ra = a.rx.per_sec + a.tx.per_sec, rb = b.rx.per_sec + b.tx.per_sec;
        if (ra != rb) return ra > rb;
        return a.name < b.name;   // stable order when rates tie
    });
}

}  // namespace rockbottom
