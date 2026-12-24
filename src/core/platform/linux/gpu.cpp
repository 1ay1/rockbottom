// collectors/gpu.cpp — GPU telemetry. Replaces nvtop.
//
// Three back-ends, tried in order and merged into one GpuInfo list:
//   • NVIDIA — `nvidia-smi` CSV queries (the only reliable source of SM %, temp,
//     power, clocks, fan, encoder/decoder on the proprietary driver) plus a
//     compute-apps query for per-process VRAM.
//   • AMD    — /sys/class/drm/card*/device: gpu_busy_percent, mem_info_vram_*,
//     hwmon for temp / power / fan, pp_dpm_sclk/mclk for clocks.
//   • Intel  — /sys/class/drm/card*/gt_act_freq_mhz + engine busy where exposed.
//
// Anything a vendor can't report stays at its sentinel and the pane omits it.
// nvidia-smi is only spawned if the binary exists AND an NVIDIA DRM card is
// present, so machines without one pay nothing.

#include "../../sampler.hpp"
#include "procfs.hpp"
#include "smi_stream.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <csignal>
#include <fcntl.h>
#include <poll.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;

namespace rockbottom {

using namespace procfs;
namespace fs = std::filesystem;

namespace {

// Resolve a helper binary to an ABSOLUTE path against a fixed allowlist of
// system directories. Returns empty if it isn't installed.
//
// SECURITY: this exists so the spawn below can use posix_spawn() rather than
// posix_spawnP(). posix_spawnP() resolves a bare name like "nvidia-smi"
// against the INHERITED PATH — and `rb` is routinely run under sudo. A
// writable directory earlier in a preserved PATH (sudo -E, or an env_keep
// rule for PATH) would then be arbitrary code execution as root, from a
// monitoring tool, on any machine with an NVIDIA card. sys_util.hpp's
// user_of() already refuses popen() for exactly this reason; spawning by
// bare name is the same hole wearing a different hat. It was also plainly
// inconsistent: nvidia_smi_exists() probes ABSOLUTE paths, then we execed a
// bare name that PATH could point somewhere else entirely.
//
// Unlike the getent call in user_of() we do NOT clear the environment here.
// getent needs nothing; nvidia-smi legitimately relies on the inherited env
// (LD_LIBRARY_PATH locating libnvidia-ml.so) inside containers and CUDA
// images, and blanking it would break GPU detection for those users. Once
// the executable itself is a trusted absolute path, passing our own env to
// it is just an ordinary exec.
std::string resolve_exe(const char* name) {
    if (name && name[0] == '/')
        return ::access(name, X_OK) == 0 ? std::string(name) : std::string{};
    static const char* const kDirs[] = {"/usr/bin/", "/bin/", "/usr/local/bin/"};
    for (const char* d : kDirs) {
        std::string p = std::string(d) + (name ? name : "");
        if (::access(p.c_str(), X_OK) == 0) return p;
    }
    return {};
}

// Spawn a program directly (no intermediate /bin/sh) and capture its stdout.
// stderr is redirected to /dev/null in the child, so callers no longer append
// a shell "2>/dev/null". Empty string on any failure. Going through posix_spawn
// instead of popen() eliminates the extra shell fork+exec that doubled the
// cost of every nvidia-smi invocation.
//
// Bounded on BOTH axes, because this runs forever on a long-lived monitor:
//
//  * TIME. A wedged GPU (driver in a bad state, a hung reset, an Xid storm)
//    leaves nvidia-smi blocked in uninterruptible sleep — a well-known
//    failure mode. A plain read-to-EOF would then block this worker for
//    ever: the GPU pane would freeze permanently, and because std::async's
//    future BLOCKS in its destructor, ~Sampler would hang too — so `q`
//    would never quit and the user would have to SIGKILL the monitor. We
//    poll against a deadline and SIGKILL the child if it overruns.
//  * SIZE. Output was appended with no cap. A helper that streams garbage
//    (or a wrong binary shadowing the name) could grow this string until the
//    box OOMs. nvidia-smi's real output here is a few KB.
constexpr std::size_t kMaxHelperOutput = 1u << 20;   // 1 MiB
constexpr int         kHelperTimeoutMs = 5000;

std::string run_argv(const char* const argv[]) {
    std::string out;
    if (!argv || !argv[0]) return out;
    const std::string exe = resolve_exe(argv[0]);
    if (exe.empty()) return out;

    // O_CLOEXEC matters here: collect_nvidia() runs THREE of these spawns
    // concurrently (query-gpu, query-compute-apps, pmon). Without it, child A
    // inherits child B's pipe write end, so B's read end never sees EOF until
    // A also exits — the fast queries would block on the slowest one, and a
    // child that outlives its sibling could wedge the read outright.
    // posix_spawn's dup2 action clears CLOEXEC on the target fd, so the
    // child's own stdout still works.
    int pipefd[2];
    if (::pipe2(pipefd, O_CLOEXEC) != 0) return out;

    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    // child stdout -> pipe write end; stderr -> /dev/null
    posix_spawn_file_actions_adddup2(&fa, pipefd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&fa, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&fa, pipefd[0]);
    posix_spawn_file_actions_addclose(&fa, pipefd[1]);

    pid_t pid = 0;
    int rc = ::posix_spawn(&pid, exe.c_str(), &fa, nullptr,
                           const_cast<char* const*>(argv), environ);
    posix_spawn_file_actions_destroy(&fa);
    ::close(pipefd[1]);   // parent keeps only the read end
    if (rc != 0) { ::close(pipefd[0]); return out; }

    const auto start = std::chrono::steady_clock::now();
    bool timed_out = false;
    char buf[4096];
    for (;;) {
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        const int left = kHelperTimeoutMs - static_cast<int>(elapsed);
        if (left <= 0) { timed_out = true; break; }

        struct pollfd pfd{pipefd[0], POLLIN, 0};
        const int pr = ::poll(&pfd, 1, left);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) { timed_out = true; break; }

        const ssize_t n = ::read(pipefd[0], buf, sizeof buf);
        if (n > 0) {
            if (out.size() + static_cast<std::size_t>(n) > kMaxHelperOutput) {
                out.append(buf, kMaxHelperOutput - out.size());
                timed_out = true;   // treat as runaway: kill and take what we have
                break;
            }
            out.append(buf, static_cast<std::size_t>(n));
            continue;
        }
        if (n == 0) break;                      // clean EOF
        if (errno == EINTR) continue;
        break;
    }
    ::close(pipefd[0]);

    // Always reap. On the timeout path the child is still running and would
    // otherwise become a zombie that accumulates once per sample forever.
    if (timed_out) ::kill(pid, SIGKILL);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (timed_out) out.clear();   // partial CSV parses into garbage metrics
    return out;
}

// Launch a program NOW and return a future for its stdout, so several
// independent nvidia-smi queries overlap instead of running back-to-back.
std::future<std::string> run_argv_async(std::vector<const char*> argv) {
    argv.push_back(nullptr);
    return std::async(std::launch::async,
                      [a = std::move(argv)] { return run_argv(a.data()); });
}

// Split a CSV line into trimmed fields.
std::vector<std::string> csv(const std::string& line) {
    std::vector<std::string> f;
    std::size_t i = 0;
    while (i <= line.size()) {
        std::size_t c = line.find(',', i);
        if (c == std::string::npos) c = line.size();
        f.push_back(trim(line.substr(i, c - i)));
        i = c + 1;
    }
    return f;
}

double num(const std::string& s) {
    if (s.empty() || s == "[N/A]" || s == "N/A") return 0;
    const double v = std::strtod(s.c_str(), nullptr);
    // strtod parses "inf"/"nan" — a driver or a crafted CSV emitting those
    // would put a non-finite value into a Ratio, the usage meter, and the
    // history rings, where it poisons min/max scaling and the verdict math.
    // A number we can't trust is 0, same as a missing field.
    return std::isfinite(v) ? v : 0.0;
}

bool has_nvidia_card() {
    for (int i = 0; i < 8; ++i) {
        std::string v = trim(first_line(slurp(
            "/sys/class/drm/card" + std::to_string(i) + "/device/vendor")));
        if (v == "0x10de") return true;
    }
    return false;
}

/// Every NVIDIA card has switched itself off (a laptop's, with nothing to
/// draw). Asking nvidia-smi would wake it, for watts.
bool nvidia_asleep() {
    bool any = false;
    for (int i = 0; i < 8; ++i) {
        const std::string dev = "/sys/class/drm/card" + std::to_string(i) + "/device/";
        if (trim(first_line(slurp(dev + "vendor"))) != "0x10de") continue;
        if (trim(first_line(slurp(dev + "power/runtime_status"))) != "suspended") return false;
        any = true;
    }
    return any;
}

bool nvidia_smi_exists() {
    return fs::exists("/usr/bin/nvidia-smi") || fs::exists("/bin/nvidia-smi") ||
           fs::exists("/usr/local/bin/nvidia-smi");
}

// ── NVIDIA ────────────────────────────────────────────────────────────────
// What is asked of nvidia-smi. Not every figure costs the same: the fan's
// speed and the power limit are each a round trip to the card's controller,
// together nine tenths of a reading (measured on an RTX 4060: 0.25 ms without
// them, 2.3 ms with). So they come last, and are left out until someone looks
// at them (Sampler::set_want_gpu_detail).
#define RB_SMI_FIELDS "name,utilization.gpu,memory.used,memory.total,temperature.gpu," \
                      "power.draw,clocks.sm,clocks.mem,utilization.encoder,utilization.decoder,pstate,driver_version"
constexpr const char* kSmiLean = "--query-gpu=" RB_SMI_FIELDS;
constexpr const char* kSmiQuery = "--query-gpu=" RB_SMI_FIELDS ",power.limit,fan.speed";
#undef RB_SMI_FIELDS

void collect_nvidia(std::vector<GpuInfo>& out, bool with_procs, bool detail, SmiStream* stream) {
    // Launch the two independent per-process queries FIRST (when needed) so
    // their subprocess latency overlaps the query-gpu fork + all parsing.
    // pmon is the slowest (~80ms), so kicking it off up front hides most of it
    // under everything else. Sequentially these cost ~150ms; overlapped the
    // wall time collapses to the single slowest fork.
    std::future<std::string> apps_fut, pmon_fut;
    if (with_procs) {
        apps_fut = run_argv_async({
            "nvidia-smi", "--query-compute-apps=pid,used_memory,name",
            "--format=csv,noheader,nounits"});
        pmon_fut = run_argv_async({"nvidia-smi", "pmon", "-c", "1"});
    }

    // Gauges come from one nvidia-smi left running in loop mode (~1ms of cpu
    // per sample instead of ~12ms per spawn). If it has nothing fresh yet
    // (first tick, or it's restarting), fall back to a one-shot run.
    // It asks for what is shown now: started anew when that changes.
    // Without a stream it is a one-shot run every time.
    if (static const std::string exe = resolve_exe("nvidia-smi"); stream && !exe.empty()) {
        std::vector<std::string> argv{exe, detail ? kSmiQuery : kSmiLean, "--format=csv,noheader,nounits", "-lms", "1000"};
        if (!stream->running() || stream->argv() != argv) {
            stream->stop();
            stream->start(std::move(argv));
        }
    }
    std::string res;
    if (!stream || !stream->latest(res, std::chrono::milliseconds(2500))) {
        const char* const q[] = {
            "nvidia-smi", stream || detail ? kSmiQuery : kSmiLean, "--format=csv,noheader,nounits", nullptr};
        res = run_argv(q);
    }
    if (res.empty()) return;

    std::size_t line_start = 0;
    while (line_start < res.size()) {
        std::size_t nl = res.find('\n', line_start);
        if (nl == std::string::npos) nl = res.size();
        std::string line = res.substr(line_start, nl - line_start);
        line_start = nl + 1;
        if (trim(line).empty()) continue;
        auto f = csv(line);
        if (f.size() < 12) continue;

        GpuInfo g;
        g.vendor = "NVIDIA";
        // The adapter name, perf-state and driver strings originate in the
        // GPU's VBIOS / the proprietary driver, not in rockbottom, and they
        // flow straight to the detail pane. Same data-boundary rule as a
        // process name: sanitize before anything else can render them. (The
        // per-process names below already go through sanitize_display.)
        g.name = sanitize_display(f[0]);
        g.usage = Ratio{num(f[1]) / 100.0};
        g.mem_used = Bytes{static_cast<std::uint64_t>(num(f[2])) * 1024 * 1024};
        g.mem_total = Bytes{static_cast<std::uint64_t>(num(f[3])) * 1024 * 1024};
        g.mem_usage = Ratio::of(g.mem_used, g.mem_total);
        g.temp_c = static_cast<float>(num(f[4]));
        g.power_w = num(f[5]);
        g.core_clock = Hertz{static_cast<std::uint64_t>(num(f[6])) * 1000000ull};
        g.mem_clock = Hertz{static_cast<std::uint64_t>(num(f[7])) * 1000000ull};
        g.enc_usage = Ratio{num(f[8]) / 100.0};
        g.dec_usage = Ratio{num(f[9]) / 100.0};
        g.pstate = sanitize_display(f[10]);
        g.driver = sanitize_display(f[11]);
        if (f.size() >= 14) {   // asked for, and so there
            g.power_limit_w = num(f[12]);
            g.fan_pct = f[13].empty() || f[13] == "[N/A]" ? -1 : static_cast<int>(num(f[13]));
        }
        out.push_back(std::move(g));
    }
    if (out.empty()) return;

    // Per-process VRAM + utilisation come from TWO extra nvidia-smi forks
    // (--query-compute-apps and `pmon -c 1`). pmon in particular is the single
    // most expensive thing the whole sampler does. The per-process app table
    // changes slowly and is secondary to the always-visible util/temp/vram
    // gauges, so the caller runs it on a slower cadence — skip both forks when
    // with_procs is false.
    if (!with_procs) return;

    // (games, browsers, compositors, video players) — the compute-apps query
    // alone misses every non-CUDA GPU user, which is most of them on a desktop.
    // Attribute to the first GPU since these free queries don't name the card.
    auto& procs = out.front().procs;
    auto ingest_apps = [&](std::string apps, char type) {
        std::size_t ls = 0;
        while (ls < apps.size()) {
            std::size_t nl = apps.find('\n', ls);
            if (nl == std::string::npos) nl = apps.size();
            std::string line = apps.substr(ls, nl - ls);
            ls = nl + 1;
            if (trim(line).empty()) continue;
            auto f = csv(line);
            if (f.size() < 3) continue;
            const int pid = static_cast<int>(num(f[0]));
            if (pid <= 0) continue;
            const std::uint64_t mem =
                static_cast<std::uint64_t>(num(f[1])) * 1024 * 1024;
            // The name field is a full path/cmdline — keep the basename word.
            // The options go first: they may well have paths in them
            // (chrome's end in /dev/dri/renderD128).
            std::string n = f[2];
            n = n.substr(0, n.find(" -"));
            auto slash = n.find_last_of('/');
            if (slash != std::string::npos) n = n.substr(slash + 1);
            auto sp = n.find(' ');
            if (sp != std::string::npos) n = n.substr(0, sp);
            // Merge: a pid can appear in BOTH lists (uses compute AND graphics)
            // — keep one row, sum VRAM, mark type 'B'.
            auto it = std::find_if(procs.begin(), procs.end(),
                                   [&](const GpuProc& g) { return g.pid == pid; });
            if (it != procs.end()) {
                it->mem = Bytes{it->mem.value + mem};
                if (it->type != type) it->type = 'B';
                if (it->name.empty() && !n.empty()) it->name = sanitize_display(n);
            } else {
                GpuProc gp;
                gp.pid = pid;
                gp.mem = Bytes{mem};
                gp.name = sanitize_display(n);   // process-supplied name — untrusted
                gp.type = type;
                procs.push_back(std::move(gp));
            }
        }
    };
    ingest_apps(apps_fut.valid() ? apps_fut.get() : std::string{}, 'C');
    // NOTE: --query-accounted-apps is deliberately NOT ingested. It lists
    // accounting records — including apps that ALREADY EXITED — and every
    // currently-running compute app appears in BOTH lists, so summing the two
    // double-counted live VRAM and resurrected dead pids in the table.
    // Graphics apps aren't a --query-*; nvidia-smi lists them in the process
    // table. pmon (below) is the reliable per-process source and also carries
    // sm/enc/dec utilisation, so fold graphics + util in from a single pmon
    // sample.

    // ── nvidia-smi pmon: one sample, per-process sm%/mem/enc/dec ────────────
    // Columns: gpu pid type sm mem enc dec [jpg ofa] command. Older drivers
    // omit the trailing engines; parse defensively by header where possible.
    {
        std::string pm = pmon_fut.valid() ? pmon_fut.get() : std::string{};
        std::size_t ls = 0;
        while (ls < pm.size()) {
            std::size_t nl = pm.find('\n', ls);
            if (nl == std::string::npos) nl = pm.size();
            std::string line = pm.substr(ls, nl - ls);
            ls = nl + 1;
            std::string t = trim(line);
            if (t.empty() || t[0] == '#') continue;   // header/comment rows
            // Whitespace-split.
            std::vector<std::string> col;
            std::size_t i = 0;
            while (i < t.size()) {
                while (i < t.size() && std::isspace((unsigned char)t[i])) ++i;
                std::size_t j = i;
                while (j < t.size() && !std::isspace((unsigned char)t[j])) ++j;
                if (j > i) col.push_back(t.substr(i, j - i));
                i = j;
            }
            if (col.size() < 4) continue;
            const int pid = static_cast<int>(num(col[1]));
            if (pid <= 0) continue;   // '-' pids (idle) parse to 0
            const char ptype = col.size() > 2 && !col[2].empty() ? col[2][0] : '?';
            // sm mem enc dec are cols 3..6 on the common layout; '-' -> 0.
            auto pc = [&](std::size_t k) -> double {
                return k < col.size() && col[k] != "-" ? num(col[k]) / 100.0 : 0;
            };
            const double sm = pc(3), enc = pc(5), dec = pc(6);
            // pmon col 4 = fb (framebuffer) MB used by this pid — the only
            // VRAM source for graphics apps that never hit a --query list.
            const std::uint64_t fb_mb =
                col.size() > 4 && col[4] != "-"
                    ? static_cast<std::uint64_t>(num(col[4])) : 0;
            std::string cmd = col.empty() ? "" : col.back();
            auto it = std::find_if(procs.begin(), procs.end(),
                                   [&](const GpuProc& g) { return g.pid == pid; });
            if (it == procs.end()) {
                GpuProc gp;
                gp.pid = pid;
                gp.name = sanitize_display(cmd);   // process-supplied — untrusted
                gp.type = ptype == 'C' || ptype == 'G' ? ptype : '?';
                procs.push_back(std::move(gp));
                it = std::prev(procs.end());
            }
            it->sm = Ratio{sm};
            it->enc = Ratio{enc};
            it->dec = Ratio{dec};
            it->has_util = true;
            if (it->mem.value == 0 && fb_mb)
                it->mem = Bytes{fb_mb * 1024 * 1024};
            if (it->name.empty()) it->name = sanitize_display(cmd);
            if (it->type == '?' && (ptype == 'C' || ptype == 'G')) it->type = ptype;
        }
    }
}

// ── AMD (amdgpu sysfs) ──────────────────────────────────────────────────────
std::uint64_t read_u64(const std::string& path) {
    std::string s = trim(first_line(slurp(path)));
    return s.empty() ? 0 : std::strtoull(s.c_str(), nullptr, 10);
}

// Parse the active clock ("N: 1234Mhz *") from pp_dpm_sclk/mclk.
std::uint64_t active_clock_mhz(const std::string& path) {
    std::string s = slurp(path);
    std::size_t star = s.find('*');
    if (star == std::string::npos) return 0;
    std::size_t nl = s.rfind('\n', star);
    std::size_t begin = nl == std::string::npos ? 0 : nl + 1;
    std::string line = s.substr(begin, star - begin);
    // e.g. "1: 1234Mhz"
    std::size_t colon = line.find(':');
    if (colon != std::string::npos) line = line.substr(colon + 1);
    // Casting a non-finite double to uint64_t is undefined behaviour, and this
    // value comes from driver-supplied sysfs (maskable in a container). Clamp
    // to a real, non-negative number before the cast.
    const double v = std::strtod(trim(line).c_str(), nullptr);
    return (std::isfinite(v) && v > 0) ? static_cast<std::uint64_t>(v) : 0;
}

void collect_amd(std::vector<GpuInfo>& out) {
    for (int i = 0; i < 8; ++i) {
        std::string dev = "/sys/class/drm/card" + std::to_string(i) + "/device";
        std::string vendor = trim(first_line(slurp(dev + "/vendor")));
        if (vendor != "0x1002") continue;                 // AMD PCI vendor
        if (!fs::exists(dev + "/gpu_busy_percent")) continue;

        GpuInfo g;
        g.vendor = "AMD";
        g.drm_card = i;
        // product_name comes from the kernel's amdgpu driver / the card's VBIOS
        // and reaches the detail pane; sanitize at the data boundary like every
        // other displayed string (a masked/crafted sysfs in a container is the
        // exact case the control-code filter exists for).
        g.name = sanitize_display(trim(first_line(slurp(dev + "/product_name"))));
        if (g.name.empty()) g.name = "AMD GPU";
        g.driver = sanitize_display(trim(first_line(slurp("/sys/module/amdgpu/version"))));
        std::string busy = trim(first_line(slurp(dev + "/gpu_busy_percent")));
        g.usage = Ratio{num(busy) / 100.0};
        g.mem_used = Bytes{read_u64(dev + "/mem_info_vram_used")};
        g.mem_total = Bytes{read_u64(dev + "/mem_info_vram_total")};
        g.mem_usage = Ratio::of(g.mem_used, g.mem_total);
        g.core_clock = Hertz{active_clock_mhz(dev + "/pp_dpm_sclk") * 1000000ull};
        g.mem_clock = Hertz{active_clock_mhz(dev + "/pp_dpm_mclk") * 1000000ull};

        // hwmon: temp1_input (millideg), power1_average (microwatt), fan.
        // error_code iterator: hwmon/ may not exist at all (VMs, containers,
        // render-node passthrough) and the throwing overload would escape the
        // sampler thread as filesystem_error → std::terminate.
        std::error_code hec;
        for (const auto& e : fs::directory_iterator(dev + "/hwmon",
                                                    fs::directory_options::skip_permission_denied, hec)) {
            std::string h = e.path().string();
            std::uint64_t t = read_u64(h + "/temp1_input");
            if (t) g.temp_c = static_cast<float>(t) / 1000.0f;
            std::uint64_t p = read_u64(h + "/power1_average");
            if (p) g.power_w = static_cast<double>(p) / 1e6;
            std::uint64_t cap = read_u64(h + "/power1_cap");
            if (cap) g.power_limit_w = static_cast<double>(cap) / 1e6;
            std::uint64_t f1 = read_u64(h + "/fan1_input");
            std::uint64_t fmax = read_u64(h + "/fan1_max");
            if (f1 && fmax) g.fan_pct = static_cast<int>(f1 * 100 / fmax);
            break;
        }
        out.push_back(std::move(g));
    }
}

// ── Intel (i915) ────────────────────────────────────────────────────────────
void collect_intel(std::vector<GpuInfo>& out) {
    for (int i = 0; i < 8; ++i) {
        std::string card = "/sys/class/drm/card" + std::to_string(i);
        std::string dev = card + "/device";
        std::string vendor = trim(first_line(slurp(dev + "/vendor")));
        if (vendor != "0x8086") continue;                 // Intel PCI vendor
        if (!fs::exists(card + "/gt_act_freq_mhz")) continue;

        GpuInfo g;
        g.vendor = "Intel";
        g.name = "Intel GPU";
        g.driver = sanitize_display(trim(first_line(slurp("/sys/module/i915/version"))));
        g.core_clock = Hertz{read_u64(card + "/gt_act_freq_mhz") * 1000000ull};
        // i915 doesn't export a simple busy% in sysfs; leave usage at 0 so the
        // pane shows clocks + whatever hwmon gives us rather than a fake load.
        // error_code iterator: hwmon/ may be absent entirely (see AMD note).
        std::error_code hec;
        for (const auto& e : fs::directory_iterator(dev + "/hwmon",
                                                    fs::directory_options::skip_permission_denied, hec)) {
            std::string h = e.path().string();
            std::uint64_t t = read_u64(h + "/temp1_input");
            if (t) g.temp_c = static_cast<float>(t) / 1000.0f;
            break;
        }
        out.push_back(std::move(g));
    }
}

// ── Mobile GPUs (Android, SBCs) ─────────────────────────────────────────────
// Mali (mali_kbase) and Adreno (kgsl) are platform devices, not DRM cards, so
// the walk above never finds them. Android's sandbox hides most of their
// nodes but usually leaves the clock and memory readable.
constexpr const char* kMaliDev = "/sys/class/misc/mali0/device";
constexpr const char* kKgslDev = "/sys/class/kgsl/kgsl-3d0";

bool has_mobile_gpu() {
    return !slurp(std::string(kMaliDev) + "/cur_freq").empty() ||
           !slurp(std::string(kMaliDev) + "/total_gpu_mem").empty() ||
           !slurp(std::string(kKgslDev) + "/gpuclk").empty() ||
           !slurp(std::string(kKgslDev) + "/gpu_busy_percentage").empty();
}

void collect_mobile(std::vector<GpuInfo>& out, std::uint64_t ram_total) {
    const std::string mali = kMaliDev, kgsl = kKgslDev;
    if (const std::string f = trim(first_line(slurp(mali + "/cur_freq"))); !f.empty() ||
        !slurp(mali + "/total_gpu_mem").empty()) {
        GpuInfo g;
        g.vendor = "ARM";
        g.name = "Mali GPU";
        // "Mali-G78 10 cores r1p1 0x9091" when the sandbox allows it
        if (const std::string info = trim(first_line(slurp(mali + "/gpuinfo"))); !info.empty()) {
            const std::size_t sp = info.find(' ');
            g.name = sanitize_display(info.substr(0, sp));
            if (sp != std::string::npos) g.cores = std::atoi(info.c_str() + sp + 1);
        }
        g.unified = true;
        if (!f.empty()) g.core_clock = Hertz{std::strtoull(f.c_str(), nullptr, 10) * 1000ull};  // kHz
        // "utilization" is busy %, when readable
        const std::string u = trim(first_line(slurp(mali + "/utilization")));
        g.usage_known = !u.empty();
        if (g.usage_known) g.usage = Ratio{std::clamp(std::atof(u.c_str()) / 100.0, 0.0, 1.0)};
        const std::uint64_t used = read_u64(mali + "/total_gpu_mem");
        g.mem_used = Bytes{used};
        g.mem_total = Bytes{ram_total};
        if (ram_total) g.mem_usage = Ratio{std::min(1.0, double(used) / double(ram_total))};
        out.push_back(std::move(g));
    }
    if (const std::string busy = trim(first_line(slurp(kgsl + "/gpu_busy_percentage")));
        !busy.empty() || !slurp(kgsl + "/gpuclk").empty()) {
        GpuInfo g;
        g.vendor = "Qualcomm";
        g.name = "Adreno GPU";
        if (const std::string m = trim(first_line(slurp(kgsl + "/gpu_model"))); !m.empty())
            g.name = sanitize_display(m);
        g.unified = true;
        g.usage_known = !busy.empty();
        // "42 %"
        if (g.usage_known) g.usage = Ratio{std::clamp(std::atof(busy.c_str()) / 100.0, 0.0, 1.0)};
        g.core_clock = Hertz{read_u64(kgsl + "/gpuclk")};  // Hz
        if (const std::uint64_t t = read_u64(kgsl + "/temp")) g.temp_c = static_cast<float>(t) / 1000.0f;
        g.mem_total = Bytes{ram_total};
        out.push_back(std::move(g));
    }
}

// ── DRM fdinfo: per-process VRAM + engine time (AMD, Intel, any modern DRM) ──
// The kernel exposes each process's GPU usage through /proc/<pid>/fdinfo/<fd>
// on any open DRM device. Keys of interest (present since ~5.14, universal on
// amdgpu/i915/xe):
//   drm-driver: amdgpu | i915 | ...
//   drm-memory-vram / drm-total-vram: bytes of VRAM this fd holds
//   drm-engine-<class>: nanoseconds of engine time (cumulative)
// One process opens the DRM node many times (many fds) — we take the MAX vram
// across its fds (they alias the same allocation), not the sum. This is how
// nvtop attributes AMD/Intel apps, and it needs no root.
struct FdinfoProc {
    std::uint64_t vram = 0;
    std::uint64_t gfx_ns = 0;   // summed engine-time across classes
    std::uint64_t starttime = 0; // /proc/pid/stat field 22; guards pid reuse
    std::string name;
};

std::uint64_t proc_starttime(const std::filesystem::path& proc_dir) {
    const std::string stat = slurp((proc_dir / "stat").string());
    const std::size_t rp = stat.rfind(')');
    if (rp == std::string::npos || rp + 2 >= stat.size()) return 0;

    // The stream begins at field 3 (state); starttime is field 22.
    std::istringstream fields(stat.substr(rp + 2));
    std::string token;
    for (int field = 3; field <= 22; ++field)
        if (!(fields >> token)) return 0;
    char* end = nullptr;
    const auto value = std::strtoull(token.c_str(), &end, 10);
    return end != token.c_str() && *end == '\0' ? value : 0;
}

void scan_drm_fdinfo(const std::string& driver_match,
                     std::map<int, FdinfoProc>& acc) {
    std::error_code ec;
    for (const auto& pe : fs::directory_iterator("/proc", ec)) {
        if (ec) break;
        const std::string base = pe.path().filename().string();
        if (base.empty() || !std::isdigit((unsigned char)base[0])) continue;
        const int pid = std::atoi(base.c_str());
        if (pid <= 0) continue;
        const std::uint64_t starttime = proc_starttime(pe.path());
        if (starttime == 0) continue;
        const std::string fddir = pe.path().string() + "/fdinfo";
        std::error_code ec2;
        auto dir = fs::directory_iterator(fddir, fs::directory_options::skip_permission_denied, ec2);
        if (ec2) continue;
        FdinfoProc found;
        bool matched = false;
        for (const auto& fe : dir) {
            std::string body = slurp(fe.path().string());
            if (body.find("drm-driver") == std::string::npos) continue;
            if (body.find(driver_match) == std::string::npos) continue;
            matched = true;
            // Parse the small key: value block line by line.
            std::uint64_t vram = 0, eng = 0;
            std::size_t p = 0;
            while (p < body.size()) {
                std::size_t nl = body.find('\n', p);
                if (nl == std::string::npos) nl = body.size();
                std::string_view ln(body.data() + p, nl - p);
                p = nl + 1;
                auto starts = [&](const char* k) {
                    return ln.size() > std::strlen(k) &&
                           ln.compare(0, std::strlen(k), k) == 0;
                };
                auto val_u64 = [&]() -> std::uint64_t {
                    std::size_t c = ln.find(':');
                    if (c == std::string::npos) return 0;
                    return std::strtoull(std::string(ln.substr(c + 1)).c_str(), nullptr, 10);
                };
                if (starts("drm-memory-vram") || starts("drm-total-vram"))
                    vram = std::max(vram, val_u64() * 1024);   // reported in KiB
                else if (starts("drm-engine-"))
                    eng += val_u64();
            }
            found.vram = std::max(found.vram, vram);
            found.gfx_ns += eng;
        }
        if (!matched) continue;
        if (found.name.empty())
            found.name = sanitize_display(trim(first_line(slurp(pe.path().string() + "/comm"))));
        found.starttime = proc_starttime(pe.path());
        // Re-read the identity after the fd walk. If the process vanished or
        // the kernel recycled its pid meanwhile, `found` may contain fdinfo
        // from the old process and must not be attributed to the new one.
        if (found.starttime == starttime) acc[pid] = found;
    }
}

}  // namespace

SmiStream& Sampler::smi_stream() {
    if (!smi_holder_)
        smi_holder_ = {new SmiStream, [](SmiStream* s) { delete s; }};
    return *smi_holder_;
}

void Sampler::sample_gpu(std::vector<GpuInfo>& gpus, bool with_procs) {
    // Carry the previous per-process app table over a base-only refresh: the
    // expensive per-process forks (nvidia pmon, DRM fdinfo walk) run on a
    // slower cadence, so on the ticks we skip them the panel keeps showing the
    // last-known apps rather than flickering empty. Keyed by GPU name.
    std::vector<std::pair<std::string, std::vector<GpuProc>>> prev_procs;
    const bool watch = gpu_use_.load(std::memory_order_relaxed) == GpuUse::Watch;
    std::vector<GpuInfo> dozing;   // an NVIDIA card left asleep, as last seen but idle
    if (!watch && nvidia_asleep())
        for (GpuInfo g : gpus)
            if (g.vendor == "NVIDIA") {
                g.usage = g.enc_usage = g.dec_usage = {};
                g.power_w = 0;
                g.temp_c = 0;
                g.core_clock = g.mem_clock = {};
                dozing.push_back(std::move(g));
            }
    if (!with_procs)
        for (auto& g : gpus)
            if (!g.procs.empty()) prev_procs.emplace_back(g.name, std::move(g.procs));
    gpus.clear();

    // FAST PATH: probe for any supported GPU (NVIDIA smi, or an AMD/Intel DRM
    // card) exactly ONCE and cache the verdict. On machines with none — phones
    // (Mali/Adreno), headless boxes, VMs — the AMD+Intel DRM directory walks
    // would otherwise run every single tick and find nothing, burning CPU that
    // scales up as the refresh rate rises. Static init is thread-safe (this
    // collector only runs on the sampler thread anyway).
    static const bool have_nvidia = nvidia_smi_exists() && has_nvidia_card();
    static const bool have_mobile = has_mobile_gpu();
    static const bool have_gpu = [] {
        if (have_nvidia || have_mobile) return true;
        std::error_code ec;
        for (int i = 0; i < 8; ++i) {
            std::string dev = "/sys/class/drm/card" + std::to_string(i) + "/device";
            if (fs::exists(dev + "/gpu_busy_percent", ec)) return true;  // amdgpu
            if (fs::exists(dev + "/gt_act_freq_mhz", ec)) return true;   // i915/xe
        }
        return false;
    }();
    if (!have_gpu) return;

    if (!dozing.empty()) gpus = std::move(dozing);
    else if (have_nvidia && (watch || !nvidia_asleep()))
        collect_nvidia(gpus, with_procs, want_gpu_detail_.load(std::memory_order_relaxed), watch ? &smi_stream() : nullptr);
    collect_amd(gpus);
    collect_intel(gpus);
    if (have_mobile) collect_mobile(gpus, ram_total_.value);

    // AMD / Intel per-process VRAM via DRM fdinfo (nvidia already has its own
    // apps list from pmon/query). Attribute to the first matching-vendor GPU.
    // Skipped on a base-only tick — the /proc/*/fdinfo walk is O(all pids).
    for (auto& g : gpus) {
        if (!with_procs) break;
        if (g.vendor != "AMD" && g.vendor != "Intel") continue;
        if (!g.procs.empty()) continue;
        const char* drv = g.vendor == "AMD" ? "amdgpu" : "i915";
        std::map<int, FdinfoProc> acc;
        scan_drm_fdinfo(drv, acc);
        if (acc.empty() && g.vendor == "Intel") { scan_drm_fdinfo("xe", acc); }

        // Turn the MONOTONIC per-pid engine-time counter (gfx_ns) into a live
        // busy fraction: (Δengine_ns / Δwall_ns), clamped to 0..1. Without this
        // every process reads 0% and the "busiest process first" sort below is
        // dead. Diff against the previous per-process tick stored per pid.
        const auto now = std::chrono::steady_clock::now();
        std::unordered_map<int, GpuFdinfoPrev> next_prev;
        for (auto& [pid, fp] : acc) {
            if (fp.vram == 0 && fp.gfx_ns == 0) continue;
            GpuProc gp;
            gp.pid = pid;
            gp.name = fp.name;
            gp.mem = Bytes{fp.vram};
            gp.type = 'G';
            if (auto it = gpu_fdinfo_prev_.find(pid);
                it != gpu_fdinfo_prev_.end() &&
                it->second.starttime == fp.starttime) {
                const std::uint64_t prev_ns = it->second.gfx_ns;
                const double wall_ns = std::chrono::duration<double, std::nano>(
                                           now - it->second.sampled_at).count();
                // Guard a counter reset (driver reload / context recreation)
                // and a zero/absent interval. Process identity is checked above
                // so a recycled pid cannot inherit the old process's baseline.
                if (fp.gfx_ns >= prev_ns && wall_ns > 1e6) {
                    const double busy = static_cast<double>(fp.gfx_ns - prev_ns) / wall_ns;
                    gp.sm = Ratio{std::clamp(busy, 0.0, 1.0)};
                    gp.has_util = true;
                }
            }
            next_prev[pid] = GpuFdinfoPrev{fp.starttime, fp.gfx_ns, now};
            g.procs.push_back(std::move(gp));
        }
        gpu_fdinfo_prev_ = std::move(next_prev);   // forget pids that vanished
        break;   // one integrated/discrete card owns the fdinfo attribution
    }

    // On a base-only refresh, restore the per-process table we stashed above
    // so the app list persists between the slower per-process ticks.
    if (!with_procs)
        for (auto& g : gpus)
            for (auto& [name, ps] : prev_procs)
                if (g.procs.empty() && g.name == name) { g.procs = std::move(ps); break; }

    // Attach rolling history per GPU index (survives across ticks).
    //
    // Drop rings for indices beyond the CURRENT gpu count first. The map is
    // keyed by position in the list, and that list shrinks for real: an eGPU
    // unplugged, a VFIO passthrough card bound away from the host, a
    // driver-reset card that vanishes from nvidia-smi for a few ticks. A stale
    // ring is not just wasted memory — if a card comes back at a DIFFERENT
    // index, it would inherit some other card's history and draw a graph that
    // never happened.
    for (auto it = gpu_hist_.begin(); it != gpu_hist_.end(); )
        it = static_cast<std::size_t>(it->first) < gpus.size()
                 ? std::next(it) : gpu_hist_.erase(it);
    for (auto it = gpu_hist_len_.begin(); it != gpu_hist_len_.end(); )
        it = static_cast<std::size_t>(it->first) < gpus.size()
                 ? std::next(it) : gpu_hist_len_.erase(it);

    for (std::size_t i = 0; i < gpus.size(); ++i) {
        int idx = static_cast<int>(i);
        auto& rings = gpu_hist_[idx];
        int& len = gpu_hist_len_[idx];
        push_hist2(rings.first, rings.second, len, static_cast<float>(gpus[i].usage.v), static_cast<float>(gpus[i].mem_usage.v));
        gpus[i].util_history = rings.first;
        gpus[i].mem_history = rings.second;
        gpus[i].hist_len = len;
        gpus[i].mem_hist_len = len;

        // Keep the top GPU processes. Sort by live GPU-compute % first (the
        // apps actually working the card), then by VRAM held — so a busy
        // process outranks a big-but-idle one, and idle VRAM hogs still show.
        auto& ps = gpus[i].procs;
        std::sort(ps.begin(), ps.end(), [](const GpuProc& a, const GpuProc& b) {
            const double au = a.has_util ? a.sm.v : -1;
            const double bu = b.has_util ? b.sm.v : -1;
            if ((au > 0.005) != (bu > 0.005)) return au > bu;   // any-work first
            if (std::abs(au - bu) > 0.01)     return au > bu;    // then by work
            return a.mem.value > b.mem.value;                    // then by VRAM
        });
        if (ps.size() > 16) ps.resize(16);
    }
}

void Sampler::sample_apu() {
    if (!apu_probed_) {
        apu_probed_ = true;
        // Card numbering is not stable (simpledrm often takes card0), and a
        // discrete Radeon's format-1 table is no APU layout, so try each.
        for (int i = 0; i < 8; ++i) {
            const std::string dev = "/sys/class/drm/card" + std::to_string(i) + "/device";
            if (trim(first_line(slurp(dev + "/vendor"))) != "0x1002") continue;
            if (!gpu_metrics::layout_of(slurp(dev + "/gpu_metrics"))) continue;
            const std::string mp1 = dev + "/ip_discovery/die/0/MP1/0/";
            const auto field = [&](const char* f) { return std::atoi(trim(slurp(mp1 + f)).c_str()); };
            apu_card_ = i;
            apu_path_ = dev + "/gpu_metrics";
            apu_smu_  = gpu_metrics::smu_path_of(field("major"), field("minor"), field("revision"));
            break;
        }
    }
    apu_prev_ = std::move(apu_now_);
    apu_now_ = apu_card_ < 0 ? std::nullopt : gpu_metrics::decode(slurp(apu_path_), apu_smu_);
    apu_causes_ = apu_now_ ? gpu_metrics::throttle_causes(*apu_now_, apu_prev_, apu_smu_) : 0;
}

}  // namespace rockbottom
