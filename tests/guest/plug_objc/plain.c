#include <stdio.h>
static int count;
__attribute__((constructor)) static void start(void) { printf("  plain starts at %d\n", count++); }
__attribute__((destructor)) static void end(void) { printf("  plain ends at %d\n", count); }
int plain_next(void) { return ++count; }
