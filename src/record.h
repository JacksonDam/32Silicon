#ifndef S32_RECORD_H
#define S32_RECORD_H

void s32_record_start(const char *program, const char *bundle);
int s32_record_missing(const char *name);
void s32_record_missing_library(const char *name, const char *library);
void s32_record_frame(void);
void s32_record_front(int front);
void s32_record_window(const char *title, int width, int height);
int s32_record_noting(void);
void s32_record_opengl(void);
void s32_record_note(const char *format, ...) __attribute__((format(printf, 1, 2)));
void s32_record_alert(const char *message, const char *detail);
void s32_note_disks(void); /* what the disks that the program has attached hold now */
void s32_record_crash(const char *what, const char *where);
void s32_record_fatal(const char *message);
void s32_record_fault(int number, const char *function); /* in our code, from the handler of its signal */
void s32_record_exec(const char *path); /* NULL: it did not work out */
void s32_record_not_loaded(const char *why);
void s32_record_exit(const char *how, int status);
void s32_record_exit_from(const char *how, int status, const char *where);
void s32_record_write(void);
void (*s32_record_default_action(int number))(int); /* what ends the program at this signal: SIG_DFL or the record's handler */
void s32_record_handled(int number);                /* the program has a handler for this signal, which runs now */
int s32_record_running(void); /* this program itself, and its end is not in the log yet */
int s32_record_early(void); /* this program itself, before it has shown anything */

#endif
