#include <stdio.h>
int part_value = 41;
extern int program_function(int) __attribute__((weak_import));
__attribute__((constructor)) static void first(void) { puts("constructor of the library"); ++part_value; }
__attribute__((destructor)) static void last(void) { puts("destructor of the library"); }
int part_add(int a, int b) { return a + b; }
int part_calls(int (*function)(int)) { return function(5) + 1; }
const char *part_name(void) { return "part"; }
