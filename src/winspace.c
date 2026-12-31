#include "platform.h"
#include <stdio.h>

typedef enum Action { SNAP, DESKTOP_STEP, DESKTOP_GO, DESKTOP_SEND } Action;

// SNAP: x, y, w, h in halves of the work area. DESKTOP_*: x is the step or the desktop.
static const struct { Action action; int x, y, w, h; } actions[] = {
    {SNAP, 0, 0, 1, 2}, {SNAP, 1, 0, 1, 2}, {SNAP, 0, 0, 2, 1}, {SNAP, 0, 1, 2, 1},
    {DESKTOP_STEP, -1}, {DESKTOP_STEP, 1},
    {DESKTOP_GO, 0}, {DESKTOP_GO, 1}, {DESKTOP_GO, 2}, {DESKTOP_GO, 3},
    {DESKTOP_SEND, 0}, {DESKTOP_SEND, 1}, {DESKTOP_SEND, 2}, {DESKTOP_SEND, 3},
};
static const Hotkey hotkeys[] = {
    {KEY_WIN, VK_LEFT}, {KEY_WIN, VK_RIGHT}, {KEY_WIN, VK_UP}, {KEY_WIN, VK_DOWN},
    {KEY_WIN | KEY_CTRL, VK_LEFT}, {KEY_WIN | KEY_CTRL, VK_RIGHT},
    {KEY_WIN, '1'}, {KEY_WIN, '2'}, {KEY_WIN, '3'}, {KEY_WIN, '4'},
    {KEY_WIN | KEY_SHIFT, '1'}, {KEY_WIN | KEY_SHIFT, '2'}, {KEY_WIN | KEY_SHIFT, '3'}, {KEY_WIN | KEY_SHIFT, '4'},
};
_Static_assert(_countof(actions) == _countof(hotkeys), "one action for each hotkey");

static int run(int i) {
    HWND window = GetForegroundWindow();
    int x = actions[i].x;
    switch (actions[i].action) {
    case SNAP: {
        if (!(GetWindowLongW(window, GWL_STYLE) & WS_THICKFRAME)) return 0; // the desktop, a dialog
        MONITORINFO m = {.cbSize = sizeof m};
        GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &m);
        int w = (m.rcWork.right - m.rcWork.left) / 2, h = (m.rcWork.bottom - m.rcWork.top) / 2;
        RECT r = {m.rcWork.left + x * w, m.rcWork.top + actions[i].y * h};
        r.right = r.left + actions[i].w * w;
        r.bottom = r.top + actions[i].h * h;
        return platform_snap(window, r);
    }
    case DESKTOP_STEP: {
        int to = platform_desktop_current() + x;
        return to < 0 || to >= platform_desktop_count() ? 0 : platform_desktop_switch(to);
    }
    case DESKTOP_GO:   return platform_desktop_switch(x);
    case DESKTOP_SEND: return platform_desktop_move_window(window, x);
    }
    return 0;
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    switch (message) {
    case WM_PLATFORM_HOTKEY:
        if (run((int)w) < 0) printf("hotkey %d: %s\n", (int)w, platform_error());
        return 0;
    case WM_PLATFORM_DESKTOP: printf("desktop %d of %d\n", (int)w + 1, (int)l); return 0;
    case WM_PLATFORM_SNAPPED: printf("snap changed: window %p, result %d\n", (void *)w, (int)l); return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

static DWORD g_main_thread;
static BOOL WINAPI on_console_close(DWORD event) {
    (void)event;
    PostThreadMessageW(g_main_thread, WM_QUIT, 0, 0);
    Sleep(2000); // the process ends when this returns: let main() take the hooks out of Explorer
    return TRUE;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    g_main_thread = GetCurrentThreadId();
    SetConsoleCtrlHandler(on_console_close, TRUE);
    WNDCLASSW wc = {.lpfnWndProc = window_proc, .lpszClassName = L"winspace"};
    RegisterClassW(&wc);
    HWND events = CreateWindowExW(0, L"winspace", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);
    int result = platform_start(events);
    if (result >= 0) result = platform_hotkeys(hotkeys, _countof(hotkeys));
    if (result < 0) printf("winspace: %s\n", platform_error());
    else {
        printf("ready: desktop %d of %d\n", platform_desktop_current() + 1, platform_desktop_count());
        for (MSG m; GetMessageW(&m, NULL, 0, 0) > 0;) DispatchMessageW(&m);
    }
    platform_stop();
    return result < 0;
}
