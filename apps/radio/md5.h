// SPDX-License-Identifier: AGPL-3.0-or-later
/* md5: the digest of n bytes, for EchoLink's logins (echolink.c). */
#ifndef RADIO_MD5_H
#define RADIO_MD5_H
#include <stddef.h>
#include <stdint.h>
void md5(const void *data, size_t n, uint8_t out[16]);
#endif
