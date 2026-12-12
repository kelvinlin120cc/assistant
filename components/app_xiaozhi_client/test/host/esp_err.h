/* Minimal ESP-IDF type shim for host-side unit tests.
 *
 * Supplies only the handful of types the pure logic under test references, so
 * the same source can compile on the host without pulling in the full IDF.
 * Never include this in firmware builds; the device build resolves the real
 * headers through the component system.
 */
#pragma once

#include <stddef.h>
#include <stdint.h>

typedef int esp_err_t;

#ifndef ESP_OK
#define ESP_OK 0
#endif
#ifndef ESP_FAIL
#define ESP_FAIL -1
#endif
#ifndef ESP_ERR_INVALID_ARG
#define ESP_ERR_INVALID_ARG 0x102
#endif
