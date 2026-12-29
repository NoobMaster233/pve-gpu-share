#pragma once
#include <stdint.h>
enum {
    BGRA_FLAG = 0x10000,
    TAG = 0x364d4601,
    OPEN = 1,
    SUBMIT,
    FINISH,
    READY,
    OUTPUT,
    COMPLETE,
    FAILED,
    LIMIT = 16 * 1024 * 1024
};
typedef struct {
    uint32_t tag, op, bytes, flags;
    int64_t pts, duration;
} Header;
typedef struct {
    uint32_t encode, hevc, w, h, rate, scale, bitrate, gop, profile;
} Format;
#ifdef __cplusplus
static_assert(sizeof(Header) == 32 && sizeof(Format) == 36);
#else
_Static_assert(sizeof(Header) == 32 && sizeof(Format) == 36, "x64 wire");
#endif
