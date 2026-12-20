// platform/windows/win_util.hpp — Win32/NT helpers shared by the Windows backend.
//
// The Windows analogue of linux/procfs.hpp + darwin/mach_util.hpp: string
// conversion at the UTF-16 boundary, the few ntdll entry points the backend
// needs (resolved once at runtime, so rb links no import library beyond the
// documented SDK ones), and the cross-tick state Sampler keeps opaque.
//
// On NtQuerySystemInformation. The process walk uses SystemProcessInformation
// rather than Toolhelp + OpenProcess per pid, for the same reason Task Manager
// and Process Explorer do: one call returns every process WITH its CPU times,
// creation time, memory counters, I/O counters, handle count and per-thread
// states, and needs no access right on any process. Toolhelp gives a name and
// a ppid; everything else would cost an OpenProcess that fails for protected
// and other-user processes, leaving most of the table blank unelevated. The
// struct layouts below are the stable x64/x86 ones documented by winternl.h
// (partially) and used unchanged since Windows Vista; static_asserts pin them.

#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <windows.h>

#include "../../sampler.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rockbottom::win {

// ── UTF-16 <-> UTF-8 ────────────────────────────────────────────────────────
inline std::string narrow(const wchar_t* w, std::size_t len) {
    if (!w || len == 0) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(len),
                                        nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, w, static_cast<int>(len), s.data(), n, nullptr, nullptr);
    return s;
}
inline std::string narrow(const wchar_t* w) { return w ? narrow(w, std::wcslen(w)) : std::string{}; }
inline std::string narrow(const std::wstring& w) { return narrow(w.data(), w.size()); }

inline std::wstring widen(std::string_view s) {
    if (s.empty()) return {};
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

// FILETIME / LARGE_INTEGER in 100ns units.
inline std::uint64_t u64(const FILETIME& ft) {
    return (static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}
// 100ns ticks since 1601-01-01 -> unix seconds (0 for anything before 1970).
inline std::uint64_t filetime_to_unix(std::uint64_t t100ns) {
    constexpr std::uint64_t kEpochDelta = 116444736000000000ull;   // 1601 -> 1970
    return t100ns > kEpochDelta ? (t100ns - kEpochDelta) / 10000000ull : 0;
}

// RAII for a HANDLE (INVALID_HANDLE_VALUE and null both mean "none").
class Handle {
public:
    Handle() = default;
    explicit Handle(HANDLE h) : h_(h) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& o) noexcept : h_(o.h_) { o.h_ = nullptr; }
    Handle& operator=(Handle&& o) noexcept {
        if (this != &o) { reset(); h_ = o.h_; o.h_ = nullptr; }
        return *this;
    }
    ~Handle() { reset(); }
    void reset() {
        if (h_ && h_ != INVALID_HANDLE_VALUE) ::CloseHandle(h_);
        h_ = nullptr;
    }
    [[nodiscard]] HANDLE get() const { return h_; }
    explicit operator bool() const { return h_ && h_ != INVALID_HANDLE_VALUE; }
private:
    HANDLE h_ = nullptr;
};

// ── ntdll, resolved once ────────────────────────────────────────────────────
using NTSTATUS_ = LONG;
inline constexpr NTSTATUS_ kStatusInfoLengthMismatch = static_cast<NTSTATUS_>(0xC0000004L);
inline constexpr NTSTATUS_ kStatusBufferTooSmall     = static_cast<NTSTATUS_>(0xC0000023L);
inline bool nt_ok(NTSTATUS_ s) { return s >= 0; }

enum : ULONG {
    kSystemPerformanceInformation          = 2,
    kSystemProcessInformation              = 5,
    kSystemProcessorPerformanceInformation = 8,
    kSystemPageFileInformation             = 18,
};
inline constexpr ULONG kProcessCommandLineInformation = 60;   // Windows 8.1+

struct Ntdll {
    using QSI   = NTSTATUS_(NTAPI*)(ULONG, PVOID, ULONG, PULONG);
    using QSIEx = NTSTATUS_(NTAPI*)(ULONG, PVOID, ULONG, PVOID, ULONG, PULONG);
    using QIP   = NTSTATUS_(NTAPI*)(HANDLE, ULONG, PVOID, ULONG, PULONG);
    using Proc  = NTSTATUS_(NTAPI*)(HANDLE);
    using RtlVer = NTSTATUS_(NTAPI*)(OSVERSIONINFOW*);

    QSI    query_system = nullptr;
    QSIEx  query_system_ex = nullptr;
    QIP    query_process = nullptr;
    Proc   suspend = nullptr;
    Proc   resume = nullptr;
    RtlVer rtl_get_version = nullptr;

    static const Ntdll& get() {
        static const Ntdll n = [] {
            Ntdll r;
            if (HMODULE m = ::GetModuleHandleW(L"ntdll.dll")) {
                auto sym = [m](const char* name) {
                    return reinterpret_cast<void*>(::GetProcAddress(m, name));
                };
                r.query_system    = reinterpret_cast<QSI>(sym("NtQuerySystemInformation"));
                r.query_system_ex = reinterpret_cast<QSIEx>(sym("NtQuerySystemInformationEx"));
                r.query_process   = reinterpret_cast<QIP>(sym("NtQueryInformationProcess"));
                r.suspend         = reinterpret_cast<Proc>(sym("NtSuspendProcess"));
                r.resume          = reinterpret_cast<Proc>(sym("NtResumeProcess"));
                r.rtl_get_version = reinterpret_cast<RtlVer>(sym("RtlGetVersion"));
            }
            return r;
        }();
        return n;
    }
};

// Query a variable-size system information class into `buf`, growing it until
// it fits. The process list changes size between the probe and the read, so
// grow with headroom and retry rather than trusting the returned length.
inline bool query_system_info(ULONG cls, std::vector<std::byte>& buf) {
    const auto qsi = Ntdll::get().query_system;
    if (!qsi) return false;
    if (buf.empty()) buf.resize(64 * 1024);
    for (int attempt = 0; attempt < 8; ++attempt) {
        ULONG need = 0;
        const NTSTATUS_ st = qsi(cls, buf.data(), static_cast<ULONG>(buf.size()), &need);
        if (nt_ok(st)) return true;
        if (st != kStatusInfoLengthMismatch && st != kStatusBufferTooSmall) return false;
        const std::size_t want = std::max<std::size_t>(need, buf.size()) + buf.size() / 2;
        buf.resize(want);
    }
    return false;
}

// ── NT structures (stable layouts, see header comment) ──────────────────────
struct UnicodeStr {
    USHORT Length;          // bytes, not chars
    USHORT MaximumLength;
    PWSTR  Buffer;
};

struct SysThreadInfo {
    LARGE_INTEGER KernelTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER CreateTime;
    ULONG         WaitTime;
    PVOID         StartAddress;
    HANDLE        UniqueProcess;
    HANDLE        UniqueThread;
    LONG          Priority;
    LONG          BasePriority;
    ULONG         ContextSwitches;
    ULONG         ThreadState;     // KTHREAD_STATE: 1 Ready, 2 Running, 3 Standby, 5 Waiting
    ULONG         WaitReason;      // KWAIT_REASON: 5 Suspended
};

struct SysProcessInfo {
    ULONG         NextEntryOffset;
    ULONG         NumberOfThreads;
    LARGE_INTEGER WorkingSetPrivateSize;
    ULONG         HardFaultCount;
    ULONG         NumberOfThreadsHighWatermark;
    ULONGLONG     CycleTime;
    LARGE_INTEGER CreateTime;
    LARGE_INTEGER UserTime;
    LARGE_INTEGER KernelTime;
    UnicodeStr    ImageName;
    LONG          BasePriority;
    HANDLE        UniqueProcessId;
    HANDLE        InheritedFromUniqueProcessId;
    ULONG         HandleCount;
    ULONG         SessionId;
    ULONG_PTR     UniqueProcessKey;
    SIZE_T        PeakVirtualSize;
    SIZE_T        VirtualSize;
    ULONG         PageFaultCount;
    SIZE_T        PeakWorkingSetSize;
    SIZE_T        WorkingSetSize;
    SIZE_T        QuotaPeakPagedPoolUsage;
    SIZE_T        QuotaPagedPoolUsage;
    SIZE_T        QuotaPeakNonPagedPoolUsage;
    SIZE_T        QuotaNonPagedPoolUsage;
    SIZE_T        PagefileUsage;
    SIZE_T        PeakPagefileUsage;
    SIZE_T        PrivatePageCount;
    LARGE_INTEGER ReadOperationCount;
    LARGE_INTEGER WriteOperationCount;
    LARGE_INTEGER OtherOperationCount;
    LARGE_INTEGER ReadTransferCount;
    LARGE_INTEGER WriteTransferCount;
    LARGE_INTEGER OtherTransferCount;
    // SysThreadInfo Threads[NumberOfThreads] follows immediately.
};

struct SysCpuPerf {           // SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION
    LARGE_INTEGER IdleTime;
    LARGE_INTEGER KernelTime;  // INCLUDES idle time
    LARGE_INTEGER UserTime;
    LARGE_INTEGER DpcTime;
    LARGE_INTEGER InterruptTime;
    ULONG         InterruptCount;
};

struct SysPageFile {          // SYSTEM_PAGEFILE_INFORMATION
    ULONG      NextEntryOffset;
    ULONG      TotalSize;      // pages
    ULONG      TotalInUse;     // pages
    ULONG      PeakUsage;
    UnicodeStr PageFileName;
};

#if defined(_WIN64)
static_assert(sizeof(SysProcessInfo) == 0x100, "SYSTEM_PROCESS_INFORMATION layout (x64)");
static_assert(sizeof(SysThreadInfo)  == 0x50,  "SYSTEM_THREAD_INFORMATION layout (x64)");
#else
static_assert(sizeof(SysProcessInfo) == 0xB8,  "SYSTEM_PROCESS_INFORMATION layout (x86)");
static_assert(sizeof(SysThreadInfo)  == 0x40,  "SYSTEM_THREAD_INFORMATION layout (x86)");
#endif
static_assert(sizeof(SysCpuPerf) == 48, "SYSTEM_PROCESSOR_PERFORMANCE_INFORMATION layout");

// SYSTEM_PERFORMANCE_INFORMATION is long and has grown across releases; we
// read only its leading cumulative counters, by offset, from a buffer large
// enough for every version. All are 32-bit page/event counts that wrap, so
// deltas are taken in uint32 arithmetic.
// One network adapter worth polling (see net.cpp).
struct NetRow {
    std::uint64_t luid = 0;
    std::string   name;
    std::string   ip4;
};

struct SysPerfCounters {
    std::uint32_t page_faults = 0;   // PageFaultCount
    std::uint32_t page_reads = 0;    // PageReadCount        (pages read from disk)
    std::uint32_t dirty_writes = 0;  // DirtyPagesWriteCount (pagefile writes)
    std::uint32_t mapped_writes = 0; // MappedPagesWriteCount (mapped-file writes)
    bool ok = false;
};
inline SysPerfCounters query_perf_counters() {
    SysPerfCounters c;
    const auto qsi = Ntdll::get().query_system;
    if (!qsi) return c;
    alignas(8) std::byte buf[4096] = {};
    ULONG got = 0;
    if (!nt_ok(qsi(kSystemPerformanceInformation, buf, sizeof buf, &got)) || got < 112) return c;
    auto at = [&](std::size_t off) {
        std::uint32_t v;
        std::memcpy(&v, buf + off, sizeof v);
        return v;
    };
    c.page_faults   = at(60);
    c.page_reads    = at(80);
    c.dirty_writes  = at(96);
    c.mapped_writes = at(104);
    c.ok = true;
    return c;
}

// Windows base priority -> the nice-like scale the UI speaks (-20..19). The
// priority CLASS is what a user changes (Task Manager's "Set priority"), and
// each class pins a base priority: Idle 4, Below 6, Normal 8, Above 10,
// High 13, Realtime 24. Nearest-class mapping keeps foreground boosts (9-10
// on a Normal process) reading as Normal-ish rather than a different class.
inline int nice_of_base_priority(long base) {
    if (base <= 4)  return 19;
    if (base <= 6)  return 10;
    if (base <= 9)  return 0;
    if (base <= 11) return -10;
    if (base <= 15) return -15;
    return -20;
}

// nice -> the priority class renice_process sets. Inverse of the above on
// each bucket's representative value; REALTIME is deliberately unreachable
// (it can starve the input stack, and Windows silently downgrades it to HIGH
// without SeIncreaseBasePriorityPrivilege anyway).
inline DWORD priority_class_of_nice(int nice) {
    if (nice >= 15)  return IDLE_PRIORITY_CLASS;
    if (nice >= 5)   return BELOW_NORMAL_PRIORITY_CLASS;
    if (nice >= -4)  return NORMAL_PRIORITY_CLASS;
    if (nice >= -14) return ABOVE_NORMAL_PRIORITY_CLASS;
    return HIGH_PRIORITY_CLASS;
}

}  // namespace rockbottom::win

namespace rockbottom {

// The state Sampler::win_ points at. Split by which thread touches it: the
// GPU fields belong to the GPU worker (sample_gpu runs on a std::async that
// spans ticks), everything else to the sampling thread. Nothing is shared.
struct Sampler::WinState {
    // ── processes (sampling thread) ──
    std::vector<std::byte> proc_buf;                    // SystemProcessInformation
    // pid -> (create time, owner name); create time guards pid reuse.
    std::unordered_map<int, std::pair<std::uint64_t, std::string>> owner;
    std::unordered_map<std::string, std::string> sid_name;   // string SID -> account
    // Service name -> the display account it runs as (from its configured
    // start name). A running service can't change identity.
    std::unordered_map<std::string, std::string> svc_account;
    // Synthesized 1/5/15-minute load average (see proc.cpp): shown value,
    // raw EMA, and seconds of history behind it (for bias correction).
    std::array<double, 3> load{};
    std::array<double, 3> load_raw{};
    double load_elapsed = 0;
    bool load_seeded = false;

    // ── cpu ──
    std::vector<int> group_sizes;                       // active logical cpus per group

    // ── memory ──
    win::SysPerfCounters perf_prev;
    std::vector<std::byte> pagefile_buf;                // SystemPageFileInformation, kept
    // GetPerformanceInfo costs ~0.3 ms (it counts every process's handles);
    // the two figures it gives (file cache, non-paged pool) drift, so they
    // are refreshed every few seconds rather than every tick.
    std::uint64_t cached_bytes = 0, wired_bytes = 0;
    std::chrono::steady_clock::time_point perf_info_at{};

    // ── network ──
    // GetIfTable2 asks the driver about every row (~40 here: filters, virtual
    // adapters, tunnels) for ~1.8 ms; one live adapter by GetIfEntry2 is
    // ~0.2 ms. So the live set is listed only when Windows says an interface
    // or address changed (or every 30 s), and the counters are polled per row.
    std::vector<win::NetRow> net_rows;
    std::chrono::steady_clock::time_point net_listed_at{};
    struct NetWatch;                                    // change notifications, see net.cpp
    std::unique_ptr<NetWatch, void (*)(NetWatch*)> net_watch{nullptr, nullptr};

    // ── physical drives (IOCTL_DISK_PERFORMANCE) ──
    struct Drive {
        int           index = -1;      // N in \\.\PhysicalDriveN
        win::Handle   h;
        std::string   name;            // "disk0"
    };
    struct DriveSample {
        std::string   name;
        std::uint64_t rd_bytes = 0, wr_bytes = 0;
        std::uint64_t rd_ops = 0, wr_ops = 0;
        std::uint64_t rd_time = 0, wr_time = 0;   // 100ns, cumulative
        std::uint64_t idle_time = 0, query_time = 0;   // 100ns, cumulative
    };
    std::vector<Drive>       drives;
    std::vector<DriveSample> drive_now;                 // this tick, shared disk_io -> drives
    std::chrono::steady_clock::time_point drives_probed_at{};

    // ── gpu (GPU worker thread only) ──
    struct Gpu;                                         // PDH + DXGI, see gpu.cpp
    std::unique_ptr<Gpu, void (*)(Gpu*)> gpu{nullptr, nullptr};
};

}  // namespace rockbottom
