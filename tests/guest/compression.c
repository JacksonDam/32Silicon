// target: 10.11
// libcompression: whole buffers and streams.
#include <compression.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const struct { const char *name; compression_algorithm which; } all[] = {
    {"lzfse", COMPRESSION_LZFSE}, {"lz4", COMPRESSION_LZ4}, {"zlib", COMPRESSION_ZLIB}, {"lzma", COMPRESSION_LZMA},
};

int main(void)
{
    static uint8_t text[60000], packed[70000], back[70000];
    for (size_t k = 0; k < sizeof(text); ++k) text[k] = (uint8_t)("all the same words "[k % 19] + (k / 5000) % 3);
    for (int a = 0; a < 4; ++a) {
        void *room = malloc(compression_encode_scratch_buffer_size(all[a].which) + 1);
        size_t n = compression_encode_buffer(packed, sizeof(packed), text, sizeof(text), room, all[a].which);
        free(room);
        room = malloc(compression_decode_scratch_buffer_size(all[a].which) + 1);
        size_t m = compression_decode_buffer(back, sizeof(back), packed, n, room, all[a].which);
        free(room);
        printf("%s smaller %d, back %d %d\n", all[a].name, n > 0 && n < 10000, (int)m, !memcmp(back, text, sizeof(text)));

        compression_stream s;
        memset(&s, 0x55, sizeof(s));
        printf("  start %d", compression_stream_init(&s, COMPRESSION_STREAM_ENCODE, all[a].which));
        s.src_ptr = text;
        s.src_size = 25000;
        s.dst_ptr = packed;
        s.dst_size = sizeof(packed);
        printf(" some %d left %d", compression_stream_process(&s, 0), (int)s.src_size);
        s.src_ptr = text + 25000;
        s.src_size = sizeof(text) - 25000;
        printf(" rest %d", compression_stream_process(&s, COMPRESSION_STREAM_FINALIZE));
        n = sizeof(packed) - s.dst_size;
        printf(" left %d agree %d", (int)s.src_size, s.dst_ptr == packed + n && s.src_ptr == text + sizeof(text));
        printf(" end %d\n", compression_stream_destroy(&s));

        printf("  start %d", compression_stream_init(&s, COMPRESSION_STREAM_DECODE, all[a].which));
        s.src_ptr = packed;
        s.src_size = n;
        size_t got = 0;
        int status = COMPRESSION_STATUS_OK, rounds = 0;
        while (status == COMPRESSION_STATUS_OK && ++rounds < 1000) {
            s.dst_ptr = back + got;
            s.dst_size = 7000;
            status = compression_stream_process(&s, COMPRESSION_STREAM_FINALIZE);
            got += 7000 - s.dst_size;
        }
        printf(" status %d several %d", status, rounds > 5);
        printf(" back %d %d end %d\n", (int)got, !memcmp(back, text, sizeof(text)), compression_stream_destroy(&s));
    }
    return 0;
}
