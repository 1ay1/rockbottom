// tray/mac_ui.h — the line between the two halves of the macOS menu-bar extra.
//
// rb is built with GCC (maya needs a C++26 library Apple's clang doesn't ship),
// and GCC can't compile AppKit: no blocks, no ARC. So the tray is two halves:
//
//   mac_tray.cpp   GCC, C++   samples, groups processes by app, finds a running
//                             rb, owns the single-instance lock
//   mac_ui.m       clang, ObjC   draws the menu-bar item and the panel
//
// Everything that crosses is plain C in this header. No C++ type may: the
// halves are built against different standard libraries.
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { RB_TRAY_HIST = 60, RB_TRAY_CORES = 64, RB_TRAY_PROCS = 6, RB_TRAY_DRAIN = 3 };
enum { RB_TRAY_MOMENTS = 240, RB_TRAY_MOMENT_SEC = 15, RB_TRAY_MOMENT_APPS = 3 };   // one hour

// Fifteen seconds of the past, and who was busy in it.
typedef struct RbTrayMoment {
    float cpu;                                // 0..1; negative = not sampled
    int   napps;
    float app_cpu[RB_TRAY_MOMENT_APPS];       // % of one core, biggest first
    char  app[RB_TRAY_MOMENT_APPS][40];
} RbTrayMoment;

// One row of the process list: an app with all its helpers, or every process
// running the same executable.
typedef struct RbTrayProc {
    int      pid;         // the app's main process, or the only/oldest one
    uint64_t start_sec;   // its start time: a pid can be reused, this can't
    int      count;       // processes in the group
    double   cpu;         // % of one core, summed
    uint64_t mem;         // footprint (Activity Monitor's "Memory"), summed
    bool     is_app;      // `path` is an .app bundle
    char     name[96];
    char     user[40];
    char     path[1024];  // bundle or executable; the group's identity
} RbTrayProc;

typedef struct RbTraySnap {
    int  health;          // 0 calm, 1 busy, 2 stressed, 3 critical
    char headline[256], detail[256];
    uint64_t uptime_sec;

    double cpu, cpu_user, cpu_sys, load1;   // 0..1, 0..1, 0..1, load average
    double cpu_temp_c;                      // 0 = unknown
    float  cpu_hist[RB_TRAY_HIST];
    int    cpu_hist_len;
    int    ncores;
    float  core_use[RB_TRAY_CORES];
    bool   core_eff[RB_TRAY_CORES];         // efficiency core

    uint64_t mem_total, mem_used, mem_app, mem_wired, mem_compressed, swap_used;
    int      mem_pressure;                  // the kernel's level: 1 normal, 2 warning, 4 critical

    bool   gpu_known;
    double gpu, gpu_temp_c, gpu_power_w;
    float  gpu_hist[RB_TRAY_HIST];
    int    gpu_hist_len;

    double net_rx, net_tx;                  // bytes/s over physical interfaces
    float  net_rx_hist[RB_TRAY_HIST], net_tx_hist[RB_TRAY_HIST];
    int    net_hist_len;

    double   disk_read, disk_write;         // bytes/s
    uint64_t disk_total, disk_used;         // the startup volume

    bool   bat_present, bat_on_ac, bat_charging;
    int    bat_percent, bat_minutes_left, bat_cycles;   // -1 = unknown
    double bat_watts;                       // + charging, - draining, 0 unknown

    // Who used the battery, this time unplugged or (on mains) the last time.
    // Shares of everything that left it; the apps never add up to 1.
    int    drain_minutes;                   // awake minutes on battery, -1 = nothing to say yet
    int    drain_len;
    double drain_part[RB_TRAY_DRAIN];
    char   drain_app[RB_TRAY_DRAIN][40];

    RbTrayProc by_cpu[RB_TRAY_PROCS], by_mem[RB_TRAY_PROCS];
    int        by_cpu_len, by_mem_len;
    int        napps;                       // groups there are in all

    RbTrayMoment hour[RB_TRAY_MOMENTS];     // oldest first, the last one is now
} RbTraySnap;

// ── implemented in mac_tray.cpp ─────────────────────────────────────────────

// Take a sample. Not thread-safe: always call it from the same serial queue.
// `watched`: the panel is open, read everything. Otherwise, without `full` only
// what an icon shows is read (`gpu`: and that), at a small part of the cost, and
// the rest of `out` is as of the last full one.
void rb_tray_sample(RbTraySnap* out, bool watched, bool full, bool gpu);

// rb's own spelling of sizes and rates, so the panel and the TUI agree.
void rb_tray_format_bytes(uint64_t bytes, char* out, size_t n);
void rb_tray_format_rate(double bytes_per_sec, char* out, size_t n);

// Signal (pid, start_sec) if it's still that process. False + reason if not.
bool rb_tray_kill(int pid, uint64_t start_sec, bool force, char* err, size_t n);

// Bring rb's window forward, opening it if need be, and take it to `where`: a
// page by name, "pid:N", "app:N", "all-apps", "findings", "about"; "" is
// wherever it is.
bool rb_tray_open_window(const char* where);
// The process the window is open in, 0 if it is closed.
int rb_tray_window_pid(void);

// ── implemented in mac_ui.m ─────────────────────────────────────────────────

// Is there a login session with a screen to draw on (false over plain ssh)?
bool rb_tray_ui_available(void);

// Run the menu-bar extra until Quit. `support_dir` is an existing private
// directory; `terminal` is the bundle id of the terminal it was started from.
int rb_tray_ui_run(const char* exe, const char* support_dir, const char* terminal);

// Draw the panel and every icon style to PNGs in `dir`, showing nothing on
// screen. For checking the design and for a headless smoke test.
int rb_tray_ui_render(const char* dir);

#ifdef __cplusplus
}
#endif
