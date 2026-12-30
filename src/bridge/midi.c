#include "audio.h"
#include "cfm.h"
#include "handles.h"
#include "window.h"
#include "../log.h"

#include <unistd.h>
#include <mach/mig_errors.h>
#include <CoreMIDI/CoreMIDI.h>
#include <dispatch/dispatch.h>
#include <stdlib.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

enum {
    G_PACKET_HEADER = 10,
    G_LIST_HEADER = 4,
    G_MAX_PACKET = 65535,
    G_SYSEX_REQUEST = 24,
    UNIMPLEMENTED = -4,
};

struct reader {
    MIDIObjectRef host;
    MIDIClientRef client;
    int destination;
    uint32_t proc, refcon, block;
    uint32_t list, list_size;
    pthread_mutex_t lock;
    struct reader *next;
};

struct client {
    MIDIClientRef host;
    uint32_t proc, refcon, block;
    uint32_t message;
    struct client *next;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct reader *readers;
static struct client *clients;

static void attach(void)
{
    if (!gthread_current()) gthread_attach_sized(512 * 1024);
}

static uint32_t guest_list_size(uint32_t list, uint32_t *packets_out)
{
    uint32_t count = gr32(list), at = list + G_LIST_HEADER;
    for (uint32_t k = 0; k < count; ++k) {
        if (!gmem_is_mapped(at, G_PACKET_HEADER)) break;
        uint32_t length = gr16(at + 8);
        if (!gmem_is_mapped(at + G_PACKET_HEADER, length)) break;
        at += G_PACKET_HEADER + length;
        if (packets_out) *packets_out = k + 1;
    }
    return at - list;
}

static MIDIPacketList *host_list(uint32_t list)
{
    uint32_t packets = 0;
    uint32_t bytes = guest_list_size(list, &packets);
    size_t room = sizeof(MIDIPacketList) + bytes + packets * 8 + 16;
    MIDIPacketList *out = calloc(1, room);
    if (!out) return NULL;
    MIDIPacket *p = &out->packet[0];
    uint32_t at = list + G_LIST_HEADER;
    for (uint32_t k = 0; k < packets; ++k) {
        uint32_t length = gr16(at + 8);
        p->timeStamp = s32_time_to_host(gr64(at));
        p->length = (UInt16)length;
        memcpy(p->data, g2h(at + G_PACKET_HEADER), length);
        at += G_PACKET_HEADER + length;
        p = MIDIPacketNext(p);
    }
    out->numPackets = packets;
    return out;
}

static uint32_t host_list_bytes(const MIDIPacketList *list)
{
    uint32_t bytes = G_LIST_HEADER;
    const MIDIPacket *p = &list->packet[0];
    for (UInt32 k = 0; k < list->numPackets; ++k) {
        bytes += G_PACKET_HEADER + p->length;
        p = MIDIPacketNext(p);
    }
    return bytes;
}

static uint32_t guest_list(struct reader *r, const MIDIPacketList *list)
{
    uint32_t bytes = host_list_bytes(list);
    if (r->list_size < bytes) {
        if (r->list) gfree(r->list);
        r->list_size = (bytes + 1023) & ~1023u;
        r->list = gmalloc(r->list_size);
        if (!r->list) r->list_size = 0;
    }
    if (!r->list) return 0;
    gw32(r->list, list->numPackets);
    uint32_t at = r->list + G_LIST_HEADER;
    const MIDIPacket *p = &list->packet[0];
    for (UInt32 k = 0; k < list->numPackets; ++k) {
        uint64_t stamp = s32_time_to_guest(p->timeStamp);
        memcpy(g2h(at), &stamp, 8);
        gw16(at + 8, p->length);
        memcpy(g2h(at + G_PACKET_HEADER), p->data, p->length);
        at += G_PACKET_HEADER + p->length;
        p = MIDIPacketNext(p);
    }
    return r->list;
}

static uint32_t refcon_to_guest(void *refcon)
{
    uintptr_t v = (uintptr_t)refcon;
    return v <= 0xffffffffu ? (uint32_t)v : 0;
}

static void deliver(struct reader *r, const MIDIPacketList *list, void *connection)
{
    attach();
    pthread_mutex_lock(&r->lock);
    uint32_t guest = guest_list(r, list);
    if (guest && r->proc) {
        const uint32_t from = refcon_to_guest(connection);
        uint32_t args[3] = {r->block ? r->block : guest, r->block ? guest : r->refcon, from};
        audio_guest_call(r->proc, args, 3);
    }
    pthread_mutex_unlock(&r->lock);
}

static void read_trampoline(const MIDIPacketList *list, void *refcon, void *connection)
{
    deliver(refcon, list, connection);
}

static struct reader *new_reader(uint32_t proc, uint32_t refcon, int destination)
{
    struct reader *r = calloc(1, sizeof(*r));
    if (!r) return NULL;
    r->proc = proc;
    r->refcon = refcon;
    r->destination = destination;
    pthread_mutex_init(&r->lock, NULL);
    return r;
}

static void keep_reader(struct reader *r)
{
    pthread_mutex_lock(&lock);
    r->next = readers;
    readers = r;
    pthread_mutex_unlock(&lock);
}

static struct reader *own_destination(MIDIEndpointRef endpoint)
{
    pthread_mutex_lock(&lock);
    struct reader *r = readers;
    while (r && !(r->destination && r->host == endpoint)) r = r->next;
    pthread_mutex_unlock(&lock);
    return r;
}

static void notify_trampoline(const MIDINotification *message, void *refcon)
{
    struct client *k = refcon;
    if (!k->proc || !message) return;
    attach();
    uint8_t body[24];
    uint32_t size = 8;
    memset(body, 0, sizeof(body));
    memcpy(body, &message->messageID, 4);
    switch (message->messageID) {
    case kMIDIMsgObjectAdded:
    case kMIDIMsgObjectRemoved:
        size = 24;
        memcpy(body + 8, (const uint8_t *)message + 8, 16);
        break;
    case kMIDIMsgPropertyChanged: {
        const MIDIObjectPropertyChangeNotification *n = (const void *)message;
        uint32_t name = audio_guest_cf(n->propertyName);
        size = 20;
        memcpy(body + 8, &n->object, 4);
        memcpy(body + 12, &n->objectType, 4);
        memcpy(body + 16, &name, 4);
        break;
    }
    case kMIDIMsgIOError:
        size = 16;
        memcpy(body + 8, (const uint8_t *)message + 8, 8);
        break;
    }
    memcpy(body + 4, &size, 4);
    uint32_t cell = gmalloc(sizeof(body));
    if (!cell) return;
    memcpy(g2h(cell), body, sizeof(body));
    uint32_t args[2] = {k->block ? k->block : cell, k->block ? cell : k->refcon};
    audio_guest_call(k->proc, args, 2);
    gfree(cell);
}

/* macOS starts its MIDI server on demand, and calls fail while it starts. */
OSStatus s32_midi_client(CFStringRef name, MIDINotifyProc proc, void *user, MIDIClientRef *out)
{
    OSStatus s = 0;
    for (int tries = 0; tries < 60; ++tries) {
        s = MIDIClientCreate(name, proc, user, out);
        if (s > MIG_TYPE_ERROR || s < MIG_SERVER_DIED) break;
        usleep(50000);
    }
    return s;
}

/* a block takes the place of a procedure and of what the procedure gets back; a program may give neither */
static void create_client(struct gcall *c, uint32_t proc, uint32_t refcon, uint32_t block, uint32_t out)
{
    struct client *k = calloc(1, sizeof(*k));
    if (!k || !out) {
        free(k);
        R32(c, (uint32_t)kMIDIInvalidClient);
        return;
    }
    k->block = s32_block_copy(block);
    k->proc = k->block ? gr32(k->block + 12) : proc;
    k->refcon = refcon;
    OSStatus s = s32_midi_client((CFStringRef)audio_host_cf(A(c, 0)), k->proc ? notify_trampoline : NULL, k, &k->host);
    if (s) {
        s32_block_release(k->block);
        free(k);
        gw32(out, 0);
        R32(c, (uint32_t)s);
        return;
    }
    pthread_mutex_lock(&lock);
    k->next = clients;
    clients = k;
    pthread_mutex_unlock(&lock);
    gw32(out, k->host);
    R32(c, 0);
}

BRIDGE(b_MIDIClientCreate) { create_client(c, A(c, 1), A(c, 2), 0, A(c, 3)); }
BRIDGE(b_MIDIClientCreateWithBlock) { create_client(c, 0, 0, A(c, 2), A(c, 1)); }

static void create_reader(struct gcall *c, int destination, uint32_t proc, uint32_t refcon, uint32_t block, uint32_t out)
{
    if (!out) {
        R32(c, (uint32_t)kMIDIUnknownEndpoint);
        return;
    }
    block = s32_block_copy(block);
    struct reader *r = new_reader(block ? gr32(block + 12) : proc, refcon, destination);
    if (!r) {
        R32(c, (uint32_t)kMIDIMessageSendErr);
        return;
    }
    r->block = block;
    CFStringRef name = (CFStringRef)audio_host_cf(A(c, 1));
    OSStatus s = destination ? MIDIDestinationCreate(A(c, 0), name, read_trampoline, r, &r->host)
                             : MIDIInputPortCreate(A(c, 0), name, read_trampoline, r, &r->host);
    if (s) {
        pthread_mutex_destroy(&r->lock);
        s32_block_release(block);
        free(r);
        gw32(out, 0);
        R32(c, (uint32_t)s);
        return;
    }
    r->client = A(c, 0);
    keep_reader(r);
    gw32(out, r->host);
    R32(c, 0);
}

static void forget_readers(MIDIObjectRef object, MIDIClientRef client)
{
    pthread_mutex_lock(&lock);
    for (struct reader **p = &readers; *p;) {
        struct reader *r = *p;
        if ((object && r->host == object) || (client && r->client == client)) {
            *p = r->next;
            r->proc = 0;
        } else {
            p = &r->next;
        }
    }
    pthread_mutex_unlock(&lock);
}

BRIDGE(b_MIDIPortDispose)
{
    OSStatus s = MIDIPortDispose(A(c, 0));
    if (!s) forget_readers(A(c, 0), 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_MIDIEndpointDispose)
{
    OSStatus s = MIDIEndpointDispose(A(c, 0));
    if (!s) forget_readers(A(c, 0), 0);
    R32(c, (uint32_t)s);
}

BRIDGE(b_MIDIClientDispose)
{
    OSStatus s = MIDIClientDispose(A(c, 0));
    if (!s) forget_readers(0, A(c, 0));
    R32(c, (uint32_t)s);
}

BRIDGE(b_MIDIInputPortCreate) { create_reader(c, 0, A(c, 2), A(c, 3), 0, A(c, 4)); }
BRIDGE(b_MIDIDestinationCreate) { create_reader(c, 1, A(c, 2), A(c, 3), 0, A(c, 4)); }
BRIDGE(b_MIDIInputPortCreateWithBlock) { create_reader(c, 0, 0, 0, A(c, 3), A(c, 2)); }
BRIDGE(b_MIDIDestinationCreateWithBlock) { create_reader(c, 1, 0, 0, A(c, 3), A(c, 2)); }

BRIDGE(b_MIDIPortConnectSource)
{
    R32(c, (uint32_t)MIDIPortConnectSource(A(c, 0), A(c, 1), (void *)(uintptr_t)A(c, 2)));
}

BRIDGE(b_MIDIEndpointSetRefCons)
{
    R32(c, (uint32_t)MIDIEndpointSetRefCons(A(c, 0), (void *)(uintptr_t)A(c, 1), (void *)(uintptr_t)A(c, 2)));
}

BRIDGE(b_MIDIEndpointGetRefCons)
{
    void *one = NULL, *two = NULL;
    OSStatus s = MIDIEndpointGetRefCons(A(c, 0), &one, &two);
    if (!s && A(c, 1)) gw32(A(c, 1), refcon_to_guest(one));
    if (!s && A(c, 2)) gw32(A(c, 2), refcon_to_guest(two));
    R32(c, (uint32_t)s);
}

BRIDGE(b_MIDIPacketListInit)
{
    uint32_t list = A(c, 0);
    if (!list) {
        R32(c, 0);
        return;
    }
    gw32(list, 0);
    R32(c, list + G_LIST_HEADER);
}

static int channel_message(uint8_t status) { return status >= 0x80 && status < 0xf0; }

BRIDGE(b_MIDIPacketListAdd)
{
    uint32_t list = A(c, 0), size = A(c, 1), current = A(c, 2), bytes = A(c, 5), data = A(c, 6);
    uint64_t time = (uint64_t)A(c, 3) | ((uint64_t)A(c, 4) << 32);
    if (!list || !current || (bytes && !data)) {
        R32(c, 0);
        return;
    }
    uint32_t end = list + size;
    uint32_t count = gr32(list);
    if (count && gr64(current) == time) {
        uint32_t length = gr16(current + 8);
        if (!length || (channel_message(gr8(current + G_PACKET_HEADER)) && data && channel_message(gr8(data)) &&
                        length + bytes <= G_MAX_PACKET)) {
            uint32_t at = current + G_PACKET_HEADER + length;
            if (at + bytes > end) {
                R32(c, 0);
                return;
            }
            memmove(g2h(at), g2h(data), bytes);
            gw16(current + 8, (uint16_t)(length + bytes));
            R32(c, current);
            return;
        }
    }
    uint32_t packet = count ? current + G_PACKET_HEADER + gr16(current + 8) : list + G_LIST_HEADER;
    if (bytes > G_MAX_PACKET || packet + G_PACKET_HEADER + bytes > end) {
        R32(c, 0);
        return;
    }
    memcpy(g2h(packet), &time, 8);
    gw16(packet + 8, (uint16_t)bytes);
    memmove(g2h(packet + G_PACKET_HEADER), g2h(data), bytes);
    gw32(list, count + 1);
    R32(c, packet);
}

static dispatch_queue_t loopback_queue(void)
{
    static dispatch_queue_t queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        queue = dispatch_queue_create("32silicon.midi.loopback", NULL);
    });
    return queue;
}

BRIDGE(b_MIDISend)
{
    if (!A(c, 2)) {
        R32(c, (uint32_t)kMIDIMessageSendErr);
        return;
    }
    MIDIPacketList *list = host_list(A(c, 2));
    if (!list) {
        R32(c, (uint32_t)kMIDIMessageSendErr);
        return;
    }
    if (s32_muted()) {
        struct reader *r = own_destination(A(c, 1));
        if (r) {
            dispatch_async(loopback_queue(), ^{
                deliver(r, list, NULL);
                free(list);
            });
        } else {
            free(list);
        }
        R32(c, 0);
        return;
    }
    OSStatus s = MIDISend(A(c, 0), A(c, 1), list);
    free(list);
    R32(c, (uint32_t)s);
}

BRIDGE(b_MIDIReceived)
{
    if (s32_muted()) {
        R32(c, 0);
        return;
    }
    MIDIPacketList *list = A(c, 1) ? host_list(A(c, 1)) : NULL;
    if (!list) {
        R32(c, (uint32_t)kMIDIMessageSendErr);
        return;
    }
    OSStatus s = MIDIReceived(A(c, 0), list);
    free(list);
    R32(c, (uint32_t)s);
}

struct sysex {
    MIDISysexSendRequest host;
    uint32_t guest;
    uint32_t proc;
};

static void finish_sysex(uint32_t request, uint32_t remaining, uint32_t proc)
{
    gw32(request + 8, remaining);
    gw8(request + 12, 1);
    if (proc) {
        attach();
        uint32_t args[1] = {request};
        audio_guest_call(proc, args, 1);
    }
}

static void sysex_done(MIDISysexSendRequest *request)
{
    struct sysex *x = (struct sysex *)request;
    finish_sysex(x->guest, request->bytesToSend, x->proc);
    free(x);
}

BRIDGE(b_MIDISendSysex)
{
    uint32_t request = A(c, 0);
    if (!request || !gmem_is_mapped(request, G_SYSEX_REQUEST)) {
        R32(c, (uint32_t)kMIDIMessageSendErr);
        return;
    }
    uint32_t data = gr32(request + 4), bytes = gr32(request + 8), proc = gr32(request + 16);
    if (bytes && !gmem_is_mapped(data, bytes)) {
        R32(c, (uint32_t)kMIDIMessageSendErr);
        return;
    }
    if (gmem_share_hook) gmem_share_hook();
    if (s32_muted()) {
        struct reader *r = own_destination(gr32(request));
        MIDIPacketList *list = NULL;
        if (r && bytes) {
            list = calloc(1, sizeof(MIDIPacketList) + bytes + 16);
            if (list) {
                list->numPackets = 1;
                list->packet[0].timeStamp = 0;
                list->packet[0].length = (UInt16)(bytes < G_MAX_PACKET ? bytes : G_MAX_PACKET);
                memcpy(list->packet[0].data, g2h(data), list->packet[0].length);
            }
        }
        dispatch_async(loopback_queue(), ^{
            if (list) {
                deliver(r, list, NULL);
                free(list);
            }
            finish_sysex(request, 0, proc);
        });
        R32(c, 0);
        return;
    }
    struct sysex *x = calloc(1, sizeof(*x));
    if (!x) {
        R32(c, (uint32_t)kMIDIMessageSendErr);
        return;
    }
    x->guest = request;
    x->proc = proc;
    x->host.destination = gr32(request);
    x->host.data = g2h(data);
    x->host.bytesToSend = bytes;
    x->host.complete = (Boolean)gr8(request + 12);
    x->host.completionProc = sysex_done;
    x->host.completionRefCon = x;
    OSStatus s = MIDISendSysex(&x->host);
    if (s) free(x);
    R32(c, (uint32_t)s);
}

BRIDGE(b_MIDIDeviceCreate)
{
    if (A(c, 0)) {
        R32(c, (uint32_t)kAudio_ParamError);
        return;
    }
    MIDIDeviceRef device = 0;
    OSStatus s = MIDIDeviceCreate(NULL, (CFStringRef)audio_host_cf(A(c, 1)), (CFStringRef)audio_host_cf(A(c, 2)),
                                  (CFStringRef)audio_host_cf(A(c, 3)), &device);
    if (A(c, 4)) gw32(A(c, 4), s ? 0 : device);
    R32(c, (uint32_t)s);
}

BRIDGE(b_MIDIDriverEnableMonitoring) { R32(c, (uint32_t)kAudio_ParamError); }
BRIDGE(b_MIDIGetDriverDeviceList) { R32(c, 0); }

BRIDGE(b_MIDIRestart) { R32(c, s32_headless() || s32_muted() ? 0 : (uint32_t)MIDIRestart()); }
BRIDGE(b_MIDIUnknownDevice) { R32(c, (uint32_t)kAudio_ParamError); }
BRIDGE(b_MIDIUnimplemented) { R32(c, (uint32_t)UNIMPLEMENTED); }

static const struct bridge_def defs[] = {
    BFN("_MIDIClientCreate", b_MIDIClientCreate),
    BFN("_MIDIClientCreateWithBlock", b_MIDIClientCreateWithBlock),
    BFN("_MIDIInputPortCreateWithBlock", b_MIDIInputPortCreateWithBlock),
    BFN("_MIDIDestinationCreateWithBlock", b_MIDIDestinationCreateWithBlock),
    BFN("_MIDIInputPortCreate", b_MIDIInputPortCreate),
    BFN("_MIDIDestinationCreate", b_MIDIDestinationCreate),
    BFN("_MIDIPortConnectSource", b_MIDIPortConnectSource),
    BFN("_MIDIPortDispose", b_MIDIPortDispose),
    BFN("_MIDIEndpointDispose", b_MIDIEndpointDispose),
    BFN("_MIDIClientDispose", b_MIDIClientDispose),
    BFN("_MIDIEndpointSetRefCons", b_MIDIEndpointSetRefCons),
    BFN("_MIDIEndpointGetRefCons", b_MIDIEndpointGetRefCons),
    BFN("_MIDIPacketListInit", b_MIDIPacketListInit),
    BFN("_MIDIPacketListAdd", b_MIDIPacketListAdd),
    BFN("_MIDISend", b_MIDISend),
    BFN("_MIDIReceived", b_MIDIReceived),
    BFN("_MIDISendSysex", b_MIDISendSysex),
    BFN("_MIDIDeviceCreate", b_MIDIDeviceCreate),
    BFN("_MIDIDriverEnableMonitoring", b_MIDIDriverEnableMonitoring),
    BFN("_MIDIGetDriverDeviceList", b_MIDIGetDriverDeviceList),
    BFN("_MIDIRestart", b_MIDIRestart),
    BFN("_MIDISetSerialPortOwner", b_MIDIUnimplemented),
    BFN("_MIDISetupAddDevice", b_MIDIUnknownDevice),
    BFN("_MIDISetupAddExternalDevice", b_MIDIUnknownDevice),
    BFN("_MIDISetupInstall", b_MIDIUnimplemented),
    BFN("_MIDISetupRemoveDevice", b_MIDIUnknownDevice),
    BFN("_MIDISetupRemoveExternalDevice", b_MIDIUnknownDevice),
};

void bridge_midi_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
