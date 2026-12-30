#ifndef S32_LOG_H
#define S32_LOG_H

#include <stdio.h>

extern int s32_verbose;
extern char s32_last_error[512];

void s32_log_init(void);
void s32_log_opened(const char *path); /* descriptor 2 leads to this file from now on */
int s32_log_in_file(void);
void s32_log_write(const char *text);
int s32_log_fd(void); /* 2, or another descriptor of the log when the program uses 2 for a file */
FILE *s32_log_stream(void);
int s32_utf8_length(const char *at); /* the bytes of the character there, 0 when it is none */
void s32_debug(const char *format, ...) __attribute__((format(printf, 1, 2)));
void s32_note(const char *format, ...) __attribute__((format(printf, 1, 2))); /* only when the messages go to a file */
void s32_warn(const char *format, ...) __attribute__((format(printf, 1, 2)));
void s32_error(const char *format, ...) __attribute__((format(printf, 1, 2)));
void s32_log_errno(const char *what);
__attribute__((noreturn)) void s32_fatal(const char *format, ...) __attribute__((format(printf, 1, 2)));

#endif
