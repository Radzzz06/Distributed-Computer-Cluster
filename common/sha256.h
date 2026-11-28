#ifndef SHA256_H
#define SHA256_H

#include <stddef.h>
#include <stdint.h>

// 64 hex characters + '\0', Same size as HASH_LEN in types.h
#define SHA256_HEX_LEN 65

// Holds the hash "in progress" while we feed it data piece by piece
typedef struct 
{
    uint32_t state[8];    // the 8 running hash words
    uint64_t bitlen;      // total bits hashed so far
    uint8_t  buffer[64];  // SHA-256 works on 64-byte blocks
    size_t   buflen;      // how many bytes are waiting in buffer
} sha256_ctx_t;

// Step-by-step API (useful for big files read in chunks)
void sha256_init(sha256_ctx_t *ctx);
void sha256_update(sha256_ctx_t *ctx, const void *data, size_t len);
void sha256_final(sha256_ctx_t *ctx, uint8_t digest[32]);

// Turns the 32 raw bytes into a 64-char hex string
void sha256_to_hex(const uint8_t digest[32], char hex[SHA256_HEX_LEN]);

// One-shot helpers
void sha256_buffer_hex(const void *data, size_t len, char hex[SHA256_HEX_LEN]);

// Hashes a whole file. Returns 0 on success, -1 if the file can't be read.
int sha256_file_hex(const char *path, char hex[SHA256_HEX_LEN]);

#endif
