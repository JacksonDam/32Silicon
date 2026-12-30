#include "bridge.h"
#include "format.h"
#include "handles.h"
#include "../gmem.h"

#include <bzlib.h>
#include <stdlib.h>
#include <string.h>

enum {
    BS_NEXT_IN = 0,
    BS_AVAIL_IN = 4,
    BS_TOTAL_IN = 8,
    BS_NEXT_OUT = 16,
    BS_AVAIL_OUT = 20,
    BS_TOTAL_OUT = 24,
    BS_STATE = 32,
    BSTREAM_MAGIC = 0x62324932,
};

struct bstream {
    uint32_t magic;
    int compressing;
    bz_stream host;
};

static struct bstream *stream_for(uint32_t strm)
{
    uint32_t handle = strm ? gr32(strm + BS_STATE) : 0;
    struct bstream *b = handle && handle_is(handle) ? handle_host(handle) : NULL;
    return b && b->magic == BSTREAM_MAGIC ? b : NULL;
}

static void begin(struct gcall *c, int compressing)
{
    uint32_t strm = A(c, 0);
    if (!strm) {
        R32(c, (uint32_t)BZ_PARAM_ERROR);
        return;
    }
    struct bstream *b = calloc(1, sizeof(*b));
    b->magic = BSTREAM_MAGIC;
    b->compressing = compressing;
    int status = compressing ? BZ2_bzCompressInit(&b->host, (int)A(c, 1), (int)A(c, 2), (int)A(c, 3))
                             : BZ2_bzDecompressInit(&b->host, (int)A(c, 1), (int)A(c, 2));
    if (status == BZ_OK) {
        gw32(strm + BS_STATE, handle_for_opaque(b));
        gw32(strm + BS_TOTAL_IN, 0);
        gw32(strm + BS_TOTAL_IN + 4, 0);
        gw32(strm + BS_TOTAL_OUT, 0);
        gw32(strm + BS_TOTAL_OUT + 4, 0);
    } else {
        free(b);
    }
    R32(c, (uint32_t)status);
}

static void run(struct gcall *c, int compressing)
{
    uint32_t strm = A(c, 0);
    struct bstream *b = stream_for(strm);
    if (!b || b->compressing != compressing) {
        R32(c, (uint32_t)BZ_PARAM_ERROR);
        return;
    }
    uint32_t in = gr32(strm + BS_NEXT_IN), out = gr32(strm + BS_NEXT_OUT);
    b->host.next_in = gp(in);
    b->host.avail_in = gr32(strm + BS_AVAIL_IN);
    b->host.next_out = gp(out);
    b->host.avail_out = gr32(strm + BS_AVAIL_OUT);
    unsigned had_in = b->host.avail_in, had_out = b->host.avail_out;
    int status = compressing ? BZ2_bzCompress(&b->host, (int)A(c, 1)) : BZ2_bzDecompress(&b->host);
    gw32(strm + BS_NEXT_IN, in + (had_in - b->host.avail_in));
    gw32(strm + BS_AVAIL_IN, b->host.avail_in);
    gw32(strm + BS_NEXT_OUT, out + (had_out - b->host.avail_out));
    gw32(strm + BS_AVAIL_OUT, b->host.avail_out);
    gw32(strm + BS_TOTAL_IN, b->host.total_in_lo32);
    gw32(strm + BS_TOTAL_IN + 4, b->host.total_in_hi32);
    gw32(strm + BS_TOTAL_OUT, b->host.total_out_lo32);
    gw32(strm + BS_TOTAL_OUT + 4, b->host.total_out_hi32);
    R32(c, (uint32_t)status);
}

static void end(struct gcall *c, int compressing)
{
    struct bstream *b = stream_for(A(c, 0));
    if (!b || b->compressing != compressing) {
        R32(c, (uint32_t)BZ_PARAM_ERROR);
        return;
    }
    int status = compressing ? BZ2_bzCompressEnd(&b->host) : BZ2_bzDecompressEnd(&b->host);
    handle_drop(gr32(A(c, 0) + BS_STATE));
    gw32(A(c, 0) + BS_STATE, 0);
    b->magic = 0;
    free(b);
    R32(c, (uint32_t)status);
}

BRIDGE(b_BZ2_bzCompressInit) { begin(c, 1); }
BRIDGE(b_BZ2_bzCompress) { run(c, 1); }
BRIDGE(b_BZ2_bzCompressEnd) { end(c, 1); }
BRIDGE(b_BZ2_bzDecompressInit) { begin(c, 0); }
BRIDGE(b_BZ2_bzDecompress) { run(c, 0); }
BRIDGE(b_BZ2_bzDecompressEnd) { end(c, 0); }

BRIDGE(b_BZ2_bzBuffToBuffCompress)
{
    R32(c, (uint32_t)BZ2_bzBuffToBuffCompress(AP(c, 0), AP(c, 1), AP(c, 2), A(c, 3), (int)A(c, 4), (int)A(c, 5), (int)A(c, 6)));
}

BRIDGE(b_BZ2_bzBuffToBuffDecompress)
{
    R32(c, (uint32_t)BZ2_bzBuffToBuffDecompress(AP(c, 0), AP(c, 1), AP(c, 2), A(c, 3), (int)A(c, 4), (int)A(c, 5)));
}

BRIDGE(b_BZ2_bzlibVersion)
{
    static uint32_t version;
    if (!version) version = gstrdup("1.0.6, 6-Sept-2010");
    R32(c, version);
}

static BZFILE *file_at(uint32_t handle) { return handle && handle_is(handle) ? handle_host(handle) : NULL; }

static void opened(struct gcall *c, BZFILE *file) { R32(c, file ? handle_for_opaque(file) : 0); }

BRIDGE(b_BZ2_bzReadOpen)
{
    opened(c, BZ2_bzReadOpen(AP(c, 0), A(c, 1) ? bridge_host_file(A(c, 1)) : NULL, (int)A(c, 2), (int)A(c, 3), AP(c, 4), (int)A(c, 5)));
}
BRIDGE(b_BZ2_bzWriteOpen)
{
    opened(c, BZ2_bzWriteOpen(AP(c, 0), A(c, 1) ? bridge_host_file(A(c, 1)) : NULL, (int)A(c, 2), (int)A(c, 3), (int)A(c, 4)));
}
BRIDGE(b_BZ2_bzRead) { R32(c, (uint32_t)BZ2_bzRead(AP(c, 0), file_at(A(c, 1)), AP(c, 2), (int)A(c, 3))); }
BRIDGE(b_BZ2_bzWrite) { BZ2_bzWrite(AP(c, 0), file_at(A(c, 1)), AP(c, 2), (int)A(c, 3)); }

BRIDGE(b_BZ2_bzReadClose)
{
    handle_detach(A(c, 1));
    BZ2_bzReadClose(AP(c, 0), file_at(A(c, 1)));
    if (A(c, 1)) handle_drop(A(c, 1));
}

BRIDGE(b_BZ2_bzReadGetUnused)
{
    void *unused = NULL;
    int count = 0;
    BZ2_bzReadGetUnused(AP(c, 0), file_at(A(c, 1)), &unused, &count);
    uint32_t copy = 0;
    if (count > 0) memcpy(g2h(copy = gmalloc((uint32_t)count)), unused, (size_t)count);
    if (A(c, 2)) gw32(A(c, 2), copy);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)count);
}

BRIDGE(b_BZ2_bzWriteClose)
{
    handle_detach(A(c, 1));
    BZ2_bzWriteClose(AP(c, 0), file_at(A(c, 1)), (int)A(c, 2), AP(c, 3), AP(c, 4));
    if (A(c, 1)) handle_drop(A(c, 1));
}

BRIDGE(b_BZ2_bzWriteClose64)
{
    handle_detach(A(c, 1));
    BZ2_bzWriteClose64(AP(c, 0), file_at(A(c, 1)), (int)A(c, 2), AP(c, 3), AP(c, 4), AP(c, 5), AP(c, 6));
    if (A(c, 1)) handle_drop(A(c, 1));
}

BRIDGE(b_BZ2_bzopen) { opened(c, BZ2_bzopen(AS(c, 0), AS(c, 1))); }
BRIDGE(b_BZ2_bzdopen) { opened(c, BZ2_bzdopen((int)A(c, 0), AS(c, 1))); }
BRIDGE(b_BZ2_bzread) { R32(c, (uint32_t)BZ2_bzread(file_at(A(c, 0)), AP(c, 1), (int)A(c, 2))); }
BRIDGE(b_BZ2_bzwrite) { R32(c, (uint32_t)BZ2_bzwrite(file_at(A(c, 0)), AP(c, 1), (int)A(c, 2))); }
BRIDGE(b_BZ2_bzflush) { R32(c, (uint32_t)BZ2_bzflush(file_at(A(c, 0)))); }

BRIDGE(b_BZ2_bzclose)
{
    handle_detach(A(c, 0));
    BZ2_bzclose(file_at(A(c, 0)));
    if (A(c, 0)) handle_drop(A(c, 0));
}

BRIDGE(b_BZ2_bzerror)
{
    static uint32_t texts[16];
    int error = 0;
    const char *text = BZ2_bzerror(file_at(A(c, 0)), &error);
    gw32(A(c, 1), (uint32_t)error);
    int slot = error < 0 && error > -16 ? -error : 0;
    if (!texts[slot]) texts[slot] = gstrdup(text);
    R32(c, texts[slot]);
}

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
    D(BZ2_bzCompressInit), D(BZ2_bzCompress), D(BZ2_bzCompressEnd), D(BZ2_bzDecompressInit), D(BZ2_bzDecompress), D(BZ2_bzDecompressEnd),
    D(BZ2_bzBuffToBuffCompress), D(BZ2_bzBuffToBuffDecompress), D(BZ2_bzlibVersion), D(BZ2_bzReadOpen), D(BZ2_bzWriteOpen), D(BZ2_bzRead), D(BZ2_bzWrite),
    D(BZ2_bzReadClose), D(BZ2_bzReadGetUnused), D(BZ2_bzWriteClose), D(BZ2_bzWriteClose64), D(BZ2_bzopen), D(BZ2_bzdopen), D(BZ2_bzread), D(BZ2_bzwrite),
    D(BZ2_bzflush), D(BZ2_bzclose), D(BZ2_bzerror),
};

void bridge_bzip2_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
