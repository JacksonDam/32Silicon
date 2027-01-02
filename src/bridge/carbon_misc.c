#include "bridge.h"
#include "carbon_files.h"
#include "handles.h"
#include "ls_open.h"
#include "../loader/loader.h"
#include "../log.h"

#include <CoreServices/CoreServices.h>
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>



static const double seconds_1904_to_2001 = 3061152000.0;


BRIDGE(b_BitAndAtomic) { R32(c, __atomic_fetch_and((uint32_t *)g2h(A(c, 1)), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_BitOrAtomic) { R32(c, __atomic_fetch_or((uint32_t *)g2h(A(c, 1)), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_BitXorAtomic) { R32(c, __atomic_fetch_xor((uint32_t *)g2h(A(c, 1)), A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_BitAndAtomic16)
{
    R32(c, __atomic_fetch_and((uint16_t *)g2h(A(c, 1)), (uint16_t)A(c, 0), __ATOMIC_SEQ_CST));
}
BRIDGE(b_BitOrAtomic16)
{
    R32(c, __atomic_fetch_or((uint16_t *)g2h(A(c, 1)), (uint16_t)A(c, 0), __ATOMIC_SEQ_CST));
}
BRIDGE(b_BitAndAtomic8) { R32(c, __atomic_fetch_and((uint8_t *)g2h(A(c, 1)), (uint8_t)A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_BitOrAtomic8) { R32(c, __atomic_fetch_or((uint8_t *)g2h(A(c, 1)), (uint8_t)A(c, 0), __ATOMIC_SEQ_CST)); }
BRIDGE(b_IncrementAtomic16) { R32(c, __atomic_fetch_add((uint16_t *)g2h(A(c, 0)), 1, __ATOMIC_SEQ_CST)); }
BRIDGE(b_DecrementAtomic16) { R32(c, __atomic_fetch_sub((uint16_t *)g2h(A(c, 0)), 1, __ATOMIC_SEQ_CST)); }
BRIDGE(b_AddAtomic16)
{
    R32(c, __atomic_fetch_add((uint16_t *)g2h(A(c, 1)), (uint16_t)A(c, 0), __ATOMIC_SEQ_CST));
}

BRIDGE(b_CompareAndSwap)
{
    uint32_t expected = A(c, 0);
    R32(c, __atomic_compare_exchange_n((uint32_t *)g2h(A(c, 2)), &expected, A(c, 1), 0, __ATOMIC_SEQ_CST,
                                       __ATOMIC_SEQ_CST));
}

static int test_and_modify(uint32_t bit, uint32_t address, int set)
{
    uint8_t mask = (uint8_t)(0x80u >> (bit & 7));
    uint8_t *byte = g2h(address + (bit >> 3));
    uint8_t old = set ? __atomic_fetch_or(byte, mask, __ATOMIC_SEQ_CST) : __atomic_fetch_and(byte, (uint8_t)~mask, __ATOMIC_SEQ_CST);
    return (old & mask) != 0;
}

BRIDGE(b_TestAndSet) { R32(c, (uint32_t)test_and_modify(A(c, 0), A(c, 1), 1)); }
BRIDGE(b_TestAndClear) { R32(c, (uint32_t)test_and_modify(A(c, 0), A(c, 1), 0)); }

static uint32_t clamp_fixed(int64_t value)
{
    if (value > INT32_MAX) return 0x7fffffffu;
    if (value < INT32_MIN) return 0x80000000u;
    return (uint32_t)(int32_t)value;
}

static uint32_t multiply(int32_t a, int32_t b, int shift)
{
    return clamp_fixed(((int64_t)a * b + (1LL << (shift - 1))) >> shift);
}

static uint32_t divide(int32_t a, int32_t b, int shift)
{
    if (!b) return a >= 0 ? 0x7fffffffu : 0x80000000u;
    int64_t bottom = b < 0 ? -(int64_t)b : b, top = (b < 0 ? -(int64_t)a : a) * (1LL << shift) + bottom / 2;
    return clamp_fixed(top / bottom - (top % bottom < 0));
}

BRIDGE(b_FixMul) { R32(c, multiply((int32_t)A(c, 0), (int32_t)A(c, 1), 16)); }
BRIDGE(b_FracMul) { R32(c, multiply((int32_t)A(c, 0), (int32_t)A(c, 1), 30)); }
BRIDGE(b_FixATan2) { R32(c, (uint32_t)(int32_t)lrint(atan2((int32_t)A(c, 1), (int32_t)A(c, 0)) * 65536)); }
BRIDGE(b_FixDiv) { R32(c, divide((int32_t)A(c, 0), (int32_t)A(c, 1), 16)); }
BRIDGE(b_FracDiv) { R32(c, divide((int32_t)A(c, 0), (int32_t)A(c, 1), 30)); }
BRIDGE(b_FixRatio) { R32(c, divide((int16_t)A(c, 0), (int16_t)A(c, 1), 16)); }

BRIDGE(b_FixRound)
{
    int64_t v = ((int64_t)(int32_t)A(c, 0) + 0x8000) >> 16;
    R32(c, (uint32_t)(v > 0x7fff ? 0x7fff : v));
}
BRIDGE(b_Fix2X) { RD(c, (int32_t)A(c, 0) / 65536.0); }
BRIDGE(b_X2Fix)
{
    double v = AD(c, 0) * 65536.0;
    R32(c, clamp_fixed((int64_t)(v < 0 ? v - 0.5 : v + 0.5)));
}

BRIDGE(b_UpdateSystemActivity)
{
    R32(c, (uint8_t)A(c, 0) <= IdleActivity ? noErr : (uint32_t)paramErr);
}

static uint32_t exception_handler;

BRIDGE(b_InstallExceptionHandler)
{
    uint32_t previous = exception_handler;
    exception_handler = A(c, 0);
    R32(c, previous);
}

static uint32_t guest_string(const char *text)
{
    CFStringRef s = CFStringCreateWithCString(NULL, text ? text : "", kCFStringEncodingUTF8);
    return s32_cf_to_guest(s);
}

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
BRIDGE(b_CSCopyMachineName) { R32(c, s32_cf_to_guest(CSCopyMachineName())); }
BRIDGE(b_CSCopyUserName) { R32(c, s32_cf_to_guest(CSCopyUserName((uint8_t)A(c, 0) != 0))); }
#pragma clang diagnostic pop

BRIDGE(b_UCConvertCFAbsoluteTimeToUTCDateTime)
{
    double total = AD(c, 0) + seconds_1904_to_2001;
    if (total < 0) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint64_t whole = (uint64_t)total;
    uint16_t fraction = (uint16_t)((total - (double)whole) * 65536.0);
    uint32_t out = A(c, 2);
    if (out) {
        gw16(out, (uint16_t)(whole >> 32));
        gw32(out + 2, (uint32_t)whole);
        gw16(out + 6, fraction);
    }
    R32(c, noErr);
}

BRIDGE(b_UCConvertUTCDateTimeToCFAbsoluteTime)
{
    uint32_t in = A(c, 0);
    if (!in) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint64_t whole = ((uint64_t)gr16(in) << 32) | gr32(in + 2);
    double value = (double)whole + gr16(in + 6) / 65536.0 - seconds_1904_to_2001;
    if (A(c, 1)) memcpy(AP(c, 1), &value, 8);
    R32(c, noErr);
}

static const char *process_name(void)
{
    const char *exe = loader_process.executable_path;
    const char *base = exe ? strrchr(exe, '/') : NULL;
    return base ? base + 1 : exe ? exe : "";
}

BRIDGE(b_CopyProcessName)
{
    if (!A(c, 1)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    uint32_t number = A(c, 0) && !gr32(A(c, 0)) ? gr32(A(c, 0) + 4) : 0;
    char program[PATH_MAX] = "";
    if (number != 2 && !s32_opened_program(number, program)) {
        R32(c, (uint32_t)procNotFound);
        return;
    }
    const char *slash = strrchr(program, '/');
    gw32(A(c, 1), guest_string(number == 2 ? process_name() : slash ? slash + 1 : program));
    R32(c, noErr);
}

extern void NumToString(long number, unsigned char *out);

static void write_pascal(uint32_t out, CFStringRef text)
{
    if (!out) return;
    uint8_t *p = g2h(out);
    p[0] = 0;
    if (!text) return;
    CFMutableStringRef copy = CFStringCreateMutableCopy(NULL, 0, text);
    static const UniChar spaces[] = {0x00a0, 0x202f, 0x2009};
    for (size_t k = 0; k < sizeof(spaces) / sizeof(spaces[0]); ++k) {
        CFStringRef from = CFStringCreateWithCharacters(NULL, &spaces[k], 1);
        CFStringFindAndReplace(copy, from, CFSTR(" "), CFRangeMake(0, CFStringGetLength(copy)), 0);
        CFRelease(from);
    }
    CFIndex used = 0;
    CFStringGetBytes(copy, CFRangeMake(0, CFStringGetLength(copy)), kCFStringEncodingMacRoman, '?', false, p + 1, 255,
                     &used);
    p[0] = (uint8_t)used;
    CFRelease(copy);
}


enum { F_ERA, F_YEAR, F_MONTH, F_DAY, F_HOUR, F_MINUTE, F_SECOND, F_DOW, F_DOY, F_WOY, F_PM, F_COUNT = 14 };


static int64_t floor_div(int64_t a, int64_t b)
{
    int64_t q = a / b;
    return (a % b) && ((a < 0) != (b < 0)) ? q - 1 : q;
}

static int64_t floor_mod(int64_t a, int64_t b) { return a - floor_div(a, b) * b; }

static int64_t days_from_civil(int64_t y, int64_t m, int64_t d)
{
    y -= m <= 2;
    int64_t era = floor_div(y, 400);
    int64_t yoe = y - era * 400;
    int64_t doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static void civil_from_days(int64_t z, int64_t *year, int *month, int *day)
{
    z += 719468;
    int64_t era = floor_div(z, 146097);
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *day = (int)(doy - (153 * mp + 2) / 5 + 1);
    *month = (int)(mp < 10 ? mp + 3 : mp - 9);
    *year = yoe + era * 400 + (*month <= 2);
}

static int64_t days_1904(void) { return days_from_civil(1904, 1, 1); }

static int is_leap(int64_t y) { return floor_mod(y, 4) == 0 && (floor_mod(y, 100) != 0 || floor_mod(y, 400) == 0); }

static int month_length(int64_t y, int m)
{
    static const int lengths[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    return m == 2 && is_leap(y) ? 29 : lengths[m - 1];
}

static int64_t linear_seconds(int64_t year, int64_t month, int64_t day, int64_t hour, int64_t minute, int64_t second)
{
    int64_t y = year + floor_div(month - 1, 12), m = floor_mod(month - 1, 12) + 1;
    int64_t days = days_from_civil(y, m, 1) - days_1904() + day - 1;
    return days * 86400 + hour * 3600 + minute * 60 + second;
}

struct long_date {
    int64_t year;
    int month, day, hour, minute, second, dow, doy, woy;
};

static void split_seconds(int64_t s, struct long_date *d)
{
    int64_t days = floor_div(s, 86400), rest = s - days * 86400;
    civil_from_days(days_1904() + days, &d->year, &d->month, &d->day);
    d->hour = (int)(rest / 3600);
    d->minute = (int)(rest / 60 % 60);
    d->second = (int)(rest % 60);
    d->dow = (int)floor_mod(days + 5, 7) + 1;
    int64_t january = days_from_civil(d->year, 1, 1);
    d->doy = (int)(days_1904() + days - january) + 1;
    int january_dow = (int)floor_mod(january - days_1904() + 5, 7) + 1;
    d->woy = (d->doy - 1 + january_dow - 1) / 7 + 1;
}

static int16_t field(uint32_t record, int index) { return (int16_t)gr16(record + 2 * (uint32_t)index); }
static void set_field(uint32_t record, int index, int value) { gw16(record + 2 * (uint32_t)index, (uint16_t)value); }

static int64_t astronomical_year(int era, int year) { return era < 0 ? 1 - (int64_t)year : year; }

static int64_t long_record_seconds(const int16_t *f)
{
    return linear_seconds(astronomical_year(f[F_ERA], f[F_YEAR]), f[F_MONTH], f[F_DAY], f[F_HOUR], f[F_MINUTE],
                          f[F_SECOND]);
}

static void read_long_record(uint32_t record, int16_t f[F_COUNT])
{
    for (int k = 0; k < F_COUNT; ++k) f[k] = field(record, k);
}

static void long_fields(int64_t s, int16_t f[F_COUNT])
{
    struct long_date d;
    split_seconds(s, &d);
    memset(f, 0, sizeof(int16_t) * F_COUNT);
    f[F_ERA] = (int16_t)(d.year <= 0 ? -1 : 0);
    f[F_YEAR] = (int16_t)(d.year <= 0 ? 1 - d.year : d.year);
    f[F_MONTH] = (int16_t)d.month;
    f[F_DAY] = (int16_t)d.day;
    f[F_HOUR] = (int16_t)d.hour;
    f[F_MINUTE] = (int16_t)d.minute;
    f[F_SECOND] = (int16_t)d.second;
    f[F_DOW] = (int16_t)d.dow;
    f[F_DOY] = (int16_t)d.doy;
    f[F_WOY] = (int16_t)d.woy;
    f[F_PM] = (int16_t)(d.hour >= 12);
}

static void write_long_record(uint32_t record, const int16_t f[F_COUNT])
{
    for (int k = 0; k < F_COUNT; ++k) set_field(record, k, f[k]);
}

static void seconds_to_date(uint32_t secs, uint32_t record)
{
    struct long_date d;
    split_seconds(secs, &d);
    set_field(record, 0, (int)d.year);
    set_field(record, 1, d.month);
    set_field(record, 2, d.day);
    set_field(record, 3, d.hour);
    set_field(record, 4, d.minute);
    set_field(record, 5, d.second);
    set_field(record, 6, d.dow);
}

BRIDGE(b_DateToSeconds)
{
    uint32_t d = A(c, 0);
    int64_t total = linear_seconds(field(d, 0), field(d, 1), field(d, 2), field(d, 3), field(d, 4), field(d, 5));
    if (A(c, 1)) gw32(A(c, 1), (uint32_t)total);
}

BRIDGE(b_SecondsToDate)
{
    if (A(c, 1)) seconds_to_date(A(c, 0), A(c, 1));
}

BRIDGE(b_LongDateToSeconds)
{
    int16_t f[F_COUNT];
    read_long_record(A(c, 0), f);
    if (A(c, 1)) gw64(A(c, 1), (uint64_t)long_record_seconds(f));
}

BRIDGE(b_LongSecondsToDate)
{
    int16_t f[F_COUNT];
    long_fields((int64_t)gr64(A(c, 0)), f);
    if (A(c, 1)) write_long_record(A(c, 1), f);
}

static uint32_t local_now(void) { return (uint32_t)s32_local_from_unix(time(NULL)); }

BRIDGE(b_GetDateTime)
{
    if (A(c, 0)) gw32(A(c, 0), local_now());
}

BRIDGE(b_ReadDateTime)
{
    if (A(c, 0)) gw32(A(c, 0), local_now());
    R32(c, noErr);
}

BRIDGE(b_GetTime)
{
    if (A(c, 0)) seconds_to_date(local_now(), A(c, 0));
}

BRIDGE(b_SetDateTime) { R32(c, (uint32_t)clkWrErr); }
BRIDGE(b_SetTime) { (void)c; }
BRIDGE(b_InitDateCache) { R32(c, noErr); }

static int valid_date(const int16_t *f, uint32_t flags)
{
    int64_t s = long_record_seconds(f);
    int16_t real[F_COUNT];
    long_fields(s, real);
    for (int index = F_PM; index >= F_ERA; --index) {
        if ((flags & (1u << index)) && f[index] != real[index]) return index;
    }
    if (flags & (1u << 31)) {
        int64_t low = 0, high = 0xffffffffLL;
        if (flags & (1u << 27)) {
            low = linear_seconds(1920, 1, 1, 0, 0, 0);
            high = linear_seconds(2020, 1, 1, 0, 0, 0) - 1;
        }
        if (s < low || s > high) return F_YEAR;
    }
    return -1;
}

BRIDGE(b_ValidDate)
{
    int16_t f[F_COUNT];
    read_long_record(A(c, 0), f);
    int result = valid_date(f, A(c, 1));
    if (result < 0 && A(c, 2)) gw64(A(c, 2), (uint64_t)long_record_seconds(f));
    R32(c, (uint32_t)result);
}

static int wrap_step(int value, int low, int high, int step)
{
    value += step;
    if (value > high) value = low;
    if (value < low) value = high;
    return value;
}

static int type_digit(int *value, int digit, int low, int high)
{
    int longer = *value % 10 * 10 + digit;
    if (longer < low || longer > high) longer = digit;
    if (longer < low || longer > high) return 0;
    *value = longer;
    return 1;
}

BRIDGE(b_ToggleDate)
{
    uint32_t secs = A(c, 0), params = A(c, 4);
    int index = (int8_t)A(c, 1), delta = (int8_t)A(c, 2), ch = (int16_t)A(c, 3);
    uint32_t flags = params ? gr32(params) : dateStdMask;
    if (!((index >= F_YEAR && index <= F_SECOND) || index == F_PM)) {
        R32(c, toggleBadField);
        return;
    }
    int16_t f[F_COUNT];
    long_fields((int64_t)gr64(secs), f);
    int step = delta > 0 ? 1 : delta < 0 ? -1 : 0;
    int digit = ch >= '0' && ch <= '9' ? ch - '0' : -1;
    if (!step && !ch) {
        R32(c, toggleBadChar);
        return;
    }
    if (!step && digit < 0 && index != F_PM) {
        R32(c, toggleBadNum);
        return;
    }
    int hour = f[F_HOUR];
    if (index == F_PM) {
        int typed = toupper((uint8_t)ch);
        int am = params && memchr(g2h(params + 4), typed, 4), pm = params && memchr(g2h(params + 8), typed, 4);
        if (step || (hour < 12 ? pm : am)) hour = (hour + 12) % 24;
        else if (digit < 0) {
            R32(c, toggleBadNum);
            return;
        }
        f[F_HOUR] = (int16_t)hour;
    } else if (index == F_HOUR) {
        int half = hour >= 12 ? 12 : 0, twelve = (flags & (1u << 30)) != 0, zero_cycle = (flags & (1u << 29)) != 0;
        if (step && (flags & (1u << 28))) hour = wrap_step(hour - half, 0, 11, step) + half;
        else if (step) hour = wrap_step(hour, 0, 23, step);
        else if (twelve) {
            int shown = hour % 12 ? hour % 12 : zero_cycle ? 0 : 12;
            if (!type_digit(&shown, digit, zero_cycle ? 0 : 1, zero_cycle ? 11 : 12)) {
                R32(c, toggleBadNum);
                return;
            }
            hour = shown % 12 + half;
        } else type_digit(&hour, digit, 0, 23);
        f[F_HOUR] = (int16_t)hour;
    } else {
        int low, high;
        int64_t year = astronomical_year(f[F_ERA], f[F_YEAR]);
        switch (index) {
        case F_YEAR: low = 1, high = f[F_ERA] < 0 ? 30081 : 29940; break;
        case F_MONTH: low = 1, high = 12; break;
        case F_DAY: low = 1, high = month_length(year, f[F_MONTH]); break;
        default: low = 0, high = 59; break;
        }
        int value = f[index];
        if (step) value = wrap_step(value, low, high, step);
        else if (index == F_YEAR) value = value / 100 * 100 + value % 10 * 10 + digit;
        else if (!type_digit(&value, digit, low, high)) {
            R32(c, toggleBadNum);
            return;
        }
        f[index] = (int16_t)value;
    }
    int16_t derived[F_COUNT];
    long_fields(long_record_seconds(f), derived);
    f[F_DOW] = derived[F_DOW];
    f[F_DOY] = derived[F_DOY];
    f[F_WOY] = derived[F_WOY];
    f[F_PM] = (int16_t)(f[F_HOUR] >= 12);
    if (valid_date(f, flags) >= 0) {
        R32(c, toggleOutOfRange);
        return;
    }
    gw64(secs, (uint64_t)long_record_seconds(f));
    R32(c, toggleOK);
}

static CFAbsoluteTime absolute_from_local(int64_t local)
{
    return (CFAbsoluteTime)(s32_unix_from_local(local) - 978307200);
}

static void format_local(int64_t local, CFDateFormatterStyle date, CFDateFormatterStyle time, uint32_t out)
{
    CFLocaleRef locale = CFLocaleCopyCurrent();
    CFDateFormatterRef formatter = CFDateFormatterCreate(NULL, locale, date, time);
    CFStringRef text =
        formatter ? CFDateFormatterCreateStringWithAbsoluteTime(NULL, formatter, absolute_from_local(local)) : NULL;
    write_pascal(out, text);
    if (text) CFRelease(text);
    if (formatter) CFRelease(formatter);
    if (locale) CFRelease(locale);
}

static CFDateFormatterStyle date_style(int form)
{
    return form == 1 ? kCFDateFormatterFullStyle : form == 2 ? kCFDateFormatterMediumStyle : kCFDateFormatterShortStyle;
}

BRIDGE(b_DateString) { format_local(A(c, 0), date_style((int8_t)A(c, 1)), kCFDateFormatterNoStyle, A(c, 2)); }

BRIDGE(b_TimeString)
{
    format_local(A(c, 0), kCFDateFormatterNoStyle,
                 (uint8_t)A(c, 1) ? kCFDateFormatterMediumStyle : kCFDateFormatterShortStyle, A(c, 2));
}

BRIDGE(b_LongDateString)
{
    format_local((int64_t)gr64(A(c, 0)), date_style((int8_t)A(c, 1)), kCFDateFormatterNoStyle, A(c, 2));
}

BRIDGE(b_LongTimeString)
{
    format_local((int64_t)gr64(A(c, 0)), kCFDateFormatterNoStyle,
                 (uint8_t)A(c, 1) ? kCFDateFormatterMediumStyle : kCFDateFormatterShortStyle, A(c, 2));
}

struct piece {
    CFStringRef word;
    int number, start, end;
};

static int name_index(CFDateFormatterRef formatter, CFStringRef key, CFStringRef word)
{
    CFTypeRef names = formatter ? CFDateFormatterCopyProperty(formatter, key) : NULL;
    if (!names) return 0;
    int several = CFGetTypeID(names) == CFArrayGetTypeID(), found = 0;
    CFIndex length = CFStringGetLength(word), count = several ? CFArrayGetCount(names) : 1;
    for (CFIndex k = 0; !found && k < count; ++k) {
        CFStringRef name = several ? CFArrayGetValueAtIndex(names, k) : names;
        CFIndex full = CFStringGetLength(name);
        if (length > full || (length != full && (length < 3 || !several))) continue;
        if (!CFStringCompareWithOptions(name, word, CFRangeMake(0, length), kCFCompareCaseInsensitive)) found = (int)k + 1;
    }
    CFRelease(names);
    return found;
}

static int split_pieces(const uint8_t *text, int length, struct piece *pieces, int limit)
{
    int count = 0;
    for (int k = 0; k < length && count < limit;) {
        struct piece *p = &pieces[count];
        p->start = k;
        p->number = 0;
        p->word = NULL;
        if (isdigit(text[k])) {
            for (; k < length && isdigit(text[k]); ++k) p->number = p->number < 100000 ? p->number * 10 + text[k] - '0' : p->number;
        } else if (isalpha(text[k]) || text[k] >= 0x80) {
            while (k < length && (isalpha(text[k]) || text[k] >= 0x80)) ++k;
            p->word = CFStringCreateWithBytes(NULL, text + p->start, k - p->start, kCFStringEncodingMacRoman, false);
        } else {
            ++k;
            continue;
        }
        p->end = k;
        ++count;
    }
    return count;
}

static int between(const uint8_t *text, const struct piece *a, const struct piece *b)
{
    for (int k = a->end; k < b->start; ++k) {
        if (text[k] != ' ') return text[k];
    }
    return ' ';
}

static void field_order(CFLocaleRef locale, char order[3])
{
    CFDateFormatterRef f = CFDateFormatterCreate(NULL, locale, kCFDateFormatterShortStyle, kCFDateFormatterNoStyle);
    CFStringRef format = f ? CFDateFormatterGetFormat(f) : NULL;
    int count = 0;
    for (CFIndex k = 0; format && k < CFStringGetLength(format) && count < 3; ++k) {
        UniChar ch = CFStringGetCharacterAtIndex(format, k);
        if (ch == 'L') ch = 'M';
        if (strchr("dMy", ch) && ch < 128 && !memchr(order, ch, (size_t)count)) order[count++] = (char)ch;
    }
    if (count < 3) memcpy(order, "Mdy", 3);
    if (f) CFRelease(f);
}

static int read_date(const struct piece *p, int count, CFDateFormatterRef names, CFLocaleRef locale, int *status,
                     int16_t *f)
{
    int at = 0, weekday = 0, month = 0, numbers[3], n = 0;
    for (; at < count && (n < 3 && (n < 2 || !month)); ++at) {
        if (!p[at].word) {
            numbers[n++] = p[at].number;
            continue;
        }
        int day = 0, found = 0;
        if (!n && !month && !weekday) {
            day = name_index(names, kCFDateFormatterWeekdaySymbols, p[at].word);
            if (!day) day = name_index(names, kCFDateFormatterShortWeekdaySymbols, p[at].word);
        }
        if (!day && !month && n < 2) {
            found = name_index(names, kCFDateFormatterMonthSymbols, p[at].word);
            if (!found) found = name_index(names, kCFDateFormatterShortMonthSymbols, p[at].word);
        }
        if (day) weekday = day;
        else if (found) month = found;
        else break;
    }
    if (!n) return 0;
    time_t now = time(NULL);
    struct tm today;
    localtime_r(&now, &today);
    int year = -1, day = 0;
    if (month) {
        *status |= longDateFound;
        day = numbers[0];
        if (n > 1) year = numbers[1];
    } else if (n == 1) {
        month = today.tm_mon + 1;
        day = numbers[0];
    } else {
        char order[3];
        int used = 0;
        field_order(locale, order);
        for (int k = 0; k < 3; ++k) {
            if (n == 2 && order[k] == 'y') continue;
            int value = numbers[used++];
            if (order[k] == 'y') year = value;
            else if (order[k] == 'M') month = value;
            else day = value;
        }
    }
    if (year < 0) year = today.tm_year + 1900;
    else if (year < 1000) year += (today.tm_year + 1900) / 100 * 100;
    if (month < 1 || month > 12 || day < 1 || day > month_length(year, month) || year > 29940) return -at;
    f[F_ERA] = 0;
    f[F_YEAR] = (int16_t)year;
    f[F_MONTH] = (int16_t)month;
    f[F_DAY] = (int16_t)day;
    f[F_DOW] = (int16_t)weekday;
    return at;
}

static int read_time(const struct piece *p, int count, CFDateFormatterRef names, int *status, int16_t *f)
{
    int at = 0, n = 0, numbers[3] = {0, 0, 0}, half = 0;
    for (; at < count && n < 3 && !p[at].word; ++at) numbers[n++] = p[at].number;
    if (at < count && p[at].word && n) {
        if (name_index(names, kCFDateFormatterAMSymbol, p[at].word) ||
            !CFStringCompare(p[at].word, CFSTR("AM"), kCFCompareCaseInsensitive))
            half = 1;
        else if (name_index(names, kCFDateFormatterPMSymbol, p[at].word) ||
                 !CFStringCompare(p[at].word, CFSTR("PM"), kCFCompareCaseInsensitive))
            half = 2;
        if (half) ++at;
    }
    int words = 0, digits = 0;
    for (int k = 0; k < count; ++k) digits += !p[k].word, words += p[k].word && !(half && k == at - 1);
    if (!digits) return 0;
    if (words) *status |= extraneousStrings;
    if (half == 2 && numbers[0] < 12) numbers[0] += 12;
    if (half == 1 && numbers[0] == 12) numbers[0] = 0;
    if (!n || numbers[0] > 23 || numbers[1] > 59 || numbers[2] > 59) return -at - 1;
    f[F_HOUR] = (int16_t)numbers[0];
    f[F_MINUTE] = (int16_t)numbers[1];
    f[F_SECOND] = (int16_t)numbers[2];
    return at;
}

static void string_to_date(struct gcall *c, int is_time)
{
    uint32_t text = A(c, 0), used_out = A(c, 3), record = A(c, 4);
    int32_t length = (int32_t)A(c, 1);
    int16_t f[F_COUNT];
    struct piece pieces[16];
    int status = 0;
    if (!text || length <= 0) {
        R32(c, (uint32_t)(int32_t)(int16_t)dateTimeNotFound);
        return;
    }
    const uint8_t *bytes = g2h(text);
    int count = split_pieces(bytes, length, pieces, 16);
    CFLocaleRef locale = CFLocaleCopyCurrent();
    CFDateFormatterRef names = CFDateFormatterCreate(NULL, locale, kCFDateFormatterShortStyle, kCFDateFormatterShortStyle);
    int at = is_time ? read_time(pieces, count, names, &status, f) : read_date(pieces, count, names, locale, &status, f);
    if (names) CFRelease(names);
    CFRelease(locale);
    int first = 0;
    for (int k = 0; !(status & longDateFound) && k + 1 < count; ++k) {
        if (pieces[k].word && !is_time) continue;
        int separator = between(bytes, &pieces[k], &pieces[k + 1]);
        int number = !pieces[k + 1].word;
        if (number && separator != ' ' && separator != (is_time ? ':' : '/')) status |= sepNotIntlSep;
        if (is_time && number && pieces[k].word && k && separator == ' ') status |= sepNotIntlSep;
        if (number && separator != ' ' && first && separator != first) status |= sepNotConsistent;
        if (number && separator != ' ' && !first) first = separator;
    }
    int used = at > 0 ? pieces[at - 1].end : 0, stop = at >= 0 ? used : -at <= count ? pieces[-at - 1].end : length;
    for (int k = stop; at && k < length; ++k) {
        if (bytes[k] != ' ' && !(status & (longDateFound | extraneousStrings))) status |= leftOverChars;
    }
    for (int k = 0; k < count; ++k) {
        if (pieces[k].word) CFRelease(pieces[k].word);
    }
    if (used_out) gw32(used_out, (uint32_t)used);
    if (at <= 0) {
        R32(c, (uint32_t)(int32_t)(int16_t)(at ? dateTimeInvalid | status : dateTimeNotFound));
        return;
    }
    for (int k = 0; record && k < F_COUNT; ++k) {
        int of_time = k >= F_HOUR && k <= F_SECOND;
        if (is_time ? of_time : k <= F_DAY || k == F_DOW) set_field(record, k, f[k]);
    }
    R32(c, (uint32_t)status);
}

BRIDGE(b_StringToDate) { string_to_date(c, 0); }
BRIDGE(b_StringToTime) { string_to_date(c, 1); }

BRIDGE(b_UCConvertCFAbsoluteTimeToSeconds)
{
    double at = floor(AD(c, 0));
    if (!(at >= -1e15 && at <= 1e15)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    int64_t seconds = s32_local_from_unix((int64_t)at + 978307200);
    if (A(c, 2)) gw32(A(c, 2), seconds < 0 ? 0 : seconds > 0xffffffffLL ? 0xffffffff : (uint32_t)seconds);
    R32(c, noErr);
}

BRIDGE(b_UCConvertSecondsToCFAbsoluteTime)
{
    double value = absolute_from_local(A(c, 0));
    if (A(c, 1)) memcpy(AP(c, 1), &value, 8);
    R32(c, noErr);
}

BRIDGE(b_UCConvertCFAbsoluteTimeToLongDateTime)
{
    double at = floor(AD(c, 0));
    if (!(at >= -1e15 && at <= 1e15)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    if (A(c, 2)) gw64(A(c, 2), (uint64_t)s32_local_from_unix((int64_t)at + 978307200));
    R32(c, noErr);
}

BRIDGE(b_UCConvertLongDateTimeToCFAbsoluteTime)
{
    double value = absolute_from_local(AQ(c, 0));
    if (A(c, 2)) memcpy(AP(c, 2), &value, 8);
    R32(c, noErr);
}

static const uint8_t upper_marks_from[] = {0x88, 0x8b, 0x8a, 0x8c, 0xbe, 0x8d, 0x8e, 0x96, 0x9a, 0x9b, 0xbf, 0xcf, 0x9f};
static const uint8_t upper_marks_to[] = {0xcb, 0xcc, 0x80, 0x81, 0xae, 0x82, 0x83, 0x84, 0x85, 0xcd, 0xaf, 0xce, 0x86};

static uint8_t plain_letter(uint8_t ch)
{
    static const char *const groups[] = {
        "a\x87\x88\x89\x8a\x8b\x8c", "A\x80\x81\xcb\xcc\xe5\xe7", "c\x8d", "C\x82",
        "e\x8e\x8f\x90\x91", "E\x83\xe6\xe8\xe9", "i\x92\x93\x94\x95", "I\xea\xeb\xec\xed",
        "n\x96", "N\x84", "o\x97\x98\x99\x9a\x9b\xbf", "O\x85\xaf\xcd\xee\xef\xf1",
        "u\x9c\x9d\x9e\x9f", "U\x86\xf2\xf3\xf4", "y\xd8", "Y\xd9",
    };
    for (size_t g = 0; g < sizeof(groups) / sizeof(groups[0]); ++g) {
        for (const char *p = groups[g] + 1; *p; ++p) {
            if ((uint8_t)*p == ch) return (uint8_t)groups[g][0];
        }
    }
    return ch;
}

static uint8_t file_system_upper(uint8_t ch, int diacritics)
{
    if (ch > 0xd8) return ch;
    if (!diacritics) ch = plain_letter(ch);
    if (ch >= 'a' && ch <= 'z') return (uint8_t)(ch - 32);
    for (size_t k = 0; k < sizeof(upper_marks_from); ++k) {
        if (upper_marks_from[k] == ch) return upper_marks_to[k];
    }
    return ch;
}

BRIDGE(b_UpperString)
{
    uint8_t *s = AP(c, 0);
    if (!s) return;
    for (unsigned k = 1; k <= s[0]; ++k) s[k] = file_system_upper(s[k], (uint8_t)A(c, 1) != 0);
}

BRIDGE(b_upperstring)
{
    uint8_t *s = AP(c, 0);
    if (!s) return;
    for (; *s; ++s) *s = file_system_upper(*s, (uint8_t)A(c, 1) != 0);
}

static uint8_t roman_upper[256], roman_lower[256], roman_plain[256];
static pthread_once_t roman_once = PTHREAD_ONCE_INIT;

static int roman_byte(CFStringRef s, uint8_t *out)
{
    if (!s || CFStringGetLength(s) != 1) return 0;
    CFIndex used = 0;
    return CFStringGetBytes(s, CFRangeMake(0, 1), kCFStringEncodingMacRoman, 0, false, out, 1, &used) == 1 && used == 1;
}

static void roman_tables(void)
{
    for (int k = 0; k < 256; ++k) {
        uint8_t byte = (uint8_t)k, mapped;
        roman_upper[k] = roman_lower[k] = roman_plain[k] = byte;
        CFStringRef one = CFStringCreateWithBytes(NULL, &byte, 1, kCFStringEncodingMacRoman, false);
        if (!one) continue;
        CFMutableStringRef s = CFStringCreateMutableCopy(NULL, 0, one);
        CFStringUppercase(s, NULL);
        if (roman_byte(s, &mapped)) roman_upper[k] = mapped;
        CFRelease(s);
        s = CFStringCreateMutableCopy(NULL, 0, one);
        CFStringLowercase(s, NULL);
        if (roman_byte(s, &mapped)) roman_lower[k] = mapped;
        CFRelease(s);
        s = CFStringCreateMutableCopy(NULL, 0, one);
        CFStringTransform(s, NULL, kCFStringTransformStripDiacritics, false);
        if (roman_byte(s, &mapped)) roman_plain[k] = mapped;
        CFRelease(s);
        CFRelease(one);
    }
}

static int roman_script(int16_t script) { return script == 0 || script == -1 || script == -2; }

static void map_text(struct gcall *c, const uint8_t *first, const uint8_t *second)
{
    int16_t length = (int16_t)A(c, 1);
    if (!roman_script((int16_t)A(c, 2))) {
        s32_res_error_set(-192);
        return;
    }
    pthread_once(&roman_once, roman_tables);
    uint8_t *text = AP(c, 0);
    for (int16_t k = 0; text && k < length; ++k) {
        text[k] = first[text[k]];
        if (second) text[k] = second[text[k]];
    }
}

BRIDGE(b_UppercaseText) { map_text(c, roman_upper, NULL); }
BRIDGE(b_LowercaseText) { map_text(c, roman_lower, NULL); }
BRIDGE(b_StripDiacritics) { map_text(c, roman_plain, NULL); }
BRIDGE(b_UppercaseStripDiacritics) { map_text(c, roman_plain, roman_upper); }

#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
static void find_breaks(const uint8_t *text, int length, int line, int *start, int *end, int position)
{
    UniChar *units = calloc((size_t)length + 1, sizeof(UniChar));
    CFStringRef s = CFStringCreateWithBytes(NULL, text, length, kCFStringEncodingMacRoman, false);
    if (s && CFStringGetLength(s) == length) CFStringGetCharacters(s, CFRangeMake(0, length), units);
    else for (int k = 0; k < length; ++k) units[k] = text[k];
    if (s) CFRelease(s);
    UCTextBreakType type = line ? kUCTextBreakLineMask : kUCTextBreakWordMask;
    TextBreakLocatorRef locator = NULL;
    UniCharArrayOffset before = 0, after = (UniCharArrayOffset)length;
    if (UCCreateTextBreakLocator(NULL, 0, type, &locator) == noErr) {
        if (UCFindTextBreak(locator, type, kUCTextBreakLeadingEdgeMask | kUCTextBreakGoBackwardsMask, units,
                            (UniCharCount)length, (UniCharArrayOffset)position, &before))
            before = 0;
        if (UCFindTextBreak(locator, type, kUCTextBreakLeadingEdgeMask, units, (UniCharCount)length,
                            (UniCharArrayOffset)position, &after) ||
            (int)after <= position)
            after = (UniCharArrayOffset)length;
        UCDisposeTextBreakLocator(&locator);
    }
    *start = (int)before;
    *end = (int)after;
    free(units);
}
#pragma clang diagnostic pop

BRIDGE(b_FindWordBreaks)
{
    const uint8_t *text = AP(c, 0);
    int length = (int16_t)A(c, 1), offset = (int16_t)A(c, 2), leading = (uint8_t)A(c, 3) != 0;
    uint32_t breaks = A(c, 4), offsets = A(c, 5);
    if (!offsets) return;
    int start = 0, end = 0, position = leading ? offset : offset - 1;
    if (length < 0) length = 0;
    if (position >= length) start = end = length;
    else if (position < 0) start = end = 0;
    else find_breaks(text, length, breaks == 0xffffffffu, &start, &end, position);
    gw16(offsets, (uint16_t)start);
    gw16(offsets + 2, (uint16_t)end);
    for (uint32_t k = 4; k < 12; k += 2) gw16(offsets + k, 0);
}

BRIDGE(b_FindScriptRun)
{
    int32_t length = (int32_t)A(c, 1);
    if (A(c, 2)) gw32(A(c, 2), (uint32_t)(length > 0 ? length : 0));
    R32(c, 0);
}

BRIDGE(b_NewString)
{
    const uint8_t *s = AP(c, 0);
    uint32_t size = s ? (uint32_t)s[0] + 1 : 1;
    uint32_t h = s32_handle_new(size, 0);
    if (h) {
        if (s) memcpy(g2h(gr32(h)), s, size);
        else gw8(gr32(h), 0);
    }
    R32(c, h);
}

BRIDGE(b_SetString)
{
    uint32_t h = A(c, 0);
    const uint8_t *s = AP(c, 1);
    if (!h || !s) return;
    uint32_t size = (uint32_t)s[0] + 1;
    uint8_t copy[256];
    memcpy(copy, s, size);
    if (s32_handle_resize(h, size) == noErr) memcpy(g2h(gr32(h)), copy, size);
}

BRIDGE(b_GetString) { R32(c, carbon_get_resource_loaded('STR ', (int16_t)A(c, 0))); }

BRIDGE(b_NumToString)
{
    if (A(c, 1)) NumToString((long)(int32_t)A(c, 0), g2h(A(c, 1)));
}

BRIDGE(b_CreateUnicodeToTextInfoByEncoding)
{
    UnicodeToTextInfo info = NULL;
    OSStatus err = CreateUnicodeToTextInfoByEncoding(A(c, 0), &info);
    if (A(c, 1)) gw32(A(c, 1), err == noErr && info ? handle_for_opaque(info) : 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_DisposeUnicodeToTextInfo)
{
    uint32_t slot = A(c, 0), handle = slot ? gr32(slot) : 0;
    UnicodeToTextInfo info = handle ? handle_host(handle) : NULL;
    if (!info) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    OSStatus err = DisposeUnicodeToTextInfo(&info);
    handle_drop(handle);
    gw32(slot, 0);
    R32(c, (uint32_t)err);
}

BRIDGE(b_ConvertFromUnicodeToPString)
{
    UnicodeToTextInfo info = A(c, 0) ? handle_host(A(c, 0)) : NULL;
    if (!info || !A(c, 3)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    R32(c, (uint32_t)ConvertFromUnicodeToPString(info, A(c, 1), A(c, 2) ? g2h(A(c, 2)) : NULL, g2h(A(c, 3))));
}

BRIDGE(b_UCGetCharProperty)
{
    UCCharPropertyValue value = 0;
    if (!A(c, 0) || !A(c, 3)) {
        R32(c, (uint32_t)paramErr);
        return;
    }
    OSStatus err = UCGetCharProperty(g2h(A(c, 0)), A(c, 1), (UCCharPropertyType)A(c, 2), &value);
    gw32(A(c, 3), value);
    R32(c, (uint32_t)err);
}

static const struct bridge_def defs[] = {
    BFN("_BitAndAtomic", b_BitAndAtomic),
    BFN("_BitOrAtomic", b_BitOrAtomic),
    BFN("_BitXorAtomic", b_BitXorAtomic),
    BFN("_BitAndAtomic16", b_BitAndAtomic16),
    BFN("_BitOrAtomic16", b_BitOrAtomic16),
    BFN("_BitAndAtomic8", b_BitAndAtomic8),
    BFN("_BitOrAtomic8", b_BitOrAtomic8),
    BFN("_IncrementAtomic16", b_IncrementAtomic16),
    BFN("_DecrementAtomic16", b_DecrementAtomic16),
    BFN("_AddAtomic16", b_AddAtomic16),
    BFN("_CompareAndSwap", b_CompareAndSwap),
    BFN("_TestAndSet", b_TestAndSet),
    BFN("_TestAndClear", b_TestAndClear),
    BFN("_FixMul", b_FixMul),
    BFN("_FracMul", b_FracMul),
    BFN("_FixATan2", b_FixATan2),
    BFN("_FixDiv", b_FixDiv),
    BFN("_FracDiv", b_FracDiv),
    BFN("_FixRatio", b_FixRatio),
    BFN("_FixRound", b_FixRound),
    BFN("_Fix2X", b_Fix2X),
    BFN("_X2Fix", b_X2Fix),
    BFN("_UpdateSystemActivity", b_UpdateSystemActivity),
    BFN("_InstallExceptionHandler", b_InstallExceptionHandler),
    BFN("_CSCopyMachineName", b_CSCopyMachineName),
    BFN("_CSCopyUserName", b_CSCopyUserName),
    BFN("_UCConvertCFAbsoluteTimeToSeconds", b_UCConvertCFAbsoluteTimeToSeconds),
    BFN("_UCConvertSecondsToCFAbsoluteTime", b_UCConvertSecondsToCFAbsoluteTime),
    BFN("_UCConvertCFAbsoluteTimeToLongDateTime", b_UCConvertCFAbsoluteTimeToLongDateTime),
    BFN("_UCConvertLongDateTimeToCFAbsoluteTime", b_UCConvertLongDateTimeToCFAbsoluteTime),
    BFN("_UCConvertCFAbsoluteTimeToUTCDateTime", b_UCConvertCFAbsoluteTimeToUTCDateTime),
    BFN("_UCConvertUTCDateTimeToCFAbsoluteTime", b_UCConvertUTCDateTimeToCFAbsoluteTime),
    BFN("_CopyProcessName", b_CopyProcessName),
    BFN("_DateString", b_DateString),
    BFN("_TimeString", b_TimeString),
    BFN("_LongDateString", b_LongDateString),
    BFN("_LongTimeString", b_LongTimeString),
    BFN("_StringToDate", b_StringToDate),
    BFN("_StringToTime", b_StringToTime),
    BFN("_InitDateCache", b_InitDateCache),
    BFN("_DateToSeconds", b_DateToSeconds),
    BFN("_SecondsToDate", b_SecondsToDate),
    BFN("_LongDateToSeconds", b_LongDateToSeconds),
    BFN("_LongSecondsToDate", b_LongSecondsToDate),
    BFN("_GetDateTime", b_GetDateTime),
    BFN("_ReadDateTime", b_ReadDateTime),
    BFN("_GetTime", b_GetTime),
    BFN("_SetDateTime", b_SetDateTime),
    BFN("_SetTime", b_SetTime),
    BFN("_ValidDate", b_ValidDate),
    BFN("_ToggleDate", b_ToggleDate),
    BFN("_UpperString", b_UpperString),
    BFN("_upperstring", b_upperstring),
    BFN("_UppercaseText", b_UppercaseText),
    BFN("_LowercaseText", b_LowercaseText),
    BFN("_StripDiacritics", b_StripDiacritics),
    BFN("_UppercaseStripDiacritics", b_UppercaseStripDiacritics),
    BFN("_FindWordBreaks", b_FindWordBreaks),
    BFN("_FindScriptRun", b_FindScriptRun),
    BFN("_NewString", b_NewString),
    BFN("_SetString", b_SetString),
    BFN("_GetString", b_GetString),
    BFN("_NumToString", b_NumToString),
    BFN("_CreateUnicodeToTextInfoByEncoding", b_CreateUnicodeToTextInfoByEncoding),
    BFN("_DisposeUnicodeToTextInfo", b_DisposeUnicodeToTextInfo),
    BFN("_ConvertFromUnicodeToPString", b_ConvertFromUnicodeToPString),
    BFN("_UCGetCharProperty", b_UCGetCharProperty),
};

void bridge_carbon_misc_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
