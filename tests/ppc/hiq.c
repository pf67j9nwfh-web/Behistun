/* hiq: memory above 0xc0000000 (where a 32-bit process's allocations go once the low space is used up) handed
   to system calls and libraries - read/write through a pipe, pread, a Mach message with out-of-line data from
   and to it, CFString / CFData / property lists, the File Manager, zlib, qsort, memmove across the boundary.
   gcc -arch ppc -O1 -o hiq hiq.c -framework CoreServices -lz */
#include <CoreServices/CoreServices.h>
#include <mach/mach.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <zlib.h>

static int cmpu(const void *a, const void *b) {
    unsigned x = *(const unsigned *)a, y = *(const unsigned *)b;
    return x < y ? -1 : x > y;
}

int main(void) {
    enum { PIECE = 64 << 20 };

    static char *pieces[64];
    int n = 0, i;
    char *hi = 0;
    while (n < 64 && (pieces[n] = malloc(PIECE))) {
        if ((unsigned long)pieces[n] >= 0xc0000000ul) {
            hi = pieces[n];
            break;
        }
        n++;
    }
    printf("memory above 0xc0000000: %s\n", hi ? "got" : "none");
    if (!hi) return 1;
    {
        int pf[2];
        char *src = hi + 1000, *dst = hi + 4096 * 3 + 7;
        pipe(pf);
        strcpy(src, "through a pipe from high memory");
        printf("write %ld read %ld '%s'\n", (long)write(pf[1], src, 32), (long)read(pf[0], dst, 32), dst);
        close(pf[0]);
        close(pf[1]);
    }
    {
        int fd = open("/tmp/hiq.dat", O_RDWR | O_CREAT | O_TRUNC, 0644);
        char *b = hi + 0x100000;
        for (i = 0; i < 0x20000; i++) b[i] = (char)(i * 13);
        printf("pwrite %ld", (long)pwrite(fd, b, 0x20000, 0));
        memset(b, 0, 0x20000);
        printf(" pread %ld", (long)pread(fd, b, 0x20000, 0));
        for (i = 0; i < 0x20000 && b[i] == (char)(i * 13); i++);
        printf(" same %s\n", i == 0x20000 ? "yes" : "no");
        close(fd);
    }
    {
        FSRef r;
        FSIORefNum rn;
        HFSUniStr255 dn;
        ByteCount got = 0;
        char *b = hi + 0x300000;
        FSGetDataForkName(&dn);
        FSPathMakeRef((const UInt8 *)"/tmp/hiq.dat", &r, NULL);
        FSOpenFork(&r, dn.length, dn.unicode, fsRdPerm, &rn);
        printf("FSReadFork %d", FSReadFork(rn, fsFromStart, 0x1000, 0x10000, b, &got));
        printf(" %lu bytes, byte 5 %d\n", (unsigned long)got, (int)b[5]);
        FSCloseFork(rn);
        unlink("/tmp/hiq.dat");
    }
    {
        struct {
            mach_msg_header_t h;
            mach_msg_body_t b;
            mach_msg_ool_descriptor_t d;
            mach_msg_trailer_t t;
            char pad[64];
        } m, r;

        mach_port_t p;
        char *data = hi + 0x500000;
        kern_return_t kr;
        mach_port_allocate(mach_task_self(), MACH_PORT_RIGHT_RECEIVE, &p);
        for (i = 0; i < 70000; i++) data[i] = (char)(i ^ 0x5a);
        memset(&m, 0, sizeof m);
        m.h.msgh_bits = MACH_MSGH_BITS(MACH_MSG_TYPE_MAKE_SEND, 0) | MACH_MSGH_BITS_COMPLEX;
        m.h.msgh_size = sizeof m.h + sizeof m.b + sizeof m.d;
        m.h.msgh_remote_port = p;
        m.h.msgh_id = 4242;
        m.b.msgh_descriptor_count = 1;
        m.d.address = data;
        m.d.size = 70000;
        m.d.deallocate = 0;
        m.d.copy = MACH_MSG_VIRTUAL_COPY;
        m.d.type = MACH_MSG_OOL_DESCRIPTOR;
        kr = mach_msg(&m.h, MACH_SEND_MSG, m.h.msgh_size, 0, MACH_PORT_NULL, 0, MACH_PORT_NULL);
        printf("mach OOL send %d", kr);
        kr = mach_msg(&r.h, MACH_RCV_MSG, 0, sizeof r, p, 0, MACH_PORT_NULL);
        {
            char *q = r.d.address;
            int same = 1;
            for (i = 0; i < 70000; i++)
                if (q[i] != (char)(i ^ 0x5a)) {
                    same = 0;
                    break;
                }
            printf(" receive %d id %d size %u same %s\n", kr, r.h.msgh_id, (unsigned)r.d.size, same ? "yes" : "no");
            vm_deallocate(mach_task_self(), (vm_address_t)r.d.address, r.d.size);
        }
    }
    {
        char *s = hi + 0x700000;
        CFStringRef cs;
        CFDataRef d, x;
        CFPropertyListRef pl;
        char out[64];
        strcpy(s, "\xc3\xa9t\xc3\xa9 \xe6\x97\xa5\xe6\x9c\xac high");
        cs = CFStringCreateWithBytes(NULL, (UInt8 *)s, strlen(s), kCFStringEncodingUTF8, false);
        CFStringGetCString(cs, out, sizeof out, kCFStringEncodingMacRoman | 0);
        printf("CFString length %ld\n", (long)CFStringGetLength(cs));
        d = CFDataCreate(NULL, (UInt8 *)hi + 0x100, 5000);
        {
            CFMutableDictionaryRef dict =
                CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CFDictionarySetValue(dict, CFSTR("s"), cs);
            CFDictionarySetValue(dict, CFSTR("d"), d);
            x = CFPropertyListCreateXMLData(NULL, dict);
            memcpy(hi + 0x800000, CFDataGetBytePtr(x), (size_t)CFDataGetLength(x));
            {
                CFDataRef x2 =
                    CFDataCreateWithBytesNoCopy(NULL, (UInt8 *)hi + 0x800000, CFDataGetLength(x), kCFAllocatorNull);
                pl = CFPropertyListCreateFromXMLData(NULL, x2, kCFPropertyListImmutable, NULL);
                printf("plist from high memory: %s\n", pl && CFEqual(pl, dict) ? "equal" : "different");
                if (pl) CFRelease(pl);
                CFRelease(x2);
            }
            CFRelease(x);
            CFRelease(dict);
        }
        CFRelease(d);
        CFRelease(cs);
    }
    {
        unsigned char *src = (unsigned char *)hi + 0x900000, *z = (unsigned char *)hi + 0xa00000,
                      *back = (unsigned char *)hi + 0xb00000;
        uLongf zl = 0x100000, bl = 0x100000;
        for (i = 0; i < 200000; i++) src[i] = (unsigned char)("behistun"[i % 8] + (i / 1000));
        printf("zlib %d", compress(z, &zl, src, 200000));
        printf(
            " %d same %s\n", uncompress(back, &bl, z, zl), bl == 200000 && !memcmp(src, back, 200000) ? "yes" : "no");
    }
    {
        unsigned *v = (unsigned *)(hi + 0xc00000);
        unsigned x = 12345;
        for (i = 0; i < 100000; i++) {
            x = x * 1103515245u + 12345u;
            v[i] = x >> 8;
        }
        qsort(v, 100000, 4, cmpu);
        for (i = 1; i < 100000 && v[i - 1] <= v[i]; i++);
        printf("qsort sorted %s\n", i == 100000 ? "yes" : "no");
    }
    {
        char *lo = pieces[0];
        memset(lo, 'L', 4096);
        memmove(hi + 0xd00000, lo, 4096);
        memmove(lo + 8192, hi + 0xd00000, 4096);
        printf("memmove low<->high %s\n", lo[8192 + 4095] == 'L' ? "ok" : "bad");
    }
    return 0;
}
