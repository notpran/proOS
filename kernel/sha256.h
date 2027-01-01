#ifndef SHA256_H
#define SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_DIGEST_SIZE 32
#define SHA256_HEX_SIZE    64

/* Compute SHA-256 over a data buffer. Pure C, no libc dependency, so the
 * same file is compiled for the kernel and for host tools (pmdtool). */
void sha256_compute(const void *data, size_t length, uint8_t out[SHA256_DIGEST_SIZE]);

/* Write the lowercase 64-character hex digest plus NUL terminator. */
void sha256_to_hex(const uint8_t digest[SHA256_DIGEST_SIZE], char out[SHA256_HEX_SIZE + 1]);

/* Return 1 when the lowercase/uppercase hex string matches the digest. */
int sha256_matches_hex(const uint8_t digest[SHA256_DIGEST_SIZE], const char *hex);

#endif
