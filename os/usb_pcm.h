#pragma once
#include <stdint.h>

// Stream positions pass 2^32 frames after about 27 hours. Narrow only the ring index.
static inline unsigned usb_frame_index(double position) {
    return (unsigned)(uint64_t)position;
}

// Signed little-endian PCM, left-aligned in an unsigned word before conversion to signed.
static inline float usb_decode(const unsigned char *s, int bytes) {
    uint32_t word = (uint32_t)s[0] | (uint32_t)s[1] << 8;
    if (bytes >= 3) word |= (uint32_t)s[2] << 16;
    if (bytes == 4) word |= (uint32_t)s[3] << 24;
    return (float)(int32_t)(word << (8 * (4 - bytes))) / 2147483648.0f;
}
