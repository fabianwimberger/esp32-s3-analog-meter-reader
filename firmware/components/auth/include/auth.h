#pragma once

#include <stdint.h>

#include "esp_err.h"

// Computes the SHA-256 hash of `password` into `out_hash` (32 bytes).
// Passwords are never stored in plaintext (see config_codec's
// config_auth_t) -- only this hash is persisted and compared against.
esp_err_t auth_hash_password(const char *password, uint8_t out_hash[32]);
