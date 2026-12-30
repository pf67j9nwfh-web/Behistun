/* curlhttps: https through the system's libcurl and OpenSSL (0.9.8 on 10.6, 0.9.7 on 10.5), with today's servers: good
   certificates load, bad ones are refused (35, or 28 when the network is slow). Needs the network; Snow Leopard itself
   can't (TLS 1.0), so there is no .sl.txt. Build (10.6): gcc -arch ppc -isysroot /Developer/SDKs/MacOSX10.5.sdk
   -mmacosx-version-min=10.5 -o curlhttps curlhttps.c -lcurl (and -arch ppc64) */
#include <curl/curl.h>
#include <stdio.h>

static size_t w(void *p, size_t s, size_t n, void *u) {
    *(long *)u += s * n;
    return s * n;
}

int main(void) {
    static const char *u[] = {"https://example.com/", "https://www.apple.com/", "https://expired.badssl.com/",
        "https://wrong.host.badssl.com/", "https://self-signed.badssl.com/"};
    int i, k;
    curl_global_init(CURL_GLOBAL_ALL);
    for (k = 0; k < 2; k++)
        for (i = 0; i < 5; i++) {
            CURL *c = curl_easy_init();
            long n = 0, code = 0;
            CURLcode e;
            curl_easy_setopt(c, CURLOPT_URL, u[i]);
            curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, w);
            curl_easy_setopt(c, CURLOPT_WRITEDATA, &n);
            curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
            if (k) {
                curl_easy_setopt(c, CURLOPT_SSL_VERIFYPEER, 0L);
                curl_easy_setopt(c, CURLOPT_SSL_VERIFYHOST, 0L);
            }
            e = curl_easy_perform(c);
            curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
            printf("%s %s: error %d status %ld body %s\n", k ? "unchecked" : "checked", u[i], (int)e, code,
                n ? "some" : "none");
            fflush(stdout);
            curl_easy_cleanup(c);
        }
    return 0;
}
