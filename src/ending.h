#ifndef S32_ENDING_H
#define S32_ENDING_H

#include <stdint.h>

/* What the log says about a program that ends with an error. Noting any of this costs next to nothing while it runs. */
void s32_end_opened(const char *path, int writes);
void s32_end_missing(const char *path);
void s32_end_fault(int sig, uint32_t eip, uint32_t address); /* one that the program handles itself */
/* a Windows exception, with the address of its parameters and the stack pointer at the call that raises it */
void s32_end_raised(uint32_t code, uint32_t flags, uint32_t count, uint32_t parameters, uint32_t esp);
void s32_end_thrown(const char *format, ...) __attribute__((format(printf, 1, 2)));
/* crashed: the program stopped anywhere, so nothing that takes a lock */
void s32_end_report(uint32_t esp, uint32_t stack_high, int crashed);

#endif
