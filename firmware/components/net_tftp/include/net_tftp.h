#pragma once

#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "config_codec.h"

// Uploads `len` bytes from `data` as `remote_path` (e.g.
// "meters/<device-id>/1234567890_full.jpg", relative to the server's
// TFTP root) via a TFTP write request. Plain UDP: no auth, no
// encryption, server must allow writes and the directory must already
// exist (TFTP cannot create directories). Blocking, bounded by
// per-block timeouts and retries. Call only when cfg->enabled.
esp_err_t net_tftp_upload(const config_tftp_t *cfg, const char *remote_path,
                          const uint8_t *data, size_t len);
