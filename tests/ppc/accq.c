/* accq: Accelerate (vDSP, vForce, vImage, BLAS, LAPACK) - AltiVec paths in 10.6's PowerPC slices */
#include <Accelerate/Accelerate.h>
#include <stdio.h>
#include <math.h>
#include <string.h>

static double sum(const float *v, int n) {
    double s = 0;
    int i;
    for (i = 0; i < n; i++) s += v[i] * (1 + (i % 7));
    return s;
}

#define P(name, val) printf("%-22s %.4f\n", name, (double)(val))

int main(void) {
    enum { N = 1024 };

    static float a[N], b[N], c[N], re[N], im[N];
    int i;
    for (i = 0; i < N; i++) {
        a[i] = sinf(i * 0.01f) + 0.5f;
        b[i] = cosf(i * 0.003f) * 2.0f;
    }

    /* vDSP basics */
    {
        float d;
        vDSP_dotpr(a, 1, b, 1, &d, N);
        P("vDSP_dotpr", d);
    }
    vDSP_vadd(a, 1, b, 1, c, 1, N);
    P("vDSP_vadd", sum(c, N));
    vDSP_vmul(a, 1, b, 1, c, 1, N);
    P("vDSP_vmul", sum(c, N));
    {
        float s = 3.5f;
        vDSP_vsmul(a, 1, &s, c, 1, N);
        P("vDSP_vsmul", sum(c, N));
    }
    {
        float m;
        vDSP_maxv(b, 1, &m, N);
        P("vDSP_maxv", m);
        vDSP_minv(b, 1, &m, N);
        P("vDSP_minv", m);
    }
    {
        float m;
        vDSP_meanv(a, 1, &m, N);
        P("vDSP_meanv", m);
        vDSP_svesq(a, 1, &m, N);
        P("vDSP_svesq", m);
    }
    {
        float k[16];
        for (i = 0; i < 16; i++) k[i] = 1.0f / (i + 1);
        vDSP_conv(a, 1, k, 1, c, 1, N - 16, 16);
        P("vDSP_conv", sum(c, N - 16));
    }

    /* FFT */
    {
        FFTSetup s = vDSP_create_fftsetup(10, kFFTRadix2);
        DSPSplitComplex z = {re, im};
        for (i = 0; i < N; i++) {
            re[i] = a[i];
            im[i] = 0;
        }
        vDSP_fft_zip(s, &z, 1, 10, kFFTDirection_Forward);
        P("fft re0", re[0]);
        P("fft |X5|", sqrt(re[5] * re[5] + im[5] * im[5]));
        P("fft re sum", sum(re, N));
        vDSP_fft_zip(s, &z, 1, 10, kFFTDirection_Inverse);
        P("ifft re1/N", re[1] / N);
        vDSP_destroy_fftsetup(s);
    }

    /* vForce */
    {
        int n = N;
        vDSP_vabs(a, 1, re, 1, N);
        vvsqrtf(c, re, &n);
        P("vvsqrtf", sum(c, N));
        vvexpf(c, a, &n);
        P("vvexpf", sum(c, N));
        vvlogf(c, b + 0, &n);
        for (i = 0; i < N; i++)
            if (isnan(c[i])) c[i] = 0;
        P("vvlogf", sum(c, N));
        vvsinf(c, b, &n);
        P("vvsinf", sum(c, N));
    }

    /* BLAS / LAPACK */
    {
        float A[16] = {4, 1, 2, 0, 1, 5, 1, 1, 2, 1, 6, 2, 0, 1, 2, 7}, B[16], C[16], x[4] = {1, 2, 3, 4};
        __CLPK_integer n = 4, nrhs = 1, lda = 4, ldb = 4, ipiv[4], info;
        memcpy(B, A, sizeof A);
        cblas_sgemm(CblasRowMajor, CblasNoTrans, CblasNoTrans, 4, 4, 4, 1.0f, A, 4, B, 4, 0.0f, C, 4);
        P("sgemm", sum(C, 16));
        P("sdot", cblas_sdot(N, a, 1, b, 1));
        P("snrm2", cblas_snrm2(N, a, 1));
        P("isamax", (float)cblas_isamax(N, b, 1));
        sgesv_(&n, &nrhs, B, &lda, ipiv, x, &ldb, &info);
        printf("%-22s %d %.5f %.5f %.5f %.5f\n", "sgesv", (int)info, x[0], x[1], x[2], x[3]);
    }

    /* vImage */
    {
        enum { W = 64, H = 48 };

        static unsigned char src[W * H * 4], dst[W * H * 4], p8[W * H], d8[W * H];
        unsigned long s = 0;
        vImage_Buffer bs = {src, H, W, W * 4}, bd = {dst, H, W, W * 4}, s8 = {p8, H, W, W}, o8 = {d8, H, W, W};
        vImage_Error e;
        Pixel_8888 bg = {0, 0, 0, 0};
        for (i = 0; i < W * H * 4; i++) src[i] = (unsigned char)((i * 37) ^ (i >> 5));
        for (i = 0; i < W * H; i++) p8[i] = (unsigned char)(i * 13 + (i >> 4));
        e = vImageBoxConvolve_ARGB8888(&bs, &bd, NULL, 0, 0, 5, 5, bg, kvImageEdgeExtend);
        for (i = 0; i < W * H * 4; i++) s += dst[i] * (unsigned long)(1 + i % 5);
        printf("%-22s %ld %lu\n", "vImageBoxConvolve", (long)e, s);
        {
            int16_t k[9] = {1, 2, 1, 2, 4, 2, 1, 2, 1};
            s = 0;
            e = vImageConvolve_Planar8(&s8, &o8, NULL, 0, 0, k, 3, 3, 16, 0, kvImageEdgeExtend);
            for (i = 0; i < W * H; i++) s += d8[i] * (unsigned long)(1 + i % 3);
            printf("%-22s %ld %lu\n", "vImageConvolve_P8", (long)e, s);
        }
        {
            vImage_Buffer sm = {d8, H / 2, W / 2, W / 2};
            s = 0;
            e = vImageScale_Planar8(&s8, &sm, NULL, kvImageNoFlags);
            for (i = 0; i < (W / 2) * (H / 2); i++) s += d8[i] * (unsigned long)(1 + i % 3);
            printf("%-22s %ld %lu\n", "vImageScale_P8", (long)e, s);
        }
        {
            vImagePixelCount hist[256];
            unsigned long hs = 0;
            e = vImageHistogramCalculation_Planar8(&s8, hist, 0);
            for (i = 0; i < 256; i++) hs += hist[i] * (unsigned long)i;
            printf("%-22s %ld %lu\n", "vImageHistogram", (long)e, hs);
        }
        {
            uint8_t perm[4] = {3, 2, 1, 0};
            s = 0;
            e = vImagePermuteChannels_ARGB8888(&bs, &bd, perm, 0);
            for (i = 0; i < W * H * 4; i++) s += dst[i] * (unsigned long)(1 + i % 5);
            printf("%-22s %ld %lu\n", "vImagePermute", (long)e, s);
        }
    }
    return 0;
}
