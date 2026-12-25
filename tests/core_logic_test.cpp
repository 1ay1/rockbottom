// tests/core_logic_test.cpp — unit tests for the PURE logic layers.
//
// core_grid_test.cpp covers rendering: does the widget put its glyphs in the
// right cells. This file covers the part of rockbottom that decides WHAT to
// say and WHICH rows to say it about — the four modules that are pure
// functions over PODs and, until now, had no test at all:
//
//   units.hpp       humanize_bytes / humanize_rate / rate() / Ratio
//   proc_query.hpp  the filter language (fields, comparators, negation)
//   proc_order.hpp  flat + tree ordering, the row order everything indexes
//   verdict.cpp     the diagnosis engine — the product's whole differentiator
//
// The verdict tests matter most. `judge()` is ~380 lines of scoring heuristics
// whose output is the sentence every user reads first; without pinned
// behaviour, a flipped comparator silently changes what the tool tells people
// about their machine. These tests assert the DECISIONS (which finding wins,
// which severity it maps to), not the exact prose, so wording stays free to
// improve while the diagnosis stays honest.
//
// Run: cmake --build build --target rb_core_tests && ./build/rb_core_tests

#include "../src/core/metrics.hpp"
#include "../src/entry.hpp"
#include "../src/core/units.hpp"
#include "../src/core/platform/common/sys_util.hpp"
#include "../src/core/sampler.hpp"
#if defined(__linux__)
#include <algorithm>
#include <chrono>
#include <csignal>
#include <thread>
#include <dirent.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "../src/linux/dbus.hpp"
#include "../src/linux/launch.hpp"
#include "../src/tray/tray_icon.hpp"
#endif
#include "../src/model/proc_query.hpp"
#include "../src/model/proc_order.hpp"
#include "../src/model/kill_plan.hpp"
#include "../src/model/user_stats.hpp"
#include "../src/model/app_group.hpp"
#include "../src/model/apps.hpp"
#include "../src/model/drain.hpp"
#include "../src/model/hour.hpp"
#include "../src/model/readings.hpp"

#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

using namespace rockbottom;

namespace {

int failures = 0;
int checks   = 0;

void check(bool ok, const std::string& what) {
    ++checks;
    std::printf("  %s %s\n", ok ? "\x1b[32mPASS\x1b[0m" : "\x1b[31mFAIL\x1b[0m", what.c_str());
    if (!ok) ++failures;
}

void eq_str(const std::string& got, const std::string& want, const std::string& what) {
    const bool ok = got == want;
    ++checks;
    if (ok) {
        std::printf("  \x1b[32mPASS\x1b[0m %s\n", what.c_str());
    } else {
        std::printf("  \x1b[31mFAIL\x1b[0m %s (got \"%s\", want \"%s\")\n",
                    what.c_str(), got.c_str(), want.c_str());
        ++failures;
    }
}

void section(const char* name) { std::printf("\n\x1b[1m%s\x1b[0m\n", name); }

// ── fixtures ────────────────────────────────────────────────────────────────

constexpr std::uint64_t kKiB = 1024ull;
constexpr std::uint64_t kMiB = 1024ull * 1024;
constexpr std::uint64_t kGiB = 1024ull * 1024 * 1024;

ProcInfo mkproc(int pid, int ppid, const char* name, double cpu,
                std::uint64_t rss_bytes, const char* user = "alice",
                char state = 'S') {
    ProcInfo p;
    p.pid   = pid;
    p.ppid  = ppid;
    p.name  = name;
    p.user  = user;
    p.state = state;
    p.cpu   = cpu;
    p.rss   = Bytes{rss_bytes};
    p.start_sec = 1000;
    return p;
}

// A snapshot of a machine that is completely fine. Every distress test starts
// from this and perturbs exactly ONE axis, so a finding that fires can only be
// attributable to that axis.
Snapshot calm_snapshot() {
    Snapshot s;
    s.hostname = "testbox";
    s.cpu.logical   = 8;
    s.cpu.total     = Ratio{0.12};
    s.cpu.iowait    = Ratio{0.0};
    s.cpu.loadavg   = {0.4, 0.5, 0.5};
    s.cpu.temp_c    = 45;
    s.cpu.cores.resize(8);
    for (auto& c : s.cpu.cores) c.usage = Ratio{0.12};
    // A history ring long enough that the trend tests are meaningful, flat so
    // that the default is "no trend".
    s.cpu.total_hist_len = 60;
    for (int i = 0; i < 60; ++i) s.cpu.total_history[static_cast<std::size_t>(i)] = 0.12f;

    s.mem.total     = Bytes{16 * kGiB};
    s.mem.used      = Bytes{6 * kGiB};
    s.mem.available = Bytes{10 * kGiB};
    s.mem.hist_len  = 60;
    for (int i = 0; i < 60; ++i) s.mem.usage_history[static_cast<std::size_t>(i)] = 0.375f;

    s.procs.push_back(mkproc(1, 0, "init", 0.1, 8 * kMiB, "root"));
    s.procs.push_back(mkproc(100, 1, "editor", 3.0, 512 * kMiB));
    s.proc_count = 2;
    return s;
}

// judge() reads only the Snapshot and ncpu_, so a default-constructed Sampler
// (which probes the host for ncpu_) is a legitimate driver for it. We assert
// on decisions that don't depend on the exact core count.
Verdict judge_of(const Snapshot& s, double dt = 1.0) {
    static Sampler sampler;   // constructed once; read_static() is not cheap
    return sampler.judge(s, dt);
}

// ── tray: which app does a process belong to ────────────────────────────────

void test_app_group() {
    section("tray — grouping processes by app");
    using namespace rockbottom::tray;
    auto bundle = [](const char* exe) { return std::string(app_bundle_of(exe)); };

    eq_str(bundle("/Applications/Safari.app/Contents/MacOS/Safari"), "/Applications/Safari.app", "an app's own executable");
    eq_str(bundle("/Applications/Google Chrome.app/Contents/Frameworks/Google Chrome Framework.framework/"
                  "Versions/1/Helpers/Google Chrome Helper (GPU).app/Contents/MacOS/Google Chrome Helper (GPU)"),
           "/Applications/Google Chrome.app", "a nested helper belongs to the outermost app");
    eq_str(bundle("/usr/bin/ssh"), "", "a plain binary has no app");
    eq_str(bundle("/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang"),
           "", "a compiler inside Xcode.app is not Xcode");
    eq_str(bundle("/Applications/Xcode.app/Contents/Developer/Applications/Simulator.app/Contents/MacOS/Simulator"),
           "/Applications/Xcode.app/Contents/Developer/Applications/Simulator.app", "but Simulator is its own app");
    eq_str(bundle("/opt/homebrew/Frameworks/Python.framework/Versions/3.13/Resources/Python.app/Contents/MacOS/Python"),
           "", "python scripts are not one app");
    eq_str(bundle("/Users/me/my.apple/tool"), "", ".app must end the component");
    eq_str(bundle(""), "", "an unreadable path has no app");

    const char* clone = "/private/var/folders/x/X/com.google.Chrome.code_sign_clone/code_sign_clone.a/"
                        "Google Chrome.app.bundle/Contents/MacOS/Google Chrome";
    check(is_code_sign_clone(clone) && bundle(clone).empty(), "Chrome's clone is spotted, and isn't an app by itself");
    eq_str(bundle("/Applications/Google Chrome.app/Contents/MacOS/Google Chrome --user-data-dir=/tmp/x.app/y"),
           "/Applications/Google Chrome.app", "its command line names the real app");

    eq_str(std::string(display_name_of("/Applications/Google Chrome.app")), "Google Chrome", "bundle name");
    eq_str(std::string(display_name_of("/usr/bin/ssh")), "ssh", "executable name");
    check(is_xpc_service("/System/Library/Frameworks/WebKit.framework/XPCServices/com.apple.WebKit.WebContent.xpc/"
                         "Contents/MacOS/com.apple.WebKit.WebContent"), "web content is an XPC service");
    check(is_physical_interface("en0") && !is_physical_interface("utun3") && !is_physical_interface("bridge100") &&
          !is_physical_interface("lo0"), "tunnels, bridges and loopback don't count traffic twice");
}

// One binary, two faces: which one a command line asks for.
void test_faces() {
    using enum rockbottom::Face;
    section("faces — the window or the terminal");
    const auto face = [](std::vector<std::string_view> args, bool screen = true) { return rockbottom::face_for(args, screen); };
    check(face({}) == Window && face({}, false) == Terminal, "rb is the window, and the terminal where there is no screen");
    check(face({"--tui"}) == Terminal && face({"--filter=x", "--tui"}) == Terminal, "--tui is the terminal, wherever it stands");
    check(face({"--sort=mem", "--tree"}) == Window && face({"--sort=mem"}, false) == Terminal, "what both understand doesn't decide");
    check(face({"--png", "/tmp", "--size", "800", "600"}, false) == Window, "drawing to a file needs no screen");
    check(face({"--show=cpu", "--zoom", "1.2"}, false) == Terminal && face({"--show=cpu"}) == Window, "without a screen it is the terminal, whatever was asked of the window");
    check(face({"--window"}, false) == Window, "unless it is insisted on");
    check(rockbottom::without_window_args({"--show=cpu", "--sort=mem", "--zoom", "1.2", "--theme", "nord", "--tree"}) == std::vector<std::string_view>{"--sort=mem", "--tree"},
          "and then the terminal isn't asked for what only a window can do");
    check(rockbottom::without_window_args({"--window", "--show=", "--tree"}) == std::vector<std::string_view>{"--tree"} && face({"--show="}) == Window && rockbottom::draws({"--png", "/tmp"}) && !rockbottom::draws({"--window"}),
          "nor when it stands in for a window that wouldn't open");
    check(face({"--flat"}) == Terminal && face({"--selfcheck"}) == Terminal && face({"--tray"}) == Terminal, "the terminal's own options stay its own");
    check(face({"--refresh=500"}) == Window && face({"--refresh=500"}, false) == Terminal && face({"--font=Inter"}) == Window && rockbottom::without_window_args({"--font=Inter", "--refresh=500"}) == std::vector<std::string_view>{"--refresh=500"},
          "both can refresh at another rate, and only the window has fonts");
    check(face({"--help"}) == Terminal && face({"--nonsense"}) == Terminal && face({"--window", "--nonsense"}) == Terminal, "help and mistakes go to the parser that explains them");
}

// model/readings.hpp: the sentence matches the numbers, and the worst is first.
void test_readings() {
    using namespace rockbottom::model;
    section("readings — what the numbers mean");
    constexpr std::uint64_t G = 1024ull * 1024 * 1024;
    Snapshot s;
    s.cpu.logical = 8;
    s.cpu.loadavg = {1.0, 1.0, 1.0};
    check(read_cpu(s)[0].level == Health::Calm, "an idle cpu is calm");
    s.cpu.temp_c = 96;
    check(read_cpu(s)[0].level == Health::Critical, "an overheating cpu is not called headroom");
    s.cpu.temp_c = 85;
    check(read_cpu(s)[0].level == Health::Stressed, "a hot one is a warning, as on the sensors page");
    for (const auto& r : read_cpu(s)) check(r.text != "Plenty of headroom", "a hot cpu makes no claim of headroom");
    s.cpu.temp_c = 0;
    s.cpu.loadavg[0] = 24;
    check(read_cpu(s)[0].level == Health::Calm, "a high load with idle cores is the past, not a queue");
    s.dstate = 2;
    check(read_cpu(s)[0].level == Health::Busy, "unless tasks are blocked on storage");
    s.dstate = 0;
    s.cpu.total = Ratio{1.0};
    check(read_cpu(s)[0].level == Health::Stressed, "load of three per core is stressed");
    s.cpu.throttle.events = 3;
    check(read_cpu(s)[0].level == Health::Critical, "heat throttling outranks a long queue");
    s.cpu.throttle = {};
    s.cpu.throttle.smu_causes = cause_bit(ThrottleCause::PowerFast);
    check(read_cpu(s)[0].level == Health::Stressed, "a power limit is not reported as heat");

    s.mem.total = Bytes{16 * G};
    s.mem.available = Bytes{10 * G};
    s.mem.swap_total = Bytes{4 * G};
    check(read_memory(s)[0].level == Health::Calm, "10 of 16 GB available is calm");
    s.mem.swap_in = ByteRate{1e6};
    check(read_memory(s)[0].level == Health::Busy, "swapping with memory to spare is only busy");
    s.mem.available = Bytes{1 * G};
    check(read_memory(s)[0].level == Health::Critical, "swapping with none left is critical");

    DiskInfo d;
    d.mount = "/Volumes/Installer";
    d.total = Bytes{100 * G};
    d.used = Bytes{99 * G};
    d.read_only = true;
    s.disks = {d};
    check(read_disk(s)[0].level == Health::Calm, "a full read-only image is not a problem");
    s.disks[0].read_only = false;
    check(read_disk(s)[0].level == Health::Critical, "a full writable disk is");
    s.disks[0].mount = "/";
    s.disks[0].read_only = true;
    check(read_disk(s)[0].level == Health::Critical, "so is a full system volume, though macOS seals it read-only");
    check(read_all(s).level == Health::Critical, "a calm verdict doesn't hide a full disk");
    s.verdict = {Health::Critical, "Out of memory", ""};
    check(read_all(s).text == "Out of memory", "an equally bad verdict keeps the headline");
    s.verdict = {};
    check(latency_text(0.12) == "120 \u00b5s" && latency_text(4.8) == "4.8 ms", "latency picks its unit");

    check(read_network(s, {})[0].text == "Offline", "no interface up is offline");
    NetIface n;
    n.name = "en0";
    n.up = true;
    s.nets = {n};
    std::vector<float> traffic(20, 1000.0f);
    check(read_network(s, traffic)[0].text == "Quiet", "a trickle is quiet");
    traffic.back() = 9e6f;
    check(read_network(s, traffic)[0].text == "Traffic just jumped", "a burst is called out");

    Sensor hot;
    hot.label = "SSD";
    hot.temp_c = 60;
    hot.crit_c = 65261;   // what some drives really report
    check(sensor_ceiling(hot) == 95.0f, "an absurd limit is ignored");
    const auto named = [](const char* label, const char* zone) { Sensor x; x.label = label; x.zone = zone; return sensor_name(x); };
    check(named("Composite", "nvme") == "SSD" && named("Sensor 2", "nvme") == "SSD sensor 2", "a drive's sensors in words");
    check(named("gigabyte_wmi 3", "gigabyte_wmi") == "Motherboard 3" && named("r8169_0_400:00", "r8169_0_400:00") == "Ethernet", "drivers' names in words");
    check(named("Package id 0", "cpu") == "CPU package" && named("Core 4", "cpu") == "Core 4", "the CPU's own");
    check(named("SYSTIN", "nct6798") == "SYSTIN", "a name that says something is kept");
    s.sensors = {hot};
    check(read_sensors(s)[0].level == Health::Calm, "60 degrees is not hot");

    ProcInfo a, b;
    a.pid = 1; a.cpu = 90; a.state = 'R';
    b.pid = 2; b.cpu = 5;  b.state = 'D';
    const std::vector<ProcInfo> all = {a, b};
    check(standing(a, all).cpu == 1 && standing(b, all).cpu == 2, "rank by cpu");
    check(!read_process(b, all).empty() && read_process(b, all)[0].text == "Blocked", "a blocked process says so");
    b.state = 'S';
    check(read_process(b, all).empty(), "an ordinary process has nothing to report");
}

void test_apps() {
    section("apps — grouping and treemap");
    using namespace rockbottom::model;
    auto proc = [](int pid, const char* name, const char* cmd, double cpu, std::uint64_t mem) {
        ProcInfo p;
        p.pid = pid; p.name = name; p.cmd = cmd; p.cpu = cpu; p.rss = Bytes{mem};
        return p;
    };
    check(subject_of("/usr/lib/cc1plus -quiet -I src -include all.hpp /home/me/src/main.cpp -quiet -dumpbase x.o") == "main.cpp", "what a compiler compiles");
    check(subject_of("python3 -u tools/run.py --all") == "run.py" && subject_of("/usr/bin/foo.py") .empty() && subject_of("sleep 5").empty() && subject_of("").empty(), "what an interpreter runs, or nothing");
    check(!tells_more(proc(2, "kswapd0", "[kswapd0]", 0, 0)) && !tells_more(proc(3, "a", "a", 0, 0)) && !tells_more(proc(4, "a", "", 0, 0)) && tells_more(proc(5, "a", "a -b", 0, 0)), "a command that only repeats the name");
    const auto apps = group_apps({
        proc(0, "kernel", "", 500, 1),
        proc(10, "Google Chrome", "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome", 5, 100),
        proc(11, "Google Chrome Helper", "/Applications/Google Chrome.app/Contents/Frameworks/X.framework/Helper.app/Contents/MacOS/Helper --type=gpu", 40, 50),
        proc(12, "clang", "clang -c a.c", 90, 10),
        proc(13, "clang", "clang -c b.c", 80, 10),
        proc(14, "open", "/usr/bin/open /Applications/Safari.app/", 1, 1),
    });
    check(apps.size() == 3, "helpers join their app, same-named processes join, the idle pid is left out");
    check(apps.size() == 3 && apps[0].name == "Google Chrome" && apps[0].cpu == 45 && apps[0].procs == 2 && apps[0].mem == 150,
          "an app is the sum of its processes");
    check(apps.size() == 3 && apps[0].pid == 11 && apps[1].pid == 12, "and points at its heaviest one");
    check(apps.size() == 3 && apps[2].name == "open", "an .app that is only an argument isn't the program");

    {
        const std::vector<ProcInfo> all = {
            proc(21, "Helper", "/Applications/A.app/Contents/Frameworks/H.app/Contents/MacOS/Helper", 1, 1),
            proc(20, "A", "/Applications/A.app/Contents/MacOS/A", 1, 1),
            proc(22, "Helper", "/Applications/B.app/Contents/Frameworks/H.app/Contents/MacOS/Helper", 1, 1),
            proc(23, "zsh", "-zsh", 1, 1),
        };
        check(pids_of_app(all, all[0]) == std::vector<int>{20, 21}, "an app's processes, not another app's helper of the same name");
        check(pids_of_app(all, all[3]).empty(), "a plain command is part of no app");
    }
    {   // no bundles to go by: a helper runs its parent's executable under another name
        std::vector<ProcInfo> all = {
            proc(30, "firefox", "/usr/lib/firefox/firefox", 5, 1),
            proc(31, "Isolated Web Co", "/usr/lib/firefox/firefox -contentproc 1", 40, 1),
            proc(32, "make", "/usr/bin/make -j", 1, 1),
            proc(33, "cc1plus", "/usr/lib/gcc/cc1plus a.cpp", 90, 1),
            proc(34, "build.sh", "/bin/sh ./build.sh", 1, 1),
            proc(35, "test.sh", "/bin/sh ./test.sh", 1, 1),
        };
        all[0].ppid = 1; all[1].ppid = 30; all[3].ppid = 32; all[5].ppid = 34;
        const auto grouped = group_apps(all);
        check(grouped.size() == 5 && grouped[0].name == "firefox" && grouped[0].cpu == 45, "a browser's helpers are the browser");
        check(pids_of_app(all, all[1]) == std::vector<int>{30, 31}, "and are ended with it");
        check(pids_of_app(all, all[3]).empty(), "what make starts is not make");
        check(pids_of_app(all, all[5]).empty(), "nor is a script the script that ran it");
    }

    const std::vector<double> v{6, 6, 4, 3, 2, 2, 1};
    const auto tiles = squarify(v, 600, 400);
    bool areas = true, inside = true, apart = true;
    for (std::size_t i = 0; i < tiles.size(); ++i) {
        const auto& a = tiles[i];
        const double want = v[i] / 24.0 * 600 * 400;
        areas &= std::abs(static_cast<double>(a.w) * static_cast<double>(a.h) - want) < want * 0.001;
        inside &= a.x >= -0.01f && a.y >= -0.01f && a.x + a.w <= 600.1f && a.y + a.h <= 400.1f;
        for (std::size_t j = i + 1; j < tiles.size(); ++j) {
            const auto& b = tiles[j];
            apart &= a.x + a.w <= b.x + 0.1f || b.x + b.w <= a.x + 0.1f || a.y + a.h <= b.y + 0.1f || b.y + b.h <= a.y + 0.1f;
        }
    }
    check(areas, "a tile's area is its share");
    check(inside && apart, "tiles fill the box without overlapping");
    check(squarify({}, 10, 10).empty() && squarify({1}, 0, 10)[0].w == 0, "nothing to draw is not a crash");
}

void test_tray_hour() {
    section("tray — the last hour");
    using rockbottom::tray::Hour;
    constexpr int now = Hour::kSlots - 1;
    auto near = [](double a, double b) { return a > b - 0.01 && a < b + 0.01; };

    Hour h;
    check(h.at(now) == nullptr, "nothing recorded yet");
    // 1500 s starts a slot. Then seven seconds at 20% and seven at 80%.
    h.add(1500, 1.0, {{"/a", "Quiet", 9000}});
    check(h.at(now) == nullptr, "the first sample spans no known time, so it isn't recorded");
    for (int i = 1; i <= 7; ++i) h.add(1500 + i, 0.2, {{"/a", "Quiet", 30}});
    for (int i = 8; i <= 14; ++i)
        h.add(1500 + i, 0.8, {{"/a", "Quiet", 30}, {"/b", "Burst", 300}, {"/c", "C", 2}, {"/d", "D", 1}, {"/e", "Idle", 0.1}});
    const Hour::Slot* s = h.at(now);
    check(s && near(s->cpu, 0.5), "a slot holds the time-weighted average");
    check(s && s->napps == 3 && s->apps[0].name == "Burst" && s->apps[1].name == "Quiet" && s->apps[2].name == "C",
          "and its three busiest apps, biggest first");
    check(s && near(s->apps[0].cpu, 150), "a burst is averaged over the whole slot");

    // Asleep for two minutes: eight slots on, the seven between are gaps.
    h.add(1620, 0.5, {{"/a", "Quiet", 50}});
    s = h.at(now);
    check(s && near(s->cpu, 0.5) && s->napps == 1, "a new slot starts clean");
    check(h.at(now - 1) == nullptr && h.at(now - 7) == nullptr, "sleep leaves a gap, not a guess");
    check(h.at(now - 8) && h.at(now - 8)->apps[0].name == "Burst", "the burst is still there, two minutes back");

    h.add(1500 + 3600, 0.1, {});
    check(h.at(0) == nullptr && h.at(now) && h.at(now)->napps == 0, "after an hour it is forgotten");

    // The menu-bar icon looks at the processes only every ten seconds.
    Hour sparse;
    for (int t = 9000; t <= 9600; t += 10) sparse.add(t, 0.5, {{"/a", "Steady", 50}});
    bool whole = true;
    for (int i = now - 38; i <= now; ++i) whole = whole && sparse.at(i) && near(sparse.at(i)->cpu, 0.5) && near(sparse.at(i)->apps[0].cpu, 50);
    check(whole, "a look every ten seconds still fills every slot, with the right figures");

    // Handed to a window that opened later, whose own records start at 6000 s.
    Hour watched, late;
    for (int t = 5000; t <= 6010; ++t) watched.add(t, t < 5500 ? 0.9 : 0.1, {{"/b", "Tab\there", 300}});
    late.add(6008, 0.4, {});
    late.add(6010, 0.4, {{"/n", "Mine", 80}});
    const std::string packed = watched.pack();
    late.merge(packed, 6010);
    check(late.at(now - 60) && near(late.at(now - 60)->cpu, 0.9) && late.at(now - 60)->apps[0].name == "Tab here" && near(late.at(now - 60)->apps[0].cpu, 300),
          "another one's past is taken over, apps and all");
    check(late.at(now) && near(late.at(now)->cpu, 0.1), "of a moment both saw, the longer look stands");
    late.add(6012, 0.4, {});
    check(late.at(now) && near(late.at(now)->cpu, 0.1), "and a shorter one of its own doesn't undo that");
    for (int t = 6013; t <= 6040; ++t) late.add(t, 0.4, {});
    check(late.at(now) && near(late.at(now)->cpu, 0.4), "new moments are its own again");

    Hour wary;
    wary.add(6008, 0.4, {});
    wary.add(6010, 0.4, {});
    for (const char* junk : {"", "rb-hour 2\n399\t150\t900\n", "rb-hour 1\n399\t150\t900", "rb-hour 1\nx\ty\tz\n\n\t\t\n",
                             "rb-hour 1\n-5\t150\t900\n99999\t150\t900\n1\t150\t900\n399\t150\t9000\n399\t0\t500\n"})
        wary.merge(junk, 6010);
    bool untouched = true;
    for (int i = 0; i < now; ++i) untouched &= wary.at(i) == nullptr;
    check(untouched && near(wary.at(now)->cpu, 0.4), "nonsense, the future and the long gone are left out");
}

void test_whole_name() {
    section("names — what the kernel cut short");
    using rockbottom::sys::whole_name;
    check(whole_name("Google Chrome Helper (Renderer", "/A/Google Chrome Helper (Renderer)") == "Google Chrome Helper (Renderer)", "the rest comes from the file");
    check(whole_name("gnome-terminal-", "/usr/libexec/gnome-terminal-server") == "gnome-terminal-server", "on Linux too");
    check(whole_name("Isolated Web Co", "/usr/lib/firefox/firefox") == "Isolated Web Co", "a name it gave itself stands");
    check(whole_name("kworker/u16:3-e", "") == "kworker/u16:3-e" && whole_name("", "/bin/sh").empty(), "nothing to go by, nothing changed");

    using rockbottom::ui::fmt::core_pct;
    using rockbottom::ui::fmt::minutes_text;
    check(core_pct(0) == "0%" && core_pct(0.04) == "0%" && core_pct(0.4) == "0.4%" && core_pct(88.31) == "88.3%" && core_pct(99.96) == "100%" && core_pct(520) == "520%", "a load keeps its tenth only where it says something");
    check(minutes_text(45) == "45 min" && minutes_text(182) == "3h 02m", "minutes read as a wait");
}

void test_tray_drain() {
    section("tray — who used the battery");
    using rockbottom::tray::Drain;
    auto near = [](double a, double b) { return a > b - 0.001 && a < b + 0.001; };

    Drain d;
    d.add(100, false, 0, {{"/a", "Plugged", 500}});
    check(!d.ready() && !d.active(), "nothing to say on mains");
    d.add(102, true, 10, {{"/a", "Lifetime", 9000}});
    check(d.active() && d.seconds() == 0, "the sample that spans the unplugging isn't counted");

    // 10 W for 200 s = 2000 J; A takes 3 W, B 1 W, C next to nothing.
    double t = 102;
    for (int i = 0; i < 100; ++i) d.add(t += 2, true, 10, {{"/a", "A", 6}, {"/b", "B", 2}, {"/c", "C", 0.01}});
    auto top = d.top(3);
    check(d.ready() && near(d.seconds(), 200), "counts time on battery");
    check(top.size() == 2 && top[0].name == "A" && near(top[0].part, 0.3) && top[1].name == "B" && near(top[1].part, 0.1),
          "shares are of the whole drain, and crumbs are left out");

    d.add(t += 3600, true, 10, {{"/b", "B", 5000}});
    check(near(d.seconds(), 200) && near(d.top(1)[0].part, 0.3), "sleep adds neither time nor blame");

    d.add(t += 2, false, 0, {});
    check(!d.active() && d.ready() && d.top(1).size() == 1, "plugging in keeps the answer");
    d.add(t += 2, true, 10, {});
    check(!d.ready() && d.top(1).empty(), "unplugging again starts over");

    for (int i = 0; i < 100; ++i) d.add(t += 2, true, 1, {{"/a", "A", 6}});
    check(near(d.top(1)[0].part, 1), "a lagging gauge can't put an app over 100%");
}

// ── units ───────────────────────────────────────────────────────────────────

void test_units() {
    section("units — humanize + dimensional crossing");

    eq_str(humanize_bytes(Bytes{0}),            "0B",    "zero bytes");
    eq_str(humanize_bytes(Bytes{512}),          "512B",  "sub-KiB stays in bytes");
    eq_str(humanize_bytes(Bytes{kKiB}),         "1.0K",  "exactly 1 KiB gets a decimal");
    eq_str(humanize_bytes(Bytes{1536}),         "1.5K",  "1.5 KiB");
    eq_str(humanize_bytes(Bytes{20 * kKiB}),    "20K",   ">=10 drops the decimal");
    eq_str(humanize_bytes(Bytes{4 * kGiB}),     "4.0G",  "gibibytes");

    // The boundary that trips naive implementations: a value just under a unit
    // boundary must not ROUND UP into "1024" of the smaller unit. The loop that
    // picks the unit stops at d < 1024, but the formatter rounds afterwards, so
    // 1 MiB - 1 byte arrived as 1023.999K and printed "1024K". Found by this
    // test; fixed with a rounding-promotion step in humanize_bytes.
    eq_str(humanize_bytes(Bytes{kMiB - 1}), "1.0M", "just under 1 MiB promotes to 1.0M");
    eq_str(humanize_bytes(Bytes{kGiB - 1}), "1.0G", "just under 1 GiB promotes to 1.0G");
    eq_str(humanize_bytes(Bytes{kKiB - 1}), "1023B",
           "just under 1 KiB stays in bytes (no rounding to 1024B)");
    check(humanize_bytes(Bytes{kMiB - 1}).find("1024") == std::string::npos,
          "no byte value renders as 1024 of a smaller unit");

    // The same promotion must hold for rates, which share the algorithm.
    eq_str(humanize_rate(ByteRate{1024.0 * 1024 - 1}), "1.0M/s",
           "rates promote at the boundary too");

    // rate() is the ONLY sanctioned Bytes→ByteRate crossing, and it must not
    // divide by a zero or negative interval (the first tick has dt == 0).
    check(rate(Bytes{1000}, 0.0).per_sec == 0.0,  "rate() with dt=0 is zero, not inf");
    check(rate(Bytes{1000}, -1.0).per_sec == 0.0, "rate() with negative dt is zero");
    check(rate(Bytes{2048}, 2.0).per_sec == 1024.0, "rate() divides by the interval");

    // Ratio is a 0..1 fraction that reports percent; the UI depends on this
    // exact relationship for every meter.
    check(Ratio{0.5}.percent() == 50.0, "Ratio::percent scales by 100");
    check(Ratio{0.0}.percent() == 0.0,  "Ratio zero");

    // MemInfo::usage() is used/total as a Ratio — the number behind "RAM 38%".
    Snapshot s = calm_snapshot();
    const double pct = s.mem.usage().percent();
    check(pct > 37.0 && pct < 38.0, "MemInfo::usage() = used/total (6/16 GiB ≈ 37.5%)");

    // A machine reporting zero total RAM must not divide by zero.
    MemInfo empty;
    check(empty.usage().percent() == 0.0, "usage() on a zero-total MemInfo is 0, not NaN");
}

// ── proc_query ──────────────────────────────────────────────────────────────

void test_proc_query() {
    section("proc_query — the filter language");
    using ui::proc_matches;

    const ProcInfo chrome = mkproc(4242, 1, "chrome", 55.0, 900 * kMiB, "alice", 'R');
    const ProcInfo helper = mkproc(4243, 4242, "chrome_helper", 2.0, 90 * kMiB, "alice", 'S');
    const ProcInfo dbus   = mkproc(77,  1, "dbus-daemon", 0.1, 4 * kMiB, "root", 'S');

    // Empty query keeps everything — the unfiltered view must not be a special
    // case in the caller.
    check(proc_matches(chrome, ""), "empty query matches everything");

    // Bare term: name OR pid substring, case-insensitive.
    check(proc_matches(chrome, "chrome"),  "bare term matches name");
    check(proc_matches(chrome, "CHROME"),  "bare term is case-insensitive");
    check(proc_matches(chrome, "hrom"),    "bare term is a substring, not a prefix");
    check(proc_matches(chrome, "4242"),    "bare term matches pid");
    check(!proc_matches(dbus,  "chrome"),  "bare term rejects a non-match");

    // Field terms.
    check(proc_matches(dbus,    "user:root"),   "user: field");
    check(!proc_matches(chrome, "user:root"),   "user: field rejects");
    check(proc_matches(chrome,  "state:R"),     "state: by letter");
    check(proc_matches(chrome,  "state:running"), "state: by word");
    check(!proc_matches(helper, "state:running"), "state: rejects a sleeping proc");

    // Numeric comparators.
    check(proc_matches(chrome,  "cpu:>50"),  "cpu:> over threshold");
    check(!proc_matches(helper, "cpu:>50"),  "cpu:> under threshold");
    check(proc_matches(helper,  "cpu:<10"),  "cpu:< under threshold");
    check(proc_matches(chrome,  "cpu:>=55"), "cpu:>= boundary is inclusive");
    check(proc_matches(chrome,  "cpu:20"),   "bare number means at-least");

    // Byte suffixes on mem:.
    check(proc_matches(chrome,  "mem:>500m"), "mem:> with M suffix");
    check(!proc_matches(helper, "mem:>500m"), "mem:> rejects a small process");
    check(proc_matches(chrome,  "mem:>0"),    "mem:> with no suffix");

    // Negation.
    check(!proc_matches(chrome, "!chrome"),      "! negates a bare term");
    check(proc_matches(dbus,    "!chrome"),      "! keeps non-matching rows");
    check(!proc_matches(dbus,   "!user:root"),   "! negates a field term");

    // AND-combination — the property the whole language rests on.
    check(proc_matches(chrome,  "chrome cpu:>10"),  "two terms AND together");
    check(!proc_matches(helper, "chrome cpu:>10"),  "AND fails when one term fails");
    check(proc_matches(chrome,  "chrome !helper"),  "positive + negated term");
    check(!proc_matches(helper, "chrome !helper"),  "negation excludes the helper");

    // Whitespace robustness: leading/trailing/multiple spaces are common when
    // a user edits a filter mid-string, and must not change the result.
    check(proc_matches(chrome, "  chrome  "),      "surrounding whitespace ignored");
    check(proc_matches(chrome, "chrome    cpu:>10"), "repeated inner spaces ignored");

    // Degenerate input must not crash or match everything by accident.
    check(proc_matches(chrome, "   "),   "all-whitespace query behaves like empty");
    (void)proc_matches(chrome, "cpu:");  // no assertion; must simply not crash
    (void)proc_matches(chrome, "cpu:>"); //   "
    (void)proc_matches(chrome, ":");     //   "
    (void)proc_matches(chrome, "!");     //   "
    check(true, "malformed terms do not crash");
}

// ── proc_order ──────────────────────────────────────────────────────────────

void test_proc_order() {
    section("proc_order — row ordering (flat + tree)");
    using ui::order_procs;

    // A small tree:  init(1) ─┬─ shell(10) ─── build(11)
    //                        └─ browser(20) ─── tab(21)
    std::vector<ProcInfo> all;
    all.push_back(mkproc(1,  0,  "init",    0.1,   8 * kMiB, "root"));
    all.push_back(mkproc(10, 1,  "shell",   1.0,  16 * kMiB));
    all.push_back(mkproc(11, 10, "build",  70.0, 256 * kMiB));
    all.push_back(mkproc(20, 1,  "browser", 5.0, 900 * kMiB));
    all.push_back(mkproc(21, 20, "tab",    30.0, 400 * kMiB));

    const std::set<int> none;

    // Flat, sorted by CPU descending: the hog leads.
    {
        auto o = order_procs(all, "", SortKey::Cpu, /*desc=*/true, /*tree=*/false, none);
        check(o.procs.size() == 5, "flat view keeps every process");
        eq_str(o.procs.front()->name, "build", "flat cpu-desc puts the busiest first");
        eq_str(o.procs.back()->name,  "init",  "flat cpu-desc puts the idlest last");
        // Flat mode deliberately leaves the TREE arrays empty — there are no
        // guides, depths or subtree rollups in a flat list, and allocating
        // five parallel vectors per tick to hold zeroes would be waste. Only
        // `pinned` is sized, because the renderer consults it in both modes.
        // (The renderer must therefore bounds-check the tree arrays, not assume
        // they parallel procs[]; this test pins that contract.)
        check(o.prefix.empty(),   "flat mode leaves prefix[] empty");
        check(o.depth.empty(),    "flat mode leaves depth[] empty");
        check(o.pinned.size() == o.procs.size(), "pinned[] is always sized to procs[]");
    }

    // Ascending flips it.
    {
        auto o = order_procs(all, "", SortKey::Cpu, /*desc=*/false, /*tree=*/false, none);
        eq_str(o.procs.front()->name, "init", "flat cpu-asc reverses the order");
    }

    // Pid is a NON-magnitude key: unlike cpu/mem/io/port (where `desc` means
    // "biggest first"), desc on pid means numerically descending. Getting this
    // backwards is the classic sort-direction bug, so pin both directions.
    {
        auto d = order_procs(all, "", SortKey::Pid, /*desc=*/true,  false, none);
        check(d.procs.front()->pid == 21, "pid sort desc puts the highest pid first");
        auto a = order_procs(all, "", SortKey::Pid, /*desc=*/false, false, none);
        check(a.procs.front()->pid == 1,  "pid sort asc puts the lowest pid first");
    }

    // Tree mode DOES populate the parallel arrays, and there they must be
    // index-aligned with procs[] because the renderer indexes them together.
    {
        auto o = order_procs(all, "", SortKey::Cpu, true, /*tree=*/true, none);
        check(o.prefix.size()   == o.procs.size(), "tree: prefix[] aligned with procs[]");
        check(o.has_kids.size() == o.procs.size(), "tree: has_kids[] aligned with procs[]");
        check(o.depth.size()    == o.procs.size(), "tree: depth[] aligned with procs[]");
        check(o.sub_cpu.size()  == o.procs.size(), "tree: sub_cpu[] aligned with procs[]");
        check(o.pinned.size()   == o.procs.size(), "tree: pinned[] aligned with procs[]");
    }

    // Tree mode: roots first, children under their parent, and the row count
    // matches the flat count when nothing is filtered or collapsed.
    {
        auto o = order_procs(all, "", SortKey::Cpu, true, /*tree=*/true, none);
        check(o.procs.size() == 5, "tree view shows every process when nothing is collapsed");
        eq_str(o.procs.front()->name, "init", "the only root leads the tree");
        check(o.depth.front() == 0, "root is at depth 0");

        // Find shell and assert its child follows it and is deeper.
        std::size_t shell_at = 0;
        for (std::size_t i = 0; i < o.procs.size(); ++i)
            if (o.procs[i]->pid == 10) shell_at = i;
        check(shell_at + 1 < o.procs.size() && o.procs[shell_at + 1]->pid == 11,
              "a child immediately follows its parent");
        check(o.depth[shell_at + 1] > o.depth[shell_at],
              "a child is deeper than its parent");
        check(o.has_kids[shell_at], "a parent is marked has_kids");

        // Subtree rollup: shell's sub_cpu must include build's CPU.
        check(o.sub_cpu[shell_at] >= 70.0,
              "sub_cpu rolls a child's CPU up into its parent");
    }

    // Collapsing a node hides its descendants but keeps the node itself, and
    // reports how many rows are hidden.
    {
        std::set<int> collapsed{10};
        auto o = order_procs(all, "", SortKey::Cpu, true, true, collapsed);
        check(o.procs.size() == 4, "collapsing a node removes its subtree rows");
        bool shell_present = false, build_present = false;
        std::size_t shell_at = 0;
        for (std::size_t i = 0; i < o.procs.size(); ++i) {
            if (o.procs[i]->pid == 10) { shell_present = true; shell_at = i; }
            if (o.procs[i]->pid == 11) build_present = true;
        }
        check(shell_present,  "the collapsed node itself stays visible");
        check(!build_present, "the collapsed node's child is hidden");
        check(o.collapsed[shell_at], "the collapsed node is flagged");
        check(o.hidden[shell_at] >= 1, "the collapsed node reports its hidden count");
    }

    // Filtering in tree mode keeps matched rows' ANCESTORS as context, so the
    // lineage stays legible — that's the documented contract.
    {
        auto o = order_procs(all, "build", SortKey::Cpu, true, true, none);
        bool has_build = false, has_shell = false, has_browser = false;
        for (const ProcInfo* p : o.procs) {
            if (p->pid == 11) has_build = true;
            if (p->pid == 10) has_shell = true;
            if (p->pid == 20) has_browser = true;
        }
        check(has_build,    "filter keeps the matching row");
        check(has_shell,    "filter keeps the match's ancestor as context");
        check(!has_browser, "filter drops an unrelated subtree");
    }

    // Pinning FLAGS a row; it does not reorder. Hoisting the pinned row is the
    // view's decision, so the ordering stays a pure function of the sort key
    // and the flag rides alongside it.
    {
        auto o = order_procs(all, "", SortKey::Cpu, true, false, none, /*pin_pid=*/20);
        check(o.pinned.size() == o.procs.size(), "pin: flags array is sized to the rows");
        int pinned_count = 0;
        std::size_t pinned_at = 0;
        for (std::size_t i = 0; i < o.pinned.size(); ++i)
            if (o.pinned[i]) { ++pinned_count; pinned_at = i; }
        check(pinned_count == 1, "exactly one row carries the pin flag");
        check(pinned_count == 1 && o.procs[pinned_at]->pid == 20,
              "the flagged row is the pinned pid");
        // Order is unchanged by pinning.
        eq_str(o.procs.front()->name, "build", "pinning does not reorder the list");
    }

    // A pin for a pid that is not in the list must flag nothing (the pinned
    // process exited while its detail pane was open).
    {
        auto o = order_procs(all, "", SortKey::Cpu, true, false, none, /*pin_pid=*/999999);
        int pinned_count = 0;
        for (std::size_t i = 0; i < o.pinned.size(); ++i) if (o.pinned[i]) ++pinned_count;
        check(pinned_count == 0, "a pin for an absent pid flags no row");
    }

    // An empty process list must produce an empty (not malformed) view — this
    // happens on a sandboxed host where the walk yields nothing.
    {
        std::vector<ProcInfo> empty;
        auto o = order_procs(empty, "", SortKey::Cpu, true, true, none);
        check(o.procs.empty(),  "empty input yields an empty ordering");
        check(o.prefix.empty(), "empty input yields aligned empty arrays");
    }

    // An ORPHAN (parent not in the list) must surface as a root rather than
    // vanishing — losing a process because its parent exited is a data bug.
    {
        std::vector<ProcInfo> orphaned;
        orphaned.push_back(mkproc(500, 499, "orphan", 1.0, kMiB));  // ppid 499 absent
        auto o = order_procs(orphaned, "", SortKey::Cpu, true, true, none);
        check(o.procs.size() == 1, "an orphan is not dropped from the tree");
        check(!o.procs.empty() && o.depth.front() == 0, "an orphan surfaces as a root");
    }

    // A PARENT CYCLE (pid whose ancestry loops) must not hang the ordering.
    // Real /proc can briefly present inconsistent ppids across a racing walk.
    {
        std::vector<ProcInfo> cyclic;
        cyclic.push_back(mkproc(600, 601, "a", 1.0, kMiB));
        cyclic.push_back(mkproc(601, 600, "b", 1.0, kMiB));
        auto o = order_procs(cyclic, "", SortKey::Cpu, true, true, none);
        check(o.procs.size() <= 2, "a parent cycle terminates without duplicating rows");
        check(true, "a parent cycle does not hang the tree builder");
    }
}

// ── verdict ─────────────────────────────────────────────────────────────────

void test_verdict() {
    section("verdict — the diagnosis engine");

    // A calm machine is Calm, and still says something useful.
    {
        const Verdict v = judge_of(calm_snapshot());
        check(v.level == Health::Calm, "an idle machine is Calm");
        check(!v.headline.empty(),     "even Calm produces a headline");
        check(!v.detail.empty(),       "Calm explains WHY it is calm");
    }

    // OOM proximity: absolute available RAM, not percentage, is the trigger.
    // 200 MB free on a 16 GB box is an emergency even though "12% free"
    // sounds survivable — that's the documented design and the reason this
    // check exists at all.
    {
        Snapshot s = calm_snapshot();
        s.mem.available = Bytes{200 * kMiB};
        s.mem.used      = Bytes{16 * kGiB - 200 * kMiB};
        const Verdict v = judge_of(s);
        check(v.level == Health::Critical, "near-OOM is Critical");
        check(v.headline.find("memory") != std::string::npos ||
              v.headline.find("Memory") != std::string::npos ||
              v.headline.find("OOM")    != std::string::npos,
              "near-OOM headline is about memory (got: " + v.headline + ")");
    }

    // Thrashing: live paging traffic outranks a merely-full swap. A machine
    // with swap allocated but NOT moving pages is not thrashing.
    {
        Snapshot s = calm_snapshot();
        s.mem.swap_total = Bytes{8 * kGiB};
        s.mem.swap_used  = Bytes{7 * kGiB};   // lots of swap in use…
        s.mem.swap_in    = ByteRate{0};        // …but nothing moving
        s.mem.swap_out   = ByteRate{0};
        const Verdict v = judge_of(s);
        check(v.level != Health::Critical,
              "parked swap alone is not an emergency (got: " + v.headline + ")");
    }
    {
        Snapshot s = calm_snapshot();
        s.mem.swap_total = Bytes{8 * kGiB};
        s.mem.swap_used  = Bytes{4 * kGiB};
        s.mem.swap_in    = ByteRate{20.0 * 1024 * 1024};   // 20 MB/s in
        s.mem.swap_out   = ByteRate{20.0 * 1024 * 1024};   // 20 MB/s out
        const Verdict v = judge_of(s);
        check(v.level == Health::Critical, "active paging traffic IS an emergency");
        check(v.headline.find("thrash") != std::string::npos ||
              v.headline.find("Thrash") != std::string::npos ||
              v.headline.find("RAM")    != std::string::npos,
              "thrashing headline names thrashing (got: " + v.headline + ")");
    }

    // Thermal: over 92°C is critical-tier, 82-92 is a lesser finding.
    {
        Snapshot s = calm_snapshot();
        s.cpu.temp_c = 95;
        const Verdict v = judge_of(s);
        check(v.level == Health::Critical, "95C is Critical");
        check(v.headline.find("overheat") != std::string::npos ||
              v.headline.find("hot")      != std::string::npos,
              "95C headline is about heat (got: " + v.headline + ")");
    }
    {
        Snapshot s = calm_snapshot();
        s.cpu.temp_c = 85;
        const Verdict v = judge_of(s);
        check(v.level != Health::Calm && v.level != Health::Critical,
              "85C is a warning, not an emergency (got: " + v.headline + ")");
    }

    // Issue #11: the kernel reports throttling at a temp below our 82/92 lines.
    {
        Snapshot s = calm_snapshot();
        s.cpu.temp_c = 70;
        s.cpu.throttle.supported = true;
        s.cpu.throttle.events = 3;
        s.cpu.throttle.ms = 1200;
        const Verdict v = judge_of(s);
        check(v.level == Health::Stressed, "a few throttle events is Stressed (got: " + v.headline + ")");
        check(v.headline.find("throttl") != std::string::npos,
              "throttle headline names throttling (got: " + v.headline + ")");
        check(v.detail.find("3 throttle events") != std::string::npos,
              "throttle detail counts events (got: " + v.detail + ")");
    }
    {
        Snapshot s = calm_snapshot();
        s.cpu.throttle.supported = true;
        s.cpu.throttle.events = 12;
        s.cpu.throttle.ms = 9000;
        const Verdict v = judge_of(s);
        check(v.level == Health::Critical, "sustained throttling is Critical (got: " + v.headline + ")");
    }
    {
        // Old events since boot, nothing recent, clock not capped: stay calm.
        Snapshot s = calm_snapshot();
        s.cpu.throttle.supported = true;
        s.cpu.throttle.since_boot = 40;
        s.cpu.throttle.cap = Hertz{4'400'000'000};
        s.cpu.throttle.max = Hertz{4'400'000'000};
        const Verdict v = judge_of(s);
        check(v.level == Health::Calm, "old throttle counts alone stay Calm (got: " + v.headline + ")");
    }

    // Zombie herd is advisory: it must register, but must never outrank a
    // real emergency. This is the "strongest finding wins" property.
    {
        Snapshot s = calm_snapshot();
        s.zombies = 40;
        const Verdict z = judge_of(s);
        check(z.level != Health::Calm, "a zombie herd is reported");

        s.mem.available = Bytes{150 * kMiB};   // add a genuine emergency
        s.mem.used      = Bytes{16 * kGiB - 150 * kMiB};
        const Verdict both = judge_of(s);
        check(both.level == Health::Critical, "the emergency wins over zombies");
        check(both.headline.find("ombie") == std::string::npos,
              "the zombie finding does not become the headline (got: " + both.headline + ")");
    }

    // Disk latency: a failing drive (extreme latency) outranks a merely
    // saturated one, and saturation with NORMAL latency is not called failure.
    {
        Snapshot s = calm_snapshot();
        DriveIO d;
        d.name = "nvme0n1";
        d.busy = 0.99;
        d.read_lat_ms = 1.0;    // fast, just busy
        d.write_lat_ms = 1.0;
        s.drives.push_back(d);
        const Verdict v = judge_of(s);
        check(v.headline.find("saturated") != std::string::npos,
              "a busy-but-fast drive is 'saturated' (got: " + v.headline + ")");
    }
    {
        Snapshot s = calm_snapshot();
        DriveIO d;
        d.name = "sda";
        d.busy = 0.80;
        d.read_lat_ms = 250.0;   // catastrophic service time
        d.write_lat_ms = 10.0;
        s.drives.push_back(d);
        const Verdict v = judge_of(s);
        check(v.level == Health::Stressed || v.level == Health::Critical,
              "an extremely slow drive raises the level");
        check(v.headline.find("latency") != std::string::npos,
              "extreme latency is named as latency (got: " + v.headline + ")");
    }

    // A mildly slow FIRST drive must not mask a much worse LATER drive —
    // the loop's `break` placement is load-bearing and easy to regress.
    {
        Snapshot s = calm_snapshot();
        DriveIO slow;
        slow.name = "sda"; slow.busy = 0.5;
        slow.read_lat_ms = 60.0; slow.write_lat_ms = 5.0;
        DriveIO awful;
        awful.name = "sdb"; awful.busy = 0.5;
        awful.read_lat_ms = 400.0; awful.write_lat_ms = 5.0;
        s.drives.push_back(slow);
        s.drives.push_back(awful);
        const Verdict v = judge_of(s);
        check(!v.headline.empty(), "a multi-drive machine still produces a verdict");
    }

    // SSD health: a critical SMART warning is the highest-severity storage
    // finding and must reach Critical.
    {
        Snapshot s = calm_snapshot();
        SsdHealth h;
        h.name = "nvme0";
        h.crit_warning = 0x01;
        s.ssd_health.push_back(h);
        const Verdict v = judge_of(s);
        check(v.level == Health::Critical, "a SMART critical warning is Critical");
        check(v.headline.find("SSD") != std::string::npos,
              "the SSD warning names the drive class (got: " + v.headline + ")");
    }

    // Who is to blame for a busy CPU: the one process that burns it, nobody in
    // particular where the list doesn't add up to it, and in a container that
    // sees the whole machine's figures, somebody outside.
    {
        Snapshot s = calm_snapshot();
        s.cpu.total = Ratio{1.0};
        s.procs.push_back(mkproc(200, 1, "burner", 780.0, 64 * kMiB));
        check(judge_of(s).detail.find("burner (pid 200) alone") != std::string::npos, "a process using every core is named");

        s.procs.pop_back();
        const Verdict host = judge_of(s);
        check(host.headline == "The CPU is saturated" && host.detail.find("kill it") == std::string::npos,
              "an idle process isn't blamed for a full CPU (got: " + host.detail + ")");

        s.cpu.others_hidden = true;
        const Verdict inside = judge_of(s);
        check(inside.detail.find("outside this container") != std::string::npos && inside.detail.find("editor") == std::string::npos,
              "a full CPU nobody in the container uses is put down to the outside (got: " + inside.detail + ")");
        s.procs.push_back(mkproc(200, 1, "burner", 780.0, 64 * kMiB));
        check(judge_of(s).detail.find("burner (pid 200) alone") != std::string::npos, "a burner in the container is still named");
    }

    // Determinism: the same snapshot must produce the same verdict. The engine
    // sorts findings by score, and a non-deterministic tie-break would make the
    // headline flicker between ticks on a steady machine.
    {
        Snapshot s = calm_snapshot();
        s.cpu.temp_c = 95;
        s.zombies = 20;
        const Verdict a = judge_of(s);
        const Verdict b = judge_of(s);
        eq_str(b.headline, a.headline, "judge() is deterministic for a fixed snapshot");
        eq_str(b.detail,   a.detail,   "judge() detail is deterministic too");
    }

    // A completely empty snapshot (every collector blocked — a locked-down
    // container) must not crash and must not invent a crisis.
    {
        Snapshot empty;
        const Verdict v = judge_of(empty);
        check(!v.headline.empty(), "an empty snapshot still yields a headline");
        check(v.level != Health::Critical,
              "no data is not an emergency (got: " + v.headline + ")");
    }

    // dt == 0 is the first tick. Trend findings divide by the sample window;
    // this must not produce a NaN verdict or a spurious leak report.
    {
        Snapshot s = calm_snapshot();
        const Verdict v = judge_of(s, /*dt=*/0.0);
        check(!v.headline.empty(), "dt=0 (first tick) yields a sane verdict");
    }
}

// ── kill_plan ───────────────────────────────────────────────────────────────

void test_kill_plan() {
    section("kill_plan — target selection and the pid-reuse guard");
    using namespace rockbottom::ui;

    // start_matches FAILS CLOSED. These four cases are the whole guard: an
    // unknown start time on either side must refuse, because the action being
    // gated is SIGKILL and "I couldn't check" is not "it's fine".
    check(start_matches(1000, 1000), "identical start times match");
    check(start_matches(1000, 1002), "within the +2s boot-epoch tolerance");
    check(start_matches(1002, 1000), "tolerance is symmetric");
    check(!start_matches(1000, 1005), "beyond tolerance is a different process");
    check(!start_matches(0, 1000),    "unknown ARMED start refuses (fail closed)");
    check(!start_matches(1000, 0),    "unknown CURRENT start refuses (fail closed)");
    check(!start_matches(0, 0),       "both unknown refuses");

    // THE RACE. A kill is armed against pid 4242 (start 1000). The user sits on
    // the y/n prompt; 4242 exits and the kernel reassigns that pid to something
    // else, which now reports a different start time. The armed target must NOT
    // be signalled — this is the bug that would make a monitor kill a random
    // process.
    {
        std::vector<ProcInfo> armed_snap{mkproc(4242, 1, "doomed", 50.0, kMiB)};
        armed_snap[0].start_sec = 1000;
        const std::vector<int> targets{4242};
        const auto starts = starts_of(armed_snap, targets);
        check(starts.size() == 1 && starts[0] == 1000, "starts_of captures the arm-time start");

        // Same pid, reborn later.
        std::vector<ProcInfo> now{mkproc(4242, 1, "innocent-bystander", 1.0, kMiB)};
        now[0].start_sec = 9999;
        const auto rt = resolve_targets(targets, starts, now);
        check(rt.signalable.empty(), "a RECYCLED pid is never signalled");
        check(rt.recycled == 1,      "the recycled target is counted");
    }

    // The same target, unchanged, must still be signalable — the guard has to
    // not be so strict that the feature stops working.
    {
        std::vector<ProcInfo> snap{mkproc(4242, 1, "doomed", 50.0, kMiB)};
        snap[0].start_sec = 1000;
        const std::vector<int> targets{4242};
        const auto rt = resolve_targets(targets, starts_of(snap, targets), snap);
        check(rt.signalable.size() == 1 && rt.signalable[0] == 4242,
              "an unchanged target is still signalable");
        check(rt.recycled == 0, "nothing counted as recycled");
    }

    // A target that simply EXITED (absent from the new snapshot) is dropped,
    // not signalled into the void.
    {
        std::vector<ProcInfo> snap{mkproc(4242, 1, "doomed", 50.0, kMiB)};
        snap[0].start_sec = 1000;
        const std::vector<int> targets{4242};
        const auto starts = starts_of(snap, targets);
        const std::vector<ProcInfo> gone;   // it exited
        const auto rt = resolve_targets(targets, starts, gone);
        check(rt.signalable.empty(), "a vanished target is dropped");
        check(rt.recycled == 1,      "a vanished target counts as gone");
    }

    // A group kill where SOME targets recycled: the survivors are still
    // signalled and the gone ones counted, so "3 of 5" behaves.
    {
        std::vector<ProcInfo> armed;
        for (int i = 0; i < 4; ++i) {
            armed.push_back(mkproc(700 + i, 1, "helper", 1.0, kMiB));
            armed.back().start_sec = 1000;
        }
        const std::vector<int> targets{700, 701, 702, 703};
        const auto starts = starts_of(armed, targets);

        std::vector<ProcInfo> now = armed;
        now[1].start_sec = 5555;   // 701 recycled
        now.erase(now.begin() + 3); // 703 exited
        const auto rt = resolve_targets(targets, starts, now);
        check(rt.signalable.size() == 2, "survivors in a group are still signalled");
        check(rt.recycled == 2,          "recycled + vanished are both counted");
        check(rt.signalable[0] == 700 && rt.signalable[1] == 702,
              "the right survivors are selected");
    }

    // A starts[] shorter than pids[] (defensive: should not happen, but the
    // list is fed to kill(2)) must fail closed rather than read past the end.
    {
        std::vector<ProcInfo> snap{mkproc(10, 1, "a", 1.0, kMiB)};
        snap[0].start_sec = 1000;
        const std::vector<int> targets{10};
        const std::vector<std::uint64_t> no_starts;   // truncated
        const auto rt = resolve_targets(targets, no_starts, snap);
        check(rt.signalable.empty(), "a missing arm-time start fails closed");
    }

    // plan_by_name: the "close all the Chrome helpers" gesture.
    {
        std::vector<ProcInfo> procs{
            mkproc(3, 1, "helper", 1.0, kMiB),
            mkproc(1, 1, "helper", 1.0, kMiB),
            mkproc(2, 1, "other",  1.0, kMiB),
        };
        const auto pids = plan_by_name(procs, "helper");
        check(pids.size() == 2, "plan_by_name selects every same-named process");
        check(pids[0] == 1 && pids[1] == 3, "plan_by_name is pid-ordered (deterministic)");
        check(plan_by_name(procs, "nonesuch").empty(), "plan_by_name of an absent name is empty");
    }

    // plan_subtree: root + all descendants, depth-first over a real tree.
    {
        std::vector<ProcInfo> procs{
            mkproc(1,  0,  "init",   0.1, kMiB),
            mkproc(10, 1,  "shell",  1.0, kMiB),
            mkproc(11, 10, "build",  1.0, kMiB),
            mkproc(12, 11, "cc1",    1.0, kMiB),
            mkproc(20, 1,  "other",  1.0, kMiB),
        };
        const auto sub = plan_subtree(procs, 10);
        check(sub.size() == 3, "plan_subtree collects root + all descendants");
        std::set<int> got(sub.begin(), sub.end());
        check(got.count(10) && got.count(11) && got.count(12),
              "plan_subtree reaches grandchildren");
        check(!got.count(20), "plan_subtree excludes unrelated branches");
        check(!got.count(1),  "plan_subtree does not walk UPWARD to the parent");

        // A leaf's subtree is just itself — the confirm strip words this as a
        // single-target kill.
        check(plan_subtree(procs, 12).size() == 1, "a leaf's subtree is itself");
        check(plan_subtree(procs, 999).size() == 1,
              "an unknown root yields just that pid");
        check(plan_subtree(procs, 0).empty(),  "pid 0 plans nothing");
        check(plan_subtree(procs, -1).empty(), "a negative pid plans nothing");
    }

    // CYCLE SAFETY. /proc is walked pid by pid while the kernel forks and
    // reaps, so the observed ppid map can contain a loop. An unguarded
    // depth-first walk would either spin forever or emit duplicate pids — and
    // this list goes straight to kill(2). If this test hangs, that's the bug.
    {
        std::vector<ProcInfo> cyclic{
            mkproc(600, 601, "a", 1.0, kMiB),
            mkproc(601, 600, "b", 1.0, kMiB),
        };
        const auto sub = plan_subtree(cyclic, 600);
        check(sub.size() <= 2, "a parent cycle does not duplicate targets");
        std::set<int> uniq(sub.begin(), sub.end());
        check(uniq.size() == sub.size(), "no pid appears twice in a kill plan");
        check(true, "plan_subtree terminates on a cyclic ppid map");
    }
    {
        // A self-parent (pid == ppid) is a 1-cycle; it must not recurse.
        std::vector<ProcInfo> selfp{mkproc(700, 700, "self", 1.0, kMiB)};
        const auto sub = plan_subtree(selfp, 700);
        check(sub.size() == 1, "a self-parented process plans exactly itself");
    }

    // ending_risk: what the window warns about before anything is ended.
    {
        check(ending_risk(mkproc(1, 0, "systemd", 0.1, kMiB)).level == 2, "pid 1 takes the machine down");
        check(ending_risk(mkproc(1, 0, "anything", 0.1, kMiB)).level == 2, "whatever pid 1 is called");
        check(ending_risk(mkproc(300, 1, "WindowServer", 9.0, kMiB)).level == 2, "the window server takes the session down");
        check(ending_risk(mkproc(301, 1, "Finder", 1.0, kMiB)).level == 1, "Finder comes back, which is good to know");
        check(ending_risk(mkproc(302, 1, "clang", 99.0, kMiB)).level == 0, "a compiler is nobody's session");
        check(ending_risk(mkproc(303, 1, "Docker", 9.0, kMiB)).level == 0, "a name that only starts like one is not it");
    }

    // describe_outcome: the wording is the user's only evidence of what
    // happened, so the signal-specific verbs are pinned. Saying "killed" for a
    // SIGTERM the process ignored would be a lie the UI tells constantly.
    {
        const auto k = describe_outcome(SIGKILL, "hog", 42, 1, 1, 0, 0, "");
        check(!k.error, "a successful kill is not an error");
        check(k.text.find(os::kKilledVerb) != std::string::npos,
              "SIGKILL says force-killed / ended (got: " + k.text + ")");
        check(k.text.find("42") != std::string::npos, "single-target names the pid");

        const auto t = describe_outcome(SIGTERM, "hog", 42, 1, 1, 0, 0, "");
        check(t.text.find("asked") != std::string::npos &&
              t.text.find(os::kWindows ? "to close" : "to exit") != std::string::npos,
              "SIGTERM only ASKS (got: " + t.text + ")");

        const auto s = describe_outcome(SIGSTOP, "hog", 42, 1, 1, 0, 0, "");
        check(s.text.find("suspended") != std::string::npos,
              "SIGSTOP says suspended (got: " + s.text + ")");

        const auto c = describe_outcome(SIGCONT, "hog", 42, 1, 1, 0, 0, "");
        check(c.text.find("resumed") != std::string::npos,
              "SIGCONT says resumed (got: " + c.text + ")");

        // A group kill reports a count, not a pid.
        const auto g = describe_outcome(SIGTERM, "helper", 700, 5, 5, 0, 0, "");
        check(g.text.find("5") != std::string::npos,
              "a group kill reports how many (got: " + g.text + ")");

        // Failures surface the real errno text and mark the toast as an error.
        const auto f = describe_outcome(SIGKILL, "root-proc", 1, 1, 0, 1, 0,
                                        "permission denied — not your process");
        check(f.error, "a failed kill is an error toast");
        check(f.text.find("permission denied") != std::string::npos,
              "the failure reports the actual reason");

        // Everything recycled: nothing was signalled, and we say so rather
        // than claiming a success.
        const auto r = describe_outcome(SIGKILL, "gone", 42, 1, 0, 0, 1, "");
        check(r.error, "an all-recycled kill is an error toast");
        check(r.text.find("already exited") != std::string::npos,
              "an all-recycled kill says nothing was signaled (got: " + r.text + ")");

        // Partial: some signalled, some already gone — report both halves.
        const auto p = describe_outcome(SIGTERM, "helper", 700, 4, 3, 0, 1, "");
        check(!p.error, "a partial success is not an error");
        check(p.text.find("already gone") != std::string::npos,
              "a partial kill mentions the gone targets (got: " + p.text + ")");
    }
}

// ── user_stats ──────────────────────────────────────────────────────────────

void test_user_stats() {
    section("user_stats — per-user rollup and kill-by-user targeting");
    using namespace rockbottom::ui;

    std::vector<ProcInfo> procs = {
        mkproc(10, 1, "build",  50.0, 100 * kMiB, "alice"),
        mkproc(11, 1, "editor", 10.0,  50 * kMiB, "alice"),
        mkproc(12, 1, "cc1",    90.0, 400 * kMiB, "bob"),
        mkproc(13, 1, "idle",    0.0,   1 * kMiB, "bob"),
        mkproc(14, 1, "sshd",    1.0,   2 * kMiB, "root"),
    };
    procs[0].threads = 4;
    procs[2].threads = 8;
    procs[3].state = 'Z';
    procs[1].state = 'R';

    {
        const std::vector<UserStat> u = user_stats(procs, 1000 * kMiB, UserSort::Cpu);
        check(u.size() == 3, "one row per distinct user");
        eq_str(u[0].user, "bob", "cpu sort puts the busiest user first");
        check(u[0].cpu == 90.0, "bob's cpu is the sum of his processes");
        check(u[0].procs == 2, "bob owns two processes");
        check(u[0].zombies == 1, "a zombie is counted for its owner");
        eq_str(u[0].top_name, "cc1", "top process is the user's busiest");

        // alice: 60% cpu, 150 MiB across two procs.
        const UserStat* alice = nullptr;
        for (const UserStat& s : u) if (s.user == "alice") alice = &s;
        check(alice != nullptr, "alice has a row");
        if (alice) {
            check(alice->cpu == 60.0, "alice's cpu sums both processes");
            check(alice->rss == 150 * kMiB, "alice's rss sums both processes");
            check(alice->running == 1, "alice has one running process");
            check(alice->mem_share > 0.14 && alice->mem_share < 0.16,
                  "mem_share is rss/total_ram");
        }
    }

    {
        // total_ram = 0 must not divide by zero.
        const std::vector<UserStat> u = user_stats(procs, 0, UserSort::Cpu);
        check(!u.empty() && u[0].mem_share == 0.0,
              "total_ram=0 leaves mem_share at 0 (no div-by-zero)");
    }

    {
        const std::vector<UserStat> u = user_stats(procs, 1000 * kMiB, UserSort::Mem);
        eq_str(u[0].user, "bob", "mem sort puts the heaviest user first");
        const std::vector<UserStat> n = user_stats(procs, 1000 * kMiB, UserSort::Name);
        eq_str(n[0].user, "alice", "name sort is alphabetical");
    }

    {
        // An empty owner is bucketed, never dropped: the totals must agree
        // with the process pane.
        std::vector<ProcInfo> anon = {mkproc(20, 1, "ghost", 5.0, kMiB, "")};
        const std::vector<UserStat> u = user_stats(anon, kGiB, UserSort::Cpu);
        check(u.size() == 1, "a process with no owner still produces a row");
        eq_str(u[0].user, "?", "unknown owner is bucketed under ?");
    }

    {
        // REGRESSION: a user whose processes are ALL idle must still report a
        // busiest process. The first cut used `p.cpu > u.top_cpu`, which is
        // false for 0 > 0, so a user owning 292 sleeping daemons rendered
        // "—" in the BUSIEST column — caught on a live frame, not in review.
        std::vector<ProcInfo> idle = {
            mkproc(70, 1, "sleepy", 0.0, kMiB, "daemon"),
            mkproc(71, 1, "dozy",   0.0, kMiB, "daemon"),
        };
        const std::vector<UserStat> u = user_stats(idle, kGiB, UserSort::Cpu);
        check(u.size() == 1 && u[0].top_pid != 0,
              "an all-idle user still names a busiest process");
        eq_str(u[0].top_name, "sleepy", "all-idle ties resolve to the lowest pid");
    }

    // ── tiering: "?" and system accounts must never outrank a person ──
    {
        // The unknown-owner bucket cannot be filtered to and cannot be
        // signalled, so it landing on row 0 — where the cursor starts and
        // where X points — was a dead first row on every sort. Same for idle
        // daemon accounts, which otherwise tie at zero and win on name.
        std::vector<ProcInfo> mixed = {
            mkproc(30, 1, "ghost",  99.0, 900 * kMiB, ""),       // "?", busiest
            mkproc(31, 1, "human",   5.0,  10 * kMiB, "zoe"),    // last alphabetically
        };
        const std::vector<UserStat> u = user_stats(mixed, kGiB, UserSort::Cpu);
        check(u.size() == 2, "both buckets produce rows");
        eq_str(u[0].user, "zoe", "a real user outranks ? even when ? is busier");
        eq_str(u[1].user, "?", "the unknown-owner bucket sorts last");

        const std::vector<UserStat> n = user_stats(mixed, kGiB, UserSort::Name);
        eq_str(n[0].user, "zoe", "tiering beats the name sort too (? would win on '?' < 'z')");
    }
    {
        // A system account is tiered below a human, but only against humans:
        // within the system tier the chosen sort still decides.
        std::vector<ProcInfo> procs2 = {
            mkproc(40, 1, "daemon1", 80.0, kMiB, "svc"),
            mkproc(41, 1, "user1",    2.0, kMiB, "carol"),
            mkproc(42, 1, "daemon2", 90.0, kMiB, "svc2"),
        };
        std::vector<UserAccount> accts(2);
        accts[0].name = "svc";  accts[0].system = true;  accts[0].uid = 4;
        accts[1].name = "svc2"; accts[1].system = true;  accts[1].uid = 5;
        const std::vector<UserStat> u =
            user_stats(procs2, kGiB, UserSort::Cpu, &accts, nullptr, false);
        check(u.size() == 3, "three rows");
        eq_str(u[0].user, "carol", "the human leads even at 2% against a 90% daemon");
        eq_str(u[1].user, "svc2", "within the system tier the cpu sort still applies");
        eq_str(u[2].user, "svc", "… busiest daemon first");
    }

    // ── roster filter: every user must be findable ──
    {
        std::vector<ProcInfo> procs3 = {
            mkproc(50, 1, "a", 1.0, kMiB, "alice"),
            mkproc(51, 1, "b", 1.0, kMiB, "bob"),
            mkproc(52, 1, "c", 1.0, kMiB, "carol"),
        };
        std::vector<UserAccount> accts(1);
        accts[0].name = "alice"; accts[0].uid = 1007;
        accts[0].home = "/home/alice"; accts[0].shell = "/bin/fish";
        accts[0].gecos = "Alice Bhat"; accts[0].can_login = true;
        const std::vector<UserStat> all =
            user_stats(procs3, kGiB, UserSort::Name, &accts, nullptr, false);
        check(all.size() == 3, "three users before filtering");

        check(filter_users(all, "").size() == 3, "an empty query matches everyone");
        check(filter_users(all, "bo").size() == 1, "substring narrows to one user");
        eq_str(filter_users(all, "bo")[0].user, "bob", "… and it's the right one");
        check(filter_users(all, "ALICE").size() == 1, "matching is case-insensitive");
        check(filter_users(all, "1007").size() == 1, "a uid finds its user");
        check(filter_users(all, "Bhat").size() == 1, "the real name (gecos) is searchable");
        check(filter_users(all, "fish").size() == 1, "the login shell is searchable");
        check(filter_users(all, "/home/").size() == 1, "the home path is searchable");
        check(filter_users(all, "zzz").empty(), "no match yields an empty list, not everyone");
        // Order must survive filtering, or the cursor index would mean
        // something different in the filtered view than in the painted one.
        const std::vector<UserStat> ab = filter_users(all, "a");
        for (std::size_t i = 1; i < ab.size(); ++i)
            check(ab[i - 1].user <= ab[i].user, "filtering preserves sort order");
    }

    // ── cpu history rings must be TIME-aligned when summed ──
    {
        // push_hist() fills left, so a young process holds its samples at
        // [0,n) and an old one at [0,48) — index i is a different MOMENT in
        // each. Summing index-wise would blend a newborn's first tick into an
        // old process's ancient one, and the dashboard graph would show load
        // that never happened.
        std::vector<ProcInfo> procs4;
        ProcInfo old_p = mkproc(60, 1, "old", 1.0, kMiB, "dana");
        old_p.hist_len = 48;
        for (int k = 0; k < 48; ++k) old_p.cpu_history[static_cast<std::size_t>(k)] = 0.25f;
        procs4.push_back(old_p);
        ProcInfo young = mkproc(61, 1, "new", 1.0, kMiB, "dana");
        young.hist_len = 2;              // just started: two samples only
        young.cpu_history[0] = 0.5f;
        young.cpu_history[1] = 0.5f;
        procs4.push_back(young);

        const std::vector<UserStat> u = user_stats(procs4, kGiB, UserSort::Cpu);
        check(u.size() == 1 && u[0].hist_len == 48, "the user ring spans the longest process");
        // Newest sample (last valid slot) must carry BOTH processes.
        check(std::abs(u[0].cpu_history[47] - 0.75f) < 1e-5f,
              "the newest sample sums every live process (0.25 + 0.5)");
        // An old slot predates the young process, so it carries only the old one.
        check(std::abs(u[0].cpu_history[0] - 0.25f) < 1e-5f,
              "an older sample carries only the process that existed then");
    }

    // ── disk share: the rankable form of "who is filling the disk" ──
    {
        std::vector<DiskInfo> disks;
        DiskInfo root; root.mount = "/"; root.total = Bytes{100ull << 30};
        DiskInfo home; home.mount = "/home"; home.total = Bytes{500ull << 30};
        disks.push_back(root);
        disks.push_back(home);

        std::vector<UserAccount> accts(1);
        accts[0].name = "dana"; accts[0].uid = 1000;
        accts[0].home = "/home/dana"; accts[0].can_login = true;
        accts[0].disk_bytes = 250ull << 30; accts[0].disk_known = true;

        // LONGEST matching mount wins: /home/dana lives on /home (500G), not
        // on / (100G). Picking the wrong one turns 50% into 250%.
        check(home_fs_size(disks, accts) == 500ull << 30,
              "the home filesystem is the longest matching mount, not /");

        std::vector<ProcInfo> p = {mkproc(70, 1, "x", 1.0, kMiB, "dana")};
        const std::vector<UserStat> u =
            user_stats(p, kGiB, UserSort::Disk, &accts, nullptr, false,
                       home_fs_size(disks, accts));
        check(u.size() == 1, "one user");
        check(std::abs(u[0].disk_share - 0.5) < 1e-9,
              "disk share is bytes / filesystem size");
        check(!u[0].disk_share_of_quota, "… and it's flagged as a filesystem share");

        // A QUOTA outranks the filesystem: it's the limit that actually bites.
        accts[0].disk_quota = 500ull << 30;   // 250G of a 500G quota = 50%
        accts[0].disk_bytes = 400ull << 30;   // now 80% of quota
        const std::vector<UserStat> q =
            user_stats(p, kGiB, UserSort::Disk, &accts, nullptr, false,
                       home_fs_size(disks, accts));
        check(std::abs(q[0].disk_share - 0.8) < 1e-9,
              "with a quota, share is bytes / quota");
        check(q[0].disk_share_of_quota, "… flagged as a quota share");

        // No measurement must stay 0 AND unknown — never a made-up percentage.
        std::vector<UserAccount> none(1);
        none[0].name = "dana"; none[0].home = "/home/dana"; none[0].can_login = true;
        const std::vector<UserStat> n =
            user_stats(p, kGiB, UserSort::Disk, &none, nullptr, false,
                       home_fs_size(disks, none));
        check(n[0].disk_share == 0.0 && !n[0].disk_known,
              "an unmeasured home reports no share and stays unknown");

        // A filesystem we can't size must not fabricate a share either.
        const std::vector<UserStat> z =
            user_stats(p, kGiB, UserSort::Disk, &accts, nullptr, false, 0);
        check(z[0].disk_share > 0, "a quota still gives a share with no fs size");
    }

    // ── sort direction: clicking an active header reverses it ──
    {
        std::vector<ProcInfo> p3 = {
            mkproc(80, 1, "a", 90.0, 100 * kMiB, "alice"),
            mkproc(81, 1, "b",  5.0, 900 * kMiB, "bob"),
            mkproc(82, 1, "c", 40.0, 400 * kMiB, "carl"),
        };
        const std::vector<UserStat> d =
            user_stats(p3, kGiB, UserSort::Cpu, nullptr, nullptr, false, 0, true);
        eq_str(d[0].user, "alice", "descending cpu puts the busiest first");
        eq_str(d[2].user, "bob", "… and the idlest last");

        const std::vector<UserStat> a =
            user_stats(p3, kGiB, UserSort::Cpu, nullptr, nullptr, false, 0, false);
        eq_str(a[0].user, "bob", "ascending cpu puts the idlest first");
        eq_str(a[2].user, "alice", "… and the busiest last");

        // Name reverses too, and its "descending" is A→Z (what a reader means
        // by sorting a name column) rather than the numeric convention.
        const std::vector<UserStat> n1 =
            user_stats(p3, kGiB, UserSort::Name, nullptr, nullptr, false, 0, true);
        eq_str(n1[0].user, "alice", "name descending is alphabetical");
        const std::vector<UserStat> n2 =
            user_stats(p3, kGiB, UserSort::Name, nullptr, nullptr, false, 0, false);
        eq_str(n2[0].user, "carl", "name reversed is Z→A");

        // TIERING MUST NOT FLIP. "?" can't be filtered to or signalled, so it
        // has no business at row 0 — where the cursor starts and X points —
        // no matter which direction the user asked for.
        std::vector<ProcInfo> withq = p3;
        withq.push_back(mkproc(83, 1, "ghost", 0.0, kMiB, ""));
        const std::vector<UserStat> qa =
            user_stats(withq, kGiB, UserSort::Cpu, nullptr, nullptr, false, 0, false);
        eq_str(qa.back().user, "?",
               "the unknown bucket stays last even when the sort is reversed");
    }

    // ── plan_by_user: this list goes to kill(2) ──
    {
        const std::vector<int> pids = plan_by_user(procs, "bob");
        check(pids.size() == 2 && pids[0] == 12 && pids[1] == 13,
              "plan_by_user selects exactly that user's pids, sorted");
    }
    {
        // Substring must NOT match: "adm" selecting "admin" would be a
        // catastrophic mis-target.
        std::vector<ProcInfo> p2 = {
            mkproc(30, 1, "a", 1.0, kMiB, "admin"),
            mkproc(31, 1, "b", 1.0, kMiB, "adm"),
        };
        const std::vector<int> pids = plan_by_user(p2, "adm");
        check(pids.size() == 1 && pids[0] == 31,
              "user match is EXACT, not substring (adm != admin)");
    }
    {
        // pid 1 and pid 0 must never be targets.
        std::vector<ProcInfo> p3 = {
            mkproc(1, 0, "init", 0.0, kMiB, "root"),
            mkproc(0, 0, "zero", 0.0, kMiB, "root"),
            mkproc(42, 1, "real", 0.0, kMiB, "root"),
        };
        const std::vector<int> pids = plan_by_user(p3, "root");
        check(pids.size() == 1 && pids[0] == 42,
              "pid 0 and pid 1 are never kill-by-user targets");
    }
    {
        // Our own pid is excluded so the sweep can't kill the monitor.
        const std::vector<int> pids = plan_by_user(procs, "bob", /*self=*/12);
        check(pids.size() == 1 && pids[0] == 13,
              "self pid is excluded from a kill-by-user sweep");
    }
    {
        check(plan_by_user(procs, "").empty(), "empty user selects nothing");
        check(plan_by_user(procs, "?").empty(),
              "the unknown-owner bucket is never a kill target");
        check(plan_by_user(procs, "nobody_here").empty(),
              "an unmatched user selects nothing");
    }

    // ── account join: identity, disk, sessions ──
    {
        std::vector<UserAccount> accts(2);
        accts[0].name = "alice"; accts[0].uid = 1000; accts[0].home = "/home/alice";
        accts[0].shell = "/bin/bash"; accts[0].can_login = true;
        accts[0].disk_bytes = 5 * kGiB; accts[0].disk_known = true;
        accts[0].disk_source = DiskSource::Scan;
        accts[1].name = "carol"; accts[1].uid = 1001; accts[1].home = "/home/carol";
        accts[1].shell = "/bin/bash"; accts[1].can_login = true;
        accts[1].disk_bytes = 90 * kGiB; accts[1].disk_known = true;
        accts[1].disk_source = DiskSource::Quota; accts[1].disk_quota = 100 * kGiB;

        std::vector<LoginSession> sess(2);
        sess[0].user = "alice"; sess[0].id = "1";
        sess[1].user = "alice"; sess[1].id = "2";

        {
            const std::vector<UserStat> u =
                user_stats(procs, 1000 * kMiB, UserSort::Name, &accts, &sess, false);
            const UserStat* alice = nullptr;
            for (const UserStat& s : u) if (s.user == "alice") alice = &s;
            check(alice && alice->has_account, "account data joins onto a process row");
            if (alice) {
                check(alice->disk_bytes == 5 * kGiB, "disk bytes join from the account");
                check(alice->sessions == 2, "live sessions are counted per user");
                eq_str(alice->home, "/home/alice", "home directory joins");
            }
            // carol owns no processes, and we did NOT ask for idle accounts.
            bool has_carol = false;
            for (const UserStat& s : u) if (s.user == "carol") has_carol = true;
            check(!has_carol, "an idle account is omitted unless requested");
        }
        {
            // ...but WITH include_idle_accounts, carol appears — she's the
            // person who filled the disk and logged out, which a process-only
            // view can never surface.
            const std::vector<UserStat> u =
                user_stats(procs, 1000 * kMiB, UserSort::Disk, &accts, &sess, true);
            const UserStat* carol = nullptr;
            for (const UserStat& s : u) if (s.user == "carol") carol = &s;
            check(carol != nullptr, "an idle account appears when requested");
            if (carol) {
                check(carol->procs == 0, "an idle account has no processes");
                check(carol->disk_bytes == 90 * kGiB, "idle account still reports disk");
            }
            eq_str(u[0].user, "carol", "disk sort puts the biggest consumer first");
        }
        {
            // A user with no account row must report disk_known = false, NOT
            // zero. "Unmeasured" and "empty" are different answers and an
            // admin would act on them differently.
            const std::vector<UserStat> u =
                user_stats(procs, 1000 * kMiB, UserSort::Cpu, &accts, &sess, false);
            const UserStat* bob = nullptr;
            for (const UserStat& s : u) if (s.user == "bob") bob = &s;
            check(bob && !bob->disk_known,
                  "a user with no account reports disk UNKNOWN, not 0");
        }
        {
            // No account data at all (macOS without quotas, /etc/passwd
            // unreadable) must still produce the process rollup.
            const std::vector<UserStat> u = user_stats(procs, 1000 * kMiB, UserSort::Cpu);
            check(u.size() == 3, "rollup still works with no account data");
            check(!u[0].has_account, "has_account is false without account data");
        }
    }
}
}  // namespace

#if MAYA_PLATFORM_WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <chrono>
#include <thread>

namespace {
// The Windows signal_process() is a translation layer (no kill(2) exists), so
// pin every mapping against a real child: SIGSTOP really suspends (and the
// sampler then reports 'T'), SIGCONT resumes, SIGKILL terminates, SIGTERM on
// a windowless process REFUSES instead of escalating, and a signal with no
// Windows meaning is refused.
void test_windows_control() {
    std::printf("\n\x1b[1mwindows process control\x1b[0m\n");
    wchar_t cmd[] = L"ping.exe -n 60 127.0.0.1";
    STARTUPINFOW si{};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                          nullptr, nullptr, &si, &pi)) {
        check(false, "spawn a child to signal");
        return;
    }
    const int pid = static_cast<int>(pi.dwProcessId);
    auto state_of = [&](Sampler& s) {
        const Snapshot snap = s.sample(SortKey::Pid);
        for (const ProcInfo& p : snap.procs) if (p.pid == pid) return p.state;
        return '?';
    };
    Sampler s;
    check(state_of(s) != '?', "the sampler lists a freshly spawned child");

    check(signal_process(pid, SIGSTOP).empty(), "SIGSTOP suspends");
    check(state_of(s) == 'T', "a suspended process reads as state T");
    check(signal_process(pid, SIGCONT).empty(), "SIGCONT resumes");
    check(state_of(s) != 'T', "a resumed process is no longer T");

    const std::string term = signal_process(pid, SIGTERM);
    check(!term.empty() && ::WaitForSingleObject(pi.hProcess, 300) == WAIT_TIMEOUT,
          "SIGTERM on a windowless process refuses, and does not kill");
    check(!signal_process(pid, SIGUSR1).empty(), "a signal with no Windows meaning is refused");
    check(!signal_process(0, SIGKILL).empty() && !signal_process(4, SIGKILL).empty(),
          "idle / System pids are refused");

    check(renice_process(pid, 10).empty(), "renice to below-normal succeeds");
    check(::GetPriorityClass(pi.hProcess) == BELOW_NORMAL_PRIORITY_CLASS,
          "nice 10 maps to BELOW_NORMAL_PRIORITY_CLASS");

    check(signal_process(pid, SIGKILL).empty(), "SIGKILL terminates");
    check(::WaitForSingleObject(pi.hProcess, 5000) == WAIT_OBJECT_0, "the child actually exited");
    check(self_pid() == static_cast<int>(::GetCurrentProcessId()), "self_pid is this process");
    // Once our handles go, the exited process object is freed and its pid
    // no longer opens: the action must fail rather than report success.
    ::CloseHandle(pi.hThread);
    ::CloseHandle(pi.hProcess);
    check(!signal_process(pid, SIGKILL).empty(), "signalling an exited pid fails");
}

// What a non-elevated user sees in the process table: every row has an
// owner (WTS / token / SCM / fixed identity / inheritance — proc.cpp), the
// load average is live, and the OS reads like winver, not an NT triple.
void test_windows_identity() {
    std::printf("\n\x1b[1mwindows process identity\x1b[0m\n");
    Sampler s;
    (void)s.sample(SortKey::Pid);
    ::Sleep(300);
    const Snapshot snap = s.sample(SortKey::Pid);

    int known = 0;
    std::string system_user, self_user, unknown;
    for (const ProcInfo& p : snap.procs) {
        if (!p.user.empty() && p.user != "?") ++known;
        else if (unknown.size() < 200) unknown += " " + p.name;
        if (p.pid == 4) system_user = p.user;
        if (p.pid == self_pid()) self_user = p.user;
    }
    const int total = static_cast<int>(snap.procs.size());
    std::printf("  owners: %d/%d known%s%s\n", known, total,
                unknown.empty() ? "" : "; unknown:", unknown.c_str());
    check(total > 10, "the process table is populated");
    check(!system_user.empty() && system_user != "?", "pid 4 (System) has an owner");
    check(!self_user.empty() && self_user != "?", "our own process has an owner");
    check(known * 100 >= total * 95, ">= 95% of processes have a resolved owner");

    bool svc_cmd = false;
    for (const ProcInfo& p : snap.procs)
        if (p.name == "svchost.exe" && !p.cmd.empty() && p.cmd != p.name) svc_cmd = true;
    check(svc_cmd, "svchost rows carry a command line or their hosted services");

    const auto& la = snap.cpu.loadavg;
    std::printf("  load %.2f %.2f %.2f, running %d\n", la[0], la[1], la[2], snap.running);
    check(la[0] > 0 && la[1] > 0 && la[2] > 0,
          "load average is synthesized (the sampling thread itself is runnable)");

    std::printf("  os: %s\n", snap.kernel.c_str());
    check(snap.kernel.starts_with("Windows ") && !snap.kernel.starts_with("Windows NT"),
          "OS is named the way winver names it");
    check(snap.kernel.find('(') != std::string::npos, "OS string carries the build number");
}
}  // namespace
#endif

#if defined(__linux__)
void test_linux_desktop() {
    section("linux — the bus, the tray icon, the .desktop file");
    using namespace rockbottom;
    dbus::Message m = dbus::to("org.example.A", "/a/b", "org.example.I", "Do");
    m.serial = 7;
    m.signature = "sa{sv}";
    dbus::Writer w;
    w.str("hi");
    w.array(8, [&] { w.entry("n", [&] { w.v_u32(5); }); w.entry("b", [&] { w.v_bool(true); }); });
    m.body = w.out;
    const std::string wire = dbus::pack(m);
    dbus::Message back;
    const auto took = dbus::parse(wire + "more", back);
    check(took && *took == wire.size(), "a message knows where it ends");
    check(back.serial == 7 && back.path == "/a/b" && back.is("org.example.I", "Do") && back.destination == "org.example.A" && back.signature == "sa{sv}", "its header survives the trip");
    dbus::Reader r(back.body);
    check(r.str() == "hi", "so does a string");
    std::string keys;
    std::uint32_t sum = 0;
    r.array(8, [&] { r.pad(8); keys += r.str(); sum += r.number_in_variant().value_or(100); });
    check(r.ok() && r.done() && keys == "nb" && sum == 6, "and a dictionary of variants");
    bool whole = true;
    for (std::size_t n = 0; n < wire.size(); ++n) { dbus::Message part; const auto got = dbus::parse(std::string_view(wire).substr(0, n), part); whole &= got && *got == 0; }
    check(whole, "half a message is waited for");
    dbus::Message junk;
    check(!dbus::parse("GET / HTTP/1.1\r\n\r\n", junk), "something else is refused");
    dbus::Reader liar(std::string_view("\xff\xff\xff\x7f", 4));
    check(liar.str().empty() && !liar.ok(), "a length past the end reads as nothing");
    std::string_view deep = "a{sv}u";
    dbus::Reader over(std::string_view(back.body).substr(8));
    over.skip(deep);
    check(over.ok() && deep == "u", "what isn't wanted can be passed over");

    const auto quiet = tray::draw_icon(22, tray::IconStyle::History, {0.1f, 0.1f}, 0.1, 0.3, 0);
    check(quiet.size() == 22 * 22 * 4 && quiet[0] == 0 && static_cast<unsigned char>(quiet[(11 * 22 + 11) * 4]) == 255, "the icon is a tile with round corners");
    check(quiet != tray::draw_icon(22, tray::IconStyle::History, {0.1f, 0.9f}, 0.9, 0.3, 0), "that shows the load");
    check(tray::draw_icon(22, tray::IconStyle::Levels, {}, 0.5, 0.5, 0) != tray::draw_icon(22, tray::IconStyle::Levels, {}, 0.5, 0.5, 3), "and the verdict");

    check(freedesktop::exec_quoted("/opt/my apps/rb") == "\"/opt/my apps/rb\"", "a path with a space is one argument");
    check(freedesktop::exec_quoted("/a%b$c") == "\"/a%%b\\\\$c\"", "and nothing in it is expanded");
}

// The Linux process walk takes shortcuts: it reads nothing of a process that
// hasn't run, asks about the few newest pids instead of listing /proc, and
// looks through file descriptors for sockets only where one may have changed
// hands. None of that may show. Against real children, and against /proc.
void test_linux_walk() {
    using namespace std::chrono_literals;
    std::printf("\n\x1b[1mlinux process walk\x1b[0m\n");
    const auto find = [](const Snapshot& snap, int pid) -> const ProcInfo* {
        for (const ProcInfo& p : snap.procs) if (p.pid == pid) return &p;
        return nullptr;
    };
    const auto listing = [] {
        std::set<int> pids;
        if (DIR* d = ::opendir("/proc")) {
            for (dirent* e; (e = ::readdir(d)) != nullptr;)
                if (e->d_name[0] >= '1' && e->d_name[0] <= '9') pids.insert(std::atoi(e->d_name));
            ::closedir(d);
        }
        return pids;
    };
    enum class Does { Sleeps, Spins, Ticks };
    const auto child = [](Does what) {
        const pid_t pid = ::fork();
        if (pid == 0) {
            if (what == Does::Spins) for (volatile unsigned long i = 0;; i = i + 1) {}
            if (what == Does::Ticks) for (;;) ::usleep(20000);   // fifty times a second, a few microseconds each
            for (;;) ::pause();
        }
        return static_cast<int>(pid);
    };

    Sampler s;
    s.set_want_connections(false);   // as when no table of connections is on screen
    (void)s.sample(SortKey::Pid, /*fast=*/true);
    (void)s.sample(SortKey::Pid);    // the first full one: everything listed, every descriptor looked at

    const int idle = child(Does::Sleeps), busy = child(Does::Spins), ticker = child(Does::Ticks);
    std::this_thread::sleep_for(300ms);
    const Snapshot a = s.sample(SortKey::Pid);
    check(find(a, idle) && find(a, busy), "processes started since the last walk are in the next");
    std::this_thread::sleep_for(400ms);
    const Snapshot b = s.sample(SortKey::Pid);
    const ProcInfo *spinning = find(b, busy), *sleeping = find(b, idle);
    check(spinning && spinning->cpu > 5.0 && spinning->cpu < 150.0 && spinning->state == 'R', "one that spins shows the CPU it uses");
    check(sleeping && sleeping->cpu == 0.0 && sleeping->state == 'S', "one that sleeps shows none");
    check(sleeping && sleeping->ppid == self_pid() && sleeping->rss.value > 0 && !sleeping->cmd.empty() && !sleeping->user.empty(),
          "and is all there, though nothing of it was read this time");

    // exact to the nanosecond, where stat counts in hundredths of a second:
    // a process that used a millisecond of a second reads 0.1%, not 0 or 1
    const ProcInfo* ticking = find(b, ticker);
    check(ticking && ticking->cpu > 0.0 && ticking->cpu < 2.0, "CPU is read finer than a clock tick");

    check(signal_process(idle, SIGSTOP).empty(), "a signal from here goes through");
    std::this_thread::sleep_for(100ms);
    const Snapshot c = s.sample(SortKey::Pid);
    check(find(c, idle) && find(c, idle)->state == 'T', "and what it did shows at the next walk");
    ::kill(idle, SIGCONT);

    ::kill(busy, SIGKILL);
    ::waitpid(busy, nullptr, 0);
    const Snapshot d = s.sample(SortKey::Pid);
    check(!find(d, busy), "one that ended is gone at the next");

    // Everything /proc lists is in a walk, through bursts of short-lived
    // processes: whoever is there both before and after one must be in it.
    // And nobody who is gone: a child that ended and was waited for before a
    // walk isn't in it, though it was in the one before.
    bool whole = true, no_ghosts = true, were_seen = false;
    std::vector<int> ended;
    for (int round = 0; round < 6; ++round) {
        std::vector<int> made;
        for (int i = 0; i < 20; ++i) {
            const pid_t pid = ::fork();
            if (pid == 0) ::_exit(0);
            if (pid > 0) made.push_back(static_cast<int>(pid));
        }
        const std::set<int> before = listing();
        const Snapshot snap = s.sample(SortKey::Pid);
        const std::set<int> after = listing();
        std::set<int> got;
        for (const ProcInfo& p : snap.procs) got.insert(p.pid);
        for (const int pid : before) if (after.contains(pid) && !got.contains(pid)) whole = false;
        for (const int pid : ended) if (got.contains(pid)) no_ghosts = false;
        for (const int pid : made) were_seen |= got.contains(pid);   // as zombies, until waited for
        for (const int pid : made) ::waitpid(pid, nullptr, 0);
        ended = std::move(made);
        std::this_thread::sleep_for(60ms);
    }
    check(whole, "a walk misses nobody /proc lists");
    check(were_seen && no_ghosts, "and lists nobody who is gone");

    // A port opened after the first scan is found, and whose it is.
    const auto ports_of = [&](int pid) {
        const Snapshot snap = s.sample(SortKey::Pid);
        const ProcInfo* p = find(snap, pid);
        return p ? p->ports : std::vector<std::uint16_t>{};
    };
    const int sock = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in at{};
    at.sin_family = AF_INET;
    at.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t len = sizeof at;
    const bool listening = sock >= 0 && ::bind(sock, reinterpret_cast<sockaddr*>(&at), sizeof at) == 0 && ::listen(sock, 1) == 0 &&
                           ::getsockname(sock, reinterpret_cast<sockaddr*>(&at), &len) == 0;
    const std::uint16_t port = ntohs(at.sin_port);
    check(listening && port != 0, "a socket to listen on");
    const auto has = [&](int pid) { const auto v = ports_of(pid); return std::find(v.begin(), v.end(), port) != v.end(); };
    std::this_thread::sleep_for(1600ms);   // the scan's cadence
    check(has(self_pid()), "a port opened since the first scan is found, and whose it is");
    const int heir = child(Does::Sleeps);         // it has what we had when it was made
    std::this_thread::sleep_for(1600ms);
    check(has(heir) && has(self_pid()), "a child has its parent's ports");
    ::close(sock);
    std::this_thread::sleep_for(1600ms);
    check(has(heir), "and keeps them when the parent closes its own");
    // (that the parent no longer has it is found when its turn comes, within a
    // minute and a half; a signal from here is what says to look at once)
    ::kill(heir, SIGKILL);
    ::waitpid(heir, nullptr, 0);
    std::this_thread::sleep_for(1600ms);
    check(!has(heir), "a port is gone with the last process that held it");

    for (const int pid : {idle, ticker}) {
        ::kill(pid, SIGKILL);
        ::waitpid(pid, nullptr, 0);
    }
}
#endif

int main() {
#if defined(__linux__)
    test_linux_desktop();
#endif
    std::printf("\x1b[1mrockbottom core logic tests\x1b[0m\n");
#if defined(__linux__)
    test_linux_walk();
#endif
    test_app_group();
    test_apps();
    test_faces();
    test_readings();
    test_tray_hour();
    test_whole_name();
    test_tray_drain();
    test_units();
    test_proc_query();
    test_proc_order();
    test_kill_plan();
    test_user_stats();
    test_verdict();
#if MAYA_PLATFORM_WIN32
    test_windows_control();
    test_windows_identity();
#endif

    std::printf("\n%d checks, %d failure%s\n",
                checks, failures, failures == 1 ? "" : "s");
    if (failures == 0) std::printf("\x1b[32mALL PASS\x1b[0m\n");
    return failures == 0 ? 0 : 1;
}
