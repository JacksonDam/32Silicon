#include "disc_drive.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

enum {
    GOOD = 0, CHECK = 2, MEDIUM_ERROR = 3, ILLEGAL_REQUEST = 5,
    BAD_COMMAND = 0x2000, OUT_OF_RANGE = 0x2100, BAD_FIELD = 0x2400, WRONG_MODE = 0x6400, CANNOT_READ = 0x1100,
    PROFILE_CD = 0x08, PROFILE_DVD = 0x10, LEAD_OUT = 0xAA, RAW_SECTOR = 2352, DVD_START = 0x30000, MOST_BYTES = 64 << 20
};
static const uint64_t LARGEST_CD = UINT64_C(900) << 20, ONE_LAYER = UINT64_C(4707319808);

int disc_is_dvd(uint64_t bytes) { return bytes > LARGEST_CD; }

/* A Mac partition map is on hard disks too, so it has to be for the sectors of a disc or to come from Toast, which makes discs. */
static int is_disc_map(const uint8_t *map, size_t bytes)
{
    enum { BLOCK = 512, NAME = 16 };
    if (memcmp(map, "ER", 2)) return 0;
    if (map[2] == DISC_SECTOR >> 8 && !map[3]) return 1;
    for (const uint8_t *entry = map + BLOCK; entry + BLOCK <= map + bytes && !memcmp(entry, "PM", 2); entry += BLOCK) {
        if (!memcmp(entry + NAME, "Toast ", 6)) return 1;
    }
    return 0;
}

int disc_is_whole(const char *device)
{
    uint8_t first[4 * DISC_SECTOR], label[DISC_SECTOR];
    int fd = open(device, O_RDONLY | O_CLOEXEC);
    int read = fd >= 0 && pread(fd, first, sizeof(first), 0) == sizeof(first) && pread(fd, label, DISC_SECTOR, 16 * DISC_SECTOR) == DISC_SECTOR;
    if (fd >= 0) close(fd);
    /* an ISO 9660 or a UDF volume, or a Mac disc */
    return read && (!memcmp(label + 1, "CD001", 5) || !memcmp(label + 1, "BEA01", 5) || is_disc_map(first, sizeof(first)));
}

int disc_open(struct disc *d, const char *device, uint64_t bytes)
{
    memset(d, 0, sizeof(*d));
    d->fd = open(device, O_RDONLY | O_CLOEXEC);
    d->bytes = bytes;
    d->sectors = (uint32_t)((bytes + DISC_SECTOR - 1) / DISC_SECTOR);
    d->dvd = disc_is_dvd(bytes);
    return d->fd >= 0;
}

void disc_close(struct disc *d)
{
    if (d->fd >= 0) close(d->fd);
    d->fd = -1;
}

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t get24(const uint8_t *p) { return (uint32_t)p[0] << 16 | get16(p + 1); }
static uint32_t get32(const uint8_t *p) { return get16(p) << 16 | get16(p + 2); }
static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8), p[1] = (uint8_t)v; }
static void put24(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 16), put16(p + 1, v); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v >> 16), put16(p + 2, v); }

static void put_sense(uint8_t *sense, uint8_t key, uint32_t code)
{
    memset(sense, 0, SENSE_LENGTH);
    sense[0] = 0x70;
    sense[2] = key;
    sense[7] = SENSE_LENGTH - 8;
    put16(sense + 12, code);
}

static void fail(struct disc *d, struct disc_answer *a, uint8_t key, uint32_t code)
{
    put_sense(a->sense, key, code);
    memcpy(d->sense, a->sense, SENSE_LENGTH);
    a->status = CHECK;
}

struct reply {
    uint8_t bytes[4 + DISC_SECTOR];
    uint32_t count;
};

static void give(struct disc_answer *a, void *data, uint32_t length, const struct reply *r, uint32_t allowed)
{
    uint32_t count = r->count < allowed ? r->count : allowed;
    if (count > length) count = length;
    if (data) memcpy(data, r->bytes, count);
    a->moved = data ? count : 0;
}

static int read_at(struct disc *d, uint64_t from, void *to, size_t count)
{
    for (char *p = to; count;) {
        ssize_t n = from < d->bytes ? pread(d->fd, p, count, (off_t)from) : 0;
        if (n < 0) return 0;
        if (!n) {
            memset(p, 0, count);
            return 1;
        }
        from += (uint64_t)n, p += n, count -= (size_t)n;
    }
    return 1;
}

static void read_sectors(struct disc *d, struct disc_answer *a, uint32_t first, uint32_t count, void *data, uint32_t length)
{
    if (first > d->sectors || count > d->sectors - first) {
        fail(d, a, ILLEGAL_REQUEST, OUT_OF_RANGE);
        return;
    }
    uint64_t wanted = (uint64_t)count * DISC_SECTOR;
    if (wanted > length) wanted = length;
    if (wanted > MOST_BYTES) {
        fail(d, a, ILLEGAL_REQUEST, BAD_FIELD);
        return;
    }
    if (!wanted || !data) return;
    /* the raw device only takes whole blocks */
    uint8_t *whole = malloc((size_t)count * DISC_SECTOR);
    if (!whole || !read_at(d, (uint64_t)first * DISC_SECTOR, whole, (size_t)count * DISC_SECTOR)) {
        fail(d, a, MEDIUM_ERROR, CANNOT_READ);
    } else {
        memcpy(data, whole, (size_t)wanted);
        a->moved = (uint32_t)wanted;
    }
    free(whole);
}

static void put_time(uint8_t *p, uint32_t sector)
{
    sector = sector < 255 * 4500 + 4349 ? sector + 150 : 255 * 4500 + 4499;
    p[0] = 0, p[1] = (uint8_t)(sector / 4500), p[2] = (uint8_t)(sector / 75 % 60), p[3] = (uint8_t)(sector % 75);
}

static void put_address(uint8_t *p, uint32_t sector, int as_time)
{
    if (as_time) put_time(p, sector);
    else put32(p, sector);
}

/* READ CD gives what an image of 2,048 byte sectors holds: the data alone. */
static void read_cd(struct disc *d, struct disc_answer *a, uint32_t first, uint32_t count, const uint8_t *command, void *data, uint32_t length)
{
    if (d->dvd) fail(d, a, ILLEGAL_REQUEST, WRONG_MODE);
    else if (!count) return;
    else if ((command[9] & 0xF8) == 0x10 && !(command[10] & 7)) read_sectors(d, a, first, count, data, length);
    else fail(d, a, ILLEGAL_REQUEST, (command[9] & 0xF8) || (command[10] & 7) ? WRONG_MODE : BAD_FIELD);
}

static int table_of_contents(struct disc *d, struct reply *r, const uint8_t *command)
{
    int as_time = command[1] >> 1 & 1, format = (command[2] & 15) ?: command[9] >> 6, track = command[6];
    uint8_t *b = r->bytes;
    b[2] = b[3] = 1;
    if (format == 1) {
        b[5] = 0x14, b[6] = 1;
        put_address(b + 8, 0, as_time);
        r->count = 12;
    } else if (format == 0) {
        if (track > 1 && track != LEAD_OUT) return 0;
        uint8_t *at = b + 4;
        if (track <= 1) {
            at[1] = 0x14, at[2] = 1;
            put_address(at + 4, 0, as_time);
            at += 8;
        }
        at[1] = 0x14, at[2] = LEAD_OUT;
        put_address(at + 4, d->sectors, as_time);
        r->count = (uint32_t)(at + 8 - b);
    } else if (format == 2 && !d->dvd) {
        static const uint8_t points[] = {0xA0, 0xA1, 0xA2, 1};
        uint8_t *at = b + 4;
        for (unsigned k = 0; k < sizeof(points); ++k, at += 11) {
            at[0] = 1, at[1] = 0x14, at[3] = points[k];
            if (k < 2) at[8] = 1;
            else put_time(at + 7, k == 2 ? d->sectors : 0);
        }
        r->count = (uint32_t)(at - b);
    } else {
        return 0;
    }
    put16(b, r->count - 2);
    return 1;
}

static void add_feature(struct reply *r, uint32_t code, uint8_t flags, const uint8_t *more, uint8_t count)
{
    uint8_t *at = r->bytes + r->count;
    put16(at, code);
    at[2] = flags, at[3] = count;
    memcpy(at + 4, more, count);
    r->count += 4 + count;
}

static void configuration(struct disc *d, struct reply *r, const uint8_t *command)
{
    uint32_t from = get16(command + 2), which = command[1] & 3;
    const uint8_t profiles[] = {0, PROFILE_DVD, d->dvd, 0, 0, PROFILE_CD, !d->dvd, 0}, core[] = {0, 0, 0, 2, 1, 0, 0, 0};
    const uint8_t removable[] = {0x29, 0, 0, 0}, blocks[] = {0, 0, 8, 0, 0, 16, 0, 0}, none[] = {0}, cd[] = {0, 0, 0, 0};
    const struct {
        uint16_t code;
        uint8_t flags, count;
        const uint8_t *more;
        int now;
    } features[] = {
        {0, 3, sizeof(profiles), profiles, 1}, {1, 11, sizeof(core), core, 1}, {3, 3, sizeof(removable), removable, 1},
        {0x10, 1, sizeof(blocks), blocks, 1}, {0x1E, !d->dvd, sizeof(cd), cd, !d->dvd}, {0x1F, d->dvd != 0, 0, none, d->dvd},
    };
    put16(r->bytes + 6, d->dvd ? PROFILE_DVD : PROFILE_CD);
    r->count = 8;
    for (unsigned k = 0; k < sizeof(features) / sizeof(features[0]); ++k) {
        if (which == 2 ? features[k].code != from : features[k].code < from || (which == 1 && !features[k].now)) continue;
        add_feature(r, features[k].code, features[k].flags, features[k].more, features[k].count);
    }
    put32(r->bytes, r->count - 4);
}

static int disc_structure(struct disc *d, struct reply *r, const uint8_t *command)
{
    uint8_t *b = r->bytes;
    int two = d->bytes > ONE_LAYER;
    if (!d->dvd) return WRONG_MODE;
    switch (command[7]) {
    case 0: { /* physical format */
        b[4] = 0x01;               /* a DVD-ROM */
        b[5] = 0x02;               /* 120 mm */
        b[6] = two ? 0x21 : 0x01;
        uint32_t first = (d->sectors + 1) / 2;
        put24(b + 9, DVD_START);
        put24(b + 13, DVD_START + d->sectors - 1);
        if (two) put24(b + 17, DVD_START + (first + 15) / 16 * 16 - 1);
        r->count = 4 + DISC_SECTOR;
        break;
    }
    case 1: /* copyright: no content scrambling, every region */
        r->count = 8;
        break;
    case 0xFF: {
        static const uint8_t known[] = {0, 1, 0xFF};
        for (unsigned k = 0; k < sizeof(known); ++k) b[4 + 4 * k] = known[k], b[5 + 4 * k] = 0x40;
        r->count = 4 + 4 * sizeof(known);
        break;
    }
    default:
        return BAD_FIELD;
    }
    put16(b, r->count - 2);
    return 0;
}

static void add_page(struct reply *r, const uint8_t *page, uint32_t count)
{
    memcpy(r->bytes + r->count, page, count);
    r->count += count;
}

static int mode_pages(struct disc *d, struct reply *r, const uint8_t *command)
{
    int wanted = command[2] & 0x3F, changeable = command[2] >> 6 == 1;
    static const uint8_t errors[] = {1, 10, 0, 1}, power[] = {0x1A, 10}, abilities[] = {
        0x2A, 20, 0x3F, 0, 0x70, 0x60, 0x29, 0, 0x2A, 0x90, 0, 0, 2, 0, 0x2A, 0x90,
    };
    const struct {
        int code;
        const uint8_t *bytes;
        uint32_t given, count;
    } pages[] = {{1, errors, sizeof(errors), 12}, {0x1A, power, sizeof(power), 12}, {0x2A, abilities, sizeof(abilities), 22}};
    int found = 0;
    r->bytes[2] = d->dvd ? 0 : 1;
    r->bytes[3] = 0x80;
    r->count = 8;
    for (unsigned k = 0; k < sizeof(pages) / sizeof(pages[0]); ++k) {
        if (wanted != 0x3F && wanted != pages[k].code) continue;
        uint8_t page[32] = {0};
        memcpy(page, pages[k].bytes, changeable ? 2 : pages[k].given);
        add_page(r, page, pages[k].count);
        found = 1;
    }
    put16(r->bytes, r->count - 2);
    return found;
}

void disc_command(struct disc *d, const uint8_t *command, void *data, uint32_t length, struct disc_answer *a)
{
    struct reply r = {.count = 0};
    uint8_t *b = r.bytes;
    uint32_t allowed = get16(command + 7);
    int problem = 0;
    memset(a, 0, sizeof(*a));
    if (command[0] != 0x03) put_sense(d->sense, 0, 0);
    switch (command[0]) {
    case 0x00: /* TEST UNIT READY */
    case 0x1B: /* START STOP UNIT */
    case 0x1E: /* PREVENT ALLOW MEDIUM REMOVAL */
    case 0x2B: /* SEEK */
    case 0x2F: /* VERIFY */
    case 0x35: /* SYNCHRONIZE CACHE */
    case 0x55: /* MODE SELECT */
    case 0xB6: /* SET STREAMING */
    case 0xBB: /* SET CD SPEED */
        return;
    case 0x03: /* REQUEST SENSE */
        memcpy(b, d->sense, SENSE_LENGTH);
        b[0] = 0x70, b[7] = SENSE_LENGTH - 8;
        r.count = SENSE_LENGTH;
        allowed = command[4];
        put_sense(d->sense, 0, 0);
        break;
    case 0x12: /* INQUIRY */
        allowed = get16(command + 3);
        if (command[1] & 1) {
            if (command[2]) problem = BAD_FIELD;
            b[0] = 5, b[3] = 1;
            r.count = 5;
            break;
        }
        b[0] = 5, b[1] = 0x80, b[2] = 5, b[3] = 2, b[4] = 31;
        memcpy(b + 8, "32SilicnDisc Image DVD  1.0 ", 28);
        r.count = 36;
        break;
    case 0x23: /* READ FORMAT CAPACITIES */
        b[3] = 8;
        put32(b + 4, d->sectors);
        put32(b + 8, 2u << 24 | DISC_SECTOR);
        r.count = 12;
        break;
    case 0x25: /* READ CAPACITY */
        put32(b, d->sectors - 1);
        put32(b + 4, DISC_SECTOR);
        r.count = allowed = 8;
        break;
    case 0x28: /* READ (10) */
        read_sectors(d, a, get32(command + 2), get16(command + 7), data, length);
        return;
    case 0xA8: /* READ (12) */
        read_sectors(d, a, get32(command + 2), get32(command + 6), data, length);
        return;
    case 0xBE: /* READ CD */
        read_cd(d, a, get32(command + 2), get24(command + 6), command, data, length);
        return;
    case 0x42: /* READ SUB-CHANNEL */
        if (d->dvd && command[3] != 1) problem = BAD_FIELD;
        b[1] = 0x15;
        if (command[2] & 0x40) {
            b[4] = command[3];
            if (command[3] == 1) b[5] = 0x14, b[6] = b[7] = 1, put_address(b + 8, 0, command[1] & 2);
            r.count = command[3] == 1 ? 16 : 24;
            put16(b + 2, r.count - 4);
        } else {
            r.count = 4;
        }
        break;
    case 0x43: /* READ TOC */
        if (!table_of_contents(d, &r, command)) problem = BAD_FIELD;
        break;
    case 0x44: /* READ HEADER */
        b[0] = 1;
        put_address(b + 4, get32(command + 2), command[1] & 2);
        r.count = 8;
        break;
    case 0x46: /* GET CONFIGURATION */
        configuration(d, &r, command);
        break;
    case 0x4A: /* GET EVENT STATUS NOTIFICATION */
        b[3] = 0x10;
        r.count = 4;
        if (command[4] & 0x10) b[2] = 4, b[5] = 2, r.count = 8;
        else b[2] = 0x80;
        put16(b, r.count - 2);
        break;
    case 0x51: /* READ DISC INFORMATION */
        put16(b, 32);
        b[2] = 0x0E, b[3] = b[4] = b[5] = b[6] = 1, b[7] = 0x20;
        memset(b + 16, 0xFF, 8);
        r.count = 34;
        break;
    case 0x52: /* READ TRACK INFORMATION */
        put16(b, 34);
        b[2] = b[3] = 1, b[5] = 4, b[6] = 1;
        put32(b + 24, d->sectors);
        r.count = 36;
        break;
    case 0x5A: /* MODE SENSE */
        if (!mode_pages(d, &r, command)) problem = BAD_FIELD;
        break;
    case 0xA4: /* REPORT KEY: the state of the region code, as the disc isn't scrambled */
        allowed = get16(command + 8);
        if ((command[10] & 0x3F) != 8) problem = d->dvd ? 0x6F03 : WRONG_MODE;
        b[1] = 6, b[4] = 0x25, b[5] = 0xFF, b[6] = 1;
        r.count = 8;
        break;
    case 0xAC: /* GET PERFORMANCE */
        allowed = length;
        b[3] = 4 + 16;
        put32(b + 12, 11080);
        put32(b + 16, d->sectors - 1);
        put32(b + 20, 11080);
        r.count = 24;
        break;
    case 0xAD: /* READ DISC STRUCTURE */
        allowed = get16(command + 8);
        problem = disc_structure(d, &r, command);
        break;
    case 0xBD: /* MECHANISM STATUS */
        allowed = get16(command + 8);
        b[5] = 1;
        r.count = 8;
        break;
    default:
        problem = BAD_COMMAND;
    }
    if (problem) fail(d, a, ILLEGAL_REQUEST, (uint32_t)problem);
    else give(a, data, length, &r, allowed);
}
