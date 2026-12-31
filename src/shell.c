// winspace_shell.dll: runs inside Explorer. One thread with one hidden window receives the
// commands. Hooks on Explorer's own functions give us the two things that we cannot ask for: the
// key that allows a thread to snap windows, and the objects that own the views and the desktops.
//
// The DLL stays loaded until Explorer ends, because an Explorer thread can be inside a hook at any
// time. After SHELL_DETACH it does nothing.
#include "detour.h"
#include "platform.h"
#include "shell.h"
#include <stdio.h>

enum { WM_DESKTOP_SWITCHED = WM_APP + 1 };
enum { TO_THE_LEFT = 3, TO_THE_RIGHT = 4 }; // the direction argument of GetAdjacentDesktop

static HINSTANCE g_dll;
static HWND      g_window; // receives the commands
static HWND      g_events; // the window of winspace.exe
static uint8_t  *g_function[SYM_COUNT];
static DWORD     g_error;  // of the last SHELL_CALL_FAILED

// What the hooks caught. Each is written with one aligned store and never freed by Explorer.
static volatile uint64_t g_iam_key;
static void *volatile    g_views;    // CApplicationViewManager
static void *volatile    g_desktops; // CVirtualDesktopManager

// ---- Hooks --------------------------------------------------------------------------------------

typedef BOOL    EnableIamAccess(uint64_t key, BOOL enable);
typedef HRESULT ViewForHwnd(void *self, HWND window, void **view);
typedef HRESULT ForegroundViewChanged(void *self, void *desktops, void *animator, void *view);
typedef HRESULT DesktopSwitched(void *self, void *desktop, int type);
typedef HRESULT WindowSnapped(void *self, HWND window, int result);

static Detour d_enable_iam_access, d_view_for_hwnd, d_foreground, d_switched, d_snapped;

static BOOL enable_iam_access_hook(uint64_t key, BOOL enable) {
    g_iam_key = key;
    return ((EnableIamAccess *)d_enable_iam_access.original)(key, enable);
}

static HRESULT view_for_hwnd_hook(void *self, HWND window, void **view) {
    g_views = self;
    return ((ViewForHwnd *)d_view_for_hwnd.original)(self, window, view);
}

static HRESULT foreground_hook(void *self, void *desktops, void *animator, void *view) {
    g_desktops = desktops;
    return ((ForegroundViewChanged *)d_foreground.original)(self, desktops, animator, view);
}

static HRESULT switched_hook(void *self, void *desktop, int type) {
    HRESULT r = ((DesktopSwitched *)d_switched.original)(self, desktop, type);
    // Explorer holds the lock of the desktops here, so our own thread asks for the new index later.
    if (SUCCEEDED(r)) PostMessageW(g_window, WM_DESKTOP_SWITCHED, 0, 0);
    return r;
}

static HRESULT snapped_hook(void *self, HWND window, int result) {
    PostMessageW(g_events, WM_PLATFORM_SNAPPED, (WPARAM)window, result);
    return ((WindowSnapped *)d_snapped.original)(self, window, result);
}

static const struct { Detour *detour; int symbol; void *hook; } g_hooks[] = {
    {&d_enable_iam_access, SYM_ENABLE_IAM_ACCESS, (void *)(uintptr_t)enable_iam_access_hook},
    {&d_view_for_hwnd, SYM_VIEW_FOR_HWND, (void *)(uintptr_t)view_for_hwnd_hook},
    {&d_foreground, SYM_FOREGROUND_VIEW_CHANGED, (void *)(uintptr_t)foreground_hook},
    {&d_switched, SYM_DESKTOP_SWITCHED, (void *)(uintptr_t)switched_hook},
    {&d_snapped, SYM_WINDOW_SNAPPED, (void *)(uintptr_t)snapped_hook},
};

static int detach(void) {
    int result = 0;
    for (int i = 0; i < _countof(g_hooks); i++) {
        DetourResult r = detour_detach(g_hooks[i].detour);
        if (r != DETOUR_OK && r != DETOUR_NOT_OURS) result = SHELL_HOOK_FAILED;
    }
    return result;
}

static int attach(const ShellCommand *c) {
    static const wchar_t *const names[MODULE_COUNT] = {L"user32.dll", L"twinui.pcshell.dll"};
    uint8_t *base[MODULE_COUNT];
    detach(); // the last winspace.exe can have ended with no SHELL_DETACH
    for (int i = 0; i < MODULE_COUNT; i++) {
        base[i] = (uint8_t *)GetModuleHandleW(names[i]);
        if (!base[i]) return SHELL_WRONG_BUILD;
        IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base[i] + ((IMAGE_DOS_HEADER *)base[i])->e_lfanew);
        if (nt->FileHeader.TimeDateStamp != c->modules[i].timestamp ||
            nt->OptionalHeader.SizeOfImage != c->modules[i].size) return SHELL_WRONG_BUILD;
    }
    g_events = c->events;
    for (int i = 0; i < SYM_COUNT; i++)
        g_function[i] = base[i < SYM_FIRST_TWINUI ? MODULE_USER32 : MODULE_TWINUI] + c->rva[i];
    for (int i = 0; i < _countof(g_hooks); i++) {
        DetourResult r = detour_attach(g_hooks[i].detour, g_function[g_hooks[i].symbol], g_hooks[i].hook);
        if (r != DETOUR_OK) {
            char line[96];
            snprintf(line, sizeof line, "winspace: hook %d: %s\n", i, detour_result_name(r));
            OutputDebugStringA(line);
            detach();
            return SHELL_HOOK_FAILED;
        }
    }
    return 0;
}

// ---- Commands -----------------------------------------------------------------------------------

enum { SNAP_NO_ACTIVATE = 1 };

static int failed(DWORD error) {
    g_error = error;
    return SHELL_CALL_FAILED;
}

static int snap(HWND window, RECT rect) {
    typedef BOOL SetWindowArrangement(HWND, const RECT *, void *, UINT flags);
    EnableIamAccess *access = (EnableIamAccess *)d_enable_iam_access.original;
    if (!access(g_iam_key, TRUE)) return failed(GetLastError());
    // Do not activate the window. With 0, Windows refuses (0x139f) when Explorer may not take the focus.
    BOOL ok = ((SetWindowArrangement *)g_function[SYM_SET_WINDOW_ARRANGEMENT])(window, &rect, NULL, SNAP_NO_ACTIVATE);
    DWORD error = GetLastError();
    access(g_iam_key, FALSE);
    return ok ? 0 : failed(error);
}

static void release(void *object) {
    typedef ULONG Release(void *);
    if (object) (*(Release ***)object)[2](object);
}

static void *current_desktop(void) {
    typedef HRESULT Current(void *self, void **desktop);
    void *desktop = NULL;
    HRESULT r = ((Current *)g_function[SYM_CURRENT_DESKTOP])(g_desktops, &desktop);
    return SUCCEEDED(r) ? desktop : NULL;
}

// Releases `desktop` and gives the one beside it, or NULL at the end of the row.
static void *step(void *desktop, int direction) {
    typedef HRESULT Adjacent(void *self, void *desktop, UINT direction, void **next);
    void *next = NULL;
    HRESULT r = ((Adjacent *)g_function[SYM_ADJACENT_DESKTOP])(g_desktops, desktop, direction, &next);
    release(desktop);
    return SUCCEEDED(r) ? next : NULL;
}

static int steps_to_end(int direction) {
    int count = -1;
    for (void *d = current_desktop(); d; d = step(d, direction)) count++;
    return count < 0 ? failed(0) : count;
}

static int desktop_count(void) { return steps_to_end(TO_THE_LEFT) + 1 + steps_to_end(TO_THE_RIGHT); }

static void *desktop_at(int index) {
    if (index < 0) return NULL;
    int from = steps_to_end(TO_THE_LEFT);
    void *d = current_desktop();
    for (; d && from > index; from--) d = step(d, TO_THE_LEFT);
    for (; d && from < index; from++) d = step(d, TO_THE_RIGHT);
    return d;
}

static int create_desktop(void) {
    typedef HRESULT Create(void *self, void **desktop);
    void *made = NULL;
    HRESULT r = ((Create *)g_function[SYM_CREATE_DESKTOP])(g_desktops, &made);
    release(made);
    return SUCCEEDED(r) ? desktop_count() - 1 : failed(r); // Explorer adds it at the right
}

static int on_desktop(const ShellCommand *c) {
    typedef HRESULT Switch(void *self, void *desktop);
    typedef HRESULT Move(void *self, void *view, void *desktop);
    typedef HRESULT Remove(void *self, void *desktop, void *fallback);
    void *desktop = desktop_at(c->desktop);
    if (!desktop) return SHELL_NO_DESKTOP;
    HRESULT r = E_FAIL;
    if (c->op == SHELL_DESKTOP_SWITCH) r = ((Switch *)g_function[SYM_SWITCH_DESKTOP])(g_desktops, desktop);
    if (c->op == SHELL_DESKTOP_MOVE) {
        void *view = NULL;
        r = ((ViewForHwnd *)d_view_for_hwnd.original)(g_views, c->window, &view);
        if (SUCCEEDED(r) && view) r = ((Move *)g_function[SYM_MOVE_VIEW])(g_desktops, view, desktop);
        release(view);
    }
    if (c->op == SHELL_DESKTOP_REMOVE) { // its windows go to the desktop at the left, else at the right
        void *fallback = desktop_at(c->desktop ? c->desktop - 1 : 1);
        if (fallback) r = ((Remove *)g_function[SYM_REMOVE_DESKTOP])(g_desktops, desktop, fallback);
        release(fallback);
    }
    release(desktop);
    return SUCCEEDED(r) ? 0 : failed(r);
}

static int run(const ShellCommand *c) {
    if (c->op == SHELL_ATTACH) return attach(c);
    if (c->op == SHELL_DETACH) return detach();
    int ready = (g_iam_key ? SHELL_HAS_KEY : 0) | (g_views ? SHELL_HAS_VIEWS : 0) | (g_desktops ? SHELL_HAS_DESKTOPS : 0);
    if (c->op == SHELL_READY) return ready;
    if (ready != SHELL_HAS_ALL) return SHELL_NOT_READY;
    switch (c->op) {
    case SHELL_SNAP:            return snap(c->window, c->rect);
    case SHELL_DESKTOP_CURRENT: return steps_to_end(TO_THE_LEFT);
    case SHELL_DESKTOP_COUNT:   return desktop_count();
    case SHELL_DESKTOP_CREATE:  return create_desktop();
    case SHELL_DESKTOP_SWITCH:
    case SHELL_DESKTOP_MOVE:
    case SHELL_DESKTOP_REMOVE:  return on_desktop(c);
    default:                    return SHELL_BAD_COMMAND;
    }
}

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_COPYDATA) {
        COPYDATASTRUCT *data = (COPYDATASTRUCT *)l;
        if (data->cbData != sizeof(ShellCommand)) return SHELL_BAD_COMMAND;
        g_error = 0;
        int result = run((ShellCommand *)data->lpData);
        return (LRESULT)((uint64_t)g_error << 32 | (uint32_t)result);
    }
    if (message == WM_DESKTOP_SWITCHED && g_desktops) {
        PostMessageW(g_events, WM_PLATFORM_DESKTOP, steps_to_end(TO_THE_LEFT), desktop_count());
        return 0;
    }
    return DefWindowProcW(window, message, w, l);
}

// ---- Entry --------------------------------------------------------------------------------------

static DWORD WINAPI worker(void *unused) {
    (void)unused;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc = {.lpfnWndProc = window_proc, .hInstance = g_dll, .lpszClassName = SHELL_WINDOW_CLASS};
    RegisterClassW(&wc);
    g_window = CreateWindowExW(0, SHELL_WINDOW_CLASS, NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, g_dll, NULL);
    for (MSG m; GetMessageW(&m, NULL, 0, 0) > 0;) DispatchMessageW(&m);
    return 0;
}

// winspace.exe sets this as a message hook on the taskbar thread. That makes Windows load the DLL
// into Explorer, and the first message starts the worker.
__declspec(dllexport) LRESULT CALLBACK shell_inject(int code, WPARAM w, LPARAM l) {
    static volatile LONG started;
    if (!InterlockedExchange(&started, 1)) {
        HMODULE pinned;
        GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                           (LPCWSTR)(uintptr_t)shell_inject, &pinned);
        HANDLE t = CreateThread(NULL, 0, worker, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    return CallNextHookEx(NULL, code, w, l);
}

BOOL WINAPI DllMain(HINSTANCE dll, DWORD reason, void *unused) {
    (void)unused;
    if (reason == DLL_PROCESS_ATTACH) {
        g_dll = dll;
        DisableThreadLibraryCalls(dll);
    }
    return TRUE;
}
