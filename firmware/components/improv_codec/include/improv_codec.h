#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Improv Serial v1 framing (https://www.improv-wifi.com/serial/), the WiFi
// provisioning protocol esp-web-tools speaks after flashing:
// "IMPROV" + version + type + length + data + checksum, where the
// checksum is the low byte of the sum of every byte before it. Packets
// share the serial line with log text, so the parser resynchronizes on
// the header and ignores everything else.

#define IMPROV_VERSION 1
#define IMPROV_MAX_DATA 255
// Header, version, type, length, data, checksum, trailing newline.
#define IMPROV_MAX_PACKET (6 + 3 + IMPROV_MAX_DATA + 2)

typedef enum {
    IMPROV_TYPE_CURRENT_STATE = 0x01,
    IMPROV_TYPE_ERROR_STATE = 0x02,
    IMPROV_TYPE_RPC = 0x03,
    IMPROV_TYPE_RPC_RESULT = 0x04,
} improv_type_t;

typedef enum {
    IMPROV_STATE_READY = 0x02,
    IMPROV_STATE_PROVISIONING = 0x03,
    IMPROV_STATE_PROVISIONED = 0x04,
} improv_state_t;

typedef enum {
    IMPROV_ERROR_NONE = 0x00,
    IMPROV_ERROR_INVALID_RPC = 0x01,
    IMPROV_ERROR_UNKNOWN_RPC = 0x02,
    IMPROV_ERROR_UNABLE_TO_CONNECT = 0x03,
    IMPROV_ERROR_UNKNOWN = 0xFF,
} improv_error_t;

typedef enum {
    IMPROV_CMD_WIFI_SETTINGS = 0x01,
    IMPROV_CMD_GET_CURRENT_STATE = 0x02,
    IMPROV_CMD_GET_DEVICE_INFO = 0x03,
    IMPROV_CMD_GET_WIFI_NETWORKS = 0x04,
} improv_command_t;

typedef struct {
    uint8_t buf[IMPROV_MAX_PACKET];
    size_t len;
} improv_parser_t;

typedef struct {
    uint8_t type;
    uint8_t len;
    // Points into the parser's buffer: valid until the next feed.
    const uint8_t *data;
} improv_packet_t;

typedef struct {
    uint8_t command;
    uint8_t len;
    const uint8_t *data;
} improv_rpc_t;

void improv_parser_reset(improv_parser_t *parser);

// Feeds one byte of the serial stream. True when it completed a packet
// with a valid checksum, returned in *out.
bool improv_parser_feed(improv_parser_t *parser, uint8_t byte, improv_packet_t *out);

// Unwraps an RPC packet's command and its payload. False when the packet
// is not an RPC or its inner length disagrees with the packet's.
bool improv_parse_rpc(const improv_packet_t *packet, improv_rpc_t *out);

// SSID and password of a WiFi-settings RPC, NUL-terminated. False when
// the payload is malformed or a field doesn't fit its buffer.
bool improv_parse_wifi_settings(const improv_rpc_t *rpc, char *ssid, size_t ssid_size, char *password,
                                size_t password_size);

// Frames one packet, trailing newline included. Returns the frame length,
// or 0 when the data is too long or `out` too small.
size_t improv_build_packet(uint8_t type, const uint8_t *data, size_t len, uint8_t *out, size_t out_size);

// Frames an RPC result: the command, then each string length-prefixed.
// Returns the frame length, or 0 when it doesn't fit.
size_t improv_build_rpc_result(uint8_t command, const char *const *strings, size_t count, uint8_t *out,
                               size_t out_size);
