#include <ApplicationServices/ApplicationServices.h>

#include "bridge.h"
#include "cf.h"
#include "colorsync.h"
#include "handles.h"
#include "printing.h"
#include "qd_internal.h"
#include "window.h"
#include "../log.h"

#include <math.h>
#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum { K_ANY, K_SESSION, K_FORMAT, K_SETTINGS, K_PRINTER, K_PAPER, K_PRESET, K_SERVER, K_DIALOG };
enum { S_IDLE, S_DOCUMENT, S_PAGE };
enum { BUCKETS = 256, TPRINT_SIZE = 120, PAGE_MAX = 9999, GUEST_LANGUAGE_INFO = 99, GUEST_VERSREC = 518 };
enum { QD_PIXELS_PER_POINT = 4, QD_IMAGE_BYTES = 128 << 20, SOURCE_PROFILE = 'srcp' };

#define PR_MAGIC 0x5072696e74526563ull
#define RES_KEY CFSTR("com.32silicon.PMDrawingResolution")
#define PROFILE_KEY CFSTR("com.32silicon.PMSourceProfile")

int qd_picture_part_to_cg(CGContextRef ctx, CGRect rect, const uint8_t *bytes, size_t size, int width, int height,
                          const int part[4]);
CGContextRef qd_begin_page_context(uint32_t port);

struct pr_session {
    int state;
    int cg_context;
    OSStatus error;
    int job_cg;
    int host_job;
    PMPrintSettings job_ps;
    PMPageFormat job_pf;
    PMResolution job_res;
    CGContextRef pdf;
    CGContextRef page;
    CFURLRef preview;
    double paper_w, paper_h;
    PMRect page_rect, paper_rect;
    double scale;
    uint32_t port;
    int lent;
    CGAffineTransform lent_matrix;
    struct pr_session *next_port;
    int colorsync;
    int use_sheets;
    uint32_t sheet_window;
    uint32_t sheet_done;
    CFStringRef presets;
    struct pr *print_dialog;
    struct pr *setup_dialog;
    struct pr *dialogs;
};

struct pr {
    uint64_t magic;
    int kind;
    void *host;
    uint32_t guest;
    int32_t count;
    PMResolution res;
    int not_custom;
    PMPrinter printer;
    CFStringRef name;
    CFArrayRef host_papers;
    CFArrayRef papers;
    struct pr_session *s;
    uint32_t dialog;
    uint32_t item_proc;
    uint32_t filter_proc;
    int accepted;
    int done;
    struct pr *sibling;
    struct pr *next;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct pr *buckets[BUCKETS];
static PMPrinter default_printer;

static void session_gone(struct pr *r);

static unsigned bucket_of(const void *host)
{
    uintptr_t v = (uintptr_t)host;
    return (unsigned)((v >> 4) ^ (v >> 12)) & (BUCKETS - 1);
}

static struct pr *find_locked(const void *host)
{
    for (struct pr *r = buckets[bucket_of(host)]; r; r = r->next)
        if (r->host == host) return r;
    return NULL;
}

static struct pr *adopt(int kind, const void *host, int owned)
{
    if (!host) return NULL;
    pthread_mutex_lock(&lock);
    struct pr *r = find_locked(host);
    if (r) {
        if (owned) ++r->count;
        pthread_mutex_unlock(&lock);
        return r;
    }
    r = calloc(1, sizeof(*r));
    if (!r) s32_fatal("out of memory for printing records");
    r->magic = PR_MAGIC;
    r->kind = kind;
    r->host = (void *)host;
    r->count = 1;
    r->res.hRes = r->res.vRes = 72;
    if (kind == K_SESSION) r->s = calloc(1, sizeof(*r->s));
    if (!owned && kind != K_DIALOG) PMRetain((PMObject)host);
    unsigned b = bucket_of(host);
    r->next = buckets[b];
    buckets[b] = r;
    r->guest = handle_for_opaque(r);
    pthread_mutex_unlock(&lock);
    return r;
}

static pthread_mutex_t port_lock = PTHREAD_MUTEX_INITIALIZER;
static struct pr_session *with_port;

static void forget_port(struct pr_session *s)
{
    pthread_mutex_lock(&port_lock);
    for (struct pr_session **link = &with_port; *link; link = &(*link)->next_port) {
        if (*link == s) {
            *link = s->next_port;
            break;
        }
    }
    pthread_mutex_unlock(&port_lock);
}

static void destroy(struct pr *r)
{
    pthread_mutex_lock(&lock);
    for (struct pr **p = &buckets[bucket_of(r->host)]; *p; p = &(*p)->next) {
        if (*p == r) {
            *p = r->next;
            break;
        }
    }
    pthread_mutex_unlock(&lock);
    handle_drop(r->guest);
    if (r->s) {
        for (struct pr *d = r->s->dialogs, *next; d; d = next) {
            next = d->sibling;
            destroy(d);
        }
        if (r->s->presets) CFRelease(r->s->presets);
        forget_port(r->s);
    }
    if (r->dialog) {
        uint32_t dispose = bridge_lookup("_DisposeDialog");
        if (dispose) cpu_call(dispose, &r->dialog, 1);
    }
    if (r->printer) PMRelease(r->printer);
    if (r->name) CFRelease(r->name);
    if (r->papers) CFRelease(r->papers);
    free(r->s);
    r->magic = 0;
    free(r);
}

static struct pr *rec_of(uint32_t guest, int kind)
{
    if (!guest || !handle_is(guest)) return NULL;
    struct pr *r = handle_host(guest);
    if (!r || r->magic != PR_MAGIC || r->guest != guest) return NULL;
    return kind && r->kind != kind ? NULL : r;
}

static void *host_of(const struct gcall *c, unsigned i, int kind)
{
    struct pr *r = rec_of(A(c, i), kind);
    return r ? r->host : NULL;
}

/* for the methods of AppKit that share these objects */
uint32_t s32_print_object(int kind, const void *host)
{
    struct pr *r = adopt(kind, host, 0);
    return r ? r->guest : 0;
}

void *s32_print_host_object(uint32_t guest)
{
    struct pr *r = rec_of(guest, 0);
    return r ? r->host : NULL;
}

#define SESSION(i) ((PMPrintSession)host_of(c, i, K_SESSION))
#define FORMAT(i) ((PMPageFormat)host_of(c, i, K_FORMAT))
#define SETTINGS(i) ((PMPrintSettings)host_of(c, i, K_SETTINGS))
#define PRINTER(i) ((PMPrinter)host_of(c, i, K_PRINTER))
#define PAPER(i) ((PMPaper)host_of(c, i, K_PAPER))
#define PRESET(i) ((PMPreset)host_of(c, i, K_PRESET))
#define STR(i) ((CFStringRef)CFA(c, i))

static uint32_t guest_of(int kind, const void *host, int owned)
{
    struct pr *r = adopt(kind, host, owned);
    return r ? r->guest : 0;
}

static void put_guest(uint32_t out, int kind, const void *host, int owned)
{
    uint32_t g = guest_of(kind, host, owned);
    if (out) gw32(out, g);
}

static void put_cf(uint32_t out, CFTypeRef v)
{
    if (out) gw32(out, v ? s32_cf_to_guest(v) : 0);
}

static void put_cf_owned(uint32_t out, CFTypeRef v)
{
    if (out) gw32(out, v ? cf_give(v) : 0);
    else if (v) CFRelease(v);
}

static void put_rect(uint32_t out, const PMRect *r)
{
    memcpy(g2h(out), r, sizeof(*r));
}

static void get_rect(uint32_t in, PMRect *r)
{
    memcpy(r, g2h(in), sizeof(*r));
}

static void put_double(uint32_t out, double v)
{
    memcpy(g2h(out), &v, sizeof(v));
}

static int ok_args(struct gcall *c, int ok)
{
    if (!ok) R32(c, (uint32_t)kPMInvalidParameter);
    return ok;
}

static CFArrayRef guest_list(CFArrayRef host, int kind)
{
    CFIndex n = host ? CFArrayGetCount(host) : 0;
    uint32_t *words = calloc(n > 0 ? (size_t)n : 1, sizeof(*words));
    if (!words) s32_fatal("out of memory for printing records");
    for (CFIndex k = 0; k < n; ++k) words[k] = guest_of(kind, CFArrayGetValueAtIndex(host, k), 0);
    CFArrayRef list = cf_array_of_words(words, n);
    free(words);
    return list;
}

static PMPrinter generic_printer(void)
{
    static PMPrinter generic;
    pthread_mutex_lock(&lock);
    if (!generic) PMCreateGenericPrinter(&generic);
    pthread_mutex_unlock(&lock);
    return generic;
}

static void scale_rect(PMRect *r, PMResolution res)
{
    double h = res.hRes / 72.0, v = res.vRes / 72.0;
    r->top *= v;
    r->bottom *= v;
    r->left *= h;
    r->right *= h;
}

static int resolution_ok(PMResolution res)
{
    return res.hRes > 0 && res.vRes > 0 && res.hRes <= 1e5 && res.vRes <= 1e5;
}

static CFStringRef pascal_string(uint32_t p)
{
    if (!p || !gr8(p)) return NULL;
    return CFStringCreateWithBytes(NULL, g2h(p + 1), gr8(p), kCFStringEncodingMacRoman, false);
}

static void write_pascal(uint32_t out, CFStringRef s)
{
    uint8_t buf[256] = {0};
    if (s) {
        CFIndex used = 0;
        CFStringGetBytes(s, CFRangeMake(0, CFStringGetLength(s)), kCFStringEncodingMacRoman, '?', false, buf + 1, 255,
                         &used);
        buf[0] = (uint8_t)used;
    }
    memcpy(g2h(out), buf, (size_t)buf[0] + 1);
}

static CFStringRef extended_key(uint32_t id)
{
    return CFStringCreateWithFormat(NULL, NULL, CFSTR("com.32silicon.PMExtendedData.%08X"), id);
}

static int ascii_id(uint32_t id)
{
    for (int k = 0; k < 4; ++k) {
        uint8_t b = (uint8_t)(id >> (8 * k));
        if (b < 0x20 || b > 0x7f) return 0;
    }
    return 1;
}

static CFDataRef format_data(struct pr *f, PMDataFormat kind, OSStatus *err)
{
    CFDataRef data = NULL;
    *err = PMPageFormatCreateDataRepresentation(f->host, &data, kind);
    if (*err || !data) return NULL;
    CFPropertyListFormat seen = kCFPropertyListXMLFormat_v1_0;
    CFPropertyListRef plist = CFPropertyListCreateWithData(NULL, data, kCFPropertyListMutableContainers, &seen, NULL);
    if (plist && CFGetTypeID(plist) == CFDictionaryGetTypeID()) {
        CFNumberRef v[2] = {CFNumberCreate(NULL, kCFNumberDoubleType, &f->res.hRes),
                            CFNumberCreate(NULL, kCFNumberDoubleType, &f->res.vRes)};
        CFArrayRef pair = CFArrayCreate(NULL, (const void **)v, 2, &kCFTypeArrayCallBacks);
        CFDictionarySetValue((CFMutableDictionaryRef)plist, RES_KEY, pair);
        CFRelease(pair);
        CFRelease(v[0]);
        CFRelease(v[1]);
        CFDataRef out = CFPropertyListCreateData(NULL, plist, seen, 0, NULL);
        if (out) {
            CFRelease(data);
            data = out;
        }
    }
    if (plist) CFRelease(plist);
    return data;
}

static OSStatus format_from_data(CFDataRef data, uint32_t out)
{
    PMResolution res = {72, 72};
    CFDataRef use = data ? CFRetain(data) : NULL;
    CFPropertyListFormat seen = kCFPropertyListXMLFormat_v1_0;
    CFPropertyListRef plist = data ? CFPropertyListCreateWithData(NULL, data, kCFPropertyListMutableContainers, &seen, NULL)
                                   : NULL;
    if (plist && CFGetTypeID(plist) == CFDictionaryGetTypeID()) {
        CFArrayRef pair = CFDictionaryGetValue(plist, RES_KEY);
        if (pair && CFGetTypeID(pair) == CFArrayGetTypeID() && CFArrayGetCount(pair) == 2) {
            PMResolution got = {0, 0};
            CFNumberGetValue(CFArrayGetValueAtIndex(pair, 0), kCFNumberDoubleType, &got.hRes);
            CFNumberGetValue(CFArrayGetValueAtIndex(pair, 1), kCFNumberDoubleType, &got.vRes);
            if (resolution_ok(got)) res = got;
            CFDictionaryRemoveValue((CFMutableDictionaryRef)plist, RES_KEY);
            CFDataRef stripped = CFPropertyListCreateData(NULL, plist, seen, 0, NULL);
            if (stripped) {
                CFRelease(use);
                use = stripped;
            }
        }
    }
    if (plist) CFRelease(plist);
    PMPageFormat pf = NULL;
    OSStatus s = use ? PMPageFormatCreateWithDataRepresentation(use, &pf) : kPMInvalidParameter;
    if (use) CFRelease(use);
    if (s == noErr && pf) {
        struct pr *r = adopt(K_FORMAT, pf, 1);
        r->res = res;
        if (out) gw32(out, r->guest);
        return noErr;
    }
    if (pf) PMRelease(pf);
    if (out) gw32(out, 0);
    return s ? s : kPMInvalidParameter;
}

static OSStatus settings_from_data(CFDataRef data, uint32_t out)
{
    PMPrintSettings ps = NULL;
    OSStatus s = data ? PMPrintSettingsCreateWithDataRepresentation(data, &ps) : kPMInvalidParameter;
    if (s == noErr && ps) {
        put_guest(out, K_SETTINGS, ps, 1);
        return noErr;
    }
    if (ps) PMRelease(ps);
    if (out) gw32(out, 0);
    return s ? s : kPMInvalidParameter;
}

static uint32_t handle_with(CFDataRef data)
{
    uint32_t n = (uint32_t)CFDataGetLength(data), h = s32_handle_new(n, 0);
    if (h && n) memcpy(g2h(gr32(h)), CFDataGetBytePtr(data), n);
    return h;
}

static CFDataRef data_of_handle(uint32_t h)
{
    uint32_t n = s32_handle_size(h);
    return h && gr32(h) ? CFDataCreate(NULL, g2h(gr32(h)), n) : NULL;
}

static int file_path(CFURLRef url, char *path, size_t size)
{
    if (!url || CFGetTypeID(url) != CFURLGetTypeID()) return 0;
    CFStringRef scheme = CFURLCopyScheme(url);
    int file = scheme && CFStringCompare(scheme, CFSTR("file"), kCFCompareCaseInsensitive) == kCFCompareEqualTo;
    if (scheme) CFRelease(scheme);
    return file && CFURLGetFileSystemRepresentation(url, true, (UInt8 *)path, (CFIndex)size);
}

static OSStatus write_url(CFURLRef url, CFDataRef data)
{
    char path[1024];
    if (!file_path(url, path, sizeof(path))) return kPMInvalidParameter;
    FILE *f = fopen(path, "wb");
    if (!f) return ioErr;
    size_t n = (size_t)CFDataGetLength(data);
    int ok = fwrite(CFDataGetBytePtr(data), 1, n, f) == n;
    ok &= fclose(f) == 0;
    return ok ? noErr : ioErr;
}

static CFDataRef read_url(CFURLRef url, OSStatus *err)
{
    char path[1024];
    if (!file_path(url, path, sizeof(path))) {
        *err = kPMInvalidParameter;
        return NULL;
    }
    FILE *f = fopen(path, "rb");
    if (!f) {
        *err = fnfErr;
        return NULL;
    }
    CFMutableDataRef data = CFDataCreateMutable(NULL, 0);
    uint8_t buf[16384];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) CFDataAppendBytes(data, buf, (CFIndex)n);
    fclose(f);
    *err = noErr;
    return data;
}

static PMPrinter printer_for_paper(PMPaper paper)
{
    CFStringRef id = NULL;
    if (PMPaperGetPrinterID(paper, &id) == noErr && id && CFStringGetLength(id)) {
        PMPrinter p = PMPrinterCreateFromPrinterID(id);
        if (p) return p;
    }
    PMPrinter g = generic_printer();
    if (g) PMRetain(g);
    return g;
}

static OSStatus paper_geometry(PMPageFormat pf, double *w, double *h, PMPaperMargins *m)
{
    PMPaper paper = NULL;
    OSStatus s = PMGetPageFormatPaper(pf, &paper);
    if (s || !paper) return s ? s : kPMInvalidParameter;
    PMPaperGetWidth(paper, w);
    PMPaperGetHeight(paper, h);
    PMPaperGetMargins(paper, m);
    return noErr;
}

static OSStatus replace_paper(PMPageFormat pf, double w, double h, const PMPaperMargins *m)
{
    if (!(w > 0) || !(h > 0) || m->top < 0 || m->left < 0 || m->bottom < 0 || m->right < 0 ||
        m->top + m->bottom > h || m->left + m->right > w)
        return kPMValueOutOfRange;
    PMOrientation orientation = kPMPortrait;
    double scale = 100;
    PMGetOrientation(pf, &orientation);
    PMGetScale(pf, &scale);
    PMPaper old = NULL;
    PMGetPageFormatPaper(pf, &old);
    PMPrinter printer = old ? printer_for_paper(old) : NULL;
    if (!printer) printer = generic_printer(), PMRetain(printer);
    CFStringRef id = CFStringCreateWithFormat(NULL, NULL, CFSTR("com.32silicon.paper.%.0fx%.0f"), w, h);
    CFStringRef name = CFStringCreateWithFormat(NULL, NULL, CFSTR("%.0f by %.0f points"), w, h);
    PMPaper paper = NULL;
    PMPageFormat made = NULL;
    OSStatus s = PMPaperCreateCustom(printer, id, name, w, h, m, &paper);
    if (s == noErr) s = PMCreatePageFormatWithPMPaper(&made, paper);
    if (s == noErr) {
        PMSetOrientation(made, orientation, false);
        PMSetScale(made, scale);
        s = PMCopyPageFormat(made, pf);
    }
    if (made) PMRelease(made);
    if (paper) PMRelease(paper);
    PMRelease(printer);
    CFRelease(id);
    CFRelease(name);
    return s;
}

static int landscape(PMPageFormat pf)
{
    PMOrientation o = kPMPortrait;
    PMGetOrientation(pf, &o);
    return o == kPMLandscape || o == kPMReverseLandscape;
}

static int16_t round16(double v)
{
    v = v < 0 ? v - 0.5 : v + 0.5;
    return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
}

static void put16(uint8_t *p, int16_t v)
{
    p[0] = (uint8_t)((uint16_t)v >> 8);
    p[1] = (uint8_t)v;
}

static int16_t get16(const uint8_t *p, int swap)
{
    uint16_t v;
    memcpy(&v, p, 2);
    return (int16_t)(swap ? (uint16_t)(v << 8 | v >> 8) : v);
}

static void put_qd_rect(uint8_t *p, const PMRect *r)
{
    put16(p, round16(r->top));
    put16(p + 2, round16(r->left));
    put16(p + 4, round16(r->bottom));
    put16(p + 6, round16(r->right));
}

static OSStatus make_old_record(struct pr *f, PMPrintSettings ps, uint32_t out)
{
    PMRect page, paper;
    OSStatus s = PMGetAdjustedPageRect(f->host, &page);
    if (s == noErr) s = PMGetAdjustedPaperRect(f->host, &paper);
    double w = 0, h = 0;
    PMPaperMargins m;
    if (s == noErr) s = paper_geometry(f->host, &w, &h, &m);
    if (s) return s;
    scale_rect(&page, f->res);
    scale_rect(&paper, f->res);
    UInt32 first = 0, last = 0, copies = 0;
    PMGetFirstPage(ps, &first);
    PMGetLastPage(ps, &last);
    PMGetCopies(ps, &copies);
    uint8_t rec[TPRINT_SIZE] = {0};
    put16(rec, 3);
    put16(rec + 4, round16(f->res.vRes));
    put16(rec + 6, round16(f->res.hRes));
    put_qd_rect(rec + 8, &page);
    put_qd_rect(rec + 16, &paper);
    put16(rec + 26, round16(h * 120 / 72));
    put16(rec + 28, round16(w * 120 / 72));
    memcpy(rec + 32, rec + 2, 14);
    put16(rec + 62, (int16_t)(first < 1 ? 1 : first > PAGE_MAX ? PAGE_MAX : first));
    put16(rec + 64, (int16_t)(last < 1 || last > PAGE_MAX ? PAGE_MAX : last));
    put16(rec + 66, (int16_t)(copies < 1 ? 1 : copies > 0x7fff ? 0x7fff : copies));
    rec[68] = 1;
    uint32_t hnd = s32_handle_new(TPRINT_SIZE, 1);
    if (!hnd) return memFullErr;
    memcpy(g2h(gr32(hnd)), rec, TPRINT_SIZE);
    gw32(out, hnd);
    return noErr;
}

static PMPrinter session_printer(PMPrintSession session)
{
    PMPrinter p = NULL;
    if (session && PMSessionGetCurrentPrinter(session, &p) == noErr && p) return p;
    return generic_printer();
}

static OSStatus convert_old_record(PMPrintSession session, uint32_t h, uint32_t out_ps, uint32_t out_pf)
{
    if (!h || !gr32(h) || s32_handle_size(h) < TPRINT_SIZE) return kPMInvalidParameter;
    const uint8_t *p = g2h(gr32(h));
    uint16_t raw;
    memcpy(&raw, p, 2);
    uint16_t swapped = (uint16_t)(raw << 8 | raw >> 8);
    int swap = raw > 0xff && swapped <= 0xff;
    double vres = get16(p + 4, swap), hres = get16(p + 6, swap);
    if (vres <= 0) vres = 72;
    if (hres <= 0) hres = 72;
    double pg[4], pp[4];
    for (int k = 0; k < 4; ++k) {
        pg[k] = get16(p + 8 + 2 * k, swap);
        pp[k] = get16(p + 16 + 2 * k, swap);
    }
    double sv = 72 / vres, sh = 72 / hres;
    double w = (pp[3] - pp[1]) * sh, ht = (pp[2] - pp[0]) * sv;
    PMPaperMargins m = {(pg[0] - pp[0]) * sv, (pg[1] - pp[1]) * sh, (pp[2] - pg[2]) * sv, (pp[3] - pg[3]) * sh};
    if (m.top < 0) m.top = 0;
    if (m.left < 0) m.left = 0;
    if (m.bottom < 0) m.bottom = 0;
    if (m.right < 0) m.right = 0;
    PMPageFormat pf = NULL;
    OSStatus s = noErr;
    if (w > 0 && ht > 0 && m.top + m.bottom < ht && m.left + m.right < w) {
        PMPaper paper = NULL;
        CFStringRef id = CFStringCreateWithFormat(NULL, NULL, CFSTR("com.32silicon.paper.%.0fx%.0f"), w, ht);
        CFStringRef name = CFStringCreateWithFormat(NULL, NULL, CFSTR("%.0f by %.0f points"), w, ht);
        s = PMPaperCreateCustom(session_printer(session), id, name, w, ht, &m, &paper);
        if (s == noErr) s = PMCreatePageFormatWithPMPaper(&pf, paper);
        if (paper) PMRelease(paper);
        CFRelease(id);
        CFRelease(name);
    } else {
        s = PMCreatePageFormat(&pf);
        if (s == noErr && session) PMSessionDefaultPageFormat(session, pf);
    }
    PMPrintSettings ps = NULL;
    if (s == noErr) s = PMCreatePrintSettings(&ps);
    if (s == noErr && session) PMSessionDefaultPrintSettings(session, ps);
    if (s) {
        if (pf) PMRelease(pf);
        if (ps) PMRelease(ps);
        return s;
    }
    int first = get16(p + 62, swap), last = get16(p + 64, swap), copies = get16(p + 66, swap);
    PMSetFirstPage(ps, (UInt32)(first < 1 ? 1 : first), false);
    PMSetLastPage(ps, last < 1 || last >= PAGE_MAX ? (UInt32)kPMPrintAllPages : (UInt32)last, false);
    PMSetCopies(ps, (UInt32)(copies < 1 ? 1 : copies), false);
    struct pr *f = adopt(K_FORMAT, pf, 1);
    f->res.hRes = hres;
    f->res.vRes = vres;
    if (out_pf) gw32(out_pf, f->guest);
    put_guest(out_ps, K_SETTINGS, ps, 1);
    return noErr;
}

BRIDGE(b_PMRetain)
{
    struct pr *r = rec_of(A(c, 0), K_ANY);
    if (!ok_args(c, r && r->kind != K_DIALOG)) return;
    pthread_mutex_lock(&lock);
    ++r->count;
    pthread_mutex_unlock(&lock);
    if (r->kind != K_DIALOG) PMRetain(r->host);
    R32(c, noErr);
}

static void drop(struct pr *r);

BRIDGE(b_PMRelease)
{
    struct pr *r = rec_of(A(c, 0), K_ANY);
    if (!ok_args(c, r && r->kind != K_DIALOG)) return;
    drop(r);
    R32(c, noErr);
}

BRIDGE(b_PMCreateSession)
{
    if (!ok_args(c, A(c, 0) != 0)) return;
    PMPrintSession session = NULL;
    OSStatus s = PMCreateSession(&session);
    if (s == noErr && session && default_printer) PMSessionSetCurrentPMPrinter(session, default_printer);
    put_guest(A(c, 0), K_SESSION, s == noErr ? session : NULL, 1);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionError)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    R32(c, (uint32_t)(r ? r->s->error : kPMInvalidParameter));
}

BRIDGE(b_PMSessionSetError)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!ok_args(c, r != NULL)) return;
    r->s->error = (OSStatus)A(c, 1);
    PMSessionSetError(r->host, (OSStatus)A(c, 1));
    R32(c, noErr);
}

BRIDGE(b_PMSessionValidatePageFormat)
{
    PMPrintSession session = SESSION(0);
    struct pr *f = rec_of(A(c, 1), K_FORMAT);
    if (!ok_args(c, session && f)) return;
    Boolean changed = false;
    OSStatus s = PMSessionValidatePageFormat(session, f->host, &changed);
    if (!resolution_ok(f->res)) {
        f->res.hRes = f->res.vRes = 72;
        changed = true;
    }
    if (A(c, 2)) gw8(A(c, 2), changed);
    R32(c, (uint32_t)s);
}

static void adjusted_rect(struct gcall *c, int paper)
{
    struct pr *f = rec_of(A(c, 0), K_FORMAT);
    if (!ok_args(c, f && A(c, 1))) return;
    PMRect r = {0, 0, 0, 0};
    OSStatus s = paper ? PMGetAdjustedPaperRect(f->host, &r) : PMGetAdjustedPageRect(f->host, &r);
    scale_rect(&r, f->res);
    put_rect(A(c, 1), &r);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetAdjustedPageRect) { adjusted_rect(c, 0); }
BRIDGE(b_PMGetAdjustedPaperRect) { adjusted_rect(c, 1); }

BRIDGE(b_PMGetResolution)
{
    struct pr *f = rec_of(A(c, 0), K_FORMAT);
    if (!ok_args(c, f && A(c, 1))) return;
    memcpy(g2h(A(c, 1)), &f->res, sizeof(f->res));
    R32(c, noErr);
}

BRIDGE(b_PMSetResolution)
{
    struct pr *f = rec_of(A(c, 0), K_FORMAT);
    if (!ok_args(c, f && A(c, 1))) return;
    PMResolution res;
    memcpy(&res, g2h(A(c, 1)), sizeof(res));
    if (!resolution_ok(res)) {
        R32(c, (uint32_t)kPMValueOutOfRange);
        return;
    }
    f->res = res;
    R32(c, noErr);
}

BRIDGE(b_PMGetPhysicalPaperSize)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    double w = 0, h = 0;
    PMPaperMargins m;
    OSStatus s = paper_geometry(pf, &w, &h, &m);
    PMRect r = {0, 0, 0, 0};
    if (!s) r = (PMRect){-m.top, -m.left, h - m.top, w - m.left};
    put_rect(A(c, 1), &r);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetPhysicalPageSize)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    PMRect r = {0, 0, 0, 0};
    OSStatus s = PMGetUnadjustedPageRect(pf, &r);
    put_rect(A(c, 1), &r);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSetPhysicalPaperSize)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    PMRect r;
    get_rect(A(c, 1), &r);
    double w = 0, h = 0;
    PMPaperMargins m;
    OSStatus s = paper_geometry(pf, &w, &h, &m);
    R32(c, (uint32_t)(s ? s : replace_paper(pf, r.right - r.left, r.bottom - r.top, &m)));
}

BRIDGE(b_PMSetUnadjustedPaperRect)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    PMRect r;
    get_rect(A(c, 1), &r);
    double w = 0, h = 0;
    PMPaperMargins m;
    OSStatus s = paper_geometry(pf, &w, &h, &m);
    if (s) {
        R32(c, (uint32_t)s);
        return;
    }
    w = r.right - r.left;
    h = r.bottom - r.top;
    m.top = -r.top;
    m.left = -r.left;
    if (m.top + m.bottom > h) m.bottom = h - m.top > 0 ? h - m.top : 0;
    if (m.left + m.right > w) m.right = w - m.left > 0 ? w - m.left : 0;
    R32(c, (uint32_t)replace_paper(pf, w, h, &m));
}

BRIDGE(b_PMSetAdjustedPageRect)
{
    struct pr *f = rec_of(A(c, 0), K_FORMAT);
    if (!ok_args(c, f && A(c, 1))) return;
    PMRect r;
    get_rect(A(c, 1), &r);
    double w = 0, h = 0, scale = 100;
    PMPaperMargins m;
    OSStatus s = paper_geometry(f->host, &w, &h, &m);
    if (s || r.top != 0 || r.left != 0 || r.bottom <= 0 || r.right <= 0) {
        R32(c, (uint32_t)(s ? s : kPMValueOutOfRange));
        return;
    }
    PMGetScale(f->host, &scale);
    double lw = r.right * 72 / f->res.hRes * scale / 100, lh = r.bottom * 72 / f->res.vRes * scale / 100;
    int rotated = landscape(f->host);
    double pw = rotated ? lh : lw, ph = rotated ? lw : lh;
    if (pw > w || ph > h) {
        R32(c, (uint32_t)kPMValueOutOfRange);
        return;
    }
    m.bottom = h - m.top - ph;
    if (m.bottom < 0) m.top += m.bottom, m.bottom = 0;
    m.right = w - m.left - pw;
    if (m.right < 0) m.left += m.right, m.right = 0;
    R32(c, (uint32_t)replace_paper(f->host, w, h, &m));
}

static void paper_create(struct gcall *c, int deprecated)
{
    PMPrinter printer = PRINTER(0);
    if (!ok_args(c, printer && A(c, 8))) return;
    PMPaperMargins m = {0, 0, 0, 0};
    if (A(c, 7)) memcpy(&m, g2h(A(c, 7)), sizeof(m));
    PMPaper paper = NULL;
    OSStatus s = PMPaperCreateCustom(printer, STR(1), STR(2), AD(c, 3), AD(c, 5), &m, &paper);
    struct pr *r = s == noErr ? adopt(K_PAPER, paper, 1) : NULL;
    if (r) {
        r->not_custom = deprecated;
        if (!r->printer) PMRetain(printer), r->printer = printer;
    }
    gw32(A(c, 8), r ? r->guest : 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPaperCreateCustom) { paper_create(c, 0); }
BRIDGE(b_PMPaperCreate) { paper_create(c, 1); }

BRIDGE(b_PMPaperGetName)
{
    struct pr *r = rec_of(A(c, 0), K_PAPER);
    if (!ok_args(c, r && A(c, 1))) return;
    OSStatus s = noErr;
    pthread_mutex_lock(&lock);
    if (!r->name) {
        if (!r->printer) r->printer = printer_for_paper(r->host);
        CFStringRef name = NULL;
        s = PMPaperCreateLocalizedName(r->host, r->printer, &name);
        if (s == noErr) r->name = name;
    }
    CFStringRef name = r->name;
    pthread_mutex_unlock(&lock);
    put_cf(A(c, 1), name);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetJobName)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    CFStringRef name = NULL;
    OSStatus s = PMPrintSettingsGetJobName(ps, &name);
    write_pascal(A(c, 1), s == noErr ? name : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSetJobName)
{
    PMPrintSettings ps = SETTINGS(0);
    CFStringRef name = pascal_string(A(c, 1));
    if (!ps || !name) {
        if (name) CFRelease(name);
        R32(c, (uint32_t)kPMInvalidParameter);
        return;
    }
    OSStatus s = PMPrintSettingsSetJobName(ps, name);
    CFRelease(name);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetJobNameCFString)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    CFStringRef name = NULL;
    OSStatus s = PMPrintSettingsGetJobName(ps, &name);
    put_cf_owned(A(c, 1), s == noErr && name ? CFRetain(name) : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSetJobNameCFString)
{
    PMPrintSettings ps = SETTINGS(0);
    CFStringRef name = STR(1);
    if (!ok_args(c, ps && name && CFGetTypeID(name) == CFStringGetTypeID() && CFStringGetLength(name))) return;
    R32(c, (uint32_t)PMPrintSettingsSetJobName(ps, name));
}

BRIDGE(b_PMGetDestination)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps != NULL)) return;
    CFTypeRef v = NULL;
    SInt32 type = kPMDestinationInvalid;
    if (PMPrintSettingsGetValue(ps, kPMDestinationTypeKey, &v) == noErr && v && CFGetTypeID(v) == CFNumberGetTypeID())
        CFNumberGetValue(v, kCFNumberSInt32Type, &type);
    CFURLRef url = NULL;
    v = NULL;
    if (PMPrintSettingsGetValue(ps, kPMOutputFilenameKey, &v) == noErr && v) {
        if (CFGetTypeID(v) == CFURLGetTypeID()) url = CFRetain(v);
        else if (CFGetTypeID(v) == CFStringGetTypeID()) {
            url = CFURLCreateWithString(NULL, v, NULL);
            CFStringRef scheme = url ? CFURLCopyScheme(url) : NULL;
            if (!scheme) {
                if (url) CFRelease(url);
                url = CFURLCreateWithFileSystemPath(NULL, v, kCFURLPOSIXPathStyle, false);
            } else {
                CFRelease(scheme);
            }
        }
    }
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)type);
    put_cf_owned(A(c, 2), url);
    R32(c, noErr);
}

BRIDGE(b_PMSetPrintSettingsExtendedData)
{
    PMPrintSettings ps = SETTINGS(0);
    uint32_t id = A(c, 1), size = A(c, 2);
    if (!ok_args(c, ps && ascii_id(id) && (A(c, 3) || !size))) return;
    CFDataRef data = CFDataCreate(NULL, size ? g2h(A(c, 3)) : NULL, (CFIndex)size);
    CFStringRef key = extended_key(id);
    OSStatus s = PMPrintSettingsSetValue(ps, key, data, false);
    CFRelease(key);
    CFRelease(data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetPrintSettingsExtendedData)
{
    PMPrintSettings ps = SETTINGS(0);
    uint32_t id = A(c, 1), size = A(c, 2), out = A(c, 3);
    if (!ok_args(c, ps && size && ascii_id(id))) return;
    CFStringRef key = extended_key(id);
    CFTypeRef v = NULL;
    OSStatus s = PMPrintSettingsGetValue(ps, key, &v);
    CFRelease(key);
    if (s || !v || CFGetTypeID(v) != CFDataGetTypeID()) {
        R32(c, (uint32_t)kPMKeyNotFound);
        return;
    }
    uint32_t n = (uint32_t)CFDataGetLength(v);
    if (out) {
        if (gr32(size) < n) n = gr32(size);
        memcpy(g2h(out), CFDataGetBytePtr(v), n);
    }
    gw32(size, n);
    R32(c, noErr);
}

static const CFStringRef color_mode_key = CFSTR("com.apple.print.PrintSettings.PMColorMode");

BRIDGE(b_PMGetColorMode)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    CFTypeRef v = NULL;
    SInt32 mode = 3;
    int found = PMPrintSettingsGetValue(ps, color_mode_key, &v) == noErr && v && CFGetTypeID(v) == CFNumberGetTypeID();
    if (found) CFNumberGetValue(v, kCFNumberSInt32Type, &mode);
    gw16(A(c, 1), (uint16_t)mode);
    R32(c, found ? noErr : (uint32_t)kPMKeyNotFound);
}

BRIDGE(b_PMSetColorMode)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps != NULL)) return;
    SInt32 mode = (SInt32)(A(c, 1) & 0xffff);
    CFNumberRef v = CFNumberCreate(NULL, kCFNumberSInt32Type, &mode);
    OSStatus s = PMPrintSettingsSetValue(ps, color_mode_key, v, false);
    CFRelease(v);
    R32(c, (uint32_t)s);
}

static void flatten_format(struct gcall *c, int to)
{
    struct pr *f = rec_of(A(c, 0), K_FORMAT);
    if (!ok_args(c, f && A(c, 1))) return;
    OSStatus s;
    CFDataRef data = format_data(f, kPMDataFormatXMLDefault, &s);
    if (data && to == 0) gw32(A(c, 1), handle_with(data));
    else if (data && to == 1) put_cf_owned(A(c, 1), CFRetain(data));
    else if (data) s = write_url((CFURLRef)CFA(c, 1), data);
    else if (to != 2) gw32(A(c, 1), 0);
    if (data) CFRelease(data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMFlattenPageFormat) { flatten_format(c, 0); }
BRIDGE(b_PMFlattenPageFormatToCFData) { flatten_format(c, 1); }
BRIDGE(b_PMFlattenPageFormatToURL) { flatten_format(c, 2); }

static void flatten_settings(struct gcall *c, int to)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    CFDataRef data = NULL;
    OSStatus s = PMPrintSettingsCreateDataRepresentation(ps, &data, kPMDataFormatXMLDefault);
    if (s == noErr && data && to == 0) gw32(A(c, 1), handle_with(data));
    else if (s == noErr && data && to == 1) put_cf_owned(A(c, 1), CFRetain(data));
    else if (s == noErr && data) s = write_url((CFURLRef)CFA(c, 1), data);
    else if (to != 2) gw32(A(c, 1), 0);
    if (data) CFRelease(data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMFlattenPrintSettings) { flatten_settings(c, 0); }
BRIDGE(b_PMFlattenPrintSettingsToCFData) { flatten_settings(c, 1); }
BRIDGE(b_PMFlattenPrintSettingsToURL) { flatten_settings(c, 2); }

static CFDataRef unflatten_input(struct gcall *c, int from, OSStatus *err)
{
    *err = noErr;
    if (from == 0) return data_of_handle(A(c, 0));
    if (from == 1) {
        CFDataRef d = CFA(c, 0);
        return d && CFGetTypeID(d) == CFDataGetTypeID() ? CFRetain(d) : NULL;
    }
    return read_url((CFURLRef)CFA(c, 0), err);
}

static void unflatten(struct gcall *c, int from, int format)
{
    if (!ok_args(c, A(c, 1) != 0)) return;
    OSStatus s;
    CFDataRef data = unflatten_input(c, from, &s);
    if (!data) {
        gw32(A(c, 1), 0);
        R32(c, (uint32_t)(s ? s : kPMInvalidParameter));
        return;
    }
    s = format ? format_from_data(data, A(c, 1)) : settings_from_data(data, A(c, 1));
    CFRelease(data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMUnflattenPageFormat) { unflatten(c, 0, 1); }
BRIDGE(b_PMUnflattenPageFormatWithCFData) { unflatten(c, 1, 1); }
BRIDGE(b_PMUnflattenPageFormatWithURL) { unflatten(c, 2, 1); }
BRIDGE(b_PMUnflattenPrintSettings) { unflatten(c, 0, 0); }
BRIDGE(b_PMUnflattenPrintSettingsWithCFData) { unflatten(c, 1, 0); }
BRIDGE(b_PMUnflattenPrintSettingsWithURL) { unflatten(c, 2, 0); }

BRIDGE(b_PMPrinterSetDefault)
{
    PMPrinter printer = PRINTER(0);
    if (!ok_args(c, printer != NULL)) return;
    PMRetain(printer);
    pthread_mutex_lock(&lock);
    PMPrinter old = default_printer;
    default_printer = printer;
    pthread_mutex_unlock(&lock);
    if (old) PMRelease(old);
    R32(c, noErr);
}

BRIDGE(b_PMPrinterIsDefault)
{
    PMPrinter printer = PRINTER(0);
    if (!printer) {
        RBOOL(c, 0);
        return;
    }
    pthread_mutex_lock(&lock);
    PMPrinter d = default_printer;
    pthread_mutex_unlock(&lock);
    if (!d) {
        RBOOL(c, PMPrinterIsDefault(printer));
        return;
    }
    CFStringRef a = PMPrinterGetID(printer), b = PMPrinterGetID(d);
    RBOOL(c, printer == d || (a && b && CFEqual(a, b)));
}

BRIDGE(b_PMSessionMakeOldPrintRecord)
{
    PMPrintSession session = SESSION(0);
    PMPrintSettings ps = SETTINGS(1);
    struct pr *f = rec_of(A(c, 2), K_FORMAT);
    if (!ok_args(c, session && ps && f && A(c, 3))) return;
    gw32(A(c, 3), 0);
    R32(c, (uint32_t)make_old_record(f, ps, A(c, 3)));
}

BRIDGE(b_PMSessionConvertOldPrintRecord)
{
    PMPrintSession session = SESSION(0);
    if (!ok_args(c, session && A(c, 2) && A(c, 3))) return;
    gw32(A(c, 2), 0);
    gw32(A(c, 3), 0);
    R32(c, (uint32_t)convert_old_record(session, A(c, 1), A(c, 2), A(c, 3)));
}

static int is_string(CFStringRef s, CFStringRef what)
{
    return s && CFGetTypeID(s) == CFStringGetTypeID() && CFEqual(s, what);
}

static CFArrayRef formats_array(CFIndex limit)
{
    CFStringRef pdf = kPMDocumentFormatPDF;
    return CFArrayCreate(NULL, (const void **)&pdf, limit > 0 ? 1 : 0, &kCFTypeArrayCallBacks);
}

BRIDGE(b_PMSessionSetDocumentFormatGeneration)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    CFStringRef format = STR(1);
    CFArrayRef contexts = (CFArrayRef)CFA(c, 2);
    if (!ok_args(c, r && format && CFGetTypeID(format) == CFStringGetTypeID())) return;
    if (r->s->state != S_IDLE) {
        R32(c, (uint32_t)kPMOutOfScope);
        return;
    }
    if (is_string(format, kPMDocumentFormatPostScript) ||
        is_string(format, CFSTR("application/vnd.apple.printing-pict")) ||
        is_string(format, CFSTR("application/vnd.apple.printing-pict-ps")) ||
        is_string(format, CFSTR("application/vnd.apple.printing-pict-ps-viapsnormalizer"))) {
        R32(c, (uint32_t)kPMNotImplemented);
        return;
    }
    if (!is_string(format, kPMDocumentFormatPDF) && !is_string(format, kPMDocumentFormatDefault)) {
        R32(c, (uint32_t)kPMInvalidParameter);
        return;
    }
    int cg = 0;
    if (contexts) {
        CFStringRef type = CFGetTypeID(contexts) == CFArrayGetTypeID() && CFArrayGetCount(contexts) == 1
                               ? CFArrayGetValueAtIndex(contexts, 0)
                               : NULL;
        if (is_string(type, kPMGraphicsContextCoreGraphics)) cg = 1;
        else if (!is_string(type, CFSTR("com.apple.graphicscontext.quickdraw")) &&
                 !is_string(type, kPMGraphicsContextDefault)) {
            R32(c, (uint32_t)kPMInvalidParameter);
            return;
        }
    }
    r->s->cg_context = cg;
    R32(c, noErr);
}

BRIDGE(b_PMSessionGetDocumentFormatGeneration)
{
    if (!ok_args(c, rec_of(A(c, 0), K_SESSION) && A(c, 1))) return;
    put_cf_owned(A(c, 1), formats_array(1));
    R32(c, noErr);
}

BRIDGE(b_PMSessionGetDocumentFormatSupported)
{
    if (!ok_args(c, rec_of(A(c, 0), K_SESSION) && A(c, 1))) return;
    put_cf_owned(A(c, 1), formats_array((CFIndex)A(c, 2)));
    R32(c, noErr);
}

BRIDGE(b_PMSessionIsDocumentFormatSupported)
{
    CFStringRef format = STR(1);
    if (!ok_args(c, rec_of(A(c, 0), K_SESSION) && A(c, 2))) return;
    gw8(A(c, 2), is_string(format, kPMDocumentFormatPDF) || is_string(format, kPMDocumentFormatDefault));
    R32(c, noErr);
}

static void printer_copy_cf(struct gcall *c, unsigned out, OSStatus s, CFTypeRef v);

static int printer_jobs;

static uint32_t toolbox(const char *name, const uint32_t *args, unsigned n)
{
    uint32_t f = bridge_lookup(name);
    return f ? (uint32_t)cpu_call(f, args, n) : 0;
}

static CFURLRef temporary_pdf(CFStringRef name)
{
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp/";
    char file[512] = "";
    if (name) CFStringGetCString(name, file, sizeof(file), kCFStringEncodingUTF8);
    for (char *p = file; *p; ++p)
        if (*p == '/' || *p == ':') *p = '-';
    char path[1024];
    snprintf(path, sizeof(path), "%s%s%s.pdf", tmp, tmp[strlen(tmp) - 1] == '/' ? "" : "/", file[0] ? file : "Untitled");
    return CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
}

static PMOrientation orientation_of(PMPageFormat pf)
{
    PMOrientation o = kPMPortrait;
    PMGetOrientation(pf, &o);
    return o;
}

static int is_landscape(PMOrientation o)
{
    return o == kPMLandscape || o == kPMReverseLandscape;
}

static void page_geometry(struct pr_session *s, PMOrientation want)
{
    PMRect page = {0, 0, 0, 0}, paper = {0, 0, 0, 0};
    PMGetAdjustedPageRect(s->job_pf, &page);
    PMGetAdjustedPaperRect(s->job_pf, &paper);
    if (is_landscape(orientation_of(s->job_pf)) != is_landscape(want)) {
        double w = s->paper_w, h = s->paper_h, k = 100 / s->scale;
        PMPaperMargins m = {0, 0, 0, 0};
        PMPaper p = NULL;
        if (PMGetPageFormatPaper(s->job_pf, &p) == noErr && p) PMPaperGetMargins(p, &m);
        if (is_landscape(want)) {
            page = (PMRect){0, 0, (w - m.left - m.right) * k, (h - m.top - m.bottom) * k};
            paper = (PMRect){-m.right * k, -m.top * k, (w - m.right) * k, (h - m.top) * k};
        } else {
            page = (PMRect){0, 0, (h - m.top - m.bottom) * k, (w - m.left - m.right) * k};
            paper = (PMRect){-m.top * k, -m.left * k, (h - m.top) * k, (w - m.left) * k};
        }
    }
    scale_rect(&page, s->job_res);
    scale_rect(&paper, s->job_res);
    s->page_rect = page;
    s->paper_rect = paper;
}

static void release_job(struct pr_session *s)
{
    if (s->job_ps) PMRelease(s->job_ps);
    if (s->job_pf) PMRelease(s->job_pf);
    if (s->pdf) CGContextRelease(s->pdf);
    if (s->preview) CFRelease(s->preview);
    s->job_ps = NULL;
    s->job_pf = NULL;
    s->pdf = NULL;
    s->preview = NULL;
    s->page = NULL;
    s->host_job = 0;
    s->state = S_IDLE;
}

static OSStatus fail_job(struct pr *r, OSStatus err)
{
    release_job(r->s);
    r->s->error = err;
    return err;
}

static OSStatus begin_document(struct pr *r, uint32_t guest_ps, uint32_t guest_pf, int cg)
{
    struct pr_session *s = r->s;
    struct pr *settings = rec_of(guest_ps, K_SETTINGS), *f = rec_of(guest_pf, K_FORMAT);
    PMPrintSettings ps = settings ? settings->host : NULL;
    if (s->state != S_IDLE) return kPMOutOfScope;
    if (!ps || !f) return kPMInvalidParameter;
    PMDestinationType type = kPMDestinationPrinter;
    CFStringRef format = NULL;
    CFURLRef location = NULL;
    PMSessionGetDestinationType(r->host, ps, &type);
    PMSessionCopyDestinationFormat(r->host, ps, &format);
    PMSessionCopyDestinationLocation(r->host, ps, &location);
    int pdf_format = !format || CFEqual(format, kPMDocumentFormatPDF) || CFEqual(format, kPMDocumentFormatDefault);
    if (format) CFRelease(format);
    CFURLRef out = NULL;
    int host = 0, preview = 0;
    OSStatus err = noErr;
    if (type == kPMDestinationFile) {
        if (!pdf_format) err = kPMNotImplemented;
        else if (!location) err = kPMInvalidParameter;
        else out = CFRetain(location);
    } else if (type == kPMDestinationPreview) {
        preview = 1;
    } else if (s32_headless()) {
        char path[1024];
        const char *tmp = getenv("TMPDIR");
        if (!tmp || !tmp[0]) tmp = "/tmp/";
        snprintf(path, sizeof(path), "%s%s32Silicon print %d.pdf", tmp, tmp[strlen(tmp) - 1] == '/' ? "" : "/",
                 ++printer_jobs);
        out = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    } else {
        host = 1;
    }
    if (location) CFRelease(location);
    if (err) return err;
    PMCreatePrintSettings(&s->job_ps);
    PMCopyPrintSettings(ps, s->job_ps);
    PMCreatePageFormat(&s->job_pf);
    PMCopyPageFormat(f->host, s->job_pf);
    s->job_res = f->res;
    s->scale = 100;
    PMGetScale(s->job_pf, &s->scale);
    if (!(s->scale > 0)) s->scale = 100;
    PMPaperMargins m;
    if (paper_geometry(s->job_pf, &s->paper_w, &s->paper_h, &m) || s->paper_w <= 0 || s->paper_h <= 0)
        s->paper_w = 612, s->paper_h = 792;
    CFStringRef name = NULL;
    PMPrintSettingsGetJobName(s->job_ps, &name);
    if (preview) {
        out = temporary_pdf(name);
        if (!s32_headless()) s->preview = CFRetain(out);
    }
    s->job_cg = cg;
    s->colorsync = 0;
    if (host) {
        err = PMSessionBeginCGDocumentNoDialog(r->host, s->job_ps, s->job_pf);
        if (err) return fail_job(r, err);
        s->host_job = 1;
    } else {
        CGRect box = CGRectMake(0, 0, s->paper_w, s->paper_h);
        CFMutableDictionaryRef aux =
            CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        if (name) CFDictionarySetValue(aux, kCGPDFContextTitle, name);
        s->pdf = out ? CGPDFContextCreateWithURL(out, &box, aux) : NULL;
        CFRelease(aux);
        if (out) CFRelease(out);
        if (!s->pdf) return fail_job(r, kPMGeneralError);
    }
    s->state = S_DOCUMENT;
    return noErr;
}

/* SetOrigin moves them */
static void page_bounds(uint32_t rec, int16_t r[4])
{
    uint32_t pm = gr32(rec + P_PIXMAP);
    qd_read_rect(pm && gr32(pm) ? gr32(pm) + 6 : rec + P_RECT, r);
}

static uint32_t enter_port(uint32_t port)
{
    uint32_t saved = gcalloc(1, 8), get_args[2] = {saved, saved + 4}, set_args[2] = {port, 0};
    toolbox("_GetGWorld", get_args, 2);
    toolbox("_SetGWorld", set_args, 2);
    return saved;
}

static void leave_port(uint32_t saved, uint32_t gone)
{
    uint32_t set_args[2] = {gr32(saved), gr32(saved + 4)};
    if (set_args[0] == gone) set_args[0] = set_args[1] = 0;
    toolbox("_SetGWorld", set_args, 2);
    gfree(saved);
}

/* what is drawn into the port is recorded; it is the current one */
static uint32_t record_page(struct pr_session *s, uint32_t rec)
{
    int16_t r[4];
    page_bounds(rec, r);
    uint32_t params = gcalloc(1, 24);
    qd_write_rect(params, r);
    gw32(params + 8, (uint32_t)lround(s->job_res.hRes * 65536));
    gw32(params + 12, (uint32_t)lround(s->job_res.vRes * 65536));
    gw16(params + 16, (uint16_t)-2);
    uint32_t pic = toolbox("_OpenCPicture", &params, 1);
    gfree(params);
    qd_pic_state_pen(rec);
    return pic;
}

static uint32_t make_print_port(struct pr_session *s)
{
    int16_t r[4] = {0, 0, round16(s->page_rect.bottom - s->page_rect.top), round16(s->page_rect.right - s->page_rect.left)};
    uint32_t port = toolbox("_CreateNewPort", NULL, 0);
    uint32_t rec = qd_rec(port);
    if (!rec) return 0;
    qd_write_rect(rec + P_RECT, r);
    qt_region_set_rect(gr32(rec + P_VIS), r);
    uint32_t pm = gr32(rec + P_PIXMAP);
    if (pm && gr32(pm)) qd_write_rect(gr32(pm) + 6, r);
    uint32_t saved = enter_port(port), pic = record_page(s, rec);
    leave_port(saved, 0);
    if (!pic) {
        toolbox("_DisposePort", &port, 1);
        return 0;
    }
    pthread_mutex_lock(&port_lock);
    s->next_port = with_port;
    with_port = s;
    pthread_mutex_unlock(&port_lock);
    return port;
}

/* where the port lies on the page, in points; units[] is how many of the port's units make a point */
static CGRect port_on_page(const struct pr_session *s, double units[2])
{
    units[0] = s->job_res.hRes / 72 * 100 / s->scale;
    units[1] = s->job_res.vRes / 72 * 100 / s->scale;
    PMRect q = s->page_rect, p = s->paper_rect;
    return CGRectMake(-p.left / units[0], (p.bottom - q.bottom) / units[1], (q.right - q.left) / units[0],
                      (q.bottom - q.top) / units[1]);
}

static void put_recorded(struct pr_session *s, uint32_t rec)
{
    uint32_t pic = gr32(rec + P_PICSAVE);
    int area[4], drawn = qd_pic_drawn(rec, area);
    if (!pic) return;
    toolbox("_ClosePicture", NULL, 0);
    if (drawn && gr32(pic) && s->page) {
        double units[2];
        CGRect image = port_on_page(s, units);
        double ppp = fmax(QD_PIXELS_PER_POINT, fmax(units[0], units[1]));
        while (ppp > 1 && image.size.width * ppp * image.size.height * ppp * 4 > QD_IMAGE_BYTES) ppp /= 2;
        while (ppp > 1 && (image.size.width * ppp > 16384 || image.size.height * ppp > 16384)) ppp /= 2;
        int w = (int)ceil(image.size.width * ppp), h = (int)ceil(image.size.height * ppp);
        int16_t r[4];
        page_bounds(rec, r);
        int part[4];
        for (int k = 0; k < 4; ++k) {
            int across = k & 1, pixels = across ? w : h, extent = across ? r[3] - r[1] : r[2] - r[0];
            double at = (double)area[k] * pixels / (extent > 0 ? extent : 1);
            part[k] = (int)fmin(fmax(k < 2 ? floor(at) - 2 : ceil(at) + 2, 0), pixels);
        }
        qd_picture_part_to_cg(s->page, image, g2h(gr32(pic)), s32_handle_size(pic), w, h, part);
    }
    s32_handle_dispose(pic);
}

static struct pr_session *session_of_port(uint32_t port)
{
    pthread_mutex_lock(&port_lock);
    struct pr_session *s = with_port;
    while (s && s->port != port) s = s->next_port;
    pthread_mutex_unlock(&port_lock);
    return s;
}

static void to_port_origin(CGContextRef context, uint32_t rec)
{
    int16_t r[4];
    page_bounds(rec, r);
    CGContextTranslateCTM(context, -r[1], r[0]);
}

/* The page itself, in the port's coordinates. What QuickDraw drew so far goes onto it first. */
CGContextRef qd_begin_page_context(uint32_t port)
{
    struct pr_session *s = port ? session_of_port(port) : NULL;
    uint32_t rec = s && s->page && !s->lent ? qd_rec(port) : 0;
    if (!rec) return NULL;
    if (qd_pic_drawn(rec, NULL)) {
        uint32_t saved = enter_port(port);
        put_recorded(s, rec);
        record_page(s, rec);
        leave_port(saved, 0);
    }
    double units[2];
    CGRect on = port_on_page(s, units);
    CGContextSaveGState(s->page);
    CGContextTranslateCTM(s->page, on.origin.x, on.origin.y);
    CGContextScaleCTM(s->page, 1 / units[0], 1 / units[1]);
    s->lent_matrix = CGContextGetCTM(s->page);
    s->lent = 1;
    to_port_origin(s->page, rec);
    return CGContextRetain(s->page);
}

int qd_sync_page_context(CGContextRef context, uint32_t port)
{
    CGAffineTransform page;
    pthread_mutex_lock(&port_lock);
    struct pr_session *s = with_port;
    while (s && !(s->lent && s->page == context)) s = s->next_port;
    if (s) page = s->lent_matrix;
    pthread_mutex_unlock(&port_lock);
    if (!s) return 0;
    CGContextConcatCTM(context, CGAffineTransformInvert(CGContextGetCTM(context)));
    CGContextConcatCTM(context, page);
    to_port_origin(context, qd_rec(port));
    return 1;
}

int qd_end_page_context(uint32_t port)
{
    struct pr_session *s = port ? session_of_port(port) : NULL;
    if (!s || !s->lent) return 0;
    CGContextRestoreGState(s->page);
    s->lent = 0;
    return 1;
}

static void finish_print_port(struct pr_session *s)
{
    uint32_t port = s->port, rec = qd_rec(port);
    qd_end_page_context(port);
    forget_port(s);
    s->port = 0;
    if (!rec) return;
    uint32_t saved = enter_port(port);
    put_recorded(s, rec);
    leave_port(saved, port);
    toolbox("_DisposePort", &port, 1);
}

static OSStatus begin_page(struct pr *r, uint32_t guest_pf)
{
    struct pr_session *s = r->s;
    if (s->state != S_DOCUMENT) return kPMOutOfScope;
    if (s->error) return s->error;
    struct pr *f = guest_pf ? rec_of(guest_pf, K_FORMAT) : NULL;
    if (guest_pf && !f) return kPMInvalidParameter;
    PMOrientation o = orientation_of(f ? f->host : s->job_pf);
    page_geometry(s, o);
    if (s->host_job) {
        PMPageFormat page_pf = NULL;
        if (f) {
            PMCreatePageFormat(&page_pf);
            PMCopyPageFormat(s->job_pf, page_pf);
            PMSetOrientation(page_pf, o, false);
            PMSessionValidatePageFormat(r->host, page_pf, NULL);
        }
        OSStatus err = PMSessionBeginPageNoDialog(r->host, page_pf, NULL);
        if (page_pf) PMRelease(page_pf);
        CGContextRef ctx = NULL;
        if (err == noErr) err = PMSessionGetCGGraphicsContext(r->host, &ctx);
        if (err || !ctx) {
            s->error = err ? err : kPMGeneralError;
            return s->error;
        }
        s->page = ctx;
        CGContextSaveGState(ctx);
    } else {
        CGRect box = CGRectMake(0, 0, s->paper_w, s->paper_h);
        CFDataRef boxdata = CFDataCreate(NULL, (const UInt8 *)&box, sizeof(box));
        CFDictionaryRef info = CFDictionaryCreate(NULL, (const void **)&kCGPDFContextMediaBox, (const void **)&boxdata, 1,
                                                  &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CGPDFContextBeginPage(s->pdf, info);
        CFRelease(info);
        CFRelease(boxdata);
        s->page = s->pdf;
        CGContextSaveGState(s->page);
        if (is_landscape(o)) {
            CGContextTranslateCTM(s->page, 0, s->paper_h);
            CGContextRotateCTM(s->page, -M_PI / 2);
        }
    }
    s->state = S_PAGE;
    if (!s->job_cg) {
        s->port = make_print_port(s);
        if (!s->port) s32_warn("printing: could not make the QuickDraw print port");
    }
    return noErr;
}

static OSStatus end_page(struct pr *r)
{
    struct pr_session *s = r->s;
    if (s->state != S_PAGE) return kPMOutOfScope;
    if (s->port) finish_print_port(s);
    CGContextRestoreGState(s->page);
    OSStatus err = noErr;
    if (s->host_job) err = PMSessionEndPageNoDialog(r->host);
    else CGPDFContextEndPage(s->pdf);
    s->page = NULL;
    s->state = S_DOCUMENT;
    if (err) s->error = err;
    return err;
}

static OSStatus end_document(struct pr *r)
{
    struct pr_session *s = r->s;
    if (s->state == S_IDLE) return kPMOutOfScope;
    OSStatus err = s->state == S_PAGE ? end_page(r) : noErr;
    if (s->host_job) {
        OSStatus e = PMSessionEndDocumentNoDialog(r->host);
        if (e) s->error = err = e;
    } else if (s->pdf) {
        CGPDFContextClose(s->pdf);
    }
    CFURLRef preview = s->preview ? CFRetain(s->preview) : NULL;
    release_job(s);
    if (preview) {
        if (!s32_headless()) LSOpenCFURLRef(preview, NULL);
        CFRelease(preview);
    }
    return err;
}

static void session_gone(struct pr *r)
{
    if (r->s && r->s->state != S_IDLE) end_document(r);
}

static void job_call(struct gcall *c, int what, int cg)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!ok_args(c, r != NULL)) return;
    OSStatus s = kPMInvalidParameter;
    switch (what) {
    case 0: s = begin_document(r, A(c, 1), A(c, 2), cg ? 1 : r->s->cg_context); break;
    case 1: s = end_document(r); break;
    case 2: s = begin_page(r, A(c, 1)); break;
    case 3: s = end_page(r); break;
    }
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionBeginCGDocumentNoDialog) { job_call(c, 0, 1); }
BRIDGE(b_PMSessionBeginCGDocument) { job_call(c, 0, 1); }
BRIDGE(b_PMSessionBeginDocumentNoDialog) { job_call(c, 0, 0); }
BRIDGE(b_PMSessionBeginDocument) { job_call(c, 0, 0); }
BRIDGE(b_PMSessionEndDocumentNoDialog) { job_call(c, 1, 0); }
BRIDGE(b_PMSessionEndDocument) { job_call(c, 1, 0); }
BRIDGE(b_PMSessionBeginPageNoDialog) { job_call(c, 2, 0); }
BRIDGE(b_PMSessionBeginPage) { job_call(c, 2, 0); }
BRIDGE(b_PMSessionEndPageNoDialog) { job_call(c, 3, 0); }
BRIDGE(b_PMSessionEndPage) { job_call(c, 3, 0); }

BRIDGE(b_PMSessionGetCGGraphicsContext)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!ok_args(c, r && A(c, 1))) return;
    if (r->s->state != S_PAGE || !r->s->job_cg) {
        R32(c, (uint32_t)(r->s->state == S_PAGE ? kPMGeneralError : kPMOutOfScope));
        return;
    }
    gw32(A(c, 1), s32_cf_to_guest(r->s->page));
    R32(c, noErr);
}

BRIDGE(b_PMSessionGetGraphicsContext)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!ok_args(c, r && A(c, 2))) return;
    if (r->s->state != S_PAGE || (!r->s->job_cg && !r->s->port)) {
        R32(c, (uint32_t)kPMOutOfScope);
        return;
    }
    gw32(A(c, 2), r->s->job_cg ? s32_cf_to_guest(r->s->page) : r->s->port);
    R32(c, noErr);
}

static void colorsync_call(struct gcall *c, int on)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!ok_args(c, r != NULL)) return;
    if (r->s->state != S_PAGE) {
        R32(c, (uint32_t)kPMOutOfScope);
        return;
    }
    r->s->colorsync = on;
    R32(c, noErr);
}

BRIDGE(b_PMSessionEnableColorSync) { colorsync_call(c, 1); }
BRIDGE(b_PMSessionDisableColorSync) { colorsync_call(c, 0); }

BRIDGE(b_PMSetProfile)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 2) && A(c, 1) == SOURCE_PROFILE)) return;
    uint32_t slot = gcalloc(1, 4), args[2] = {slot, A(c, 2)};
    OSStatus s = (OSStatus)toolbox("_CMOpenProfile", args, 2);
    uint32_t prof = gr32(slot);
    gfree(slot);
    struct cs_profile *p = s == noErr && prof ? cs_profile_of(prof) : NULL;
    CFDataRef data = p ? cs_profile_copy_data(p) : NULL;
    if (!data) s = s ? s : kPMInvalidParameter;
    else if (CFDataGetLength(data) < 132 || CFDataGetBytePtr(data)[8] < 2) s = kPMNotImplemented;
    else s = PMPrintSettingsSetValue(ps, PROFILE_KEY, data, false);
    if (data) CFRelease(data);
    if (prof) cs_profile_close(prof);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionSetDestination)
{
    PMPrintSession session = SESSION(0);
    PMPrintSettings ps = SETTINGS(1);
    if (!ok_args(c, session && ps)) return;
    R32(c, (uint32_t)PMSessionSetDestination(session, ps, (PMDestinationType)A(c, 2), STR(3), (CFURLRef)CFA(c, 4)));
}

BRIDGE(b_PMSessionGetDestinationType)
{
    PMPrintSession session = SESSION(0);
    PMPrintSettings ps = SETTINGS(1);
    if (!ok_args(c, session && ps && A(c, 2))) return;
    PMDestinationType type = kPMDestinationPrinter;
    OSStatus s = PMSessionGetDestinationType(session, ps, &type);
    gw16(A(c, 2), type);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionCopyDestinationFormat)
{
    PMPrintSession session = SESSION(0);
    PMPrintSettings ps = SETTINGS(1);
    if (!ok_args(c, session && ps && A(c, 2))) return;
    CFStringRef v = NULL;
    OSStatus s = PMSessionCopyDestinationFormat(session, ps, &v);
    printer_copy_cf(c, 2, s, v);
}

BRIDGE(b_PMSessionCopyDestinationLocation)
{
    PMPrintSession session = SESSION(0);
    PMPrintSettings ps = SETTINGS(1);
    if (!ok_args(c, session && ps && A(c, 2))) return;
    CFURLRef v = NULL;
    OSStatus s = PMSessionCopyDestinationLocation(session, ps, &v);
    printer_copy_cf(c, 2, s, v);
}

BRIDGE(b_PMSessionCopyOutputFormatList)
{
    PMPrintSession session = SESSION(0);
    if (!ok_args(c, session && A(c, 2))) return;
    CFArrayRef v = NULL;
    OSStatus s = PMSessionCopyOutputFormatList(session, (PMDestinationType)A(c, 1), &v);
    printer_copy_cf(c, 2, s, v);
}

BRIDGE(b_PMPaperIsCustom)
{
    struct pr *r = rec_of(A(c, 0), K_PAPER);
    RBOOL(c, r && !r->not_custom && PMPaperIsCustom(r->host));
}

void carbon_add_dispatch_hook(void (*hook)(void));

enum { ANSWER_PANEL = -1, ANSWER_CANCEL, ANSWER_OK, ANSWER_PDF };

struct pending {
    struct pr *session;
    uint32_t done, window;
    int accepted;
    struct pending *next;
};

static struct pending *pending_first, **pending_last = &pending_first;

static void hold(struct pr *r)
{
    pthread_mutex_lock(&lock);
    ++r->count;
    pthread_mutex_unlock(&lock);
    if (r->kind != K_DIALOG) PMRetain(r->host);
}

static void drop(struct pr *r)
{
    pthread_mutex_lock(&lock);
    int last = --r->count <= 0;
    pthread_mutex_unlock(&lock);
    if (last && r->kind == K_SESSION) session_gone(r);
    if (r->kind != K_DIALOG) PMRelease(r->host);
    if (last) destroy(r);
}

static void run_pending(void)
{
    if (!__atomic_load_n(&pending_first, __ATOMIC_ACQUIRE)) return;
    for (;;) {
        pthread_mutex_lock(&lock);
        struct pending *p = pending_first;
        if (p) {
            pending_first = p->next;
            if (!pending_first) pending_last = &pending_first;
        }
        pthread_mutex_unlock(&lock);
        if (!p) return;
        if (p->done) {
            uint32_t args[3] = {p->session->guest, p->window, (uint32_t)(p->accepted ? 1 : 0)};
            cpu_call(p->done, args, 3);
        }
        drop(p->session);
        free(p);
    }
}

static void queue_done(struct pr *r, uint32_t done, uint32_t window, int accepted)
{
    struct pending *p = calloc(1, sizeof(*p));
    if (!p) s32_fatal("out of memory for printing sheets");
    hold(r);
    p->session = r;
    p->done = done;
    p->window = window;
    p->accepted = accepted;
    pthread_mutex_lock(&lock);
    *pending_last = p;
    pending_last = &p->next;
    pthread_mutex_unlock(&lock);
}

static int dialog_answer(char *path, size_t size)
{
    const char *a = getenv("S32_PRINT_DIALOG");
    if (!a || !a[0]) return s32_headless() ? ANSWER_CANCEL : ANSWER_PANEL;
    if (!strcmp(a, "ok")) return ANSWER_OK;
    if (!strncmp(a, "pdf:", 4) && a[4]) {
        snprintf(path, size, "%s", a + 4);
        return ANSWER_PDF;
    }
    return ANSWER_CANCEL;
}

static void apply_answer(struct pr *r, PMPrintSettings ps, int accepted, CFURLRef pdf)
{
    if (pdf && ps) PMSessionSetDestination(r->host, ps, kPMDestinationFile, kPMDocumentFormatPDF, pdf);
    if (!accepted && r->s->state != S_IDLE) r->s->error = kPMCancel;
}

struct sheet {
    struct pr *session;
    PMPrintSettings ps;
    uint32_t done, window;
};

static void sheet_ended(void *context, int accepted, CFURLRef pdf)
{
    struct sheet *k = context;
    apply_answer(k->session, k->ps, accepted, pdf);
    queue_done(k->session, k->done, k->window, accepted);
    if (k->ps) PMRelease(k->ps);
    drop(k->session);
    free(k);
}

struct dialog_call {
    int setup;
    uint32_t ps, pf;
    int has_options;
    uint32_t options;
    int sheet;
    uint32_t window, done;
};

static OSStatus run_dialog(struct pr *r, const struct dialog_call *d, int *accepted)
{
    struct pr *settings = d->ps ? rec_of(d->ps, K_SETTINGS) : NULL, *format = rec_of(d->pf, K_FORMAT);
    if (!format || (!d->setup && !settings)) return kPMInvalidParameter;
    PMPrintSettings ps = settings ? settings->host : NULL;
    char path[1024];
    int answer = dialog_answer(path, sizeof(path));
    struct pr_panel panel = {d->setup, d->setup ? NULL : ps, format->host, d->has_options, d->options, r->s->presets};
    CFURLRef pdf = NULL;
    int ok;
    if (answer == ANSWER_PANEL) {
        if (d->sheet) {
            struct sheet *k = calloc(1, sizeof(*k));
            if (!k) s32_fatal("out of memory for printing sheets");
            k->session = r;
            k->ps = d->setup ? NULL : ps;
            k->done = d->done;
            k->window = d->window;
            hold(r);
            if (k->ps) PMRetain(k->ps);
            if (pr_panel_sheet(&panel, d->window, sheet_ended, k)) return noErr;
            if (k->ps) PMRelease(k->ps);
            drop(r);
            free(k);
        }
        ok = pr_panel_modal(&panel, &pdf);
    } else {
        ok = answer != ANSWER_CANCEL;
        if (answer == ANSWER_PDF && !d->setup)
            pdf = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
    }
    apply_answer(r, d->setup ? NULL : ps, ok, pdf);
    if (pdf) CFRelease(pdf);
    if (d->sheet) queue_done(r, d->done, d->window, ok);
    *accepted = ok;
    return noErr;
}

static void dialog_bridge(struct gcall *c, struct dialog_call *d, uint32_t accepted_out)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!ok_args(c, r && (d->sheet || accepted_out))) return;
    int ok = 0;
    OSStatus s = run_dialog(r, d, &ok);
    if (s == noErr && !d->sheet) gw8(accepted_out, (uint8_t)ok);
    R32(c, (uint32_t)s);
}

static void session_sheets(struct gcall *c, struct dialog_call *d)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (r && r->s->use_sheets) {
        d->sheet = 1;
        d->window = r->s->sheet_window;
        d->done = r->s->sheet_done;
    }
}

BRIDGE(b_PMSessionPrintDialog)
{
    struct dialog_call d = {0, A(c, 1), A(c, 2), 0, 0, 0, 0, 0};
    session_sheets(c, &d);
    dialog_bridge(c, &d, A(c, 3));
}

BRIDGE(b_PMSessionPageSetupDialog)
{
    struct dialog_call d = {1, 0, A(c, 1), 0, 0, 0, 0, 0};
    session_sheets(c, &d);
    dialog_bridge(c, &d, A(c, 2));
}

BRIDGE(b_PMShowPrintDialogWithOptions)
{
    struct dialog_call d = {0, A(c, 1), A(c, 2), 1, A(c, 3), 0, 0, 0};
    dialog_bridge(c, &d, A(c, 4));
}

BRIDGE(b_PMShowPageSetupDialogAsSheet)
{
    struct dialog_call d = {1, 0, A(c, 1), 0, 0, 1, A(c, 2), A(c, 3)};
    dialog_bridge(c, &d, 0);
}

BRIDGE(b_PMShowPrintDialogWithOptionsAsSheet)
{
    struct dialog_call d = {0, A(c, 1), A(c, 2), 1, A(c, 3), 1, A(c, 4), A(c, 5)};
    dialog_bridge(c, &d, 0);
}

BRIDGE(b_PMSessionUseSheets)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!ok_args(c, r != NULL)) return;
    r->s->use_sheets = A(c, 1) != 0;
    r->s->sheet_window = A(c, 1);
    r->s->sheet_done = A(c, 1) ? A(c, 2) : 0;
    R32(c, noErr);
}

BRIDGE(b_PMSessionEnablePrinterPresets)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    CFStringRef type = STR(1);
    if (!ok_args(c, r != NULL)) return;
    if (r->s->presets) CFRelease(r->s->presets);
    r->s->presets = type && CFGetTypeID(type) == CFStringGetTypeID() ? CFStringCreateCopy(NULL, type)
                                                                      : CFRetain(CFSTR("All"));
    R32(c, noErr);
}

BRIDGE(b_PMSessionDisablePrinterPresets)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!ok_args(c, r != NULL)) return;
    if (r->s->presets) CFRelease(r->s->presets);
    r->s->presets = NULL;
    R32(c, noErr);
}

static struct pr *new_dialog(struct pr *session, int setup)
{
    struct pr *d = calloc(1, sizeof(*d));
    if (!d) s32_fatal("out of memory for printing records");
    d->magic = PR_MAGIC;
    d->kind = K_DIALOG;
    d->host = d;
    d->count = 1;
    pthread_mutex_lock(&lock);
    unsigned b = bucket_of(d);
    d->next = buckets[b];
    buckets[b] = d;
    d->guest = handle_for_opaque(d);
    d->sibling = session->s->dialogs;
    session->s->dialogs = d;
    if (setup) session->s->setup_dialog = d;
    else session->s->print_dialog = d;
    pthread_mutex_unlock(&lock);
    uint32_t make = bridge_lookup("_NewDialog");
    if (make) {
        uint32_t block = gcalloc(1, 16), items = s32_handle_new(2, 0);
        int16_t bounds[4] = {0, 0, 100, 200};
        qd_write_rect(block, bounds);
        if (items) gw16(gr32(items), 0xffff);
        uint32_t args[9] = {0, block, block + 8, 0, 5, 0xffffffffu, 0, 0, items};
        d->dialog = (uint32_t)cpu_call(make, args, 9);
        if (!d->dialog && items) s32_handle_dispose(items);
        gfree(block);
    }
    return d;
}

static OSStatus dialog_init(struct pr *r, uint32_t ps, uint32_t pf, int setup, int need_format, uint32_t out)
{
    int ok = r && out && (!need_format || rec_of(pf, K_FORMAT)) && (setup || rec_of(ps, K_SETTINGS));
    if (out) gw32(out, ok ? new_dialog(r, setup)->guest : 0);
    return ok ? noErr : kPMInvalidParameter;
}

BRIDGE(b_PMSessionPrintDialogInit)
{
    R32(c, (uint32_t)dialog_init(rec_of(A(c, 0), K_SESSION), A(c, 1), A(c, 2), 0, 1, A(c, 3)));
}

BRIDGE(b_PMSessionPageSetupDialogInit)
{
    R32(c, (uint32_t)dialog_init(rec_of(A(c, 0), K_SESSION), 0, A(c, 1), 1, 1, A(c, 2)));
}

static void dialog_main(struct gcall *c, int setup)
{
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    uint32_t accepted_out = A(c, setup ? 2 : 3), init = A(c, setup ? 3 : 4);
    if (!ok_args(c, r && accepted_out)) return;
    struct dialog_call d = {setup, setup ? 0 : A(c, 1), A(c, setup ? 1 : 2), 0, 0, 0, 0, 0};
    if (!rec_of(d.pf, K_FORMAT) || (!setup && !rec_of(d.ps, K_SETTINGS))) {
        R32(c, (uint32_t)kPMInvalidParameter);
        return;
    }
    struct pr *dialog = setup ? r->s->setup_dialog : r->s->print_dialog;
    if (!dialog) dialog = new_dialog(r, setup);
    if (init) {
        uint32_t slot = gcalloc(1, 4);
        gw32(slot, dialog->guest);
        uint32_t args[2] = {A(c, 1), slot};
        cpu_call(init, args, 2);
        gfree(slot);
    }
    int ok = 0;
    OSStatus s = run_dialog(r, &d, &ok);
    if (s == noErr) {
        dialog->accepted = ok;
        dialog->done = 1;
        gw8(accepted_out, (uint8_t)ok);
    }
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionPrintDialogMain) { dialog_main(c, 0); }
BRIDGE(b_PMSessionPageSetupDialogMain) { dialog_main(c, 1); }

static struct pr *dialog_of(const struct gcall *c)
{
    return rec_of(A(c, 0), K_DIALOG);
}

BRIDGE(b_PMGetDialogPtr)
{
    struct pr *d = dialog_of(c);
    if (!ok_args(c, d && A(c, 1))) return;
    gw32(A(c, 1), d->dialog);
    R32(c, noErr);
}

static void dialog_word(struct gcall *c, uint32_t *field, int set)
{
    if (!ok_args(c, field && (set || A(c, 1)))) return;
    if (set) *field = A(c, 1);
    else gw32(A(c, 1), *field);
    R32(c, noErr);
}

BRIDGE(b_PMGetItemProc) { struct pr *d = dialog_of(c); dialog_word(c, d ? &d->item_proc : NULL, 0); }
BRIDGE(b_PMSetItemProc) { struct pr *d = dialog_of(c); dialog_word(c, d ? &d->item_proc : NULL, 1); }
BRIDGE(b_PMGetModalFilterProc) { struct pr *d = dialog_of(c); dialog_word(c, d ? &d->filter_proc : NULL, 0); }
BRIDGE(b_PMSetModalFilterProc) { struct pr *d = dialog_of(c); dialog_word(c, d ? &d->filter_proc : NULL, 1); }

static void dialog_flag(struct gcall *c, int *field, int set)
{
    if (!ok_args(c, field && (set || A(c, 1)))) return;
    if (set) *field = (A(c, 1) & 0xff) != 0;
    else gw8(A(c, 1), (uint8_t)*field);
    R32(c, noErr);
}

BRIDGE(b_PMGetDialogAccepted) { struct pr *d = dialog_of(c); dialog_flag(c, d ? &d->accepted : NULL, 0); }
BRIDGE(b_PMSetDialogAccepted) { struct pr *d = dialog_of(c); dialog_flag(c, d ? &d->accepted : NULL, 1); }
BRIDGE(b_PMGetDialogDone) { struct pr *d = dialog_of(c); dialog_flag(c, d ? &d->done : NULL, 0); }
BRIDGE(b_PMSetDialogDone) { struct pr *d = dialog_of(c); dialog_flag(c, d ? &d->done : NULL, 1); }

static void put_bool_from(struct gcall *c, uint32_t out, OSStatus s, Boolean v)
{
    if (out) gw8(out, v);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionCreatePageFormatList)
{
    PMPrintSession session = SESSION(0);
    PMPrinter printer = PRINTER(1);
    if (!ok_args(c, session && printer && A(c, 2))) return;
    CFArrayRef list = NULL;
    OSStatus s = PMSessionCreatePageFormatList(session, printer, &list);
    put_cf_owned(A(c, 2), s == noErr && list ? guest_list(list, K_FORMAT) : NULL);
    if (list) CFRelease(list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionCreatePrinterList)
{
    PMPrintSession session = SESSION(0);
    if (!ok_args(c, session && A(c, 1))) return;
    PMPrinter current = NULL;
    OSStatus s = PMSessionGetCurrentPrinter(session, &current);
    CFStringRef current_id = s == noErr && current ? PMPrinterGetID(current) : NULL;
    CFMutableArrayRef names = CFArrayCreateMutable(NULL, 0, &kCFTypeArrayCallBacks);
    CFIndex index = -1;
    CFArrayRef printers = NULL;
    if (PMServerCreatePrinterList(kPMServerLocal, &printers) == noErr && printers) {
        for (CFIndex k = 0; k < CFArrayGetCount(printers); ++k) {
            PMPrinter p = (PMPrinter)CFArrayGetValueAtIndex(printers, k);
            CFStringRef name = PMPrinterGetName(p), id = PMPrinterGetID(p);
            if (!name) continue;
            if (index < 0 && current_id && id && CFEqual(id, current_id)) index = CFArrayGetCount(names);
            CFArrayAppendValue(names, name);
        }
    }
    if (printers) CFRelease(printers);
    if (index < 0 && current && PMPrinterGetName(current)) {
        index = CFArrayGetCount(names);
        CFArrayAppendValue(names, PMPrinterGetName(current));
    }
    put_cf_owned(A(c, 1), names);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(index < 0 ? 0 : index));
    put_guest(A(c, 3), K_PRINTER, current, 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMServerCreatePrinterList)
{
    if (!ok_args(c, A(c, 1) && !A(c, 0))) return;
    CFArrayRef list = NULL;
    OSStatus s = PMServerCreatePrinterList(kPMServerLocal, &list);
    put_cf_owned(A(c, 1), s == noErr && list ? guest_list(list, K_PRINTER) : NULL);
    if (list) CFRelease(list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterCopyPresets)
{
    PMPrinter printer = PRINTER(0);
    if (!ok_args(c, printer && A(c, 1))) return;
    CFArrayRef list = NULL;
    OSStatus s = PMPrinterCopyPresets(printer, &list);
    put_cf_owned(A(c, 1), s == noErr && list ? guest_list(list, K_PRESET) : NULL);
    if (list) CFRelease(list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetPaperList)
{
    struct pr *r = rec_of(A(c, 0), K_PRINTER);
    if (!ok_args(c, r && A(c, 1))) return;
    CFArrayRef list = NULL;
    OSStatus s = PMPrinterGetPaperList(r->host, &list);
    CFArrayRef out = NULL;
    if (s == noErr && list) {
        pthread_mutex_lock(&lock);
        if (!r->papers || r->host_papers != list) {
            if (r->papers) CFRelease(r->papers);
            r->papers = guest_list(list, K_PAPER);
            r->host_papers = list;
            for (CFIndex k = 0; k < CFArrayGetCount(list); ++k) {
                struct pr *p = adopt(K_PAPER, CFArrayGetValueAtIndex(list, k), 0);
                if (p && !p->printer) PMRetain(r->host), p->printer = r->host;
            }
        }
        out = r->papers;
        pthread_mutex_unlock(&lock);
    }
    put_cf(A(c, 1), out);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionGetCurrentPrinter)
{
    PMPrintSession session = SESSION(0);
    if (!ok_args(c, session && A(c, 1))) return;
    PMPrinter p = NULL;
    OSStatus s = PMSessionGetCurrentPrinter(session, &p);
    put_guest(A(c, 1), K_PRINTER, s == noErr ? p : NULL, 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionSetCurrentPMPrinter)
{
    PMPrintSession session = SESSION(0);
    PMPrinter printer = PRINTER(1);
    if (!ok_args(c, session && printer)) return;
    R32(c, (uint32_t)PMSessionSetCurrentPMPrinter(session, printer));
}

BRIDGE(b_PMSessionGetDataFromSession)
{
    PMPrintSession session = SESSION(0);
    if (!ok_args(c, session && STR(1) && A(c, 2))) return;
    CFTypeRef v = NULL;
    OSStatus s = PMSessionGetDataFromSession(session, STR(1), &v);
    put_cf(A(c, 2), s == noErr ? v : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionSetDataInSession)
{
    PMPrintSession session = SESSION(0);
    if (!ok_args(c, session && STR(1))) return;
    R32(c, (uint32_t)PMSessionSetDataInSession(session, STR(1), CFA(c, 2)));
}

BRIDGE(b_PMCreatePageFormat)
{
    if (!ok_args(c, A(c, 0) != 0)) return;
    PMPageFormat pf = NULL;
    OSStatus s = PMCreatePageFormat(&pf);
    put_guest(A(c, 0), K_FORMAT, s == noErr ? pf : NULL, 1);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionDefaultPageFormat)
{
    PMPrintSession session = SESSION(0);
    struct pr *f = rec_of(A(c, 1), K_FORMAT);
    if (!ok_args(c, session && f)) return;
    OSStatus s = PMSessionDefaultPageFormat(session, f->host);
    if (s == noErr) f->res.hRes = f->res.vRes = 72;
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMCopyPageFormat)
{
    struct pr *from = rec_of(A(c, 0), K_FORMAT), *to = rec_of(A(c, 1), K_FORMAT);
    if (!ok_args(c, from && to)) return;
    OSStatus s = PMCopyPageFormat(from->host, to->host);
    if (s == noErr) to->res = from->res;
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMCreatePageFormatWithPMPaper)
{
    PMPaper paper = PAPER(1);
    if (!ok_args(c, paper && A(c, 0))) return;
    PMPageFormat pf = NULL;
    OSStatus s = PMCreatePageFormatWithPMPaper(&pf, paper);
    put_guest(A(c, 0), K_FORMAT, s == noErr ? pf : NULL, 1);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPageFormatCreateDataRepresentation)
{
    struct pr *f = rec_of(A(c, 0), K_FORMAT);
    if (!ok_args(c, f && A(c, 1))) return;
    OSStatus s;
    CFDataRef data = format_data(f, (PMDataFormat)A(c, 2), &s);
    put_cf_owned(A(c, 1), data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPageFormatCreateWithDataRepresentation)
{
    CFDataRef data = (CFDataRef)CFA(c, 0);
    if (!ok_args(c, data && CFGetTypeID(data) == CFDataGetTypeID() && A(c, 1))) return;
    R32(c, (uint32_t)format_from_data(data, A(c, 1)));
}

BRIDGE(b_PMGetOrientation)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    PMOrientation o = 0;
    OSStatus s = PMGetOrientation(pf, &o);
    gw16(A(c, 1), o);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSetOrientation)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf != NULL)) return;
    R32(c, (uint32_t)PMSetOrientation(pf, (PMOrientation)A(c, 1), (Boolean)(A(c, 2) & 0xff)));
}

BRIDGE(b_PMGetPageFormatExtendedData)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 2))) return;
    UInt32 size = gr32(A(c, 2));
    OSStatus s = PMGetPageFormatExtendedData(pf, A(c, 1), &size, A(c, 3) ? g2h(A(c, 3)) : NULL);
    gw32(A(c, 2), size);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSetPageFormatExtendedData)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf != NULL)) return;
    R32(c, (uint32_t)PMSetPageFormatExtendedData(pf, A(c, 1), A(c, 2), A(c, 3) ? g2h(A(c, 3)) : NULL));
}

BRIDGE(b_PMPageFormatGetPrinterID)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    CFStringRef id = NULL;
    OSStatus s = PMPageFormatGetPrinterID(pf, &id);
    put_cf(A(c, 1), s == noErr ? id : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetScale)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    double v = 0;
    OSStatus s = PMGetScale(pf, &v);
    put_double(A(c, 1), v);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSetScale)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf != NULL)) return;
    R32(c, (uint32_t)PMSetScale(pf, AD(c, 1)));
}

static void unadjusted_rect(struct gcall *c, int paper)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    PMRect r = {0, 0, 0, 0};
    OSStatus s = paper ? PMGetUnadjustedPaperRect(pf, &r) : PMGetUnadjustedPageRect(pf, &r);
    put_rect(A(c, 1), &r);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetUnadjustedPageRect) { unadjusted_rect(c, 0); }
BRIDGE(b_PMGetUnadjustedPaperRect) { unadjusted_rect(c, 1); }

BRIDGE(b_PMCreatePrintSettings)
{
    if (!ok_args(c, A(c, 0) != 0)) return;
    PMPrintSettings ps = NULL;
    OSStatus s = PMCreatePrintSettings(&ps);
    put_guest(A(c, 0), K_SETTINGS, s == noErr ? ps : NULL, 1);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionDefaultPrintSettings)
{
    PMPrintSession session = SESSION(0);
    PMPrintSettings ps = SETTINGS(1);
    if (!ok_args(c, session && ps)) return;
    R32(c, (uint32_t)PMSessionDefaultPrintSettings(session, ps));
}

BRIDGE(b_PMSessionValidatePrintSettings)
{
    PMPrintSession session = SESSION(0);
    PMPrintSettings ps = SETTINGS(1);
    if (!ok_args(c, session && ps)) return;
    Boolean changed = false;
    OSStatus s = PMSessionValidatePrintSettings(session, ps, &changed);
    put_bool_from(c, A(c, 2), s, changed);
}

BRIDGE(b_PMCopyPrintSettings)
{
    PMPrintSettings from = SETTINGS(0), to = SETTINGS(1);
    if (!ok_args(c, from && to)) return;
    R32(c, (uint32_t)PMCopyPrintSettings(from, to));
}

BRIDGE(b_PMPrintSettingsCreateDataRepresentation)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    CFDataRef data = NULL;
    OSStatus s = PMPrintSettingsCreateDataRepresentation(ps, &data, (PMDataFormat)A(c, 2));
    put_cf_owned(A(c, 1), s == noErr ? data : NULL);
    if (s && data) CFRelease(data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrintSettingsCreateWithDataRepresentation)
{
    CFDataRef data = (CFDataRef)CFA(c, 0);
    if (!ok_args(c, data && CFGetTypeID(data) == CFDataGetTypeID() && A(c, 1))) return;
    R32(c, (uint32_t)settings_from_data(data, A(c, 1)));
}

BRIDGE(b_PMGetCollate)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    Boolean v = false;
    OSStatus s = PMGetCollate(ps, &v);
    put_bool_from(c, A(c, 1), s, v);
}

static void get_u32(struct gcall *c, OSStatus (*get)(PMPrintSettings, UInt32 *))
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    UInt32 v = 0;
    OSStatus s = get(ps, &v);
    gw32(A(c, 1), v);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetCopies) { get_u32(c, PMGetCopies); }
BRIDGE(b_PMGetFirstPage) { get_u32(c, PMGetFirstPage); }
BRIDGE(b_PMGetLastPage) { get_u32(c, PMGetLastPage); }

BRIDGE(b_PMGetDuplex)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    PMDuplexMode v = 0;
    OSStatus s = PMGetDuplex(ps, &v);
    gw32(A(c, 1), v);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetPageRange)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1) && A(c, 2))) return;
    UInt32 lo = 0, hi = 0;
    OSStatus s = PMGetPageRange(ps, &lo, &hi);
    gw32(A(c, 1), lo);
    gw32(A(c, 2), hi);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrintSettingsGetJobName)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    CFStringRef name = NULL;
    OSStatus s = PMPrintSettingsGetJobName(ps, &name);
    put_cf(A(c, 1), s == noErr ? name : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrintSettingsGetValue)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && STR(1) && A(c, 2))) return;
    CFTypeRef v = NULL;
    OSStatus s = PMPrintSettingsGetValue(ps, STR(1), &v);
    put_cf(A(c, 2), s == noErr ? v : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSetCollate)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps != NULL)) return;
    R32(c, (uint32_t)PMSetCollate(ps, (Boolean)(A(c, 1) & 0xff)));
}

static void set_u32_locked(struct gcall *c, OSStatus (*set)(PMPrintSettings, UInt32, Boolean))
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps != NULL)) return;
    R32(c, (uint32_t)set(ps, A(c, 1), (Boolean)(A(c, 2) & 0xff)));
}

BRIDGE(b_PMSetCopies) { set_u32_locked(c, PMSetCopies); }
BRIDGE(b_PMSetFirstPage) { set_u32_locked(c, PMSetFirstPage); }
BRIDGE(b_PMSetLastPage) { set_u32_locked(c, PMSetLastPage); }

BRIDGE(b_PMSetDuplex)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps != NULL)) return;
    R32(c, (uint32_t)PMSetDuplex(ps, A(c, 1)));
}

BRIDGE(b_PMSetPageRange)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps != NULL)) return;
    R32(c, (uint32_t)PMSetPageRange(ps, A(c, 1), A(c, 2)));
}

BRIDGE(b_PMPrintSettingsSetJobName)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps != NULL)) return;
    R32(c, (uint32_t)PMPrintSettingsSetJobName(ps, STR(1)));
}

BRIDGE(b_PMPrintSettingsSetValue)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && STR(1))) return;
    R32(c, (uint32_t)PMPrintSettingsSetValue(ps, STR(1), CFA(c, 2), (Boolean)(A(c, 3) & 0xff)));
}

BRIDGE(b_PMPrintSettingsCopyAsDictionary)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    CFDictionaryRef d = NULL;
    OSStatus s = PMPrintSettingsCopyAsDictionary(ps, &d);
    put_cf_owned(A(c, 1), s == noErr ? d : NULL);
    if (s && d) CFRelease(d);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrintSettingsCopyKeys)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    CFArrayRef keys = NULL;
    OSStatus s = PMPrintSettingsCopyKeys(ps, &keys);
    put_cf_owned(A(c, 1), s == noErr ? keys : NULL);
    if (s && keys) CFRelease(keys);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMCreateGenericPrinter)
{
    if (!ok_args(c, A(c, 0) != 0)) return;
    PMPrinter p = NULL;
    OSStatus s = PMCreateGenericPrinter(&p);
    put_guest(A(c, 0), K_PRINTER, s == noErr ? p : NULL, 1);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterCreateFromPrinterID)
{
    CFStringRef id = STR(0);
    R32(c, id ? guest_of(K_PRINTER, PMPrinterCreateFromPrinterID(id), 1) : 0);
}

static void printer_copy_cf(struct gcall *c, unsigned out, OSStatus s, CFTypeRef v)
{
    put_cf_owned(A(c, out), s == noErr ? v : NULL);
    if (s && v) CFRelease(v);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterCopyDescriptionURL)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 2))) return;
    CFURLRef url = NULL;
    OSStatus s = PMPrinterCopyDescriptionURL(p, STR(1), &url);
    printer_copy_cf(c, 2, s, url);
}

BRIDGE(b_PMPrinterCopyDeviceURI)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    CFURLRef url = NULL;
    OSStatus s = PMPrinterCopyDeviceURI(p, &url);
    printer_copy_cf(c, 1, s, url);
}

BRIDGE(b_PMPrinterCopyHostName)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    CFStringRef name = NULL;
    OSStatus s = PMPrinterCopyHostName(p, &name);
    printer_copy_cf(c, 1, s, name);
}

BRIDGE(b_PMPrinterGetCommInfo)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p != NULL)) return;
    Boolean a = false, b = false;
    OSStatus s = PMPrinterGetCommInfo(p, &a, &b);
    if (A(c, 1)) gw8(A(c, 1), a);
    if (A(c, 2)) gw8(A(c, 2), b);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetID)
{
    PMPrinter p = PRINTER(0);
    R32(c, p ? s32_cf_to_guest(PMPrinterGetID(p)) : 0);
}

BRIDGE(b_PMPrinterGetLocation)
{
    PMPrinter p = PRINTER(0);
    R32(c, p ? s32_cf_to_guest(PMPrinterGetLocation(p)) : 0);
}

BRIDGE(b_PMPrinterGetName)
{
    PMPrinter p = PRINTER(0);
    R32(c, p ? s32_cf_to_guest(PMPrinterGetName(p)) : 0);
}

BRIDGE(b_PMPrinterGetDriverCreator)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    OSType v = 0;
    OSStatus s = PMPrinterGetDriverCreator(p, &v);
    gw32(A(c, 1), v);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetDriverReleaseInfo)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    VersRec v;
    memset(&v, 0, sizeof(v));
    OSStatus s = PMPrinterGetDriverReleaseInfo(p, &v);
    memcpy(g2h(A(c, 1)), &v, GUEST_VERSREC);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetPrinterResolutionCount)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    UInt32 n = 0;
    OSStatus s = PMPrinterGetPrinterResolutionCount(p, &n);
    gw32(A(c, 1), n);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetIndexedPrinterResolution)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 2))) return;
    PMResolution res = {0, 0};
    OSStatus s = PMPrinterGetIndexedPrinterResolution(p, A(c, 1), &res);
    memcpy(g2h(A(c, 2)), &res, sizeof(res));
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetOutputResolution)
{
    PMPrinter p = PRINTER(0);
    PMPrintSettings ps = SETTINGS(1);
    if (!ok_args(c, p && ps && A(c, 2))) return;
    PMResolution res = {0, 0};
    OSStatus s = PMPrinterGetOutputResolution(p, ps, &res);
    if (!s) memcpy(g2h(A(c, 2)), &res, sizeof(res));
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterSetOutputResolution)
{
    PMPrinter p = PRINTER(0);
    PMPrintSettings ps = SETTINGS(1);
    if (!ok_args(c, p && ps && A(c, 2))) return;
    PMResolution res;
    memcpy(&res, g2h(A(c, 2)), sizeof(res));
    R32(c, (uint32_t)PMPrinterSetOutputResolution(p, ps, &res));
}

BRIDGE(b_PMPrinterGetLanguageInfo)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    PMLanguageInfo info;
    memset(&info, 0, sizeof(info));
    OSStatus s = PMPrinterGetLanguageInfo(p, &info);
    memcpy(g2h(A(c, 1)), &info, GUEST_LANGUAGE_INFO);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetMakeAndModelName)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    CFStringRef name = NULL;
    OSStatus s = PMPrinterGetMakeAndModelName(p, &name);
    put_cf(A(c, 1), s == noErr ? name : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetMimeTypes)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 2))) return;
    CFArrayRef types = NULL;
    OSStatus s = PMPrinterGetMimeTypes(p, SETTINGS(1), &types);
    put_cf(A(c, 2), s == noErr ? types : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterGetState)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    PMPrinterState v = 0;
    OSStatus s = PMPrinterGetState(p, &v);
    gw16(A(c, 1), v);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterIsFavorite)
{
    PMPrinter p = PRINTER(0);
    RBOOL(c, p && PMPrinterIsFavorite(p));
}

BRIDGE(b_PMPrinterIsPostScriptCapable)
{
    PMPrinter p = PRINTER(0);
    RBOOL(c, p && PMPrinterIsPostScriptCapable(p));
}

BRIDGE(b_PMPrinterIsPostScriptPrinter)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    Boolean v = false;
    OSStatus s = PMPrinterIsPostScriptPrinter(p, &v);
    put_bool_from(c, A(c, 1), s, v);
}

BRIDGE(b_PMPrinterIsRemote)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    Boolean v = false;
    OSStatus s = PMPrinterIsRemote(p, &v);
    put_bool_from(c, A(c, 1), s, v);
}

BRIDGE(b_PMPresetCopyName)
{
    PMPreset preset = PRESET(0);
    if (!ok_args(c, preset && A(c, 1))) return;
    CFStringRef name = NULL;
    OSStatus s = PMPresetCopyName(preset, &name);
    printer_copy_cf(c, 1, s, name);
}

BRIDGE(b_PMPresetCreatePrintSettings)
{
    PMPreset preset = PRESET(0);
    PMPrintSession session = SESSION(1);
    if (!ok_args(c, preset && session && A(c, 2))) return;
    PMPrintSettings ps = NULL;
    OSStatus s = PMPresetCreatePrintSettings(preset, session, &ps);
    put_guest(A(c, 2), K_SETTINGS, s == noErr ? ps : NULL, 1);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPresetGetAttributes)
{
    PMPreset preset = PRESET(0);
    if (!ok_args(c, preset && A(c, 1))) return;
    CFDictionaryRef d = NULL;
    OSStatus s = PMPresetGetAttributes(preset, &d);
    put_cf(A(c, 1), s == noErr ? d : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMGetPageFormatPaper)
{
    PMPageFormat pf = FORMAT(0);
    if (!ok_args(c, pf && A(c, 1))) return;
    PMPaper paper = NULL;
    OSStatus s = PMGetPageFormatPaper(pf, &paper);
    put_guest(A(c, 1), K_PAPER, s == noErr ? paper : NULL, 0);
    R32(c, (uint32_t)s);
}

static void paper_double(struct gcall *c, OSStatus (*get)(PMPaper, double *))
{
    PMPaper paper = PAPER(0);
    if (!ok_args(c, paper && A(c, 1))) return;
    double v = 0;
    OSStatus s = get(paper, &v);
    put_double(A(c, 1), v);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPaperGetWidth) { paper_double(c, PMPaperGetWidth); }
BRIDGE(b_PMPaperGetHeight) { paper_double(c, PMPaperGetHeight); }

BRIDGE(b_PMPaperGetMargins)
{
    PMPaper paper = PAPER(0);
    if (!ok_args(c, paper && A(c, 1))) return;
    PMPaperMargins m = {0, 0, 0, 0};
    OSStatus s = PMPaperGetMargins(paper, &m);
    put_rect(A(c, 1), &m);
    R32(c, (uint32_t)s);
}

static void paper_string(struct gcall *c, OSStatus (*get)(PMPaper, CFStringRef *))
{
    PMPaper paper = PAPER(0);
    if (!ok_args(c, paper && A(c, 1))) return;
    CFStringRef v = NULL;
    OSStatus s = get(paper, &v);
    put_cf(A(c, 1), s == noErr ? v : NULL);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPaperGetID) { paper_string(c, PMPaperGetID); }
BRIDGE(b_PMPaperGetPPDPaperName) { paper_string(c, PMPaperGetPPDPaperName); }

static PMPrinter current_printer(struct pr *session)
{
    PMPrinter p = NULL;
    return session && PMSessionGetCurrentPrinter(session->host, &p) == noErr ? p : NULL;
}

static OSStatus printer_resolution(PMPrinter printer, uint32_t tag, PMResolution *out)
{
    UInt32 n = 0;
    if (!printer) return kPMInvalidParameter;
    if (PMPrinterGetPrinterResolutionCount(printer, &n) || n == 0) return kPMNotImplemented;
    if (tag == 'dftr') {
        out->hRes = out->vRes = 72;
        return noErr;
    }
    int min = tag == 'mnrg' || tag == 'mins', square = tag == 'mins' || tag == 'maxs';
    if (!min && tag != 'mxrg' && tag != 'maxs') return kPMInvalidParameter;
    int found = 0, any_square = 0;
    for (UInt32 k = 1; k <= n; ++k) {
        PMResolution r;
        if (PMPrinterGetIndexedPrinterResolution(printer, k, &r) == noErr && r.hRes == r.vRes) any_square = 1;
    }
    for (UInt32 k = 1; k <= n; ++k) {
        PMResolution r;
        if (PMPrinterGetIndexedPrinterResolution(printer, k, &r)) continue;
        if (square && any_square && r.hRes != r.vRes) continue;
        double area = r.hRes * r.vRes, best = out->hRes * out->vRes;
        if (!found || (min ? area < best : area > best)) *out = r;
        found = 1;
    }
    return found ? noErr : kPMNotImplemented;
}

BRIDGE(b_PMPrinterGetPrinterResolution)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 2))) return;
    PMResolution r = {0, 0};
    OSStatus s = printer_resolution(p, A(c, 1), &r);
    if (s == noErr) memcpy(g2h(A(c, 2)), &r, sizeof(r));
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMSessionSetCurrentPrinter)
{
    PMPrintSession session = SESSION(0);
    CFStringRef name = STR(1);
    if (!ok_args(c, session && name && CFGetTypeID(name) == CFStringGetTypeID())) return;
    CFArrayRef list = NULL;
    OSStatus s = kPMInvalidPrinter;
    if (PMServerCreatePrinterList(kPMServerLocal, &list) == noErr && list) {
        for (CFIndex k = 0; k < CFArrayGetCount(list); ++k) {
            PMPrinter p = (PMPrinter)CFArrayGetValueAtIndex(list, k);
            CFStringRef pn = PMPrinterGetName(p), id = PMPrinterGetID(p);
            if ((pn && CFEqual(pn, name)) || (id && CFEqual(id, name))) {
                s = PMSessionSetCurrentPMPrinter(session, p);
                break;
            }
        }
    }
    if (list) CFRelease(list);
    R32(c, (uint32_t)s);
}

static CFURLRef sent_file(CFStringRef mime)
{
    const char *ext = mime && CFEqual(mime, CFSTR("application/pdf"))          ? "pdf"
                      : mime && CFEqual(mime, CFSTR("application/postscript")) ? "ps"
                                                                                : "dat";
    const char *tmp = getenv("TMPDIR");
    if (!tmp || !tmp[0]) tmp = "/tmp/";
    char path[1024];
    pthread_mutex_lock(&lock);
    int n = ++printer_jobs;
    pthread_mutex_unlock(&lock);
    snprintf(path, sizeof(path), "%s%s32Silicon print %d.%s", tmp, tmp[strlen(tmp) - 1] == '/' ? "" : "/", n, ext);
    return CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path, (CFIndex)strlen(path), false);
}

static OSStatus send_data(CFStringRef mime, CFDataRef data)
{
    if (!data) return kPMInvalidParameter;
    CFURLRef out = sent_file(mime);
    OSStatus s = write_url(out, data);
    CFRelease(out);
    return s;
}

BRIDGE(b_PMPrinterPrintWithFile)
{
    PMPrinter p = PRINTER(0);
    CFURLRef url = (CFURLRef)CFA(c, 4);
    if (!ok_args(c, p && url)) return;
    if (!s32_headless()) {
        R32(c, (uint32_t)PMPrinterPrintWithFile(p, SETTINGS(1), FORMAT(2), STR(3), url));
        return;
    }
    OSStatus s;
    CFDataRef data = read_url(url, &s);
    if (data) s = send_data(STR(3), data);
    if (data) CFRelease(data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrinterPrintWithProvider)
{
    PMPrinter p = PRINTER(0);
    CGDataProviderRef provider = (CGDataProviderRef)CFA(c, 4);
    if (!ok_args(c, p && provider && CFGetTypeID(provider) == CGDataProviderGetTypeID())) return;
    if (!s32_headless()) {
        R32(c, (uint32_t)PMPrinterPrintWithProvider(p, SETTINGS(1), FORMAT(2), STR(3), provider));
        return;
    }
    CFDataRef data = CGDataProviderCopyData(provider);
    OSStatus s = send_data(STR(3), data);
    if (data) CFRelease(data);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMWorkflowSubmitPDFWithOptions)
{
    if (s32_headless()) {
        R32(c, noErr);
        return;
    }
    R32(c, (uint32_t)PMWorkflowSubmitPDFWithOptions((CFURLRef)CFA(c, 0), STR(1), AS(c, 2), (CFURLRef)CFA(c, 3)));
}

BRIDGE(b_PMWorkflowSubmitPDFWithSettings)
{
    if (s32_headless()) {
        R32(c, noErr);
        return;
    }
    R32(c, (uint32_t)PMWorkflowSubmitPDFWithSettings((CFURLRef)CFA(c, 0), SETTINGS(1), (CFURLRef)CFA(c, 2)));
}

BRIDGE(b_PMPrinterSendCommand)
{
    PMPrinter p = PRINTER(0);
    if (s32_headless()) {
        R32(c, (uint32_t)kPMNotImplemented);
        return;
    }
    if (!ok_args(c, p != NULL)) return;
    R32(c, (uint32_t)PMPrinterSendCommand(p, STR(1), STR(2), (CFDictionaryRef)CFA(c, 3)));
}

static OSStatus postscript(struct pr *r)
{
    return r ? kPMInvalidPrintSession : kPMOutOfScope;
}

BRIDGE(b_PMSessionPostScript) { R32(c, (uint32_t)postscript(rec_of(A(c, 0), K_SESSION))); }
BRIDGE(b_PMSessionSetPSInjectionData) { R32(c, (uint32_t)kPMInvalidPrintSession); }
BRIDGE(b_PMSessionSetIdleProc) { R32(c, noErr); }
BRIDGE(b_PMServerLaunchPrinterBrowser) { R32(c, (uint32_t)kPMNotImplemented); }

BRIDGE(b_PMSessionGeneral)
{
    R32(c, (uint32_t)(rec_of(A(c, 0), K_SESSION) ? kPMNotImplemented : kPMOutOfScope));
}

BRIDGE(b_PMPrinterGetDescriptionURL)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 2))) return;
    CFURLRef url = NULL;
    OSStatus s = PMPrinterCopyDescriptionURL(p, STR(1), &url);
    printer_copy_cf(c, 2, s, url);
}

BRIDGE(b_PMPrinterGetDeviceURI)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    CFURLRef url = NULL;
    OSStatus s = PMPrinterCopyDeviceURI(p, &url);
    printer_copy_cf(c, 1, s, url);
}

BRIDGE(b_PMWorkflowCopyItems)
{
    if (!ok_args(c, A(c, 0) != 0)) return;
    CFArrayRef items = NULL;
    OSStatus s = PMWorkflowCopyItems(&items);
    printer_copy_cf(c, 0, s, items);
}

BRIDGE(b_PMPrinterWritePostScriptToURL)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p != NULL)) return;
    R32(c, (uint32_t)PMPrinterWritePostScriptToURL(p, SETTINGS(1), FORMAT(2), STR(3), (CFURLRef)CFA(c, 4),
                                                   (CFURLRef)CFA(c, 5)));
}

static void options_out(struct gcall *c, uint32_t out, OSStatus s, char *options)
{
    if (out) gw32(out, s == noErr && options ? gstrdup(options) : 0);
    free(options);
    R32(c, (uint32_t)s);
}

BRIDGE(b_PMPrintSettingsToOptions)
{
    PMPrintSettings ps = SETTINGS(0);
    if (!ok_args(c, ps && A(c, 1))) return;
    char *options = NULL;
    OSStatus s = PMPrintSettingsToOptions(ps, &options);
    options_out(c, A(c, 1), s, options);
}

BRIDGE(b_PMPrintSettingsToOptionsWithPrinterAndPageFormat)
{
    PMPrintSettings ps = SETTINGS(0);
    PMPrinter p = PRINTER(1);
    if (!ok_args(c, ps && p && A(c, 3))) return;
    char *options = NULL;
    OSStatus s = PMPrintSettingsToOptionsWithPrinterAndPageFormat(ps, p, FORMAT(2), &options);
    options_out(c, A(c, 3), s, options);
}

BRIDGE(b_PMPrinterCopyState)
{
    PMPrinter p = PRINTER(0);
    if (!ok_args(c, p && A(c, 1))) return;
    CFDictionaryRef state = NULL;
    OSStatus s = PMPrinterCopyState(p, &state);
    printer_copy_cf(c, 1, s, state);
}

BRIDGE(b_PMCopyAvailablePPDs)
{
    if (!ok_args(c, A(c, 1) != 0)) return;
    CFArrayRef ppds = NULL;
    OSStatus s = PMCopyAvailablePPDs((PMPPDDomain)A(c, 0), &ppds);
    printer_copy_cf(c, 1, s, ppds);
}

BRIDGE(b_PMCopyLocalizedPPD)
{
    if (!ok_args(c, CFA(c, 0) && A(c, 1))) return;
    CFURLRef url = NULL;
    OSStatus s = PMCopyLocalizedPPD((CFURLRef)CFA(c, 0), &url);
    printer_copy_cf(c, 1, s, url);
}

BRIDGE(b_PMCopyPPDData)
{
    if (!ok_args(c, CFA(c, 0) && A(c, 1))) return;
    CFDataRef data = NULL;
    OSStatus s = PMCopyPPDData((CFURLRef)CFA(c, 0), &data);
    printer_copy_cf(c, 1, s, data);
}

BRIDGE(b_PMPaperCreateLocalizedName)
{
    PMPaper paper = PAPER(0);
    PMPrinter p = PRINTER(1);
    if (!ok_args(c, paper && p && A(c, 2))) return;
    CFStringRef name = NULL;
    OSStatus s = PMPaperCreateLocalizedName(paper, p, &name);
    printer_copy_cf(c, 2, s, name);
}

BRIDGE(b_PMPaperGetPrinterID) { paper_string(c, PMPaperGetPrinterID); }

static struct pr *implicit;
static OSStatus classic_error;

static void classic(struct gcall *c, OSStatus s)
{
    classic_error = s;
    R32(c, (uint32_t)s);
}

static OSStatus forward(struct gcall *c, bridge_fn fn, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3, uint32_t a4)
{
    uint32_t args[5] = {a0, a1, a2, a3, a4};
    struct gcall k = *c;
    k.args = args;
    k.eax = 0;
    fn(&k);
    return (OSStatus)k.eax;
}

#define CLASSIC_SCOPE()                  \
    do {                                 \
        if (!implicit) {                 \
            classic(c, kPMOutOfScope);   \
            return;                      \
        }                                \
    } while (0)

#define CLASSIC_FORWARD(fn, a0, a1, a2, a3, a4)              \
    do {                                                     \
        CLASSIC_SCOPE();                                     \
        classic(c, forward(c, fn, a0, a1, a2, a3, a4));      \
    } while (0)

BRIDGE(b_PMBegin)
{
    if (implicit) {
        R32(c, (uint32_t)kPMOutOfScope);
        return;
    }
    pthread_mutex_lock(&lock);
    PMPrintSession session = NULL;
    OSStatus s = PMCreateSession(&session);
    if (s == noErr && session) {
        if (default_printer) PMSessionSetCurrentPMPrinter(session, default_printer);
        implicit = adopt(K_SESSION, session, 1);
    }
    pthread_mutex_unlock(&lock);
    classic(c, s);
}

BRIDGE(b_PMEnd)
{
    CLASSIC_SCOPE();
    pthread_mutex_lock(&lock);
    struct pr *gone = implicit;
    implicit = NULL;
    pthread_mutex_unlock(&lock);
    drop(gone);
    classic(c, noErr);
}

BRIDGE(b_PMError) { R32(c, (uint32_t)(implicit ? classic_error : kPMOutOfScope)); }

BRIDGE(b_PMSetError)
{
    classic_error = (OSStatus)A(c, 0);
    R32(c, noErr);
}

BRIDGE(b_PMNewPageFormat) { R32(c, (uint32_t)forward(c, b_PMCreatePageFormat, A(c, 0), 0, 0, 0, 0)); }
BRIDGE(b_PMNewPrintSettings) { R32(c, (uint32_t)forward(c, b_PMCreatePrintSettings, A(c, 0), 0, 0, 0, 0)); }
BRIDGE(b_PMDisposePageFormat) { CLASSIC_FORWARD(b_PMRelease, A(c, 0), 0, 0, 0, 0); }
BRIDGE(b_PMDisposePrintSettings) { CLASSIC_FORWARD(b_PMRelease, A(c, 0), 0, 0, 0, 0); }
BRIDGE(b_PMDefaultPageFormat) { CLASSIC_FORWARD(b_PMSessionDefaultPageFormat, implicit->guest, A(c, 0), 0, 0, 0); }
BRIDGE(b_PMDefaultPrintSettings) { CLASSIC_FORWARD(b_PMSessionDefaultPrintSettings, implicit->guest, A(c, 0), 0, 0, 0); }

BRIDGE(b_PMValidatePageFormat)
{
    CLASSIC_FORWARD(b_PMSessionValidatePageFormat, implicit->guest, A(c, 0), A(c, 1), 0, 0);
}

BRIDGE(b_PMValidatePrintSettings)
{
    CLASSIC_FORWARD(b_PMSessionValidatePrintSettings, implicit->guest, A(c, 0), A(c, 1), 0, 0);
}

BRIDGE(b_PMBeginDocument)
{
    CLASSIC_SCOPE();
    if (!A(c, 2)) {
        classic(c, kPMInvalidParameter);
        return;
    }
    OSStatus s = begin_document(implicit, A(c, 0), A(c, 1), implicit->s->cg_context);
    gw32(A(c, 2), s == noErr ? implicit->guest : 0);
    classic(c, s);
}

static void classic_context(struct gcall *c, int what)
{
    CLASSIC_SCOPE();
    struct pr *r = rec_of(A(c, 0), K_SESSION);
    if (!r) {
        classic(c, kPMInvalidParameter);
        return;
    }
    classic(c, what == 0 ? end_document(r) : what == 1 ? begin_page(r, 0) : end_page(r));
}

BRIDGE(b_PMEndDocument) { classic_context(c, 0); }
BRIDGE(b_PMBeginPage) { classic_context(c, 1); }
BRIDGE(b_PMEndPage) { classic_context(c, 2); }
BRIDGE(b_PMGetGrafPtr) { CLASSIC_FORWARD(b_PMSessionGetGraphicsContext, A(c, 0), 0, A(c, 1), 0, 0); }
BRIDGE(b_PMPrintDialog) { CLASSIC_FORWARD(b_PMSessionPrintDialog, implicit->guest, A(c, 0), A(c, 1), A(c, 2), 0); }
BRIDGE(b_PMPageSetupDialog) { CLASSIC_FORWARD(b_PMSessionPageSetupDialog, implicit->guest, A(c, 0), A(c, 1), 0, 0); }

BRIDGE(b_PMPrintDialogInit)
{
    CLASSIC_SCOPE();
    classic(c, dialog_init(implicit, A(c, 0), 0, 0, 0, A(c, 1)));
}

BRIDGE(b_PMPrintDialogInitWithPageFormat)
{
    CLASSIC_SCOPE();
    classic(c, dialog_init(implicit, A(c, 0), A(c, 1), 0, 1, A(c, 2)));
}

BRIDGE(b_PMPageSetupDialogInit)
{
    CLASSIC_SCOPE();
    classic(c, dialog_init(implicit, 0, A(c, 0), 1, 1, A(c, 1)));
}

BRIDGE(b_PMPrintDialogMain)
{
    CLASSIC_FORWARD(b_PMSessionPrintDialogMain, implicit->guest, A(c, 0), A(c, 1), A(c, 2), A(c, 3));
}

BRIDGE(b_PMPageSetupDialogMain)
{
    CLASSIC_FORWARD(b_PMSessionPageSetupDialogMain, implicit->guest, A(c, 0), A(c, 1), A(c, 2), 0);
}

BRIDGE(b_PMMakeOldPrintRecord)
{
    CLASSIC_FORWARD(b_PMSessionMakeOldPrintRecord, implicit->guest, A(c, 0), A(c, 1), A(c, 2), 0);
}

BRIDGE(b_PMConvertOldPrintRecord)
{
    CLASSIC_FORWARD(b_PMSessionConvertOldPrintRecord, implicit->guest, A(c, 0), A(c, 1), A(c, 2), 0);
}

BRIDGE(b_PMEnableColorSync)
{
    CLASSIC_SCOPE();
    R32(c, (uint32_t)forward(c, b_PMSessionEnableColorSync, implicit->guest, 0, 0, 0, 0));
}
BRIDGE(b_PMDisableColorSync)
{
    CLASSIC_SCOPE();
    R32(c, (uint32_t)forward(c, b_PMSessionDisableColorSync, implicit->guest, 0, 0, 0, 0));
}

BRIDGE(b_PMGetPrinterResolutionCount)
{
    CLASSIC_SCOPE();
    PMPrinter p = current_printer(implicit);
    UInt32 n = 0;
    OSStatus s = !A(c, 0) ? kPMInvalidParameter : p ? PMPrinterGetPrinterResolutionCount(p, &n) : kPMInvalidPrinter;
    if (A(c, 0)) gw32(A(c, 0), n);
    classic(c, s);
}

BRIDGE(b_PMGetPrinterResolution)
{
    CLASSIC_SCOPE();
    PMResolution r = {0, 0};
    OSStatus s = A(c, 1) ? printer_resolution(current_printer(implicit), A(c, 0), &r) : kPMInvalidParameter;
    if (s == noErr) memcpy(g2h(A(c, 1)), &r, sizeof(r));
    classic(c, s);
}

BRIDGE(b_PMGetIndexedPrinterResolution)
{
    CLASSIC_SCOPE();
    PMPrinter p = current_printer(implicit);
    PMResolution r = {0, 0};
    OSStatus s = !A(c, 1) ? kPMInvalidParameter : p ? PMPrinterGetIndexedPrinterResolution(p, A(c, 0), &r) : kPMInvalidPrinter;
    if (A(c, 1)) memcpy(g2h(A(c, 1)), &r, sizeof(r));
    classic(c, s);
}

BRIDGE(b_PMGetDriverCreator)
{
    CLASSIC_SCOPE();
    PMPrinter p = current_printer(implicit);
    OSType v = 0;
    OSStatus s = !A(c, 0) ? kPMInvalidParameter : p ? PMPrinterGetDriverCreator(p, &v) : kPMInvalidPrinter;
    if (A(c, 0)) gw32(A(c, 0), v);
    classic(c, s);
}

BRIDGE(b_PMGetDriverReleaseInfo)
{
    CLASSIC_SCOPE();
    PMPrinter p = current_printer(implicit);
    VersRec v;
    memset(&v, 0, sizeof(v));
    OSStatus s = !A(c, 0) ? kPMInvalidParameter : p ? PMPrinterGetDriverReleaseInfo(p, &v) : kPMInvalidPrinter;
    if (A(c, 0)) memcpy(g2h(A(c, 0)), &v, GUEST_VERSREC);
    classic(c, s);
}

BRIDGE(b_PMGeneral)
{
    CLASSIC_SCOPE();
    classic(c, kPMNotImplemented);
}

BRIDGE(b_PMPostScript)
{
    CLASSIC_SCOPE();
    R32(c, (uint32_t)postscript(implicit));
}

BRIDGE(b_PMIsPostScriptDriver)
{
    CLASSIC_SCOPE();
    if (A(c, 0)) gw8(A(c, 0), 0);
    classic(c, A(c, 0) ? noErr : kPMInvalidParameter);
}

BRIDGE(b_PMGetLanguageInfo)
{
    CLASSIC_SCOPE();
    if (A(c, 0)) memset(g2h(A(c, 0)), 0, GUEST_LANGUAGE_INFO);
    classic(c, kPMNotImplemented);
}

BRIDGE(b_PMSetIdleProc) { classic(c, noErr); }

static const struct bridge_def defs[] = {
    BFN("_PMRetain", b_PMRetain),
    BFN("_PMRelease", b_PMRelease),
    BFN("_PMCreateSession", b_PMCreateSession),
    BFN("_PMSessionError", b_PMSessionError),
    BFN("_PMSessionSetError", b_PMSessionSetError),
    BFN("_PMSessionValidatePageFormat", b_PMSessionValidatePageFormat),
    BFN("_PMGetAdjustedPageRect", b_PMGetAdjustedPageRect),
    BFN("_PMGetAdjustedPaperRect", b_PMGetAdjustedPaperRect),
    BFN("_PMGetResolution", b_PMGetResolution),
    BFN("_PMSetResolution", b_PMSetResolution),
    BFN("_PMGetPhysicalPageSize", b_PMGetPhysicalPageSize),
    BFN("_PMGetPhysicalPaperSize", b_PMGetPhysicalPaperSize),
    BFN("_PMSetPhysicalPaperSize", b_PMSetPhysicalPaperSize),
    BFN("_PMSetAdjustedPageRect", b_PMSetAdjustedPageRect),
    BFN("_PMSetUnadjustedPaperRect", b_PMSetUnadjustedPaperRect),
    BFN("_PMPaperCreate", b_PMPaperCreate),
    BFN("_PMPaperGetName", b_PMPaperGetName),
    BFN("_PMGetJobName", b_PMGetJobName),
    BFN("_PMSetJobName", b_PMSetJobName),
    BFN("_PMGetDestination", b_PMGetDestination),
    BFN("_PMGetPrintSettingsExtendedData", b_PMGetPrintSettingsExtendedData),
    BFN("_PMSetPrintSettingsExtendedData", b_PMSetPrintSettingsExtendedData),
    BFN("_PMFlattenPageFormat", b_PMFlattenPageFormat),
    BFN("_PMFlattenPageFormatToCFData", b_PMFlattenPageFormatToCFData),
    BFN("_PMFlattenPageFormatToURL", b_PMFlattenPageFormatToURL),
    BFN("_PMFlattenPrintSettings", b_PMFlattenPrintSettings),
    BFN("_PMFlattenPrintSettingsToCFData", b_PMFlattenPrintSettingsToCFData),
    BFN("_PMFlattenPrintSettingsToURL", b_PMFlattenPrintSettingsToURL),
    BFN("_PMUnflattenPageFormat", b_PMUnflattenPageFormat),
    BFN("_PMUnflattenPageFormatWithCFData", b_PMUnflattenPageFormatWithCFData),
    BFN("_PMUnflattenPageFormatWithURL", b_PMUnflattenPageFormatWithURL),
    BFN("_PMUnflattenPrintSettings", b_PMUnflattenPrintSettings),
    BFN("_PMUnflattenPrintSettingsWithCFData", b_PMUnflattenPrintSettingsWithCFData),
    BFN("_PMUnflattenPrintSettingsWithURL", b_PMUnflattenPrintSettingsWithURL),
    BFN("_PMPrinterSetDefault", b_PMPrinterSetDefault),
    BFN("_PMGetColorMode", b_PMGetColorMode),
    BFN("_PMSetColorMode", b_PMSetColorMode),
    BFN("_PMSessionMakeOldPrintRecord", b_PMSessionMakeOldPrintRecord),
    BFN("_PMSessionConvertOldPrintRecord", b_PMSessionConvertOldPrintRecord),
    BFN("_PMSessionSetDocumentFormatGeneration", b_PMSessionSetDocumentFormatGeneration),
    BFN("_PMSessionGetDocumentFormatGeneration", b_PMSessionGetDocumentFormatGeneration),
    BFN("_PMSessionGetDocumentFormatSupported", b_PMSessionGetDocumentFormatSupported),
    BFN("_PMSessionIsDocumentFormatSupported", b_PMSessionIsDocumentFormatSupported),
    BFN("_PMSessionSetDestination", b_PMSessionSetDestination),
    BFN("_PMSessionGetDestinationType", b_PMSessionGetDestinationType),
    BFN("_PMSessionCopyDestinationFormat", b_PMSessionCopyDestinationFormat),
    BFN("_PMSessionCopyDestinationLocation", b_PMSessionCopyDestinationLocation),
    BFN("_PMSessionBeginCGDocumentNoDialog", b_PMSessionBeginCGDocumentNoDialog),
    BFN("_PMSessionBeginCGDocument", b_PMSessionBeginCGDocument),
    BFN("_PMSessionBeginDocumentNoDialog", b_PMSessionBeginDocumentNoDialog),
    BFN("_PMSessionBeginDocument", b_PMSessionBeginDocument),
    BFN("_PMSessionEndDocumentNoDialog", b_PMSessionEndDocumentNoDialog),
    BFN("_PMSessionEndDocument", b_PMSessionEndDocument),
    BFN("_PMSessionBeginPageNoDialog", b_PMSessionBeginPageNoDialog),
    BFN("_PMSessionBeginPage", b_PMSessionBeginPage),
    BFN("_PMSessionEndPageNoDialog", b_PMSessionEndPageNoDialog),
    BFN("_PMSessionEndPage", b_PMSessionEndPage),
    BFN("_PMSessionGetCGGraphicsContext", b_PMSessionGetCGGraphicsContext),
    BFN("_PMSessionGetGraphicsContext", b_PMSessionGetGraphicsContext),
    BFN("_PMSessionEnableColorSync", b_PMSessionEnableColorSync),
    BFN("_PMSessionDisableColorSync", b_PMSessionDisableColorSync),
    BFN("_PMSetProfile", b_PMSetProfile),
    BFN("_PMPaperIsCustom", b_PMPaperIsCustom),
    BFN("_PMSessionCopyOutputFormatList", b_PMSessionCopyOutputFormatList),
    BFN("_PMSessionPrintDialog", b_PMSessionPrintDialog),
    BFN("_PMSessionPageSetupDialog", b_PMSessionPageSetupDialog),
    BFN("_PMShowPrintDialogWithOptions", b_PMShowPrintDialogWithOptions),
    BFN("_PMSessionUseSheets", b_PMSessionUseSheets),
    BFN("_PMShowPageSetupDialogAsSheet", b_PMShowPageSetupDialogAsSheet),
    BFN("_PMShowPrintDialogWithOptionsAsSheet", b_PMShowPrintDialogWithOptionsAsSheet),
    BFN("_PMSessionEnablePrinterPresets", b_PMSessionEnablePrinterPresets),
    BFN("_PMSessionDisablePrinterPresets", b_PMSessionDisablePrinterPresets),
    BFN("_PMSessionPrintDialogInit", b_PMSessionPrintDialogInit),
    BFN("_PMSessionPrintDialogMain", b_PMSessionPrintDialogMain),
    BFN("_PMSessionPageSetupDialogInit", b_PMSessionPageSetupDialogInit),
    BFN("_PMSessionPageSetupDialogMain", b_PMSessionPageSetupDialogMain),
    BFN("_NewPMItemUPP", bridge_upp_new),
    BFN("_DisposePMItemUPP", bridge_upp_dispose),
    BFN("_InvokePMItemUPP", bridge_upp_invoke2),
    BFN("_NewPMPrintDialogInitUPP", bridge_upp_new),
    BFN("_DisposePMPrintDialogInitUPP", bridge_upp_dispose),
    BFN("_InvokePMPrintDialogInitUPP", bridge_upp_invoke2),
    BFN("_NewPMPageSetupDialogInitUPP", bridge_upp_new),
    BFN("_DisposePMPageSetupDialogInitUPP", bridge_upp_dispose),
    BFN("_InvokePMPageSetupDialogInitUPP", bridge_upp_invoke2),
    BFN("_NewPMSheetDoneUPP", bridge_upp_new),
    BFN("_DisposePMSheetDoneUPP", bridge_upp_dispose),
    BFN("_InvokePMSheetDoneUPP", bridge_upp_invoke3),
    BFN("_PMGetDialogPtr", b_PMGetDialogPtr),
    BFN("_PMGetItemProc", b_PMGetItemProc),
    BFN("_PMSetItemProc", b_PMSetItemProc),
    BFN("_PMGetModalFilterProc", b_PMGetModalFilterProc),
    BFN("_PMSetModalFilterProc", b_PMSetModalFilterProc),
    BFN("_PMGetDialogAccepted", b_PMGetDialogAccepted),
    BFN("_PMSetDialogAccepted", b_PMSetDialogAccepted),
    BFN("_PMGetDialogDone", b_PMGetDialogDone),
    BFN("_PMSetDialogDone", b_PMSetDialogDone),
    BFN("_PMBegin", b_PMBegin),
    BFN("_PMEnd", b_PMEnd),
    BFN("_PMError", b_PMError),
    BFN("_PMSetError", b_PMSetError),
    BFN("_PMNewPageFormat", b_PMNewPageFormat),
    BFN("_PMDisposePageFormat", b_PMDisposePageFormat),
    BFN("_PMDefaultPageFormat", b_PMDefaultPageFormat),
    BFN("_PMValidatePageFormat", b_PMValidatePageFormat),
    BFN("_PMNewPrintSettings", b_PMNewPrintSettings),
    BFN("_PMDisposePrintSettings", b_PMDisposePrintSettings),
    BFN("_PMDefaultPrintSettings", b_PMDefaultPrintSettings),
    BFN("_PMValidatePrintSettings", b_PMValidatePrintSettings),
    BFN("_PMBeginDocument", b_PMBeginDocument),
    BFN("_PMEndDocument", b_PMEndDocument),
    BFN("_PMBeginPage", b_PMBeginPage),
    BFN("_PMEndPage", b_PMEndPage),
    BFN("_PMGetGrafPtr", b_PMGetGrafPtr),
    BFN("_PMPrintDialog", b_PMPrintDialog),
    BFN("_PMPageSetupDialog", b_PMPageSetupDialog),
    BFN("_PMPrintDialogInit", b_PMPrintDialogInit),
    BFN("_PMPrintDialogInitWithPageFormat", b_PMPrintDialogInitWithPageFormat),
    BFN("_PMPageSetupDialogInit", b_PMPageSetupDialogInit),
    BFN("_PMPrintDialogMain", b_PMPrintDialogMain),
    BFN("_PMPageSetupDialogMain", b_PMPageSetupDialogMain),
    BFN("_PMMakeOldPrintRecord", b_PMMakeOldPrintRecord),
    BFN("_PMConvertOldPrintRecord", b_PMConvertOldPrintRecord),
    BFN("_PMEnableColorSync", b_PMEnableColorSync),
    BFN("_PMDisableColorSync", b_PMDisableColorSync),
    BFN("_PMGetPrinterResolutionCount", b_PMGetPrinterResolutionCount),
    BFN("_PMGetPrinterResolution", b_PMGetPrinterResolution),
    BFN("_PMGetIndexedPrinterResolution", b_PMGetIndexedPrinterResolution),
    BFN("_PMGetDriverCreator", b_PMGetDriverCreator),
    BFN("_PMGetDriverReleaseInfo", b_PMGetDriverReleaseInfo),
    BFN("_PMSessionSetCurrentPrinter", b_PMSessionSetCurrentPrinter),
    BFN("_PMPrinterGetPrinterResolution", b_PMPrinterGetPrinterResolution),
    BFN("_PMPrinterPrintWithFile", b_PMPrinterPrintWithFile),
    BFN("_PMPrinterPrintWithProvider", b_PMPrinterPrintWithProvider),
    BFN("_PMWorkflowSubmitPDFWithOptions", b_PMWorkflowSubmitPDFWithOptions),
    BFN("_PMWorkflowSubmitPDFWithSettings", b_PMWorkflowSubmitPDFWithSettings),
    BFN("_PMPrinterSendCommand", b_PMPrinterSendCommand),
    BFN("_PMSessionGeneral", b_PMSessionGeneral),
    BFN("_PMGeneral", b_PMGeneral),
    BFN("_PMSessionPostScriptBegin", b_PMSessionPostScript),
    BFN("_PMSessionPostScriptData", b_PMSessionPostScript),
    BFN("_PMSessionPostScriptEnd", b_PMSessionPostScript),
    BFN("_PMSessionPostScriptFile", b_PMSessionPostScript),
    BFN("_PMSessionPostScriptHandle", b_PMSessionPostScript),
    BFN("_PMSessionSetPSInjectionData", b_PMSessionSetPSInjectionData),
    BFN("_PMPostScriptBegin", b_PMPostScript),
    BFN("_PMPostScriptData", b_PMPostScript),
    BFN("_PMPostScriptEnd", b_PMPostScript),
    BFN("_PMPostScriptFile", b_PMPostScript),
    BFN("_PMPostScriptHandle", b_PMPostScript),
    BFN("_PMIsPostScriptDriver", b_PMIsPostScriptDriver),
    BFN("_PMGetLanguageInfo", b_PMGetLanguageInfo),
    BFN("_PMSessionSetIdleProc", b_PMSessionSetIdleProc),
    BFN("_PMSetIdleProc", b_PMSetIdleProc),
    BFN("_PMServerLaunchPrinterBrowser", b_PMServerLaunchPrinterBrowser),
    BFN("_NewPMIdleUPP", bridge_upp_new),
    BFN("_DisposePMIdleUPP", bridge_upp_dispose),
    BFN("_InvokePMIdleUPP", bridge_upp_invoke0),
    BFN("_PMPrinterGetDescriptionURL", b_PMPrinterGetDescriptionURL),
    BFN("_PMPrinterGetDeviceURI", b_PMPrinterGetDeviceURI),
    BFN("_PMWorkflowCopyItems", b_PMWorkflowCopyItems),
    BFN("_PMPrinterWritePostScriptToURL", b_PMPrinterWritePostScriptToURL),
    BFN("_PMPrintSettingsToOptions", b_PMPrintSettingsToOptions),
    BFN("_PMPrintSettingsToOptionsWithPrinterAndPageFormat", b_PMPrintSettingsToOptionsWithPrinterAndPageFormat),
    BFN("_PMPrinterCopyState", b_PMPrinterCopyState),
    BFN("_PMCopyAvailablePPDs", b_PMCopyAvailablePPDs),
    BFN("_PMCopyLocalizedPPD", b_PMCopyLocalizedPPD),
    BFN("_PMCopyPPDData", b_PMCopyPPDData),
    BFN("_PMPaperCreateLocalizedName", b_PMPaperCreateLocalizedName),
    BFN("_PMPaperGetPrinterID", b_PMPaperGetPrinterID),
    BFN("_PMGetJobNameCFString", b_PMGetJobNameCFString),
    BFN("_PMSetJobNameCFString", b_PMSetJobNameCFString),
    BFN("_PMSessionCreatePageFormatList", b_PMSessionCreatePageFormatList),
    BFN("_PMSessionCreatePrinterList", b_PMSessionCreatePrinterList),
    BFN("_PMSessionGetCurrentPrinter", b_PMSessionGetCurrentPrinter),
    BFN("_PMSessionSetCurrentPMPrinter", b_PMSessionSetCurrentPMPrinter),
    BFN("_PMSessionGetDataFromSession", b_PMSessionGetDataFromSession),
    BFN("_PMSessionSetDataInSession", b_PMSessionSetDataInSession),
    BFN("_PMCreatePageFormat", b_PMCreatePageFormat),
    BFN("_PMSessionDefaultPageFormat", b_PMSessionDefaultPageFormat),
    BFN("_PMCopyPageFormat", b_PMCopyPageFormat),
    BFN("_PMCreatePageFormatWithPMPaper", b_PMCreatePageFormatWithPMPaper),
    BFN("_PMPageFormatCreateDataRepresentation", b_PMPageFormatCreateDataRepresentation),
    BFN("_PMPageFormatCreateWithDataRepresentation", b_PMPageFormatCreateWithDataRepresentation),
    BFN("_PMGetOrientation", b_PMGetOrientation),
    BFN("_PMGetPageFormatExtendedData", b_PMGetPageFormatExtendedData),
    BFN("_PMPageFormatGetPrinterID", b_PMPageFormatGetPrinterID),
    BFN("_PMGetScale", b_PMGetScale),
    BFN("_PMGetUnadjustedPageRect", b_PMGetUnadjustedPageRect),
    BFN("_PMGetUnadjustedPaperRect", b_PMGetUnadjustedPaperRect),
    BFN("_PMSetOrientation", b_PMSetOrientation),
    BFN("_PMSetPageFormatExtendedData", b_PMSetPageFormatExtendedData),
    BFN("_PMSetScale", b_PMSetScale),
    BFN("_PMCreatePrintSettings", b_PMCreatePrintSettings),
    BFN("_PMSessionDefaultPrintSettings", b_PMSessionDefaultPrintSettings),
    BFN("_PMSessionValidatePrintSettings", b_PMSessionValidatePrintSettings),
    BFN("_PMCopyPrintSettings", b_PMCopyPrintSettings),
    BFN("_PMPrintSettingsCreateDataRepresentation", b_PMPrintSettingsCreateDataRepresentation),
    BFN("_PMPrintSettingsCreateWithDataRepresentation", b_PMPrintSettingsCreateWithDataRepresentation),
    BFN("_PMGetCollate", b_PMGetCollate),
    BFN("_PMGetCopies", b_PMGetCopies),
    BFN("_PMGetDuplex", b_PMGetDuplex),
    BFN("_PMGetFirstPage", b_PMGetFirstPage),
    BFN("_PMGetLastPage", b_PMGetLastPage),
    BFN("_PMGetPageRange", b_PMGetPageRange),
    BFN("_PMPrintSettingsGetJobName", b_PMPrintSettingsGetJobName),
    BFN("_PMPrintSettingsGetValue", b_PMPrintSettingsGetValue),
    BFN("_PMSetCollate", b_PMSetCollate),
    BFN("_PMSetCopies", b_PMSetCopies),
    BFN("_PMSetDuplex", b_PMSetDuplex),
    BFN("_PMSetFirstPage", b_PMSetFirstPage),
    BFN("_PMSetLastPage", b_PMSetLastPage),
    BFN("_PMSetPageRange", b_PMSetPageRange),
    BFN("_PMPrintSettingsSetJobName", b_PMPrintSettingsSetJobName),
    BFN("_PMPrintSettingsSetValue", b_PMPrintSettingsSetValue),
    BFN("_PMPrintSettingsCopyAsDictionary", b_PMPrintSettingsCopyAsDictionary),
    BFN("_PMPrintSettingsCopyKeys", b_PMPrintSettingsCopyKeys),
    BFN("_PMCreateGenericPrinter", b_PMCreateGenericPrinter),
    BFN("_PMServerCreatePrinterList", b_PMServerCreatePrinterList),
    BFN("_PMPrinterCreateFromPrinterID", b_PMPrinterCreateFromPrinterID),
    BFN("_PMPrinterCopyDescriptionURL", b_PMPrinterCopyDescriptionURL),
    BFN("_PMPrinterCopyDeviceURI", b_PMPrinterCopyDeviceURI),
    BFN("_PMPrinterCopyHostName", b_PMPrinterCopyHostName),
    BFN("_PMPrinterCopyPresets", b_PMPrinterCopyPresets),
    BFN("_PMPrinterGetCommInfo", b_PMPrinterGetCommInfo),
    BFN("_PMPrinterGetID", b_PMPrinterGetID),
    BFN("_PMPrinterGetLocation", b_PMPrinterGetLocation),
    BFN("_PMPrinterGetDriverCreator", b_PMPrinterGetDriverCreator),
    BFN("_PMPrinterGetDriverReleaseInfo", b_PMPrinterGetDriverReleaseInfo),
    BFN("_PMPrinterGetPrinterResolutionCount", b_PMPrinterGetPrinterResolutionCount),
    BFN("_PMPrinterGetIndexedPrinterResolution", b_PMPrinterGetIndexedPrinterResolution),
    BFN("_PMPrinterGetOutputResolution", b_PMPrinterGetOutputResolution),
    BFN("_PMPrinterSetOutputResolution", b_PMPrinterSetOutputResolution),
    BFN("_PMPrinterGetLanguageInfo", b_PMPrinterGetLanguageInfo),
    BFN("_PMPrinterGetMakeAndModelName", b_PMPrinterGetMakeAndModelName),
    BFN("_PMPrinterGetMimeTypes", b_PMPrinterGetMimeTypes),
    BFN("_PMPrinterGetName", b_PMPrinterGetName),
    BFN("_PMPrinterGetPaperList", b_PMPrinterGetPaperList),
    BFN("_PMPrinterGetState", b_PMPrinterGetState),
    BFN("_PMPrinterIsDefault", b_PMPrinterIsDefault),
    BFN("_PMPrinterIsFavorite", b_PMPrinterIsFavorite),
    BFN("_PMPrinterIsPostScriptCapable", b_PMPrinterIsPostScriptCapable),
    BFN("_PMPrinterIsPostScriptPrinter", b_PMPrinterIsPostScriptPrinter),
    BFN("_PMPrinterIsRemote", b_PMPrinterIsRemote),
    BFN("_PMPresetCopyName", b_PMPresetCopyName),
    BFN("_PMPresetCreatePrintSettings", b_PMPresetCreatePrintSettings),
    BFN("_PMPresetGetAttributes", b_PMPresetGetAttributes),
    BFN("_PMGetPageFormatPaper", b_PMGetPageFormatPaper),
    BFN("_PMPaperCreateCustom", b_PMPaperCreateCustom),
    BFN("_PMPaperGetWidth", b_PMPaperGetWidth),
    BFN("_PMPaperGetHeight", b_PMPaperGetHeight),
    BFN("_PMPaperGetMargins", b_PMPaperGetMargins),
    BFN("_PMPaperGetID", b_PMPaperGetID),
    BFN("_PMPaperGetPPDPaperName", b_PMPaperGetPPDPaperName),
};

void bridge_printing_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    carbon_add_dispatch_hook(run_pending);
}
