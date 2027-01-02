#ifndef S32_DISC_DRIVE_H
#define S32_DISC_DRIVE_H

#include <stdint.h>

/* A drive that answers the SCSI commands of a CD or DVD drive from a mounted disc image. */

enum { DISC_SECTOR = 2048, SENSE_LENGTH = 18 };

struct disc {
    int fd;
    uint64_t bytes;
    uint32_t sectors;
    int dvd;
    uint8_t sense[SENSE_LENGTH]; /* of the last command that failed, for REQUEST SENSE */
};

struct disc_answer {
    uint8_t status; /* 0: good, 2: look at the sense data */
    uint8_t sense[SENSE_LENGTH];
    uint32_t moved;
};

int disc_is_dvd(uint64_t bytes);
int disc_is_whole(const char *device); /* whether the device holds all of a disc, by what a disc begins with */
int disc_open(struct disc *d, const char *device, uint64_t bytes);
void disc_close(struct disc *d);
void disc_command(struct disc *d, const uint8_t *command, void *data, uint32_t length, struct disc_answer *answer);

#endif
