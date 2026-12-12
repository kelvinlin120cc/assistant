/* Host-side unit test for app_xiaozhi_parse_ota.
 *
 * Pure logic only: no ESP-IDF, no network, no NVS. Compiled with the host
 * compiler against cJSON so the OTA contract mapping is verified before any
 * device time is spent. See README.md in this directory for how to run it.
 */
#include <stdio.h>
#include <string.h>

#include "app_xiaozhi_client.h"

static int g_checks;
static int g_failures;

#define CHECK(cond, fmt, ...)                                            \
    do {                                                                 \
        ++g_checks;                                                      \
        if (!(cond)) {                                                   \
            ++g_failures;                                                \
            printf("  FAIL %s:%d  " fmt "\n", __FILE__, __LINE__,        \
                   ##__VA_ARGS__);                                       \
        }                                                                \
    } while (0)

#define CHECK_STR_EQ(actual, expected)                                   \
    do {                                                                 \
        ++g_checks;                                                      \
        if (strcmp((actual), (expected)) != 0) {                         \
            ++g_failures;                                                \
            printf("  FAIL %s:%d  expected \"%s\", got \"%s\"\n",        \
                   __FILE__, __LINE__, (expected), (actual));            \
        }                                                                \
    } while (0)

/* Case 1: unbound device with a six-digit activation code and a websocket block.
 * This is the expected first-boot shape from api.tenclass.net. */
static void case_activation_with_websocket(void) {
    const char *json =
        "{"
        "\"activation\":{\"code\":\"482913\",\"message\":\"please bind\"},"
        "\"websocket\":{\"url\":\"wss://api.tenclass.net/xiaozhi/v1/\","
                       "\"token\":\"test-token-abcdef\"},"
        "\"firmware\":{\"version\":\"2.6.0\",\"url\":\"\"}"
        "}";
    app_xiaozhi_ota_t ota;
    char summary[256];
    esp_err_t err = app_xiaozhi_parse_ota(json, &ota, summary, sizeof(summary));

    printf("[case 1] activation + websocket\n");
    CHECK(err == ESP_OK, "parse should succeed");
    CHECK_STR_EQ(ota.activation_code, "482913");
    CHECK_STR_EQ(ota.websocket_url, "wss://api.tenclass.net/xiaozhi/v1/");
    CHECK_STR_EQ(ota.websocket_token, "test-token-abcdef");
    CHECK(ota.has_mqtt_object == false, "no mqtt object present");
    CHECK(ota.has_activation == true, "activation object present");
    /* The sanitized summary must never leak the real token value. */
    CHECK(strstr(summary, "test-token-abcdef") == NULL,
          "summary must not contain the raw token");
    CHECK(strstr(summary, "code=482913") != NULL, "summary carries the six-digit code");
}

/* Case 2: response carries an mqtt object. Per the contract an mqtt object,
 * even empty, means the transport path is MQTT rather than WebSocket. */
static void case_mqtt_takes_precedence(void) {
    const char *json =
        "{"
        "\"mqtt\":{\"endpoint\":\"mqtts://mqtt.tenclass.net:8883\"},"
        "\"websocket\":{\"url\":\"wss://should-be-ignored/\",\"token\":\"t\"}"
        "}";
    app_xiaozhi_ota_t ota;
    esp_err_t err = app_xiaozhi_parse_ota(json, &ota, NULL, 0);

    printf("[case 2] mqtt object present\n");
    CHECK(err == ESP_OK, "parse should succeed");
    CHECK(ota.has_mqtt_object == true, "mqtt object detected");
    CHECK(ota.activation_code[0] == '\0', "no activation code when already bound");
    CHECK(ota.has_activation == false, "no activation object");
    /* The websocket block is still captured; selecting MQTT is the caller's job. */
    CHECK_STR_EQ(ota.websocket_url, "wss://should-be-ignored/");
}

/* Case 3: already-bound device, websocket only, no activation block. */
static void case_already_bound(void) {
    const char *json =
        "{\"websocket\":{\"url\":\"wss://api.tenclass.net/xiaozhi/v1/\","
                       "\"token\":\"bound-token\"}}";
    app_xiaozhi_ota_t ota;
    esp_err_t err = app_xiaozhi_parse_ota(json, &ota, NULL, 0);

    printf("[case 3] already bound, websocket only\n");
    CHECK(err == ESP_OK, "parse should succeed");
    CHECK(ota.activation_code[0] == '\0', "no six-digit code when bound");
    CHECK(ota.has_mqtt_object == false, "no mqtt object");
    CHECK_STR_EQ(ota.websocket_token, "bound-token");
}

/* Case 4: malformed and adversarial inputs must degrade, not crash. */
static void case_malformed(void) {
    app_xiaozhi_ota_t ota;
    printf("[case 4] malformed and adversarial inputs\n");

    CHECK(app_xiaozhi_parse_ota(NULL, &ota, NULL, 0) == ESP_ERR_INVALID_ARG,
          "NULL json rejected");
    CHECK(app_xiaozhi_parse_ota("{}", NULL, NULL, 0) == ESP_ERR_INVALID_ARG,
          "NULL out_ota rejected");
    CHECK(app_xiaozhi_parse_ota("", &ota, NULL, 0) == ESP_FAIL,
          "empty body is not a JSON object");
    CHECK(app_xiaozhi_parse_ota("not json", &ota, NULL, 0) == ESP_FAIL,
          "non-JSON rejected");
    CHECK(app_xiaozhi_parse_ota("[1,2,3]", &ota, NULL, 0) == ESP_FAIL,
          "array root rejected (objects only)");

    /* Wrong types for every optional field: parse still succeeds, fields empty. */
    const char *wrong_types =
        "{\"activation\":\"nope\",\"websocket\":42,\"mqtt\":\"text\"}";
    CHECK(app_xiaozhi_parse_ota(wrong_types, &ota, NULL, 0) == ESP_OK,
          "wrongly-typed fields do not fail the parse");
    CHECK(ota.activation_code[0] == '\0', "code empty when activation is a string");
    CHECK(ota.websocket_url[0] == '\0', "url empty when websocket is a number");
    CHECK(ota.has_mqtt_object == false, "mqtt string is not an object");

    /* A five-digit or non-numeric code must not be accepted. */
    CHECK(app_xiaozhi_parse_ota("{\"activation\":{\"code\":\"48291\"}}", &ota, NULL, 0)
              == ESP_OK, "short code parses");
    CHECK(ota.activation_code[0] == '\0', "five-digit code rejected");

    CHECK(app_xiaozhi_parse_ota("{\"activation\":{\"code\":\"48a913\"}}", &ota, NULL, 0)
              == ESP_OK, "alphanumeric code parses");
    CHECK(ota.activation_code[0] == '\0', "non-digit code rejected");

    /* Empty strings are treated as absent rather than as values. */
    CHECK(app_xiaozhi_parse_ota(
              "{\"websocket\":{\"url\":\"\",\"token\":\"\"}}", &ota, NULL, 0) == ESP_OK,
          "empty strings parse");
    CHECK(ota.websocket_url[0] == '\0', "empty url treated as absent");
    CHECK(ota.websocket_token[0] == '\0', "empty token treated as absent");
}

/* Case 5: overlong fields must truncate safely inside their buffers. */
static void case_truncation(void) {
    printf("[case 5] overlong fields truncate without overflow\n");

    char big_url[1024];
    memset(big_url, 'u', sizeof(big_url) - 1);
    big_url[sizeof(big_url) - 1] = '\0';

    char json[1200];
    snprintf(json, sizeof(json), "{\"websocket\":{\"url\":\"%s\"}}", big_url);

    app_xiaozhi_ota_t ota;
    esp_err_t err = app_xiaozhi_parse_ota(json, &ota, NULL, 0);
    CHECK(err == ESP_OK, "overlong url parses");
    CHECK(strlen(ota.websocket_url) == sizeof(ota.websocket_url) - 1,
          "url truncated to buffer size minus NUL (got %u)",
          (unsigned)strlen(ota.websocket_url));

    /* v2 challenge is retained for a future activation-v2 step. */
    const char *with_challenge =
        "{\"activation\":{\"code\":\"111222\",\"challenge\":\"abc123\"}}";
    CHECK(app_xiaozhi_parse_ota(with_challenge, &ota, NULL, 0) == ESP_OK,
          "challenge parses");
    CHECK_STR_EQ(ota.challenge, "abc123");
    CHECK_STR_EQ(ota.activation_code, "111222");
}

int main(void) {
    printf("app_xiaozhi_parse_ota host tests\n");
    printf("================================\n");
    case_activation_with_websocket();
    case_mqtt_takes_precedence();
    case_already_bound();
    case_malformed();
    case_truncation();
    printf("================================\n");
    printf("checks=%d failures=%d -> %s\n", g_checks, g_failures,
           g_failures == 0 ? "PASS" : "FAIL");
    return g_failures == 0 ? 0 : 1;
}
