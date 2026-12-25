/* Minimal ESP-IDF type shim for host-side unit tests.
 * Never include this in firmware builds; the device build resolves the real
 * headers through the component system.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;

#define ESP_OK 0
#define ESP_ERR_INVALID_ARG 0x102
#define ESP_ERR_INVALID_SIZE 0x107
#define ESP_ERR_NOT_FOUND 0x105
