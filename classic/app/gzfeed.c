/* gzfeed: part of Classic Setup.
 *
 *   gzfeed FROM TO file.gz | pax -r ...
 *
 * Writes file.gz unpacked to standard output and "PROGRESS n" lines (n going from FROM to TO with the position in the
 * file) to standard error, for Classic Setup's progress bar. A reader that stops early (SIGPIPE) is fine. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <zlib.h>

/* gzfeed FROM TO FILE.gz: writes the unpacked file to standard output, and "PROGRESS n" lines (from FROM to TO) to
   standard error. */
int main(int c, char **v) {
    static unsigned char in[1 << 17], out[1 << 18];
    z_stream z;
    struct stat st;
    int fd, last = -1, r = Z_OK;
    double from, to, pos = 0;
    if (c != 4) {
        fprintf(stderr, "usage: gzfeed from to file.gz\n");
        return 2;
    }
    from = atof(v[1]);
    to = atof(v[2]);
    if ((fd = open(v[3], O_RDONLY)) < 0 || fstat(fd, &st)) {
        perror(v[3]);
        return 1;
    }
    memset(&z, 0, sizeof z);
    if (inflateInit2(&z, 47) != Z_OK) return 1;
    for (;;) {
        ssize_t n = read(fd, in, sizeof in);
        int p;
        if (n < 0) {
            perror(v[3]);
            return 1;
        }
        if (n == 0) break;
        pos += n;
        z.next_in = in;
        z.avail_in = n;
        while (z.avail_in) {
            size_t k, o = 0;
            z.next_out = out;
            z.avail_out = sizeof out;
            r = inflate(&z, Z_NO_FLUSH);
            k = sizeof out - z.avail_out;
            if (r != Z_OK && r != Z_STREAM_END) {
                fprintf(stderr, "ERROR %s is damaged (%s)\n", v[3], z.msg ? z.msg : "can't be unpacked");
                return 1;
            }
            while (o < k) {
                ssize_t w = write(1, out + o, k - o);
                if (w <= 0) return 0;
                o += w;
            }
            if (r == Z_STREAM_END) {
                inflateReset(&z);
                if (z.avail_in && *z.next_in != 0x1f) z.avail_in = 0;
            }
        }
        p = (int)(from + (to - from) * pos / st.st_size);
        if (p != last) { fprintf(stderr, "PROGRESS %d\n", last = p); }
    }
    if (r != Z_STREAM_END) {
        fprintf(stderr, "ERROR %s ends too early\n", v[3]);
        return 1;
    }
    return 0;
}
