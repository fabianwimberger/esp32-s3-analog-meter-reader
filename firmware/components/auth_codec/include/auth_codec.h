#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Decodes a standard (RFC 4648, '+'/'/' alphabet, '='-padded) base64
// string, as found in an HTTP "Authorization: Basic <base64>" header.
// Returns the decoded length, or 0 on malformed input or if it doesn't
// fit in `out_len` bytes.
size_t auth_base64_decode(const char *input, uint8_t *out, size_t out_len);

// Parses an HTTP "Authorization" header value (e.g.
// "Basic YWRtaW46c2VjcmV0"), extracting the username and password from
// its decoded "user:pass" payload. Returns false if the header isn't
// "Basic " + Base64("user:pass") -- missing, malformed, or missing the
// ':' separator.
bool auth_parse_basic(const char *header_value, char *user, size_t user_len, char *pass, size_t pass_len);
