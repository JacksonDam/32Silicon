// target: 10.13
// XPC objects, compression streams and filters where Foundation's objects were, again and again: all work, and none takes a new
// address each time.
#include <Accelerate/Accelerate.h>
#import <Foundation/Foundation.h>
#include <compression.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <xpc/xpc.h>

enum { ROUNDS = 60, OBJECTS = 1000, PLACES = 1 << 18 };

static uintptr_t places[PLACES];
static int found;

static void note(const void *object)
{
    const uintptr_t at = (uintptr_t)object;
    uint32_t k = (uint32_t)(at >> 4) * 2654435761u >> 14;
    while (places[k] && places[k] != at) k = (k + 1) % PLACES;
    found += !places[k];
    places[k] = at;
}

static void foundation(void)
{
    NSAutoreleasePool *pool = [[NSAutoreleasePool alloc] init];
    for (int k = 0; k < 2 * OBJECTS; ++k) {
        NSString *text = [NSString stringWithFormat:@"some string number %d", k];
        NSMutableArray *array = [NSMutableArray arrayWithObject:text];
        NSDictionary *dictionary = [NSDictionary dictionaryWithObject:array forKey:@"key"];
        [[array objectAtIndex:0] uppercaseString];
        [dictionary count];
    }
    [pool drain];
}

static int xpc(void)
{
    static xpc_object_t all[OBJECTS];
    int wrong = 0;
    char text[64];
    for (int k = 0; k < OBJECTS; ++k) {
        snprintf(text, sizeof(text), "text number %d", k);
        all[k] = k % 4 == 0 ? xpc_dictionary_create(NULL, NULL, 0) : k % 4 == 1 ? xpc_array_create(NULL, 0) : k % 4 == 2 ? xpc_string_create(text) : xpc_data_create(text, sizeof(text));
        note(all[k]);
        if (k % 4 == 0) xpc_dictionary_set_string(all[k], "a", text);
        if (k % 4 == 1) xpc_array_set_string(all[k], XPC_ARRAY_APPEND, text);
    }
    for (int k = 0; k < OBJECTS; ++k) {
        snprintf(text, sizeof(text), "text number %d", k);
        const char *got = k % 4 == 0 ? xpc_dictionary_get_string(all[k], "a") : k % 4 == 1 ? xpc_array_get_string(all[k], 0) : k % 4 == 2 ? xpc_string_get_string_ptr(all[k]) : xpc_data_get_bytes_ptr(all[k]);
        wrong += !got || strcmp(got, text);
        xpc_release(all[k]);
    }
    return wrong;
}

static int streams(void)
{
    int wrong = 0;
    for (int k = 0; k < 20; ++k) {
        compression_stream s;
        uint8_t in[16] = "some text", out[256], back[16];
        wrong += compression_stream_init(&s, COMPRESSION_STREAM_ENCODE, COMPRESSION_ZLIB) != COMPRESSION_STATUS_OK;
        s.src_ptr = in;
        s.src_size = sizeof(in);
        s.dst_ptr = out;
        s.dst_size = sizeof(out);
        wrong += compression_stream_process(&s, COMPRESSION_STREAM_FINALIZE) != COMPRESSION_STATUS_END;
        wrong += compression_decode_buffer(back, sizeof(back), out, sizeof(out) - s.dst_size, NULL, COMPRESSION_ZLIB) != sizeof(back) || memcmp(back, in, sizeof(in));
        compression_stream_destroy(&s);
    }
    return wrong;
}

static int filters(void)
{
    int wrong = 0;
    for (int k = 0; k < 20; ++k) {
        const double coefficients[5] = {1, 0, 0, 0, 0};
        float in[4] = {1, 2, 3, 4}, out[4] = {0};
        const float *from[1] = {in};
        float *to[1] = {out};
        vDSP_biquadm_Setup setup = vDSP_biquadm_CreateSetup(coefficients, 1, 1);
        vDSP_biquadm(setup, from, 1, to, 1, 4);
        wrong += memcmp(in, out, sizeof(in)) != 0;
        vDSP_biquadm_DestroySetup(setup);
    }
    return wrong;
}

int main(void)
{
    int objects = 0, streaming = 0, filtering = 0;
    for (int round = 0; round < ROUNDS; ++round) {
        foundation();
        objects += xpc();
        streaming += streams();
        filtering += filters();
    }
    printf("wrong: %d objects, %d streams, %d filters\n", objects, streaming, filtering);
    printf("addresses used again: %s\n", found < ROUNDS * OBJECTS / 3 ? "yes" : "no");
    return 0;
}
