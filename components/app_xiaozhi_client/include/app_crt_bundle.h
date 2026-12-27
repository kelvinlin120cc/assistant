#pragma once

#include <stddef.h>
#include <stdint.h>

/* IDF default CA bundle plus RapidSSL TLS RSA CA G1. */
extern const uint8_t app_crt_bundle_data[];
extern const size_t app_crt_bundle_size;
