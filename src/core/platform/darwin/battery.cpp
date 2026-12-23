// platform/darwin/battery.cpp — IOKit power-source (IOPS) battery state.
//
// The macOS analogue of /sys/class/power_supply/BAT*. IOPSCopyPowerSourcesInfo
// returns a blob describing every power source; we read the first internal
// battery's current-vs-max capacity (as a percentage) and charging state. On a
// desktop Mac with no battery the source list is empty and Battery stays absent
// — exactly what the corner chip expects.

#include "../../sampler.hpp"
#include "mach_util.hpp"   // pulls in the _Static_assert shim before Apple headers

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <IOKit/ps/IOPSKeys.h>
#include <IOKit/ps/IOPowerSources.h>

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <string>
#include <sys/wait.h>
#include <unistd.h>

namespace rockbottom {

namespace {

int cf_int(CFDictionaryRef d, CFStringRef key, int fallback = -1) {
    auto n = static_cast<CFNumberRef>(CFDictionaryGetValue(d, key));
    if (!n) return fallback;
    int v = fallback;
    CFNumberGetValue(n, kCFNumberIntType, &v);
    return v;
}

bool cf_str_is(CFDictionaryRef d, CFStringRef key, CFStringRef want) {
    auto s = static_cast<CFStringRef>(CFDictionaryGetValue(d, key));
    return s && CFStringCompare(s, want, 0) == kCFCompareEqualTo;
}

bool cf_flag(CFDictionaryRef d, CFStringRef key) {
    auto b = static_cast<CFBooleanRef>(CFDictionaryGetValue(d, key));
    return b && CFBooleanGetValue(b);
}

/// What the gauge itself reports beyond IOPS: wear and current.
void read_gauge(Battery& b) {
    const io_service_t svc = ::IOServiceGetMatchingService(0, ::IOServiceMatching("AppleSmartBattery"));
    if (!svc) return;
    const auto number = [svc](CFStringRef key) {
        std::int64_t v = 0;
        if (CFTypeRef ref = ::IORegistryEntryCreateCFProperty(svc, key, kCFAllocatorDefault, 0)) {
            if (::CFGetTypeID(ref) == ::CFNumberGetTypeID()) ::CFNumberGetValue(static_cast<CFNumberRef>(ref), kCFNumberSInt64Type, &v);
            ::CFRelease(ref);
        }
        return v;
    };
    if (const auto n = number(CFSTR("CycleCount")); n > 0) b.cycles = static_cast<int>(n);
    if (const auto mv = number(CFSTR("Voltage")); mv > 0) b.voltage_v = static_cast<double>(mv) / 1000.0;
    b.current_ma = static_cast<double>(number(CFSTR("Amperage")));   // negative while draining
    ::IOObjectRelease(svc);
}

/// "Maximum Capacity" as System Settings gives it, in %, or 0. Dividing the
/// gauge's own capacities comes out a few points off, and two different
/// answers to that question are worse than none.
int ask_capacity() {
    int out[2];
    if (::pipe(out) != 0) return 0;
    for (const int fd : out) (void)::fcntl(fd, F_SETFD, FD_CLOEXEC);
    posix_spawn_file_actions_t files;
    posix_spawnattr_t attr;
    ::posix_spawn_file_actions_init(&files);
    ::posix_spawnattr_init(&attr);
    ::posix_spawn_file_actions_addopen(&files, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
    ::posix_spawn_file_actions_adddup2(&files, out[1], STDOUT_FILENO);
    ::posix_spawn_file_actions_addopen(&files, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    ::posix_spawnattr_setflags(&attr, POSIX_SPAWN_CLOEXEC_DEFAULT);
    char exe[] = "/usr/sbin/system_profiler", what[] = "SPPowerDataType", as[] = "-json", path[] = "PATH=/usr/bin:/bin:/usr/sbin:/sbin";
    char* argv[] = {exe, what, as, nullptr};
    char* envp[] = {path, nullptr};
    pid_t pid = 0;
    const int err = ::posix_spawn(&pid, exe, &files, &attr, argv, envp);
    ::posix_spawnattr_destroy(&attr);
    ::posix_spawn_file_actions_destroy(&files);
    ::close(out[1]);
    if (err != 0) { ::close(out[0]); return 0; }
    std::string text;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    for (;;) {
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(until - std::chrono::steady_clock::now()).count();
        pollfd p{out[0], POLLIN, 0};
        const int ready = left > 0 ? ::poll(&p, 1, static_cast<int>(left)) : 0;
        if (ready < 0 && errno == EINTR) continue;
        if (ready <= 0) { ::kill(pid, SIGKILL); break; }
        char buf[4096];
        const ssize_t n = ::read(out[0], buf, sizeof buf);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0 || text.size() > 65536) break;
        text.append(buf, static_cast<std::size_t>(n));
    }
    ::close(out[0]);
    int status = 0;
    while (::waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    const auto key = text.find("\"sppower_battery_health_maximum_capacity\"");
    if (key == std::string::npos) return 0;
    const auto digit = text.find_first_of("0123456789", text.find(':', key));
    const int pct = digit == std::string::npos ? 0 : std::atoi(text.c_str() + digit);
    return pct > 0 && pct <= 100 ? pct : 0;
}

}  // namespace

void Sampler::sample_battery(Battery& b) {
    CFTypeRef blob = ::IOPSCopyPowerSourcesInfo();
    if (!blob) return;
    CFArrayRef list = ::IOPSCopyPowerSourcesList(blob);
    if (list) {
        for (CFIndex i = 0, n = CFArrayGetCount(list); i < n; ++i) {
            auto src = ::IOPSGetPowerSourceDescription(blob, CFArrayGetValueAtIndex(list, i));
            if (!src) continue;
            if (!cf_str_is(src, CFSTR(kIOPSTypeKey), CFSTR(kIOPSInternalBatteryType))) continue;

            int cur = cf_int(src, CFSTR(kIOPSCurrentCapacityKey), -1);
            int max = cf_int(src, CFSTR(kIOPSMaxCapacityKey), 100);
            if (cur < 0) continue;
            b.present = true;
            b.percent = max > 0 ? cur * 100 / max : cur;
            const bool mains = cf_str_is(src, CFSTR(kIOPSPowerSourceStateKey), CFSTR(kIOPSACPowerValue));
            if (mains) b.plug = "AC";
            b.charging = mains && (cf_flag(src, CFSTR(kIOPSIsChargingKey)) || cf_flag(src, CFSTR(kIOPSIsChargedKey)));
            // Zero or less: still estimating, or held where it is.
            const int left = !mains ? cf_int(src, CFSTR(kIOPSTimeToEmptyKey)) : b.charging ? cf_int(src, CFSTR(kIOPSTimeToFullChargeKey)) : 0;
            if (left > 0) b.minutes_left = left;
            read_gauge(b);
            if (want_battery_health_.load(std::memory_order_relaxed)) {
                const auto now = std::chrono::steady_clock::now();
                if (battery_capacity_at_.time_since_epoch().count() == 0 || now - battery_capacity_at_ > std::chrono::hours(1)) {
                    battery_capacity_ = ask_capacity();
                    battery_capacity_at_ = now;
                }
            }
            b.capacity_pct = battery_capacity_;
            break;
        }
        CFRelease(list);
    }
    CFRelease(blob);
}

}  // namespace rockbottom
