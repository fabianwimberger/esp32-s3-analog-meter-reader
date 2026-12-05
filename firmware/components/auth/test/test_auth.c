#include <string.h>

#include "unity.h"

#include "auth.h"
#include "sha256.h"

static void hex(const uint8_t *data, size_t len, char *out)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < len; i++) {
        out[i * 2] = digits[data[i] >> 4];
        out[i * 2 + 1] = digits[data[i] & 0x0f];
    }
    out[len * 2] = '\0';
}

static void assert_sha256(const char *input, const char *expected)
{
    uint8_t digest[32];
    char text[65];
    sha256_ctx_t ctx;

    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)input, strlen(input));
    sha256_final(&ctx, digest);
    hex(digest, sizeof(digest), text);
    TEST_ASSERT_EQUAL_STRING(expected, text);
}

TEST_CASE("sha256 matches the FIPS 180-4 empty-string vector", "[auth]")
{
    assert_sha256("", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST_CASE("sha256 matches the classic abc vector", "[auth]")
{
    assert_sha256("abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST_CASE("sha256 matches the two-block vector", "[auth]")
{
    assert_sha256("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
                  "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST_CASE("sha256 matches the quick brown fox vector", "[auth]")
{
    assert_sha256("The quick brown fox jumps over the lazy dog",
                  "d7a8fbb307d7809469ca9abcb0082e4f8d5651e46d3cdb762d02d0bf37c9e592");
}

TEST_CASE("sha256 streaming in pieces matches a single update", "[auth]")
{
    const char *input = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    size_t len = strlen(input);

    uint8_t one_shot[32];
    sha256_ctx_t ctx;
    sha256_init(&ctx);
    sha256_update(&ctx, (const uint8_t *)input, len);
    sha256_final(&ctx, one_shot);

    uint8_t streamed[32];
    sha256_init(&ctx);
    for (size_t i = 0; i < len; i += 7) {
        size_t chunk = len - i < 7 ? len - i : 7;
        sha256_update(&ctx, (const uint8_t *)input + i, chunk);
    }
    sha256_final(&ctx, streamed);

    TEST_ASSERT_EQUAL_UINT8_ARRAY(one_shot, streamed, sizeof(one_shot));
}

TEST_CASE("auth_hash_password hashes the password bytes", "[auth]")
{
    uint8_t digest[32];
    char text[65];
    TEST_ASSERT_EQUAL(ESP_OK, auth_hash_password("abc", digest));
    hex(digest, sizeof(digest), text);
    TEST_ASSERT_EQUAL_STRING("ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", text);
}
