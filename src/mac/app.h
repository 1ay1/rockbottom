// mac/app.h — the line between the window and AppKit. Plain C for the reason
// tray/mac_ui.h gives: app.m is built by Apple's clang, the rest by GCC.
#pragma once

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct RbMacHooks {
    void (*say)(const char* command);   // to the window; any thread (App::show_place, App::obey)
    bool (*install)(void);              // make Rockbottom.app
    bool bundled;
    const char* exe;
    const char* support_dir;
} RbMacHooks;

// Once the window exists, before its first frame, on the main thread. `hooks`
// must outlive the program.
void rb_mac_opened(const RbMacHooks* hooks);

// Each sample: the newest CPU levels (0..1), and how the machine is doing (0..3).
void rb_mac_load(const float* cpu, int n, int health);
// The colours the window wears, so its title bar can match.
void rb_mac_dress(bool dark, float r, float g, float b);

bool  rb_mac_dark(void);                // the system is in dark mode
bool  rb_mac_still(void);               // "Reduce motion" is on
float rb_mac_inset(void);               // points at the top that belong to the title bar
void  rb_mac_browse(const char* url);
// The menu-bar item's settings, which both halves read.
#define RB_MAC_PREFS "io.github.1ay1.rockbottom.tray"
#ifdef __OBJC__
// A new terminal window or tab running rb --tui: in the terminal rb was last
// started from if there is one, else the Mac's default. `failed` gets the
// reason, on the main thread.
void rb_mac_open_terminal(NSString* exe, NSString* support_dir, void (^failed)(NSString* why));
#endif
// What a double click on a title bar does, by the user's own setting: zoom,
// minimise or nothing.
void  rb_mac_title_clicked_twice(void);

// Ask the window of process `pid` to come forward and go to `where`.
void rb_mac_ask(int pid, const char* where);

// Rockbottom's icon as an .icns file.
bool rb_mac_write_icon(const char* path);
// The same as a PNG `size` pixels wide, with `n` live levels or none.
bool rb_mac_write_icon_png(const char* path, int size, const float* cpu, int n, int health);
void rb_mac_register_app(const char* path);

#ifdef __cplusplus
}
#endif
