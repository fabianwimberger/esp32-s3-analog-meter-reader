#include <string.h>

#include "unity.h"

#include "auth_codec.h"

TEST_CASE("decodes a known base64 string", "[auth_codec]")
{
    uint8_t out[32];
    size_t len = auth_base64_decode("YWRtaW46c2VjcmV0", out, sizeof(out));
    TEST_ASSERT_EQUAL(12, len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY("admin:secret", out, 12);
}

TEST_CASE("decodes single-byte padding ('==')", "[auth_codec]")
{
    uint8_t out[8];
    size_t len = auth_base64_decode("YQ==", out, sizeof(out));
    TEST_ASSERT_EQUAL(1, len);
    TEST_ASSERT_EQUAL_UINT8('a', out[0]);
}

TEST_CASE("decodes double-byte padding ('=')", "[auth_codec]")
{
    uint8_t out[8];
    size_t len = auth_base64_decode("YWI=", out, sizeof(out));
    TEST_ASSERT_EQUAL(2, len);
    TEST_ASSERT_EQUAL_UINT8_ARRAY("ab", out, 2);
}

TEST_CASE("rejects input that isn't a multiple of 4 characters", "[auth_codec]")
{
    uint8_t out[8];
    TEST_ASSERT_EQUAL(0, auth_base64_decode("YWI", out, sizeof(out)));
}

TEST_CASE("rejects a character outside the base64 alphabet", "[auth_codec]")
{
    uint8_t out[8];
    TEST_ASSERT_EQUAL(0, auth_base64_decode("YW!=", out, sizeof(out)));
}

TEST_CASE("rejects decoded output that doesn't fit the buffer", "[auth_codec]")
{
    uint8_t out[2];
    TEST_ASSERT_EQUAL(0, auth_base64_decode("YWRtaW46c2VjcmV0", out, sizeof(out)));
}

TEST_CASE("parses a well-formed Basic auth header", "[auth_codec]")
{
    char user[32], pass[32];
    bool ok = auth_parse_basic("Basic YWRtaW46c2VjcmV0", user, sizeof(user), pass, sizeof(pass));
    TEST_ASSERT_TRUE(ok);
    TEST_ASSERT_EQUAL_STRING("admin", user);
    TEST_ASSERT_EQUAL_STRING("secret", pass);
}

TEST_CASE("rejects a header missing the Basic prefix", "[auth_codec]")
{
    char user[32], pass[32];
    TEST_ASSERT_FALSE(auth_parse_basic("Bearer sometoken", user, sizeof(user), pass, sizeof(pass)));
}

TEST_CASE("rejects a decoded payload missing the ':' separator", "[auth_codec]")
{
    // base64("adminsecret"), no colon.
    char user[32], pass[32];
    TEST_ASSERT_FALSE(auth_parse_basic("Basic YWRtaW5zZWNyZXQ=", user, sizeof(user), pass, sizeof(pass)));
}

TEST_CASE("rejects a username too long for the output buffer", "[auth_codec]")
{
    char user[3], pass[32];
    TEST_ASSERT_FALSE(auth_parse_basic("Basic YWRtaW46c2VjcmV0", user, sizeof(user), pass, sizeof(pass)));
}
