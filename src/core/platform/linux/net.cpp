// collectors/net.cpp — /proc/net/dev, byte counters → per-second rates.

#include "../../sampler.hpp"
#include "procfs.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>

namespace rockbottom {

using namespace procfs;

void Sampler::sample_net(std::vector<NetIface>& nets, double dt) {
    std::string& text = file_buf_;
    (void)netdev_file_.read(text);
    std::unordered_set<std::string> seen;   // ifaces present THIS tick
    // Whether a link is up is asked every few ticks: it is a file per
    // interface, and what moves on it shows in the rates at once anyway.
    const bool ask_links = first_ || slow_tick_ % 3 == 0;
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
                link = net_up_.insert_or_assign(name, op.empty() ? -1 : (op == "up" || op == "unknown") ? 1 : 0).first;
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
