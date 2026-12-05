#include "improv_codec.h"

#include <string.h>

static const uint8_t HEADER[6] = { 'I', 'M', 'P', 'R', 'O', 'V' };
// Header + version + type + length.
#define PREFIX_LEN 9

static uint8_t checksum(const uint8_t *bytes, size_t len)
{
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum += bytes[i];
    }
    return sum;
}

void improv_parser_reset(improv_parser_t *parser)
{
    parser->len = 0;
}

bool improv_parser_feed(improv_parser_t *parser, uint8_t byte, improv_packet_t *out)
{
    size_t pos = parser->len;
    if (pos < sizeof(HEADER)) {
        if (byte == HEADER[pos]) {
            parser->buf[parser->len++] = byte;
        } else {
            // A broken header may itself be the start of the next one.
            parser->len = byte == HEADER[0] ? 1 : 0;
            parser->buf[0] = byte;
        }
        return false;
    }
    if (pos == sizeof(HEADER) && byte != IMPROV_VERSION) {
        parser->len = byte == HEADER[0] ? 1 : 0;
        parser->buf[0] = byte;
        return false;
    }

    parser->buf[parser->len++] = byte;
    if (parser->len < PREFIX_LEN) {
        return false;
    }
    size_t data_len = parser->buf[PREFIX_LEN - 1];
    if (parser->len < PREFIX_LEN + data_len + 1) {
        return false;
    }

    size_t body = PREFIX_LEN + data_len;
    bool valid = checksum(parser->buf, body) == parser->buf[body];
    parser->len = 0;
    if (!valid) {
        return false;
    }
    out->type = parser->buf[PREFIX_LEN - 2];
    out->len = (uint8_t)data_len;
    out->data = parser->buf + PREFIX_LEN;
    return true;
}

bool improv_parse_rpc(const improv_packet_t *packet, improv_rpc_t *out)
{
    if (packet->type != IMPROV_TYPE_RPC || packet->len < 2 || packet->data[1] != packet->len - 2) {
        return false;
    }
    out->command = packet->data[0];
    out->len = packet->data[1];
    out->data = packet->data + 2;
    return true;
}

// Copies one length-prefixed field at *pos and advances past it.
static bool take_field(const improv_rpc_t *rpc, size_t *pos, char *out, size_t out_size)
{
    if (*pos >= rpc->len) {
        return false;
    }
    size_t len = rpc->data[*pos];
    if (*pos + 1 + len > rpc->len || len >= out_size) {
        return false;
    }
    memcpy(out, rpc->data + *pos + 1, len);
    out[len] = '\0';
    *pos += 1 + len;
    return true;
}

bool improv_parse_wifi_settings(const improv_rpc_t *rpc, char *ssid, size_t ssid_size, char *password,
                                size_t password_size)
{
    size_t pos = 0;
    return rpc->command == IMPROV_CMD_WIFI_SETTINGS && take_field(rpc, &pos, ssid, ssid_size) && ssid[0] != '\0' &&
           take_field(rpc, &pos, password, password_size) && pos == rpc->len;
}

size_t improv_build_packet(uint8_t type, const uint8_t *data, size_t len, uint8_t *out, size_t out_size)
{
    size_t total = PREFIX_LEN + len + 2;
    if (len > IMPROV_MAX_DATA || total > out_size) {
        return 0;
    }
    memcpy(out, HEADER, sizeof(HEADER));
    out[6] = IMPROV_VERSION;
    out[7] = type;
    out[8] = (uint8_t)len;
    if (len > 0) {
        memcpy(out + PREFIX_LEN, data, len);
    }
    out[PREFIX_LEN + len] = checksum(out, PREFIX_LEN + len);
    out[PREFIX_LEN + len + 1] = '\n';
    return total;
}

size_t improv_build_rpc_result(uint8_t command, const char *const *strings, size_t count, uint8_t *out,
                               size_t out_size)
{
    uint8_t data[IMPROV_MAX_DATA];
    size_t len = 2;
    for (size_t i = 0; i < count; i++) {
        size_t n = strlen(strings[i]);
        if (n > 0xFF || len + 1 + n > sizeof(data)) {
            return 0;
        }
        data[len++] = (uint8_t)n;
        memcpy(data + len, strings[i], n);
        len += n;
    }
    data[0] = command;
    data[1] = (uint8_t)(len - 2);
    return improv_build_packet(IMPROV_TYPE_RPC_RESULT, data, len, out, out_size);
}
