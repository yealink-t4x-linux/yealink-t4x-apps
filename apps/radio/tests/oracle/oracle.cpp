// SPDX-License-Identifier: AGPL-3.0-or-later
/* oracle: test vectors for dmr_fec.c from an independent implementation,
 * MMDVMHost (GPL-2.0-or-later, github.com/g4klx/MMDVMHost), which is not part
 * of this app: tests/oracle/make-vectors.sh builds this against a copy of it.
 *
 * Each line: a kind, its inputs, then the 33-byte burst it makes from zero, in hex.
 *   ST cc dtype HEX          slot type
 *   EMB cc pi lcss HEX       embedded signalling
 *   FLC dtype flco src dst HEX   full LC, BPTC(196,96) with RS(12,9)
 *   ELC flco src dst n HEX   embedded LC fragment n (1 to 4) */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "DMRFullLC.h"
#include "DMREMB.h"
#include "DMREmbeddedData.h"
#include "DMRLC.h"
#include "DMRSlotType.h"

static void hex(const unsigned char *b)
{
    for (int i = 0; i < 33; i++) printf("%02x", b[i]);
    printf("\n");
}

int main()
{
    srand(48);
    unsigned char f[33];
    for (int cc = 0; cc < 16; cc++)
        for (int dt = 0; dt < 16; dt++) {
            memset(f, 0, 33);
            CDMRSlotType st; st.setColorCode(cc); st.setDataType(dt); st.getData(f);
            printf("ST %d %d ", cc, dt); hex(f);
        }
    for (int cc = 0; cc < 16; cc++)
        for (int pi = 0; pi < 2; pi++)
            for (int lcss = 0; lcss < 4; lcss++) {
                memset(f, 0, 33);
                CDMREMB e; e.setColorCode(cc); e.setPI(pi); e.setLCSS(lcss); e.getData(f);
                printf("EMB %d %d %d ", cc, pi, lcss); hex(f);
            }
    for (int i = 0; i < 200; i++) {
        FLCO flco = (i & 1) ? FLCO::USER_USER : FLCO::GROUP;
        unsigned src = (unsigned)rand() & 0xFFFFFF, dst = (unsigned)rand() & 0xFFFFFF;
        if (i < 4) { src = 2345678; dst = i < 2 ? 2350 : 1234567; }
        CDMRLC lc(flco, src, dst);
        CDMRFullLC full;
        for (int dt = 1; dt <= 2; dt++) {
            memset(f, 0, 33);
            full.encode(lc, f, dt);
            printf("FLC %d %d %u %u ", dt, (int)flco, src, dst); hex(f);
        }
        CDMREmbeddedData emb;
        emb.setLC(lc);
        for (int n = 1; n <= 4; n++) {
            memset(f, 0, 33);
            emb.getData(f, n);
            printf("ELC %d %u %u %d ", (int)flco, src, dst, n); hex(f);
        }
    }
    return 0;
}
