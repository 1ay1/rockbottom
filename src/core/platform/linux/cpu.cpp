// collectors/cpu.cpp — /proc/stat + /sys cpufreq + thermal zones.

#include "../../sampler.hpp"
#include "armid.hpp"
#include "procfs.hpp"
#include "topology.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <time.h>
#include <sys/utsname.h>
#include <sys/sysinfo.h>
#include <unistd.h>

namespace rockbottom {

using namespace procfs;

// Static machine facts, read once at construction: hostname + kernel (POSIX),
// core count + CPU model (/proc/cpuinfo), and total RAM (/proc/meminfo).
void Sampler::read_static() {
    char host[256] = {};
    if (::gethostname(host, sizeof host - 1) == 0) hostname_ = host;

    utsname u{};
    if (::uname(&u) == 0) kernel_ = std::string(u.sysname) + " " + u.release;

    for (const char* at : {"/etc/os-release", "/usr/lib/os-release"}) {
        std::ifstream os(at);
        for (std::string l; system_.empty() && std::getline(os, l);) {
            if (!l.starts_with("PRETTY_NAME=")) continue;
            system_ = trim(l.substr(12));
            if (system_.size() >= 2 && (system_[0] == '"' || system_[0] == '\'')) system_ = system_.substr(1, system_.size() - 2);
        }
    }

    std::ifstream ci("/proc/cpuinfo");
    std::string line;
    int cores = 0;
    std::string hw_impl, hw_part, arm_fallback;
    while (std::getline(ci, line)) {
        if (line.rfind("processor", 0) == 0) ++cores;
        else if (cpu_model_.empty() && line.rfind("model name", 0) == 0) {
            auto c = line.find(':');
            if (c != std::string::npos) cpu_model_ = trim(line.substr(c + 1));
        }
        // arm64 /proc/cpuinfo has NO "model name" line at all — it publishes
        // "CPU implementer"/"CPU part" hex ids instead. Without this every
        // aarch64 box (Ampere, Graviton, Pi, most Android) showed the literal
        // string "CPU" as its processor. Collect the pieces; resolve below.
        else if (line.rfind("CPU implementer", 0) == 0) {
            auto c = line.find(':');
            if (c != std::string::npos && hw_impl.empty()) hw_impl = trim(line.substr(c + 1));
        } else if (line.rfind("CPU part", 0) == 0) {
            auto c = line.find(':');
            if (c != std::string::npos && hw_part.empty()) hw_part = trim(line.substr(c + 1));
        } else if (arm_fallback.empty() &&
                   (line.rfind("Hardware", 0) == 0 || line.rfind("Model", 0) == 0)) {
            // Pi / many SoCs put a human name here; better than a hex pair.
            auto c = line.find(':');
            if (c != std::string::npos) arm_fallback = trim(line.substr(c + 1));
        }
    }
    ncpu_ = std::max(1, cores);

    // Where every process is to be seen, pid 2 is the kernel's kthreadd. A
    // container (or linuxity) has its own small set of pids, but the CPU and
    // memory figures of the whole machine.
    others_hidden_ = trim(first_line(slurp("/proc/1/comm"))) != "" && trim(first_line(slurp("/proc/2/comm"))) != "kthreadd";

    if (cpu_model_.empty()) cpu_model_ = arm::model_name(hw_impl, hw_part);
    if (cpu_model_.empty()) cpu_model_ = arm_fallback;
    if (cpu_model_.empty()) {
        // Device-tree machines (and arm64 VMs) name the board here.
        std::string dt = trim(first_line(slurp("/proc/device-tree/model")));
        if (!dt.empty()) cpu_model_ = dt;
    }
    if (cpu_model_.empty()) cpu_model_ = "CPU";

    std::ifstream mi("/proc/meminfo");
    while (std::getline(mi, line)) {
        if (line.rfind("MemTotal:", 0) == 0) {
            // strtoull, not sscanf("%lu"): unsigned long is 32-bit on ILP32
            // targets (armv7 Termux), where %lu into a uint64_t is UB.
            std::uint64_t kb = std::strtoull(line.c_str() + 9, nullptr, 10);
            ram_total_ = Bytes{kb * 1024};
            break;
        }
    }

    probe_topology();
}

namespace {

// Per-cpu current clock from /proc/cpuinfo's "cpu MHz" lines, in Hz.
//
// This is the fallback for machines with no cpufreq driver bound — cloud VMs,
// most virtualised guests, containers with a masked /sys. x86 kernels emit one
// "cpu MHz" line per processor block even there, so the Nth line belongs to
// cpuN. Returns an empty vector when the field is absent (arm64 never has it),
// which the caller reads as "no clock available" and renders as a dash rather
// than inventing a number.
std::vector<std::uint64_t> cpuinfo_mhz(std::size_t n) {
    std::vector<std::uint64_t> out;
    out.reserve(n);
    std::ifstream ci("/proc/cpuinfo");
    std::string line;
    while (std::getline(ci, line) && out.size() < n) {
        if (line.rfind("cpu MHz", 0) != 0) continue;
        const auto c = line.find(':');
        if (c == std::string::npos) continue;
        const double mhz = std::strtod(line.c_str() + c + 1, nullptr);
        out.push_back(mhz > 0 ? static_cast<std::uint64_t>(mhz * 1e6) : 0);
    }
    return out;
}

// Root of the sysfs tree the topology probe reads. Always "" (i.e. the real
// /sys) in normal operation; RB_SYSFS_ROOT redirects it at a captured tree so
// the probe can be exercised against real topologies from machines we don't
// have. Read once; costs one getenv at startup.
const std::string& sysfs_root() {
    static const std::string root = [] {
        const char* e = std::getenv("RB_SYSFS_ROOT");
        return e ? std::string(e) : std::string();
    }();
    return root;
}

}  // namespace

// Probe the static CPU topology (P/E class + physical core id per logical cpu).
//
// The DECISION procedure lives in topology.hpp as a pure function over an
// injected file reader, so it can be tested against captured sysfs layouts;
// this is just the adapter that points it at the real /sys and copies the
// result into the sampler's caches. Runs ONCE at startup: a handful of small
// sysfs reads, nothing forks, and the per-tick path is untouched.
void Sampler::probe_topology() {
    const topo::Topology t = topo::classify(ncpu_, [](const std::string& p) {
        return slurp((sysfs_root() + p).c_str());
    });
    core_kind_     = t.kind;
    core_phys_     = t.phys;
    phys_siblings_ = t.siblings;
    core_id_siblings_ = t.by_core_id;
    perf_label_    = t.perf_label;
    eff_label_     = t.eff_label;
}

// Seconds since boot, from the first field of /proc/uptime. On Android the
// SELinux sandbox blocks /proc/uptime, so fall back to sysinfo(2), which the
// kernel answers directly without a procfs node (uptime field is in seconds).
std::uint64_t Sampler::uptime_sec() const {
    // The clock /proc/uptime is printed from, without the file: asked every
    // tick, and answered without entering the kernel.
    timespec ts{};
    if (::clock_gettime(CLOCK_BOOTTIME, &ts) == 0 && ts.tv_sec > 0)
        return static_cast<std::uint64_t>(ts.tv_sec);
    struct ::sysinfo si{};
    if (::sysinfo(&si) == 0 && si.uptime > 0)
        return static_cast<std::uint64_t>(si.uptime);
    return 0;
}

// `fast` is accepted for signature parity with the Darwin backend, where the
// per-core clock sampler has a costly one-time IOReport init worth deferring.
// On Linux the clock is cheap sysfs/proc reads with no expensive first call,
// so there is nothing to skip and the frequency column can populate from tick
// one.
void Sampler::sample_cpu(CpuInfo& cpu, bool /*fast*/) {
    cpu.model = cpu_model_;
    cpu.logical = ncpu_;

    ++slow_tick_;
    // Android/Termux: /proc/stat is hidden by the SELinux sandbox. Flag it so
    // sample_procs can synthesize aggregate CPU from per-process deltas.
    std::string& text = file_buf_;
    cpu_stat_ok_ = stat_file_.read(text) && !text.empty();
    std::vector<CpuTimes> cores;
    cores.reserve(static_cast<std::size_t>(ncpu_));
    CpuTimes agg{};
    std::uint64_t agg_iowait = 0;
    std::size_t at = 0;
    while (at < text.size() && text.compare(at, 3, "cpu") == 0) {
        const std::size_t end = std::min(text.find('\n', at), text.size());
        const std::string_view line(text.data() + at, end - at);
        at = end + 1;
        const std::size_t tag = std::min(line.find(' '), line.size());   // "cpu", or "cpu7"
        std::array<std::uint64_t, 10> v{};
        const int n = sys::line_numbers(line.substr(tag), v);
        std::uint64_t idle = v[3] + v[4];  // idle + iowait
        std::uint64_t total = 0;
        for (int i = 0; i < n; ++i) total += v[static_cast<std::size_t>(i)];
        // user + nice; system + irq + softirq (a guest's time is in user already)
        CpuTimes t{idle, total, v[0] + v[1], v[2] + v[5] + v[6]};
        if (tag == 3) { agg = t; agg_iowait = v[4]; }
        else cores.push_back(t);
    }
    // Every task ever started, further down the same file: while it stands
    // still, sample_procs has no need to list /proc again.
    forks_ = 0;
    if (at < text.size()) (void)sys::line_value(std::string_view(text).substr(at), "processes ", forks_);

    // Busy fraction = 1 - Δidle/Δtotal across the interval. Both deltas are
    // clamped at zero: the kernel documents that per-cpu iowait (folded into
    // our idle) can DECREASE, and an unguarded u64 subtraction would wrap to
    // ~2^64 and paint a bogus 0%/100% frame.
    auto busy = [](CpuTimes now, CpuTimes prev) -> Ratio {
        std::uint64_t dt = now.total > prev.total ? now.total - prev.total : 0;
        std::uint64_t di = now.idle  > prev.idle  ? now.idle  - prev.idle  : 0;
        if (dt == 0) return Ratio{0};
        return Ratio{1.0 - static_cast<double>(di) / static_cast<double>(dt)};
    };

    if (!first_) {
        cpu.total = busy(agg, prev_total_);
        // iowait fraction of the interval — how long cores twiddled thumbs
        // waiting for block devices while runnable work existed.
        std::uint64_t dt = agg.total > prev_total_.total ? agg.total - prev_total_.total : 0;
        std::uint64_t dw = agg_iowait > prev_iowait_ ? agg_iowait - prev_iowait_ : 0;
        const auto part = [&](std::uint64_t now, std::uint64_t then) { return Ratio{now > then ? static_cast<double>(now - then) / static_cast<double>(dt) : 0.0}; };
        if (dt > 0) {
            cpu.iowait = Ratio{static_cast<double>(dw) / static_cast<double>(dt)};
            cpu.user   = part(agg.user, prev_total_.user);
            cpu.system = part(agg.system, prev_total_.system);
        }
    }
    prev_total_ = agg;
    prev_iowait_ = agg_iowait;

    cpu.cores.resize(cores.size());
    if (prev_cores_.size() != cores.size()) prev_cores_.assign(cores.size(), CpuTimes{});

    // Per-core clock. cpufreq is a DRIVER, not a guarantee: cloud VMs and
    // most virtualised guests expose no /sys/.../cpufreq tree at all (the CI
    // runners show exactly this), and some kernels ship cpuinfo_cur_freq
    // without scaling_cur_freq. Try the accurate source, then the alternate
    // sysfs name, then fall back to the per-cpu "cpu MHz" line in
    // /proc/cpuinfo, which x86 fills in even with no cpufreq driver bound.
    const std::vector<std::uint64_t> cpuinfo_hz =
        cpufreq_missing_ ? cpuinfo_mhz(cores.size()) : std::vector<std::uint64_t>{};
    bool any_cpufreq = false;

    // Open each core's cur_freq once and pread it per tick. Prefer
    // scaling_cur_freq, else cpuinfo_cur_freq; a core with neither stays -1.
    if (!cpufreq_missing_ && freq_fds_.size() != cores.size()) {
        freq_fds_.reset();
        for (std::size_t i = 0; i < cores.size(); ++i) {
            const std::string base = "/sys/devices/system/cpu/cpu" + std::to_string(i) + "/cpufreq/";
            const std::string sc = base + "scaling_cur_freq";
            freq_fds_.open(::access(sc.c_str(), R_OK) == 0 ? sc : base + "cpuinfo_cur_freq");
        }
    }
    char fbuf[32];

    for (std::size_t i = 0; i < cores.size(); ++i) {
        CpuCore& c = core_hist_[static_cast<int>(i)];
        if (!first_) c.usage = busy(cores[i], prev_cores_[i]);
        prev_cores_[i] = cores[i];

        const std::uint64_t khz = !cpufreq_missing_ && freq_fds_.read(i, fbuf) > 0
            ? throttle::parse_u64(fbuf) : throttle::kMissing;
        if (khz != throttle::kMissing) {
            c.freq = Hertz{khz * 1000};
            any_cpufreq = true;
        } else if (i < cpuinfo_hz.size() && cpuinfo_hz[i] > 0) {
            c.freq = Hertz{cpuinfo_hz[i]};
        }

        push_hist(c.history, c.hist_len, static_cast<float>(c.usage.v));
        cpu.cores[i] = c;
    }
    // Latch the "no cpufreq here" answer after the first full sweep, so we
    // stop paying two failed opens per core per tick on machines that will
    // never have the tree. Whether a cpufreq driver is bound is static.
    if (!cpufreq_missing_ && !any_cpufreq) cpufreq_missing_ = true;

    // Label each core with its cluster from the topology probed at startup.
    apply_topology(cpu);

    // When /proc/stat is readable, push the real aggregate here. On Android
    // (blocked) sample_procs computes cpu.total from per-process deltas and
    // pushes the ring itself, so we skip it to avoid seeding the graph with 0.
    if (cpu_stat_ok_) {
        push_hist(total_hist_, total_hist_len_, static_cast<float>(cpu.total.v));
    }
    cpu.total_history = total_hist_;
    cpu.total_hist_len = total_hist_len_;

    loadavg_ok_ = false;
    if (loadavg_file_.read(text)) {
        const char* c = text.c_str();
        int got = 0;
        for (char* end = nullptr; got < 3; ++got, c = end) {
            const double v = std::strtod(c, &end);
            if (end == c) break;
            cpu.loadavg[static_cast<std::size_t>(got)] = v;
        }
        loadavg_ok_ = got == 3;
        // "… 2/1234 56789": running/all tasks, and the last pid given out.
        last_pid_ = 0;
        if (const std::size_t slash = text.find('/'); loadavg_ok_ && slash != std::string::npos)
            if (const std::size_t gap = text.find(' ', slash); gap != std::string::npos)
                last_pid_ = static_cast<int>(std::strtol(text.c_str() + gap, nullptr, 10));
    }
    // /proc/loadavg is blocked on Android; sample_procs backfills a synthetic
    // load from the running-process count + total CPU once it has walked /proc.

    // Temperature — first CPU/package-ish thermal zone that answers. A gap in
    // the zone numbering (an unreadable or hot-unplugged zoneN) must not hide
    // the zones after it, so skip gaps instead of stopping at the first one.
    // acpitz is excluded: it is a firmware/EC estimate, not the die, and it
    // would mask the hwmon package sensor resolve_core_temps prefers.
    //
    // Which zone that is doesn't change, so it is looked for once (and again
    // now and then while there is none), and after that it is one read.
    if (!cpu_temp_probed_ || (cpu_temp_fd_.size() == 0 && slow_tick_ % 64 == 0)) {
        cpu_temp_probed_ = true;
        cpu_temp_fd_.reset();
        for (int z = 0; z < 16; ++z) {
            std::string base = "/sys/class/thermal/thermal_zone" + std::to_string(z);
            std::string type = trim(first_line(slurp((base + "/type").c_str())));
            if (type.empty()) continue;
            if (type.find("pkg") != std::string::npos || type.find("cpu") != std::string::npos ||
                type.find("coretemp") != std::string::npos) {
                if (first_line(slurp((base + "/temp").c_str())).empty()) continue;
                cpu_temp_fd_.open(base + "/temp");
                break;
            }
        }
    }
    if (cpu_temp_fd_.size() != 0) {
        char tbuf[32];
        if (cpu_temp_fd_.read(0, tbuf) > 0) cpu.temp_c = std::strtof(tbuf, nullptr) / 1000.0f;
        else cpu_temp_probed_ = false;   // it went away: look again
    }
}

// Thermal throttle. Probe once, keep the fds open, then each sample is one
// pread per slot (a few dozen on a desktop) and some integer math.
void Sampler::sample_throttle(CpuThrottle& out) {
    if (!throttle_probed_) {
        const auto read = [](const std::string& p) { return slurp((sysfs_root() + p).c_str()); };
        throttle_plan_ = throttle::probe(ncpu_, read);
        for (const auto& s : throttle_plan_.slots) throttle_fds_.open(sysfs_root() + s.path);
        throttle_now_.assign(throttle_plan_.slots.size(), throttle::kMissing);
        throttle_probed_ = true;
    }
    out = {};
    if (throttle_plan_.empty()) return;

    std::swap(throttle_prev_, throttle_now_);
    throttle_now_.resize(throttle_plan_.slots.size());
    char buf[32];
    for (std::size_t i = 0; i < throttle_now_.size(); ++i)
        throttle_now_[i] = throttle_fds_.read(i, buf) > 0 ? throttle::parse_u64(buf) : throttle::kMissing;

    if (throttle_prev_.size() == throttle_now_.size())
        throttle_window_.push(std::chrono::steady_clock::now(),
                              throttle::diff(throttle_plan_, throttle_prev_, throttle_now_));
    throttle::summarize(throttle_plan_, throttle_now_, out);
    const throttle::Delta w = throttle_window_.total();
    out.cpus = static_cast<int>(w.cpus);
    out.events = w.events;
    out.ms = w.ms;
}

}  // namespace rockbottom
