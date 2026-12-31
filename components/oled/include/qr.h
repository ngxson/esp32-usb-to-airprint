// A QR code of a short text (a URL), small enough for the status screen:
// versions 1 to 3 (21, 25 or 29 modules a side), bytes, error correction
// level L. Portable, no allocation.
#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define QR_MAX_TEXT 53      // bytes a version 3 code holds (version 1: 17, version 2: 32)
#define QR_MAX_SIZE 29      // modules a side

// The code for text into m (QR_MAX_SIZE * QR_MAX_SIZE bytes): m[y * size + x]
// is 1 for a dark module. Returns the size, or 0 when the text is too long.
int qr_encode(const char *text, uint8_t *m);

#ifdef __cplusplus
}
#endif
