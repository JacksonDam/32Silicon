#include "bridge.h"
#include "format.h"
#include "gabi.h"
#include "handles.h"
#include "shown_folder.h"
#include "../host.h"
#include "../loader/loader.h"
#include "../log.h"

#include <CommonCrypto/CommonCryptor.h>
#include <arpa/inet.h>
#include <complex.h>
#include <errno.h>
#include <fmtmsg.h>
#include <ftw.h>
#include <fts.h>
#include <grp.h>
#include <libgen.h>
#include <libproc.h>
#include <locale.h>
#include <mach/clock.h>
#include <mach/mach.h>
#include <math.h>
#include <membership.h>
#include <monetary.h>
#include <net/ethernet.h>
#include <net/if.h>
#include <net/if_dl.h>
#include <nl_types.h>
#include <pthread.h>
#include <pwd.h>
#include <readpassphrase.h>
#include <regex.h>
#include <search.h>
#include <servers/bootstrap.h>
#include <stdlib.h>
#include <sys/ipc.h>
#include <sys/mount.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/stat.h>
#include <sys/timeb.h>
#include <termios.h>
#include <ulimit.h>
#include <unistd.h>
#include <util.h>
#include <utime.h>
#include <vis.h>
#include <wctype.h>
#include <wordexp.h>
#include <xlocale.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

double lgamma_r(double, int *);

static uint32_t failed(struct gcall *c, long result)
{
    if (result < 0) guest_set_errno(errno);
    R32(c, (uint32_t)result);
    return c->eax;
}

static uint32_t hret(const void *p) { return p && h_in_guest(p) ? h2g(p) : 0; }

static uint32_t kept_text(uint32_t *cell, const char *text)
{
    if (!text) return 0;
    if (!*cell) *cell = gcalloc(1, 1025);
    strlcpy(g2h(*cell), text, 1025);
    return *cell;
}

/* complex numbers: a double complex comes back through a hidden pointer, a float complex in edx:eax */

static double complex zarg(struct gcall *c, unsigned i) { return CMPLX(AD(c, i), AD(c, i + 2)); }
static float complex carg_f(struct gcall *c, unsigned i) { return CMPLXF(AF(c, i), AF(c, i + 1)); }
static double long_arg(struct gcall *c, unsigned i)
{
    uint64_t mantissa;
    memcpy(&mantissa, &c->args[i], 8);
    uint16_t top = (uint16_t)c->args[i + 2];
    int exponent = top & 0x7fff;
    double v = exponent == 0x7fff ? (mantissa << 1 ? NAN : INFINITY) : ldexp((double)mantissa, exponent - 16383 - 63);
    return top & 0x8000 ? -v : v;
}
static double complex larg(struct gcall *c, unsigned i) { return CMPLX(long_arg(c, i), long_arg(c, i + 4)); }

static void z_result(struct gcall *c, double complex v)
{
    double parts[2] = {creal(v), cimag(v)};
    memcpy(AP(c, 0), parts, 16);
    c->pop = 4;
    R32(c, A(c, 0));
}
static void c_result(struct gcall *c, float complex v)
{
    float parts[2] = {crealf(v), cimagf(v)};
    memcpy(&c->eax, &parts[0], 4);
    memcpy(&c->edx, &parts[1], 4);
}
static void store_long(uint8_t *out, double v)
{
    memset(out, 0, 16);
    uint16_t sign = signbit(v) ? 0x8000 : 0;
    uint64_t mantissa = 0;
    uint16_t exponent = 0;
    if (isnan(v)) mantissa = 0xc000000000000000ull, exponent = 0x7fff;
    else if (isinf(v)) mantissa = 0x8000000000000000ull, exponent = 0x7fff;
    else if (v != 0) {
        int e;
        double m = frexp(fabs(v), &e);
        mantissa = (uint64_t)ldexp(m, 64);
        exponent = (uint16_t)(e - 1 + 16383);
    }
    exponent |= sign;
    memcpy(out, &mantissa, 8);
    memcpy(out + 8, &exponent, 2);
}
static void l_result(struct gcall *c, double complex v)
{
    store_long(AP(c, 0), creal(v));
    store_long((uint8_t *)AP(c, 0) + 16, cimag(v));
    c->pop = 4;
    R32(c, A(c, 0));
}

#define COMPLEX1(name) \
    BRIDGE(b_##name) { z_result(c, name(zarg(c, 1))); } \
    BRIDGE(b_##name##f) { c_result(c, name##f(carg_f(c, 0))); } \
    BRIDGE(b_##name##l) { l_result(c, name(larg(c, 1))); }
#define COMPLEXR(name) \
    BRIDGE(b_##name) { RD(c, name(zarg(c, 0))); } \
    BRIDGE(b_##name##f) { RD(c, name##f(carg_f(c, 0))); } \
    BRIDGE(b_##name##l) { RD(c, name(larg(c, 0))); }
COMPLEX1(cacos) COMPLEX1(cacosh) COMPLEX1(casin) COMPLEX1(casinh) COMPLEX1(catan) COMPLEX1(catanh)
COMPLEX1(ccos) COMPLEX1(ccosh) COMPLEX1(cexp) COMPLEX1(clog) COMPLEX1(conj) COMPLEX1(cproj)
COMPLEX1(csin) COMPLEX1(csinh) COMPLEX1(csqrt) COMPLEX1(ctan) COMPLEX1(ctanh)
COMPLEXR(cabs) COMPLEXR(carg) COMPLEXR(creal) COMPLEXR(cimag)
BRIDGE(b_cpow) { z_result(c, cpow(zarg(c, 1), zarg(c, 5))); }
BRIDGE(b_cpowf) { c_result(c, cpowf(carg_f(c, 0), carg_f(c, 2))); }
BRIDGE(b_cpowl) { l_result(c, cpow(larg(c, 1), larg(c, 9))); }

BRIDGE(b_isnan) { R32(c, isnan(AD(c, 0)) != 0); }
BRIDGE(b_isinf) { R32(c, isinf(AD(c, 0)) != 0); }
BRIDGE(b_lgamma_r) { RD(c, lgamma_r(AD(c, 0), AP(c, 1 + 1))); }
BRIDGE(b_lgammaf_r)
{
    int sign;
    RD(c, (float)lgamma_r(AF(c, 0), &sign));
    gw32(A(c, 1), (uint32_t)sign);
}
BRIDGE(b_lgammal_r)
{
    int sign;
    RD(c, lgamma_r(long_arg(c, 0), &sign));
    gw32(A(c, 4), (uint32_t)sign);
}

/* functions that take a locale */

static locale_t locale_argument(uint32_t locale)
{
    static locale_t plain;
    if (locale == 0xffffffffu) return LC_GLOBAL_LOCALE;
    if (locale) return (locale_t)handle_host(locale);
    if (!plain) plain = newlocale(LC_ALL_MASK, "C", NULL);
    return plain;
}

void bridge_forward(const char *name, uint32_t *id, struct gcall *c);

void s32_thread_locale_changed(void);

static void with_locale(struct gcall *c, const char *name, uint32_t *id, unsigned index, int last)
{
    locale_t old = uselocale(locale_argument(A(c, index)));
    s32_thread_locale_changed();
    struct gcall inner = *c;
    if (!last) {
        for (unsigned k = index; k > 0; --k) c->args[k] = c->args[k - 1];
        inner.args = c->args + 1;
        inner.sp = c->sp + 4;
    }
    bridge_forward(name, id, &inner);
    uselocale(old);
    s32_thread_locale_changed();
    c->eax = inner.eax;
    c->edx = inner.edx;
    c->fp = inner.fp;
    c->fpv = inner.fpv;
    memcpy(c->fpx, inner.fpx, sizeof(c->fpx));
}

#define AT_END(name, index) \
    BRIDGE(b_##name##_l) { static uint32_t id; with_locale(c, "_" #name, &id, index, 1); }
#define INSIDE(name, index) \
    BRIDGE(b_##name##_l) { static uint32_t id; with_locale(c, "_" #name, &id, index, 0); }

#define LOCALE_AT_END(X) \
    X(btowc, 1) X(fgetwc, 1) X(fgetws, 3) X(fputwc, 2) X(fputws, 2) X(getwc, 1) X(getwchar, 0) X(mbrlen, 3) X(mbrtowc, 4) \
    X(mbsinit, 1) X(mbsnrtowcs, 5) X(mbsrtowcs, 4) X(putwc, 2) X(putwchar, 1) X(ungetwc, 2) X(wcrtomb, 3) X(wcscoll, 2) \
    X(wcsnrtombs, 5) X(wcsrtombs, 4) X(wcstod, 2) X(wcstof, 2) X(wcstol, 3) X(wcstold, 2) X(wcstoll, 3) \
    X(wcstoul, 3) X(wcstoull, 3) X(wcswidth, 2) X(wcsxfrm, 3) X(wctob, 1) X(wcwidth, 1) X(digittoint, 1) X(tolower, 1) \
    X(toupper, 1) X(isalnum, 1) X(isalpha, 1) X(isblank, 1) X(iscntrl, 1) X(isdigit, 1) X(isgraph, 1) X(islower, 1) \
    X(isprint, 1) X(ispunct, 1) X(isspace, 1) X(isupper, 1) X(isxdigit, 1) X(ishexnumber, 1) X(isideogram, 1) X(isnumber, 1) \
    X(isphonogram, 1) X(isrune, 1) X(isspecial, 1) X(atof, 1) X(atoi, 1) X(atol, 1) X(atoll, 1) X(mblen, 2) X(mbstowcs, 3) \
    X(mbtowc, 3) X(strtod, 2) X(strtof, 2) X(strtol, 3) X(strtold, 2) X(strtoll, 3) X(strtoq, 3) X(strtoul, 3) \
    X(strtoull, 3) X(strtouq, 3) X(wcstombs, 3) X(wctomb, 2) X(iswalnum, 1) X(iswalpha, 1) X(iswcntrl, 1) X(iswctype, 2) \
    X(iswdigit, 1) X(iswgraph, 1) X(iswlower, 1) X(iswprint, 1) X(iswpunct, 1) X(iswspace, 1) X(iswupper, 1) X(iswxdigit, 1) \
    X(towlower, 1) X(towupper, 1) X(wctype, 1) X(towctrans, 2) X(wctrans, 1) X(iswblank, 1) X(iswhexnumber, 1) \
    X(iswideogram, 1) X(iswnumber, 1) X(iswphonogram, 1) X(iswrune, 1) X(iswspecial, 1) X(nextwctype, 2) X(strcasecmp, 2) \
    X(strcasestr, 2) X(strcoll, 2) X(strncasecmp, 3) X(strxfrm, 3) X(strtoimax, 3) X(strtoumax, 3) X(wcstoimax, 3) \
    X(wcstoumax, 3) X(strftime, 4) X(strptime, 3) X(wcsftime, 4) X(localeconv, 0) X(nl_langinfo, 1) \
    X(__isctype, 2) X(__maskrune, 2) X(__tolower, 1) X(__toupper, 1) X(__wcwidth, 1) X(__istype, 2) \
    X(___tolower, 1) X(___toupper, 1) X(___runetype, 1) X(___mb_cur_max, 0) \
    X(wcscasecmp, 2) X(wcsncasecmp, 3) X(fgetwln, 2) X(regcomp, 3) X(regncomp, 4) X(regwcomp, 3) X(regwncomp, 4)
#define LOCALE_INSIDE(X) \
    X(printf, 0) X(vprintf, 0) X(scanf, 0) X(vscanf, 0) X(fprintf, 1) X(vfprintf, 1) X(fscanf, 1) X(vfscanf, 1) \
    X(sprintf, 1) X(vsprintf, 1) X(sscanf, 1) X(vsscanf, 1) X(asprintf, 1) X(vasprintf, 1) X(snprintf, 2) X(vsnprintf, 2) \
    X(wprintf, 0) X(vwprintf, 0) X(wscanf, 0) X(vwscanf, 0) X(fwprintf, 1) X(vfwprintf, 1) X(fwscanf, 1) X(vfwscanf, 1) \
    X(swscanf, 1) X(vswscanf, 1) X(swprintf, 2) X(vswprintf, 2) X(strfmon, 2) \
    X(dprintf, 1) X(vdprintf, 1)
LOCALE_AT_END(AT_END)
LOCALE_INSIDE(INSIDE)

#define ALIAS(name, target) BRIDGE(b_##name) { static uint32_t id; bridge_forward(target, &id, c); }
ALIAS(clearerr_unlocked, "_clearerr")
ALIAS(feof_unlocked, "_feof")
ALIAS(ferror_unlocked, "_ferror")
ALIAS(fileno_unlocked, "_fileno")
ALIAS(NXCreateZone, "_malloc_create_zone")
ALIAS(NXDefaultMallocZone, "_malloc_default_zone")
ALIAS(NXDestroyZone, "_malloc_destroy_zone")
ALIAS(NXNameZone, "_malloc_set_zone_name")
ALIAS(NXZoneCalloc, "_malloc_zone_calloc")
ALIAS(NXZoneFree, "_malloc_zone_free")
ALIAS(NXZoneFromPtr, "_malloc_zone_from_ptr")
ALIAS(NXZoneMalloc, "_malloc_zone_malloc")
ALIAS(NXZoneRealloc, "_malloc_zone_realloc")
ALIAS(MD5Final, "_CC_MD5_Final")

ALIAS(__wcwidth, "_wcwidth")

static uint32_t rune(struct gcall *c, uint32_t mask)
{
    static uint32_t id;
    uint32_t args[2] = {A(c, 0), mask};
    struct gcall inner = *c;
    inner.args = args;
    bridge_forward("___maskrune", &id, &inner);
    return inner.eax;
}

BRIDGE(b___istype) { R32(c, rune(c, A(c, 1)) != 0); }
BRIDGE(b___isctype) { R32(c, A(c, 0) > 127 ? 0 : rune(c, A(c, 1)) != 0); }
uint32_t s32_mb_cur_max(void);
BRIDGE(b____mb_cur_max) { R32(c, s32_mb_cur_max()); }
BRIDGE(b_ishexnumber) { R32(c, isxdigit((int)A(c, 0)) != 0); }
BRIDGE(b_isnumber) { R32(c, isdigit((int)A(c, 0)) != 0); }
BRIDGE(b_isideogram) { R32(c, rune(c, _CTYPE_I) != 0); }
BRIDGE(b_isphonogram) { R32(c, rune(c, _CTYPE_Q) != 0); }
BRIDGE(b_isspecial) { R32(c, rune(c, _CTYPE_T) != 0); }
BRIDGE(b_isrune) { R32(c, rune(c, 0xfffffff0u) != 0); }
BRIDGE(b_iswascii) { R32(c, A(c, 0) < 128); }
BRIDGE(b_iswblank) { R32(c, rune(c, _CTYPE_B) != 0); }
BRIDGE(b_iswhexnumber) { R32(c, isxdigit((int)A(c, 0)) != 0); }
BRIDGE(b_iswnumber) { R32(c, isdigit((int)A(c, 0)) != 0); }
BRIDGE(b_flsl) { R32(c, (uint32_t)fls((int)A(c, 0))); }

/* users and groups */

static size_t text_size(const char *s) { return s ? strlen(s) + 1 : 0; }

static uint32_t put_text(uint32_t *cursor, const char *s)
{
    if (!s) return 0;
    uint32_t at = *cursor;
    memcpy(g2h(at), s, strlen(s) + 1);
    *cursor += (uint32_t)strlen(s) + 1;
    return at;
}

static size_t group_size(const struct group *g)
{
    size_t members = 0, bytes = text_size(g->gr_name) + text_size(g->gr_passwd);
    while (g->gr_mem && g->gr_mem[members]) bytes += text_size(g->gr_mem[members++]);
    return bytes + 4 * (members + 1) + 3;
}

static void group_out(const struct group *g, uint32_t out, uint32_t space)
{
    uint32_t vector = (space + 3) & ~3u, members = 0;
    while (g->gr_mem && g->gr_mem[members]) ++members;
    uint32_t cursor = vector + 4 * (members + 1);
    for (uint32_t k = 0; k < members; ++k) gw32(vector + 4 * k, put_text(&cursor, g->gr_mem[k]));
    gw32(vector + 4 * members, 0);
    gw32(out, put_text(&cursor, g->gr_name));
    gw32(out + 4, put_text(&cursor, g->gr_passwd));
    gw32(out + 8, g->gr_gid);
    gw32(out + 12, vector);
}

static size_t passwd_size(const struct passwd *p)
{
    return text_size(p->pw_name) + text_size(p->pw_passwd) + text_size(p->pw_class) + text_size(p->pw_gecos) +
           text_size(p->pw_dir) + text_size(p->pw_shell);
}

static void passwd_out(const struct passwd *p, uint32_t out, uint32_t cursor)
{
    struct g_passwd g = {0};
    g.pw_name = put_text(&cursor, p->pw_name);
    g.pw_passwd = put_text(&cursor, p->pw_passwd);
    g.pw_uid = p->pw_uid;
    g.pw_gid = p->pw_gid;
    g.pw_change = (int32_t)p->pw_change;
    g.pw_class = put_text(&cursor, p->pw_class);
    g.pw_gecos = put_text(&cursor, p->pw_gecos);
    g.pw_dir = put_text(&cursor, p->pw_dir);
    g.pw_shell = put_text(&cursor, p->pw_shell);
    g.pw_expire = (int32_t)p->pw_expire;
    memcpy(g2h(out), &g, sizeof(g));
}

static _Thread_local uint32_t static_group;

static uint32_t static_group_out(const struct group *g)
{
    if (!g) return 0;
    if (static_group) gfree(static_group);
    static_group = gcalloc(1, 16 + group_size(g));
    group_out(g, static_group, static_group + 16);
    return static_group;
}

BRIDGE(b_getgrgid) { R32(c, static_group_out(getgrgid((gid_t)A(c, 0)))); }
BRIDGE(b_getgruuid) { R32(c, static_group_out(getgruuid(AP(c, 0)))); }
BRIDGE(b_getgrnam) { R32(c, static_group_out(getgrnam(AS(c, 0)))); }
BRIDGE(b_getgrent) { R32(c, static_group_out(getgrent())); }

static void group_reentrant(struct gcall *c, struct group *g, int error)
{
    gw32(A(c, 4), 0);
    if (g && group_size(g) > A(c, 3)) error = ERANGE;
    else if (g) {
        group_out(g, A(c, 1), A(c, 2));
        gw32(A(c, 4), A(c, 1));
    }
    R32(c, (uint32_t)error);
}
BRIDGE(b_getgrgid_r)
{
    struct group g, *found = NULL;
    char space[16384];
    int r = getgrgid_r((gid_t)A(c, 0), &g, space, sizeof(space), &found);
    group_reentrant(c, found, r);
}
BRIDGE(b_getgrnam_r)
{
    struct group g, *found = NULL;
    char space[16384];
    int r = getgrnam_r(AS(c, 0), &g, space, sizeof(space), &found);
    group_reentrant(c, found, r);
}

static void passwd_reentrant(struct gcall *c, struct passwd *p, int error)
{
    gw32(A(c, 4), 0);
    if (p && passwd_size(p) > A(c, 3)) error = ERANGE;
    else if (p) {
        passwd_out(p, A(c, 1), A(c, 2));
        gw32(A(c, 4), A(c, 1));
    }
    R32(c, (uint32_t)error);
}
BRIDGE(b_getgruuid_r)
{
    struct group g, *found = NULL;
    char space[16384];
    int r = getgruuid_r(AP(c, 0), &g, space, sizeof(space), &found);
    group_reentrant(c, found, r);
}
BRIDGE(b_getpwuuid_r)
{
    struct passwd p, *found = NULL;
    char space[4096];
    int r = getpwuuid_r(AP(c, 0), &p, space, sizeof(space), &found);
    passwd_reentrant(c, found, r);
}
BRIDGE(b_getpwuuid)
{
    static _Thread_local uint32_t kept;
    struct passwd *p = getpwuuid(AP(c, 0));
    if (kept) gfree(kept);
    kept = p ? gcalloc(1, 40 + passwd_size(p)) : 0;
    if (p) passwd_out(p, kept, kept + 40);
    R32(c, kept);
}
BRIDGE(b_getpwuid_r)
{
    struct passwd p, *found = NULL;
    char space[4096];
    int r = getpwuid_r((uid_t)A(c, 0), &p, space, sizeof(space), &found);
    passwd_reentrant(c, found, r);
}
BRIDGE(b_getpwnam_r)
{
    struct passwd p, *found = NULL;
    char space[4096];
    int r = getpwnam_r(AS(c, 0), &p, space, sizeof(space), &found);
    passwd_reentrant(c, found, r);
}
BRIDGE(b_getpwent)
{
    static uint32_t block;
    struct passwd *p = getpwent();
    if (!p) {
        R32(c, 0);
        return;
    }
    if (block) gfree(block);
    block = gcalloc(1, sizeof(struct g_passwd) + passwd_size(p));
    passwd_out(p, block, block + sizeof(struct g_passwd));
    R32(c, block);
}
/* the few names a program looks up stay valid for good */
static uint32_t lasting_text(const char *text)
{
    static uint32_t kept[256];
    static unsigned next;
    static pthread_mutex_t text_lock = PTHREAD_MUTEX_INITIALIZER;
    if (!text) return 0;
    pthread_mutex_lock(&text_lock);
    uint32_t found = 0;
    for (unsigned k = 0; k < 256 && kept[k] && !found; ++k)
        if (!strcmp(g2h(kept[k]), text)) found = kept[k];
    if (!found) found = kept[next++ % 256] = gstrdup(text);
    pthread_mutex_unlock(&text_lock);
    return found;
}
BRIDGE(b_user_from_uid)
{
    R32(c, lasting_text(user_from_uid((uid_t)A(c, 0), (int)A(c, 1))));
}
BRIDGE(b_group_from_gid)
{
    R32(c, lasting_text(group_from_gid((gid_t)A(c, 0), (int)A(c, 1))));
}
static uint32_t fstab_entry;
static int fstab_read;

static uint32_t fstab_root(void)
{
    static uint32_t texts[3];
    struct statfs st;
    if (statfs("/", &st)) return 0;
    const char *now[3] = {st.f_mntfromname, "/", st.f_fstypename};
    if (!fstab_entry) {
        fstab_entry = gcalloc(1, 28);
        uint32_t rw = gstrdup("rw");
        gw32(fstab_entry + 12, rw);
        gw32(fstab_entry + 16, rw);
        gw32(fstab_entry + 24, 1);
    }
    for (int k = 0; k < 3; ++k) {
        if (texts[k] && !strcmp(g2h(texts[k]), now[k])) continue;
        gfree(texts[k]);
        gw32(fstab_entry + 4 * (uint32_t)k, texts[k] = gstrdup(now[k]));
    }
    return fstab_entry;
}

static uint32_t fstab_find(uint32_t wanted, int field)
{
    uint32_t e = fstab_root();
    fstab_read = 1;
    return e && wanted && !strcmp(g2h(gr32(e + 4 * (uint32_t)field)), g2h(wanted)) ? e : 0;
}

BRIDGE(b_setfsent)
{
    fstab_read = 0;
    R32(c, 1);
}
BRIDGE(b_endfsent)
{
    (void)c;
    fstab_read = 0;
}
BRIDGE(b_getfsent) { R32(c, fstab_read++ ? 0 : fstab_root()); }
BRIDGE(b_getfsspec) { R32(c, fstab_find(A(c, 0), 0)); }
BRIDGE(b_getfsfile) { R32(c, fstab_find(A(c, 0), 1)); }

BRIDGE(b_mbr_uid_to_uuid) { R32(c, (uint32_t)mbr_uid_to_uuid((uid_t)A(c, 0), AP(c, 1))); }
BRIDGE(b_mbr_gid_to_uuid) { R32(c, (uint32_t)mbr_gid_to_uuid((gid_t)A(c, 0), AP(c, 1))); }
BRIDGE(b_mbr_uuid_to_id) { R32(c, (uint32_t)mbr_uuid_to_id(AP(c, 0), AP(c, 1), AP(c, 2))); }
BRIDGE(b_mbr_sid_to_uuid) { R32(c, (uint32_t)mbr_sid_to_uuid(AP(c, 0), AP(c, 1))); }
BRIDGE(b_mbr_uuid_to_sid) { R32(c, (uint32_t)mbr_uuid_to_sid(AP(c, 0), AP(c, 1))); }
BRIDGE(b_mbr_check_membership) { R32(c, (uint32_t)mbr_check_membership(AP(c, 0), AP(c, 1), AP(c, 2))); }
BRIDGE(b_mbr_check_service_membership) { R32(c, (uint32_t)mbr_check_service_membership(AP(c, 0), AS(c, 1), AP(c, 2))); }

/* err.h */

static FILE *error_file;
static uint32_t error_exit, error_exit_block;

static void complain(uint32_t format, struct gva *va, int code)
{
    const char *full = loader_main ? loader_main->path : "?", *name = strrchr(full, '/');
    uint32_t cell = gr32(bridge_lookup("___progname"));
    name = cell ? g2h(cell) : name ? name + 1 : full;
    FILE *out = error_file ? error_file : stderr;
    fprintf(out, "%s: ", name);
    if (format) {
        struct s32_buffer text;
        s32_buffer_init(&text);
        s32_format(&text, g2h(format), va);
        fwrite(text.data, 1, text.length, out);
        s32_buffer_free(&text);
        if (code >= 0) fputs(": ", out);
    }
    if (code >= 0) {
        uint32_t number = (uint32_t)code;
        struct gcall inner = {.args = &number};
        static uint32_t id;
        bridge_forward("_strerror", &id, &inner);
        fputs(g2h(inner.eax), out);
    }
    fputc('\n', out);
    fflush(out);
}

void bridge_guest_exit(int status);

uint32_t s32_block_copy(uint32_t block);

__attribute__((noreturn)) static void leave(uint32_t status)
{
    const uint32_t args[] = {error_exit_block, status};
    if (error_exit_block) cpu_call(gr32(error_exit_block + 12), args, 2);
    else if (error_exit) cpu_call(error_exit, &status, 1);
    bridge_guest_exit((int)status);
    abort();
}

BRIDGE(b_err) { struct gva va = {c->sp + 12}; complain(A(c, 1), &va, guest_errno_value()); leave(A(c, 0)); }
BRIDGE(b_errc) { struct gva va = {c->sp + 16}; complain(A(c, 2), &va, (int)A(c, 1)); leave(A(c, 0)); }
BRIDGE(b_errx) { struct gva va = {c->sp + 12}; complain(A(c, 1), &va, -1); leave(A(c, 0)); }
BRIDGE(b_verr) { struct gva va = {A(c, 2)}; complain(A(c, 1), &va, guest_errno_value()); leave(A(c, 0)); }
BRIDGE(b_verrc) { struct gva va = {A(c, 3)}; complain(A(c, 2), &va, (int)A(c, 1)); leave(A(c, 0)); }
BRIDGE(b_verrx) { struct gva va = {A(c, 2)}; complain(A(c, 1), &va, -1); leave(A(c, 0)); }
BRIDGE(b_warn) { struct gva va = {c->sp + 8}; complain(A(c, 0), &va, guest_errno_value()); }
BRIDGE(b_warnc) { struct gva va = {c->sp + 12}; complain(A(c, 1), &va, (int)A(c, 0)); }
BRIDGE(b_warnx) { struct gva va = {c->sp + 8}; complain(A(c, 0), &va, -1); }
BRIDGE(b_vwarn) { struct gva va = {A(c, 1)}; complain(A(c, 0), &va, guest_errno_value()); }
BRIDGE(b_vwarnc) { struct gva va = {A(c, 2)}; complain(A(c, 1), &va, (int)A(c, 0)); }
BRIDGE(b_vwarnx) { struct gva va = {A(c, 1)}; complain(A(c, 0), &va, -1); }
BRIDGE(b_err_set_file) { error_file = A(c, 0) ? bridge_host_file(A(c, 0)) : NULL; }
BRIDGE(b_err_set_exit)
{
    error_exit = A(c, 0);
    error_exit_block = 0;
}
BRIDGE(b_err_set_exit_b) { error_exit_block = s32_block_copy(A(c, 0)); }

/* paths and lists */

BRIDGE(b_basename)
{
    static uint32_t cell;
    char copy[1025];
    if (AS(c, 0)) strlcpy(copy, AS(c, 0), sizeof(copy));
    R32(c, kept_text(&cell, basename(AS(c, 0) ? copy : NULL)));
}
BRIDGE(b_dirname)
{
    static uint32_t cell;
    char copy[1025];
    if (AS(c, 0)) strlcpy(copy, AS(c, 0), sizeof(copy));
    R32(c, kept_text(&cell, dirname(AS(c, 0) ? copy : NULL)));
}

BRIDGE(b_insque)
{
    uint32_t item = A(c, 0), after = A(c, 1), next = after ? gr32(after) : 0;
    gw32(item, next);
    gw32(item + 4, after);
    if (after) gw32(after, item);
    if (next) gw32(next + 4, item);
}
BRIDGE(b_remque)
{
    uint32_t item = A(c, 0), next = gr32(item), before = gr32(item + 4);
    if (next) gw32(next + 4, before);
    if (before) gw32(before, next);
}

static uint32_t linear_find(struct gcall *c, int add)
{
    uint32_t base = A(c, 1), count = gr32(A(c, 2)), width = A(c, 3);
    for (uint32_t k = 0; k < count; ++k) {
        uint32_t args[2] = {A(c, 0), base + k * width};
        if (!(uint32_t)cpu_call(A(c, 4), args, 2)) return args[1];
    }
    if (!add) return 0;
    memcpy(g2h(base + count * width), AP(c, 0), width);
    gw32(A(c, 2), count + 1);
    return base + count * width;
}
BRIDGE(b_lfind) { R32(c, linear_find(c, 0)); }
BRIDGE(b_lsearch) { R32(c, linear_find(c, 1)); }
/* the host's hdestroy frees the keys, which are the program's */
static struct search_node { uint32_t entry; struct search_node *next; } **search_table;
static uint32_t search_mask;

BRIDGE(b_hcreate)
{
    if (search_table) {
        R32(c, 0);
        return;
    }
    uint32_t size = 16;
    while (size < A(c, 0) && size < 1u << 20) size *= 2;
    search_table = calloc(size, sizeof(*search_table));
    search_mask = size - 1;
    R32(c, search_table != NULL);
}

BRIDGE(b_hdestroy)
{
    (void)c;
    for (uint32_t k = 0; search_table && k <= search_mask; ++k)
        for (struct search_node *node = search_table[k], *next; node; node = next) {
            next = node->next;
            gfree(node->entry);
            free(node);
        }
    free(search_table);
    search_table = NULL;
}

BRIDGE(b_hsearch)
{
    const char *key = AS(c, 0);
    if (!search_table || !key) {
        guest_set_errno(EINVAL);
        R32(c, 0);
        return;
    }
    uint32_t hash = 5381;
    for (const char *p = key; *p; ++p) hash = hash * 33 + (unsigned char)*p;
    struct search_node **place = &search_table[hash & search_mask];
    while (*place && strcmp(g2h(gr32((*place)->entry)), key)) place = &(*place)->next;
    if (!*place && A(c, 2) == ENTER) {
        struct search_node *node = calloc(1, sizeof(*node));
        node->entry = gcalloc(1, 8);
        gw32(node->entry, A(c, 0));
        gw32(node->entry + 4, A(c, 1));
        *place = node;
    }
    R32(c, *place ? (*place)->entry : 0);
}

/* files */

BRIDGE(b_utime)
{
    struct utimbuf t;
    if (A(c, 1)) {
        t.actime = (int32_t)gr32(A(c, 1));
        t.modtime = (int32_t)gr32(A(c, 1) + 4);
    }
    failed(c, utime(s32_system_file(AS(c, 0)), A(c, 1) ? &t : NULL));
}
BRIDGE(b_ftime)
{
    struct timeb t;
    int r = ftime(&t);
    gw32(A(c, 0), (uint32_t)t.time);
    gw16(A(c, 0) + 4, t.millitm);
    gw16(A(c, 0) + 6, (uint16_t)t.timezone);
    gw16(A(c, 0) + 8, (uint16_t)t.dstflag);
    failed(c, r);
}

static _Thread_local struct walk {
    uint32_t function, path, stat, info;
    int wide, extended;
} walk;

static int walk_step(const char *path, const struct stat *st, int flag, struct FTW *f)
{
    strlcpy(g2h(walk.path), path, 2048);
    s32_stat_out(walk.stat, st, walk.wide);
    uint32_t args[4] = {walk.path, walk.stat, (uint32_t)flag, walk.info};
    if (f) {
        gw32(walk.info, (uint32_t)f->base);
        gw32(walk.info + 4, (uint32_t)f->level);
    }
    return (int)(uint32_t)cpu_call(walk.function, args, walk.extended ? 4 : 3);
}
static int plain_step(const char *path, const struct stat *st, int flag) { return walk_step(path, st, flag, NULL); }

static void walk_tree(struct gcall *c, int wide, int extended)
{
    struct walk saved = walk;
    walk = (struct walk){A(c, 1), gcalloc(1, 2048), gcalloc(1, 128), gcalloc(1, 8), wide, extended};
    int r = extended ? nftw(s32_system_file(AS(c, 0)), walk_step, (int)A(c, 2), (int)A(c, 3)) : ftw(s32_system_file(AS(c, 0)), plain_step, (int)A(c, 2));
    gfree(walk.path);
    gfree(walk.stat);
    gfree(walk.info);
    walk = saved;
    failed(c, r);
}
BRIDGE(b_ftw) { walk_tree(c, 0, 0); }
BRIDGE(b_ftw64) { walk_tree(c, 1, 0); }
BRIDGE(b_nftw) { walk_tree(c, 0, 1); }
BRIDGE(b_nftw64) { walk_tree(c, 1, 1); }

/* fts: every entry the host returns gets a guest copy, kept with the entry until its stream closes */

struct tree {
    FTS *host;
    uint32_t guest, compare, block;
    int wide;
    uint32_t *copies;
    size_t count;
    struct tree *next;
};
static struct tree *trees;
static pthread_mutex_t tree_lock = PTHREAD_MUTEX_INITIALIZER;
static _Thread_local struct tree *comparing;

enum { ENT_LINK = 8, ENT_NUMBER = 12, ENT_POINTER = 16, ENT_ACCPATH = 20, ENT_PATH = 24, ENT_ERRNO = 28, ENT_PATHLEN = 36, ENT_NAMELEN = 38, ENT_INO = 40 };

static uint32_t entry_out(struct tree *t, FTSENT *e)
{
    if (!e) return 0;
    uint32_t ino = t->wide ? 8 : 4, after = ENT_INO + ino, copy = (uint32_t)(uintptr_t)e->fts_pointer;
    uint32_t name = after + 20;
    if (!copy) {
        copy = gcalloc(1, name + e->fts_namelen + 1 + 128 + 8);
        e->fts_pointer = (void *)(uintptr_t)copy;
        t->copies = realloc(t->copies, (t->count + 1) * sizeof(uint32_t));
        t->copies[t->count++] = copy;
    }
    uint32_t stat = (copy + name + e->fts_namelen + 1 + 7) & ~7u;
    if (gr32(copy + ENT_PATH)) gfree(gr32(copy + ENT_PATH));
    uint32_t path = gstrdup(e->fts_path ? e->fts_path : "");
    gw32(copy + ENT_PATH, path);
    size_t offset = e->fts_accpath && e->fts_accpath >= e->fts_path && e->fts_accpath <= e->fts_path + e->fts_pathlen
                        ? (size_t)(e->fts_accpath - e->fts_path) : 0;
    gw32(copy + ENT_ACCPATH, e->fts_accpath == e->fts_name ? copy + name : path + (uint32_t)offset);
    gw32(copy, e->fts_cycle ? (uint32_t)(uintptr_t)e->fts_cycle->fts_pointer : 0);
    gw32(copy + 4, e->fts_parent ? entry_out(t, e->fts_parent) : 0);
    gw32(copy + ENT_ERRNO, (uint32_t)e->fts_errno);
    gw16(copy + ENT_PATHLEN, e->fts_pathlen);
    gw16(copy + ENT_NAMELEN, e->fts_namelen);
    if (t->wide) gw64(copy + ENT_INO, e->fts_ino);
    else gw32(copy + ENT_INO, (uint32_t)e->fts_ino);
    gw32(copy + after, (uint32_t)e->fts_dev);
    gw16(copy + after + 4, e->fts_nlink);
    gw16(copy + after + 6, (uint16_t)e->fts_level);
    gw16(copy + after + 8, e->fts_info);
    gw16(copy + after + 10, e->fts_flags);
    gw16(copy + after + 12, e->fts_instr);
    if (e->fts_statp) s32_stat_out(stat, e->fts_statp, t->wide);
    gw32(copy + after + 16, e->fts_statp ? stat : 0);
    memcpy(g2h(copy + name), e->fts_name, e->fts_namelen + 1u);
    return copy;
}

static int entry_compare(const FTSENT **a, const FTSENT **b)
{
    uint32_t cells = gcalloc(2, 4), args[3] = {comparing->block, cells, cells + 4};
    gw32(cells, entry_out(comparing, (FTSENT *)*a));
    gw32(cells + 4, entry_out(comparing, (FTSENT *)*b));
    int r = (int)(uint32_t)(args[0] ? cpu_call(gr32(args[0] + 12), args, 3) : cpu_call(comparing->compare, args + 1, 2));
    gfree(cells);
    return r;
}

static struct tree *tree_for(uint32_t guest)
{
    pthread_mutex_lock(&tree_lock);
    struct tree *t = trees;
    while (t && t->guest != guest) t = t->next;
    pthread_mutex_unlock(&tree_lock);
    return t;
}

static void open_tree(struct gcall *c, int wide, int block)
{
    int count = 0;
    while (gr32(A(c, 0) + 4 * (uint32_t)count)) ++count;
    char **paths = calloc((size_t)count + 1, sizeof(char *));
    for (int k = 0; k < count; ++k) paths[k] = gp(gr32(A(c, 0) + 4 * (uint32_t)k));
    struct tree *t = calloc(1, sizeof(*t));
    t->wide = wide;
    if (block) t->block = s32_block_copy(A(c, 2));
    else t->compare = A(c, 2);
    comparing = t;
    t->host = fts_open(paths, (int)A(c, 1), t->compare || t->block ? entry_compare : NULL);
    free(paths);
    if (!t->host) {
        guest_set_errno(errno);
        free(t);
        R32(c, 0);
        return;
    }
    t->guest = gcalloc(1, 64);
    pthread_mutex_lock(&tree_lock);
    t->next = trees;
    trees = t;
    pthread_mutex_unlock(&tree_lock);
    R32(c, t->guest);
}
BRIDGE(b_fts_open) { open_tree(c, 0, 0); }
BRIDGE(b_fts_open64) { open_tree(c, 1, 0); }
BRIDGE(b_fts_open_b) { open_tree(c, 0, 1); }
BRIDGE(b_fts_open_b64) { open_tree(c, 1, 1); }
BRIDGE(b_fts_read)
{
    struct tree *t = comparing = tree_for(A(c, 0));
    errno = 0;
    R32(c, t ? entry_out(t, fts_read(t->host)) : 0);
    guest_set_errno(errno);
}
BRIDGE(b_fts_children)
{
    struct tree *t = comparing = tree_for(A(c, 0));
    errno = 0;
    FTSENT *first = t ? fts_children(t->host, (int)A(c, 1)) : NULL;
    uint32_t result = 0, last = 0;
    for (FTSENT *e = first; e; e = e->fts_link) {
        uint32_t copy = entry_out(t, e);
        gw32(copy + ENT_LINK, 0);
        if (last) gw32(last + ENT_LINK, copy);
        else result = copy;
        last = copy;
    }
    guest_set_errno(errno);
    R32(c, result);
}
BRIDGE(b_fts_set)
{
    if (A(c, 2) > FTS_SKIP) {
        guest_set_errno(EINVAL);
        R32(c, 1);
        return;
    }
    struct tree *t = tree_for(A(c, 0));
    FTSENT *e = t ? t->host->fts_cur : NULL;
    while (e && (uint32_t)(uintptr_t)e->fts_pointer != A(c, 1)) e = e->fts_link;
    if (!e && t)
        for (e = t->host->fts_child; e && (uint32_t)(uintptr_t)e->fts_pointer != A(c, 1);) e = e->fts_link;
    if (e) fts_set(t->host, e, (int)A(c, 2));
    R32(c, 0);
}
BRIDGE(b_fts_close)
{
    struct tree *t = tree_for(A(c, 0));
    if (!t) {
        guest_set_errno(EINVAL);
        R32(c, (uint32_t)-1);
        return;
    }
    pthread_mutex_lock(&tree_lock);
    struct tree **link = &trees;
    while (*link != t) link = &(*link)->next;
    *link = t->next;
    pthread_mutex_unlock(&tree_lock);
    int r = fts_close(t->host);
    for (size_t k = 0; k < t->count; ++k) {
        gfree(gr32(t->copies[k] + ENT_PATH));
        gfree(t->copies[k]);
    }
    gfree(t->guest);
    free(t->copies);
    free(t);
    failed(c, r);
}

BRIDGE(b_CCCryptorGetOutputLength)
{
    CCCryptorRef cryptor = handle_host(A(c, 0));
    size_t n = A(c, 1), whole = CCCryptorGetOutputLength(cryptor, n, true);
    if (whole == CCCryptorGetOutputLength(cryptor, n, false))
        for (size_t k = 1; k <= 16; ++k) {
            size_t more = CCCryptorGetOutputLength(cryptor, n + k, true);
            if (more == whole) continue;
            whole = more - k;
            break;
        }
    R32(c, (uint32_t)whole);
}

/* regular expressions */

static regex_t *host_regex(uint32_t guest)
{
    return guest && gr32(guest) == 0xf265 && gr32(guest + 12) ? handle_host(gr32(guest + 12)) : NULL;
}

enum { WHOLE = 1, WIDE = 2 };

static void compile_regex(struct gcall *c, int kind)
{
    uint32_t guest = A(c, 0);
    int flags = (int)A(c, kind & WHOLE ? 2 : 3);
    regex_t *re = calloc(1, sizeof(*re));
    if (flags & REG_PEND) re->re_endp = gp(gr32(guest + 8));
    int r = kind == WHOLE ? regcomp(re, AS(c, 1), flags) : kind == (WHOLE | WIDE) ? regwcomp(re, AP(c, 1), flags)
        : kind == WIDE ? regwncomp(re, AP(c, 1), A(c, 2), flags) : regncomp(re, AS(c, 1), A(c, 2), flags);
    if (r) {
        free(re);
        R32(c, (uint32_t)r);
        return;
    }
    gw32(guest, 0xf265);
    gw32(guest + 4, (uint32_t)re->re_nsub);
    gw32(guest + 12, handle_for_opaque(re));
    R32(c, 0);
}
BRIDGE(b_regexec)
{
    regex_t *re = host_regex(A(c, 0));
    R32(c, re ? (uint32_t)regexec(re, AS(c, 1), A(c, 2), AP(c, 3), (int)A(c, 4)) : REG_BADPAT);
}
BRIDGE(b_regcomp) { compile_regex(c, WHOLE); }
BRIDGE(b_regncomp) { compile_regex(c, 0); }
BRIDGE(b_regwcomp) { compile_regex(c, WHOLE | WIDE); }
BRIDGE(b_regwncomp) { compile_regex(c, WIDE); }
BRIDGE(b_regnexec)
{
    regex_t *re = host_regex(A(c, 0));
    R32(c, re ? (uint32_t)regnexec(re, AS(c, 1), A(c, 2), A(c, 3), AP(c, 4), (int)A(c, 5)) : REG_BADPAT);
}
BRIDGE(b_regwexec)
{
    regex_t *re = host_regex(A(c, 0));
    R32(c, re ? (uint32_t)regwexec(re, AP(c, 1), A(c, 2), AP(c, 3), (int)A(c, 4)) : REG_BADPAT);
}
BRIDGE(b_regwnexec)
{
    regex_t *re = host_regex(A(c, 0));
    R32(c, re ? (uint32_t)regwnexec(re, AP(c, 1), A(c, 2), A(c, 3), AP(c, 4), (int)A(c, 5)) : REG_BADPAT);
}
BRIDGE(b_regerror) { R32(c, (uint32_t)regerror((int)A(c, 0), host_regex(A(c, 1)), AP(c, 2), A(c, 3))); }
BRIDGE(b_regfree)
{
    regex_t *re = host_regex(A(c, 0));
    if (!re) return;
    handle_drop(gr32(A(c, 0) + 12));
    gw32(A(c, 0), 0);
    gw32(A(c, 0) + 12, 0);
    regfree(re);
    free(re);
}

/* stack traces */

uint32_t s32_frame_pointer(void)
{
    uint32_t regs[16] = {0};
    return cpu_thread_state(gthread_attach(), regs, NULL) == 0 ? regs[6] : 0;
}

static int frames(struct gcall *c, uint32_t *out, int limit)
{
    struct gthread *t = gthread_attach();
    uint32_t regs[16] = {0};
    if (limit <= 0) return 0;
    out[0] = c->ret;
    int n = 1;
    if (cpu_thread_state(t, regs, NULL) != 0) return n;
    uint32_t frame = regs[6];
    while (n < limit && frame >= c->sp && frame < t->stack_high - 8 && !(frame & 3)) {
        uint32_t next = gr32(frame), back = gr32(frame + 4);
        if (!back) break;
        out[n++] = back;
        if (next <= frame) break;
        frame = next;
    }
    return n;
}

static char *describe_frame(uint32_t address, int index)
{
    char *text = NULL;
    uint32_t offset = 0;
    struct gimage *image = loader_image_at(address);
    const char *path = image && image->path ? image->path : "???", *name = strrchr(path, '/');
    const char *symbol = loader_symbol_for(address, &offset);
    if (symbol && *symbol == '_') ++symbol;
    if (symbol) asprintf(&text, "%-3d %-35s 0x%08x %s + %u", index, name ? name + 1 : path, address, symbol, offset);
    else asprintf(&text, "%-3d %-35s 0x%08x 0x0 + %u", index, name ? name + 1 : path, address, address);
    return text;
}

BRIDGE(b_backtrace)
{
    int limit = (int)A(c, 1) > 512 ? 512 : (int)A(c, 1);
    uint32_t list[512];
    int n = frames(c, list, limit);
    memcpy(AP(c, 0), list, 4 * (size_t)n);
    R32(c, (uint32_t)n);
}
BRIDGE(b_backtrace_symbols)
{
    int n = (int)A(c, 1);
    if (n <= 0) {
        R32(c, 0);
        return;
    }
    char **text = calloc((size_t)n, sizeof(char *));
    size_t bytes = 4 * (size_t)n;
    for (int k = 0; k < n; ++k) bytes += strlen(text[k] = describe_frame(gr32(A(c, 0) + 4 * (uint32_t)k), k)) + 1;
    uint32_t block = gmalloc(bytes), cursor = block + 4 * (uint32_t)n;
    for (int k = 0; k < n; ++k) {
        gw32(block + 4 * (uint32_t)k, put_text(&cursor, text[k]));
        free(text[k]);
    }
    free(text);
    R32(c, block);
}
BRIDGE(b_backtrace_symbols_fd)
{
    for (int k = 0; k < (int)A(c, 1); ++k) {
        char *text = describe_frame(gr32(A(c, 0) + 4 * (uint32_t)k), k);
        dprintf((int)A(c, 2), "%s\n", text);
        free(text);
    }
}

/* escaped text */

BRIDGE(b_vis) { R32(c, hret(vis(AP(c, 0), (int)A(c, 1), (int)A(c, 2), (int)A(c, 3)))); }
BRIDGE(b_strvis) { R32(c, (uint32_t)strvis(AP(c, 0), AS(c, 1), (int)A(c, 2))); }
BRIDGE(b_strvisx) { R32(c, (uint32_t)strvisx(AP(c, 0), AS(c, 1), A(c, 2), (int)A(c, 3))); }
BRIDGE(b_unvis)
{
    enum { OLD_END = 1 };
    int flags = (int)A(c, 3), *state = AP(c, 2);
    int result = unvis(AP(c, 0), (int)A(c, 1), state, (flags & ~OLD_END) | (flags & OLD_END ? UNVIS_END : 0));
    R32(c, result == UNVIS_NOCHAR && !(flags & OLD_END) && *state ? 0 : (uint32_t)result);
}
BRIDGE(b_strunvis) { R32(c, (uint32_t)strunvis(AP(c, 0), AS(c, 1))); }
BRIDGE(b_strunvisx) { R32(c, (uint32_t)strunvisx(AP(c, 0), AS(c, 1), (int)A(c, 2))); }

BRIDGE(b_wordexp)
{
    wordexp_t w = {0};
    int flags = (int)A(c, 2);
    uint32_t out = A(c, 1), old = 0, offset = flags & WRDE_DOOFFS ? gr32(out + 8) : 0, kept = 0;
    if (flags & WRDE_APPEND) old = gr32(out);
    int r = wordexp(AS(c, 0), &w, flags & ~(WRDE_DOOFFS | WRDE_APPEND | WRDE_REUSE));
    if (!r) {
        uint32_t vector = gcalloc(offset + old + w.we_wordc + 1, 4);
        for (uint32_t k = 0; k < old; ++k) gw32(vector + 4 * (offset + kept++), gr32(gr32(out + 4) + 4 * (offset + k)));
        for (size_t k = 0; k < w.we_wordc; ++k) gw32(vector + 4 * (offset + kept++), gstrdup(w.we_wordv[k]));
        gw32(out, kept);
        gw32(out + 4, vector);
        wordfree(&w);
    }
    R32(c, (uint32_t)r);
}
BRIDGE(b_wordfree)
{
    uint32_t w = A(c, 0), vector = gr32(w + 4);
    if (vector) gfree(vector);
    gw32(w, 0);
    gw32(w + 4, 0);
}

BRIDGE(b_strfmon)
{
    double v[8];
    for (unsigned k = 0; k < 8; ++k) memcpy(&v[k], g2h(c->sp + 16 + 8 * k), 8);
    failed(c, strfmon(AP(c, 0), A(c, 1), AS(c, 2), v[0], v[1], v[2], v[3], v[4], v[5], v[6], v[7]));
}

BRIDGE(b_catopen)
{
    nl_catd d = catopen(AS(c, 0), (int)A(c, 1));
    if (d == (nl_catd)-1) guest_set_errno(errno);
    R32(c, d == (nl_catd)-1 ? 0xffffffffu : handle_for_opaque(d));
}
BRIDGE(b_catgets)
{
    if (A(c, 0) == 0xffffffffu || !handle_host(A(c, 0))) {
        guest_set_errno(EBADF);
        R32(c, A(c, 3));
        return;
    }
    const char *none = "", *text = catgets(handle_host(A(c, 0)), (int)A(c, 1), (int)A(c, 2), none);
    R32(c, text == none ? A(c, 3) : gstrdup(text));
}
BRIDGE(b_catclose)
{
    if (A(c, 0) == 0xffffffffu || !handle_host(A(c, 0))) {
        guest_set_errno(EBADF);
        R32(c, (uint32_t)-1);
        return;
    }
    handle_detach(A(c, 0));
    failed(c, catclose(handle_host(A(c, 0))));
    handle_drop(A(c, 0));
}

/* terminals: struct termios holds 32-bit flags and speeds */

static void termios_in(uint32_t g, struct termios *t)
{
    memset(t, 0, sizeof(*t));
    t->c_iflag = gr32(g);
    t->c_oflag = gr32(g + 4);
    t->c_cflag = gr32(g + 8);
    t->c_lflag = gr32(g + 12);
    memcpy(t->c_cc, g2h(g + 16), 20);
    t->c_ispeed = gr32(g + 36);
    t->c_ospeed = gr32(g + 40);
}
static void termios_out(const struct termios *t, uint32_t g)
{
    gw32(g, (uint32_t)t->c_iflag);
    gw32(g + 4, (uint32_t)t->c_oflag);
    gw32(g + 8, (uint32_t)t->c_cflag);
    gw32(g + 12, (uint32_t)t->c_lflag);
    memcpy(g2h(g + 16), t->c_cc, 20);
    gw32(g + 36, (uint32_t)t->c_ispeed);
    gw32(g + 40, (uint32_t)t->c_ospeed);
}
BRIDGE(b_tcgetattr)
{
    struct termios t;
    int r = tcgetattr((int)A(c, 0), &t);
    if (!r) termios_out(&t, A(c, 1));
    failed(c, r);
}
BRIDGE(b_tcsetattr)
{
    struct termios t;
    termios_in(A(c, 2), &t);
    failed(c, tcsetattr((int)A(c, 0), (int)A(c, 1), &t));
}
BRIDGE(b_cfgetispeed) { R32(c, gr32(A(c, 0) + 36)); }
BRIDGE(b_cfgetospeed) { R32(c, gr32(A(c, 0) + 40)); }
BRIDGE(b_cfsetispeed) { gw32(A(c, 0) + 36, A(c, 1)); R32(c, 0); }
BRIDGE(b_cfsetospeed) { gw32(A(c, 0) + 40, A(c, 1)); R32(c, 0); }
BRIDGE(b_cfsetspeed) { gw32(A(c, 0) + 36, A(c, 1)); gw32(A(c, 0) + 40, A(c, 1)); R32(c, 0); }
BRIDGE(b_cfmakeraw)
{
    struct termios t;
    termios_in(A(c, 0), &t);
    cfmakeraw(&t);
    termios_out(&t, A(c, 0));
}
BRIDGE(b_openpty)
{
    int fds[2];
    struct termios t;
    if (A(c, 3)) termios_in(A(c, 3), &t);
    int r = openpty(&fds[0], &fds[1], AP(c, 2), A(c, 3) ? &t : NULL, AP(c, 4));
    if (!r) {
        gw32(A(c, 0), (uint32_t)fds[0]);
        gw32(A(c, 1), (uint32_t)fds[1]);
    }
    failed(c, r);
}
BRIDGE(b_forkpty)
{
    int fd = -1;
    struct termios t;
    if (A(c, 2)) termios_in(A(c, 2), &t);
    s32_host_before_fork();
    int r = forkpty(&fd, AP(c, 1), A(c, 2) ? &t : NULL, AP(c, 3));
    if (r > 0) gw32(A(c, 0), (uint32_t)fd);
    failed(c, r);
}
BRIDGE(b_login_tty) { failed(c, login_tty((int)A(c, 0))); }
BRIDGE(b_readpassphrase) { R32(c, hret(readpassphrase(AS(c, 0), AP(c, 1), A(c, 2), (int)A(c, 3)))); }

/* addresses */

BRIDGE(b_inet_aton) { R32(c, (uint32_t)inet_aton(AS(c, 0), AP(c, 1))); }
BRIDGE(b_inet_lnaof) { R32(c, inet_lnaof((struct in_addr){A(c, 0)})); }
BRIDGE(b_inet_netof) { R32(c, inet_netof((struct in_addr){A(c, 0)})); }
BRIDGE(b_inet_makeaddr) { R32(c, inet_makeaddr(A(c, 0), A(c, 1)).s_addr); }
BRIDGE(b_inet_network) { R32(c, inet_network(AS(c, 0))); }
BRIDGE(b_inet_neta)
{
    const char *r = inet_neta(A(c, 0), AP(c, 1), A(c, 2));
    if (!r) guest_set_errno(errno);
    R32(c, hret(r));
}
BRIDGE(b_inet_net_ntop)
{
    const char *r = inet_net_ntop((int)A(c, 0), AP(c, 1), (int)A(c, 2), AP(c, 3), A(c, 4));
    if (!r) guest_set_errno(errno);
    R32(c, hret(r));
}
BRIDGE(b_inet_nsap_ntoa)
{
    static uint32_t cell;
    const char *r = inet_nsap_ntoa((int)A(c, 0), AP(c, 1), AP(c, 2));
    R32(c, A(c, 2) ? hret(r) : kept_text(&cell, r));
}
BRIDGE(b_addr2ascii)
{
    static uint32_t cell;
    const char *r = addr2ascii((int)A(c, 0), AP(c, 1), (int)A(c, 2), AP(c, 3));
    if (!r) guest_set_errno(errno);
    R32(c, A(c, 3) ? hret(r) : kept_text(&cell, r));
}
BRIDGE(b_if_nametoindex)
{
    unsigned r = if_nametoindex(AS(c, 0));
    if (!r) guest_set_errno(errno);
    R32(c, r);
}
BRIDGE(b_if_indextoname)
{
    char *r = if_indextoname(A(c, 0), AP(c, 1));
    if (!r) guest_set_errno(errno);
    R32(c, hret(r));
}
BRIDGE(b_if_nameindex)
{
    struct if_nameindex *list = if_nameindex();
    if (!list) {
        guest_set_errno(errno);
        R32(c, 0);
        return;
    }
    uint32_t n = 0;
    while (list[n].if_index) ++n;
    uint32_t out = gcalloc(1, 8 * (n + 1) + IFNAMSIZ * n), cursor = out + 8 * (n + 1);
    for (uint32_t k = 0; k < n; ++k) {
        gw32(out + 8 * k, list[k].if_index);
        gw32(out + 8 * k + 4, put_text(&cursor, list[k].if_name));
    }
    if_freenameindex(list);
    R32(c, out);
}
BRIDGE(b_if_freenameindex) { gfree(A(c, 0)); }

static _Thread_local uint32_t ether_cell;
BRIDGE(b_ether_aton)
{
    struct ether_addr *e = ether_aton(AS(c, 0));
    static uint32_t cell;
    if (!cell) cell = gcalloc(1, 8);
    if (e) memcpy(g2h(cell), e, 6);
    R32(c, e ? cell : 0);
}
BRIDGE(b_ether_ntoa) { R32(c, kept_text(&ether_cell, ether_ntoa(AP(c, 0)))); }
BRIDGE(b_ether_line) { R32(c, (uint32_t)ether_line(AS(c, 0), AP(c, 1), AP(c, 2))); }
BRIDGE(b_ether_hostton) { R32(c, (uint32_t)ether_hostton(AS(c, 0), AP(c, 1))); }
BRIDGE(b_ether_ntohost) { R32(c, (uint32_t)ether_ntohost(AP(c, 0), AP(c, 1))); }
BRIDGE(b_link_addr) { link_addr(AS(c, 0), AP(c, 1)); }
BRIDGE(b_link_ntoa) { static uint32_t cell; R32(c, kept_text(&cell, link_ntoa(AP(c, 0)))); }

/* System V semaphores and message queues */

BRIDGE(b_ftok) { failed(c, ftok(AS(c, 0), (int)A(c, 1))); }
BRIDGE(b_semget) { failed(c, semget((key_t)A(c, 0), (int)A(c, 1), (int)A(c, 2))); }
BRIDGE(b_semop) { failed(c, semop((int)A(c, 0), AP(c, 1), A(c, 2))); }

static void perm_out(const struct ipc_perm *p, uint32_t g)
{
    gw32(g, p->uid);
    gw32(g + 4, p->gid);
    gw32(g + 8, p->cuid);
    gw32(g + 12, p->cgid);
    gw16(g + 16, p->mode);
    gw16(g + 18, p->_seq);
    gw32(g + 20, (uint32_t)p->_key);
}
BRIDGE(b_semctl)
{
    int cmd = (int)A(c, 2);
    union semun u = {.val = (int)A(c, 3)};
    struct semid_ds ds;
    if (cmd == GETALL || cmd == SETALL) u.array = AP(c, 3);
    if (cmd == IPC_STAT || cmd == IPC_SET) {
        u.buf = &ds;
        if (semctl((int)A(c, 0), 0, IPC_STAT, u) != 0) {
            failed(c, -1);
            return;
        }
        if (cmd == IPC_SET) {
            ds.sem_perm.uid = gr32(A(c, 3));
            ds.sem_perm.gid = gr32(A(c, 3) + 4);
            ds.sem_perm.mode = gr16(A(c, 3) + 16);
            failed(c, semctl((int)A(c, 0), 0, IPC_SET, u));
            return;
        }
        memset(AP(c, 3), 0, 64);
        perm_out(&ds.sem_perm, A(c, 3));
        gw16(A(c, 3) + 28, ds.sem_nsems);
        gw32(A(c, 3) + 32, (uint32_t)ds.sem_otime);
        gw32(A(c, 3) + 40, (uint32_t)ds.sem_ctime);
        R32(c, 0);
        return;
    }
    failed(c, semctl((int)A(c, 0), (int)A(c, 1), cmd, u));
}
BRIDGE(b_msgget) { failed(c, msgget((key_t)A(c, 0), (int)A(c, 1))); }
BRIDGE(b_msgsnd)
{
    uint32_t size = A(c, 2);
    long *m = malloc(sizeof(long) + size);
    m[0] = (int32_t)gr32(A(c, 1));
    memcpy(m + 1, g2h(A(c, 1) + 4), size);
    failed(c, msgsnd((int)A(c, 0), m, size, (int)A(c, 3)));
    free(m);
}
BRIDGE(b_msgrcv)
{
    uint32_t size = A(c, 2);
    long *m = malloc(sizeof(long) + size);
    ssize_t r = msgrcv((int)A(c, 0), m, size, (int32_t)A(c, 3), (int)A(c, 4));
    if (r >= 0) {
        gw32(A(c, 1), (uint32_t)m[0]);
        memcpy(g2h(A(c, 1) + 4), m + 1, (size_t)r);
    }
    failed(c, r);
    free(m);
}
BRIDGE(b_msgctl)
{
    struct msqid_ds ds;
    uint32_t g = A(c, 2);
    int cmd = (int)A(c, 1);
    if (cmd != IPC_STAT && cmd != IPC_SET) {
        failed(c, msgctl((int)A(c, 0), cmd, NULL));
        return;
    }
    if (msgctl((int)A(c, 0), IPC_STAT, &ds) != 0) {
        failed(c, -1);
        return;
    }
    if (cmd == IPC_SET) {
        ds.msg_perm.uid = gr32(g);
        ds.msg_perm.gid = gr32(g + 4);
        ds.msg_perm.mode = gr16(g + 16);
        ds.msg_qbytes = gr32(g + 40);
        failed(c, msgctl((int)A(c, 0), IPC_SET, &ds));
        return;
    }
    memset(g2h(g), 0, 92);
    perm_out(&ds.msg_perm, g);
    gw32(g + 32, (uint32_t)ds.msg_cbytes);
    gw32(g + 36, (uint32_t)ds.msg_qnum);
    gw32(g + 40, (uint32_t)ds.msg_qbytes);
    gw32(g + 44, (uint32_t)ds.msg_lspid);
    gw32(g + 48, (uint32_t)ds.msg_lrpid);
    gw32(g + 52, (uint32_t)ds.msg_stime);
    gw32(g + 60, (uint32_t)ds.msg_rtime);
    gw32(g + 68, (uint32_t)ds.msg_ctime);
    R32(c, 0);
}

/* processes */

BRIDGE(b_proc_name)
{
    if ((pid_t)A(c, 0) == getpid() && loader_main) {
        const char *name = strrchr(loader_main->path, '/');
        name = name ? name + 1 : loader_main->path;
        R32(c, A(c, 2) ? (uint32_t)strlen(strlcpy(AP(c, 1), name, A(c, 2)) ? AP(c, 1) : "") : 0);
        return;
    }
    int r = proc_name((int)A(c, 0), AP(c, 1), A(c, 2));
    if (!r) guest_set_errno(errno);
    R32(c, (uint32_t)r);
}
static uint32_t shown_length(char *path, uint32_t size)
{
    s32_show_folder(path, size);
    return (uint32_t)strnlen(path, size);
}

BRIDGE(b_proc_pidpath)
{
    if ((pid_t)A(c, 0) == getpid() && loader_process.executable_path) {
        R32(c, (uint32_t)strlcpy(AP(c, 1), loader_process.executable_path, A(c, 2)));
        return;
    }
    int r = proc_pidpath((int)A(c, 0), AP(c, 1), A(c, 2));
    if (!r) guest_set_errno(errno);
    R32(c, r > 0 ? shown_length(AP(c, 1), A(c, 2)) : (uint32_t)r);
}
BRIDGE(b_proc_listpids) { failed(c, proc_listpids(A(c, 0), A(c, 1), AP(c, 2), (int)A(c, 3))); }
BRIDGE(b_proc_pidinfo)
{
    int pid = (int)A(c, 0), flavor = (int)A(c, 1), r = proc_pidinfo(pid, flavor, (uint64_t)AQ(c, 2), AP(c, 4), (int)A(c, 5));
    if (r >= (int)sizeof(struct proc_bsdinfo) && (flavor == PROC_PIDTBSDINFO || flavor == PROC_PIDTASKALLINFO)) {
        struct proc_bsdinfo *info = AP(c, 4); /* the first part of either */
        info->pbi_flags &= PROC_FLAG_PA_SUSP * 2 - 1;
        if (pid == getpid()) info->pbi_flags &= ~(uint32_t)PROC_FLAG_LP64;
    } else if (r == (int)sizeof(struct proc_vnodepathinfo) && flavor == PROC_PIDVNODEPATHINFO) {
        struct proc_vnodepathinfo *info = AP(c, 4);
        s32_show_folder(info->pvi_cdir.vip_path, sizeof(info->pvi_cdir.vip_path));
    }
    failed(c, r);
}
BRIDGE(b_proc_pidfdinfo) { failed(c, proc_pidfdinfo((int)A(c, 0), (int)A(c, 1), (int)A(c, 2), AP(c, 3), (int)A(c, 4))); }
BRIDGE(b_proc_regionfilename)
{
    int r = proc_regionfilename((int)A(c, 0), (uint64_t)AQ(c, 1), AP(c, 3), A(c, 4));
    R32(c, r > 0 && (uint32_t)r < A(c, 4) ? shown_length(AP(c, 3), A(c, 4)) : (uint32_t)r);
}
BRIDGE(b_proc_libversion) { R32(c, (uint32_t)proc_libversion(AP(c, 0), AP(c, 1))); }
BRIDGE(b_zero) { R32(c, 0); }
BRIDGE(b_nothing) { (void)c; }
BRIDGE(b_not_permitted) { guest_set_errno(EPERM); R32(c, (uint32_t)-1); }
BRIDGE(b_not_supported) { guest_set_errno(ENOTSUP); R32(c, (uint32_t)-1); }
BRIDGE(b_ulimit) { failed(c, ulimit((int)A(c, 0), (long)(int32_t)A(c, 1))); }
BRIDGE(b_fmtmsg) { R32(c, (uint32_t)fmtmsg((int32_t)A(c, 0), AS(c, 1), (int)A(c, 2), AS(c, 3), AS(c, 4), AS(c, 5))); }

/* Mach */

BRIDGE(b_clock_get_time) { R32(c, (uint32_t)clock_get_time(A(c, 0), AP(c, 1))); }
BRIDGE(b_clock_get_attributes) { R32(c, (uint32_t)clock_get_attributes(A(c, 0), (int)A(c, 1), AP(c, 2), AP(c, 3))); }
BRIDGE(b_clock_alarm)
{
    mach_timespec_t t = {A(c, 2), (int)A(c, 3)};
    R32(c, (uint32_t)clock_alarm(A(c, 0), (int)A(c, 1), t, A(c, 4)));
}
BRIDGE(b_bootstrap_register) { R32(c, (uint32_t)bootstrap_register(A(c, 0), AP(c, 1), A(c, 2))); }
BRIDGE(b_bootstrap_parent) { R32(c, (uint32_t)bootstrap_parent(A(c, 0), AP(c, 1))); }
BRIDGE(b_bootstrap_subset) { R32(c, (uint32_t)bootstrap_subset(A(c, 0), A(c, 1), AP(c, 2))); }
BRIDGE(b_bootstrap_strerror)
{
    static uint32_t cell;
    R32(c, kept_text(&cell, bootstrap_strerror((int)A(c, 0))));
}
BRIDGE(b_no_service) { R32(c, BOOTSTRAP_NOT_PRIVILEGED); }

static void wide_vm(struct gcall *c, const char *name, uint32_t *id, const uint32_t *args)
{
    struct gcall inner = *c;
    inner.args = (uint32_t *)args;
    bridge_forward(name, id, &inner);
    c->eax = inner.eax;
}
BRIDGE(b_mach_vm_allocate)
{
    static uint32_t id;
    uint32_t cell = gcalloc(1, 4), args[4] = {A(c, 0), cell, A(c, 2), A(c, 4)};
    gw32(cell, gr32(A(c, 1)));
    if (A(c, 3)) R32(c, KERN_NO_SPACE);
    else wide_vm(c, "_vm_allocate", &id, args);
    if (!c->eax) gw64(A(c, 1), gr32(cell));
    gfree(cell);
}
BRIDGE(b_mach_vm_deallocate) { static uint32_t id; uint32_t args[3] = {A(c, 0), A(c, 1), A(c, 3)}; wide_vm(c, "_vm_deallocate", &id, args); }
BRIDGE(b_mach_vm_inherit) { static uint32_t id; uint32_t args[4] = {A(c, 0), A(c, 1), A(c, 3), A(c, 5)}; wide_vm(c, "_vm_inherit", &id, args); }
BRIDGE(b_mach_vm_behavior_set) { static uint32_t id; uint32_t args[4] = {A(c, 0), A(c, 1), A(c, 3), A(c, 5)}; wide_vm(c, "_vm_behavior_set", &id, args); }
BRIDGE(b_mach_vm_msync) { static uint32_t id; uint32_t args[4] = {A(c, 0), A(c, 1), A(c, 3), A(c, 5)}; wide_vm(c, "_vm_msync", &id, args); }
BRIDGE(b_mach_vm_copy) { static uint32_t id; uint32_t args[4] = {A(c, 0), A(c, 1), A(c, 3), A(c, 5)}; wide_vm(c, "_vm_copy", &id, args); }
BRIDGE(b_mach_vm_read) { static uint32_t id; uint32_t args[5] = {A(c, 0), A(c, 1), A(c, 3), A(c, 5), A(c, 6)}; wide_vm(c, "_vm_read", &id, args); }
BRIDGE(b_mach_vm_write) { static uint32_t id; uint32_t args[4] = {A(c, 0), A(c, 1), A(c, 3), A(c, 4)}; wide_vm(c, "_vm_write", &id, args); }
BRIDGE(b_mach_vm_read_overwrite)
{
    static uint32_t id;
    uint32_t cell = gcalloc(1, 4), args[5] = {A(c, 0), A(c, 1), A(c, 3), A(c, 5), cell};
    wide_vm(c, "_vm_read_overwrite", &id, args);
    if (!c->eax && A(c, 7)) gw64(A(c, 7), gr32(cell));
    gfree(cell);
}
static void wide_vm_at(struct gcall *c, const char *name, uint32_t *id, uint32_t *args)
{
    uint32_t cell = gcalloc(1, 4), out = args[1];
    if (out) gw32(cell, (uint32_t)gr64(out));
    args[1] = cell;
    wide_vm(c, name, id, args);
    if (!c->eax && out) gw64(out, gr32(cell));
    gfree(cell);
}
BRIDGE(b_mach_vm_map)
{
    static uint32_t id;
    uint32_t args[] = {A(c, 0), A(c, 1), A(c, 2), A(c, 4), A(c, 6), A(c, 7), A(c, 8), A(c, 10), A(c, 11), A(c, 12), A(c, 13)};
    wide_vm_at(c, "_vm_map", &id, args);
}
BRIDGE(b_mach_vm_remap)
{
    static uint32_t id;
    uint32_t args[] = {A(c, 0), A(c, 1), A(c, 2), A(c, 4), A(c, 6), A(c, 7), A(c, 8), A(c, 10), A(c, 11), A(c, 12), A(c, 13)};
    wide_vm_at(c, "_vm_remap", &id, args);
}
BRIDGE(b_mach_vm_region_recurse)
{
    static uint32_t id;
    uint32_t size = gcalloc(1, 4), args[] = {A(c, 0), A(c, 1), size, A(c, 3), A(c, 4), A(c, 5)};
    wide_vm_at(c, "_vm_region_recurse_64", &id, args);
    if (!c->eax && A(c, 2)) gw64(A(c, 2), gr32(size));
    gfree(size);
}
BRIDGE(b_mach_vm_read_list)
{
    static uint32_t id;
    uint32_t list = A(c, 1), count = A(c, 2);
    if (count > VM_MAP_ENTRY_MAX) {
        R32(c, KERN_INVALID_ARGUMENT);
        return;
    }
    uint32_t cells = gcalloc(count + 1, 8), args[] = {A(c, 0), cells, count};
    for (uint32_t k = 0; k < 2 * count; ++k) gw32(cells + 4 * k, (uint32_t)gr64(list + 8 * k));
    wide_vm(c, "_vm_read_list", &id, args);
    for (uint32_t k = 0; k < 2 * count; ++k) gw64(list + 8 * k, gr32(cells + 4 * k));
    gfree(cells);
}
BRIDGE(b_mach_vm_page_query) { static uint32_t id; uint32_t args[] = {A(c, 0), A(c, 1), A(c, 3), A(c, 4)}; wide_vm(c, "_vm_map_page_query", &id, args); }
BRIDGE(b_mach_vm_machine_attribute) { static uint32_t id; uint32_t args[] = {A(c, 0), A(c, 1), A(c, 3), A(c, 5), A(c, 6)}; wide_vm(c, "_vm_machine_attribute", &id, args); }
BRIDGE(b_mach_vm_purgable_control) { static uint32_t id; uint32_t args[] = {A(c, 0), A(c, 1), A(c, 3), A(c, 4)}; wide_vm(c, "_vm_purgable_control", &id, args); }
BRIDGE(b_vm_unsupported) { R32(c, KERN_NOT_SUPPORTED); }

/* what a program can find out about its own image */

static uint32_t segment_end(const char *only)
{
    uint32_t end = 0;
    for (unsigned k = 0; loader_main && k < loader_main->nsegments; ++k) {
        const struct gsegment *s = &loader_main->segments[k];
        if (only ? strcmp(s->name, only) != 0 : 0) continue;
        if (s->vmaddr + s->vmsize > end) end = s->vmaddr + s->vmsize;
    }
    return end;
}
BRIDGE(b_get_end) { R32(c, segment_end(NULL)); }
BRIDGE(b_get_etext)
{
    const struct gsection *s = loader_main ? loader_section(loader_main, "__TEXT", "__text") : NULL;
    R32(c, s ? s->addr + s->size : 0);
}
BRIDGE(b_get_edata)
{
    const struct gsection *s = loader_main ? loader_section(loader_main, "__DATA", "__data") : NULL;
    R32(c, s ? s->addr + s->size : 0);
}

static void init_error_list(uint32_t address)
{
    for (int k = 0; k < 106; ++k) gw32(address + 4 * (uint32_t)k, gstrdup(strerror(k)));
}
static void init_error_count(uint32_t address) { gw32(address, 106); }

static void init_signal_list(uint32_t address)
{
    for (int k = 0; k < 32; ++k) gw32(address + 4 * (uint32_t)k, gstrdup((&S32_SYMBOL(const char *, "sys_siglist"))[k]));
}
static void init_signal_names(uint32_t address)
{
    for (int k = 0; k < 32; ++k) gw32(address + 4 * (uint32_t)k, gstrdup((&S32_SYMBOL(const char *, "sys_signame"))[k]));
}

static const struct bridge_def defs[] = {
    BDATA("_sys_errlist", 4 * 106, init_error_list), BDATA("_sys_nerr", 4, init_error_count), BDATA("_sys_siglist", 4 * 32, init_signal_list),
    BDATA("_sys_signame", 4 * 32, init_signal_names),
#define C3(name) BFN("_" #name, b_##name), BFN("_" #name "f", b_##name##f), BFN("_" #name "l", b_##name##l),
    C3(cacos) C3(cacosh) C3(casin) C3(casinh) C3(catan) C3(catanh) C3(ccos) C3(ccosh) C3(cexp) C3(clog) C3(conj) C3(cproj)
    C3(csin) C3(csinh) C3(csqrt) C3(ctan) C3(ctanh) C3(cabs) C3(carg) C3(creal) C3(cimag) C3(cpow)
#define LOCALE_DEF(name, index) BFN("_" #name "_l", b_##name##_l),
    LOCALE_AT_END(LOCALE_DEF)
    LOCALE_INSIDE(LOCALE_DEF)
#define D(name) BFN("_" #name, b_##name)
    D(isnan), D(isinf), D(lgamma_r), D(lgammaf_r), D(lgammal_r),
    D(clearerr_unlocked), D(feof_unlocked), D(ferror_unlocked), D(fileno_unlocked),
    D(NXCreateZone), D(NXDefaultMallocZone), D(NXDestroyZone), D(NXNameZone), D(NXZoneCalloc), D(NXZoneFree),
    D(NXZoneFromPtr), D(NXZoneMalloc), D(NXZoneRealloc), D(MD5Final),
    D(__wcwidth), D(__istype), D(__isctype), D(___mb_cur_max),
    D(ishexnumber), D(isnumber), D(isideogram), D(isphonogram), D(isspecial), D(isrune),
    D(iswascii), D(iswblank), D(iswhexnumber), BFN("_iswideogram", b_isideogram), D(iswnumber), BFN("_iswphonogram", b_isphonogram), BFN("_iswrune", b_isrune), BFN("_iswspecial", b_isspecial), D(flsl),
    D(getgrgid), D(getgrnam), D(getgrent), D(getgrgid_r), D(getgruuid), D(getgruuid_r), D(getpwuuid), D(getpwuuid_r), D(getgrnam_r), D(getpwuid_r), D(getpwnam_r), D(getpwent),
    D(user_from_uid), D(group_from_gid),
    D(getfsent), D(getfsspec), D(getfsfile), D(setfsent), D(endfsent),
    D(mbr_uid_to_uuid), D(mbr_gid_to_uuid), D(mbr_uuid_to_id), D(mbr_sid_to_uuid), D(mbr_uuid_to_sid),
    D(mbr_check_membership), D(mbr_check_service_membership),
    D(err), D(errc), D(errx), D(verr), D(verrc), D(verrx), D(warn), D(warnc), D(warnx), D(vwarn), D(vwarnc), D(vwarnx),
    D(err_set_file), D(err_set_exit), D(err_set_exit_b),
    D(basename), D(dirname), D(insque), D(remque), D(lfind), D(lsearch), D(hcreate), D(hdestroy), D(hsearch), D(utime), D(ftime),
    D(ftw), BFN("_ftw$INODE64", b_ftw64), D(nftw), BFN("_nftw$INODE64", b_nftw64),
    D(fts_open), BFN("_fts_open$INODE64", b_fts_open64), D(fts_open_b), BFN("_fts_open_b$INODE64", b_fts_open_b64), D(fts_read), BFN("_fts_read$INODE64", b_fts_read),
    D(fts_children), BFN("_fts_children$INODE64", b_fts_children), D(fts_set), BFN("_fts_set$INODE64", b_fts_set),
    D(fts_close), BFN("_fts_close$INODE64", b_fts_close),
    D(CCCryptorGetOutputLength),
    D(regcomp), D(regexec), D(regncomp), D(regwcomp), D(regwncomp), D(regnexec), D(regwexec), D(regwnexec), BFN("_regwnexec_l", b_regwnexec), D(regerror), D(regfree),
    D(backtrace), D(backtrace_symbols), D(backtrace_symbols_fd),
    D(vis), D(strvis), D(strvisx), D(unvis), D(strunvis), D(strunvisx), D(wordexp), D(wordfree), D(strfmon),
    D(catopen), D(catgets), D(catclose),
    D(tcgetattr), D(tcsetattr), D(cfgetispeed), D(cfgetospeed), D(cfsetispeed), D(cfsetospeed), D(cfsetspeed), D(cfmakeraw),
    D(openpty), D(forkpty), D(login_tty), D(readpassphrase),
    D(inet_aton), D(inet_lnaof), D(inet_netof), D(inet_makeaddr), D(inet_network), D(inet_neta), D(inet_net_ntop),
    D(inet_nsap_ntoa), D(addr2ascii), D(if_nametoindex), D(if_indextoname), D(if_nameindex), D(if_freenameindex),
    D(ether_aton), D(ether_ntoa), D(ether_line), D(ether_hostton), D(ether_ntohost), D(link_addr), D(link_ntoa),
    D(ftok), D(semget), D(semop), D(semctl), D(msgget), D(msgsnd), D(msgrcv), D(msgctl),
    D(proc_name), D(proc_pidpath), D(proc_listpids), D(proc_pidinfo), D(proc_pidfdinfo), D(proc_regionfilename), D(proc_libversion),
    BFN("_proc_kmsgbuf", b_not_permitted), BFN("_proc_setpcontrol", b_zero),
    D(ulimit), D(fmtmsg), BFN("_quotactl", b_not_supported), BFN("_quota", b_not_supported),
    BFN("_moncontrol", b_nothing), BFN("_moninit", b_nothing), BFN("_monitor", b_nothing), BFN("_monoutput", b_nothing),
    BFN("_monreset", b_nothing), BFN("_monstartup", b_nothing), BFN("_monaddition", b_nothing),
    BFN("_posix_spawnattr_setauditsessionport_np", b_zero), BFN("_posix_spawnattr_setexceptionports_np", b_zero),
    BFN("_posix_spawnattr_setspecialport_np", b_zero), BFN("_sandbox_check", b_zero),
    D(clock_get_time), D(clock_get_attributes), D(clock_alarm),
    D(bootstrap_register), D(bootstrap_parent), D(bootstrap_subset), D(bootstrap_strerror),
    BFN("_bootstrap_create_server", b_no_service), BFN("_bootstrap_create_service", b_no_service),
    BFN("_bootstrap_unprivileged", b_no_service), BFN("_bootstrap_status", b_no_service),
    D(mach_vm_allocate), D(mach_vm_deallocate), D(mach_vm_inherit), D(mach_vm_behavior_set), D(mach_vm_msync), D(mach_vm_copy),
    D(mach_vm_read), D(mach_vm_write), D(mach_vm_read_overwrite),
    D(mach_vm_map), D(mach_vm_remap), D(mach_vm_read_list), D(mach_vm_page_query), D(mach_vm_region_recurse), D(mach_vm_machine_attribute), D(mach_vm_purgable_control),
    BFN("_mach_vm_page_info", b_vm_unsupported),
    D(get_end), D(get_etext), D(get_edata),
};

void bridge_libc_rest_register(void)
{
    bridge_register(defs, sizeof(defs) / sizeof(defs[0]));
}
