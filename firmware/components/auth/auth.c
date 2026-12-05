#include "auth.h"

#include <string.h>

#include "sha256.h"

esp_err_t auth_hash_password(const char *password, uint8_t out_hash[32])
{
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)password, strlen(password));
    sha256_final(&ctx, out_hash);
    return ESP_OK;
}
