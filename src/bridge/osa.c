#include <Carbon/Carbon.h>

#include "bridge.h"
#include "carbon_files.h"
#include "cf.h"
#include "handles.h"
#include "qt_internal.h"
#include "../log.h"

#include <pthread.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

OSStatus s32_ae_to_host(uint32_t desc, AEDesc *out);
OSStatus s32_ae_to_host_raw(uint32_t desc, AEDesc *out);
void s32_ae_store_host(uint32_t desc, const AEDesc *d);
void s32_ae_copy_params_to_host(uint32_t desc, AEDesc *to);
extern OSStatus host_FSPathMakeRef(const UInt8 *, FSRef *, Boolean *) __asm("_FSPathMakeRef");

#define FAIL(c, v)                      \
    do {                                \
        R32(c, (uint32_t)(int32_t)(v)); \
        return;                         \
    } while (0)

struct procs {
    uint32_t send, send_refcon, create, create_refcon, active, active_refcon, resume, resume_refcon;
    OSASendUPP host_send;
    SRefCon host_send_refcon;
    OSACreateAppleEventUPP host_create;
    SRefCon host_create_refcon;
};

struct osa {
    uint32_t magic;
    ComponentInstance host;
    uint32_t handle;
    struct procs procs;
};

void applet_register(void);

static struct osa *wrapped[64];
static int wrapped_count;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static int32_t osa_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words);

static struct osa *osa_new(ComponentInstance host, uint32_t handle)
{
    struct osa *o = calloc(1, sizeof(*o));
    o->magic = 0x4f534177;
    o->host = host;
    o->handle = handle ? handle : handle_for_opaque(o);
    pthread_mutex_lock(&lock);
    if (wrapped_count < 64) wrapped[wrapped_count++] = o;
    pthread_mutex_unlock(&lock);
    return o;
}

static struct osa *osa_of(uint32_t guest)
{
    if (!guest) return NULL;
    pthread_mutex_lock(&lock);
    struct osa *found = NULL;
    for (int k = 0; k < wrapped_count && !found; ++k)
        if (wrapped[k]->handle == guest) found = wrapped[k];
    pthread_mutex_unlock(&lock);
    if (found) return found;
    struct qt_instance *i = qt_instance_of(guest);
    if (i && i->component && qt_instance_is(guest, osa_component)) return i->state;
    return NULL;
}

static uint32_t osa_guest(ComponentInstance host)
{
    if (!host) return 0;
    pthread_mutex_lock(&lock);
    for (int k = 0; k < wrapped_count; ++k) {
        if (wrapped[k]->host == host) {
            uint32_t h = wrapped[k]->handle;
            pthread_mutex_unlock(&lock);
            return h;
        }
    }
    pthread_mutex_unlock(&lock);
    return osa_new(host, 0)->handle;
}

static int32_t osa_component(struct qt_instance *self, int16_t selector, const uint32_t *args, unsigned words)
{
    if (selector == kComponentOpenSelect) {
        uint32_t desc[5];
        qt_instance_description(self, desc);
        ComponentInstance host = OpenDefaultComponent(desc[0], desc[1]);
        if (!host) return badComponentType;
        self->state = osa_new(host, self->handle);
        return noErr;
    }
    if (selector == kComponentCloseSelect) {
        struct osa *o = self->state;
        if (o) {
            CloseComponent(o->host);
            pthread_mutex_lock(&lock);
            for (int k = 0; k < wrapped_count; ++k)
                if (wrapped[k] == o) wrapped[k] = wrapped[--wrapped_count];
            pthread_mutex_unlock(&lock);
            free(o);
            self->state = NULL;
        }
        return noErr;
    }
    if (selector == kComponentVersionSelect) {
        struct osa *o = self->state;
        return o ? (int32_t)CallComponentVersion(o->host) : 0;
    }
    return badComponentSelector;
}

static ComponentInstance ci(uint32_t g)
{
    struct osa *o = osa_of(g);
    return o ? o->host : NULL;
}

#define HOST(name, guest)                                 \
    ComponentInstance name = ci(guest);                   \
    if (!name) FAIL(c, badComponentInstance)

static AEDesc din(uint32_t g)
{
    AEDesc d = {typeNull, NULL};
    if (g) s32_ae_to_host(g, &d);
    return d;
}

static void dout(uint32_t g, AEDesc *d)
{
    s32_ae_store_host(g, d);
    AEDisposeDesc(d);
}

static void id_out(uint32_t g, OSAID id)
{
    if (g) gw32(g, id);
}

static int ref_in(uint32_t g, FSRef *out)
{
    const char *p = g ? s32_fsref_path(g) : NULL;
    return p && host_FSPathMakeRef((const UInt8 *)p, out, NULL) == noErr;
}

BRIDGE(b_OSACompile)
{
    HOST(h, A(c, 0));
    AEDesc src = din(A(c, 1));
    OSAID id = A(c, 3) ? gr32(A(c, 3)) : 0;
    OSAError err = OSACompile(h, &src, (SInt32)A(c, 2), &id);
    AEDisposeDesc(&src);
    id_out(A(c, 3), id);
    R32(c, (uint32_t)err);
}

static void id_from_desc(struct gcall *c, OSAError (*fn)(ComponentInstance, const AEDesc *, OSAID, SInt32, OSAID *))
{
    HOST(h, A(c, 0));
    AEDesc src = din(A(c, 1));
    OSAID id = 0;
    OSAError err = fn(h, &src, A(c, 2), (SInt32)A(c, 3), &id);
    AEDisposeDesc(&src);
    id_out(A(c, 4), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSACompileExecute) { id_from_desc(c, OSACompileExecute); }
BRIDGE(b_OSALoadExecute) { id_from_desc(c, OSALoadExecute); }
BRIDGE(b_OSAExecuteEvent) { id_from_desc(c, OSAExecuteEvent); }

static void id_from_desc_mode(struct gcall *c, OSAError (*fn)(ComponentInstance, const AEDesc *, SInt32, OSAID *))
{
    HOST(h, A(c, 0));
    AEDesc src = din(A(c, 1));
    OSAID id = 0;
    OSAError err = fn(h, &src, (SInt32)A(c, 2), &id);
    AEDisposeDesc(&src);
    id_out(A(c, 3), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSALoad) { id_from_desc_mode(c, OSALoad); }
BRIDGE(b_OSACoerceFromDesc) { id_from_desc_mode(c, OSACoerceFromDesc); }

BRIDGE(b_OSAExecute)
{
    HOST(h, A(c, 0));
    OSAID id = 0;
    OSAError err = OSAExecute(h, A(c, 1), A(c, 2), (SInt32)A(c, 3), &id);
    id_out(A(c, 4), id);
    R32(c, (uint32_t)err);
}

static void desc_from_id(struct gcall *c, OSAError (*fn)(ComponentInstance, OSAID, DescType, SInt32, AEDesc *))
{
    HOST(h, A(c, 0));
    AEDesc out = {typeNull, NULL};
    OSAError err = fn(h, A(c, 1), A(c, 2), (SInt32)A(c, 3), &out);
    dout(A(c, 4), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSADisplay) { desc_from_id(c, OSADisplay); }
BRIDGE(b_OSAStore) { desc_from_id(c, OSAStore); }
BRIDGE(b_OSACoerceToDesc) { desc_from_id(c, OSACoerceToDesc); }

BRIDGE(b_OSAGetSource)
{
    HOST(h, A(c, 0));
    AEDesc out = {typeNull, NULL};
    OSAError err = OSAGetSource(h, A(c, 1), A(c, 2), &out);
    dout(A(c, 3), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAScriptError)
{
    HOST(h, A(c, 0));
    AEDesc out = {typeNull, NULL};
    OSAError err = OSAScriptError(h, A(c, 1), A(c, 2), &out);
    dout(A(c, 3), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSADoScript)
{
    HOST(h, A(c, 0));
    AEDesc src = din(A(c, 1)), out = {typeNull, NULL};
    OSAError err = OSADoScript(h, &src, A(c, 2), A(c, 3), (SInt32)A(c, 4), &out);
    AEDisposeDesc(&src);
    dout(A(c, 5), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSADoScriptFile)
{
    HOST(h, A(c, 0));
    FSRef ref;
    if (!ref_in(A(c, 1), &ref)) FAIL(c, fnfErr);
    AEDesc out = {typeNull, NULL};
    OSAError err = OSADoScriptFile(h, &ref, A(c, 2), A(c, 3), (SInt32)A(c, 4), &out);
    dout(A(c, 5), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSADoEvent)
{
    HOST(h, A(c, 0));
    AEDesc event = din(A(c, 1)), reply = din(A(c, 4));
    OSAError err = OSADoEvent(h, &event, A(c, 2), (SInt32)A(c, 3), &reply);
    AEDisposeDesc(&event);
    if (A(c, 4)) {
        AEDesc *r = &reply;
        if (r->descriptorType != typeNull) dout(A(c, 4), r);
    } else {
        AEDisposeDesc(&reply);
    }
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAMakeContext)
{
    HOST(h, A(c, 0));
    AEDesc name = din(A(c, 1));
    OSAID id = 0;
    OSAError err = OSAMakeContext(h, A(c, 1) ? &name : NULL, A(c, 2), &id);
    AEDisposeDesc(&name);
    id_out(A(c, 3), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSADispose)
{
    HOST(h, A(c, 0));
    R32(c, (uint32_t)OSADispose(h, A(c, 1)));
}

static void copy_id(struct gcall *c, OSAError (*fn)(ComponentInstance, OSAID, OSAID *))
{
    HOST(h, A(c, 0));
    OSAID id = A(c, 2) ? gr32(A(c, 2)) : 0;
    OSAError err = fn(h, A(c, 1), &id);
    id_out(A(c, 2), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSACopyID) { copy_id(c, OSACopyID); }
BRIDGE(b_OSACopyScript) { copy_id(c, OSACopyScript); }

BRIDGE(b_OSAGetScriptInfo)
{
    HOST(h, A(c, 0));
    long value = 0;
    OSAError err = OSAGetScriptInfo(h, A(c, 1), A(c, 2), &value);
    if (A(c, 3)) gw32(A(c, 3), (uint32_t)value);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSASetScriptInfo)
{
    HOST(h, A(c, 0));
    R32(c, (uint32_t)OSASetScriptInfo(h, A(c, 1), A(c, 2), (long)(int32_t)A(c, 3)));
}

static void desc_out_only(struct gcall *c, OSAError (*fn)(ComponentInstance, AEDesc *))
{
    HOST(h, A(c, 0));
    AEDesc out = {typeNull, NULL};
    OSAError err = fn(h, &out);
    dout(A(c, 1), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAScriptingComponentName) { desc_out_only(c, OSAScriptingComponentName); }
BRIDGE(b_OSAAvailableDialects) { desc_out_only(c, OSAAvailableDialects); }
BRIDGE(b_OSAAvailableDialectCodeList) { desc_out_only(c, OSAAvailableDialectCodeList); }

BRIDGE(b_OSAGetDialectInfo)
{
    HOST(h, A(c, 0));
    AEDesc out = {typeNull, NULL};
    OSAError err = OSAGetDialectInfo(h, (short)A(c, 1), A(c, 2), &out);
    dout(A(c, 3), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAGetCurrentDialect)
{
    HOST(h, A(c, 0));
    short d = 0;
    OSAError err = OSAGetCurrentDialect(h, &d);
    if (A(c, 1)) gw16(A(c, 1), (uint16_t)d);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSASetCurrentDialect)
{
    HOST(h, A(c, 0));
    R32(c, (uint32_t)OSASetCurrentDialect(h, (short)A(c, 1)));
}

BRIDGE(b_OSASetDefaultTarget)
{
    HOST(h, A(c, 0));
    AEDesc t = din(A(c, 1));
    OSAError err = OSASetDefaultTarget(h, &t);
    AEDisposeDesc(&t);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAStartRecording)
{
    HOST(h, A(c, 0));
    OSAID id = A(c, 1) ? gr32(A(c, 1)) : 0;
    OSAError err = OSAStartRecording(h, &id);
    id_out(A(c, 1), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAStopRecording)
{
    HOST(h, A(c, 0));
    R32(c, (uint32_t)OSAStopRecording(h, A(c, 1)));
}

static void named_id(struct gcall *c, OSAError (*fn)(ComponentInstance, SInt32, OSAID, const AEDesc *, OSAID *))
{
    HOST(h, A(c, 0));
    AEDesc name = din(A(c, 3));
    OSAID id = 0;
    OSAError err = fn(h, (SInt32)A(c, 1), A(c, 2), &name, &id);
    AEDisposeDesc(&name);
    id_out(A(c, 4), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAGetHandler) { named_id(c, OSAGetHandler); }
BRIDGE(b_OSAGetProperty) { named_id(c, OSAGetProperty); }

static void set_named(struct gcall *c, OSAError (*fn)(ComponentInstance, SInt32, OSAID, const AEDesc *, OSAID))
{
    HOST(h, A(c, 0));
    AEDesc name = din(A(c, 3));
    OSAError err = fn(h, (SInt32)A(c, 1), A(c, 2), &name, A(c, 4));
    AEDisposeDesc(&name);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSASetHandler) { set_named(c, OSASetHandler); }
BRIDGE(b_OSASetProperty) { set_named(c, OSASetProperty); }

static void names(struct gcall *c, OSAError (*fn)(ComponentInstance, SInt32, OSAID, AEDescList *))
{
    HOST(h, A(c, 0));
    AEDesc out = {typeNull, NULL};
    OSAError err = fn(h, (SInt32)A(c, 1), A(c, 2), &out);
    dout(A(c, 3), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAGetHandlerNames) { names(c, OSAGetHandlerNames); }
BRIDGE(b_OSAGetPropertyNames) { names(c, OSAGetPropertyNames); }

BRIDGE(b_OSAGetSysTerminology)
{
    HOST(h, A(c, 0));
    AEDesc out = {typeNull, NULL};
    OSAError err = OSAGetSysTerminology(h, (SInt32)A(c, 1), (short)A(c, 2), &out);
    dout(A(c, 3), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSALoadFile)
{
    HOST(h, A(c, 0));
    FSRef ref;
    Boolean storable = false;
    OSAID id = 0;
    if (!ref_in(A(c, 1), &ref)) FAIL(c, fnfErr);
    OSAError err = OSALoadFile(h, &ref, A(c, 2) ? &storable : NULL, (SInt32)A(c, 3), &id);
    if (A(c, 2)) gw8(A(c, 2), storable);
    id_out(A(c, 4), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSALoadExecuteFile)
{
    HOST(h, A(c, 0));
    FSRef ref;
    OSAID id = 0;
    if (!ref_in(A(c, 1), &ref)) FAIL(c, fnfErr);
    OSAError err = OSALoadExecuteFile(h, &ref, A(c, 2), (SInt32)A(c, 3), &id);
    id_out(A(c, 4), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAStoreFile)
{
    HOST(h, A(c, 0));
    FSRef ref;
    if (!ref_in(A(c, 4), &ref)) FAIL(c, fnfErr);
    R32(c, (uint32_t)OSAStoreFile(h, A(c, 1), A(c, 2), (SInt32)A(c, 3), &ref));
}

BRIDGE(b_OSALoadScriptData)
{
    HOST(h, A(c, 0));
    AEDesc data = din(A(c, 1));
    OSAID id = 0;
    OSAError err = OSALoadScriptData(h, &data, (CFURLRef)s32_cf_from_guest(A(c, 2)), (SInt32)A(c, 3), &id);
    AEDisposeDesc(&data);
    id_out(A(c, 4), id);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAGetScriptDataFromURL)
{
    Boolean storable = false;
    AEDesc out = {typeNull, NULL};
    OSAError err = OSAGetScriptDataFromURL((CFURLRef)s32_cf_from_guest(A(c, 0)), A(c, 1) ? &storable : NULL,
                                           (SInt32)A(c, 2), &out);
    if (A(c, 1)) gw8(A(c, 1), storable);
    dout(A(c, 3), &out);
    R32(c, (uint32_t)err);
}

static void copy_string(struct gcall *c, OSAError (*fn)(ComponentInstance, OSAID, SInt32, CFAttributedStringRef *))
{
    HOST(h, A(c, 0));
    CFAttributedStringRef s = NULL;
    OSAError err = fn(h, A(c, 1), (SInt32)A(c, 2), &s);
    if (A(c, 3)) gw32(A(c, 3), s ? cf_give(s) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSACopySourceString) { copy_string(c, OSACopySourceString); }
BRIDGE(b_OSACopyDisplayString) { copy_string(c, OSACopyDisplayString); }

BRIDGE(b_OSACopyScriptingDefinition)
{
    FSRef ref;
    CFDataRef sdef = NULL;
    if (!ref_in(A(c, 0), &ref)) FAIL(c, fnfErr);
    OSAError err = OSACopyScriptingDefinition(&ref, (SInt32)A(c, 1), &sdef);
    if (A(c, 2)) gw32(A(c, 2), sdef ? cf_give(sdef) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSACopyScriptingDefinitionFromURL)
{
    CFDataRef sdef = NULL;
    OSAError err = OSACopyScriptingDefinitionFromURL((CFURLRef)s32_cf_from_guest(A(c, 0)), (SInt32)A(c, 1), &sdef);
    if (A(c, 2)) gw32(A(c, 2), sdef ? cf_give(sdef) : 0);
    R32(c, (uint32_t)err);
}

static int storage_desc(uint32_t guest_storage, AEDesc *out)
{
    uint32_t desc = gcalloc(1, 8);
    gw32(desc, typeOSAGenericStorage);
    gw32(desc + 4, guest_storage);
    int ok = guest_storage && s32_ae_to_host_raw(desc, out) == noErr;
    gfree(desc);
    return ok;
}

static void storage_back(uint32_t guest_storage, const AEDesc *d)
{
    uint32_t desc = gcalloc(1, 8);
    gw32(desc, typeOSAGenericStorage);
    gw32(desc + 4, guest_storage);
    Size n = AEGetDescDataSize(d);
    uint8_t *bytes = malloc(n > 0 ? (size_t)n : 1);
    if (n > 0) AEGetDescData(d, bytes, n);
    uint32_t buffer = gmalloc(n > 0 ? (uint32_t)n : 1);
    if (n > 0) memcpy(g2h(buffer), bytes, (size_t)n);
    uint32_t type_args[4] = {d->descriptorType, buffer, (uint32_t)n, desc};
    uint32_t fn = bridge_lookup("_AEReplaceDescData");
    if (fn) cpu_call(fn, type_args, 4);
    gfree(buffer);
    free(bytes);
    gfree(desc);
}

BRIDGE(b_OSAGetStorageType)
{
    AEDesc d;
    DescType t = 0;
    if (!storage_desc(A(c, 0), &d)) FAIL(c, errOSABadStorageType);
    OSErr err = OSAGetStorageType(d.dataHandle, &t);
    AEDisposeDesc(&d);
    if (A(c, 1)) gw32(A(c, 1), t);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_OSAAddStorageType)
{
    AEDesc d;
    if (!storage_desc(A(c, 0), &d)) FAIL(c, errOSABadStorageType);
    OSErr err = OSAAddStorageType(d.dataHandle, A(c, 1));
    if (!err) storage_back(A(c, 0), &d);
    AEDisposeDesc(&d);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_OSARemoveStorageType)
{
    AEDesc d;
    if (!storage_desc(A(c, 0), &d)) FAIL(c, errOSABadStorageType);
    OSErr err = OSARemoveStorageType(d.dataHandle);
    if (!err) storage_back(A(c, 0), &d);
    AEDisposeDesc(&d);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_OSAGetDefaultScriptingComponent)
{
    HOST(h, A(c, 0));
    ScriptingComponentSelector s = 0;
    OSAError err = OSAGetDefaultScriptingComponent(h, &s);
    if (A(c, 1)) gw32(A(c, 1), s);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSASetDefaultScriptingComponent)
{
    HOST(h, A(c, 0));
    R32(c, (uint32_t)OSASetDefaultScriptingComponent(h, A(c, 1)));
}

BRIDGE(b_OSAGetScriptingComponent)
{
    HOST(h, A(c, 0));
    ComponentInstance sub = NULL;
    OSAError err = OSAGetScriptingComponent(h, A(c, 1), &sub);
    if (A(c, 2)) gw32(A(c, 2), !err ? osa_guest(sub) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAGetScriptingComponentFromStored)
{
    HOST(h, A(c, 0));
    AEDesc data = din(A(c, 1));
    ScriptingComponentSelector s = 0;
    OSAError err = OSAGetScriptingComponentFromStored(h, &data, &s);
    AEDisposeDesc(&data);
    if (A(c, 2)) gw32(A(c, 2), s);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSAGenericToRealID)
{
    HOST(h, A(c, 0));
    OSAID id = A(c, 1) ? gr32(A(c, 1)) : 0;
    ComponentInstance exact = NULL;
    OSAError err = OSAGenericToRealID(h, &id, &exact);
    id_out(A(c, 1), id);
    if (A(c, 2)) gw32(A(c, 2), !err ? osa_guest(exact) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_OSARealToGenericID)
{
    HOST(h, A(c, 0));
    OSAID id = A(c, 1) ? gr32(A(c, 1)) : 0;
    OSAError err = OSARealToGenericID(h, &id, ci(A(c, 2)));
    id_out(A(c, 1), id);
    R32(c, (uint32_t)err);
}

static OSErr send_trampoline(const AppleEvent *event, AppleEvent *reply, AESendMode mode, AESendPriority priority,
                             SInt32 timeout, AEIdleUPP idle, AEFilterUPP filter, SRefCon refcon)
{
    struct osa *o = refcon;
    uint32_t ge = gcalloc(1, 8), gr = gcalloc(1, 8);
    s32_ae_store_host(ge, event);
    s32_ae_store_host(gr, reply);
    uint32_t args[8] = {ge, gr, (uint32_t)mode, (uint32_t)priority, (uint32_t)timeout, 0, 0, o->procs.send_refcon};
    OSErr err = (OSErr)cpu_call(o->procs.send, args, 8);
    if (reply && reply->descriptorType != typeNull) s32_ae_copy_params_to_host(gr, reply);
    uint32_t dispose = bridge_lookup("_AEDisposeDesc");
    uint32_t a1[1] = {ge}, a2[1] = {gr};
    if (dispose) {
        cpu_call(dispose, a1, 1);
        cpu_call(dispose, a2, 1);
    }
    gfree(ge);
    gfree(gr);
    return err;
}

static OSErr create_trampoline(AEEventClass cls, AEEventID id, const AEAddressDesc *target, SInt16 return_id,
                               SInt32 transaction, AppleEvent *result, SRefCon refcon)
{
    struct osa *o = refcon;
    uint32_t gt = gcalloc(1, 8), gres = gcalloc(1, 8);
    s32_ae_store_host(gt, target);
    uint32_t args[7] = {cls, id, gt, (uint32_t)(int32_t)return_id, (uint32_t)transaction, gres, o->procs.create_refcon};
    OSErr err = (OSErr)cpu_call(o->procs.create, args, 7);
    if (!err) {
        AEDesc made = {typeNull, NULL};
        s32_ae_to_host(gres, &made);
        *result = made;
    }
    gfree(gt);
    gfree(gres);
    return err;
}

static OSErr active_trampoline(SRefCon refcon)
{
    struct osa *o = refcon;
    uint32_t args[1] = {o->procs.active_refcon};
    return (OSErr)cpu_call(o->procs.active, args, 1);
}

static OSErr resume_trampoline(const AppleEvent *event, AppleEvent *reply, SRefCon refcon)
{
    struct osa *o = refcon;
    uint32_t ge = gcalloc(1, 8), gr = gcalloc(1, 8);
    s32_ae_store_host(ge, event);
    s32_ae_store_host(gr, reply);
    uint32_t args[3] = {ge, gr, o->procs.resume_refcon};
    OSErr err = (OSErr)cpu_call(o->procs.resume, args, 3);
    if (reply && reply->descriptorType != typeNull) s32_ae_copy_params_to_host(gr, reply);
    gfree(ge);
    gfree(gr);
    return err;
}

static int special_dispatch(uint32_t proc) { return proc == 0 || proc == 0xFFFFFFFFu; }

BRIDGE(b_OSASetSendProc)
{
    struct osa *o = osa_of(A(c, 0));
    if (!o) FAIL(c, badComponentInstance);
    if (!o->procs.host_send) OSAGetSendProc(o->host, &o->procs.host_send, &o->procs.host_send_refcon);
    o->procs.send = A(c, 1);
    o->procs.send_refcon = A(c, 2);
    R32(c, (uint32_t)(A(c, 1) ? OSASetSendProc(o->host, send_trampoline, o)
                              : OSASetSendProc(o->host, o->procs.host_send, o->procs.host_send_refcon)));
}

BRIDGE(b_OSASetCreateProc)
{
    struct osa *o = osa_of(A(c, 0));
    if (!o) FAIL(c, badComponentInstance);
    if (!o->procs.host_create) OSAGetCreateProc(o->host, &o->procs.host_create, &o->procs.host_create_refcon);
    o->procs.create = A(c, 1);
    o->procs.create_refcon = A(c, 2);
    R32(c, (uint32_t)(A(c, 1) ? OSASetCreateProc(o->host, create_trampoline, o)
                              : OSASetCreateProc(o->host, o->procs.host_create, o->procs.host_create_refcon)));
}

BRIDGE(b_OSASetActiveProc)
{
    struct osa *o = osa_of(A(c, 0));
    if (!o) FAIL(c, badComponentInstance);
    o->procs.active = A(c, 1);
    o->procs.active_refcon = A(c, 2);
    R32(c, (uint32_t)OSASetActiveProc(o->host, A(c, 1) ? active_trampoline : NULL, o));
}

BRIDGE(b_OSASetResumeDispatchProc)
{
    struct osa *o = osa_of(A(c, 0));
    if (!o) FAIL(c, badComponentInstance);
    o->procs.resume = A(c, 1);
    o->procs.resume_refcon = A(c, 2);
    if (special_dispatch(A(c, 1)))
        R32(c, (uint32_t)OSASetResumeDispatchProc(o->host, (AEEventHandlerUPP)(uintptr_t)(A(c, 1) ? kOSAUseStandardDispatch : kOSANoDispatch),
                                                  (SRefCon)(uintptr_t)A(c, 2)));
    else R32(c, (uint32_t)OSASetResumeDispatchProc(o->host, resume_trampoline, o));
}

static uint32_t default_send_stub, default_create_stub;

BRIDGE(b_default_send)
{
    struct osa *o = osa_of(A(c, 7));
    if (!o || !o->procs.host_send) FAIL(c, errOSASystemError);
    AEDesc event = din(A(c, 0)), reply = {typeNull, NULL};
    OSErr err = o->procs.host_send(&event, A(c, 1) ? &reply : NULL, (AESendMode)A(c, 2), (AESendPriority)(int16_t)A(c, 3),
                                   (SInt32)A(c, 4), NULL, NULL, o->procs.host_send_refcon);
    AEDisposeDesc(&event);
    if (A(c, 1)) dout(A(c, 1), &reply);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_default_create)
{
    struct osa *o = osa_of(A(c, 6));
    if (!o || !o->procs.host_create) FAIL(c, errOSASystemError);
    AEDesc target = din(A(c, 2)), made = {typeNull, NULL};
    OSErr err = o->procs.host_create(A(c, 0), A(c, 1), &target, (SInt16)A(c, 3), (SInt32)A(c, 4), &made,
                                     o->procs.host_create_refcon);
    AEDisposeDesc(&target);
    dout(A(c, 5), &made);
    R32(c, (uint32_t)(int32_t)err);
}

BRIDGE(b_OSAGetSendProc)
{
    struct osa *o = osa_of(A(c, 0));
    if (!o) FAIL(c, badComponentInstance);
    if (!o->procs.host_send) OSAGetSendProc(o->host, &o->procs.host_send, &o->procs.host_send_refcon);
    if (!default_send_stub) default_send_stub = bridge_callback(b_default_send, "OSA default send");
    if (A(c, 1)) gw32(A(c, 1), o->procs.send ? o->procs.send : default_send_stub);
    if (A(c, 2)) gw32(A(c, 2), o->procs.send ? o->procs.send_refcon : o->handle);
    R32(c, noErr);
}

BRIDGE(b_OSAGetCreateProc)
{
    struct osa *o = osa_of(A(c, 0));
    if (!o) FAIL(c, badComponentInstance);
    if (!o->procs.host_create) OSAGetCreateProc(o->host, &o->procs.host_create, &o->procs.host_create_refcon);
    if (!default_create_stub) default_create_stub = bridge_callback(b_default_create, "OSA default create");
    if (A(c, 1)) gw32(A(c, 1), o->procs.create ? o->procs.create : default_create_stub);
    if (A(c, 2)) gw32(A(c, 2), o->procs.create ? o->procs.create_refcon : o->handle);
    R32(c, noErr);
}

BRIDGE(b_OSAGetActiveProc)
{
    struct osa *o = osa_of(A(c, 0));
    if (!o) FAIL(c, badComponentInstance);
    if (A(c, 1)) gw32(A(c, 1), o->procs.active);
    if (A(c, 2)) gw32(A(c, 2), o->procs.active_refcon);
    R32(c, noErr);
}

BRIDGE(b_OSAGetResumeDispatchProc)
{
    struct osa *o = osa_of(A(c, 0));
    if (!o) FAIL(c, badComponentInstance);
    if (A(c, 1)) gw32(A(c, 1), o->procs.resume ? o->procs.resume : (uint32_t)kOSAUseStandardDispatch);
    if (A(c, 2)) gw32(A(c, 2), o->procs.resume_refcon);
    R32(c, noErr);
}

BRIDGE(b_ASInit)
{
    HOST(h, A(c, 0));
    R32(c, (uint32_t)ASInit(h, (SInt32)A(c, 1), A(c, 2), A(c, 3), A(c, 4), A(c, 5), A(c, 6), A(c, 7)));
}

BRIDGE(b_ASGetSourceStyles)
{
    HOST(h, A(c, 0));
    STHandle styles = NULL;
    OSAError err = ASGetSourceStyles(h, &styles);
    uint32_t g = 0;
    if (!err && styles) {
        uint32_t n = (uint32_t)GetHandleSize((Handle)styles);
        g = s32_handle_new(n, 0);
        if (n) memcpy(g2h(gr32(g)), *styles, n);
        DisposeHandle((Handle)styles);
    }
    if (A(c, 1)) gw32(A(c, 1), g);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ASSetSourceStyles)
{
    HOST(h, A(c, 0));
    uint32_t g = A(c, 1), n = g ? s32_handle_size(g) : 0;
    Handle styles = NewHandle((Size)n);
    if (n) memcpy(*styles, g2h(gr32(g)), n);
    OSAError err = ASSetSourceStyles(h, (STHandle)styles);
    DisposeHandle(styles);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ASGetSourceStyleNames)
{
    HOST(h, A(c, 0));
    AEDesc out = {typeNull, NULL};
    OSAError err = ASGetSourceStyleNames(h, (SInt32)A(c, 1), &out);
    dout(A(c, 2), &out);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ASCopySourceAttributes)
{
    HOST(h, A(c, 0));
    CFArrayRef list = NULL;
    OSAError err = ASCopySourceAttributes(h, &list);
    if (A(c, 1)) gw32(A(c, 1), list ? cf_give(list) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ASSetSourceAttributes)
{
    HOST(h, A(c, 0));
    CFArrayRef styles = cf_array_of_objects(s32_cf_from_guest(A(c, 1)));
    R32(c, (uint32_t)ASSetSourceAttributes(h, styles));
    if (styles) CFRelease(styles);
}

static const struct bridge_def defs[] = {
    BFN("_OSACompile", b_OSACompile),
    BFN("_OSACompileExecute", b_OSACompileExecute),
    BFN("_OSALoadExecute", b_OSALoadExecute),
    BFN("_OSAExecuteEvent", b_OSAExecuteEvent),
    BFN("_OSALoad", b_OSALoad),
    BFN("_OSACoerceFromDesc", b_OSACoerceFromDesc),
    BFN("_OSAExecute", b_OSAExecute),
    BFN("_OSADisplay", b_OSADisplay),
    BFN("_OSAStore", b_OSAStore),
    BFN("_OSACoerceToDesc", b_OSACoerceToDesc),
    BFN("_OSAGetSource", b_OSAGetSource),
    BFN("_OSAScriptError", b_OSAScriptError),
    BFN("_OSADoScript", b_OSADoScript),
    BFN("_OSADoScriptFile", b_OSADoScriptFile),
    BFN("_OSADoEvent", b_OSADoEvent),
    BFN("_OSAMakeContext", b_OSAMakeContext),
    BFN("_OSADispose", b_OSADispose),
    BFN("_OSACopyID", b_OSACopyID),
    BFN("_OSACopyScript", b_OSACopyScript),
    BFN("_OSAGetScriptInfo", b_OSAGetScriptInfo),
    BFN("_OSASetScriptInfo", b_OSASetScriptInfo),
    BFN("_OSAScriptingComponentName", b_OSAScriptingComponentName),
    BFN("_OSAAvailableDialects", b_OSAAvailableDialects),
    BFN("_OSAAvailableDialectCodeList", b_OSAAvailableDialectCodeList),
    BFN("_OSAGetDialectInfo", b_OSAGetDialectInfo),
    BFN("_OSAGetCurrentDialect", b_OSAGetCurrentDialect),
    BFN("_OSASetCurrentDialect", b_OSASetCurrentDialect),
    BFN("_OSASetDefaultTarget", b_OSASetDefaultTarget),
    BFN("_OSAStartRecording", b_OSAStartRecording),
    BFN("_OSAStopRecording", b_OSAStopRecording),
    BFN("_OSAGetHandler", b_OSAGetHandler),
    BFN("_OSAGetProperty", b_OSAGetProperty),
    BFN("_OSASetHandler", b_OSASetHandler),
    BFN("_OSASetProperty", b_OSASetProperty),
    BFN("_OSAGetHandlerNames", b_OSAGetHandlerNames),
    BFN("_OSAGetPropertyNames", b_OSAGetPropertyNames),
    BFN("_OSAGetSysTerminology", b_OSAGetSysTerminology),
    BFN("_OSALoadFile", b_OSALoadFile),
    BFN("_OSALoadExecuteFile", b_OSALoadExecuteFile),
    BFN("_OSAStoreFile", b_OSAStoreFile),
    BFN("_OSALoadScriptData", b_OSALoadScriptData),
    BFN("_OSAGetScriptDataFromURL", b_OSAGetScriptDataFromURL),
    BFN("_OSACopySourceString", b_OSACopySourceString),
    BFN("_OSACopyDisplayString", b_OSACopyDisplayString),
    BFN("_OSACopyScriptingDefinition", b_OSACopyScriptingDefinition),
    BFN("_OSACopyScriptingDefinitionFromURL", b_OSACopyScriptingDefinitionFromURL),
    BFN("_OSAGetStorageType", b_OSAGetStorageType),
    BFN("_OSAAddStorageType", b_OSAAddStorageType),
    BFN("_OSARemoveStorageType", b_OSARemoveStorageType),
    BFN("_OSAGetDefaultScriptingComponent", b_OSAGetDefaultScriptingComponent),
    BFN("_OSASetDefaultScriptingComponent", b_OSASetDefaultScriptingComponent),
    BFN("_OSAGetScriptingComponent", b_OSAGetScriptingComponent),
    BFN("_OSAGetScriptingComponentFromStored", b_OSAGetScriptingComponentFromStored),
    BFN("_OSAGenericToRealID", b_OSAGenericToRealID),
    BFN("_OSARealToGenericID", b_OSARealToGenericID),
    BFN("_OSASetSendProc", b_OSASetSendProc),
    BFN("_OSASetCreateProc", b_OSASetCreateProc),
    BFN("_OSASetActiveProc", b_OSASetActiveProc),
    BFN("_OSASetResumeDispatchProc", b_OSASetResumeDispatchProc),
    BFN("_OSAGetSendProc", b_OSAGetSendProc),
    BFN("_OSAGetCreateProc", b_OSAGetCreateProc),
    BFN("_OSAGetActiveProc", b_OSAGetActiveProc),
    BFN("_OSAGetResumeDispatchProc", b_OSAGetResumeDispatchProc),
    BFN("_ASInit", b_ASInit),
    BFN("_ASGetSourceStyles", b_ASGetSourceStyles),
    BFN("_ASSetSourceStyles", b_ASSetSourceStyles),
    BFN("_ASGetSourceStyleNames", b_ASGetSourceStyleNames),
    BFN("_ASCopySourceAttributes", b_ASCopySourceAttributes),
    BFN("_ASSetSourceAttributes", b_ASSetSourceAttributes),
};

static void register_components(void)
{
    static const struct {
        uint32_t subtype;
        const char *name;
    } kinds[] = {{'ascr', "AppleScript"}, {'scpt', "Generic Scripting System"}, {'jscr', "JavaScript"}};
    for (size_t k = 0; k < sizeof(kinds) / sizeof(kinds[0]); ++k)
        qt_register_builtin(kOSAComponentType, kinds[k].subtype, 'appl', 0x100001fe, kinds[k].name, kinds[k].name,
                            osa_component);
}

void osa_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
    register_components();
    applet_register();
}
