#include <CoreServices/CoreServices.h>

#include "cf.h"
#include "cfm.h"
#include "handles.h"
#include "../log.h"

#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

static void *opaque(uint32_t handle)
{
    return handle && handle_is(handle) ? handle_host(handle) : NULL;
}

static void out_word(uint32_t address, uint64_t value)
{
    if (address) gw32(address, (uint32_t)value);
}

static ByteOffset *offsets_in(uint32_t guest, uint32_t count)
{
    if (!guest || !count) return NULL;
    ByteOffset *a = calloc(count, sizeof(*a));
    for (uint32_t k = 0; k < count; ++k) a[k] = gr32(guest + 4 * k);
    return a;
}

static void offsets_out(uint32_t guest, const ByteOffset *a, ItemCount n)
{
    for (ItemCount k = 0; guest && a && k < n; ++k) gw32(guest + 4 * (uint32_t)k, (uint32_t)a[k]);
}

static void store_handle(uint32_t out, OSStatus err, const void *host)
{
    if (out) gw32(out, err == noErr && host ? handle_for_opaque(host) : 0);
}

BRIDGE(b_CreateTextToUnicodeInfo)
{
    TextToUnicodeInfo info = NULL;
    if (!A(c, 0) || !A(c, 1)) FAIL(c, paramErr);
    OSStatus err = CreateTextToUnicodeInfo(AP(c, 0), &info);
    store_handle(A(c, 1), err, info);
    R32(c, (uint32_t)err);
}

BRIDGE(b_CreateTextToUnicodeInfoByEncoding)
{
    TextToUnicodeInfo info = NULL;
    if (!A(c, 1)) FAIL(c, paramErr);
    OSStatus err = CreateTextToUnicodeInfoByEncoding(A(c, 0), &info);
    store_handle(A(c, 1), err, info);
    R32(c, (uint32_t)err);
}

BRIDGE(b_CreateUnicodeToTextRunInfo)
{
    UnicodeToTextRunInfo info = NULL;
    if (!A(c, 2)) FAIL(c, paramErr);
    OSStatus err = CreateUnicodeToTextRunInfo(A(c, 0), AP(c, 1), &info);
    store_handle(A(c, 2), err, info);
    R32(c, (uint32_t)err);
}

BRIDGE(b_CreateUnicodeToTextRunInfoByEncoding)
{
    UnicodeToTextRunInfo info = NULL;
    if (!A(c, 2)) FAIL(c, paramErr);
    OSStatus err = CreateUnicodeToTextRunInfoByEncoding(A(c, 0), AP(c, 1), &info);
    store_handle(A(c, 2), err, info);
    R32(c, (uint32_t)err);
}

BRIDGE(b_CreateUnicodeToTextRunInfoByScriptCode)
{
    UnicodeToTextRunInfo info = NULL;
    if (!A(c, 2)) FAIL(c, paramErr);
    OSStatus err = CreateUnicodeToTextRunInfoByScriptCode(A(c, 0), AP(c, 1), &info);
    store_handle(A(c, 2), err, info);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ChangeTextToUnicodeInfo)
{
    TextToUnicodeInfo info = opaque(A(c, 0));
    if (!info || !A(c, 1)) FAIL(c, paramErr);
    R32(c, (uint32_t)ChangeTextToUnicodeInfo(info, AP(c, 1)));
}

static void dispose(struct gcall *c, int run)
{
    uint32_t cell = A(c, 0);
    uint32_t handle = cell ? gr32(cell) : 0;
    void *info = opaque(handle);
    if (!info) FAIL(c, paramErr);
    handle_detach(handle);
    OSStatus err = run ? DisposeUnicodeToTextRunInfo((UnicodeToTextRunInfo *)&info) : DisposeTextToUnicodeInfo((TextToUnicodeInfo *)&info);
    if (err == noErr) {
        handle_drop(handle);
        gw32(cell, 0);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_DisposeTextToUnicodeInfo) { dispose(c, 0); }
BRIDGE(b_DisposeUnicodeToTextRunInfo) { dispose(c, 1); }

BRIDGE(b_ResetTextToUnicodeInfo)
{
    TextToUnicodeInfo info = opaque(A(c, 0));
    if (!info) FAIL(c, paramErr);
    R32(c, (uint32_t)ResetTextToUnicodeInfo(info));
}

BRIDGE(b_ResetUnicodeToTextRunInfo)
{
    UnicodeToTextRunInfo info = opaque(A(c, 0));
    if (!info) FAIL(c, paramErr);
    R32(c, (uint32_t)ResetUnicodeToTextRunInfo(info));
}

BRIDGE(b_ConvertFromTextToUnicode)
{
    TextToUnicodeInfo info = opaque(A(c, 0));
    if (!info) FAIL(c, paramErr);
    uint32_t n = A(c, 4);
    ByteOffset *in = offsets_in(A(c, 5), n);
    ByteOffset *out = n && A(c, 7) ? calloc(n, sizeof(*out)) : NULL;
    ItemCount out_count = 0;
    ByteCount read = 0, length = 0;
    OSStatus err = ConvertFromTextToUnicode(info, A(c, 1), AP(c, 2), A(c, 3), in ? n : 0, in, A(c, 6) ? &out_count : NULL, out,
                                            A(c, 8), &read, &length, AP(c, 11));
    offsets_out(A(c, 7), out, out_count < n ? out_count : n);
    out_word(A(c, 6), out_count);
    out_word(A(c, 9), read);
    out_word(A(c, 10), length);
    free(in);
    free(out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ConvertFromPStringToUnicode)
{
    TextToUnicodeInfo info = opaque(A(c, 0));
    if (!info) FAIL(c, paramErr);
    ByteCount length = 0;
    OSStatus err = ConvertFromPStringToUnicode(info, AP(c, 1), A(c, 2), &length, AP(c, 4));
    out_word(A(c, 3), length);
    R32(c, (uint32_t)err);
}

static void unicode_to_runs(struct gcall *c, int scripts)
{
    UnicodeToTextRunInfo info = opaque(A(c, 0));
    if (!info) FAIL(c, paramErr);
    uint32_t n = A(c, 4), max_runs = A(c, 12);
    ByteOffset *in = offsets_in(A(c, 5), n);
    ByteOffset *out = n && A(c, 7) ? calloc(n, sizeof(*out)) : NULL;
    ItemCount out_count = 0, run_count = 0;
    ByteCount read = 0, length = 0;
    void *runs = max_runs && A(c, 14) ? calloc(max_runs, scripts ? sizeof(ScriptCodeRun) : sizeof(TextEncodingRun)) : NULL;
    OSStatus err;
    if (scripts)
        err = ConvertFromUnicodeToScriptCodeRun(info, A(c, 1), AP(c, 2), A(c, 3), in ? n : 0, in, A(c, 6) ? &out_count : NULL, out,
                                                A(c, 8), &read, &length, AP(c, 11), runs ? max_runs : 0, &run_count, runs);
    else
        err = ConvertFromUnicodeToTextRun(info, A(c, 1), AP(c, 2), A(c, 3), in ? n : 0, in, A(c, 6) ? &out_count : NULL, out,
                                          A(c, 8), &read, &length, AP(c, 11), runs ? max_runs : 0, &run_count, runs);
    offsets_out(A(c, 7), out, out_count < n ? out_count : n);
    for (ItemCount k = 0; runs && k < run_count && k < max_runs; ++k) {
        uint32_t g = A(c, 14) + (scripts ? 6 : 8) * (uint32_t)k;
        if (scripts) {
            const ScriptCodeRun *r = &((const ScriptCodeRun *)runs)[k];
            gw32(g, (uint32_t)r->offset);
            gw16(g + 4, (uint16_t)r->script);
        } else {
            const TextEncodingRun *r = &((const TextEncodingRun *)runs)[k];
            gw32(g, (uint32_t)r->offset);
            gw32(g + 4, r->textEncoding);
        }
    }
    out_word(A(c, 6), out_count);
    out_word(A(c, 9), read);
    out_word(A(c, 10), length);
    out_word(A(c, 13), run_count);
    free(in);
    free(out);
    free(runs);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ConvertFromUnicodeToTextRun) { unicode_to_runs(c, 0); }
BRIDGE(b_ConvertFromUnicodeToScriptCodeRun) { unicode_to_runs(c, 1); }

BRIDGE(b_CountUnicodeMappings)
{
    ItemCount n = 0;
    OSStatus err = CountUnicodeMappings(A(c, 0), AP(c, 1), &n);
    out_word(A(c, 2), n);
    R32(c, (uint32_t)err);
}

BRIDGE(b_QueryUnicodeMappings)
{
    ItemCount n = 0;
    OSStatus err = QueryUnicodeMappings(A(c, 0), AP(c, 1), A(c, 2), &n, AP(c, 4));
    out_word(A(c, 3), n);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TruncateForTextToUnicode)
{
    TextToUnicodeInfo info = opaque(A(c, 0));
    if (!info) FAIL(c, paramErr);
    ByteCount n = 0;
    OSStatus err = TruncateForTextToUnicode(info, A(c, 1), AP(c, 2), A(c, 3), &n);
    out_word(A(c, 4), n);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TruncateForUnicodeToText)
{
    UnicodeToTextInfo info = opaque(A(c, 0));
    if (!info) FAIL(c, paramErr);
    ByteCount n = 0;
    OSStatus err = TruncateForUnicodeToText(info, A(c, 1), AP(c, 2), A(c, 3), A(c, 4), &n);
    out_word(A(c, 5), n);
    R32(c, (uint32_t)err);
}

struct fallback {
    UnicodeToTextRunInfo info;
    uint32_t function;
    uint32_t data;
    struct fallback *next;
};

static struct fallback *fallbacks;
static pthread_mutex_t fallback_lock = PTHREAD_MUTEX_INITIALIZER;

static OSStatus fallback_trampoline(UniChar *source, ByteCount source_length, ByteCount *source_used, TextPtr dest,
                                    ByteCount dest_length, ByteCount *dest_used, LogicalAddress info,
                                    ConstUnicodeMappingPtr mapping)
{
    struct fallback *f = info;
    uint32_t g = gcalloc(1, (size_t)source_length + (size_t)dest_length + 8 + 12 + 8);
    uint32_t src = g, dst = src + (uint32_t)source_length, counts = dst + (uint32_t)dest_length, map = counts + 8;
    if (source_length) memcpy(g2h(src), source, source_length);
    if (mapping) memcpy(g2h(map), mapping, 12);
    const uint32_t args[] = {src, (uint32_t)source_length, counts, dst, (uint32_t)dest_length, counts + 4, f->data, mapping ? map : 0};
    OSStatus err = (OSStatus)(int32_t)(uint32_t)cpu_call(f->function, args, 8);
    uint32_t used = gr32(counts), wrote = gr32(counts + 4);
    if (wrote > dest_length) wrote = (uint32_t)dest_length;
    if (dest && wrote) memcpy(dest, g2h(dst), wrote);
    if (source_used) *source_used = used;
    if (dest_used) *dest_used = wrote;
    gfree(g);
    return err;
}

BRIDGE(b_SetFallbackUnicodeToTextRun)
{
    UnicodeToTextRunInfo info = opaque(A(c, 0));
    if (!info) FAIL(c, paramErr);
    if (!A(c, 1)) {
        R32(c, (uint32_t)SetFallbackUnicodeToTextRun(info, NULL, A(c, 2), NULL));
        return;
    }
    pthread_mutex_lock(&fallback_lock);
    struct fallback *f = fallbacks;
    while (f && f->info != info) f = f->next;
    if (!f) {
        f = calloc(1, sizeof(*f));
        f->info = info;
        f->next = fallbacks;
        fallbacks = f;
    }
    f->function = A(c, 1);
    f->data = A(c, 3);
    pthread_mutex_unlock(&fallback_lock);
    R32(c, (uint32_t)SetFallbackUnicodeToTextRun(info, fallback_trampoline, A(c, 2), f));
}

static void runs_out(uint32_t guest, const TextEncodingRun *runs, ItemCount n)
{
    for (ItemCount k = 0; guest && k < n; ++k) {
        gw32(guest + 8 * (uint32_t)k, (uint32_t)runs[k].offset);
        gw32(guest + 8 * (uint32_t)k + 4, runs[k].textEncoding);
    }
}

BRIDGE(b_TECConvertTextToMultipleEncodings)
{
    TECObjectRef tec = opaque(A(c, 0));
    if (!tec) FAIL(c, paramErr);
    uint32_t max = A(c, 8);
    TextEncodingRun *runs = max && A(c, 7) ? calloc(max, sizeof(*runs)) : NULL;
    ByteCount in = 0, out = 0;
    ItemCount n = 0;
    OSStatus err = TECConvertTextToMultipleEncodings(tec, AP(c, 1), A(c, 2), &in, AP(c, 4), A(c, 5), &out, runs, runs ? max : 0, &n);
    runs_out(A(c, 7), runs, n < max ? n : max);
    out_word(A(c, 3), in);
    out_word(A(c, 6), out);
    out_word(A(c, 9), n);
    free(runs);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TECFlushMultipleEncodings)
{
    TECObjectRef tec = opaque(A(c, 0));
    if (!tec) FAIL(c, paramErr);
    uint32_t max = A(c, 5);
    TextEncodingRun *runs = max && A(c, 4) ? calloc(max, sizeof(*runs)) : NULL;
    ByteCount out = 0;
    ItemCount n = 0;
    OSStatus err = TECFlushMultipleEncodings(tec, AP(c, 1), A(c, 2), &out, runs, runs ? max : 0, &n);
    runs_out(A(c, 4), runs, n < max ? n : max);
    out_word(A(c, 3), out);
    out_word(A(c, 6), n);
    free(runs);
    R32(c, (uint32_t)err);
}

static ItemCount *counts_in(uint32_t guest, uint32_t n)
{
    ItemCount *a = calloc(n ? n : 1, sizeof(*a));
    for (uint32_t k = 0; guest && k < n; ++k) a[k] = gr32(guest + 4 * k);
    return a;
}

static void counts_out(uint32_t guest, const ItemCount *a, uint32_t n)
{
    for (uint32_t k = 0; guest && k < n; ++k) gw32(guest + 4 * k, (uint32_t)a[k]);
}

BRIDGE(b_TECSniffTextEncoding)
{
    TECSnifferObjectRef sniffer = opaque(A(c, 0));
    if (!sniffer) FAIL(c, paramErr);
    uint32_t errs = A(c, 6), features = A(c, 8);
    ItemCount *e = counts_in(A(c, 5), errs), *f = counts_in(A(c, 7), features);
    OSStatus err = TECSniffTextEncoding(sniffer, AP(c, 1), A(c, 2), AP(c, 3), A(c, 4), A(c, 5) ? e : NULL, errs, A(c, 7) ? f : NULL,
                                        features);
    counts_out(A(c, 5), e, errs);
    counts_out(A(c, 7), f, features);
    free(e);
    free(f);
    R32(c, (uint32_t)err);
}

BRIDGE(b_TECGetInfo)
{
    if (!A(c, 0)) FAIL(c, paramErr);
    TECInfoHandle info = NULL;
    OSStatus err = TECGetInfo(&info);
    if (err != noErr || !info || !*info) {
        gw32(A(c, 0), 0);
        R32(c, (uint32_t)(err ? err : memFullErr));
        return;
    }
    Size size = GetHandleSize((Handle)info);
    uint32_t h = s32_handle_new((uint32_t)size, 0);
    if (h) memcpy(g2h(gr32(h)), *info, (size_t)size);
    DisposeHandle((Handle)info);
    gw32(A(c, 0), h);
    R32(c, h ? noErr : (uint32_t)memFullErr);
}

BRIDGE(b_UCFindTextBreak)
{
    TextBreakLocatorRef locator = opaque(A(c, 0));
    UniCharArrayOffset offset = 0;
    OSStatus err = UCFindTextBreak(locator, A(c, 1), A(c, 2), AP(c, 3), A(c, 4), A(c, 5), &offset);
    out_word(A(c, 6), offset);
    R32(c, (uint32_t)err);
}

struct lookup {
    uint32_t function;
    uint32_t list;
    uint32_t refcon;
};

static Boolean lookup_trampoline(UInt32 index, void *list, void *refcon, CFStringRef *out, UCTypeSelectOptions *options)
{
    struct lookup *l = refcon;
    uint32_t g = gcalloc(1, 8);
    gw16(g + 4, options ? *options : 0);
    const uint32_t args[] = {index, l->list, l->refcon, g, g + 4};
    Boolean ok = (cpu_call(l->function, args, 5) & 0xff) != 0;
    if (out) *out = s32_cf_from_guest(gr32(g));
    if (options) *options = gr16(g + 4);
    gfree(g);
    return ok;
}

BRIDGE(b_UCTypeSelectFindItem)
{
    UCTypeSelectRef ref = opaque(A(c, 0));
    if (!ref || !A(c, 4)) FAIL(c, paramErr);
    struct lookup l = {A(c, 4), A(c, 2), A(c, 3)};
    UInt32 closest = 0;
    OSStatus err = UCTypeSelectFindItem(ref, A(c, 1), (void *)(uintptr_t)l.list, &l, lookup_trampoline, &closest);
    out_word(A(c, 5), closest);
    R32(c, (uint32_t)err);
}

BRIDGE(b_UCTypeSelectWalkList)
{
    UCTypeSelectRef ref = opaque(A(c, 0));
    if (!ref || !A(c, 6)) FAIL(c, paramErr);
    struct lookup l = {A(c, 6), A(c, 4), A(c, 5)};
    UInt32 closest = 0;
    OSStatus err = UCTypeSelectWalkList(ref, s32_cf_from_guest(A(c, 1)), (UCTSWalkDirection)A(c, 2), A(c, 3),
                                        (void *)(uintptr_t)l.list, &l, lookup_trampoline, &closest);
    out_word(A(c, 7), closest);
    R32(c, (uint32_t)err);
}

BRIDGE(b_LocaleOperationGetLocales)
{
    uint32_t max = A(c, 1);
    LocaleAndVariant *list = max && A(c, 3) ? calloc(max, sizeof(*list)) : NULL;
    ItemCount n = 0;
    OSStatus err = LocaleOperationGetLocales(A(c, 0), list ? max : 0, &n, list);
    for (ItemCount k = 0; list && k < n && k < max; ++k) {
        gw32(A(c, 3) + 8 * (uint32_t)k, handle_for_opaque(list[k].locale));
        gw32(A(c, 3) + 8 * (uint32_t)k + 4, list[k].opVariant);
    }
    out_word(A(c, 2), n);
    free(list);
    R32(c, (uint32_t)err);
}

static const struct bridge_def defs[] = {
    BFN("_CreateTextToUnicodeInfo", b_CreateTextToUnicodeInfo),
    BFN("_CreateTextToUnicodeInfoByEncoding", b_CreateTextToUnicodeInfoByEncoding),
    BFN("_CreateUnicodeToTextRunInfo", b_CreateUnicodeToTextRunInfo),
    BFN("_CreateUnicodeToTextRunInfoByEncoding", b_CreateUnicodeToTextRunInfoByEncoding),
    BFN("_CreateUnicodeToTextRunInfoByScriptCode", b_CreateUnicodeToTextRunInfoByScriptCode),
    BFN("_ChangeTextToUnicodeInfo", b_ChangeTextToUnicodeInfo),
    BFN("_DisposeTextToUnicodeInfo", b_DisposeTextToUnicodeInfo),
    BFN("_DisposeUnicodeToTextRunInfo", b_DisposeUnicodeToTextRunInfo),
    BFN("_ResetTextToUnicodeInfo", b_ResetTextToUnicodeInfo),
    BFN("_ResetUnicodeToTextRunInfo", b_ResetUnicodeToTextRunInfo),
    BFN("_ConvertFromTextToUnicode", b_ConvertFromTextToUnicode),
    BFN("_ConvertFromPStringToUnicode", b_ConvertFromPStringToUnicode),
    BFN("_ConvertFromUnicodeToTextRun", b_ConvertFromUnicodeToTextRun),
    BFN("_ConvertFromUnicodeToScriptCodeRun", b_ConvertFromUnicodeToScriptCodeRun),
    BFN("_CountUnicodeMappings", b_CountUnicodeMappings),
    BFN("_QueryUnicodeMappings", b_QueryUnicodeMappings),
    BFN("_TruncateForTextToUnicode", b_TruncateForTextToUnicode),
    BFN("_TruncateForUnicodeToText", b_TruncateForUnicodeToText),
    BFN("_SetFallbackUnicodeToTextRun", b_SetFallbackUnicodeToTextRun),
    BFN("_TECConvertTextToMultipleEncodings", b_TECConvertTextToMultipleEncodings),
    BFN("_TECFlushMultipleEncodings", b_TECFlushMultipleEncodings),
    BFN("_TECSniffTextEncoding", b_TECSniffTextEncoding),
    BFN("_TECGetInfo", b_TECGetInfo),
    BFN("_UCFindTextBreak", b_UCFindTextBreak),
    BFN("_UCTypeSelectFindItem", b_UCTypeSelectFindItem),
    BFN("_UCTypeSelectWalkList", b_UCTypeSelectWalkList),
    BFN("_LocaleOperationGetLocales", b_LocaleOperationGetLocales),
};

void unicode_converter_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
