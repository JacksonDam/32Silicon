#ifndef S32_AUDIO_FILL_H
#define S32_AUDIO_FILL_H

#include <AudioToolbox/AudioToolbox.h>

/* frames a resampling converter made beyond the last request; zeroed at first, one for each converter */
struct audio_ahead {
    int known, resamples;
    UInt32 buffers, bytes, frames;
    uint8_t *data;
};

/* AudioConverterFillComplexBuffer without the endless request for one more frame that some sample rates end in */
OSStatus audio_fill(AudioConverterRef converter, struct audio_ahead *ahead, AudioConverterComplexInputDataProc proc,
                    void *user, UInt32 *packets, AudioBufferList *out, AudioStreamPacketDescription *descriptions);
/* after a reset or a change of a property, and before the converter goes */
void audio_ahead_drop(struct audio_ahead *ahead);

#endif
