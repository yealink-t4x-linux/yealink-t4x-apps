// SPDX-License-Identifier: AGPL-3.0-or-later
/* dstar-oracle: D-STAR header CRCs for dstar.c from an independent
 * implementation, MMDVMHost's CCRC::addCCITT161 (GPL-2.0-or-later), which is
 * not part of this app: tests/oracle/make-dstar-vectors.sh builds this
 * against a copy of it.
 *   H HEADER41      a header, its CRC added by MMDVMHost */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "CRC.h"
#include "Utils.h"

/* CRC.cpp's five-bit CRC wants this; the header CRC does not use it */
void CUtils::bitsToByteBE(const bool* bits, unsigned char& byte)
{
    byte = 0;
    for (int i = 0; i < 8; i++) byte = (unsigned char)(byte << 1 | (bits[i] ? 1 : 0));
}

int main()
{
    srand(48);
    for (int i = 0; i < 200; i++) {
        unsigned char h[41];
        for (int k = 0; k < 39; k++) h[k] = (unsigned char)(i < 2 ? ' ' : rand());
        if (i == 0) { memcpy(h, "\0\0\0XLX123 CN0CALL DCQCQCQ  N0CALL  T48 ", 39); }
        CCRC::addCCITT161(h, 41);
        printf("H ");
        for (int k = 0; k < 41; k++) printf("%02x", h[k]);
        printf("\n");
    }
    return 0;
}
