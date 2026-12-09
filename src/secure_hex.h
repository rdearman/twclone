#ifndef TW_SECURE_HEX_H
#define TW_SECURE_HEX_H

#include <stddef.h>

/*
 * Fill `out` (of at least 33 bytes) with 32 lowercase hexadecimal characters
 * derived from a cryptographically secure random source.
 *
 * Returns 0 on success. On failure (buffer too small, or no secure entropy
 * available) it writes an empty string to `out[0]` and returns -1 so callers
 * can fail closed.
 */
int tw_secure_hex32(char *out, size_t out_size);

#endif /* TW_SECURE_HEX_H */
