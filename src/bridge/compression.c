#include "bridge.h"
#include "handles.h"

#include <compression.h>
#include <stdlib.h>

/* The program's stream has 32-bit pointers and sizes; its last word keeps the host's stream. */
enum { TO, TO_SIZE, FROM, FROM_SIZE, STATE };

static compression_stream *stream_at(uint32_t address)
{
    const uint32_t handle = address ? gr32(address + 4 * STATE) : 0;
    return handle_is_opaque(handle) ? handle_host(handle) : NULL;
}

BRIDGE(b_compression_encode_scratch_buffer_size) { R32(c, (uint32_t)compression_encode_scratch_buffer_size(A(c, 0))); }
BRIDGE(b_compression_decode_scratch_buffer_size) { R32(c, (uint32_t)compression_decode_scratch_buffer_size(A(c, 0))); }
BRIDGE(b_compression_encode_buffer) { R32(c, (uint32_t)compression_encode_buffer(AP(c, 0), A(c, 1), AP(c, 2), A(c, 3), AP(c, 4), A(c, 5))); }
BRIDGE(b_compression_decode_buffer) { R32(c, (uint32_t)compression_decode_buffer(AP(c, 0), A(c, 1), AP(c, 2), A(c, 3), AP(c, 4), A(c, 5))); }

BRIDGE(b_compression_stream_init)
{
    compression_stream *s = calloc(1, sizeof(*s));
    const compression_status status = s ? compression_stream_init(s, A(c, 1), A(c, 2)) : COMPRESSION_STATUS_ERROR;
    if (status == COMPRESSION_STATUS_OK) gw32(A(c, 0) + 4 * STATE, handle_for_opaque(s));
    else free(s);
    R32(c, (uint32_t)status);
}

BRIDGE(b_compression_stream_process)
{
    const uint32_t g = A(c, 0);
    compression_stream *s = stream_at(g);
    if (!s) {
        R32(c, (uint32_t)COMPRESSION_STATUS_ERROR);
        return;
    }
    const uint32_t to = gr32(g + 4 * TO), to_size = gr32(g + 4 * TO_SIZE), from = gr32(g + 4 * FROM), from_size = gr32(g + 4 * FROM_SIZE);
    s->dst_ptr = gp(to);
    s->dst_size = to_size;
    s->src_ptr = gp(from);
    s->src_size = from_size;
    const compression_status status = compression_stream_process(s, (int)A(c, 1));
    gw32(g + 4 * TO, to + (to_size - (uint32_t)s->dst_size));
    gw32(g + 4 * TO_SIZE, (uint32_t)s->dst_size);
    gw32(g + 4 * FROM, from + (from_size - (uint32_t)s->src_size));
    gw32(g + 4 * FROM_SIZE, (uint32_t)s->src_size);
    R32(c, (uint32_t)status);
}

BRIDGE(b_compression_stream_destroy)
{
    compression_stream *s = stream_at(A(c, 0));
    if (!s) {
        R32(c, (uint32_t)COMPRESSION_STATUS_ERROR);
        return;
    }
    handle_drop(gr32(A(c, 0) + 4 * STATE));
    gw32(A(c, 0) + 4 * STATE, 0);
    R32(c, (uint32_t)compression_stream_destroy(s));
    free(s);
}

static const struct bridge_def defs[] = {
#define D(name) BFN("_" #name, b_##name)
    D(compression_encode_scratch_buffer_size), D(compression_decode_scratch_buffer_size), D(compression_encode_buffer), D(compression_decode_buffer),
    D(compression_stream_init), D(compression_stream_process), D(compression_stream_destroy),
};

void bridge_compression_register(void) { bridge_register(defs, sizeof(defs) / sizeof(defs[0])); }
