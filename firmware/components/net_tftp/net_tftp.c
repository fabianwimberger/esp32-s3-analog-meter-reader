#include "net_tftp.h"

#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <netdb.h>
#include <unistd.h>

#include "esp_log.h"
#include "lwip/sockets.h"

static const char *TAG = "net_tftp";

// Opcodes (RFC 1350) + OACK (RFC 2347).
#define TFTP_RRQ 1
#define TFTP_WRQ 2
#define TFTP_DATA 3
#define TFTP_ACK 4
#define TFTP_ERROR 5
#define TFTP_OACK 6

#define TFTP_PORT_MAX 65535
#define TFTP_BLOCK_TIMEOUT_S 5
#define TFTP_MAX_RETRIES 5
// Biggest payload that still fits a 1500-byte frame over IPv4.
#define TFTP_WANT_BLKSIZE 1468
#define TFTP_MIN_BLKSIZE 8
#define TFTP_MAX_BLKSIZE 1468
// Opcode + block number + largest payload we accept.
#define TFTP_MAX_PKT (4 + TFTP_MAX_BLKSIZE)

static uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((p[0] << 8) | p[1]);
}

static void wr_u16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xff);
}

static int resolve_v4(const char *host, int port, struct sockaddr_in *out_addr)
{
    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%d", port);

    struct addrinfo hints = {
        .ai_family = AF_INET,
        .ai_socktype = SOCK_DGRAM,
    };
    struct addrinfo *list = NULL;
    if (getaddrinfo(host, port_str, &hints, &list) != 0 || list == NULL) {
        ESP_LOGE(TAG, "cannot resolve %s", host);
        return -1;
    }
    memcpy(out_addr, list->ai_addr, sizeof(*out_addr));
    freeaddrinfo(list);
    return 0;
}

// Receives one packet from the server's transfer port (TID), learning it
// from the first reply. Returns the payload length, or -1 on timeout.
static ssize_t recv_packet(int sock, uint8_t *buf, size_t buf_len,
                           struct sockaddr_in *peer, socklen_t *peer_len, bool *have_peer)
{
    struct sockaddr_in from;
    socklen_t from_len = sizeof(from);
    ssize_t r = recvfrom(sock, buf, buf_len, 0, (struct sockaddr *)&from, &from_len);
    if (r < 0) {
        return -1;
    }
    if (!*have_peer) {
        *peer = from;
        *peer_len = from_len;
        *have_peer = true;
    }
    // Late/duplicate packets from anywhere else are ignored by the
    // caller matching block numbers; the TID switch per RFC 1350 is
    // exactly this first-reply learning.
    return r;
}

static esp_err_t send_to_peer(int sock, const uint8_t *pkt, size_t len,
                              const struct sockaddr_in *peer, socklen_t peer_len)
{
    return sendto(sock, pkt, len, 0, (const struct sockaddr *)peer, peer_len) == (ssize_t)len
               ? ESP_OK
               : ESP_FAIL;
}

// Parses an OACK for our blksize request. Returns the negotiated size,
// or -1 if the reply doesn't confirm blksize.
static int oack_blksize(const uint8_t *pkt, size_t len, int want)
{
    // OACK body: NUL-terminated "opt\0value\0" pairs after the opcode.
    size_t pos = 2;
    while (pos < len) {
        const char *opt = (const char *)(pkt + pos);
        size_t opt_len = strnlen(opt, len - pos);
        if (opt_len >= len - pos) {
            return -1;
        }
        pos += opt_len + 1;
        if (pos >= len) {
            return -1;
        }
        const char *val = (const char *)(pkt + pos);
        size_t val_len = strnlen(val, len - pos);
        if (val_len >= len - pos) {
            return -1;
        }
        pos += val_len + 1;
        if (strcmp(opt, "blksize") == 0) {
            int got = atoi(val);
            if (got >= TFTP_MIN_BLKSIZE && got <= want) {
                return got;
            }
            return -1;
        }
    }
    return -1;
}

static void log_error_pkt(const uint8_t *pkt, size_t len)
{
    // The message is not guaranteed NUL-terminated on the wire, so bound
    // the print to the bytes actually received.
    int code = len >= 4 ? rd_u16(pkt + 2) : -1;
    size_t msg_len = len > 4 ? len - 4 : 0;
    ESP_LOGE(TAG, "server error %d: %.*s", code, (int)msg_len, len > 4 ? (const char *)(pkt + 4) : "");
}

esp_err_t net_tftp_upload(const config_tftp_t *cfg, const char *remote_path,
                          const uint8_t *data, size_t len)
{
    if (cfg == NULL || cfg->host[0] == '\0' || cfg->port <= 0 || cfg->port > TFTP_PORT_MAX ||
        remote_path == NULL || remote_path[0] == '\0' || (data == NULL && len > 0)) {
        return ESP_ERR_INVALID_ARG;
    }
    // TFTP servers root paths at their TFTP directory; a leading '/'
    // is rejected by several of them, so normalize to relative.
    while (*remote_path == '/') {
        remote_path++;
    }
    if (*remote_path == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    struct sockaddr_in server;
    if (resolve_v4(cfg->host, cfg->port, &server) != 0) {
        return ESP_FAIL;
    }

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        return ESP_FAIL;
    }
    struct timeval tv = { .tv_sec = TFTP_BLOCK_TIMEOUT_S, .tv_usec = 0 };
    if (setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0) {
        closesocket(sock);
        return ESP_FAIL;
    }

    // WRQ: filename + octet mode + blksize negotiation.
    uint8_t out[TFTP_MAX_PKT];
    size_t wrq_len = 0;
    out[0] = 0;
    out[1] = TFTP_WRQ;
    wrq_len = 2;
    size_t name_len = strlen(remote_path);
    size_t mode_len = strlen("octet");
    size_t opt_len = strlen("blksize");
    char want_str[8];
    snprintf(want_str, sizeof(want_str), "%d", TFTP_WANT_BLKSIZE);
    size_t want_len = strlen(want_str);
    if (2 + name_len + 1 + mode_len + 1 + opt_len + 1 + want_len + 1 > sizeof(out)) {
        closesocket(sock);
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(out + wrq_len, remote_path, name_len + 1);
    wrq_len += name_len + 1;
    memcpy(out + wrq_len, "octet", mode_len + 1);
    wrq_len += mode_len + 1;
    memcpy(out + wrq_len, "blksize", opt_len + 1);
    wrq_len += opt_len + 1;
    memcpy(out + wrq_len, want_str, want_len + 1);
    wrq_len += want_len + 1;

    struct sockaddr_in peer = server;
    socklen_t peer_len = sizeof(peer);
    bool have_peer = false;
    bool wrq_ok = false;
    uint8_t in[TFTP_MAX_PKT];
    int blksize = 512;
    esp_err_t err = ESP_FAIL;

    for (int attempt = 0; attempt < TFTP_MAX_RETRIES; attempt++) {
        if (send_to_peer(sock, out, wrq_len, &peer, peer_len) != ESP_OK) {
            break;
        }
        ssize_t r = recv_packet(sock, in, sizeof(in), &peer, &peer_len, &have_peer);
        if (r < 4) {
            continue; // timeout -- retransmit WRQ
        }
        uint16_t op = rd_u16(in);
        if (op == TFTP_OACK) {
            // OACK confirms the transfer; a missing blksize means the
            // option was denied and classic 512 applies (RFC 2347).
            int got = oack_blksize(in, (size_t)r, TFTP_WANT_BLKSIZE);
            blksize = got < 0 ? 512 : got;
            wrq_ok = true;
            break;
        }
        if (op == TFTP_ACK && rd_u16(in + 2) == 0) {
            blksize = 512; // no option support -- classic mode
            wrq_ok = true;
            break;
        }
        if (op == TFTP_ERROR) {
            log_error_pkt(in, (size_t)r);
            goto done;
        }
        // Anything else: keep waiting within this attempt's budget.
    }
    if (!wrq_ok) {
        ESP_LOGE(TAG, "no reply to WRQ %s from %s", remote_path, cfg->host);
        goto done;
    }
    ESP_LOGI(TAG, "uploading %s (%u bytes, blksize %d)", remote_path, (unsigned)len, blksize);

    // DATA blocks, lockstep. Block numbers wrap mod 65536 (ours never do).
    size_t offset = 0;
    uint16_t block = 1;
    bool eof_sent = false;
    while (!eof_sent) {
        size_t chunk = len - offset > (size_t)blksize ? (size_t)blksize : len - offset;
        out[0] = 0;
        out[1] = TFTP_DATA;
        wr_u16(out + 2, block);
        if (chunk > 0) {
            memcpy(out + 4, data + offset, chunk);
        }

        bool acked = false;
        for (int attempt = 0; attempt < TFTP_MAX_RETRIES; attempt++) {
            if (send_to_peer(sock, out, 4 + chunk, &peer, peer_len) != ESP_OK) {
                break;
            }
            ssize_t r = recv_packet(sock, in, sizeof(in), &peer, &peer_len, &have_peer);
            if (r < 4) {
                continue; // timeout -- retransmit DATA
            }
            uint16_t op = rd_u16(in);
            if (op == TFTP_ERROR) {
                log_error_pkt(in, (size_t)r);
                goto done;
            }
            if (op == TFTP_ACK && rd_u16(in + 2) == block) {
                acked = true;
                break;
            }
            // Wrong block / stray packet: retransmit within budget.
        }
        if (!acked) {
            ESP_LOGE(TAG, "block %u of %s not acknowledged", block, remote_path);
            goto done;
        }
        offset += chunk;
        eof_sent = chunk < (size_t)blksize;
        block++;
    }

    ESP_LOGI(TAG, "uploaded %s (%u bytes)", remote_path, (unsigned)len);
    err = ESP_OK;

done:
    closesocket(sock);
    return err;
}
