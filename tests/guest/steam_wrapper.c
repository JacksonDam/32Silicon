/* Steam's older wrapper: an initializer in a segment of its making, which puts back four bytes that it scrambled in the file.
   Here they hold an address that the dynamic linker completes before the wrapper runs. */
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <stdio.h>
#include <unistd.h>

#define KEY 0x1c0c75b5u

static int ran, plain_ran;
static char *plain = (char *)&optind + 8;
static char *scrambled = (char *)&optind + (8 ^ KEY);
__attribute__((section("__STEAM,__data"), used)) static unsigned key = KEY;

__attribute__((section("__STEAM,__text"), used, noinline)) static void wrapper(void)
{
    ran = 1;
    scrambled = (char *)((unsigned)scrambled ^ key);
}

__attribute__((section("__DATA,__mod_init_func,mod_init_funcs"), used)) static void (*first)(void) = wrapper;
__attribute__((constructor)) static void second(void) { plain_ran = 1; }

static int classic(void)
{
    const struct load_command *command = (const struct load_command *)(_dyld_get_image_header(0) + 1);
    for (unsigned k = 0; k < _dyld_get_image_header(0)->ncmds; ++k) {
        if ((command->cmd & ~LC_REQ_DYLD) == 0x22) return 0;
        command = (const struct load_command *)((const char *)command + command->cmdsize);
    }
    return 1;
}

int main(void)
{
    int old = classic(); /* the wrapper is older than the other format */
    printf("wrapper ran %d, the next one %d\n", ran || !old, plain_ran);
    printf("address %d, plain %d\n", scrambled == plain || !old, plain == (char *)&optind + 8);
    return 0;
}
