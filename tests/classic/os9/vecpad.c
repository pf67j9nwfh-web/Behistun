/* A Mac OS 9 program: AltiVec beside other programs (run two of them, with CLASSIC_G4=1), and the keys that arrive
 * (PPCX_PADKEYS). On Mac OS X with Xcode: python mkos9.py vecpad.c "Vec Pad A" Vcpd -faltivec -DAT=0 ("Vec Pad B" with
 * -DAT=180)     Escape quits. "wrong" must stay 0. "registers lost" with mask 777 is Mac OS 9's own: its Classic file
 * saves v20-v31 when programs take turns, but 4 bytes apart instead of 16, so only v23, v27 and v31 survive, on a real
 * G4 as well. */
#include "os9.h"
IMPORTS(X("InterfaceLib", "InitGraf") X("InterfaceLib", "InitFonts") X("InterfaceLib", "InitWindows") X("InterfaceLib",
    "NewCWindow") X("InterfaceLib", "SetPort") X("InterfaceLib", "MoveTo") X("InterfaceLib", "DrawString")
        X("InterfaceLib", "EraseRect") X("InterfaceLib", "WaitNextEvent") X("InterfaceLib", "GetKeys")
            X("InterfaceLib", "ExitToShell") X("InterfaceLib", "Gestalt") X("InterfaceLib", "InitCursor")
                X("InterfaceLib", "TickCount") X("InterfaceLib", "BeginUpdate") X("InterfaceLib", "EndUpdate"))
typedef unsigned long u32;
#define C(n, r, ...) ((r (*)())F(n))(__VA_ARGS__)
static unsigned char qd[256], line[256];
static int ln, codes[16], nc;
static u32 pat[12][4] __attribute__((aligned(16))), got[12][4] __attribute__((aligned(16))),
    w[4] __attribute__((aligned(16))), one[4] __attribute__((aligned(16)));

static void s(const char *t) {
    while (*t) line[++ln] = *t++;
}

static void d(u32 v) {
    char b[12];
    int i = 11;
    b[11] = 0;
    do b[--i] = '0' + v % 10;
    while (v /= 10);
    s(b + i);
}

static void x4(u32 v) {
    int i;
    for (i = 28; i >= 0; i -= 4) line[++ln] = "0123456789abcdef"[v >> i & 15];
}

static void show(int y) {
    short r[4];
    r[0] = y - 14;
    r[1] = 0;
    r[2] = y + 5;
    r[3] = 420;
    line[0] = ln;
    C(7, void, r);
    C(5, void, 10, y);
    C(6, void, line);
    ln = 0;
}

#define V(op) op(20) op(21) op(22) op(23) op(24) op(25) op(26) op(27) op(28) op(29) op(30) op(31)
#define LD(n) "lvx v" #n ",0,%0\n addi %0,%0,16\n"
#define ST(n) "stvx v" #n ",0,%0\n addi %0,%0,16\n"

int main(void) {
    short r[4] = {60 + AT, 700, 210 + AT, 1120}, ev[8];
    u32 km[4], seed, tick = 0, turns = 0, bad = 0, sums = 0, wrong = 0, f = 0, lost = 0, vs = 0, vsa = 0, first[4];
    void *win;
    int i, j, g;
    C(0, void, qd + 202);
    C(1, void);
    C(2, void);
    C(12, void);
    win = C(3, void *, 0, r, "\007Vec Pad", 1, 0, -1L, 1, 0L);
    C(4, void, win);
    g = C(11, short, 'ppcf', &f);
    seed = C(13, u32);
    f = !g && f >> 4 & 1;
    for (;;) {
        if (f) {
            u32 *p = &pat[0][0], x = seed + turns * 77777;
            for (i = 0; i < 48; i++) p[i] = x = x * 1664525 + 1013904223;
            {
                u32 all = 0xffffffff;
                asm volatile("mtspr 256,%0" : : "r"(all));
            }
            asm volatile(V(LD) : "+b"(p) : : "memory");
        }
        /* the other programs have their turn here */
        ev[0] = 0;
        C(8, char, 0xffff, ev, 1L, 0L);
        if (f) {
            u32 *p = &got[0][0], *q;
            asm volatile(V(ST) : "+b"(p) : : "memory");
            p = &pat[0][0];
            q = &got[0][0];
            asm volatile("mfspr %0,256" : "=r"(vsa));
            if (vsa != 0xffffffff) vs++;
            for (i = j = 0; i < 48; i++)
                if (p[i] != q[i]) {
                    if (!j) lost = 0;
                    if (!j++)
                        for (g = 0; g < 4; g++) first[g] = q[(i & ~3) + g];
                    lost |= 1 << i / 4;
                }
            bad += j != 0;
            /* and interrupts come here */
            for (i = 0; i < 4; i++) {
                w[i] = i;
                one[i] = i + turns;
            }
            p = w;
            q = one;
            asm volatile(
                "lvx v1,0,%0\n lvx v2,0,%1\n mtctr %2\n 1: vadduwm v1,v1,v2\n vxor v3,v1,v1\n vadduwm v1,v1,v3\n bdnz 1b\n stvx v1,0,%0"
                :
                : "b"(p), "b"(q), "r"(300000)
                : "ctr", "memory");
            for (i = j = 0; i < 4; i++) j += w[i] != i + 300000 * (i + turns);
            wrong += j != 0;
            sums++;
        }
        turns++;
        if (ev[0] == 6) {
            C(14, void, win);
            C(15, void, win);
            tick = 0;
        }
        if (ev[0] == 3) {
            i = ((u32)(unsigned short)ev[2] >> 8) & 255;
            if (nc == 16) {
                for (j = 0; j < 15; j++) codes[j] = codes[j + 1];
                nc--;
            }
            codes[nc++] = i;
            if (i == 53) C(10, void);
        }
        if (C(13, u32) - tick > 20) {
            tick = C(13, u32);
            s(f ? "AltiVec: yes" : "AltiVec: no");
            show(20);
            s("turns ");
            d(turns);
            s(", registers lost ");
            d(bad);
            show(40);
            s("sums ");
            d(sums);
            s(", wrong ");
            d(wrong);
            show(60);
            C(9, void, km);
            s("held:");
            for (i = 0; i < 128; i++)
                if (((unsigned char *)km)[i >> 3] >> (i & 7) & 1) {
                    s(" ");
                    d(i);
                }
            show(80);
            s("typed:");
            for (i = 0; i < nc; i++) {
                s(" ");
                d(codes[i]);
            }
            show(100);
            s("lost: mask ");
            x4(lost);
            s(" value ");
            for (i = 0; i < 4; i++) {
                x4(first[i]);
                s(" ");
            }
            show(120);
            s("VRSAVE ");
            x4(vsa);
            s(", changed ");
            d(vs);
            show(140);
        }
    }
}
