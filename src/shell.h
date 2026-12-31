// The contract between winspace.exe and winspace_shell.dll in Explorer: one struct, sent with
// WM_COPYDATA to the window of the DLL. The answer is the result in the low 32 bits, and the error
// code of Windows for a SHELL_CALL_FAILED in the high 32 bits.
#pragma once
#include <windows.h>
#include <stdint.h>

#define SHELL_WINDOW_CLASS L"winspace.shell"

typedef enum ShellOp {
    SHELL_ATTACH, // modules, rva, events
    SHELL_DETACH,
    SHELL_READY,  // what the hooks caught: SHELL_HAS_*
    SHELL_SNAP,   // window, rect
    SHELL_DESKTOP_CURRENT,
    SHELL_DESKTOP_COUNT,
    SHELL_DESKTOP_CREATE,
    SHELL_DESKTOP_SWITCH, // desktop
    SHELL_DESKTOP_MOVE,   // window, desktop
    SHELL_DESKTOP_REMOVE, // desktop
} ShellOp;

enum { SHELL_HAS_KEY = 1, SHELL_HAS_VIEWS = 2, SHELL_HAS_DESKTOPS = 4, SHELL_HAS_ALL = 7 };

typedef enum ShellError {
    SHELL_BAD_COMMAND = -1,
    SHELL_WRONG_BUILD = -2, // the module in Explorer is not the one that we have symbols for
    SHELL_HOOK_FAILED = -3,
    SHELL_NOT_READY = -4,
    SHELL_NO_DESKTOP = -5,
    SHELL_CALL_FAILED = -6,
} ShellError;

enum { MODULE_USER32, MODULE_TWINUI, MODULE_COUNT };

// The private functions, in the order of the table in platform.c.
enum {
    SYM_ENABLE_IAM_ACCESS,
    SYM_SET_WINDOW_ARRANGEMENT,
    SYM_FIRST_TWINUI,
    SYM_VIEW_FOR_HWND = SYM_FIRST_TWINUI,
    SYM_FOREGROUND_VIEW_CHANGED,
    SYM_CURRENT_DESKTOP,
    SYM_ADJACENT_DESKTOP,
    SYM_CREATE_DESKTOP,
    SYM_SWITCH_DESKTOP,
    SYM_MOVE_VIEW,
    SYM_REMOVE_DESKTOP,
    SYM_DESKTOP_SWITCHED,
    SYM_WINDOW_SNAPPED,
    SYM_COUNT
};

typedef struct ShellCommand {
    ShellOp  op;
    int      desktop;
    HWND     window;
    RECT     rect;
    HWND     events;
    struct { uint32_t timestamp, size; } modules[MODULE_COUNT];
    uint32_t rva[SYM_COUNT];
} ShellCommand;
