#pragma once

#include <stddef.h>
#include <stdint.h>

// Streaming SHA-256 (FIPS 180-4). Self-contained: the admin-password
// hash needs only this (~1.5KB), not the mbedtls/PSA API, and keeping it
// dependency-free means the auth component builds for the host and is
// tested against the FIPS vectors.
typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t buffer[64];
    size_t buffered;
} sha256_ctx_t;

void sha256_init(sha256_ctx_t *ctx);
void sha256_update(sha256_ctx_t *ctx, const uint8_t *data, size_t len);
void sha256_final(sha256_ctx_t *ctx, uint8_t out[32]);
