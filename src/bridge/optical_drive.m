/* The interfaces of SCSITaskLib.h to the drive in which the program finds a mounted disc image (iokit_registry.m). */

#include <CoreFoundation/CoreFoundation.h>
#include <limits.h>
#include <pthread.h>
#include <stdlib.h>

#include "bridge.h"
#include "cf.h"
#include "disc_drive.h"
#include "iokit.h"
#include "../log.h"

enum { NO_INTERFACE = (int32_t)0x80000004, COMMAND_ROOM = 16, NO_STATUS = 0xFF, COMPLETE = 2, ENDED = 4, FROM_DRIVE = 2 };

struct task {
    unsigned refs;
    uint32_t guest;
    struct drive *of;
    uint8_t command[COMMAND_ROOM], command_length;
    uint32_t *pieces, piece_count, attribute, timeout, callback, refcon, sense, sense_length, direction;
    struct disc_answer answer;
    int ended;
    struct task *next;
};

struct drive {
    unsigned refs;
    uint32_t base, mmc, scsi;
    struct disc disc;
    int exclusive;
    CFRunLoopRef loop;
    struct task *tasks;
    struct drive *next;
};

static pthread_mutex_t lock = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static struct drive *drives;

static const uint8_t ids[][16] = {
    {0, 0, 0, 0, 0, 0, 0, 0, 0xC0, 0, 0, 0, 0, 0, 0, 0x46},
    {0xC2, 0x44, 0xE8, 0x58, 0x10, 0x9C, 0x11, 0xD4, 0x91, 0xD4, 0x00, 0x50, 0xE4, 0xC6, 0x42, 0x6F},
    {0x97, 0xAB, 0xCF, 0x2C, 0x23, 0xCC, 0x11, 0xD5, 0xA0, 0xE8, 0x00, 0x30, 0x65, 0x70, 0x48, 0x66},
    {0x7D, 0x66, 0x67, 0x8E, 0x08, 0xA2, 0x11, 0xD5, 0xA1, 0xB8, 0x00, 0x30, 0x65, 0x7D, 0x05, 0x2A},
    {0x1F, 0x65, 0x11, 0x06, 0x23, 0xCC, 0x11, 0xD5, 0xBB, 0xDB, 0x00, 0x30, 0x65, 0x70, 0x48, 0x66},
    {0x1B, 0xBC, 0x41, 0x32, 0x08, 0xA5, 0x11, 0xD5, 0x90, 0xED, 0x00, 0x30, 0x65, 0x7D, 0x05, 0x2A},
    {0x0B, 0x85, 0xB6, 0x3C, 0x46, 0x2E, 0x11, 0xD5, 0xA9, 0xD6, 0x00, 0x30, 0x65, 0x70, 0x48, 0x66},
};
enum { UNKNOWN, PLUG_IN, MMC_TYPE, SCSI_TYPE, MMC, SCSI, TASK, NO_ID };

static int id_of(const void *bytes)
{
    int k = 0;
    while (k < NO_ID && memcmp(bytes, ids[k], sizeof(ids[k]))) ++k;
    return k;
}

static int id_of_object(uint32_t guest)
{
    CFTypeRef id = guest ? s32_cf_from_guest(guest) : NULL;
    if (!id || CFGetTypeID(id) != CFUUIDGetTypeID()) return NO_ID;
    CFUUIDBytes bytes = CFUUIDGetUUIDBytes(id);
    return id_of(&bytes);
}

static struct drive *drive_at(uint32_t guest)
{
    struct drive *d = guest ? drives : NULL;
    while (d && guest != d->base && guest != d->mmc && guest != d->scsi) d = d->next;
    return d;
}

static struct task *task_at(uint32_t guest)
{
    for (struct drive *d = guest ? drives : NULL; d; d = d->next)
        for (struct task *t = d->tasks; t; t = t->next)
            if (t->guest == guest) return t;
    return NULL;
}

static void let_go(struct drive *d)
{
    if (d->refs) return;
    struct drive **at = &drives;
    while (*at != d) at = &(*at)->next;
    *at = d->next;
    disc_close(&d->disc);
    gfree(d->base), gfree(d->mmc), gfree(d->scsi);
    if (d->loop) CFRelease(d->loop);
    free(d);
}

#define LEAVE(value)                                                                                                             \
    do {                                                                                                                         \
        uint32_t result_ = (uint32_t)(value);                                                                                    \
        pthread_mutex_unlock(&lock);                                                                                             \
        R32(c, result_);                                                                                                         \
        return;                                                                                                                  \
    } while (0)
#define FIND(type, name, otherwise)                                                                                              \
    pthread_mutex_lock(&lock);                                                                                                   \
    struct type *name = type##_at(A(c, 0));                                                                                      \
    if (!name) LEAVE(otherwise)
#define DRIVE(otherwise) FIND(drive, d, otherwise)
#define WITH_TASK(otherwise) FIND(task, t, otherwise)

BRIDGE(b_query)
{
    int id = id_of(&c->args[1]);
    DRIVE(NO_INTERFACE);
    uint32_t found = id == UNKNOWN || id == PLUG_IN ? d->base : id == MMC ? d->mmc : id == SCSI ? d->scsi : 0;
    if (found) ++d->refs;
    if (A(c, 5)) gw32(A(c, 5), found);
    LEAVE(found ? 0 : NO_INTERFACE);
}

BRIDGE(b_add_ref)
{
    DRIVE(0);
    LEAVE(++d->refs);
}

BRIDGE(b_release)
{
    DRIVE(0);
    unsigned left = --d->refs;
    let_go(d);
    LEAVE(left);
}

BRIDGE(b_success) { R32(c, kIOReturnSuccess); }

/* The commands of MMCDeviceInterface. The last two arguments are the task's status and its sense data. */

static void run(struct gcall *c, const uint8_t *command, uint32_t data, uint32_t length, unsigned status)
{
    struct disc_answer answer;
    DRIVE(kIOReturnNoDevice);
    disc_command(&d->disc, command, data ? g2h(data) : NULL, length, &answer);
    if (A(c, status)) gw32(A(c, status), answer.status);
    if (A(c, status + 1) && answer.status) memcpy(AP(c, status + 1), answer.sense, SENSE_LENGTH);
    s32_debug("disc drive: command %02x, %u of %u bytes, status %u, sense %x %02x%02x", command[0], answer.moved, length, answer.status,
              answer.sense[2], answer.sense[12], answer.sense[13]);
    LEAVE(kIOReturnSuccess);
}

#define B(k) ((uint8_t)A(c, k))
#define HIGH(k) ((uint8_t)(A(c, k) >> 8))
#define WORD(k) (uint8_t)(A(c, k) >> 24), (uint8_t)(A(c, k) >> 16), HIGH(k), B(k)
#define COMMAND(...) (const uint8_t[COMMAND_ROOM]){__VA_ARGS__}

BRIDGE(b_inquiry) { run(c, COMMAND(0x12, 0, 0, HIGH(2), B(2)), A(c, 1), A(c, 2), 3); }
BRIDGE(b_ready) { run(c, COMMAND(0x00), 0, 0, 1); }
BRIDGE(b_performance)
{
    run(c, COMMAND(0xAC, (uint8_t)((B(1) & 3) << 3 | (B(2) & 1) << 2 | (B(3) & 3)), WORD(4), 0, 0, HIGH(5), B(5)), A(c, 6), A(c, 7) & 0xFFFF, 8);
}
BRIDGE(b_configuration) { run(c, COMMAND(0x46, B(1) & 3, HIGH(2), B(2), 0, 0, 0, HIGH(4), B(4)), A(c, 3), A(c, 4) & 0xFFFF, 5); }
BRIDGE(b_mode_sense)
{
    run(c, COMMAND(0x5A, (uint8_t)((B(1) & 1) << 4 | (B(2) & 1) << 3), (uint8_t)((B(3) & 3) << 6 | (B(4) & 63)), 0, 0, 0, 0, HIGH(6), B(6)), A(c, 5),
        A(c, 6) & 0xFFFF, 7);
}
BRIDGE(b_write_parameters) { run(c, COMMAND(0x55, 0x10, 0, 0, 0, 0, 0, 0, B(2)), A(c, 1), B(2), 3); }
BRIDGE(b_tray)
{
    DRIVE(kIOReturnNoDevice);
    if (A(c, 1)) gw8(A(c, 1), 0);
    LEAVE(kIOReturnSuccess);
}
BRIDGE(b_set_tray) { R32(c, (uint32_t)(B(1) & 1 ? kIOReturnNotPermitted : kIOReturnSuccess)); }
BRIDGE(b_contents) { run(c, COMMAND(0x43, (uint8_t)((B(1) & 1) << 1), B(2) & 15, 0, 0, 0, B(3), HIGH(5), B(5)), A(c, 4), A(c, 5) & 0xFFFF, 6); }
BRIDGE(b_disc) { run(c, COMMAND(0x51, 0, 0, 0, 0, 0, 0, HIGH(2), B(2)), A(c, 1), A(c, 2) & 0xFFFF, 3); }
BRIDGE(b_disc_2) { run(c, COMMAND(0x51, B(1) & 7, 0, 0, 0, 0, 0, HIGH(3), B(3)), A(c, 2), A(c, 3) & 0xFFFF, 4); }
BRIDGE(b_track) { run(c, COMMAND(0x52, B(1) & 3, WORD(2), 0, HIGH(4), B(4)), A(c, 3), A(c, 4) & 0xFFFF, 5); }
BRIDGE(b_track_2) { run(c, COMMAND(0x52, (uint8_t)((B(1) & 1) << 2 | (B(2) & 3)), WORD(3), 0, HIGH(5), B(5)), A(c, 4), A(c, 5) & 0xFFFF, 6); }
BRIDGE(b_dvd_structure) { run(c, COMMAND(0xAD, 0, WORD(1), B(2), B(3), HIGH(5), B(5)), A(c, 4), A(c, 5) & 0xFFFF, 6); }
BRIDGE(b_disc_structure) { run(c, COMMAND(0xAD, B(1) & 15, WORD(2), B(3), B(4), HIGH(6), B(6)), A(c, 5), A(c, 6) & 0xFFFF, 7); }
BRIDGE(b_performance_2) { run(c, COMMAND(0xAC, B(1) & 31, WORD(2), 0, 0, HIGH(3), B(3), B(4)), A(c, 5), A(c, 6) & 0xFFFF, 7); }
BRIDGE(b_speed) { run(c, COMMAND(0xBB, 0, HIGH(1), B(1), HIGH(2), B(2)), 0, 0, 3); }
BRIDGE(b_capacities) { run(c, COMMAND(0x23, 0, 0, 0, 0, 0, 0, HIGH(2), B(2)), A(c, 1), A(c, 2) & 0xFFFF, 3); }
BRIDGE(b_streaming) { run(c, COMMAND(0xB6, 0, 0, 0, 0, 0, 0, 0, B(1), HIGH(3), B(3)), A(c, 2), A(c, 3) & 0xFFFF, 4); }

/* SCSITaskDeviceInterface. Nothing writes to the disc, so a program has it for itself while it is mounted too. */

BRIDGE(b_available)
{
    DRIVE(0);
    LEAVE(!d->exclusive);
}

BRIDGE(b_obtain)
{
    DRIVE(kIOReturnNoDevice);
    if (d->exclusive) LEAVE(kIOReturnExclusiveAccess);
    d->exclusive = 1;
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_give_back)
{
    DRIVE(kIOReturnNoDevice);
    d->exclusive = 0;
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_listen)
{
    CFRunLoopRef loop = A(c, 1) ? (CFRunLoopRef)s32_cf_from_guest(A(c, 1)) : NULL;
    DRIVE(kIOReturnNoDevice);
    if (loop) CFRetain(loop);
    if (d->loop) CFRelease(d->loop);
    d->loop = loop;
    LEAVE(loop ? kIOReturnSuccess : kIOReturnBadArgument);
}

BRIDGE(b_stop_listening)
{
    DRIVE(0);
    if (d->loop) CFRelease(d->loop);
    d->loop = NULL;
    LEAVE(0);
}

/* SCSITaskInterface */

BRIDGE(b_task_query)
{
    int id = id_of(&c->args[1]);
    WITH_TASK(NO_INTERFACE);
    uint32_t found = id == UNKNOWN || id == TASK ? t->guest : 0;
    if (found) ++t->refs;
    if (A(c, 5)) gw32(A(c, 5), found);
    LEAVE(found ? 0 : NO_INTERFACE);
}

BRIDGE(b_task_add_ref)
{
    WITH_TASK(0);
    LEAVE(++t->refs);
}

static unsigned drop_task(struct task *t)
{
    unsigned left = --t->refs;
    if (left) return left;
    struct drive *d = t->of;
    struct task **at = &d->tasks;
    while (*at != t) at = &(*at)->next;
    *at = t->next;
    gfree(t->guest);
    free(t->pieces);
    free(t);
    --d->refs;
    let_go(d);
    return 0;
}

BRIDGE(b_task_release)
{
    WITH_TASK(0);
    LEAVE(drop_task(t));
}

BRIDGE(b_task_active)
{
    WITH_TASK(0);
    LEAVE(0);
}

BRIDGE(b_task_set_attribute)
{
    WITH_TASK(kIOReturnBadArgument);
    t->attribute = A(c, 1);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_task_attribute)
{
    WITH_TASK(kIOReturnBadArgument);
    if (A(c, 1)) gw32(A(c, 1), t->attribute);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_task_set_command)
{
    uint8_t length = B(2);
    WITH_TASK(kIOReturnBadArgument);
    if (!A(c, 1) || (length != 6 && length != 10 && length != 12 && length != 16)) LEAVE(kIOReturnBadArgument);
    memset(t->command, 0, sizeof(t->command));
    memcpy(t->command, AP(c, 1), length);
    t->command_length = length;
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_task_command_length)
{
    WITH_TASK(0);
    LEAVE(t->command_length);
}

BRIDGE(b_task_command)
{
    WITH_TASK(kIOReturnBadArgument);
    if (A(c, 1)) memcpy(AP(c, 1), t->command, t->command_length);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_task_set_pieces)
{
    WITH_TASK(kIOReturnBadArgument);
    uint32_t count = A(c, 1) ? B(2) : 0, *pieces = count ? malloc(8 * count) : NULL;
    if (count && !pieces) LEAVE(kIOReturnNoMemory);
    if (count) memcpy(pieces, AP(c, 1), 8 * count);
    free(t->pieces);
    t->pieces = pieces;
    t->piece_count = count;
    t->direction = B(5);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_task_set_timeout)
{
    WITH_TASK(kIOReturnBadArgument);
    t->timeout = A(c, 1);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_task_timeout)
{
    WITH_TASK(0);
    LEAVE(t->timeout);
}

BRIDGE(b_task_set_callback)
{
    WITH_TASK(kIOReturnBadArgument);
    t->callback = A(c, 1);
    t->refcon = A(c, 2);
    LEAVE(kIOReturnSuccess);
}

static IOReturn run_task(struct task *t)
{
    uint64_t length = 0;
    for (uint32_t k = 0; k < t->piece_count; ++k) length += t->pieces[2 * k + 1];
    if (!t->command_length || length > INT_MAX) return kIOReturnBadArgument;
    uint8_t *data = length ? calloc(1, (size_t)length) : NULL;
    if (length && !data) return kIOReturnNoMemory;
    disc_command(&t->of->disc, t->command, data, (uint32_t)length, &t->answer);
    uint32_t left = t->direction == FROM_DRIVE ? t->answer.moved : 0;
    for (uint32_t k = 0, from = 0; left; ++k) {
        uint32_t part = t->pieces[2 * k + 1] < left ? t->pieces[2 * k + 1] : left;
        memcpy(g2h(t->pieces[2 * k]), data + from, part);
        from += part, left -= part;
    }
    free(data);
    t->ended = 1;
    if (t->sense && t->answer.status) memcpy(g2h(t->sense), t->answer.sense, t->sense_length < SENSE_LENGTH ? t->sense_length : SENSE_LENGTH);
    s32_debug("disc drive: task %02x %02x %02x%02x%02x%02x, %u of %llu bytes, status %u, sense %x %02x%02x", t->command[0], t->command[1], t->command[2],
              t->command[3], t->command[4], t->command[5], t->answer.moved, length, t->answer.status, t->answer.sense[2], t->answer.sense[12],
              t->answer.sense[13]);
    return kIOReturnSuccess;
}

BRIDGE(b_task_run)
{
    WITH_TASK(kIOReturnBadArgument);
    IOReturn r = run_task(t);
    if (r == kIOReturnSuccess) {
        if (A(c, 1) && t->answer.status) memcpy(AP(c, 1), t->answer.sense, SENSE_LENGTH);
        if (A(c, 2)) gw32(A(c, 2), t->answer.status);
        if (A(c, 3)) gw64(A(c, 3), t->answer.moved);
    }
    LEAVE(r);
}

BRIDGE(b_task_start)
{
    WITH_TASK(kIOReturnBadArgument);
    if (!t->of->loop) LEAVE(kIOReturnNotPermitted);
    IOReturn r = run_task(t);
    if (r == kIOReturnSuccess && t->callback) {
        uint32_t callback = t->callback, refcon = t->refcon, status = t->answer.status, moved = t->answer.moved;
        CFRunLoopPerformBlock(t->of->loop, kCFRunLoopCommonModes, ^{
            const uint32_t args[] = {COMPLETE, status, moved, 0, refcon};
            cpu_call(callback, args, 5);
        });
        CFRunLoopWakeUp(t->of->loop);
    }
    LEAVE(r);
}

BRIDGE(b_task_abort) { R32(c, kIOReturnSuccess); }

static void task_value(struct gcall *c, uint32_t (*value)(const struct task *t))
{
    WITH_TASK(kIOReturnBadArgument);
    if (A(c, 1)) gw32(A(c, 1), value(t));
    LEAVE(kIOReturnSuccess);
}

static uint32_t response_of(const struct task *t) { return t->ended ? COMPLETE : 0; }
static uint32_t state_of(const struct task *t) { return t->ended ? ENDED : 0; }
static uint32_t status_of(const struct task *t) { return t->ended ? t->answer.status : NO_STATUS; }
BRIDGE(b_task_response) { task_value(c, response_of); }
BRIDGE(b_task_state) { task_value(c, state_of); }
BRIDGE(b_task_status) { task_value(c, status_of); }

BRIDGE(b_task_moved)
{
    c->edx = 0;
    WITH_TASK(0);
    LEAVE(t->answer.moved);
}

BRIDGE(b_task_sense)
{
    WITH_TASK(kIOReturnBadArgument);
    if (A(c, 1)) memcpy(AP(c, 1), t->answer.sense, SENSE_LENGTH);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_task_set_sense)
{
    WITH_TASK(kIOReturnBadArgument);
    t->sense = A(c, 1);
    t->sense_length = B(2);
    LEAVE(kIOReturnSuccess);
}

BRIDGE(b_task_reset)
{
    WITH_TASK(kIOReturnBadArgument);
    free(t->pieces);
    struct task kept = {.refs = t->refs, .guest = t->guest, .of = t->of, .next = t->next};
    *t = kept;
    LEAVE(kIOReturnSuccess);
}

static const struct plugin_entry task_table[] = {
    {b_task_query, "QueryInterface"}, {b_task_add_ref, "AddRef"}, {b_task_release, "Release"}, {NULL, NULL},
    {b_task_active, "IsTaskActive"}, {b_task_set_attribute, "SetTaskAttribute"}, {b_task_attribute, "GetTaskAttribute"},
    {b_task_set_command, "SetCommandDescriptorBlock"}, {b_task_command_length, "GetCommandDescriptorBlockSize"},
    {b_task_command, "GetCommandDescriptorBlock"}, {b_task_set_pieces, "SetScatterGatherEntries"},
    {b_task_set_timeout, "SetTimeoutDuration"}, {b_task_timeout, "GetTimeoutDuration"},
    {b_task_set_callback, "SetTaskCompletionCallback"}, {b_task_start, "ExecuteTaskAsync"}, {b_task_run, "ExecuteTaskSync"},
    {b_task_abort, "AbortTask"}, {b_task_response, "GetSCSIServiceResponse"}, {b_task_state, "GetTaskState"},
    {b_task_status, "GetTaskStatus"}, {b_task_moved, "GetRealizedDataTransferCount"}, {b_task_sense, "GetAutoSenseData"},
    {b_task_set_sense, "SetAutoSenseDataBuffer"}, {b_task_reset, "ResetForNewTask"},
};

BRIDGE(b_make_task)
{
    DRIVE(0);
    struct task *t = calloc(1, sizeof(*t));
    if (!t) LEAVE(0);
    t->refs = 1;
    t->of = d;
    t->guest = INTERFACE(task_table);
    t->next = d->tasks;
    d->tasks = t;
    ++d->refs;
    LEAVE(t->guest);
}

static const struct plugin_entry scsi_table[] = {
    {b_query, "QueryInterface"}, {b_add_ref, "AddRef"}, {b_release, "Release"}, {NULL, NULL},
    {b_available, "IsExclusiveAccessAvailable"}, {b_listen, "AddCallbackDispatcherToRunLoop"},
    {b_stop_listening, "RemoveCallbackDispatcherFromRunLoop"}, {b_obtain, "ObtainExclusiveAccess"},
    {b_give_back, "ReleaseExclusiveAccess"}, {b_make_task, "CreateSCSITask"},
};

BRIDGE(b_scsi_interface)
{
    DRIVE(0);
    ++d->refs;
    LEAVE(d->scsi);
}

static const struct plugin_entry mmc_table[] = {
    {b_query, "QueryInterface"}, {b_add_ref, "AddRef"}, {b_release, "Release"}, {NULL, NULL}, {b_inquiry, "Inquiry"},
    {b_ready, "TestUnitReady"}, {b_performance, "GetPerformance"}, {b_configuration, "GetConfiguration"}, {b_mode_sense, "ModeSense10"},
    {b_write_parameters, "SetWriteParametersModePage"}, {b_tray, "GetTrayState"}, {b_set_tray, "SetTrayState"},
    {b_contents, "ReadTableOfContents"}, {b_disc, "ReadDiscInformation"}, {b_track, "ReadTrackInformation"},
    {b_dvd_structure, "ReadDVDStructure"}, {b_scsi_interface, "GetSCSITaskDeviceInterface"}, {b_performance_2, "GetPerformanceV2"},
    {b_speed, "SetCDSpeed"}, {b_capacities, "ReadFormatCapacities"}, {b_disc_structure, "ReadDiscStructure"},
    {b_disc_2, "ReadDiscInformationV2"}, {b_track_2, "ReadTrackInformationV2"}, {b_streaming, "SetStreaming"},
};

static const struct plugin_entry base_table[] = {{b_query, "QueryInterface"}, {b_add_ref, "AddRef"}, {b_release, "Release"}, {NULL, NULL},
                                                 {b_success, "Probe"},        {b_success, "Start"},  {b_success, "Stop"}};

int optical_drive_plug_in(struct gcall *c)
{
    char device[PATH_MAX];
    uint64_t bytes;
    int type = id_of_object(A(c, 1));
    if ((type != MMC_TYPE && type != SCSI_TYPE) || !iokit_drive(A(c, 0), device, sizeof(device), &bytes)) return 0;
    if (!A(c, 3) || id_of_object(A(c, 2)) != PLUG_IN) {
        R32(c, (uint32_t)kIOReturnUnsupported);
        return 1;
    }
    gw32(A(c, 3), 0);
    struct drive *d = calloc(1, sizeof(*d));
    if (!d || !disc_open(&d->disc, device, bytes)) {
        s32_log_errno(device);
        free(d);
        R32(c, (uint32_t)kIOReturnNoResources);
        return 1;
    }
    d->refs = 1;
    pthread_mutex_lock(&lock);
    d->base = INTERFACE(base_table);
    d->mmc = INTERFACE(mmc_table);
    d->scsi = INTERFACE(scsi_table);
    d->next = drives;
    drives = d;
    pthread_mutex_unlock(&lock);
    gw32(A(c, 3), d->base);
    if (A(c, 4)) gw32(A(c, 4), 0);
    s32_debug("disc drive: a program opens %s, a %s of %u sectors", device, d->disc.dvd ? "DVD" : "CD", d->disc.sectors);
    R32(c, kIOReturnSuccess);
    return 1;
}

int optical_drive_let_go(uint32_t guest)
{
    pthread_mutex_lock(&lock);
    struct drive *d = drive_at(guest);
    if (d) {
        --d->refs;
        let_go(d);
    }
    pthread_mutex_unlock(&lock);
    return d != NULL;
}
