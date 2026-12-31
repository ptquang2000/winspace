# winspace

Real Windows Snap, virtual desktops and hotkeys, from one small C module. It needs no COM.

`src/platform.h` is the whole API:

```c
platform_start(events);                       // the window that receives WM_PLATFORM_*
platform_snap(window, (RECT){0, 0, 960, 1040});
int d = platform_desktop_create();
platform_desktop_move_window(window, d);
platform_desktop_switch(d);
platform_hotkeys(table, count);               // also Win+Left and the other hotkeys of Windows
platform_stop();
```

## Build and test

You need Visual Studio 2022 (or its Build Tools) with the C++ tools for your CPU.

```bat
build.bat x64
build.bat arm64
build\x64\detour_test.exe
build\x64\shell_test.exe
```

`shell_test.exe` uses the Explorer that runs now. It opens windows, sends keys, and creates and removes
a desktop. Do not touch the PC while it runs.

`winspace.exe` is a small program on top of the module:

| Keys | Action |
|---|---|
| Win+arrow | Snap to the left, right, top or bottom half |
| Ctrl+Win+Left, Ctrl+Win+Right | Go to the desktop beside this one |
| Win+1 to Win+4 | Go to that desktop |
| Win+Shift+1 to Win+Shift+4 | Send the window to that desktop |

## How it works

- **Snap.** `user32.dll` has a private function, `SetWindowArrangement`. Windows accepts it only from
  Explorer, on a thread that turned on its access with a secret key.
- **Desktops.** `twinui.pcshell.dll` has the class `CVirtualDesktopManager`. It exports nothing.
- **The DLL.** `winspace_shell.dll` runs inside Explorer. It hooks functions that Explorer calls when
  the focus changes (`src/detour.c`). The arguments give it the key and the objects.
- **Symbols.** The addresses change with each build of Windows. The first start on a build downloads
  the public symbol files from Microsoft and keeps only the offsets, in `%LOCALAPPDATA%\winspace`. The
  names include the parameter types. If a function changed, its name is not found and winspace stops.
- **Hotkeys.** A low-level keyboard hook sees a key before Windows does, and removes it. It then sends a
  key that does nothing, so that Start does not open.

## Limits

- All of this is private to Windows. An update can break it.
- The DLL stays in Explorer until Explorer restarts. After `platform_stop()` its hooks are removed.
  Restart Explorer before you replace the DLL.
- If winspace is killed, the hooks stay, with no effect for the user. The next start replaces them.
- The hotkeys cannot replace Win+L or Ctrl+Alt+Del. They do not work in an elevated window unless
  winspace is elevated.
- An older build of Windows snaps only to a rectangle that touches two edges of the work area.
- Tested on Windows 11 26100.1742 (x64) and 26300.10251 (ARM64).
