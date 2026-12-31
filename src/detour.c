#include "detour.h"
#include <windows.h>
#include <stdbool.h>

enum { PAGE = 4096, MAX_THREADS = 4096 };

// ---- CPU: move the first instructions of the target, and write jumps ----------------------------
//
// Each CPU gives: JUMP_SIZE, alloc_near(), write_jump() and move_code(). move_code() copies whole
// instructions until JUMP_SIZE bytes are free. It refuses what it cannot move: a refused hook is
// safe, a wrong copy is a crash of the host process.

#if defined(_M_ARM64)

enum { JUMP_SIZE = 16 };

static uint8_t *alloc_near(uint8_t *target) {
    (void)target; // the jump holds a full address, so any page is near enough
    return VirtualAlloc(NULL, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
}

static uint8_t *write_jump(uint8_t *at, void *to) {
    uint32_t code[2] = {0x58000051, 0xD61F0220}; // ldr x17, #8 ; br x17
    memcpy(at, code, 8);
    memcpy(at + 8, &to, 8);
    return at + 16;
}

static uint32_t move_code(uint8_t *to, uint8_t *from, uint8_t **end) {
    for (uint32_t i = 0; i < JUMP_SIZE; i += 4) {
        uint32_t op;
        memcpy(&op, from + i, 4);
        bool last = i + 4 == JUMP_SIZE;
        if ((op & 0x1F000000) == 0x10000000) { // adr, adrp: load the address that it makes
            int64_t imm = (int64_t)(((op >> 5) & 0x7FFFF) << 2 | ((op >> 29) & 3)) << 43 >> 43;
            uint64_t pc = (uint64_t)(from + i);
            uint64_t value = op >> 31 ? (pc & ~0xFFFull) + imm * 4096 : pc + imm;
            uint32_t code[2] = {0x58000040 | (op & 31), 0x14000003}; // ldr xN, #8 ; b #12
            memcpy(to, code, 8);
            memcpy(to + 8, &value, 8);
            to += 16;
            continue;
        }
        bool branch = (op & 0x1C000000) == 0x14000000;     // b, bl, b.cond, cbz, tbz, br, ret, svc
        bool literal = (op & 0x3B000000) == 0x18000000;    // ldr xN, label
        bool ret = (op & 0xFFFFFC1F) == 0xD65F0000;
        bool svc = (op & 0xFFE0001F) == 0xD4000001;
        bool hint = (op & 0xFFFFF000) == 0xD5032000;       // pacibsp, bti, nop: no branch
        if (literal || (branch && !hint && !svc && !(ret && last))) return 0;
        memcpy(to, &op, 4);
        to += 4;
    }
    *end = to;
    return JUMP_SIZE;
}

#elif defined(_M_X64)

enum { JUMP_SIZE = 5 };

static uint8_t *alloc_near(uint8_t *target) {
    typedef PVOID WINAPI Alloc2(HANDLE, PVOID, SIZE_T, ULONG, ULONG, MEM_EXTENDED_PARAMETER *, ULONG);
    Alloc2 *alloc2 = (Alloc2 *)(void *)GetProcAddress(GetModuleHandleW(L"kernelbase"), "VirtualAlloc2");
    if (!alloc2) return NULL;
    uint64_t t = (uint64_t)target & ~0xFFFFull, reach = 0x7FF00000;
    MEM_ADDRESS_REQUIREMENTS near_target = {
        .LowestStartingAddress = (void *)(t > reach + 0x10000 ? t - reach : 0x10000),
        .HighestEndingAddress = (void *)(t + reach - 1),
    };
    MEM_EXTENDED_PARAMETER p = {.Type = MemExtendedParameterAddressRequirements, .Pointer = &near_target};
    return alloc2(NULL, NULL, PAGE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE, &p, 1);
}

static uint8_t *write_jump(uint8_t *at, void *to) {
    static const uint8_t code[6] = {0xFF, 0x25, 0, 0, 0, 0}; // jmp [rip+0]
    memcpy(at, code, 6);
    memcpy(at + 6, &to, 8);
    return at + 14;
}

// The length of one instruction, 0 for one that we do not know or cannot move. *disp gets the
// offset of a 32-bit value relative to the end of the instruction, or 0.
static uint32_t x64_length(const uint8_t *p, uint32_t *disp) {
    uint32_t i = 0, imm = 0;
    bool op16 = false, wide = false, modrm = false;
    *disp = 0;
    for (;; i++) {
        if (p[i] == 0x66) op16 = true;
        else if (p[i] != 0xF2 && p[i] != 0xF3 && p[i] != 0x65) break;
    }
    if ((p[i] & 0xF0) == 0x40) wide = p[i++] & 8;
    uint32_t imm32 = op16 ? 2 : 4;
    uint8_t op = p[i++];
    if (op == 0x0F) {
        op = p[i++];
        if ((op >= 0x10 && op <= 0x17) || (op >= 0x1E && op <= 0x1F) || (op >= 0x28 && op <= 0x2F) ||
            (op >= 0x40 && op <= 0x6F) || op == 0x7E || op == 0x7F || op == 0xA3 || op == 0xAB || op == 0xAF ||
            op == 0xB6 || op == 0xB7 || op == 0xBE || op == 0xBF || op == 0xD6 || op == 0xEF) modrm = true;
        else if (op == 0xBA) modrm = true, imm = 1;
        else return 0;
    } else if (op < 0x40) {
        if ((op & 7) < 4) modrm = true;
        else if ((op & 7) == 4) imm = 1;
        else if ((op & 7) == 5) imm = imm32;
        else return 0;
    } else if ((op >= 0x50 && op <= 0x5F) || op == 0x90) {
    } else if (op == 0x63 || (op >= 0x84 && op <= 0x8F) || (op >= 0xD0 && op <= 0xD3)) modrm = true;
    else if (op == 0x68 || op == 0xA9) imm = imm32;
    else if (op == 0x6A || op == 0xA8 || (op >= 0xB0 && op <= 0xB7)) imm = 1;
    else if (op == 0x69 || op == 0x81 || op == 0xC7) modrm = true, imm = imm32;
    else if (op == 0x6B || op == 0x80 || op == 0x83 || op == 0xC0 || op == 0xC1 || op == 0xC6) modrm = true, imm = 1;
    else if (op >= 0xB8 && op <= 0xBF) imm = wide ? 8 : imm32;
    else if (op == 0xE9) { *disp = i; return i + 4; }
    else if (op == 0xF6 || op == 0xF7) { modrm = true; if ((p[i] >> 3 & 7) < 2) imm = op == 0xF6 ? 1 : imm32; }
    else if (op == 0xFF) { modrm = true; if ((p[i] >> 3 & 6) == 2) return 0; } // a call: its return address moves
    else return 0;
    if (modrm) {
        uint8_t m = p[i++], mod = m >> 6, rm = m & 7;
        if (mod != 3) {
            if (rm == 4) { if (mod == 0 && (p[i] & 7) == 5) i += 4; i++; }
            else if (mod == 0 && rm == 5) { *disp = i; i += 4; }
            if (mod == 1) i += 1;
            if (mod == 2) i += 4;
        }
    }
    return i + imm;
}

static bool x64_ends(const uint8_t *p) { // jmp rel32, jmp [mem]
    while ((*p & 0xF0) == 0x40) p++;
    return *p == 0xE9 || (*p == 0xFF && (p[1] >> 3 & 6) == 4);
}

static uint32_t move_code(uint8_t *to, uint8_t *from, uint8_t **end) {
    uint32_t size = 0;
    while (size < JUMP_SIZE) {
        uint32_t disp, n = x64_length(from + size, &disp);
        if (!n || (x64_ends(from + size) && size + n < JUMP_SIZE)) return 0;
        memcpy(to + size, from + size, n);
        if (disp) {
            int32_t old;
            memcpy(&old, from + size + disp, 4);
            int64_t moved = old + (int64_t)(from - to);
            if (moved != (int32_t)moved) return 0;
            int32_t now = (int32_t)moved;
            memcpy(to + size + disp, &now, 4);
        }
        size += n;
    }
    *end = to + size;
    return size;
}

#else
#error "detour: no code for this CPU"
#endif

// ---- Change the target while no other thread is inside it ---------------------------------------

typedef LONG NTAPI NextThread(HANDLE process, HANDLE thread, ACCESS_MASK, ULONG, ULONG, HANDLE *next);

static SRWLOCK g_lock = SRWLOCK_INIT; // one change at a time; also guards g_threads
static HANDLE  g_threads[MAX_THREADS];

static bool inside(uint64_t pc, const uint8_t *start, uint32_t size) {
    return pc - (uint64_t)start < size;
}

// Between the first suspend and the last resume, allocate nothing and take no lock: a suspended
// thread can hold it.
static DetourResult replace_code(Detour *d, const uint8_t *code) {
    NextThread *next = (NextThread *)(void *)GetProcAddress(GetModuleHandleW(L"ntdll"), "NtGetNextThread");
    DWORD old, self = GetCurrentThreadId();
    if (!next || !VirtualProtect(d->target, d->size, PAGE_EXECUTE_READWRITE, &old)) return DETOUR_PROTECT_FAILED;

    DetourResult result = DETOUR_BUSY;
    for (int attempt = 0; attempt < 100 && result == DETOUR_BUSY; attempt++) {
        uint32_t count = 0;
        bool busy = false;
        HANDLE t = NULL;
        while (count < MAX_THREADS && next(GetCurrentProcess(), t, THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                                           THREAD_QUERY_LIMITED_INFORMATION, 0, 0, &t) >= 0) {
            g_threads[count++] = t;
            if (GetThreadId(t) == self || SuspendThread(t) == (DWORD)-1) continue;
            CONTEXT c = {.ContextFlags = CONTEXT_CONTROL};
            if (!GetThreadContext(t, &c)) continue; // the thread is ending
#if defined(_M_ARM64)
            uint64_t pc = c.Pc;
#else
            uint64_t pc = c.Rip;
#endif
            busy = busy || inside(pc, d->target, d->size);
        }
        if (!busy && count < MAX_THREADS) {
            memcpy(d->target, code, d->size);
            FlushInstructionCache(GetCurrentProcess(), d->target, d->size);
            result = DETOUR_OK;
        }
        for (uint32_t i = 0; i < count; i++) {
            if (GetThreadId(g_threads[i]) != self) ResumeThread(g_threads[i]);
            CloseHandle(g_threads[i]);
        }
        if (result == DETOUR_BUSY) Sleep(1);
    }
    VirtualProtect(d->target, d->size, old, &old);
    return result;
}

// ---- The two operations -------------------------------------------------------------------------

static DetourResult build_trampoline(Detour *d, void *target, void *hook) {
    uint8_t *page = alloc_near(target), *end;
    if (!page) return DETOUR_NO_MEMORY;
    d->size = move_code(page + 32, target, &end);
    if (!d->size) {
        VirtualFree(page, 0, MEM_RELEASE);
        return DETOUR_UNSUPPORTED_CODE;
    }
    d->target = target;
    d->hook = hook;
    memcpy(d->saved, target, d->size);

    // The page: a jump to the hook, then the moved instructions and a jump to the rest.
    write_jump(page, hook);
    write_jump(end, d->target + d->size);
#if defined(_M_ARM64)
    write_jump(d->patch, hook);
#else
    int32_t rel = (int32_t)(page - (d->target + JUMP_SIZE));
    memset(d->patch, 0xCC, sizeof d->patch);
    d->patch[0] = 0xE9;
    memcpy(d->patch + 1, &rel, 4);
#endif
    DWORD old;
    if (!VirtualProtect(page, PAGE, PAGE_EXECUTE_READ, &old)) return DETOUR_PROTECT_FAILED;
    FlushInstructionCache(GetCurrentProcess(), page, PAGE);
    d->original = page + 32; // last: it marks the trampoline as complete
    return DETOUR_OK;
}

DetourResult detour_attach(Detour *d, void *target, void *hook) {
    AcquireSRWLockExclusive(&g_lock);
    // A thread can be in the trampoline from an earlier attach, so it is built one time only.
    DetourResult result = d->original ? DETOUR_OK : build_trampoline(d, target, hook);
    if (result == DETOUR_OK) {
        bool same = d->target == target && d->hook == hook && !memcmp(target, d->saved, d->size);
        result = same ? replace_code(d, d->patch) : DETOUR_NOT_OURS;
    }
    ReleaseSRWLockExclusive(&g_lock);
    return result;
}

DetourResult detour_detach(Detour *d) {
    AcquireSRWLockExclusive(&g_lock);
    DetourResult result = DETOUR_NOT_OURS;
    if (d->size && !memcmp(d->target, d->patch, d->size)) result = replace_code(d, d->saved);
    ReleaseSRWLockExclusive(&g_lock);
    return result;
}

const char *detour_result_name(DetourResult r) {
    static const char *const names[] = {"ok", "no memory", "unsupported code", "busy", "protect failed", "not ours"};
    return names[r];
}
