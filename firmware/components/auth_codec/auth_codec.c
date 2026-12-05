#include "auth_codec.h"

#include <string.h>

static int decode_char(char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

size_t auth_base64_decode(const char *input, uint8_t *out, size_t out_len)
{
    size_t in_len = strlen(input);
    if (in_len == 0 || in_len % 4 != 0) {
        return 0;
    }

    size_t pad = 0;
    if (input[in_len - 1] == '=') pad++;
    if (input[in_len - 2] == '=') pad++;

    size_t decoded_len = (in_len / 4) * 3 - pad;
    if (decoded_len > out_len) {
        return 0;
    }

    size_t out_pos = 0;
    for (size_t i = 0; i < in_len; i += 4) {
        int c0 = decode_char(input[i]);
        int c1 = decode_char(input[i + 1]);
        int c2 = (input[i + 2] == '=') ? 0 : decode_char(input[i + 2]);
        int c3 = (input[i + 3] == '=') ? 0 : decode_char(input[i + 3]);
        if (c0 < 0 || c1 < 0 || c2 < 0 || c3 < 0) {
            return 0;
        }

        uint32_t triple = ((uint32_t)c0 << 18) | ((uint32_t)c1 << 12) | ((uint32_t)c2 << 6) | (uint32_t)c3;
        if (out_pos < decoded_len) out[out_pos++] = (uint8_t)((triple >> 16) & 0xFF);
        if (out_pos < decoded_len) out[out_pos++] = (uint8_t)((triple >> 8) & 0xFF);
        if (out_pos < decoded_len) out[out_pos++] = (uint8_t)(triple & 0xFF);
    }

    return decoded_len;
}

bool auth_parse_basic(const char *header_value, char *user, size_t user_len, char *pass, size_t pass_len)
{
    static const char prefix[] = "Basic ";
    size_t prefix_len = sizeof(prefix) - 1;
    if (strncmp(header_value, prefix, prefix_len) != 0) {
        return false;
    }

    uint8_t decoded[256];
    size_t decoded_len = auth_base64_decode(header_value + prefix_len, decoded, sizeof(decoded) - 1);
    if (decoded_len == 0) {
        return false;
    }
    decoded[decoded_len] = '\0';

    char *sep = strchr((char *)decoded, ':');
    if (sep == NULL) {
        return false;
    }

    size_t user_part_len = (size_t)(sep - (char *)decoded);
    if (user_part_len >= user_len) {
        return false;
    }
    memcpy(user, decoded, user_part_len);
    user[user_part_len] = '\0';

    size_t pass_part_len = decoded_len - user_part_len - 1;
    if (pass_part_len >= pass_len) {
        return false;
    }
    memcpy(pass, sep + 1, pass_part_len);
    pass[pass_part_len] = '\0';

    return true;
}
