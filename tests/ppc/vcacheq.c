/* vcacheq: AltiVec float operations in a row that reuse each other's results and operands, with a register
   overwritten in between by a permute, a load, a splat and a compare (the JIT's host-order cache of vector float
   values must forget it), a loop of them, and vd = va / vb / vc forms. Prints each result's words in hex.
   gcc -arch ppc -O1 -maltivec -o vcacheq vcacheq.c */
#include <stdio.h>
#include <string.h>
typedef float v4f __attribute__((vector_size(16)));
static float in[4][4] __attribute__((aligned(16))) = {
    {1.5f, -2.25f, 3.0f, 0.125f}, {0.5f, 4.0f, -1.0f, 2.0f}, {10.0f, 3.0f, -2.0f, 7.0f}, {-3.0f, 1.0f, 2.0f, -1.0f}};
static float out[16][4] __attribute__((aligned(16)));

static void pr(const char *n, const float *f) {
    const unsigned *u = (const unsigned *)f;
    printf("%-10s %08x %08x %08x %08x\n", n, u[0], u[1], u[2], u[3]);
}

int main(void) {
    int i;
    /* a straight run: results reused, v3 overwritten by a permute, a load and a splat between float uses */
    __asm__ volatile("lvx v1,0,%0\n\t"
                     "lvx v2,0,%1\n\t"
                     "lvx v3,0,%2\n\t"
                     "lvx v4,0,%3\n\t"
                     "vmaddfp v5,v1,v2,v3\n\t" /* v5 = v1*v2+v3 */
                     "vmaddfp v6,v5,v5,v1\n\t" /* reuse v5 */
                     "vnmsubfp v5,v6,v2,v5\n\t" /* vd = vb's source */
                     "stvx v5,0,%4\n\t"
                     "vperm v3,v1,v2,v4\n\t" /* v3 overwritten (not float) */
                     "vaddfp v7,v3,v5\n\t" /* must read the new v3 */
                     "stvx v7,%5,%4\n\t"
                     "lvx v1,0,%3\n\t" /* v1 overwritten by a load */
                     "vsubfp v8,v1,v6\n\t"
                     "stvx v8,%6,%4\n\t"
                     "vspltw v6,v2,2\n\t" /* v6 overwritten by a splat */
                     "vmaddfp v9,v6,v6,v6\n\t"
                     "stvx v9,%7,%4\n\t"
                     "vcmpgtfp v9,v5,v2\n\t" /* v9 a mask now */
                     "vand v10,v9,v5\n\t"
                     "vmaxfp v11,v10,v8\n\t"
                     "stvx v11,%8,%4\n\t"
                     "vrfim v12,v7\n\t"
                     "vcfux v13,v9,3\n\t"
                     "vmaddfp v12,v12,v13,v12\n\t"
                     "stvx v12,%9,%4\n\t"
                     "stvx v13,%10,%4\n\t" ::"b"(in[0]),
        "b"(in[1]), "b"(in[2]), "b"(in[3]), "b"(out[0]), "b"(16), "b"(32), "b"(48), "b"(64), "b"(80), "b"(96)
        : "v1", "v2", "v3", "v4", "v5", "v6", "v7", "v8", "v9", "v10", "v11", "v12", "v13", "memory");
    /* a loop: an accumulator kept across iterations, an integer instruction in between */
    __asm__ volatile("lvx v1,0,%0\n\t"
                     "lvx v2,0,%1\n\t"
                     "vxor v3,v3,v3\n\t"
                     "li r11,3\n\t"
                     "mtctr r11\n"
                     "1:\n\t"
                     "vmaddfp v3,v1,v2,v3\n\t"
                     "addi r11,r11,1\n\t"
                     "vnmsubfp v1,v3,v2,v1\n\t"
                     "vaddfp v2,v2,v1\n\t"
                     "bdnz 1b\n\t"
                     "stvx v3,0,%2\n\t"
                     "stvx v1,%3,%2\n\t"
                     "stvx v2,%4,%2\n\t" ::"b"(in[2]),
        "b"(in[3]), "b"(out[8]), "b"(16), "b"(32)
        : "v1", "v2", "v3", "r11", "ctr", "memory");
    for (i = 0; i < 11; i++) {
        char n[16];
        snprintf(n, sizeof n, "out[%d]", i < 7 ? i : i + 1);
        pr(n, out[i < 7 ? i : i + 1]);
    }
    return 0;
}
