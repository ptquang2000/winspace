// A small inline hook: the first instructions of a function become a jump to your hook.
//
//     static Detour d;
//     detour_attach(&d, target, hook);     // target() now runs hook()
//     ((Fn *)d.original)(...);             // runs the real target
//     detour_detach(&d);                   // target() is as it was
//
// One Detour is for one target and one hook; it can attach again after a detach.
// `original` stays valid after a detach, because a thread can still be inside the hook. For the
// same reason, the module that holds the hook must stay loaded.
#pragma once
#include <stdint.h>

typedef enum DetourResult {
    DETOUR_OK,
    DETOUR_NO_MEMORY,        // no memory near enough to the target
    DETOUR_UNSUPPORTED_CODE, // the target is too short, or starts with code that cannot move
    DETOUR_BUSY,             // a thread stayed inside the bytes to change
    DETOUR_PROTECT_FAILED,   // the OS refused to make the target writable
    DETOUR_NOT_OURS,         // the target does not hold the bytes that we expect
} DetourResult;

typedef struct Detour {
    uint8_t *target;
    void    *original;     // call this to run the real target
    void    *hook;
    uint32_t size;         // bytes of the target that the jump replaced
    uint8_t  saved[32];    // those bytes
    uint8_t  patch[32];    // what we wrote over them
} Detour;

DetourResult detour_attach(Detour *d, void *target, void *hook);
DetourResult detour_detach(Detour *d);
const char  *detour_result_name(DetourResult r);
