// Runs against the real Explorer of the signed-in user. It makes one window and one desktop, and
// removes both.
#include "../src/platform.h"
#include <dwmapi.h>
#include <stdio.h>

typedef BOOL WINAPI Arranged(HWND);
static Arranged *arranged;
static int failures, hotkey = -1, desktop = -1, snapped;
#define CHECK(x) do { bool ok_ = (x); failures += !ok_; printf("%s %s\n", ok_ ? "ok  " : "FAIL", #x); } while (0)
#define CALL(x)  do { bool ok_ = (x) >= 0; failures += !ok_; printf("%s %s %s\n", ok_ ? "ok  " : "FAIL", #x, ok_ ? "" : platform_error()); } while (0)

static LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM w, LPARAM l) {
    if (message == WM_PLATFORM_HOTKEY) hotkey = (int)w;
    if (message == WM_PLATFORM_DESKTOP) desktop = (int)w;
    if (message == WM_PLATFORM_SNAPPED) { snapped++; printf("     snap event: result %d, arranged %d\n", (int)l, arranged((HWND)w)); }
    return DefWindowProcW(window, message, w, l);
}

static void pump(int ms) {
    for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end; Sleep(5))
        for (MSG m; PeekMessageW(&m, NULL, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
}

static void press(WORD a, WORD b) {
    INPUT in[4] = {0};
    WORD keys[4] = {a, b, b, a};
    for (int i = 0; i < 4; i++) {
        in[i].type = INPUT_KEYBOARD;
        in[i].ki.wVk = keys[i];
        in[i].ki.dwFlags = (i >= 2 ? KEYEVENTF_KEYUP : 0) | (keys[i] == VK_LEFT ? KEYEVENTF_EXTENDEDKEY : 0);
    }
    SendInput(4, in, sizeof in[0]);
    pump(900);
}

static void focus(HWND w) {
    INPUT none = {.type = INPUT_MOUSE}; // the process that sent the last input may set the focus
    SendInput(1, &none, sizeof none);
    SetForegroundWindow(w);
    pump(300);
}

static HWND open_window(void) {
    HWND w = CreateWindowExW(0, L"winspace_test", L"winspace test", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 120, 80, 500, 400,
                             NULL, NULL, NULL, NULL);
    focus(w);
    pump(500);
    return w;
}

static int cloaked(HWND w) {
    int c = 0;
    DwmGetWindowAttribute(w, DWMWA_CLOAKED, &c, sizeof c);
    return c;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    arranged = (Arranged *)(void *)GetProcAddress(LoadLibraryW(L"user32"), "IsWindowArranged");
    WNDCLASSW wc = {.lpfnWndProc = window_proc, .lpszClassName = L"winspace_test"};
    RegisterClassW(&wc);
    HWND events = CreateWindowExW(0, L"winspace_test", NULL, 0, 0, 0, 0, 0, HWND_MESSAGE, NULL, NULL, NULL);

    ULONGLONG t0 = GetTickCount64();
    int started = platform_start(events);
    printf("%s platform_start in %llu ms %s\n", started < 0 ? "FAIL" : "ok  ", GetTickCount64() - t0,
           started < 0 ? platform_error() : "");
    if (started < 0) { platform_stop(); return 1; }

    RECT work, got;
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    RECT want = {work.left, work.top, work.left + 500, work.bottom}; // no half and no third
    HWND w = open_window();
    CHECK(!arranged(w));
    HWND other = open_window(); // has the focus now, and must keep it
    CALL(platform_snap(w, want));
    pump(500);
    DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &got, sizeof got);
    printf("     visible frame %ld,%ld,%ld,%ld\n", got.left, got.top, got.right, got.bottom);
    CHECK(arranged(w) && EqualRect(&want, &got));
    CHECK(GetForegroundWindow() == other);
    DestroyWindow(other);
    snapped = 0;
    CALL(platform_snap(w, ((RECT){work.left + 150, work.top + 100, work.left + 650, work.top + 450})));
    pump(500);
    printf("     a rectangle that touches no edge: %s\n", snapped ? "snapped" : "this build of Windows ignores it");
    focus(w);

    int first = platform_desktop_current(), count = platform_desktop_count(), made = platform_desktop_create();
    printf("     desktop %d of %d, made %d\n", first, count, made);
    CHECK(first >= 0 && made == count && platform_desktop_count() == count + 1);
    CALL(platform_desktop_move_window(w, made));
    pump(300);
    CHECK(cloaked(w));
    CALL(platform_desktop_switch(made));
    pump(700);
    CHECK(made > 0 && !cloaked(w) && platform_desktop_current() == made);
    CHECK(made > 0 && desktop == made); // the hook saw the switch
    CHECK(platform_desktop_switch(99) < 0);
    CALL(platform_desktop_switch(first));
    pump(700);
    CALL(platform_desktop_remove(made));
    pump(300);
    CHECK(!cloaked(w) && platform_desktop_count() == count);

    // First Windows gets Win+Left, then we take it.
    DestroyWindow(w);
    w = open_window();
    snapped = 0;
    press(VK_LWIN, VK_LEFT);
    printf("     Windows snapped the window: arranged %d, our hook saw it %d times\n", arranged(w), snapped);
    CHECK(arranged(w) && snapped > 0);
    press(VK_ESCAPE, VK_ESCAPE); // close Snap Assist
    DestroyWindow(w);
    w = open_window();
    platform_stop();
    CALL(platform_start(events)); // again, while the DLL is still in Explorer
    static const Hotkey keys[] = {{KEY_WIN, VK_LEFT}};
    CALL(platform_hotkeys(keys, 1));
    focus(w);
    press(VK_LWIN, VK_LEFT);
    CHECK(hotkey == 0);
    CHECK(!arranged(w));                 // Windows did not see Win+Left
    CHECK(GetForegroundWindow() == w);   // and did not open Start

    platform_stop();
    hotkey = -1;
    press(VK_LWIN, VK_LEFT);
    CHECK(hotkey == -1 && arranged(w)); // Windows has it back
    press(VK_ESCAPE, VK_ESCAPE);
    DestroyWindow(w);
    printf(failures ? "FAILED %d\n" : "PASS\n", failures);
    return failures != 0;
}
