#include "audio.h"
#include "bridge.h"
#include "cf.h"
#include "handles.h"
#include "../gmem.h"

#include <CoreMedia/CoreMedia.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

_Static_assert(sizeof(CMTime) == 24, "CMTime matches the i386 layout");
_Static_assert(sizeof(CMTimeRange) == 48, "CMTimeRange matches the i386 layout");
_Static_assert(sizeof(AudioStreamPacketDescription) == 16, "AudioStreamPacketDescription matches the i386 layout");
_Static_assert(sizeof(AudioStreamBasicDescription) == 40, "AudioStreamBasicDescription matches the i386 layout");

static CMTime arg_time(struct gcall *c, unsigned i)
{
    CMTime t;
    memcpy(&t, &c->args[i], sizeof(t));
    return t;
}

static void return_struct(struct gcall *c, const void *value, size_t size)
{
    if (A(c, 0)) memcpy(g2h(A(c, 0)), value, size);
    c->pop = 4;
    R32(c, A(c, 0));
}

static void return_time(struct gcall *c, CMTime t) { return_struct(c, &t, sizeof(t)); }

BRIDGE(b_CMTimeMake) { return_time(c, CMTimeMake(AQ(c, 1), (int32_t)A(c, 3))); }
BRIDGE(b_CMTimeMakeWithSeconds) { return_time(c, CMTimeMakeWithSeconds(AD(c, 1), (int32_t)A(c, 3))); }
BRIDGE(b_CMTimeAdd) { return_time(c, CMTimeAdd(arg_time(c, 1), arg_time(c, 7))); }
BRIDGE(b_CMTimeSubtract) { return_time(c, CMTimeSubtract(arg_time(c, 1), arg_time(c, 7))); }
BRIDGE(b_CMTimeConvertScale) { return_time(c, CMTimeConvertScale(arg_time(c, 1), (int32_t)A(c, 7), A(c, 8))); }
BRIDGE(b_CMTimeGetSeconds) { RD(c, CMTimeGetSeconds(arg_time(c, 0))); }
BRIDGE(b_CMTimeCompare) { R32(c, (uint32_t)CMTimeCompare(arg_time(c, 0), arg_time(c, 6))); }

BRIDGE(b_CMTimeRangeMake)
{
    CMTimeRange r = CMTimeRangeMake(arg_time(c, 1), arg_time(c, 7));
    return_struct(c, &r, sizeof(r));
}

static CMSampleBufferRef sample_at(struct gcall *c, unsigned i)
{
    CFTypeRef object = CFA(c, i);
    return object && CFGetTypeID(object) == CMSampleBufferGetTypeID() ? (CMSampleBufferRef)object : NULL;
}

static CMBlockBufferRef block_at(struct gcall *c, unsigned i)
{
    CFTypeRef object = CFA(c, i);
    return object && CFGetTypeID(object) == CMBlockBufferGetTypeID() ? (CMBlockBufferRef)object : NULL;
}

static CMAudioFormatDescriptionRef audio_format_at(struct gcall *c, unsigned i)
{
    CFTypeRef object = CFA(c, i);
    if (!object || CFGetTypeID(object) != CMFormatDescriptionGetTypeID()) return NULL;
    return CMFormatDescriptionGetMediaType(object) == kCMMediaType_Audio ? (CMAudioFormatDescriptionRef)object : NULL;
}

BRIDGE(b_CMSampleBufferGetPresentationTimeStamp)
{
    CMSampleBufferRef sample = sample_at(c, 1);
    return_time(c, sample ? CMSampleBufferGetPresentationTimeStamp(sample) : kCMTimeInvalid);
}

BRIDGE(b_CMSampleBufferGetDuration)
{
    CMSampleBufferRef sample = sample_at(c, 1);
    return_time(c, sample ? CMSampleBufferGetDuration(sample) : kCMTimeInvalid);
}

BRIDGE(b_CMSampleBufferGetImageBuffer)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    RCF(c, sample ? CMSampleBufferGetImageBuffer(sample) : NULL);
}

BRIDGE(b_CMSampleBufferGetDataBuffer)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    RCF(c, sample ? CMSampleBufferGetDataBuffer(sample) : NULL);
}

BRIDGE(b_CMSampleBufferGetFormatDescription)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    RCF(c, sample ? CMSampleBufferGetFormatDescription(sample) : NULL);
}

BRIDGE(b_CMSampleBufferGetNumSamples)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    R32(c, sample ? (uint32_t)CMSampleBufferGetNumSamples(sample) : 0);
}

static uint32_t guest_copy(const void *bytes, size_t size, CFDataRef *keeper)
{
    CFAllocatorRef heap = cf_guest_allocator();
    void *copy = CFAllocatorAllocate(heap, size ? (CFIndex)size : 1, 0);
    if (!copy) return 0;
    memcpy(copy, bytes, size);
    *keeper = CFDataCreateWithBytesNoCopy(NULL, copy, (CFIndex)size, heap);
    return h2g(copy);
}

BRIDGE(b_CMSampleBufferGetAudioStreamPacketDescriptionsPtr)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    const AudioStreamPacketDescription *host = NULL;
    size_t size = 0;
    OSStatus status = sample ? CMSampleBufferGetAudioStreamPacketDescriptionsPtr(sample, &host, &size)
                             : kCMSampleBufferError_RequiredParameterMissing;
    uint32_t guest = 0;
    if (status == noErr && host && size) {
        CFDataRef kept = CMGetAttachment(sample, CFSTR("S32GuestPacketDescriptions"), NULL);
        if (kept && (size_t)CFDataGetLength(kept) == size) {
            guest = h2g(CFDataGetBytePtr(kept));
        } else {
            CFDataRef keeper = NULL;
            guest = guest_copy(host, size, &keeper);
            if (keeper) {
                CMSetAttachment(sample, CFSTR("S32GuestPacketDescriptions"), keeper, kCMAttachmentMode_ShouldNotPropagate);
                CFRelease(keeper);
            }
        }
    }
    if (A(c, 1) && !status) gw32(A(c, 1), guest);
    if (A(c, 2) && !status) gw32(A(c, 2), (uint32_t)size);
    R32(c, (uint32_t)status);
}

static pthread_mutex_t format_lock = PTHREAD_MUTEX_INITIALIZER;
static CFMutableDictionaryRef format_copies;

static uint32_t format_copy(CFTypeRef format, int which, const void *bytes, size_t size)
{
    if (!bytes) return 0;
    pthread_mutex_lock(&format_lock);
    if (!format_copies) format_copies = CFDictionaryCreateMutable(NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFMutableArrayRef pair = (CFMutableArrayRef)CFDictionaryGetValue(format_copies, format);
    if (!pair) {
        pair = CFArrayCreateMutable(NULL, 14, &kCFTypeArrayCallBacks);
        CFDataRef empty = CFDataCreate(NULL, NULL, 0);
        for (int k = 0; k < 14; ++k) CFArrayAppendValue(pair, empty);
        CFRelease(empty);
        CFDictionarySetValue(format_copies, format, pair);
        CFRelease(pair);
    }
    CFDataRef kept = CFArrayGetValueAtIndex(pair, which);
    uint32_t guest = 0;
    if ((size_t)CFDataGetLength(kept) == size && size) {
        guest = h2g(CFDataGetBytePtr(kept));
    } else {
        CFDataRef keeper = NULL;
        guest = guest_copy(bytes, size, &keeper);
        if (keeper) {
            CFArraySetValueAtIndex(pair, which, keeper);
            CFRelease(keeper);
        }
    }
    pthread_mutex_unlock(&format_lock);
    return guest;
}

BRIDGE(b_CMAudioFormatDescriptionGetStreamBasicDescription)
{
    CMAudioFormatDescriptionRef format = audio_format_at(c, 0);
    const AudioStreamBasicDescription *asbd = format ? CMAudioFormatDescriptionGetStreamBasicDescription(format) : NULL;
    R32(c, format_copy(format, 0, asbd, sizeof(*asbd)));
}

BRIDGE(b_CMAudioFormatDescriptionGetMagicCookie)
{
    CMAudioFormatDescriptionRef format = audio_format_at(c, 0);
    size_t size = 0;
    const void *cookie = format ? CMAudioFormatDescriptionGetMagicCookie(format, &size) : NULL;
    if (A(c, 1)) gw32(A(c, 1), cookie ? (uint32_t)size : 0);
    R32(c, cookie && size ? format_copy(format, 1, cookie, size) : 0);
}

BRIDGE(b_CMBlockBufferGetDataLength)
{
    CMBlockBufferRef block = block_at(c, 0);
    R32(c, block ? (uint32_t)CMBlockBufferGetDataLength(block) : 0);
}

BRIDGE(b_CMBlockBufferCopyDataBytes)
{
    CMBlockBufferRef block = block_at(c, 0);
    if (!block || !A(c, 3)) {
        R32(c, (uint32_t)kCMBlockBufferBadPointerParameterErr);
        return;
    }
    R32(c, (uint32_t)CMBlockBufferCopyDataBytes(block, A(c, 1), A(c, 2), g2h(A(c, 3))));
}

static void give(uint32_t out, OSStatus status, CFTypeRef object)
{
    if (out && !status) gw32(out, cf_give(object));
}

BRIDGE(b_CMBlockBufferCreateWithMemoryBlock)
{
    uint32_t memory = A(c, 1);
    CFAllocatorRef owner = memory ? cf_deallocator_in(A(c, 3)) : cf_guest_allocator();
    CMBlockBufferRef block = NULL;
    OSStatus status = !A(c, 8) || A(c, 4) ? kCMBlockBufferBadCustomBlockSourceErr
                                          : CMBlockBufferCreateWithMemoryBlock(NULL, memory ? g2h(memory) : NULL, A(c, 2), owner,
                                                                               NULL, A(c, 5), A(c, 6), A(c, 7), &block);
    give(A(c, 8), status, block);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMBlockBufferReplaceDataBytes)
{
    CMBlockBufferRef block = block_at(c, 1);
    R32(c, (uint32_t)(block && A(c, 0) ? CMBlockBufferReplaceDataBytes(g2h(A(c, 0)), block, A(c, 2), A(c, 3))
                                       : kCMBlockBufferBadPointerParameterErr));
}

BRIDGE(b_CMAudioFormatDescriptionCreate)
{
    CMAudioFormatDescriptionRef format = NULL;
    OSStatus status = !A(c, 1) || !A(c, 7)
                          ? kCMFormatDescriptionError_InvalidParameter
                          : CMAudioFormatDescriptionCreate(NULL, g2h(A(c, 1)), A(c, 2), A(c, 3) ? g2h(A(c, 3)) : NULL, A(c, 4),
                                                           A(c, 5) ? g2h(A(c, 5)) : NULL, CFA(c, 6), &format);
    give(A(c, 7), status, format);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMVideoFormatDescriptionCreateForImageBuffer)
{
    CMVideoFormatDescriptionRef format = NULL;
    CVImageBufferRef image = (CVImageBufferRef)CFA(c, 1);
    OSStatus status = image && A(c, 2) ? CMVideoFormatDescriptionCreateForImageBuffer(NULL, image, &format)
                                       : kCMFormatDescriptionError_InvalidParameter;
    give(A(c, 2), status, format);
    R32(c, (uint32_t)status);
}

_Static_assert(sizeof(CMSampleTimingInfo) == 72, "CMSampleTimingInfo matches the i386 layout");

BRIDGE(b_CMSampleBufferCreate)
{
    CMItemCount sizes = (int32_t)A(c, 9);
    size_t *each = sizes > 0 && A(c, 10) ? calloc((size_t)sizes, sizeof(*each)) : NULL;
    for (CMItemCount k = 0; each && k < sizes; ++k) each[k] = gr32(A(c, 10) + 4 * (uint32_t)k);
    CMSampleBufferRef sample = NULL;
    OSStatus status = !A(c, 11) || A(c, 3)
                          ? kCMSampleBufferError_RequiredParameterMissing
                          : CMSampleBufferCreate(NULL, block_at(c, 1), A(c, 2) & 0xff, NULL, NULL, (CMFormatDescriptionRef)CFA(c, 5),
                                                 (int32_t)A(c, 6), (int32_t)A(c, 7), A(c, 8) ? g2h(A(c, 8)) : NULL, sizes, each, &sample);
    free(each);
    give(A(c, 11), status, sample);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMSampleBufferCreateForImageBuffer)
{
    CMSampleBufferRef sample = NULL;
    CVImageBufferRef image = (CVImageBufferRef)CFA(c, 1);
    CMFormatDescriptionRef format = CFA(c, 5);
    OSStatus status = !A(c, 7) || !image || !format || !A(c, 6) || A(c, 3)
                          ? kCMSampleBufferError_RequiredParameterMissing
                          : CMSampleBufferCreateForImageBuffer(NULL, image, A(c, 2) & 0xff, NULL, NULL, format, g2h(A(c, 6)), &sample);
    give(A(c, 7), status, sample);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMAudioSampleBufferCreateWithPacketDescriptions)
{
    CMSampleBufferRef sample = NULL;
    CMFormatDescriptionRef format = CFA(c, 5);
    OSStatus status = !A(c, 14) || !format || A(c, 3)
                          ? kCMSampleBufferError_RequiredParameterMissing
                          : CMAudioSampleBufferCreateWithPacketDescriptions(NULL, block_at(c, 1), A(c, 2) & 0xff, NULL, NULL, format,
                                                                            (int32_t)A(c, 6), arg_time(c, 7),
                                                                            A(c, 13) ? g2h(A(c, 13)) : NULL, &sample);
    give(A(c, 14), status, sample);
    R32(c, (uint32_t)status);
}

/* Memory of a block buffer that the system allocated lies out of the program's reach, so such a buffer gets a copy
   of its bytes there, kept with it. */
static uint32_t bytes_in_reach(CMBlockBufferRef block)
{
    const size_t size = CMBlockBufferGetDataLength(block);
    CFDataRef kept = CMGetAttachment(block, CFSTR("S32GuestBytes"), NULL);
    if (kept && (size_t)CFDataGetLength(kept) == size) return h2g(CFDataGetBytePtr(kept));
    CFAllocatorRef heap = cf_guest_allocator();
    void *copy = CFAllocatorAllocate(heap, size ? (CFIndex)size : 1, 0);
    if (!copy) return 0;
    CMBlockBufferCopyDataBytes(block, 0, size, copy);
    CFDataRef keeper = CFDataCreateWithBytesNoCopy(NULL, copy, (CFIndex)size, heap);
    CMSetAttachment(block, CFSTR("S32GuestBytes"), keeper, kCMAttachmentMode_ShouldNotPropagate);
    CFRelease(keeper);
    return h2g(copy);
}

static OSStatus data_pointer(CMBlockBufferRef block, size_t offset, size_t *here, size_t *total, uint32_t *guest)
{
    char *host = NULL;
    OSStatus status = CMBlockBufferGetDataPointer(block, offset, here, total, &host);
    if (status) return status;
    if (h_in_guest(host)) {
        *guest = h2g(host);
        return noErr;
    }
    const uint32_t copy = bytes_in_reach(block);
    if (!copy) return kCMBlockBufferBlockAllocationFailedErr;
    *guest = copy + (uint32_t)offset;
    *here = *total - offset;
    return noErr;
}

BRIDGE(b_CMBlockBufferGetDataPointer)
{
    CMBlockBufferRef block = block_at(c, 0);
    size_t here = 0, total = 0;
    uint32_t guest = 0;
    const OSStatus status = block ? data_pointer(block, A(c, 1), &here, &total, &guest) : kCMBlockBufferBadPointerParameterErr;
    if (!status) {
        if (A(c, 2)) gw32(A(c, 2), (uint32_t)here);
        if (A(c, 3)) gw32(A(c, 3), (uint32_t)total);
        if (A(c, 4)) gw32(A(c, 4), guest);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMBlockBufferAccessDataBytes)
{
    CMBlockBufferRef block = block_at(c, 0);
    size_t here = 0, total = 0;
    uint32_t guest = 0;
    OSStatus status = block && A(c, 4) ? data_pointer(block, A(c, 1), &here, &total, &guest) : kCMBlockBufferBadPointerParameterErr;
    if (!status && here < A(c, 2)) {
        guest = A(c, 3);
        status = guest ? CMBlockBufferCopyDataBytes(block, A(c, 1), A(c, 2), g2h(guest)) : kCMBlockBufferBadPointerParameterErr;
    }
    if (!status) gw32(A(c, 4), guest);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMBlockBufferCreateContiguous)
{
    CMBlockBufferRef source = block_at(c, 1), block = NULL;
    const OSStatus status = !source || !A(c, 7) ? kCMBlockBufferBadPointerParameterErr
        : A(c, 3) ? kCMBlockBufferBadCustomBlockSourceErr
        : CMBlockBufferCreateContiguous(NULL, source, cf_guest_allocator(), NULL, A(c, 4), A(c, 5), A(c, 6), &block);
    give(A(c, 7), status, block);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMBlockBufferAppendMemoryBlock)
{
    CMBlockBufferRef block = block_at(c, 0);
    const uint32_t memory = A(c, 1);
    CFAllocatorRef owner = memory ? cf_deallocator_in(A(c, 3)) : cf_guest_allocator();
    R32(c, (uint32_t)(!block ? kCMBlockBufferBadPointerParameterErr
                      : A(c, 4) ? kCMBlockBufferBadCustomBlockSourceErr
                      : CMBlockBufferAppendMemoryBlock(block, memory ? g2h(memory) : NULL, A(c, 2), owner, NULL, A(c, 5), A(c, 6), A(c, 7))));
}

BRIDGE(b_CMSampleBufferGetSampleSizeArray)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    CMItemCount needed = 0;
    const CMItemCount room = A(c, 2) ? (int32_t)A(c, 1) : 0;
    OSStatus status = sample ? CMSampleBufferGetSampleSizeArray(sample, 0, NULL, &needed) : kCMSampleBufferError_RequiredParameterMissing;
    if (!status && room > 0) {
        size_t *sizes = calloc((size_t)room, sizeof(*sizes));
        status = CMSampleBufferGetSampleSizeArray(sample, room, sizes, NULL);
        for (CMItemCount k = 0; !status && k < room && k < needed; ++k) gw32(A(c, 2) + 4 * (uint32_t)k, (uint32_t)sizes[k]);
        free(sizes);
    }
    if (sample && A(c, 3)) gw32(A(c, 3), (uint32_t)needed);
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMSampleBufferCreateReady)
{
    const CMItemCount sizes = (int32_t)A(c, 6);
    size_t *each = sizes > 0 && A(c, 7) ? calloc((size_t)sizes, sizeof(*each)) : NULL;
    for (CMItemCount k = 0; each && k < sizes; ++k) each[k] = gr32(A(c, 7) + 4 * (uint32_t)k);
    CMSampleBufferRef sample = NULL;
    const OSStatus status = !A(c, 8) ? kCMSampleBufferError_RequiredParameterMissing
                                     : CMSampleBufferCreate(NULL, block_at(c, 1), true, NULL, NULL, (CMFormatDescriptionRef)CFA(c, 2),
                                                            (int32_t)A(c, 3), (int32_t)A(c, 4), A(c, 5) ? g2h(A(c, 5)) : NULL, sizes, each, &sample);
    free(each);
    give(A(c, 8), status, sample);
    R32(c, (uint32_t)status);
}

/* lists of audio buffers */
static AudioBufferList *new_list(uint32_t count)
{
    return calloc(1, offsetof(AudioBufferList, mBuffers) + (count ? count : 1) * sizeof(AudioBuffer));
}

static AudioBufferList *list_from(uint32_t guest)
{
    if (!guest) return NULL;
    const uint32_t count = gr32(guest);
    AudioBufferList *list = count <= 1024 ? new_list(count) : NULL;
    if (!list) return NULL;
    list->mNumberBuffers = count;
    for (uint32_t k = 0; k < count; ++k) {
        const uint32_t at = guest + g_abl_size(k), data = gr32(at + 8);
        list->mBuffers[k] = (AudioBuffer){gr32(at), gr32(at + 4), data ? g2h(data) : NULL};
    }
    return list;
}

BRIDGE(b_CMSampleBufferSetDataBufferFromAudioBufferList)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    AudioBufferList *list = list_from(A(c, 4));
    R32(c, (uint32_t)(sample && list ? CMSampleBufferSetDataBufferFromAudioBufferList(sample, NULL, cf_guest_allocator(), A(c, 3), list)
                                     : kCMSampleBufferError_RequiredParameterMissing));
    free(list);
}

BRIDGE(b_CMSampleBufferCopyPCMDataIntoAudioBufferList)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    AudioBufferList *list = list_from(A(c, 3));
    R32(c, (uint32_t)(sample && list ? CMSampleBufferCopyPCMDataIntoAudioBufferList(sample, (int32_t)A(c, 1), (int32_t)A(c, 2), list)
                                     : kCMSampleBufferError_RequiredParameterMissing));
    free(list);
}

BRIDGE(b_CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer)
{
    CMSampleBufferRef sample = sample_at(c, 0);
    size_t size = 0;
    OSStatus status = sample ? CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample, &size, NULL, 0, NULL, NULL, 0, NULL)
                             : kCMSampleBufferError_RequiredParameterMissing;
    if (status) {
        R32(c, (uint32_t)status);
        return;
    }
    const uint32_t count = (uint32_t)((size - offsetof(AudioBufferList, mBuffers)) / sizeof(AudioBuffer));
    if (A(c, 1)) gw32(A(c, 1), g_abl_size(count));
    if (A(c, 2) && A(c, 3) < g_abl_size(count)) {
        R32(c, (uint32_t)kCMSampleBufferError_ArrayTooSmall);
        return;
    }
    if (A(c, 2)) {
        CMBlockBufferRef block = NULL;
        AudioBufferList *list = new_list(count);
        status = CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(sample, NULL, list, size, NULL, cf_guest_allocator(), A(c, 6), &block);
        size_t total = 0;
        int outside = 0;
        for (uint32_t k = 0; !status && k < list->mNumberBuffers; ++k) {
            total += (list->mBuffers[k].mDataByteSize + 15) & ~(size_t)15;
            outside |= list->mBuffers[k].mData && !h_in_guest(list->mBuffers[k].mData);
        }
        if (outside) {
            CMBlockBufferRef copy = NULL;
            char *bytes = NULL;
            status = CMBlockBufferCreateWithMemoryBlock(NULL, NULL, total, cf_guest_allocator(), NULL, 0, total, kCMBlockBufferAssureMemoryNowFlag, &copy);
            if (!status) CMBlockBufferGetDataPointer(copy, 0, NULL, NULL, &bytes);
            for (uint32_t k = 0; bytes && k < list->mNumberBuffers; ++k) {
                memcpy(bytes, list->mBuffers[k].mData, list->mBuffers[k].mDataByteSize);
                list->mBuffers[k].mData = bytes;
                bytes += (list->mBuffers[k].mDataByteSize + 15) & ~(size_t)15;
            }
            if (block) CFRelease(block);
            block = copy;
        }
        if (!status) {
            gw32(A(c, 2), list->mNumberBuffers);
            for (uint32_t k = 0; k < list->mNumberBuffers; ++k) {
                const uint32_t at = A(c, 2) + g_abl_size(k);
                gw32(at, list->mBuffers[k].mNumberChannels);
                gw32(at + 4, list->mBuffers[k].mDataByteSize);
                gw32(at + 8, list->mBuffers[k].mData ? h2g(list->mBuffers[k].mData) : 0);
            }
        }
        if (!status && A(c, 7)) gw32(A(c, 7), cf_give(block));
        else if (block) CFRelease(block);
        free(list);
    }
    R32(c, (uint32_t)status);
}

/* what descriptions of formats point to */
BRIDGE(b_CMAudioFormatDescriptionGetChannelLayout)
{
    CMAudioFormatDescriptionRef format = audio_format_at(c, 0);
    size_t size = 0;
    const void *layout = format ? CMAudioFormatDescriptionGetChannelLayout(format, &size) : NULL;
    if (A(c, 1)) gw32(A(c, 1), layout ? (uint32_t)size : 0);
    R32(c, layout ? format_copy(format, 2, layout, size) : 0);
}

_Static_assert(sizeof(AudioFormatListItem) == 48, "AudioFormatListItem");
static uint32_t list_item(CMAudioFormatDescriptionRef format, int which, const AudioFormatListItem *item, size_t size)
{
    uint8_t packed[16 * 44];
    const size_t count = size / sizeof(*item);
    if (!item || !count || count > 16) return 0;
    for (size_t k = 0; k < count; ++k) memcpy(packed + 44 * k, &item[k], 44);
    return format_copy(format, which, packed, 44 * count);
}
BRIDGE(b_CMAudioFormatDescriptionGetFormatList)
{
    CMAudioFormatDescriptionRef format = audio_format_at(c, 0);
    size_t size = 0;
    const AudioFormatListItem *items = format ? CMAudioFormatDescriptionGetFormatList(format, &size) : NULL;
    const uint32_t guest = list_item(format, 3, items, size);
    if (A(c, 1)) gw32(A(c, 1), guest ? (uint32_t)(size / sizeof(*items) * 44) : 0);
    R32(c, guest);
}
BRIDGE(b_CMAudioFormatDescriptionGetRichestDecodableFormat)
{
    CMAudioFormatDescriptionRef format = audio_format_at(c, 0);
    R32(c, format ? list_item(format, 4, CMAudioFormatDescriptionGetRichestDecodableFormat(format), sizeof(AudioFormatListItem)) : 0);
}
BRIDGE(b_CMAudioFormatDescriptionGetMostCompatibleFormat)
{
    CMAudioFormatDescriptionRef format = audio_format_at(c, 0);
    R32(c, format ? list_item(format, 5, CMAudioFormatDescriptionGetMostCompatibleFormat(format), sizeof(AudioFormatListItem)) : 0);
}

static void from_parameter_sets(struct gcall *c, int hevc)
{
    const uint32_t out = hevc ? A(c, 6) : A(c, 5);
    const uint32_t count = A(c, 1);
    CMFormatDescriptionRef format = NULL;
    OSStatus status = kCMFormatDescriptionError_InvalidParameter;
    if (count && count <= 64 && A(c, 2) && A(c, 3) && out) {
        const uint8_t *sets[64];
        size_t sizes[64];
        for (uint32_t k = 0; k < count; ++k) {
            sets[k] = gp(gr32(A(c, 2) + 4 * k));
            sizes[k] = gr32(A(c, 3) + 4 * k);
        }
        status = hevc ? CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, count, sets, sizes, (int)A(c, 4), CFA(c, 5), &format)
                      : CMVideoFormatDescriptionCreateFromH264ParameterSets(NULL, count, sets, sizes, (int)A(c, 4), &format);
    }
    give(out, status, format);
    R32(c, (uint32_t)status);
}
BRIDGE(b_CMVideoFormatDescriptionCreateFromH264ParameterSets) { from_parameter_sets(c, 0); }
BRIDGE(b_CMVideoFormatDescriptionCreateFromHEVCParameterSets) { from_parameter_sets(c, 1); }

static void parameter_set(struct gcall *c, __typeof__(CMVideoFormatDescriptionGetH264ParameterSetAtIndex) *get)
{
    CFTypeRef format = CFA(c, 0);
    const uint8_t *set = NULL;
    size_t size = 0, count = 0;
    int header = 0;
    const OSStatus status = format && CFGetTypeID(format) == CMFormatDescriptionGetTypeID()
        ? get(format, A(c, 1), &set, &size, &count, &header) : kCMFormatDescriptionError_InvalidParameter;
    if (!status) {
        if (A(c, 2)) gw32(A(c, 2), A(c, 1) < 8 ? format_copy(format, 6 + (int)A(c, 1), set, size) : 0);
        if (A(c, 3)) gw32(A(c, 3), (uint32_t)size);
        if (A(c, 4)) gw32(A(c, 4), (uint32_t)count);
        if (A(c, 5)) gw32(A(c, 5), (uint32_t)header);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_CMVideoFormatDescriptionGetH264ParameterSetAtIndex) { parameter_set(c, CMVideoFormatDescriptionGetH264ParameterSetAtIndex); }
BRIDGE(b_CMVideoFormatDescriptionGetHEVCParameterSetAtIndex) { parameter_set(c, CMVideoFormatDescriptionGetHEVCParameterSetAtIndex); }

/* a simple queue holds pointers it never looks at */
BRIDGE(b_CMSimpleQueueEnqueue)
{
    CMSimpleQueueRef queue = (CMSimpleQueueRef)CFA(c, 0);
    R32(c, (uint32_t)(queue && A(c, 1) ? CMSimpleQueueEnqueue(queue, (const void *)(uintptr_t)A(c, 1)) : kCMSimpleQueueError_RequiredParameterMissing));
}
BRIDGE(b_CMSimpleQueueDequeue)
{
    CMSimpleQueueRef queue = (CMSimpleQueueRef)CFA(c, 0);
    R32(c, queue ? (uint32_t)(uintptr_t)CMSimpleQueueDequeue(queue) : 0);
}
BRIDGE(b_CMSimpleQueueGetHead)
{
    CMSimpleQueueRef queue = (CMSimpleQueueRef)CFA(c, 0);
    R32(c, queue ? (uint32_t)(uintptr_t)CMSimpleQueueGetHead(queue) : 0);
}

/* Queues of buffers ask the program about each buffer. The ready-made callbacks are the program's to look into, so
   they point to the functions they stand for. */
enum { Q_VERSION, Q_REFCON, Q_DECODE, Q_PRESENTATION, Q_DURATION, Q_READY, Q_COMPARE, Q_NOTIFICATION, Q_SIZE, Q_WORDS };

struct queue_callbacks {
    uint32_t words[Q_WORDS];
};

static CMTime ask_time(const struct queue_callbacks *q, int which, CMBufferRef buffer)
{
    CMTime time = kCMTimeInvalid;
    const uint32_t room = gcalloc(1, sizeof(time));
    const uint32_t args[3] = {room, s32_cf_to_guest(buffer), q->words[Q_REFCON]};
    cpu_call(q->words[which], args, 3);
    memcpy(&time, g2h(room), sizeof(time));
    gfree(room);
    return time;
}
static CMTime ask_decode(CMBufferRef buffer, void *q) { return ask_time(q, Q_DECODE, buffer); }
static CMTime ask_presentation(CMBufferRef buffer, void *q) { return ask_time(q, Q_PRESENTATION, buffer); }
static CMTime ask_duration(CMBufferRef buffer, void *q) { return ask_time(q, Q_DURATION, buffer); }
static Boolean ask_ready(CMBufferRef buffer, void *opaque)
{
    const struct queue_callbacks *q = opaque;
    const uint32_t args[2] = {s32_cf_to_guest(buffer), q->words[Q_REFCON]};
    return (cpu_call(q->words[Q_READY], args, 2) & 0xff) != 0;
}
static CFComparisonResult ask_order(CMBufferRef a, CMBufferRef b, void *opaque)
{
    const struct queue_callbacks *q = opaque;
    const uint32_t args[3] = {s32_cf_to_guest(a), s32_cf_to_guest(b), q->words[Q_REFCON]};
    return (int32_t)(uint32_t)cpu_call(q->words[Q_COMPARE], args, 3);
}
static size_t ask_size(CMBufferRef buffer, void *opaque)
{
    const struct queue_callbacks *q = opaque;
    const uint32_t args[2] = {s32_cf_to_guest(buffer), q->words[Q_REFCON]};
    return (uint32_t)cpu_call(q->words[Q_SIZE], args, 2);
}

BRIDGE(b_compare_presentation)
{
    R32(c, (uint32_t)CMTimeCompare(CMSampleBufferGetOutputPresentationTimeStamp(sample_at(c, 0)),
                                   CMSampleBufferGetOutputPresentationTimeStamp(sample_at(c, 1))));
}

static uint32_t ready_made(int sorted)
{
    static uint32_t made[2];
    if (made[sorted]) return made[sorted];
    const uint32_t at = gcalloc(1, 4 * Q_WORDS);
    gw32(at + 4 * Q_VERSION, 1);
    gw32(at + 4 * Q_DECODE, bridge_lookup("_CMSampleBufferGetOutputDecodeTimeStamp"));
    gw32(at + 4 * Q_PRESENTATION, bridge_lookup("_CMSampleBufferGetOutputPresentationTimeStamp"));
    gw32(at + 4 * Q_DURATION, bridge_lookup("_CMSampleBufferGetOutputDuration"));
    gw32(at + 4 * Q_READY, bridge_lookup("_CMSampleBufferDataIsReady"));
    if (sorted) gw32(at + 4 * Q_COMPARE, bridge_lookup("_s32_compare_presentation"));
    gw32(at + 4 * Q_NOTIFICATION, s32_cf_to_guest(kCMSampleBufferNotification_DataBecameReady));
    gw32(at + 4 * Q_SIZE, bridge_lookup("_CMSampleBufferGetTotalSampleSize"));
    return made[sorted] = at;
}
BRIDGE(b_CMBufferQueueGetCallbacksForUnsortedSampleBuffers) { R32(c, ready_made(0)); }
BRIDGE(b_CMBufferQueueGetCallbacksForSampleBuffersSortedByOutputPTS) { R32(c, ready_made(1)); }

BRIDGE(b_CMBufferQueueCreate)
{
    CMBufferQueueRef queue = NULL;
    OSStatus status = kCMBufferQueueError_RequiredParameterMissing;
    const uint32_t callbacks = A(c, 2);
    if (callbacks && A(c, 3) && callbacks == ready_made(0)) {
        status = CMBufferQueueCreate(NULL, (int32_t)A(c, 1), CMBufferQueueGetCallbacksForUnsortedSampleBuffers(), &queue);
    } else if (callbacks && A(c, 3) && callbacks == ready_made(1)) {
        status = CMBufferQueueCreate(NULL, (int32_t)A(c, 1), CMBufferQueueGetCallbacksForSampleBuffersSortedByOutputPTS(), &queue);
    } else if (callbacks && A(c, 3)) {
        struct queue_callbacks *q = calloc(1, sizeof(*q));
        memcpy(q->words, g2h(callbacks), 4 * (gr32(callbacks) ? Q_WORDS : Q_SIZE));
        const uint32_t *w = q->words;
        const CMBufferCallbacks host = {
            w[Q_VERSION], q, w[Q_DECODE] ? ask_decode : NULL, w[Q_PRESENTATION] ? ask_presentation : NULL, w[Q_DURATION] ? ask_duration : NULL,
            w[Q_READY] ? ask_ready : NULL, w[Q_COMPARE] ? ask_order : NULL, s32_cf_from_guest(w[Q_NOTIFICATION]), w[Q_SIZE] ? ask_size : NULL,
        };
        status = CMBufferQueueCreate(NULL, (int32_t)A(c, 1), &host, &queue);
        if (status) free(q);
    }
    give(A(c, 3), status, queue);
    R32(c, (uint32_t)status);
}

static void init_time_zero(uint32_t address) { memcpy(g2h(address), &kCMTimeZero, sizeof(CMTime)); }
static void init_time_invalid(uint32_t address) { memcpy(g2h(address), &kCMTimeInvalid, sizeof(CMTime)); }
static void init_time_indefinite(uint32_t address) { memcpy(g2h(address), &kCMTimeIndefinite, sizeof(CMTime)); }
static void init_time_positive_infinity(uint32_t address) { memcpy(g2h(address), &kCMTimePositiveInfinity, sizeof(CMTime)); }
static void init_time_negative_infinity(uint32_t address) { memcpy(g2h(address), &kCMTimeNegativeInfinity, sizeof(CMTime)); }
static void init_range_zero(uint32_t address) { memcpy(g2h(address), &kCMTimeRangeZero, sizeof(CMTimeRange)); }
static void init_range_invalid(uint32_t address) { memcpy(g2h(address), &kCMTimeRangeInvalid, sizeof(CMTimeRange)); }

static const struct bridge_def defs[] = {
    BFN("_CMTimeMake", b_CMTimeMake),
    BFN("_CMTimeMakeWithSeconds", b_CMTimeMakeWithSeconds),
    BFN("_CMTimeAdd", b_CMTimeAdd),
    BFN("_CMTimeSubtract", b_CMTimeSubtract),
    BFN("_CMTimeConvertScale", b_CMTimeConvertScale),
    BFN("_CMTimeGetSeconds", b_CMTimeGetSeconds),
    BFN("_CMTimeCompare", b_CMTimeCompare),
    BFN("_CMTimeRangeMake", b_CMTimeRangeMake),
    BFN("_CMSampleBufferGetPresentationTimeStamp", b_CMSampleBufferGetPresentationTimeStamp),
    BFN("_CMSampleBufferGetDuration", b_CMSampleBufferGetDuration),
    BFN("_CMSampleBufferGetImageBuffer", b_CMSampleBufferGetImageBuffer),
    BFN("_CMSampleBufferGetDataBuffer", b_CMSampleBufferGetDataBuffer),
    BFN("_CMSampleBufferGetFormatDescription", b_CMSampleBufferGetFormatDescription),
    BFN("_CMSampleBufferGetNumSamples", b_CMSampleBufferGetNumSamples),
    BFN("_CMSampleBufferGetAudioStreamPacketDescriptionsPtr", b_CMSampleBufferGetAudioStreamPacketDescriptionsPtr),
    BFN("_CMAudioFormatDescriptionGetStreamBasicDescription", b_CMAudioFormatDescriptionGetStreamBasicDescription),
    BFN("_CMAudioFormatDescriptionGetMagicCookie", b_CMAudioFormatDescriptionGetMagicCookie),
    BFN("_CMBlockBufferGetDataLength", b_CMBlockBufferGetDataLength),
    BFN("_CMBlockBufferCopyDataBytes", b_CMBlockBufferCopyDataBytes),
    BFN("_CMBlockBufferCreateWithMemoryBlock", b_CMBlockBufferCreateWithMemoryBlock),
    BFN("_CMBlockBufferReplaceDataBytes", b_CMBlockBufferReplaceDataBytes),
    BFN("_CMAudioFormatDescriptionCreate", b_CMAudioFormatDescriptionCreate),
    BFN("_CMVideoFormatDescriptionCreateForImageBuffer", b_CMVideoFormatDescriptionCreateForImageBuffer),
    BFN("_CMSampleBufferCreate", b_CMSampleBufferCreate),
    BFN("_CMSampleBufferCreateForImageBuffer", b_CMSampleBufferCreateForImageBuffer),
    BFN("_CMAudioSampleBufferCreateWithPacketDescriptions", b_CMAudioSampleBufferCreateWithPacketDescriptions),
    BFN("_CMBlockBufferGetDataPointer", b_CMBlockBufferGetDataPointer),
    BFN("_CMBlockBufferAccessDataBytes", b_CMBlockBufferAccessDataBytes),
    BFN("_CMBlockBufferCreateContiguous", b_CMBlockBufferCreateContiguous),
    BFN("_CMBlockBufferAppendMemoryBlock", b_CMBlockBufferAppendMemoryBlock),
    BFN("_CMSampleBufferGetSampleSizeArray", b_CMSampleBufferGetSampleSizeArray),
    BFN("_CMSampleBufferCreateReady", b_CMSampleBufferCreateReady),
    BFN("_CMSampleBufferSetDataBufferFromAudioBufferList", b_CMSampleBufferSetDataBufferFromAudioBufferList),
    BFN("_CMSampleBufferCopyPCMDataIntoAudioBufferList", b_CMSampleBufferCopyPCMDataIntoAudioBufferList),
    BFN("_CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer", b_CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer),
    BFN("_CMAudioFormatDescriptionGetChannelLayout", b_CMAudioFormatDescriptionGetChannelLayout),
    BFN("_CMAudioFormatDescriptionGetFormatList", b_CMAudioFormatDescriptionGetFormatList),
    BFN("_CMAudioFormatDescriptionGetRichestDecodableFormat", b_CMAudioFormatDescriptionGetRichestDecodableFormat),
    BFN("_CMAudioFormatDescriptionGetMostCompatibleFormat", b_CMAudioFormatDescriptionGetMostCompatibleFormat),
    BFN("_CMVideoFormatDescriptionCreateFromH264ParameterSets", b_CMVideoFormatDescriptionCreateFromH264ParameterSets),
    BFN("_CMVideoFormatDescriptionCreateFromHEVCParameterSets", b_CMVideoFormatDescriptionCreateFromHEVCParameterSets),
    BFN("_CMVideoFormatDescriptionGetHEVCParameterSetAtIndex", b_CMVideoFormatDescriptionGetHEVCParameterSetAtIndex),
    BFN("_CMVideoFormatDescriptionGetH264ParameterSetAtIndex", b_CMVideoFormatDescriptionGetH264ParameterSetAtIndex),
    BFN("_CMSimpleQueueEnqueue", b_CMSimpleQueueEnqueue),
    BFN("_CMSimpleQueueDequeue", b_CMSimpleQueueDequeue),
    BFN("_CMSimpleQueueGetHead", b_CMSimpleQueueGetHead),
    BFN("_CMBufferQueueGetCallbacksForUnsortedSampleBuffers", b_CMBufferQueueGetCallbacksForUnsortedSampleBuffers),
    BFN("_CMBufferQueueGetCallbacksForSampleBuffersSortedByOutputPTS", b_CMBufferQueueGetCallbacksForSampleBuffersSortedByOutputPTS),
    BFN("_CMBufferQueueCreate", b_CMBufferQueueCreate),
    BFN("_s32_compare_presentation", b_compare_presentation),
    BDATA("_kCMTimeZero", 24, init_time_zero),
    BDATA("_kCMTimeInvalid", 24, init_time_invalid),
    BDATA("_kCMTimeIndefinite", 24, init_time_indefinite),
    BDATA("_kCMTimePositiveInfinity", 24, init_time_positive_infinity),
    BDATA("_kCMTimeNegativeInfinity", 24, init_time_negative_infinity),
    BDATA("_kCMTimeRangeZero", 48, init_range_zero),
    BDATA("_kCMTimeRangeInvalid", 48, init_range_invalid),
};

void bridge_coremedia_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
