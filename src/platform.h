// What winspace needs from Windows: real Snap, virtual desktops and hotkeys that win over the
// hotkeys of Windows. Snap and the desktops have no public API, so a DLL (shell.c) does that work
// inside Explorer.
//
// Each int result is >= 0 for success and < 0 for a failure. platform_error() then says what failed.
#pragma once
#include <windows.h>
#include <stdbool.h>
#include <stdint.h>

// Posted to the window that you give to platform_start().
enum {
    WM_PLATFORM_HOTKEY = WM_APP + 1, // wParam: the index in your hotkey table
    WM_PLATFORM_DESKTOP,             // wParam: the desktop that is now visible, lParam: how many
    WM_PLATFORM_SNAPPED,             // wParam: a HWND that was snapped or released, by anybody
};

int         platform_start(HWND events);
void        platform_stop(void);
const char *platform_error(void);

// Windows then handles the window as snapped. The focus does not change. The rectangle is in screen
// pixels and must be inside the work area. Older builds (26100.1742 is one) also need it to touch two
// edges: a corner, or the full width or height. Windows ignores a wrong rectangle and gives no error,
// so WM_PLATFORM_SNAPPED is the proof that the window was snapped.
int platform_snap(HWND window, RECT rect);

// Desktops count from 0, from left to right.
int platform_desktop_current(void);
int platform_desktop_count(void);
int platform_desktop_create(void); // the index of the new desktop
int platform_desktop_switch(int desktop);
int platform_desktop_move_window(HWND window, int desktop);
int platform_desktop_remove(int desktop);

enum { KEY_WIN = 1, KEY_CTRL = 2, KEY_SHIFT = 4, KEY_ALT = 8 };
typedef struct Hotkey {
    uint8_t modifiers;
    uint8_t key; // VK_*
} Hotkey;

// The calling thread must run a message loop. The table must stay valid until platform_stop().
int platform_hotkeys(const Hotkey *table, int count);
