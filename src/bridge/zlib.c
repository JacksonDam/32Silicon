#include "bridge.h"
#include "handles.h"
#include "../gmem.h"

#include "format.h"
#include "uncompress.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

enum {
    ZS_NEXT_IN = 0,
    ZS_AVAIL_IN = 4,
    ZS_TOTAL_IN = 8,
    ZS_NEXT_OUT = 12,
    ZS_AVAIL_OUT = 16,
    ZS_TOTAL_OUT = 20,
    ZS_MSG = 24,
    ZS_STATE = 28,
    ZS_DATA_TYPE = 44,
    ZS_ADLER = 48,
    ZSTREAM_MAGIC = 0x5a6c6942,
};

struct zstream {
    uint32_t magic;
    int deflating;
    z_stream host;
    gz_header header;
    uint32_t guest_header;
    void *window;
};

enum {
    GH_TEXT = 0,
    GH_TIME = 4,
    GH_XFLAGS = 8,
    GH_OS = 12,
    GH_EXTRA = 16,
    GH_EXTRA_LEN = 20,
    GH_EXTRA_MAX = 24,
    GH_NAME = 28,
    GH_NAME_MAX = 32,
    GH_COMMENT = 36,
    GH_COMM_MAX = 40,
    GH_HCRC = 44,
    GH_DONE = 48,
};

static void *guest_buffer(uint32_t address)
{
    return address ? gp(address) : NULL;
}

static uint32_t guest_message(const char *message)
{
    static struct {
        const char *host;
        uint32_t guest;
    } cache[32];
    if (!message) return 0;
    for (int k = 0; k < 32; ++k) {
        if (cache[k].host == message) return cache[k].guest;
        if (!cache[k].host) {
            cache[k].host = message;
            cache[k].guest = gstrdup(message);
            return cache[k].guest;
        }
    }
    return gstrdup(message);
}

static struct zstream *stream_for(uint32_t strm)
{
    if (!strm) return NULL;
    uint32_t handle = gr32(strm + ZS_STATE);
    struct zstream *z = handle_is(handle) ? handle_host(handle) : NULL;
    return z && z->magic == ZSTREAM_MAGIC ? z : NULL;
}

static void load(struct zstream *z, uint32_t strm)
{
    z->host.next_in = guest_buffer(gr32(strm + ZS_NEXT_IN));
    z->host.avail_in = gr32(strm + ZS_AVAIL_IN);
    z->host.next_out = guest_buffer(gr32(strm + ZS_NEXT_OUT));
    z->host.avail_out = gr32(strm + ZS_AVAIL_OUT);
}

static void store(struct zstream *z, uint32_t strm, const Bytef *in, const Bytef *out)
{
    if (in) gw32(strm + ZS_NEXT_IN, gr32(strm + ZS_NEXT_IN) + (uint32_t)(z->host.next_in - in));
    if (out) gw32(strm + ZS_NEXT_OUT, gr32(strm + ZS_NEXT_OUT) + (uint32_t)(z->host.next_out - out));
    gw32(strm + ZS_AVAIL_IN, z->host.avail_in);
    gw32(strm + ZS_AVAIL_OUT, z->host.avail_out);
    gw32(strm + ZS_TOTAL_IN, (uint32_t)z->host.total_in);
    gw32(strm + ZS_TOTAL_OUT, (uint32_t)z->host.total_out);
    gw32(strm + ZS_MSG, guest_message(z->host.msg));
    gw32(strm + ZS_DATA_TYPE, (uint32_t)z->host.data_type);
    gw32(strm + ZS_ADLER, (uint32_t)z->host.adler);
    if (z->guest_header) {
        uint32_t h = z->guest_header;
        gw32(h + GH_TEXT, (uint32_t)z->header.text);
        gw32(h + GH_TIME, (uint32_t)z->header.time);
        gw32(h + GH_XFLAGS, (uint32_t)z->header.xflags);
        gw32(h + GH_OS, (uint32_t)z->header.os);
        gw32(h + GH_EXTRA_LEN, z->header.extra_len);
        gw32(h + GH_HCRC, (uint32_t)z->header.hcrc);
        gw32(h + GH_DONE, (uint32_t)z->header.done);
    }
}

static void finish_init(struct gcall *c, uint32_t strm, struct zstream *z, int status)
{
    if (status != Z_OK) {
        gw32(strm + ZS_MSG, guest_message(z->host.msg));
        free(z);
        gw32(strm + ZS_STATE, 0);
        R32(c, (uint32_t)status);
        return;
    }
    gw32(strm + ZS_STATE, handle_for_opaque(z));
    store(z, strm, NULL, NULL);
    R32(c, Z_OK);
}

static struct zstream *new_stream(uint32_t strm, int deflating)
{
    struct zstream *z = calloc(1, sizeof(*z));
    z->magic = ZSTREAM_MAGIC;
    z->deflating = deflating;
    load(z, strm);
    return z;
}

static int other_zlib(struct gcall *c, uint32_t version, uint32_t size)
{
    if (version && gr8(version) == '1' && size == 56) return 0;
    R32(c, (uint32_t)Z_VERSION_ERROR);
    return 1;
}

BRIDGE(b_inflateInit_)
{
    if (other_zlib(c, A(c, 1), A(c, 2))) return;
    if (!A(c, 0)) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    struct zstream *z = new_stream(A(c, 0), 0);
    finish_init(c, A(c, 0), z, inflateInit(&z->host));
}

BRIDGE(b_inflateInit2_)
{
    if (other_zlib(c, A(c, 2), A(c, 3))) return;
    if (!A(c, 0)) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    struct zstream *z = new_stream(A(c, 0), 0);
    finish_init(c, A(c, 0), z, inflateInit2(&z->host, (int)A(c, 1)));
}

BRIDGE(b_deflateInit_)
{
    if (other_zlib(c, A(c, 2), A(c, 3))) return;
    if (!A(c, 0)) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    struct zstream *z = new_stream(A(c, 0), 1);
    finish_init(c, A(c, 0), z, deflateInit(&z->host, (int)A(c, 1)));
}

BRIDGE(b_deflateInit2_)
{
    if (other_zlib(c, A(c, 6), A(c, 7))) return;
    if (!A(c, 0)) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    struct zstream *z = new_stream(A(c, 0), 1);
    finish_init(c, A(c, 0), z,
                deflateInit2(&z->host, (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4), (int)A(c, 5)));
}

static void run(struct gcall *c, int deflating)
{
    struct zstream *z = stream_for(A(c, 0));
    if (!z || z->deflating != deflating) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    load(z, A(c, 0));
    const Bytef *in = z->host.next_in, *out = z->host.next_out;
    int status = deflating ? deflate(&z->host, (int)A(c, 1)) : inflate(&z->host, (int)A(c, 1));
    store(z, A(c, 0), in, out);
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflate) { run(c, 0); }
BRIDGE(b_deflate) { run(c, 1); }

static void end(struct gcall *c, int deflating)
{
    struct zstream *z = stream_for(A(c, 0));
    if (!z || z->deflating != deflating) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    int status = deflating ? deflateEnd(&z->host) : inflateEnd(&z->host);
    handle_drop(gr32(A(c, 0) + ZS_STATE));
    gw32(A(c, 0) + ZS_STATE, 0);
    z->magic = 0;
    free(z);
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflateEnd) { end(c, 0); }
BRIDGE(b_deflateEnd) { end(c, 1); }

static void reset(struct gcall *c, int deflating)
{
    struct zstream *z = stream_for(A(c, 0));
    if (!z || z->deflating != deflating) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    int status = deflating ? deflateReset(&z->host) : inflateReset(&z->host);
    store(z, A(c, 0), NULL, NULL);
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflateReset) { reset(c, 0); }
BRIDGE(b_deflateReset) { reset(c, 1); }

/* What came with zlib 1.2.4 and later. */
static struct zstream *stream_of_kind(struct gcall *c, int deflating)
{
    struct zstream *z = stream_for(A(c, 0));
    if (z && z->deflating == deflating) return z;
    R32(c, (uint32_t)Z_STREAM_ERROR);
    return NULL;
}

static void changed(struct gcall *c, struct zstream *z, int status)
{
    store(z, A(c, 0), NULL, NULL);
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflateReset2)
{
    struct zstream *z = stream_of_kind(c, 0);
    if (z) changed(c, z, inflateReset2(&z->host, (int)A(c, 1)));
}
BRIDGE(b_inflateResetKeep)
{
    struct zstream *z = stream_of_kind(c, 0);
    if (z) changed(c, z, inflateResetKeep(&z->host));
}
BRIDGE(b_deflateResetKeep)
{
    struct zstream *z = stream_of_kind(c, 1);
    if (z) changed(c, z, deflateResetKeep(&z->host));
}
BRIDGE(b_inflateUndermine)
{
    struct zstream *z = stream_of_kind(c, 0);
    if (z) R32(c, (uint32_t)inflateUndermine(&z->host, (int)A(c, 1)));
}
BRIDGE(b_inflateValidate)
{
    struct zstream *z = stream_of_kind(c, 0);
    if (z) R32(c, (uint32_t)inflateValidate(&z->host, (int)A(c, 1)));
}
BRIDGE(b_inflateMark)
{
    struct zstream *z = stream_for(A(c, 0));
    R32(c, z && !z->deflating ? (uint32_t)inflateMark(&z->host) : (uint32_t)-1 << 16);
}
BRIDGE(b_inflateCodesUsed)
{
    struct zstream *z = stream_for(A(c, 0));
    R32(c, z && !z->deflating ? (uint32_t)inflateCodesUsed(&z->host) : UINT32_MAX);
}
BRIDGE(b_deflatePending)
{
    struct zstream *z = stream_of_kind(c, 1);
    if (z) R32(c, (uint32_t)deflatePending(&z->host, A(c, 1) ? AP(c, 1) : Z_NULL, A(c, 2) ? AP(c, 2) : Z_NULL));
}
static void get_dictionary(struct gcall *c, int deflating)
{
    struct zstream *z = stream_of_kind(c, deflating);
    uInt *length = A(c, 2) ? AP(c, 2) : Z_NULL;
    if (z) R32(c, (uint32_t)(deflating ? deflateGetDictionary(&z->host, guest_buffer(A(c, 1)), length)
                                       : inflateGetDictionary(&z->host, guest_buffer(A(c, 1)), length)));
}
BRIDGE(b_deflateGetDictionary) { get_dictionary(c, 1); }
BRIDGE(b_inflateGetDictionary) { get_dictionary(c, 0); }

BRIDGE(b_inflateSetDictionary)
{
    struct zstream *z = stream_for(A(c, 0));
    if (!z || z->deflating) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    int status = inflateSetDictionary(&z->host, guest_buffer(A(c, 1)), A(c, 2));
    store(z, A(c, 0), NULL, NULL);
    R32(c, (uint32_t)status);
}

BRIDGE(b_deflateSetDictionary)
{
    struct zstream *z = stream_for(A(c, 0));
    if (!z || !z->deflating) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    uLong total = z->host.total_in;
    int status = deflateSetDictionary(&z->host, guest_buffer(A(c, 1)), A(c, 2));
    z->host.total_in = total;
    store(z, A(c, 0), NULL, NULL);
    R32(c, (uint32_t)status);
}

BRIDGE(b_deflateParams)
{
    struct zstream *z = stream_for(A(c, 0));
    if (!z || !z->deflating) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    load(z, A(c, 0));
    const Bytef *in = z->host.next_in, *out = z->host.next_out;
    int status = deflateParams(&z->host, (int)A(c, 1), (int)A(c, 2));
    store(z, A(c, 0), in, out);
    R32(c, (uint32_t)status);
}

BRIDGE(b_deflateBound)
{
    struct zstream *z = stream_for(A(c, 0));
    R32(c, (uint32_t)(z ? deflateBound(&z->host, A(c, 1)) : compressBound(A(c, 1))));
}

BRIDGE(b_crc32) { R32(c, (uint32_t)crc32(A(c, 0), guest_buffer(A(c, 1)), A(c, 2))); }
BRIDGE(b_adler32) { R32(c, (uint32_t)quick_adler32(A(c, 0), guest_buffer(A(c, 1)), A(c, 2))); }
BRIDGE(b_compressBound) { R32(c, (uint32_t)compressBound(A(c, 0))); }

static void one_shot(struct gcall *c, int compressing, int level)
{
    uLongf length = A(c, 1) ? gr32(A(c, 1)) : 0;
    int status = compressing ? compress2(guest_buffer(A(c, 0)), &length, guest_buffer(A(c, 2)), A(c, 3), level)
                             : quick_uncompress(guest_buffer(A(c, 0)), &length, guest_buffer(A(c, 2)), A(c, 3));
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)length);
    R32(c, (uint32_t)status);
}

BRIDGE(b_compress) { one_shot(c, 1, Z_DEFAULT_COMPRESSION); }
BRIDGE(b_compress2) { one_shot(c, 1, (int)A(c, 4)); }
BRIDGE(b_uncompress) { one_shot(c, 0, 0); }

BRIDGE(b_zlibVersion)
{
    static uint32_t version;
    if (!version) version = gstrdup("1.2.3");
    R32(c, version);
}

BRIDGE(b_zError)
{
    R32(c, guest_message(zError((int)A(c, 0))));
}

static struct zstream *checked(struct gcall *c, int deflating)
{
    struct zstream *z = stream_for(A(c, 0));
    if (!z || (deflating >= 0 && z->deflating != deflating)) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return NULL;
    }
    load(z, A(c, 0));
    return z;
}

static void copy_stream(struct gcall *c, int deflating)
{
    struct zstream *source = stream_for(A(c, 1));
    if (!A(c, 0) || !source || source->deflating != deflating) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    load(source, A(c, 1));
    struct zstream *z = calloc(1, sizeof(*z));
    z->magic = ZSTREAM_MAGIC;
    z->deflating = deflating;
    memcpy(g2h(A(c, 0)), g2h(A(c, 1)), 56);
    int status = deflating ? deflateCopy(&z->host, &source->host) : inflateCopy(&z->host, &source->host);
    if (status != Z_OK) {
        free(z);
        gw32(A(c, 0) + ZS_STATE, 0);
        R32(c, (uint32_t)status);
        return;
    }
    gw32(A(c, 0) + ZS_STATE, handle_for_opaque(z));
    R32(c, Z_OK);
}

BRIDGE(b_deflateCopy) { copy_stream(c, 1); }
BRIDGE(b_inflateCopy) { copy_stream(c, 0); }

BRIDGE(b_deflatePrime)
{
    struct zstream *z = checked(c, 1);
    if (!z) return;
    int status = deflatePrime(&z->host, (int)A(c, 1), (int)A(c, 2));
    store(z, A(c, 0), NULL, NULL);
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflatePrime)
{
    struct zstream *z = checked(c, 0);
    if (!z) return;
    int status = inflatePrime(&z->host, (int)A(c, 1), (int)A(c, 2));
    store(z, A(c, 0), NULL, NULL);
    R32(c, (uint32_t)status);
}

BRIDGE(b_deflateTune)
{
    struct zstream *z = checked(c, 1);
    if (!z) return;
    R32(c, (uint32_t)deflateTune(&z->host, (int)A(c, 1), (int)A(c, 2), (int)A(c, 3), (int)A(c, 4)));
}

static void load_header(struct zstream *z, uint32_t h)
{
    memset(&z->header, 0, sizeof(z->header));
    z->guest_header = h;
    if (!h) return;
    z->header.text = (int)gr32(h + GH_TEXT);
    z->header.time = gr32(h + GH_TIME);
    z->header.xflags = (int)gr32(h + GH_XFLAGS);
    z->header.os = (int)gr32(h + GH_OS);
    z->header.extra = gp(gr32(h + GH_EXTRA));
    z->header.extra_len = gr32(h + GH_EXTRA_LEN);
    z->header.extra_max = gr32(h + GH_EXTRA_MAX);
    z->header.name = gp(gr32(h + GH_NAME));
    z->header.name_max = gr32(h + GH_NAME_MAX);
    z->header.comment = gp(gr32(h + GH_COMMENT));
    z->header.comm_max = gr32(h + GH_COMM_MAX);
    z->header.hcrc = (int)gr32(h + GH_HCRC);
    z->header.done = (int)gr32(h + GH_DONE);
}

BRIDGE(b_deflateSetHeader)
{
    struct zstream *z = checked(c, 1);
    if (!z) return;
    load_header(z, A(c, 1));
    int status = deflateSetHeader(&z->host, A(c, 1) ? &z->header : NULL);
    z->guest_header = 0;
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflateGetHeader)
{
    struct zstream *z = checked(c, 0);
    if (!z) return;
    load_header(z, A(c, 1));
    int status = inflateGetHeader(&z->host, A(c, 1) ? &z->header : NULL);
    if (status != Z_OK) z->guest_header = 0;
    store(z, A(c, 0), NULL, NULL);
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflateSync)
{
    struct zstream *z = checked(c, 0);
    if (!z) return;
    const Bytef *in = z->host.next_in, *out = z->host.next_out;
    int status = inflateSync(&z->host);
    store(z, A(c, 0), in, out);
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflateSyncPoint)
{
    struct zstream *z = checked(c, 0);
    if (!z) return;
    R32(c, (uint32_t)inflateSyncPoint(&z->host));
}

BRIDGE(b_inflateBackInit_)
{
    if (!A(c, 0)) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    struct zstream *z = new_stream(A(c, 0), 0);
    z->window = gp(A(c, 2));
    int status = inflateBackInit(&z->host, (int)A(c, 1), z->window);
    finish_init(c, A(c, 0), z, status);
}

struct back {
    uint32_t in, in_desc, out, out_desc, cell, temp, temp_size;
};

static unsigned back_in(void *opaque, z_const unsigned char **buf)
{
    struct back *b = opaque;
    gw32(b->cell, 0);
    uint32_t args[2] = {b->in_desc, b->cell};
    unsigned n = (unsigned)cpu_call(b->in, args, 2);
    *buf = gp(gr32(b->cell));
    return n;
}

static int back_out(void *opaque, unsigned char *buf, unsigned len)
{
    struct back *b = opaque;
    uint32_t address;
    if (h_in_guest(buf)) {
        address = h2g(buf);
    } else {
        if (len > b->temp_size) {
            if (b->temp) gfree(b->temp);
            b->temp = gmalloc(len);
            b->temp_size = len;
        }
        address = b->temp;
        memcpy(g2h(address), buf, len);
    }
    uint32_t args[3] = {b->out_desc, address, len};
    return (int)cpu_call(b->out, args, 3);
}

BRIDGE(b_inflateBack)
{
    struct zstream *z = checked(c, 0);
    if (!z) return;
    struct back b = {A(c, 1), A(c, 2), A(c, 3), A(c, 4), gcalloc(1, 4), 0, 0};
    const Bytef *in = z->host.next_in;
    int status = inflateBack(&z->host, back_in, &b, back_out, &b);
    uint32_t next_in = h_in_guest(z->host.next_in) ? h2g(z->host.next_in) : 0;
    store(z, A(c, 0), NULL, NULL);
    if (in || next_in) gw32(A(c, 0) + ZS_NEXT_IN, next_in);
    gfree(b.cell);
    if (b.temp) gfree(b.temp);
    R32(c, (uint32_t)status);
}

BRIDGE(b_inflateBackEnd)
{
    struct zstream *z = stream_for(A(c, 0));
    if (!z) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    int status = inflateBackEnd(&z->host);
    handle_drop(gr32(A(c, 0) + ZS_STATE));
    gw32(A(c, 0) + ZS_STATE, 0);
    z->magic = 0;
    free(z);
    R32(c, (uint32_t)status);
}

BRIDGE(b_adler32_combine) { R32(c, (uint32_t)adler32_combine(A(c, 0), A(c, 1), (z_off_t)(int32_t)A(c, 2))); }
BRIDGE(b_crc32_combine) { R32(c, (uint32_t)crc32_combine(A(c, 0), A(c, 1), (z_off_t)(int32_t)A(c, 2))); }

BRIDGE(b_get_crc_table)
{
    static uint32_t table;
    if (!table) {
        const z_crc_t *host = get_crc_table();
        uint32_t t = bridge_data_alloc(256 * 4);
        for (int k = 0; k < 256; ++k) gw32(t + 4 * k, (uint32_t)host[k]);
        table = t;
    }
    R32(c, table);
}

BRIDGE(b_zlibCompileFlags)
{
    R32(c, (uint32_t)((zlibCompileFlags() & ~0xffu) | 1u | (1u << 2) | (1u << 4) | (1u << 6)));
}

static gzFile GZ(struct gcall *c, unsigned i) { return handle_host(A(c, i)); }

static void gz_result(struct gcall *c, gzFile f)
{
    if (!f) guest_set_errno(errno);
    R32(c, f ? handle_for_opaque(f) : 0);
}

BRIDGE(b_gzopen) { gz_result(c, AS(c, 0) && AS(c, 1) ? gzopen((strpbrk(AS(c, 1), "wa") ? s32_new_file : s32_read_file)(AS(c, 0)), AS(c, 1)) : NULL); }
BRIDGE(b_gzdopen) { gz_result(c, AS(c, 1) ? gzdopen((int)A(c, 0), AS(c, 1)) : NULL); }
BRIDGE(b_gzsetparams) { R32(c, (uint32_t)(GZ(c, 0) ? gzsetparams(GZ(c, 0), (int)A(c, 1), (int)A(c, 2)) : Z_STREAM_ERROR)); }
BRIDGE(b_gzread) { R32(c, (uint32_t)(GZ(c, 0) ? gzread(GZ(c, 0), AP(c, 1), A(c, 2)) : -1)); }
BRIDGE(b_gzwrite) { R32(c, (uint32_t)(GZ(c, 0) ? gzwrite(GZ(c, 0), AP(c, 1), A(c, 2)) : 0)); }
BRIDGE(b_gzputs) { R32(c, (uint32_t)(GZ(c, 0) && AS(c, 1) ? gzputs(GZ(c, 0), AS(c, 1)) : -1)); }
BRIDGE(b_gzgets)
{
    if (!GZ(c, 0) || !A(c, 1)) {
        R32(c, 0);
        return;
    }
    R32(c, gzgets(GZ(c, 0), AP(c, 1), (int)A(c, 2)) ? A(c, 1) : 0);
}
BRIDGE(b_gzputc) { R32(c, (uint32_t)(GZ(c, 0) ? gzputc(GZ(c, 0), (int)A(c, 1)) : -1)); }
BRIDGE(b_gzgetc) { R32(c, (uint32_t)(GZ(c, 0) ? gzgetc(GZ(c, 0)) : -1)); }
BRIDGE(b_gzungetc) { R32(c, (uint32_t)(GZ(c, 1) ? gzungetc((int)A(c, 0), GZ(c, 1)) : -1)); }
BRIDGE(b_gzflush) { R32(c, (uint32_t)(GZ(c, 0) ? gzflush(GZ(c, 0), (int)A(c, 1)) : Z_STREAM_ERROR)); }
BRIDGE(b_gzseek)
{
    z_off_t r = GZ(c, 0) ? gzseek(GZ(c, 0), (z_off_t)(int32_t)A(c, 1), (int)A(c, 2)) : -1;
    R32(c, (uint32_t)(r > INT32_MAX ? -1 : r));
}
BRIDGE(b_gzrewind) { R32(c, (uint32_t)(GZ(c, 0) ? gzrewind(GZ(c, 0)) : -1)); }
BRIDGE(b_gztell)
{
    z_off_t r = GZ(c, 0) ? gztell(GZ(c, 0)) : -1;
    R32(c, (uint32_t)(r > INT32_MAX ? -1 : r));
}
BRIDGE(b_gzeof) { R32(c, (uint32_t)(GZ(c, 0) ? gzeof(GZ(c, 0)) : 0)); }
BRIDGE(b_gzdirect) { R32(c, (uint32_t)(GZ(c, 0) ? gzdirect(GZ(c, 0)) : 0)); }
static void close_with(struct gcall *c, int (*close)(gzFile file))
{
    gzFile f = GZ(c, 0);
    if (!f) {
        R32(c, (uint32_t)Z_STREAM_ERROR);
        return;
    }
    handle_detach(A(c, 0));
    const int status = close(f);
    if (close == gzclose || status != Z_STREAM_ERROR) handle_drop(A(c, 0));
    R32(c, (uint32_t)status);
}
BRIDGE(b_gzclose) { close_with(c, gzclose); }
BRIDGE(b_gzclose_r) { close_with(c, gzclose_r); }
BRIDGE(b_gzclose_w) { close_with(c, gzclose_w); }
BRIDGE(b_gzbuffer) { R32(c, (uint32_t)(GZ(c, 0) ? gzbuffer(GZ(c, 0), A(c, 1)) : -1)); }
BRIDGE(b_gzoffset)
{
    z_off_t r = GZ(c, 0) ? gzoffset(GZ(c, 0)) : -1;
    R32(c, (uint32_t)(r > INT32_MAX ? -1 : r));
}
BRIDGE(b_gzfread) { R32(c, (uint32_t)(GZ(c, 3) ? gzfread(guest_buffer(A(c, 0)), A(c, 1), A(c, 2), GZ(c, 3)) : 0)); }
BRIDGE(b_gzfwrite) { R32(c, (uint32_t)(GZ(c, 3) ? gzfwrite(guest_buffer(A(c, 0)), A(c, 1), A(c, 2), GZ(c, 3)) : 0)); }
BRIDGE(b_gzerror)
{
    int code = 0;
    const char *text = GZ(c, 0) ? gzerror(GZ(c, 0), &code) : zError(Z_STREAM_ERROR);
    if (!GZ(c, 0)) code = Z_STREAM_ERROR;
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)code);
    static __thread uint32_t last;
    if (last) gfree(last);
    last = gstrdup(text ? text : "");
    R32(c, last);
}
BRIDGE(b_gzclearerr)
{
    if (GZ(c, 0)) gzclearerr(GZ(c, 0));
}
static void print_to(struct gcall *c, struct gva va)
{
    gzFile f = GZ(c, 0);
    if (!f) {
        R32(c, 0);
        return;
    }
    struct s32_buffer text;
    s32_buffer_init(&text);
    s32_format(&text, AS(c, 1), &va);
    int n = text.length ? gzwrite(f, text.data, (unsigned)text.length) : 0;
    s32_buffer_free(&text);
    R32(c, (uint32_t)n);
}
BRIDGE(b_gzprintf) { print_to(c, (struct gva){c->sp + 12}); }
BRIDGE(b_gzvprintf) { print_to(c, (struct gva){A(c, 2)}); }

static const struct bridge_def defs[] = {
    BFN("_deflateCopy", b_deflateCopy),
    BFN("_inflateCopy", b_inflateCopy),
    BFN("_deflatePrime", b_deflatePrime),
    BFN("_inflatePrime", b_inflatePrime),
    BFN("_deflateTune", b_deflateTune),
    BFN("_deflateSetHeader", b_deflateSetHeader),
    BFN("_inflateGetHeader", b_inflateGetHeader),
    BFN("_inflateSync", b_inflateSync),
    BFN("_inflateSyncPoint", b_inflateSyncPoint),
    BFN("_inflateBackInit_", b_inflateBackInit_),
    BFN("_inflateBack", b_inflateBack),
    BFN("_inflateBackEnd", b_inflateBackEnd),
    BFN("_adler32_combine", b_adler32_combine),
    BFN("_crc32_combine", b_crc32_combine),
    BFN("_get_crc_table", b_get_crc_table),
    BFN("_zlibCompileFlags", b_zlibCompileFlags),
    BFN("_gzopen", b_gzopen),
    BFN("_gzdopen", b_gzdopen),
    BFN("_gzsetparams", b_gzsetparams),
    BFN("_gzread", b_gzread),
    BFN("_gzwrite", b_gzwrite),
    BFN("_gzputs", b_gzputs),
    BFN("_gzgets", b_gzgets),
    BFN("_gzputc", b_gzputc),
    BFN("_gzgetc", b_gzgetc),
    BFN("_gzungetc", b_gzungetc),
    BFN("_gzflush", b_gzflush),
    BFN("_gzseek", b_gzseek),
    BFN("_gzrewind", b_gzrewind),
    BFN("_gztell", b_gztell),
    BFN("_gzeof", b_gzeof),
    BFN("_gzdirect", b_gzdirect),
    BFN("_gzclose", b_gzclose),
    BFN("_gzerror", b_gzerror),
    BFN("_gzclearerr", b_gzclearerr),
    BFN("_gzprintf", b_gzprintf),
    BFN("_gzvprintf", b_gzvprintf),
    BFN("_inflateInit_", b_inflateInit_),
    BFN("_inflateInit2_", b_inflateInit2_),
    BFN("_inflate", b_inflate),
    BFN("_inflateEnd", b_inflateEnd),
    BFN("_inflateReset", b_inflateReset),
    BFN("_inflateSetDictionary", b_inflateSetDictionary),
    BFN("_deflateInit_", b_deflateInit_),
    BFN("_deflateInit2_", b_deflateInit2_),
    BFN("_deflate", b_deflate),
    BFN("_deflateEnd", b_deflateEnd),
    BFN("_deflateReset", b_deflateReset),
    BFN("_deflateSetDictionary", b_deflateSetDictionary),
    BFN("_deflateParams", b_deflateParams),
    BFN("_inflateReset2", b_inflateReset2),
    BFN("_inflateResetKeep", b_inflateResetKeep),
    BFN("_deflateResetKeep", b_deflateResetKeep),
    BFN("_inflateUndermine", b_inflateUndermine),
    BFN("_inflateValidate", b_inflateValidate),
    BFN("_inflateMark", b_inflateMark),
    BFN("_inflateCodesUsed", b_inflateCodesUsed),
    BFN("_deflatePending", b_deflatePending),
    BFN("_deflateGetDictionary", b_deflateGetDictionary),
    BFN("_inflateGetDictionary", b_inflateGetDictionary),
    BFN("_gzclose_r", b_gzclose_r),
    BFN("_gzclose_w", b_gzclose_w),
    BFN("_gzbuffer", b_gzbuffer),
    BFN("_gzoffset", b_gzoffset),
    BFN("_gzfread", b_gzfread),
    BFN("_gzfwrite", b_gzfwrite),
    BFN("_gzgetc_", b_gzgetc),
    BFN("_deflateBound", b_deflateBound),
    BFN("_crc32", b_crc32),
    BFN("_adler32", b_adler32),
    BFN("_compress", b_compress),
    BFN("_compress2", b_compress2),
    BFN("_compressBound", b_compressBound),
    BFN("_uncompress", b_uncompress),
    BFN("_zlibVersion", b_zlibVersion),
    BFN("_zError", b_zError),
};

void bridge_zlib_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
