// target: 10.13
// What zlib has gained since the one in Mac OS X 10.6, and the gzgetc that newer headers put into the program.
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <zlib.h>

static unsigned char text[3000], packed[4000], back[4000];

static unsigned deflated(int bits)
{
    z_stream s = {0};
    int r = deflateInit2(&s, 9, Z_DEFLATED, bits, 8, Z_DEFAULT_STRATEGY);
    s.next_in = text;
    s.avail_in = sizeof(text);
    s.next_out = packed;
    s.avail_out = 10;
    r = deflate(&s, Z_FINISH);
    unsigned waiting = 0;
    int bits_waiting = -1;
    printf("deflate %d", r);
    r = deflatePending(&s, &waiting, &bits_waiting);
    printf(", pending %d: %d, %d\n", r, waiting > 0, bits_waiting >= 0 && bits_waiting < 8);
    unsigned length = 0;
    r = deflateGetDictionary(&s, back, &length);
    printf("dictionary %d of %u, right %d\n", r, length, length <= sizeof(text) && !memcmp(back, text + sizeof(text) - length, length));
    s.avail_out = sizeof(packed) - 10;
    r = deflate(&s, Z_FINISH);
    printf("deflate %d, reset %d", r, deflateResetKeep(&s));
    unsigned size = (unsigned)(s.next_out - packed);
    printf(", total %d, end %d\n", (int)s.total_out, deflateEnd(&s));
    return size;
}

static void inflated(z_stream *s, unsigned size)
{
    memset(back, 0, sizeof(back));
    s->next_in = packed;
    s->avail_in = size;
    s->next_out = back;
    s->avail_out = sizeof(back);
    int r = inflate(s, Z_FINISH);
    printf("inflate %d, %d bytes, right %d\n", r, (int)s->total_out, s->total_out == sizeof(text) && !memcmp(back, text, sizeof(text)));
}

static int format(gzFile f, const char *text, ...)
{
    va_list values;
    va_start(values, text);
    const int n = gzvprintf(f, text, values);
    va_end(values);
    return n;
}

int main(void)
{
    for (unsigned k = 0; k < sizeof(text); ++k) text[k] = (unsigned char)("the quick brown fox "[k % 20] + (k % 97 == 0));
    z_stream s = {0};
    unsigned size = deflated(15);
    printf("init %d\n", inflateInit(&s));
    inflated(&s, size);
    unsigned length = 0;
    printf("dictionary %d", inflateGetDictionary(&s, NULL, &length));
    printf(" %d\n", length > 0);
    printf("mark %ld, codes %d\n", inflateMark(&s), inflateCodesUsed(&s) > 0);
    size = deflated(-15);
    printf("raw %d\n", inflateReset2(&s, -15));
    inflated(&s, size);
    size = deflated(31);
    printf("gzip %d, bad %d\n", inflateReset2(&s, 47), inflateReset2(&s, 3));
    inflated(&s, size);
    printf("keep %d", inflateResetKeep(&s));
    printf(", total %d, validate %d, undermine %d\n", (int)s.total_out, inflateValidate(&s, 0), inflateUndermine(&s, 1) != Z_STREAM_ERROR);
    printf("end %d, then %d\n", inflateEnd(&s), inflateReset2(&s, 15));

    char path[] = "/tmp/zlib_newer.XXXXXX";
    close(mkstemp(path));
    gzFile f = gzopen(path, "wb9");
    printf("buffer %d", gzbuffer(f, 65536));
    printf(", items %d", (int)gzfwrite(text, 10, 30, f));
    printf(", wrong close %d", gzclose_r(f));
    printf(", close %d\n", gzclose_w(f));
    f = gzopen(path, "rb");
    int a = gzgetc(f), b = gzgetc(f);
    printf("characters %d %d\n", a == text[0], b == text[1]);
    printf("items %d", (int)gzfread(back, 10, 40, f));
    printf(", right %d, offset %d\n", !memcmp(back, text + 2, 298), gzoffset(f) > 18);
    printf("at the end %d, close %d\n", gzgetc(f), gzclose_r(f));
    f = gzopen(path, "wb");
    printf("formatted %d", format(f, "%s has %d and %.2f", "it", 7, 1.5));
    printf(", close %d\n", gzclose(f));
    f = gzopen(path, "rb");
    char line[40] = "";
    gzgets(f, line, sizeof(line));
    printf("%s\n", line);
    gzclose(f);
    unlink(path);
    return 0;
}
