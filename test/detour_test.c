#include "../src/detour.h"
#include <windows.h>
#include <stdio.h>

static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL %d: %s\n", __LINE__, #x); } } while (0)

__declspec(noinline) static int add(int a, int b) {
    volatile int x[8];
    for (int i = 0; i < 8; i++) x[i] = a * i;
    return x[1] + b;
}
static Detour d_add;
static int add_hook(int a, int b) { return ((int (*)(int, int))d_add.original)(a, b) + 1000; }

// Starts with an instruction that is relative to its own address, so it must change when it moves.
static volatile int g_value = 7;
__declspec(noinline) static int read_global(int a) {
    int v = g_value;
    g_value = v + a;
    return v * 3 + g_value;
}
static Detour d_global;
static int read_global_hook(int a) { return ((int (*)(int))d_global.original)(a) + 1000; }

// A function of one instruction: ret.
#if defined(_M_ARM64)
static const uint32_t ret_code[8] = {0xD65F03C0};
#else
static const uint8_t ret_code[32] = {0xC3};
#endif

static Detour d_visible;
static BOOL WINAPI visible_hook(HWND w) { return ((BOOL(WINAPI *)(HWND))d_visible.original)(w) ? 41 : 40; }

static int (*volatile call_add)(int, int) = add;
static volatile LONG stop, calls, wrong;
static DWORD WINAPI hammer(void *unused) {
    (void)unused;
    while (!stop) {
        int r = call_add(2, 3);
        if (r != 5 && r != 1005) InterlockedIncrement(&wrong);
        InterlockedIncrement(&calls);
    }
    return 0;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    int (*volatile call_global)(int) = read_global;

    CHECK(call_add(2, 3) == 5);
    CHECK(detour_attach(&d_add, (void *)add, (void *)add_hook) == DETOUR_OK);
    CHECK(call_add(2, 3) == 1005);
    CHECK(detour_detach(&d_add) == DETOUR_OK);
    CHECK(call_add(2, 3) == 5);
    CHECK(detour_detach(&d_add) == DETOUR_NOT_OURS);

    int before = call_global(0);
    DetourResult r = detour_attach(&d_global, (void *)read_global, (void *)read_global_hook);
    printf("relative code: %s\n", detour_result_name(r));
    CHECK(r == DETOUR_OK);
    CHECK(call_global(0) == before + 1000);
    CHECK(detour_detach(&d_global) == DETOUR_OK);
    CHECK(call_global(0) == before);

    Detour d_short = {0};
    CHECK(detour_attach(&d_short, (void *)ret_code, (void *)add_hook) == DETOUR_UNSUPPORTED_CODE);

    typedef BOOL WINAPI Visible(HWND);
    Visible *volatile visible = (Visible *)GetProcAddress(LoadLibraryW(L"user32"), "IsWindowVisible");
    BOOL was = visible(GetDesktopWindow());
    r = detour_attach(&d_visible, (void *)visible, (void *)visible_hook);
    printf("user32!IsWindowVisible: %s\n", detour_result_name(r));
    CHECK(r == DETOUR_OK && visible(GetDesktopWindow()) == (was ? 41 : 40));
    CHECK(detour_detach(&d_visible) == DETOUR_OK && visible(GetDesktopWindow()) == was);

    // Attach and detach while other threads run the target.
    HANDLE threads[4];
    for (int i = 0; i < 4; i++) threads[i] = CreateThread(NULL, 0, hammer, NULL, 0, NULL);
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    int busy = 0;
    for (int i = 0; i < 500; i++) {
        busy += detour_attach(&d_add, (void *)add, (void *)add_hook) != DETOUR_OK;
        busy += detour_detach(&d_add) != DETOUR_OK;
    }
    QueryPerformanceCounter(&t1);
    stop = 1;
    WaitForMultipleObjects(4, threads, TRUE, 5000);
    CHECK(wrong == 0 && busy == 0);
    printf("500 attach+detach under load: %.1f us each, %ld calls, %ld wrong, %d refused\n",
           (t1.QuadPart - t0.QuadPart) * 1e6 / f.QuadPart / 1000, calls, wrong, busy);
    printf(failures ? "FAILED %d\n" : "PASS\n", failures);
    return failures != 0;
}
