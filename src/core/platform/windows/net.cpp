// platform/windows/net.cpp — per-interface counters from GetIfTable2.
//
// MIB_IF_ROW2 carries everything /proc/net/dev + sysfs do: 64-bit byte and
// packet counters, errors, discards, MTU, MAC and oper status. Interfaces are
// named by their ALIAS ("Ethernet", "Wi-Fi") — what ipconfig and Settings
// show. NDIS filter rows ("Wi-Fi-WFP Native MAC Layer LightWeight Filter")
// duplicate their parent adapter's traffic and are skipped, as are rows that
// have never moved a byte (Wi-Fi Direct virtual adapters, idle tunnels).

#include "win_util.hpp"

#include <ws2ipdef.h>   // before iphlpapi.h, or netioapi.h hides the *2 APIs
#include <iphlpapi.h>
#include <netioapi.h>

#include <algorithm>
#include <cstdio>
#include <set>

namespace rockbottom {

namespace {

std::string ip4_string(const IN_ADDR& a) {
    char buf[16];
    std::snprintf(buf, sizeof buf, "%u.%u.%u.%u",
                  a.S_un.S_un_b.s_b1, a.S_un.S_un_b.s_b2, a.S_un.S_un_b.s_b3, a.S_un.S_un_b.s_b4);
    return buf;
}

}  // namespace

void Sampler::sample_net(std::vector<NetIface>& nets, double dt) {
    MIB_IF_TABLE2* table = nullptr;
    if (::GetIfTable2(&table) != NO_ERROR || !table) return;

    // First IPv4 per interface LUID.
    std::unordered_map<std::uint64_t, std::string> ip_of;
    MIB_UNICASTIPADDRESS_TABLE* ips = nullptr;
    if (::GetUnicastIpAddressTable(AF_INET, &ips) == NO_ERROR && ips) {
        for (ULONG i = 0; i < ips->NumEntries; ++i) {
            const MIB_UNICASTIPADDRESS_ROW& r = ips->Table[i];
            ip_of.emplace(r.InterfaceLuid.Value, ip4_string(r.Address.Ipv4.sin_addr));
        }
        ::FreeMibTable(ips);
    }

    std::set<std::string> seen;
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& r = table->Table[i];
        if (r.InterfaceAndOperStatusFlags.FilterInterface) continue;
        const std::uint64_t rx = r.InOctets, tx = r.OutOctets;
        if (rx == 0 && tx == 0) continue;
        std::string name = sys::sanitize_display(win::narrow(r.Alias));
        if (name.empty()) name = sys::sanitize_display(win::narrow(r.Description));
        if (name.empty() || !seen.insert(name).second) continue;

        NetIface& iface = net_hist_[name];
        iface.name = name;
        iface.up = r.OperStatus == IfOperStatusUp;
        iface.mtu = static_cast<int>(r.Mtu);
        iface.rx_packets = r.InUcastPkts + r.InNUcastPkts;
        iface.tx_packets = r.OutUcastPkts + r.OutNUcastPkts;
        iface.rx_errs = r.InErrors;
        iface.tx_errs = r.OutErrors;
        iface.drops = r.InDiscards;
        if (r.PhysicalAddressLength == 6) {
            char mac[18];
            const UCHAR* a = r.PhysicalAddress;
            std::snprintf(mac, sizeof mac, "%02x:%02x:%02x:%02x:%02x:%02x",
                          a[0], a[1], a[2], a[3], a[4], a[5]);
            iface.mac = mac;
        }
        if (auto it = ip_of.find(r.InterfaceLuid.Value); it != ip_of.end()) iface.ip4 = it->second;
        else iface.ip4.clear();

        const bool have_prev = !first_ && prev_net_.count(name) && dt > 0;
        auto [prx, ptx] = have_prev ? prev_net_[name] : std::pair{rx, tx};
        iface.rx = have_prev ? rate(Bytes{rx > prx ? rx - prx : 0}, dt) : ByteRate{0};
        iface.tx = have_prev ? rate(Bytes{tx > ptx ? tx - ptx : 0}, dt) : ByteRate{0};
        iface.rx_total = Bytes{rx};
        iface.tx_total = Bytes{tx};
        prev_net_[name] = {rx, tx};

        auto [ppr, ppt] = have_prev && prev_net_pkts_.count(name)
                              ? prev_net_pkts_[name]
                              : std::pair{iface.rx_packets, iface.tx_packets};
        iface.rx_pps = have_prev ? static_cast<double>(iface.rx_packets > ppr ? iface.rx_packets - ppr : 0) / dt : 0;
        iface.tx_pps = have_prev ? static_cast<double>(iface.tx_packets > ppt ? iface.tx_packets - ppt : 0) / dt : 0;
        prev_net_pkts_[name] = {iface.rx_packets, iface.tx_packets};

        const std::uint64_t errs = iface.rx_errs + iface.tx_errs, drops = iface.drops;
        auto [pe, pd] = have_prev && prev_net_errs_.count(name) ? prev_net_errs_[name] : std::pair{errs, drops};
        iface.err_ps  = have_prev ? static_cast<double>(errs > pe ? errs - pe : 0) / dt : 0;
        iface.drop_ps = have_prev ? static_cast<double>(drops > pd ? drops - pd : 0) / dt : 0;
        prev_net_errs_[name] = {errs, drops};

        sys::push_hist2(iface.rx_history, iface.tx_history, iface.hist_len,
                        static_cast<float>(iface.rx.per_sec), static_cast<float>(iface.tx.per_sec));
        nets.push_back(iface);
    }
    ::FreeMibTable(table);

    // Drop state for adapters that vanished (VPN torn down, USB NIC pulled).
    for (auto it = net_hist_.begin(); it != net_hist_.end(); ) {
        if (seen.count(it->first)) { ++it; continue; }
        prev_net_.erase(it->first);
        prev_net_pkts_.erase(it->first);
        prev_net_errs_.erase(it->first);
        it = net_hist_.erase(it);
    }

    std::sort(nets.begin(), nets.end(), [](const NetIface& a, const NetIface& b) {
        const double ra = a.rx.per_sec + a.tx.per_sec, rb = b.rx.per_sec + b.tx.per_sec;
        if (ra != rb) return ra > rb;
        return a.name < b.name;
    });
}

// Wi-Fi details would come from wlanapi.dll, which is absent on Server Core
// and would make rb fail to launch there if linked; the net pane already
// shows the Wi-Fi adapter's traffic. Left empty, as on macOS.
void Sampler::sample_wireless(Wireless&) {}

}  // namespace rockbottom
