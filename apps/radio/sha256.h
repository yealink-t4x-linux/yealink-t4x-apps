// SPDX-License-Identifier: AGPL-3.0-or-later
/* sha256: the digest of n bytes. */
#ifndef RADIO_SHA256_H
#define RADIO_SHA256_H
#include <stddef.h>
#include <stdint.h>
void sha256(const void *data, size_t n, uint8_t out[32]);
#endif
