#define _CRT_SECURE_NO_WARNINGS // _wfopen
#include "platform.h"
#include "shell.h"
#include <dbghelp.h>
#include <urlmon.h>
#include <stdarg.h>
#include <stdio.h>

static HWND g_events, g_shell;
static char g_error[256];

const char *platform_error(void) { return g_error; }

static int fail(const char *format, ...) {
    va_list args;
    va_start(args, format);
    vsnprintf(g_error, sizeof g_error, format, args);
    va_end(args);
    return -1;
}

// ---- Symbols: where the private functions are, in the build of Windows that runs now ------------

static const struct { const wchar_t *file, *pdb; } modules[MODULE_COUNT] = {
    [MODULE_USER32] = {L"user32.dll", L"user32.pdb"},
    [MODULE_TWINUI] = {L"twinui.pcshell.dll", L"twinui.pcshell.pdb"},
};

// The names hold the parameter types. If Microsoft changes a function, its name is not found, and
// we stop before we call it in the wrong way.
static const char *const symbols[SYM_COUNT] = {
    [SYM_ENABLE_IAM_ACCESS] = "EnableIAMAccess",
    [SYM_SET_WINDOW_ARRANGEMENT] = "SetWindowArrangement",
    [SYM_VIEW_FOR_HWND] = "?GetViewForHwnd@CApplicationViewManager@@UEAAJPEAUHWND__@@PEAPEAUIApplicationView@@@Z",
    [SYM_FOREGROUND_VIEW_CHANGED] = "?ForegroundViewChanged@CVirtualDesktopForegroundPolicy@@UEAAJPEAUIVirtualDesktopManagerPrivate@@PEAUIVirtualDesktopSwitchAnimator@@PEAUIApplicationView@@@Z",
    [SYM_CURRENT_DESKTOP] = "?GetCurrentDesktop@CVirtualDesktopManager@@UEAAJPEAPEAUIVirtualDesktop@@@Z",
    [SYM_ADJACENT_DESKTOP] = "?GetAdjacentDesktop@CVirtualDesktopManager@@UEAAJPEAUIVirtualDesktop@@IPEAPEAU2@@Z",
    [SYM_CREATE_DESKTOP] = "?CreateDesktopW@CVirtualDesktopManager@@UEAAJPEAPEAUIVirtualDesktop@@@Z",
    [SYM_SWITCH_DESKTOP] = "?SwitchDesktop@CVirtualDesktopManager@@UEAAJPEAUIVirtualDesktop@@@Z",
    [SYM_MOVE_VIEW] = "?MoveViewToDesktop@CVirtualDesktopManager@@UEAAJPEAUIApplicationView@@PEAUIVirtualDesktop@@@Z",
    [SYM_REMOVE_DESKTOP] = "?RemoveDesktop@CVirtualDesktopManager@@UEAAJPEAUIVirtualDesktop@@0@Z",
    [SYM_DESKTOP_SWITCHED] = "?SwitchDesktopInternalPrivate@CVirtualDesktopManager@@AEAAJPEAUIVirtualDesktop@@W4VirtualDesktopSwitchType@@@Z",
    [SYM_WINDOW_SNAPPED] = "?_SendAppSnapUnsnapEvent@CShellSnapComponent@@AEAAJPEAUHWND__@@W4ARRANGEMENT_COMPLETED_RESULT@@@Z",
};

// Fills c->modules[m] and gives the id of the PDB that belongs to this build of the module.
static int identify(int m, ShellCommand *c, wchar_t id[48]) {
    struct { DWORD magic; GUID guid; DWORD age; } *cv = NULL;
    wchar_t dll[MAX_PATH];
    UINT n = GetSystemDirectoryW(dll, MAX_PATH);
    swprintf_s(dll + n, MAX_PATH - n, L"\\%s", modules[m].file);
    HMODULE file = LoadLibraryExW(dll, NULL, LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!file) return fail("cannot open %ls: error %lu", dll, GetLastError());
    uint8_t *base = (uint8_t *)((uintptr_t)file & ~(uintptr_t)3);
    IMAGE_NT_HEADERS *nt = (IMAGE_NT_HEADERS *)(base + ((IMAGE_DOS_HEADER *)base)->e_lfanew);
    c->modules[m].timestamp = nt->FileHeader.TimeDateStamp;
    c->modules[m].size = nt->OptionalHeader.SizeOfImage;
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    IMAGE_DEBUG_DIRECTORY *debug = (IMAGE_DEBUG_DIRECTORY *)(base + dir.VirtualAddress);
    for (DWORD i = 0; i < dir.Size / sizeof *debug; i++)
        if (debug[i].Type == IMAGE_DEBUG_TYPE_CODEVIEW) cv = (void *)(base + debug[i].AddressOfRawData);
    if (cv) {
        GUID g = cv->guid;
        swprintf_s(id, 48, L"%08X%04X%04X%02X%02X%02X%02X%02X%02X%02X%02X%X", g.Data1, g.Data2, g.Data3, g.Data4[0],
                   g.Data4[1], g.Data4[2], g.Data4[3], g.Data4[4], g.Data4[5], g.Data4[6], g.Data4[7], cv->age);
    }
    FreeLibrary(file);
    return cv ? 0 : fail("%ls names no PDB", dll);
}

// One line for each symbol: its offset and its name. The names tell if the file is from a winspace
// that needed other symbols.
static bool read_offsets(const wchar_t *path, int first, int end, uint32_t *rva) {
    FILE *f = _wfopen(path, L"r");
    if (!f) return false;
    bool ok = true;
    char name[512];
    for (int i = first; i < end && ok; i++)
        ok = fscanf_s(f, "%x %511s", &rva[i], name, (unsigned)sizeof name) == 2 && !strcmp(name, symbols[i]);
    fclose(f);
    return ok;
}

static int read_pdb(const wchar_t *pdb, uint32_t image_size, int first, int end, uint32_t *rva) {
    HANDLE session = (HANDLE)&g_error; // any unique value
    DWORD64 base = 0x100000000ull;
    SymSetOptions(SYMOPT_EXACT_SYMBOLS | SYMOPT_FAIL_CRITICAL_ERRORS); // and no SYMOPT_UNDNAME: full names
    if (!SymInitializeW(session, L"", FALSE)) return fail("SymInitialize: error %lu", GetLastError());
    int result = 0;
    if (!SymLoadModuleExW(session, NULL, pdb, NULL, base, image_size, NULL, 0))
        result = fail("cannot read %ls: error %lu", pdb, GetLastError());
    for (int i = first; i < end && result >= 0; i++) {
        SYMBOL_INFO s = {.SizeOfStruct = sizeof s};
        if (SymFromName(session, symbols[i], &s)) rva[i] = (uint32_t)(s.Address - base);
        else result = fail("this build of Windows has no %s", symbols[i]);
    }
    SymCleanup(session);
    return result;
}

static int find_symbols(ShellCommand *c) {
    wchar_t folder[MAX_PATH] = L"";
    GetEnvironmentVariableW(L"LOCALAPPDATA", folder, MAX_PATH);
    wcscat_s(folder, MAX_PATH, L"\\winspace");
    CreateDirectoryW(folder, NULL);
    for (int m = 0; m < MODULE_COUNT; m++) {
        int first = m == MODULE_USER32 ? 0 : SYM_FIRST_TWINUI, end = m == MODULE_USER32 ? SYM_FIRST_TWINUI : SYM_COUNT;
        wchar_t id[48], offsets[MAX_PATH], pdb[MAX_PATH], url[MAX_PATH];
        if (identify(m, c, id) < 0) return -1;
        swprintf_s(offsets, MAX_PATH, L"%s\\%s-%s.txt", folder, modules[m].file, id);
        if (read_offsets(offsets, first, end, c->rva)) continue;

        // The first start on this build of Windows.
        printf("download the symbols of %ls\n", modules[m].file);
        swprintf_s(pdb, MAX_PATH, L"%s\\%s", folder, modules[m].pdb);
        swprintf_s(url, MAX_PATH, L"https://msdl.microsoft.com/download/symbols/%s/%s/%s", modules[m].pdb, id, modules[m].pdb);
        HRESULT r = URLDownloadToFileW(NULL, url, pdb, 0, NULL);
        if (FAILED(r)) return fail("cannot download %ls: 0x%08lx", url, r);
        int result = read_pdb(pdb, c->modules[m].size, first, end, c->rva);
        DeleteFileW(pdb);
        if (result < 0) return result;
        FILE *f = _wfopen(offsets, L"w");
        if (!f) return fail("cannot write %ls", offsets);
        for (int i = first; i < end; i++) fprintf(f, "%x %s\n", c->rva[i], symbols[i]);
        fclose(f);
    }
    return 0;
}

// ---- Explorer -----------------------------------------------------------------------------------

static int ask_shell(ShellCommand *c) {
    static const char *const errors[] = {
        [-SHELL_BAD_COMMAND] = "Explorer has another version of winspace_shell.dll: restart Explorer",
        [-SHELL_WRONG_BUILD] = "Explorer runs an older build than the files on disk: restart Windows",
        [-SHELL_HOOK_FAILED] = "cannot hook a function of Explorer",
        [-SHELL_NOT_READY] = "Explorer has not shown its objects yet: click on a window",
        [-SHELL_NO_DESKTOP] = "there is no such desktop",
        [-SHELL_CALL_FAILED] = "Explorer refused the operation",
    };
    COPYDATASTRUCT data = {.cbData = sizeof *c, .lpData = c};
    DWORD_PTR reply;
    if (!SendMessageTimeoutW(g_shell, WM_COPYDATA, (WPARAM)g_events, (LPARAM)&data, SMTO_ABORTIFHUNG, 5000, &reply))
        return fail("no answer from Explorer: error %lu", GetLastError());
    int result = (int)reply;
    if (result == SHELL_CALL_FAILED) return fail("%s: 0x%08x", errors[-result], (unsigned)(reply >> 32));
    if (result < 0) return fail("%s", -result < _countof(errors) ? errors[-result] : "unknown error");
    return result;
}

static HWND wait_for_shell_window(int ms) {
    for (int waited = 0;; waited += 20) {
        HWND w = FindWindowExW(HWND_MESSAGE, NULL, SHELL_WINDOW_CLASS, NULL);
        if (w || waited >= ms) return w;
        Sleep(20);
    }
}

static int inject(void) {
    USHORT process, native;
    IsWow64Process2(GetCurrentProcess(), &process, &native);
#if defined(_M_ARM64)
    USHORT own = IMAGE_FILE_MACHINE_ARM64;
#else
    USHORT own = IMAGE_FILE_MACHINE_AMD64;
#endif
    if (native != own) return fail("use the winspace build for the CPU of this PC");

    wchar_t path[MAX_PATH];
    GetModuleFileNameW(NULL, path, MAX_PATH);
    wcscpy_s(wcsrchr(path, L'\\') + 1, 32, L"winspace_shell.dll");
    HWND taskbar = FindWindowW(L"Shell_TrayWnd", NULL);
    DWORD thread = GetWindowThreadProcessId(taskbar, NULL);
    if (!thread) return fail("Explorer has no taskbar");
    HMODULE dll = LoadLibraryW(path);
    if (!dll) return fail("cannot load %ls: error %lu", path, GetLastError());
    HOOKPROC proc = (HOOKPROC)(void *)GetProcAddress(dll, "shell_inject");
    HHOOK hook = SetWindowsHookExW(WH_GETMESSAGE, proc, dll, thread);
    if (hook) {
        PostThreadMessageW(thread, WM_NULL, 0, 0);
        g_shell = wait_for_shell_window(5000);
        UnhookWindowsHookEx(hook);
    }
    FreeLibrary(dll);
    return g_shell ? 0 : fail("winspace_shell.dll did not start in Explorer");
}

// Explorer calls the hooked functions when the focus changes. So give the focus to a window that
// nobody can see, and give it back.
static void change_focus(void) {
    HWND before = GetForegroundWindow();
    HWND w = CreateWindowExW(WS_EX_LAYERED, L"STATIC", L"winspace", WS_POPUP | WS_VISIBLE, 0, 0, 1, 1, NULL, NULL, NULL, NULL);
    INPUT none = {.type = INPUT_MOUSE}; // the process that sent the last input may set the focus
    SendInput(1, &none, sizeof none);
    SetForegroundWindow(w);
    ShellCommand c = {.op = SHELL_READY};
    for (int waited = 0; waited < 1000 && ask_shell(&c) != SHELL_HAS_ALL; waited += 20) {
        for (MSG m; PeekMessageW(&m, w, 0, 0, PM_REMOVE);) DispatchMessageW(&m);
        Sleep(20);
    }
    if (GetForegroundWindow() == w) SetForegroundWindow(before);
    DestroyWindow(w);
}

int platform_start(HWND events) {
    g_events = events;
    ShellCommand c = {.op = SHELL_ATTACH, .events = events};
    if (find_symbols(&c) < 0) return -1;
    g_shell = wait_for_shell_window(0);
    if (!g_shell && inject() < 0) return -1;
    if (ask_shell(&c) < 0) return -1;
    change_focus(); // if this shows nothing, the next click of the user on a window does
    int has = ask_shell(&(ShellCommand){.op = SHELL_READY});
    if (has >= 0 && has != SHELL_HAS_ALL) printf("wait for the next change of focus (has %d of %d)\n", has, SHELL_HAS_ALL);
    return has < 0 ? has : 0;
}

int platform_snap(HWND window, RECT rect) {
    return ask_shell(&(ShellCommand){.op = SHELL_SNAP, .window = window, .rect = rect});
}
int platform_desktop_current(void) { return ask_shell(&(ShellCommand){.op = SHELL_DESKTOP_CURRENT}); }
int platform_desktop_count(void) { return ask_shell(&(ShellCommand){.op = SHELL_DESKTOP_COUNT}); }
int platform_desktop_create(void) { return ask_shell(&(ShellCommand){.op = SHELL_DESKTOP_CREATE}); }
int platform_desktop_switch(int desktop) {
    return ask_shell(&(ShellCommand){.op = SHELL_DESKTOP_SWITCH, .desktop = desktop});
}
int platform_desktop_move_window(HWND window, int desktop) {
    return ask_shell(&(ShellCommand){.op = SHELL_DESKTOP_MOVE, .window = window, .desktop = desktop});
}
int platform_desktop_remove(int desktop) {
    return ask_shell(&(ShellCommand){.op = SHELL_DESKTOP_REMOVE, .desktop = desktop});
}

// ---- Hotkeys ------------------------------------------------------------------------------------
//
// A low-level keyboard hook sees a key before Windows looks for a hotkey, and can remove it. So it
// wins over Win+Left, which RegisterHotKey refuses. It never sees Win+L and Ctrl+Alt+Del, nor a key
// for an elevated window when winspace is not elevated.

enum { OUR_INPUT = 0x57535043 }; // marks the input that we send

static const Hotkey *g_hotkeys;
static int           g_hotkey_count;
static HHOOK         g_keyboard;

static bool down(int key) { return GetAsyncKeyState(key) & 0x8000; }

// Windows drops the hook if this is slow, so it only posts a message.
static LRESULT CALLBACK keyboard_hook(int code, WPARAM message, LPARAM l) {
    const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)l;
    if (code == HC_ACTION && (message == WM_KEYDOWN || message == WM_SYSKEYDOWN) && k->dwExtraInfo != OUR_INPUT) {
        int modifiers = (down(VK_LWIN) || down(VK_RWIN) ? KEY_WIN : 0) | (down(VK_CONTROL) ? KEY_CTRL : 0) |
                        (down(VK_SHIFT) ? KEY_SHIFT : 0) | (down(VK_MENU) ? KEY_ALT : 0);
        for (int i = 0; i < g_hotkey_count; i++) {
            if (g_hotkeys[i].key != k->vkCode || g_hotkeys[i].modifiers != modifiers) continue;
            PostMessageW(g_events, WM_PLATFORM_HOTKEY, i, 0);
            // Windows opens Start when Win goes down and up with no other key. It does not see the
            // key that we remove, so give it one that does nothing.
            INPUT other = {.type = INPUT_KEYBOARD, .ki = {.wVk = 0xFF, .dwFlags = KEYEVENTF_KEYUP, .dwExtraInfo = OUR_INPUT}};
            SendInput(1, &other, sizeof other);
            return 1;
        }
    }
    return CallNextHookEx(NULL, code, message, l);
}

int platform_hotkeys(const Hotkey *table, int count) {
    g_hotkeys = table;
    g_hotkey_count = count;
    if (!g_keyboard) g_keyboard = SetWindowsHookExW(WH_KEYBOARD_LL, keyboard_hook, GetModuleHandleW(NULL), 0);
    return g_keyboard ? 0 : fail("cannot hook the keyboard: error %lu", GetLastError());
}

void platform_stop(void) {
    if (g_keyboard) UnhookWindowsHookEx(g_keyboard);
    g_keyboard = NULL;
    if (g_shell) ask_shell(&(ShellCommand){.op = SHELL_DETACH});
    g_shell = NULL;
}
