// platform/windows/disk.cpp — volumes, aggregate disk I/O, per-drive latency.
//
// Capacity: every lettered FIXED or REMOVABLE volume, via GetDiskFreeSpaceEx
// (which honours per-user quotas, like statvfs's f_bavail). Network drives are
// skipped on purpose: a dead SMB share can block a volume query for tens of
// seconds, the same reason the Linux backend skips network filesystems.
//
// I/O: IOCTL_DISK_PERFORMANCE on each \\.\PhysicalDriveN — the counters the
// Windows "PhysicalDisk" performance object is built from: cumulative bytes,
// op counts, time spent reading / writing and idle time (100ns). It needs no
// access right on the device (the handle is opened with 0 desired access), so
// it works unelevated. The aggregate DiskIO is their sum; DriveIO is per
// drive, with latency = Δtime/Δops and busy = 1 - Δidle/Δwall, the exact
// analogues of /proc/diskstats' ticks.
//
// SSD endurance (NVMe SMART) is left empty: the protocol-specific storage
// query needs elevation on most systems, and the UI already says "SMART
// unavailable" when the vector is empty.

#include "win_util.hpp"

#include <winioctl.h>

#include <algorithm>
#include <set>

namespace rockbottom {

namespace {

// Suppress the "There is no disk in the drive" system dialog an empty card
// reader would otherwise pop for a volume query — a monitor must never steal
// focus. Thread-local and restored on scope exit.
struct QuietErrors {
    DWORD old = 0;
    QuietErrors() { ::SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &old); }
    ~QuietErrors() { ::SetThreadErrorMode(old, nullptr); }
};

bool query_perf(HANDLE h, DISK_PERFORMANCE& dp) {
    DWORD got = 0;
    return ::DeviceIoControl(h, IOCTL_DISK_PERFORMANCE, nullptr, 0, &dp, sizeof dp, &got, nullptr) &&
           got >= sizeof dp;
}

}  // namespace

void Sampler::sample_disks(std::vector<DiskInfo>& disks) {
    QuietErrors quiet;
    wchar_t roots[512];
    const DWORD n = ::GetLogicalDriveStringsW(static_cast<DWORD>(std::size(roots)) - 1, roots);
    if (n == 0 || n >= std::size(roots)) return;

    for (const wchar_t* r = roots; *r; r += std::wcslen(r) + 1) {
        const UINT type = ::GetDriveTypeW(r);
        if (type != DRIVE_FIXED && type != DRIVE_REMOVABLE) continue;

        wchar_t label[MAX_PATH + 1] = {}, fs[MAX_PATH + 1] = {};
        DWORD serial = 0, maxlen = 0, flags = 0;
        if (!::GetVolumeInformationW(r, label, MAX_PATH + 1, &serial, &maxlen, &flags, fs, MAX_PATH + 1))
            continue;   // no media / not ready

        ULARGE_INTEGER avail{}, total{}, free_all{};
        if (!::GetDiskFreeSpaceExW(r, &avail, &total, &free_all) || total.QuadPart == 0) continue;

        DiskInfo d;
        std::string root = win::narrow(r);
        if (root.size() > 1 && (root.back() == '\\' || root.back() == '/')) root.pop_back();
        d.mount  = sys::sanitize_display(root);   // "C:"
        d.device = sys::sanitize_display(label[0] ? win::narrow(label) : root);
        d.fstype = sys::sanitize_display(win::narrow(fs));
        d.total  = Bytes{total.QuadPart};
        d.used   = Bytes{total.QuadPart > free_all.QuadPart ? total.QuadPart - free_all.QuadPart : 0};
        d.read_only = (flags & FILE_READ_ONLY_VOLUME) != 0;
        // NTFS has no inode table to exhaust; leave inodes unreported (0).
        disks.push_back(std::move(d));
    }

    std::sort(disks.begin(), disks.end(),
              [](const DiskInfo& a, const DiskInfo& b) { return a.used.value > b.used.value; });
    if (disks.size() > 5) disks.resize(5);
}

void Sampler::sample_disk_io(DiskIO& io, double dt) {
    WinState& ws = *win_;
    const auto now = std::chrono::steady_clock::now();

    // (Re)discover physical drives every 30s: hot-plugged USB disks appear,
    // removed ones drop out (their handle starts failing the ioctl).
    if (ws.drives.empty() || now - ws.drives_probed_at > std::chrono::seconds(30)) {
        ws.drives_probed_at = now;
        ws.drives.clear();
        for (int i = 0; i < 32; ++i) {
            const std::wstring path = L"\\\\.\\PhysicalDrive" + std::to_wstring(i);
            win::Handle h(::CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                        nullptr, OPEN_EXISTING, 0, nullptr));
            if (!h) continue;
            DISK_PERFORMANCE dp{};
            if (!query_perf(h.get(), dp)) continue;   // counters disabled (diskperf -n)
            WinState::Drive d;
            d.index = i;
            d.h = std::move(h);
            d.name = "disk" + std::to_string(i);
            ws.drives.push_back(std::move(d));
        }
    }

    ws.drive_now.clear();
    std::uint64_t rd = 0, wr = 0, rops = 0, wops = 0;
    for (const WinState::Drive& d : ws.drives) {
        DISK_PERFORMANCE dp{};
        if (!query_perf(d.h.get(), dp)) continue;
        WinState::DriveSample s;
        s.name = d.name;
        s.rd_bytes = static_cast<std::uint64_t>(dp.BytesRead.QuadPart);
        s.wr_bytes = static_cast<std::uint64_t>(dp.BytesWritten.QuadPart);
        s.rd_ops = dp.ReadCount;
        s.wr_ops = dp.WriteCount;
        s.rd_time = static_cast<std::uint64_t>(dp.ReadTime.QuadPart);
        s.wr_time = static_cast<std::uint64_t>(dp.WriteTime.QuadPart);
        s.idle_time = static_cast<std::uint64_t>(dp.IdleTime.QuadPart);
        s.query_time = static_cast<std::uint64_t>(dp.QueryTime.QuadPart);
        rd += s.rd_bytes;
        wr += s.wr_bytes;
        rops += s.rd_ops;
        wops += s.wr_ops;
        ws.drive_now.push_back(std::move(s));
    }

    const std::uint64_t dr = rd > prev_io_read_  ? rd - prev_io_read_  : 0;
    const std::uint64_t dw = wr > prev_io_write_ ? wr - prev_io_write_ : 0;
    io.read  = first_ ? ByteRate{0} : rate(Bytes{dr}, dt);
    io.write = first_ ? ByteRate{0} : rate(Bytes{dw}, dt);
    const std::uint64_t dro = rops > prev_io_rops_ ? rops - prev_io_rops_ : 0;
    const std::uint64_t dwo = wops > prev_io_wops_ ? wops - prev_io_wops_ : 0;
    io.read_iops  = (!first_ && dt > 0) ? static_cast<double>(dro) / dt : 0;
    io.write_iops = (!first_ && dt > 0) ? static_cast<double>(dwo) / dt : 0;
    prev_io_read_ = rd;
    prev_io_write_ = wr;
    prev_io_rops_ = rops;
    prev_io_wops_ = wops;

    sys::push_hist2(io_read_hist_, io_write_hist_, io_hist_len_,
                    static_cast<float>(io.read.per_sec), static_cast<float>(io.write.per_sec));
    io.read_history = io_read_hist_;
    io.write_history = io_write_hist_;
    io.hist_len = io_hist_len_;
}

// Per-drive figures from the samples sample_disk_io just took this tick (it
// always runs first; see Sampler::sample), so each drive is queried once.
void Sampler::sample_drives(std::vector<DriveIO>& drives, double dt) {
    std::set<std::string> seen;
    for (const WinState::DriveSample& s : win_->drive_now) {
        seen.insert(s.name);
        DrivePrev& pv = prev_drive_[s.name];
        auto delta = [](std::uint64_t cur, std::uint64_t prev) { return cur > prev ? cur - prev : 0; };
        // The op counts are 32-bit on the wire; take their delta as such.
        const std::uint64_t d_ro = static_cast<std::uint32_t>(s.rd_ops - pv.rd_ops);
        const std::uint64_t d_wo = static_cast<std::uint32_t>(s.wr_ops - pv.wr_ops);
        const std::uint64_t d_rb = delta(s.rd_bytes, pv.rd_sectors);
        const std::uint64_t d_wb = delta(s.wr_bytes, pv.wr_sectors);
        const std::uint64_t d_rt = delta(s.rd_time, pv.rd_ticks);
        const std::uint64_t d_wt = delta(s.wr_time, pv.wr_ticks);
        const std::uint64_t d_idle = delta(s.idle_time, pv.io_ticks);

        DriveIO d;
        d.name = s.name;
        const bool fresh = pv.rd_ops == 0 && pv.wr_ops == 0 && pv.io_ticks == 0;
        if (!first_ && !fresh && dt > 0) {
            d.read  = rate(Bytes{d_rb}, dt);
            d.write = rate(Bytes{d_wb}, dt);
            // 100ns per op -> ms per op.
            d.read_lat_ms  = d_ro ? static_cast<double>(d_rt) / static_cast<double>(d_ro) / 1e4 : 0;
            d.write_lat_ms = d_wo ? static_cast<double>(d_wt) / static_cast<double>(d_wo) / 1e4 : 0;
            d.busy = std::clamp(1.0 - static_cast<double>(d_idle) / (dt * 1e7), 0.0, 1.0);
        }
        sys::push_hist(pv.lat_hist, pv.lat_hist_len, static_cast<float>(d.worst_lat_ms()));
        d.lat_history = pv.lat_hist;
        d.hist_len = pv.lat_hist_len;

        // DrivePrev's fields are named for /proc/diskstats; here they carry
        // bytes (sectors), 100ns times (ticks) and idle time (io_ticks).
        pv.rd_sectors = s.rd_bytes; pv.wr_sectors = s.wr_bytes;
        pv.rd_ops = s.rd_ops;       pv.wr_ops = s.wr_ops;
        pv.rd_ticks = s.rd_time;    pv.wr_ticks = s.wr_time;
        pv.io_ticks = s.idle_time;
        drives.push_back(std::move(d));
    }
    for (auto it = prev_drive_.begin(); it != prev_drive_.end(); )
        it = seen.count(it->first) ? std::next(it) : prev_drive_.erase(it);

    std::sort(drives.begin(), drives.end(), [](const DriveIO& a, const DriveIO& b) {
        const double sa = a.busy + a.worst_lat_ms() / 100.0;
        const double sb = b.busy + b.worst_lat_ms() / 100.0;
        if (sa != sb) return sa > sb;
        return a.name < b.name;
    });
}

void Sampler::sample_ssd_health(std::vector<SsdHealth>&) {}

}  // namespace rockbottom
