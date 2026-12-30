#include "log.h"
#include "record.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int s32_verbose;
char s32_last_error[512];
static char log_path[PATH_MAX];
static struct stat log_file;

/* a program that another one started writes into its log */
static void find_log(void)
{
    char path[PATH_MAX];
    const char *home = getenv("HOME");
    if (log_path[0] || getenv("S32_NO_LOG_FILE") || !home || fcntl(2, F_GETPATH, path) != 0) return;
    const char *folder = strstr(path, "/Library/Logs/32Silicon/"), *end = strrchr(path, '.');
    if (folder && end && !strcmp(end, ".log")) s32_log_opened(path);
}

void s32_log_init(void)
{
    const char *text = getenv("S32_VERBOSE");
    s32_verbose = text && text[0] ? atoi(text) : 0;
    if (text && text[0] && !s32_verbose) s32_verbose = 1;
    find_log();
}

void s32_log_opened(const char *path)
{
    if (fstat(2, &log_file) == 0) snprintf(log_path, sizeof(log_path), "%s", path);
}

int s32_log_in_file(void) { return log_path[0] != 0; }

int s32_utf8_length(const char *at)
{
    const unsigned char *p = (const unsigned char *)at;
    int length = p[0] < 0x80 ? 1 : p[0] >= 0xc2 && p[0] < 0xe0 ? 2 : p[0] >= 0xe0 && p[0] < 0xf0 ? 3 : p[0] >= 0xf0 && p[0] < 0xf5 ? 4 : 0;
    if ((p[0] == 0xe0 && p[1] < 0xa0) || (p[0] == 0xed && p[1] > 0x9f) || (p[0] == 0xf0 && p[1] < 0x90) || (p[0] == 0xf4 && p[1] > 0x8f)) return 0;
    for (int k = 1; k < length; ++k)
        if ((p[k] & 0xc0) != 0x80) return 0;
    return length;
}

/* A program's texts may be in another encoding or cut inside a character. NULL when all of it can stay. */
static char *readable(const char *text)
{
    const char *at = text;
    for (int n; *at; at += n)
        if (!(n = s32_utf8_length(at))) break;
    char *out = *at ? malloc(4 * strlen(text) + 1) : NULL, *to = out;
    if (!out) return NULL;
    for (int n; *text; text += n ? n : 1) {
        if ((n = s32_utf8_length(text))) memcpy(to, text, (size_t)n), to += n;
        else to += snprintf(to, 5, "\\x%02x", (unsigned char)*text);
    }
    *to = 0;
    return out;
}

/* A program may close descriptor 2 and get the number again for one of its files. */
static int is_log(int fd)
{
    struct stat now;
    return !log_path[0] || (fstat(fd, &now) == 0 && now.st_dev == log_file.st_dev && now.st_ino == log_file.st_ino);
}

int s32_log_fd(void)
{
    static int apart = -1;
    if (is_log(2)) return 2;
    if (apart < 0 || !is_log(apart)) apart = open(log_path, O_WRONLY | O_APPEND | O_CLOEXEC);
    return apart;
}

FILE *s32_log_stream(void)
{
    static FILE *apart;
    int fd = s32_log_fd();
    if (fd == 2) return stderr;
    if (!apart || fileno(apart) != fd) {
        apart = fd < 0 ? fopen("/dev/null", "we") : fdopen(fd, "a");
        if (apart) setvbuf(apart, NULL, _IONBF, 0);
    }
    return apart ? apart : stderr;
}

void s32_log_write(const char *text)
{
    int saved = errno, fd = 2;
    char *changed = readable(text);
    if (changed) text = changed;
    int moved = !is_log(2);
    if (moved) fd = open(log_path, O_WRONLY | O_APPEND | O_CLOEXEC);
    ssize_t written = fd < 0 ? 0 : write(fd, text, strlen(text));
    (void)written;
    if (moved && fd >= 0) close(fd);
    free(changed);
    errno = saved;
}

static void emit(const char *prefix, const char *format, va_list arguments)
{
    char text[2048], line[2112];
    vsnprintf(text, sizeof(text), format, arguments);
    snprintf(line, sizeof(line), "32silicon: %s%s\n", prefix, text);
    s32_log_write(line);
}

void s32_debug(const char *format, ...)
{
    if (!s32_verbose) return;
    va_list arguments;
    va_start(arguments, format);
    emit("", format, arguments);
    va_end(arguments);
}

void s32_note(const char *format, ...)
{
    if (!log_path[0]) return;
    va_list arguments;
    va_start(arguments, format);
    emit("", format, arguments);
    va_end(arguments);
}

void s32_warn(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    emit("warning: ", format, arguments);
    va_end(arguments);
}

void s32_error(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    emit("error: ", format, arguments);
    va_end(arguments);
    va_start(arguments, format);
    vsnprintf(s32_last_error, sizeof(s32_last_error), format, arguments);
    va_end(arguments);
}

void s32_log_errno(const char *what)
{
    s32_error("%s: %s", what, strerror(errno));
}

void s32_fatal(const char *format, ...)
{
    va_list arguments;
    va_start(arguments, format);
    emit("fatal: ", format, arguments);
    va_end(arguments);
    char message[512];
    va_start(arguments, format);
    vsnprintf(message, sizeof(message), format, arguments);
    va_end(arguments);
    s32_record_fatal(message);
    fflush(stdout);
    _Exit(70);
}
