// SPDX-License-Identifier: AGPL-3.0-or-later
/* ysf-oracle: test vectors for ysf.c from an independent implementation,
 * MMDVM_CM's YSF2DMR (GPL-2.0-or-later, github.com/nostar/MMDVM_CM, after
 * MMDVMHost), which is not part of this app: tests/oracle/make-ysf-vectors.sh
 * builds this against a copy of it.
 *
 * Each line: a kind, its inputs, then what it makes, in hex.
 *   G d12 GOLAY23 GOLAY24                  the Golay codes of 12 bits
 *   F fi cs cm bn bt fn ft dev mr voip dt sql sq FICH25    the coded FICH
 *   C CSD1 CSD2 PAYLOAD90                  a header's callsigns
 *   D DCH PAYLOAD90                        V/D mode 2's DCH
 *   V a b c DMR9 VCH13                     AMBE+2's 49 bits as a DMR frame, and as
 *                                          the YSF voice channel made from that frame */
#include <cstdio>
#include <cstdlib>
#include <cstring>
#define private public
#include "ModeConv.h"
#undef private
#include "Golay24128.h"
#include "YSFDefines.h"
#include "YSFFICH.h"
#include "YSFPayload.h"

static void hex(const unsigned char *b, int n)
{
    printf(" ");
    for (int i = 0; i < n; i++) printf("%02x", b[i]);
}

int main()
{
    srand(48);
    for (unsigned d = 0; d < 4096; d += (d < 16 ? 1 : 37))
        printf("G %u %06x %06x\n", d, CGolay24128::encode23127(d) >> 1, CGolay24128::encode24128(d));

    for (int i = 0; i < 300; i++) {
        unsigned char f[YSF_FRAME_LENGTH_BYTES];
        memset(f, 0, sizeof f);
        int fi = i % 4, cs = rand() % 4, cm = rand() % 4, bn = rand() % 4, bt = rand() % 4, fn = rand() % 8, ft = rand() % 8;
        int dev = rand() % 2, mr = rand() % 8, voip = rand() % 2, dt = rand() % 4, sql = rand() % 2, sq = rand() % 128;
        if (i < 4) { cs = 2; cm = 0; bn = bt = 0; fn = i; ft = 6; dev = 0; mr = 0; voip = 1; dt = 2; sql = 0; sq = 0; }
        CYSFFICH fich;
        fich.setFI(fi); fich.setCS(cs); fich.setCM(cm); fich.setBN(bn); fich.setBT(bt); fich.setFN(fn); fich.setFT(ft);
        fich.setDev(dev); fich.setMR(mr); fich.setVoIP(voip); fich.setDT(dt); fich.setSQL(sql); fich.setSQ(sq);
        fich.encode(f);
        printf("F %d %d %d %d %d %d %d %d %d %d %d %d %d", fi, cs, cm, bn, bt, fn, ft, dev, mr, voip, dt, sql, sq);
        hex(f + YSF_SYNC_LENGTH_BYTES, YSF_FICH_LENGTH_BYTES);
        printf("\n");
    }

    for (int i = 0; i < 100; i++) {
        unsigned char f[YSF_FRAME_LENGTH_BYTES], csd1[20], csd2[20];
        memset(f, 0, sizeof f);
        for (int k = 0; k < 20; k++) { csd1[k] = (unsigned char)rand(); csd2[k] = (unsigned char)rand(); }
        if (i == 0) { memcpy(csd1, "ALL       N0CALL    ", 20); memset(csd2, ' ', 20); }
        CYSFPayload p;
        p.writeHeader(f, csd1, csd2);
        printf("C");
        hex(csd1, 20); hex(csd2, 20); hex(f + 30, 90);
        printf("\n");
    }

    for (int i = 0; i < 100; i++) {
        unsigned char f[YSF_FRAME_LENGTH_BYTES], dch[10];
        memset(f, 0, sizeof f);
        for (int k = 0; k < 10; k++) dch[k] = (unsigned char)rand();
        if (i == 0) memcpy(dch, "N0CALL    ", 10);
        CYSFPayload p;
        p.writeVDMode2Data(f, dch);
        printf("D");
        hex(dch, 10); hex(f + 30, 90);
        printf("\n");
    }

    for (int i = 0; i < 300; i++) {
        unsigned a = (unsigned)rand() & 0xFFF, b = (unsigned)rand() & 0xFFF, c = (unsigned)rand() & 0x1FFFFFF;
        if (i == 0) a = b = c = 0;
        CModeConv m;
        m.putAMBE2DMR(a, b, c);
        unsigned char tag, dmr[9];
        m.m_DMR.getData(&tag, 1U);
        m.m_DMR.getData(dmr, 9U);
        /* the DMR frame as the first of a burst's three, through YSF2DMR's DMR to YSF */
        unsigned char burst[33];
        memset(burst, 0, sizeof burst);
        memcpy(burst, dmr, 9);
        m.putDMR(burst);
        unsigned char vch[13];
        m.m_YSF.getData(&tag, 1U);
        m.m_YSF.getData(vch, 13U);
        printf("V %u %u %u", a, b, c);
        hex(dmr, 9); hex(vch, 13);
        printf("\n");
    }
    return 0;
}
