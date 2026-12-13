// SPDX-License-Identifier: Apache-2.0
//
// Encrypted UDP audio channel.
//
// Control stays on MQTT; audio does not. After the MCP handshake the device
// sends a v3 hello and the server answers with the UDP endpoint, an AES-128-CTR
// key and a 16-byte nonce. Every datagram is a 16-byte cleartext header
// followed by the encrypted Opus frame:
//
//   offset  size  content
//   0       2     nonce[0..1] from the server hello
//   2       2     payload length, big endian
//   4       4     nonce[4..7] from the server hello
//   8       4     timestamp, big endian
//   12      4     sequence, big endian, starts at 1
//   16      n     AES-128-CTR(opus frame), header bytes as the counter block
//
// Layout verified against 78/xiaozhi-esp32 v2.6.0 MqttProtocol::SendAudio().
// AES-CTR is symmetric, so one key schedule encrypts and decrypts. The cipher
// goes through PSA because IDF 6.2 no longer ships mbedtls/aes.h; the reference
// implementation uses PSA for the same reason.

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "lwip/inet.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "psa/crypto.h"

#include "xiaozhi_internal.h"

static const char *TAG = "xiaozhi_udp";

#define UDP_HEADER_SIZE 16
/** Opus payload capacity of one datagram. A 60 ms packet holds three frames of
 *  at most 1275 bytes each, so a single-frame limit would truncate it. */
#define UDP_OPUS_MAX (3 * 1275)
#define UDP_PACKET_MAX (UDP_HEADER_SIZE + UDP_OPUS_MAX)
/** Receive task stack; it decrypts one datagram at a time. */
#define UDP_RX_STACK 4096

typedef struct {
    volatile bool open;
    int sock;
    struct sockaddr_in peer;
    psa_key_id_t key_id;
    uint8_t nonce[UDP_HEADER_SIZE];
    uint32_t sample_rate;
    uint32_t local_sequence;
    uint32_t timestamp;
} udp_state_t;

static udp_state_t s_udp = {.sock = -1, .key_id = PSA_KEY_ID_NULL};

/** Run AES-128-CTR over one frame. @p header is the 16-byte counter block. */
static size_t aes_ctr(psa_key_id_t key_id, bool encrypt, const uint8_t *header,
                      const uint8_t *input, size_t len, uint8_t *output,
                      size_t capacity) {
    psa_cipher_operation_t op = PSA_CIPHER_OPERATION_INIT;
    psa_status_t status = encrypt
                              ? psa_cipher_encrypt_setup(&op, key_id, PSA_ALG_CTR)
                              : psa_cipher_decrypt_setup(&op, key_id, PSA_ALG_CTR);
    size_t out_len = 0;
    if (status == PSA_SUCCESS) {
        status = psa_cipher_set_iv(&op, header, UDP_HEADER_SIZE);
    }
    if (status == PSA_SUCCESS) {
        status = psa_cipher_update(&op, input, len, output, capacity, &out_len);
    }
    psa_cipher_abort(&op);
    if (status != PSA_SUCCESS) {
        ESP_LOGE(TAG, "aes-ctr failed: %ld", (long)status);
        return 0;
    }
    return out_len;
}

static void rx_task(void *arg) {
    (void)arg;
    static uint8_t packet[UDP_PACKET_MAX];
    static uint8_t plain[UDP_PACKET_MAX];
    uint32_t datagrams = 0;

    while (s_udp.open) {
        const int n = recv(s_udp.sock, packet, sizeof(packet), 0);
        if (n > 0) {
            /* Diagnostics: proves whether the server is sending audio at all,
             * which "no sound" alone cannot distinguish from a decode fault. */
            if (datagrams < 3 || (datagrams % 500) == 0) {
                ESP_LOGI(TAG, "rx datagram %u: %d bytes type=0x%02x", (unsigned)datagrams, n,
                         (unsigned)(n > 0 ? packet[0] : 0));
            }
            ++datagrams;
        }
        if (n <= UDP_HEADER_SIZE) {
            if (n < 0) {
                /* recv() returns once the socket is shut down; the loop
                 * condition ends the task, this pause just avoids a spin. */
                vTaskDelay(pdMS_TO_TICKS(20));
            }
            continue;
        }
        const size_t payload = (size_t)(n - UDP_HEADER_SIZE);
        const size_t got = aes_ctr(s_udp.key_id, false, packet, packet + UDP_HEADER_SIZE,
                                   payload, plain, sizeof(plain));
        if (got == 0) {
            ESP_LOGW(TAG, "dropping undecodable datagram");
            continue;
        }
        xiaozhi_emit(APP_XZ_EVT_WS_AUDIO, (const char *)plain, got);
    }
    vTaskDelete(NULL);
}

esp_err_t xiaozhi_udp_open(const char *host, int port, const uint8_t *key,
                           const uint8_t *nonce, uint32_t sample_rate) {
    if (host == NULL || key == NULL || nonce == NULL || port <= 0) {
        return ESP_ERR_INVALID_ARG;
    }
    xiaozhi_udp_close();

    if (psa_crypto_init() != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_crypto_init failed");
        return ESP_FAIL;
    }

    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT | PSA_KEY_USAGE_DECRYPT);
    psa_set_key_algorithm(&attributes, PSA_ALG_CTR);
    psa_set_key_type(&attributes, PSA_KEY_TYPE_AES);
    psa_set_key_bits(&attributes, 128);
    psa_key_id_t key_id = PSA_KEY_ID_NULL;
    const psa_status_t imported =
        psa_import_key(&attributes, key, 16, &key_id);
    psa_reset_key_attributes(&attributes);
    if (imported != PSA_SUCCESS) {
        ESP_LOGE(TAG, "aes key import failed: %ld", (long)imported);
        return ESP_FAIL;
    }

    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    struct addrinfo *res = NULL;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || res == NULL) {
        ESP_LOGE(TAG, "cannot resolve %s", host);
        psa_destroy_key(key_id);
        return ESP_FAIL;
    }
    struct sockaddr_in peer;
    memcpy(&peer, res->ai_addr, sizeof(peer));
    peer.sin_port = htons((uint16_t)port);
    freeaddrinfo(res);

    const int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        ESP_LOGE(TAG, "socket() failed");
        psa_destroy_key(key_id);
        return ESP_FAIL;
    }

    memset(&s_udp, 0, sizeof(s_udp));
    s_udp.sock = sock;
    s_udp.peer = peer;
    s_udp.key_id = key_id;
    memcpy(s_udp.nonce, nonce, sizeof(s_udp.nonce));
    s_udp.sample_rate = sample_rate != 0 ? sample_rate : 16000;
    s_udp.local_sequence = 0;
    s_udp.timestamp = 0;
    s_udp.open = true;

    if (xTaskCreate(rx_task, "xz_udp_rx", UDP_RX_STACK, NULL, 5, NULL) != pdPASS) {
        ESP_LOGE(TAG, "rx task creation failed");
        s_udp.open = false;
        close(sock);
        psa_destroy_key(key_id);
        memset(&s_udp, 0, sizeof(s_udp));
        s_udp.sock = -1;
        s_udp.key_id = PSA_KEY_ID_NULL;
        return ESP_ERR_NO_MEM;
    }
    ESP_LOGI(TAG, "udp channel open: %s:%d sample_rate=%u", host, port,
             (unsigned)s_udp.sample_rate);
    return ESP_OK;
}

int xiaozhi_udp_send_audio(const uint8_t *opus, size_t len) {
    if (!s_udp.open || opus == NULL || len == 0 || len > UDP_OPUS_MAX) {
        return -1;
    }
    static uint8_t packet[UDP_PACKET_MAX];
    memcpy(packet, s_udp.nonce, UDP_HEADER_SIZE);
    const uint16_t len_be = htons((uint16_t)len);
    memcpy(packet + 2, &len_be, sizeof(len_be));

    /* Advance the timestamp by one frame so the server can order the stream. */
    s_udp.timestamp += (uint32_t)((uint64_t)s_udp.sample_rate *
                                  APP_XIAOZHI_FRAME_DURATION / 1000);
    const uint32_t ts_be = htonl(s_udp.timestamp);
    memcpy(packet + 8, &ts_be, sizeof(ts_be));
    const uint32_t seq_be = htonl(++s_udp.local_sequence);
    memcpy(packet + 12, &seq_be, sizeof(seq_be));

    const size_t got = aes_ctr(s_udp.key_id, true, packet, opus, len,
                               packet + UDP_HEADER_SIZE,
                               UDP_PACKET_MAX - UDP_HEADER_SIZE);
    if (got != len) {
        return -1;
    }

    const int sent = sendto(s_udp.sock, packet, UDP_HEADER_SIZE + len, 0,
                            (const struct sockaddr *)&s_udp.peer, sizeof(s_udp.peer));
    if (sent < 0) {
        ESP_LOGW(TAG, "sendto failed");
        return -1;
    }
    return (int)len;
}

bool xiaozhi_udp_is_open(void) {
    return s_udp.open;
}

uint32_t xiaozhi_udp_sample_rate(void) {
    return s_udp.sample_rate;
}

void xiaozhi_udp_close(void) {
    if (!s_udp.open && s_udp.sock <= 0) {
        return;
    }
    s_udp.open = false;
    if (s_udp.sock > 0) {
        shutdown(s_udp.sock, SHUT_RDWR);
        close(s_udp.sock);
        s_udp.sock = -1;
    }
    if (s_udp.key_id != PSA_KEY_ID_NULL) {
        psa_destroy_key(s_udp.key_id);
        s_udp.key_id = PSA_KEY_ID_NULL;
    }
    /* The receive task exits on its own once open clears. */
    memset(s_udp.nonce, 0, sizeof(s_udp.nonce));
    s_udp.local_sequence = 0;
    s_udp.timestamp = 0;
    s_udp.sample_rate = 0;
}
