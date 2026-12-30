#include "cf.h"
#include "longtail.h"
#include "../log.h"

#include <CoreServices/CoreServices.h>
#include <errno.h>
#include <objc/runtime.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

#define ALLOC(i) cf_allocator_in(A(c, i))

static void *obj(struct gcall *c, unsigned i)
{
    const void *o = CFA(c, i);
    if (!o && A(c, i)) s32_warn("%s: argument %u (0x%08x) is not a CoreFoundation object", bridge_current_name(c), i, A(c, i));
    return (void *)(uintptr_t)o;
}

#define RS(i) ((CFReadStreamRef)obj(c, i))
#define WS(i) ((CFWriteStreamRef)obj(c, i))

static char refused_key;

static void refuse_stream(const void *stream)
{
    if (stream) objc_setAssociatedObject((id)(uintptr_t)stream, &refused_key, (id)(uintptr_t)kCFBooleanTrue, OBJC_ASSOCIATION_ASSIGN);
}

static int refused(const void *stream)
{
    return stream && objc_getAssociatedObject((id)(uintptr_t)stream, &refused_key) != NULL;
}

static int refuse_url(CFURLRef url)
{
    if (!s32_network_disabled()) return 0;
    CFStringRef host = url ? CFURLCopyHostName(url) : NULL;
    char text[256] = "";
    if (host) {
        CFStringGetCString(host, text, sizeof(text), kCFStringEncodingUTF8);
        CFRelease(host);
    }
    return !s32_host_is_loopback(text);
}

static int is_type(const void *o, CFTypeID type) { return o && !cf_is_tagged(o) && CFGetTypeID(o) == type; }

struct client {
    uint32_t callback;
    uint32_t context[5];
    int references;
};

static void client_release(void *info)
{
    struct client *k = info;
    if (__atomic_sub_fetch(&k->references, 1, __ATOMIC_ACQ_REL) > 0) return;
    if (k->context[3]) {
        const uint32_t args[] = {k->context[1]};
        cpu_call(k->context[3], args, 1);
    }
    free(k);
}

static void *client_retain(void *info)
{
    struct client *k = info;
    __atomic_add_fetch(&k->references, 1, __ATOMIC_ACQ_REL);
    return info;
}

static struct client *client_new(uint32_t callback, uint32_t context)
{
    struct client *k = calloc(1, sizeof(*k));
    if (!k) return NULL;
    k->callback = callback;
    if (context)
        for (int i = 0; i < 5; ++i) k->context[i] = gr32(context + 4 * (uint32_t)i);
    if (k->context[2]) {
        const uint32_t args[] = {k->context[1]};
        k->context[1] = (uint32_t)cpu_call(k->context[2], args, 1);
    }
    return k;
}

static void read_client(CFReadStreamRef stream, CFStreamEventType type, void *info)
{
    struct client *k = info;
    const uint32_t args[] = {s32_cf_to_guest(stream), (uint32_t)type, k->context[1]};
    cpu_call(k->callback, args, 3);
}

static void write_client(CFWriteStreamRef stream, CFStreamEventType type, void *info)
{
    struct client *k = info;
    const uint32_t args[] = {s32_cf_to_guest(stream), (uint32_t)type, k->context[1]};
    cpu_call(k->callback, args, 3);
}

static void return_error(struct gcall *c, CFStreamError e)
{
    c->eax = (uint32_t)(int32_t)e.domain;
    c->edx = (uint32_t)e.error;
}

BRIDGE(b_CFReadStreamGetTypeID) { R32(c, (uint32_t)CFReadStreamGetTypeID()); }
BRIDGE(b_CFWriteStreamGetTypeID) { R32(c, (uint32_t)CFWriteStreamGetTypeID()); }

BRIDGE(b_CFReadStreamCreateWithFile)
{
    CFURLRef u = obj(c, 1);
    CFURLRef system = cf_copy_system_file_url(u);
    RGIVE(c, u ? CFReadStreamCreateWithFile(ALLOC(0), system ? system : u) : NULL);
    if (system) CFRelease(system);
}

BRIDGE(b_CFWriteStreamCreateWithFile)
{
    CFURLRef u = obj(c, 1);
    CFURLRef file = cf_copy_new_file_url(u);
    RGIVE(c, u ? CFWriteStreamCreateWithFile(ALLOC(0), file ? file : u) : NULL);
    if (file) CFRelease(file);
}

BRIDGE(b_CFReadStreamCreateWithBytesNoCopy)
{
    int32_t n = (int32_t)A(c, 2);
    RGIVE(c, CFReadStreamCreateWithBytesNoCopy(ALLOC(0), n > 0 ? AP(c, 1) : NULL, n > 0 ? n : 0, cf_deallocator_in(A(c, 3))));
}

BRIDGE(b_CFWriteStreamCreateWithBuffer)
{
    int32_t n = (int32_t)A(c, 2);
    RGIVE(c, CFWriteStreamCreateWithBuffer(ALLOC(0), AP(c, 1), n > 0 ? n : 0));
}

BRIDGE(b_CFWriteStreamCreateWithAllocatedBuffers)
{
    RGIVE(c, CFWriteStreamCreateWithAllocatedBuffers(ALLOC(0), cf_allocator_in(A(c, 1))));
}

BRIDGE(b_CFReadStreamOpen)
{
    CFReadStreamRef s = RS(0);
    RBOOL(c, s && !refused(s) && CFReadStreamOpen(s));
}

BRIDGE(b_CFWriteStreamOpen)
{
    CFWriteStreamRef s = WS(0);
    RBOOL(c, s && !refused(s) && CFWriteStreamOpen(s));
}

BRIDGE(b_CFReadStreamClose)
{
    CFReadStreamRef s = RS(0);
    if (s) CFReadStreamClose(s);
}

BRIDGE(b_CFWriteStreamClose)
{
    CFWriteStreamRef s = WS(0);
    if (s) CFWriteStreamClose(s);
}

BRIDGE(b_CFReadStreamGetStatus)
{
    CFReadStreamRef s = RS(0);
    R32(c, s && !refused(s) ? (uint32_t)CFReadStreamGetStatus(s) : kCFStreamStatusError);
}

BRIDGE(b_CFWriteStreamGetStatus)
{
    CFWriteStreamRef s = WS(0);
    R32(c, s && !refused(s) ? (uint32_t)CFWriteStreamGetStatus(s) : kCFStreamStatusError);
}

BRIDGE(b_CFReadStreamGetError)
{
    CFReadStreamRef s = RS(0);
    CFStreamError e = {0, 0};
    if (s) e = refused(s) ? (CFStreamError){kCFStreamErrorDomainPOSIX, EACCES} : CFReadStreamGetError(s);
    return_error(c, e);
}

BRIDGE(b_CFWriteStreamGetError)
{
    CFWriteStreamRef s = WS(0);
    CFStreamError e = {0, 0};
    if (s) e = refused(s) ? (CFStreamError){kCFStreamErrorDomainPOSIX, EACCES} : CFWriteStreamGetError(s);
    return_error(c, e);
}

BRIDGE(b_CFReadStreamCopyError)
{
    CFReadStreamRef s = RS(0);
    RGIVE(c, s ? refused(s) ? CFErrorCreate(NULL, kCFErrorDomainPOSIX, EACCES, NULL) : CFReadStreamCopyError(s) : NULL);
}

BRIDGE(b_CFWriteStreamCopyError)
{
    CFWriteStreamRef s = WS(0);
    RGIVE(c, s ? refused(s) ? CFErrorCreate(NULL, kCFErrorDomainPOSIX, EACCES, NULL) : CFWriteStreamCopyError(s) : NULL);
}

BRIDGE(b_CFReadStreamHasBytesAvailable)
{
    CFReadStreamRef s = RS(0);
    RBOOL(c, s && !refused(s) && CFReadStreamHasBytesAvailable(s));
}

BRIDGE(b_CFWriteStreamCanAcceptBytes)
{
    CFWriteStreamRef s = WS(0);
    RBOOL(c, s && !refused(s) && CFWriteStreamCanAcceptBytes(s));
}

BRIDGE(b_CFReadStreamRead)
{
    CFReadStreamRef s = RS(0);
    int32_t n = (int32_t)A(c, 2);
    R32(c, s && !refused(s) && A(c, 1) && n >= 0 ? cf_clamp_index(CFReadStreamRead(s, AP(c, 1), n)) : (uint32_t)-1);
}

BRIDGE(b_CFWriteStreamWrite)
{
    CFWriteStreamRef s = WS(0);
    int32_t n = (int32_t)A(c, 2);
    R32(c, s && !refused(s) && A(c, 1) && n >= 0 ? cf_clamp_index(CFWriteStreamWrite(s, AP(c, 1), n)) : (uint32_t)-1);
}

BRIDGE(b_CFReadStreamGetBuffer)
{
    CFReadStreamRef s = RS(0);
    CFIndex got = 0;
    const UInt8 *p = s ? CFReadStreamGetBuffer(s, (int32_t)A(c, 1), &got) : NULL;
    if (p && !got && !A(c, 1)) p = CFReadStreamGetBuffer(s, INT32_MAX, &got);
    if (p && !h_in_guest(p)) {
        p = NULL;
        got = 0;
    }
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(int32_t)(p ? got : (s ? 0 : -1)));
    R32(c, h2g(p));
}

BRIDGE(b_CFReadStreamCopyProperty)
{
    CFReadStreamRef s = RS(0);
    CFStringRef key = obj(c, 1);
    RGIVE(c, s && key ? CFReadStreamCopyProperty(s, key) : NULL);
}

BRIDGE(b_CFWriteStreamCopyProperty)
{
    CFWriteStreamRef s = WS(0);
    CFStringRef key = obj(c, 1);
    RGIVE(c, s && key ? CFWriteStreamCopyProperty(s, key) : NULL);
}

BRIDGE(b_CFReadStreamSetProperty)
{
    CFReadStreamRef s = RS(0);
    CFStringRef key = obj(c, 1);
    RBOOL(c, s && key && CFReadStreamSetProperty(s, key, CFA(c, 2)));
}

BRIDGE(b_CFWriteStreamSetProperty)
{
    CFWriteStreamRef s = WS(0);
    CFStringRef key = obj(c, 1);
    RBOOL(c, s && key && CFWriteStreamSetProperty(s, key, CFA(c, 2)));
}

BRIDGE(b_CFReadStreamScheduleWithRunLoop)
{
    CFReadStreamRef s = RS(0);
    CFRunLoopRef rl = obj(c, 1);
    CFStringRef mode = obj(c, 2);
    if (s && rl && mode) CFReadStreamScheduleWithRunLoop(s, rl, mode);
}

BRIDGE(b_CFReadStreamUnscheduleFromRunLoop)
{
    CFReadStreamRef s = RS(0);
    CFRunLoopRef rl = obj(c, 1);
    CFStringRef mode = obj(c, 2);
    if (s && rl && mode) CFReadStreamUnscheduleFromRunLoop(s, rl, mode);
}

BRIDGE(b_CFWriteStreamScheduleWithRunLoop)
{
    CFWriteStreamRef s = WS(0);
    CFRunLoopRef rl = obj(c, 1);
    CFStringRef mode = obj(c, 2);
    if (s && rl && mode) CFWriteStreamScheduleWithRunLoop(s, rl, mode);
}

BRIDGE(b_CFWriteStreamUnscheduleFromRunLoop)
{
    CFWriteStreamRef s = WS(0);
    CFRunLoopRef rl = obj(c, 1);
    CFStringRef mode = obj(c, 2);
    if (s && rl && mode) CFWriteStreamUnscheduleFromRunLoop(s, rl, mode);
}

BRIDGE(b_CFReadStreamSetClient)
{
    CFReadStreamRef s = RS(0);
    if (!s) {
        RBOOL(c, 0);
        return;
    }
    if (!A(c, 2)) {
        RBOOL(c, CFReadStreamSetClient(s, A(c, 1), NULL, NULL));
        return;
    }
    struct client *k = client_new(A(c, 2), A(c, 3));
    CFStreamClientContext context = {0, k, client_retain, client_release, NULL};
    Boolean ok = CFReadStreamSetClient(s, A(c, 1), read_client, &context);
    if (!k->references) client_release(client_retain(k));
    RBOOL(c, ok);
}

BRIDGE(b_CFWriteStreamSetClient)
{
    CFWriteStreamRef s = WS(0);
    if (!s) {
        RBOOL(c, 0);
        return;
    }
    if (!A(c, 2)) {
        RBOOL(c, CFWriteStreamSetClient(s, A(c, 1), NULL, NULL));
        return;
    }
    struct client *k = client_new(A(c, 2), A(c, 3));
    CFStreamClientContext context = {0, k, client_retain, client_release, NULL};
    Boolean ok = CFWriteStreamSetClient(s, A(c, 1), write_client, &context);
    if (!k->references) client_release(client_retain(k));
    RBOOL(c, ok);
}

static CFHTTPMessageRef unreachable_request(CFHTTPMessageRef m)
{
    CFStringRef method = CFHTTPMessageCopyRequestMethod(m);
    CFURLRef nowhere = CFURLCreateWithString(NULL, CFSTR("http://127.0.0.1:1/"), NULL);
    CFHTTPMessageRef request = CFHTTPMessageCreateRequest(NULL, method ? method : CFSTR("GET"), nowhere, kCFHTTPVersion1_1);
    if (method) CFRelease(method);
    if (nowhere) CFRelease(nowhere);
    return request;
}

BRIDGE(b_CFReadStreamCreateForHTTPRequest)
{
    CFHTTPMessageRef m = obj(c, 1);
    CFURLRef u = m ? CFHTTPMessageCopyRequestURL(m) : NULL;
    CFHTTPMessageRef unreachable = u && refuse_url(u) ? unreachable_request(m) : NULL;
    if (unreachable) s32_debug("CFReadStreamCreateForHTTPRequest: the network is off (S32_NO_NETWORK); the request fails");
    CFReadStreamRef s = m ? CFReadStreamCreateForHTTPRequest(ALLOC(0), unreachable ? unreachable : m) : NULL;
    if (unreachable) CFRelease(unreachable);
    if (u) CFRelease(u);
    RGIVE(c, s);
}

BRIDGE(b_CFReadStreamCreateWithFTPURL)
{
    CFURLRef u = obj(c, 1);
    CFReadStreamRef s = u ? CFReadStreamCreateWithFTPURL(ALLOC(0), u) : NULL;
    if (s && refuse_url(u)) refuse_stream(s);
    RGIVE(c, s);
}

BRIDGE(b_CFStreamCreatePairWithSocketToNetService)
{
    CFNetServiceRef service = obj(c, 1);
    CFReadStreamRef rs = NULL;
    CFWriteStreamRef ws = NULL;
    if (service) CFStreamCreatePairWithSocketToNetService(ALLOC(0), service, A(c, 2) ? &rs : NULL, A(c, 3) ? &ws : NULL);
    if (service && s32_network_disabled()) {
        CFStringRef host = CFNetServiceGetTargetHost(service);
        char text[256] = "";
        if (host) CFStringGetCString(host, text, sizeof(text), kCFStringEncodingUTF8);
        if (!s32_host_is_loopback(text)) {
            refuse_stream(rs);
            refuse_stream(ws);
        }
    }
    if (A(c, 2)) gw32(A(c, 2), cf_give(rs));
    if (A(c, 3)) gw32(A(c, 3), cf_give(ws));
}

static void give_pair(struct gcall *c, unsigned out, CFReadStreamRef rs, CFWriteStreamRef ws, int refuse)
{
    if (refuse) {
        refuse_stream(rs);
        refuse_stream(ws);
    }
    if (A(c, out)) gw32(A(c, out), cf_give(rs));
    else if (rs) CFRelease(rs);
    if (A(c, out + 1)) gw32(A(c, out + 1), cf_give(ws));
    else if (ws) CFRelease(ws);
}

static int refuse_name(CFStringRef host)
{
    if (!s32_network_disabled()) return 0;
    char text[256] = "";
    if (host) CFStringGetCString(host, text, sizeof(text), kCFStringEncodingUTF8);
    return !s32_host_is_loopback(text);
}

BRIDGE(b_CFStreamCreatePairWithSocketToHost)
{
    CFStringRef host = obj(c, 1);
    CFReadStreamRef rs = NULL;
    CFWriteStreamRef ws = NULL;
    if (host) CFStreamCreatePairWithSocketToHost(ALLOC(0), host, A(c, 2), A(c, 3) ? &rs : NULL, A(c, 4) ? &ws : NULL);
    give_pair(c, 3, rs, ws, host && refuse_name(host));
}

BRIDGE(b_CFStreamCreatePairWithSocketToCFHost)
{
    CFHostRef host = obj(c, 1);
    CFReadStreamRef rs = NULL;
    CFWriteStreamRef ws = NULL;
    if (host) CFStreamCreatePairWithSocketToCFHost(ALLOC(0), host, (SInt32)A(c, 2), A(c, 3) ? &rs : NULL, A(c, 4) ? &ws : NULL);
    int refuse = 0;
    if (host && s32_network_disabled()) {
        refuse = 1;
        CFArrayRef names = CFHostGetNames(host, NULL);
        for (CFIndex k = 0; names && k < CFArrayGetCount(names); ++k)
            if (!refuse_name(CFArrayGetValueAtIndex(names, k))) refuse = 0;
        CFArrayRef addresses = CFHostGetAddressing(host, NULL);
        for (CFIndex k = 0; addresses && k < CFArrayGetCount(addresses); ++k) {
            CFDataRef a = CFArrayGetValueAtIndex(addresses, k);
            if (s32_sockaddr_is_loopback((const struct sockaddr *)CFDataGetBytePtr(a), (socklen_t)CFDataGetLength(a))) refuse = 0;
        }
    }
    give_pair(c, 3, rs, ws, refuse);
}

BRIDGE(b_CFStreamCreatePairWithPeerSocketSignature)
{
    uint32_t g = A(c, 1);
    CFReadStreamRef rs = NULL;
    CFWriteStreamRef ws = NULL;
    CFDataRef address = g ? s32_cf_from_guest(gr32(g + 12)) : NULL;
    if (g) {
        CFSocketSignature sig = {(SInt32)gr32(g), (SInt32)gr32(g + 4), (SInt32)gr32(g + 8), address};
        CFStreamCreatePairWithPeerSocketSignature(ALLOC(0), &sig, A(c, 2) ? &rs : NULL, A(c, 3) ? &ws : NULL);
    }
    int refuse = s32_network_disabled() && address &&
                 !s32_sockaddr_is_loopback((const struct sockaddr *)CFDataGetBytePtr(address), (socklen_t)CFDataGetLength(address));
    give_pair(c, 2, rs, ws, refuse);
}

BRIDGE(b_CFHTTPReadStreamSetRedirectsAutomatically)
{
    CFReadStreamRef s = (CFReadStreamRef)CFA(c, 0);
    if (is_type(s, CFReadStreamGetTypeID()))
        CFReadStreamSetProperty(s, kCFStreamPropertyHTTPShouldAutoredirect, (uint8_t)A(c, 1) ? kCFBooleanTrue : kCFBooleanFalse);
}

BRIDGE(b_CFHTTPReadStreamSetProxy)
{
    CFReadStreamRef s = (CFReadStreamRef)CFA(c, 0);
    if (!is_type(s, CFReadStreamGetTypeID())) return;
    CFStringRef host = CFA(c, 1);
    if (!host) {
        CFReadStreamSetProperty(s, kCFStreamPropertyHTTPProxy, NULL);
        return;
    }
    CFIndex port = (int32_t)A(c, 2);
    CFNumberRef number = CFNumberCreate(NULL, kCFNumberCFIndexType, &port);
    const void *keys[] = {kCFStreamPropertyHTTPProxyHost, kCFStreamPropertyHTTPProxyPort};
    const void *values[] = {host, number};
    CFDictionaryRef proxy = CFDictionaryCreate(NULL, keys, values, 2, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFReadStreamSetProperty(s, kCFStreamPropertyHTTPProxy, proxy);
    CFRelease(proxy);
    CFRelease(number);
}

BRIDGE(b_CFSocketStreamPairSetSecurityProtocol)
{
    CFReadStreamRef rs = (CFReadStreamRef)CFA(c, 0);
    CFWriteStreamRef ws = (CFWriteStreamRef)CFA(c, 1);
    CFStringRef level = NULL;
    switch (A(c, 2)) {
    case 0: level = kCFStreamSocketSecurityLevelNone; break;
    case 1: level = kCFStreamSocketSecurityLevelSSLv2; break;
    case 2: level = kCFStreamSocketSecurityLevelSSLv3; break;
    case 3: level = kCFStreamSocketSecurityLevelNegotiatedSSL; break;
    case 4: level = kCFStreamSocketSecurityLevelTLSv1; break;
    }
    int read_ok = is_type(rs, CFReadStreamGetTypeID()), write_ok = is_type(ws, CFWriteStreamGetTypeID());
    if (!level || (rs && !read_ok) || (ws && !write_ok) || (!rs && !ws)) {
        RBOOL(c, 0);
        return;
    }
    Boolean placed = true;
    if (rs) placed = CFReadStreamSetProperty(rs, kCFStreamPropertySocketSecurityLevel, level) && placed;
    if (ws) placed = CFWriteStreamSetProperty(ws, kCFStreamPropertySocketSecurityLevel, level) && placed;
    RBOOL(c, placed);
}

BRIDGE(b_CFHTTPMessageGetTypeID) { R32(c, (uint32_t)CFHTTPMessageGetTypeID()); }

BRIDGE(b_CFHTTPMessageCreateRequest)
{
    CFStringRef method = obj(c, 1), version = obj(c, 3);
    CFURLRef u = obj(c, 2);
    RGIVE(c, method && u && version ? CFHTTPMessageCreateRequest(ALLOC(0), method, u, version) : NULL);
}

BRIDGE(b_CFHTTPMessageCreateEmpty) { RGIVE(c, CFHTTPMessageCreateEmpty(ALLOC(0), (Boolean)A(c, 1))); }

BRIDGE(b_CFHTTPMessageSetHeaderFieldValue)
{
    CFHTTPMessageRef m = obj(c, 0);
    CFStringRef field = obj(c, 1);
    if (m && field) CFHTTPMessageSetHeaderFieldValue(m, field, CFA(c, 2));
}

BRIDGE(b_CFHTTPMessageCopyHeaderFieldValue)
{
    CFHTTPMessageRef m = obj(c, 0);
    CFStringRef field = obj(c, 1);
    RGIVE(c, m && field ? CFHTTPMessageCopyHeaderFieldValue(m, field) : NULL);
}

BRIDGE(b_CFHTTPMessageSetBody)
{
    CFHTTPMessageRef m = obj(c, 0);
    CFDataRef d = obj(c, 1);
    if (m && d) CFHTTPMessageSetBody(m, d);
}

BRIDGE(b_CFHTTPMessageCopyBody)
{
    CFHTTPMessageRef m = obj(c, 0);
    RGIVE(c, m ? CFHTTPMessageCopyBody(m) : NULL);
}

BRIDGE(b_CFHTTPMessageCopySerializedMessage)
{
    CFHTTPMessageRef m = obj(c, 0);
    RGIVE(c, m ? CFHTTPMessageCopySerializedMessage(m) : NULL);
}

BRIDGE(b_CFHTTPMessageGetResponseStatusCode)
{
    CFHTTPMessageRef m = obj(c, 0);
    R32(c, m ? cf_clamp_index(CFHTTPMessageGetResponseStatusCode(m)) : 0);
}

BRIDGE(b_CFHTTPMessageAddAuthentication)
{
    CFHTTPMessageRef m = obj(c, 0);
    RBOOL(c, m && CFHTTPMessageAddAuthentication(m, obj(c, 1), CFA(c, 2), CFA(c, 3), CFA(c, 4), (Boolean)A(c, 5)));
}

#define CONST_OBJECT(sym) \
    static void init_##sym(uint32_t a) \
    { \
        cf_make_immortal(sym); \
        gw32(a, s32_cf_to_guest(sym)); \
    }
#define CONST_DEF(sym) BDATA("_" #sym, 4, init_##sym),

#define CONSTANTS(X) \
    X(kCFStreamPropertyDataWritten) X(kCFStreamPropertyAppendToFile) X(kCFStreamPropertyFileCurrentOffset) \
    X(kCFStreamPropertySocketNativeHandle) X(kCFStreamPropertySocketRemoteHostName) \
    X(kCFStreamPropertySocketRemotePortNumber) X(kCFHTTPVersion1_0) X(kCFHTTPVersion1_1) \
    X(kCFHTTPAuthenticationSchemeBasic) X(kCFHTTPAuthenticationSchemeDigest) X(kCFStreamPropertyFTPFetchResourceInfo) \
    X(kCFStreamPropertyFTPFileTransferOffset) X(kCFStreamPropertyFTPProxy) X(kCFStreamPropertyFTPResourceSize) \
    X(kCFStreamPropertyFTPUsePassiveMode) X(kCFStreamPropertyFTPUserName) X(kCFStreamPropertyFTPPassword) \
    X(kCFStreamPropertyHTTPProxy) X(kCFStreamPropertyHTTPResponseHeader) X(kCFStreamPropertyHTTPShouldAutoredirect) \
    X(kCFStreamPropertyHTTPFinalURL) X(kCFStreamPropertyHTTPProxyHost) X(kCFStreamPropertyHTTPProxyPort) \
    X(kCFHTTPAuthenticationSchemeNTLM) X(kCFStreamPropertyHTTPAttemptPersistentConnection) \
    X(kCFStreamPropertyHTTPRequestBytesWrittenCount) X(kCFStreamPropertyHTTPSProxyHost) X(kCFStreamPropertyHTTPSProxyPort) \
    X(kCFStreamPropertySSLSettings) X(kCFStreamSSLCertificates) X(kCFStreamSSLValidatesCertificateChain)

CONSTANTS(CONST_OBJECT)

static void init_error_domain_http(uint32_t a) { gw32(a, (uint32_t)kCFStreamErrorDomainHTTP); }

static const struct bridge_def defs[] = {
    CONSTANTS(CONST_DEF)
    BDATA("_kCFStreamErrorDomainHTTP", 4, init_error_domain_http),
    BFN("_CFReadStreamGetTypeID", b_CFReadStreamGetTypeID),
    BFN("_CFWriteStreamGetTypeID", b_CFWriteStreamGetTypeID),
    BFN("_CFReadStreamCreateWithFile", b_CFReadStreamCreateWithFile),
    BFN("_CFWriteStreamCreateWithFile", b_CFWriteStreamCreateWithFile),
    BFN("_CFReadStreamCreateWithBytesNoCopy", b_CFReadStreamCreateWithBytesNoCopy),
    BFN("_CFWriteStreamCreateWithBuffer", b_CFWriteStreamCreateWithBuffer),
    BFN("_CFWriteStreamCreateWithAllocatedBuffers", b_CFWriteStreamCreateWithAllocatedBuffers),
    BFN("_CFReadStreamOpen", b_CFReadStreamOpen),
    BFN("_CFWriteStreamOpen", b_CFWriteStreamOpen),
    BFN("_CFReadStreamClose", b_CFReadStreamClose),
    BFN("_CFWriteStreamClose", b_CFWriteStreamClose),
    BFN("_CFReadStreamGetStatus", b_CFReadStreamGetStatus),
    BFN("_CFWriteStreamGetStatus", b_CFWriteStreamGetStatus),
    BFN("_CFReadStreamGetError", b_CFReadStreamGetError),
    BFN("_CFWriteStreamGetError", b_CFWriteStreamGetError),
    BFN("_CFReadStreamCopyError", b_CFReadStreamCopyError),
    BFN("_CFWriteStreamCopyError", b_CFWriteStreamCopyError),
    BFN("_CFReadStreamHasBytesAvailable", b_CFReadStreamHasBytesAvailable),
    BFN("_CFWriteStreamCanAcceptBytes", b_CFWriteStreamCanAcceptBytes),
    BFN("_CFReadStreamRead", b_CFReadStreamRead),
    BFN("_CFWriteStreamWrite", b_CFWriteStreamWrite),
    BFN("_CFReadStreamGetBuffer", b_CFReadStreamGetBuffer),
    BFN("_CFReadStreamCopyProperty", b_CFReadStreamCopyProperty),
    BFN("_CFWriteStreamCopyProperty", b_CFWriteStreamCopyProperty),
    BFN("_CFReadStreamSetProperty", b_CFReadStreamSetProperty),
    BFN("_CFWriteStreamSetProperty", b_CFWriteStreamSetProperty),
    BFN("_CFReadStreamScheduleWithRunLoop", b_CFReadStreamScheduleWithRunLoop),
    BFN("_CFReadStreamUnscheduleFromRunLoop", b_CFReadStreamUnscheduleFromRunLoop),
    BFN("_CFWriteStreamScheduleWithRunLoop", b_CFWriteStreamScheduleWithRunLoop),
    BFN("_CFWriteStreamUnscheduleFromRunLoop", b_CFWriteStreamUnscheduleFromRunLoop),
    BFN("_CFReadStreamSetClient", b_CFReadStreamSetClient),
    BFN("_CFWriteStreamSetClient", b_CFWriteStreamSetClient),
    BFN("_CFReadStreamCreateForHTTPRequest", b_CFReadStreamCreateForHTTPRequest),
    BFN("_CFReadStreamCreateWithFTPURL", b_CFReadStreamCreateWithFTPURL),
    BFN("_CFStreamCreatePairWithSocketToNetService", b_CFStreamCreatePairWithSocketToNetService),
    BFN("_CFStreamCreatePairWithSocketToHost", b_CFStreamCreatePairWithSocketToHost),
    BFN("_CFStreamCreatePairWithSocketToCFHost", b_CFStreamCreatePairWithSocketToCFHost),
    BFN("_CFStreamCreatePairWithPeerSocketSignature", b_CFStreamCreatePairWithPeerSocketSignature),
    BFN("_CFHTTPReadStreamSetRedirectsAutomatically", b_CFHTTPReadStreamSetRedirectsAutomatically),
    BFN("_CFHTTPReadStreamSetProxy", b_CFHTTPReadStreamSetProxy),
    BFN("_CFSocketStreamPairSetSecurityProtocol", b_CFSocketStreamPairSetSecurityProtocol),
    BFN("_CFHTTPMessageGetTypeID", b_CFHTTPMessageGetTypeID),
    BFN("_CFHTTPMessageCreateRequest", b_CFHTTPMessageCreateRequest),
    BFN("_CFHTTPMessageCreateEmpty", b_CFHTTPMessageCreateEmpty),
    BFN("_CFHTTPMessageSetHeaderFieldValue", b_CFHTTPMessageSetHeaderFieldValue),
    BFN("_CFHTTPMessageCopyHeaderFieldValue", b_CFHTTPMessageCopyHeaderFieldValue),
    BFN("_CFHTTPMessageSetBody", b_CFHTTPMessageSetBody),
    BFN("_CFHTTPMessageCopyBody", b_CFHTTPMessageCopyBody),
    BFN("_CFHTTPMessageCopySerializedMessage", b_CFHTTPMessageCopySerializedMessage),
    BFN("_CFHTTPMessageGetResponseStatusCode", b_CFHTTPMessageGetResponseStatusCode),
    BFN("_CFHTTPMessageAddAuthentication", b_CFHTTPMessageAddAuthentication),
};

void cf_stream_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
