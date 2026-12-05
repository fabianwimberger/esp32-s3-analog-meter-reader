#include <string.h>

#include "unity.h"

#include "improv_codec.h"

static bool feed_all(improv_parser_t *parser, const uint8_t *bytes, size_t len, improv_packet_t *out)
{
    bool done = false;
    for (size_t i = 0; i < len; i++) {
        done = improv_parser_feed(parser, bytes[i], out) || done;
    }
    return done;
}

// An RPC packet as the host sends it.
static size_t build_rpc(uint8_t command, const uint8_t *payload, uint8_t len, uint8_t *out, size_t out_size)
{
    uint8_t data[IMPROV_MAX_DATA];
    data[0] = command;
    data[1] = len;
    memcpy(data + 2, payload, len);
    return improv_build_packet(IMPROV_TYPE_RPC, data, (size_t)len + 2, out, out_size);
}

TEST_CASE("frames a packet with checksum and newline", "[improv_codec]")
{
    uint8_t out[IMPROV_MAX_PACKET];
    const uint8_t state = IMPROV_STATE_READY;
    size_t len = improv_build_packet(IMPROV_TYPE_CURRENT_STATE, &state, 1, out, sizeof(out));
    const uint8_t expected[] = { 'I', 'M', 'P', 'R', 'O', 'V', 1, 0x01, 1, 0x02, 0, '\n' };
    uint8_t sum = 0;
    for (size_t i = 0; i < 10; i++) {
        sum += expected[i];
    }
    TEST_ASSERT_EQUAL(sizeof(expected), len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, out, 10);
    TEST_ASSERT_EQUAL_UINT8(sum, out[10]);
    TEST_ASSERT_EQUAL_UINT8('\n', out[11]);
}

TEST_CASE("parses a packet out of surrounding log text", "[improv_codec]")
{
    uint8_t frame[IMPROV_MAX_PACKET];
    const uint8_t state = IMPROV_STATE_PROVISIONED;
    size_t len = improv_build_packet(IMPROV_TYPE_CURRENT_STATE, &state, 1, frame, sizeof(frame));

    uint8_t stream[128];
    const char *noise = "I (123) wifi: IMP got IP\n";
    size_t n = strlen(noise);
    memcpy(stream, noise, n);
    memcpy(stream + n, frame, len);

    improv_parser_t parser;
    improv_parser_reset(&parser);
    improv_packet_t packet;
    TEST_ASSERT_TRUE(feed_all(&parser, stream, n + len, &packet));
    TEST_ASSERT_EQUAL_UINT8(IMPROV_TYPE_CURRENT_STATE, packet.type);
    TEST_ASSERT_EQUAL_UINT8(1, packet.len);
    TEST_ASSERT_EQUAL_UINT8(IMPROV_STATE_PROVISIONED, packet.data[0]);
}

TEST_CASE("resynchronizes on a header that restarts mid-header", "[improv_codec]")
{
    uint8_t frame[IMPROV_MAX_PACKET];
    size_t len = improv_build_packet(IMPROV_TYPE_CURRENT_STATE, NULL, 0, frame, sizeof(frame));
    uint8_t stream[64] = { 'I', 'M', 'P' };
    memcpy(stream + 3, frame, len);

    improv_parser_t parser;
    improv_parser_reset(&parser);
    improv_packet_t packet;
    TEST_ASSERT_TRUE(feed_all(&parser, stream, len + 3, &packet));
    TEST_ASSERT_EQUAL_UINT8(0, packet.len);
}

TEST_CASE("drops a packet with a bad checksum", "[improv_codec]")
{
    uint8_t frame[IMPROV_MAX_PACKET];
    const uint8_t state = IMPROV_STATE_READY;
    size_t len = improv_build_packet(IMPROV_TYPE_CURRENT_STATE, &state, 1, frame, sizeof(frame));
    frame[len - 2] ^= 0x01;

    improv_parser_t parser;
    improv_parser_reset(&parser);
    improv_packet_t packet;
    TEST_ASSERT_FALSE(feed_all(&parser, frame, len, &packet));
}

TEST_CASE("ignores a header with an unknown version", "[improv_codec]")
{
    uint8_t frame[IMPROV_MAX_PACKET];
    size_t len = improv_build_packet(IMPROV_TYPE_CURRENT_STATE, NULL, 0, frame, sizeof(frame));
    frame[6] = 2;

    improv_parser_t parser;
    improv_parser_reset(&parser);
    improv_packet_t packet;
    TEST_ASSERT_FALSE(feed_all(&parser, frame, len, &packet));
}

TEST_CASE("parses WiFi settings from an RPC", "[improv_codec]")
{
    const uint8_t payload[] = { 4, 'h', 'o', 'm', 'e', 6, 's', 'e', 'c', 'r', 'e', 't' };
    uint8_t frame[IMPROV_MAX_PACKET];
    size_t len = build_rpc(IMPROV_CMD_WIFI_SETTINGS, payload, sizeof(payload), frame, sizeof(frame));

    improv_parser_t parser;
    improv_parser_reset(&parser);
    improv_packet_t packet;
    TEST_ASSERT_TRUE(feed_all(&parser, frame, len, &packet));
    improv_rpc_t rpc;
    TEST_ASSERT_TRUE(improv_parse_rpc(&packet, &rpc));
    TEST_ASSERT_EQUAL_UINT8(IMPROV_CMD_WIFI_SETTINGS, rpc.command);

    char ssid[33], password[65];
    TEST_ASSERT_TRUE(improv_parse_wifi_settings(&rpc, ssid, sizeof(ssid), password, sizeof(password)));
    TEST_ASSERT_EQUAL_STRING("home", ssid);
    TEST_ASSERT_EQUAL_STRING("secret", password);
}

TEST_CASE("accepts an empty password for an open network", "[improv_codec]")
{
    const uint8_t payload[] = { 4, 'o', 'p', 'e', 'n', 0 };
    improv_rpc_t rpc = { .command = IMPROV_CMD_WIFI_SETTINGS, .len = sizeof(payload), .data = payload };
    char ssid[33], password[65];
    TEST_ASSERT_TRUE(improv_parse_wifi_settings(&rpc, ssid, sizeof(ssid), password, sizeof(password)));
    TEST_ASSERT_EQUAL_STRING("", password);
}

TEST_CASE("rejects malformed WiFi settings", "[improv_codec]")
{
    char ssid[33], password[65];
    // Password length runs past the payload.
    const uint8_t overrun[] = { 1, 'a', 9, 'b' };
    improv_rpc_t rpc = { .command = IMPROV_CMD_WIFI_SETTINGS, .len = sizeof(overrun), .data = overrun };
    TEST_ASSERT_FALSE(improv_parse_wifi_settings(&rpc, ssid, sizeof(ssid), password, sizeof(password)));

    // Empty SSID.
    const uint8_t empty[] = { 0, 0 };
    rpc = (improv_rpc_t){ .command = IMPROV_CMD_WIFI_SETTINGS, .len = sizeof(empty), .data = empty };
    TEST_ASSERT_FALSE(improv_parse_wifi_settings(&rpc, ssid, sizeof(ssid), password, sizeof(password)));

    // SSID longer than its buffer.
    const uint8_t longer[] = { 4, 'a', 'b', 'c', 'd', 0 };
    rpc = (improv_rpc_t){ .command = IMPROV_CMD_WIFI_SETTINGS, .len = sizeof(longer), .data = longer };
    TEST_ASSERT_FALSE(improv_parse_wifi_settings(&rpc, ssid, 4, password, sizeof(password)));

    // Trailing bytes after the password.
    const uint8_t trailing[] = { 1, 'a', 1, 'b', 'x' };
    rpc = (improv_rpc_t){ .command = IMPROV_CMD_WIFI_SETTINGS, .len = sizeof(trailing), .data = trailing };
    TEST_ASSERT_FALSE(improv_parse_wifi_settings(&rpc, ssid, sizeof(ssid), password, sizeof(password)));
}

TEST_CASE("rejects an RPC whose inner length disagrees", "[improv_codec]")
{
    const uint8_t data[] = { IMPROV_CMD_GET_CURRENT_STATE, 3 };
    improv_packet_t packet = { .type = IMPROV_TYPE_RPC, .len = sizeof(data), .data = data };
    improv_rpc_t rpc;
    TEST_ASSERT_FALSE(improv_parse_rpc(&packet, &rpc));

    packet.type = IMPROV_TYPE_CURRENT_STATE;
    TEST_ASSERT_FALSE(improv_parse_rpc(&packet, &rpc));
}

TEST_CASE("frames an RPC result as length-prefixed strings", "[improv_codec]")
{
    const char *strings[] = { "esp32-s3-meter", "v1.0.0" };
    uint8_t out[IMPROV_MAX_PACKET];
    size_t len = improv_build_rpc_result(IMPROV_CMD_GET_DEVICE_INFO, strings, 2, out, sizeof(out));
    TEST_ASSERT_NOT_EQUAL(0, len);

    improv_parser_t parser;
    improv_parser_reset(&parser);
    improv_packet_t packet;
    TEST_ASSERT_TRUE(feed_all(&parser, out, len, &packet));
    TEST_ASSERT_EQUAL_UINT8(IMPROV_TYPE_RPC_RESULT, packet.type);
    TEST_ASSERT_EQUAL_UINT8(IMPROV_CMD_GET_DEVICE_INFO, packet.data[0]);
    TEST_ASSERT_EQUAL_UINT8(packet.len - 2, packet.data[1]);
    TEST_ASSERT_EQUAL_UINT8(14, packet.data[2]);
    TEST_ASSERT_EQUAL_MEMORY("esp32-s3-meter", packet.data + 3, 14);
    TEST_ASSERT_EQUAL_UINT8(6, packet.data[17]);
    TEST_ASSERT_EQUAL_MEMORY("v1.0.0", packet.data + 18, 6);
}

TEST_CASE("refuses an RPC result that exceeds one packet", "[improv_codec]")
{
    char big[200];
    memset(big, 'x', sizeof(big) - 1);
    big[sizeof(big) - 1] = '\0';
    const char *strings[] = { big, big };
    uint8_t out[IMPROV_MAX_PACKET];
    TEST_ASSERT_EQUAL(0, improv_build_rpc_result(IMPROV_CMD_GET_WIFI_NETWORKS, strings, 2, out, sizeof(out)));
}
